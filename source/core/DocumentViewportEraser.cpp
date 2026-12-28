// ============================================================================
// DocumentViewport - Eraser Tool
// ============================================================================
// Eraser hit-testing, partial stroke cuts, eraser lasso, gesture snapshots and undo grouping.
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


// ===== Eraser Tool (Task 2.4) =====

QRectF DocumentViewport::docRectToViewportRect(const QRectF& docRect, qreal padPx) const
{
    const QRectF vpRect = QRectF(documentToViewport(docRect.topLeft()),
                                 documentToViewport(docRect.bottomRight())).normalized()
                              .adjusted(-padPx, -padPx, padPx, padPx);
    // Intersect with the widget so a huge rect does not make update() walk an
    // area far larger than anything that can be on screen.
    return vpRect.intersected(QRectF(rect()));
}

QRectF DocumentViewport::removedStrokeViewportRect(const VectorStroke& stroke, int pageIndex) const
{
    // Strokes are stored page-local; shift to document space first. Use the
    // tight ink bounds instead of the loose culling box so the repaint region
    // only covers pixels the stroke could actually have touched.
    return docRectToViewportRect(gpuStrokeInkBounds(stroke, m_zoomLevel, devicePixelRatioF())
                                     .translated(pagePosition(pageIndex)));
}

void DocumentViewport::eraseAt(const PointerEvent& pe)
{
    if (!m_document) return;
    
    // Partial mode only removes the stretch the disc covered; it has to run
    // before the whole-stroke paths below, which delete strokes outright.
    if (m_eraserMode == EraserMode::Partial) {
        erasePartialAt(pe);
        return;
    }
    
    // Branch for edgeless mode (Phase E4)
    if (m_document->isEdgeless()) {
        eraseAtEdgeless(pe.viewportPos);
        return;
    }
    
    // Paged mode: require valid page hit
    if (!pe.pageHit.valid()) return;
    
    Page* page = m_document->page(pe.pageHit.pageIndex);
    if (!page) return;
    
    VectorLayer* layer = page->activeLayer();
    if (!layer || layer->locked) return;
    
    const qreal radius = eraserRadiusDocUnits();
    
    // Hit test the disc at the current position plus, when the eraser has
    // moved since the previous sample, the capsule swept along the way. The
    // capsule keeps a fast swipe from jumping over strokes it visibly crossed.
    QVector<QString> hitIds = layer->strokesAtPoint(pe.pageHit.pagePoint, radius);
    if (m_eraserSweepValid) {
        // Only sweep within one page: a previous sample taken over a different
        // page (or over empty space) maps to unrelated page-local coordinates,
        // and a capsule to it would erase strokes the eraser never crossed.
        const QPointF prevViewportDoc = m_eraserSweepFrom;
        const QPointF prevDoc = prevViewportDoc - pagePosition(pe.pageHit.pageIndex);
        const bool samePage = pageAtPoint(prevViewportDoc) == pe.pageHit.pageIndex;
        if (samePage && prevDoc != pe.pageHit.pagePoint) {
            for (const QString& id : layer->strokesInEraserSweep(prevDoc, pe.pageHit.pagePoint, radius)) {
                if (!hitIds.contains(id)) {
                    hitIds.append(id);
                }
            }
        }
    }
    
    if (hitIds.isEmpty()) return;
    
    // Collect strokes for undo before removing
    // Use a set for O(1) lookup instead of O(n) per ID
    QSet<QString> hitIdSet(hitIds.begin(), hitIds.end());
    QVector<VectorStroke> removedStrokes;
    removedStrokes.reserve(hitIds.size());
    
    for (const VectorStroke& s : layer->strokes()) {
        if (hitIdSet.contains(s.id)) {
            removedStrokes.append(s);
            if (removedStrokes.size() == hitIds.size()) {
                break;  // Found all strokes, no need to continue
            }
        }
    }
    
    // Remove strokes
    const quint64 previousRevision = page->contentRevision;
    for (const QString& id : hitIds) {
        layer->removeStroke(id);
    }
    
    // Stroke cache is incrementally patched by removeStroke()
    
    // Mark page dirty for lazy save (BUG FIX: was missing). Report the erased
    // strokes' actual ink bounds so GPU tiles re-render only the regions whose
    // ink disappeared; cached tiles covering the ink are patched in place.
    if (!removedStrokes.isEmpty()) {
        QRectF eraseInk;
        for (const VectorStroke& removed : removedStrokes) {
            const QRectF ink = gpuStrokeInkBounds(removed, m_zoomLevel, devicePixelRatioF());
            if (ink.isEmpty()) {
                continue;
            }
            eraseInk = eraseInk.isNull() ? ink : eraseInk.united(ink);
        }
        if (eraseInk.isEmpty()) {
            m_document->markPageDirty(pe.pageHit.pageIndex);
        } else {
            const QVector<QString> patchedTiles = patchGpuTilesWithPageContent(
                page, pe.pageHit.pageIndex, eraseInk, previousRevision);
            m_document->markPageDirtyRect(pe.pageHit.pageIndex, eraseInk);
            publishGpuTilePatches(page, pe.pageHit.pageIndex, eraseInk, patchedTiles);
        }
    }
    
    // Push undo action
    if (!removedStrokes.isEmpty()) {
        recordEraserRemoval(pe.pageHit.pageIndex, removedStrokes, page->activeLayerIndex);
    }
    
    emit documentModified();
    
    // ========== Dirty Region Update for Eraser ==========
    // Repaint the eraser circle AND the bounds of every stroke that was just
    // removed. Requesting only the circle left the removed stroke's ink outside
    // it on screen: the layer had already dropped the stroke, but those pixels
    // were never asked to repaint, so a flick (or the release repaint) appeared
    // to erase the rest of the stroke all at once. Erasing is immediate - the
    // repaint region has to say so.
    const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
    const QPointF vpPos = pe.viewportPos;
    QRegion dirtyRegion(QRegion(QRectF(vpPos.x() - eraserRadius, vpPos.y() - eraserRadius,
                                      eraserRadius * 2, eraserRadius * 2)
                                    .toAlignedRect(),
                                QRegion::Ellipse));
    for (const VectorStroke& removed : removedStrokes) {
        dirtyRegion += removedStrokeViewportRect(removed, pe.pageHit.pageIndex).toAlignedRect();
    }
    update(dirtyRegion);
}

