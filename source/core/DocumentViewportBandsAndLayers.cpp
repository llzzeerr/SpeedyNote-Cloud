// ============================================================================
// DocumentViewport - PDF blank bands, layers and diagnostics
// ============================================================================
// Inserted white PDF page bands, layer management, performance instrumentation, gesture snapshots and rendering helpers.
// ============================================================================

// ============================================================================
// DocumentViewport - Implementation
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.1)
// ============================================================================

#include "DocumentViewport.h"
#include "ViewportObjectHelpers.h"
#include "../gpu/GpuTileGeometry.h"
#include "ObjectConstraints.h"      // Page containment for inserted objects
#include "TouchGestureHandler.h"
// Note: ShortcutManager.h no longer needed here - all shortcuts handled by MainWindow
#include "../layers/VectorLayer.h"
#include "../pdf/PdfProvider.h"     // Use abstract interface, not concrete impl
#include "../objects/OcrTextObject.h"  // Phase 1D: OCR text object deletion
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "../gpu/GpuBackgroundItem.h"
#include "../gpu/GpuOverlayWidget.h"
#endif
#ifdef Q_OS_IOS
#include "../ios/IOSTouchTracker.h"
#endif


#include <QPainter>
#include <QFont>
#include "../compat/qt_compat.h"  // Qt5/Qt6 input device shims
#include <QtMath>     // For qPow
#include <QtConcurrent>   // For async PDF rendering
#include <QThreadStorage> // For thread-local PDF provider caching
#include <cmath>      // For std::floor, std::ceil
#include <algorithm>  // For std::remove_if
#include <limits>
#include <climits>    // For INT_MIN (Phase O3.5.5: affinity filtering)
#include <set>        // For touched-container tracking (Phase M.9)
#include <QSet>       // For efficient ID lookup in eraseAt
#include <QThread>    // GUI-thread check when caching GPU scene revisions
#include <cstdlib>    // For std::malloc / std::free in the GPU raster pool
#include <cstring>    // For std::memcpy in makeGpuTileWritable
#include <mutex>
#include <QScreen>         // For refresh rate in the perf HUD context
#include "PageTransferMime.h"



// ============================================================================
// PDF blank bands (inserted white horizontal gaps inside a PDF page)
// ============================================================================

namespace {

/// Shift every stroke point and object whose vertical position lies at or
/// below `boundaryPageY` by `delta` logical pixels.
void shiftPdfPageContentBelow(Page* page, qreal boundaryPageY, qreal delta)
{
    if (!page || qFuzzyIsNull(delta)) return;
    for (auto& layerPtr : page->vectorLayers) {
        if (!layerPtr) continue;
        bool layerChanged = false;
        for (VectorStroke& stroke : layerPtr->strokes()) {
            bool strokeChanged = false;
            for (StrokePoint& pt : stroke.points) {
                if (pt.pos.y() >= boundaryPageY) {
                    pt.pos.setY(pt.pos.y() + delta);
                    strokeChanged = true;
                }
            }
            if (strokeChanged) {
                stroke.updateBoundingBox();
                layerChanged = true;
            }
        }
        if (layerChanged) {
            layerPtr->releaseStrokeCache();
        }
    }
    for (auto& obj : page->objects) {
        if (!obj) continue;
        const qreal centerY = obj->position.y() + obj->size.height() * 0.5;
        if (centerY >= boundaryPageY) {
            obj->position.setY(obj->position.y() + delta);
        }
    }
}

} // namespace

bool DocumentViewport::pageSupportsBlankBands(const Page* page)
{
    if (!page) return false;
    if (page->backgroundType == Page::BackgroundType::Custom) return false;
    if (page->backgroundType == Page::BackgroundType::PDF) {
        return page->pdfPageNumber >= 0;
    }
    return true;
}

QVector<Page::PdfGap> DocumentViewport::pdfGaps(int pageIndex) const
{
    if (!m_document) return {};
    const Page* p = m_document->page(pageIndex);
    return pageSupportsBlankBands(p) ? p->pdfGaps : QVector<Page::PdfGap>();
}

bool DocumentViewport::insertPdfGap(int pageIndex, qreal pdfY, qreal height)
{
    return insertPdfGapOnPages(QList<int>{pageIndex}, pdfY, height);
}

