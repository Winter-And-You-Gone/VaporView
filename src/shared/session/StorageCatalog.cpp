#include "shared/StorageCatalog.h"
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QStorageInfo>
#include <algorithm>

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
                QList<QFileInfo>& targets)
{
    const auto path = catalog.directories.value(category);
    if (!validName(name) || path.isEmpty() || !QDir::isAbsolutePath(path) || !ordinary(QFileInfo(path)))
        return QStringLiteral("无效的受管目录或名称");
    QFileInfo f(QDir(path).filePath(name));
    if (!QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).contains(name))
        return QStringLiteral("目标名称与目录项不匹配");
    if (f.canonicalPath().compare(QFileInfo(path).canonicalFilePath(), pathCase) != 0 || !managed(category, f))
        return QStringLiteral("目标不属于受管数据");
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
            QString lock = catalog.lockReason ? catalog.lockReason(it.key(), f.fileName()) : QString();
            Stats stats;
            for (const auto& target : targets)
                if (!walk(target, stats, false)) lock = QStringLiteral("包含不可访问的文件或链接");
            entries.append({{"category",it.key()},{"name",f.fileName()},{"is_dir",f.isDir()},
                {"size_bytes",stats.size},{"file_count",stats.files},{"modified_ms",f.lastModified().toMSecsSinceEpoch()},
                {"locked",!lock.isEmpty()},{"lock_reason",lock}});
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
        if (error.isEmpty() && catalog.lockReason) error = catalog.lockReason(category, name);
        if (error.isEmpty())
            for (const auto& target : targets)
                if (!walk(target, checked, false)) { error = QStringLiteral("包含不可访问的文件或链接"); break; }
        if (error.isEmpty() && catalog.lockReason) error = catalog.lockReason(category, name);
        if (error.isEmpty())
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
