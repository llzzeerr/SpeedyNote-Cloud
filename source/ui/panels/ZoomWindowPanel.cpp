#include "ZoomWindowPanel.h"
#include "../../core/DocumentViewport.h"
#include "../../compat/qt_compat.h"

#include <QApplication>
#include <QDateTime>
#include <QFontMetricsF>
#include <QHideEvent>
#include <QImage>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QRegion>
#include <QResizeEvent>
#include <QSettings>
#include <QTabletEvent>
#include <QTimer>
#include <QTouchEvent>

#ifdef Q_OS_IOS
#include "../../ios/IOSTouchTracker.h"
#endif

namespace {
constexpr qreal kGripHeight = 14.0;
constexpr qreal kHeaderHeight = 30.0;
constexpr qreal kHeaderTop = kGripHeight;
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
    // paintEvent fills the whole rect with the window colour first, so the
    // panel is opaque: showing it does not need a parent repaint underneath.
    setAttribute(Qt::WA_OpaquePaintEvent, true);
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

qreal ZoomWindowPanel::loadDefaultWidthFraction()
{
    QSettings settings("SpeedyNote", "App");
    return ZoomWindowLogic::clampDefaultWidthFraction(
        settings.value("zoomWindow/defaultWidthFraction",
                       ZoomWindowLogic::kDefaultWidthFraction).toDouble());
}

qreal ZoomWindowPanel::loadDefaultHeightFraction()
{
    QSettings settings("SpeedyNote", "App");
    return ZoomWindowLogic::clampDefaultHeightFraction(
        settings.value("zoomWindow/defaultHeightFraction",
                       ZoomWindowLogic::kDefaultHeightFraction).toDouble());
}

void ZoomWindowPanel::saveDefaultBoxFractions(qreal widthFraction,
                                              qreal heightFraction)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue("zoomWindow/defaultWidthFraction",
                      ZoomWindowLogic::clampDefaultWidthFraction(widthFraction));
    settings.setValue("zoomWindow/defaultHeightFraction",
                      ZoomWindowLogic::clampDefaultHeightFraction(heightFraction));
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
    case Button::Locate:
        return locateRect();
    default:
        return QRectF();
    }
}

// v57: left-aligned header button labelled with the mapped page number, e.g.
// "定位 P3". Tapping it scrolls the page so the Zoom Box is on screen.
QString ZoomWindowPanel::locateLabel() const
{
    const int page = qMax(0, m_state.pageIndex) + 1;
    return tr("定位 P%1").arg(page);
}

QRectF ZoomWindowPanel::locateRect() const
{
    const QFontMetricsF fm(font());
    const qreal w = qBound(52.0, fm.horizontalAdvance(locateLabel()) + 16.0, 110.0);
    return QRectF(8.0, kHeaderTop + 4.0, w, kButtonHeight);
}