void DocumentViewport::erasePartialAt(const PointerEvent& pe)
{
    // ========== PARTIAL ERASER ==========
    // Look up the same candidate strokes whole-stroke mode would find, then
    // subtract the swept capsule from each instead of deleting it whole.
    if (!m_document) return;

    // The undo entry is a diff against a pre-cut snapshot, so a gesture must be
    // open. Pointer press normally opened one; a direct call gets one scoped to
    // this call so it still yields exactly one undo entry.
    struct GestureScope {
        DocumentViewport* viewport;
        bool owns;
        ~GestureScope() { if (owns) viewport->commitEraserGesture(); }
    } gestureScope{this, !m_eraserGestureActive};
    if (gestureScope.owns) {
        beginEraserGesture();
    }
    
    const qreal radius = eraserRadiusDocUnits();
    const bool edgeless = m_document->isEdgeless();

    // Everything below is in document space; each target converts to its own
    // container-local coordinates.
    int pageIndex = -1;
    QPointF docPt;          // Current sample
    QPointF sweepFromDoc;   // Previous sample
    bool haveSweep = false;

    if (edgeless) {
        docPt = viewportToDocument(pe.viewportPos);
        if (m_eraserSweepValid) {
            sweepFromDoc = m_eraserSweepFrom;
            haveSweep = (sweepFromDoc != docPt);
        }
    } else {
        if (!pe.pageHit.valid()) return;
        pageIndex = pe.pageHit.pageIndex;
        docPt = pe.pageHit.pagePoint + pagePosition(pageIndex);
        // Same containment guard as whole-stroke mode: a previous sample taken
        // on another page maps to unrelated page-local coordinates.
        if (m_eraserSweepValid && pageAtPoint(m_eraserSweepFrom) == pageIndex) {
            sweepFromDoc = m_eraserSweepFrom;
            haveSweep = (sweepFromDoc != docPt);
        }
    }
    if (!haveSweep) {
        sweepFromDoc = docPt;
    }

    const QRectF swept = QRectF(sweepFromDoc, docPt).normalized()
                             .adjusted(-radius, -radius, radius, radius);
    const QVector<EraserTarget> targets = resolveEraserTargets(swept, pageIndex);

    QVector<QRectF> dirtyDocRects;      ///< Per-stroke changed regions, document coords
    QVector<EraserTarget> cutTargets;

    Page* pagedPatchPage = nullptr;
    quint64 previousRevision = 0;
    if (!edgeless && pageIndex >= 0) {
        pagedPatchPage = m_document->page(pageIndex);
        if (pagedPatchPage) {
            previousRevision = pagedPatchPage->contentRevision;
        }
    }

    for (const EraserTarget& target : targets) {
        VectorLayer* layer = target.container->layer(target.layerIndex);
        if (!layer || layer->locked || layer->isEmpty()) continue;

        const QPointF localPt = docPt - target.localToDoc;
        const QPointF localFrom = sweepFromDoc - target.localToDoc;

        // Capture the layer's pre-gesture contents before the first cut. The
        // commit step diffs against this, because successive moves keep cutting
        // the fragments the previous move produced.
        if (m_eraserGestureActive) {
            snapshotLayerForEraserGesture(target.container, target.layerIndex,
                                          target.pageIndex, target.tile, target.edgeless);
        }

        // Collect first: cutting mutates the list being iterated.
        QVector<QString> candidates;
        for (const VectorStroke& stroke : layer->strokes()) {
            const bool touched = haveSweep
                ? stroke.intersectsEraserSweep(localFrom, localPt, radius)
                : stroke.containsPoint(localPt, radius);
            if (touched) {
                candidates.append(stroke.id);
            }
        }
        if (candidates.isEmpty()) continue;

        const int cut = cutStrokesInTarget(target, candidates,
            [&](const VectorStroke& stroke, QRectF* changed) {
                return stroke.subtractEraserSweep(localFrom, localPt, radius, changed);
            }, &dirtyDocRects);
        if (cut > 0) {
            cutTargets.append(target);
        }
    }

    if (cutTargets.isEmpty()) {
        return;
    }

    QRectF pagedDirtyLocal;
    if (!m_document->isEdgeless() && pageIndex >= 0) {
        const QPointF origin = pagePosition(pageIndex);
        for (const QRectF& docRect : dirtyDocRects) {
            const QRectF local = docRect.translated(-origin).adjusted(-2.0, -2.0, 2.0, 2.0);
            pagedDirtyLocal = pagedDirtyLocal.isNull()
                ? local : pagedDirtyLocal.united(local);
        }
    }
    QVector<QString> patchedTiles;
    if (pagedPatchPage && !pagedDirtyLocal.isEmpty()) {
        patchedTiles = patchGpuTilesWithPageContent(pagedPatchPage, pageIndex,
                                                    pagedDirtyLocal,
                                                    previousRevision);
    }
    finishEraserCuts(cutTargets, pagedDirtyLocal.isNull() ? nullptr : &pagedDirtyLocal);
    if (pagedPatchPage) {
        publishGpuTilePatches(pagedPatchPage, pageIndex, pagedDirtyLocal, patchedTiles);
    }
    // One undo entry per pass comes from the snapshot diff in
    // commitEraserGesture(); recording each move here would bury the history
    // (and, because the cuts chain, restore a half-cut state).
    m_eraserGesturePartial = true;
    emit strokesChanged();
    emit documentModified();

    // Repaint the cursor plus every region that changed.
    const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
    QRegion dirtyRegion(QRectF(pe.viewportPos.x() - eraserRadius,
                              pe.viewportPos.y() - eraserRadius,
                              eraserRadius * 2, eraserRadius * 2).toAlignedRect(),
                        QRegion::Ellipse);
    for (const QRectF& docRect : dirtyDocRects) {
        // Grown by a pixel or two: antialiased edges bleed past the geometry.
        dirtyRegion += docRectToViewportRect(docRect, 2.0).toAlignedRect();
    }
    update(dirtyRegion);
}