bool DocumentViewport::insertPdfGapOnPages(const QList<int>& pageIndexes,
                                           qreal pdfY, qreal height)
{
    if (!m_document || m_document->isEdgeless()) return false;
    if (!std::isfinite(pdfY) || !std::isfinite(height)) return false;
    if (height <= 0.0) return false;
    const qreal h = qMin<qreal>(height, 4096.0);

    QSet<int> seen;
    QSizeF referenceBase;
    bool haveReference = false;
    QVector<QPair<int, QJsonObject>> befores;

    for (int idx : pageIndexes) {
        if (seen.contains(idx)) continue;
        seen.insert(idx);
        if (idx < 0 || idx >= m_document->pageCount()) continue;
        Page* page = m_document->page(idx);
        if (!page || !pageSupportsBlankBands(page)) {
            continue;
        }
        const QSizeF baseSize = page->pdfBaseRect().size();
        if (!haveReference) {
            referenceBase = baseSize;
            haveReference = true;
        } else if (!qFuzzyCompare(baseSize.width() + 1.0, referenceBase.width() + 1.0)
                   || !qFuzzyCompare(baseSize.height() + 1.0, referenceBase.height() + 1.0)) {
            // Multi-page batch only applies to pages sharing the same PDF layout.
            continue;
        }

        const qreal y = qBound<qreal>(0.0, pdfY, baseSize.height());
        // Boundary in the CURRENT page mapping: every note at or below this
        // line belongs to the PDF content that is pushed down by the new band.
        const qreal boundary = page->pdfYToPageY(y);
        befores.append(qMakePair(idx, page->toJson()));

        int insertAt = 0;
        while (insertAt < page->pdfGaps.size()
               && page->pdfGaps[insertAt].y <= y) {
            ++insertAt;
        }
        Page::PdfGap gap;
        gap.y = y;
        gap.height = h;
        page->pdfGaps.insert(insertAt, gap);

        shiftPdfPageContentBelow(page, boundary, h);
        const QSizeF newSize(page->size.width(), page->size.height() + h);
        m_document->setPageSize(idx, newSize);
        page->modified = true;
        page->ocrDirty = true;
        m_document->markPageDirty(idx);
        m_ocrDirtyPages.insert(idx);
    }

    if (befores.isEmpty()) return false;

    invalidatePageLayoutCache();
    for (const auto& entry : befores) {
        emit pageModified(entry.first);
    }
    pushPdfGapsUndoFromSnapshots(befores, befores.first().first);
    update();
    return true;
}

bool DocumentViewport::applyPdfGapHeightRaw(int pageIndex, int gapIndex, qreal newHeight)
{
    if (!m_document || m_document->isEdgeless()) return false;
    Page* page = m_document->page(pageIndex);
    if (!page || !pageSupportsBlankBands(page)) return false;
    if (gapIndex < 0 || gapIndex >= page->pdfGaps.size()) return false;
    if (!std::isfinite(newHeight)) return false;
    const qreal clamped = qBound<qreal>(1.0, newHeight, 4096.0);
    const qreal oldHeight = page->pdfGaps[gapIndex].height;
    const qreal delta = clamped - oldHeight;
    if (qFuzzyIsNull(delta)) return false;

    // Bottom edge of this band in the current mapping. Anything at or below
    // it moves with the band's bottom edge.
    qreal bandTop = page->pdfMargins.top();
    qreal prevY = 0.0;
    for (int i = 0; i <= gapIndex; ++i) {
        const Page::PdfGap& g = page->pdfGaps[i];
        bandTop += qMax<qreal>(0.0, g.y - prevY);
        if (i == gapIndex) {
            break;
        }
        bandTop += qMax<qreal>(0.0, g.height);
        prevY = g.y;
    }
    const qreal boundary = bandTop + oldHeight;

    shiftPdfPageContentBelow(page, boundary, delta);
    page->pdfGaps[gapIndex].height = clamped;
    const QSizeF newSize(page->size.width(), page->size.height() + delta);
    m_document->setPageSize(pageIndex, newSize);
    page->modified = true;
    page->ocrDirty = true;
    m_document->markPageDirty(pageIndex);
    m_ocrDirtyPages.insert(pageIndex);
    invalidatePageLayoutCache();
    update();
    return true;
}

