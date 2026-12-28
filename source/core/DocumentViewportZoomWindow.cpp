// ============================================================================
// DocumentViewport - Zoom Window
// ============================================================================
// Magnified bottom handwriting panel: visibility/state, geometry persistence, panel touch routing, box resize handles and box painting.
// ============================================================================

// ============================================================================
// DocumentViewport - Implementation
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.1)
// ============================================================================

#include "DocumentViewport.h"
#include "ViewportObjectHelpers.h"
#include "../gpu/GpuTileGeometry.h"
#include "DarkModeUtils.h"
#include "ObjectConstraints.h"      // Page containment for inserted objects
#include "TouchGestureHandler.h"
// Note: ShortcutManager.h no longer needed here - all shortcuts handled by MainWindow
#include "MarkdownNote.h"           // Phase M.2: For markdown note creation
#include "../ui/MenuPopup.h"
#include "../layers/VectorLayer.h"
#include "../pdf/PdfProvider.h"     // Use abstract interface, not concrete impl
#include "../objects/ImageObject.h"
#include "../objects/LinkObject.h"
#include "../objects/OcrTextObject.h"  // Phase 1D: OCR text object deletion
#include "../objects/TextBoxObject.h"
#include "../ui/banners/MissingPdfBanner.h"  // Phase R.3: Missing PDF notification
#include "../ui/panels/InlineTextBoxEditor.h"
#include "../ui/panels/LinkObjectBar.h"
#include "../ui/panels/TextBoxFormatBar.h"
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#include "../ui/widgets/ActionBarButton.h"
#include "../gpu/GpuBackgroundScene.h"
#include "../gpu/GpuRenderingStatus.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "../gpu/GpuBackgroundItem.h"
#include "../gpu/GpuOverlayWidget.h"
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#endif
#ifdef Q_OS_IOS
#include "../ios/IOSTouchTracker.h"
#endif

#include "../../markdown/qmarkdowntextedit.h"

#include <QPainter>
#include <QPaintEvent>
#include <QRegion>
#include <QResizeEvent>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QTabletEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QTouchEvent>
#include <QNativeGestureEvent>  // macOS trackpad pinch-to-zoom
#include "../compat/qt_compat.h"  // Qt5/Qt6 input device shims
#include <QtMath>     // For qPow
#include <QtConcurrent>   // For async PDF rendering
#include <QThreadStorage> // For thread-local PDF provider caching
#include <cmath>      // For std::floor, std::ceil
#include <algorithm>  // For std::remove_if
#include <limits>
#include <climits>    // For INT_MIN (Phase O3.5.5: affinity filtering)
#include <set>        // For touched-container tracking (Phase M.9)
#include <QDateTime>  // For timestamp
#include <QUuid>      // For stroke IDs
#include <QAtomicInt>
#include <QSet>       // For efficient ID lookup in eraseAt
#include <QCursor>    // Eraser ring cursor pixmap
#include <QThread>    // GUI-thread check when caching GPU scene revisions
#include <cstdlib>    // For std::malloc / std::free in the GPU raster pool
#include <cstring>    // For std::memcpy in makeGpuTileWritable
#include <mutex>
#include <QClipboard>     // For clipboard access (O2.4)
#include <QGuiApplication> // For clipboard access (O2.4)
#include <QScreen>         // For refresh rate in the perf HUD context
#include <QApplication>    // For focusWidget() - text input focus check
#include <QLineEdit>       // For text input focus check
#include <QTextEdit>       // For text input focus check
#include <QPlainTextEdit>  // For text input focus check
#include <QSignalBlocker>
#include <QFontMetrics>   // Pasted text auto-width measurement
#include <QElapsedTimer>  // For double/triple click detection (Phase A)
#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMimeData>      // For clipboard content type check (O2.4)
#include <QSettings>      // Lasso mode persistence
#include <QCryptographicHash>  // Universal paste clipboard fingerprint
#include <QDragEnterEvent> // Plan D2: cross-document page-transfer drops
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include "PageTransferMime.h"

#include <QFileDialog>    // For insertImageFromDialog (Phase C.0.5)
#include <QDesktopServices>  // For opening URLs (Phase C.4.3)
#include <QUrl>              // For URL handling (Phase C.4.3)
#include <QTextDocument>
#include <QTextCursor>
#include <QAbstractTextDocumentLayout>
#include <QRegularExpression>
#include <QMenu>             // For addLinkToSlot menu (Phase C.5.3 - temporary)
#include "../ui/ThemeColors.h"
#include <QInputDialog>      // For URL input dialog (Phase C.5.3 - temporary)


// ============================================================================
// v52: Zoom Window (magnified bottom handwriting panel)
// ============================================================================

