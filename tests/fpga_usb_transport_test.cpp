#include "FpgaUsbTransport.h"
#include "FpgaCyApiTransport.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <cstdlib>
#include <iostream>
using namespace VaporView::Ground::Devices;
static void require(bool v,const char *why) { if(!v) { std::cerr<<why<<'\n'; std::exit(1); } }
#if defined(Q_OS_WIN) && defined(VAPORVIEW_HAS_CYAPI)
#include "../src/ground/devices/FpgaCyReadQueue.h"
#include <algorithm>
#include <cstring>
#include <deque>
struct FakeIn {
    DWORD LastError=ERROR_IO_PENDING, TimeOut=0, NtStatus=0, UsbdStatus=0;
    struct Transfer { PUCHAR data; OVERLAPPED* ov; LONG size; };
    std::deque<Transfer> posted;
    int submitted=0, finished=0, aborted=0, reject=-1;
    bool cancel=false;
    PUCHAR BeginDataXfer(PUCHAR data,LONG size,OVERLAPPED* ov) {
        if (submitted==reject) return nullptr;
        require(WaitForSingleObject(ov->hEvent,0)==WAIT_TIMEOUT,"recycled event reset");
        posted.push_back({data,ov,size});
        memset(data,++submitted,size);
        return data;
    }
    bool FinishDataXfer(PUCHAR data,LONG& length,OVERLAPPED* ov,PUCHAR context) {
        auto it=std::find_if(posted.begin(),posted.end(),[&](auto x){return x.ov==ov;});
        require(it!=posted.end() && data==it->data && context==data && length==it->size,"stable transfer ownership");
        require(aborted || it==posted.begin(),"finish in USB order");
        posted.erase(it);++finished;
        if (cancel) { length=0; NtStatus=0xc0000120UL; UsbdStatus=0xc0010000UL; return false; }
        return true;
    }
    void Abort() { ++aborted; for (auto x:posted) SetEvent(x.ov->hEvent); }
};
static void pipelinedReads() {
    FakeIn ep;
    FpgaCyReadQueue<FakeIn> q;
    QByteArray data;QString error;
    require(q.read(ep,data,12,error) && data.isEmpty() && ep.submitted==q.Depth,"queue posted once on timeout");
    SetEvent(ep.posted[1].ov->hEvent);
    require(q.read(ep,data,12,error) && data.isEmpty() && !ep.finished,"later signal cannot skip head");
    SetEvent(ep.posted.front().ov->hEvent);
    require(q.read(ep,data,5,error) && data==QByteArray(5,1) && ep.posted.size()==q.Depth,"armed before return");
    require(q.read(ep,data,12,error) && data==QByteArray(7,1),"smaller read retains remainder");
    require(q.recentFinishGapUs()==0,"remainder does not count as a second completion");
    Sleep(5);
    for(int i=2;i<=2*q.Depth+3;++i) {
        SetEvent(ep.posted.front().ov->hEvent);
        require(q.read(ep,data,12,error) && data==QByteArray(12,char(i)),"queued data in order across wrap");
    }
    require(q.recentFinishGapUs()>=1000,"finish gap includes consumer delay between completions");
    ep.cancel=true;
    for(int i=0;i<4;++i) {
        SetEvent(ep.posted.front().ov->hEvent);
        require(q.read(ep,data,12,error)==(i<3) && data.isEmpty(),"bounded empty cancellation retries");
    }
    q.close(ep);
    require(q.recentFinishGapUs()==0,"reconnect discards old completion gaps");
    require(ep.aborted==1 && ep.submitted==ep.finished && ep.posted.empty(),"close drains each outstanding request once");
    ep={};ep.reject=3;
    require(!q.read(ep,data,12,error),"partial queue startup fails");
    q.close(ep);
    require(ep.aborted==1 && ep.finished==3 && ep.posted.empty(),"close after partial startup");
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
#if defined(Q_OS_WIN) && defined(VAPORVIEW_HAS_CYAPI)
    pipelinedReads();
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
