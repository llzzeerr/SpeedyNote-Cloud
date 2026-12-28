// ============================================================================
// DocumentViewport - widget event handlers and gestures
// ============================================================================
// Phase 1 pure .cpp cut: Qt event overrides, drag-and-drop page transfer, mouse/wheel/key/tablet handlers, zoom/pan gestures and the touch gesture dispatcher moved verbatim from DocumentViewport.cpp.
// ============================================================================

// ============================================================================
// DocumentViewport - Implementation
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.1)
// ============================================================================

#include "DocumentViewport.h"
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

// ===== Qt Event Overrides =====

// ============================================================================
// Plan D2: cross-document page-transfer drop target
// ============================================================================

// Decode the payload and reject same-document / edgeless / empty drags.
static bool acceptablePageTransfer(const QMimeData* mime, const Document* destDoc,
                                   QString* outToken = nullptr,
                                   QStringList* outUuids = nullptr)
{
    if (!mime || !destDoc || destDoc->isEdgeless()) {
        return false;
    }
    if (!mime->hasFormat(PageTransfer::mimeType())) {
        return false;
    }
    QString token;
    QStringList uuids;
    if (!PageTransfer::decode(mime->data(PageTransfer::mimeType()), token, uuids)) {
        return false;
    }
    // Defensive: two viewports should never show the same document, but reject
    // a same-document drop to avoid accidental self-duplication.
    if (token == destDoc->sessionId()) {
        return false;
    }
    if (outToken) *outToken = token;
    if (outUuids) *outUuids = uuids;
    return true;
}

void DocumentViewport::dragEnterEvent(QDragEnterEvent* event)
{
    if (acceptablePageTransfer(event->mimeData(), m_document)) {
        m_dropIndicatorActive = true;
        event->setDropAction(Qt::CopyAction);
        event->acceptProposedAction();
        return;
    }
    m_dropIndicatorActive = false;
    event->ignore();
}

void DocumentViewport::dragMoveEvent(QDragMoveEvent* event)
{
    if (!acceptablePageTransfer(event->mimeData(), m_document)) {
        event->ignore();
        return;
    }
    QLineF line;
    m_dropInsertIndex = dropInsertIndexAt(SN_DRAG_POS(event), line);
    m_dropIndicatorLine = line;
    m_dropIndicatorActive = true;
    event->setDropAction(Qt::CopyAction);
    event->acceptProposedAction();
    update();
}

void DocumentViewport::dragLeaveEvent(QDragLeaveEvent* event)
{
    Q_UNUSED(event);
    if (m_dropIndicatorActive) {
        m_dropIndicatorActive = false;
        m_dropInsertIndex = -1;
        m_dropIndicatorLine = QLineF();
        update();
    }
}

void DocumentViewport::dropEvent(QDropEvent* event)
{
    QString token;
    QStringList uuids;
    const bool ok = acceptablePageTransfer(event->mimeData(), m_document, &token, &uuids);

    // Clear indicator regardless of outcome.
    const int destIndex = m_dropInsertIndex >= 0
        ? m_dropInsertIndex
        : (m_document ? m_document->pageCount() : 0);
    m_dropIndicatorActive = false;
    m_dropInsertIndex = -1;
    m_dropIndicatorLine = QLineF();
    update();

    if (!ok) {
        event->ignore();
        return;
    }

    event->setDropAction(Qt::CopyAction);
    event->acceptProposedAction();
    emit pageTransferDropped(token, uuids, destIndex);
}

int DocumentViewport::dropInsertIndexAt(const QPointF& viewportPos, QLineF& outLineViewport) const
{
    outLineViewport = QLineF();
    if (!m_document) {
        return 0;
    }
    const int pageCount = m_document->pageCount();
    if (pageCount == 0) {
        return 0;
    }

    ensurePageLayoutCache();
    const QPointF docPt = viewportToDocument(viewportPos);
    const qreal contentWidth = totalContentSize().width();

    // Helper to build a horizontal indicator line (viewport coords) at a
    // document-space Y spanning the content width.
    auto horizontalLine = [&](qreal docY) {
        const QPointF a = documentToViewport(QPointF(0, docY));
        const QPointF b = documentToViewport(QPointF(contentWidth, docY));
        return QLineF(a, b);
    };

    if (m_layoutMode == LayoutMode::SingleColumn) {
        // Binary search (O(log n)) for the last page whose top Y is at or above
        // docPt.y(), mirroring pageAtPoint()'s approach for large PDFs. The
        // insertion point is before that page if the point is in its upper half,
        // otherwise after it.
        int cand = -1;
        if (!m_pageYCache.isEmpty()) {
            int lo = 0, hi = pageCount - 1;
            const qreal y = docPt.y();
            while (lo <= hi) {
                const int mid = (lo + hi) / 2;
                if (m_pageYCache[mid] <= y) {
                    cand = mid;
                    lo = mid + 1;
                } else {
                    hi = mid - 1;
                }
            }
        }

        int index;
        if (cand < 0) {
            index = 0;
        } else if (docPt.y() <= pageRect(cand).center().y()) {
            index = cand;
        } else {
            index = cand + 1;
        }
        index = qBound(0, index, pageCount);

        qreal boundaryY;
        if (index == 0) {
            boundaryY = pageRect(0).top();
        } else if (index >= pageCount) {
            boundaryY = pageRect(pageCount - 1).bottom();
        } else {
            boundaryY = (pageRect(index - 1).bottom() + pageRect(index).top()) / 2.0;
        }
        outLineViewport = horizontalLine(boundaryY);
        return index;
    }

    // TwoColumn: rows of two pages (left = even index, right = odd index).
    const int numRows = (pageCount + 1) / 2;

    // Find the row whose vertical span contains docPt.y(), else the nearest.
    int row = -1;
    for (int r = 0; r < numRows; ++r) {
        const int leftIdx = r * 2;
        QRectF leftRect = pageRect(leftIdx);
        const int rightIdx = leftIdx + 1;
        qreal rowTop = leftRect.top();
        qreal rowBottom = leftRect.bottom();
        if (rightIdx < pageCount) {
            QRectF rightRect = pageRect(rightIdx);
            rowTop = qMin(rowTop, rightRect.top());
            rowBottom = qMax(rowBottom, rightRect.bottom());
        }
        if (docPt.y() < rowTop) {
            // Above this row -> insert before the row (horizontal indicator).
            outLineViewport = horizontalLine(rowTop);
            return qBound(0, leftIdx, pageCount);
        }
        if (docPt.y() <= rowBottom) {
            row = r;
            break;
        }
    }

    if (row < 0) {
        // Below the last row -> append at end.
        const int lastIdx = pageCount - 1;
        outLineViewport = horizontalLine(pageRect(lastIdx).bottom());
        return pageCount;
    }

    const int leftIdx = row * 2;
    const int rightIdx = leftIdx + 1;
    const QRectF leftRect = pageRect(leftIdx);

    // Vertical indicator line spanning the row's page height at a given docX.
    auto verticalLine = [&](qreal docX, const QRectF& rect) {
        const QPointF a = documentToViewport(QPointF(docX, rect.top()));
        const QPointF b = documentToViewport(QPointF(docX, rect.bottom()));
        return QLineF(a, b);
    };

    if (rightIdx >= pageCount) {
        // Only a left page in this (last) row: before or after it.
        if (docPt.x() < leftRect.center().x()) {
            outLineViewport = verticalLine(leftRect.left(), leftRect);
            return qBound(0, leftIdx, pageCount);
        }
        outLineViewport = verticalLine(leftRect.right(), leftRect);
        return qBound(0, leftIdx + 1, pageCount);
    }

    const QRectF rightRect = pageRect(rightIdx);
    if (docPt.x() < leftRect.center().x()) {
        // Before the left page.
        outLineViewport = verticalLine(leftRect.left(), leftRect);
        return qBound(0, leftIdx, pageCount);
    }
    if (docPt.x() < rightRect.center().x()) {
        // Between the two pages.
        const qreal midX = (leftRect.right() + rightRect.left()) / 2.0;
        outLineViewport = verticalLine(midX, leftRect);
        return qBound(0, rightIdx, pageCount);
    }
    // After the right page.
    outLineViewport = verticalLine(rightRect.right(), rightRect);
    return qBound(0, rightIdx + 1, pageCount);
}

void DocumentViewport::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);

    syncGpuChildrenGeometry();

    // v52: keep the bottom Zoom Window sized to the viewport on rotation/resize.
    layoutZoomWindowPanel();

    // The laser overlay covers the whole viewport in viewport coordinates.
    if (m_laserOverlay) {
        m_laserOverlay->setGeometry(rect());
    }
    m_laserBaseCache = QPixmap();
    m_laserBaseCacheValid = false;
    m_laserLastBounds = QRect();
    m_laserOnlyUpdate = false;

    // The floating text bar must switch between one and two rows when the
    // window gets narrow; do this before the geometry update so it reports the
    // right sizeHint to placeFloatingBar().
    if (m_textBoxFormatBar) {
        m_textBoxFormatBar->reflowControls();
    }

    // End any gesture if active (cached frame size no longer matches)
    if (m_gesture.isActive()) {
        if (m_gesture.activeType == ViewportGestureState::Zoom) {
            endZoomGesture();
        } else if (m_gesture.activeType == ViewportGestureState::Pan) {
            endPanGesture();
        }
    }
    
    // Keep the same document point at viewport center after resize
    // This ensures content doesn't jump around during window resize or rotation
    
    if (!m_document || event->oldSize().isEmpty()) {
        // No document or first resize
        
        // BUG FIX: If edgeless position restore is pending (showEvent couldn't do it
        // because widget had zero dimensions), do it now that we have valid size
        if (m_document && m_document->isEdgeless() && m_needsPositionRestore) {
            if (applyRestoredEdgelessPosition()) {
                m_needsPositionRestore = false;
            }
        }
        
        clampPanOffset();
        updateInlineTextEditorGeometry();
        updateTextBoxFormatBarGeometry();
        updateLinkObjectBarGeometry();
        updateAddPageButtonGeometry();
        update();
        emitScrollFractions();
        return;
    }
    
    // Calculate the document point that was at the center of the OLD viewport
    QPointF oldCenter(event->oldSize().width() / 2.0, event->oldSize().height() / 2.0);
    QPointF docPointAtOldCenter = oldCenter / m_zoomLevel + m_panOffset;
    
    // Calculate where the NEW center is in viewport coordinates
    QPointF newCenter(width() / 2.0, height() / 2.0);
    
    // Adjust pan offset so the same document point is at the NEW center
    // docPointAtOldCenter = newCenter / m_zoomLevel + m_panOffset
    // m_panOffset = docPointAtOldCenter - newCenter / m_zoomLevel
    m_panOffset = docPointAtOldCenter - newCenter / m_zoomLevel;
    
    // Clamp to valid bounds (content may now be smaller/larger relative to viewport)
    clampPanOffset();
    
    // Re-center horizontally if content is narrower than viewport
    // This fixes the issue where sidebar toggle causes page shift:
    // - Sidebar opens → viewport shrinks → page switch centers for narrow viewport
    // - Sidebar closes → viewport expands → we need to recenter for wider viewport
    // Only recenter when content is narrower than viewport (not when user has zoomed in)
    QSizeF contentSize = totalContentSize();
    qreal viewportWidth = width() / m_zoomLevel;
    if (contentSize.width() < viewportWidth) {
        recenterHorizontally();
    }
    
    // Update current page index (visible area changed)
    updateCurrentPageIndex();
    
    // Check if auto-layout should switch modes based on new viewport width
    checkAutoLayout();
    
    // Emit signals and repaint
    emit panChanged(m_panOffset);
    emitScrollFractions();
    update();
    
    updateInlineTextEditorGeometry();
    updateTextBoxFormatBarGeometry();
    updateLinkObjectBarGeometry();
    updateAddPageButtonGeometry();
}

