#include "FpgaUsbTransport.h"
#include "FpgaUsbSimulator.h"
#include "FpgaCyApiTransport.h"
#include "shared/concurrency/ThreadPowerPolicy.h"
#include <QStringList>
#include <QJsonArray>
#include <QUuid>
#include <QThread>
#include <QPointer>

#include <QtGlobal>

#include <algorithm>
#include <limits>
#include <utility>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <array>
#  include <chrono>
#  include <condition_variable>
#  include <cstring>
#  include <mutex>
#  include <thread>
#  include <windows.h>
#  include <setupapi.h>
#  include <cfgmgr32.h>
#  include <winusb.h>
#  include <objbase.h>
#  pragma comment(lib, "setupapi.lib")
#  pragma comment(lib, "winusb.lib")
#  pragma comment(lib, "advapi32.lib")
#  pragma comment(lib, "ole32.lib")
#endif

namespace VaporView::Ground::Devices
{

#ifdef Q_OS_WIN
namespace {
QString deviceProperty(HDEVINFO info, SP_DEVINFO_DATA &device, DWORD property)
{
    DWORD bytes = 0;
    SetupDiGetDeviceRegistryPropertyW(info, &device, property, nullptr, nullptr, 0, &bytes);
    if (!bytes) return {};
    QByteArray buffer(bytes, char(0));
    if (!SetupDiGetDeviceRegistryPropertyW(info, &device, property, nullptr,
            reinterpret_cast<PBYTE>(buffer.data()), bytes, nullptr)) return {};
    return QString::fromWCharArray(reinterpret_cast<const wchar_t*>(buffer.constData()));
}
QStringList interfaceGuids(HDEVINFO info, SP_DEVINFO_DATA &device)
{
    QStringList result;
    const HKEY key = SetupDiOpenDevRegKey(info, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return result;
    for (const auto *name : {L"DeviceInterfaceGUIDs", L"DriverGUID"}) {
        DWORD type = 0, bytes = 0;
        if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS
            || (type != REG_SZ && type != REG_MULTI_SZ) || !bytes || bytes > 65536) continue;
        QByteArray buffer(bytes + 2 * sizeof(wchar_t), char(0));
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(buffer.data()), &bytes) != ERROR_SUCCESS) continue;
        const auto values = QString::fromWCharArray(reinterpret_cast<const wchar_t*>(buffer.constData()),
            int(bytes / sizeof(wchar_t))).split(QChar(0), Qt::SkipEmptyParts);
        for (const auto &value : values) if (!QUuid(value).isNull()) result.append(value);
    }
    RegCloseKey(key);
    result.removeDuplicates();
    return result;
}
QStringList deviceInterfaces(const QString &guidString, DEVINST instance)
{
    GUID guid{};
    if (FAILED(CLSIDFromString(reinterpret_cast<LPCOLESTR>(guidString.utf16()), &guid))) return {};
    const HDEVINFO info = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return {};
    QStringList paths;
    SP_DEVICE_INTERFACE_DATA item{}; item.cbSize = sizeof(item);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(info, nullptr, &guid, i, &item); ++i) {
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(info, &item, nullptr, 0, &bytes, nullptr);
        if (!bytes) continue;
        QByteArray buffer(bytes, char(0));
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA device{}; device.cbSize = sizeof(device);
        if (SetupDiGetDeviceInterfaceDetailW(info, &item, detail, bytes, nullptr, &device)
            && device.DevInst == instance) paths.append(QString::fromWCharArray(detail->DevicePath));
    }
    SetupDiDestroyDeviceInfoList(info);
    paths.removeDuplicates();
    return paths;
}
}
#endif