void DocumentViewport::setZoomWindowVisible(bool visible)
{
    const QRect oldBoxDirty = zoomBoxDirtyRect();
    const QRect oldPanelRect = (m_zoomWindowPanel && m_zoomWindowPanel->isVisible())
        ? m_zoomWindowPanel->geometry() : QRect();
    if (visible) {
        if (!m_zoomWindowPanel) {
            m_zoomWindowPanel = new ZoomWindowPanel(this, this);
            connect(m_zoomWindowPanel, &ZoomWindowPanel::closed,
                    this, [this]() { setZoomWindowVisible(false); });
            connect(m_zoomWindowPanel, &ZoomWindowPanel::newLineRequested,
                    this, &DocumentViewport::zoomWindowNewLine);
            connect(m_zoomWindowPanel, &ZoomWindowPanel::resetRequested,
                    this, &DocumentViewport::zoomWindowResetBox);
            connect(m_zoomWindowPanel, &ZoomWindowPanel::locateRequested,
                    this, &DocumentViewport::zoomWindowLocate);
            connect(m_zoomWindowPanel, &ZoomWindowPanel::panelFractionChanged,
                    this, &DocumentViewport::setZoomWindowPanelFraction);
            connect(m_zoomWindowPanel, &ZoomWindowPanel::autoAdvanceChanged,
                    this, &DocumentViewport::setZoomWindowAutoAdvance);
        }
        if (!ZoomWindowLogic::isValid(m_zoomWindowState)
            || m_zoomWindowState.pageIndex != m_currentPageIndex) {
            qreal pageW = 0.0, pageH = 0.0, lineStep = 32.0;
            Page* page = m_document ? m_document->page(m_currentPageIndex) : nullptr;
            if (page) {
                lineStep = qBound(8.0, qreal(page->lineSpacing), 256.0);
                if (!m_document->isEdgeless()) {
                    pageW = page->size.width();
                    pageH = page->size.height();
                }
            }
            m_zoomWindowState = ZoomWindowLogic::initialState(
                m_currentPageIndex, pageW, pageH, lineStep,
                ZoomWindowPanel::loadDefaultWidthFraction(),
                ZoomWindowPanel::loadDefaultHeightFraction());
            // Restore the last user-adjusted box (normalized page fractions).
            QRectF frac;
            if (ZoomWindowPanel::loadBoxFractions(&frac))
                ZoomWindowLogic::applyBoxFractions(m_zoomWindowState, frac);
        }
        m_zoomWindowState.autoAdvance = ZoomWindowPanel::loadAutoAdvance();
        m_zoomWindowPanelFraction = ZoomWindowPanel::loadPanelFraction();
        m_zoomWindowPanel->setPanelFraction(m_zoomWindowPanelFraction);
        ZoomWindowLogic::normalize(m_zoomWindowState);
        ZoomWindowLogic::clampBoxToPage(m_zoomWindowState);
        cancelZoomWindowTouchGesture();
        m_zoomBoxHandleDragging = false;
        m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
        m_zoomStylusPanActive = false;
        m_zoomStylusPanDragging = false;
        m_zoomPencilTapPending = false;
        m_panelTouchZone.clear();
        syncZoomWindowState();
        m_zoomWindowPanel->show();
        m_zoomWindowPanel->raise();
        layoutZoomWindowPanel();
        emit zoomWindowVisibilityChanged(true);
        // v60: only the Zoom Box area needs a viewport repaint; the opaque
        // panel paints itself (no full-page re-render on show).
        const QRect boxDirty = zoomBoxDirtyRect();
        if (boxDirty.isEmpty() && oldBoxDirty.isEmpty()) update();
        else update(QRegion(oldBoxDirty) + QRegion(boxDirty));
    } else if (m_zoomWindowPanel) {
        cancelZoomWindowTouchGesture();
        m_panelTouchZone.clear();
        if (m_zoomStylusPanActive) {
            m_zoomStylusPanActive = false;
            if (m_zoomStylusPanDragging) {
                m_zoomStylusPanDragging = false;
                endPanGesture();
            }
            m_pointerActive = false;
            m_activeSource = PointerEvent::Unknown;
        }
        // v60: geometry is already persisted whenever the box/panel actually
        // changes (drag end, reset, new line, pinch, panel fraction). Hiding is
        // not a data change, so no synchronous QSettings write on hide.
        m_zoomWindowPanel->hide();
        m_zoomWindowPanel->setAdvanceHighlighted(false);
        m_zoomBoxHandleDragging = false;
        m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
        m_zoomPencilTapPending = false;
        m_stylusContactActive = false;
        m_zoomBoxSyncedRect = QRect();
        emit zoomWindowVisibilityChanged(false);
        // v60: repaint only the exposed panel area + the vanished Zoom Box,
        // instead of re-rendering the whole page on hide.
        const QRect boxDirty = zoomBoxDirtyRect();
        QRegion dirty(oldPanelRect);
        dirty += QRegion(oldBoxDirty);
        dirty += QRegion(boxDirty);
        dirty &= QRegion(rect());
        if (dirty.isEmpty()) update();
        else update(dirty);
    }
}

bool DocumentViewport::isZoomWindowVisible() const
{
    return m_zoomWindowPanel && m_zoomWindowPanel->isVisible();
}

void DocumentViewport::toggleZoomWindow()
{
    setZoomWindowVisible(!isZoomWindowVisible());
}

void DocumentViewport::setZoomWindowState(const ZoomWindowLogic::State& state)
{
    m_zoomWindowState = state;
    ZoomWindowLogic::normalize(m_zoomWindowState);
    ZoomWindowLogic::clampBoxToPage(m_zoomWindowState);
    syncZoomWindowState();
}

void DocumentViewport::syncZoomWindowState()
{
    // v60: repaint only the old and new Zoom Box rects (drag/resize/pan used
    // to trigger a whole-viewport re-render per pointer move). Callers usually
    // mutated m_zoomWindowState before calling, so the old rect comes from the
    // last painted/synced box rect rather than from the current state.
    const QRect before = m_zoomBoxSyncedRect;
    if (m_zoomWindowPanel) {
        m_zoomWindowPanel->setState(m_zoomWindowState);
    }
    emit zoomWindowStateChanged(m_zoomWindowState);
    const QRect after = zoomBoxDirtyRect();
    m_zoomBoxSyncedRect = after;
    if (before.isEmpty() && after.isEmpty()) return;
    update(QRegion(before) + QRegion(after));
}

void DocumentViewport::commitZoomWindowGeometry()
{
    saveZoomWindowGeometry();
}

// v57: the bottom panel's "定位 Pn" button scrolls the page so the mapped
// Zoom Box sits in the middle of the part of the viewport that the panel does
// NOT cover. The box itself (page, position, size, Auto) is left untouched.
void DocumentViewport::zoomWindowLocate()
{
    if (!m_document || m_document->isEdgeless()) return;
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    const int pageIdx = m_zoomWindowState.pageIndex;
    if (pageIdx < 0 || pageIdx >= m_document->pageCount()) return;

    stopZoomTouchInertia();
    cancelZoomWindowTouchGesture();
    if (m_gesture.isActive()) {
        if (m_gesture.activeType == ViewportGestureState::Zoom)
            endZoomGesture();
        else
            endPanGesture();
    }
    if (m_zoomStylusPanActive) {
        m_zoomStylusPanActive = false;
        if (m_zoomStylusPanDragging) {
            m_zoomStylusPanDragging = false;
            if (m_gesture.isActive()
                && m_gesture.activeType == ViewportGestureState::Pan)
                endPanGesture();
        }
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
    }
    m_zoomPencilTapPending = false;

    const qreal zoom = qMax(0.01, m_zoomLevel);
    const QRectF boxDoc(pagePosition(pageIdx) + m_zoomWindowState.box.topLeft(),
                        m_zoomWindowState.box.size());
    qreal visibleH = height();
    if (m_zoomWindowPanel && m_zoomWindowPanel->isVisible())
        visibleH = m_zoomWindowPanel->geometry().top();
    visibleH = qBound(qMin(80.0, qreal(height())), visibleH, qreal(height()));

    const QPointF target(boxDoc.center().x() - (width() * 0.5) / zoom,
                         boxDoc.center().y() - (visibleH * 0.5) / zoom);
    m_panOffset = target;
    clampPanOffset();

    // Pin the current page to the mapped page instead of letting the
    // viewport-centre heuristic re-target the Zoom Window to a neighbour.
    if (m_currentPageIndex != pageIdx) {
        m_currentPageIndex = pageIdx;
        emit currentPageChanged(m_currentPageIndex);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        if (m_currentTool == ToolType::Highlighter)
            updateHighlighterCursor();
    }
    update();
    emit panChanged(m_panOffset);
    emitScrollFractions();
    onScrollActivity(true);
    syncZoomWindowState();
}