void DocumentViewport::mousePressEvent(QMouseEvent* event)
{
    m_contextMenuObjectId.clear();

    // PDF blank-band editing: click inserts, drag resizes, right-click removes,
    // Shift-click inserts on every PDF page with the same layout.
    if (m_pdfGapEditMode && m_document && !m_document->isEdgeless()
        && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)) {
        const PageHit hit = viewportToPage(SN_MOUSE_POS(event));
        if (!hit.valid()) {
            event->accept();
            return;
        }
        Page* page = m_document->page(hit.pageIndex);
        if (!page || page->backgroundType != Page::BackgroundType::PDF) {
            event->accept();
            return;
        }
        const int gapIdx = pdfGapAtPagePoint(hit.pageIndex, hit.pagePoint);
        if (event->button() == Qt::RightButton) {
            if (gapIdx >= 0) {
                removePdfGap(hit.pageIndex, gapIdx);
            }
            event->accept();
            return;
        }
        if (gapIdx >= 0) {
            m_pdfGapDragPage = hit.pageIndex;
            m_pdfGapDragIndex = gapIdx;
            m_pdfGapDragStartHeight = page->pdfGaps[gapIdx].height;
            m_pdfGapDragCurrentHeight = m_pdfGapDragStartHeight;
            m_pdfGapDragStartY = hit.pagePoint.y();
            m_pdfGapDragBeforeJson = page->toJson();
            event->accept();
            return;
        }
        // Empty part of a PDF page: insert a band at the clicked PDF y.
        const qreal pdfY = qBound<qreal>(
            0.0, page->pageYToPdfY(hit.pagePoint.y()),
            page->pdfBaseRect().height());
        constexpr qreal kDefaultGapHeight = 100.0;
        if (event->modifiers() & Qt::ShiftModifier) {
            const QSizeF ref = page->pdfBaseRect().size();
            QList<int> targets;
            for (int i = 0; i < m_document->pageCount(); ++i) {
                Page* p = m_document->page(i);
                if (!p || p->backgroundType != Page::BackgroundType::PDF
                    || p->pdfPageNumber < 0) {
                    continue;
                }
                const QSizeF bs = p->pdfBaseRect().size();
                if (qFuzzyCompare(bs.width() + 1.0, ref.width() + 1.0)
                    && qFuzzyCompare(bs.height() + 1.0, ref.height() + 1.0)) {
                    targets.append(i);
                }
            }
            insertPdfGapOnPages(targets, pdfY, kDefaultGapHeight);
        } else {
            insertPdfGap(hit.pageIndex, pdfY, kDefaultGapHeight);
        }
        event->accept();
        return;
    }

    // A right-press on the box being edited is asking for that editor's text
    // menu. It has to be recognised before the outside-click commit below,
    // which would otherwise dismiss the editor the menu belongs to. The editor
    // widget covers only the text area, so these are the presses that land on
    // the box's padding ring or border.
    m_contextMenuTargetsInlineEditor =
        m_currentTool == ToolType::ObjectSelect
        && event->button() == Qt::RightButton
        && inlineEditTargetContains(SN_MOUSE_POS(event));
    if (m_contextMenuTargetsInlineEditor) {
        event->accept();
        return;
    }

    // A press over one of the viewport's child widgets belongs to that child.
    // It only reaches here because the child left it unhandled - a banner
    // label, or a bar's background - and running it as a canvas press would
    // pan or draw underneath the overlay. Skipped while a gesture is in flight
    // so a stroke that passes under a bar is not cut short.
    if (!m_pointerActive && pointerOverViewportWidget(SN_MOUSE_POS(event))) {
        event->ignore();
        return;
    }

    // Child-widget presses stay in the editor. Any press delivered to the
    // canvas is an explicit outside click and commits the current session.
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    else {
        closeTextBoxFormatPopups(true);
        finishTextBoxFormatInteraction(true);
    }
    closeLinkObjectBarPopups(true);

    // Middle mouse button: start pan gesture (independent of active tool)
    if (event->button() == Qt::MiddleButton) {
        beginPanGesture();
        m_middleMouseLastPos = SN_MOUSE_POS(event);
        m_isMiddleMousePanning = true;
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    
    const bool objectAlternateButton =
        m_currentTool == ToolType::ObjectSelect && event->button() == Qt::RightButton;

    // Drawing tools use left only. ObjectSelect also consumes right as the
    // temporary alternate action mode.
    if (event->button() != Qt::LeftButton && !objectAlternateButton) {
        event->ignore();
        return;
    }
    
    // CRITICAL: Reject touch-synthesized mouse events
    // Touch input should not draw - only stylus and real mouse
    if (event->source() == Qt::MouseEventSynthesizedBySystem ||
        event->source() == Qt::MouseEventSynthesizedByQt) {
        event->ignore();
        return;
    }
    
    // Ignore if tablet is active (avoid duplicate events)
    if (m_pointerActive && m_activeSource == PointerEvent::Stylus) {
        event->accept();
        return;
    }

    // Ignore a second mouse button while an ObjectSelect gesture is active.
    if (m_currentTool == ToolType::ObjectSelect
        && m_objectGestureButton != Qt::NoButton) {
        event->accept();
        return;
    }

    PointerEvent pe = mouseToPointerEvent(event, PointerEvent::Press);
    handlePointerEvent(pe);
    event->accept();
}

void DocumentViewport::mouseMoveEvent(QMouseEvent* event)
{
    // Middle mouse pan (independent of tool system)
    if (m_isMiddleMousePanning && (event->buttons() & Qt::MiddleButton)) {
        QPointF delta = SN_MOUSE_POS(event) - m_middleMouseLastPos;
        QPointF docDelta(-delta.x() / m_zoomLevel, -delta.y() / m_zoomLevel);
        updatePanGesture(docDelta);
        m_middleMouseLastPos = SN_MOUSE_POS(event);
        event->accept();
        return;
    }
    
    // PDF blank-band drag: dragging a band changes its height live; the
    // undo entry is committed once on release.
    if (m_pdfGapDragPage >= 0 && m_pdfGapDragIndex >= 0) {
        const QPointF local =
            viewportToDocument(SN_MOUSE_POS(event)) - pagePosition(m_pdfGapDragPage);
        const qreal delta = local.y() - m_pdfGapDragStartY;
        const qreal newHeight =
            qBound<qreal>(8.0, m_pdfGapDragStartHeight + delta, 4096.0);
        if (!qFuzzyCompare(newHeight + 1.0, m_pdfGapDragCurrentHeight + 1.0)
            && applyPdfGapHeightRaw(m_pdfGapDragPage, m_pdfGapDragIndex, newHeight)) {
            m_pdfGapDragCurrentHeight = newHeight;
        }
        event->accept();
        return;
    }

    // PDF blank-band edit mode hover: drag cursor over bands, crosshair on pages.
    if (m_pdfGapEditMode && m_document && !m_document->isEdgeless()
        && !pointerOverViewportWidget(SN_MOUSE_POS(event))) {
        const PageHit hit = viewportToPage(SN_MOUSE_POS(event));
        if (hit.valid()) {
            const int gi = pdfGapAtPagePoint(hit.pageIndex, hit.pagePoint);
            if (gi >= 0) {
                setCursor(Qt::SizeVerCursor);
            } else {
                setCursor(Qt::CrossCursor);
            }
        } else {
            setCursor(Qt::ArrowCursor);
        }
        event->accept();
        return;
    }

    // CRITICAL: Reject touch-synthesized mouse events
    if (event->source() == Qt::MouseEventSynthesizedBySystem ||
        event->source() == Qt::MouseEventSynthesizedByQt) {
        event->ignore();
        return;
    }
    
    // Ignore if tablet is active
    if (m_pointerActive && m_activeSource == PointerEvent::Stylus) {
        event->accept();
        return;
    }
    
    // Over a child widget the canvas has no business reacting, not even to
    // hover: the off-page branch below would otherwise advertise the pan
    // cursor across an overlay that will not pan.
    if (!m_pointerActive && pointerOverViewportWidget(SN_MOUSE_POS(event))) {
        event->ignore();
        return;
    }

    // Process move if we have an active pointer or for hover
    const bool objectRightDrag =
        m_currentTool == ToolType::ObjectSelect
        && (event->buttons() & Qt::RightButton)
        && !m_contextMenuTargetsInlineEditor;
    if (m_pointerActive || (event->buttons() & Qt::LeftButton) || objectRightDrag) {
        PointerEvent pe = mouseToPointerEvent(event, PointerEvent::Move);
        handlePointerEvent(pe);
    } else {
        // Track position for eraser cursor even when not pressing (hover)
        QPointF oldPos = m_lastPointerPos;
        m_lastPointerPos = SN_MOUSE_POS(event);
        m_lastHoverWasStylus = false;
        
        // With the ring installed as the widget cursor the OS moves it with
        // the pointer, so mouse hover needs no repaint at all. Repaint only
        // the fallback path (eraser too large for a cursor image).
        if (m_currentTool == ToolType::Eraser && !m_eraserSystemCursor) {
            // Request repaint if eraser tool is active (to update cursor)
            // Use elliptical regions to match circular eraser cursor
            // Use toAlignedRect() to properly round floating-point to integer coords
            const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
            QRectF newRectF(m_lastPointerPos.x() - eraserRadius, m_lastPointerPos.y() - eraserRadius,
                            eraserRadius * 2, eraserRadius * 2);
            QRectF oldRectF(oldPos.x() - eraserRadius, oldPos.y() - eraserRadius,
                            eraserRadius * 2, eraserRadius * 2);
            QRegion dirtyRegion(oldRectF.toAlignedRect(), QRegion::Ellipse);
            dirtyRegion += QRegion(newRectF.toAlignedRect(), QRegion::Ellipse);
            update(dirtyRegion);
        }
        
        // Advertise the empty space around the pages as a pan target. This
        // takes precedence over the tool cursors while hovering there, and the
        // tool cursor is restored on the way back onto a page.
        const bool offPageHover =
            s_panOutsidePagesEnabled && m_document && !m_document->isEdgeless()
            && !m_isPanToolDragging
            && isPointOutsideAllPages(m_lastPointerPos);
        if (offPageHover != m_offPageHoverCursor) {
            m_offPageHoverCursor = offPageHover;
            if (offPageHover) {
                setCursor(Qt::OpenHandCursor);
            } else {
                updateHighlighterCursor();
            }
        }
        
        // Phase D.1: Update cursor for PDF link hover in Highlighter tool
        if (!offPageHover && m_currentTool == ToolType::Highlighter) {
            updateLinkCursor(m_lastPointerPos);
        }
        
        // ObjectSelect needs the same per-move refresh: whether a drag would be
        // refused depends on which object is under the pointer, so the
        // transition above is too coarse to catch it.
        if (!offPageHover && m_currentTool == ToolType::ObjectSelect) {
            updateHighlighterCursor();
        }
    }
    event->accept();
}