QJsonObject discoverFpgaUsbDevices()
{
    QJsonArray devices;
    QString error;
#ifdef Q_OS_WIN
    const HDEVINFO info = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (info == INVALID_HANDLE_VALUE)
        return {{"devices", devices}, {"error", QStringLiteral("SetupAPI USB enumeration failed (%1)").arg(GetLastError())}};
    SP_DEVINFO_DATA device{}; device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(info, i, &device); ++i) {
        wchar_t instanceId[MAX_DEVICE_ID_LEN]{};
        if (!SetupDiGetDeviceInstanceIdW(info, &device, instanceId, MAX_DEVICE_ID_LEN, nullptr)) continue;
        const QString identity = QString::fromWCharArray(instanceId);
        const QString prefix = QStringLiteral("USB\\VID_04B4&PID_00F1");
        if (!identity.startsWith(prefix, Qt::CaseInsensitive) || identity.size() <= prefix.size()
            || (identity.at(prefix.size()) != QLatin1Char('\\') && identity.at(prefix.size()) != QLatin1Char('&'))) continue;
        const QString driver = deviceProperty(info, device, SPDRP_SERVICE);
        const bool cypress = driver.compare("CyUSB3", Qt::CaseInsensitive) == 0 || driver.compare("CyUSB", Qt::CaseInsensitive) == 0;
        const bool winusb = driver.compare("WinUSB", Qt::CaseInsensitive) == 0;
        const QString backend = cypress ? QStringLiteral("cypress") : winusb ? QStringLiteral("winusb") : QStringLiteral("auto");
        bool available = winusb;
#ifdef VAPORVIEW_HAS_CYAPI
        available = available || cypress;
#endif
        auto guids = interfaceGuids(info, device);
        if (cypress) guids.prepend(QStringLiteral("{AE18AA60-7F6A-11D4-97DD-00010229B959}"));
        QStringList paths;
        // Driver interfaces take precedence over the USB hub's generic path.
        for (const auto &guid : guids) paths.append(deviceInterfaces(guid, device.DevInst));
        paths.removeDuplicates();
        if (paths.isEmpty()) paths = deviceInterfaces(QStringLiteral("{A5DCBF10-6530-11D2-901F-00C04FB951ED}"), device.DevInst);
        if (paths.isEmpty()) { paths.append(QString()); available = false; }
        QString name = deviceProperty(info, device, SPDRP_FRIENDLYNAME);
        if (name.isEmpty()) name = deviceProperty(info, device, SPDRP_DEVICEDESC);
        if (name.isEmpty()) name = QStringLiteral("GP01 FX3");
        const QString location = deviceProperty(info, device, SPDRP_LOCATION_INFORMATION);
        const QString label = QStringList{name, identity.section('\\', -1), location}.join(QStringLiteral(" · "));
        for (const auto &path : paths) devices.append(QJsonObject{{"locator", path}, {"label", label},
            {"driver", driver}, {"backend", backend}, {"available", available}});
    }
    if (GetLastError() != ERROR_NO_MORE_ITEMS)
        error = QStringLiteral("SetupAPI USB enumeration incomplete (%1)").arg(GetLastError());
    SetupDiDestroyDeviceInfoList(info);
#else
    error = QStringLiteral("GP01 USB discovery requires Windows");
#endif
    return {{"devices", devices}, {"error", error}};
}

QJsonObject FpgaUsbTransport::discoverDevices() const { return discoverFpgaUsbDevices(); }

FpgaUsbTransport::FpgaUsbTransport(QObject *parent)
    : QObject(parent)
{
}

FpgaUsbTransport::~FpgaUsbTransport() = default;
void FpgaUsbTransport::waitForInput(int milliseconds) { QThread::msleep(milliseconds); }

bool FpgaUsbTransport::readDiagnostic(quint8 request, QByteArray &response)
{
    Q_UNUSED(request);
    response.clear();
    return false;
}

void FpgaUsbTransport::publishState(FpgaUsbTransportState state)
{
    emit stateChanged(state);
}

void FpgaUsbTransport::publishError(const QString &message)
{
    emit errorOccurred(message);
}

#ifdef Q_OS_WIN
// Keep the USB controller supplied even when the parser, recorder or the reader
// thread is descheduled. Consume transfers in submission order, including shorts.
struct FpgaUsbHardwareTransport::ReadPump
{
    static constexpr int transferSize = 16 * 1024;
    static constexpr int capacity = 8 * 1024 * 1024;
    struct Request {
        OVERLAPPED io{};
        unsigned char bytes[transferSize];
        bool submitted = false;
    };
    std::array<Request, 128> requests{};
    QByteArray queue = QByteArray(capacity, Qt::Uninitialized);
    int head = 0, used = 0;
    std::mutex mutex;
    std::condition_variable space, dataReady;
    bool notificationArmed = false;
    bool stopping = false;
    DWORD error = ERROR_SUCCESS;
    HANDLE stopEvent = nullptr;
    WINUSB_INTERFACE_HANDLE usb;
    QPointer<FpgaUsbHardwareTransport> owner;
    std::thread worker;