QVector<DocumentViewport::EraserTarget>
DocumentViewport::resolveEraserTargets(const QRectF& docRegion, int pageIndex) const
{
    QVector<EraserTarget> targets;
    if (!m_document) {
        return targets;
    }

    if (m_document->isEdgeless()) {
        const QRectF region = docRegion.adjusted(-EDGELESS_STROKE_MARGIN, -EDGELESS_STROKE_MARGIN,
                                                 EDGELESS_STROKE_MARGIN, EDGELESS_STROKE_MARGIN);
        for (const Document::TileCoord& coord : m_document->tilesInRect(region)) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || m_edgelessActiveLayerIndex < 0
                || m_edgelessActiveLayerIndex >= tile->layerCount()) {
                continue;
            }
            EraserTarget target;
            target.container = tile;
            target.tile = coord;
            target.edgeless = true;
            target.layerIndex = m_edgelessActiveLayerIndex;
            target.localToDoc = QPointF(coord.first * Document::EDGELESS_TILE_SIZE,
                                        coord.second * Document::EDGELESS_TILE_SIZE);
            targets.append(target);
        }
        return targets;
    }

    Page* page = (pageIndex >= 0 && pageIndex < m_document->pageCount())
        ? m_document->page(pageIndex) : nullptr;
    if (!page || page->activeLayerIndex < 0 || page->activeLayerIndex >= page->layerCount()) {
        return targets;
    }
    EraserTarget target;
    target.container = page;
    target.pageIndex = pageIndex;
    target.layerIndex = page->activeLayerIndex;
    target.localToDoc = pagePosition(pageIndex);
    targets.append(target);
    return targets;
}

int DocumentViewport::cutStrokesInTarget(const EraserTarget& target,
                                         const QVector<QString>& candidates,
                                         const StrokeCutFn& cutStroke,
                                         QVector<QRectF>* dirtyDocRects)
{
    VectorLayer* layer = target.container ? target.container->layer(target.layerIndex) : nullptr;
    if (!layer) {
        return 0;
    }

    int cut = 0;
    for (const QString& id : candidates) {
        const VectorStroke* original = nullptr;
        for (const VectorStroke& stroke : layer->strokes()) {
            if (stroke.id == id) { original = &stroke; break; }
        }
        if (!original) continue;

        QRectF changed;
        const QVector<VectorStroke> fragments = cutStroke(*original, &changed);
        // The hit test is deliberately generous, so the cut may find nothing to
        // remove. The unchanged stroke comes back with its own id: keep it.
        if (fragments.size() == 1 && fragments.first().id == original->id) {
            continue;
        }

        // Only `changed` needs repainting, not the whole stroke: a long stroke
        // nicked at one end would otherwise repaint its full bounds.
        if (changed.isNull()) {
            changed = original->boundingBox;
        }
        if (dirtyDocRects) {
            dirtyDocRects->append(changed.translated(target.localToDoc));
        }
        // `original` dies with this call; nothing may touch it afterwards.
        layer->replaceStroke(id, fragments, changed);
        ++cut;
    }
    return cut;
}

void DocumentViewport::finishEraserCuts(const QVector<EraserTarget>& cutTargets,
                                        const QRectF* pagedDirtyLocal)
{
    for (const EraserTarget& target : cutTargets) {
        if (target.edgeless) {
            m_document->markTileDirty(target.tile);
            m_ocrDirtyTiles.insert(target.tile);
            // The cut may have emptied the tile; this frees it.
            m_document->removeTileIfEmpty(target.tile.first, target.tile.second);
        } else {
            if (pagedDirtyLocal && !pagedDirtyLocal->isEmpty()) {
                m_document->markPageDirtyRect(target.pageIndex, *pagedDirtyLocal);
            } else {
                m_document->markPageDirty(target.pageIndex);
            }
            m_ocrDirtyPages.insert(target.pageIndex);
        }
    }
}

void DocumentViewport::eraseAtEdgeless(QPointF viewportPos)
{
    // ========== EDGELESS ERASER (Phase E4) ==========
    // In edgeless mode, strokes are split across tiles. The eraser must:
    // 1. Convert viewport position to document coordinates
    // 2. Check the center tile AND neighboring tiles (for cross-tile strokes)
    // 3. Convert document coords to tile-local coords for hit testing
    // 4. Collect strokes for undo, then remove them
    // 5. Mark tiles dirty and remove if empty
    
    if (!m_document || !m_document->isEdgeless()) return;
    
    // Convert viewport position to document coordinates
    QPointF docPt = viewportToDocument(viewportPos);
    
    // The swept capsule spans the previous sample to this one; use its extent
    // (not just the current disc) when deciding which tiles to scan.
    const bool haveSweep = m_eraserSweepValid
        && m_eraserSweepFrom != docPt;
    const QPointF sweepFrom = haveSweep ? m_eraserSweepFrom : docPt;
    const qreal radius = eraserRadiusDocUnits();
    const QRectF sweptBounds = QRectF(sweepFrom, docPt).normalized()
                                   .adjusted(-radius, -radius, radius, radius);
    
    int tileSize = Document::EDGELESS_TILE_SIZE;
    
    UndoAction undoAction;
    undoAction.type = UndoAction::RemoveStroke;
    undoAction.layerIndex = m_edgelessActiveLayerIndex;

    // Scan only the tiles the eraser disc can actually reach. A fixed 3x3
    // neighbourhood scanned nine tiles' worth of strokes on every pointer move,
    // and at a 1024-unit tile size an ordinary eraser touches one.
    const qreal reach = radius + EDGELESS_STROKE_MARGIN;
    const int minTx = static_cast<int>(std::floor((sweptBounds.left() - reach) / tileSize));
    const int maxTx = static_cast<int>(std::floor((sweptBounds.right() + reach) / tileSize));
    const int minTy = static_cast<int>(std::floor((sweptBounds.top() - reach) / tileSize));
    const int maxTy = static_cast<int>(std::floor((sweptBounds.bottom() + reach) / tileSize));

    for (int tx = minTx; tx <= maxTx; ++tx) {
        for (int ty = minTy; ty <= maxTy; ++ty) {
            Page* tile = m_document->getTile(tx, ty);
            if (!tile) continue;
            if (m_edgelessActiveLayerIndex >= tile->layerCount()) continue;
            VectorLayer* layer = tile->layer(m_edgelessActiveLayerIndex);
            if (!layer || layer->locked) continue;

            const QPointF tileOrigin(tx * tileSize, ty * tileSize);
            const QPointF localPt = docPt - tileOrigin;
            QVector<QString> hitIds = layer->strokesAtPoint(localPt, radius);
            if (haveSweep) {
                for (const QString& id : layer->strokesInEraserSweep(
                         sweepFrom - tileOrigin, localPt, radius)) {
                    if (!hitIds.contains(id)) {
                        hitIds.append(id);
                    }
                }
            }
            if (hitIds.isEmpty()) continue;

            for (const QString& id : hitIds) {
                for (const VectorStroke& stroke : layer->strokes()) {
                    if (stroke.id == id) {
                        UndoAction::StrokeSegment seg;
                        seg.tileCoord = {tx, ty};
                        seg.stroke = stroke;
                        undoAction.segments.append(seg);
                        break;
                    }
                }
            }
            for (const QString& id : hitIds)
                layer->removeStroke(id);
            m_document->markTileDirty({tx, ty});
            m_document->removeTileIfEmpty(tx, ty);
        }
    }

    if (!undoAction.segments.isEmpty()) {
        markOcrDirtyTiles(undoAction);
        recordEraserUndo(undoAction);
        emit strokesChanged();
        emit documentModified();
        
        // Dirty region update - the eraser circle plus the bounds of every
        // removed stroke. Without the latter, ink outside the circle stayed on
        // screen until some later repaint, which read as a delayed whole-stroke
        // erase. Edgeless strokes are tile-local, so shift by the tile origin.
        const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
        QRegion dirtyRegion(QRectF(viewportPos.x() - eraserRadius, viewportPos.y() - eraserRadius,
                                  eraserRadius * 2, eraserRadius * 2).toAlignedRect(),
                            QRegion::Ellipse);
        for (const UndoAction::StrokeSegment& seg : undoAction.segments) {
            const QPointF tileOrigin(seg.tileCoord.first * Document::EDGELESS_TILE_SIZE,
                                     seg.tileCoord.second * Document::EDGELESS_TILE_SIZE);
            dirtyRegion += docRectToViewportRect(
                seg.stroke.boundingBox.translated(tileOrigin)).toAlignedRect();
        }
        update(dirtyRegion);
    }
}

