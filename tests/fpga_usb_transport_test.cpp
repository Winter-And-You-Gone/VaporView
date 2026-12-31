#include "FpgaUsbTransport.h"
#include "FpgaCyApiTransport.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace VaporView::Ground::Devices;
static void require(bool v,const char *why) { if(!v) { std::cerr<<why<<'\n'; std::exit(1); } }
#ifdef Q_OS_WIN
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QWinEventNotifier>
#include <qt_windows.h>
#include "../src/ground/devices/FpgaCyReadPump.h"
#include <algorithm>
#include <cstring>
#include <deque>
struct FakeIn {
    DWORD LastError=ERROR_IO_PENDING, TimeOut=5000, NtStatus=0, UsbdStatus=0;
    struct Transfer { PUCHAR data; OVERLAPPED* ov; LONG size; };
    std::deque<Transfer> posted;
    int submitted=0, finished=0, aborted=0, reject=-1, signalCount=0;
    LONG shortSize=0;
    int maxPosted=-1, releasedErrors=0;
    DWORD limitError=ERROR_NOT_ENOUGH_QUOTA;
    PUCHAR rejectedContext=nullptr;
    bool cancel=false, zeroLength=false;
    PUCHAR BeginDataXfer(PUCHAR data,LONG size,OVERLAPPED* ov) {
        if (submitted==reject) return nullptr;
        require(WaitForSingleObject(ov->hEvent,0)==WAIT_TIMEOUT,"recycled event reset");
        if (int(posted.size())==maxPosted) {
            LastError=limitError;
            return rejectedContext=data;
        }
        LastError=ERROR_IO_PENDING;
        posted.push_back({data,ov,size});
        memset(data,++submitted,size);
        if (shortSize) std::memcpy(data, &submitted, sizeof(submitted));
        if (submitted<=signalCount) SetEvent(ov->hEvent);
        return data;
    }
    bool FinishDataXfer(PUCHAR data,LONG& length,OVERLAPPED* ov,PUCHAR context) {
        if (context==rejectedContext) {
            rejectedContext=nullptr;
            ++releasedErrors;
            return false;
        }
        auto it=std::find_if(posted.begin(),posted.end(),[&](auto x){return x.ov==ov;});
        require(it!=posted.end() && data==it->data && context==data && length==it->size,"stable transfer ownership");
        require(aborted || it==posted.begin(),"finish in USB order");
        posted.erase(it);++finished;
        if (cancel) { length=0; NtStatus=0xc0000120UL; UsbdStatus=0xc0010000UL; return false; }
        if (shortSize) length=shortSize;
        if (zeroLength) length=0;
        return true;
    }
    void Abort() { ++aborted; for (auto x:posted) SetEvent(x.ov->hEvent); }
};
static void pipelinedReads() {
    FakeIn ep;
    FpgaCyReadQueue<FakeIn> q;
    QByteArray data;QString error;
    QElapsedTimer elapsed;
    elapsed.start();
    require(!q.pendingHeadEvent(), "no event before the queue is posted");
    require(q.read(ep,data,12,error) && data.isEmpty() && ep.submitted==q.Depth,"queue posted once on timeout");
    require(elapsed.elapsed() < 1000, "idle read does not wait for endpoint TimeOut");
    require(q.pendingHeadEvent() == ep.posted.front().ov->hEvent, "wait uses the oldest submitted read");
    SetEvent(ep.posted[1].ov->hEvent);
    require(q.read(ep,data,12,error) && data.isEmpty() && !ep.finished,"later signal cannot skip head");
    {
        QEventLoop loop;
        QWinEventNotifier notifier(q.pendingHeadEvent());
        bool activated = false;
        QObject::connect(&notifier, &QWinEventNotifier::activated, &loop, [&] {
            notifier.setEnabled(false);
            activated = true;
            loop.quit();
        });
        QTimer::singleShot(0, &loop, [&] { SetEvent(ep.posted.front().ov->hEvent); });
        QTimer::singleShot(1000, &loop, &QEventLoop::quit);
        loop.exec();
        require(activated, "Qt wakes when the oldest completion event signals");
    }
    q.waitForHead(1);
    require(q.read(ep,data,5,error) && data==QByteArray(5,1) && ep.posted.size()==q.Depth,"armed before return");
    require(!q.pendingHeadEvent(), "buffered remainder takes precedence over an event wait");
    require(q.read(ep,data,12,error) && data==QByteArray(7,1),"smaller read retains remainder");
    require(q.recentFinishGap().peakUs==0,"remainder does not count as a second completion");
    Sleep(5);
    for(int i=2;i<=2*q.Depth+3;++i) {
        const HANDLE head = ep.posted.front().ov->hEvent;
        const HANDLE next = ep.posted[1].ov->hEvent;
        require(q.pendingHeadEvent() == head, "wait tracks the current queue head");
        SetEvent(head);
        require(q.read(ep,data,12,error) && data==QByteArray(12,char(i)),"queued data in order across wrap");
        require(q.pendingHeadEvent() == next, "completion moves the wait to the next queued transfer");
    }
    require(q.recentFinishGap().peakUs>=1000,"finish gap includes consumer delay between completions");
    const auto previousBytes = q.timing.bytes;
    const auto previousReads = q.timing.reads;
    const HANDLE next = ep.posted[1].ov->hEvent;
    ep.zeroLength = true;
    SetEvent(q.pendingHeadEvent());
    require(q.read(ep,data,12,error) && data.isEmpty() && error.isEmpty()
        && q.pendingHeadEvent() == next && ep.posted.size() == q.Depth
        && q.timing.bytes == previousBytes && q.timing.reads == previousReads + 1
        && q.timing.retries == 0, "successful zero-byte completion advances and refills the queue");
    ep.zeroLength = false;
    ep.cancel=true;
    for(int i=0;i<4;++i) {
        SetEvent(ep.posted.front().ov->hEvent);
        require(q.read(ep,data,12,error)==(i<3) && data.isEmpty(),"bounded empty cancellation retries");
    }
    q.close(ep);
    require(q.recentFinishGap().peakUs==0,"reconnect discards old completion gaps");
    require(ep.aborted==1 && ep.submitted==ep.finished && ep.posted.empty(),"close drains each outstanding request once");
    ep={};ep.reject=3;
    require(!q.read(ep,data,12,error),"partial queue startup fails");
    q.close(ep);
    require(ep.aborted==1 && ep.finished==3 && ep.posted.empty(),"close after partial startup");
}

