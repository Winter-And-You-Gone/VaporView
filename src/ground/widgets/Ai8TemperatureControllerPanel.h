#pragma once

#include "ground/widgets/LayoutRefresh.h"
#include "ground/devices/Ai8DisplayChannels.h"

#include <QIcon>
#include <QList>
#include <QString>
#include <QVariant>
#include <QVector>
#include <QWidget>

#include <array>
#include <functional>

class QAbstractButton;
class QButtonGroup;
class QComboBox;
class QLabel;
class QResizeEvent;
class QStackedWidget;
class TemperatureTrendPlotWidget;
class QToolButton;
class QTimer;

namespace VaporView::Ground::Widgets
{

QIcon temperatureActionIcon(const QString& iconName);

class Ai8TemperatureControllerPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit Ai8TemperatureControllerPanel(QWidget *parent = nullptr);

    void setEnglish(bool english);
    void setBackendConnected(bool connected, const QString& detail = QString());
    void setPageCommandsEnabled(bool enabled, const QString& disabledToolTip = QString(),
                                bool operationPending = false);
    void discardPendingWrites();
    void setFpgaSetpointMode(bool relay);
    void setProtocolStatusLabel(QLabel *label);
    void setDeviceSetpointLabel(QLabel *label);
    void setOperationStatus(const QString& text, bool success);
    QString currentOutputStatusText() const;
    Ai8TemperatureControllerProtocol::PageData currentPageData() const;
    void applyMeasurementOffsetReadback(int channel, double offsetC);
    void applyPageData(const Ai8TemperatureControllerProtocol::PageData& pageData, bool tuningOnly = false);
    void clearTemperatureHistory();
    void applyLiveData(const Ai8TemperatureControllerProtocol::LiveData& liveData, double sampleTimeSeconds = -1);

signals:
    void calibrationStateChanged();
    void readPageRequested();
    void writePageRequested(const Ai8TemperatureControllerProtocol::PageData& changes);
    void outputStatusChanged();

protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct LabelBinding
    {
        QLabel *label = nullptr;
        QString chinese;
        QString english;
    };

    struct ButtonBinding
    {
        QAbstractButton *button = nullptr;
        QString chinese;
        QString english;
    };

    struct ComboItemBinding
    {
        QComboBox *combo = nullptr;
        int index = -1;
        QString chinese;
        QString english;
    };

    struct DetailSectionBinding
    {
        QToolButton *toggle = nullptr;
        QWidget *content = nullptr;
    };

    void setupUi();
    QWidget *createChannelPage();
    QWidget *createInputPage();
    QWidget *createOutputPage();
    QWidget *createGlobalPage();
    QWidget *createDetailSection(const QString& objectName,
                                 const QString& chinese,
                                 const QString& english,
                                 const QList<QWidget *>& fields,
                                 QWidget *parent);
    QWidget *createParameterField(const QString& chinese,
                                  const QString& english,
                                  QWidget *editor,
                                  QWidget *parent);
    QComboBox *createFixedChoiceCombo(QWidget *parent);
    void addComboItem(QComboBox *combo,
                      const QString& chinese,
                      const QString& english,
                      const QVariant& userData = QVariant());
    void selectPage(int index);
    void updateRunStateCombo(quint16 rawValue);
    void updateRunStateAccessibility();
    void updateStatusText();
    void updateMeasuredValue();
    void updateAlarmStatusDisplay();
    void updateTemperaturePlot();
    void updatePlotView();
    using PageData = Ai8TemperatureControllerProtocol::PageData;
    using WriteField = Ai8TemperatureControllerProtocol::WriteField;
    void setupAutoApply();
    void bindAutoApply(const char *name, WriteField field,
                       std::function<void(PageData&, const QVariant&)> assign);
    void sendPendingWrite();
    void refreshPageCommandControls();
    void refreshFpgaSetpoint();
    VaporView::LayoutRefresh plot_refresh_;
    void refreshPlotLayout();
    void adjustTemperaturePlotHeight();
    void setDetailSectionsExpanded(bool expanded);
    void syncDetailStackHeight();

