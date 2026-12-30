#ifndef VaporView_TCP_WAVE_PANEL_H_
#define VaporView_TCP_WAVE_PANEL_H_

#include "LogService.h"
#include "TcpWaveEncoding.h"
#include "TelemetryTypes.h"

#include <QByteArray>
#include <QMap>
#include <QPointer>
#include <array>
#include <memory>
#include <optional>

class WaterProfileAccumulator;
#include <QStringList>
#include <QVariantMap>
#include <QWidget>
#include <QVector>

class QLabel;
namespace VaporView { class SingleLevelPopupComboBox; }
class QLineEdit;
class QEvent;
class QPushButton;
class QGroupBox;
class QSpinBox;
class QScrollArea;
class QTcpSocket;
class QTimer;
class QToolButton;
class QGridLayout;
class QHBoxLayout;
namespace VaporView::Ground::Widgets { class SegmentedSwitchButton; }
class WavePlotWidget;
class PeakTrendPlotWidget;
class WaterProfilePlotWidget;

class TcpWavePanel : public QWidget
{
    Q_OBJECT

public:
    explicit TcpWavePanel(QWidget *parent = nullptr, std::shared_ptr<WaterProfileAccumulator> profile = {});
    ~TcpWavePanel() override;

    void setEnglish(bool english);
    QString host() const;
    int port() const;
    bool isConnected() const;
    bool hasRecentData(qint64 timeoutMs) const;
    bool isConnecting() const;
    bool endpointEditable() const;
    void toggleConnection();
    void setConnectionEndpoint(const QString& host, int port, bool persist = false);
    void attachWaveformSplitControls(QLabel *label, QSpinBox *spinBox);
    void setCompactLayout(bool compact);
    int preferredPanelHeight() const;
    bool hasVisibleWaveDisplay() const;
    bool usesExpandedPanelHeight() const;
    void setRemoteSkyMode(bool enabled);
    QWidget *createWaveformPage(QWidget *parent);
    void setFpgaMode(bool enabled);
    bool isFpgaMode() const { return fpga_mode_; }
    void setFpgaAcquisitionState(bool available, bool busy, bool acquiring, bool rawEnabled);
    void setFpgaWaveform(quint16 source, const QVector<QVector<double>> &samples,
                         const QStringList &components, const QString &detail, quint32 totalPoints, bool preview = false, quint64 sampleStride = 1);
    void setFpgaSecondHarmonicPeak(quint16 source, quint32 cycleId, quint64 timestamp, double peak, bool preview, double rawPeak = qQNaN(), qint64 hostMs = 0, bool liveDemod = false);
    void setWaterCalibrationFiles(const QMap<QString, int>& wavelengths, const std::array<QString, 2>& selected = {});
    void setWaterCalibration(const QString &key, const QString &name, const QString &unit, bool locked, const QString &detail, const QString &inSituUnit = {});
    void clearWaterSamples(); // Concentration time series only.
    void clearWaterProfiles();
    void appendWaterSample(int channel, const QString &id, qint64 timeMs, double value, double heightM, double distanceM = qQNaN(), const QString &invalidReason = {});
    void setUiTestMode(bool enabled);
    void setUiTestConnected(bool connected);
    void setRemoteWaveTcpState(VaporView::DeviceState state);
    void setRemoteFeatureRateHz(double rateHz);
    void injectRemoteRawSignalFrame(quint64 timestampUs, const QVector<float>& samples);
    void injectRemoteSecondHarmonicFrame(quint64 timestampUs, const QVector<float>& samples);
    void injectRemoteWaveformFeature(const VaporView::WaveformFeature& feature);
    void applyRemotePeakSearchRange(quint32 startIndex, quint32 endIndex);
    void rejectRemotePeakSearchRange(const QString& reason);
#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    void testFeedSocketBytes(const QByteArray& bytes);
    void testFeedReadyReadBytes(const QByteArray& bytes);
    void testSetConnectionEndpoint(const QString& host, const QString& portText);
    qsizetype testBufferedByteCount() const;
    void testFlushLiveDisplay();
    QVector<float> testWavePageFirstHarmonicSamples(int channel) const;
    QVector<float> testHarmonicSamples(int channel = 0) const;
    QVector<float> testFirstHarmonicSamples(int channel = 0) const;
    QVector<float> testSecondHarmonicSamples(int channel = 0) const;
    QVector<float> testPeakValues(int channel = 0) const;
    QString testRawXAxisLabel() const;
    QString testHarmonicXAxisLabel() const;
    QString testPeakXAxisLabel() const;
    QString testPeakXAxisStartLabel() const;
    QString testPeakXAxisEndLabel() const;
    int testWavePlotBottomMarginExtra() const;
    int testPeakPlotBottomMarginExtra() const;
#endif

