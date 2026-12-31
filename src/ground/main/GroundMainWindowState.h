#pragma once

class H300ConfigPanel;

#include "ground/widgets/LayoutRefresh.h"
#include "LogRecord.h"
#include "ground/main/FlightMeasurements.h"
#include "ground/devices/RemoteConfigSession.h"
#include "ground/devices/FpgaControlSession.h"
#include "ground/devices/LocalDeviceConnectionController.h"
#include "ground/devices/RemoteSkyLinkConfig.h"
#include "ground/main/MainWindow.h"
#include "ground/main/UiLogModel.h"
#include "shared/session/NavigationStatusCsv.h"
#include "FpgaControlConfig.h"
#include "FpgaSensorAdapter.h"
#include "InternalEnvironmentSerialController.h"
#include "ground/session/GroundRecordingService.h"
#include "shared/session/RecordingSelection.h"
#include "ground/main/GatewaySettingsDialog.h"
#include <QSet>
#include <atomic>
#include <optional>
#include <utility>

#include "ground/navigation/NavigationStatusPanel.h"
#include "ground/navigation/SatelliteSignalPanel.h"
class WaterProfileAccumulator;
class UiTestReplayWindow;
class FpgaControlPage;
class QVBoxLayout;
namespace VaporView::Ground::Calibration { class WaterCalibrationPage; class CalibrationService; class RealtimePeakBus; }
namespace VaporView::Ground::Motion { class MotionControlPage; class HomeMotionPanel; }
class QThread;
class QSystemTrayIcon;
namespace VaporView::Ground::Devices { class FpgaDeviceController; }
namespace VaporView::Ground::Widgets { class SegmentedSwitchButton; }

#include <QElapsedTimer>
#include <QPointer>
namespace VaporView { class StorageManagerDialog; }
#include <QVariantMap>

namespace VaporView::Ground::Main
{

class RecordingStatusView;

enum class AppSidebarMode
{
    Collapsed,
    IconsOnly,
    Full
};

struct RemoteTelemetrySummarySections
{
    struct Item
    {
        QString label;
        QString value;
        QString valueWidthText;
        QString tooltip;
        bool hasData = false;
        bool compactAvailabilityValue = false;
        bool error = false;
    };