// v57: Palm rejection flag with self-healing on iOS. The viewport only sees
// Pencil events routed through its own pipeline; if a Release lands on another
// widget or is dropped, UIKit's native stylus count still tells us the Pencil
// is off the glass, so fingers can never stay blocked until an app restart.
bool DocumentViewport::isStylusContactActive()
{
    if (!m_stylusContactActive) return false;
#ifdef Q_OS_IOS
    if (IOSTouchTracker::isInstalled()
        && IOSTouchTracker::getNativeStylusCount() == 0) {
        notifyStylusContactEnded();
        return false;
    }
#endif
    return true;
}

void DocumentViewport::notifyStylusContactEnded()
{
    m_stylusContactActive = false;
    m_zoomPencilTapPending = false;
    if (m_zoomStylusPanActive) {
        m_zoomStylusPanActive = false;
        if (m_zoomStylusPanDragging) {
            m_zoomStylusPanDragging = false;
            if (m_gesture.isActive()
                && m_gesture.activeType == ViewportGestureState::Pan)
                endPanGesture();
        }
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
    }
    if (m_zoomBoxHandleDragging) {
        m_zoomBoxHandleDragging = false;
        m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
        saveZoomWindowGeometry();
    }
}

// v57: centre the Zoom Box on the page point where the Apple Pencil tapped.
// A tap on another visible page moves the mapping to that page, keeping the
// box's page fractions so different page sizes scale alike.
void DocumentViewport::placeZoomBoxAtTap(const PageHit& hit)
{
    if (!m_document || m_document->isEdgeless()) return;
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    if (!hit.valid()) return;
    const int pageIdx = hit.pageIndex;
    if (pageIdx < 0 || pageIdx >= m_document->pageCount()) return;
    const QPointF point = hit.pagePoint;

    if (pageIdx == m_zoomWindowState.pageIndex) {
        m_zoomWindowState.box = ZoomWindowLogic::centeredBoxAt(m_zoomWindowState, point);
        ZoomWindowLogic::normalize(m_zoomWindowState);
        ZoomWindowLogic::clampBoxToPage(m_zoomWindowState);
        if (m_zoomWindowPanel)
            m_zoomWindowPanel->setAdvanceHighlighted(false);
        syncZoomWindowState();
        saveZoomWindowGeometry();
        return;
    }

    Page* page = m_document->page(pageIdx);
    if (!page) return;
    const qreal pageW = page->size.width();
    const qreal pageH = page->size.height();
    if (pageW <= 0.0 || pageH <= 0.0) return;

    const QRectF frac = ZoomWindowLogic::boxFractions(m_zoomWindowState);
    const bool autoAdvance = m_zoomWindowState.autoAdvance;
    const qreal defW = m_zoomWindowState.defaultWidthFraction;
    const qreal defH = m_zoomWindowState.defaultHeightFraction;
    const qreal lineStep = qBound(8.0, qreal(page->lineSpacing), 256.0);

    ZoomWindowLogic::State ns = ZoomWindowLogic::initialState(
        pageIdx, pageW, pageH, lineStep, defW, defH);
    ns.autoAdvance = autoAdvance;
    QSizeF boxSize = ns.box.size();
    if (frac.isValid())
        boxSize = QSizeF(frac.width() * pageW, frac.height() * pageH);
    ns.box = ZoomWindowLogic::centeredBoxWithSize(ns, boxSize, point);
    ZoomWindowLogic::normalize(ns);
    ZoomWindowLogic::clampBoxToPage(ns);
    m_zoomWindowState = ns;

    // A drag in flight on the old page belongs to the old mapping.
    m_zoomBoxHandleDragging = false;
    m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
    m_zoomPencilTapPending = false;
    if (m_zoomWindowPanel)
        m_zoomWindowPanel->setAdvanceHighlighted(false);
    syncZoomWindowState();
    saveZoomWindowGeometry();
}

void DocumentViewport::layoutZoomWindowPanel()
{
    if (!m_zoomWindowPanel) return;
    const qreal frac = ZoomWindowLogic::clampPanelFraction(m_zoomWindowPanelFraction);
    int h = qRound(height() * frac);
    h = qBound(qMin(120, height()), h, height());
    m_zoomWindowPanel->setGeometry(0, height() - h, width(), h);
    m_zoomWindowPanel->setPanelFraction(frac);
}

qreal DocumentViewport::zoomWindowPanelFraction() const
{
    return m_zoomWindowPanelFraction;
}

void DocumentViewport::setZoomWindowPanelFraction(qreal fraction)
{
    const qreal frac = ZoomWindowLogic::clampPanelFraction(fraction);
    if (qAbs(frac - m_zoomWindowPanelFraction) < 0.0005) return;
    m_zoomWindowPanelFraction = frac;
    if (m_zoomWindowPanel) m_zoomWindowPanel->setPanelFraction(frac);
    layoutZoomWindowPanel();
    if (isZoomWindowVisible())
        ZoomWindowPanel::savePanelFraction(frac);
}

void DocumentViewport::saveZoomWindowGeometry()
{
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    const QRectF frac = ZoomWindowLogic::boxFractions(m_zoomWindowState);
    if (frac.isValid())
        ZoomWindowPanel::saveBoxFractions(frac);
    ZoomWindowPanel::savePanelFraction(m_zoomWindowPanelFraction);
}

