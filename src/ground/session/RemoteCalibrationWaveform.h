#pragma once

#include "ground/devices/RemoteSkyController.h"
#include <QPointer>
#include <limits>
#include <QMap>
#include <tuple>

namespace VaporView::Ground::SessionUi {

struct RemoteWaveLocation {
    int frame = 0;
    int first = 0;
    QString component;
    qint64 cycle = -1;
};

struct RemoteWavePage {
    RemoteWaveLocation location;
    qint64 cycle = 0;
    int points = 0, originalPoints = 0, stride = 1;
    bool missing = false;
    int pageSize = 512;
    bool moreFrames = false;
    QStringList channels;
    QVector<double> samples;
    double minimum = std::numeric_limits<double>::quiet_NaN();
    double maximum = std::numeric_limits<double>::quiet_NaN();

    int end() const { return location.first + int(samples.size()); }
    int pageNumber() const { return location.first / pageSize + 1; }
    int totalPages() const { return points ? (points - 1) / pageSize + 1 : 0; }
};

class RemoteCalibrationWaveform final : public QObject {
    Q_OBJECT
public:
    enum class State { Connected, Reading, Timeout, Error, Disconnected };
    RemoteCalibrationWaveform(Devices::RemoteSkyController *remote, const QString& name);
    const QString filename;
    const RemoteWavePage& page() const { return page_; }
    State state() const { return state_; }
    QString errorText(bool english) const;
    void request(RemoteWaveLocation location);
    void selectCycle(qint64 cycle, int ordinal, QString pair = {});
    void selectPair(const QString& pair);
    void setCycleList(const QVector<qint64>& cycles) { cycles_ = cycles; }
    void setComponentStrides(int adc, int primary, int secondary);
    int cachedFrames() const;
    int windowSize() const { return window().size(); }
    QString progress(bool english) const;
    void selectSegment(int first);
    bool combined = false, hasAdc = false, hasDlia = false;
    qint64 currentCycle = -1, previousCycle = -1, nextCycle = -1;
    int ordinal = 0;
    QString pair = "H1 & H2";
    QString displayedPair = pair;
    QStringList pairs;
    QHash<QString, RemoteWavePage> components;
    void retry() { request(requested_); }
    void reloadCycle();

signals:
    void changed();
    void cacheUpdated();

private:
    using Key = std::tuple<qint64, QString, int>;
    QMap<Key, RemoteWavePage> cache_;
    QHash<qint64, QPair<qint64,qint64>> neighbors_;
    QVector<qint64> cycles_;
    RemoteWavePage partial_;
    int adcStride_ = 10, primaryStride_ = 1, secondaryStride_ = 1;
    bool background_ = false, discardPending_ = false;
    int strideFor(const QString& component) const;
    QStringList needed() const;
    QVector<qint64> window() const;
    void prefetch();
    void interrupt();
    void storePage(RemoteWavePage page);
    void failed(State state);
    void advance();
    void setState(State state);
    void receive(const DeviceOperationResponse& response);
    QPointer<Devices::RemoteSkyController> remote_;
    quint32 pending_request_id_ = 0;
    quint64 request_generation_ = 0;
    RemoteWavePage page_;
    RemoteWaveLocation requested_;
    bool legacyPair_ = false;
    int searchDirection_ = 0;

    State state_ = State::Connected;
    QString error_;
    CommandErrorCode error_code_ = CommandErrorCode::Ok;
};

} // namespace VaporView::Ground::SessionUi
