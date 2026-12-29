#include "ground/gateway/GatewayListener.h"
#include "ground/gateway/GatewayIdentity.h"
#include "FpgaTelemetry.h"
#include "TelemetryCodec.h"

#include <QDateTime>
#include <QFile>
#include <QHttpServer>
#include <QHttpServerConfiguration>
#include <QHttpServerWebSocketUpgradeResponse>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QResource>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QUuid>
#include <QWebSocket>

#include <algorithm>
#include <cmath>
#include <utility>

static void initializeGatewayWebResources()
{
    static const bool initialized = [] {
        Q_INIT_RESOURCE(gateway_web);
        return true;
    }();
    Q_UNUSED(initialized);
}

namespace VaporView::Ground::Gateway
{
namespace
{
using HttpStatus = QHttpServerResponse::StatusCode;
using Method = QHttpServerRequest::Method;
constexpr auto kStreamPath = "/api/v1/stream";
constexpr qsizetype kQueuedBytes = 256 * 1024;
constexpr int kMaxSubscribers = 16;
constexpr int kSensorPublishIntervalMs = 250;
constexpr int kMaxCommands = 4096;
constexpr qint64 kRetentionMs = 24 * 60 * 60 * 1000;
constexpr qint64 kMaxCommandLifetimeMs = 5 * 60 * 1000;

QHttpServerResponse withoutCaching(QHttpServerResponse response)
{
    auto headers = response.headers();
    headers.append(QHttpHeaders::WellKnownHeader::CacheControl, "no-store");
    response.setHeaders(std::move(headers));
    return response;
}

QHttpServerResponse jsonResponse(const QJsonObject& body, HttpStatus status = HttpStatus::Ok)
{
    return withoutCaching(QHttpServerResponse(body, status));
}

QHttpServerResponse errorResponse(const QString& error, HttpStatus status)
{
    return jsonResponse({{"error", error}}, status);
}

QHttpServerResponse webResource(const char *path, const char *mimeType)
{
    QFile file(QString::fromLatin1(path));
    if (!file.open(QIODevice::ReadOnly)) return errorResponse("resource-unavailable", HttpStatus::NotFound);
    return withoutCaching(QHttpServerResponse(mimeType, file.readAll()));
}

bool fromSameOrigin(const QHttpServerRequest& request)
{
    const auto origins = request.headers().values(QHttpHeaders::WellKnownHeader::Origin);
    if (origins.isEmpty()) return true;
    if (origins.size() != 1) return false;

    const auto hosts = request.headers().values(QHttpHeaders::WellKnownHeader::Host);
    if (hosts.size() != 1 || hosts.first().size() > 261) return false;
    static const QRegularExpression authorityPattern(
        QStringLiteral(R"(\A(?:[A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+\])(?::[0-9]{1,5})?\z)"));
    if (!authorityPattern.match(QString::fromLatin1(hosts.first())).hasMatch()) return false;

    auto origin = QUrl::fromEncoded("https://" + hosts.first(), QUrl::StrictMode);
    if (!origin.isValid() || origin.host().isEmpty()) return false;
    if (origin.port() == 443) origin.setPort(-1);
    return origins.first().compare(origin.toEncoded(), Qt::CaseInsensitive) == 0;
}

QJsonObject frameFields(const TelemetryFrame& frame)
{
    return {{"frameSequence", frame.seq}, {"timeUs", QString::number(frame.time_us)}};
}

QJsonObject statusFields(const TelemetryStatus& status)
{
    QJsonArray devices;
    for (const auto& device : status.devices)
    {
        if (!isGatewayDevice(device.device_id)) continue;
        devices.append(QJsonObject{
            {"device", static_cast<int>(device.device_id)}, {"state", static_cast<int>(device.state)},
            {"errorCode", device.error_code}, {"receivedCount", qint64(device.rx_count)},
            {"errorCount", qint64(device.error_count)}, {"lastDataTimeUs", QString::number(device.last_data_time_us)}});
    }
    return {{"recordingState", status.recording_state}, {"sessionName", status.session_name}, {"devices", devices}};
}

QJsonValue finiteValue(double value)
{
    return std::isfinite(value) ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
}

QJsonObject sensorFields(const TelemetryBasic& basic)
{
    const auto reading = [&basic](TelemetryBasicValidityFlag flag, double value) {
        return (basic.validity_flags & flag) != 0 ? finiteValue(value) : QJsonValue(QJsonValue::Null);
    };
    const bool positionValid = (basic.validity_flags & BasicHasPosition) != 0 &&
        std::isfinite(basic.latitude_deg) && std::abs(basic.latitude_deg) <= 90.0 &&
        std::isfinite(basic.longitude_deg) && std::abs(basic.longitude_deg) <= 180.0 &&
        std::isfinite(basic.height_m);
    const auto position = [positionValid](double value) {
        return positionValid ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
    };
    return {{"hostTimeUs", QString::number(basic.host_time_us)},
            {"temperatureC", reading(BasicHasTemperature, basic.temperature_c)},
            {"humidityPercent", reading(BasicHasHumidity, basic.humidity_percent)},
            {"pressureHpa", reading(BasicHasPressure, basic.pressure_hpa)},
            {"latitudeDeg", position(basic.latitude_deg)}, {"longitudeDeg", position(basic.longitude_deg)},
            {"heightM", position(basic.height_m)},
            {"ecefX", reading(BasicHasEcef, basic.ecef_x_m)}, {"ecefY", reading(BasicHasEcef, basic.ecef_y_m)},
            {"ecefZ", reading(BasicHasEcef, basic.ecef_z_m)}, {"satellites", reading(BasicHasGnssQuality, basic.gnss_satellites)},
            {"horizontalAccuracyM", reading(BasicHasGnssQuality, basic.hacc_m)},
            {"verticalAccuracyM", reading(BasicHasGnssQuality, basic.vacc_m)}};
}

QByteArray readPem(const QString& path)
{
    constexpr auto maxPemBytes = 256 * 1024;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxPemBytes) return {};
    return file.read(maxPemBytes);
}
}  // namespace