    enum class ParseMode
    {
        AutoDetect,
        LengthPrefixed
    };

    enum class ReadState
    {
        Wave1Header,
        Wave1Payload,
        Wave4Header,
        Wave4Payload
    };

    enum class HeaderByteOrder
    {
        Unknown,
        LittleEndian,
        BigEndian
    };

    using FloatEncoding = VaporView::TcpFloatEncoding;

protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void refreshScrollObservers();
    void noteScroll();
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    void fpgaSamplingSettingsRequested();
    void waterCalibrationFileSelected(int wavelength, const QString &filePath);
    void normalizedSecondHarmonicFrameReady(quint64 timestampUs, QVector<float> samples);
    void rawWaveFrameReady(quint64 timestampUs, QByteArray rawSignalPayload, QByteArray harmonicPayload, VaporView::TcpFloatEncoding floatEncoding);
    void connectionStateChanged(bool connected);
    void connectionEndpointChanged(const QString& host, int port);
    void remoteWaveTcpConnectionRequested(bool connectRequested);
    void fpgaAcquisitionRequested(bool raw, bool enabled);
    void remotePeakSearchRangeRequested(quint32 startIndex, quint32 endIndex);
    void preferredPanelHeightChanged();

private slots:
    void onToggleConnectionClicked();
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void onSocketStateChanged();
    void onSocketError();
    void onPeakPlotModeSelected(bool scatter);
    void onClearPeakPlotClicked();
    void onConfigurePeakFilterClicked();

private:
    enum class PeakFilterMode
    {
        None,
        IqrOutlier,
        KeepRange,
        ExcludeRange
    };

    struct PeakFilterSettings
    {
        PeakFilterMode mode = PeakFilterMode::None;
        double min_value = 0.0;
        double max_value = 0.0;
    };

    void setupUi();
    void refreshFpgaWaveform(int changedChannel = -1);
    void refreshFpgaChannel(int channel);
    void refreshFpgaAdc(int channel);
    void refreshFpgaPeak(int channel);
    std::array<bool, 2> peak_dirty_{}, water_dirty_{};
    void setupSocket();
    void recreateSocket();
    void retireSocket();
    void requestGracefulDisconnect();
    void finishSocketDisconnect();
    void resetReceiveBuffer();
    void updateEndpointEditorState();
    void setConnectedUiState(bool connected);
    void loadRememberedInputState();
    void saveRememberedInputState() const;
    void updateWaveDisplayModeTexts();
    void updateWaveDisplayModeIcon();
    void applyWaveDisplayMode();
    void layoutPlots();
    struct WaterCards;
    struct CalibrationControls;
    void createWaterPlots(WaterCards &cards, QWidget *parent, int channel);
    void clearFpgaPeakTrend(int channel);
    void setupTrendWindow(int channel, QHBoxLayout *header, WavePlotWidget *plot, bool reference);
    void applyTrendWindow(int channel);
    void refreshTrendWindows();
    int waveformPageRowMinimumHeight(int index) const;
    void updateWaveformPageRowMinimumHeights();
    void syncCalibrationControls();
    VaporView::SingleLevelPopupComboBox *createCalibrationSelector(CalibrationControls &controls, int channel, QWidget *parent);
    void addCalibrationControls(CalibrationControls &controls, QHBoxLayout *row);
    void refreshWaterPlots(int changedChannel = -1);
    struct WaveDisplayMode {
        bool all = true;
        bool raw = false;
        bool harmonic = false;
        bool peak_trend = false;
        bool h2 = false;
        bool defaults = false;
    };
    const WaveDisplayMode &waveDisplayMode() const;
    void updatePeakPlotModeButtonText();
    void updatePeakFilterButtonText();
    void updatePeakHeaderLayout();
    QString peakFilterModeText(PeakFilterMode mode) const;
    void resetFrameRateDisplay();
    void updateFrameRateDisplay(qint64 arrivalTimeMs);
    void updateLiveDisplay();
    void updatePendingRemoteLiveStatus();
    void setStatusText(const QString& text);
    void clearRemoteWaveformDisplay(const QString& statusText = QString());
    void resetParserState();
    void appendIncomingSocketBytes(const QByteArray& bytes, bool publishBacklogWarning);
    void processBuffer(bool drainAll = false);
    bool trySynchronizeLengthPrefixedStream();
    bool enforceTcpBufferBacklogLimit();
    bool discardInvalidTcpPrefix(qsizetype bytesToDrop);
    void disconnectInvalidTcpStream(const QString& statusText);
    void publishTcpWaveLog(VaporView::LogLevel level,
                           const QString& event,
                           const QString& message,
                           QVariantMap fields = {},
                           const char *file = VAPORVIEW_LOG_FILE,
                           const char *function = VAPORVIEW_LOG_FUNCTION,
                           int line = VAPORVIEW_LOG_LINE) const;
    bool isValidPayloadSize(qint32 candidate) const;
    qint32 decodeHeaderValue(const char *raw, HeaderByteOrder order) const;
    bool tryConsumeHeader();
    bool tryConsumePayload(QByteArray& rawPayload);
    QVector<float> decodeFloatPayload(const QByteArray& payload) const;
    float currentWaveformPeakValue(const QVector<float>& samples) const;
    void rebuildPeakHistory();
    bool acceptsPeak(double value) const;
    void refreshStability();