void DocumentViewport::mouseReleaseEvent(QMouseEvent* event)
{
    // Finish a PDF blank-band drag and commit one undo entry for the resize.
    if (m_pdfGapDragPage >= 0 && m_pdfGapDragIndex >= 0) {
        const int dragPage = m_pdfGapDragPage;
        const qreal startHeight = m_pdfGapDragStartHeight;
        const qreal currentHeight = m_pdfGapDragCurrentHeight;
        const QJsonObject before = m_pdfGapDragBeforeJson;
        m_pdfGapDragPage = -1;
        m_pdfGapDragIndex = -1;
        m_pdfGapDragBeforeJson = QJsonObject();
        if (event->button() == Qt::LeftButton && m_document
            && !qFuzzyCompare(startHeight + 1.0, currentHeight + 1.0)) {
            pushPdfGapsUndoFromSnapshots({qMakePair(dragPage, before)}, dragPage);
            emit pageModified(dragPage);
        }
        update();
        event->accept();
        return;
    }

    // Middle mouse pan release
    if (event->button() == Qt::MiddleButton && m_isMiddleMousePanning) {
        endPanGesture();
        m_isMiddleMousePanning = false;
        updateHighlighterCursor();
        event->accept();
        return;
    }
    
    const bool objectAlternateButton =
        m_currentTool == ToolType::ObjectSelect && event->button() == Qt::RightButton;
    if (event->button() != Qt::LeftButton && !objectAlternateButton) {
        event->ignore();
        return;
    }
    
    // CRITICAL: Reject touch-synthesized mouse events
    if (event->source() == Qt::MouseEventSynthesizedBySystem ||
        event->source() == Qt::MouseEventSynthesizedByQt) {
        event->ignore();
        return;
    }

    // A release over a child with no gesture in flight is the tail of a press
    // the canvas already declined, so it has nothing to finish here.
    if (!m_pointerActive && pointerOverViewportWidget(SN_MOUSE_POS(event))) {
        event->ignore();
        return;
    }
    
    // Ignore duplicate mouse releases from a stylus gesture, but never swallow
    // the release of a mouse ObjectSelect gesture if source state was disturbed.
    if (m_activeSource == PointerEvent::Stylus
        && m_objectGestureButton == Qt::NoButton) {
        event->accept();
        return;
    }
    
    // The matching press was claimed for the inline editor; this release only
    // exists to carry the context menu that follows it.
    if (objectAlternateButton && m_contextMenuTargetsInlineEditor) {
        event->accept();
        return;
    }

    PointerEvent pe = mouseToPointerEvent(event, PointerEvent::Release);
    handlePointerEvent(pe);

    // The release just placed an inline editor under the cursor, either by
    // creating a text box or by opening an existing one. Windows raises the
    // context menu off this same release, so the brand-new editor would answer
    // it with its own menu.
    if (objectAlternateButton && m_inlineEditSession.active
        && m_inlineTextBoxEditor) {
        m_inlineTextBoxEditor->suppressNextContextMenu();
    }

    event->accept();
}

void DocumentViewport::contextMenuEvent(QContextMenuEvent* event)
{
    // Band editing uses right-click to remove a band; do not open menus.
    if (m_pdfGapEditMode) {
        event->accept();
        return;
    }

    if (m_contextMenuTargetsInlineEditor) {
        m_contextMenuTargetsInlineEditor = false;
        if (m_inlineTextBoxEditor && m_inlineEditSession.active) {
            m_inlineTextBoxEditor->showTextContextMenu(event->globalPos());
            event->accept();
            return;
        }
    }

    // Right-clicking an overlay child is not a request for canvas actions.
    // Unlike the pointer handlers this needs no gesture check: a menu request
    // is never part of one.
    if (pointerOverViewportWidget(event->pos())) {
        event->ignore();
        return;
    }

    if (m_currentTool == ToolType::ObjectSelect) {
        const QString target = m_contextMenuObjectId;
        m_contextMenuObjectId.clear();
        // Only a right-press that landed on an object opens a menu. Pressing
        // bare page is how a new object gets created, and that must not be
        // interrupted by one.
        if (!target.isEmpty() && objectById(target))
            showObjectContextMenu(event->globalPos());
        event->accept();
        return;
    }
    if (m_currentTool == ToolType::Highlighter) {
        // No press-time arming here: the Highlighter drops the right button
        // before handlePointerEvent() so a right-press cannot start a selection
        // drag, which means the target has to be resolved now. Selecting it
        // first is what makes the menu's entries act on it, exactly as the
        // action bar's do.
        if (prepareAnnotationContextMenu(event->pos())) {
            showObjectContextMenu(event->globalPos());
            event->accept();
            return;
        }
        // The ignored right-press is also why a live text selection is still
        // here to copy. A bare tap on text leaves a zero-length selection that
        // is technically valid and must not offer Copy.
        if (m_textSelection.isValid() && !m_textSelection.selectedText.isEmpty()) {
            showTextSelectionContextMenu(event->globalPos());
            event->accept();
            return;
        }
    }
    QWidget::contextMenuEvent(event);
}

LinkObject* DocumentViewport::prepareAnnotationContextMenu(const QPoint& viewportPos)
{
    InsertedObject* under = objectAtPoint(viewportToDocument(QPointF(viewportPos)));
    auto* annotation = dynamic_cast<LinkObject*>(under);
    // An icon-only link is not selectable by a tap under this tool either, so
    // offering it a menu would be the odd case out.
    if (!annotation || annotation->region.isEmpty())
        return nullptr;

    selectAnnotation(annotation);
    return annotation;
}

void DocumentViewport::selectAnnotation(LinkObject* annotation)
{
    if (!annotation)
        return;

    // Announce the drop: a select-only drag leaves a valid selection behind,
    // and without this the action bar container would keep believing it is
    // still there.
    const bool hadTextSelection = m_textSelection.isValid();
    m_textSelection.clear();
    if (hadTextSelection) emit textSelectionChanged(false);

    selectObject(annotation, false);
    update();
}

void DocumentViewport::showObjectContextMenu(const QPoint& globalPos)
{
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, m_isDarkMode);
    populateObjectContextMenu(menu);
    execMenuAt(menu, globalPos);
}

void DocumentViewport::populateObjectContextMenu(QMenu& menu)
{
    // A link object's copyable content is its text, and its slots mean nothing
    // at a second location, so it gets its own menu rather than the object
    // clipboard one. Same reasoning as the action bar's Copy.
    if (LinkObject* link = selectedLinkForBar()) {
        QAction* copyTextAction = menu.addAction(tr("Copy Text"));
        // copyAnnotationText() is a silent no-op with no description, which is
        // worse to click than a greyed entry.
        copyTextAction->setEnabled(!link->description.isEmpty());
        connect(copyTextAction, &QAction::triggered,
                this, &DocumentViewport::handleCopyAction);

        menu.addSeparator();

        QAction* deleteLinkAction = menu.addAction(tr("Delete"));
        connect(deleteLinkAction, &QAction::triggered,
                this, &DocumentViewport::handleDeleteAction);
        return;
    }

    const bool hasSelection = !m_selectedObjects.isEmpty();

    // Copy and Delete go through the policy functions rather than straight to
    // the object clipboard, so this menu, the action bar and Ctrl+C / Delete
    // cannot disagree about what the selection means.
    QAction* cutAction = menu.addAction(tr("Cut"));
    cutAction->setEnabled(hasSelection);
    connect(cutAction, &QAction::triggered, this, [this]() {
        handleCopyAction();
        handleDeleteAction();
    });

    QAction* copyAction = menu.addAction(tr("Copy"));
    copyAction->setEnabled(hasSelection);
    connect(copyAction, &QAction::triggered,
            this, &DocumentViewport::handleCopyAction);

    QAction* pasteAction = menu.addAction(tr("Paste"));
    connect(pasteAction, &QAction::triggered,
            this, &DocumentViewport::pasteForObjectSelect);

    menu.addSeparator();

    if (m_selectedObjects.size() == 1
        && m_selectedObjects.first()->type() == QLatin1String("textbox")) {
        const QString textBoxId = m_selectedObjects.first()->id;
        QAction* editAction = menu.addAction(tr("Edit Text"));
        connect(editAction, &QAction::triggered, this, [this, textBoxId]() {
            InsertedObject* object = objectById(textBoxId);
            if (object && object->type() == QLatin1String("textbox"))
                startInlineTextEdit(static_cast<TextBoxObject*>(object), false);
        });
        menu.addSeparator();
    }

    QAction* deleteAction = menu.addAction(tr("Delete"));
    deleteAction->setEnabled(hasSelection);
    connect(deleteAction, &QAction::triggered,
            this, &DocumentViewport::handleDeleteAction);
}

void DocumentViewport::showTextSelectionContextMenu(const QPoint& globalPos)
{
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, m_isDarkMode);
    populateTextSelectionContextMenu(menu);
    execMenuAt(menu, globalPos);
}

void DocumentViewport::populateTextSelectionContextMenu(QMenu& menu)
{
    QAction* copyAction = menu.addAction(tr("Copy"));
    connect(copyAction, &QAction::triggered,
            this, &DocumentViewport::handleCopyAction);
}