bool isDesktopTarget(const QString& key)
{
    static const QSet<QString> targets{"epsilon", "ptb", "hc2a", "tec-in-situ", "wave", "bmp390", "sht45", "motion"};
    return targets.contains(key);
}

bool isGatewayDevice(SkyDeviceId id)
{
    return id == SkyDeviceId::Epsilon || id == SkyDeviceId::Ptb || id == SkyDeviceId::Hc2a ||
        id == SkyDeviceId::WaveTcp || id == SkyDeviceId::Fpga || id == SkyDeviceId::Bmp390 ||
        id == SkyDeviceId::Sht45 || id == SkyDeviceId::Tec103InSitu;
}

bool isListenerFpgaCommand(int commandId)
{
    return commandId == int(CommandId::ConnectDevice) || commandId == int(CommandId::DisconnectDevice);
}

bool isListenerCommand(int commandId)
{
    return commandId == int(CommandId::RequestStatus) || commandId == int(CommandId::StartRecording) ||
        commandId == int(CommandId::StopRecording) || isListenerFpgaCommand(commandId);
}

bool GatewayListenerConfig::operator==(const GatewayListenerConfig& other) const
{
    return enabled == other.enabled && address == other.address && port == other.port &&
        certificateFile == other.certificateFile && privateKeyFile == other.privateKeyFile;
}

QString GatewayListenerConfig::validationError() const
{
    if (QHostAddress(address).isNull()) return QStringLiteral("请输入有效的监听 IP 地址");
    if (certificateFile.isEmpty() != privateKeyFile.isEmpty()) return QStringLiteral("自定义证书需要同时选择证书链和私钥，两项留空使用随包证书");
    return {};
}