    QLineEdit *host_edit_;
    QLineEdit *port_edit_;
    QPushButton *connect_button_;
    QPushButton *fpga_raw_button_ = nullptr;
    QPushButton *fpga_harmonic_button_ = nullptr;
    bool fpga_acquisition_available_ = false, fpga_acquisition_busy_ = false;
    bool fpga_acquiring_ = false, fpga_raw_enabled_ = false;
    QLabel *host_label_;
    QLabel *port_label_;
    QLabel *panel_title_label_;
    QToolButton *wave_display_button_;
    QLabel *frame_rate_label_;
    QLabel *status_label_;
    QLabel *hint_label_;
    QLabel *wave1_title_label_;
    QLabel *wave4_title_label_;
    QLabel *peak_title_label_;
    QLabel *wave1_info_label_;
    QLabel *wave4_info_label_;
    QGroupBox *wave1_group_;
    QGroupBox *wave4_group_;
    QGroupBox *peak_group_;
    WavePlotWidget *wave1_plot_;
    WavePlotWidget *wave4_plot_;
    QGroupBox *fpga_h2_group_ = nullptr;
    QLabel *fpga_h2_title_label_ = nullptr;
    QLabel *fpga_h2_info_label_ = nullptr;
    WavePlotWidget *fpga_h2_plot_ = nullptr;
    QVector<float> fpga_h2_history_;
    PeakTrendPlotWidget *peak_plot_;
    QPushButton *peak_filter_button_;
    VaporView::Ground::Widgets::SegmentedSwitchButton *peak_mode_button_;
    QPushButton *peak_clear_button_;
    QGridLayout *control_layout_;
    QHBoxLayout *top_controls_layout_;
    QGridLayout *plots_layout_;
    QWidget *peak_header_bar_ = nullptr;
    QHBoxLayout *peak_header_top_layout_ = nullptr;
    QHBoxLayout *peak_header_wrapped_layout_ = nullptr;
    bool peak_header_wrapped_ = false;
    QWidget *fpga_peak_controls_ = nullptr;
    struct WaterCards {
        QWidget *concentration, *average, *profile;
        QLabel *stability, *averageStability;
        QLabel *concentrationTitle, *concentrationReading, *averageTitle, *averageReading, *profileTitle, *summary;
        VaporView::SingleLevelPopupComboBox *resolution;
        QPushButton *clear;
        PeakTrendPlotWidget *series, *averageSeries;
        WaterProfilePlotWidget *layers;
    };
    struct CalibrationControls {
        std::array<QLabel*, 2> labels{};
        std::array<VaporView::SingleLevelPopupComboBox*, 2> combos{};
        QPushButton *detailedSettings = nullptr;
    };
    struct WaveformPage;
    std::unique_ptr<WaveformPage> waveform_page_;
    std::array<WaterCards, 2> home_water_{};
    std::array<QLabel *, 2> home_channel_labels_{};
    std::array<int, 2> profile_resolution_m_{5, 5};
    CalibrationControls home_calibration_{};
    QWidget *home_calibration_bar_ = nullptr;
    std::shared_ptr<WaterProfileAccumulator> water_profile_;
    std::array<QString, 2> last_water_id_, excluded_profile_id_;
    QMap<QString, int> water_calibration_files_;
    std::array<QString, 2> water_calibration_selected_paths_;
    bool water_calibration_locked_ = false;
    QString water_calibration_key_, water_calibration_name_, water_unit_, in_situ_unit_, water_calibration_detail_;
    using StabilityWindow = QVector<std::pair<qint64, double>>;
    std::array<QLabel *, 2> home_peak_stability_{};
    std::array<StabilityWindow, 2> water_stability_, average_stability_;
    StabilityWindow direct_peak_stability_;
    double peak_iqr_lower_ = 0, peak_iqr_upper_ = 0;
    struct WaterSample {
        QString id;
        qint64 timeMs;
        double value, average;
        QString invalidReason;
    };
    QMap<int, QVector<WaterSample>> water_samples_;
    std::array<std::optional<WaterSample>, 2> latest_valid_water_;
    QTcpSocket *socket_;
    QTimer *live_display_timer_;
    QList<QPointer<QWidget>> scroll_observers_;
    QList<QMetaObject::Connection> scroll_connections_;
    QTimer *scroll_settle_timer_ = nullptr;
    QTimer *process_buffer_timer_;