    ReadPump(WINUSB_INTERFACE_HANDLE handle, FpgaUsbHardwareTransport* transport)
        : usb(handle), owner(transport) {}

    // Called with mutex held. Publish to Qt only after releasing the lock.
    bool armNotification()
    {
        return !std::exchange(notificationArmed, true);
    }

    void notifyInput(bool notify)
    {
        dataReady.notify_all();
        // The transport joins this thread in close() before QObject destruction.
        if (notify && owner)
            QMetaObject::invokeMethod(owner.data(), [transport = owner] {
                if (transport) emit transport->inputReady();
            }, Qt::QueuedConnection);
    }

    DWORD submit(Request& request)
    {
        HANDLE event = request.io.hEvent;
        ResetEvent(event);
        request.io = {};
        request.io.hEvent = event;
        if (!WinUsb_ReadPipe(usb, FpgaUsbTransportInfo::BulkInEndpoint, request.bytes,
                             transferSize, nullptr, &request.io)) {
            const DWORD code = GetLastError();
            if (code != ERROR_IO_PENDING) return code;
        }
        request.submitted = true;
        return ERROR_SUCCESS;
    }

    DWORD start()
    {
        stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent) return GetLastError();
        for (auto& request : requests) {
            request.io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!request.io.hEvent) return GetLastError();
            if (const DWORD code = submit(request)) return code;
        }
        worker = std::thread([this] {
            const DWORD code = run();
            if (code == ERROR_SUCCESS) return;
            bool notify;
            {
                std::lock_guard lock(mutex);
                error = code;
                notify = armNotification();
            }
            notifyInput(notify);
        });
        return ERROR_SUCCESS;
    }

    DWORD run()
    {
        preferPerformanceCoresForCurrentThread();
        size_t next = 0;
        for (;;) {
            auto& request = requests[next];
            const HANDLE events[] = {stopEvent, request.io.hEvent};
            const DWORD ready = WaitForMultipleObjects(2, events, FALSE, INFINITE);
            if (ready == WAIT_OBJECT_0) return ERROR_SUCCESS;
            if (ready != WAIT_OBJECT_0 + 1) return GetLastError();
            DWORD count = 0;
            if (!WinUsb_GetOverlappedResult(usb, &request.io, &count, FALSE)) return GetLastError();
            request.submitted = false;
            if (count) {
                std::unique_lock lock(mutex);
                space.wait(lock, [&]{ return stopping || int(count) <= capacity - used; });
                if (stopping) return ERROR_SUCCESS;
                const int tail = (head + used) % capacity;
                const int first = std::min(int(count), capacity - tail);
                std::memcpy(queue.data() + tail, request.bytes, first);
                std::memcpy(queue.data(), request.bytes + first, count - first);
                used += int(count);
                const bool notify = armNotification();
                lock.unlock();
                notifyInput(notify);
            }
            if (const DWORD code = submit(request)) return code;
            next = (next + 1) % requests.size();
        }
    }

    DWORD take(QByteArray& out, qint64 limit)
    {
        std::unique_lock lock(mutex);
        if (!used) return error;
        const int count = int(std::min<qint64>(limit, used));
        out.resize(count);
        const int first = std::min(count, capacity - head);
        std::memcpy(out.data(), queue.constData() + head, first);
        std::memcpy(out.data() + first, queue.constData(), count - first);
        head = (head + count) % capacity;
        used -= count;
        if (!used && error == ERROR_SUCCESS) notificationArmed = false;
        lock.unlock();
        space.notify_one();
        return ERROR_SUCCESS;
    }

    void waitForInput(int milliseconds)
    {
        std::unique_lock lock(mutex);
        dataReady.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] {
            return used || error != ERROR_SUCCESS || stopping;
        });
    }

    ~ReadPump()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        space.notify_one();
        dataReady.notify_all();
        if (stopEvent) SetEvent(stopEvent);
        if (worker.joinable()) worker.join();
        WinUsb_AbortPipe(usb, FpgaUsbTransportInfo::BulkInEndpoint);
        for (auto& request : requests) {
            if (request.submitted) {
                DWORD ignored = 0;
                WinUsb_GetOverlappedResult(usb, &request.io, &ignored, TRUE);
            }
            if (request.io.hEvent) CloseHandle(request.io.hEvent);
        }
        if (stopEvent) CloseHandle(stopEvent);
    }
};
#endif