    QList<Item> rateItems;
    QList<Item> linkItems;
    QList<Item> linkStatusItems;
    QList<Item> deviceItems;
};

struct UiTestWidgetStateEntry
{
    QPointer<QWidget> widget;
    QVariantMap state;
};

struct DeviceConfigPageWidgets
{
    QMap<quint16, QList<QWidget *>> internal_sensor_rows;
    QWidget *page = nullptr;
    QLabel *serial_title_lbl = nullptr;
    QFrame *motion_card = nullptr;
    QPushButton *attenuator_tab = nullptr;
    QPushButton *stepper_tab = nullptr;
    QLabel *motion_title_lbl = nullptr;
    QVBoxLayout *motion_subcards_layout = nullptr;
    QLabel *sensor_transport_path_lbl = nullptr;
    QLabel *sky_telemetry_transport_lbl = nullptr;
    QLabel *sky_telemetry_port_lbl = nullptr;
    QLabel *sky_telemetry_baud_lbl = nullptr;
    QLabel *sky_telemetry_tcp_host_lbl = nullptr;
    QLabel *sky_telemetry_tcp_port_lbl = nullptr;
    QLabel *epsilon_lbl = nullptr;
    QLabel *ptb_lbl = nullptr;
    QLabel *hc2a_lbl = nullptr;
    QLabel *lidar_lbl = nullptr;
    QLabel *temperature_lbl = nullptr;
    QLabel *tec_remote_lbl = nullptr;
    QLabel *ai8_temperature_lbl = nullptr;
    QLabel *tcp_wave_lbl = nullptr;
    QLineEdit *tcp_wave_host_edit = nullptr;
    QSpinBox *tcp_wave_port_spin = nullptr;
    QCheckBox *tcp_wave_enabled_check = nullptr;
    QCheckBox *fpga_wave_enabled_check = nullptr;
    QLabel *tcp_wave_transport_hint_lbl = nullptr;
    QLabel *device_header_lbl = nullptr;
    QLabel *port_header_lbl = nullptr;
    QLabel *baud_header_lbl = nullptr;
    QLabel *rate_header_lbl = nullptr;
    QLabel *enabled_header_lbl = nullptr;
    QLabel *source_header_lbl = nullptr;
    QLabel *action_header_lbl = nullptr;
    QLabel *epsilon_rate_lbl = nullptr;
    QLabel *ptb_rate_lbl = nullptr;
    QLabel *hc2a_rate_lbl = nullptr;
    QLabel *lidar_rate_lbl = nullptr;
    QLabel *temperature_rate_lbl = nullptr;
    QLabel *tec_remote_rate_lbl = nullptr;
    QLabel *ai8_temperature_rate_lbl = nullptr;
    QWidget *sky_telemetry_row_widget = nullptr;
    QFrame *data_telemetry_summary_card = nullptr;
    H300ConfigPanel *h300Panel = nullptr;
    QLabel *data_telemetry_summary_title_lbl = nullptr;
    QFrame *data_telemetry_summary_source_pill = nullptr;
    QGroupBox *remote_sky_config_card = nullptr;
    QLabel *remote_sky_config_title_lbl = nullptr;
    QLabel *remote_sky_services_title_lbl = nullptr;
    QLabel *remote_sky_sync_title_lbl = nullptr;
    QLabel *remote_sky_advanced_title_lbl = nullptr;
    QLabel *remote_sky_config_status_lbl = nullptr;
    QLabel *remote_sky_wave_downsample_lbl = nullptr;
    struct PreviewFields {
        QLabel *ratioLabel = nullptr;
        QLabel *rateLabel = nullptr;
        QSpinBox *ratio = nullptr;
        QDoubleSpinBox *rate = nullptr;
    } adcPreview, dliaPreview;
    QLabel *remote_sky_telemetry_basic_lbl = nullptr;
    QLabel *remote_sky_telemetry_feature_lbl = nullptr;
    QLabel *remote_sky_telemetry_waveform_lbl = nullptr;
    QLabel *remote_sky_telemetry_heartbeat_lbl = nullptr;
    QLabel *remote_sky_telemetry_status_lbl = nullptr;
    QVBoxLayout *data_telemetry_rate_summary_layout = nullptr;
    QVBoxLayout *data_telemetry_link_summary_layout = nullptr;
    QVBoxLayout *data_telemetry_device_summary_layout = nullptr;
    QWidget *serial_card = nullptr;
    QMap<VaporView::SkyDeviceId, QFrame *> device_capsules;
    QPushButton *restore_defaults_btn = nullptr;
    QLabel *restore_defaults_hint_lbl = nullptr;
    QPushButton *auto_detect_ports_btn = nullptr;
    QComboBox *sky_telemetry_transport_combo = nullptr;
    QComboBox *sensor_transport_path_combo = nullptr;
    QComboBox *sky_telemetry_port_combo = nullptr;
    QComboBox *sky_telemetry_baud_combo = nullptr;
    QComboBox *sky_telemetry_tcp_host_combo = nullptr;
    QSpinBox *sky_telemetry_tcp_port_spin = nullptr;
    QComboBox *epsilon_port_combo = nullptr;
    QComboBox *epsilon_baud_combo = nullptr;
    QComboBox *epsilon_rate_combo = nullptr;
    QPushButton *epsilon_packet_rates_btn = nullptr;
    QComboBox *ptb_port_combo = nullptr;
    QComboBox *ptb_baud_combo = nullptr;
    QComboBox *ptb_source_combo = nullptr;
    QComboBox *hc2a_port_combo = nullptr;
    QComboBox *hc2a_baud_combo = nullptr;
    QComboBox *hc2a_source_combo = nullptr;
    QComboBox *lidar_port_combo = nullptr;
    QComboBox *lidar_baud_combo = nullptr;
    QComboBox *temperature_port_combo = nullptr;
    QComboBox *tec_remote_port_combo = nullptr;
    QComboBox *temperature_baud_combo = nullptr;
    QComboBox *tec_remote_baud_combo = nullptr;
    QComboBox *ai8_temperature_port_combo = nullptr;
    QComboBox *ai8_temperature_baud_combo = nullptr;
    QComboBox *ptb_rate_combo = nullptr;
    QComboBox *hc2a_rate_combo = nullptr;
    QComboBox *lidar_rate_combo = nullptr;
    QComboBox *temperature_rate_combo = nullptr;
    QComboBox *tec_remote_rate_combo = nullptr;
    QComboBox *ai8_temperature_rate_combo = nullptr;
    QCheckBox *epsilon_enabled_check = nullptr;
    QCheckBox *ptb_enabled_check = nullptr;
    QCheckBox *hc2a_enabled_check = nullptr;
    QCheckBox *lidar_enabled_check = nullptr;
    QCheckBox *temperature_enabled_check = nullptr;
    QCheckBox *tec_remote_enabled_check = nullptr;
    QCheckBox *ai8_temperature_enabled_check = nullptr;
    QSpinBox *remote_sky_wave_downsample_spin = nullptr;
    QDoubleSpinBox *remote_sky_telemetry_basic_spin = nullptr;
    QDoubleSpinBox *remote_sky_telemetry_feature_spin = nullptr;
    QDoubleSpinBox *remote_sky_telemetry_waveform_spin = nullptr;
    QDoubleSpinBox *remote_sky_telemetry_heartbeat_spin = nullptr;
    QDoubleSpinBox *remote_sky_telemetry_status_spin = nullptr;
    QPushButton *remote_sky_read_btn = nullptr;
    QPushButton *remote_sky_apply_btn = nullptr;
    QPushButton *remote_sky_save_btn = nullptr;
    QPlainTextEdit *remote_sky_raw_json_edit = nullptr;
    QToolButton *epsilon_remote_action_btn = nullptr;
    QWidget *epsilon_remote_buttons_widget = nullptr;
    QToolButton *ptb_remote_action_btn = nullptr;
    QWidget *ptb_remote_buttons_widget = nullptr;
    QToolButton *hc2a_remote_action_btn = nullptr;
    QWidget *hc2a_remote_buttons_widget = nullptr;
    QToolButton *lidar_remote_action_btn = nullptr;
    QWidget *lidar_remote_buttons_widget = nullptr;
    QToolButton *temperature_remote_action_btn = nullptr;
    QToolButton *tec_remote_remote_action_btn = nullptr;
    QWidget *temperature_remote_buttons_widget = nullptr;
    QWidget *tec_remote_remote_buttons_widget = nullptr;
    QToolButton *ai8_temperature_remote_action_btn = nullptr;
    QWidget *ai8_temperature_remote_buttons_widget = nullptr;
    QToolButton *tcp_wave_remote_action_btn = nullptr;
    QWidget *tcp_wave_remote_buttons_widget = nullptr;
};

struct MainWindowState
{
    Navigation::SatelliteSignalFeed satellite_signals_;
    Devices::RemoteConfigSession remote_config_session_;
    QStringList remote_sky_serial_ports_;
    std::function<void(QString)> remote_config_apply_completion_;
    quint16 virtual_fpga_port_ = 0;
    Devices::FpgaControlSession fpga_session_;
    quint32 fpga_extensions_=0;
    bool fpga_tec103_connected_=false;
    bool fpga_tec103_identifying_=false;
    std::function<void(const QJsonObject&)> fpga_instrument_reply_;
    struct FpgaQueuedAction {
        std::function<void()> run;
        std::function<void(const QString&)> cancel;
        std::function<bool()> canRun;
        bool remote, simulation;
        quint64 linkGeneration;
        std::chrono::steady_clock::time_point deadline;
    };
    QList<FpgaQueuedAction> fpga_action_queue_;
    std::shared_ptr<std::atomic<quint64>> fpga_local_dispatch_generation_=std::make_shared<std::atomic<quint64>>(0);
    QTimer *fpga_action_timer_ = nullptr;
    QSet<VaporView::SkyDeviceId> fpga_pending_home_actions_;
    QByteArray fpga_rtcm_buffer_;
    QList<QPair<qint64,QJsonObject>> fpga_rtcm_queue_;
    bool fpga_rtcm_busy_=false;
    quint64 fpga_instrument_sequence_=0;