bool DocumentViewport::setPdfGapHeight(int pageIndex, int gapIndex, qreal height)
{
    if (!m_document || m_document->isEdgeless()) return false;
    Page* page = m_document->page(pageIndex);
    if (!page || !pageSupportsBlankBands(page)
        || gapIndex < 0 || gapIndex >= page->pdfGaps.size()) {
        return false;
    }
    const QJsonObject before = page->toJson();
    if (!applyPdfGapHeightRaw(pageIndex, gapIndex, height)) {
        return false;
    }
    pushPdfGapsUndoFromSnapshots({qMakePair(pageIndex, before)}, pageIndex);
    emit pageModified(pageIndex);
    return true;
}

bool DocumentViewport::removePdfGap(int pageIndex, int gapIndex)
{
    if (!m_document || m_document->isEdgeless()) return false;
    Page* page = m_document->page(pageIndex);
    if (!page || !pageSupportsBlankBands(page)
        || gapIndex < 0 || gapIndex >= page->pdfGaps.size()) {
        return false;
    }
    const Page::PdfGap gap = page->pdfGaps[gapIndex];
    const qreal oldHeight = qMax<qreal>(0.0, gap.height);
    const QJsonObject before = page->toJson();

    qreal bandTop = page->pdfMargins.top();
    qreal prevY = 0.0;
    for (int i = 0; i <= gapIndex; ++i) {
        const Page::PdfGap& g = page->pdfGaps[i];
        bandTop += qMax<qreal>(0.0, g.y - prevY);
        if (i == gapIndex) {
            break;
        }
        bandTop += qMax<qreal>(0.0, g.height);
        prevY = g.y;
    }
    const qreal boundary = bandTop + oldHeight;

    shiftPdfPageContentBelow(page, boundary, -oldHeight);
    page->pdfGaps.removeAt(gapIndex);
    const QSizeF newSize(page->size.width(),
                         qMax<qreal>(1.0, page->size.height() - oldHeight));
    m_document->setPageSize(pageIndex, newSize);
    page->modified = true;
    page->ocrDirty = true;
    m_document->markPageDirty(pageIndex);
    m_ocrDirtyPages.insert(pageIndex);
    invalidatePageLayoutCache();
    pushPdfGapsUndoFromSnapshots({qMakePair(pageIndex, before)}, pageIndex);
    emit pageModified(pageIndex);
    update();
    return true;
}

void DocumentViewport::pushPdfGapsUndoFromSnapshots(
    const QVector<QPair<int, QJsonObject>>& befores, int focusPageIndex)
{
    if (!m_document || befores.isEmpty()) return;
    UndoAction action;
    action.type = UndoAction::PageGapsChange;
    action.pageGapsChange.focusPageIndex =
        focusPageIndex >= 0 ? focusPageIndex : befores.first().first;
    for (const auto& entry : befores) {
        Page* page = m_document->page(entry.first);
        if (!page) continue;
        UndoAction::PageMarginsSnapshot snap;
        snap.pageIndex = entry.first;
        snap.before = entry.second;
        snap.after = page->toJson();
        action.pageGapsChange.pages.append(snap);
    }
    if (!action.pageGapsChange.pages.isEmpty()) {
        pushUndoAction(action);
    }
}

void DocumentViewport::setPdfGapEditMode(bool enabled)
{
    if (m_pdfGapEditMode == enabled) return;
    m_pdfGapEditMode = enabled;
    if (!enabled) {
        m_pdfGapDragPage = -1;
        m_pdfGapDragIndex = -1;
        m_pdfGapDragBeforeJson = QJsonObject();
        updateHighlighterCursor();
    } else {
        setCursor(Qt::CrossCursor);
    }
    update();
    emit pdfGapEditModeChanged(enabled);
}

int DocumentViewport::pdfGapAtPagePoint(int pageIndex, const QPointF& pagePoint) const
{
    if (!m_document) return -1;
    const Page* page = m_document->page(pageIndex);
    if (!page || !pageSupportsBlankBands(page)) return -1;
    if (pagePoint.x() < 0.0 || pagePoint.x() > page->size.width()) return -1;
    qreal bandTop = page->pdfMargins.top();
    qreal prevY = 0.0;
    for (int i = 0; i < page->pdfGaps.size(); ++i) {
        const Page::PdfGap& g = page->pdfGaps[i];
        bandTop += qMax<qreal>(0.0, g.y - prevY);
        const qreal bandBottom = bandTop + qMax<qreal>(0.0, g.height);
        if (pagePoint.y() >= bandTop && pagePoint.y() <= bandBottom) {
            return i;
        }
        bandTop = bandBottom;
        prevY = g.y;
    }
    return -1;
}