void GatewayListenerIngress::enqueue(const TelemetryFrame& frame)
{
    if (frame.type != MsgType::TelemetryBasic && frame.type != MsgType::TelemetryStatus &&
        frame.type != MsgType::WaveformFeature && frame.type != MsgType::FpgaCycleFeature &&
        frame.type != MsgType::WaveformDownsampled && frame.type != MsgType::FpgaWaveformPreview &&
        frame.type != MsgType::InternalEnvironment && frame.type != MsgType::FpgaSensor) return;
    const auto size = frame.payload.size() + 64;
    QMutexLocker lock(&mutex);
    if (frame.type == MsgType::TelemetryBasic)
    {
        if (connected && size <= kQueuedBytes) latestBasic = frame;
        return;
    }
    if (frames.size() >= 256 || size + bytes > kQueuedBytes)
    {
        ++dropped;
        return;
    }
    frames.append(frame);
    bytes += size;
}

void GatewayListenerIngress::setConnected(bool open)
{
    QMutexLocker lock(&mutex);
    connected = open;
    ++linkRevision;
    frames.clear();
    latestBasic.reset();
    bytes = 0;
}

GatewayListener::GatewayListener(const GatewayListenerConfig& config, QString deviceId,
                                 std::shared_ptr<GatewayListenerIngress> ingress, Dispatch dispatch)
    : config_(config), deviceId_(std::move(deviceId)),
      ingress_(std::move(ingress)), dispatch_(std::move(dispatch)),
      streamId_(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    timer_.setInterval(40);
    connect(&timer_, &QTimer::timeout, this, &GatewayListener::drain);
}

GatewayListener::~GatewayListener()
{
    for (auto *socket : subscribers_.keys())
    {
        disconnect(socket, nullptr, this, nullptr);
        socket->abort();
    }
}