    MainWindowState();
    ~MainWindowState();

    QWidget *central_widget_;
    QVBoxLayout *main_layout_;
    QFrame *window_border_top_;
    QFrame *window_border_right_;
    QFrame *window_border_bottom_;
    QFrame *window_border_left_;
    QVector<QWidget *> window_resize_handles_;
    QWidget *custom_title_bar_;
    QLabel *custom_logo_label_;
    QLabel *custom_title_label_;
    QLabel *ui_test_mode_badge_;
    QToolButton *title_menu_btn_;
    QToolButton *title_language_btn_;
    QToolButton *log_side_panel_toggle_btn_;
    QToolButton *window_minimize_btn_;
    QToolButton *window_maximize_btn_;
    QToolButton *window_close_btn_;

    VaporView::Ground::Widgets::EpsilonPanel *epsilon_panel_;
    GnssPanel *gnss_panel_;
    ImuPanel *imu_panel_;
    PtbPanel *ptb_panel_;
    Hc2aPanel *hc2a_panel_;
    LidarPanel *lidar_panel_;
    TemperatureControllerPanel *temperature_controller_panel_;
    VaporView::Ground::Widgets::Ai8TemperatureControllerPanel *ai8_temperature_controller_panel_;
    std::unique_ptr<VaporView::Ground::Widgets::DevicePanelCoordinator> device_panel_coordinator_;

