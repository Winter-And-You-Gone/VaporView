#include "shared/theme/SingleLevelPopupComboBox.h"

#include "shared/theme/SingleLevelPopupMenu.h"

#include <QAbstractItemModel>
#include <QListView>
#include <QLabel>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QStyledItemDelegate>
#include <QKeyEvent>
#include "shared/theme/ComboBoxStyle.h"
#include <QAction>
#include <QScreen>
#include "shared/theme/AppTheme.h"
#include <QModelIndex>
#include <QVariant>
#include <QWidgetAction>

#include <algorithm>
#include <utility>

namespace VaporView
{
namespace
{
// Forward painting only. Each view owns its editor and selection lifecycle.
class PopupListDelegate final : public QStyledItemDelegate
{
public:
    PopupListDelegate(QComboBox *combo, int height, bool showCheck, QObject *owner)
        : QStyledItemDelegate(owner), combo_(combo), height_(height), show_check_(showCheck) {}
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = combo_->itemDelegate()->sizeHint(option, index);
        size.setHeight(height_);
        return size;
    }
    void paint(QPainter *painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        auto *delegate = combo_->itemDelegate();
        const bool addCheck = show_check_ && !delegate->property("vaporViewDefaultComboDelegate").toBool();

        delegate->paint(painter, option, index);
        if (addCheck && index.row() == combo_->currentIndex() && combo_->currentText() == index.data().toString())
            ComboBoxStyle::drawCheck(*painter, option.rect.adjusted(option.rect.width() - 22, 0, -2, 0), isDarkThemeEnabled());
    }
private:
    QComboBox *combo_;
    int height_;
    bool show_check_;
};

// The shared row owns highlight, checkmark, input and reveal. A custom delegate
// (for example the serial history badge) only supplies the row's content.
class DelegateContentRow final : public SingleLevelPopupMenuRow
{
public:
    DelegateContentRow(QComboBox *combo, const QModelIndex& index, QWidget *parent)
        : SingleLevelPopupMenuRow(parent), combo_(combo), index_(index)
    {
        textLabel()->hide();
    }

    QSize sizeHint() const override
    {
        QStyleOptionViewItem option;
        option.initFrom(this);
        QSize size = SingleLevelPopupMenuRow::sizeHint();
        size.setWidth(std::max(size.width(), combo_->itemDelegate()->sizeHint(option, index_).width() + 20));
        return size;
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        SingleLevelPopupMenuRow::paintEvent(event);
        QStyleOptionViewItem option;
        option.initFrom(this);
        option.widget = this;
        option.displayAlignment = Qt::AlignLeft | Qt::AlignVCenter;
        option.state &= ~(QStyle::State_MouseOver | QStyle::State_HasFocus | QStyle::State_Selected);
        QPainter painter(this);
        combo_->itemDelegate()->paint(&painter, option, index_);
    }

private:
    QComboBox *combo_;
    QPersistentModelIndex index_;
};

class PopupList final : public QListView
{
public:
    using QListView::QListView;
protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space)
        {
            emit activated(currentIndex());
            event->accept();
            return;
        }
        QListView::keyPressEvent(event);
    }
};

QString stableObjectToken(QString value)
{
    value = value.trimmed();
    if (value.isEmpty())
    {
        return QString();
    }

    QString result;
    result.reserve(value.size());
    bool uppercaseNext = false;
    for (const QChar ch : value)
    {
        if (ch.isLetterOrNumber())
        {
            const QString lower = ch.toLower();
            result += uppercaseNext && !result.isEmpty() ? lower.toUpper() : lower;
            uppercaseNext = false;
        }
        else
        {
            uppercaseNext = true;
        }
    }
    return result;
}

QString itemObjectToken(const QComboBox *combo, int index)
{
    if (!combo)
    {
        return QStringLiteral("item%1").arg(index);
    }

    const QVariant data = combo->itemData(index);
    if (data.isValid())
    {
        const QString dataToken = stableObjectToken(data.toString());
        if (!dataToken.isEmpty())
        {
            return dataToken;
        }
    }
    const QString textToken = stableObjectToken(combo->itemText(index));
    if (!textToken.isEmpty())
    {
        return textToken;
    }
    return QStringLiteral("item%1").arg(index);
}
}

