#include "SessionRecovery.h"
#include "SessionPackageLayout.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace VaporView::Session
{
namespace
{
QString ownerPath(const QString& marker)
{
    auto path = QFileInfo(marker + ".owner").absoluteFilePath();
#ifdef Q_OS_WIN
    // QLockFile removes its owner file with a native Windows path on unlock.
    path = QDir::toNativeSeparators(path);
    if (!path.startsWith(QStringLiteral("\\\\?\\"))) {
        if (path.startsWith(QStringLiteral("\\\\")))
            return QStringLiteral("\\\\?\\UNC\\") + path.mid(2);
        return QStringLiteral("\\\\?\\") + path;
    }
#endif
    return path;
}

QString writeObject(const QString& path, const QJsonObject& object)
{
    QSaveFile output(path);
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
        return path + ": " + output.errorString();
    return {};
}

QString recoverOwned(const QString& marker, RecordingOrigin origin)
{
    QFile file(marker);
    if (!file.exists()) return {};
    if (!file.open(QIODevice::ReadOnly)) return file.errorString();
    const auto record = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    // Older Ground versions also left a marker for an unbound/remote start.
    const auto directory = record.value("session_directory");
    if (!directory.isString()) return QStringLiteral("无法读取录制恢复记录 %1").arg(marker);
    if (!directory.toString().isEmpty()) {
        const QDir session(directory.toString());
        QFile manifest(session.filePath(standardSessionPackageLayout().manifestPath));
        if (manifest.exists()) {
            if (!manifest.open(QIODevice::ReadOnly)) return manifest.errorString();
            auto data = QJsonDocument::fromJson(manifest.readAll()).object();
            manifest.close();
            if (data["session_format"] != "vaporview.session" ||
                data["recording_origin"] != recordingOriginToString(origin) ||
                data["session_name"] != session.dirName())
                return QStringLiteral("录制恢复记录与会话清单不匹配：%1").arg(manifest.fileName());
            if (data["state"] == "recording") {
                data["state"] = "incomplete";
                const auto error = writeObject(manifest.fileName(), data);
                if (!error.isEmpty()) return error;
            }
        }
    }
    return file.remove() ? QString() : file.errorString();
}
}

QString SessionRecovery::recover(const QString& marker, RecordingOrigin origin)
{
    if (!QFileInfo::exists(marker)) return {};
    QLockFile owner(ownerPath(marker));
    owner.setStaleLockTime(0);
    if (!owner.tryLock()) return owner.error() == QLockFile::LockFailedError ? QString() : marker;
    return recoverOwned(marker, origin);
}

QString SessionRecovery::begin(const QString& marker, RecordingOrigin origin, const QString& directory)
{
    if (!QDir().mkpath(QFileInfo(marker).absolutePath()))
        return QStringLiteral("无法创建录制恢复目录：%1").arg(QFileInfo(marker).absolutePath());
    auto owner = std::make_unique<QLockFile>(ownerPath(marker));
    owner->setStaleLockTime(0);
    if (!owner->tryLock()) return QStringLiteral("无法取得录制目录写入权：%1").arg(marker);
    auto error = recoverOwned(marker, origin);
    if (!error.isEmpty()) return error;
    error = writeObject(marker, {{"session_directory", QFileInfo(directory).absoluteFilePath()}});
    if (error.isEmpty()) {
        owner_ = std::move(owner);
        marker_ = marker;
    }
    return error;
}

void SessionRecovery::finish()
{
    if (owner_) {
        // A marker left after a failed removal is safe to retry on the next startup.
        QFile::remove(marker_);
        owner_.reset();
    }
}
}