    QListView *log_list_view_;
    QLineEdit *log_search_edit_;
    UiLogModel *log_model_;
    UiLogFilterProxyModel *log_filter_proxy_;
    UiLogItemDelegate *log_item_delegate_;
    QTimer *log_flush_timer_;
    QWidget *log_new_entries_row_;
    QWidget *epsilon_reconfigure_progress_row_;
    QLabel *epsilon_reconfigure_progress_label_;
    QProgressBar *epsilon_reconfigure_progress_bar_;
    QTimer *epsilon_reconfigure_progress_timer_;
    QPushButton *log_new_entries_btn_;
    QToolButton *log_search_btn_;
    QMenu *log_search_menu_;
    QToolButton *log_filter_btn_;
    QToolButton *log_clear_btn_;
    QFrame *recording_status_card_;
    QLabel *recording_status_title_lbl_;
    RecordingStatusView *recording_status_view_;
    QToolButton *recording_channel_details_ = nullptr;
    QComboBox *gnss_port_combo_;
    QComboBox *imu_port_combo_;
    QComboBox *gnss_baud_combo_;
    QComboBox *imu_baud_combo_;
    QAction *telemetry_link_btn_ = nullptr;
    QAction *connect_btn_;
    QAction *cancel_connect_btn_;
    QAction *disconnect_btn_;
    QAction *scheduled_recording_action_;
    QAction *start_recording_btn_;
    QAction *pause_recording_btn_;
    QAction *stop_recording_btn_;
    QAction *refresh_ports_btn_;
    QAction *lang_action_;
    QAction *theme_toggle_action_;
    QAction *log_filter_ack_action_;
    QAction *log_filter_config_action_;
    QAction *log_filter_connection_action_;
    QAction *log_filter_recording_action_;
    QAction *log_filter_source_category_action_;
    QAction *log_filter_debug_action_;
    QAction *log_filter_warning_action_;
    QAction *log_filter_qt_action_;
    QAction *clear_log_action_;
    QAction *session_viewer_action_;
    QAction *ui_test_mode_action_;
    QActionGroup *ui_test_scenario_group_;
    QAction *ui_test_normal_action_;
    QAction *ui_test_partial_failure_action_;
    QAction *ui_test_stalled_action_;
#ifdef VAPORVIEW_HAS_OSGEARTH
    QAction *map3d_action_;
    QAction *map3d_diagnostics_action_;
#endif
    QAction *epsilon_reconfigure_action_;
    QAction *epsilon_rtcm_port_action_;
    QAction *epsilon_packet_rates_action_;
    QAction *recording_directory_action_;
    QAction *exit_action_;
    QAction *gateway_action_ = nullptr;
    QAction *gateway_show_action_ = nullptr;
    QSystemTrayIcon *gateway_tray_ = nullptr;
    GatewaySettings gateway_settings_;
    bool gateway_exit_requested_ = false;
    QAction *check_updates_action_;
    QAction *about_action_;
    QActionGroup *font_scale_group_;
    QAction *font_tiny_action_;
    QAction *font_extra_small_action_;
    QAction *font_small_action_;
    QAction *font_normal_action_;
    QAction *font_large_action_;
    QAction *font_extra_large_action_;
    QMenu *data_menu_;
    QMenu *devices_menu_;
    QMenu *view_menu_;
    QMenu *developer_menu_;
    QAction *developer_options_action_ = nullptr;
    QMenu *font_menu_;
    QMenu *language_menu_;
    QMenu *help_menu_;
    QMenu *recording_rate_menu_;
    VaporView::SingleLevelPopupMenu *log_filter_menu_;
    QFrame *title_application_panel_;
    QFrame *title_application_sub_panel_;
    QFrame *title_application_nested_panel_;