void DocumentViewport::zoomWindowNewLine()
{
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    if (ZoomWindowLogic::newLine(m_zoomWindowState)) {
        if (m_zoomWindowPanel)
            m_zoomWindowPanel->setAdvanceHighlighted(false);
        syncZoomWindowState();
        saveZoomWindowGeometry();
    } else if (m_zoomWindowPanel) {
        m_zoomWindowPanel->showNotice(
            tr("Page bottom: no room for another full window"));
    }
}

void DocumentViewport::zoomWindowResetBox()
{
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    // v55: pick up the latest user defaults from the Control Panel.
    m_zoomWindowState.defaultWidthFraction =
        ZoomWindowPanel::loadDefaultWidthFraction();
    m_zoomWindowState.defaultHeightFraction =
        ZoomWindowPanel::loadDefaultHeightFraction();
    ZoomWindowLogic::resetBoxToDefault(m_zoomWindowState);
    if (m_zoomWindowPanel)
        m_zoomWindowPanel->setAdvanceHighlighted(false);
    syncZoomWindowState();
    saveZoomWindowGeometry();
    if (m_zoomWindowPanel)
        m_zoomWindowPanel->showNotice(tr("Default Zoom Box restored"));
}

void DocumentViewport::setZoomWindowAutoAdvance(bool enabled)
{
    m_zoomWindowState.autoAdvance = enabled;
    ZoomWindowPanel::saveAutoAdvance(enabled);
    if (m_zoomWindowPanel) m_zoomWindowPanel->setAdvanceHighlighted(false);
    syncZoomWindowState();
}

// v54: When finger scrolling turns to another page while the Zoom Window is
// open, move the Zoom Box to the same normalized position on the new page
// (and re-derive its line height from that page's size / ruling) instead of
// leaving the window bound to the page that scrolled away.
void DocumentViewport::retargetZoomWindowToCurrentPage()
{
    if (!m_document || m_document->isEdgeless()) return;
    if (!isZoomWindowVisible()) return;
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    if (m_zoomWindowState.pageIndex == m_currentPageIndex) return;

    Page* page = m_document->page(m_currentPageIndex);
    if (!page) return;
    const qreal pageW = page->size.width();
    const qreal pageH = page->size.height();
    if (pageW <= 0.0 || pageH <= 0.0) return;

    const QRectF frac = ZoomWindowLogic::boxFractions(m_zoomWindowState);
    const bool autoAdvance = m_zoomWindowState.autoAdvance;
    const qreal defW = m_zoomWindowState.defaultWidthFraction;
    const qreal defH = m_zoomWindowState.defaultHeightFraction;
    const qreal lineStep = qBound(8.0, qreal(page->lineSpacing), 256.0);

    m_zoomWindowState = ZoomWindowLogic::initialState(
        m_currentPageIndex, pageW, pageH, lineStep, defW, defH);
    m_zoomWindowState.autoAdvance = autoAdvance;
    if (frac.isValid())
        ZoomWindowLogic::applyBoxFractions(m_zoomWindowState, frac);
    ZoomWindowLogic::normalize(m_zoomWindowState);
    ZoomWindowLogic::clampBoxToPage(m_zoomWindowState);

    // A drag that was in flight belongs to the old page.
    m_zoomBoxHandleDragging = false;
    m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
    m_zoomPencilTapPending = false;
    if (m_zoomWindowPanel) m_zoomWindowPanel->setAdvanceHighlighted(false);
    syncZoomWindowState();
    update();
}

void DocumentViewport::forwardZoomWindowPointerEvent(const PointerEvent& pe)
{
    if (!m_zoomWindowPanel || !m_zoomWindowPanel->isVisible()) return;
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)) return;
    if (pe.pageHit.pageIndex != m_zoomWindowState.pageIndex) return;

    if (pe.type == PointerEvent::Press)
        m_zoomWindowPanel->setAdvanceHighlighted(false);

    // Forwarded ink must bypass the page's Zoom Box handle hit-testing (the
    // mapped point always lies inside the box) and go straight to the normal
    // document stroke pipeline.
    m_forwardingZoomWindowEvent = true;
    handlePointerEvent(pe);
    m_forwardingZoomWindowEvent = false;
    // Repaint the magnified panel so newly inked strokes show up live in the
    // Zoom Window (its paintEvent grabs the mapped page region).
    m_zoomWindowPanel->update();

    if (pe.type == PointerEvent::Move && m_pointerActive
        && m_zoomWindowState.autoAdvance) {
        m_zoomWindowPanel->setAdvanceHighlighted(
            ZoomWindowLogic::isInBlueZone(pe.pageHit.pagePoint, m_zoomWindowState));
    } else if (pe.type == PointerEvent::Release) {
        bool atPageBottom = false;
        if (m_zoomWindowState.autoAdvance
            && ZoomWindowLogic::isInBlueZone(pe.pageHit.pagePoint, m_zoomWindowState)) {
            // v53: advance only on pen-up, by the amount needed to bring the
            // final ink point back to ~58% of the window (or wrap a full box).
            if (ZoomWindowLogic::advanceForPagePoint(
                    pe.pageHit.pagePoint, m_zoomWindowState, &atPageBottom)) {
                syncZoomWindowState();
                saveZoomWindowGeometry();
            }
        }
        m_zoomWindowPanel->setAdvanceHighlighted(false);
        if (atPageBottom)
            m_zoomWindowPanel->showNotice(
                tr("Page bottom: no room for another full window"));
    }
}


namespace {
// Points that are still down (Released points are excluded). Works for both
// Qt5 and Qt6 through the project's SN_* compatibility macros. `posOffset`
// translates the event's widget-local positions (when the event was
// re-dispatched from another widget) into viewport coordinates.
QVector<QPointF> zoomActiveTouchPositions(QTouchEvent* event,
                                          const QPointF& posOffset = QPointF())
{
    QVector<QPointF> out;
    const auto& pts = SN_TOUCH_POINTS(event);
    out.reserve(pts.size());
    for (const auto& pt : pts) {
        if (pt.state() != SN_TP_RELEASED)
            out.append(SN_TP_POS(pt) + posOffset);
    }
    return out;
}
} // namespace