QString GatewayListener::start()
{
    const auto invalid = config_.validationError();
    if (!invalid.isEmpty()) return invalid;
    if (deviceId_.isEmpty() || deviceId_.size() > 128)
        return QStringLiteral("请输入 1 至 128 个字符的设备标识");
    if (!QSslSocket::supportsSsl()) return QStringLiteral("Qt TLS 后端不可用");
    const auto dir = gatewayCertificateDirectory();
    const auto certFile = config_.certificateFile.isEmpty() ? dir.filePath("gateway.crt") : config_.certificateFile;
    const auto keyFile = config_.privateKeyFile.isEmpty() ? dir.filePath("gateway.key") : config_.privateKeyFile;
    const auto certificates = QSslCertificate::fromData(readPem(certFile), QSsl::Pem);
    if (certificates.isEmpty()) return QStringLiteral("无法读取 TLS 证书链：") + certFile;
    const auto keyData = readPem(keyFile);
    QSslKey key(keyData, QSsl::Rsa);
    if (key.isNull()) key = QSslKey(keyData, QSsl::Ec);
    if (key.isNull()) return QStringLiteral("无法读取 PEM 私钥：") + keyFile;
    const auto now = QDateTime::currentDateTimeUtc();
    if (certificates.first().effectiveDate() > now || certificates.first().expiryDate() <= now)
        return QStringLiteral("TLS 证书不在有效期内");

    auto tls = QSslConfiguration::defaultConfiguration();
    tls.setLocalCertificateChain(certificates);
    tls.setPrivateKey(key);
    tls.setProtocol(QSsl::TlsV1_2OrLater);
    tls.setPeerVerifyMode(QSslSocket::VerifyNone);
    tls.setAllowedNextProtocols({});
    auto listener = std::make_unique<QSslServer>();
    listener->setSslConfiguration(tls);
    listener->setHandshakeTimeout(5000);
    listener->setProxy(QNetworkProxy::NoProxy);
    connect(listener.get(), &QSslServer::startedEncryptionHandshake, this, [this](QSslSocket *socket) {
        // The HTTP-to-WebSocket handoff can disconnect signals on the socket.
        tlsConnections_.removeIf([](const auto& connection) { return connection.isNull(); });
        tlsConnections_.append(socket);
    });

    initializeGatewayWebResources();
    server_ = std::make_unique<QHttpServer>();
    QHttpServerConfiguration limits;
    limits.setKeepAliveTimeout(std::chrono::seconds(15));
    limits.setRateLimitPerSecond(20);
    server_->setConfiguration(limits);
    server_->route("/", Method::Get, [] {
        return webResource(":/gateway-web/index.html", "text/html; charset=utf-8");
    });
    server_->route("/app.js", Method::Get, [] {
        return webResource(":/gateway-web/app.js", "text/javascript; charset=utf-8");
    });
    server_->route("/dashboard.js", Method::Get, [] {
        return webResource(":/gateway-web/dashboard.js", "text/javascript; charset=utf-8");
    });
    server_->route("/style.css", Method::Get, [] {
        return webResource(":/gateway-web/style.css", "text/css; charset=utf-8");
    });
    server_->route("/api/v1/operations", Method::Get, [this](const QHttpServerRequest& request) {
        const bool payload = request.query().queryItemValue("payload") == QLatin1String("1");
        auto snapshot = forwardingSnapshot ? forwardingSnapshot(payload) : QJsonObject{};
        {
            QMutexLocker lock(&ingress_->mutex);
            snapshot.insert("controls", ingress_->desktopControls);
        }
        return jsonResponse(snapshot);
    });
    server_->route("/api/v1/status", Method::Get, [this] {
        auto status = statusMessage();
        status.insert("streamId", streamId_);
        status.insert("ingressDropped", QString::number(dropped_));
        status.insert("slowSubscribersDisconnected", QString::number(slowSubscribersDisconnected_));
        return jsonResponse(status);
    });
    server_->route("/api/v1/measurements/latest", Method::Get, [this] {
        return jsonResponse({{"deviceId", deviceId_}, {"linkConnected", connected_}, {"measurement",
            measurement_.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(measurement_)}});
    });
    server_->route("/api/v1/commands", Method::Post, [this](const QHttpServerRequest& request) {
        return submit(request);
    });
    server_->route("/api/v1/commands/<arg>", Method::Get, [this](const QString& id) {
        const auto it = commands_.constFind(id);
        if (it == commands_.cend()) return errorResponse("command-not-found", HttpStatus::NotFound);
        return jsonResponse(it->result);
    });
    server_->addWebSocketUpgradeVerifier(this, [this](const QHttpServerRequest& request) {
        using Upgrade = QHttpServerWebSocketUpgradeResponse;
        if (request.url().path() != QLatin1String(kStreamPath)) return Upgrade::deny(404, "Unknown path");
        if (!fromSameOrigin(request)) return Upgrade::deny(403, "Forbidden origin");
        if (subscribers_.size() >= kMaxSubscribers) return Upgrade::deny(503, "Subscription limit reached");
        return Upgrade::accept();
    });
    connect(server_.get(), &QHttpServer::newWebSocketConnection, this, &GatewayListener::acceptSubscriber);
    if (!listener->listen(QHostAddress(config_.address), config_.port))
        return QStringLiteral("HTTPS 监听失败：") + listener->errorString();
    if (!server_->bind(listener.get())) return QStringLiteral("无法绑定 HTTPS 服务");
    port_ = listener.release()->serverPort();
    drain();
    timer_.start();
    return {};
}