    QSplitter *app_layout_splitter_;
    QSplitter *main_content_splitter_;
    QSplitter *home_overview_splitter_;
    QWidget *home_temperature_overview_column_;
    QWidget *app_sidebar_;
    QButtonGroup *app_nav_button_group_;
    QPushButton *home_nav_btn_;
    QPushButton *waveform_nav_btn_ = nullptr;
    QPushButton *temperature_nav_btn_;
    VaporView::Ground::Motion::MotionControlPage *motion_page_ = nullptr;
    VaporView::Ground::Motion::HomeMotionPanel *home_motion_panel_ = nullptr;
    QVBoxLayout *home_motion_subcards_layout_ = nullptr;
    QPushButton *rtk_config_nav_btn_;
    QPushButton *device_config_nav_btn_;
    QPushButton *fpga_nav_btn_ = nullptr;
    FpgaControlPage *fpga_page_ = nullptr;
    QPushButton *water_calibration_nav_btn_ = nullptr;
    VaporView::Ground::Calibration::WaterCalibrationPage *water_calibration_page_ = nullptr;
    FpgaControlConfig fpga_config_;
    QMap<int, QMap<quint16, QJsonObject>> fpga_sensor_drafts_;
    bool fpga_connected_ = false;
    bool fpga_ready_ = false;
    bool fpga_busy_ = false;
    bool fpga_forwarding_rtcm_ = false;
    bool fpgaUiBusy() const { return fpga_busy_ && !fpga_forwarding_rtcm_; }
    bool fpga_replaying_ = false;
    bool fpga_epsilon_config_paused_ = false;
    QElapsedTimer fpga_ppk_missing_since_;
    bool fpga_ppk_warned_ = false;
    bool fpga_epsilon_status_fresh_ = false;
    std::optional<VaporView::FpgaSensor::EpsilonDisplayPosition> fpga_display_position_;
    bool fpga_position_valid_ = false;
    bool fpga_velocity_valid_ = false;
    std::chrono::steady_clock::time_point fpga_position_time_{};
    std::chrono::steady_clock::time_point fpga_velocity_time_{};
    QSet<quint16> fpga_sources_;
    QMap<quint16, double> fpga_sensor_rates_;
    QMap<quint32, quint32> fpga_registers_, fpga_sim_registers_;
    bool fpga_sim_ready_ = false, fpga_sim_busy_ = false;
    QMap<quint16,std::chrono::steady_clock::time_point> fpga_wave_times_;
    quint16 fpga_sim_pressure_source_ = 0x40;
    VaporView::SkyDeviceId fpga_home_action_device_ = VaporView::SkyDeviceId::All;
    bool fpga_home_action_started_ = false;
    bool fpga_home_raw_start_pending_ = false;
    VaporView::SkyDeviceId fpga_home_connect_device_ = VaporView::SkyDeviceId::All;
    QList<VaporView::SkyDeviceId> fpga_home_connect_queue_;
    // Desired bulk-connect selection, independent of CONTROL readback and Direct presets.
    QSet<quint16> fpga_home_disabled_sources_[2]; // local / remote; source 0 is ADC/DLIA
    std::mutex fpga_snapshot_mutex_;
    VaporView::Ground::Session::GroundSensorSnapshot fpga_recording_snapshot_;
    VaporView::Ai8TemperatureControllerProtocol::LiveData fpga_ai8_live_;
    bool fpga_ai8_ui_dirty_ = false;
    bool fpga_rd105_ui_dirty_ = false;
    QStackedWidget *main_page_stack_;
    AppSidebarMode app_sidebar_mode_;
    bool app_sidebar_adjusting_;
    int app_sidebar_drag_width_;
    bool app_sidebar_drag_width_valid_;
    int last_app_sidebar_visible_width_;
    bool custom_logo_hovered_;
    bool hover_sync_pending_ = false;
    bool hover_participants_cached_ = false;
    bool app_deactivated_ = false;
    QVector<QPointer<QToolButton>> cached_title_hover_buttons_;
    QVector<QPointer<QPushButton>> cached_sidebar_hover_buttons_;
#ifdef VAPORVIEW_MAIN_WINDOW_TESTING
    int hover_sync_execution_count_ = 0;
#endif
    QWidget *home_page_;
    QWidget *temperature_page_;
    VaporView::Ground::Navigation::CombinationNavigationPage *combination_navigation_page_;
    VaporView::Ground::Navigation::EpsilonConfigPanel *epsilon_config_panel_;
    DeviceConfigPageWidgets device_config_;
    QScrollArea *main_cards_scroll_area_;
    QGroupBox *config_group_;
    QGroupBox *data_group_;
    QWidget *sensor_row_widget_;
    QWidget *home_sensor_column_;
    QHBoxLayout *sensor_layout_;
    QSplitter *sensor_card_splitter_;
    QWidget *log_side_panel_;
    QFrame *log_group_;
    QGroupBox *tcp_wave_group_;
    QGroupBox *epsilon_group_;
    QGroupBox *home_motion_card_;
    QGroupBox *gnss_group_;
    QGroupBox *imu_group_;
    QGroupBox *ptb_group_;
    QGroupBox *hc2a_group_;
    QGroupBox *env_group_;
    QGroupBox *temperature_overview_group_;
    QGroupBox *ai8_temperature_overview_group_;
    QGroupBox *temperature_controller_group_;
    QGroupBox *ai8_temperature_controller_group_;
    QGroupBox *lidar_group_;

