#include "shared/theme/TopLevelCardStyle.h"

#include <QAbstractScrollArea>
#include <QColor>
#include <QEvent>
#include <QHash>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPixmap>
#include <QScrollBar>
#include <QTimer>
#include <QWidget>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace VaporView
{
namespace
{

inline constexpr const char *kShadowBlurRadiusProperty =
    "vaporViewTopLevelCardShadowBlurRadius";
inline constexpr const char *kShadowOffsetYProperty =
    "vaporViewTopLevelCardShadowOffsetY";
inline constexpr const char *kShadowColorProperty =
    "vaporViewTopLevelCardShadowColor";
inline constexpr const char *kShadowCardCountProperty =
    "vaporViewTopLevelCardShadowCardCount";
inline constexpr const char *kShadowUsesOpaqueScrollBarTrackProperty =
    "vaporViewTopLevelCardShadowUsesOpaqueScrollBarTrack";
inline constexpr const char *kShadowClipsScrollBarTrackProperty =
    "vaporViewTopLevelCardShadowClipsScrollBarTrack";
inline constexpr const char *kShadowUiScaleProperty =
    "vaporViewTopLevelCardShadowUiScale";

class TopLevelCardShadowLayer final : public QWidget
{
public:
    explicit TopLevelCardShadowLayer(QWidget *host)
        : QWidget(host), host_(host)
    {
        setObjectName(QString::fromLatin1(kTopLevelCardShadowLayerName));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAutoFillBackground(false);
        setFocusPolicy(Qt::NoFocus);
        setGeometry(host->rect());
        host->installEventFilter(this);
    }

    void setCards(const QList<QWidget *>& cards, qreal uiScale)
    {
        for (const auto &object : std::as_const(observedObjects_)) {
            if (!object) continue;
            object->removeEventFilter(this);
            disconnect(object, &QObject::destroyed, this, &TopLevelCardShadowLayer::observedDestroyed);
        }
        observedObjects_.clear();

        cards_.clear();
        for (QWidget *card : cards)
        {
            if (!card)
            {
                continue;
            }

            cards_.append(card);
            for (QWidget *ancestor = card;
                 ancestor && ancestor != parentWidget();
                 ancestor = ancestor->parentWidget())
            {
                if (!observedObjects_.contains(ancestor))
                {
                    observedObjects_.append(ancestor);
                    connect(ancestor, &QObject::destroyed, this, &TopLevelCardShadowLayer::observedDestroyed);
                    ancestor->installEventFilter(this);
                }
            }
        }

        uiScale_ = std::max<qreal>(0.5, uiScale);
        setProperty(kShadowBlurRadiusProperty,
                    kTopLevelCardShadowBlurRadius * uiScale_);
        setProperty(kShadowOffsetYProperty,
                    kTopLevelCardShadowOffsetY * uiScale_);
        setProperty(kShadowColorProperty,
                    QColor(0, 0, 0, kTopLevelCardShadowAlpha));
        setProperty(kShadowCardCountProperty, cards_.size());
        setProperty(kShadowUsesOpaqueScrollBarTrackProperty,
                    qobject_cast<QAbstractScrollArea *>(parentWidget()) != nullptr);
        setProperty(kShadowClipsScrollBarTrackProperty,
                    qobject_cast<QAbstractScrollArea *>(parentWidget()) != nullptr);

        setGeometry(parentWidget()->rect());
        setVisible(!cards_.isEmpty());
        if (!cards_.isEmpty())
        {
            raiseAboveContent();
        }
        updateHalos();
    }

protected:
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override
    {
        // A native child receives Windows hit tests before Qt filters mouse events.
        if (static_cast<MSG *>(message)->message == WM_NCHITTEST)
        {
            *result = HTTRANSPARENT;
            return true;
        }
        return QWidget::nativeEvent(eventType, message, result);
    }
#endif
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        switch (event->type())
        {
        case QEvent::LayoutRequest:
            // A layout request alone does not change shadow geometry. Re-raise
            // only when a new sibling actually changed the stacking order;
            // subsequent Move/Resize events repaint changed card bounds.
            if (!cards_.isEmpty() && !hasExpectedStackingOrder())
            {
                raiseAboveContent();
                updateHalos();
            }
            break;
        case QEvent::ParentChange: {
            // Let Qt finish reparenting before replacing filters on the event sender.
            updateHalos();
            auto *oldWindow = parentWidget()->window();
            auto *newWindow = static_cast<QWidget *>(watched)->window();
            QTimer::singleShot(0, oldWindow, [oldWindow] { updateTopLevelCardShadows(oldWindow); });
            if (newWindow != oldWindow)
                QTimer::singleShot(0, newWindow, [newWindow] { updateTopLevelCardShadows(newWindow); });
            break;
        }
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::StyleChange:
            if (watched == parentWidget())
            {
                setGeometry(parentWidget()->rect());
            }
            if (!cards_.isEmpty() && !hasExpectedStackingOrder())
            {
                raiseAboveContent();
            }
            updateHalos();
            break;
        default:
            break;
        }
        return QWidget::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent *event) override
    {
        const auto cards = visibleCards();
        QRegion dirty = event->region();
        if (auto *area = qobject_cast<QAbstractScrollArea *>(parentWidget())) {
            excludeTrack(area->verticalScrollBar(), dirty);
            excludeTrack(area->horizontalScrollBar(), dirty);
        }
        // The original layers used a winding union. Blending two sprites in a narrow
        // gap would darken it twice. Keep that union only for shared shadow pixels.
        QRegion covered, shared;
        if (cards.size() > 1) {
            const int h = spreadCount();
            const int v = h + qCeil(kTopLevelCardShadowVerticalSpreadExtra * uiScale_);
            const qreal offset = kTopLevelCardShadowOffsetY * uiScale_;
            for (const QRect &card : cards) {
                const auto bounds = card.adjusted(-h, qFloor(offset) - v, h, qCeil(offset) + v);
                const QRegion halo = dirty & bounds & ring(card);
                shared |= covered & halo;
                covered |= halo;
            }
        }
        QPainter painter(this);
        if (!shared.isEmpty()) {
            painter.setClipRegion(shared);
            renderHalo(painter, cards, shared);
            dirty -= shared;
        }
        for (const QRect &card : cards) {
            const QRegion exposed = ring(card) & dirty;
            if (exposed.isEmpty()) continue;
            painter.setClipRegion(exposed);
            QPainterPath siblings;
            for (const QRect &other : cards) {
                if (other != card && exposed.intersects(other))
                    siblings.addRoundedRect(other, kTopLevelCardCornerRadius, kTopLevelCardCornerRadius);
            }
            if (!siblings.isEmpty()) {
                siblings.setFillRule(Qt::WindingFill);
                QPainterPath bounds;
                bounds.addRect(outer(card));
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setClipPath(bounds.subtracted(siblings), Qt::IntersectClip);
            }
            drawHalo(painter, card);
        }
    }

private:
    int spreadCount() const
    {
        return std::max(1, qCeil(kTopLevelCardShadowBlurRadius * uiScale_ * 0.6));
    }

    QRect outer(const QRect &card) const
    {
        const int x = spreadCount() + 2;
        const int y = x + qCeil(kTopLevelCardShadowVerticalSpreadExtra * uiScale_);
        const int offset = qCeil(kTopLevelCardShadowOffsetY * uiScale_);
        return card.adjusted(-x, -y, x, y + offset);
    }

    QRegion ring(const QRect &card) const
    {
        constexpr int inset = kTopLevelCardCornerRadius + 2;
        return QRegion(outer(card)) - card.adjusted(inset, inset, -inset, -inset);
    }

    QList<QRect> visibleCards() const
    {
        QList<QRect> result;
        auto *host = parentWidget();
        for (const auto &card : cards_) {
            if (!card || card->graphicsEffect() || !host->isAncestorOf(card) ||
                !card->isVisibleTo(host) || card->size().isEmpty()) continue;
            const QRect bounds(card->mapTo(host, QPoint()), card->size());
            if (outer(bounds).intersects(rect())) result.append(bounds);
        }
        return result;
    }

    void observedDestroyed(QObject *object)
    {
        if (!host_) return; // The host may already be deleting its children.
        // A parent emits destroyed before deleting its descendants. Drop the whole
        // subtree before calculating geometry, including any still-live children.
        cards_.removeIf([object](const QPointer<QWidget> &card) {
            if (!card) return true;
            for (QObject *p = card; p; p = p->parent())
                if (p == object) return true;
            return false;
        });
        observedObjects_.removeAll(nullptr);
        setProperty(kShadowCardCountProperty, cards_.size());
        updateHalos();
        if (cards_.isEmpty()) hide();
    }

    void updateHalos()
    {
        QRegion next;
        for (const auto &card : visibleCards()) next |= ring(card);
        next &= rect();
        // Qt unions pending updates, including intermediate moves before the next paint.
        update(lastRing_ | next);
        lastRing_ = next;
    }

    void drawHalo(QPainter &painter, const QRect &card)
    {
        const qreal dpr = devicePixelRatioF();
        // Leave a straight strip between the two rounded corners for stretching.
        const int corner = kTopLevelCardCornerRadius + qCeil(kTopLevelCardShadowOffsetY * uiScale_) + 2;
        const int side = 2 * corner + 4;
        const QRect tile(0, 0, side, side);
        const QRect source = outer(tile);
        const QRect target = outer(card);
        if (card.width() < side || card.height() < side) {
            renderHalo(painter, {card}, outer(card));
            return;
        }
        // Blur, offset and spread are all derived from uiScale_. Radius is constant.
        if (sprite_.isNull() || spriteScale_ != uiScale_ || sprite_.devicePixelRatio() != dpr) {
            sprite_ = QPixmap(qCeil(source.width() * dpr), qCeil(source.height() * dpr));
            sprite_.setDevicePixelRatio(dpr);
            sprite_.fill(Qt::transparent);
            spriteScale_ = uiScale_;
            QPainter image(&sprite_);
            image.translate(-source.topLeft());
            renderHalo(image, {tile}, source);
        }
        const auto cuts = [corner](int start, int end, int first, int last) {
            return std::array<int, 4>{start, first + corner, last + 1 - corner, end + 1};
        };
        const auto sx = cuts(source.left(), source.right(), tile.left(), tile.right());
        const auto sy = cuts(source.top(), source.bottom(), tile.top(), tile.bottom());
        const auto tx = cuts(target.left(), target.right(), card.left(), card.right());
        const auto ty = cuts(target.top(), target.bottom(), card.top(), card.bottom());
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) {
                if (x == 1 && y == 1) continue;
                const QRectF dest(tx[x], ty[y], tx[x+1] - tx[x], ty[y+1] - ty[y]);
                const QRectF src((sx[x] - source.x()) * dpr, (sy[y] - source.y()) * dpr,
                                 (sx[x+1] - sx[x]) * dpr, (sy[y+1] - sy[y]) * dpr);
                painter.drawPixmap(dest, sprite_, src);
            }
        }
    }

    void renderHalo(QPainter &painter, const QList<QRect> &cards, const QRegion &region) const
    {
        const int spreadCount = this->spreadCount();
        const qreal offsetY = kTopLevelCardShadowOffsetY * uiScale_;
        const qreal verticalSpreadExtra = kTopLevelCardShadowVerticalSpreadExtra * uiScale_;
        QPainterPath clip;
        clip.addRect(region.boundingRect());
        QPainterPath surfaces;
        surfaces.setFillRule(Qt::WindingFill);
        for (const auto &card : cards) {
            if (region.intersects(card))
                surfaces.addRoundedRect(card, kTopLevelCardCornerRadius, kTopLevelCardCornerRadius);
        }
        if (!surfaces.isEmpty()) clip = clip.subtracted(surfaces);
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setClipPath(clip, Qt::IntersectClip);
        qreal weightSum = 0.0;
        for (int spread = spreadCount; spread >= 1; --spread)
        {
            const qreal proximity =
                static_cast<qreal>(spreadCount - spread) /
                std::max(1, spreadCount - 1);
            weightSum += 0.55 + proximity * 0.9;
        }

        for (int spread = spreadCount; spread >= 1; --spread)
        {
            const qreal proximity =
                static_cast<qreal>(spreadCount - spread) /
                std::max(1, spreadCount - 1);
            const qreal weight = 0.55 + proximity * 0.9;
            const int layerAlpha = std::max(
                1,
                static_cast<int>(std::round(
                    kTopLevelCardShadowAlpha * weight / weightSum)));

            QPainterPath shadowPath;
            shadowPath.setFillRule(Qt::WindingFill);
            for (const QRect &bounds : cards) {
                if (!region.intersects(outer(bounds))) continue;
                const QRectF card(bounds);
                const qreal verticalSpread = spread + verticalSpreadExtra;
                QRectF shadowRect = card.adjusted(-spread,
                                                  -verticalSpread,
                                                  spread,
                                                  verticalSpread);
                shadowRect.translate(0.0, offsetY);
                shadowPath.addRoundedRect(
                    shadowRect,
                    kTopLevelCardCornerRadius + spread,
                    kTopLevelCardCornerRadius + spread);
            }
            painter.fillPath(shadowPath,
                             QColor(0, 0, 0, layerAlpha));
        }
        painter.restore();

    }

    bool hasExpectedStackingOrder() const
    {
        QWidget *host = parentWidget();
        if (!host) return true;
        auto *scrollArea = qobject_cast<QAbstractScrollArea *>(host);
        QWidget *bottomFade = scrollArea ? nullptr
            : host->findChild<QWidget *>(QStringLiteral("mainContentBottomFade"), Qt::FindDirectChildrenOnly);
        QWidget *verticalTrack = scrollArea && scrollArea->verticalScrollBar()
            ? scrollArea->verticalScrollBar()->parentWidget() : nullptr;
        QWidget *horizontalTrack = scrollArea && scrollArea->horizontalScrollBar()
            ? scrollArea->horizontalScrollBar()->parentWidget() : nullptr;
        bool foundLayer = false;
        bool foundFadeAbove = bottomFade == nullptr;
        for (QObject *child : host->children())
        {
            if (child == this)
            {
                foundLayer = true;
                continue;
            }
            if (!foundLayer) continue;
            if (auto *widget = qobject_cast<QWidget *>(child))
            {
                if (widget == verticalTrack || widget == horizontalTrack) continue;
                if (widget != bottomFade) return false;
                foundFadeAbove = true;
            }
        }
        return foundLayer && foundFadeAbove;
    }

    void raiseAboveContent()
    {
        raise();
        if (auto *scrollArea = qobject_cast<QAbstractScrollArea *>(parentWidget()))
        {
            // The native scrollbars use an opaque, fixed background. Keep the
            // shadow layer above the content and out of the scrollbar rect;
            // repeatedly raising the native widgets during layout updates
            // causes Windows backing-store z-order flicker.
            Q_UNUSED(scrollArea);
            return;
        }

        if (QWidget *bottomFade = parentWidget()->findChild<QWidget *>(
                QStringLiteral("mainContentBottomFade"),
                Qt::FindDirectChildrenOnly))
        {
            bottomFade->raise();
        }
    }

    void excludeTrack(QScrollBar *scrollBar, QRegion &dirty) const
    {
        if (!scrollBar ||
            !scrollBar->isVisible() ||
            scrollBar->width() <= 0 ||
            scrollBar->height() <= 0 ||
            !parentWidget())
        {
            return;
        }

        const QRectF hostTrackRect(scrollBar->mapTo(parentWidget(), QPoint(0, 0)),
                                   scrollBar->size());
        dirty -= hostTrackRect.adjusted(-1, -1, 1, 1).toRect();
    }

    QList<QPointer<QWidget>> cards_;
    QPointer<QWidget> host_;
    QList<QPointer<QObject>> observedObjects_;
    QRegion lastRing_;
    QPixmap sprite_;
    qreal spriteScale_ = 0;
    qreal uiScale_ = 1.0;
};

