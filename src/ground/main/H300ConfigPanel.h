#pragma once
#include "ground/devices/H300RadioLinkMonitor.h"
#include <QFrame>

class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class RadioBars;

class H300ConfigPanel : public QFrame {
public:
    H300ConfigPanel(QHBoxLayout *header, QWidget *parent);
    void bind(H300RadioLinkMonitor *monitor, bool english, bool dark);

private:
    using Target = H300RadioLinkMonitor::Target;
    Target target_ = Target::Both;
    void refresh();
    void render(const H300RadioLinkSnapshot &snapshot);
    void showHint();
    H300RadioLinkMonitor *monitor_ = nullptr;
    bool dirty_ = false, busy_ = false, english_ = false, dark_ = false;
    QWidget *radioSignals_ = nullptr;
    QLabel *title_, *labels_[4], *status_, *readings_[2];
    RadioBars *bars_[2];
    QPushButton *targets_[3], *read_, *apply_;
    QComboBox *fields_[4];
};