QPointF DocumentViewport::zoomWindowPagePoint(const QPointF& viewportPos) const
{
    const int pageIdx = ZoomWindowLogic::isValid(m_zoomWindowState)
                            ? m_zoomWindowState.pageIndex
                            : m_currentPageIndex;
    return viewportToDocument(viewportPos) - pageToDocument(pageIdx, QPointF(0.0, 0.0));
}

void DocumentViewport::beginZoomTouchPan(const QPointF& viewportPos)
{
    stopZoomTouchInertia();
    if (m_gesture.isActive()) {
        if (m_gesture.activeType == ViewportGestureState::Zoom) endZoomGesture();
        else endPanGesture();
    }
    m_zoomTouchMode = ZoomTouchMode::PagePan;
    m_zoomTouchStartPos = viewportPos;
    m_zoomTouchLastPos = viewportPos;
    m_zoomTouchVelocitySamples.clear();
    m_zoomTouchPanClock.restart();
    beginPanGesture();
}

void DocumentViewport::updateZoomTouchPan(const QPointF& viewportPos)
{
    if (m_zoomTouchMode != ZoomTouchMode::PagePan) return;
    const QPointF delta = viewportPos - m_zoomTouchLastPos;
    if (delta.isNull()) return;
    m_zoomTouchLastPos = viewportPos;
    QPointF panDelta = -delta / qMax(0.01, m_zoomLevel);
    if (touchGestureMode() == TouchGestureMode::YAxisOnly)
        panDelta.setX(0.0);
    updatePanGesture(panDelta);
    const qint64 dt = qMax<qint64>(1, m_zoomTouchPanClock.restart());
    m_zoomTouchVelocitySamples.append(panDelta / static_cast<qreal>(dt));
    while (m_zoomTouchVelocitySamples.size() > 5)
        m_zoomTouchVelocitySamples.removeFirst();
}

void DocumentViewport::endZoomTouchPan(bool allowInertia)
{
    if (m_zoomTouchMode != ZoomTouchMode::PagePan) return;
    m_zoomTouchMode = ZoomTouchMode::None;
    if (allowInertia && !m_zoomTouchVelocitySamples.isEmpty()) {
        QPointF avg(0.0, 0.0);
        for (const QPointF& v : m_zoomTouchVelocitySamples) avg += v;
        avg /= static_cast<qreal>(m_zoomTouchVelocitySamples.size());
        const qreal speed = QLineF(QPointF(0.0, 0.0), avg).length();
        m_zoomTouchVelocitySamples.clear();
        if (speed > 0.05) {
            m_zoomTouchInertiaVelocity = avg;
            if (m_zoomTouchInertiaTimer) m_zoomTouchInertiaTimer->start();
            return;
        }
    }
    m_zoomTouchVelocitySamples.clear();
    endPanGesture();
}

void DocumentViewport::stepZoomTouchInertia()
{
    if (m_zoomTouchMode != ZoomTouchMode::None) {
        stopZoomTouchInertia();
        return;
    }
    m_zoomTouchInertiaVelocity *= 0.92;
    const qreal speed = QLineF(QPointF(0.0, 0.0), m_zoomTouchInertiaVelocity).length();
    updatePanGesture(m_zoomTouchInertiaVelocity * 16.0);
    if (speed <= 0.05) {
        stopZoomTouchInertia();
        endPanGesture();
    }
}

void DocumentViewport::stopZoomTouchInertia()
{
    if (m_zoomTouchInertiaTimer && m_zoomTouchInertiaTimer->isActive())
        m_zoomTouchInertiaTimer->stop();
    m_zoomTouchInertiaVelocity = QPointF(0.0, 0.0);
}

void DocumentViewport::beginZoomTouchPinch(const QPointF& p1, const QPointF& p2)
{
    stopZoomTouchInertia();
    if (m_gesture.isActive()) {
        if (m_gesture.activeType == ViewportGestureState::Pan) endPanGesture();
        else if (m_gesture.activeType == ViewportGestureState::Zoom) endZoomGesture();
    }
    const QPointF centroid = (p1 + p2) * 0.5;
    const qreal dist = qMax(1.0, QLineF(p1, p2).length());
    m_zoomTouchMode = ZoomTouchMode::Pinch;
    m_zoomTouchPinchInitDist = dist;
    m_zoomTouchPinchLastDist = dist;
    m_zoomTouchPinchSmoothed = 1.0;
    m_zoomTouchPinchActivated = false;
    m_zoomTouchVelocitySamples.clear();
    beginZoomGesture(centroid);
}

void DocumentViewport::updateZoomTouchPinch(const QPointF& p1, const QPointF& p2)
{
    if (m_zoomTouchMode != ZoomTouchMode::Pinch) return;
    const QPointF centroid = (p1 + p2) * 0.5;
    const qreal dist = qMax(1.0, QLineF(p1, p2).length());
    if (!m_zoomTouchPinchActivated && m_zoomTouchPinchInitDist > 0.01) {
        if (qAbs(dist - m_zoomTouchPinchInitDist) / m_zoomTouchPinchInitDist > 0.10)
            m_zoomTouchPinchActivated = true;
    }
    qreal target = 1.0;
    if (m_zoomTouchPinchActivated && m_zoomTouchPinchLastDist > 0.01) {
        const qreal raw = dist / m_zoomTouchPinchLastDist;
        if (qAbs(raw - 1.0) > 0.007) target = raw;
    }
    m_zoomTouchPinchSmoothed = m_zoomTouchPinchSmoothed * 0.6 + target * 0.4;
    m_zoomTouchPinchLastDist = dist;
    updateZoomGesture(m_zoomTouchPinchSmoothed, centroid);
}

void DocumentViewport::endZoomTouchPinch()
{
    if (m_zoomTouchMode != ZoomTouchMode::Pinch) return;
    m_zoomTouchMode = ZoomTouchMode::None;
    endZoomGesture();
}

void DocumentViewport::beginZoomBoxTouchDrag(const QPointF& viewportPos, int handle)
{
    if (handle == ZoomWindowLogic::HandleNone) return;
    stopZoomTouchInertia();
    if (m_gesture.isActive() && m_gesture.activeType == ViewportGestureState::Pan)
        endPanGesture();
    m_zoomTouchMode = (handle == ZoomWindowLogic::HandleMove)
                          ? ZoomTouchMode::BoxMove : ZoomTouchMode::BoxResize;
    m_zoomTouchBoxHandle = handle;
    m_zoomTouchBoxStartRect = m_zoomWindowState.box;
    m_zoomTouchBoxStartPage = zoomWindowPagePoint(viewportPos);
    m_zoomTouchStartPos = viewportPos;
    m_zoomTouchBoxCommitted = false;
}