QPointF DocumentViewport::applyTrackpadAxisLock(const QWheelEvent* event,
                                                QPointF scrollDelta,
                                                QPoint pixelDelta)
{
#ifdef Q_OS_MACOS
    // A conventional wheel reports no phase and no pixel delta.  Its discrete
    // steps need no help staying on one axis, and without phases there is no
    // gesture boundary to latch a decision against.
    if (event->phase() == Qt::NoScrollPhase || pixelDelta.isNull()) {
        return scrollDelta;
    }

    // Shift and backtick are explicit requests for a specific axis (see the
    // dispatch below), so the lock must not second-guess them.
    if ((event->modifiers() & Qt::ShiftModifier) || m_backtickHeld) {
        return scrollDelta;
    }

    // ScrollBegin is the only reliable reset point.  macOS sends ScrollEnd when
    // the fingers lift, then keeps sending momentum updates followed by a second
    // ScrollEnd, so resetting on ScrollEnd would unlock mid-fling and let the
    // momentum drift off-axis.
    if (event->phase() == Qt::ScrollBegin) {
        m_scrollLock = ScrollAxisLock::Undecided;
        m_scrollLockAccum = QPointF();
        m_scrollLockCross = 0.0;
    }

    // The toolbar's Y-axis-only mode is a hard lock, matching what
    // TouchGestureHandler applies to touchscreen pans.  Disabled is deliberately
    // not treated as "no lock": it means no touchscreen gestures, and on a Mac
    // the trackpad is the primary way to scroll.
    if (touchGestureMode() == TouchGestureMode::YAxisOnly) {
        scrollDelta.setX(0);
        return scrollDelta;
    }

    const qreal dx = pixelDelta.x();
    const qreal dy = pixelDelta.y();

    if (m_scrollLock == ScrollAxisLock::Undecided) {
        m_scrollLockAccum += QPointF(dx, dy);
        const qreal ax = qAbs(m_scrollLockAccum.x());
        const qreal ay = qAbs(m_scrollLockAccum.y());
        const qreal strong = qMax(ax, ay);

        if (strong < SCROLL_LOCK_DECIDE_PX) {
            // Still ambiguous.  Pass both axes through so scrolling responds
            // from the very first event; the leak is bounded by the threshold.
            return scrollDelta;
        }

        // A gesture already travelling well off-axis is a deliberate diagonal.
        // Locking it just to make the user fight back out is wasted effort, so
        // commit straight to Free.
        if (qMin(ax, ay) >= strong * SCROLL_LOCK_DIAGONAL_RATIO) {
            m_scrollLock = ScrollAxisLock::Free;
            return scrollDelta;
        }

        m_scrollLock = (ay >= ax) ? ScrollAxisLock::Vertical
                                  : ScrollAxisLock::Horizontal;
        m_scrollLockCross = 0.0;
    }

    // Once released, stay released until the next gesture.  Re-evaluating here
    // is what made a diagonal impossible to hold: the lock kept re-forming
    // under the user mid-drag.
    if (m_scrollLock == ScrollAxisLock::Free) {
        return scrollDelta;
    }

    const bool vertical = (m_scrollLock == ScrollAxisLock::Vertical);
    const qreal along = vertical ? dy : dx;
    const qreal cross = vertical ? dx : dy;

    // Momentum must never break a lock the user's fingers established.
    if (event->phase() != Qt::ScrollMomentum) {
        if (qAbs(cross) > qAbs(along) * SCROLL_LOCK_CROSS_RATIO) {
            // Reversing direction restarts the push, so a wobble that happens to
            // straddle the threshold cannot creep past it.
            if (!qFuzzyIsNull(m_scrollLockCross) && (cross > 0) != (m_scrollLockCross > 0)) {
                m_scrollLockCross = 0.0;
            }
            m_scrollLockCross += cross;
        } else {
            // Too shallow to be intent.  Discarding it is what keeps a straight
            // scroll straight however far it runs, since every one of its cross
            // deltas shares a sign and would otherwise accumulate.
            m_scrollLockCross = 0.0;
        }

        if (qAbs(m_scrollLockCross) >= SCROLL_LOCK_BREAKOUT_PX) {
            // Release rather than flip to the perpendicular axis.  The user is
            // steering, and a flip would only trade one fight for another.
            m_scrollLock = ScrollAxisLock::Free;
            m_scrollLockCross = 0.0;
            return scrollDelta;
        }
    }

    if (m_scrollLock == ScrollAxisLock::Vertical) {
        scrollDelta.setX(0);
    } else {
        scrollDelta.setY(0);
    }
    return scrollDelta;
#else
    Q_UNUSED(event);
    Q_UNUSED(pixelDelta);
    return scrollDelta;
#endif
}

void DocumentViewport::wheelEvent(QWheelEvent* event)
{
    if (!m_document) {
        event->ignore();
        return;
    }
    
    // Get scroll delta (in degrees * 8, or pixels for high-res touchpads)
    QPoint pixelDelta = event->pixelDelta();
    QPoint angleDelta = event->angleDelta();
    
    // Check for Ctrl modifier → Zoom (deferred rendering)
    if (event->modifiers() & Qt::ControlModifier) {
        // Zoom at cursor position using deferred gesture API
        qreal zoomDelta = 0;
        
        if (!angleDelta.isNull()) {
            // Mouse wheel: 120 units = 15 degrees = one "step"
            zoomDelta = angleDelta.y() / 120.0;
        } else if (!pixelDelta.isNull()) {
            // Touchpad: use pixel delta scaled down
            zoomDelta = pixelDelta.y() / 50.0;
        }
        
        if (qFuzzyIsNull(zoomDelta)) {
            event->accept();
            return;
        }
        
        // Calculate zoom factor (multiplicative for consistent feel)
        qreal zoomFactor = qPow(1.1, zoomDelta);  // 10% per step
        
        // Use deferred zoom gesture API (will capture frame on first call)
        updateZoomGesture(zoomFactor, SN_WHEEL_POS(event));
        
        event->accept();
        return;
    }
    
    // Scroll with deferred rendering for Shift/backtick modifiers
    QPointF scrollDelta;
    
    if (!pixelDelta.isNull()) {
        // Touchpad: use pixel delta directly (in viewport pixels)
        // Convert to document units
        scrollDelta = QPointF(-pixelDelta.x(), -pixelDelta.y()) / m_zoomLevel;
    } else if (!angleDelta.isNull()) {
        // Mouse wheel: convert degrees to scroll distance
        // 120 units = one step, scroll by s_wheelScrollSpeed document units per step
        qreal scrollSpeed = s_wheelScrollSpeed;
        scrollDelta.setX(-angleDelta.x() / 120.0 * scrollSpeed);
        scrollDelta.setY(-angleDelta.y() / 120.0 * scrollSpeed);
    }
    
    // macOS trackpads deliver both axes with no OS-level lock, so keeping a
    // scroll straight is otherwise up to the steadiness of the user's fingers.
    scrollDelta = applyTrackpadAxisLock(event, scrollDelta, pixelDelta);
    
    if (!scrollDelta.isNull()) {
        // Check for Shift modifier → Deferred horizontal pan
        if (event->modifiers() & Qt::ShiftModifier) {
            // Swap X and Y for horizontal scroll, then use deferred pan
            QPointF horizontalDelta(scrollDelta.y(), scrollDelta.x());
            updatePanGesture(horizontalDelta);
            event->accept();
            return;
        }
        
        // Check for backtick (`) key → Deferred vertical pan
        // Using custom key tracking since ` is not a modifier key
        if (m_backtickHeld) {
            // Vertical scroll with deferred rendering
            updatePanGesture(scrollDelta);
            event->accept();
            return;
        }
        
        // Plain wheel (no modifier) → Immediate scroll (unchanged behavior).
        // A discrete mouse wheel reports angleDelta (no pixelDelta); a touchpad
        // reports pixelDelta as a high-frequency stream. Flag the discrete wheel
        // as a "stepped" scroll so the Qt5 build renders it synchronously instead
        // of flashing blank (see onScrollActivity). Qt6 ignores the flag.
        const bool steppedWheel = pixelDelta.isNull() && !angleDelta.isNull();
        scrollBy(scrollDelta, steppedWheel);
    }
    
    event->accept();
}

void DocumentViewport::keyPressEvent(QKeyEvent* event)
{
    // Track backtick key for deferred vertical pan
    if (event->key() == Qt::Key_QuoteLeft) {
        // Only set flag on initial press, ignore auto-repeat events
        if (!event->isAutoRepeat()) {
        m_backtickHeld = true;
        }
        // Always consume backtick events (initial and auto-repeat) to prevent spam
        event->accept();
        return;
    }
    
    // ===== Note: Most keyboard shortcuts moved to MainWindow =====
    // The following shortcuts are now handled by MainWindow's QShortcut system
    // so they work regardless of which widget has focus:
    // - Tool shortcuts (B, E, L, T, M, V)
    // - Edit shortcuts (Undo, Redo, Copy, Cut, Paste, Delete)
    // - Object manipulation (Z-order, Affinity, Mode switching, Link slots)
    // - Edgeless navigation (Home, Backspace)
    // - PDF/Highlighter features (Auto-highlight)
    //
    // Escape key handling is done via handleEscapeKey() called from MainWindow.
    
    // ===== Note: Tool/Edit/Edgeless shortcuts moved to MainWindow =====
    // Tool shortcuts (B, E, L, T, M, V), Undo/Redo, and Edgeless navigation
    // are now handled by MainWindow's QShortcut system so they work 
    // regardless of which widget has focus.
    
    // ===== Note: perf HUD toggle moved to MainWindow =====
    // The paint instrumentation toggle is registered as "view.perf_hud" in
    // ShortcutManager so it works in release builds, is remappable, and does
    // not require the viewport to hold keyboard focus.
    
    // Pass unhandled keys to parent
    QWidget::keyPressEvent(event);
}

void DocumentViewport::keyReleaseEvent(QKeyEvent* event)
{
    // Ctrl release ends zoom gesture (if active)
    if (event->key() == Qt::Key_Control && m_gesture.activeType == ViewportGestureState::Zoom) {
        endZoomGesture();
        event->accept();
        return;
    }
    
    // Shift release ends pan gesture (if active)
    if (event->key() == Qt::Key_Shift && m_gesture.activeType == ViewportGestureState::Pan) {
        endPanGesture();
        event->accept();
        return;
    }
    
    // Backtick (`) release ends pan gesture (if active)
    // Ignore auto-repeat events - only handle actual key release
    if (event->key() == Qt::Key_QuoteLeft && !event->isAutoRepeat()) {
        m_backtickHeld = false;
        if (m_gesture.activeType == ViewportGestureState::Pan) {
            endPanGesture();
        }
        event->accept();
        return;
    }
    
    // Pass unhandled keys to parent
    QWidget::keyReleaseEvent(event);
}

