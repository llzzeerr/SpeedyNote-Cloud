#ifndef ZOOMWINDOWPANEL_H
#define ZOOMWINDOWPANEL_H

#include <QPointF>
#include <QImage>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QWidget>
#include "../../core/ViewportTypes.h"  // PointerEvent
#include "../../core/TouchZoneTracker.h"
#include "../../core/ZoomWindowLogic.h"

class DocumentViewport;
class QMouseEvent;
class QPaintEvent;
class QTabletEvent;
class QTimer;
class QTouchEvent;
class QPainter;
class QHideEvent;

/**
 * @file ZoomWindowPanel.h
 * @brief Bottom magnified handwriting panel (GoodNotes "Zoom Window").
 *
 * The panel shows a magnified view of the page region described by
 * ZoomWindowLogic::State::box (the Zoom Box drawn on the page by
 * DocumentViewport). Pointer input inside the panel is mapped back into
 * page-local coordinates and forwarded to DocumentViewport's normal stroke
 * pipeline, so ink is saved, undoable and exported like any other stroke.
 *
 * v55:
 *  - The magnified image is rendered straight from the page region the Zoom
 *    Box covers (DocumentViewport::renderPageRegionImage), so the bottom
 *    window and the page's Zoom Box always show the exact same rectangle,
 *    independent of viewport clipping, scrolling or device pixel ratio.
 *  - Drag the top grip strip to resize the panel height (30%-60% of the
 *    viewport, default 50%); persisted across sessions.
 *  - Header keeps only Auto, wrap icon, reset icon and close. The title shows
 *    only the magnification (no "N lines", since templates vary).
 *  - v56: a finger in the content area drags the mapping (moves the Zoom
 *    Box) and two fingers pinch to scale the mapping around the pinch
 *    centroid; the grip/header still resize the panel and press buttons. The
 *    Apple Pencil still writes, and finger input is ignored while it is down
 *    (palm rejection).
 *  - v57: header gains a "定位 Pn" button that scrolls the viewport so the
 *    mapped Zoom Box is visible above the panel (page number = mapped page).
 */
class ZoomWindowPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ZoomWindowPanel(DocumentViewport* viewport, QWidget* parent = nullptr);

    void setState(const ZoomWindowLogic::State& state);
    ZoomWindowLogic::State state() const { return m_state; }

    void setAdvanceHighlighted(bool on);
    bool isAdvanceHighlighted() const { return m_advanceHighlighted; }

    void setPanelFraction(qreal fraction);
    qreal panelFraction() const { return m_panelFraction; }

    void showNotice(const QString& text);

    // v59: touch events belong to the panel only while it is visible and the
    // point started inside it. The viewport calls this when Qt routed a
    // panel-originated touch to the viewport instead (stale touch-target map);
    // `posOffset` maps the event's viewport-local positions into panel space.
    void handleTouchFromViewport(QTouchEvent* event, const QPointF& posOffset);

    QSize sizeHint() const override { return QSize(480, 360); }

    static bool loadBoxFractions(QRectF* outFractions);
    static void saveBoxFractions(const QRectF& fractions);
    static bool loadAutoAdvance();
    static void saveAutoAdvance(bool enabled);
    static qreal loadPanelFraction();
    static void savePanelFraction(qreal fraction);
    /// v55: default Zoom Box size (page fractions) configured in Control Panel.
    static qreal loadDefaultWidthFraction();
    static qreal loadDefaultHeightFraction();
    static void saveDefaultBoxFractions(qreal widthFraction, qreal heightFraction);

signals:
    void stateChanged(const ZoomWindowLogic::State& state);
    void closed();
    void newLineRequested();
    void resetRequested();
    void locateRequested();
    void panelFractionChanged(qreal fraction);
    void autoAdvanceChanged(bool enabled);

protected:
    bool event(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void tabletEvent(QTabletEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    enum class Button { None, AutoAdvance, NewLine, Reset, Close, Locate };
    QRectF buttonRect(Button button) const;
    QRectF locateRect() const;
    QString locateLabel() const;
    Button buttonAt(const QPointF& pos) const;
    void handlePointer(PointerEvent::Type type, const QPointF& localPos,
                       qreal pressure, Qt::MouseButtons buttons,
                       PointerEvent::Source source, bool isEraser);
    void handleTouch(QTouchEvent* event, const QPointF& posOffset = QPointF());
    bool shouldProxyTouchToViewport(QTouchEvent* event);
    // v56: bottom-panel finger gestures (pan/pinch the mapped page region).
    enum class TouchMode { None, Grip, HeaderTap, ContentPan, Pinch, Swallow };
    void cancelTouchGesture();
    void beginContentPan(const QPointF& pos);
    void updateContentPan(const QPointF& pos);
    void endContentPan();
    void beginBoxPinch(const QPointF& p1, const QPointF& p2);
    void updateBoxPinch(const QPointF& p1, const QPointF& p2);
    void endBoxPinch();
    void applyBoxEdit(const QRectF& newBox);
    void drawControlButton(QPainter& painter, Button button,
                           const QString& label, bool active = false) const;
    void drawIconButton(QPainter& painter, Button button, bool active = false) const;
    void paintGrip(QPainter& painter) const;

    QPointer<DocumentViewport> m_viewport;
    ZoomWindowLogic::State m_state;
    bool m_advanceHighlighted = false;
    bool m_pointerDown = false;
    bool m_gripDragging = false;
    qreal m_panelFraction = ZoomWindowLogic::kPanelDefaultFraction;
    qreal m_gripStartFraction = ZoomWindowLogic::kPanelDefaultFraction;
    QPointF m_gripStartGlobal;
    Button m_pressedButton = Button::None;
    QString m_notice;
    QTimer* m_noticeTimer = nullptr;

    // v56 bottom-panel touch gesture state
    TouchMode m_touchMode = TouchMode::None;
    QPointF m_touchStartPos;
    QPointF m_touchLastPos;
    ZoomWindowLogic::State m_touchStartState;
    QRectF m_touchStartBox;
    QPointF m_touchPinchAnchorPage;
    qreal m_touchPinchInitDist = 1.0;
    qreal m_touchPinchTotal = 1.0;
    bool m_touchPinchActivated = false;
    // v59: latches whether each touch id started on the page (proxied to the
    // viewport) or on the panel.
    TouchZoneTracker m_touchZone;

    // v60: cached magnified region image. renderPageRegionImage() is only
    // re-run when the page/box/pixel size/DPR or viewport content key changes;
    // laser moves and repeated show/hide blit the cached image instead. Laser
    // ink is composited live on top (never baked into the cached image).
    struct RegionCache {
        bool valid = false;
        QImage image;
        int pageIndex = -1;
        QRectF box;
        QSize pxSize;
        qreal dpr = 0.0;
        quint64 contentKey = 0;
    };
    RegionCache m_regionCache;
};

#endif // ZOOMWINDOWPANEL_H