void DocumentViewport::updateZoomBoxTouchDrag(const QPointF& viewportPos)
{
    if (m_zoomTouchMode != ZoomTouchMode::BoxMove
        && m_zoomTouchMode != ZoomTouchMode::BoxResize)
        return;
    if (!m_zoomTouchBoxCommitted) {
        if (QLineF(m_zoomTouchStartPos, viewportPos).length() < 5.0)
            return;
        m_zoomTouchBoxCommitted = true;
    }
    const QPointF diff = zoomWindowPagePoint(viewportPos) - m_zoomTouchBoxStartPage;
    QRectF nb;
    if (m_zoomTouchBoxHandle == ZoomWindowLogic::HandleMove) {
        ZoomWindowLogic::movedBox(m_zoomWindowState, m_zoomTouchBoxStartRect,
                                  diff.x(), diff.y(), &nb);
    } else {
        nb = ZoomWindowLogic::resizedBox(m_zoomWindowState,
                                         m_zoomTouchBoxHandle,
                                         m_zoomTouchBoxStartRect,
                                         diff.x(), diff.y());
    }
    m_zoomWindowState.box = nb;
    syncZoomWindowState();
}

void DocumentViewport::endZoomBoxTouchDrag(bool save)
{
    if (m_zoomTouchMode != ZoomTouchMode::BoxMove
        && m_zoomTouchMode != ZoomTouchMode::BoxResize)
        return;
    const bool wasCommitted = m_zoomTouchBoxCommitted;
    m_zoomTouchMode = ZoomTouchMode::None;
    m_zoomTouchBoxHandle = ZoomWindowLogic::HandleNone;
    m_zoomTouchBoxCommitted = false;
    if (save && wasCommitted) saveZoomWindowGeometry();
}

void DocumentViewport::cancelZoomWindowTouchGesture()
{
    const bool hadPan = (m_zoomTouchMode == ZoomTouchMode::PagePan)
        || (m_zoomTouchInertiaTimer && m_zoomTouchInertiaTimer->isActive());
    if (m_zoomTouchMode == ZoomTouchMode::BoxMove
        || m_zoomTouchMode == ZoomTouchMode::BoxResize) {
        endZoomBoxTouchDrag(true);
    } else if (m_zoomTouchMode == ZoomTouchMode::Pinch) {
        endZoomTouchPinch();
    }
    stopZoomTouchInertia();
    if (hadPan && m_gesture.isActive()
        && m_gesture.activeType == ViewportGestureState::Pan) {
        endPanGesture();
    }
    if (m_zoomTouchMode == ZoomTouchMode::PagePan)
        m_zoomTouchMode = ZoomTouchMode::None;
    m_zoomTouchMode = ZoomTouchMode::None;
    m_zoomTouchVelocitySamples.clear();
}

// v59: true when every active point in this event started inside the visible
// Zoom Window panel. Qt's device-wide activePoints map (which never forgets
// cancelled touches) can override the hit-test target with a stale point's
// widget, so panel-originated fingers sometimes arrive at the viewport.
bool DocumentViewport::shouldRouteZoomTouchToPanel(QTouchEvent* event)
{
    if (!event || !m_zoomWindowPanel || !m_zoomWindowPanel->isVisible())
        return false;
    const auto& rawPts = SN_TOUCH_POINTS(event);
    QVector<TouchZoneSample> samples;
    samples.reserve(rawPts.size());
    for (const auto& pt : rawPts) {
        samples.append(TouchZoneSample{pt.id(), SN_TP_POS(pt),
                                       pt.state() == SN_TP_RELEASED});
    }
    const QRectF panelRect(m_zoomWindowPanel->geometry());
    auto isPanelPoint = [&panelRect](const QPointF& viewportLocal) {
        return panelRect.contains(viewportLocal);
    };
    const bool isCancel = event->type() == QEvent::TouchCancel;
    const TouchZoneTracker::Decision d =
        m_panelTouchZone.update(samples, isCancel, false, isPanelPoint);
    if (isCancel)
        return d.anyTrackedProxied;
    return d.hasPoints && d.allProxied;
}

// v59: entry point for touch events ZoomWindowPanel re-dispatches because Qt
// routed them to the panel while they belong to the page. `posOffset` maps the
// event's panel-local coordinates into viewport coordinates.
void DocumentViewport::handleProxiedPanelTouch(QTouchEvent* event,
                                               const QPointF& posOffset)
{
    if (!event) return;

    // Same post-show/foreground cooldown as event(): accept and drop.
    if (m_touchCooldownActive) {
        if (m_touchCooldownTimer.elapsed() < TOUCH_COOLDOWN_MS) {
            event->accept();
            return;
        }
        m_touchCooldownActive = false;
    }

    if (isZoomWindowVisible()
        && touchGestureMode() != TouchGestureMode::Disabled) {
        handleZoomWindowTouch(event, posOffset);
        event->accept();
        return;
    }

#if !defined(Q_OS_IOS)
    // Mirror event()'s non-iOS finger-laser branch with mapped coordinates.
    if (m_currentTool == ToolType::Laser && event->device()
        && event->device()->type() != SN_TOUCHPAD_DEVICE_TYPE) {
        const int pointCount = SN_TOUCH_POINTS(event).size();
        if (pointCount <= 1) {
            ensureLaserOverlay();
            const QPointF pos = SN_TOUCH_POINTS(event).isEmpty()
                ? m_lastPointerPos
                : SN_TP_POS(SN_TOUCH_POINTS(event).first()) + posOffset;
            if (event->type() == QEvent::TouchBegin) {
                m_laserTouchActive = true;
                syncLaserOverlayConfig();
                m_laserOverlay->beginStroke(pos);
            } else if (event->type() == QEvent::TouchUpdate) {
                if (m_laserTouchActive) m_laserOverlay->moveStroke(pos);
            } else if (event->type() == QEvent::TouchEnd
                       || event->type() == QEvent::TouchCancel) {
                if (m_laserTouchActive) m_laserOverlay->endStroke();
                m_laserTouchActive = false;
            }
            event->accept();
            return;
        }
        if (m_laserTouchActive) {
            m_laserOverlay->endStroke();
            m_laserTouchActive = false;
        }
    }
#endif

    if (m_touchHandler)
        m_touchHandler->handleTouchEvent(event, posOffset);
    event->accept();
}

