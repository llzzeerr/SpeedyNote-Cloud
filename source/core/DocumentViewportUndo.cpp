// ============================================================================
// DocumentViewport - undo/redo and recovery
// ============================================================================
// Phase 1 pure .cpp cut: stroke segmentation, undo/redo, object undo records and recovery bookkeeping moved verbatim from DocumentViewport.cpp.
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


QVector<DocumentViewport::TileSegment> DocumentViewport::splitStrokeIntoTileSegments(
    const QVector<StrokePoint>& points) const
{
    QVector<TileSegment> segments;
    
    if (points.isEmpty() || !m_document) {
        return segments;
    }
    
    // Start first segment
    TileSegment currentSegment;
    currentSegment.coord = m_document->tileCoordForPoint(points.first().pos);
    currentSegment.points.append(points.first());
    
    // Walk through remaining points, detecting tile boundary crossings
    for (int i = 1; i < points.size(); ++i) {
        const StrokePoint& pt = points[i];
        Document::TileCoord ptTile = m_document->tileCoordForPoint(pt.pos);
        
        if (ptTile != currentSegment.coord) {
            // Tile boundary crossed!
            // Both segments need the boundary-crossing line segment (prevPt → pt)
            // so that each segment's cap is covered by the other's stroke body.
            // (BUG-DRW-004 fix)
            StrokePoint prevPt = currentSegment.points.last();
            
            // End current segment WITH the new point (extends past boundary)
            currentSegment.points.append(pt);
            segments.append(currentSegment);
            
            // Start new segment with PREVIOUS point (extends before boundary)
            // Now both tiles have the line segment crossing the boundary
            currentSegment.coord = ptTile;
            currentSegment.points.clear();
            currentSegment.points.append(prevPt);  // Previous point (in old tile)
            currentSegment.points.append(pt);      // Current point (in new tile)
        } else {
            // Same tile, just add point
            currentSegment.points.append(pt);
        }
    }
    
    // Don't forget the last segment
    if (!currentSegment.points.isEmpty()) {
        segments.append(currentSegment);
    }
    
    return segments;
}

// ============================================================================
// Unified undo/redo helpers
// ============================================================================

static Page* getContainer(Document* doc, const UndoAction::StrokeSegment& seg, bool create)
{
    if (doc->isEdgeless()) {
        return create
            ? doc->getOrCreateTile(seg.tileCoord.first, seg.tileCoord.second)
            : doc->getTile(seg.tileCoord.first, seg.tileCoord.second);
    }
    return doc->page(seg.pageIndex);
}

/// Layer a segment belongs to: its own when it names one, else the action's.
static int segmentLayerIndex(const UndoAction& action, const UndoAction::StrokeSegment& seg)
{
    return seg.layerIndex >= 0 ? seg.layerIndex : action.layerIndex;
}

/// Segments ordered by ascending draw-order slot (stable, so segments without
/// a slot keep their recorded order). Re-inserting in this order reproduces the
/// layer exactly: each insertion lands at an index no later insertion shifts.
static QVector<UndoAction::StrokeSegment> inDrawOrder(const QVector<UndoAction::StrokeSegment>& segs)
{
    QVector<UndoAction::StrokeSegment> sorted = segs;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const UndoAction::StrokeSegment& a, const UndoAction::StrokeSegment& b) {
                         return a.zIndex < b.zIndex;
                     });
    return sorted;
}

/// Put a stroke back in a layer: at its recorded slot when it has one,
/// otherwise on top (the historical behaviour for other action types).
static void restoreStroke(VectorLayer* layer, const UndoAction::StrokeSegment& seg)
{
    if (seg.zIndex >= 0) {
        layer->insertStroke(seg.zIndex, seg.stroke);
    } else {
        layer->addStroke(seg.stroke);
    }
}

void DocumentViewport::markGpuAwareSegDirty(const UndoAction::StrokeSegment& seg)
{
    if (!m_document) {
        return;
    }
    if (m_document->isEdgeless()) {
        m_document->markTileDirty(seg.tileCoord);
        return;
    }
    const QRectF dirty = gpuStrokeInkBounds(seg.stroke, m_zoomLevel, devicePixelRatioF());
    if (dirty.isEmpty()) {
        m_document->markPageDirty(seg.pageIndex);
        return;
    }
    QVector<QString> patched;
    Page* page = nullptr;
    if (gpuTileContentUsable() && visiblePages().contains(seg.pageIndex)) {
        page = m_document->page(seg.pageIndex);
        if (page && !page->gpuDirtyAll) {
            patched = patchGpuTilesWithPageContent(page, seg.pageIndex, dirty,
                                                   page->contentRevision);
        }
    }
    m_document->markPageDirtyRect(seg.pageIndex, dirty);
    if (page) {
        publishGpuTilePatches(page, seg.pageIndex, dirty, patched);
    }
}

static void tryRemoveEmptyTile(Document* doc, const UndoAction::StrokeSegment& seg)
{
    if (doc->isEdgeless())
        doc->removeTileIfEmpty(seg.tileCoord.first, seg.tileCoord.second);
}

static Page* getObjContainer(Document* doc, const UndoAction& a, bool create)
{
    if (doc->isEdgeless()) {
        return create
            ? doc->getOrCreateTile(a.objectTileCoord.first, a.objectTileCoord.second)
            : doc->getTile(a.objectTileCoord.first, a.objectTileCoord.second);
    }
    return doc->page(a.objectPageIndex);
}

static void markObjDirty(Document* doc, const UndoAction& a)
{
    if (doc->isEdgeless())
        doc->markTileDirty(a.objectTileCoord);
    else
        doc->markPageDirty(a.objectPageIndex);
}

/**
 * @brief Apply one side of an ObjectRegionChange to its annotation.
 * @param toOld true to restore the pre-Adjust snapshot, false for the new one.
 *
 * Re-ranging moves the region's bounding box, which is the object's position,
 * so in edgeless mode an Adjust can push the annotation into a different tile.
 * That is why this mirrors ObjectTextEdit's extract-and-rehome shape rather
 * than mutating in place: the object has to physically leave its old tile.
 */
