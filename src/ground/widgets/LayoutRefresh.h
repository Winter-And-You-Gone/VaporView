#pragma once

#include <QAbstractScrollArea>
#include <QLayout>
#include <QPointer>
#include <QScopedValueRollback>
#include <QTimer>

namespace VaporView {

// Propagate changed size hints up to the scroll content, never into other pages.
inline void activateLayoutChain(QWidget *child)
{
    for (auto *widget = child; widget && !qobject_cast<QAbstractScrollArea *>(widget);
         widget = widget->parentWidget()) {
        if (auto *layout = widget->layout()) layout->activate();
        if (widget->isWindow()) break;
    }
}

class LayoutRefresh final : public QObject
{
public:
    template<class F>
    void run(QWidget *owner, F refresh)
    {
        if (running_ || !owner->isVisible()) return;
        QScopedValueRollback guard(running_, true);
        refresh();
        if (pending_) return;
        pending_ = true;
        // The panel and the scroll page can have different lifetimes.
        QTimer::singleShot(0, this, [this, page = QPointer<QWidget>(owner), refresh] {
            pending_ = false;
            if (running_ || !page || !page->isVisible()) return;
            QScopedValueRollback guard(running_, true);
            refresh();
        });
    }

private:
    bool running_ = false;
    bool pending_ = false;
};

} // namespace VaporView