bool DocumentViewport::handleZoomWindowTouch(QTouchEvent* event,
                                             const QPointF& posOffset)
{
    const auto type = event->type();
    const QVector<QPointF> pts = zoomActiveTouchPositions(event, posOffset);
    int fingerCount = pts.size();
    // v59: count only this viewport's own event points. The iOS native count
    // includes fingers on the toolbar/panel/other widgets; letting it inflate
    // fingerCount falsely triggered pinch/three-finger cancel and kept a
    // Swallow state alive forever.

    auto singlePos = [&](const QVector<QPointF>& qt) -> QPointF {
        if (!qt.isEmpty()) return qt.first();
#ifdef Q_OS_IOS
        QPointF g;
        if (IOSTouchTracker::getNativeTouchPosition(0, g))
            return mapFromGlobal(g);
#endif
        return m_zoomTouchLastPos;
    };
    auto twoPos = [&](const QVector<QPointF>& qt, QPointF* a, QPointF* b) -> bool {
        // v59: prefer the event's own points (already offset-corrected); the
        // native fallback is only for the rare case Qt delivered fewer than
        // two points, and native ordering may include non-page fingers.
        if (qt.size() >= 2) {
            *a = qt.at(0);
            *b = qt.at(1);
            return true;
        }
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
        cancelZoomWindowTouchGesture();
        return true;
    }

    // Palm rejection: while the Apple Pencil is in contact the page ignores
    // fingers entirely. Keep swallowing until every finger of that sequence
    // has lifted so a palm cannot start panning the moment the Pencil lifts.
    // isStylusContactActive() self-heals a lost Pencil Release on iOS.
    if (isStylusContactActive()) {
        cancelZoomWindowTouchGesture();
        m_zoomTouchMode = (type == QEvent::TouchEnd && pts.isEmpty())
                              ? ZoomTouchMode::None : ZoomTouchMode::Swallow;
        return true;
    }

    if (type == QEvent::TouchBegin) {
        if (m_zoomTouchMode == ZoomTouchMode::Swallow) {
            // v57: recover from a swallowed sequence whose release was lost.
            // Only when this new finger is the sole contact on the glass do
            // we know the old palm/stylus sequence is gone; otherwise keep
            // swallowing (multi-finger palm still landing).
            // v59: judge by this viewport's own event points only; the global
            // native count includes fingers elsewhere on screen and blocked
            // recovery from Swallow.
            const bool onlyThisFinger = pts.size() <= 1;
            if (!onlyThisFinger)
                return true;
            m_zoomTouchMode = ZoomTouchMode::None;
        }
        if (fingerCount >= 3) {
            cancelZoomWindowTouchGesture();
            m_zoomTouchMode = ZoomTouchMode::Swallow;
            return true;
        }
        if (fingerCount >= 2) {
            if (m_zoomTouchMode == ZoomTouchMode::PagePan) {
                stopZoomTouchInertia();
                if (m_gesture.isActive()
                    && m_gesture.activeType == ViewportGestureState::Pan)
                    endPanGesture();
                m_zoomTouchMode = ZoomTouchMode::None;
            } else if (m_zoomTouchMode == ZoomTouchMode::BoxMove
                       || m_zoomTouchMode == ZoomTouchMode::BoxResize) {
                endZoomBoxTouchDrag(true);
            }
            QPointF a, b;
            if (m_zoomTouchMode == ZoomTouchMode::Pinch) {
                if (twoPos(pts, &a, &b)) updateZoomTouchPinch(a, b);
            } else if (twoPos(pts, &a, &b)) {
                beginZoomTouchPinch(a, b);
            }
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::None && fingerCount == 1) {
            const QPointF pos = singlePos(pts);
            int handle = ZoomWindowLogic::HandleNone;
            if (hitZoomWindowHandle(pos, handle)) {
                beginZoomBoxTouchDrag(pos, handle);
            } else {
                beginZoomTouchPan(pos);
            }
        }
        return true;
    }

    if (type == QEvent::TouchUpdate) {
        if (m_zoomTouchMode == ZoomTouchMode::Swallow) return true;
        if (fingerCount >= 3) {
            cancelZoomWindowTouchGesture();
            m_zoomTouchMode = ZoomTouchMode::Swallow;
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::Pinch) {
            if (fingerCount < 2) {
                endZoomTouchPinch();
                if (fingerCount == 1) beginZoomTouchPan(singlePos(pts));
            } else {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) updateZoomTouchPinch(a, b);
            }
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::PagePan) {
            if (fingerCount >= 2) {
                stopZoomTouchInertia();
                if (m_gesture.isActive()
                    && m_gesture.activeType == ViewportGestureState::Pan)
                    endPanGesture();
                m_zoomTouchMode = ZoomTouchMode::None;
                QPointF a, b;
                if (twoPos(pts, &a, &b)) beginZoomTouchPinch(a, b);
            } else {
                updateZoomTouchPan(singlePos(pts));
            }
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::BoxMove
            || m_zoomTouchMode == ZoomTouchMode::BoxResize) {
            if (fingerCount >= 2) {
                endZoomBoxTouchDrag(true);
                QPointF a, b;
                if (twoPos(pts, &a, &b)) beginZoomTouchPinch(a, b);
            } else {
                updateZoomBoxTouchDrag(singlePos(pts));
            }
            return true;
        }
        // A single-finger sequence whose TouchBegin was lost: adopt it.
        if (m_zoomTouchMode == ZoomTouchMode::None && fingerCount == 1) {
            const QPointF pos = singlePos(pts);
            int handle = ZoomWindowLogic::HandleNone;
            if (hitZoomWindowHandle(pos, handle)) {
                beginZoomBoxTouchDrag(pos, handle);
            } else {
                beginZoomTouchPan(pos);
            }
        }
        return true;
    }

    if (type == QEvent::TouchEnd) {
        if (m_zoomTouchMode == ZoomTouchMode::Swallow) {
            // Release is judged by this viewport's own touch points, not the
            // global native count (which includes fingers on the toolbar).
            if (pts.isEmpty()) m_zoomTouchMode = ZoomTouchMode::None;
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::Pinch) {
            // v57: decide by this viewport's own remaining touch points, not
            // the global native count (fingers on the panel/toolbar inflate
            // it), so a gesture always ends when the page fingers lift.
            if (pts.size() >= 2) {
                QPointF a, b;
                if (twoPos(pts, &a, &b)) updateZoomTouchPinch(a, b);
            } else {
                endZoomTouchPinch();
                if (!pts.isEmpty()) beginZoomTouchPan(singlePos(pts));
            }
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::PagePan) {
            if (!pts.isEmpty()) {
                updateZoomTouchPan(singlePos(pts));
            } else {
                endZoomTouchPan(true);
            }
            return true;
        }
        if (m_zoomTouchMode == ZoomTouchMode::BoxMove
            || m_zoomTouchMode == ZoomTouchMode::BoxResize) {
            if (!pts.isEmpty()) {
                updateZoomBoxTouchDrag(singlePos(pts));
            } else {
                endZoomBoxTouchDrag(true);
            }
            return true;
        }
        m_zoomTouchMode = ZoomTouchMode::None;
        return true;
    }
    return true;
}

