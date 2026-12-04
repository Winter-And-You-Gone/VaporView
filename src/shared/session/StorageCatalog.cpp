#include "shared/StorageCatalog.h"
#include <QDateTime>
#include <QDir>
#include <QUuid>
#include <QJsonArray>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QtEndian>
#include <algorithm>
#include <filesystem>

namespace VaporView::StorageCatalog {
namespace {
#ifdef Q_OS_WIN
constexpr auto pathCase = Qt::CaseInsensitive;
#else
constexpr auto pathCase = Qt::CaseSensitive;
#endif
bool validName(const QString& name)
{
    if (name.isEmpty() || name.endsWith('.') || name.endsWith(' ') || name.contains("..")) return false;
    for (const auto c : name)
        if (c == '/' || c == '\\' || c == ':' || c.category() == QChar::Other_Control) return false;
    return true;
}

bool ordinary(const QFileInfo& f)
{
    return f.exists() && !f.isSymLink() && !f.isJunction() &&
        QDir::cleanPath(f.absoluteFilePath()).compare(f.canonicalFilePath(), pathCase) == 0;
}

QList<QFileInfo> evidenceFiles(const QFileInfo& f)
{
    const auto run = f.fileName().section('.', 0, 0);
    const QUuid id(run);
    if (id.isNull() || id.toString(QUuid::WithoutBraces) != run || !f.isFile()) return {};
    const QStringList names{run + ".jsonl", run + ".waves", run + ".adc.dat"};
    if (!names.contains(f.fileName())) return {};
    QList<QFileInfo> files;
    for (const auto& name : names) {
        const QFileInfo sibling(f.dir().filePath(name));
        if (sibling.isFile() && ordinary(sibling)) files.append(sibling);
    }
    return files;
}

QString groupLock(const Catalog& catalog, const QString& category, const QList<QFileInfo>& targets)
{
    if (catalog.lockReason)
        for (const auto& f : targets) {
            const auto reason = catalog.lockReason(category, f.fileName());
            if (!reason.isEmpty()) return reason;
        }
    return {};
}

bool managed(const QString& category, const QFileInfo& f)
{
    if (!validName(f.fileName()) || !ordinary(f)) return false;
    const auto name = f.fileName();
    if (category == "sessions") {
        QFileInfo manifest(QDir(f.absoluteFilePath()).filePath("session.json"));
        return f.isDir() && name.compare("calibration_evidence", Qt::CaseInsensitive) != 0 &&
            ordinary(manifest) && manifest.isFile();
    }
    if (category == "calibration_drafts")
        return (f.isFile() && name.endsWith(".vcaldraft")) ||
            (f.isDir() && name.endsWith(".parts") && !QFileInfo::exists(f.absoluteFilePath().chopped(6)));
    if (category == "calibration_archive") return f.isFile() && name.endsWith(".vcal");
    return category == "calibration_evidence" && (f.isFile() || f.isDir());
}

struct Stats { qint64 size = 0, files = 0; };
QString removeEvidenceGroup(const QList<QFileInfo>& targets)
{
    QTemporaryDir staging(targets.first().dir().filePath(".deleting-XXXXXX"));
    if (!staging.isValid()) return QStringLiteral("无法建立删除目录");
    for (qsizetype i = 0; i < targets.size(); ++i) {
        const auto& file = targets.at(i);
        const QFileInfo staged(staging.filePath(file.fileName()));
        std::error_code error;
        std::filesystem::rename(file.filesystemAbsoluteFilePath(), staged.filesystemAbsoluteFilePath(), error);
        if (!error) continue;
        // Restore every moved member if another file is busy. Preserve the staging
        // directory if an external writer also prevents restoration.
        while (i > 0) {
            const auto& previous = targets.at(--i);
            const QFileInfo moved(staging.filePath(previous.fileName()));
            if (QFileInfo::exists(previous.absoluteFilePath())) staging.setAutoRemove(false);
            else {
                std::filesystem::rename(moved.filesystemAbsoluteFilePath(), previous.filesystemAbsoluteFilePath(), error);
                if (error) staging.setAutoRemove(false);
            }
        }
        return QStringLiteral("文件已变更或无法删除");
    }
    return staging.remove() ? QString{} : QStringLiteral("无法清理删除目录");
}

bool walk(const QFileInfo& item, Stats& stats, bool remove)
{
    if (!ordinary(item)) return false;
    if (item.isFile()) {
        const auto size = item.size();
        if (remove && !QFile::remove(item.absoluteFilePath())) return false;
        stats.size += size;
        ++stats.files;
        return true;
    }
    if (!item.isDir() || !item.isReadable()) return false;
    QDir dir(item.absoluteFilePath());
    const auto children = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto& child : children)
        if (!walk(child, stats, remove)) return false;
    return !remove || QDir().rmdir(item.absoluteFilePath());
}

QString inspect(const Catalog& catalog, const QString& category, const QString& name,
                QList<QFileInfo>& targets, bool allowMember = false)
{
    const auto path = catalog.directories.value(category);
    if (!validName(name) || path.isEmpty() || !QDir::isAbsolutePath(path) || !ordinary(QFileInfo(path)))
        return QStringLiteral("无效的受管目录或名称");
    QFileInfo f(QDir(path).filePath(name));
    if (!QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).contains(name))
        return QStringLiteral("目标名称与目录项不匹配");
    if (f.canonicalPath().compare(QFileInfo(path).canonicalFilePath(), pathCase) != 0 || !managed(category, f))
        return QStringLiteral("目标不属于受管数据");
    if (category == "calibration_evidence") {
        targets = evidenceFiles(f);
        if (!targets.isEmpty()) {
            if (!allowMember && targets.first() != f) return QStringLiteral("文件已归入同一采集记录");
            return {};
        }
    }
    targets.append(f);
    if (category == "calibration_drafts" && f.isFile()) {
        QFileInfo parts(f.absoluteFilePath() + ".parts");
        if (parts.exists() || parts.isSymLink() || parts.isJunction()) {
            if (!ordinary(parts) || !parts.isDir()) return QStringLiteral("草稿片段目录无效");
            targets.append(parts);
        }
    }
    return {};
}
constexpr int headerLimit = 64 * 1024;

