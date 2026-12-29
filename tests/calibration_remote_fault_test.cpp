#include "test_settings_sandbox.h"
#include "IndependentCalibrationFixture.h"
#include "SkyConfig.h"
#include "ground/devices/GroundTelemetryService.h"
#include "ground/devices/RemoteSkyController.h"
#include "ground/calibration/RecordedConcentrations.h"
#include "shared/session/CalibrationRuntime.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QTcpServer>
#include <QThread>
#include <stdexcept>

using namespace IndependentCalibrationTest;
namespace {
void require(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
struct SkyProcess : QProcess {
    ~SkyProcess() {if(state()!=NotRunning){kill();waitForFinished(5000);}}
};
template<class Predicate> bool waitFor(Predicate predicate,SkyProcess& sky,int timeout=8000) {
    QElapsedTimer timer;timer.start();
    while(timer.elapsed()<timeout) {
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        if(predicate())return true;
        if(sky.state()==QProcess::NotRunning)break;
        QThread::msleep(1);
    }
    return predicate();
}
void exercise() {
    Rig ground;const auto file=ground.complete();QString error;
    ground.service->selectFile(file.filename);ground.service->synchronize();
    QJsonObject full;require(ground.service->prepare(full,&error),qPrintable(error));
    QJsonObject second;require(!ground.service->prepare(second,&error),"prepared-only Ground lock rejects another Session");
    auto remote=full;remote.remove("vcal_document");
    QTemporaryDir root;require(root.isValid(),"isolated Sky installation");
    const auto configPath=root.filePath(QStringLiteral("中文天空配置.json"));
    require(SkyConfig::defaults().saveToFile(configPath,&error),qPrintable(error));
    QTcpServer reservation;require(reservation.listen(QHostAddress::LocalHost,0),"reserve local port");
    const auto port=reservation.serverPort();reservation.close();
    SkyProcess sky;
    sky.setProgram(QCoreApplication::applicationDirPath()+"/VaporViewSkyCore.exe");
    sky.setArguments({"--fpga-simulate-data","--sky-config",configPath,"--telemetry-transport","tcp",
        "--telemetry-host","127.0.0.1","--telemetry-tcp-port",QString::number(port),"--sky-wave-port","9","--no-ipc"});
    sky.setProcessChannelMode(QProcess::MergedChannels);
    QByteArray output;
    QObject::connect(&sky,&QProcess::readyRead,[&]{output+=sky.readAll();if(output.size()>65536)output=output.right(65536);});
    Ground::Devices::RemoteSkyController controller;QHash<quint16,CommandAck> acks;bool discardAck=false;
    TelemetryStatus status;
    bool fpgaReady = false;
    QObject::connect(&controller,&Ground::Devices::RemoteSkyController::commandAckReceived,
        [&](const CommandAck& ack){if(!discardAck)acks.insert(ack.command_seq,ack);});
    QObject::connect(&controller,&Ground::Devices::RemoteSkyController::statusUpdated,[&](const TelemetryStatus& value){status=value;});
    QObject::connect(&controller,&Ground::Devices::RemoteSkyController::fpgaStatusUpdated,
        [&](const QJsonObject& value){fpgaReady=value.value(QStringLiteral("ready")).toBool();});
    auto launch=[&]{sky.start();require(sky.waitForStarted(5000),"launch independent SkyCore process");};
    auto connect=[&]{require(waitFor([&]{if(!controller.isOpen())controller.openTcp("127.0.0.1",port);return controller.isOpen();},sky),"TCP telemetry connects");};
    CommandAck lastAck;
    auto command=[&](CommandId id,const QJsonObject& snapshot=QJsonObject{}) {
        const auto seq=controller.sendCommand(id,snapshot.isEmpty()?QByteArray{}:QJsonDocument(snapshot).toJson(QJsonDocument::Compact));
        require(waitFor([&]{return acks.contains(seq);},sky),"command receives ACK");lastAck=acks.take(seq);return lastAck.error_code;
    };
    const auto base=root.filePath("simulated_sessions");const auto lock=QDir(base).filePath(".calibration-session-lock.json");
    launch();connect();
    require(command(CommandId::ConnectAllDevices)==CommandErrorCode::Ok,"connect simulated FPGA explicitly");
    require(waitFor([&]{return fpgaReady;},sky),"simulated FPGA handshake completes before starting a session");
    {
        const auto run=calibrationUuid();QJsonObject ref;quint64 host=0;
        auto arrival=QObject::connect(controller.telemetryService(),&GroundTelemetryService::fpgaCycleFeatureUpdated,
            [&](quint64 t,const FpgaWave::CompletedStream& stream){
                if(stream.calibrationWave.value("run")==run){ref=stream.calibrationWave;host=t;}
            });
        QJsonObject capture{{"op","calibration_waves"},{"run",run},{"wavelength",1368},{"enabled",true}};
        require(controller.sendFpgaControl(capture)!=0,"remote source accepts evidence operation");
        const auto folder=QDir(base).filePath("calibration_evidence");
        require(waitFor([&]{return QFileInfo::exists(QDir(folder).filePath(run+".waves"));},sky),"Sky creates wave archive at source");
        // The simulator starts full cycles when acquisition is enabled.
        controller.sendFpgaControl({{"op","acquisition"},{"enabled",true}});
        require(waitFor([&]{return !ref.isEmpty();},sky),"remote full-cycle feature links source archive");
        QObject::disconnect(arrival);
        FpgaWave::CompletedStream decoded;require(Session::CalibrationWaves::read(folder,ref,host,decoded,error),qPrintable(error));
        require(decoded.source==0x30 && !decoded.dliaPoints.isEmpty(),"remote archive retains selected lane samples");
        capture["enabled"]=false;controller.sendFpgaControl(capture);
    }
    require(command(CommandId::StartRecording)!=CommandErrorCode::Ok,"Sky independently rejects missing calibration while Ground is prepared");
    require(ground.service->view().locked&&!QFile::exists(lock),"one-end preparation remains explicit and never creates a Sky Session");
    const auto startResult = command(CommandId::StartRecording,remote);
    if (startResult != CommandErrorCode::Ok)
        std::cerr << "SkyCore output for failed session start: " << output.constData() << '\n';
    require(startResult==CommandErrorCode::Ok,"valid calibration snapshot starts a test session");
    const auto firstSession = lastAck.session_id;
    require(!lastAck.correlation_id.isEmpty() && !firstSession.isEmpty(),
            "start ACK carries correlation and newly created session identity");
    require(command(CommandId::StopRecording)==CommandErrorCode::Ok && lastAck.session_id==firstSession,
            "stop ACK retains the first session identity");
    require(command(CommandId::RequestStatus)==CommandErrorCode::Ok && lastAck.session_id.isEmpty(),
            "new command after first stop cannot inherit its session");
    // Drop the Start ACK at the receiving endpoint, then interrupt the transport
    // after the persistent Sky lock proves the command was committed.
    discardAck=true;controller.sendCommand(CommandId::StartRecording,QJsonDocument(remote).toJson(QJsonDocument::Compact));
    require(waitFor([&]{return QFile::exists(lock);},sky),"Sky commits Session before simulated ACK loss");
    controller.close();discardAck=false;
    const auto locked=QJsonDocument::fromJson(read(lock)).object();const auto session=locked["session_directory"].toString();
    require(ground.service->view().locked,"lost ACK and transport cannot unlock Ground");
    require(ground.service->bindSession(QDir(ground.root.path()).filePath("remote_session"),&error),"Ground binds its own Session without changing Sky identity");
    connect();require(waitFor([&]{return status.recording_state==1;},sky),"reconnect observes original Sky recording");
    require(command(CommandId::PauseRecording)==CommandErrorCode::Ok,"pause over real transport");
    require(!lastAck.correlation_id.isEmpty() && lastAck.session_id == session,
            "pause ACK carries operation correlation and active Sky session");
    auto alternate=remote;auto runtime=alternate["runtime"].toObject();auto channels=runtime["channels"].toObject();
    auto lane=channels["1368"].toObject();lane["a"]=lane["a"].toDouble()*2;channels["1368"]=lane;runtime["channels"]=channels;
    runtime.remove("sha256");runtime["sha256"]=QString::fromLatin1(Session::runtimeCalibrationDigest(runtime));alternate["runtime"]=runtime;
    require(command(CommandId::StartRecording,alternate)==CommandErrorCode::InvalidPayload,"paused Sky refuses alternate validly hashed coefficients");
    require(command(CommandId::StartRecording,remote)==CommandErrorCode::Ok,"resume preserves original parameters");
    require(!lastAck.correlation_id.isEmpty() && lastAck.session_id == session,
            "resume ACK carries the original active session");
    require(QJsonDocument::fromJson(read(lock)).object()==locked,"pause and resume preserve persistent lock identity");
    // Abrupt process loss, not a recorder destructor or a graceful Stop command.
    controller.close();sky.kill();require(sky.waitForFinished(5000),"killed SkyCore is reaped");
    require(QFile::exists(lock)&&ground.service->view().locked,"both persistent locks survive Sky process failure");
    fpgaReady=false;launch();connect();
    require(command(CommandId::ConnectAllDevices)==CommandErrorCode::Ok,"connect simulated FPGA after Sky restart");
    require(waitFor([&]{return fpgaReady && !QFile::exists(lock);},sky),"restarted Sky finalizes its interrupted session");
    require(command(CommandId::RequestStatus)==CommandErrorCode::Ok && lastAck.session_id.isEmpty(),
            "automatic recovery returns Sky to idle");
    require(QJsonDocument::fromJson(read(QDir(session).filePath("session.json"))).object()["state"]=="incomplete",
            "abrupt process loss leaves recoverable historical data marked incomplete");
    require(command(CommandId::StartRecording)!=CommandErrorCode::Ok,"new Session requires fresh parameters");
    require(command(CommandId::StartRecording,remote)==CommandErrorCode::Ok && lastAck.session_id!=session,
            "a fresh calibrated session starts immediately after recovery");
    require(command(CommandId::StopRecording)==CommandErrorCode::Ok,"fresh session finishes normally");
    ground.service->finish();
    require(QFile::remove(file.filename),"delete original selected file");
    const auto history=Ground::Calibration::readRecordedConcentrations(QDir(session).filePath("calibration_snapshot.json"));
    require(history.success,"Sky history validates independently of deleted original and current Ground selection");
    write(file.filename,QJsonDocument(file.document()).toJson(QJsonDocument::Indented));
    QJsonObject changed;require(!ground.service->prepare(changed,&error)&&error.contains(QStringLiteral("变化")),"external byte-only file modification fails selected SHA check");
    controller.close();sky.write("quit\n");sky.closeWriteChannel();require(sky.waitForFinished(5000),"SkyCore exits after fault tests");
    require(sky.exitStatus()==QProcess::NormalExit&&sky.exitCode()==0,"clean final Sky process exit");
    std::cout<<"SOFTWARE_SIMULATION_ONLY: independent SkyCore/TCP lock, ACK loss, pause replacement, process restart, SHA and history faults passed.\n";
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {exercise();return 0;}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
