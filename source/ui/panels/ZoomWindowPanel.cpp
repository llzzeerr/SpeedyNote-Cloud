#include "ZoomWindowPanel.h"
#include "../../compat/qt_compat.h"

#include <QApplication>
#include <QDateTime>
#include <QFontMetricsF>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QRegion>
#include <QResizeEvent>
#include <QSettings>
#include <QTabletEvent>
#include <QTimer>
#include <QTouchEvent>

namespace {
constexpr qreal kGripHeight = 14.0;
constexpr qreal kHeaderHeight = 30.0;
constexpr qreal kHeaderTop = kGripHeight;
constexpr qreal kButtonGap = 3.0;
constexpr qreal kButtonHeight = 22.0;
constexpr qreal kBlueZoneWidth = 42.0;
}

QImage ZoomWindowPanel::renderViewportRegion(DocumentViewport* viewport,
                                             const QRect& src, qreal dpr)
{
    if (!viewport || !viewport->testAttribute(Qt::WA_WState_Created)
        || src.width() <= 0 || src.height() <= 0) {
        return QImage();
    }
    dpr = qMax(1.0, dpr);
    const QSize pxSize(qMax(1, qRound(src.width() * dpr)),
                       qMax(1, qRound(src.height() * dpr)));
    QImage canvas(pxSize, QImage::Format_RGB32);
    if (canvas.isNull()) return canvas;
    canvas.fill(Qt::white);
    // Explicit painter scale + children-free render: paints the viewport
    // canvas into the whole image at dpr resolution and never recurses into
    // child widgets (this panel included).
    QPainter p(&canvas);
    p.scale(dpr, dpr);
    viewport->render(&p, QPoint(0, 0), QRegion(src),
                     QWidget::DrawWindowBackground | QWidget::IgnoreMask);
    p.end();
    return canvas;
}

ZoomWindowPanel::ZoomWindowPanel(DocumentViewport* viewport, QWidget* parent)
    : QWidget(parent), m_viewport(viewport)
{
    setAttribute(Qt::WA_AcceptTouchEvents, true);
    setAttribute(Qt::WA_TabletTracking, true);
    setFocusPolicy(Qt::NoFocus);
    setAutoFillBackground(false);
    setMouseTracking(true);
    m_state.autoAdvance = loadAutoAdvance();
    m_panelFraction = loadPanelFraction();

    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    m_noticeTimer->setInterval(1800);
    connect(m_noticeTimer, &QTimer::timeout, this, [this]() {
        m_notice.clear();
        update();
    });
}

bool ZoomWindowPanel::loadBoxFractions(QRectF* outFractions)
{
    QSettings settings("SpeedyNote", "App");
    const QVariant v = settings.value("zoomWindow/boxFractions");
    if (!v.isValid()) return false;
    const QRectF r = v.toRectF();
    if (!(r.width() > 0.01) || !(r.height() > 0.01)) return false;
    if (r.left() < -0.001 || r.top() < -0.001) return false;
    if (r.left() >= 1.0 || r.top() >= 1.0) return false;
    if (r.width() > 1.001 || r.height() > 1.001) return false;
    if (outFractions) *outFractions = r;
    return true;
}

void ZoomWindowPanel::saveBoxFractions(const QRectF& fractions)
{
    if (!fractions.isValid() || fractions.width() <= 0.0
        || fractions.height() <= 0.0)
        return;
    QSettings settings("SpeedyNote", "App");
    settings.setValue("zoomWindow/boxFractions", fractions);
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

qreal ZoomWindowPanel::loadPanelFraction()
{
    QSettings settings("SpeedyNote", "App");
    return ZoomWindowLogic::clampPanelFraction(
        settings.value("zoomWindow/panelFraction",
                       ZoomWindowLogic::kPanelDefaultFraction).toDouble());
}

void ZoomWindowPanel::savePanelFraction(qreal fraction)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue("zoomWindow/panelFraction",
                      ZoomWindowLogic::clampPanelFraction(fraction));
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

void ZoomWindowPanel::setPanelFraction(qreal fraction)
{
    m_panelFraction = ZoomWindowLogic::clampPanelFraction(fraction);
}

void ZoomWindowPanel::showNotice(const QString& text)
{
    if (text.isEmpty()) return;
    m_notice = text;
    if (m_noticeTimer) m_noticeTimer->start();
    update();
}

void ZoomWindowPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    update();
}