ZoomWindowPanel::Button ZoomWindowPanel::buttonAt(const QPointF& pos) const
{
    if (pos.y() < kHeaderTop || pos.y() > kHeaderTop + kHeaderHeight)
        return Button::None;
    const Button order[] = { Button::Close, Button::Reset, Button::NewLine,
                             Button::AutoAdvance, Button::Locate };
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

    // v55: Render the page region covered by the Zoom Box directly into an
    // image sized to the letterboxed pane. The panel therefore always shows
    // exactly the Zoom Box region (same rectangle the pen maps into), never
    // a viewport-clipped or DPR-misaligned slice of the canvas.
    if (m_viewport && ZoomWindowLogic::isValid(m_state) && r.width() >= 1.0
        && r.height() >= 1.0) {
        const qreal dpr = qMax(1.0, devicePixelRatioF());
        const QSize px(qMax(1, qRound(r.width() * dpr)),
                       qMax(1, qRound(r.height() * dpr)));
        const quint64 contentKey = m_viewport->zoomRegionContentKey(
            m_state.pageIndex, m_state.box, px, dpr);
        RegionCache& cache = m_regionCache;
        if (!cache.valid || cache.pageIndex != m_state.pageIndex
            || cache.box != m_state.box || cache.pxSize != px
            || !qFuzzyCompare(cache.dpr, dpr) || cache.contentKey != contentKey) {
            cache.valid = false;
            QImage canvas = m_viewport->renderPageRegionImage(
                m_state.pageIndex, m_state.box, px);
            if (!canvas.isNull()) {
                cache.valid = true;
                cache.image = canvas;
                cache.pageIndex = m_state.pageIndex;
                cache.box = m_state.box;
                cache.pxSize = px;
                cache.dpr = dpr;
                cache.contentKey = contentKey;
            }
        }
        if (cache.valid && !cache.image.isNull()) {
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.drawImage(r, cache.image);
            painter.restore();
        }
        // Laser ink is live presentation ink composited on top of the cached
        // region image, so laser moves never invalidate the cache.
        m_viewport->paintZoomWindowLaser(painter, m_state.pageIndex,
                                         m_state.box, r);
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
    const QString title = tr("Zoom Window  %1x").arg(mag, 0, 'f', 1);
    const qreal titleLeft = locateRect().right() + 8.0;
    const QRectF titleRect(titleLeft, kHeaderTop,
                           qMax(0.0, buttonRect(Button::AutoAdvance).left() - 12.0
                                         - titleLeft),
                           kHeaderHeight);
    painter.setPen(pal.color(QPalette::Text));
    painter.drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft,
                     QFontMetricsF(painter.font()).elidedText(
                         title, Qt::ElideRight, titleRect.width()));

    drawControlButton(painter, Button::Locate, locateLabel());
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

    // v56: a Pencil press starts writing, so any in-flight finger pan/pinch on
    // the panel must stop first (palm rejection / clean handoff).
    if (type == PointerEvent::Press && source == PointerEvent::Stylus
        && m_touchMode != TouchMode::None) {
        cancelTouchGesture();
    }

    // v57: a Pencil Release that lands on the panel without a matching press
    // here belongs to a gesture started elsewhere (page pan, box drag). Tell
    // the viewport so palm rejection and drag state never stick.
    if (type == PointerEvent::Release && source == PointerEvent::Stylus
        && !m_pointerDown && !m_gripDragging
        && m_pressedButton == Button::None) {
        if (m_viewport) m_viewport->notifyStylusContactEnded();
        return;
    }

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
            case Button::Locate:
                emit locateRequested();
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
        QTouchEvent* touch = static_cast<QTouchEvent*>(event);
        // v59: Qt's touch target map keeps cancelled points forever, so an
        // event delivered here may actually belong to the page (hidden panel
        // after the Zoom Window closes, or a page finger when another finger
        // was on the panel). Re-dispatch those to the viewport.
        if (shouldProxyTouchToViewport(touch)) {
            if (touch->type() == QEvent::TouchCancel)
                cancelTouchGesture();
            event->accept();
            if (m_viewport) {
                const QPointF offset(mapTo(m_viewport, QPoint(0, 0)));
                m_viewport->handleProxiedPanelTouch(touch, offset);
            }
            return true;
        }
        handleTouch(touch);
        return true;
    }
    return QWidget::event(event);
}

void ZoomWindowPanel::hideEvent(QHideEvent* event)
{
    cancelTouchGesture();
    m_touchZone.clear();
    QWidget::hideEvent(event);
}

bool ZoomWindowPanel::shouldProxyTouchToViewport(QTouchEvent* event)
{
    const auto& rawPts = SN_TOUCH_POINTS(event);
    QVector<TouchZoneSample> samples;
    samples.reserve(rawPts.size());
    for (const auto& pt : rawPts) {
        samples.append(TouchZoneSample{pt.id(), SN_TP_POS(pt),
                                       pt.state() == SN_TP_RELEASED});
    }
    const bool hidden = !isVisible();
    const bool isCancel = event->type() == QEvent::TouchCancel;
    // Proxied side = the page. A hidden panel owns nothing, so every touch
    // Qt still delivers to it is a page touch.
    auto isPagePoint = [this](const QPointF& panelLocal) {
        return !QRectF(rect()).contains(panelLocal);
    };
    const TouchZoneTracker::Decision d =
        m_touchZone.update(samples, isCancel, hidden, isPagePoint);
    if (isCancel)
        return d.anyTrackedProxied;
    return d.hasPoints && d.allProxied;
}