    QLabel *home_epsilon_status_lbl_;
    QLabel *home_ptb_status_lbl_;
    QLabel *home_hc2a_status_lbl_;
    QLabel *home_lidar_status_lbl_;
    QLabel *home_temperature_status_lbl_;
    QLabel *home_tec_remote_lbl_ = nullptr;
    QToolButton *home_tec_remote_btn_ = nullptr;
    QJsonObject local_tec103_ports_;
    QLabel *home_wave_status_lbl_;
    QLabel *home_ai8_temperature_status_lbl_;
    QLabel *home_bmp390_status_lbl_;
    QLabel *home_sht45_status_lbl_;
    QLabel *home_motion_status_lbl_ = nullptr;
    QToolButton *home_epsilon_action_btn_;
    QToolButton *home_ptb_action_btn_;
    QToolButton *home_hc2a_action_btn_;
    QToolButton *home_lidar_action_btn_;
    QToolButton *home_temperature_action_btn_;
    QToolButton *home_wave_action_btn_;
    QToolButton *home_ai8_temperature_action_btn_;
    QToolButton *home_bmp390_action_btn_;
    QToolButton *home_sht45_action_btn_;
    QToolButton *home_motion_action_btn_ = nullptr;
    QToolButton *home_motion_title_action_btn_ = nullptr;
    qint64 home_motion_action_spinner_started_ms_ = 0;
    qint64 home_motion_action_spinner_until_ms_ = 0;
    bool home_motion_disconnecting_ = false;
    QWidget *data_telemetry_summary_card_;
    QFrame *data_telemetry_summary_source_pill_;
    QVBoxLayout *data_telemetry_summary_layout_;
    QVBoxLayout *data_telemetry_link_summary_layout_;
    struct HomeDeviceDataState {
        qint64 connectedSinceMs = 0;
        bool receivedData = false;
    };
    QHash<VaporView::SkyDeviceId, HomeDeviceDataState> home_device_data_state_;
    QSet<quint16> home_online_fpga_sensors_;
    QMap<quint16, std::chrono::steady_clock::time_point> fpga_sensor_times_;
    qint64 local_ai8_sample_ms_ = 0;
    QLabel *log_inline_title_lbl_;
    QLabel *epsilon_inline_title_lbl_;
    QLabel *gnss_inline_title_lbl_;
    QLabel *imu_inline_title_lbl_;
    QLabel *env_inline_title_lbl_;
    QLabel *env_lidar_status_icon_;
    QLabel *env_ptb_status_icon_;
    QLabel *env_hc2a_status_icon_;
    QLabel *temperature_overview_inline_title_lbl_;
    QLabel *ai8_temperature_overview_inline_title_lbl_;
    QWidget *internal_environment_row_ = nullptr;
    QLabel *internal_environment_names_[3] = {};
    QLabel *internal_environment_values_[3] = {};
    int internal_environment_context_ = -1;
    QMap<quint16, VaporView::FpgaSensor::Reading> internal_environment_;
    QMap<quint16, std::chrono::steady_clock::time_point> internal_environment_times_;
    QLabel *temperature_controller_inline_title_lbl_;
    QLabel *ai8_temperature_controller_inline_title_lbl_;
    QComboBox *temperature_title_port_combo_;
    QComboBox *ai8_temperature_title_port_combo_;
    QToolButton *temperature_title_action_btn_;
    QToolButton *ai8_temperature_title_action_btn_;
    QLabel *ai8_temperature_title_status_lbl_;
    VaporView::Ground::Widgets::TemperatureControllerOverviewPanel *temperature_overview_panel_;
    VaporView::Ground::Widgets::Ai8TemperatureOverviewPanel *ai8_temperature_overview_panel_;
    QLabel *config_inline_title_lbl_;
    VaporView::Ground::Widgets::SourceModeOverviewSwitchButton *source_mode_switch_;
    VaporView::Ground::Widgets::SegmentedSwitchButton *sensor_transport_switch_;
    QFrame *developer_switch_separator_ = nullptr;

    QComboBox *data_source_mode_combo_;
    QComboBox *imu_format_combo_;
    QPushButton *imu_apply_btn_;
    QPushButton *imu_hi91_btn_;
    QPushButton *imu_hi92_btn_;
    QPushButton *imu_baud_115200_btn_;
    QPushButton *imu_baud_921600_btn_;
    QPushButton *imu_rate_100_btn_;
    QPushButton *imu_rate_200_btn_;
    QPushButton *imu_rate_500_btn_;
    QPushButton *imu_rate_1000_btn_;