QRectF DocumentViewport::pdfGapDeleteButtonRect(int pageIndex, int gapIndex) const
{
    if (!m_document) return QRectF();
    const Page* page = m_document->page(pageIndex);
    if (!page || !pageSupportsBlankBands(page)
        || gapIndex < 0 || gapIndex >= page->pdfGaps.size()) {
        return QRectF();
    }
    qreal bandTop = page->pdfMargins.top();
    qreal prevY = 0.0;
    for (int i = 0; i <= gapIndex; ++i) {
        const Page::PdfGap& g = page->pdfGaps[i];
        bandTop += qMax<qreal>(0.0, g.y - prevY);
        if (i == gapIndex) {
            // Keep the × roughly 18 screen pixels across at any zoom level.
            const qreal zoom = qMax<qreal>(0.1, m_zoomLevel);
            const qreal size = qMin<qreal>(18.0 / zoom,
                                           qMax<qreal>(0.0, g.height - 8.0));
            const qreal margin = 6.0 / zoom;
            const qreal right = page->size.width();
            return QRectF(right - margin - size, bandTop + margin, size, size);
        }
        bandTop += qMax<qreal>(0.0, g.height);
        prevY = g.y;
    }
    return QRectF();
}

void DocumentViewport::drawPdfGapEditOverlay(QPainter& painter)
{
    if (!m_pdfGapEditMode || !m_document || m_document->isEdgeless()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QVector<int> visible = visiblePages();
    for (int pageIdx : visible) {
        Page* page = m_document->page(pageIdx);
        if (!page || !pageSupportsBlankBands(page)
            || page->pdfGaps.isEmpty()) {
            continue;
        }
        qreal bandTop = page->pdfMargins.top();
        qreal prevY = 0.0;
        for (int gi = 0; gi < page->pdfGaps.size(); ++gi) {
            const Page::PdfGap& g = page->pdfGaps[gi];
            bandTop += qMax<qreal>(0.0, g.y - prevY);
            const qreal bandBottom = bandTop + qMax<qreal>(0.0, g.height);
            const QPointF vpTopLeft = pageToViewport(
                pageIdx, QPointF(0.0, bandTop));
            const QPointF vpBottomRight = pageToViewport(
                pageIdx, QPointF(page->size.width(), bandBottom));
            const QRectF vpRect = QRectF(vpTopLeft, vpBottomRight).normalized();
            const bool active = (m_pdfGapDragPage == pageIdx && m_pdfGapDragIndex == gi);
            painter.fillRect(vpRect, active ? QColor(0, 122, 255, 80)
                                            : QColor(0, 122, 255, 40));
            QPen pen(QColor(0, 122, 255), 1.5, Qt::DashLine);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(vpRect);
            // Bottom edge is the drag handle.
            QPen handlePen(QColor(0, 100, 220), 3.0, Qt::SolidLine);
            painter.setPen(handlePen);
            painter.drawLine(QPointF(vpRect.left(), vpRect.bottom()),
                             QPointF(vpRect.right(), vpRect.bottom()));

            // Explicit delete handle: no right-click deletion any more.
            const QRectF btnPage = pdfGapDeleteButtonRect(pageIdx, gi);
            if (!btnPage.isEmpty()) {
                const QPointF bTL = pageToViewport(pageIdx, btnPage.topLeft());
                const QPointF bBR = pageToViewport(pageIdx, btnPage.bottomRight());
                const QRectF btnVp = QRectF(bTL, bBR).normalized();
                painter.setPen(QPen(QColor(200, 50, 50), 1.0));
                painter.setBrush(QColor(255, 235, 235, 230));
                painter.drawRoundedRect(btnVp, 3.0, 3.0);
                QFont font = painter.font();
                font.setPixelSize(qMax(9, qRound(btnVp.height() * 0.75)));
                font.setBold(true);
                painter.setFont(font);
                painter.setPen(QColor(180, 40, 40));
                painter.drawText(btnVp, Qt::AlignCenter, QStringLiteral("×"));
            }
            bandTop = bandBottom;
            prevY = g.y;
        }
    }
    painter.restore();
}

bool DocumentViewport::deletePagesWithUndo(const QList<int>& indices)
{
    if (!m_document || indices.isEmpty()) {
        return false;
    }

    // Collect valid, unique indices.
    QList<int> targets;
    for (int i : indices) {
        if (i >= 0 && i < m_document->pageCount() && !targets.contains(i)) {
            targets.append(i);
        }
    }
    if (targets.isEmpty()) {
        return false;
    }

    // Respect the document's minimum-page guard: never delete every page.
    if (targets.size() >= m_document->pageCount()) {
        return false;
    }

    // Clear any object selection first: removePage() frees the page's objects,
    // and m_selectedObjects holds raw pointers into them that would otherwise
    // dangle (crash on the next paint / selection query).
    if (hasSelectedObjects()) {
        deselectAllObjects();
    }

    // Remove in descending index order so earlier removals don't shift the
    // indices of pages we have yet to remove.
    std::sort(targets.begin(), targets.end(), [](int a, int b) { return a > b; });
    const int minIndex = targets.last();  // smallest index (sorted descending)

    UndoAction action;
    action.type = UndoAction::PageDelete;

    for (int idx : targets) {
        Page* page = m_document->page(idx);  // ensures the page is loaded
        if (!page) {
            continue;
        }
        UndoAction::DeletedPageSnapshot snap;
        snap.index = idx;
        snap.pageJson = page->toJson();
        if (m_document->removePage(idx)) {
            action.deletedPages.append(snap);
        }
    }

    if (action.deletedPages.isEmpty()) {
        return false;
    }

    action.focusPageIndex = qBound(0, minIndex, m_document->pageCount() - 1);

    // Drop now-stale stroke/object undo history for shifted pages, then push the
    // grouped PageDelete on top so one Ctrl+Z restores the whole set. Pushing
    // AFTER the purge prevents the action from clearing itself.
    clearUndoStacksFrom(minIndex);
    pushUndoAction(action);

    return true;
}

bool DocumentViewport::importPagesWithUndo(Document* srcDoc, const QStringList& srcPageUuids, int destIndex)
{
    if (!m_document || !srcDoc || srcPageUuids.isEmpty()) {
        return false;
    }

    PageImportResult result = m_document->importPagesFrom(srcDoc, srcPageUuids, destIndex);
    if (result.insertedPageJson.isEmpty()) {
        return false;
    }

    UndoAction action;
    action.type = UndoAction::PageInsert;
    QSet<QString> retainedSourceIds;
    for (int k = 0; k < result.insertedPageJson.size(); ++k) {
        UndoAction::DeletedPageSnapshot snap;
        snap.index = result.destStartIndex + k;
        snap.pageJson = result.insertedPageJson[k];
        action.deletedPages.append(snap);

        const QString sourceId = snap.pageJson.value(QStringLiteral("pdfSourceId")).toString();
        if (!sourceId.isEmpty()) retainedSourceIds.insert(sourceId);
    }
    for (const QString& sourceId : retainedSourceIds) {
        m_document->retainPdfSourceForUndo(sourceId);
    }

    const int focusIndex = result.destStartIndex >= 0 ? result.destStartIndex : destIndex;
    action.focusPageIndex = qBound(0, focusIndex, m_document->pageCount() - 1);

    clearUndoStacksFrom(focusIndex);
    pushUndoAction(action);

    emit pageStructureChangedByUndo(action.focusPageIndex);
    return true;
}

// ============================================================================
// Layer Management (Phase 5)
// ============================================================================

void DocumentViewport::setEdgelessActiveLayerIndex(int layerIndex)
{
    if (layerIndex < 0) layerIndex = 0;
    m_edgelessActiveLayerIndex = layerIndex;
}

void DocumentViewport::trimUndoStack()
{
    while (m_undoStack.size() > MAX_UNDO_ACTIONS) {
        m_undoStack.remove(0);
    }

    // Count limits alone are unsafe for image history: 100 clipboard 4K
    // snapshots can retain several GiB. Preserve the newest action while
    // evicting older history until recovery payloads fit a platform budget.
    const qint64 imageRecoveryBudget = sizeof(void*) >= 8
        ? 512LL * 1024 * 1024
        : 128LL * 1024 * 1024;
    auto recoveryBytes = [](const UndoAction& action) {
        return static_cast<qint64>(action.objectImageEncodedData.size())
            + (action.objectImageSnapshot.isNull()
                   ? 0
                   : static_cast<qint64>(
                         action.objectImageSnapshot.sizeInBytes()));
    };
    qint64 retainedBytes = 0;
    for (const UndoAction& action : m_undoStack) {
        retainedBytes += recoveryBytes(action);
    }
    while (m_undoStack.size() > 1 && retainedBytes > imageRecoveryBudget) {
        retainedBytes -= recoveryBytes(m_undoStack.first());
        m_undoStack.remove(0);
    }
}

// (undoEdgeless/redoEdgeless/clearEdgelessRedoStack/trimEdgelessUndoStack removed --
//  all undo/redo is now handled by the unified undo() and redo() in
//  DocumentViewportUndo.cpp)

// ===== Performance Instrumentation =====

void DocumentViewport::startBenchmark()
{
    m_perf.setEnabled(true);
}

void DocumentViewport::stopBenchmark()
{
    m_perf.setEnabled(false);
}

int DocumentViewport::getPaintRate() const
{
    return m_perf.stats(ViewportPerfMonitor::Bucket::All).frames;
}

DocumentViewport::PerfContext DocumentViewport::perfContext() const
{
    PerfContext ctx;
    
    const qreal dpr = devicePixelRatioF();
    ctx.viewportLogical = size();
    ctx.viewportPhysical = QSize(qRound(width() * dpr), qRound(height() * dpr));
    ctx.devicePixelRatio = dpr;
    
    if (const QScreen* s = screen()) {
        ctx.screenRefreshRate = s->refreshRate();
    }
    
    ctx.strokeCacheTier = QStringLiteral("n/a");
    if (!m_document) {
        return ctx;
    }
    
    // Reproduce what renderPage/dispatchTileLayer would pick for the content
    // the user is currently looking at.
    QSizeF tileSize;
    QPointF tileOrigin;
    bool haveTile = false;
    
    if (m_document->isEdgeless()) {
        const int tilePx = Document::EDGELESS_TILE_SIZE;
        const QPointF center = visibleRect().center();
        tileOrigin = QPointF(std::floor(center.x() / tilePx) * tilePx,
                             std::floor(center.y() / tilePx) * tilePx);
        tileSize = QSizeF(tilePx, tilePx);
        haveTile = true;
    } else if (Page* page = m_document->page(currentPageIndex())) {
        tileOrigin = pagePosition(currentPageIndex());
        tileSize = page->size;
        haveTile = true;
    }
    
    if (haveTile) {
        switch (chooseRenderTier(tileSize, visibleRect().translated(-tileOrigin), nullptr)) {
        case VectorLayer::RenderTier::Capped:
            ctx.strokeCacheTier = QStringLiteral("Capped");
            break;
        case VectorLayer::RenderTier::Focus:
            ctx.strokeCacheTier = QStringLiteral("Focus");
            break;
        case VectorLayer::RenderTier::Direct:
            ctx.strokeCacheTier = QStringLiteral("Direct");
            break;
        }
    }
    
    return ctx;
}

// ===== Gesture content snapshot (v48) =====

void DocumentViewport::clearGestureContentSnapshots()
{
    m_gestureSnapshots.clear();
    m_gestureSnapshotDocGen = m_documentGeneration;
}

void DocumentViewport::endZoomSnapshotSession()
{
    if (!m_zoomSnapshotActive) {
        return;
    }
    m_zoomSnapshotActive = false;
    clearGestureContentSnapshots();
    update();
}

quint32 DocumentViewport::gestureSnapshotVisibilityMask(const Page* page) const
{
    if (!page) {
        return 0;
    }
    quint32 mask = 0;
    const int layers = qMin(page->layerCount(), 24);
    for (int i = 0; i < layers; ++i) {
        const VectorLayer* layer = page->layer(i);
        if (layer && layer->visible) {
            mask |= (1u << i);
        }
    }
    return mask;
}

bool DocumentViewport::pageHasGestureSnapshotContent(Page* page) const
{
    if (!page) {
        return false;
    }
    for (const auto& entry : page->objectsByAffinity) {
        for (InsertedObject* obj : entry.second) {
            if (obj && obj->visible) {
                return true;
            }
        }
    }
    for (int i = 0; i < page->layerCount(); ++i) {
        VectorLayer* layer = page->layer(i);
        if (layer && layer->visible && !layer->isEmpty()) {
            return true;
        }
    }
    return false;
}

const DocumentViewport::GestureContentSnapshot*
DocumentViewport::ensureGestureContentSnapshot(Page* page, int pageIndex, qreal dpr,
                                               bool allowBuild)
{
    if (!page || dpr <= 0.0) {
        return nullptr;
    }
    if (m_gestureSnapshotDocGen != m_documentGeneration) {
        m_gestureSnapshots.clear();
        m_gestureSnapshotDocGen = m_documentGeneration;
    }
    const quint64 pageRevision = page->contentRevision;
    const quint32 pageVisibility = gestureSnapshotVisibilityMask(page);
    auto it = m_gestureSnapshots.find(pageIndex);
    if (it != m_gestureSnapshots.end()) {
        if (it.value().contentRevision == pageRevision
            && it.value().visibilityMask == pageVisibility) {
            return &it.value();
        }
        // The page changed since the snapshot was taken (stroke, object or
        // layer visibility): never blit stale ink. Drop the snapshots and let
        // this frame render live; a rapid zoom/pan run ends with them.
        clearGestureContentSnapshots();
        if (m_zoomSnapshotActive) {
            m_zoomSnapshotActive = false;
        }
        return nullptr;
    }
    if (!allowBuild) {
        // Caller asked for an already-cached snapshot only: a page that is
        // mostly off-screen is cheaper to draw clipped than to rasterise in
        // full, so it simply renders live this frame.
        return nullptr;
    }

    // A pinch is centred on one spot, so at most a couple of pages ever
    // request a snapshot. Drop the whole cache if the gesture wanders further
    // instead of growing it without bound.
    if (m_gestureSnapshots.size() >= 4) {
        m_gestureSnapshots.clear();
    }

    GestureContentSnapshot snap;
    snap.contentRevision = pageRevision;
    snap.visibilityMask = pageVisibility;
    const QSizeF pageSize = page->size;
    const qreal maxPageDim = qMax(pageSize.width(), pageSize.height());
    if (pageSize.width() < 1.0 || pageSize.height() < 1.0 || maxPageDim < 1.0) {
        return &m_gestureSnapshots.insert(pageIndex, snap).value();
    }

    snap.hasInk = pageHasGestureSnapshotContent(page);
    if (snap.hasInk) {
        // Render at the pinch-start zoom so the first frames are as sharp as
        // the settled view was, but never allocate more than ~64 MB for one
        // page (4096 x 4096 x 4 B): past the cap the snapshot is upscaled
        // during the gesture and the release repaint restores full crispness.
        constexpr qreal kMaxSnapshotDimPx = 4096.0;
        qreal scale = qMin(m_zoomLevel, kMaxSnapshotDimPx / (maxPageDim * dpr));
        if (!m_zoomGestureActive) {
            // A rapid zoom run (buttons/shortcuts/wheel) is transient: the
            // settle repaint restores crispness. Bound the bitmap to roughly
            // the cost of one page trace at 1x (~1.6 MP) so a run that starts
            // at 2x zoom does not pay a 3-4x heavier trace just to blit it
            // for a few frames; the blit simply stretches it until settle.
            constexpr qreal kRapidRunMaxPixels = 1.6e6;
            const qreal pagePx =
                pageSize.width() * pageSize.height() * dpr * dpr;
            if (pagePx > 0.0 && pagePx * scale * scale > kRapidRunMaxPixels) {
                scale = qSqrt(kRapidRunMaxPixels / pagePx);
            }
        }
        const int pw = qMax(1, qCeil(pageSize.width() * scale * dpr));
        const int ph = qMax(1, qCeil(pageSize.height() * scale * dpr));
        QPixmap pixmap(pw, ph);
        if (!pixmap.isNull()) {
            pixmap.fill(Qt::transparent);
            QPainter p(&pixmap);
            if (p.isActive()) {
                p.setRenderHint(QPainter::Antialiasing, true);
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.scale(scale * dpr, scale * dpr);
                p.setClipRect(QRectF(QPointF(0, 0), pageSize));

                // Same order and same exclusions as renderPage(): objects
                // under every layer first, then per layer its strokes
                // followed by the objects tied to it. No eraser stroke uses
                // a composition mode over page content (erasers cut stroke
                // geometry), so compositing the ink on transparent and
                // drawing it over the live PDF background is pixel-equivalent
                // to drawing directly onto the page.
                QSet<QString> objectExcludeIds;
                if (m_skipSelectedObjectRendering) {
                    for (InsertedObject* obj : m_selectedObjects) {
                        if (obj) {
                            objectExcludeIds.insert(obj->id);
                        }
                    }
                }
                const QSet<QString>* objectExcludePtr =
                    objectExcludeIds.isEmpty() ? nullptr : &objectExcludeIds;
                const QString suppressedTextObjectId =
                    m_inlineEditSession.active
                    && m_inlineEditSession.document == m_document
                    && m_inlineEditSession.pageIndex == pageIndex
                        ? m_inlineEditSession.objectId
                        : QString();

                VectorLayer* layer0 = page->layer(0);
                const bool layer0Visible = layer0 && layer0->visible;
                page->renderObjectsWithAffinity(p, 1.0, -1, layer0Visible,
                                                objectExcludePtr,
                                                suppressedTextObjectId);
                // Same lasso rule as renderPage(): strokes selected on the
                // source layer are hidden here and drawn by the transform
                // overlay instead, so they must not be baked in twice.
                const bool hasSelectionOnThisPage =
                    m_lassoSelection.isValid()
                    && m_lassoSelection.sourcePageIndex == pageIndex;
                const QSet<QString> excludeIds =
                    hasSelectionOnThisPage ? m_lassoSelection.getSelectedIds()
                                           : QSet<QString>();
                const QRectF pageRect(QPointF(0, 0), pageSize);
                for (int layerIdx = 0; layerIdx < page->layerCount(); ++layerIdx) {
                    VectorLayer* layer = page->layer(layerIdx);
                    if (layer && layer->visible && !layer->isEmpty()) {
                        // renderDirectClipped() leaves pen/brush state on the
                        // painter after the last stroke, so isolate it.
                        p.save();
                        if (hasSelectionOnThisPage
                            && layerIdx == m_lassoSelection.sourceLayerIndex) {
                            layer->renderDirectExcludingClipped(p, excludeIds, pageRect);
                        } else {
                            layer->renderDirectClipped(p, pageRect);
                        }
                        p.restore();
                    }
                    VectorLayer* nextLayer = page->layer(layerIdx + 1);
                    const bool nextLayerVisible = nextLayer ? nextLayer->visible : true;
                    page->renderObjectsWithAffinity(p, 1.0, layerIdx,
                                                    nextLayerVisible,
                                                    objectExcludePtr,
                                                    suppressedTextObjectId);
                }
                p.end();
                snap.pixmap = pixmap;
                snap.scale = scale;
            } else {
                snap.hasInk = false;
            }
        } else {
            snap.hasInk = false;
        }
    }

    return &m_gestureSnapshots.insert(pageIndex, snap).value();
}

// ===== Rendering Helpers (Task 1.3.3) =====

VectorLayer::RenderTier
DocumentViewport::chooseRenderTier(const QSizeF& tileSize,
                                   const QRectF& tileLocalViewport,
                                   QRectF* outFocusRect) const
{
    using Tier = VectorLayer::RenderTier;
    // Effective scale = how many physical screen pixels one logical unit
    // produces. The capped pixmap cache hits the divisor when the long
    // side at this scale exceeds MAX_STROKE_CACHE_DIM.
    const qreal effScale = m_zoomLevel * devicePixelRatioF();
    const qreal pageMaxDim = qMax(tileSize.width(), tileSize.height());
    const bool wouldBeBlurred =
        effScale * pageMaxDim > VectorLayer::MAX_STROKE_CACHE_DIM;

    const QRectF tileBounds(QPointF(0, 0), tileSize);
    // If the cap would not kick in at the current zoom, the legacy capped
    // pixmap is sharp and small; nothing to gain from the focus cache.
    // If the tile is entirely off-screen, the user can't see the blur, so
    // keep the capped cache (also: focus rect would be empty here).
    if (!wouldBeBlurred || !tileLocalViewport.intersects(tileBounds)) {
        return Tier::Capped;
    }

    if (outFocusRect) {
        *outFocusRect = tileLocalViewport.intersected(tileBounds);
    }
    return m_focusCacheSuspended ? Tier::Direct : Tier::Focus;
}