void DocumentViewport::focusOutEvent(QFocusEvent* event)
{
    // Reset backtick tracking (user can't release key if we don't have focus)
    m_backtickHeld = false;
    
    // End any active gesture if window loses focus (user can't release modifier otherwise)
    if (m_gesture.isActive()) {
        if (m_gesture.activeType == ViewportGestureState::Zoom) {
            endZoomGesture();
        } else if (m_gesture.activeType == ViewportGestureState::Pan) {
            endPanGesture();
        }
    }

    // The gesture above is gone, but the drag flags that fed it are not: left
    // set, they swallow the next press as a continuation of a dead drag.
    cancelOffPagePan();
    m_isPanToolDragging = false;

    if (hasActiveObjectPointerGesture()) {
        cancelObjectPointerGesture();
    }
    
    QWidget::focusOutEvent(event);
}

void DocumentViewport::hideEvent(QHideEvent* event)
{
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[DocumentViewport] hideEvent - clearing gesture state"
             << "wasActive:" << m_gesture.isActive();
#endif
    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    commitHighlightAdjust();
    
    // BUG-A005 v4 FIX: Clear gesture state when viewport is hidden
    // When user goes to launcher and comes back, any stale gesture state
    // would block new gestures (beginZoomGesture returns early if isActive())
    if (m_gesture.isActive()) {
        m_gesture.reset();
        m_gestureTimeoutTimer->stop();
    }
    
    m_offPagePanArmed = false;
    m_offPagePanDragging = false;
    m_isPanToolDragging = false;
    // A sequence interrupted by a tab switch never gets its TouchEnd, so clear
    // the latch here rather than leaving the next sequence routed to a child.
    m_touchSequenceOnChild = false;
    
    // Also reset touch handler state including inertia
    // This prevents inertia callbacks from accessing invalid widget state
    if (m_touchHandler) {
        m_touchHandler->reset();
        cancelObjectPointerGesture();
    }
    // v56: never leave a Zoom Window touch gesture or inertia running across
    // a hide (tab switch, fullscreen, control panel). These used to stick and
    // made later single-finger strokes fail to scroll.
    cancelZoomWindowTouchGesture();
    m_zoomStylusPanActive = false;
    m_zoomStylusPanDragging = false;
    m_zoomPencilTapPending = false;
    m_zoomBoxHandleDragging = false;
    m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
    m_stylusContactActive = false;
    m_zoomTouchMode = ZoomTouchMode::None;
    m_panelTouchZone.clear();
    
    // Release stroke cache when hidden (reclaim memory while not visible)
    if (!m_currentStrokeCache.isNull()) {
        m_currentStrokeCache = QPixmap();
    }
    
    QWidget::hideEvent(event);
}

void DocumentViewport::showEvent(QShowEvent* event)
{
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[DocumentViewport] showEvent - starting touch cooldown";
#endif
    
    // Start touch cooldown period
    // After sleep/wake or tab switching, Android may send stale touch events
    // that can crash Qt's touch event processing. Reject all touch events
    // for a brief period to let the system stabilize.
    m_touchCooldownActive = true;
    m_touchCooldownTimer.start();

    // v50: self-heal any input state left behind by a sequence that lost its
    // End/Cancel while the viewport was hidden (tab switch, fullscreen or
    // control panel transition on iOS).
    m_touchSequenceOnChild = false;
    m_laserTouchActive = false;
    m_laserStylusDown = false;
    m_stylusContactActive = false;
    m_zoomStylusPanActive = false;
    m_zoomStylusPanDragging = false;
    m_zoomPencilTapPending = false;
    m_zoomBoxHandleDragging = false;
    m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
    m_zoomTouchMode = ZoomTouchMode::None;
    m_panelTouchZone.clear();
    
    // Also ensure touch handler is reset
    if (m_touchHandler) {
        m_touchHandler->reset();
    }
    
    // BUG FIX: For edgeless documents with saved position, set pan offset NOW
    // BEFORE the base class processes showEvent (which may trigger a paint).
    // This ensures the first paint uses the correct pan offset.
    if (m_document && m_document->isEdgeless() && m_needsPositionRestore) {
        if (applyRestoredEdgelessPosition()) {
            m_needsPositionRestore = false;
        }
        // If restore failed (invalid dimensions), resizeEvent will handle it
    }
    
    QWidget::showEvent(event);
    syncTextBoxFormatBar();
    syncLinkObjectBar();
}

#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
void DocumentViewport::onApplicationStateChanged(Qt::ApplicationState state)
{
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[DocumentViewport] Application state changed to:" 
             << (state == Qt::ApplicationActive ? "Active" :
                 state == Qt::ApplicationSuspended ? "Suspended" :
                 state == Qt::ApplicationInactive ? "Inactive" : "Hidden");
#endif
    
    // Any deactivation clears temporary laser ink immediately.
    if (state == Qt::ApplicationInactive || state == Qt::ApplicationSuspended
        || state == Qt::ApplicationHidden) {
        m_laserTouchActive = false;
        clearLaserOverlay();
    }

    if (state == Qt::ApplicationActive) {
        // App returning to foreground - reset ALL touch state
        // This is critical for Android where Qt's touch tracking gets corrupted
        // after screen lock/unlock or app switching
        cancelZoomWindowTouchGesture();
        m_stylusContactActive = false;
        m_zoomStylusPanActive = false;
        m_zoomStylusPanDragging = false;
        m_zoomPencilTapPending = false;
        m_zoomBoxHandleDragging = false;
        m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
        m_panelTouchZone.clear();
        if (m_touchHandler) {
            m_touchHandler->reset();
        }
        if (m_gesture.isActive()) {
            m_gesture.reset();
            m_gestureTimeoutTimer->stop();
        }
        
        // Start touch cooldown - reject touches briefly to let system stabilize
        m_touchCooldownActive = true;
        m_touchCooldownTimer.start();
    }
}
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void DocumentViewport::enterEvent(QEnterEvent* event)
#else
void DocumentViewport::enterEvent(QEvent* event)
#endif
{
    m_pointerInViewport = true;
    QWidget::enterEvent(event);
}

void DocumentViewport::leaveEvent(QEvent* event)
{
    m_pointerInViewport = false;
    
    // Trigger repaint to hide eraser cursor when pointer leaves viewport
    // Use elliptical region to match circular cursor shape
    // Use toAlignedRect() to properly round floating-point to integer coords
    if (m_currentTool == ToolType::Eraser || m_hardwareEraserActive) {
        const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
        QRectF cursorRectF(m_lastPointerPos.x() - eraserRadius, m_lastPointerPos.y() - eraserRadius,
                           eraserRadius * 2, eraserRadius * 2);
        update(QRegion(cursorRectF.toAlignedRect(), QRegion::Ellipse));
    }
    
    QWidget::leaveEvent(event);
}

bool DocumentViewport::laserTabletPointerEvent(QEvent::Type tabletType,
                                               Qt::MouseButtons buttons,
                                               bool& stylusDown,
                                               PointerEvent::Type& outType)
{
    const bool tipDown = (buttons & Qt::LeftButton) != 0;
    switch (tabletType) {
    case QEvent::TabletPress:
        // v52: a duplicate press while the tip is still down (some drivers
        // emit one after a hover-to-contact transition) must not start a
        // second beam; treat it as an ordinary move.
        if (stylusDown) {
            outType = PointerEvent::Move;
            return true;
        }
        stylusDown = true;
        outType = PointerEvent::Press;
        return true;
    case QEvent::TabletMove:
        if (tipDown) {
            outType = stylusDown ? PointerEvent::Move : PointerEvent::Press;
            stylusDown = true;
            return true;
        }
        if (stylusDown) {
            stylusDown = false;
            outType = PointerEvent::Release;
            return true;
        }
        return false;
    case QEvent::TabletRelease:
        if (!stylusDown) return false;
        stylusDown = false;
        outType = PointerEvent::Release;
        return true;
    default:
        return false;
    }
}

