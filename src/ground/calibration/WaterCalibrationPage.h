#pragma once
#include <QWidget>
#include <memory>

namespace VaporView::Ground::Calibration
{
class CalibrationService;
class WaterCalibrationPage final : public QWidget
{
public:
    explicit WaterCalibrationPage(QWidget *parent = nullptr, const QString& installationDirectory = {},
                                  std::shared_ptr<CalibrationService> service = {});
    ~WaterCalibrationPage() override;
    void setTheme(bool dark, int fontScalePercent = 100);
    std::shared_ptr<CalibrationService> service() const;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *) override;
    void showEvent(QShowEvent *) override;
private:
    struct State;
    std::unique_ptr<State> state_;
    void refresh(bool reloadTaskInputs = false);
    void refreshSteps(bool force = false);
    void refreshReview();
    void refreshFitPreview();
    void refreshCompensation();
    QWidget *createManualPanel();
    void setManualMode(bool enabled);
    void refreshManualPreview();
    void refreshFileWorkspace(bool forceInspection = false, bool announce = false);
};
}