void ZoomWindowPanel::handleTouchFromViewport(QTouchEvent* event,
                                              const QPointF& posOffset)
{
    handleTouch(event, posOffset);
}

void ZoomWindowPanel::cancelTouchGesture()
{
    if (m_touchMode == TouchMode::ContentPan) {
        endContentPan();
    } else if (m_touchMode == TouchMode::Pinch) {
        endBoxPinch();
    } else if (m_touchMode == TouchMode::Grip) {
        m_gripDragging = false;
    } else if (m_touchMode == TouchMode::HeaderTap) {
        m_pressedButton = Button::None;
    }
    m_touchMode = TouchMode::None;
}

void ZoomWindowPanel::applyBoxEdit(const QRectF& newBox)
{
    if (!m_viewport || !ZoomWindowLogic::isValid(m_state)) return;
    ZoomWindowLogic::State st = m_state;
    st.box = newBox;
    // The viewport clamps/normalises and pushes the state back through
    // setState(), so the panel, the Zoom Box on the page and the magnified
    // image always agree during the gesture.
    m_viewport->setZoomWindowState(st);
}

void ZoomWindowPanel::beginContentPan(const QPointF& pos)
{
    if (!m_viewport || !ZoomWindowLogic::isValid(m_state)) return;
    m_touchMode = TouchMode::ContentPan;
    m_touchStartPos = pos;
    m_touchLastPos = pos;
    m_touchStartState = m_state;
    m_touchStartBox = m_state.box;
}

void ZoomWindowPanel::updateContentPan(const QPointF& pos)
{
    if (m_touchMode != TouchMode::ContentPan) return;
    if (!ZoomWindowLogic::isValid(m_touchStartState)) return;
    const qreal mag = ZoomWindowLogic::magnification(QSizeF(size()), m_touchStartState);
    if (mag <= 0.001) return;
    const QPointF delta = pos - m_touchStartPos;
    // Dragging the magnified content right/down moves the mapped page region
    // left/up, exactly like grabbing paper: content stays under the finger.
    QRectF nb;
    ZoomWindowLogic::movedBox(m_touchStartState, m_touchStartBox,
                              -delta.x() / mag, -delta.y() / mag, &nb);
    applyBoxEdit(nb);
}

void ZoomWindowPanel::endContentPan()
{
    if (m_touchMode != TouchMode::ContentPan) return;
    m_touchMode = TouchMode::None;
    if (m_viewport) m_viewport->commitZoomWindowGeometry();
}

void ZoomWindowPanel::beginBoxPinch(const QPointF& p1, const QPointF& p2)
{
    if (!m_viewport || !ZoomWindowLogic::isValid(m_state)) return;
    const QPointF centroid = (p1 + p2) * 0.5;
    m_touchMode = TouchMode::Pinch;
    m_touchStartState = m_state;
    m_touchStartBox = m_state.box;
    m_touchPinchInitDist = qMax(1.0, QLineF(p1, p2).length());
    m_touchPinchTotal = 1.0;
    m_touchPinchActivated = false;
    m_touchPinchAnchorPage =
        ZoomWindowLogic::mapToPage(centroid, QSizeF(size()), m_state);
    m_touchLastPos = centroid;
}

void ZoomWindowPanel::updateBoxPinch(const QPointF& p1, const QPointF& p2)
{
    if (m_touchMode != TouchMode::Pinch) return;
    if (!ZoomWindowLogic::isValid(m_touchStartState)
        || m_touchPinchInitDist <= 0.01)
        return;
    const QPointF centroid = (p1 + p2) * 0.5;
    const qreal dist = qMax(1.0, QLineF(p1, p2).length());
    if (!m_touchPinchActivated) {
        if (qAbs(dist - m_touchPinchInitDist) / m_touchPinchInitDist > 0.10)
            m_touchPinchActivated = true;
    }
    const qreal desired = m_touchPinchActivated
                              ? qBound(0.2, dist / m_touchPinchInitDist, 5.0)
                              : 1.0;
    // Light smoothing so the mapping scales without jitter.
    m_touchPinchTotal = m_touchPinchTotal * 0.65 + desired * 0.35;
    QRectF nb;
    ZoomWindowLogic::scaledBoxAround(m_touchStartState, QSizeF(size()),
                                     m_touchPinchTotal,
                                     m_touchPinchAnchorPage, centroid, &nb);
    applyBoxEdit(nb);
    m_touchLastPos = centroid;
}

