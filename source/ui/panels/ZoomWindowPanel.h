#ifndef ZOOMWINDOWPANEL_H
#define ZOOMWINDOWPANEL_H

#include <QPointer>
#include <QWidget>
#include "../../core/DocumentViewport.h"
#include "../../core/ZoomWindowLogic.h"

class QMouseEvent;
class QPaintEvent;
class QTabletEvent;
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

    QSize sizeHint() const override { return QSize(480, 180); }

    static qreal loadReturnHeight();
    static void saveReturnHeight(qreal height);
    static bool loadAutoAdvance();
    static void saveAutoAdvance(bool enabled);

signals:
    void stateChanged(const ZoomWindowLogic::State& state);
    void closed();
    void newLineRequested();
    void returnHeightChanged(qreal height);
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
    enum class Button { None, NewLine, Height, AutoAdvance, Close };
    QRectF buttonRect(Button button) const;
    Button buttonAt(const QPointF& pos) const;
    void handlePointer(PointerEvent::Type type, const QPointF& localPos,
                       qreal pressure, Qt::MouseButtons buttons,
                       PointerEvent::Source source, bool isEraser);
    void handleTouch(QTouchEvent* event);
    void drawControlButton(QPainter& painter, Button button,
                           const QString& label, bool active = false) const;

    QPointer<DocumentViewport> m_viewport;
    ZoomWindowLogic::State m_state;
    bool m_advanceHighlighted = false;
    bool m_pointerDown = false;
    Button m_pressedButton = Button::None;
};

#endif // ZOOMWINDOWPANEL_H