void DocumentViewport::tabletEvent(QTabletEvent* event)
{
    // A mouse press whose release never arrived leaves an armed off-page pan
    // behind, and the mouse-gesture guard further down would then swallow every
    // pen event for the rest of the session. Only a pan that has started
    // dragging holds state worth protecting, so drop stale arming here, before
    // the widget passthrough below needs a truthful m_pointerActive. Limited to
    // presses: hovering has nothing to recover.
    if (event->type() == QEvent::TabletPress && m_pointerActive
        && m_activeSource == PointerEvent::Mouse
        && m_offPagePanArmed && !m_offPagePanDragging) {
        cancelOffPagePan();
    }

    // Stylus events over any of the viewport's child widgets arrive here by
    // propagation. Leave them unhandled so a mouse event is synthesized for
    // that child instead of the pen being treated as a canvas interaction.
    // Accepting one is what once kept the missing-PDF banner pen-unreachable.
    if (!m_pointerActive && pointerOverViewportWidget(SN_EVENT_POS(event))) {
        event->ignore();
        return;
    }

    // Determine event type
    PointerEvent::Type peType;
    switch (event->type()) {
        case QEvent::TabletPress:
            peType = PointerEvent::Press;
            if (m_inlineEditSession.active)
                commitInlineTextEdit();
            else {
                closeTextBoxFormatPopups(true);
                finishTextBoxFormatInteraction(true);
            }
            closeLinkObjectBarPopups(true);
            break;
        case QEvent::TabletMove:
            // A tip lifted while a side button stays held can arrive as a move
            // with LeftButton dropped, rather than as a TabletRelease. Finalize
            // the in-flight stroke so a Hold-mapped eraser/pen does not stay
            // stuck open until the button is released too.
            if (m_pointerActive && m_activeSource == PointerEvent::Stylus
                && !(event->buttons() & Qt::LeftButton)
                && (event->buttons() & (Qt::MiddleButton | Qt::RightButton))) {
                peType = PointerEvent::Release;
                break;
            }
            peType = PointerEvent::Move;
            break;
        case QEvent::TabletRelease:
            peType = PointerEvent::Release;
            break;
        default:
            event->ignore();
            return;
    }

    // Do not let a stylus press preempt a mouse ObjectSelect gesture and erase
    // its initiating-button/effective-mode state.
    if (m_pointerActive && m_activeSource == PointerEvent::Mouse) {
        event->accept();
        return;
    }

    // Side-button-only stylus events must not draw or erase. The side/barrel
    // button arrives as Middle/Right on a QTabletEvent with no LeftButton (the
    // pen tip); MainWindow has already used it to switch the active tool. A
    // real stroke always carries LeftButton in the mask (or as the changed
    // button), so anything else here is the button alone. Without this guard,
    // clicking a side button mapped to Toggle/OneShot would leave a stray dot.
    {
        // A real stroke always carries LeftButton (the pen tip) in the mask or
        // as the changed button; the eraser end is still a tip and reports
        // LeftButton too. Anything with a Middle/Right button but no tip is the
        // side button alone, in whichever field the driver chose to report it.
        const bool hasTipContact = (event->buttons() & Qt::LeftButton)
                                   || event->button() == Qt::LeftButton;
        const bool hasSideButton = (event->buttons() & (Qt::MiddleButton | Qt::RightButton))
                                   || event->button() == Qt::MiddleButton
                                   || event->button() == Qt::RightButton;
        if (!hasTipContact && hasSideButton) {
            event->accept();
            return;
        }
    }
    
    // v50: Laser overlay keeps its own transient stroke state and bypasses
    // m_pointerActive, so the hover synthesis below would turn every pen move
    // into a fresh Press (beginStroke) on iPadOS, leaving only a dot. Handle
    // the laser's tablet sequence explicitly before the hover branch.
    if (m_currentTool == ToolType::Laser) {
        PointerEvent::Type laserType = PointerEvent::Move;
        if (laserTabletPointerEvent(event->type(), event->buttons(),
                                    m_laserStylusDown, laserType)) {
            handlePointerEvent(tabletToPointerEvent(event, laserType));
        }
        event->accept();
        return;
    }

    // ===== Tablet Hover Tracking for Eraser Cursor =====
    // TabletMove events arrive even when the pen is hovering (not pressed).
    // We need to track position for eraser cursor even during hover.
    // handlePointerEvent() returns early if m_pointerActive is false,
    // so we handle hover tracking separately here.
    if (event->type() == QEvent::TabletMove && !m_pointerActive) {
#ifdef Q_OS_ANDROID
        // Pre-warm JNI eraser detection during hover (before first press).
        // FindClass + GetStaticMethodID are expensive (~20-50ms on slow devices);
        // doing it here moves the cost to hover time, not pen-down latency.
        initEraserJni();
#endif
        // Some drivers do not emit a TabletPress when the tip is lowered while a
        // side button is already held: the tip landing instead shows up as a
        // LeftButton appearing in a TabletMove mask. Without this, a Hold-mapped
        // eraser would switch tool on the button press but never start erasing
        // when the tip finally touches. Synthesize the missing press.
        if (event->buttons() & Qt::LeftButton) {
            PointerEvent tipPress = tabletToPointerEvent(event, PointerEvent::Press);
            handlePointerEvent(tipPress);
            event->accept();
            return;
        }

        QPointF newPos = SN_EVENT_POS(event);
        
        // Check if stylus is within widget bounds
        // Unlike mouse, tablet doesn't trigger leaveEvent when stylus moves outside
        m_pointerInViewport = rect().contains(newPos.toPoint());
        
        // Restart hover timer - if no tablet event for 100ms, stylus left
        // This handles the case where stylus hovers to another widget
        // (we stop receiving events, timer fires, cursor hidden)
        if (m_tabletHoverTimer) {
            m_tabletHoverTimer->start();
        }
        
        // Check if eraser tool is active or this is hardware eraser
        bool isEraserHover = (m_currentTool == ToolType::Eraser) ||
                             SN_IS_ERASER_TABLET(event);
        // A hovering stylus has no system cursor; the overlay ring is its only
        // feedback even when the mouse path installed a cursor pixmap.
        m_lastHoverWasStylus = true;
        
        if (isEraserHover) {
            QPointF oldPos = m_lastPointerPos;
            m_lastPointerPos = newPos;
            
            // Trigger repaint for eraser cursor update
            // Use elliptical regions to match circular cursor shape
            // Use toAlignedRect() to properly round floating-point to integer coords
            qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
            QRectF oldRectF(oldPos.x() - eraserRadius, oldPos.y() - eraserRadius,
                            eraserRadius * 2, eraserRadius * 2);
            QRectF newRectF(newPos.x() - eraserRadius, newPos.y() - eraserRadius,
                            eraserRadius * 2, eraserRadius * 2);
            QRegion dirtyRegion(oldRectF.toAlignedRect(), QRegion::Ellipse);
            dirtyRegion += QRegion(newRectF.toAlignedRect(), QRegion::Ellipse);
            update(dirtyRegion);
        }
        
        event->accept();
        return;
    }
    
    PointerEvent pe = tabletToPointerEvent(event, peType);
    handlePointerEvent(pe);
    event->accept();
}

// ===== Coordinate Transforms (Task 1.3.5) =====

QPointF DocumentViewport::viewportToDocument(QPointF viewportPt) const
{
    // Viewport coordinates are in logical (widget) pixels
    // Document coordinates are in our custom unit system
    // 
    // The viewport shows a portion of the document:
    // - panOffset is the top-left corner of the viewport in document coords
    // - zoomLevel scales the document (zoom 2.0 = document appears twice as large)
    //
    // viewportPt = (docPt - panOffset) * zoomLevel
    // So: docPt = viewportPt / zoomLevel + panOffset
    
    return viewportPt / m_zoomLevel + m_panOffset;
}

QPointF DocumentViewport::documentToViewport(QPointF docPt) const
{
    // Inverse of viewportToDocument
    // viewportPt = (docPt - panOffset) * zoomLevel
    
    return (docPt - m_panOffset) * m_zoomLevel;
}

QPointF DocumentViewport::viewportCenterInDocument() const
{
    // Phase O2.4.3: Get center of viewport in document coordinates
    // Used for placing newly inserted objects at the center of the view
    QPointF viewportCenter(width() / 2.0, height() / 2.0);
    return viewportToDocument(viewportCenter);
}

int DocumentViewport::getNextZOrderForAffinity(Page* page, int affinity) const
{
    // Find the maximum zOrder among objects with the same affinity
    // New objects should get maxZOrder + 1 to appear on top
    if (!page) {
        return 0;
    }
    
    int maxZOrder = -1;  // Start below 0 so first object gets zOrder = 0
    for (const auto& obj : page->objects) {
        if (obj && obj->getLayerAffinity() == affinity) {
            maxZOrder = qMax(maxZOrder, obj->zOrder);
        }
    }
    
    return maxZOrder + 1;
}

PageHit DocumentViewport::viewportToPage(QPointF viewportPt) const
{
    // Convert viewport → document → page
    QPointF docPt = viewportToDocument(viewportPt);
    return documentToPage(docPt);
}

QPointF DocumentViewport::pageToViewport(int pageIndex, QPointF pagePt) const
{
    // Convert page → document → viewport
    QPointF docPt = pageToDocument(pageIndex, pagePt);
    return documentToViewport(docPt);
}

QPointF DocumentViewport::pageToDocument(int pageIndex, QPointF pagePt) const
{
    // Page-local coordinates are relative to the page's top-left corner
    // Document coordinates are absolute within the document
    //
    // docPt = pagePosition + pagePt
    
    QPointF pagePos = pagePosition(pageIndex);
    return pagePos + pagePt;
}

PageHit DocumentViewport::documentToPage(QPointF docPt) const
{
    PageHit hit;
    
    // Find which page contains this document point
    int pageIdx = pageAtPoint(docPt);
    if (pageIdx < 0) {
        // Point is not on any page (in the gaps or outside content)
        return hit;  // Invalid hit
    }
    
    // Convert document point to page-local coordinates
    QPointF pagePos = pagePosition(pageIdx);
    
    hit.pageIndex = pageIdx;
    hit.pagePoint = docPt - pagePos;
    
    return hit;
}

// ===== Pan & Zoom Helpers (Task 1.3.4) =====

QPointF DocumentViewport::viewportCenter() const
{
    // Get center of viewport in document coordinates
    qreal viewWidth = width() / m_zoomLevel;
    qreal viewHeight = height() / m_zoomLevel;
    
    return m_panOffset + QPointF(viewWidth / 2, viewHeight / 2);
}

void DocumentViewport::zoomAtPoint(qreal newZoom, QPointF viewportPt)
{
    if (qFuzzyCompare(newZoom, m_zoomLevel)) {
        return;
    }
    
    // Convert viewport point to document coordinates at current zoom
    QPointF docPt = viewportPt / m_zoomLevel + m_panOffset;
    
    // Set new zoom
    qreal oldZoom = m_zoomLevel;
    m_zoomLevel = qBound(MIN_ZOOM, newZoom, MAX_ZOOM);
    
    // Calculate new pan offset to keep docPt at the same viewport position
    // viewportPt = (docPt - m_panOffset) * m_zoomLevel
    // m_panOffset = docPt - viewportPt / m_zoomLevel
    m_panOffset = docPt - viewportPt / m_zoomLevel;
    
    clampPanOffset();
    updateCurrentPageIndex();
    
    // Check if auto-layout should switch modes (zoom level changed)
    checkAutoLayout();
    
    if (!qFuzzyCompare(oldZoom, m_zoomLevel)) {
        emit zoomChanged(m_zoomLevel);
    }
    emit panChanged(m_panOffset);
    emitScrollFractions();
    
    update();
}

// ===== Deferred Zoom Gesture (Task 2.3 - Zoom Optimization) =====

void DocumentViewport::beginZoomGesture(QPointF centerPoint)
{
    if (m_gesture.isActive()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "[DocumentViewport] beginZoomGesture BLOCKED - already active!"
                 << "activeType:" << m_gesture.activeType;
#endif
        return;  // Already in gesture
    }

    // v43: full-render zoom. Do NOT capture a viewport snapshot: every zoom
    // step goes through setZoomLevel()/setPanOffset() and re-composites the
    // visible pages, so PDF and ink stay live during a pinch (the same fix v40
    // applied to drag-panning). updateZoomGesture()/endZoomGesture() become
    // direct/finalize-only in this mode. Kept switchable for A/B benchmarks.
    if (s_zoomUsesFullRender) {
        m_zoomGestureActive = true;
        return;
    }
    
    // Safety check: don't start gesture if widget is not in a valid state
    if (!isVisible() || !isEnabled()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "[DocumentViewport] beginZoomGesture BLOCKED - widget not visible/enabled";
#endif
        return;
    }
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[DocumentViewport] beginZoomGesture STARTED";
#endif
    m_gesture.activeType = ViewportGestureState::Zoom;
    m_gesture.startZoom = m_zoomLevel;
    m_gesture.targetZoom = m_zoomLevel;
    m_gesture.zoomCenter = centerPoint;
    m_gesture.startPan = m_panOffset;
    m_gesture.targetPan = m_panOffset;
    
    // Track initial centroid for pan calculation during zoom gesture
    // This enables simultaneous pan+zoom (gallery-style 2-finger gestures)
    m_gesture.initialCentroid = centerPoint;
    m_gesture.initialCentroidSet = true;
    
    // Capture current viewport as cached frame for fast scaling
    m_gesture.cachedFrame = grabOpaqueViewport();
    // Store device pixel ratio for correct scaling on high-DPI displays
    m_gesture.frameDevicePixelRatio = m_gesture.cachedFrame.devicePixelRatio();
    
    // Grab keyboard focus to receive keyReleaseEvent when modifier is released
    setFocus(Qt::OtherFocusReason);
    
    // Start timeout timer (fallback for gesture end detection)
    m_gestureTimeoutTimer->start(GESTURE_TIMEOUT_MS);
}

