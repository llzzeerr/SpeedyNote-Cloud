#ifndef ZOOMWINDOWPANEL_H
#define ZOOMWINDOWPANEL_H

#include <QImage>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QWidget>
#include "../../core/DocumentViewport.h"
#include "../../core/ZoomWindowLogic.h"

class QMouseEvent;
class QPaintEvent;
class QTabletEvent;
class QTimer;
class QTouchEvent;
class QPainter;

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
 * v53 (approved r2 prototype):
 *  - Drag the top grip strip to resize the panel height (30%-60% of the
 *    viewport, default 50%); persisted across sessions.
 *  - Header keeps only Auto, wrap icon, reset icon and close; Return Height
 *    text buttons are gone.
 *  - On iPadOS only the Apple Pencil writes here; a finger still operates the
 *    grip and header buttons.
 */
class ZoomWindowPanel : public QWidget
{
    Q_OBJECT

public:
    /// v54: Render the viewport canvas region `src` (viewport logical coords)
    /// into an opaque RGB image of device pixels at scale `dpr`. Child widgets
    /// are excluded so this panel (a child of the viewport) can never recurse
    /// back into its own paintEvent. The scale is applied explicitly, so the
    /// blit does not depend on Qt's implicit high-DPI pixmap source rects.
    static QImage renderViewportRegion(DocumentViewport* viewport,
                                       const QRect& src, qreal dpr);
    explicit ZoomWindowPanel(DocumentViewport* viewport, QWidget* parent = nullptr);

    void setState(const ZoomWindowLogic::State& state);
    ZoomWindowLogic::State state() const { return m_state; }

    void setAdvanceHighlighted(bool on);
    bool isAdvanceHighlighted() const { return m_advanceHighlighted; }

    void setPanelFraction(qreal fraction);
    qreal panelFraction() const { return m_panelFraction; }

    void showNotice(const QString& text);

    QSize sizeHint() const override { return QSize(480, 360); }

    static bool loadBoxFractions(QRectF* outFractions);
    static void saveBoxFractions(const QRectF& fractions);
    static bool loadAutoAdvance();
    static void saveAutoAdvance(bool enabled);
    static qreal loadPanelFraction();
    static void savePanelFraction(qreal fraction);

signals:
    void stateChanged(const ZoomWindowLogic::State& state);
    void closed();
    void newLineRequested();
    void resetRequested();
    void panelFractionChanged(qreal fraction);
    void autoAdvanceChanged(bool enabled);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void tabletEvent(QTabletEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    enum class Button { None, AutoAdvance, NewLine, Reset, Close };
    QRectF buttonRect(Button button) const;
    Button buttonAt(const QPointF& pos) const;
    void handlePointer(PointerEvent::Type type, const QPointF& localPos,
                       qreal pressure, Qt::MouseButtons buttons,
                       PointerEvent::Source source, bool isEraser);
    void handleTouch(QTouchEvent* event);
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
};

#endif // ZOOMWINDOWPANEL_H