QJsonObject smallJson(const QFileInfo& info)
{
    QFile file(info.absoluteFilePath());
    if (!ordinary(info) || !info.isFile() || info.size() > headerLimit || !file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.read(headerLimit)).object();
}

QJsonObject calibrationHeader(const QFileInfo& info)
{
    QFile file(info.absoluteFilePath());
    if (!ordinary(info) || !file.open(QIODevice::ReadOnly)) return {};
    const auto prefix = file.read(headerLimit);
    if (file.atEnd()) {
        const auto document = QJsonDocument::fromJson(prefix).object();
        if (document["catalog"].isObject()) return document["catalog"].toObject();
        auto project = document["project"].toObject();
        if (project["stages"].isArray()) project["stage_count"] = project["stages"].toArray().size();
        return project;
    }
    // Compact Qt JSON orders the catalog before the project and its samples.
    const auto end = prefix.indexOf(",\"created_utc\":");
    if (end > 0) {
        const auto header = QJsonDocument::fromJson(prefix.first(end) + "}").object()["catalog"].toObject();
        if (!header.isEmpty()) return header;
    }
    // Older checkpoints have no catalog. Recover available project fields from the edges.
    const auto stages = prefix.indexOf(",\"stages\":");
    auto project = stages < 0 ? QJsonObject{} : QJsonDocument::fromJson(prefix.first(stages) + "}}").object()["project"].toObject();
    if (file.seek(info.size() - headerLimit)) {
        const auto tail = file.read(headerLimit);
        const auto unit = tail.lastIndexOf(",\"unit\":");
        if (unit >= 0) {
            const auto suffix = QJsonDocument::fromJson("{\"project\":{" + tail.mid(unit+1)).object()["project"].toObject();
            if (suffix.contains("wavelength_nm")) project["wavelength_nm"] = suffix["wavelength_nm"];
        }
    }
    return project;
}