QPixmap DocumentViewport::grabOpaqueViewport()
{
    if (width() <= 0 || height() <= 0) {
        return QPixmap();
    }
    if (gpuBaseInUse()) {
        // GPU mode: the canvas lives in a child QQuickWidget, so QWidget::render()
        // cannot see it. Render the same frame through the CPU backend into an
        // image; snapshots (gesture fast paths, selection drags) stay pixel-
        // identical to the CPU path.
        const qreal dpr = devicePixelRatioF();
        QImage frame(QSize(qRound(width() * dpr), qRound(height() * dpr)),
                     QImage::Format_RGB32);
        if (frame.isNull()) {
            return QPixmap();
        }
        frame.setDevicePixelRatio(dpr);
        frame.fill(m_backgroundColor);
        QPainter p(&frame);
        paintScene(p, QRect(0, 0, width(), height()), QRegion(rect()), false, false);
        p.end();
        QPixmap snapshot = QPixmap::fromImage(std::move(frame));
        snapshot.setDevicePixelRatio(dpr);
        return snapshot;
    }
    
    // Mirrors what grab() does, differing in the format it renders into and in
    // leaving the child widgets out. Callers all blit this frame translated or
    // scaled while the overlay children stay live at their fixed positions, so
    // an included child would show up a second time as a ghost alongside the
    // real one. render() draws children by default; the flags below say not to.
    const qreal dpr = devicePixelRatioF();
    QImage frame(QSize(qRound(width() * dpr), qRound(height() * dpr)),
                 QImage::Format_RGB32);
    if (frame.isNull()) {
        // Allocation failed; the slower snapshot beats none at all. Not grab(),
        // which takes no flags and would bake the overlays back in.
        QPixmap fallback(QSize(qRound(width() * dpr), qRound(height() * dpr)));
        fallback.setDevicePixelRatio(dpr);
        fallback.fill(m_backgroundColor);
        render(&fallback, QPoint(), QRegion(), QWidget::DrawWindowBackground);
        return fallback;
    }
    frame.setDevicePixelRatio(dpr);
    
    // RGB32 has no transparency to start from, so any pixel render() leaves
    // untouched would show uninitialized memory rather than blank canvas.
    frame.fill(m_backgroundColor);
    render(&frame, QPoint(), QRegion(), QWidget::DrawWindowBackground);
    
    QPixmap snapshot = QPixmap::fromImage(std::move(frame));
    // fromImage() may or may not carry the ratio across; callers scale by it.
    snapshot.setDevicePixelRatio(dpr);
    return snapshot;
}

void DocumentViewport::fillBackgroundAround(QPainter& painter, const QRectF& coveredLogical)
{
    const QRect vp = rect();
    
    // Round inward: only pixels certain to be overdrawn may be skipped, so a
    // fractional edge ends up in a band instead of becoming an unfilled seam.
    const int left = static_cast<int>(std::ceil(coveredLogical.left()));
    const int top = static_cast<int>(std::ceil(coveredLogical.top()));
    const int right = static_cast<int>(std::floor(coveredLogical.left() + coveredLogical.width()));
    const int bottom = static_cast<int>(std::floor(coveredLogical.top() + coveredLogical.height()));
    const QRect covered = QRect(left, top, std::max(0, right - left),
                                std::max(0, bottom - top)).intersected(vp);
    
    if (covered.isEmpty()) {
        // Panned further than a full viewport: nothing survives, clear it all.
        painter.fillRect(vp, m_backgroundColor);
        return;
    }
    
    // Top and bottom bands span the full width; the side bands cover only the
    // remaining vertical extent. Together with `covered` these tile the
    // viewport exactly - no overlap, no gap.
    if (covered.top() > vp.top()) {
        painter.fillRect(QRect(vp.left(), vp.top(), vp.width(), covered.top() - vp.top()),
                         m_backgroundColor);
    }
    if (covered.bottom() < vp.bottom()) {
        painter.fillRect(QRect(vp.left(), covered.bottom() + 1, vp.width(),
                               vp.bottom() - covered.bottom()),
                         m_backgroundColor);
    }
    if (covered.left() > vp.left()) {
        painter.fillRect(QRect(vp.left(), covered.top(), covered.left() - vp.left(),
                               covered.height()),
                         m_backgroundColor);
    }
    if (covered.right() < vp.right()) {
        painter.fillRect(QRect(covered.right() + 1, covered.top(),
                               vp.right() - covered.right(), covered.height()),
                         m_backgroundColor);
    }
}

