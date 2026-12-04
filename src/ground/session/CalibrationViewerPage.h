#pragma once

#include "ground/calibration/CalibrationProject.h"
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QTableView;

namespace VaporView::Ground::SessionUi
{
class CalibrationCycleModel;
class SessionPeakPlotWidget;
class SessionWavePlotWidget;

class CalibrationViewerPage final : public QWidget
{
public:
    CalibrationViewerPage(QString filename, Calibration::CalibrationProject project,
                          bool english, QWidget *parent);
    void setEnglish(bool english);
    void setEvidenceDirectory(const QString& directory);

private:
    void selectStage();
    void selectCycle();
    void displayComponent();

    Calibration::CalibrationProject project_;
    QStringList directories_;
    bool english_;
    quint64 request_ = 0;
    bool reading_ = false;
    QString preferredComponent_ = QStringLiteral("H2");
    FpgaWave::CompletedStream stream_;
    QComboBox *stage_, *wave_, *component_;
    QLabel *summary_, *status_, *peakTitle_;
    QPushButton *locate_;
    QTableView *cycles_;
    CalibrationCycleModel *model_;
    SessionWavePlotWidget *plot_;
    SessionPeakPlotWidget *peakPlot_;
};
}