static void stalledShortPacketReads()
{
    FakeIn ep;
    FpgaCyReadQueue<FakeIn> q;
    QByteArray data;
    QString error;
    constexpr int limit = 16 * 1024, packet = 2016;
    ep.shortSize = packet;
    require(q.read(ep,data,limit,error) && data.isEmpty(), "prepost before short packet burst");
    // At 25 MB/s, allow 80 ms without any host finishes or resubmits. Only
    // requests already owned by the driver can absorb this burst.
    constexpr int burst = (25000 * 80 + packet - 1) / packet;
    for (int batch=0; batch<3; ++batch) {
        require(ep.posted.size() >= burst, "not enough posted short reads for an 80 ms host stall");
        for (int i=0; i<burst; ++i) SetEvent(ep.posted[i].ov->hEvent);
        for (int i=0; i<burst; ++i) {
            const int sequence = batch*burst + i + 1;
            QByteArray expected(packet, char(sequence));
            std::memcpy(expected.data(), &sequence, sizeof(sequence));
            require(q.read(ep,data,limit,error) && data==expected, "short completions survive stall and wrap in order");
        }
    }
    require(q.timing.bytes==3*burst*packet && ep.finished==3*burst, "short transfers counted by actual bytes");
    require(q.timing.depth==q.Depth && !q.timing.depthLimitError && !q.recentFinishGap().tailReady,
            "full-size queue still has headroom at the peak gap");
    q.close(ep);
    require(ep.submitted==ep.finished && ep.posted.empty(), "deep queue releases all requests");
}