void DocumentViewport::drawEraserCursor(QPainter& painter)
{
    // Show eraser cursor for: selected eraser tool OR active hardware eraser,
    // but only in the disc-based modes (Lasso mode uses the lasso path as
    // feedback). Partial mode draws the same circle: its reach is the same
    // disc, only the amount removed differs.
    bool showCursor = (m_currentTool == ToolType::Eraser || m_hardwareEraserActive)
                      && eraserModeUsesDisc(m_eraserMode);
    
    if (!showCursor) {
        return;
    }

    // Mouse hover already shows the ring through the QCursor pixmap; drawing
    // it again in the overlay would duplicate it (and repaint per move). Pen
    // hover and the hardware eraser still need this path.
    if (m_eraserSystemCursor && !m_lastHoverWasStylus && !m_hardwareEraserActive) {
        return;
    }
    
    // Only draw if pointer is currently inside the viewport
    // m_pointerInViewport is set by enterEvent/leaveEvent for reliable tracking
    // This fixes the issue where cursor would stay visible after pen leaves
    if (!m_pointerInViewport) {
        return;
    }
    
    // Additional check: pointer position should be within bounds
    // (defensive check in case enterEvent wasn't called)
    if (!rect().contains(m_lastPointerPos.toPoint())) {
        return;
    }
    
    // Draw eraser circle at last pointer position (in viewport coordinates)
    // The radius comes from the same helper hit testing uses, so the circle is
    // the eraser disc itself. Whole-stroke mode removes a stroke once the disc
    // touches its drawn outline (the stroke's half-width counts, see
    // VectorStroke::containsPoint()); partial mode cuts only what the disc
    // covers of the centre line (see VectorStroke::subtractEraserSweep()).
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(QPen(Qt::gray, 1, Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    
    const qreal screenRadius = eraserRadiusViewportPixels();
    painter.drawEllipse(m_lastPointerPos, screenRadius, screenRadius);
}

void DocumentViewport::finalizeEraserLasso()
{
    if (!m_document || m_lassoPath.size() < 3) {
        return;
    }

    // The two lasso erasers differ only in what happens to a stroke that
    // crosses the region: whole removes it, partial cuts it at the edge.
    if (m_eraserMode == EraserMode::LassoPartial) {
        finalizeEraserLassoPartial();
        return;
    }

    UndoAction undoAction;
    undoAction.type = UndoAction::RemoveMultiple;

    if (m_document->isEdgeless()) {
        int layerIdx = m_edgelessActiveLayerIndex;
        undoAction.layerIndex = layerIdx;

        const QRectF lassoBounds = m_lassoPath.boundingRect();

        // Only tiles the lasso reaches can hold strokes it selects, so scanning
        // every loaded tile made this proportional to canvas size rather than to
        // the gesture.
        const QVector<Document::TileCoord> tiles = m_document->tilesInRect(
            lassoBounds.adjusted(-EDGELESS_STROKE_MARGIN, -EDGELESS_STROKE_MARGIN,
                                 EDGELESS_STROKE_MARGIN, EDGELESS_STROKE_MARGIN));
        for (const auto& coord : tiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || layerIdx >= tile->layerCount()) continue;
            VectorLayer* layer = tile->layer(layerIdx);
            if (!layer || layer->locked || layer->isEmpty()) continue;

            QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                               coord.second * Document::EDGELESS_TILE_SIZE);

            QSet<QString> idsToRemove;
            const auto& strokes = layer->strokes();
            for (const VectorStroke& stroke : strokes) {
                // Quick bounding-box rejection before expensive per-point copy + test
                QRectF docBBox = stroke.boundingBox.translated(tileOrigin);
                if (!docBBox.intersects(lassoBounds)) continue;

                VectorStroke docStroke = stroke;
                for (auto& pt : docStroke.points) {
                    pt.pos += tileOrigin;
                }
                if (strokeIntersectsLasso(docStroke, m_lassoPath)) {
                    idsToRemove.insert(stroke.id);
                }
            }

            if (idsToRemove.isEmpty()) continue;

            // Repair the cache over the lasso *and* every removed stroke's
            // bounds. A stroke only has to intersect the lasso to be deleted,
            // so its ink can extend well outside it; patching just the lasso
            // rect left that ink in the cached pixmap, where it could never be
            // erased again (the stroke itself was already gone) and only
            // disappeared when something unrelated rebuilt the cache.
            QRectF patchBounds = lassoBounds.translated(-tileOrigin);

            QVector<VectorStroke>& layerStrokes = layer->strokes();
            for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
                if (idsToRemove.contains(layerStrokes[i].id)) {
                    UndoAction::StrokeSegment seg;
                    seg.tileCoord = coord;
                    seg.stroke = layerStrokes[i];
                    undoAction.segments.append(seg);
                    patchBounds = patchBounds.united(layerStrokes[i].boundingBox);
                    layerStrokes.removeAt(i);
                }
            }
            // Invalidating instead threw away a cache the next paint then had
            // to rebuild at full tile size, so the bounds are patched instead.
            layer->patchCacheAfterRemovals(patchBounds);
            m_document->markTileDirty(coord);
        }
    } else {
        if (m_eraserLassoPageIndex < 0 || m_eraserLassoPageIndex >= m_document->pageCount()) return;
        Page* page = m_document->page(m_eraserLassoPageIndex);
        if (!page) return;
        VectorLayer* layer = page->activeLayer();
        if (!layer || layer->locked) return;

        undoAction.layerIndex = page->activeLayerIndex;

        // Bounds rejection before the per-point polygon test, matching the
        // edgeless branch above.
        const QRectF lassoBounds = m_lassoPath.boundingRect();

        QSet<QString> idsToRemove;
        for (const VectorStroke& stroke : layer->strokes()) {
            if (!stroke.boundingBox.intersects(lassoBounds)) continue;
            if (strokeIntersectsLasso(stroke, m_lassoPath)) {
                idsToRemove.insert(stroke.id);
            }
        }

        if (!idsToRemove.isEmpty()) {
            // See the edgeless branch: an intersecting stroke can extend past
            // the lasso, so its own bounds have to be repaired too.
            QRectF patchBounds = lassoBounds;

            QVector<VectorStroke>& layerStrokes = layer->strokes();
            for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
                if (idsToRemove.contains(layerStrokes[i].id)) {
                    UndoAction::StrokeSegment seg;
                    seg.pageIndex = m_eraserLassoPageIndex;
                    seg.stroke = layerStrokes[i];
                    undoAction.segments.append(seg);
                    patchBounds = patchBounds.united(layerStrokes[i].boundingBox);
                    layerStrokes.removeAt(i);
                }
            }
            layer->patchCacheAfterRemovals(patchBounds);
            m_document->markPageDirty(m_eraserLassoPageIndex);
        }
    }

    if (!undoAction.segments.isEmpty()) {
        markOcrDirtyTiles(undoAction);
        // A lasso is one entry per release by construction; it is not part of
        // the pointer-move eraser buffer.
        pushUndoAction(undoAction);
        emit strokesChanged();
        emit documentModified();
    }
}

