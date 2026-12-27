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
 * v55 rules:
 *  - The Zoom Box may sit flush against any page edge (no page margin).
 *  - Default box: 23% of page width x 12% of page height, centred
 *    horizontally near the upper third; independent of ruling / line spacing
 *    (user-configurable in the Control Panel). Minimum size while resizing is
 *    20% page width x 6% page height.
 *  - Resizing is free (no ruled-line snapping; templates vary and may have
 *    no lines at all).
 *  - Wrapping advances by the FULL box height, so the next window starts at
 *    the old box's bottom edge and never overlaps the previous screen.
 *  - Auto-advance: ink crossing 60% of the box width enters the blue zone;
 *    on pen-up the box shifts right (keeping the point at ~58% of the new
 *    box) or wraps to the next screen; at the page bottom it stays put.
 *
 * All coordinates here are page-local points (document units), except
 * `windowPos` / `windowSize` which are in Zoom Window widget pixels. Keeping
 * this header free of QWidget dependencies lets the offscreen Linux unit-test
 * suite exercise the mapping, blue advance zone, wrap and clamping rules.
 */
namespace ZoomWindowLogic {

// Handle bit flags for the eight resize handles living on the Zoom Box.
enum ResizeHandle {
    HandleNone = 0,
    HandleW = 1,
    HandleE = 2,
    HandleN = 4,
    HandleS = 8,
    HandleMove = 16
};

inline constexpr qreal kDefaultTriggerFraction = 0.60;
// v55: Default Zoom Box is a small fraction of the page (width 23%, height
// 12%), independent of ruling / line spacing. Pages differ (A4 / A5 / A6, or
// templates without lines), so the user can change these defaults in the
// Control Panel; the box is centred horizontally near the upper third.
inline constexpr qreal kDefaultWidthFraction  = 0.23;
inline constexpr qreal kDefaultHeightFraction = 0.12;
inline constexpr qreal kDefaultTopFraction    = 0.323;
// Resize floor relative to the page (free resize, no line snapping).
inline constexpr qreal kMinWidthFraction       = 0.20;
inline constexpr qreal kMinHeightFraction      = 0.06;
// Accepted range for the user-configurable defaults (Control Panel).
inline constexpr qreal kMinDefaultWidthFraction  = 0.10;
inline constexpr qreal kMaxDefaultWidthFraction  = 0.90;
inline constexpr qreal kMinDefaultHeightFraction = 0.04;
inline constexpr qreal kMaxDefaultHeightFraction = 0.60;

inline constexpr qreal kPanelMinFraction     = 0.30;
inline constexpr qreal kPanelMaxFraction     = 0.60;
inline constexpr qreal kPanelDefaultFraction = 0.50;

// v54: The Magnified canvas lives below the panel's top chrome. The 14px
// grip strip and the 30px header sit above it and never paint page content,
// so magnification, mapping and the snapshot all agree on this content rect.
inline constexpr qreal kWindowContentTop     = 44.0;

inline qreal clampDefaultWidthFraction(qreal f)
{
    return qBound(kMinDefaultWidthFraction, f, kMaxDefaultWidthFraction);
}

inline qreal clampDefaultHeightFraction(qreal f)
{
    return qBound(kMinDefaultHeightFraction, f, kMaxDefaultHeightFraction);
}

struct State {
    int pageIndex = -1;
    QRectF box;                  ///< Page-local region currently magnified
    qreal lineStep = 32.0;       ///< Page units per ruled line (vertical snap unit)
    bool autoAdvance = true;
    qreal triggerFraction = kDefaultTriggerFraction; ///< Blue zone begins here
    qreal pageWidth = 0.0;       ///< Page size in page-local units (0 = unbounded)
    qreal pageHeight = 0.0;
    // v55: User-configurable defaults (fractions of page width / height),
    // applied by resetBoxToDefault() and kept across page changes.
    qreal defaultWidthFraction = kDefaultWidthFraction;
    qreal defaultHeightFraction = kDefaultHeightFraction;
};

inline bool isValid(const State& s)
{
    return s.pageIndex >= 0 && s.box.width() > 1.0 && s.box.height() > 1.0;
}

inline qreal clamp(qreal v, qreal lo, qreal hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline qreal clampPanelFraction(qreal f)
{
    return clamp(f, kPanelMinFraction, kPanelMaxFraction);
}

inline qreal minBoxWidth(const State& s)
{
    if (s.pageWidth > 0.0)
        return qMin(s.pageWidth, s.pageWidth * kMinWidthFraction);
    return 60.0;
}

inline qreal minBoxHeight(const State& s)
{
    if (s.pageHeight > 0.0)
        return qMin(s.pageHeight, s.pageHeight * kMinHeightFraction);
    return 30.0;
}

/// Clamp user-editable parameters into safe ranges.
inline void normalize(State& s)
{
    s.lineStep = clamp(s.lineStep, 4.0, 400.0);
    s.triggerFraction = clamp(s.triggerFraction, 0.35, 0.85);
    s.defaultWidthFraction = clampDefaultWidthFraction(s.defaultWidthFraction);
    s.defaultHeightFraction = clampDefaultHeightFraction(s.defaultHeightFraction);
    if (s.box.width() < minBoxWidth(s)) s.box.setWidth(minBoxWidth(s));
    if (s.box.height() < minBoxHeight(s)) s.box.setHeight(minBoxHeight(s));
    if (s.box.width() < 2.0) s.box.setWidth(2.0);
    if (s.box.height() < 2.0) s.box.setHeight(2.0);
}

/// Keep the whole box inside the page (0 margin: flush edges are allowed).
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
 * @brief Default box for the page: width x defaultWidthFraction, height x
 * defaultHeightFraction (v55: 23% / 12%), centred horizontally near the
 * upper third. Independent of ruling / line spacing, because pages differ
 * in size and many templates have no lines at all.
 */
inline QRectF defaultBox(qreal pageWidth, qreal pageHeight,
                         qreal defaultWidthFraction = kDefaultWidthFraction,
                         qreal defaultHeightFraction = kDefaultHeightFraction)
{
    if (pageWidth <= 0.0 || pageHeight <= 0.0) {
        return QRectF(0.0, 0.0, 60.0, 30.0);
    }

    const qreal wf = clampDefaultWidthFraction(defaultWidthFraction);
    const qreal hf = clampDefaultHeightFraction(defaultHeightFraction);
    qreal w = pageWidth * wf;
    qreal h = pageHeight * hf;
    w = clamp(w, qMin(pageWidth, pageWidth * kMinWidthFraction), pageWidth);
    h = clamp(h, qMin(pageHeight, pageHeight * kMinHeightFraction), pageHeight);

    const qreal x = (pageWidth - w) * 0.5;
    qreal y = pageHeight * kDefaultTopFraction;
    y = clamp(y, 0.0, qMax(0.0, pageHeight - h));
    return QRectF(x, y, w, h);
}

/// Initial state for a page (default box, no saved geometry applied).
inline State initialState(int pageIndex, qreal pageWidth, qreal pageHeight,
                          qreal lineStep = 32.0,
                          qreal defaultWidthFraction = kDefaultWidthFraction,
                          qreal defaultHeightFraction = kDefaultHeightFraction)
{
    State s;
    s.pageIndex = pageIndex;
    s.pageWidth = pageWidth;
    s.pageHeight = pageHeight;
    s.lineStep = clamp(lineStep, 4.0, 400.0);
    s.defaultWidthFraction = clampDefaultWidthFraction(defaultWidthFraction);
    s.defaultHeightFraction = clampDefaultHeightFraction(defaultHeightFraction);
    s.box = defaultBox(pageWidth, pageHeight,
                       s.defaultWidthFraction, s.defaultHeightFraction);
    normalize(s);
    clampBoxToPage(s);
    return s;
}

/// Reset just the box to the state's saved default geometry for the page.
inline void resetBoxToDefault(State& s)
{
    s.box = defaultBox(s.pageWidth, s.pageHeight,
                       s.defaultWidthFraction, s.defaultHeightFraction);
    normalize(s);
    clampBoxToPage(s);
}

/// Normalized box fractions (0..1 of the page), empty when page size unknown.
inline QRectF boxFractions(const State& s)
{
    if (!isValid(s) || s.pageWidth <= 0.0 || s.pageHeight <= 0.0)
        return QRectF();
    return QRectF(s.box.left() / s.pageWidth,
                  s.box.top() / s.pageHeight,
                  s.box.width() / s.pageWidth,
                  s.box.height() / s.pageHeight);
}

/// Restore a box previously saved with boxFractions(). Ignores invalid input.
inline bool applyBoxFractions(State& s, const QRectF& frac)
{
    if (s.pageWidth <= 0.0 || s.pageHeight <= 0.0) return false;
    if (!(frac.width() > 0.01) || !(frac.height() > 0.01)) return false;
    if (frac.width() > 1.0 || frac.height() > 1.0) return false;
    if (frac.left() < -0.001 || frac.top() < -0.001) return false;
    // Allow the stored rectangle to overlap an edge slightly (flush boxes)
    // but reject boxes whose top-left is entirely off the page.
    if (frac.left() >= 1.0 || frac.top() >= 1.0) return false;

    s.box = QRectF(frac.left() * s.pageWidth,
                   frac.top() * s.pageHeight,
                   frac.width() * s.pageWidth,
                   frac.height() * s.pageHeight);
    normalize(s);
    clampBoxToPage(s);
    return true;
}

/**
 * @brief Magnified writing area inside the panel: everything below the top
 * chrome (grip + header).
 */
inline QRectF contentRect(const QSizeF& windowSize)
{
    if (windowSize.width() <= 0.0 || windowSize.height() <= kWindowContentTop)
        return QRectF();
    return QRectF(0.0, kWindowContentTop,
                  windowSize.width(), windowSize.height() - kWindowContentTop);
}

/// Effective magnification (window pixels per page point), capped by both
/// axes of the content area.
inline qreal magnification(const QSizeF& windowSize, const State& s)
{
    if (!isValid(s)) return 1.0;
    const QRectF content = contentRect(windowSize);
    if (content.width() <= 0.0 || content.height() <= 0.0)
        return 1.0;
    return qMin(content.width() / s.box.width(),
                content.height() / s.box.height());
}

/// Letterboxed rectangle of the magnified region inside the panel content
/// area (below the header).
inline QRectF renderedBox(const QSizeF& windowSize, const State& s)
{
    const QRectF content = contentRect(windowSize);
    if (content.isEmpty()) return QRectF();
    const qreal mag = magnification(windowSize, s);
    const qreal w = s.box.width() * mag;
    const qreal h = s.box.height() * mag;
    return QRectF(content.left() + (content.width() - w) * 0.5,
                  content.top() + (content.height() - h) * 0.5, w, h);
}

/// X position (in window pixels) where the blue advance zone begins.
inline qreal blueZoneStartX(const QSizeF& windowSize, const State& s)
{
    return renderedBox(windowSize, s).left()
           + renderedBox(windowSize, s).width() * s.triggerFraction;
}

/// True when an ink point lies inside the blue advance zone.
inline bool isInBlueZone(const QPointF& pagePos, const State& s)
{
    if (!isValid(s)) return false;
    return pagePos.x() > s.box.left() + s.box.width() * s.triggerFraction;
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

/**
 * @brief Wrap to the next screen.
 *
 * v53: advances by the FULL box height, so the next window starts exactly at
 * the previous box's bottom edge (zero overlap) and returns to x = 0.
 * Returns false when a complete next window would not fit above the page
 * bottom; the box is left untouched in that case (no overlap, no off-page).
 */
inline bool newLine(State& s)
{
    if (!isValid(s)) return false;
    const qreal nextY = s.box.top() + s.box.height();
    if (s.pageHeight > 0.0 && nextY + s.box.height() > s.pageHeight + 0.5)
        return false;
    s.box.moveLeft(0.0);
    s.box.moveTop(nextY);
    clampBoxToPage(s);
    return true;
}

/**
 * @brief Auto-advance after a stroke ends inside the blue zone.
 *
 * Call on pen-up with the final page-local ink point. If there is enough room
 * to the right, shift the box so the point lands at ~58% of its width; when
 * the box is within 12% of the right limit, wrap via newLine() by the full
 * box height. Returns true if the box moved. At the page bottom the box stays
 * where it is and false is returned.
 */
inline bool advanceForPagePoint(const QPointF& pagePos, State& s,
                                bool* outAtPageBottom = nullptr)
{
    if (outAtPageBottom) *outAtPageBottom = false;
    if (!s.autoAdvance || !isValid(s)) return false;
    if (!isInBlueZone(pagePos, s)) return false;

    const qreal pageRight = s.pageWidth > 0.0
                                ? s.pageWidth
                                : s.box.left() + s.box.width() * 4.0;
    const qreal maxX = qMax(0.0, pageRight - s.box.width());
    const qreal room = maxX - s.box.left();

    if (room > s.box.width() * 0.12) {
        const qreal desired = clamp(pagePos.x() - s.box.width() * 0.58,
                                    s.box.left(), maxX);
        if (desired > s.box.left() + 2.0) {
            s.box.moveLeft(desired);
            return true;
        }
        return false;
    }
    const bool moved = newLine(s);
    if (!moved && outAtPageBottom) *outAtPageBottom = true;
    return moved;
}

/**
 * @brief Resize the box from one of the eight handles.
 *
 * @param handle Bitmask of HandleW/E/N/S (HandleMove is not valid here).
 * @param startBox Box geometry at drag start.
 * @param dx,dy Pointer displacement in page-local units since drag start.
 *
 * Edges may reach the page border (0..page). Width never drops below 20% of
 * the page width; height never drops below 6% of the page height. v55: the
 * resize is completely free (no ruled-line snapping, since many templates
 * have no lines and page sizes vary). The result is always clamped inside
 * the page so a degenerate/off-page box cannot occur (source of v52 crashes).
 */
inline QRectF resizedBox(const State& s, int handle, const QRectF& startBox,
                         qreal dx, qreal dy, bool* outClamped = nullptr)
{
    qreal l = startBox.left();
    qreal t = startBox.top();
    qreal r = startBox.right();
    qreal b = startBox.bottom();

    const qreal pageW = s.pageWidth > 0.0 ? s.pageWidth : 100000.0;
    const qreal pageH = s.pageHeight > 0.0 ? s.pageHeight : 100000.0;
    const qreal minW = s.pageWidth > 0.0
                           ? qMin(pageW, s.pageWidth * kMinWidthFraction)
                           : 60.0;
    const qreal minH = s.pageHeight > 0.0
                           ? qMin(pageH, s.pageHeight * kMinHeightFraction)
                           : 30.0;

    if (handle & HandleW) l += dx;
    if (handle & HandleE) r += dx;
    if (handle & HandleN) t += dy;
    if (handle & HandleS) b += dy;

    const qreal rawL = l, rawT = t, rawR = r, rawB = b;

    if (handle & HandleW) l = clamp(l, 0.0, r - minW);
    if (handle & HandleE) r = clamp(r, l + minW, pageW);
    if (handle & HandleN) t = clamp(t, 0.0, b - minH);
    if (handle & HandleS) b = clamp(b, t + minH, pageH);

    const bool clamped = qAbs(l - rawL) > 0.5 || qAbs(r - rawR) > 0.5
                         || qAbs(t - rawT) > 0.5 || qAbs(b - rawB) > 0.5;
    if (outClamped) *outClamped = clamped;

    QRectF result(l, t, qMax(1.0, r - l), qMax(1.0, b - t));
    // Final safety net: never return a degenerate or off-page rectangle.
    if (result.width() < minW) result.setWidth(minW);
    if (result.height() < minH) result.setHeight(minH);
    if (result.width() > pageW) result.setWidth(pageW);
    if (result.height() > pageH) result.setHeight(pageH);
    result.moveLeft(clamp(result.left(), 0.0, qMax(0.0, pageW - result.width())));
    result.moveTop(clamp(result.top(), 0.0, qMax(0.0, pageH - result.height())));
    return result;
}

/// Move the box by a page-local delta, keeping it fully inside the page.
inline bool movedBox(const State& s, const QRectF& startBox,
                     qreal dx, qreal dy, QRectF* outBox)
{
    QRectF nb = startBox.translated(dx, dy);
    const qreal pageW = s.pageWidth > 0.0 ? s.pageWidth : nb.right();
    const qreal pageH = s.pageHeight > 0.0 ? s.pageHeight : nb.bottom();
    const qreal maxX = qMax(0.0, pageW - nb.width());
    const qreal maxY = qMax(0.0, pageH - nb.height());
    nb.moveLeft(clamp(nb.left(), 0.0, maxX));
    nb.moveTop(clamp(nb.top(), 0.0, maxY));
    if (outBox) *outBox = nb;
    return qAbs(nb.left() - startBox.translated(dx, dy).left()) > 0.5
           || qAbs(nb.top() - startBox.translated(dx, dy).top()) > 0.5;
}

/**
 * v57: Place a box of `size` (page units) centred on `centerPage`, keeping it
 * at or above the minimum box fractions and fully inside the page (near a
 * page edge the centre is shifted so the size is preserved and the box just
 * stops at the border). Used when an Apple Pencil taps an unmapped spot on
 * the page: the mapping jumps there with the tap as its centre.
 */
inline QRectF centeredBoxWithSize(const State& s, const QSizeF& size,
                                  const QPointF& centerPage)
{
    if (!isValid(s)) return s.box;
    State tmp = s;
    tmp.box = QRectF(centerPage.x() - size.width() * 0.5,
                     centerPage.y() - size.height() * 0.5,
                     size.width(), size.height());
    normalize(tmp);
    clampBoxToPage(tmp);
    return tmp.box;
}

/// v57: Centre the current Zoom Box (same size) on a page-local point.
inline QRectF centeredBoxAt(const State& s, const QPointF& centerPage)
{
    return centeredBoxWithSize(s, s.box.size(), centerPage);
}

/**
 * v56: Scale the Zoom Box uniformly for the pinch-to-zoom gesture inside the
 * bottom Zoom Window. `zoomScale > 1` magnifies more (the box shrinks); the
 * box is anchored so that `anchorPage` (captured at pinch start) is displayed
 * at `targetWindowPos` (the current pinch centroid) in a panel of windowSize.
 * The result is clamped to the minimum box fractions and the page bounds.
 */
inline void scaledBoxAround(const State& s, const QSizeF& windowSize,
                            qreal zoomScale, const QPointF& anchorPage,
                            const QPointF& targetWindowPos, QRectF* outBox)
{
    if (!outBox) return;
    if (!isValid(s)) { *outBox = s.box; return; }
    const qreal scale = zoomScale > 0.01 ? zoomScale : 1.0;
    const qreal pageW = s.pageWidth > 0.0 ? s.pageWidth : s.box.width();
    const qreal pageH = s.pageHeight > 0.0 ? s.pageHeight : s.box.height();
    const qreal minW = s.pageWidth > 0.0
                           ? qMin(pageW, s.pageWidth * kMinWidthFraction)
                           : 60.0;
    const qreal minH = s.pageHeight > 0.0
                           ? qMin(pageH, s.pageHeight * kMinHeightFraction)
                           : 30.0;
    State tmp = s;
    const qreal nw = clamp(s.box.width() / scale, minW, pageW);
    const qreal nh = clamp(s.box.height() / scale, minH, pageH);
    tmp.box = QRectF(0.0, 0.0, nw, nh);
    const qreal mag = magnification(windowSize, tmp);
    const QRectF r = renderedBox(windowSize, tmp);
    if (mag <= 0.0 || r.width() <= 0.0 || r.height() <= 0.0) {
        *outBox = s.box;
        return;
    }
    const QPointF tl(anchorPage.x() - (targetWindowPos.x() - r.left()) / mag,
                     anchorPage.y() - (targetWindowPos.y() - r.top()) / mag);
    tmp.box.moveTopLeft(tl);
    normalize(tmp);
    clampBoxToPage(tmp);
    *outBox = tmp.box;
}

} // namespace ZoomWindowLogic

#endif // ZOOMWINDOWLOGIC_H
