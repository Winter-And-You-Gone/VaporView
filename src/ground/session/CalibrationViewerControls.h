#pragma once

#include "ground/calibration/CalibrationProject.h"
#include "shared/session/CalibrationWaves.h"
#include "SessionViewerPages.h"
#include <QWidget>
#include <QTimer>

class QComboBox;
class QLabel;
class QPushButton;

namespace VaporView::Ground::SessionUi
{


class CalibrationViewerControls final : public QWidget
{
public:
    CalibrationViewerControls(QString filename, Calibration::CalibrationProject project,
                          SessionWaveformWidget* waves, SessionDeviceDataWidget* table, QWidget *parent);
    void selectRow(int row);
    const QVector<qint64>& cycleIds() const { return cycleIds_; }
    std::function<bool(QString, qint64, int)> requestSkyCycle;
    bool preferSky = false;
    void setEnglish(bool english);
    void setEvidenceDirectory(const QString& directory);

private:
    void selectStage();
    void navigateRow(int row, bool preview);
    void selectCycle();
    void displayComponent();

    Calibration::CalibrationProject project_;
    QStringList directories_;
    bool english_ = false, usingSky_ = false;
    quint64 request_ = 0;
    bool reading_ = false, pendingLocalRead_ = false;
    QString preferredComponent_;
    QString filename_;
    SessionWaveformWidget *waves_;
    SessionDeviceDataWidget *table_;
    QHash<QString, VaporView::Session::CalibrationWaves::Index> indices_;
    QVector<Calibration::PeakRecord> rows_;
    QVector<qint64> cycleIds_;
    int row_ = -1;
    QTimer previewTimer_;
    QVector<double> adc_;
    bool hasAdc_ = false;
    FpgaWave::CompletedStream stream_;
    QComboBox *stage_, *wave_, *component_;
    QLabel *summary_, *status_;
    QPushButton *locate_;
};
}