QRectF ZoomWindowPanel::buttonRect(Button button) const
{
    const qreal y = kHeaderTop + 4.0;
    const qreal right = width() - 4.0;
    const qreal closeW = 28.0;
    const qreal iconW = 30.0;
    const qreal autoW = 50.0;
    switch (button) {
    case Button::Close:
        return QRectF(right - closeW, y, closeW, kButtonHeight);
    case Button::Reset:
        return QRectF(right - closeW - kButtonGap - iconW, y, iconW, kButtonHeight);
    case Button::NewLine:
        return QRectF(right - closeW - kButtonGap - iconW - kButtonGap - iconW,
                      y, iconW, kButtonHeight);
    case Button::AutoAdvance:
        return QRectF(right - closeW - kButtonGap - iconW - kButtonGap - iconW
                      - kButtonGap - autoW, y, autoW, kButtonHeight);
    default:
        return QRectF();
    }
}

ZoomWindowPanel::Button ZoomWindowPanel::buttonAt(const QPointF& pos) const
{
    if (pos.y() < kHeaderTop || pos.y() > kHeaderTop + kHeaderHeight)
        return Button::None;
    const Button order[] = { Button::Close, Button::Reset, Button::NewLine,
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
    painter.setBrush(active ? QColor(48, 118, 224, 200)
                            : pal.color(QPalette::Button));
    painter.drawRoundedRect(r, 4, 4);
    painter.setPen(active ? Qt::white : pal.color(QPalette::ButtonText));
    painter.drawText(r, Qt::AlignCenter, label);
}

void ZoomWindowPanel::drawIconButton(QPainter& painter, Button button,
                                     bool active) const
{
    const QRectF r = buttonRect(button);
    const QPalette pal = QApplication::palette();
    painter.save();
    painter.setPen(QPen(pal.color(QPalette::Mid), 0.8));
    painter.setBrush(active ? QColor(48, 118, 224, 200)
                            : pal.color(QPalette::Button));
    painter.drawRoundedRect(r, 4, 4);

    const QColor ink = active ? QColor(Qt::white) : pal.color(QPalette::ButtonText);
    painter.setPen(QPen(ink, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    const QPointF c = r.center();

    if (button == Button::NewLine) {
        // Return / wrap arrow: right then down, ending with a left arrowhead.
        const qreal left = c.x() - 7.0;
        const qreal right = c.x() + 7.0;
        const qreal top = c.y() - 4.5;
        const qreal bottom = c.y() + 4.5;
        painter.drawLine(QPointF(right, top), QPointF(left + 3.0, top));
        painter.drawLine(QPointF(left + 3.0, top), QPointF(left + 3.0, bottom));
        painter.drawLine(QPointF(left + 3.0, bottom), QPointF(left, bottom));
        painter.drawLine(QPointF(left, bottom), QPointF(left + 3.0, bottom - 3.0));
        painter.drawLine(QPointF(left, bottom), QPointF(left + 3.0, bottom + 3.0));
    } else if (button == Button::Reset) {
        // Counter-clockwise circular arrow.
        const QRectF arcR(c.x() - 6.0, c.y() - 6.0, 12.0, 12.0);
        painter.drawArc(arcR, 40 * 16, 280 * 16);
        const QPointF tip(c.x() + 5.4, c.y() - 2.8);
        painter.drawLine(tip, QPointF(tip.x() - 4.0, tip.y() - 0.6));
        painter.drawLine(tip, QPointF(tip.x() - 0.8, tip.y() + 3.8));
    } else if (button == Button::Close) {
        painter.drawLine(QPointF(c.x() - 5.0, c.y() - 5.0),
                         QPointF(c.x() + 5.0, c.y() + 5.0));
        painter.drawLine(QPointF(c.x() + 5.0, c.y() - 5.0),
                         QPointF(c.x() - 5.0, c.y() + 5.0));
    }
    painter.restore();
}

void ZoomWindowPanel::paintGrip(QPainter& painter) const
{
    const QPalette pal = QApplication::palette();
    painter.fillRect(QRectF(1, 1, width() - 2, kGripHeight - 1),
                     pal.color(QPalette::Window));
    painter.setPen(Qt::NoPen);
    painter.setBrush(pal.color(QPalette::Mid));
    const qreal gw = 44.0;
    painter.drawRoundedRect(QRectF((width() - gw) * 0.5,
                                   (kGripHeight - 4.0) * 0.5, gw, 4.0), 2, 2);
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

    // Show a magnified snapshot of the exact Zoom Box region on the page.
    // This automatically includes PDF backgrounds, ruled paper, existing ink
    // and inserted objects without duplicating DocumentViewport's render
    // pipeline.
    if (m_viewport && ZoomWindowLogic::isValid(m_state)) {
        const QPointF tl = m_viewport->pageToViewport(
            m_state.pageIndex, m_state.box.topLeft());
        const QSizeF srcSize = m_state.box.size() * m_viewport->zoomLevel();
        const QRectF srcRect(tl, srcSize);
        const QRectF clipped = srcRect.intersected(
            QRectF(0, 0, m_viewport->width(), m_viewport->height()));
        if (clipped.width() >= 2 && clipped.height() >= 2) {
            const QRect src = clipped.toAlignedRect();
            const qreal dpr = qMax(1.0, m_viewport->devicePixelRatioF());
            const QImage canvas = renderViewportRegion(m_viewport, src, dpr);
            if (!canvas.isNull()) {
                const qreal sx = (clipped.left() - srcRect.left()) / srcRect.width();
                const qreal sy = (clipped.top() - srcRect.top()) / srcRect.height();
                const QRectF dst(r.left() + sx * r.width(),
                                 r.top() + sy * r.height(),
                                 (clipped.width() / srcRect.width()) * r.width(),
                                 (clipped.height() / srcRect.height()) * r.height());
                painter.save();
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                painter.drawImage(dst, canvas,
                                  QRectF(0, 0, canvas.width(), canvas.height()));
                painter.restore();
            }
        }
    }

    // Blue advance zone: shown when a stroke reaches the trigger line.
    if (m_advanceHighlighted && m_state.autoAdvance) {
        const qreal triggerX = ZoomWindowLogic::blueZoneStartX(winSize, m_state);
        painter.fillRect(QRectF(triggerX, r.top(),
                                qMax(0.0, r.right() - triggerX), r.height()),
                         QColor(48, 118, 224, 55));
    }
    const qreal triggerX = ZoomWindowLogic::blueZoneStartX(winSize, m_state);
    painter.setPen(QPen(QColor(48, 118, 224, 160), 1.0, Qt::DashLine));
    painter.drawLine(QPointF(triggerX, r.top()), QPointF(triggerX, r.bottom()));
    painter.setPen(QPen(QColor(48, 118, 224), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(r);

    // Grip strip + header band with controls.
    paintGrip(painter);
    painter.fillRect(QRectF(1, kHeaderTop, width() - 2, kHeaderHeight),
                     QColor(48, 118, 224, 28));
    painter.setPen(QPen(pal.color(QPalette::Mid), 0.6));
    painter.drawLine(QPointF(1, kHeaderTop), QPointF(width() - 1, kHeaderTop));

    const qreal mag = ZoomWindowLogic::magnification(winSize, m_state);
    const int lines = m_state.lineStep > 0.0
                          ? qMax(1, qRound(m_state.box.height() / m_state.lineStep))
                          : 1;
    const QString title = tr("Zoom Window  %1x  ·  %2 lines")
                              .arg(mag, 0, 'f', 1)
                              .arg(lines);
    const QRectF titleRect(10.0, kHeaderTop, qMax(0.0, buttonRect(Button::AutoAdvance).left() - 16.0),
                           kHeaderHeight);
    painter.setPen(pal.color(QPalette::Text));
    painter.drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft, title);

    drawControlButton(painter, Button::AutoAdvance, tr("Auto"), m_state.autoAdvance);
    drawIconButton(painter, Button::NewLine);
    drawIconButton(painter, Button::Reset);
    drawIconButton(painter, Button::Close);

    if (!m_notice.isEmpty()) {
        painter.save();
        QFont f = painter.font();
        f.setPointSizeF(qMax(9.0, f.pointSizeF() - 1.0));
        painter.setFont(f);
        const QFontMetricsF fm(f);
        const qreal tw = fm.horizontalAdvance(m_notice);
        const QRectF pill((width() - tw - 24.0) * 0.5,
                          height() - 38.0, tw + 24.0, 26.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(24, 36, 56, 210));
        painter.drawRoundedRect(pill, 13, 13);
        painter.setPen(Qt::white);
        painter.drawText(pill, Qt::AlignCenter, m_notice);
        painter.restore();
    }
}

void ZoomWindowPanel::handlePointer(PointerEvent::Type type,
                                    const QPointF& localPos, qreal pressure,
                                    Qt::MouseButtons buttons,
                                    PointerEvent::Source source, bool isEraser)
{
    if (!m_viewport) return;

    // Top grip strip resizes the panel height. Works with a finger, mouse or
    // pencil on every platform and is handled before any source filtering.
    if (type == PointerEvent::Press && localPos.y() <= kGripHeight) {
        m_gripDragging = true;
        m_pressedButton = Button::None;
        m_gripStartGlobal = mapToGlobal(localPos.toPoint());
        m_gripStartFraction = m_panelFraction;
        return;
    }
    if (m_gripDragging) {
        if (type == PointerEvent::Move) {
            const QPointF g = mapToGlobal(localPos.toPoint());
            const qreal vh = qMax(1, m_viewport->height());
            const qreal frac = ZoomWindowLogic::clampPanelFraction(
                m_gripStartFraction - (g.y() - m_gripStartGlobal.y()) / vh);
            if (qAbs(frac - m_panelFraction) > 0.001) {
                m_panelFraction = frac;
                emit panelFractionChanged(m_panelFraction);
            }
            return;
        }
        if (type == PointerEvent::Release) {
            m_gripDragging = false;
            emit panelFractionChanged(m_panelFraction);
            return;
        }
        return;
    }

    if (type == PointerEvent::Press) {
        const Button b = buttonAt(localPos);
        if (b != Button::None) {
            m_pressedButton = b;
            m_pointerDown = false;
            return;
        }
        // Header/top strip never draws.
        if (localPos.y() <= kHeaderTop + kHeaderHeight) return;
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
            case Button::Reset:
                emit resetRequested();
                return;
            case Button::AutoAdvance:
                m_state.autoAdvance = !m_state.autoAdvance;
                saveAutoAdvance(m_state.autoAdvance);
                setAdvanceHighlighted(false);
                emit autoAdvanceChanged(m_state.autoAdvance);
                emit stateChanged(m_state);
                return;
            default:
                return;
            }
        }
        if (!m_pointerDown) return;
        m_pointerDown = false;
    } else if (type == PointerEvent::Move && !m_pointerDown) {
        return;
    }

#ifdef Q_OS_IOS
    // On iPadOS only the Apple Pencil writes inside the Zoom Window. A finger
    // still operates the grip and header buttons above; Qt's mouse-synthesized
    // tablet events also arrive as Mouse and must remain accepted so writing
    // works when the platform reports the pencil that way.
    if (source == PointerEvent::Touch) return;
#endif

    if (type == PointerEvent::Press) {
        if (m_pointerDown) return;  // ignore duplicate press (tablet + mouse)
        m_pointerDown = true;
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