SingleLevelPopupComboBox::SingleLevelPopupComboBox(QWidget *parent)
    : QComboBox(parent)
    , popup_menu_(new SingleLevelPopupMenu(this))
{
    popup_menu_->setObjectName(QStringLiteral("singleLevelComboPopupMenu"));
    popup_menu_->setProperty("popupUseScreenBounds", true);
    popup_menu_->setCornerRadius(8);
    popup_menu_->setPanelPadding(4);
    popup_menu_->setShadowMargin(10);
    popup_menu_->setBottomShadowMargin(16);
    setProperty("usesSingleLevelPopupMenu", true);
}

void SingleLevelPopupComboBox::showPopup()
{
    if (popup_menu_->isVisible())
    {
        hidePopup();
        return;
    }
    emit popup_menu_->comboPopupRequested();
    if (count() == 0)
        return;
    const int rowHeight = std::max(33, fontMetrics().height() + 10);
    // Reserve the panel padding, shadow and screen-edge insets before laying out rows.
    const QRect available = screen()->availableGeometry();
    const int top = mapToGlobal(QPoint()).y();
    const int space = std::max(top - available.top(), available.bottom() + 1 - top - height());
    const int visibleRows = std::max(1, std::min(maxVisibleItems(), (space - 50) / rowHeight));
    popup_menu_->clear();

    popup_menu_->setFont(font());
    if (!property("vaporViewComboPopupStyled").toBool())
        configureComboBoxPopup(this, isDarkThemeEnabled());
    if (count() > visibleRows)
        buildScrollableList(std::min(count(), visibleRows), rowHeight);
    else
        rebuildPopupRows();
    popup_menu_->popupFrom(this);
}

void SingleLevelPopupComboBox::hidePopup()
{
    if (popup_menu_)
    {
        popup_menu_->hide();
    }
    QComboBox::hidePopup();
}

void SingleLevelPopupComboBox::setShowSelectionCheck(bool show)
{
    show_selection_check_ = show;
}

void SingleLevelPopupComboBox::setSelectionCheckIconProvider(SelectionCheckIconProvider provider)
{
    selection_check_icon_provider_ = std::move(provider);
}

SingleLevelPopupMenu *SingleLevelPopupComboBox::popupMenu() const
{
    return popup_menu_;
}

bool SingleLevelPopupComboBox::itemEnabled(int index) const
{
    if (!model())
    {
        return true;
    }
    const QModelIndex modelIndex = model()->index(index, modelColumn(), rootModelIndex());
    return !modelIndex.isValid() || (modelIndex.flags() & Qt::ItemIsEnabled);
}

void SingleLevelPopupComboBox::activateItem(int index)
{
    if (index < 0 || index >= count() || !itemEnabled(index))
        return;
    setCurrentIndex(index);
    if (isEditable() && currentText() != itemText(index))
        setEditText(itemText(index));
    emit activated(index);
    emit textActivated(itemText(index));
}