void DocumentViewport::finalizeEraserLassoPartial()
{
    // ========== PARTIAL LASSO ERASER ==========
    // Same region and same hit test as the whole-stroke lasso, but strokes are
    // split along the polygon instead of deleted, so a stroke that merely
    // passes through the region keeps everything outside it.
    const QRectF lassoBounds = m_lassoPath.boundingRect();
    const QVector<EraserTarget> targets = resolveEraserTargets(lassoBounds, m_eraserLassoPageIndex);

    // The undo entry is a diff of each touched layer against its state before
    // the cuts (same mechanism as the disc eraser), which also records every
    // stroke's draw-order slot so undo restores the stacking.
    m_eraserGestureSnapshots.clear();

    QVector<EraserTarget> cutTargets;
    for (const EraserTarget& target : targets) {
        VectorLayer* layer = target.container->layer(target.layerIndex);
        if (!layer || layer->locked || layer->isEmpty()) continue;

        snapshotLayerForEraserGesture(target.container, target.layerIndex,
                                      target.pageIndex, target.tile, target.edgeless);

        // Strokes live in page/tile-local coordinates, so the polygon has to be
        // shifted into the same space. The lasso path itself is stored in
        // page-local coordinates when paged, and in document space when edgeless.
        const QPointF pathToLocal = target.edgeless ? -target.localToDoc : QPointF();
        const QPolygonF localPath = m_lassoPath.translated(pathToLocal);
        const QRectF localBounds = localPath.boundingRect();

        // Collect first: cutting mutates the list being iterated.
        QVector<QString> candidates;
        for (const VectorStroke& stroke : layer->strokes()) {
            if (stroke.boundingBox.intersects(localBounds)) {
                candidates.append(stroke.id);
            }
        }
        if (candidates.isEmpty()) continue;

        // No cache repair here: replaceStroke() patches the region the cut
        // changed (see VectorStroke::subtractWhere), which covers the ink that
        // disappeared (inside the lasso) and the ink that got reshaped.
        const int cut = cutStrokesInTarget(target, candidates,
            [&](const VectorStroke& stroke, QRectF* changed) {
                return stroke.subtractPolygon(localPath, changed);
            }, nullptr);
        if (cut > 0) {
            cutTargets.append(target);
        }
    }

    const QVector<EraserLayerSnapshot> snapshots = std::move(m_eraserGestureSnapshots);
    m_eraserGestureSnapshots.clear();
    if (cutTargets.isEmpty()) {
        return;
    }

    finishEraserCuts(cutTargets);
    const UndoAction undoAction = buildErasePartialUndo(snapshots);
    if (!undoAction.removedSegments.isEmpty()) {
        pushUndoAction(undoAction);
    }
    emit strokesChanged();
    emit documentModified();
}

// ===== Undo/Redo System (unified) =====

DocumentViewport::EraserUndoGrouping DocumentViewport::s_eraserUndoGrouping =
    DocumentViewport::EraserUndoGrouping::PerGesture;

void DocumentViewport::recordEraserUndo(const UndoAction& action)
{
    if (m_eraserGestureActive) {
        m_eraserGestureActions.append(action);
        return;
    }
    pushUndoAction(action);
}

void DocumentViewport::recordEraserRemoval(int pageIndex, const QVector<VectorStroke>& strokes,
                                           int layerIndex)
{
    UndoAction action;
    action.type = strokes.size() == 1 ? UndoAction::RemoveStroke : UndoAction::RemoveMultiple;
    action.layerIndex = layerIndex;
    for (const VectorStroke& stroke : strokes) {
        UndoAction::StrokeSegment seg;
        seg.pageIndex = pageIndex;
        seg.stroke = stroke;
        action.segments.append(seg);
    }
    recordEraserUndo(action);
    if (!m_document->isEdgeless()) {
        emit pageModified(pageIndex);
        m_ocrDirtyPages.insert(pageIndex);
    }
    emit strokesChanged();
}

void DocumentViewport::cancelEraserGesture(bool commit)
{
    m_eraserSweepValid = false;
    if (commit) {
        commitEraserGesture();
        return;
    }
    m_eraserGestureActive = false;
    m_eraserGestureActions.clear();
    m_eraserGestureSnapshots.clear();
    m_eraserGesturePartial = false;
}

void DocumentViewport::beginEraserGesture()
{
    // A new press always starts a fresh entry: a gesture left open by a lost
    // release event must not swallow the next one.
    m_eraserGestureActions.clear();
    m_eraserGestureSnapshots.clear();
    m_eraserGesturePartial = false;
    m_eraserGestureActive = true;
}