FpgaUsbHardwareTransport::FpgaUsbHardwareTransport(QObject *parent)
    : FpgaUsbTransport(parent)
{
#ifdef Q_OS_WIN
    diagnostic_.hardwareBackendAvailable = true;
    diagnostic_.detail = QStringLiteral("native WinUSB backend (GP01 FX3)");
    diagnostic_.fields.insert(QStringLiteral("backend"), QStringLiteral("winusb"));
#else
    diagnostic_.detail = QStringLiteral("native WinUSB backend is available on Windows only");
#endif
}

FpgaUsbHardwareTransport::~FpgaUsbHardwareTransport()
{
    close();
}

bool FpgaUsbHardwareTransport::open(const QString &locator)
{
#ifdef Q_OS_WIN
    close();
    diagnostic_.state = FpgaUsbTransportState::Opening;
    publishState(diagnostic_.state);

    auto winError = [](const QString &prefix) {
        const DWORD code = GetLastError();
        wchar_t *message = nullptr;
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                           FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<LPWSTR>(&message), 0, nullptr);
        const QString text = message ? QString::fromWCharArray(message).trimmed() : QString();
        if (message)
            LocalFree(message);
        return QStringLiteral("%1 (Win32 error %2%3)")
            .arg(prefix).arg(code).arg(text.isEmpty() ? QString() : QStringLiteral(": ") + text);
    };

    QString path = locator;
    QStringList candidates;
    if (path.isEmpty()) {
        const auto discovery = discoverDevices();
        if (!discovery.value("error").toString().isEmpty()) {
            diagnostic_.detail = discovery.value("error").toString();
            diagnostic_.state = FpgaUsbTransportState::Error;
            publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
        }
        for (const auto &value : discovery.value("devices").toArray()) {
            const auto device = value.toObject();
            if (device.value("backend").toString() == "winusb" && !device.value("locator").toString().isEmpty())
                candidates.append(device.value("locator").toString());
        }
        diagnostic_.fields.insert(QStringLiteral("locators"), candidates);
        if (candidates.size() > 1) {
            diagnostic_.detail = QStringLiteral("Multiple GP01 devices found; select a USB locator: %1").arg(candidates.join(QStringLiteral("; ")));
            diagnostic_.state = FpgaUsbTransportState::Error;
            publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
        }
        if (candidates.size() == 1) path = candidates.front();
    }
    if (path.isEmpty()) {
        diagnostic_.detail = QStringLiteral("GP01 FX3 device 04B4:00F1 was not found");
        diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    if (!path.contains(QStringLiteral("vid_04b4&pid_00f1"), Qt::CaseInsensitive)) {
        diagnostic_.detail = QStringLiteral("USB locator is not a GP01 device (expected VID_04B4&PID_00F1)");
        diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    const HANDLE device = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ | GENERIC_WRITE,
                                       0, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        diagnostic_.detail = winError(QStringLiteral("opening GP01 USB interface failed"));
        diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    WINUSB_INTERFACE_HANDLE usb = nullptr;
    if (!WinUsb_Initialize(device, &usb)) {
        diagnostic_.detail = winError(QStringLiteral("WinUsb_Initialize failed"));
        CloseHandle(device); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    USB_INTERFACE_DESCRIPTOR descriptor{};
    if (!WinUsb_QueryInterfaceSettings(usb, 0, &descriptor)) {
        diagnostic_.detail = winError(QStringLiteral("WinUsb_QueryInterfaceSettings failed"));
        WinUsb_Free(usb); CloseHandle(device); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    bool foundOut = false;
    USHORT inPacketSize = 0;
    for (UCHAR i = 0; i < descriptor.bNumEndpoints; ++i) {
        WINUSB_PIPE_INFORMATION pipe{};
        if (!WinUsb_QueryPipe(usb, 0, i, &pipe)) continue;
        if (pipe.PipeType == UsbdPipeTypeBulk && pipe.PipeId == FpgaUsbTransportInfo::BulkOutEndpoint) foundOut = true;
        if (pipe.PipeType == UsbdPipeTypeBulk && pipe.PipeId == FpgaUsbTransportInfo::BulkInEndpoint) inPacketSize = pipe.MaximumPacketSize;
    }
    if (!foundOut || !inPacketSize) {
        diagnostic_.detail = QStringLiteral("GP01 bulk endpoints 0x02 OUT and 0x86 IN were not found");
        WinUsb_Free(usb); CloseHandle(device); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    ULONG maximumTransfer = 0, policySize = sizeof(maximumTransfer);
    UCHAR rawIo = TRUE;
    if (!WinUsb_GetPipePolicy(usb, FpgaUsbTransportInfo::BulkInEndpoint, MAXIMUM_TRANSFER_SIZE,
                              &policySize, &maximumTransfer) || ReadPump::transferSize > maximumTransfer ||
        ReadPump::transferSize % inPacketSize != 0 ||
        !WinUsb_SetPipePolicy(usb, FpgaUsbTransportInfo::BulkInEndpoint, RAW_IO, sizeof(rawIo), &rawIo)) {
        diagnostic_.detail = QStringLiteral("Cannot queue aligned WinUSB reads on GP01 bulk IN");
        WinUsb_Free(usb); CloseHandle(device); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    ULONG readTimeoutMs = 0, writeTimeoutMs = 50;
    UCHAR terminateFullOut = TRUE;
    if (!WinUsb_SetPipePolicy(usb, FpgaUsbTransportInfo::BulkInEndpoint,
                              PIPE_TRANSFER_TIMEOUT, sizeof(readTimeoutMs), &readTimeoutMs) ||
        !WinUsb_SetPipePolicy(usb, FpgaUsbTransportInfo::BulkOutEndpoint,
                              PIPE_TRANSFER_TIMEOUT, sizeof(writeTimeoutMs), &writeTimeoutMs) ||
        !WinUsb_SetPipePolicy(usb, FpgaUsbTransportInfo::BulkOutEndpoint,
                              SHORT_PACKET_TERMINATE, sizeof(terminateFullOut), &terminateFullOut)) {
        diagnostic_.detail = winError(QStringLiteral("WinUsb_SetPipePolicy failed"));
        WinUsb_Free(usb); CloseHandle(device); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    deviceHandle_ = device;
    interfaceHandle_ = usb;
    QByteArray b1, b0;
    if (!readDiagnostic(FpgaUsbTransportInfo::DiagnosticB1, b1) ||
        !readDiagnostic(FpgaUsbTransportInfo::DiagnosticB0, b0)) {
        close(); diagnostic_.state = FpgaUsbTransportState::Error;
        publishState(diagnostic_.state); return false;
    }
    readPump_ = std::make_unique<ReadPump>(usb, this);
    if (const DWORD code = readPump_->start()) {
        close();
        diagnostic_.state = FpgaUsbTransportState::Error;
        diagnostic_.detail = QStringLiteral("Starting WinUSB bulk IN failed (%1)").arg(code);
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return false;
    }
    diagnostic_.fields.insert(QStringLiteral("diagnostic_b1"), QString::fromLatin1(b1.toHex()));
    diagnostic_.fields.insert(QStringLiteral("diagnostic_b0"), QString::fromLatin1(b0.toHex()));
    diagnostic_.fields.insert(QStringLiteral("backend"), QStringLiteral("winusb"));
    diagnostic_.fields.insert(QStringLiteral("locator"), path);
    diagnostic_.state = FpgaUsbTransportState::Open;
    diagnostic_.detail = QStringLiteral("GP01 FX3 WinUSB open");
    publishState(diagnostic_.state);
    return true;
#else
    Q_UNUSED(locator);
    diagnostic_.state = FpgaUsbTransportState::Error;
    diagnostic_.detail = QStringLiteral(
        "FPGA USB hardware backend unavailable: WinUSB is implemented on Windows only");
    publishState(diagnostic_.state);
    publishError(diagnostic_.detail);
    return false;
#endif
}

void FpgaUsbHardwareTransport::close()
{
#ifdef Q_OS_WIN
    readPump_.reset();
    if (interfaceHandle_)
        WinUsb_Free(static_cast<WINUSB_INTERFACE_HANDLE>(interfaceHandle_));
    if (deviceHandle_)
        CloseHandle(static_cast<HANDLE>(deviceHandle_));
    interfaceHandle_ = nullptr;
    deviceHandle_ = nullptr;
#endif
    diagnostic_.fields.clear();
    diagnostic_.state = FpgaUsbTransportState::Offline;
    publishState(diagnostic_.state);
}

bool FpgaUsbHardwareTransport::isOpen() const
{
#ifdef Q_OS_WIN
    return interfaceHandle_ != nullptr;
#else
    return false;
#endif
}

qint64 FpgaUsbHardwareTransport::read(QByteArray &destination, qint64 maxBytes)
{
    destination.clear();
#ifdef Q_OS_WIN
    if (!isOpen() || maxBytes <= 0 || maxBytes > std::numeric_limits<ULONG>::max()) return -1;
    if (const DWORD error = readPump_->take(destination, maxBytes)) {
        const QString message = QStringLiteral("WinUSB bulk IN failed (%1)").arg(error);
        close(); diagnostic_.state = FpgaUsbTransportState::Error; diagnostic_.detail = message;
        publishState(diagnostic_.state); publishError(message); return -1;
    }
    const auto count = destination.size();
    diagnostic_.bytesRead += count;
    if (count) emit bytesReceived(destination);
    return count;
#else
    Q_UNUSED(destination); Q_UNUSED(maxBytes);
    publishError(QStringLiteral("FPGA USB hardware backend unavailable: read rejected"));
    return -1;
#endif
}

void FpgaUsbHardwareTransport::waitForInput(int milliseconds)
{
#ifdef Q_OS_WIN
    if (readPump_) readPump_->waitForInput(milliseconds);
#else
    Q_UNUSED(milliseconds);
#endif
}

qint64 FpgaUsbHardwareTransport::write(const QByteArray &source)
{
#ifdef Q_OS_WIN
    if (!isOpen() || source.isEmpty() || source.size() % 4 != 0 || quint64(source.size()) > quint64(std::numeric_limits<ULONG>::max())) return -1;
    ULONG transferred = 0;
    if (!WinUsb_WritePipe(static_cast<WINUSB_INTERFACE_HANDLE>(interfaceHandle_), FpgaUsbTransportInfo::BulkOutEndpoint,
                          reinterpret_cast<PUCHAR>(const_cast<char *>(source.constData())), static_cast<ULONG>(source.size()),
                          &transferred, nullptr)) {
        const QString message = QStringLiteral("WinUsb_WritePipe failed (%1)").arg(GetLastError());
        close(); diagnostic_.state = FpgaUsbTransportState::Error; diagnostic_.detail = message;
        publishState(diagnostic_.state); publishError(message); return -1;
    }
    diagnostic_.bytesWritten += transferred;
    if (transferred != quint64(source.size())) {
        close(); diagnostic_.state = FpgaUsbTransportState::Error;
        diagnostic_.detail = QStringLiteral("WinUSB partial bulk OUT write");
        publishState(diagnostic_.state); publishError(diagnostic_.detail); return -1;
    }
    return transferred;
#else
    Q_UNUSED(source);
    publishError(QStringLiteral("FPGA USB hardware backend unavailable: write rejected"));
    return -1;
#endif
}

FpgaUsbDiagnostic FpgaUsbHardwareTransport::diagnostic() const
{
    return diagnostic_;
}

bool FpgaUsbHardwareTransport::readDiagnostic(quint8 request, QByteArray &response)
{
#ifdef Q_OS_WIN
    if (!isOpen() || (request != FpgaUsbTransportInfo::DiagnosticB0 && request != FpgaUsbTransportInfo::DiagnosticB1))
        return false;
    response.resize(32);
    WINUSB_SETUP_PACKET setup{0xC0, request, 0, 0, 32};
    ULONG transferred = 0;
    if (!WinUsb_ControlTransfer(static_cast<WINUSB_INTERFACE_HANDLE>(interfaceHandle_), setup,
                                reinterpret_cast<PUCHAR>(response.data()), 32, &transferred, nullptr) || transferred != 32) {
        response.clear(); publishError(QStringLiteral("GP01 diagnostic 0x%1 control read failed (%2)")
                                           .arg(request, 2, 16, QLatin1Char('0')).arg(GetLastError()));
        return false;
    }
    QByteArray expectedMarker = QByteArrayLiteral("GP01");
    expectedMarker.append(char(0xAC));
    expectedMarker.append(char(0x10));
    expectedMarker.append(char(0x00));
    expectedMarker.append(char(0x00));
    if (request == FpgaUsbTransportInfo::DiagnosticB1 && response.left(expectedMarker.size()) != expectedMarker) {
        publishError(QStringLiteral("USB device does not report the GP01 B1 marker")); response.clear(); return false;
    }
    return true;
#else
    Q_UNUSED(request); Q_UNUSED(response); return false;
#endif
}

FpgaUsbReplayTransport::FpgaUsbReplayTransport(QByteArray incoming, QObject *parent)
    : FpgaUsbTransport(parent), incoming_(std::move(incoming))
{
    diagnostic_.detail = QStringLiteral("offline replay");
    diagnostic_.fields.insert(QStringLiteral("mode"), QStringLiteral("replay"));
}

bool FpgaUsbReplayTransport::open(const QString &locator)
{
    Q_UNUSED(locator);
    open_ = true;
    diagnostic_.state = FpgaUsbTransportState::Open;
    diagnostic_.detail = QStringLiteral("offline replay open");
    publishState(diagnostic_.state);
    return true;
}

void FpgaUsbReplayTransport::close()
{
    open_ = false;
    diagnostic_.state = FpgaUsbTransportState::Offline;
    publishState(diagnostic_.state);
}

bool FpgaUsbReplayTransport::isOpen() const
{
    return open_;
}

qint64 FpgaUsbReplayTransport::read(QByteArray &destination, qint64 maxBytes)
{
    if (!open_ || maxBytes <= 0)
        return open_ ? 0 : -1;
    const qint64 count = std::min<qint64>(maxBytes, incoming_.size());
    destination = incoming_.left(count);
    incoming_.remove(0, count);
    diagnostic_.bytesRead += static_cast<quint64>(count);
    if (count > 0)
        emit bytesReceived(destination);
    return count;
}

qint64 FpgaUsbReplayTransport::write(const QByteArray &source)
{
    if (!open_)
        return -1;
    if (source.size() % 4 != 0) {
        const QString message = QStringLiteral("USB bulk write must be 4-byte aligned (got %1 bytes)")
                                     .arg(source.size());
        publishError(message);
        return -1;
    }
    written_.append(source);
    diagnostic_.bytesWritten += static_cast<quint64>(source.size());
    return source.size();
}

FpgaUsbDiagnostic FpgaUsbReplayTransport::diagnostic() const
{
    return diagnostic_;
}

void FpgaUsbReplayTransport::appendIncoming(const QByteArray &bytes)
{
    incoming_.append(bytes);
}

QByteArray FpgaUsbReplayTransport::writtenBytes() const
{
    return written_;
}

std::unique_ptr<FpgaUsbTransport> makeFpgaUsbHardwareTransport(QObject *parent)
{
    return makeFpgaUsbHardwareTransport(QStringLiteral("auto"), parent);
}

namespace
{
class AutoUsbTransport final : public FpgaUsbTransport
{
public:
    explicit AutoUsbTransport(QObject *parent) : FpgaUsbTransport(parent) {}
    bool open(const QString &locator) override
    {
        close();
        QString path = locator;
        const auto discovery = discoverDevices();
        const auto devices = discovery.value("devices").toArray();
        if (path.isEmpty() && (devices.size() > 1 || !discovery.value("error").toString().isEmpty())) {
            discoveryFailure_.state = FpgaUsbTransportState::Error;
            discoveryFailure_.detail = discovery.value("error").toString();
            if (discoveryFailure_.detail.isEmpty()) discoveryFailure_.detail = QStringLiteral("Multiple GP01 devices found; select a USB device from the list.");
            publishState(discoveryFailure_.state); publishError(discoveryFailure_.detail); return false;
        }
        if (path.isEmpty() && devices.size() == 1) path = devices.first().toObject().value("locator").toString();
        for (const auto &value : devices) {
            const auto device = value.toObject();
            if (path.isEmpty() || device.value("locator").toString().compare(path, Qt::CaseInsensitive) != 0) continue;
            const auto backend = device.value("backend").toString();
            if (backend != "cypress" && backend != "winusb") continue;
            auto transport = makeFpgaUsbHardwareTransport(backend);
            const bool opened = transport->open(path);
            adopt(std::move(transport));
            if (!opened) publishError(diagnostic().detail);
            return opened;
        }
        auto cypress = std::make_unique<FpgaCyApiTransport>();
        if (cypress->diagnostic().hardwareBackendAvailable)
        {
            if (cypress->open(path)) { adopt(std::move(cypress)); return true; }
            const auto d = cypress->diagnostic();
            // A matched/ambiguous Cypress device must not silently fall through
            // to another driver or device after identity/endpoint failure.
            if (!d.fields.value(QStringLiteral("locators")).toStringList().isEmpty()
                || d.detail.contains(QStringLiteral("diagnostic")) || d.detail.contains(QStringLiteral("endpoint")))
            { adopt(std::move(cypress)); publishError(d.detail); return false; }
        }
        const QString cypressDetail = cypress->diagnostic().detail;
        auto winusb = std::make_unique<FpgaUsbHardwareTransport>();
        const bool opened = winusb->open(path);
        adopt(std::move(winusb));
        cypressDetail_ = cypressDetail;
        if (!opened) publishError(diagnostic().detail);
        return opened;
    }
    void close() override
    {
        if (active_) active_->close();
        active_.reset();
        cypressDetail_.clear();
        discoveryFailure_ = {};
        publishState(FpgaUsbTransportState::Offline);
    }
    bool isOpen() const override { return active_ && active_->isOpen(); }
    bool supportsInputReadyNotification() const override
    { return active_ && active_->supportsInputReadyNotification(); }
    void waitForInput(int milliseconds) override
    { if (active_) active_->waitForInput(milliseconds); }
    qint64 read(QByteArray &destination, qint64 maxBytes) override
    { if (!active_) { destination.clear(); return -1; } return active_->read(destination,maxBytes); }
    qint64 write(const QByteArray &source) override { return active_ ? active_->write(source) : -1; }
    bool readDiagnostic(quint8 request, QByteArray &response) override
    { if (!active_) { response.clear(); return false; } return active_->readDiagnostic(request,response); }
    FpgaUsbDiagnostic diagnostic() const override
    {
        auto d = active_ ? active_->diagnostic() : discoveryFailure_;
        if (!cypressDetail_.isEmpty()) d.fields.insert(QStringLiteral("cypress_status"),cypressDetail_);
        return d;
    }
private:
    void adopt(std::unique_ptr<FpgaUsbTransport> transport)
    {
        active_ = std::move(transport);
        connect(active_.get(), &FpgaUsbTransport::inputReady, this, &FpgaUsbTransport::inputReady);
        connect(active_.get(), &FpgaUsbTransport::stateChanged, this, &FpgaUsbTransport::stateChanged);
        connect(active_.get(), &FpgaUsbTransport::errorOccurred, this, &FpgaUsbTransport::errorOccurred);
        connect(active_.get(), &FpgaUsbTransport::bytesReceived, this, &FpgaUsbTransport::bytesReceived);
        publishState(active_->diagnostic().state);
    }
    std::unique_ptr<FpgaUsbTransport> active_;
    QString cypressDetail_;
    FpgaUsbDiagnostic discoveryFailure_;
};
class UnavailableUsbTransport final : public FpgaUsbTransport
{
public:
    UnavailableUsbTransport(QString name, QObject *parent) : FpgaUsbTransport(parent), name_(std::move(name)) {}
    bool open(const QString &) override { publishError(diagnostic().detail); publishState(FpgaUsbTransportState::Error); return false; }
    void close() override {}
    bool isOpen() const override { return false; }
    qint64 read(QByteArray &b,qint64) override { b.clear(); return -1; }
    qint64 write(const QByteArray &) override { return -1; }
    FpgaUsbDiagnostic diagnostic() const override
    { FpgaUsbDiagnostic d; d.state=FpgaUsbTransportState::Error; d.detail=QStringLiteral("Unknown FPGA USB backend: %1 (expected auto/cypress/winusb)").arg(name_); return d; }
private:
    QString name_;
};
}
std::unique_ptr<FpgaUsbTransport> makeFpgaUsbHardwareTransport(const QString &backend, QObject *parent)
{
    const QString name = backend.trimmed().toLower();
    if (name.isEmpty() || name == QStringLiteral("auto")) return std::make_unique<AutoUsbTransport>(parent);
    if (name == QStringLiteral("cypress")) return std::make_unique<FpgaCyApiTransport>(parent);
    if (name == QStringLiteral("winusb")) return std::make_unique<FpgaUsbHardwareTransport>(parent);
    if (name == QStringLiteral("simulator"))
        return makeFpgaUsbSimulator(parent, FpgaSimulatorStartup::Idle, FpgaSimulatorFirmware::SkySimulation);
    return std::make_unique<UnavailableUsbTransport>(backend,parent);
}

std::unique_ptr<FpgaUsbTransport> makeFpgaUsbReplayTransport(const QByteArray &incoming,
                                                              QObject *parent)
{
    return std::make_unique<FpgaUsbReplayTransport>(incoming, parent);
}

}  // namespace VaporView::Ground::Devices