QRectF DocumentViewport::zoomWindowBoxRectViewport() const
{
    if (!ZoomWindowLogic::isValid(m_zoomWindowState)
        || !m_document || m_document->isEdgeless()) {
        return QRectF();
    }
    const QPointF tl = pageToViewport(
        m_zoomWindowState.pageIndex, m_zoomWindowState.box.topLeft());
    return QRectF(tl, m_zoomWindowState.box.size() * m_zoomLevel);
}

QRect DocumentViewport::zoomBoxDirtyRect() const
{
    const QRectF r = zoomWindowBoxRectViewport();
    if (r.isEmpty()) return QRect();
    // 2px border + 10px square handles centred on the edges/corners.
    return r.toAlignedRect().adjusted(-12, -12, 12, 12).intersected(rect());
}

bool DocumentViewport::hitZoomWindowHandle(const QPointF& viewportPos,
                                           int& outHandle) const
{
    if (!isZoomWindowVisible()) return false;
    const QRectF r = zoomWindowBoxRectViewport();
    if (r.isNull()) return false;

    const QPointF mid = r.center();
    struct HandleHit { qreal x; qreal y; int mask; };
    const HandleHit hits[] = {
        { r.left(),  r.top(),    ZoomWindowLogic::HandleW | ZoomWindowLogic::HandleN },
        { r.right(), r.top(),    ZoomWindowLogic::HandleE | ZoomWindowLogic::HandleN },
        { r.left(),  r.bottom(), ZoomWindowLogic::HandleW | ZoomWindowLogic::HandleS },
        { r.right(), r.bottom(), ZoomWindowLogic::HandleE | ZoomWindowLogic::HandleS },
        { mid.x(),   r.top(),    ZoomWindowLogic::HandleN },
        { mid.x(),   r.bottom(), ZoomWindowLogic::HandleS },
        { r.left(),  mid.y(),    ZoomWindowLogic::HandleW },
        { r.right(), mid.y(),    ZoomWindowLogic::HandleE },
    };
    const qreal pad = 13.0;  // finger-friendly 26px touch target
    for (const HandleHit& h : hits) {
        if (QRectF(h.x - pad, h.y - pad, pad * 2.0, pad * 2.0).contains(viewportPos)) {
            outHandle = h.mask;
            return true;
        }
    }
    if (r.contains(viewportPos)) {
        outHandle = ZoomWindowLogic::HandleMove;
        return true;
    }
    return false;
}

void DocumentViewport::updateZoomWindowHandleDrag(const QPointF& viewportPos)
{
    const PageHit hit = viewportToPage(viewportPos);
    if (!hit.valid()) return;
    const QPointF diff = hit.pagePoint - m_zoomBoxDragStartPage;
    const QRectF start = m_zoomBoxDragStartRect;
    if (m_zoomBoxHandle == ZoomWindowLogic::HandleMove) {
        QRectF nb;
        ZoomWindowLogic::movedBox(m_zoomWindowState, start, diff.x(), diff.y(), &nb);
        m_zoomWindowState.box = nb;
    } else if (m_zoomBoxHandle != ZoomWindowLogic::HandleNone) {
        m_zoomWindowState.box = ZoomWindowLogic::resizedBox(
            m_zoomWindowState, m_zoomBoxHandle, start, diff.x(), diff.y());
    }
    syncZoomWindowState();
}

void DocumentViewport::paintZoomWindowBox(QPainter& painter)
{
    if (!isZoomWindowVisible()) return;
    const QRectF r = zoomWindowBoxRectViewport();
    if (r.isNull()) return;
    painter.save();
    painter.fillRect(r, QColor(48, 118, 224, 35));
    if (m_zoomWindowPanel && m_zoomWindowPanel->isAdvanceHighlighted()
        && m_zoomWindowState.autoAdvance) {
        painter.fillRect(QRectF(r.left() + r.width() * m_zoomWindowState.triggerFraction,
                                r.top(),
                                r.width() * (1.0 - m_zoomWindowState.triggerFraction),
                                r.height()),
                         QColor(48, 118, 224, 80));
    }
    painter.setPen(QPen(QColor(48, 118, 224), 2.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(r);

    // Eight resize handles: four corners + four edge midpoints. Drawn with a
    // white fill so they stay visible over dark pages and PDF backgrounds.
    const QPointF mid = r.center();
    const QPointF pts[] = {
        r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight(),
        QPointF(mid.x(), r.top()), QPointF(mid.x(), r.bottom()),
        QPointF(r.left(), mid.y()), QPointF(r.right(), mid.y()),
    };
    const qreal hs = 10.0;
    painter.setPen(QPen(QColor(48, 118, 224), 1.6));
    painter.setBrush(Qt::white);
    for (const QPointF& p : pts) {
        painter.drawRoundedRect(
            QRectF(p.x() - hs * 0.5, p.y() - hs * 0.5, hs, hs), 2.0, 2.0);
    }
    painter.restore();
}
