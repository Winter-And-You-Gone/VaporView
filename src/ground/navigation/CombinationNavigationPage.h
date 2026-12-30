#ifndef VAPORVIEW_COMBINATION_NAVIGATION_PAGE_H_
#define VAPORVIEW_COMBINATION_NAVIGATION_PAGE_H_

#include "ground/navigation/NavigationStatusPanel.h"

#include <QPointer>
#include <QWidget>

#include <functional>

class QButtonGroup;
class QEvent;
namespace VaporView::Ground::Widgets { class NavigationThumb; }
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QVBoxLayout;
class QTimer;

namespace VaporView::Ground::Navigation
{

class EpsilonConfigPanel;
class SatelliteSignalPanel;

QPushButton *createNavigationSectionButton(QWidget *parent);

class CombinationNavigationPage final : public QWidget
{
    Q_OBJECT

public:
    enum class Section
    {
        Status = 0,
        Epsilon = 1,
        Differential = 2,
        Satellites = 3,
    };
    Q_ENUM(Section)

    using StatusSnapshot = NavigationStatusSnapshot;

    using StatusProvider = std::function<StatusSnapshot()>;

    explicit CombinationNavigationPage(QWidget *differentialPage, QWidget *parent = nullptr);

    Section currentSection() const;
    QWidget *differentialPage() const;
    EpsilonConfigPanel *epsilonConfigPanel() const;
    SatelliteSignalPanel *satellitePanel() const { return satellite_panel_; }
    void setCurrentSection(Section section);
    void setBt982Mode(bool enabled);
    bool bt982Mode() const { return bt982_mode_; }
    void showStatusPage();
    void showDifferentialPage();
    void setEnglish(bool english);
    void setStatusProvider(StatusProvider provider);
    void setStatusSnapshot(const StatusSnapshot& snapshot);
    void refreshStatus();

signals:
    void currentSectionChanged(VaporView::Ground::Navigation::CombinationNavigationPage::Section section);

protected:
    void changeEvent(QEvent *event) override;

private:
    QWidget *createStatusPage();
    void updateTexts();
    void applyAppearance();
    void activateNavigationPage(Section section, QPushButton *selection);

    bool bt982_mode_ = false;
    bool is_english_ = false;
    QButtonGroup *section_group_ = nullptr;
    QPushButton *status_button_ = nullptr;
    QPushButton *epsilon_button_ = nullptr;
    QPushButton *differential_button_ = nullptr;
    QPushButton *satellite_button_ = nullptr;
    SatelliteSignalPanel *satellite_panel_ = nullptr;
    QWidget *navigation_row_ = nullptr;
    QWidget *navigation_track_ = nullptr;
    Widgets::NavigationThumb *navigation_selection_thumb_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QWidget *status_page_ = nullptr;
    QScrollArea *status_scroll_ = nullptr;
    QVBoxLayout *status_layout_ = nullptr;
    QScrollArea *rtk_scroll_ = nullptr;
    NavigationStatusPanel *status_panel_ = nullptr;
    QWidget *epsilon_page_ = nullptr;
    QPointer<QWidget> differential_page_;
    QTimer *status_refresh_timer_ = nullptr;
    StatusProvider status_provider_;
    StatusSnapshot status_snapshot_;

    EpsilonConfigPanel *epsilon_config_panel_ = nullptr;
};

} // namespace VaporView::Ground::Navigation

#endif