static void applyObjectRegionChange(Document* doc, const UndoAction& a, bool toOld)
{
    const HighlightRegion& region = toOld ? a.objectOldRegion : a.objectNewRegion;
    const QPointF& pos = toOld ? a.objectOldPosition : a.objectNewPosition;
    const QSizeF& size = toOld ? a.objectOldSize : a.objectNewSize;
    const QColor& tint = toOld ? a.objectOldIconColor : a.objectNewIconColor;

    auto assign = [](InsertedObject* obj, const HighlightRegion& r,
                     const QPointF& p, const QSizeF& s, const QColor& t) {
        if (auto* link = dynamic_cast<LinkObject*>(obj)) {
            link->region = r;
            link->position = p;
            link->size = s;
            if (t.isValid())
                link->iconColor = t;
        }
    };

    // Tile the object currently sits in is the one it was moved *to* by the
    // direction being reversed, so undo pulls from newTile and redo from oldTile.
    const Document::TileCoord from = toOld ? a.objectNewTile : a.objectOldTile;
    const Document::TileCoord to = toOld ? a.objectOldTile : a.objectNewTile;

    if (doc->isEdgeless() && from != to) {
        Page* source = doc->getTile(from.first, from.second);
        std::unique_ptr<InsertedObject> moved =
            source ? source->extractObject(a.objectId) : nullptr;
        if (!moved)
            return;
        assign(moved.get(), region, pos, size, tint);
        if (Page* target = doc->getOrCreateTile(to.first, to.second)) {
            target->addObject(std::move(moved));
            doc->markTileDirty(to);
            doc->markTileDirty(from);
            // Both tiles' cached outlines are now wrong: the annotation left one
            // and arrived in the other.
            doc->refreshLinkOutlineFor(to);
            doc->refreshLinkOutlineFor(from);
            doc->removeTileIfEmpty(from.first, from.second);
        } else if (source) {
            // Target tile could not be created; roll the object back into its
            // old tile with the state it arrived with rather than dropping it.
            assign(moved.get(),
                   toOld ? a.objectNewRegion : a.objectOldRegion,
                   toOld ? a.objectNewPosition : a.objectOldPosition,
                   toOld ? a.objectNewSize : a.objectOldSize,
                   toOld ? a.objectNewIconColor : a.objectOldIconColor);
            source->addObject(std::move(moved));
        }
        return;
    }

    if (Page* c = getObjContainer(doc, a, false)) {
        assign(c->objectById(a.objectId), region, pos, size, tint);
        markObjDirty(doc, a);
        // Re-ranging can change which annotation is topmost on the container,
        // which is what pageLinkMarkers() reports, so the cache has to follow.
        if (doc->isEdgeless())
            doc->refreshLinkOutlineFor(a.objectTileCoord);
        else if (a.objectPageIndex >= 0)
            doc->refreshLinkOutlineFor(a.objectPageIndex);
    }
}

static QSet<int> collectAffectedPages(const UndoAction& action)
{
    QSet<int> pages;
    for (const auto& s : action.segments) if (s.pageIndex >= 0) pages.insert(s.pageIndex);
    for (const auto& s : action.removedSegments) if (s.pageIndex >= 0) pages.insert(s.pageIndex);
    for (const auto& s : action.addedSegments) if (s.pageIndex >= 0) pages.insert(s.pageIndex);
    if (action.objectPageIndex >= 0) pages.insert(action.objectPageIndex);
    if (action.objectOldPageIndex >= 0) pages.insert(action.objectOldPageIndex);
    if (action.objectNewPageIndex >= 0) pages.insert(action.objectNewPageIndex);
    return pages;
}

