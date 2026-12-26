#include "ZoomWindowPanel.h"
#include "../../compat/qt_compat.h"

#include <QApplication>
#include <QDateTime>
#include <QInputDialog>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QResizeEvent>
#include <QSettings>
#include <QTabletEvent>
#include <QTouchEvent>

namespace {
constexpr qreal kHeaderHeight = 30.0;
constexpr qreal kButtonGap = 3.0;
constexpr qreal kButtonHeight = 22.0;
constexpr qreal kBlueZoneWidth = 42.0;
}

ZoomWindowPanel::ZoomWindowPanel(DocumentViewport* viewport, QWidget* parent)
    : QWidget(parent), m_viewport(viewport)
{
    setAttribute(Qt::WA_AcceptTouchEvents, true);
    setAttribute(Qt::WA_TabletTracking, true);
    setFocusPolicy(Qt::NoFocus);
    setAutoFillBackground(false);
    setMouseTracking(true);
    m_state.returnHeight = loadReturnHeight();
    m_state.autoAdvance = loadAutoAdvance();
}

qreal ZoomWindowPanel::loadReturnHeight()
{
    QSettings settings("SpeedyNote", "App");
    return ZoomWindowLogic::clamp(
        settings.value("zoomWindow/returnHeight", 22.0).toDouble(), 4.0, 200.0);
}

void ZoomWindowPanel::saveReturnHeight(qreal height)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue("zoomWindow/returnHeight",
                      ZoomWindowLogic::clamp(height, 4.0, 200.0));
}

bool ZoomWindowPanel::loadAutoAdvance()
{
    QSettings settings("SpeedyNote", "App");
    return settings.value("zoomWindow/autoAdvance", true).toBool();
}

void ZoomWindowPanel::saveAutoAdvance(bool enabled)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue("zoomWindow/autoAdvance", enabled);
}

void ZoomWindowPanel::setState(const ZoomWindowLogic::State& state)
{
    m_state = state;
    update();
    emit stateChanged(m_state);
}

void ZoomWindowPanel::setAdvanceHighlighted(bool on)
{
    if (m_advanceHighlighted == on) return;
    m_advanceHighlighted = on;
    update();
}

void ZoomWindowPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    update();
}

QRectF ZoomWindowPanel::buttonRect(Button button) const
{
    const qreal y = 4.0;
    const qreal right = width() - 4.0;
    const qreal closeW = 26.0;
    const qreal lineW = 46.0;
    const qreal heightW = 52.0;
    const qreal autoW = 56.0;
    switch (button) {
    case Button::Close:
        return QRectF(right - closeW, y, closeW, kButtonHeight);
    case Button::NewLine:
        return QRectF(right - closeW - kButtonGap - lineW, y, lineW, kButtonHeight);
    case Button::Height:
        return QRectF(right - closeW - kButtonGap - lineW - kButtonGap - heightW,
                      y, heightW, kButtonHeight);
    case Button::AutoAdvance:
        return QRectF(right - closeW - kButtonGap - lineW - kButtonGap - heightW
                      - kButtonGap - autoW, y, autoW, kButtonHeight);
    default:
        return QRectF();
    }
}

ZoomWindowPanel::Button ZoomWindowPanel::buttonAt(const QPointF& pos) const
{
    if (pos.y() < 0 || pos.y() > kHeaderHeight) return Button::None;
    const Button order[] = { Button::Close, Button::NewLine, Button::Height,
                             Button::AutoAdvance };
    for (Button b : order) {
        if (buttonRect(b).contains(pos)) return b;
    }
    return Button::None;
}

void ZoomWindowPanel::drawControlButton(QPainter& painter, Button button,
                                        const QString& label, bool active) const
{
    const QRectF r = buttonRect(button);
    const QPalette pal = QApplication::palette();
    painter.setPen(QPen(pal.color(QPalette::Mid), 0.8));
    painter.setBrush(active ? QColor(48, 118, 224, 150)
                            : pal.color(QPalette::Button));
    painter.drawRoundedRect(r, 4, 4);
    painter.setPen(active ? Qt::white : pal.color(QPalette::ButtonText));
    painter.drawText(r, Qt::AlignCenter, label);
}