    std::unique_ptr<VaporView::Ground::Devices::LocalDeviceConnectionController> local_connection_controller_;
    std::unique_ptr<VaporView::InternalEnvironmentSerialController> internal_serial_controller_;
    std::unique_ptr<VaporView::Ground::Devices::LocalConnectionCoordinator> local_connection_coordinator_;
    VaporView::Ground::Devices::LocalDeviceConfig local_device_config_;
    VaporView::Ground::Devices::RemoteSkyLinkConfig remote_sky_link_config_;
    std::unique_ptr<VaporView::Ground::Session::GroundRecordingService> recording_service_;
    std::atomic_bool recording_status_update_pending_{false};
    std::shared_ptr<VaporView::Ground::Calibration::CalibrationService> calibration_service_;
    std::unique_ptr<VaporView::Ground::Calibration::RealtimePeakBus> calibration_peak_bus_;
    std::unique_ptr<VaporView::Ground::Session::RecordingScheduleController> recording_schedule_controller_;
    VaporView::Session::RecordingSelection scheduled_recording_selection_;

    QTimer *refresh_timer_;
    QTimer *scheduled_recording_timer_;
    QTimer *home_device_action_spinner_timer_;

    VaporView::EpsilonData current_epsilon_;
    quint32 current_remote_epsilon_validity_flags_ = 0;
    VaporView::GnssData current_gnss_;
    VaporView::ImuData current_imu_;
    // A real remote relay can send raw auxiliary readings between Basic packets.
    bool ptb_from_raw_fpga_ = false;
    bool hc2a_from_raw_fpga_ = false;
    bool lidar_from_raw_fpga_ = false;
    std::optional<std::pair<bool, VaporView::SensorTransportPath>> external_sensor_route_;
    VaporView::PtbData current_ptb_;
    VaporView::Hc2aData current_hc2a_;
    VaporView::LidarData current_lidar_;
    VaporView::TemperatureControllerData current_temperature_controller_;