void DocumentViewport::snapshotLayerForEraserGesture(Page* container, int layerIndex,
                                                     int pageIndex, Document::TileCoord tile,
                                                     bool edgeless)
{
    if (!container) {
        return;
    }
    for (const EraserLayerSnapshot& snapshot : m_eraserGestureSnapshots) {
        if (snapshot.edgeless == edgeless && snapshot.pageIndex == pageIndex
            && snapshot.tile == tile && snapshot.layerIndex == layerIndex) {
            return;   // Already captured before the first cut into this layer.
        }
    }

    VectorLayer* layer = container->layer(layerIndex);
    if (!layer) {
        return;
    }

    EraserLayerSnapshot snapshot;
    snapshot.layerIndex = layerIndex;
    snapshot.pageIndex = pageIndex;
    snapshot.tile = tile;
    snapshot.edgeless = edgeless;
    // QVector is implicitly shared: this costs nothing until the layer is
    // modified, which happens immediately, so it is one copy per pass.
    snapshot.before = layer->strokes();
    m_eraserGestureSnapshots.append(snapshot);
}

UndoAction DocumentViewport::buildErasePartialUndo(
    const QVector<EraserLayerSnapshot>& snapshots) const
{
    // A cut replaces one stroke with several fragments, and further cuts split
    // those fragments again, so per-event records describe intermediate states
    // that no longer exist. Diffing each layer against the state captured
    // before the first cut yields exactly the strokes that disappeared and the
    // ones that are there now, each with its draw-order slot.
    UndoAction merged;
    merged.type = UndoAction::ErasePartial;
    if (!m_document) {
        return merged;
    }

    static const QVector<VectorStroke> kNoStrokes;

    for (const EraserLayerSnapshot& snapshot : snapshots) {
        // Resolve the container now, by coordinates. An edgeless tile that a
        // cut left empty has already been freed; its layer is then simply
        // empty, so every stroke it held counts as removed.
        Page* container = snapshot.edgeless
            ? m_document->getTile(snapshot.tile.first, snapshot.tile.second)
            : m_document->page(snapshot.pageIndex);
        const VectorLayer* layer = container ? container->layer(snapshot.layerIndex) : nullptr;
        const QVector<VectorStroke>& after = layer ? layer->strokes() : kNoStrokes;

        QSet<QString> beforeIds;
        beforeIds.reserve(snapshot.before.size());
        for (const VectorStroke& stroke : snapshot.before) {
            beforeIds.insert(stroke.id);
        }
        QSet<QString> afterIds;
        afterIds.reserve(after.size());
        for (const VectorStroke& stroke : after) {
            afterIds.insert(stroke.id);
        }

        for (int i = 0; i < snapshot.before.size(); ++i) {
            if (afterIds.contains(snapshot.before[i].id)) {
                continue;
            }
            UndoAction::StrokeSegment seg;
            seg.stroke = snapshot.before[i];
            seg.pageIndex = snapshot.pageIndex;
            seg.tileCoord = snapshot.tile;
            seg.layerIndex = snapshot.layerIndex;
            seg.zIndex = i;
            merged.removedSegments.append(seg);
        }
        for (int i = 0; i < after.size(); ++i) {
            if (beforeIds.contains(after[i].id)) {
                continue;
            }
            UndoAction::StrokeSegment seg;
            seg.stroke = after[i];
            seg.pageIndex = snapshot.pageIndex;
            seg.tileCoord = snapshot.tile;
            seg.layerIndex = snapshot.layerIndex;
            seg.zIndex = i;
            merged.addedSegments.append(seg);
        }
    }

    if (!merged.removedSegments.isEmpty()) {
        merged.layerIndex = merged.removedSegments.first().layerIndex;
    }
    return merged;
}

void DocumentViewport::commitEraserGesture()
{
    m_eraserGestureActive = false;

    const QVector<UndoAction> actions = std::move(m_eraserGestureActions);
    m_eraserGestureActions.clear();

    const QVector<EraserLayerSnapshot> snapshots = std::move(m_eraserGestureSnapshots);
    m_eraserGestureSnapshots.clear();
    const bool partial = m_eraserGesturePartial;
    m_eraserGesturePartial = false;

    if (partial) {
        const UndoAction merged = buildErasePartialUndo(snapshots);
        if (!merged.removedSegments.isEmpty()) {
            pushUndoAction(merged);
        }
        return;
    }

    if (actions.isEmpty()) {
        return;
    }

    if (s_eraserUndoGrouping == EraserUndoGrouping::PerGesture) {
        UndoAction merged;
        for (const UndoAction& action : actions) {
            // One drag can cross pages whose active layers differ, so every
            // segment carries its own layer instead of sharing the first one.
            for (UndoAction::StrokeSegment seg : action.segments) {
                if (seg.layerIndex < 0) {
                    seg.layerIndex = action.layerIndex;
                }
                merged.segments.append(seg);
            }
        }
        if (merged.segments.isEmpty()) {
            return;
        }
        merged.layerIndex = actions.first().layerIndex;
        merged.type = merged.segments.size() == 1 ? UndoAction::RemoveStroke
                                                  : UndoAction::RemoveMultiple;
        pushUndoAction(merged);
        return;
    }

    // PerStroke: one entry per erased stroke, in the order they went.
    for (const UndoAction& action : actions) {
        for (const UndoAction::StrokeSegment& seg : action.segments) {
            UndoAction single;
            single.type = UndoAction::RemoveStroke;
            single.layerIndex = action.layerIndex;
            single.segments.append(seg);
            pushUndoAction(single);
        }
    }
}

void DocumentViewport::pushUndoAction(const UndoAction& action)
{
    m_undoStack.push(action);
    trimUndoStack();
    m_redoStack.clear();
    emit undoAvailableChanged(canUndo());
    emit redoAvailableChanged(false);
}

std::set<Document::TileCoord> DocumentViewport::takeOcrDirtyTiles()
{
    std::set<Document::TileCoord> result;
    result.swap(m_ocrDirtyTiles);
    return result;
}

std::set<int> DocumentViewport::takeOcrDirtyPages()
{
    std::set<int> result;
    result.swap(m_ocrDirtyPages);
    return result;
}

void DocumentViewport::markOcrDirtyTiles(const UndoAction& action)
{
    if (!m_document || !m_document->isEdgeless()) return;
    for (const auto& seg : action.segments)
        m_ocrDirtyTiles.insert(seg.tileCoord);
    for (const auto& seg : action.removedSegments)
        m_ocrDirtyTiles.insert(seg.tileCoord);
    for (const auto& seg : action.addedSegments)
        m_ocrDirtyTiles.insert(seg.tileCoord);
}

