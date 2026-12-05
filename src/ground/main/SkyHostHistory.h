#pragma once

#include <QStringList>
#include <QVariant>
#include <algorithm>
#include <cmath>

namespace VaporView
{

inline const QString kSkyHostHistoryKey = QStringLiteral("MainWindow/telemetry/tcp_host_history");

inline const QStringList kFixedSkyHosts = {QStringLiteral("127.0.0.1"), QStringLiteral("192.168.137.2")};

inline QStringList skyHostNames(const QVariantList& history)
{
    QStringList hosts;
    for (const auto& entry : history)
        hosts.append(entry.toMap().value(QStringLiteral("host")).toString());
    return hosts;
}

inline QStringList skyHostOptions(const QVariantList& history)
{
    QStringList hosts = kFixedSkyHosts + skyHostNames(history);
    hosts.removeDuplicates();
    return hosts;
}

inline QVariantList recordSkyHostUse(QVariantList history, const QString& host, qint64 nowMs)
{
    history.removeIf([](const QVariant& entry) {
        return kFixedSkyHosts.contains(entry.toMap().value(QStringLiteral("host")).toString());
    });
    if (kFixedSkyHosts.contains(host))
        return history;
    auto match = std::find_if(history.begin(), history.end(), [&](const QVariant& entry) {
        return entry.toMap().value(QStringLiteral("host")).toString() == host;
    });
    qint64 uses = 1;
    if (match != history.end()) {
        uses += match->toMap().value(QStringLiteral("uses")).toLongLong();
        history.erase(match);
    }
    history.prepend(QVariantMap{{QStringLiteral("host"), host},
                                {QStringLiteral("uses"), uses},
                                {QStringLiteral("lastUsed"), nowMs}});
    // Doubling the use count offsets one week since the last connection attempt.
    auto score = [](const QVariant& entry) {
        constexpr double weekMs = 7.0 * 24 * 60 * 60 * 1000;
        const auto fields = entry.toMap();
        return fields.value(QStringLiteral("lastUsed")).toLongLong() / weekMs
             + std::log2(std::max(1.0, fields.value(QStringLiteral("uses")).toDouble()));
    };
    std::stable_sort(history.begin(), history.end(), [&](const QVariant& a, const QVariant& b) {
        return score(a) > score(b);
    });
    return history.mid(0, 5);
}

}  // namespace VaporView
