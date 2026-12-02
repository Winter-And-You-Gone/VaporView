#pragma once
#include <QWidget>
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
namespace VaporView::Ground::SessionUi {
class AllanPlot;
class SessionAllanPage final : public QWidget
{
public:
    explicit SessionAllanPage(QWidget *parent);
    void setSession(const QString& directory);
    void setEnglish(bool english);
private:
    void reset();
    void calculate();
    bool english_ = false, busy_ = false;
    quint64 generation_ = 0;
    QString directory_;
    QComboBox *source_;
    QPushButton *run_;
    QLabel *summary_;
    AllanPlot *plot_;
    QTableWidget *table_;
};
}