    bool is_english_;
    LogUiViewMode default_log_view_mode_;
    LogUiViewMode log_view_mode_;
    bool log_auto_follow_enabled_;
    bool log_hide_source_category_enabled_;
    int log_new_visible_count_;
    int log_unread_warning_count_;
    int log_unread_error_count_;
    int log_unread_status_count_;
    quint64 pending_ui_log_records_dropped_;
    bool log_bottom_follow_scheduled_;
    bool language_switch_in_progress_;
    bool restoring_persistent_settings_;
    bool has_inline_progress_log_;
    bool connection_attempt_in_progress_;
    bool port_detection_in_progress_;
    bool epsilon_reconfigure_in_progress_;
    bool epsilon_reconfigure_progress_visible_;
    int epsilon_reconfigure_progress_current_;
    int epsilon_reconfigure_progress_total_;
    QString epsilon_reconfigure_progress_stage_;
    QElapsedTimer epsilon_reconfigure_progress_elapsed_;
    bool is_connected_;
    UiTestReplayWindow *ui_test_source_window_ = nullptr;
    bool session_replay_ = false;
    VaporView::Ground::Navigation::NavigationStatusSnapshot replay_navigation_;
    bool ui_test_mode_enabled_;
    bool ui_test_epsilon_operation_pending_ = false;
    quint64 ui_test_epsilon_operation_generation_ = 0;
    VaporView::EpsilonMaintenanceAction ui_test_epsilon_maintenance_action_ = VaporView::EpsilonMaintenanceAction::Level;
    bool ui_test_application_closing_;
    bool ui_test_connection_in_progress_;
    int ui_test_recording_state_;
    qint64 ui_test_recording_started_ms_;
    qint64 ui_test_recording_elapsed_ms_;
    qint64 ui_test_started_ms_;
    int ui_test_saved_page_index_;
    int ui_test_saved_sidebar_width_;
    int ui_test_saved_font_scale_percent_;
    bool ui_test_saved_dark_theme_enabled_;
    VaporView::SensorTransportPath ui_test_saved_local_sensor_transport_path_;
    VaporView::SensorTransportPath ui_test_saved_remote_sensor_transport_path_;
    bool ui_test_session_viewer_existed_;
#ifdef VAPORVIEW_HAS_OSGEARTH
    bool ui_test_map3d_window_existed_;
#endif
    QString ui_test_saved_recording_directory_;
    QVector<QPointer<QWidget>> ui_test_existing_top_levels_;
    QVector<UiTestWidgetStateEntry> ui_test_widget_states_;
    std::unique_ptr<VaporView::Ground::Devices::UiTestDataModel> ui_test_model_;
    bool compact_home_layout_;
    int epsilon_content_height_;
    int home_navigation_motion_content_width_ = 0;
    bool responsive_home_layout_refresh_pending_;
    bool updating_home_layout_ = false;
    bool updating_overview_height_ = false;
    bool overview_height_pending_ = false;
    bool updating_device_summary_ = false;
    bool log_side_panel_width_initialized_;
    bool log_side_panel_collapsed_;
    int last_log_side_panel_width_;
    bool remote_sky_mode_;
    bool remote_sky_online_;
    bool remote_connect_devices_pending_ = false;
    bool remote_sky_config_raw_mode_;
    bool remote_sky_config_updating_ui_;
    QTimer *remote_config_read_timer_ = nullptr;
    bool remote_serial_detection_pending_ = false;
    quint16 remote_serial_detection_seq_ = 0;
    quint16 remote_serial_detection_cancel_seq_ = 0;
    QString remote_sky_config_status_text_;
    bool remote_sky_config_status_error_;
    bool remote_wave_stream_requested_;
    bool remote_wave_stream_enable_pending_;
    bool remote_wave_stream_auto_start_;
    bool remote_wave_connect_after_config_read_;
    bool remote_wave_connect_after_config_apply_;
    QString remote_wave_pending_host_;
    int remote_wave_pending_port_;
    int remote_recording_state_;
    QSet<VaporView::SkyDeviceId> home_device_disconnecting_;
    bool fpga_config_refresh_pending_ = false;
    QHash<VaporView::SkyDeviceId, qint64> home_device_action_spinner_until_ms_;
    QHash<VaporView::SkyDeviceId, qint64> home_device_action_spinner_started_ms_;
    std::unique_ptr<VaporView::Ground::Devices::RemoteSkyController> remote_sky_controller_;
    std::unique_ptr<VaporView::Ground::Gateway::GatewayService> gateway_service_;
    std::unique_ptr<VaporView::Ground::Devices::Ai8DeviceSession> ai8_device_session_;
    std::unique_ptr<VaporView::Ground::Devices::EpsilonDeviceSession> epsilon_device_session_;
    QString epsilon_settings_target_;
    std::map<std::string, double> epsilon_settings_device_values_;
    std::unique_ptr<VaporView::Ground::Devices::Rd105DeviceSession> rd105_device_session_;
    QHash<quint16, VaporView::PeakSearchRange> remote_peak_search_commands_;
#ifdef VAPORVIEW_HAS_OSGEARTH
    std::unique_ptr<VaporView::Ground::Map3DController> map3d_controller_;
    std::uint32_t map3d_calibration_epoch_ = 0;
    QString map3d_calibration_sha_, map3d_water_unit_;
#endif
    VaporView::TelemetryStatus remote_status_;
    bool remote_ai8_fault_metadata_ = false;
    bool remote_ai8_system_fault_ = false;
    VaporView::Session::NavigationStatusChangeTracker navigation_status_changes_;
    VaporView::TelemetryStatus last_remote_recording_status_;
    bool has_last_remote_recording_status_;
    std::atomic<bool> cancel_connection_requested_;
    std::function<void(VaporView::CommandId)> local_temperature_command_test_observer_;
    std::thread port_detection_thread_;
    int font_scale_percent_;
    bool dark_theme_enabled_;
    double base_font_point_size_;
    QString base_style_sheet_;
    QSize base_window_size_;
    QSize base_minimum_window_size_;
    QRect normal_window_geometry_;
    int epsilon_sample_rate_;
    int gnss_sample_rate_;
    int imu_sample_rate_;
    int ptb_sample_rate_;
    int hc2a_sample_rate_;
    int lidar_sample_rate_;
    int temperature_sample_rate_;
    int recording_export_rate_hz_;
    int imu_recording_rate_hz_;
    int waveform_recording_rate_hz_;
    QVector<VaporView::LogRecord> pending_ui_log_records_;
    QString recording_directory_;

    QAction *rtk_config_action_;
    RtkConfigDialog *rtk_config_dialog_;
    bool rtk_service_running_;
    std::shared_ptr<WaterProfileAccumulator> water_profile_;
    FlightMeasurements flight_measurements_;
    struct ProfileReading { QString id; double value; };
    QMultiMap<quint64,ProfileReading> pending_profile_;
    QString flight_calibration_key_, sent_preview_calibration_;
#ifdef VAPORVIEW_HAS_OSGEARTH
    QMap<quint64, VaporView::EpsilonData> pending_positions_;
#endif
    quint64 last_flight_position_us_=0;
    bool remote_profile_session_open_ = false;
    QString remote_profile_session_name_;
    TcpWavePanel *tcp_wave_panel_;
    QPointer<VaporView::StorageManagerDialog> storage_manager_;
    SessionViewerWindow *session_viewer_window_;
};

} // namespace VaporView::Ground::Main