void DocumentViewport::undo()
{
    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    // Land the session's own entry on the stack before popping, so the first
    // Ctrl+Z undoes the adjusting rather than whatever came before it.
    commitHighlightAdjust();
    if (m_undoStack.isEmpty() || !m_document) return;

    UndoAction action = m_undoStack.pop();

    if (action.type == UndoAction::PageDelete) {
        // Restore removed pages in ascending index order (Plan A2).
        QVector<UndoAction::DeletedPageSnapshot> snaps = action.deletedPages;
        std::sort(snaps.begin(), snaps.end(),
                  [](const UndoAction::DeletedPageSnapshot& a,
                     const UndoAction::DeletedPageSnapshot& b) { return a.index < b.index; });
        for (const auto& snap : snaps) {
            m_document->restorePageFromSnapshot(snap.index, snap.pageJson);
        }
        m_redoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        int focus = snaps.isEmpty() ? action.focusPageIndex : snaps.first().index;
        emit pageStructureChangedByUndo(qBound(0, focus, m_document->pageCount() - 1));
        return;
    }

    if (action.type == UndoAction::PageInsert) {
        // Remove imported pages in descending index order (Plan B).
        if (hasSelectedObjects()) {
            deselectAllObjects();
        }
        QVector<UndoAction::DeletedPageSnapshot> snaps = action.deletedPages;
        std::sort(snaps.begin(), snaps.end(),
                  [](const UndoAction::DeletedPageSnapshot& a,
                     const UndoAction::DeletedPageSnapshot& b) { return a.index > b.index; });
        for (const auto& snap : snaps) {
            m_document->removePage(snap.index);
        }
        m_redoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        emit pageStructureChangedByUndo(qBound(0, action.focusPageIndex, m_document->pageCount() - 1));
        return;
    }

    if (action.type == UndoAction::PageGapsChange) {
        const auto& gaps = action.pageGapsChange;
        for (const auto& snap : gaps.pages) {
            if (m_document->replacePageFromSnapshot(snap.pageIndex, snap.before)) {
                invalidatePageLayoutCache();
                m_ocrDirtyPages.insert(snap.pageIndex);
            }
        }
        m_redoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        const int focus = gaps.focusPageIndex >= 0
            ? gaps.focusPageIndex
            : (gaps.pages.isEmpty() ? 0 : gaps.pages.first().pageIndex);
        emit pageStructureChangedByUndo(
            qBound(0, focus, m_document->pageCount() - 1));
        update();
        return;
    }

    if (action.type == UndoAction::PageMarginsChange) {
        const auto& snap = action.pageMarginsChange;
        if (m_document->replacePageFromSnapshot(snap.pageIndex, snap.before)) {
            invalidatePageLayoutCache();
            m_ocrDirtyPages.insert(snap.pageIndex);
        }
        m_redoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        // Navigate to the affected page so the margin change is visible even
        // if the user was on a different page when they pressed Ctrl+Z.
        emit pageStructureChangedByUndo(
            qBound(0, snap.pageIndex, m_document->pageCount() - 1));
        update();
        return;
    }

    bool isObjectAction = (action.type == UndoAction::ObjectInsert ||
                           action.type == UndoAction::ObjectDelete ||
                           action.type == UndoAction::ObjectMove ||
                           action.type == UndoAction::ObjectAffinityChange ||
                           action.type == UndoAction::ObjectResize ||
                           action.type == UndoAction::ObjectTextEdit ||
                           action.type == UndoAction::ObjectRegionChange ||
                           action.type == UndoAction::OcrLockChange ||
                           action.type == UndoAction::OcrConvertToTextBox);

    if (isObjectAction) {
        switch (action.type) {
            case UndoAction::OcrConvertToTextBox: {
                revertOcrConversion(action);
                break;
            }
            case UndoAction::ObjectInsert: {
                deselectObjectById(action.objectId);
                Page* c = getObjContainer(m_document, action, false);
                if (c) {
                    c->removeObject(action.objectId);
                    markObjDirty(m_document, action);
                    if (m_document->isEdgeless())
                        m_document->removeTileIfEmpty(action.objectTileCoord.first,
                                                      action.objectTileCoord.second);
                }
                m_document->recalculateMaxObjectExtent();
                break;
            }
            case UndoAction::ObjectDelete: {
                Page* c = getObjContainer(m_document, action, true);
                if (c) {
                    auto obj = InsertedObject::fromJson(action.objectData);
                    if (obj) {
                        if (dynamic_cast<ImageObject*>(obj.get())
                            && action.objectImageSnapshot.isNull()
                            && action.objectImageEncodedData.isEmpty()) {
                            m_document->flushPendingImageWrites();
                        }
                        const bool assetLoaded = obj->loadAssets(m_document->bundlePath());
                        if (!assetLoaded) {
                            if (auto* image = dynamic_cast<ImageObject*>(obj.get())) {
                                QImage recovery = action.objectImageSnapshot;
                                if (recovery.isNull() && !action.objectImageEncodedData.isEmpty()) {
                                    recovery.loadFromData(action.objectImageEncodedData);
                                }
                                if (!recovery.isNull()) {
                                    image->setSourceImage(recovery,
                                                          action.objectImageEncodedData,
                                                          action.objectImageFormat);
                                }
                            }
                        }
                        m_document->updateMaxObjectExtent(obj.get());
                        c->addObject(std::move(obj));
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectMove: {
                bool crossContainer = m_document->isEdgeless()
                    ? (action.objectOldTile != action.objectNewTile)
                    : (action.objectOldPageIndex != action.objectNewPageIndex
                       && action.objectOldPageIndex >= 0 && action.objectNewPageIndex >= 0);
                if (crossContainer) {
                    Page* newC = m_document->isEdgeless()
                        ? m_document->getTile(action.objectNewTile.first, action.objectNewTile.second)
                        : m_document->page(action.objectNewPageIndex);
                    if (newC) {
                        auto obj = newC->extractObject(action.objectId);
                        if (obj) {
                            obj->position = action.objectOldPosition;
                            Page* oldC = m_document->isEdgeless()
                                ? m_document->getOrCreateTile(action.objectOldTile.first, action.objectOldTile.second)
                                : m_document->page(action.objectOldPageIndex);
                            if (oldC) {
                                oldC->addObject(std::move(obj));
                                if (m_document->isEdgeless())
                                    m_document->markTileDirty(action.objectOldTile);
                                else
                                    m_document->markPageDirty(action.objectOldPageIndex);
                            }
                            if (m_document->isEdgeless()) {
                                m_document->markTileDirty(action.objectNewTile);
                                m_document->removeTileIfEmpty(action.objectNewTile.first,
                                                              action.objectNewTile.second);
                            } else {
                                m_document->markPageDirty(action.objectNewPageIndex);
                            }
                        }
                    }
                } else {
                    Page* c = getObjContainer(m_document, action, false);
                    if (c) {
                        InsertedObject* obj = c->objectById(action.objectId);
                        if (obj) obj->position = action.objectOldPosition;
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectAffinityChange: {
                Page* c = getObjContainer(m_document, action, false);
                if (c) {
                    c->updateObjectAffinity(action.objectId, action.objectOldAffinity);
                    markObjDirty(m_document, action);
                }
                break;
            }
            case UndoAction::ObjectResize: {
                Page* c = nullptr;
                const bool crossTile = m_document->isEdgeless()
                    && action.objectOldTile != action.objectNewTile;
                std::unique_ptr<InsertedObject> movedObject;
                Page* sourceTile = nullptr;
                if (crossTile) {
                    sourceTile = m_document->getTile(
                        action.objectNewTile.first,
                        action.objectNewTile.second);
                    if (sourceTile)
                        movedObject =
                            sourceTile->extractObject(action.objectId);
                } else {
                    c = getObjContainer(m_document, action, false);
                }
                InsertedObject* obj = movedObject
                    ? movedObject.get()
                    : (c ? c->objectById(action.objectId) : nullptr);
                if (obj) {
                    if (action.objectHasTextBoxState) {
                        if (auto* textBox =
                                dynamic_cast<TextBoxObject*>(obj)) {
                            textBox->applyState(
                                action.objectOldTextBoxState);
                        }
                    } else {
                        obj->position = action.objectOldPosition;
                        obj->size = action.objectOldSize;
                        obj->rotation = action.objectOldRotation;
                    }
                    if (obj->type() == "image") {
                        if (auto* img = dynamic_cast<ImageObject*>(obj))
                            img->maintainAspectRatio =
                                action.objectOldAspectLock;
                    }
                }
                if (movedObject) {
                    Page* oldTile = m_document->getOrCreateTile(
                        action.objectOldTile.first,
                        action.objectOldTile.second);
                    if (oldTile) {
                        oldTile->addObject(std::move(movedObject));
                        m_document->markTileDirty(action.objectOldTile);
                        m_document->markTileDirty(action.objectNewTile);
                        m_document->removeTileIfEmpty(
                            action.objectNewTile.first,
                            action.objectNewTile.second);
                    } else if (sourceTile) {
                        if (action.objectHasTextBoxState) {
                            if (auto* textBox =
                                    dynamic_cast<TextBoxObject*>(
                                        movedObject.get())) {
                                textBox->applyState(
                                    action.objectNewTextBoxState);
                            }
                        } else {
                            movedObject->position =
                                action.objectNewPosition;
                            movedObject->size = action.objectNewSize;
                            movedObject->rotation =
                                action.objectNewRotation;
                        }
                        sourceTile->addObject(std::move(movedObject));
                    }
                } else if (c) {
                    markObjDirty(m_document, action);
                }
                break;
            }
            case UndoAction::ObjectTextEdit: {
                if (m_document->isEdgeless()
                    && action.objectOldTile != action.objectNewTile) {
                    Page* source = m_document->getTile(
                        action.objectNewTile.first,
                        action.objectNewTile.second);
                    std::unique_ptr<InsertedObject> moved =
                        source ? source->extractObject(action.objectId)
                               : nullptr;
                    if (moved) {
                        if (auto* textBox =
                                dynamic_cast<TextBoxObject*>(moved.get())) {
                            textBox->applyState(
                                action.objectOldTextBoxState);
                        }
                        Page* target = m_document->getOrCreateTile(
                            action.objectOldTile.first,
                            action.objectOldTile.second);
                        if (target) {
                            target->addObject(std::move(moved));
                            m_document->markTileDirty(
                                action.objectOldTile);
                            m_document->markTileDirty(
                                action.objectNewTile);
                            m_document->removeTileIfEmpty(
                                action.objectNewTile.first,
                                action.objectNewTile.second);
                        } else {
                            if (auto* textBox =
                                    dynamic_cast<TextBoxObject*>(
                                        moved.get())) {
                                textBox->applyState(
                                    action.objectNewTextBoxState);
                            }
                            source->addObject(std::move(moved));
                        }
                    }
                } else {
                    Page* c = getObjContainer(
                        m_document, action, false);
                    if (c) {
                        InsertedObject* obj =
                            c->objectById(action.objectId);
                        if (auto* tbox =
                                dynamic_cast<TextBoxObject*>(obj)) {
                            tbox->applyState(
                                action.objectOldTextBoxState);
                        }
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectRegionChange: {
                applyObjectRegionChange(m_document, action, true);
                m_document->recalculateMaxObjectExtent();
                break;
            }
            case UndoAction::OcrLockChange: {
                if (m_document->isEdgeless()) {
                    for (const auto& coord : m_document->allLoadedTileCoords()) {
                        Page* tile = m_document->getTile(coord.first, coord.second);
                        if (!tile) continue;
                        bool modified = false;
                        for (const auto& oid : action.ocrLockObjectIds) {
                            InsertedObject* obj = tile->objectById(oid);
                            if (auto* ocr = dynamic_cast<OcrTextObject*>(obj)) {
                                ocr->ocrLocked = !action.ocrLockNewState;
                                modified = true;
                            }
                        }
                        if (modified)
                            m_document->markTileDirty(coord);
                    }
                } else {
                    Page* c = m_document->page(action.objectPageIndex);
                    if (c) {
                        for (const auto& oid : action.ocrLockObjectIds) {
                            InsertedObject* obj = c->objectById(oid);
                            if (auto* ocr = dynamic_cast<OcrTextObject*>(obj))
                                ocr->ocrLocked = !action.ocrLockNewState;
                        }
                        m_document->markPageDirty(action.objectPageIndex);
                    }
                }
                break;
            }
            default: break;
        }
    } else if (action.type == UndoAction::TransformSelection
               || action.type == UndoAction::ErasePartial) {
        // ErasePartial carries the same payload as TransformSelection (originals
        // in removedSegments, replacements in addedSegments), so one branch
        // serves both.
        // Remove added strokes
        for (const auto& seg : action.addedSegments) {
            Page* c = getContainer(m_document, seg, false);
            if (!c) continue;
            VectorLayer* layer = c->layer(segmentLayerIndex(action, seg));
            if (layer) layer->removeStroke(seg.stroke.id);
            markGpuAwareSegDirty(seg);
            tryRemoveEmptyTile(m_document, seg);
        }
        // Restore removed strokes (at their old draw-order slot when recorded)
        for (const auto& seg : inDrawOrder(action.removedSegments)) {
            Page* c = getContainer(m_document, seg, true);
            if (!c) continue;
            const int layerIndex = segmentLayerIndex(action, seg);
            while (c->layerCount() <= layerIndex)
                c->addLayer(QString("Layer %1").arg(c->layerCount() + 1));
            VectorLayer* layer = c->layer(layerIndex);
            if (layer) restoreStroke(layer, seg);
            markGpuAwareSegDirty(seg);
        }
    } else if (action.type == UndoAction::RecolorStrokes) {
        // In-place restore of each stroke's OLD color (the snapshot in
        // seg.stroke carries the pre-recolor color verbatim, alpha included).
        for (const auto& seg : action.segments) {
            Page* c = getContainer(m_document, seg, /*createIfMissing*/false);
            if (!c) continue;
            VectorLayer* layer = c->layer(action.layerIndex);
            if (!layer) continue;
            QVector<VectorStroke>& strokes = layer->strokes();
            for (VectorStroke& s : strokes) {
                if (s.id == seg.stroke.id) {
                    s.color = seg.stroke.color;
                    break;
                }
            }
            layer->invalidateStrokeCache();
            markGpuAwareSegDirty(seg);
        }
        // Keep the lasso selection overlay in sync with the layer. The
        // recolor flow intentionally leaves the selection alive (so the user
        // can re-recolor / transform), which means its cached stroke copies
        // and rasterized overlay would otherwise still paint the post-recolor
        // color even after undo restored the underlying layer to OLD colors.
        if (m_lassoSelection.isValid() && !m_lassoSelection.selectedStrokes.isEmpty()) {
            QHash<QString, QColor> oldById;
            oldById.reserve(action.segments.size());
            for (const auto& seg : action.segments)
                oldById.insert(seg.stroke.id, seg.stroke.color);
            bool patched = false;
            for (VectorStroke& s : m_lassoSelection.selectedStrokes) {
                auto it = oldById.constFind(s.id);
                if (it != oldById.constEnd()) {
                    s.color = it.value();
                    patched = true;
                }
            }
            if (patched) {
                m_selectionStrokeCache = QPixmap();
                m_selectionCacheDirty = true;
            }
        }
    } else {
        for (const auto& seg : action.segments) {
            Page* c = getContainer(m_document, seg,
                                   action.type != UndoAction::AddStroke);
            if (!c) continue;
            const int layerIndex = segmentLayerIndex(action, seg);
            while (c->layerCount() <= layerIndex)
                c->addLayer(QString("Layer %1").arg(c->layerCount() + 1));
            VectorLayer* layer = c->layer(layerIndex);
            if (!layer) continue;

            switch (action.type) {
                case UndoAction::AddStroke:
                    layer->removeStroke(seg.stroke.id);
                    markGpuAwareSegDirty(seg);
                    tryRemoveEmptyTile(m_document, seg);
                    break;
                case UndoAction::RemoveStroke:
                case UndoAction::RemoveMultiple:
                    layer->addStroke(seg.stroke);
                    markGpuAwareSegDirty(seg);
                    break;
                default: break;
            }
        }
    }

    // Auto-navigate if the action's page differs from current view (paged mode)
    if (!m_document->isEdgeless()) {
        int actionPage = -1;
        if (!action.segments.isEmpty())
            actionPage = action.segments.first().pageIndex;
        else if (!action.removedSegments.isEmpty())
            actionPage = action.removedSegments.first().pageIndex;
        else if (action.objectPageIndex >= 0)
            actionPage = action.objectPageIndex;
        else if (action.objectOldPageIndex >= 0)
            actionPage = action.objectOldPageIndex;
        if (actionPage >= 0 && !visiblePages().contains(actionPage))
            scrollToPage(actionPage);
    }

    m_redoStack.push(action);
    emit undoAvailableChanged(canUndo());
    emit redoAvailableChanged(canRedo());
    emit documentModified();
    if (UndoAction::affectsTextLayout(action.type)) {
        emit textBoxLayoutCommitted();
    }
    if (action.type == UndoAction::ObjectInsert || action.type == UndoAction::ObjectDelete) {
        // Phase M.9: refresh the single container this action touches.
        if (m_document->isEdgeless()) {
            m_document->refreshLinkOutlineFor(action.objectTileCoord);
        } else if (action.objectPageIndex >= 0) {
            m_document->refreshLinkOutlineFor(action.objectPageIndex);
        }
        emit linkObjectListMayHaveChanged();
    }
    if (action.type == UndoAction::AddStroke || action.type == UndoAction::RemoveStroke ||
        action.type == UndoAction::RemoveMultiple || action.type == UndoAction::TransformSelection ||
        action.type == UndoAction::ErasePartial ||
        action.type == UndoAction::RecolorStrokes) {
        // RecolorStrokes leaves the stroke set unchanged (only colours move),
        // so it gets the strokesChanged repaint but skips OCR dirty-marking
        // (text content is unaffected by colour).
        if (action.type != UndoAction::RecolorStrokes) {
            markOcrDirtyTiles(action);
            if (!m_document->isEdgeless())
                for (int p : collectAffectedPages(action)) m_ocrDirtyPages.insert(p);
        }
        emit strokesChanged();
    }
    if (!m_document->isEdgeless())
        for (int p : collectAffectedPages(action)) emit pageModified(p);
    update();
}

void DocumentViewport::redo()
{
    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    // Committing pushes onto the undo stack, which clears the redo stack, so an
    // active session makes this redo a no-op by design.
    commitHighlightAdjust();
    if (m_redoStack.isEmpty() || !m_document) return;

    UndoAction action = m_redoStack.pop();

    if (action.type == UndoAction::PageDelete) {
        // Re-remove pages in descending index order (Plan A2).
        QVector<UndoAction::DeletedPageSnapshot> snaps = action.deletedPages;
        std::sort(snaps.begin(), snaps.end(),
                  [](const UndoAction::DeletedPageSnapshot& a,
                     const UndoAction::DeletedPageSnapshot& b) { return a.index > b.index; });
        for (const auto& snap : snaps) {
            m_document->removePage(snap.index);
        }
        m_undoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        emit pageStructureChangedByUndo(qBound(0, action.focusPageIndex, m_document->pageCount() - 1));
        return;
    }

    if (action.type == UndoAction::PageInsert) {
        // Re-insert imported pages in ascending index order (Plan B).
        QVector<UndoAction::DeletedPageSnapshot> snaps = action.deletedPages;
        std::sort(snaps.begin(), snaps.end(),
                  [](const UndoAction::DeletedPageSnapshot& a,
                     const UndoAction::DeletedPageSnapshot& b) { return a.index < b.index; });
        for (const auto& snap : snaps) {
            m_document->restorePageFromSnapshot(snap.index, snap.pageJson);
        }
        m_undoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        int focus = snaps.isEmpty() ? action.focusPageIndex : snaps.first().index;
        emit pageStructureChangedByUndo(qBound(0, focus, m_document->pageCount() - 1));
        return;
    }

    if (action.type == UndoAction::PageGapsChange) {
        const auto& gaps = action.pageGapsChange;
        for (const auto& snap : gaps.pages) {
            if (m_document->replacePageFromSnapshot(snap.pageIndex, snap.after)) {
                invalidatePageLayoutCache();
                m_ocrDirtyPages.insert(snap.pageIndex);
            }
        }
        m_undoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        const int focus = gaps.focusPageIndex >= 0
            ? gaps.focusPageIndex
            : (gaps.pages.isEmpty() ? 0 : gaps.pages.first().pageIndex);
        emit pageStructureChangedByUndo(
            qBound(0, focus, m_document->pageCount() - 1));
        update();
        return;
    }

    if (action.type == UndoAction::PageMarginsChange) {
        const auto& snap = action.pageMarginsChange;
        if (m_document->replacePageFromSnapshot(snap.pageIndex, snap.after)) {
            invalidatePageLayoutCache();
            m_ocrDirtyPages.insert(snap.pageIndex);
        }
        m_undoStack.push(action);
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        emit pageStructureChangedByUndo(
            qBound(0, snap.pageIndex, m_document->pageCount() - 1));
        update();
        return;
    }

    bool isObjectAction = (action.type == UndoAction::ObjectInsert ||
                           action.type == UndoAction::ObjectDelete ||
                           action.type == UndoAction::ObjectMove ||
                           action.type == UndoAction::ObjectAffinityChange ||
                           action.type == UndoAction::ObjectResize ||
                           action.type == UndoAction::ObjectTextEdit ||
                           action.type == UndoAction::ObjectRegionChange ||
                           action.type == UndoAction::OcrLockChange ||
                           action.type == UndoAction::OcrConvertToTextBox);

    if (isObjectAction) {
        switch (action.type) {
            case UndoAction::OcrConvertToTextBox: {
                applyOcrConversion(action);
                break;
            }
            case UndoAction::ObjectInsert: {
                Page* c = getObjContainer(m_document, action, true);
                if (c) {
                    auto obj = InsertedObject::fromJson(action.objectData);
                    if (obj) {
                        if (dynamic_cast<ImageObject*>(obj.get())
                            && action.objectImageSnapshot.isNull()
                            && action.objectImageEncodedData.isEmpty()) {
                            m_document->flushPendingImageWrites();
                        }
                        const bool assetLoaded = obj->loadAssets(m_document->bundlePath());
                        if (!assetLoaded) {
                            if (auto* image = dynamic_cast<ImageObject*>(obj.get())) {
                                QImage recovery = action.objectImageSnapshot;
                                if (recovery.isNull() && !action.objectImageEncodedData.isEmpty()) {
                                    recovery.loadFromData(action.objectImageEncodedData);
                                }
                                if (!recovery.isNull()) {
                                    image->setSourceImage(recovery,
                                                          action.objectImageEncodedData,
                                                          action.objectImageFormat);
                                }
                            }
                        }
                        m_document->updateMaxObjectExtent(obj.get());
                        c->addObject(std::move(obj));
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectDelete: {
                deselectObjectById(action.objectId);
                if (m_hoveredObject && m_hoveredObject->id == action.objectId) {
                    m_hoveredObject = nullptr;
                }
                Page* c = getObjContainer(m_document, action, false);
                if (c) {
                    c->removeObject(action.objectId);
                    markObjDirty(m_document, action);
                    if (m_document->isEdgeless())
                        m_document->removeTileIfEmpty(action.objectTileCoord.first,
                                                      action.objectTileCoord.second);
                }
                m_document->recalculateMaxObjectExtent();
                break;
            }
            case UndoAction::ObjectMove: {
                bool crossContainer = m_document->isEdgeless()
                    ? (action.objectOldTile != action.objectNewTile)
                    : (action.objectOldPageIndex != action.objectNewPageIndex
                       && action.objectOldPageIndex >= 0 && action.objectNewPageIndex >= 0);
                if (crossContainer) {
                    Page* oldC = m_document->isEdgeless()
                        ? m_document->getTile(action.objectOldTile.first, action.objectOldTile.second)
                        : m_document->page(action.objectOldPageIndex);
                    if (oldC) {
                        auto obj = oldC->extractObject(action.objectId);
                        if (obj) {
                            obj->position = action.objectNewPosition;
                            Page* newC = m_document->isEdgeless()
                                ? m_document->getOrCreateTile(action.objectNewTile.first, action.objectNewTile.second)
                                : m_document->page(action.objectNewPageIndex);
                            if (newC) {
                                newC->addObject(std::move(obj));
                                if (m_document->isEdgeless())
                                    m_document->markTileDirty(action.objectNewTile);
                                else
                                    m_document->markPageDirty(action.objectNewPageIndex);
                            }
                            if (m_document->isEdgeless()) {
                                m_document->markTileDirty(action.objectOldTile);
                                m_document->removeTileIfEmpty(action.objectOldTile.first,
                                                              action.objectOldTile.second);
                            } else {
                                m_document->markPageDirty(action.objectOldPageIndex);
                            }
                        }
                    }
                } else {
                    Page* c = getObjContainer(m_document, action, false);
                    if (c) {
                        InsertedObject* obj = c->objectById(action.objectId);
                        if (obj) obj->position = action.objectNewPosition;
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectAffinityChange: {
                Page* c = getObjContainer(m_document, action, false);
                if (c) {
                    c->updateObjectAffinity(action.objectId, action.objectNewAffinity);
                    markObjDirty(m_document, action);
                }
                break;
            }
            case UndoAction::ObjectResize: {
                Page* c = nullptr;
                const bool crossTile = m_document->isEdgeless()
                    && action.objectOldTile != action.objectNewTile;
                std::unique_ptr<InsertedObject> movedObject;
                Page* sourceTile = nullptr;
                if (crossTile) {
                    sourceTile = m_document->getTile(
                        action.objectOldTile.first,
                        action.objectOldTile.second);
                    if (sourceTile)
                        movedObject =
                            sourceTile->extractObject(action.objectId);
                } else {
                    c = getObjContainer(m_document, action, false);
                }
                InsertedObject* obj = movedObject
                    ? movedObject.get()
                    : (c ? c->objectById(action.objectId) : nullptr);
                if (obj) {
                    if (action.objectHasTextBoxState) {
                        if (auto* textBox =
                                dynamic_cast<TextBoxObject*>(obj)) {
                            textBox->applyState(
                                action.objectNewTextBoxState);
                        }
                    } else {
                        obj->position = action.objectNewPosition;
                        obj->size = action.objectNewSize;
                        obj->rotation = action.objectNewRotation;
                    }
                    if (obj->type() == "image") {
                        if (auto* img = dynamic_cast<ImageObject*>(obj))
                            img->maintainAspectRatio =
                                action.objectNewAspectLock;
                    }
                }
                if (movedObject) {
                    Page* newTile = m_document->getOrCreateTile(
                        action.objectNewTile.first,
                        action.objectNewTile.second);
                    if (newTile) {
                        newTile->addObject(std::move(movedObject));
                        m_document->markTileDirty(action.objectOldTile);
                        m_document->markTileDirty(action.objectNewTile);
                        m_document->removeTileIfEmpty(
                            action.objectOldTile.first,
                            action.objectOldTile.second);
                    } else if (sourceTile) {
                        if (action.objectHasTextBoxState) {
                            if (auto* textBox =
                                    dynamic_cast<TextBoxObject*>(
                                        movedObject.get())) {
                                textBox->applyState(
                                    action.objectOldTextBoxState);
                            }
                        } else {
                            movedObject->position =
                                action.objectOldPosition;
                            movedObject->size = action.objectOldSize;
                            movedObject->rotation =
                                action.objectOldRotation;
                        }
                        sourceTile->addObject(std::move(movedObject));
                    }
                } else if (c) {
                    markObjDirty(m_document, action);
                }
                break;
            }
            case UndoAction::ObjectTextEdit: {
                if (m_document->isEdgeless()
                    && action.objectOldTile != action.objectNewTile) {
                    Page* source = m_document->getTile(
                        action.objectOldTile.first,
                        action.objectOldTile.second);
                    std::unique_ptr<InsertedObject> moved =
                        source ? source->extractObject(action.objectId)
                               : nullptr;
                    if (moved) {
                        if (auto* textBox =
                                dynamic_cast<TextBoxObject*>(moved.get())) {
                            textBox->applyState(
                                action.objectNewTextBoxState);
                        }
                        Page* target = m_document->getOrCreateTile(
                            action.objectNewTile.first,
                            action.objectNewTile.second);
                        if (target) {
                            target->addObject(std::move(moved));
                            m_document->markTileDirty(
                                action.objectOldTile);
                            m_document->markTileDirty(
                                action.objectNewTile);
                            m_document->removeTileIfEmpty(
                                action.objectOldTile.first,
                                action.objectOldTile.second);
                        } else {
                            if (auto* textBox =
                                    dynamic_cast<TextBoxObject*>(
                                        moved.get())) {
                                textBox->applyState(
                                    action.objectOldTextBoxState);
                            }
                            source->addObject(std::move(moved));
                        }
                    }
                } else {
                    Page* c = getObjContainer(
                        m_document, action, false);
                    if (c) {
                        InsertedObject* obj =
                            c->objectById(action.objectId);
                        if (auto* tbox =
                                dynamic_cast<TextBoxObject*>(obj)) {
                            tbox->applyState(
                                action.objectNewTextBoxState);
                        }
                        markObjDirty(m_document, action);
                    }
                }
                break;
            }
            case UndoAction::ObjectRegionChange: {
                applyObjectRegionChange(m_document, action, false);
                m_document->recalculateMaxObjectExtent();
                break;
            }
            case UndoAction::OcrLockChange: {
                if (m_document->isEdgeless()) {
                    for (const auto& coord : m_document->allLoadedTileCoords()) {
                        Page* tile = m_document->getTile(coord.first, coord.second);
                        if (!tile) continue;
                        bool modified = false;
                        for (const auto& oid : action.ocrLockObjectIds) {
                            InsertedObject* obj = tile->objectById(oid);
                            if (auto* ocr = dynamic_cast<OcrTextObject*>(obj)) {
                                ocr->ocrLocked = action.ocrLockNewState;
                                modified = true;
                            }
                        }
                        if (modified)
                            m_document->markTileDirty(coord);
                    }
                } else {
                    Page* c = m_document->page(action.objectPageIndex);
                    if (c) {
                        for (const auto& oid : action.ocrLockObjectIds) {
                            InsertedObject* obj = c->objectById(oid);
                            if (auto* ocr = dynamic_cast<OcrTextObject*>(obj))
                                ocr->ocrLocked = action.ocrLockNewState;
                        }
                        m_document->markPageDirty(action.objectPageIndex);
                    }
                }
                break;
            }
            default: break;
        }
    } else if (action.type == UndoAction::TransformSelection
               || action.type == UndoAction::ErasePartial) {
        // Same payload as TransformSelection; see the undo branch.
        // Remove original strokes (redo the remove)
        for (const auto& seg : action.removedSegments) {
            Page* c = getContainer(m_document, seg, false);
            if (!c) continue;
            VectorLayer* layer = c->layer(segmentLayerIndex(action, seg));
            if (layer) layer->removeStroke(seg.stroke.id);
            markGpuAwareSegDirty(seg);
            tryRemoveEmptyTile(m_document, seg);
        }
        // Add transformed strokes (redo the add), at their recorded slot if any
        for (const auto& seg : inDrawOrder(action.addedSegments)) {
            Page* c = getContainer(m_document, seg, true);
            if (!c) continue;
            const int layerIndex = segmentLayerIndex(action, seg);
            while (c->layerCount() <= layerIndex)
                c->addLayer(QString("Layer %1").arg(c->layerCount() + 1));
            VectorLayer* layer = c->layer(layerIndex);
            if (layer) restoreStroke(layer, seg);
            markGpuAwareSegDirty(seg);
        }
    } else if (action.type == UndoAction::RecolorStrokes) {
        // In-place re-apply of the stored target color, preserving each
        // stroke's existing alpha (matches recolorLassoSelection's policy).
        QSet<QString> actionIds;
        actionIds.reserve(action.segments.size());
        for (const auto& seg : action.segments) {
            actionIds.insert(seg.stroke.id);
            Page* c = getContainer(m_document, seg, /*createIfMissing*/false);
            if (!c) continue;
            VectorLayer* layer = c->layer(action.layerIndex);
            if (!layer) continue;
            QVector<VectorStroke>& strokes = layer->strokes();
            for (VectorStroke& s : strokes) {
                if (s.id == seg.stroke.id) {
                    QColor cnew = action.recolorNewColor;
                    cnew.setAlpha(s.color.alpha());
                    s.color = cnew;
                    break;
                }
            }
            layer->invalidateStrokeCache();
            markGpuAwareSegDirty(seg);
        }
        // Mirror the layer patch into the lasso selection overlay (see undo()
        // for the full rationale). Single colour source here, alpha kept per-
        // stroke to preserve marker / highlighter opacity.
        if (m_lassoSelection.isValid() && !m_lassoSelection.selectedStrokes.isEmpty()) {
            bool patched = false;
            for (VectorStroke& s : m_lassoSelection.selectedStrokes) {
                if (actionIds.contains(s.id)) {
                    QColor cnew = action.recolorNewColor;
                    cnew.setAlpha(s.color.alpha());
                    s.color = cnew;
                    patched = true;
                }
            }
            if (patched) {
                m_selectionStrokeCache = QPixmap();
                m_selectionCacheDirty = true;
            }
        }
    } else {
        for (const auto& seg : action.segments) {
            Page* c = getContainer(m_document, seg,
                                   action.type == UndoAction::AddStroke);
            if (!c) continue;
            const int layerIndex = segmentLayerIndex(action, seg);
            while (c->layerCount() <= layerIndex)
                c->addLayer(QString("Layer %1").arg(c->layerCount() + 1));
            VectorLayer* layer = c->layer(layerIndex);
            if (!layer) continue;

            switch (action.type) {
                case UndoAction::AddStroke:
                    layer->addStroke(seg.stroke);
                    markGpuAwareSegDirty(seg);
                    break;
                case UndoAction::RemoveStroke:
                case UndoAction::RemoveMultiple:
                    layer->removeStroke(seg.stroke.id);
                    markGpuAwareSegDirty(seg);
                    tryRemoveEmptyTile(m_document, seg);
                    break;
                default: break;
            }
        }
    }

    // Auto-navigate if the action's page differs from current view (paged mode)
    if (!m_document->isEdgeless()) {
        int actionPage = -1;
        if (!action.segments.isEmpty())
            actionPage = action.segments.first().pageIndex;
        else if (!action.addedSegments.isEmpty())
            actionPage = action.addedSegments.first().pageIndex;
        else if (action.objectPageIndex >= 0)
            actionPage = action.objectPageIndex;
        else if (action.objectNewPageIndex >= 0)
            actionPage = action.objectNewPageIndex;
        if (actionPage >= 0 && !visiblePages().contains(actionPage))
            scrollToPage(actionPage);
    }

    m_undoStack.push(action);
    emit undoAvailableChanged(canUndo());
    emit redoAvailableChanged(canRedo());
    emit documentModified();
    if (UndoAction::affectsTextLayout(action.type)) {
        emit textBoxLayoutCommitted();
    }
    if (action.type == UndoAction::ObjectInsert || action.type == UndoAction::ObjectDelete) {
        // Phase M.9: refresh the single container this action touches.
        if (m_document->isEdgeless()) {
            m_document->refreshLinkOutlineFor(action.objectTileCoord);
        } else if (action.objectPageIndex >= 0) {
            m_document->refreshLinkOutlineFor(action.objectPageIndex);
        }
        emit linkObjectListMayHaveChanged();
    }
    if (action.type == UndoAction::AddStroke || action.type == UndoAction::RemoveStroke ||
        action.type == UndoAction::RemoveMultiple || action.type == UndoAction::TransformSelection ||
        action.type == UndoAction::ErasePartial ||
        action.type == UndoAction::RecolorStrokes) {
        // RecolorStrokes leaves the stroke set unchanged (only colours move),
        // so it gets the strokesChanged repaint but skips OCR dirty-marking
        // (text content is unaffected by colour).
        if (action.type != UndoAction::RecolorStrokes) {
            markOcrDirtyTiles(action);
            if (!m_document->isEdgeless())
                for (int p : collectAffectedPages(action)) m_ocrDirtyPages.insert(p);
        }
        emit strokesChanged();
    }
    if (!m_document->isEdgeless())
        for (int p : collectAffectedPages(action)) emit pageModified(p);
    update();
}

bool DocumentViewport::canUndo() const
{
    return !m_undoStack.isEmpty();
}

bool DocumentViewport::canRedo() const
{
    return !m_redoStack.isEmpty();
}

// ===== Object Undo Helpers (unified) =====

void DocumentViewport::pushObjectInsertUndo(InsertedObject* obj, int pageIndex,
                                            Document::TileCoord tileCoord)
{
    if (!obj) return;

    UndoAction action;
    action.type = UndoAction::ObjectInsert;
    if (auto* image = dynamic_cast<ImageObject*>(obj)) {
        action.objectData = image->toJsonWithoutRecoveryData();
        action.objectImageEncodedData = image->encodedAssetData();
        action.objectImageFormat = image->assetFormat();
        if (action.objectImageEncodedData.isEmpty()) {
            action.objectImageSnapshot = image->pixmap().toImage();
        }
    } else {
        action.objectData = obj->toJson();
    }
    action.objectId = obj->id;
    if (m_document && m_document->isEdgeless()) {
        action.objectTileCoord = tileCoord;
    } else {
        action.objectPageIndex = (pageIndex >= 0) ? pageIndex : m_currentPageIndex;
    }
    pushUndoAction(action);
}

void DocumentViewport::pushObjectDeleteUndo(InsertedObject* obj, int pageIndex,
                                            Document::TileCoord tileCoord)
{
    if (!obj) return;

    UndoAction action;
    action.type = UndoAction::ObjectDelete;
    if (auto* image = dynamic_cast<ImageObject*>(obj)) {
        action.objectData = image->toJsonWithoutRecoveryData();
        action.objectImageEncodedData = image->encodedAssetData();
        action.objectImageFormat = image->assetFormat();
        if (action.objectImageEncodedData.isEmpty()) {
            action.objectImageSnapshot = image->pixmap().toImage();
        }
    } else {
        action.objectData = obj->toJson();
    }
    action.objectId = obj->id;
    if (m_document && m_document->isEdgeless()) {
        action.objectTileCoord = tileCoord;
    } else {
        action.objectPageIndex = (pageIndex >= 0) ? pageIndex : m_currentPageIndex;
    }
    pushUndoAction(action);
}

void DocumentViewport::pushObjectMoveUndo(InsertedObject* obj, const QPointF& oldPos,
                                          int pageIndex,
                                          Document::TileCoord oldTile,
                                          Document::TileCoord newTile,
                                          int oldPageIndex,
                                          int newPageIndex)
{
    if (!obj) return;

    UndoAction action;
    action.type = UndoAction::ObjectMove;
    action.objectId = obj->id;
    action.objectOldPosition = oldPos;
    action.objectNewPosition = obj->position;
    if (m_document && m_document->isEdgeless()) {
        action.objectOldTile = oldTile;
        action.objectNewTile = newTile;
        action.objectTileCoord = newTile;
    } else {
        int idx = (pageIndex >= 0) ? pageIndex : m_currentPageIndex;
        action.objectPageIndex = idx;
        action.objectOldPageIndex = (oldPageIndex >= 0) ? oldPageIndex : idx;
        action.objectNewPageIndex = (newPageIndex >= 0) ? newPageIndex : idx;
    }
    pushUndoAction(action);
}

void DocumentViewport::pushObjectResizeUndo(InsertedObject* obj,
                                            const QPointF& oldPos,
                                            const QSizeF& oldSize,
                                            qreal oldRotation,
                                            bool oldAspectLock,
                                            const TextBoxState* oldTextBoxState)
{
    if (!obj) return;

    UndoAction action;
    action.type = UndoAction::ObjectResize;
    action.objectId = obj->id;
    if (auto* image = dynamic_cast<ImageObject*>(obj)) {
        action.objectData = image->toJsonWithoutRecoveryData();
    } else {
        action.objectData = obj->toJson();
    }
    action.objectOldPosition = oldPos;
    action.objectNewPosition = obj->position;
    action.objectOldSize = oldSize;
    action.objectNewSize = obj->size;
    action.objectOldRotation = oldRotation;
    action.objectNewRotation = obj->rotation;
    action.objectOldAspectLock = oldAspectLock;
    if (oldTextBoxState) {
        if (auto* textBox = dynamic_cast<TextBoxObject*>(obj)) {
            action.objectHasTextBoxState = true;
            action.objectOldTextBoxState = *oldTextBoxState;
            action.objectNewTextBoxState = textBox->captureState();
        }
    }
    if (obj->type() == "image") {
        if (auto* img = dynamic_cast<ImageObject*>(obj))
            action.objectNewAspectLock = img->maintainAspectRatio;
    } else {
        action.objectNewAspectLock = oldAspectLock;
    }
    if (m_document && m_document->isEdgeless()) {
        action.objectOldTile = m_dragObjectTileCoord;
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(obj->id)) {
                action.objectTileCoord = coord;
                action.objectNewTile = coord;
                break;
            }
        }
    } else {
        action.objectPageIndex = m_resizeObjectPageIndex >= 0
            ? m_resizeObjectPageIndex : m_currentPageIndex;
    }
    pushUndoAction(action);
}

void DocumentViewport::pushObjectAffinityUndo(InsertedObject* obj, int oldAffinity)
{
    if (!obj) return;

    UndoAction action;
    action.type = UndoAction::ObjectAffinityChange;
    action.objectId = obj->id;
    action.objectOldAffinity = oldAffinity;
    action.objectNewAffinity = obj->getLayerAffinity();
    if (m_document && m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(obj->id)) {
                action.objectTileCoord = coord;
                break;
            }
        }
    } else {
        action.objectPageIndex = m_currentPageIndex;
    }
    pushUndoAction(action);
}

void DocumentViewport::pushObjectTextEditUndo(
    TextBoxObject* obj, const TextBoxState& oldState,
    const TextBoxState& newState, int pageIndex,
    Document::TileCoord oldTile, Document::TileCoord newTile)
{
    if (!obj)
        return;

    UndoAction action;
    action.type = UndoAction::ObjectTextEdit;
    action.objectId = obj->id;
    action.objectData = obj->toJson();
    action.objectHasTextBoxState = true;
    action.objectOldTextBoxState = oldState;
    action.objectNewTextBoxState = newState;
    action.objectPageIndex = pageIndex;
    action.objectOldTile = oldTile;
    action.objectNewTile = newTile;
    action.objectTileCoord = newTile;
    pushUndoAction(action);
}

void DocumentViewport::pushObjectRegionChangeUndo(
    LinkObject* obj,
    const HighlightRegion& oldRegion, const QPointF& oldPosition,
    const QSizeF& oldSize, const QColor& oldIconColor, int pageIndex,
    Document::TileCoord oldTile, Document::TileCoord newTile)
{
    if (!obj)
        return;

    UndoAction action;
    action.type = UndoAction::ObjectRegionChange;
    action.objectId = obj->id;
    action.objectOldRegion = oldRegion;
    action.objectNewRegion = obj->region;
    action.objectOldIconColor = oldIconColor;
    action.objectNewIconColor = obj->iconColor;
    action.objectOldPosition = oldPosition;
    action.objectNewPosition = obj->position;
    action.objectOldSize = oldSize;
    action.objectNewSize = obj->size;
    action.objectPageIndex = pageIndex;
    action.objectOldTile = oldTile;
    action.objectNewTile = newTile;
    action.objectTileCoord = newTile;
    pushUndoAction(action);
}

void DocumentViewport::pushOcrLockUndo(const QVector<QString>& objectIds, bool newState)
{
    if (objectIds.isEmpty()) return;

    UndoAction action;
    action.type = UndoAction::OcrLockChange;
    action.ocrLockObjectIds = objectIds;
    action.ocrLockNewState = newState;
    if (m_document && m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(objectIds.first())) {
                action.objectTileCoord = coord;
                break;
            }
        }
    } else {
        action.objectPageIndex = m_currentPageIndex;
    }
    pushUndoAction(action);
    emit documentModified();
}

// -----------------------------------------------------------------------------
// findPageContainingObject - Phase O3.5.3
// Helper to find the Page (or tile) containing a given object.
// -----------------------------------------------------------------------------
Page* DocumentViewport::findPageContainingObject(InsertedObject* obj, Document::TileCoord* outTileCoord)
{
    if (!m_document || !obj) return nullptr;
    
    if (m_document->isEdgeless()) {
        // Search all loaded tiles
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(obj->id)) {
                if (outTileCoord) *outTileCoord = coord;
                return tile;
            }
        }
        return nullptr;
    } else {
        // Paged mode: object should be on current page
        if (outTileCoord) *outTileCoord = {0, 0};
        return m_document->page(m_currentPageIndex);
    }
}

// -----------------------------------------------------------------------------
// markLinkContainerDirtyAndRefreshOutline
// Centralised dirty-mark + outline-cache-refresh used by every code path that
// mutates a LinkObject's markdown slots. Keeping this in one helper prevents
// the "(missing note)" sidebar drift that previously occurred when one path
// (clearLinkSlot) forgot to refresh the outline cache after the others did.
// -----------------------------------------------------------------------------
void DocumentViewport::markLinkContainerDirtyAndRefreshOutline(LinkObject* link)
{
    if (!link || !m_document) return;

    Document::TileCoord tileCoord{};
    Page* page = findPageContainingObject(link, &tileCoord);
    if (!page) return;

    if (m_document->isEdgeless()) {
        markLinkContainerDirty(0, tileCoord);
    } else {
        // Use cached UUID→index lookup (O(1) from Phase C.0.2)
        markLinkContainerDirty(m_document->pageIndexByUuid(page->uuid), tileCoord);
    }
}

void DocumentViewport::markLinkContainerDirty(int pageIndex,
                                              Document::TileCoord tileCoord)
{
    if (!m_document) return;

    if (m_document->isEdgeless()) {
        m_document->markTileDirty(tileCoord);
        m_document->refreshLinkOutlineFor(tileCoord);
    } else if (pageIndex >= 0) {
        m_document->markPageDirty(pageIndex);
        m_document->refreshLinkOutlineFor(pageIndex);
    }
}

// -----------------------------------------------------------------------------
// getMaxAffinity - Phase O3.5.3
// Returns the maximum valid affinity value (layerCount - 1).
// -----------------------------------------------------------------------------
int DocumentViewport::getMaxAffinity() const
{
    if (!m_document) return 0;
    
    if (m_document->isEdgeless()) {
        return m_document->edgelessLayerCount() - 1;
    } else {
        Page* page = m_document->page(m_currentPageIndex);
        if (page) {
            return page->layerCount() - 1;
        }
        return 0;
    }
}

// ===== Performance Instrumentation =====