void SingleLevelPopupComboBox::buildScrollableList(int visibleRows, int rowHeight)
{
    auto *list = new PopupList(popup_menu_);
    list->setObjectName(QStringLiteral("comboScrollList"));
    list->setModel(model());
    list->setRootIndex(rootModelIndex());
    list->setModelColumn(modelColumn());
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setUniformItemSizes(true);
    list->setMouseTracking(true);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setItemDelegate(new PopupListDelegate(this, rowHeight, show_selection_check_, list));
    const bool dark = isDarkThemeEnabled();
    list->setStyleSheet(QStringLiteral("QListView#comboScrollList { border: none; padding: 0; outline: none; background: %1; color: %2; }")
                            .arg(ComboBoxStyle::panel(dark).name(), ComboBoxStyle::text(dark).name()));
    list->setFont(font());
    int contentWidth = width();
    const int padding = 2 * popup_menu_->panelPadding();
    // The history delegate reserves its badge in sizeHint; its trailing check is painted separately.
    const int checkWidth = itemDelegate()->property("vaporViewDefaultComboDelegate").toBool() ? 0 : 20;
    for (int i = 0; i < count(); ++i)
    {
        const auto index = model()->index(i, modelColumn(), rootModelIndex());
        contentWidth = std::max(contentWidth, list->sizeHintForIndex(index).width() + checkWidth + padding);
    }
    contentWidth = boundedPanelWidth(contentWidth);
    popup_menu_->setPanelContentWidth(contentWidth);
    list->setFixedSize(std::max(1, contentWidth - 2 * popup_menu_->panelPadding()), visibleRows * rowHeight);
    auto *action = new QWidgetAction(popup_menu_);
    action->setDefaultWidget(list);
    popup_menu_->addAction(action);
    const int selected = isEditable() ? findText(currentText(), Qt::MatchExactly) : currentIndex();
    const auto index = model()->index(std::max(0, selected), modelColumn(), rootModelIndex());
    list->setCurrentIndex(index);
    list->doItemsLayout();
    list->scrollTo(index, QAbstractItemView::PositionAtCenter);
    const auto choose = [this](const QModelIndex& index) {
        if (popup_menu_->isVisible() && index.isValid() && index.flags().testFlag(Qt::ItemIsSelectable) && itemEnabled(index.row()))
        {
            hidePopup();
            activateItem(index.row());
        }
    };
    connect(list, &QListView::clicked, this, choose);
    connect(list, &QListView::activated, this, choose);
}

void SingleLevelPopupComboBox::rebuildPopupRows()
{
    if (!popup_menu_)
    {
        return;
    }

    const QIcon checkIcon = show_selection_check_ && selection_check_icon_provider_
        ? selection_check_icon_provider_()
        : QIcon();
    const int selectedIndex = isEditable() ? findText(currentText(), Qt::MatchExactly) : currentIndex();
    const bool customContent = !itemDelegate()->property("vaporViewDefaultComboDelegate").toBool();
    for (int i = 0; i < count(); ++i)
    {
        auto *row = customContent
            ? new DelegateContentRow(this, model()->index(i, modelColumn(), rootModelIndex()), popup_menu_)
            : new SingleLevelPopupMenuRow(popup_menu_);
        row->setFont(font());
        row->setText(itemText(i));
        row->setToolTip(itemData(i, Qt::ToolTipRole).toString());
        row->setChecked(show_selection_check_ && i == selectedIndex);
        if (show_selection_check_)
        {
            row->setCheckIcon(checkIcon);
            row->setCheckIconSize(QSize(16, 16));
        }
        row->setTextAlignment(SingleLevelPopupTextAlignment::Left);
        row->setHorizontalPadding(8, 8);
        row->setCheckSlotWidth(show_selection_check_ ? 18 : 0);
        row->setRowSpacing(show_selection_check_ ? 6 : 0);
        row->setRowHeight(std::max(33, fontMetrics().height() + 10));
        row->setMinimumRowWidth(width() - 2 * popup_menu_->panelPadding());
        row->setEnabled(itemEnabled(i));
        QWidgetAction *action = popup_menu_->addRow(row);
        if (!action)
        {
            continue;
        }
        const QString comboName = objectName().isEmpty() ? QStringLiteral("singleLevelCombo") : objectName();
        action->setObjectName(QStringLiteral("%1MenuAction_%2").arg(comboName, itemObjectToken(this, i)));
        action->setData(i);
        action->setEnabled(row->isEnabled());
        connect(action, &QAction::triggered, this, [this, i]() {
            activateItem(i);
        });
    }
    popup_menu_->refreshTheme();
    int popupContentWidth = width();
    for (SingleLevelPopupMenuRow *row : popup_menu_->rows())
        popupContentWidth = std::max(popupContentWidth, row->sizeHint().width() + 2 * popup_menu_->panelPadding());
    popup_menu_->setPanelContentWidth(boundedPanelWidth(popupContentWidth));
}

int SingleLevelPopupComboBox::boundedPanelWidth(int desired) const
{
    // Leave room for the shadow and the screen-edge insets on both sides.
    return std::clamp(desired, 1, std::max(1, screen()->availableGeometry().width() - 36));
}

} // namespace VaporView
