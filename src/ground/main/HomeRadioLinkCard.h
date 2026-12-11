#pragma once
#include "ground/devices/H300RadioLinkMonitor.h"
#include <QFrame>
class QLabel;
class RadioBars;

class HomeRadioLinkCard : public QFrame {
public:
    explicit HomeRadioLinkCard(QWidget *parent);
    H300RadioLinkMonitor *monitor() { return &monitor_; }
    void refresh(bool preview, bool english, const QString &host);
private:
    void render(const H300RadioLinkSnapshot &snapshot);
    H300RadioLinkMonitor monitor_;
    QLabel *title_, *badge_, *quality_;
    QLabel *roles_[2];
    QLabel *values_[2];
    RadioBars *bars_[2];
    bool preview_ = false;
    QLabel *bandwidthName_, *powerName_, *bandwidth_, *power_;
    bool english_ = false;
};