void DocumentViewport::updateZoomGesture(qreal scaleFactor, QPointF centerPoint)
{
    // Auto-begin gesture if not already active
    if (!m_gesture.isActive()) {
        beginZoomGesture(centerPoint);
    }

    // v43: apply the scale straight to the real zoom level. The document
    // point under the pinch centre stays fixed (same correction endZoomGesture
    // used on release), so the gesture keeps its gallery-style feel while
    // every frame paints the real PDF/ink instead of a scaled snapshot.
    if (s_zoomUsesFullRender) {
        m_zoomGestureActive = true;
        const qreal minZ = (m_document && m_document->isEdgeless())
            ? minZoomForEdgeless() : MIN_ZOOM;
        const qreal newZoom = qBound(minZ, m_zoomLevel * scaleFactor, MAX_ZOOM);
        if (!qFuzzyCompare(newZoom, m_zoomLevel)) {
            const QPointF docPtAtCenter =
                centerPoint / m_zoomLevel + m_panOffset;
            setZoomLevel(newZoom);
            setPanOffset(docPtAtCenter - centerPoint / newZoom);
            // setPanOffset() calls onScrollActivity(), which sets m_scrollActive
            // (unconditionally on Qt6). renderPage() then becomes cache-only
            // while setZoomLevel() invalidates the PDF cache on every DPI
            // change -> blank PDFs until release (the "lazy loading" report).
            // Clear the scroll gate so each zoom frame paints live PDF content
            // at the current DPI; onScrollSettled() still fires from the timer.
            m_scrollActive = false;
        }
        return;
    }
    
#ifdef SPEEDYNOTE_DEBUG
    static int updateCount = 0;
    updateCount++;
    if (updateCount % 10 == 1) {  // Log every 10th update to avoid spam
        qDebug() << "[DocumentViewport] updateZoomGesture"
                 << "scale:" << scaleFactor
                 << "targetZoom:" << m_gesture.targetZoom * scaleFactor;
    }
#endif
    
    // Accumulate zoom (multiplicative for smooth feel)
    m_gesture.targetZoom *= scaleFactor;
    m_gesture.targetZoom = qBound(MIN_ZOOM, m_gesture.targetZoom, MAX_ZOOM);
    m_gesture.zoomCenter = centerPoint;
    
    // Calculate pan from centroid movement (for gallery-style 2-finger gestures)
    // The centroid movement in viewport pixels needs to be converted to document coords
    // using the START zoom level (since we're transforming the cached frame)
    if (m_gesture.initialCentroidSet) {
        QPointF centroidDelta = centerPoint - m_gesture.initialCentroid;
        // Convert viewport pixels to document coords (at start zoom level)
        // Negate because moving finger right should pan view left (reveal content on right)
        m_gesture.targetPan = m_gesture.startPan - centroidDelta / m_gesture.startZoom;
    }
    
    // Restart timeout timer (each event resets the timeout)
    m_gestureTimeoutTimer->start(GESTURE_TIMEOUT_MS);
    
    // Trigger repaint (will use fast cached frame scaling)
    update();
}

void DocumentViewport::endZoomGesture()
{
    // v43: full-render zoom kept no gesture state; every step already landed
    // in the real zoom/pan through setZoomLevel()/setPanOffset(). Only the
    // settle-time housekeeping is done here (preload + auto-layout).
    if (s_zoomUsesFullRender) {
        if (m_zoomGestureActive) {
            m_zoomGestureActive = false;
            // Drop the gesture ink snapshot: the repaint below re-renders
            // strokes and objects crisp at the final zoom.
            clearGestureContentSnapshots();
            // Upgrade from the quantized gesture DPI to the settled full DPI.
            // Do NOT clear the cache: the low-DPI frame remains as a fallback
            // until the crisp frame is ready, so the PDF never blinks blank.
            m_scrollActive = false;
            pruneStalePdfCacheDpi(effectivePdfDpi());
            update();
        }
        updatePdfCacheCapacity();
        preloadPdfCache();
        checkAutoLayout();
        return;
    }

    if (m_gesture.activeType != ViewportGestureState::Zoom) {
        return;  // Not in zoom gesture
    }
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[DocumentViewport] endZoomGesture"
             << "finalZoom:" << m_gesture.targetZoom;
#endif
    
    // Stop timeout timer
    m_gestureTimeoutTimer->stop();
    
    // Get final zoom level with mode-specific min zoom
    qreal minZ = (m_document && m_document->isEdgeless()) 
                 ? minZoomForEdgeless() 
                 : MIN_ZOOM;
    qreal finalZoom = qBound(minZ, m_gesture.targetZoom, MAX_ZOOM);
    
    // Calculate new pan offset combining:
    // 1. Zoom center correction (keep center point fixed during zoom)
    // 2. Centroid movement pan (gallery-style 2-finger gesture)
    QPointF center = m_gesture.zoomCenter;
    QPointF docPtAtCenter = center / m_gesture.startZoom + m_gesture.startPan;
    QPointF zoomCorrectedPan = docPtAtCenter - center / finalZoom;
    
    // Add the centroid-based pan offset
    // targetPan already contains startPan + centroid delta, so we need to add
    // just the delta on top of the zoom-corrected pan
    QPointF centroidPanDelta = m_gesture.targetPan - m_gesture.startPan;
    QPointF newPan = zoomCorrectedPan + centroidPanDelta;
    
    // Clear gesture state BEFORE applying zoom (to avoid recursion in paintEvent)
    m_gesture.reset();
    
    // Apply final zoom and pan
    m_zoomLevel = finalZoom;
    m_panOffset = newPan;
    
    // Invalidate PDF cache (DPI changed)
    invalidatePdfCache();
    
    // Clamp and emit signals
    clampPanOffset();
    updateCurrentPageIndex();
    
    emit zoomChanged(m_zoomLevel);
    emit panChanged(m_panOffset);
    emitScrollFractions();
    
    // Trigger full re-render at new DPI
    update();
    
    // Check if auto-layout should switch modes (zoom level changed)
    checkAutoLayout();
    
    // Update PDF cache capacity (visible pages may have changed)
    updatePdfCacheCapacity();
    
    // Preload PDF cache for new zoom level
    preloadPdfCache();
}

void DocumentViewport::beginPanGesture()
{
    if (m_gesture.isActive()) {
        return;  // Already in gesture
    }

    // v40 experiment: full-render pan. Do NOT enter the cached-frame gesture
    // state at all. updatePanGesture()/endPanGesture() then apply each delta
    // through setPanOffset() (the same normal path wheel scrolling uses), so
    // every drag frame re-composites the visible pages and newly revealed PDF
    // pages are painted live. This is intentionally the "no shortcut" path so
    // its FPS can be measured against the legacy fast path via the perf HUD.
    // Zoom has its own matching switch (s_zoomUsesFullRender, v43).
    if (s_panUsesFullRender) {
        return;
    }

    // Safety check: don't start gesture if widget is not in a valid state
    if (!isVisible() || !isEnabled()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "[DocumentViewport] beginPanGesture BLOCKED - widget not visible/enabled";
#endif
        return;
    }
    
    m_gesture.activeType = ViewportGestureState::Pan;
    m_gesture.startZoom = m_zoomLevel;
    m_gesture.targetZoom = m_zoomLevel;
    m_gesture.startPan = m_panOffset;
    m_gesture.targetPan = m_panOffset;
    
    // Capture current viewport as cached frame for fast shifting
    m_gesture.cachedFrame = grabOpaqueViewport();
    // Store device pixel ratio for correct positioning on high-DPI displays
    m_gesture.frameDevicePixelRatio = m_gesture.cachedFrame.devicePixelRatio();
    
    // Grab keyboard focus to receive keyReleaseEvent when modifier is released
    setFocus(Qt::OtherFocusReason);
    
    // Start timeout timer (fallback for gesture end detection)
    m_gestureTimeoutTimer->start(GESTURE_TIMEOUT_MS);
}

void DocumentViewport::updatePanGesture(QPointF panDelta)
{
    // v40 experiment: full-render pan. Apply the delta to the real pan offset
    // immediately and let paintEvent take the normal re-composite path. This is
    // the same setPanOffset() entry point wheel scrolling uses (clamp, page
    // index update, signals, scroll-settle preload), so drag and scroll behave
    // identically. No cached frame, no gesture state, no deferred render.
    if (s_panUsesFullRender) {
        setPanOffset(m_panOffset + panDelta);
        return;
    }

    // Auto-begin gesture if not already active
    if (!m_gesture.isActive()) {
        beginPanGesture();
    }
    
    // Accumulate pan offset (additive)
    m_gesture.targetPan += panDelta;
    
    // Note: We don't clamp targetPan here - let endPanGesture handle clamping
    // This allows the visual feedback to show unclamped pan during the gesture
    
    // Restart timeout timer (each event resets the timeout)
    m_gestureTimeoutTimer->start(GESTURE_TIMEOUT_MS);
    
    // Trigger repaint (will use fast cached frame shifting)
    update();
}

void DocumentViewport::endPanGesture()
{
    // v40 full-render pan never entered the gesture state (each delta went
    // through setPanOffset), so there is nothing to finalize here. The scroll
    // settle timer already scheduled PDF/stroke preload for the final position.
    if (s_panUsesFullRender) {
        return;
    }

    if (m_gesture.activeType != ViewportGestureState::Pan) {
        return;  // Not in pan gesture
    }
    
    // Stop timeout timer
    m_gestureTimeoutTimer->stop();
    
    // Get final pan offset
    QPointF finalPan = m_gesture.targetPan;
    
    // Clear gesture state BEFORE applying pan (to avoid recursion in paintEvent)
    m_gesture.reset();
    
    // Apply final pan
    m_panOffset = finalPan;
    
    // Clamp and emit signals
    clampPanOffset();
    updateCurrentPageIndex();
    
    emit panChanged(m_panOffset);
    emitScrollFractions();
    
    // Trigger full re-render
    update();
    
    // Update PDF cache capacity (visible pages may have changed)
    updatePdfCacheCapacity();
    
    // Preload PDF cache for new viewport position
    preloadPdfCache();
    
    // Evict distant tiles if in edgeless mode
    if (m_document && m_document->isEdgeless()) {
        evictDistantTiles();
    }
}

void DocumentViewport::onGestureTimeout()
{
    // Timeout reached - end the active gesture
    if (m_gesture.activeType == ViewportGestureState::Zoom) {
        endZoomGesture();  // This now calls checkAutoLayout() internally
    } else if (m_gesture.activeType == ViewportGestureState::Pan) {
        endPanGesture();   // No checkAutoLayout() needed - zoom unchanged
    }
}