QHttpServerResponse GatewayListener::submit(const QHttpServerRequest& request)
{
    if (!fromSameOrigin(request)) return errorResponse("forbidden-origin", HttpStatus::Forbidden);
    if (request.body().size() > 2048) return errorResponse("body-too-large", HttpStatus::PayloadTooLarge);
    const auto body = QJsonDocument::fromJson(request.body()).object();
    const QString id = body.value("id").toString();
    const int command = body.value("commandId").toInt(-1);
    const QString expires = body.value("expiresAt").toString();
    const auto expiryDate = QDateTime::fromString(expires, Qt::ISODateWithMs);
    static const QRegularExpression idPattern(QStringLiteral("\\A[A-Za-z0-9_-]{1,64}\\z"));
    const bool targeted = body.contains("targetDevice");
    const QString target = body.value("targetDevice").toString();
    if (targeted && (!isListenerFpgaCommand(command) || target.isEmpty() || target.size() > 32))
        return errorResponse("invalid-command", HttpStatus::BadRequest);
    if (body.size() != (targeted ? 4 : 3) || !idPattern.match(id).hasMatch() || command < 0 || command > 65535 ||
        !expires.endsWith(QLatin1Char('Z')) || !expiryDate.isValid())
        return errorResponse("invalid-command", HttpStatus::BadRequest);
    if (!isListenerCommand(command) || (targeted && !isDesktopTarget(target))) return errorResponse("forbidden", HttpStatus::Forbidden);

    const auto expiry = expiryDate.toMSecsSinceEpoch();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const auto existing = commands_.constFind(id);
    if (existing != commands_.cend())
    {
        if (existing->commandId != command || existing->expiresAt != expiry || existing->result.value("targetDevice").toString() != target)
            return errorResponse("command-id-conflict", HttpStatus::Conflict);
        return jsonResponse(existing->result, existing->result.value("status") == QLatin1String("accepted")
            ? HttpStatus::Accepted : HttpStatus::Ok);
    }
    if (expiry <= now || expiry > now + kMaxCommandLifetimeMs)
        return errorResponse("expired-or-expiry-out-of-range", HttpStatus::BadRequest);
    for (auto it = commands_.begin(); it != commands_.end();)
    {
        if (it->expiresAt + kRetentionMs < now) it = commands_.erase(it);
        else ++it;
    }
    if (commands_.size() >= kMaxCommands)
        return errorResponse("command-capacity", HttpStatus::ServiceUnavailable);
    QJsonObject result{{"id", id}, {"deviceId", deviceId_}, {"skyCommandId", command}, {"status", "accepted"}};
    if (targeted) result.insert("targetDevice", target);
    commands_.insert(id, {command, expiry, result});
    dispatch_(body);
    return jsonResponse(result, HttpStatus::Accepted);
}

void GatewayListener::complete(QJsonObject result)
{
    const auto it = commands_.find(result.value("id").toString());
    if (it == commands_.end()) return;
    result.insert("deviceId", deviceId_);
    result.insert("skyCommandId", it->commandId);
    if (it->result.contains("targetDevice")) result.insert("targetDevice", it->result.value("targetDevice"));
    it->result = std::move(result);
}

void GatewayListener::acceptSubscriber()
{
    auto socket = server_->nextPendingWebSocketConnection();
    if (!socket) return;
    auto *client = socket.release();
    client->setParent(this);
    client->setMaxAllowedIncomingFrameSize(1024);
    client->setMaxAllowedIncomingMessageSize(1024);
    const auto transport = std::find_if(tlsConnections_.cbegin(), tlsConnections_.cend(), [client](const auto& tls) {
        return tls && tls->peerPort() == client->peerPort() && tls->peerAddress() == client->peerAddress() &&
            tls->localAddress() == client->localAddress();
    });
    if (transport == tlsConnections_.cend())
    {
        client->abort();
        client->deleteLater();
        return;
    }
    // Keep kernel buffering comparable to the application budget when a subscriber stops reading.
    (*transport)->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, kQueuedBytes);
    subscribers_.insert(client, *transport);
    connect(client, &QWebSocket::disconnected, this, [this, client] {
        subscribers_.remove(client);
        client->deleteLater();
    });
    connect(client, &QWebSocket::textMessageReceived, this, [client] { client->abort(); });
    connect(client, &QWebSocket::binaryMessageReceived, this, [client] { client->abort(); });
    auto snapshot = statusMessage();
    snapshot.insert("streamId", streamId_);
    snapshot.insert("sequence", QString::number(eventSequence_));
    snapshot.insert("ingressDropped", QString::number(dropped_));
    snapshot.insert("snapshot", true);
    send(client, QString::fromUtf8(QJsonDocument(snapshot).toJson(QJsonDocument::Compact)));
}

QJsonObject GatewayListener::statusMessage() const
{
    auto message = status_;
    message.insert("kind", "status");
    message.insert("deviceId", deviceId_);
    message.insert("linkConnected", connected_);
    message.insert("telemetryAvailable", !status_.isEmpty());
    message.insert("sensors", sensors_);
    return message;
}