    QByteArray buffer_;
    QByteArray pending_wave1_payload_;
    QVector<float> wave1_history_;
    QVector<float> wave4_history_;
    QVector<float> peak_raw_history_;
    QVector<float> peak_history_;
    qint64 wave1_wall_msecs_ = 0;
    qint64 wave4_wall_msecs_ = 0;
    QVector<qint64> peak_wall_msecs_;
    QString pending_wave1_info_text_;
    QString pending_wave4_info_text_;
    QString pending_live_status_text_;
    QString remote_waveform_status_text_;
    QString remote_feature_status_text_;
    PeakFilterSettings peak_filter_settings_;
    WaveDisplayMode direct_wave_display_;
    WaveDisplayMode fpga_wave_display_{false, false, false, false, false, true};
    int peak_search_start_index_;
    int peak_search_end_index_;
    bool peak_plot_scatter_mode_;
    ParseMode parse_mode_;
    ReadState read_state_;
    HeaderByteOrder header_byte_order_;
    FloatEncoding float_encoding_;
    int expected_payload_size_;
    qint64 frame_count_;
    QVector<qint64> frame_arrival_times_ms_;
    qint64 last_live_decode_time_ms_;
    qint64 last_frame_rate_label_update_ms_;
    qint64 last_backlog_warning_ms_;
    qsizetype invalid_resync_discarded_bytes_;
    bool live_display_dirty_;
    bool payload_order_auto_correct_logged_;
    bool user_disconnect_requested_;
    bool suppress_next_disconnected_log_;
    bool socket_error_logged_for_current_connection_;
    bool is_english_;
    bool compact_layout_;
    bool remote_sky_mode_;
    bool remote_wave_tcp_connected_;
    bool ui_test_mode_ = false;
    struct FpgaWaveDisplay {
        QVector<QVector<double>> samples;
        QStringList components;
        QString detail;
        quint32 totalPoints = 0;
        quint64 sampleStride = 1;
        bool preview = false;
        qsizetype receivedPoints() const {
            return samples.value(0).size();
        }
        quint32 axisPoints() const {
            const auto count = receivedPoints();
            return count ? quint32(1 + (count - 1) * sampleStride) : totalPoints;
        }
    };
    struct FpgaPeakTrend {
        StabilityWindow stability;
        QVector<float> values;
        QVector<qint64> wallMsecs;
        quint32 lastCycleId = 0;
        quint64 lastTimestamp = 0;
        QVector<float> singles;
        QVector<double> recent;
        bool live = false;
        double rawPeak = qQNaN();
        bool hasCycle = false;
        bool preview = false;
    };
    bool fpga_mode_ = false;
    struct HomeHarmonics {
        std::array<QGroupBox *, 3> cards;
        std::array<QLabel *, 3> titles, info;
        std::array<WavePlotWidget *, 3> plots;
    };
    std::array<HomeHarmonics, 2> home_harmonics_{};
    QGroupBox *second_peak_card_ = nullptr;
    QLabel *second_peak_title_ = nullptr, *second_peak_info_ = nullptr, *second_peak_value_ = nullptr;
    PeakTrendPlotWidget *second_peak_plot_ = nullptr;
    VaporView::Ground::Widgets::SegmentedSwitchButton *second_peak_mode_ = nullptr;
    QPushButton *second_peak_clear_ = nullptr;
    QLabel *fpga_peak_info_label_ = nullptr;
    QLabel *fpga_peak_value_label_ = nullptr;
    void presentFpgaWave(QLabel *label, const FpgaWaveDisplay &wave, bool empty,
                         const QString &caption = {}, const QString &tipSuffix = {});
    QMap<quint16, FpgaWaveDisplay> fpga_waves_;
    QMap<quint16, FpgaPeakTrend> fpga_peaks_;
    bool ui_test_connected_ = false;
    QString ui_test_saved_host_;
    QString ui_test_saved_port_;
    quint64 last_remote_feature_time_us_;
    quint64 remote_expected_feature_interval_us_;
};

#endif