    QButtonGroup *page_button_group_ = nullptr;
    QStackedWidget *page_stack_ = nullptr;
    QStackedWidget *detail_stack_ = nullptr;
    TemperatureTrendPlotWidget *temperature_plot_ = nullptr;
    QStackedWidget *plot_view_stack_ = nullptr;
    QWidget *multi_plot_view_ = nullptr;
    QToolButton *plot_view_button_ = nullptr;
    std::array<TemperatureTrendPlotWidget*, kAi8DisplayChannels> channel_plots_{};
    QLabel *protocol_status_label_ = nullptr;
    void openCalibrationAssistant();
    std::array<bool, kAi8DisplayChannels> sc_known_{};
    std::array<double, kAi8DisplayChannels> sc_actual_{};
    QAbstractButton *calibration_button_ = nullptr;
    QAbstractButton *read_button_ = nullptr;
    QTimer *channel_read_debounce_timer_ = nullptr;
    QTimer *auto_apply_timer_ = nullptr;
    QList<PageData> pending_writes_;
    QComboBox *run_state_combo_ = nullptr;
    QVector<LabelBinding> label_bindings_;
    QVector<ButtonBinding> button_bindings_;
    QVector<ComboItemBinding> combo_item_bindings_;
    QVector<DetailSectionBinding> detail_section_bindings_;
    std::array<QVector<double>, kAi8DisplayChannels>
        measured_temperature_history_{};
    std::array<QVector<double>, kAi8DisplayChannels>
        measured_temperature_time_history_{};
    Ai8TemperatureControllerProtocol::LiveData latest_live_data_;
    QString backend_detail_;
    QString operation_status_;
    int run_state_unknown_item_index_ = -1;
    quint16 run_state_raw_ = 0;
    quint16 run_state_write_value_ = 0;
    bool run_state_write_requested_ = false;
    bool fpga_relay_ = false;
    bool fpga_page_read_pending_ = false;
    bool fpga_page_read_requested_ = false;
    std::array<bool, kAi8DisplayChannels> sp_dirty_{};
    std::array<bool, kAi8DisplayChannels> sp_known_{};
    std::array<bool, kAi8DisplayChannels> sp_confirmed_{};
    std::array<double, kAi8DisplayChannels> sp_draft_{};
    std::array<double, kAi8DisplayChannels> sp_actual_{};
    QLabel *sp_status_ = nullptr;
    QLabel *device_setpoint_label_ = nullptr;
    bool english_ = false;
    bool backend_connected_ = false;
    bool page_commands_enabled_ = true;
    bool page_operation_pending_ = false;
    QString page_commands_disabled_tooltip_;
    bool operation_succeeded_ = true;
    bool detail_sections_expanded_ = false;
};

class Ai8TemperatureOverviewPanel final : public QWidget
{
public:
    explicit Ai8TemperatureOverviewPanel(QWidget *parent = nullptr);

    void setEnglish(bool english);
    void applyLiveData(const Ai8TemperatureControllerProtocol::LiveData& liveData);

private:
    void refreshLabels();

    std::array<QLabel *, kAi8DisplayChannels> channel_labels_{};
    std::array<QLabel *, kAi8DisplayChannels> value_labels_{};
    std::array<QLabel *, kAi8DisplayChannels> target_labels_{};
    std::array<QLabel *, kAi8DisplayChannels> target_captions_{};
    std::array<QLabel *, kAi8DisplayChannels> current_captions_{};
    std::array<QLabel *, kAi8DisplayChannels> status_labels_{};
    std::array<Ai8TemperatureControllerProtocol::ChannelControlState, kAi8DisplayChannels> control_states_{};
    std::array<int, kAi8DisplayChannels> alarm_states_{-1, -1, -1, -1, -1, -1};
    Ai8TemperatureControllerProtocol::LiveData latest_live_data_;
    bool english_ = false;
};

} // namespace VaporView::Ground::Widgets