QWidget *shadowHostForCard(QWidget *card, QWidget *window)
{
    QWidget *windowContent = card;
    for (QWidget *ancestor = card; ancestor && ancestor != window;
         ancestor = ancestor->parentWidget())
    {
        windowContent = ancestor;
        auto *scrollArea =
            qobject_cast<QAbstractScrollArea *>(ancestor->parentWidget());
        if (scrollArea && scrollArea->viewport() == ancestor)
        {
            return scrollArea;
        }
    }
    return windowContent;
}

TopLevelCardShadowLayer *shadowLayerForHost(QWidget *host)
{
    const QList<QWidget *> children =
        host->findChildren<QWidget *>(
            QString::fromLatin1(kTopLevelCardShadowLayerName),
            Qt::FindDirectChildrenOnly);
    for (QWidget *child : children)
    {
        if (auto *layer = dynamic_cast<TopLevelCardShadowLayer *>(child))
        {
            return layer;
        }
    }
    return new TopLevelCardShadowLayer(host);
}

} // namespace

void configureTopLevelCard(QWidget *card)
{
    if (!card)
    {
        return;
    }

    card->setProperty(kTopLevelCardProperty, true);
    card->setAttribute(Qt::WA_StyledBackground, true);
}

void updateTopLevelCardShadows(QWidget *scope, qreal uiScale)
{
    if (!scope)
    {
        return;
    }

    QWidget *window = scope->window();
    if (!window)
    {
        return;
    }

    if (uiScale <= 0.0)
    {
        const double storedScale = window->property(kShadowUiScaleProperty).toDouble();
        uiScale = storedScale > 0.0 ? storedScale : 1.0;
    }
    else
    {
        window->setProperty(kShadowUiScaleProperty, uiScale);
    }

    QList<QWidget *> cards = window->findChildren<QWidget *>();
    if (window->property(kTopLevelCardProperty).toBool())
    {
        cards.prepend(window);
    }

    QHash<QWidget *, QList<QWidget *>> cardsByHost;
    for (QWidget *card : std::as_const(cards))
    {
        if (card->window() == window &&
            card->property(kTopLevelCardProperty).toBool() &&
            !card->graphicsEffect())
        {
            cardsByHost[shadowHostForCard(card, window)].append(card);
        }
    }

    const QList<QWidget *> existingLayers =
        window->findChildren<QWidget *>(
            QString::fromLatin1(kTopLevelCardShadowLayerName));
    for (QWidget *widget : existingLayers)
    {
        if (auto *layer = dynamic_cast<TopLevelCardShadowLayer *>(widget))
        {
            layer->setCards(cardsByHost.take(layer->parentWidget()), uiScale);
        }
    }

    for (auto it = cardsByHost.cbegin(); it != cardsByHost.cend(); ++it)
    {
        shadowLayerForHost(it.key())->setCards(it.value(), uiScale);
    }
}

} // namespace VaporView
