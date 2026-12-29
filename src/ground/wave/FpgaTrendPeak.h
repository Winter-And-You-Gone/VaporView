#pragma once
#include <mutex>
#include <algorithm>
#include <numeric>

#include "FpgaHarmonics.h"

namespace VaporView::FpgaWave
{
// Percent positions are basis points. End zero follows the cycle length.
struct TrendWindow {
    int first = 0, end = 0;
    bool percent = false;
    std::pair<int,int> points(int n) const {
        auto point = [this,n](int x) { return percent ? int(qint64(x) * n / 10000) : std::min(x, n); };
        return {point(first), end ? point(end) : n};
    }
    quint64 key() const { return (quint64(first) << 32) | (quint64(end) << 1) | quint64(percent); }
    static TrendWindow decode(quint64 k) { return {int(k >> 32), int((k >> 1) & 0x7fffffff), bool(k & 1)}; }
};

struct DemodSettings {
    TrendWindow peak, reference{9000,0,true};
    bool sg = true, average = true;
    int width = 7, order = 2, periods = 10;
    quint64 revision = 0;
};

inline std::mutex demodMutex;
inline DemodSettings inSituSettings;
inline DemodSettings settingsFor(int ch)
{
    std::lock_guard lock(demodMutex);
    return ch == 0 ? inSituSettings : DemodSettings{};
}
inline void configureChannel(int ch, DemodSettings settings)
{
    std::lock_guard lock(demodMutex);
    if (ch != 0) return;
    settings.revision = inSituSettings.revision + 1;
    inSituSettings = settings;
}

// Projection onto an orthonormal polynomial basis. Edge rows evaluate the
// same fit at the actual sample position, never wrapping to the next scan.
struct SavitzkyGolay {
    int width = 0, order = 0;
    double weights[31][31]{};
    void prepare(int w, int p) {
        if (width == w && order == p) return;
        width = w;
        order = p;
        double basis[6][31]{};
        for (int k = 0; k <= p; ++k) {
            auto &row = basis[k];
            for (int j = 0; j < w; ++j) row[j] = k ? basis[k-1][j] * (j-w/2) : 1;
            for (int m = 0; m < k; ++m) {
                const double dot = std::inner_product(row, row+w, basis[m], 0.0);
                for (int j = 0; j < w; ++j) row[j] -= dot * basis[m][j];
            }
            const double norm = std::sqrt(std::inner_product(row, row+w, row, 0.0));
            for (int j = 0; j < w; ++j) row[j] /= norm;
        }
        for (int i = 0; i < w; ++i) for (int j = 0; j < w; ++j) {
            weights[i][j] = 0;
            for (int k = 0; k <= p; ++k) weights[i][j] += basis[k][i] * basis[k][j];
        }
    }
};

struct DemodResult {
    double reference = qQNaN(), peak = qQNaN();
    int index = -1;
    QVector<double> filtered;
};

template<class H1, class H2>
DemodResult demodulate(int ch, const DemodSettings& cfg, int n, H1 h1, H2 h2)
{
    if (ch != 0) return {};
    const auto [a,b] = cfg.reference.points(n);
    const auto [first,end] = cfg.peak.points(n);
    const int w = cfg.width;
    if (a >= b || (cfg.sg && (n < w || w < 5 || w > 31 || !(w%2) || cfg.order < 2 || cfg.order > 5 || cfg.order >= w))) return {};
    DemodResult result;
    double sum = 0;
    for (int i = a; i < b; ++i) {
        const double v = h1(i);
        if (!std::isfinite(v) || v < 0) return {};
        sum += v;
    }
    result.reference = sum / (b-a);
    if (!std::isfinite(result.reference) || result.reference < 1e-12) return {};
    QVector<double> input(n);
    for (int i = 0; i < n; ++i) {
        input[i] = h2(i);
        if (!std::isfinite(input[i])) return {};
    }
    if (cfg.sg) {
        thread_local SavitzkyGolay sg;
        sg.prepare(w, cfg.order);
        result.filtered.resize(n);
        for (int i = 0; i < n; ++i) {
            const int start = std::clamp(i-w/2, 0, n-w);
            result.filtered[i] = std::inner_product(input.constData()+start, input.constData()+start+w, sg.weights[i-start], 0.0);
        }
    } else result.filtered = std::move(input);
    for (int i = first; i < end; ++i) {
        const double value = result.filtered.at(i) / result.reference;
        if (result.index < 0 || value > result.peak) {
            result.peak = value;
            result.index = i;
        }
    }
    return result;
}

struct TrendResult {
    quint64 key;
    double peak = qQNaN(), unfiltered = qQNaN();
};
inline TrendResult trendPeak(const CompletedStream& cycle, double fullPeak)
{
    if (cycle.source != 0x30) return {};
    constexpr int ch = 0;
    const auto cfg = settingsFor(ch);
    if (!std::isfinite(fullPeak) || cycle.preview || cycle.partial || !cycle.complete || cycle.overflow ||
        cycle.dliaPoints.size() != cycle.totalPoints) return {cfg.revision};
    const auto result = demodulate(ch, cfg, int(cycle.totalPoints), [&](int i) {
        const auto& p = cycle.dliaPoints[i];
        return cycle.format == 1 ? std::hypot(double(p.i1),double(p.q1)) : double(p.h1);
    }, [&](int i) {
        const auto& p = cycle.dliaPoints[i];
        return cycle.format == 1 ? std::hypot(double(p.i2),double(p.q2)) : double(p.h2);
    });
    return {cfg.revision, result.peak, cfg.sg && std::isfinite(result.peak) ? fullPeak : qQNaN()};
}
}