// ===== Touch Gesture Mode (Task TG.1) =====

void DocumentViewport::setTouchGestureMode(TouchGestureMode mode)
{
    if (m_touchHandler) {
        m_touchHandler->setMode(mode);
    }
}

TouchGestureMode DocumentViewport::touchGestureMode() const
{
    if (m_touchHandler) {
        return m_touchHandler->mode();
    }
    return TouchGestureMode::Disabled;
}

// ============================================================================
// Trackpad pinch: turning QNativeGestureEvent::value() into a scale factor
// ============================================================================
// value() for Qt::ZoomNativeGesture is not defined consistently across
// platforms, so it has to be interpreted rather than trusted. Cocoa reports an
// incremental *delta* (0.02 meaning "zoom in by 2%"), which is what Qt
// documents. Qt's HarmonyOS QPA reports the *ratio* between consecutive scales
// instead (1.02 for the same gesture), and its BeginNativeGesture carries 1.0.
//
// Reading a ratio as a delta is not merely inaccurate, it is destructive:
// 1.0 + 1.045 multiplies the zoom by more than two on every event, so a pinch
// reaches MAX_ZOOM within a few ticks, and a pinch the other way (ratio 0.96,
// read as factor 1.96) also zooms *in*, leaving no way back. That was the
// HarmonyOS symptom exactly.
//
// Sniffing the value beats an #ifdef because Qt is actively changing this: the
// 6.12.0 beta ships the ratio, while qtbase dev already subtracts 1.0 to
// produce a delta, so this code has to survive both. The two forms are easy to
// separate because they cluster around different numbers -- deltas near 0,
// ratios near 1 -- and no trackpad tick halves or doubles the scale at these
// event rates, so 0.5 divides them with room to spare.
static qreal zoomScaleFactorFromNativeGestureValue(qreal value)
{
    const qreal factor = (value > 0.5) ? value : 1.0 + value;

    // Defence in depth against a future semantic change: whichever reading is
    // right, one event may not zoom by more than 2x. Turns any later surprise
    // into a slow drift instead of an instant jump to a zoom limit.
    return qBound(0.5, factor, 2.0);
}

bool DocumentViewport::event(QEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // A cursor pixmap is rasterised for one DPR; rebuild it when the window
    // moves to a screen with a different scale.
    if (event->type() == QEvent::DevicePixelRatioChange
        && m_currentTool == ToolType::Eraser) {
        updateEraserCursor();
    }
#endif
    // ===== Tablet Proximity Events =====
    // These are sent when the stylus enters or leaves the detection range of the tablet.
    // Used to hide eraser cursor when pen is lifted away from the tablet surface.
    if (event->type() == QEvent::TabletEnterProximity) {
        m_pointerInViewport = true;
        return true;
    }
    
    if (event->type() == QEvent::TabletLeaveProximity) {
        m_pointerInViewport = false;
        
        // Stop hover timer - no need to wait for timeout, we know stylus left
        if (m_tabletHoverTimer) {
            m_tabletHoverTimer->stop();
        }
        
        // Trigger repaint to hide eraser cursor when pen leaves proximity
        // Use elliptical region to match circular cursor shape
        // Use toAlignedRect() to properly round floating-point to integer coords
        if (m_currentTool == ToolType::Eraser || m_hardwareEraserActive) {
            const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
            QRectF cursorRectF(m_lastPointerPos.x() - eraserRadius, m_lastPointerPos.y() - eraserRadius,
                               eraserRadius * 2, eraserRadius * 2);
            update(QRegion(cursorRectF.toAlignedRect(), QRegion::Ellipse));
        }
        return true;
    }
    
    // Forward touch events to handler
    if (event->type() == QEvent::TouchBegin ||
        event->type() == QEvent::TouchUpdate ||
        event->type() == QEvent::TouchEnd ||
        event->type() == QEvent::TouchCancel) {
        
        QTouchEvent* touchEvent = static_cast<QTouchEvent*>(event);
        
        // Skip touchpad events — only handle real touchscreen input.
        // On macOS, trackpad gestures are delivered as both raw QTouchEvents AND
        // synthesized QWheelEvent (for scroll) / QNativeGestureEvent (for pinch).
        // Intercepting the raw touch events here would conflict with the OS-level
        // gesture processing.  Letting them fall through keeps 2-finger scroll
        // working normally, while pinch-to-zoom is handled via NativeGesture below.
        if (touchEvent->device() &&
            touchEvent->device()->type() == SN_TOUCHPAD_DEVICE_TYPE) {
            return QWidget::event(event);
        }
        
        // Touch cooldown: reject all touch events briefly after becoming visible
        // This prevents crashes from stale touch state after sleep/wake on Android
        if (m_touchCooldownActive) {
            if (m_touchCooldownTimer.elapsed() < TOUCH_COOLDOWN_MS) {
#ifdef SPEEDYNOTE_DEBUG
                qDebug() << "[DocumentViewport] Touch event rejected - cooldown active"
                         << "elapsed:" << m_touchCooldownTimer.elapsed() << "ms";
#endif
                event->accept();  // Accept but ignore
                return true;
            } else {
                // Cooldown expired
                m_touchCooldownActive = false;
#ifdef SPEEDYNOTE_DEBUG
                qDebug() << "[DocumentViewport] Touch cooldown ended";
#endif
            }
        }
        
        // Check if the touch started on a child widget (a format bar, the
        // inline editor, the add-page button). If so, let Qt's normal event
        // propagation handle it instead of intercepting.
        // Only TouchBegin can be routed by hit test, so the decision is latched
        // for the rest of the sequence: otherwise the gesture handler claims the
        // TouchUpdate and TouchEnd, and a finger that drifts while pressing a
        // floating button pans the canvas out from under it.
        if (event->type() == QEvent::TouchBegin) {
            m_touchSequenceOnChild = false;
            if (!SN_TOUCH_POINTS(touchEvent).isEmpty()) {
                QPointF touchPos = SN_TP_POS(SN_TOUCH_POINTS(touchEvent).first());
                QWidget* childWidget = childAt(touchPos.toPoint());

                // If touch is on a child widget (not directly on DocumentViewport),
                // let Qt handle normal event propagation to the child
                if (childWidget && childWidget != this) {
                    // Don't intercept - let the event propagate to child widgets
                    // so their buttons and fields receive touch input
                    m_touchSequenceOnChild = true;
                    return QWidget::event(event);
                }
            }
        } else if (m_touchSequenceOnChild) {
            if (event->type() == QEvent::TouchEnd
                || event->type() == QEvent::TouchCancel) {
                m_touchSequenceOnChild = false;
            }
            // Left unaccepted on purpose: that is what keeps Qt synthesizing
            // mouse events for the child, which is how a finger reaches a
            // widget that only handles mouse input.
            return QWidget::event(event);
        }

        // v56: while the Zoom Window is open the viewport's Zoom Window touch
        // state machine owns every finger touch on the page: inside the box
        // one finger moves it, on a handle it resizes it, outside the box it
        // pans the page (with inertia), a second finger switches to page
        // pinch-zoom, and three fingers cancel back to a clean state. The
        // old TouchGestureHandler hand-off is gone, so two-finger zoom works
        // again and no flag can stick between gestures.
        if (isZoomWindowVisible()
            && touchGestureMode() != TouchGestureMode::Disabled
            && !m_touchSequenceOnChild) {
            // v59: Qt's stale touch-target map can deliver a panel touch
            // here (e.g. a stale page target overrides the hit test). Route
            // those back to the panel instead of panning the page.
            if (shouldRouteZoomTouchToPanel(touchEvent)) {
                if (event->type() == QEvent::TouchCancel)
                    cancelZoomWindowTouchGesture();
                if (m_zoomWindowPanel) {
                    const QPointF offset(m_zoomWindowPanel->mapFrom(this, QPoint(0, 0)));
                    m_zoomWindowPanel->handleTouchFromViewport(touchEvent, offset);
                }
                event->accept();
                return true;
            }
            handleZoomWindowTouch(touchEvent);
            event->accept();
            return true;
        }
        if (!isZoomWindowVisible())
            m_panelTouchZone.clear();

#if !defined(Q_OS_IOS)
        // Laser pointer: a single finger paints temporary ink on non-iOS
        // devices; two or more fingers keep the normal pan/zoom gesture.
        // v52: on iPadOS a finger always pans/zooms so the laser behaves like
        // every other pen tool (Apple Pencil only), and the touch handler
        // receives the sequence directly.
        if (m_currentTool == ToolType::Laser
            && touchEvent->device()
            && touchEvent->device()->type() != SN_TOUCHPAD_DEVICE_TYPE) {
            const int pointCount = SN_TOUCH_POINTS(touchEvent).size();
            if (pointCount <= 1) {
                ensureLaserOverlay();
                const QPointF pos = SN_TOUCH_POINTS(touchEvent).isEmpty()
                    ? m_lastPointerPos
                    : SN_TP_POS(SN_TOUCH_POINTS(touchEvent).first());
                if (event->type() == QEvent::TouchBegin) {
                    m_laserTouchActive = true;
                    // Re-apply latest laser prefs before starting the stroke.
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
                return true;
            }
            // A pinch started while a laser stroke was in flight: end the
            // stroke and hand the multi-touch sequence to the gesture handler.
            if (m_laserTouchActive) {
                m_laserOverlay->endStroke();
                m_laserTouchActive = false;
            }
        }

#endif // !Q_OS_IOS

        if (m_touchHandler && m_touchHandler->handleTouchEvent(touchEvent)) {
            return true;
        }
    }
    
    // Handle native gesture events (trackpad pinch-to-zoom on macOS and
    // HarmonyOS). Both deliver pinch as QNativeGestureEvent with
    // Qt::ZoomNativeGesture, bypassing the touch handler entirely.
    // This works regardless of the TouchGestureMode setting, so trackpad
    // pinch-to-zoom is always available.
    if (event->type() == QEvent::NativeGesture) {
        auto* nge = static_cast<QNativeGestureEvent*>(event);
        
        if (nge->gestureType() == Qt::ZoomNativeGesture) {
            qreal scaleFactor = zoomScaleFactorFromNativeGestureValue(nge->value());
            if (!qFuzzyCompare(scaleFactor, 1.0)) {
                updateZoomGesture(scaleFactor, SN_NGE_POS(nge));
            }
            event->accept();
            return true;
        }
        
        if (nge->gestureType() == Qt::EndNativeGesture) {
            // Full-render zoom holds no gesture state; endZoomGesture() does
            // settle-time housekeeping (cache capacity/preload/auto-layout).
            if (s_zoomUsesFullRender
                || m_gesture.activeType == ViewportGestureState::Zoom) {
                endZoomGesture();
            }
            event->accept();
            return true;
        }
    }
    
    return QWidget::event(event);
}