QString describe(const QFileInfo& f, const QString& category, QStringList& details)
{
    QStringList parts;
    if (category == "sessions") {
        const QDir dir(f.absoluteFilePath());
        const auto manifest = smallJson(QFileInfo(dir.filePath("session.json")));
        parts << manifest["recording_origin"].toString("Session");
        if (manifest.contains("elapsed_ms"))
            parts << QStringLiteral("%1 s").arg(manifest["elapsed_ms"].toVariant().toLongLong() / 1000);
        const auto counts = manifest["counts"].toObject();
        for (const auto& key : {"waveform_frames", "sensor_rows"})
            if (counts.contains(key)) parts << QString("%1 %2").arg(key, counts[key].toVariant().toString());
        for (const auto& key : {"session_name","state","start_time_utc","end_time_utc","software_version"})
            if (manifest.contains(key)) details << QString("%1: %2").arg(key,manifest[key].toVariant().toString());
        const QFileInfo snapshot(dir.filePath("calibration_snapshot.json"));
        if (ordinary(snapshot)) parts << QStringLiteral("定标快照 %1").arg(smallJson(snapshot)["task_name"].toString()).trimmed();
    } else if (category == "calibration_archive" || category == "calibration_drafts") {
        if (f.isDir()) return QStringLiteral("定标草稿片段");
        const auto project = calibrationHeader(f);
        if (project["wavelength_nm"].toInt()) parts << QString("%1 nm").arg(project["wavelength_nm"].toInt());
        parts << project["name"].toString(f.completeBaseName());
        if (project.contains("stage_count")) parts << QStringLiteral("%1 阶段").arg(project["stage_count"].toInteger());
    } else if (f.isFile()) {
        QFile file(f.absoluteFilePath());
        if (f.fileName().endsWith(".adc.dat", pathCase)) return QStringLiteral("ADC 原始波形");
        if (f.suffix().compare("waves", pathCase) == 0 && file.open(QIODevice::ReadOnly)) {
            bool adc = false, dlia = false;
            QStringList wavelengths;
            while (!file.atEnd()) {
                const auto prefix = file.read(4);
                if (prefix.size() != 4) break;
                const auto length = qFromLittleEndian<quint32>(prefix.constData());
                if (!length || length > headerLimit) break;
                const auto meta = QJsonDocument::fromJson(file.read(length)).object();
                const auto source = meta["source"].toInt();
                if (source == 0x20 || source == 0x30) wavelengths << "1368 nm";
                if (source == 0x21 || source == 0x31) wavelengths << "816 nm";
                wavelengths.removeDuplicates();
                const bool raw = meta["kind"] == "adc";
                adc |= raw;
                dlia |= !raw;
                const auto format = meta["format"].toInt(-1);
                const auto points = meta["stored_points"].toInt();
                const auto bytes = raw ? meta["payload_bytes"].toInteger() :
                    format >= 0 && format <= 2 ? qint64(points) * (format + 1) * 8 : 0;
                if (bytes <= 0 || bytes > file.size() - file.pos() || !file.seek(file.pos() + bytes)) break;
            }
            const QFileInfo legacy(f.absoluteFilePath().chopped(6) + ".adc.dat");
            adc |= legacy.isFile() && ordinary(legacy);
            parts << (adc && dlia ? QStringLiteral("ADC + DLIA 波形") :
                      adc ? QStringLiteral("ADC 原始波形") : QStringLiteral("DLIA 波形"));
            parts.append(wavelengths);
        } else if (f.suffix().compare("jsonl", pathCase) == 0 && file.open(QIODevice::ReadOnly)) {
            const auto begin = QJsonDocument::fromJson(file.readLine(headerLimit)).object();
            if (begin["event"] == "begin") {
                parts << QString("%1 nm").arg(begin["wavelength_nm"].toInt())
                      << QString("%1 %2").arg(begin["concentration"].toDouble()).arg(begin["unit"].toString("ppmv"));
                if (begin["wave_location"] == "sky") parts << QStringLiteral("天空端波形");
                if (begin["wave_location"] == "ground") parts << QStringLiteral("地面端波形");
                for (const auto& key : {"run","task","stage","stage_note","configured_ms","software_version"})
                    if (begin.contains(key)) details << QString("%1: %2").arg(key, begin[key].toVariant().toString());
            }
        }
    }
    return parts.isEmpty() ? QStringLiteral("定标原始数据") : parts.join(" · ");
}