void ZoomWindowPanel::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    const QPalette pal = QApplication::palette();
    const QRectF full(0, 0, width(), height());

    painter.fillRect(full, pal.color(QPalette::Window));
    painter.setPen(QPen(QColor(48, 118, 224), 1.5));
    painter.drawRect(QRectF(0.75, 0.75, width() - 1.5, height() - 1.5));

    const QSizeF winSize(width(), height());
    const QRectF r = ZoomWindowLogic::renderedBox(winSize, m_state);

    // Show a magnified grab of the exact Zoom Box region on the page. This
    // automatically includes PDF backgrounds, ruled paper, existing ink and
    // inserted objects without duplicating DocumentViewport's render pipeline.
    if (m_viewport && ZoomWindowLogic::isValid(m_state)) {
        const QPointF tl = m_viewport->pageToViewport(
            m_state.pageIndex, m_state.box.topLeft());
        const QSizeF srcSize = m_state.box.size() * m_viewport->zoomLevel();
        const QRectF srcRect(tl, srcSize);
        const QRectF clipped = srcRect.intersected(
            QRectF(0, 0, m_viewport->width(), m_viewport->height()));
        if (clipped.width() >= 2 && clipped.height() >= 2) {
            const QPixmap shot = m_viewport->grab(clipped.toAlignedRect());
            if (!shot.isNull()) {
                const qreal sx = (clipped.left() - srcRect.left()) / srcRect.width();
                const qreal sy = (clipped.top() - srcRect.top()) / srcRect.height();
                const QRectF dst(r.left() + sx * r.width(),
                                 r.top() + sy * r.height(),
                                 (clipped.width() / srcRect.width()) * r.width(),
                                 (clipped.height() / srcRect.height()) * r.height());
                painter.drawPixmap(dst, shot, shot.rect());
            }
        }
    }

    // Blue advance zone: shown when a stroke crosses the midline, mirroring
    // GoodNotes' blue forward area on the left of the Zoom Window.
    if (m_advanceHighlighted && m_state.autoAdvance) {
        painter.fillRect(QRectF(r.left(), r.top(),
                                qMin(kBlueZoneWidth, r.width() * 0.25), r.height()),
                         QColor(48, 118, 224, 75));
    }
    const qreal triggerX = ZoomWindowLogic::blueZoneStartX(winSize, m_state);
    painter.setPen(QPen(QColor(48, 118, 224, 160), 1.0, Qt::DashLine));
    painter.drawLine(QPointF(triggerX, r.top()), QPointF(triggerX, r.bottom()));
    painter.setPen(QPen(QColor(48, 118, 224), 1.0));
    painter.drawRect(r);

    // Header strip with controls.
    painter.fillRect(QRectF(1, 1, width() - 2, kHeaderHeight),
                     pal.color(QPalette::Window));
    painter.fillRect(QRectF(1, 1, width() - 2, kHeaderHeight),
                     QColor(48, 118, 224, 28));
    painter.setPen(pal.color(QPalette::Text));
    const qreal mag = ZoomWindowLogic::magnification(winSize, m_state);
    painter.drawText(QPointF(10, 19),
                     tr("Zoom Window  %1x  |  Return %2 pt")
                         .arg(mag, 0, 'f', 1)
                         .arg(m_state.returnHeight, 0, 'f', 1));

    drawControlButton(painter, Button::AutoAdvance, tr("Auto"), m_state.autoAdvance);
    drawControlButton(painter, Button::Height, tr("Height"));
    drawControlButton(painter, Button::NewLine, tr("Line"));
    drawControlButton(painter, Button::Close, tr("X"));
}

