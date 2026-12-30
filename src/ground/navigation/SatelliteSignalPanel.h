#pragma once

#include "EpsilonRawSatellite.h"
#include <QWidget>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

class QComboBox;
class QLabel;
class QTableWidget;
class QTimer;

namespace VaporView::Ground::Navigation
{
// The serial and FPGA callbacks run on acquisition threads. Keep only the newest
// complete epoch for each receiver, independent of recording and UI refresh.
class SatelliteSignalFeed
{
public:
    enum class Source { Direct, Fpga, Remote, Replay, Offline };
    using Clock = std::chrono::steady_clock;
    using Epoch = std::shared_ptr<const Ppk::RawSatelliteEpoch>;
    using Receivers = std::map<int, Epoch>;
    void publish(Source source, const Ppk::RawSatelliteEpoch& epoch, Clock::time_point now = Clock::now());
    void clear(Source source);
    Receivers recent(Source source, Clock::time_point now = Clock::now()) const;

private:
    struct Sample { Clock::time_point received; Epoch epoch; };
    mutable std::mutex mutex_;
    std::map<Source, std::map<int, Sample>> samples_;
};

class SatelliteSkyPlot;
class SatelliteSignalPanel final : public QWidget
{
public:
    using Source = SatelliteSignalFeed::Source;
    explicit SatelliteSignalPanel(QWidget *parent = nullptr);
    void setEnglish(bool english);
    void setProvider(const SatelliteSignalFeed *feed, std::function<Source()> source,
                     std::function<QString()> gnssSummary = {});
    void refresh();

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void applyAppearance();
    void renderEpoch(const Ppk::RawSatelliteEpoch& epoch);
    const SatelliteSignalFeed *feed_ = nullptr;
    std::function<Source()> source_;
    std::function<QString()> gnssSummary_;
    SatelliteSignalFeed::Epoch displayed_;
    bool english_ = false;
    QTimer *timer_;
    QComboBox *receiver_;
    QLabel *sourceLabel_, *counts_, *hint_, *skyTitle_, *bandsTitle_, *detailsTitle_, *note_;
    SatelliteSkyPlot *sky_;
    QTableWidget *bands_, *details_;
};
} // namespace VaporView::Ground::Navigation