QJsonObject entryInfo(const Catalog& catalog, const QString& category, const QList<QFileInfo>& targets, bool detail)
{
    const auto& f = targets.first();
    QString lock = groupLock(catalog, category, targets);
    Stats stats;
    bool safe = true;
    for (const auto& target : targets)
        if (!walk(target,stats,false)) { safe = false; lock = QStringLiteral("包含不可访问的文件或链接"); }
    QStringList lines;
    auto summary = describe(f,category,lines);
    qint64 modified = 0;
    bool waveform = false;
    for (const auto& item : targets) {
        modified = std::max(modified, item.lastModified().toMSecsSinceEpoch());
        if (category != "calibration_evidence") continue;
        const bool waves = item.fileName().endsWith(".waves");
        waveform |= waves || item.fileName().endsWith(".adc.dat");
        if (detail) lines << item.fileName();
        if (item != f && (waves || (targets.size() == 2 && f.suffix() == "jsonl")))
            summary += " · " + describe(item,category,lines);
    }
    QJsonObject entry{{"category",category},{"name",f.fileName()},{"is_dir",f.isDir()},
        {"size_bytes",stats.size},{"file_count",stats.files},{"modified_ms",modified},
        {"locked",!lock.isEmpty()},{"lock_reason",lock},{"summary",summary}};
    if (waveform) {
        entry["waveform_available"] = true;
        entry["cycle_waveform"] = true;
    }
    if (detail) {
        entry["ok"] = true;
        entry["viewer_safe"] = safe;
        entry["path"] = f.absoluteFilePath();
        entry["details"] = lines.isEmpty() ? summary : lines.join('\n');
        QJsonArray children;
        if (f.isDir()) {
            for (const auto& child : QDir(f.absoluteFilePath()).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
                if (!ordinary(child)) continue;
                Stats childStats;
                if (!walk(child,childStats,false)) continue;
                children.append(QJsonObject{{"name",child.fileName()},{"size_bytes",childStats.size},{"is_dir",child.isDir()}});
                if (children.size() == 50) break;
            }
        }
        entry["children"] = children;
    }
    return entry;
}
}

QJsonObject inspectStorageEntry(const Catalog& catalog, const QString& category, const QString& name)
{
    QList<QFileInfo> targets;
    const auto error = inspect(catalog,category,name,targets,true);
    if (!error.isEmpty()) return {{"ok",false},{"error",error}};
    auto result = entryInfo(catalog,category,targets,true);
    if (targets.first().fileName() != name) {
        result["name"] = name;
        result["path"] = targets.first().dir().filePath(name);
    }
    return result;
}

QJsonObject scanStorage(const Catalog& catalog)
{
    QList<QJsonObject> entries;
    for (auto it = catalog.directories.begin(); it != catalog.directories.end(); ++it) {
        if (it.value().isEmpty() || !ordinary(QFileInfo(it.value()))) continue;
        const auto files = QDir(it.value()).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        for (const auto& f : files) {
            QList<QFileInfo> targets;
            if (!inspect(catalog, it.key(), f.fileName(), targets).isEmpty()) continue;
            entries.append(entryInfo(catalog,it.key(),targets,false));
        }
    }
    std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.value("modified_ms").toInteger() > b.value("modified_ms").toInteger();
    });
    QJsonArray array;
    for (const auto& entry : entries) array.append(entry);
    QStorageInfo disk(catalog.root);
    return {{"root",catalog.root},{"disk_free_bytes",disk.bytesAvailable()},{"disk_total_bytes",disk.bytesTotal()},{"entries",array}};
}

QJsonObject deleteStorageEntries(const Catalog& catalog, const QJsonObject& request)
{
    QJsonArray deleted, failed;
    qint64 freed = 0;
    if (!request.value("items").isArray())
        failed.append(QJsonObject{{"category",""},{"name",""},{"error",QStringLiteral("缺少 items 数组")}});
    for (const auto& item : request.value("items").toArray()) {
        const auto obj = item.toObject();
        const auto category = obj.value("category").toString(), name = obj.value("name").toString();
        QList<QFileInfo> targets;
        auto error = inspect(catalog, category, name, targets);
        Stats checked, removed;
        if (error.isEmpty() && catalog.lockReason) error = groupLock(catalog, category, targets);
        if (error.isEmpty())
            for (const auto& target : targets)
                if (!walk(target, checked, false)) { error = QStringLiteral("包含不可访问的文件或链接"); break; }
        if (error.isEmpty() && catalog.lockReason) error = groupLock(catalog, category, targets);
        if (error.isEmpty() && category == "calibration_evidence" && targets.size() > 1) {
            error = removeEvidenceGroup(targets);
            if (error.isEmpty()) removed = checked;
        } else if (error.isEmpty())
            for (auto it = targets.crbegin(); it != targets.crend(); ++it)
                if (!walk(*it, removed, true)) { error = QStringLiteral("文件已变更或无法删除"); break; }
        freed += removed.size;
        QJsonObject result{{"category",category},{"name",name}};
        if (error.isEmpty()) { result["freed_bytes"] = removed.size; deleted.append(result); }
        else { result["error"] = error; failed.append(result); }
    }
    return {{"deleted",deleted},{"failed",failed},{"freed_bytes",freed},{"disk_free_bytes",QStorageInfo(catalog.root).bytesAvailable()}};
}
}
