#ifndef ZOOMWINDOWLOGIC_H
#define ZOOMWINDOWLOGIC_H

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QtGlobal>

/**
 * @file ZoomWindowLogic.h
 * @brief Pure, widget-free geometry and auto-advance logic for the Zoom Window.
 *
 * A Zoom Window (GoodNotes "Zoom Window", Notability "Zoom View") shows a
 * magnified bottom panel for handwriting while a small Zoom Box on the page
 * marks the region being written into. Ink entered in the panel is mapped into
 * page-local coordinates and goes through the normal document stroke pipeline.
 *
 * All coordinates here are page-local points (document units), except
 * `windowPos` / `windowSize` which are in Zoom Window widget pixels. Keeping
 * this header free of QWidget dependencies lets the offscreen Linux unit-test
 * suite exercise the mapping, blue advance zone, wrap and clamping rules.
 */
namespace ZoomWindowLogic {

struct State {
    int pageIndex = -1;
    QRectF box;                  ///< Page-local region currently magnified
    qreal marginX = 36.0;        ///< Left margin to return to on a new line
    qreal marginY = 48.0;        ///< Initial Y of the first line
    qreal returnHeight = 22.0;   ///< Vertical step to the next line (pt)
    bool autoAdvance = true;
    qreal triggerFraction = 0.5; ///< Blue advance zone begins at this fraction of box width
    qreal pageWidth = 0.0;       ///< Page size in page-local units (0 = unbounded)
    qreal pageHeight = 0.0;
};

inline bool isValid(const State& s)
{
    return s.pageIndex >= 0 && s.box.width() > 1.0 && s.box.height() > 1.0;
}

inline qreal clamp(qreal v, qreal lo, qreal hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/// Clamp user-editable parameters into safe ranges.
inline void normalize(State& s)
{
    s.marginX = clamp(s.marginX, 0.0, 400.0);
    s.marginY = clamp(s.marginY, 0.0, 400.0);
    s.returnHeight = clamp(s.returnHeight, 4.0, 200.0);
    s.triggerFraction = clamp(s.triggerFraction, 0.2, 0.9);
    if (s.box.width() < 20.0) s.box.setWidth(20.0);
    if (s.box.height() < 8.0) s.box.setHeight(8.0);
}

/// Build a sensible default box: roughly a third of the page width, one line tall.
inline State initialState(int pageIndex, qreal pageWidth, qreal pageHeight,
                          qreal returnHeight = 22.0)
{
    State s;
    s.pageIndex = pageIndex;
    s.pageWidth = pageWidth;
    s.pageHeight = pageHeight;
    s.returnHeight = clamp(returnHeight, 4.0, 200.0);
    s.marginX = pageWidth > 0 ? qMin(36.0, pageWidth * 0.06) : 36.0;
    s.marginY = clamp(48.0, 0.0, qMax(0.0, pageHeight - s.returnHeight));
    const qreal w = pageWidth > 0 ? clamp(pageWidth / 3.0, 60.0, pageWidth - s.marginX)
                                  : 200.0;
    s.box = QRectF(s.marginX, s.marginY, w, s.returnHeight);
    normalize(s);
    return s;
}

/// Effective magnification (window pixels per page point), capped by both axes.
inline qreal magnification(const QSizeF& windowSize, const State& s)
{
    if (!isValid(s) || windowSize.width() <= 0 || windowSize.height() <= 0)
        return 1.0;
    return qMin(windowSize.width() / s.box.width(),
                windowSize.height() / s.box.height());
}

/// Letterboxed rectangle of the magnified region inside the window.
inline QRectF renderedBox(const QSizeF& windowSize, const State& s)
{
    const qreal mag = magnification(windowSize, s);
    const qreal w = s.box.width() * mag;
    const qreal h = s.box.height() * mag;
    return QRectF((windowSize.width() - w) * 0.5,
                  (windowSize.height() - h) * 0.5, w, h);
}

/// X position (in window pixels) where the blue advance zone begins.
inline qreal blueZoneStartX(const QSizeF& windowSize, const State& s)
{
    return renderedBox(windowSize, s).left()
           + renderedBox(windowSize, s).width() * s.triggerFraction;
}

/// Window pixel -> page-local point.
inline QPointF mapToPage(const QPointF& windowPos, const QSizeF& windowSize,
                         const State& s)
{
    if (!isValid(s)) return QPointF();
    const qreal mag = magnification(windowSize, s);
    if (mag <= 0.0) return s.box.topLeft();
    const QRectF r = renderedBox(windowSize, s);
    return QPointF(s.box.left() + (windowPos.x() - r.left()) / mag,
                   s.box.top() + (windowPos.y() - r.top()) / mag);
}

/// Page-local point -> window pixel.
inline QPointF mapToWindow(const QPointF& pagePos, const QSizeF& windowSize,
                           const State& s)
{
    if (!isValid(s)) return QPointF();
    const qreal mag = magnification(windowSize, s);
    const QRectF r = renderedBox(windowSize, s);
    return QPointF(r.left() + (pagePos.x() - s.box.left()) * mag,
                   r.top() + (pagePos.y() - s.box.top()) * mag);
}

/// Move the box down one return height and back to the left margin.
inline bool newLine(State& s)
{
    if (!isValid(s)) return false;
    const qreal nextY = s.box.top() + s.returnHeight;
    if (s.pageHeight > 0 && nextY + s.box.height() > s.pageHeight + 0.5)
        return false;
    s.box.moveLeft(s.marginX);
    s.box.moveTop(nextY);
    return true;
}

/// Keep the whole box inside the page when page bounds are known.
inline void clampBoxToPage(State& s)
{
    if (!isValid(s) || s.pageWidth <= 0 || s.pageHeight <= 0) return;
    if (s.box.width() > s.pageWidth) s.box.setWidth(s.pageWidth);
    if (s.box.height() > s.pageHeight) s.box.setHeight(s.pageHeight);
    const qreal maxX = qMax(0.0, s.pageWidth - s.box.width());
    const qreal maxY = qMax(0.0, s.pageHeight - s.box.height());
    s.box.moveLeft(clamp(s.box.left(), 0.0, maxX));
    s.box.moveTop(clamp(s.box.top(), 0.0, maxY));
}

/**
 * @brief Auto-advance the box when a stroke reaches the blue zone.
 *
 * Crossing the trigger line advances the box by (1 - triggerFraction) of its
 * width so the current point falls back into the left half of the window.
 * When another advance would leave the page, wrap to a new line at marginX.
 * Returns true if the box moved.
 */
inline bool advanceForPagePoint(const QPointF& pagePos, State& s)
{
    if (!s.autoAdvance || !isValid(s)) return false;
    const qreal triggerX = s.box.left() + s.box.width() * s.triggerFraction;
    if (pagePos.x() < triggerX) return false;

    const qreal step = s.box.width() * (1.0 - s.triggerFraction);
    const qreal pageRight = s.pageWidth > 0 ? s.pageWidth
                                            : (s.box.right() + step * 3.0);

    if (s.box.left() + step + s.box.width() > pageRight + 0.5) {
        return newLine(s);
    }

    qreal nextX = s.box.left() + step;
    const qreal nextY = s.box.top();
    if (s.pageHeight > 0 && nextY + s.box.height() > s.pageHeight + 0.5)
        return false;
    s.box.moveLeft(nextX);
    // Never leave the incoming point behind the box after an advance.
    if (pagePos.x() > s.box.right())
        s.box.moveLeft(pagePos.x() - s.box.width() * s.triggerFraction);
    return true;
}

/// Resize the box by a handle drag while keeping its top-left anchored.
inline void resizeBox(State& s, qreal width, qreal height)
{
    s.box.setWidth(clamp(width, 20.0, s.pageWidth > 0 ? s.pageWidth : 2000.0));
    s.box.setHeight(clamp(height, 8.0, s.pageHeight > 0 ? s.pageHeight : 2000.0));
    clampBoxToPage(s);
}

} // namespace ZoomWindowLogic

#endif // ZOOMWINDOWLOGIC_H