void GatewayListener::publish(QJsonObject& message)
{
    message.insert("deviceId", deviceId_);
    message.insert("streamId", streamId_);
    message.insert("sequence", QString::number(++eventSequence_));
    message.insert("ingressDropped", QString::number(dropped_));
    if (subscribers_.isEmpty()) return;
    const auto encoded = QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact));
    for (auto *socket : subscribers_.keys()) send(socket, encoded);
}

void GatewayListener::send(QWebSocket *socket, const QString& message)
{
    const auto transport = subscribers_.value(socket);
    // QWebSocket::bytesToWrite() counts plaintext only for a TLS socket.
    if (transport && socket->bytesToWrite() + transport->encryptedBytesToWrite() +
        4 * message.size() + 32 > kQueuedBytes)
    {
        ++slowSubscribersDisconnected_;
        socket->abort();
        return;
    }
    if (socket->sendTextMessage(message) < 0) socket->abort();
}

void GatewayListener::drain()
{
    QList<TelemetryFrame> frames;
    std::optional<TelemetryFrame> basicFrame;
    bool linkChanged;
    {
        QMutexLocker lock(&ingress_->mutex);
        frames.swap(ingress_->frames);
        ingress_->bytes = 0;
        dropped_ = ingress_->dropped;
        linkChanged = linkRevision_ != ingress_->linkRevision;
        linkRevision_ = ingress_->linkRevision;
        connected_ = ingress_->connected;
        if (linkChanged || !sensorPublishTime_.isValid() || sensorPublishTime_.hasExpired(kSensorPublishIntervalMs))
            basicFrame.swap(ingress_->latestBasic);
    }
    if (linkChanged)
    {
        status_ = {};
        measurement_ = {};
        sensors_ = QJsonValue(QJsonValue::Null);
        sensorPublishTime_.invalidate();
        auto message = statusMessage();
        publish(message);
    }
    if (basicFrame)
    {
        TelemetryBasic basic;
        if (TelemetryCodec::parseBasicTelemetry(basicFrame->payload, basic))
        {
            sensors_ = sensorFields(basic);
            auto message = frameFields(*basicFrame);
            message.insert("kind", "sensors");
            message.insert("sensors", sensors_);
            publish(message);
            sensorPublishTime_.start();
        }
    }
    for (const auto& frame : frames)
    {
        if (frame.type == MsgType::TelemetryStatus)
        {
            TelemetryStatus status;
            if (!TelemetryCodec::parseTelemetryStatus(frame.payload, status)) continue;
            status_ = frameFields(frame);
            const auto fields = statusFields(status);
            for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) status_.insert(it.key(), it.value());
            auto message = statusMessage();
            publish(message);
        }
        else if (frame.type == MsgType::FpgaWaveformPreview || frame.type == MsgType::WaveformDownsampled)
        {
            if (!connected_ || subscribers_.isEmpty()) continue;
            auto message = frameFields(frame);
            message.insert("kind", "waveform");
            if (frame.type == MsgType::FpgaWaveformPreview)
            {
                FpgaWave::CompletedStream wave;
                if (!FpgaRemote::parseWaveformPreview(frame.payload, wave) ||
                    (wave.source != 0x20 && wave.source != 0x30)) continue;
                message.insert("source", "fpga");
                message.insert("channel", wave.source);
                message.insert("cycleId", qint64(wave.cycleId));
                message.insert("stride", qint64(wave.previewStride));
                message.insert("xStart", 0);
                message.insert("xStep", qint64(wave.previewStride));
                message.insert("valid", wave.complete && !wave.partial && !wave.overflow && !wave.continuityError);
                // Keep the preview's signed ADC words and per-point IQ/harmonic availability.
                message.insert("points", FpgaRemote::waveformPreviewPoints(wave));
                message.insert("intervalMs", wave.previewIntervalMs);
            }
            else
            {
                DownsampledWaveform wave;
                if (!TelemetryCodec::parseDownsampledWaveform(frame.payload, wave)) continue;
                const qsizetype step = qMax<qsizetype>(1, (wave.samples.size() + 511) / 512);
                QJsonArray samples;
                for (qsizetype i = 0; i < wave.samples.size(); i += step) samples.append(finiteValue(wave.samples[i]));
                message.insert("source", "tcp");
                message.insert("channel", wave.channel_id);
                message.insert("xStart", finiteValue(wave.x_start));
                message.insert("xStep", finiteValue(double(wave.x_step) * step));
                message.insert("valid", !samples.isEmpty());
                message.insert("points", samples);
            }
            publish(message);
        }
        else if (frame.type == MsgType::InternalEnvironment || frame.type == MsgType::FpgaSensor)
        {
            if (!connected_ || subscribers_.isEmpty()) continue;
            FpgaSensor::Reading sensor;
            if (!FpgaRemote::parseSensor(frame.payload, sensor)) continue;
            const bool bmp = sensor.source == 0x43 && sensor.kind == FpgaSensor::SensorKind::Bmp390;
            const bool sht = sensor.source == 0x44 && sensor.kind == FpgaSensor::SensorKind::Sht45;
            if (!bmp && !sht) continue;
            const auto& quality = sensor.validity;
            const auto value = [&](const std::optional<double>& reading, double divisor = 1.0) {
                return reading && quality.structure && quality.crc && quality.deviceOnline && quality.measurement
                    ? finiteValue(*reading / divisor) : QJsonValue(QJsonValue::Null);
            };
            auto message = frameFields(frame);
            message.insert("kind", "internalEnvironment");
            message.insert("device", bmp ? "BMP390" : "SHT45");
            message.insert("temperatureC", value(sensor.temperatureC));
            message.insert("humidityPercent", value(sensor.humidityPct));
            message.insert("pressureHpa", value(sensor.pressurePa, 100));
            publish(message);
        }
        else if (frame.type == MsgType::WaveformFeature)
        {
            WaveformFeature feature;
            if (!TelemetryCodec::parseWaveformFeature(frame.payload, feature)) continue;
            measurement_ = frameFields(frame);
            measurement_.insert("kind", "measurement");
            measurement_.insert("source", "waveform-feature");
            measurement_.insert("channel", feature.channel_id);
            const bool valid = feature.quality_flags == 0 && std::isfinite(feature.peak);
            measurement_.insert("valid", valid);
            measurement_.insert("value", valid ? QJsonValue(double(feature.peak)) : QJsonValue(QJsonValue::Null));
            measurement_.insert("unit", "native");
            measurement_.insert("qualityFlags", qint64(feature.quality_flags));
            measurement_.insert("peakIndex", finiteValue(feature.peak_index));
            measurement_.insert("mean", finiteValue(feature.mean));
            measurement_.insert("rms", finiteValue(feature.rms));
            publish(measurement_);
        }
        else
        {
            quint64 hostTimeUs = 0;
            FpgaWave::CompletedStream stream;
            if (!FpgaRemote::parseCycleFeature(frame.payload, hostTimeUs, stream) ||
                stream.source != 0x30 || !stream.normalizedFeature)
                continue;
            const auto& feature = *stream.normalizedFeature;
            measurement_ = frameFields(frame);
            measurement_.insert("kind", "measurement");
            measurement_.insert("source", "fpga-cycle-feature");
            measurement_.insert("channel", stream.source);
            measurement_.insert("hostTimeUs", QString::number(hostTimeUs));
            measurement_.insert("cycleId", qint64(stream.cycleId));
            measurement_.insert("validPoints", qint64(feature.validPoints));
            const bool valid = feature.validPoints > 0 && std::isfinite(feature.peak);
            measurement_.insert("valid", valid);
            measurement_.insert("value", valid ? QJsonValue(feature.peak) : QJsonValue(QJsonValue::Null));
            measurement_.insert("unit", "native");
            measurement_.insert("qualityFlags", qint64(feature.quality));
            measurement_.insert("peakIndex", feature.peakIndex);
            measurement_.insert("mean", finiteValue(feature.mean));
            measurement_.insert("rms", finiteValue(feature.rms));
            publish(measurement_);
        }
    }
}

}  // namespace VaporView::Ground::Gateway