void DocumentViewport::pushPageStrokeUndo(int pageIndex, UndoAction::Type type, const VectorStroke& stroke, int layerIndex)
{
    UndoAction action;
    action.type = type;
    action.layerIndex = layerIndex;
    UndoAction::StrokeSegment seg;
    seg.pageIndex = pageIndex;
    seg.stroke = stroke;
    action.segments.append(seg);
    pushUndoAction(action);
    if (!m_document->isEdgeless()) {
        emit pageModified(pageIndex);
        m_ocrDirtyPages.insert(pageIndex);
    }
    emit strokesChanged();
}

void DocumentViewport::pushPageStrokesUndo(int pageIndex, UndoAction::Type type, const QVector<VectorStroke>& strokes, int layerIndex)
{
    UndoAction action;
    action.type = type;
    action.layerIndex = layerIndex;
    for (const auto& s : strokes) {
        UndoAction::StrokeSegment seg;
        seg.pageIndex = pageIndex;
        seg.stroke = s;
        action.segments.append(seg);
    }
    pushUndoAction(action);
    if (!m_document->isEdgeless()) {
        emit pageModified(pageIndex);
        m_ocrDirtyPages.insert(pageIndex);
    }
    emit strokesChanged();
}

void DocumentViewport::clearUndoStacksFrom(int pageIndex)
{
    bool hadUndo = canUndo();
    bool hadRedo = canRedo();
    
    auto referencesPage = [pageIndex](const UndoAction& a) {
        for (const auto& seg : a.segments)
            if (seg.pageIndex >= pageIndex) return true;
        for (const auto& seg : a.removedSegments)
            if (seg.pageIndex >= pageIndex) return true;
        for (const auto& seg : a.addedSegments)
            if (seg.pageIndex >= pageIndex) return true;
        if (a.objectPageIndex >= pageIndex) return true;
        if (a.objectOldPageIndex >= pageIndex) return true;
        if (a.objectNewPageIndex >= pageIndex) return true;
        return false;
    };
    
    QStack<UndoAction> kept;
    for (const auto& a : m_undoStack)
        if (!referencesPage(a)) kept.push(a);
    m_undoStack = kept;
    
    QStack<UndoAction> keptRedo;
    for (const auto& a : m_redoStack)
        if (!referencesPage(a)) keptRedo.push(a);
    m_redoStack = keptRedo;
    
    if (hadUndo && !canUndo()) emit undoAvailableChanged(false);
    if (hadRedo && !canRedo()) emit redoAvailableChanged(false);

    // Pages at/after pageIndex are shifting, so any pending OCR dirty indices in
    // that range now point at the wrong page. Drop them (same reasoning as the
    // undo-stack purge above); the affected pages re-mark themselves dirty on the
    // next edit.
    m_ocrDirtyPages.erase(m_ocrDirtyPages.lower_bound(pageIndex), m_ocrDirtyPages.end());
}

QMarginsF DocumentViewport::pdfCanvasMargins(int pageIndex) const
{
    if (!m_document) return QMarginsF();
    const Page* p = m_document->page(pageIndex);
    return (p && p->backgroundType == Page::BackgroundType::PDF)
        ? p->pdfMargins : QMarginsF();
}

bool DocumentViewport::setPdfCanvasMargins(int pageIndex, qreal left, qreal top,
                                           qreal right, qreal bottom)
{
    if (!m_document) return false;
    Page* page = m_document->page(pageIndex);
    if (!page || page->backgroundType != Page::BackgroundType::PDF) {
        return false;
    }
    // Clamp to sane absolute values. The PDF inner rectangle must stay at
    // least 1px on each axis (pdfContentRect already clamps like this).
    auto clamp = [](qreal v) {
        return (std::isfinite(v)) ? qBound<qreal>(0.0, v, 4096.0) : 0.0;
    };
    const QMarginsF target(clamp(left), clamp(top), clamp(right), clamp(bottom));
    const QMarginsF old = page->pdfMargins;
    if (target == old) {
        return false;  // Nothing would change.
    }
    // Keep the inner rectangle (where the PDF is drawn 1:1) the same size.
    // page->size already includes the margins, so recover the inner size from
    // the old frame and add the new frame back on.
    const QSizeF inner(
        qMax<qreal>(1.0, page->size.width() - old.left() - old.right()),
        qMax<qreal>(1.0, page->size.height() - old.top() - old.bottom()));
    if (target.left() + target.right() + inner.width() < 1.0
        || target.top() + target.bottom() + inner.height() < 1.0) {
        return false;
    }

    // Snapshot the whole page for a clean single-step undo.
    const QJsonObject before = page->toJson();

    // 1. The PDF top-left moves from (old.left, old.top) to
    //    (target.left, target.top). Translate ink and objects by that delta so
    //    they stay glued to the PDF. This also works when shrinking / zeroing.
    const QPointF offset(target.left() - old.left(),
                         target.top() - old.top());
    if (!offset.isNull()) {
        for (auto& layer : page->vectorLayers) {
            if (!layer) continue;
            for (VectorStroke& stroke : layer->strokes()) {
                for (StrokePoint& pt : stroke.points) {
                    pt.pos += offset;
                }
                stroke.boundingBox.translate(offset);
            }
            layer->releaseStrokeCache();
        }
        for (auto& obj : page->objects) {
            if (obj) obj->position += offset;
        }
    }

    // 2. Record the new margin frame and resize the page around the inner rect.
    page->pdfMargins = target;
    const QSizeF newSize(
        inner.width() + target.left() + target.right(),
        inner.height() + target.top() + target.bottom());
    m_document->setPageSize(pageIndex, newSize);

    // OCR geometry is derived from strokes; force a recompute.
    page->ocrDirty = true;
    page->modified = true;
    m_ocrDirtyPages.insert(pageIndex);
    invalidatePageLayoutCache();

    // 3. Push a single undo action carrying before/after snapshots.
    UndoAction action;
    action.type = UndoAction::PageMarginsChange;
    action.pageMarginsChange.pageIndex = pageIndex;
    action.pageMarginsChange.before = before;
    action.pageMarginsChange.after = page->toJson();
    pushUndoAction(action);

    update();
    return true;
}

