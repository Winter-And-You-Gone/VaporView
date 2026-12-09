#pragma once
#include "ground/devices/H300RadioLinkMonitor.h"
#include <QFrame>
class QLabel;
class RadioBars;

class HomeRadioLinkCard : public QFrame {
public:
    explicit HomeRadioLinkCard(QWidget *parent);
    void refresh(bool remote, bool preview, bool english, const QString &host);
private:
    void render(const H300RadioLinkSnapshot &snapshot);
    H300RadioLinkMonitor monitor_;
    QLabel *title_, *badge_, *quality_;
    QLabel *roles_[2];
    QLabel *values_[2];
    RadioBars *bars_[2];
    bool preview_ = false;
    bool remote_ = false;
    bool english_ = false;
};