void ZoomWindowPanel::endBoxPinch()
{
    if (m_touchMode != TouchMode::Pinch) return;
    m_touchMode = TouchMode::None;
    if (m_viewport) m_viewport->commitZoomWindowGeometry();
}

void ZoomWindowPanel::handleTouch(QTouchEvent* event, const QPointF& posOffset)
{
    if (!m_viewport) {
        event->ignore();
        return;
    }
    const auto type = event->type();
    const auto& rawPts = SN_TOUCH_POINTS(event);
    QVector<QPointF> pts;
    pts.reserve(rawPts.size());
    for (const auto& pt : rawPts) {
        if (pt.state() != SN_TP_RELEASED) pts.append(SN_TP_POS(pt) + posOffset);
    }
    const QPointF rawPos = !rawPts.isEmpty()
        ? SN_TP_POS(rawPts.first()) + posOffset : m_touchLastPos;
    int fingerCount = pts.size();
    // v59: do not inflate with IOSTouchTracker::getNativeTouchCount(). That
    // counts fingers anywhere on the screen (toolbar, page, other widgets),
    // so a finger on the page made a one-finger panel gesture look like a
    // two/three-finger one. Qt already splits incoming points per target
    // widget, so pts is the authoritative set for the panel.

    auto singlePos = [&](const QVector<QPointF>& qt) -> QPointF {
        if (!qt.isEmpty()) return qt.first();
#ifdef Q_OS_IOS
        QPointF g;
        if (IOSTouchTracker::getNativeTouchPosition(0, g))
            return mapFromGlobal(g);
#endif
        return m_touchLastPos;
    };
    auto twoPos = [&](const QVector<QPointF>& qt, QPointF* a, QPointF* b) -> bool {
        if (qt.size() >= 2) {
            *a = qt.at(0);
            *b = qt.at(1);
            return true;
        }
        // v59: native fallback only when the event itself lacks two points;
        // native ordering/count can include fingers outside the panel.
#ifdef Q_OS_IOS
        const qint64 age = IOSTouchTracker::getTimeSinceLastTouch();
        if (IOSTouchTracker::getNativeTouchCount() >= 2 && age >= 0 && age < 150) {
            QPointF g1, g2;
            if (IOSTouchTracker::getNativeTouchPositions(g1, g2)) {
                *a = mapFromGlobal(g1);
                *b = mapFromGlobal(g2);
                return true;
            }
        }
#endif
        return false;
    };

    // TouchCancel always resets first: a cancelled sequence must never be
    // left marked Swallow by the palm-rejection branch below.
    if (type == QEvent::TouchCancel) {
        cancelTouchGesture();
        event->accept();
        return;
    }

    // Palm rejection while the Apple Pencil is down (writes in the panel or
    // manipulates the page): ignore and swallow fingers until they all lift.
    // isStylusContactActive() self-heals a lost Pencil Release on iOS.
    if (m_viewport->isStylusContactActive()) {
        cancelTouchGesture();
        m_touchMode = (type == QEvent::TouchEnd && pts.isEmpty())
                          ? TouchMode::None : TouchMode::Swallow;
        event->accept();
        return;
    }

    if (type == QEvent::TouchBegin) {
        if (m_touchMode == TouchMode::Swallow) {
            // v57: recover if the swallowed sequence's release was lost: only
            // when this is the sole panel contact adopt the finger. v59: judge
            // by the panel's own points; the global native count includes
            // fingers resting on the page/toolbar and blocked recovery.
            const bool onlyThisFinger = pts.size() <= 1;
            if (!onlyThisFinger) {
                event->accept();
                return;
            }
            m_touchMode = TouchMode::None;
        }
        if (fingerCount >= 3) {
            cancelTouchGesture();
            m_touchMode = TouchMode::Swallow;
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::None) {
            const QPointF pos = !pts.isEmpty() ? pts.first() : rawPos;
            m_touchLastPos = pos;
            if (pos.y() <= kGripHeight) {
                m_touchMode = TouchMode::Grip;
                handlePointer(PointerEvent::Press, pos, 1.0, Qt::LeftButton,
                              PointerEvent::Touch, false);
            } else if (pos.y() <= kHeaderTop + kHeaderHeight) {
                m_touchMode = TouchMode::HeaderTap;
                handlePointer(PointerEvent::Press, pos, 1.0, Qt::LeftButton,
                              PointerEvent::Touch, false);
            } else if (fingerCount >= 2) {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) beginBoxPinch(a, b);
            } else {
                beginContentPan(pos);
            }
        } else if (m_touchMode == TouchMode::ContentPan) {
            if (fingerCount >= 2) {
                endContentPan();
                QPointF a, b;
                if (twoPos(pts, &a, &b)) beginBoxPinch(a, b);
            }
        } else if (m_touchMode == TouchMode::Pinch) {
            if (fingerCount >= 2) {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) updateBoxPinch(a, b);
            }
        }
        event->accept();
        return;
    }

    if (type == QEvent::TouchUpdate) {
        if (m_touchMode == TouchMode::None || m_touchMode == TouchMode::Swallow) {
            event->accept();
            return;
        }
        if (fingerCount >= 3) {
            cancelTouchGesture();
            m_touchMode = TouchMode::Swallow;
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::Grip) {
            const QPointF pos = !pts.isEmpty() ? pts.first() : rawPos;
            m_touchLastPos = pos;
            handlePointer(PointerEvent::Move, pos, 1.0, Qt::LeftButton,
                          PointerEvent::Touch, false);
        } else if (m_touchMode == TouchMode::HeaderTap) {
            if (!pts.isEmpty()) m_touchLastPos = pts.first();
        } else if (m_touchMode == TouchMode::ContentPan) {
            if (fingerCount >= 2) {
                endContentPan();
                QPointF a, b;
                if (twoPos(pts, &a, &b)) beginBoxPinch(a, b);
            } else {
                const QPointF pos = singlePos(pts);
                m_touchLastPos = pos;
                updateContentPan(pos);
            }
        } else if (m_touchMode == TouchMode::Pinch) {
            if (fingerCount < 2) {
                endBoxPinch();
                if (fingerCount == 1) beginContentPan(singlePos(pts));
            } else {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) {
                    m_touchLastPos = (a + b) * 0.5;
                    updateBoxPinch(a, b);
                }
            }
        }
        event->accept();
        return;
    }

    if (type == QEvent::TouchEnd) {
        if (m_touchMode == TouchMode::Swallow) {
            if (pts.isEmpty()) m_touchMode = TouchMode::None;
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::Pinch) {
            // v57: judge by the panel's own remaining touch points so a
            // gesture always ends when the fingers lift (the native count
            // also includes fingers resting elsewhere on the screen).
            if (pts.size() >= 2) {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) updateBoxPinch(a, b);
            } else {
                endBoxPinch();
                if (!pts.isEmpty()) beginContentPan(singlePos(pts));
            }
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::ContentPan) {
            if (!pts.isEmpty()) {
                updateContentPan(singlePos(pts));
            } else {
                endContentPan();
            }
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::Grip) {
            const QPointF pos = rawPos;
            m_touchLastPos = pos;
            handlePointer(PointerEvent::Release, pos, 1.0, Qt::LeftButton,
                          PointerEvent::Touch, false);
            m_touchMode = TouchMode::None;
            event->accept();
            return;
        }
        if (m_touchMode == TouchMode::HeaderTap) {
            handlePointer(PointerEvent::Release, m_touchLastPos, 1.0,
                          Qt::LeftButton, PointerEvent::Touch, false);
            m_touchMode = TouchMode::None;
            event->accept();
            return;
        }
        m_touchMode = TouchMode::None;
        event->accept();
        return;
    }
}