void ZoomWindowPanel::handlePointer(PointerEvent::Type type,
                                    const QPointF& localPos, qreal pressure,
                                    Qt::MouseButtons buttons,
                                    PointerEvent::Source source, bool isEraser)
{
#ifdef Q_OS_IOS
    // On iPadOS only Apple Pencil writes inside the Zoom Window; a finger
    // belongs to page panning/zooming.
    if (source != PointerEvent::Stylus) return;
#endif
    if (!m_viewport) return;

    if (type == PointerEvent::Press) {
        const Button b = buttonAt(localPos);
        if (b != Button::None) {
            m_pressedButton = b;
            return;
        }
        m_pointerDown = true;
    } else if (type == PointerEvent::Release) {
        if (m_pressedButton != Button::None) {
            const Button b = m_pressedButton;
            m_pressedButton = Button::None;
            if (b != buttonAt(localPos)) return;
            switch (b) {
            case Button::Close:
                emit closed();
                return;
            case Button::NewLine:
                emit newLineRequested();
                return;
            case Button::AutoAdvance:
                m_state.autoAdvance = !m_state.autoAdvance;
                saveAutoAdvance(m_state.autoAdvance);
                setAdvanceHighlighted(false);
                emit autoAdvanceChanged(m_state.autoAdvance);
                emit stateChanged(m_state);
                return;
            case Button::Height: {
                bool ok = false;
                const qreal h = QInputDialog::getDouble(
                    this, tr("Zoom Window return height"), tr("Points:"),
                    m_state.returnHeight, 4.0, 100.0, 1, &ok);
                if (ok) {
                    m_state.returnHeight = ZoomWindowLogic::clamp(h, 4.0, 200.0);
                    saveReturnHeight(m_state.returnHeight);
                    emit returnHeightChanged(m_state.returnHeight);
                    emit stateChanged(m_state);
                }
                return;
            }
            default:
                return;
            }
        }
        if (!m_pointerDown) return;
        m_pointerDown = false;
    } else if (type == PointerEvent::Move && !m_pointerDown) {
        return;
    }

    PointerEvent pe;
    pe.type = type;
    pe.source = source;
    pe.pageHit.pageIndex = m_state.pageIndex;
    pe.pageHit.pagePoint = ZoomWindowLogic::mapToPage(localPos, size(), m_state);
    pe.viewportPos = m_viewport->pageToViewport(m_state.pageIndex, pe.pageHit.pagePoint);
    pe.pressure = pressure;
    pe.buttons = buttons;
    pe.button = (type == PointerEvent::Press) ? Qt::LeftButton : Qt::NoButton;
    pe.isEraser = isEraser;
    pe.timestamp = QDateTime::currentMSecsSinceEpoch();
    m_viewport->forwardZoomWindowPointerEvent(pe);
}

void ZoomWindowPanel::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        handlePointer(PointerEvent::Press, event->position(), 1.0,
                      event->buttons(), PointerEvent::Mouse, false);
        event->accept();
    } else {
        QWidget::mousePressEvent(event);
    }
}

void ZoomWindowPanel::mouseMoveEvent(QMouseEvent* event)
{
    handlePointer(PointerEvent::Move, event->position(), 1.0,
                  event->buttons(), PointerEvent::Mouse, false);
    event->accept();
}

void ZoomWindowPanel::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        handlePointer(PointerEvent::Release, event->position(), 1.0,
                      event->buttons(), PointerEvent::Mouse, false);
        event->accept();
    } else {
        QWidget::mouseReleaseEvent(event);
    }
}

void ZoomWindowPanel::tabletEvent(QTabletEvent* event)
{
    PointerEvent::Type type = PointerEvent::Move;
    if (event->type() == QEvent::TabletPress) type = PointerEvent::Press;
    else if (event->type() == QEvent::TabletRelease) type = PointerEvent::Release;
    handlePointer(type, event->position(), event->pressure(),
                  event->buttons(), PointerEvent::Stylus, SN_IS_ERASER_TABLET(event));
    event->accept();
}

bool ZoomWindowPanel::event(QEvent* event)
{
    const auto t = event->type();
    if (t == QEvent::TouchBegin || t == QEvent::TouchUpdate
        || t == QEvent::TouchEnd || t == QEvent::TouchCancel) {
        handleTouch(static_cast<QTouchEvent*>(event));
        return true;
    }
    return QWidget::event(event);
}

void ZoomWindowPanel::handleTouch(QTouchEvent* event)
{
    const auto points = event->points();
    if (points.isEmpty()) {
        event->ignore();
        return;
    }
    const auto& pt = points.first();
    PointerEvent::Type type = PointerEvent::Move;
    if (event->type() == QEvent::TouchBegin) type = PointerEvent::Press;
    else if (event->type() == QEvent::TouchEnd
             || event->type() == QEvent::TouchCancel) type = PointerEvent::Release;
    handlePointer(type, pt.position(), pt.pressure(),
                  Qt::LeftButton, PointerEvent::Touch, false);
    event->accept();
}