static void driverQueueLimits()
{
    FakeIn ep;
    FpgaCyReadQueue<FakeIn> q;
    QByteArray data;
    QString error;
    ep.maxPosted=73;
    require(q.read(ep,data,12,error) && error.isEmpty() && q.timing.depth==ep.maxPosted
            && q.timing.depthLimitError==ep.limitError && ep.releasedErrors==1 && !ep.aborted,
            "driver quota keeps posted reads and releases only the rejected context");
    SetEvent(q.pendingHeadEvent());
    require(q.read(ep,data,12,error) && data==QByteArray(12,1), "first completion under driver quota");
    for (const auto& transfer : ep.posted) SetEvent(transfer.ov->hEvent);
    Sleep(5);
    require(q.read(ep,data,12,error) && data==QByteArray(12,2) && q.recentFinishGap().tailReady,
            "peak gap captures a signaled tail before the queue is replenished");
    for (int i=3; i<=2*ep.maxPosted; ++i) {
        SetEvent(q.pendingHeadEvent());
        require(q.read(ep,data,12,error) && data==QByteArray(12,char(i)), "wrap uses actual driver depth");
    }
    q.close(ep);
    require(ep.finished==ep.submitted && ep.posted.empty() && ep.releasedErrors==1 && !q.timing.depthLimitError,
            "close drains reduced queue once and resets limit diagnostics");
    for (const bool deviceFault : {false,true}) {
        ep={}; ep.maxPosted=deviceFault ? 73 : 63;
        if (deviceFault) ep.limitError=ERROR_DEVICE_NOT_CONNECTED;
        require(!q.read(ep,data,12,error) && error.contains(QString::number(ep.limitError)),
                "do not hide disconnects or permit a quota below the old depth");
        q.close(ep);
        require(ep.finished==ep.submitted && ep.posted.empty() && ep.releasedErrors==1, "failed startup drains contexts");
    }
}

static void independentReadPump()
{
    FakeIn ep;
    FpgaCyReadPump<FakeIn> pump;
    QString error;
    QByteArray data;
    constexpr int packet = 16384;
    ep.signalCount = pump.capacity / packet + 50;
    require(pump.start(ep, error), "pump starts");
    require(WaitForSingleObject(pump.readyEvent(), 3000)==WAIT_OBJECT_0, "pump signals without parser polling");
    // Simulate a blocked parser until the producer reaches the ring limit.
    QElapsedTimer timer; timer.start();
    while (!pump.stats().fullWaits && timer.elapsed()<5000) Sleep(1);
    const auto stats = pump.stats();
    require(stats.buffered==pump.capacity && stats.fullWaits==1 && stats.timing.bytes==pump.capacity+packet,
            "independent producer reaches bounded backpressure without a consumer");
    QByteArray expected;
    for (int i=1; i<=ep.signalCount; ++i) expected.append(QByteArray(packet, char(i)));
    for (int offset=0; offset<expected.size(); offset+=int(data.size())) {
        require(WaitForSingleObject(pump.readyEvent(), 2000)==WAIT_OBJECT_0, "buffer wakes consumer");
        require(pump.take(data, 12123, error) && !data.isEmpty() && data==expected.mid(offset,data.size()),
                "ring wraps and recovers all bytes exactly once after a stalled parser");
    }
    require(WaitForSingleObject(pump.readyEvent(), 0)==WAIT_TIMEOUT && pump.stats().buffered==0,
            "drain rearms notification");
    pump.stop();
    require(ep.submitted==ep.finished && ep.posted.empty(), "shutdown cancels pending IN and joins worker");

    ep={}; ep.signalCount=2; ep.reject=FpgaCyReadQueue<FakeIn>::Depth+1;
    require(pump.start(ep,error), "restart before resubmit error");
    require(WaitForSingleObject(pump.readyEvent(), 2000)==WAIT_OBJECT_0 && pump.take(data,packet,error)
            && data==QByteArray(packet,1), "deliver preceding bytes before error");
    require(WaitForSingleObject(pump.readyEvent(), 2000)==WAIT_OBJECT_0 && pump.take(data,packet,error)
            && data==QByteArray(packet,2), "keep the successful completion even if its rearm fails");
    require(WaitForSingleObject(pump.readyEvent(), 2000)==WAIT_OBJECT_0 && !pump.take(data,packet,error)
            && error.contains("resubmit"), "propagate producer error and wake idle consumer");
    pump.stop();
    require(ep.submitted==ep.finished && ep.posted.empty(), "failed producer releases all requests");
    ep={}; ep.signalCount=pump.capacity/packet+1;
    require(pump.start(ep,error), "restart after error");
    timer.restart();
    while (!pump.stats().fullWaits && timer.elapsed()<5000) Sleep(1);
    require(pump.stats().fullWaits==1, "producer waiting for space");
    pump.stop();
    require(ep.submitted==ep.finished && ep.posted.empty(), "stop wakes full queue without a consumer");
}

static void threadPowerPolicy()
{
    using namespace VaporView::ThreadPowerPolicy;
    const std::vector<CpuSet> topology{{1, 2, 0, 0}, {2, 2, 0, 0},
        {3, 2, 0, 0}, {4, 2, 0, 0}, {5, 1, 0, 0}, {6, 1, 0, 0},
        {7, 1, 0, 0}, {8, 1, 0, 0}, {9, 1, 0, 0}, {10, 1, 0, 0},
        {11, 1, 0, 0}, {12, 1, 0, 0}, {13, 0, 1, 0}, {14, 0, 1, 0}};
    const auto threeClasses = selectCores(topology);
    require(threeClasses.heterogeneous && threeClasses.performance == std::vector<ULONG>({1, 2, 3, 4})
        && threeClasses.efficiency == std::vector<ULONG>({5, 6, 7, 8, 9, 10, 11, 12, 13, 14})
        && threeClasses.recording == std::vector<ULONG>({5, 6, 7, 8, 9, 10, 11, 12}),
        "three classes use P for acquisition, regular E for recording, and both efficient tiers for logs");
    auto restricted = topology;
    for (auto& cpu : restricted) cpu.allowed = cpu.efficiencyClass != 1;
    const auto noRegularE = selectCores(restricted);
    require(noRegularE.heterogeneous && noRegularE.performance == threeClasses.performance
        && noRegularE.efficiency == std::vector<ULONG>({13, 14}) && noRegularE.recording.empty(),
        "unavailable regular E cores leave no recording candidates");
    for (auto& cpu : restricted) cpu.allowed = cpu.efficiencyClass != 2;
    const auto noPerformance = selectCores(restricted);
    require(noPerformance.heterogeneous && noPerformance.performance.empty()
        && noPerformance.recording == threeClasses.recording,
        "unavailable P cores do not promote regular E cores to performance cores");
    const auto twoClasses = selectCores({{1, 3, 0, 0}, {2, 1, 1, 0}, {3, 1, 1, 0}});
    require(twoClasses.performance == std::vector<ULONG>({1})
        && twoClasses.recording == std::vector<ULONG>({2, 3}) && twoClasses.recording == twoClasses.efficiency,
        "two classes without a shared performance cache use all efficient cores");
    const auto sharedCache = selectCores({{1, 3, 0, 0}, {2, 1, 0, 0}, {3, 1, 1, 0}, {4, 1, 0, 1}});
    require(sharedCache.recording == std::vector<ULONG>({2}),
        "shared cache distinguishes regular E cores when both efficiency tiers have the same class");
    const auto blockedSharedCache = selectCores({{1, 3, 0, 0}, {2, 1, 0, 0, false}, {3, 1, 1, 0}});
    require(blockedSharedCache.efficiency == std::vector<ULONG>({3}) && blockedSharedCache.recording.empty(),
        "unavailable cache-sharing E cores leave no recording candidates in the two-class topology");
    const auto homogeneous = selectCores({{1, 0, 0, 0}, {2, 0, 0, 0}});
    require(!homogeneous.heterogeneous && homogeneous.performance.empty()
        && homogeneous.efficiency.empty() && homogeneous.recording.empty(),
        "homogeneous CPU leaves thread CPU sets unrestricted");

    std::thread worker([] {
        VaporView::preferPerformanceCoresForCurrentThread();
        VaporView::preferEfficiencyCoresForRecordingThread();
        VaporView::applyBackgroundEcoQosToCurrentThread();
    });
    worker.join();
}
#endif
int main(int argc,char **argv)
{
    QCoreApplication app(argc,argv);
    if (app.arguments().contains("--hardware-probe")) {
        const auto discovery=discoverFpgaUsbDevices();
        std::cout<<QJsonDocument(discovery).toJson().constData();
        require(discovery.value("error").toString().isEmpty(),"OS enumeration succeeds");
        require(discovery.value("devices").toArray().size()==1,"hardware probe requires exactly one board");
        auto hardware=makeFpgaUsbHardwareTransport();
        require(hardware->open(),"automatic driver and device selection verifies GP01 B1/B0 identity");
        std::cout<<hardware->diagnostic().detail.toStdString()<<'\n';
        QByteArray received;
        for (int i=0; i<5; ++i) {
            const auto count=hardware->read(received,16*1024);
            std::cout<<"bulk IN: "<<count<<" bytes; "<<hardware->diagnostic().detail.toStdString()<<std::endl;
            require(count>=0 && hardware->isOpen(),"idle bulk IN polling does not disconnect the board");
        }
        hardware->close();require(!hardware->isOpen(),"hardware probe releases USB");
        return 0;
    }
#ifdef Q_OS_WIN
    pipelinedReads();
    stalledShortPacketReads();
    driverQueueLimits();
    independentReadPump();
    threadPowerPolicy();
#endif
    auto replay=makeFpgaUsbReplayTransport(QByteArray::fromHex("0102030405060708"));
    QByteArray b;
    require(replay->read(b,4)==-1,"closed replay read");
    require(replay->open(),"replay opens");
    require(replay->read(b,3)==3 && b.toHex()=="010203","USB read boundaries may split VLP headers");
    require(replay->read(b,99)==5 && b.toHex()=="0405060708","remaining read bytes preserved");
    require(replay->write(QByteArray::fromHex("010203"))==-1,"bulk write alignment");
    require(replay->write(QByteArray::fromHex("01020304"))==4,"aligned command write");
    require(replay->diagnostic().bytesWritten==4 && replay->diagnostic().bytesRead==8,"transfer accounting");
    require(!replay->readDiagnostic(0xb1,b) && b.isEmpty(),"replay never fabricates GP01 identity");
    replay->close(); require(!replay->isOpen(),"replay closes");
    auto unknown=makeFpgaUsbHardwareTransport(QStringLiteral("unsupported"));
    require(!unknown->open() && !unknown->isOpen(),"unknown backend rejected");
    require(!unknown->diagnostic().hardwareBackendAvailable,"unknown backend cannot claim hardware availability");
#if !defined(Q_OS_WIN) || !defined(VAPORVIEW_HAS_CYAPI)
    auto cypress=makeFpgaUsbHardwareTransport(QStringLiteral("cypress"));
    require(!cypress->diagnostic().hardwareBackendAvailable,"SDK-free Cypress unavailable diagnostic");
    require(!cypress->open() && cypress->read(b,32)==-1 && cypress->write(QByteArray(4,char(0)))==-1,"SDK-free Cypress never sends fake data");
    require(!cypress->readDiagnostic(0xb1,b) && b.isEmpty(),"SDK-free identity is not fabricated");
#endif
    std::cout<<"fpga USB transport tests passed\n";
}
