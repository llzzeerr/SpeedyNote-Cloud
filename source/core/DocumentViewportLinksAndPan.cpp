// ============================================================================
// DocumentViewport - PDF links, OCR cache and pan tools
// ============================================================================
// Page link cache, OCR link cache, pan tool handlers and off-page pan behavior.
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


// PDF uses 72 DPI, Page uses 96 DPI - scale factor for coordinate conversion
static constexpr qreal PAGE_TO_PDF_SCALE = 72.0 / 96.0;  // Page coords → PDF coords

// ============================================================================
// PDF Link Support (Phase D.1)
// ============================================================================

void DocumentViewport::loadLinksForPage(int pageIndex)
{
    // Already cached? (check both index and non-empty, consistent with loadTextBoxesForPage)
    // Note: empty cache with valid index means the page has no links, which is valid
    if (pageIndex == m_linkCachePageIndex && pageIndex >= 0) {
        return;
    }
    
    m_linkCache.clear();
    m_linkCachePageIndex = -1;
    
    if (!m_document || pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return;
    }
    
    Page* page = m_document->page(pageIndex);
    if (!page || page->backgroundType != Page::BackgroundType::PDF) {
        return;
    }
    
    // Resolve the page's own PDF source (empty id = primary) so links resolve for
    // imported/non-primary PDF-backed pages too. providerPage is in provider-document
    // space (original page for external files, mini-PDF index for bundled sources).
    QString srcId;
    int pdfPageIdx = -1;
    if (!m_document->pdfBindingForNotebookPage(pageIndex, srcId, pdfPageIdx)) {
        return;
    }
    const PdfProvider* pdf = m_document->providerForSource(srcId);
    const int providerPage = m_document->resolveSourcePageIndex(srcId, pdfPageIdx);
    if (!pdf || !pdf->supportsLinks() || providerPage < 0) {
        return;
    }

    m_linkCache = pdf->links(providerPage);
    m_linkCachePageIndex = pageIndex;
}

void DocumentViewport::clearLinkCache()
{
    m_linkCache.clear();
    m_linkCachePageIndex = -1;
}

const PdfLink* DocumentViewport::findLinkAtPoint(const QPointF& pagePos, int pageIndex)
{
    loadLinksForPage(pageIndex);
    
    if (m_linkCache.isEmpty()) return nullptr;
    
    // Page was already validated in loadLinksForPage, use cached page size
    // Link cache is only populated if page exists and is PDF, so this is safe
    Page* page = m_document->page(pageIndex);
    if (!page) return nullptr;  // Defensive check (shouldn't happen if cache is populated)
    
    // Link areas are normalized (0-1), convert pagePos to normalized coords
    const QSizeF& pageSize = page->size;
    const qreal normX = pagePos.x() / pageSize.width();
    const qreal normY = pagePos.y() / pageSize.height();
    
    for (const PdfLink& link : m_linkCache) {
        if (link.area.contains(QPointF(normX, normY))) {
            return &link;
        }
    }
    return nullptr;
}

void DocumentViewport::activatePdfLink(const PdfLink& link, int fromPageIndex)
{
    switch (link.type) {
        case PdfLinkType::Goto:
            {
                // Resolve the destination within the SAME source as the clicked page.
                // link.targetPage is in provider-document space; convert it back to an
                // original page number, then find the notebook page showing that
                // (source, original page). Unresolved -> no-op (e.g. the destination
                // page was not imported into this document).
                QString srcId;
                int fromPdfPage = -1;
                int notebookPageIndex = -1;
                if (m_document->pdfBindingForNotebookPage(fromPageIndex, srcId, fromPdfPage)) {
                    const int origTarget = m_document->originalPageForProviderIndex(srcId, link.targetPage);
                    if (origTarget >= 0) {
                        notebookPageIndex = m_document->notebookPageIndexForSourcePage(srcId, origTarget);
                    }
                }
                if (notebookPageIndex >= 0) {
                    #ifdef SPEEDYNOTE_DEBUG
                    qDebug() << "PDF link: navigating to PDF page" << link.targetPage 
                             << "(notebook page" << notebookPageIndex << ")";
                    #endif
                    scrollToPage(notebookPageIndex);
                } else {
                    qWarning() << "PDF link: target PDF page" << link.targetPage 
                               << "not found in notebook";
                }
            }
            break;
        case PdfLinkType::Uri:
            if (!link.uri.isEmpty()) {
                #ifdef SPEEDYNOTE_DEBUG
                qDebug() << "PDF link: opening URL" << link.uri;
                #endif
                QDesktopServices::openUrl(QUrl(link.uri));
            }
            break;
        default:
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "PDF link: unsupported type" << static_cast<int>(link.type);
            #endif
            break;
    }
}

void DocumentViewport::updateLinkCursor(const QPointF& viewportPos)
{
    if (m_currentTool != ToolType::Highlighter) return;
    if (!m_document) {
        setCursor(Qt::ArrowCursor);
        return;
    }

    const bool ocrMode = (m_highlighterMode == HighlighterMode::Ocr);

    // Edgeless: no PDF pages, and hit testing is done against tiles.
    // OCR mode is always available (blocks may live on any tile), PDF mode
    // is not applicable.
    if (m_document->isEdgeless()) {
        setCursor(ocrMode ? Qt::IBeamCursor : Qt::ForbiddenCursor);
        return;
    }

    PageHit hit = viewportToPage(viewportPos);
    if (!hit.valid()) {
        setCursor(Qt::ArrowCursor);
        return;
    }

    Page* page = m_document->page(hit.pageIndex);
    if (!page) {
        setCursor(Qt::ArrowCursor);
        return;
    }

    // OCR mode works on any page; PDF mode needs a PDF background.
    if (!ocrMode && page->backgroundType != Page::BackgroundType::PDF) {
        setCursor(Qt::ForbiddenCursor);
        return;
    }

    // PDF links are only relevant in PDF mode.
    if (!ocrMode) {
        const PdfLink* link = findLinkAtPoint(hit.pagePoint, hit.pageIndex);
        if (link && link->type != PdfLinkType::None) {
            setCursor(Qt::PointingHandCursor);
            return;
        }
    }

    setCursor(Qt::IBeamCursor);  // Text selection cursor
}

bool DocumentViewport::isHighlighterEnabled() const
{
    if (!m_document) return false;
    // In OCR mode the highlighter is always enabled (OCR blocks can exist on
    // any background type / tile). In PDF mode it only applies to PDF pages,
    // which don't exist in edgeless documents.
    if (m_highlighterMode == HighlighterMode::Ocr) {
        return true;
    }
    if (m_document->isEdgeless()) {
        return false;  // No PDF background in edgeless mode
    }
    Page* page = m_document->page(m_currentPageIndex);
    return page && page->backgroundType == Page::BackgroundType::PDF;
}

void DocumentViewport::setAutoHighlightStyle(HighlightStyle style)
{
    if (m_autoHighlightStyle == style) {
        return;
    }

    m_autoHighlightStyle = style;
    emit autoHighlightStyleChanged(style);
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Auto-highlight style:" << static_cast<int>(style);
    #endif
}

void DocumentViewport::setHighlightOnRelease(bool enabled)
{
    if (m_highlightOnRelease == enabled) {
        return;
    }

    m_highlightOnRelease = enabled;
    emit highlightOnReleaseChanged(enabled);
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Highlight on release:" << enabled;
    #endif
}

void DocumentViewport::setHighlighterMode(HighlighterMode mode)
{
    if (m_highlighterMode == mode) {
        return;
    }

    m_highlighterMode = mode;

    // Clear any in-flight selection because its cache reference is about to
    // point at the "wrong" cache. Signal listeners so action bar / UI updates.
    bool hadSelection = m_textSelection.isValid();
    m_textSelection.clear();
    m_lastHitBoxIndex = -1;
    m_lastOcrHitBlockIndex = -1;
    if (hadSelection) {
        emit textSelectionChanged(false);
    }

    emit highlighterModeChanged(mode);
    update();

    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Highlighter selection source:"
             << (mode == HighlighterMode::Pdf ? "PDF" : "OCR");
    #endif
}

// ============================================================================
// OCR Highlighter Cache
// ============================================================================

void DocumentViewport::loadOcrBlocksForPage(int pageIndex)
{
    if (!m_document) {
        m_ocrBlockCache.clear();
        m_ocrBlockCachePageIndex = -1;
        m_lastOcrHitBlockIndex = -1;
        return;
    }

    // Shared block-to-OcrBlockRef builder. Fills per-character rects from the
    // engine's real per-character geometry (wordSegments[].charBoundingBoxes,
    // flattened to block.text length); when that geometry is unavailable it
    // falls back to a proportional split of the block's bounding rect. The same
    // source/fallback policy is used by PdfSearchEngine::searchOcrBlocks so that
    // text-selection highlights line up with search highlights. Returns false if
    // the block is empty or has an invalid bounding rect (caller should skip).
    auto buildRef = [](const OcrTextBlock& block, QPointF originOffset,
                       OcrBlockRef& outRef) -> bool {
        if (block.text.isEmpty() || !block.boundingRect.isValid()) return false;
        outRef.text = block.text;
        outRef.blockRect = originOffset.isNull()
            ? block.boundingRect
            : block.boundingRect.translated(originOffset);

        const int n = outRef.text.length();
        if (n > 0) {
            outRef.charRects.resize(n);
            const QVector<QRectF> flat = flattenOcrBlockCharRects(block);
            if (flat.size() == n) {
                // Real per-character boxes (canvas space); shift into document
                // space for edgeless tiles via originOffset.
                for (int i = 0; i < n; ++i) {
                    outRef.charRects[i] = originOffset.isNull()
                        ? flat[i]
                        : flat[i].translated(originOffset);
                }
            } else {
                // Fallback: proportional split of the block bounding rect.
                const qreal charW = outRef.blockRect.width() / n;
                const qreal top = outRef.blockRect.top();
                const qreal left = outRef.blockRect.left();
                const qreal height = outRef.blockRect.height();
                for (int i = 0; i < n; ++i) {
                    outRef.charRects[i] = QRectF(left + i * charW, top, charW, height);
                }
            }
        }
        return true;
    };

    // Edgeless mode: tiles can be loaded/unloaded as the user pans, so we
    // cache against Document::tileLoadVersion() rather than a page index.
    // All block rects are converted to DOCUMENT-space coordinates (by adding
    // each tile's origin) so hit testing & rendering line up with the
    // edgeless view transform. Callers pass pageIndex == 0 in edgeless mode
    // (since pagePosition(0) == (0,0) in edgeless).
    if (m_document->isEdgeless()) {
        const quint64 currentVersion = m_document->tileLoadVersion();
        if (m_ocrBlockCachePageIndex == 0 &&
            m_ocrBlockCacheTileVersion == currentVersion) {
            return;  // Cache still valid: loaded tile set unchanged since last build.
        }

        m_ocrBlockCache.clear();
        m_lastOcrHitBlockIndex = -1;

        const int tileSize = Document::EDGELESS_TILE_SIZE;
        const QVector<Document::TileCoord> loadedTiles = m_document->allLoadedTileCoords();

        // Stage blocks from every loaded tile in a single pass, remembering
        // each tile's document-space origin. This lets us pre-size
        // m_ocrBlockCache exactly while calling ocrBlocksForSearch() at most
        // once per tile (it can be O(n) to copy when a page is ocrDirty).
        struct StagedTile {
            QPointF origin;
            QVector<OcrTextBlock> blocks;
        };
        QVector<StagedTile> staged;
        staged.reserve(loadedTiles.size());
        int estimated = 0;
        for (const auto& coord : loadedTiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile) continue;
            QVector<OcrTextBlock> blocks = tile->ocrBlocksForSearch();
            if (blocks.isEmpty()) continue;
            estimated += blocks.size();
            staged.append({QPointF(coord.first * tileSize,
                                   coord.second * tileSize),
                           std::move(blocks)});
        }
        m_ocrBlockCache.reserve(estimated);

        for (const StagedTile& s : staged) {
            for (const OcrTextBlock& block : s.blocks) {
                OcrBlockRef ref;
                if (buildRef(block, s.origin, ref)) {
                    m_ocrBlockCache.append(std::move(ref));
                }
            }
        }

        // Sort in reading order (top-to-bottom, then left-to-right) so
        // drag-selection across tile boundaries produces sensible ranges.
        std::sort(m_ocrBlockCache.begin(), m_ocrBlockCache.end(),
                  [](const OcrBlockRef& a, const OcrBlockRef& b) {
                      constexpr qreal lineThreshold = 8.0;
                      const qreal ay = a.blockRect.center().y();
                      const qreal by = b.blockRect.center().y();
                      if (qAbs(ay - by) > lineThreshold) return ay < by;
                      return a.blockRect.left() < b.blockRect.left();
                  });

        // pageIndex == 0 in edgeless means "loaded"; a negative index (as
        // sent by invalidateOcrBlockCache) will clear the cache normally.
        m_ocrBlockCachePageIndex = 0;
        m_ocrBlockCacheTileVersion = currentVersion;
        return;
    }

    // --- Paged mode ---
    if (pageIndex == m_ocrBlockCachePageIndex) {
        return;  // Already cached (may legitimately be empty)
    }

    m_ocrBlockCache.clear();
    m_ocrBlockCachePageIndex = -1;
    m_lastOcrHitBlockIndex = -1;

    if (pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return;
    }

    Page* page = m_document->page(pageIndex);
    if (!page) {
        return;
    }

    // Use "search"-quality blocks (excludes dirty / stale ones). Unlike the
    // PDF text cache, OCR data is available on any background type.
    const QVector<OcrTextBlock> blocks = page->ocrBlocksForSearch();
    m_ocrBlockCache.reserve(blocks.size());

    for (const OcrTextBlock& block : blocks) {
        OcrBlockRef ref;
        if (buildRef(block, QPointF(), ref)) {
            m_ocrBlockCache.append(std::move(ref));
        }
    }

    m_ocrBlockCachePageIndex = pageIndex;
}

void DocumentViewport::invalidateOcrBlockCache(int pageIndex)
{
    // pageIndex < 0 means "invalidate unconditionally"; otherwise only if the
    // cache currently refers to that page.
    if (pageIndex < 0 || pageIndex == m_ocrBlockCachePageIndex) {
        m_ocrBlockCache.clear();
        m_ocrBlockCachePageIndex = -1;
        // Force edgeless rebuilds on the next press even if the loaded tile
        // set happens to be unchanged (OCR content itself was invalidated).
        m_ocrBlockCacheTileVersion = 0;
        m_lastOcrHitBlockIndex = -1;
    }
}

DocumentViewport::CharacterPosition DocumentViewport::findOcrCharAtPoint(const QPointF& pagePoint) const
{
    CharacterPosition result;

    if (m_ocrBlockCache.isEmpty()) {
        return result;
    }

    auto checkBlock = [&](int blockIdx) -> bool {
        const OcrBlockRef& ref = m_ocrBlockCache[blockIdx];
        if (!ref.blockRect.contains(pagePoint)) {
            return false;
        }
        if (ref.charRects.isEmpty()) {
            result.boxIndex = blockIdx;
            result.charIndex = 0;
            m_lastOcrHitBlockIndex = blockIdx;
            return true;
        }

        // Exact hit first.
        for (int c = 0; c < ref.charRects.size(); ++c) {
            if (ref.charRects[c].contains(pagePoint)) {
                result.boxIndex = blockIdx;
                result.charIndex = c;
                m_lastOcrHitBlockIndex = blockIdx;
                return true;
            }
        }

        // In block but between chars: pick the char whose horizontal center
        // is closest to the pointer (matches PDF behavior).
        qreal bestDist = std::numeric_limits<qreal>::max();
        int bestIdx = 0;
        for (int c = 0; c < ref.charRects.size(); ++c) {
            qreal d = qAbs(pagePoint.x() - ref.charRects[c].center().x());
            if (d < bestDist) {
                bestDist = d;
                bestIdx = c;
            }
        }
        result.boxIndex = blockIdx;
        result.charIndex = bestIdx;
        m_lastOcrHitBlockIndex = blockIdx;
        return true;
    };

    // Locality hint: last hit block first, then its neighbors.
    if (m_lastOcrHitBlockIndex >= 0 && m_lastOcrHitBlockIndex < m_ocrBlockCache.size()) {
        if (checkBlock(m_lastOcrHitBlockIndex)) return result;
        if (m_lastOcrHitBlockIndex + 1 < m_ocrBlockCache.size() &&
            checkBlock(m_lastOcrHitBlockIndex + 1)) return result;
        if (m_lastOcrHitBlockIndex > 0 &&
            checkBlock(m_lastOcrHitBlockIndex - 1)) return result;
    }

    for (int i = 0; i < m_ocrBlockCache.size(); ++i) {
        if (m_lastOcrHitBlockIndex >= 0 &&
            (i == m_lastOcrHitBlockIndex ||
             i == m_lastOcrHitBlockIndex + 1 ||
             i == m_lastOcrHitBlockIndex - 1)) {
            continue;
        }
        if (checkBlock(i)) return result;
    }

    return result;
}

void DocumentViewport::setHighlighterColor(const QColor& color)
{
    m_highlighterColor = color;
}

bool DocumentViewport::pointerOverUndraggableAnnotation(const QPointF& viewportPos) const
{
    if (m_currentTool != ToolType::ObjectSelect) return false;
    // Mid-gesture the cursor belongs to whatever is being dragged.
    if (m_isDraggingObjects || m_isResizingObject) return false;
    if (m_selectedObjects.isEmpty()) return false;

    InsertedObject* under = objectAtPoint(viewportToDocument(viewportPos));
    if (!under || !isAnnotation(under)) return false;

    // Selected ones only, which is where a drag would otherwise begin. Pressing
    // an unselected annotation to select it works fine, so refusing there would
    // be a lie about what the click does.
    if (!m_selectedObjects.contains(under)) return false;

    // And only when the whole selection is refused. In a mixed selection a
    // press here still drags the movable members, so the gesture is not refused
    // and advertising it as such would be the same kind of lie.
    for (InsertedObject* obj : m_selectedObjects) {
        if (obj && !isAnnotation(obj)) return false;
    }
    return true;
}

QPixmap DocumentViewport::eraserCursorPixmap(qreal radius, qreal dpr) const
{
    // Largest cursor image common platforms accept. A bigger eraser keeps the
    // overlay ring rather than installing a cursor the platform would reject
    // or silently clamp.
    constexpr int kMaxCursorLogical = 128;
    if (radius <= 0.0 || dpr <= 0.0) {
        return QPixmap();
    }
    const int sizeLogical = int(qCeil(radius * 2.0)) + 2;  // 1px pad each side
    if (sizeLogical > kMaxCursorLogical) {
        return QPixmap();
    }
    const int px = qMax(1, int(qCeil(qreal(sizeLogical) * dpr)));
    QImage image(px, px, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        return QPixmap();
    }
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        if (!painter.isActive()) {
            return QPixmap();
        }
        painter.setRenderHint(QPainter::Antialiasing, false);
        // One device-independent pixel wide like the overlay ring, so the
        // dash density reads the same at every DPR.
        painter.setPen(QPen(QColor(128, 128, 128), dpr, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        const qreal r = radius * dpr;
        const QPointF center(qreal(px) * 0.5, qreal(px) * 0.5);
        painter.drawEllipse(center, r, r);
    }
    QPixmap pixmap = QPixmap::fromImage(image);
    if (pixmap.isNull()) {
        return QPixmap();
    }
    pixmap.setDevicePixelRatio(dpr);
    return pixmap;
}

void DocumentViewport::updateEraserCursor()
{
    const bool discEraser = m_currentTool == ToolType::Eraser
                            && eraserModeUsesDisc(m_eraserMode);
    if (!discEraser) {
        m_eraserSystemCursor = false;
        if (!m_offPageHoverCursor) {
            setCursor(Qt::ArrowCursor);
        }
        return;
    }
    // Off-page hover owns the cursor (OpenHand) until the pointer returns to a
    // page. Remember the eraser wants its ring so the overlay stays quiet.
    if (m_offPageHoverCursor) {
        m_eraserSystemCursor = true;
        return;
    }
    const qreal dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
    const QPixmap pixmap = eraserCursorPixmap(eraserRadiusViewportPixels(), dpr);
    if (pixmap.isNull()) {
        m_eraserSystemCursor = false;
        setCursor(Qt::ArrowCursor);
        return;
    }
    m_eraserSystemCursor = true;
    const int logical = qMax(1, qRound(qreal(pixmap.width()) / dpr));
    setCursor(QCursor(pixmap, logical / 2, logical / 2));
}

void DocumentViewport::updateHighlighterCursor()
{
    // Only the Eraser branch below installs the ring cursor.
    m_eraserSystemCursor = false;

    if (m_currentTool == ToolType::Eraser) {
        updateEraserCursor();
        return;
    }

    if (m_currentTool == ToolType::Pan) {
        setCursor(m_isPanToolDragging ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
        return;
    }
    
    if (m_currentTool == ToolType::ObjectSelect) {
        // The tool's only cursor distinction: annotations refuse to be dragged,
        // and with no move cursor to withhold, saying so needs a cursor of its
        // own. Reaches mouse users only - a pen or a finger shows no cursor -
        // so the refusal itself is what carries the behaviour.
        const QPointF pos = mapFromGlobal(QCursor::pos());
        setCursor(pointerOverUndraggableAnnotation(pos) ? Qt::ForbiddenCursor
                                                        : Qt::ArrowCursor);
        return;
    }
    
    if (m_currentTool != ToolType::Highlighter) {
        setCursor(Qt::ArrowCursor);
        return;
    }
    
    // Phase D.1: Use link-aware cursor update (hand on links, I-beam otherwise)
    // Get CURRENT mouse position (not cached) since view may have changed
    QPointF currentPos = mapFromGlobal(QCursor::pos());
    updateLinkCursor(currentPos);
}

void DocumentViewport::handlePointerPress_Highlighter(const PointerEvent& pe)
{
    if (!m_document) {
        return;
    }

    const bool ocrMode = (m_highlighterMode == HighlighterMode::Ocr);
    const bool edgeless = m_document->isEdgeless();

    // Shared bail-out: drop any in-flight selection, notify listeners once,
    // and reset m_pointerActive so hover updates still work.
    auto bailOut = [this]() {
        bool hadSelection = m_textSelection.isValid();
        m_textSelection.clear();
        if (hadSelection) emit textSelectionChanged(false);
        m_pointerActive = false;
    };

    // Compute a PageHit in a way that works uniformly for paged and edgeless:
    // - Paged: viewportToPage() gives a real page index + page-local point.
    // - Edgeless: there are no PDF pages, so synthesize pageIndex = 0 with
    //   the document-space coordinate as "page point". (pagePosition(0) is
    //   always (0,0) in edgeless, so this is the natural equivalent.)
    PageHit hit;
    if (edgeless) {
        if (!ocrMode) {
            // PDF text selection is not applicable to edgeless documents.
            bailOut();
            return;
        }
        hit.pageIndex = 0;
        hit.pagePoint = viewportToDocument(pe.viewportPos);
    } else {
        hit = viewportToPage(pe.viewportPos);
        if (!hit.valid()) {
            bailOut();
            return;
        }

        Page* page = m_document->page(hit.pageIndex);
        if (!page) {
            bailOut();
            return;
        }

        // PDF mode requires a PDF background page; OCR mode works on any
        // page (the underlying OCR blocks are attached to the page
        // regardless of background type, and don't require the "show
        // recognized text" overlay).
        if (!ocrMode && page->backgroundType != Page::BackgroundType::PDF) {
            bailOut();
            return;
        }
    }

    // PDF links are a PDF-only concept; skip the lookup when selecting OCR text.
    if (!ocrMode) {
        const PdfLink* link = findLinkAtPoint(hit.pagePoint, hit.pageIndex);
        if (link && link->type != PdfLinkType::None) {
            activatePdfLink(*link, hit.pageIndex);
            m_pointerActive = false;
            updateHighlighterCursor();
            return;
        }
    }

    const bool adjusting = m_adjustSession.active;

    if (!adjusting) {
        // Tapping an existing highlight selects its annotation, so its slots and
        // description are reachable without leaving the Highlighter. A tap on
        // plain text already produced a zero-length selection that goes nowhere,
        // so this costs no existing gesture.
        //
        // objectAtPoint() applies the layer-affinity filter, which is the
        // agreed behaviour: a highlight is selectable only from the layer it was
        // made on, consistent with every other InsertedObject.
        InsertedObject* under = objectAtPoint(viewportToDocument(pe.viewportPos));
        if (auto* annotation = dynamic_cast<LinkObject*>(under)) {
            if (!annotation->region.isEmpty()) {
                // Shared with the right-click path, so the two cannot drift
                // over which state a selected annotation implies.
                selectAnnotation(annotation);
                m_pointerActive = false;
                updateHighlighterCursor();
                return;
            }
        }

        // A previous highlight leaves its annotation selected so its controls are
        // reachable. Drop that selection now, or the bar would hover over the drag
        // that is about to start.
        if (!m_selectedObjects.isEmpty()) {
            deselectAllObjects();
        }
    }

    // Load the appropriate cache for this page.
    if (ocrMode) {
        loadOcrBlocksForPage(hit.pageIndex);
    } else {
        loadTextBoxesForPage(hit.pageIndex);
    }

    if (adjusting) {
        // Inside Adjust a tap is the trim gesture, so the multi-click paths below
        // must not fire: both replace m_textSelection wholesale and finalize it,
        // which would drop the session's anchor mid-gesture.
        m_adjustGestureStart = pe.viewportPos;
        m_adjustGestureIsTap = true;
        m_textSelection.isSelecting = true;
        update();
        return;
    }

    // Check for double-click (word selection) and triple-click (line selection)
    // Using static variables for timing - thread-safe for single UI thread
    // Note: QElapsedTimer::isValid() returns false until first restart(), which
    // correctly handles the first click (clickCount becomes 1, timer starts)
    static QElapsedTimer lastClickTimer;
    static QPointF lastClickPos;
    static int clickCount = 0;
    
    const qreal doubleClickDistance = 5.0;  // pixels
    const int doubleClickTime = 400;  // ms
    
    if (lastClickTimer.isValid() && 
        lastClickTimer.elapsed() < doubleClickTime &&
        QLineF(lastClickPos, pe.viewportPos).length() < doubleClickDistance) {
        clickCount++;
    } else {
        clickCount = 1;
    }
    lastClickTimer.restart();
    lastClickPos = pe.viewportPos;
    
    if (clickCount == 2) {
        // Double-click: select word
        selectWordAtPoint(hit.pagePoint, hit.pageIndex);
        return;
    } else if (clickCount >= 3) {
        // Triple-click: select line
        selectLineAtPoint(hit.pagePoint, hit.pageIndex);
        clickCount = 0;  // Reset
        return;
    }

    // Single click: start text-flow selection at character position.
    CharacterPosition charPos;
    if (ocrMode) {
        charPos = findOcrCharAtPoint(hit.pagePoint);
    } else {
        QPointF pdfPos(hit.pagePoint.x() * PAGE_TO_PDF_SCALE,
                       hit.pagePoint.y() * PAGE_TO_PDF_SCALE);
        charPos = findCharacterAtPoint(pdfPos);
    }

    m_textSelection.clear();
    m_textSelection.source = ocrMode ? TextSelection::Source::Ocr
                                     : TextSelection::Source::Pdf;
    m_textSelection.pageIndex = hit.pageIndex;
    
    if (charPos.isValid()) {
        // Start selection at this character
        m_textSelection.startBoxIndex = charPos.boxIndex;
        m_textSelection.startCharIndex = charPos.charIndex;
        m_textSelection.endBoxIndex = charPos.boxIndex;
        m_textSelection.endCharIndex = charPos.charIndex;
    } else {
        // Clicked outside text - try to find nearest character
        // For now, just mark selection as started but without valid position
        m_textSelection.startBoxIndex = -1;
        m_textSelection.startCharIndex = -1;
        m_textSelection.endBoxIndex = -1;
        m_textSelection.endCharIndex = -1;
    }
    
    m_textSelection.isSelecting = true;
    update();
}

void DocumentViewport::handlePointerMove_Highlighter(const PointerEvent& pe)
{
    if (!m_textSelection.isSelecting) {
        return;
    }
    if (!m_document) {
        return;
    }

    PageHit hit;
    if (m_document->isEdgeless()) {
        // Edgeless: selection spans the whole document canvas. Synthesize
        // pageIndex=0 with a document-space coordinate.
        hit.pageIndex = 0;
        hit.pagePoint = viewportToDocument(pe.viewportPos);
    } else {
        hit = viewportToPage(pe.viewportPos);
        if (!hit.valid() || hit.pageIndex != m_textSelection.pageIndex) {
            // Moved off the page - for now, just ignore moves outside the page
            return;
        }
    }

    CharacterPosition charPos;
    if (m_textSelection.source == TextSelection::Source::Ocr) {
        charPos = findOcrCharAtPoint(hit.pagePoint);
    } else {
        QPointF pdfPos(hit.pagePoint.x() * PAGE_TO_PDF_SCALE,
                       hit.pagePoint.y() * PAGE_TO_PDF_SCALE);
        charPos = findCharacterAtPoint(pdfPos);
    }

    if (m_adjustSession.active && m_adjustGestureIsTap) {
        // Decide tap versus drag once, at the moment the pointer leaves the
        // press point. Crossing the threshold means drag-redefine, so the range
        // is re-anchored at the press point and the code below extends it as
        // usual; staying put keeps the session's range for tap-moves-the-edge.
        if (QLineF(m_adjustGestureStart, pe.viewportPos).length()
            <= ADJUST_TAP_SLOP) {
            return;
        }
        m_adjustGestureIsTap = false;

        CharacterPosition anchor;
        if (m_document->isEdgeless()) {
            anchor = findOcrCharAtPoint(viewportToDocument(m_adjustGestureStart));
        } else {
            const PageHit start = viewportToPage(m_adjustGestureStart);
            if (start.valid()) {
                if (m_textSelection.source == TextSelection::Source::Ocr) {
                    anchor = findOcrCharAtPoint(start.pagePoint);
                } else {
                    anchor = findCharacterAtPoint(
                        QPointF(start.pagePoint.x() * PAGE_TO_PDF_SCALE,
                                start.pagePoint.y() * PAGE_TO_PDF_SCALE));
                }
            }
        }
        if (!anchor.isValid()) {
            // The drag began off the text layer, so there is nothing to anchor
            // to; keep the existing range rather than collapsing it.
            return;
        }
        m_textSelection.startBoxIndex = anchor.boxIndex;
        m_textSelection.startCharIndex = anchor.charIndex;
        m_textSelection.endBoxIndex = anchor.boxIndex;
        m_textSelection.endCharIndex = anchor.charIndex;
    }

    if (charPos.isValid()) {
        // PERF: Only update if position actually changed
        // This avoids expensive string/rect rebuilding on every mouse move
        bool positionChanged = (charPos.boxIndex != m_textSelection.endBoxIndex ||
                                charPos.charIndex != m_textSelection.endCharIndex);
        
        // If start wasn't valid (clicked outside text initially), set it now
        if (m_textSelection.startBoxIndex < 0) {
            m_textSelection.startBoxIndex = charPos.boxIndex;
            m_textSelection.startCharIndex = charPos.charIndex;
            positionChanged = true;  // Force update on first valid hit
        }
        
        if (positionChanged) {
            // Update end position (start stays anchored)
            m_textSelection.endBoxIndex = charPos.boxIndex;
            m_textSelection.endCharIndex = charPos.charIndex;
            
            // Recompute selected text and highlight rectangles
            updateSelectedTextAndRects();
            
            // Only repaint when selection actually changed
            update();
        }
    }
    // Note: No update() if position unchanged or charPos invalid
}

void DocumentViewport::handlePointerRelease_Highlighter(const PointerEvent& pe)
{
    if (!m_textSelection.isSelecting) {
        // Phase D.1: Still need to clear pointer state and update cursor
        m_pointerActive = false;
        updateHighlighterCursor();
        return;
    }
    
    m_textSelection.isSelecting = false;

    if (m_adjustSession.active) {
        finishAdjustGesture(pe.viewportPos);
        m_pointerActive = false;
        updateHighlighterCursor();
        update();
        return;
    }
    
    // Finalize selection
    if (m_textSelection.isValid()) {
        finalizeTextSelection();
        
        // Commit as a highlight annotation, unless the tool is in select-only
        // mode, where the finalized selection is deliberately left up so the
        // action bar's Copy button stays reachable.
        if (m_highlightOnRelease) {
            commitHighlightAnnotation();
            // Note: commitHighlightAnnotation() already clears m_textSelection
        }
    }
    
    // Phase D.1: Clear pointer state so hover code works again
    m_pointerActive = false;
    updateHighlighterCursor();
    
    update();
}

void DocumentViewport::finishAdjustGesture(const QPointF& viewportPos)
{
    if (!m_adjustSession.active || !m_document) {
        return;
    }

    const bool ocr = (m_textSelection.source == TextSelection::Source::Ocr);

    // Resolve the release point into the same cache the session is selecting in.
    CharacterPosition hitPos;
    if (m_document->isEdgeless()) {
        hitPos = findOcrCharAtPoint(viewportToDocument(viewportPos));
    } else {
        const PageHit hit = viewportToPage(viewportPos);
        if (hit.valid() && hit.pageIndex == m_textSelection.pageIndex) {
            if (ocr) {
                hitPos = findOcrCharAtPoint(hit.pagePoint);
            } else {
                hitPos = findCharacterAtPoint(
                    QPointF(hit.pagePoint.x() * PAGE_TO_PDF_SCALE,
                            hit.pagePoint.y() * PAGE_TO_PDF_SCALE));
            }
        }
    }

    if (m_adjustGestureIsTap) {
        // Tap moves the *near* endpoint and anchors the far one, so trimming is
        // one tap instead of re-dragging the whole passage. The anchor is always
        // the far end, so there is no hidden state to remember.
        if (!hitPos.isValid() || !m_adjustSession.endpointsResolved
            || !m_textSelection.isValid()) {
            return;
        }

        const bool nearIsStart = tapIsNearerToSelectionStart(hitPos);
        if (nearIsStart) {
            m_textSelection.startBoxIndex = hitPos.boxIndex;
            m_textSelection.startCharIndex = hitPos.charIndex;
        } else {
            m_textSelection.endBoxIndex = hitPos.boxIndex;
            m_textSelection.endCharIndex = hitPos.charIndex;
        }
    } else if (!m_textSelection.isValid()) {
        return;
    }

    snapSelectionToWords();
    updateSelectedTextAndRects();
    applyAdjustedRangeToRegion();
}

bool DocumentViewport::tapIsNearerToSelectionStart(
    const CharacterPosition& tapPos) const
{
    // Compare in flattened (box, char) order rather than by pixel distance: the
    // endpoints of a multi-line mark can be vertically far apart while being
    // only a few characters away in reading order, which is what "near" means
    // for a text range.
    auto flatten = [](int boxIndex, int charIndex) {
        return static_cast<qint64>(boxIndex) * 4096 + charIndex;
    };

    const qint64 tap = flatten(tapPos.boxIndex, tapPos.charIndex);
    const qint64 start = flatten(m_textSelection.startBoxIndex,
                                 m_textSelection.startCharIndex);
    const qint64 end = flatten(m_textSelection.endBoxIndex,
                               m_textSelection.endCharIndex);

    const qint64 lo = qMin(start, end);
    const qint64 hi = qMax(start, end);
    const bool loIsStart = (lo == start);

    const bool nearerToLo = qAbs(tap - lo) <= qAbs(tap - hi);
    return nearerToLo ? loIsStart : !loIsStart;
}

void DocumentViewport::snapSelectionToWords()
{
    if (!m_textSelection.isValid()) {
        return;
    }

    // Snap each endpoint outward, so a coarse stylus still produces whole words.
    // "Outward" depends on which endpoint is textually first, which is not
    // necessarily the anchor: a backwards drag puts end before start.
    auto flatten = [](int boxIndex, int charIndex) {
        return static_cast<qint64>(boxIndex) * 4096 + charIndex;
    };
    const bool startIsFirst =
        flatten(m_textSelection.startBoxIndex, m_textSelection.startCharIndex)
        <= flatten(m_textSelection.endBoxIndex, m_textSelection.endCharIndex);

    snapEndpointToWord(m_textSelection.source, m_textSelection.startBoxIndex,
                       m_textSelection.startCharIndex, startIsFirst);
    snapEndpointToWord(m_textSelection.source, m_textSelection.endBoxIndex,
                       m_textSelection.endCharIndex, !startIsFirst);
}

// =============================================================================
// Pan Tool Handlers
// =============================================================================

void DocumentViewport::handlePointerPress_Pan(const PointerEvent& pe)
{
    beginPanGesture();
    m_panToolLastPos = pe.viewportPos;
    m_isPanToolDragging = true;
    setCursor(Qt::ClosedHandCursor);
}

void DocumentViewport::handlePointerMove_Pan(const PointerEvent& pe)
{
    QPointF delta = pe.viewportPos - m_panToolLastPos;
    QPointF docDelta(-delta.x() / m_zoomLevel, -delta.y() / m_zoomLevel);
    updatePanGesture(docDelta);
    m_panToolLastPos = pe.viewportPos;
}

void DocumentViewport::handlePointerRelease_Pan(const PointerEvent& pe)
{
    Q_UNUSED(pe);
    endPanGesture();
    m_isPanToolDragging = false;
    // Not hard-coded to the open hand: an off-page pan runs under whatever tool
    // the user actually selected, and its cursor has to come back afterwards.
    updateHighlighterCursor();
    
    m_pointerActive = false;
    m_activeSource = PointerEvent::Unknown;
}

// =============================================================================
// Off-Page Pan
// =============================================================================

bool DocumentViewport::isPointOutsideAllPages(const QPointF& viewportPos) const
{
    if (!m_document || m_document->isEdgeless() || m_document->pageCount() == 0) {
        return false;
    }

    const QPointF docPt = viewportToDocument(viewportPos);
    const int nearest = nearestPageToPoint(docPt);
    if (nearest < 0) {
        return false;
    }

    // The tolerance is a viewport distance, so it has to be unzoomed before it
    // can grow a document-space rect.
    const qreal margin = OFF_PAGE_EDGE_TOLERANCE_PX / qMax(m_zoomLevel, 0.01);
    const QRectF tolerant =
        pageRect(nearest).adjusted(-margin, -margin, margin, margin);
    return !tolerant.contains(docPt);
}

bool DocumentViewport::toolClaimsOffPagePress(const PointerEvent& pe) const
{
    switch (m_currentTool) {
        case ToolType::Lasso:
            // The selection box can be dragged past a page edge, and its
            // handles are drawn outside the box either way.
            return m_lassoSelection.isValid()
                && hitTestSelectionHandles(pe.viewportPos) != HandleHit::None;

        case ToolType::ObjectSelect:
            // The rotate handle sits above the object's top edge, so it is
            // off-page by construction for an object at the top of a page.
            if (m_selectedObjects.size() == 1
                && objectHandleAtPoint(pe.viewportPos) != HandleHit::None) {
                return true;
            }
            // Positions are clamped to the page, but rotation can push the
            // visual bounds past the edge.
            return objectAtPoint(viewportToDocument(pe.viewportPos)) != nullptr;

        case ToolType::Highlighter:
            return objectAtPoint(viewportToDocument(pe.viewportPos)) != nullptr;

        default:
            return false;
    }
}

bool DocumentViewport::shouldArmOffPagePan(const PointerEvent& pe) const
{
    if (!s_panOutsidePagesEnabled) return false;
    if (!m_document || m_document->isEdgeless()) return false;

    // Touch already pans with two fingers, and the right button carries the
    // context menu for ObjectSelect.
    if (pe.source == PointerEvent::Touch) return false;
    if (pe.button == Qt::RightButton || pe.button == Qt::MiddleButton) return false;

    if (pe.pageHit.valid()) return false;

    // A press should never arrive mid-gesture, but if one does the gesture in
    // flight owns it.
    if (m_isDrawing || m_isDrawingLasso || m_isDrawingEraserLasso
        || m_isDrawingStraightLine || m_isTransformingSelection
        || m_isCreatingTextBox || m_isDraggingObjects || m_isResizingObject) {
        return false;
    }

    if (!isPointOutsideAllPages(pe.viewportPos)) return false;

    return !toolClaimsOffPagePress(pe);
}

void DocumentViewport::cancelOffPagePan()
{
    if (!m_offPagePanArmed) {
        return;
    }
    
    if (m_offPagePanDragging) {
        endPanGesture();
        m_isPanToolDragging = false;
    }
    m_offPagePanArmed = false;
    m_offPagePanDragging = false;
    m_pointerActive = false;
    m_activeSource = PointerEvent::Unknown;
    updateHighlighterCursor();
}

void DocumentViewport::handleOffPagePanTap()
{
    const bool shiftHeld = (m_offPagePanModifiers & Qt::ShiftModifier);

    // Post-paste convenience: a tap on the empty space around the pages ends
    // the temporary paste tool state instead of doing the tool's tap action.
    if (!shiftHeld && m_hasPrePasteTool) {
        returnToPrePasteTool();
        return;
    }

    switch (m_currentTool) {
        case ToolType::Lasso:
            if (m_lassoSelection.isValid()) {
                if (m_lassoSelection.hasTransform()) {
                    applySelectionTransform();  // Also clears the selection
                } else {
                    clearLassoSelection();
                }
            }
            break;

        case ToolType::ObjectSelect:
            if (!shiftHeld && !m_selectedObjects.isEmpty()) {
                deselectAllObjects();
            }
            break;

        case ToolType::Highlighter: {
            const bool hadTextSelection = m_textSelection.isValid();
            m_textSelection.clear();
            if (hadTextSelection) emit textSelectionChanged(false);
            if (!m_selectedObjects.isEmpty()) {
                deselectAllObjects();
            }
            break;
        }

        default:
            break;
    }
}

// =============================================================================

DocumentViewport::CharacterPosition DocumentViewport::findCharacterAtPoint(const QPointF& pdfPos) const
{
    CharacterPosition result;
    
    if (m_textBoxCache.isEmpty()) {
        return result;
    }
    
    // Helper lambda to check a single box and return character position
    auto checkBox = [&](int boxIdx) -> bool {
        const PdfTextBox& box = m_textBoxCache[boxIdx];
        
        // Quick bounding box check first
        if (!box.boundingBox.contains(pdfPos)) {
            return false;
        }
        
        // Check character-level bounding boxes for precision
        if (!box.charBoundingBoxes.isEmpty()) {
            for (int charIdx = 0; charIdx < box.charBoundingBoxes.size(); ++charIdx) {
                if (box.charBoundingBoxes[charIdx].contains(pdfPos)) {
                    result.boxIndex = boxIdx;
                    result.charIndex = charIdx;
                    m_lastHitBoxIndex = boxIdx;  // Update locality hint
                    return true;
                }
            }
            // Point is in box but not in any char rect - find nearest char
            // Use the char whose horizontal center is closest to the point
            qreal minDist = std::numeric_limits<qreal>::max();
            int bestCharIdx = 0;
            for (int charIdx = 0; charIdx < box.charBoundingBoxes.size(); ++charIdx) {
                qreal charCenterX = box.charBoundingBoxes[charIdx].center().x();
                qreal dist = qAbs(pdfPos.x() - charCenterX);
                if (dist < minDist) {
                    minDist = dist;
                    bestCharIdx = charIdx;
                }
            }
            result.boxIndex = boxIdx;
            result.charIndex = bestCharIdx;
            m_lastHitBoxIndex = boxIdx;  // Update locality hint
            return true;
        } else {
            // No character boxes - return the whole word (char 0)
            result.boxIndex = boxIdx;
            result.charIndex = 0;
            m_lastHitBoxIndex = boxIdx;  // Update locality hint
            return true;
        }
    };
    
    // PERF: Spatial locality optimization
    // Check last hit box and its neighbors first (cursor usually stays nearby)
    if (m_lastHitBoxIndex >= 0 && m_lastHitBoxIndex < m_textBoxCache.size()) {
        // Check last hit box
        if (checkBox(m_lastHitBoxIndex)) {
            return result;
        }
        // Check neighbors (next and previous boxes in reading order)
        if (m_lastHitBoxIndex + 1 < m_textBoxCache.size() && checkBox(m_lastHitBoxIndex + 1)) {
            return result;
        }
        if (m_lastHitBoxIndex > 0 && checkBox(m_lastHitBoxIndex - 1)) {
            return result;
        }
    }
    
    // Fallback: Full linear scan (skip already-checked boxes)
    for (int boxIdx = 0; boxIdx < m_textBoxCache.size(); ++boxIdx) {
        // Skip boxes we already checked in the locality optimization
        if (m_lastHitBoxIndex >= 0 && 
            (boxIdx == m_lastHitBoxIndex || 
             boxIdx == m_lastHitBoxIndex + 1 || 
             boxIdx == m_lastHitBoxIndex - 1)) {
            continue;
        }
        if (checkBox(boxIdx)) {
            return result;
        }
    }
    
    return result;  // Invalid - point not in any text box
}

void DocumentViewport::updateSelectedTextAndRects()
{
    if (m_textSelection.source == TextSelection::Source::Ocr) {
        updateSelectedTextAndRects_Ocr();
    } else {
        updateSelectedTextAndRects_Pdf();
    }
}

void DocumentViewport::updateSelectedTextAndRects_Pdf()
{
    m_textSelection.selectedText.clear();
    m_textSelection.highlightRects.clear();
    
    if (m_textBoxCache.isEmpty() || 
        m_textSelection.startBoxIndex < 0 || 
        m_textSelection.endBoxIndex < 0) {
        return;
    }
    
    // Determine selection direction (forward or backward)
    int fromBox, fromChar, toBox, toChar;
    if (m_textSelection.startBoxIndex < m_textSelection.endBoxIndex ||
        (m_textSelection.startBoxIndex == m_textSelection.endBoxIndex && 
         m_textSelection.startCharIndex <= m_textSelection.endCharIndex)) {
        // Forward selection
        fromBox = m_textSelection.startBoxIndex;
        fromChar = m_textSelection.startCharIndex;
        toBox = m_textSelection.endBoxIndex;
        toChar = m_textSelection.endCharIndex;
    } else {
        // Backward selection (user dragged left/up)
        fromBox = m_textSelection.endBoxIndex;
        fromChar = m_textSelection.endCharIndex;
        toBox = m_textSelection.startBoxIndex;
        toChar = m_textSelection.startCharIndex;
    }
    
    // Build selected text and highlight rectangles
    QString selectedText;
    const qreal lineThreshold = 5.0;  // PDF points - boxes on same line
    
    // Group consecutive boxes by line for highlight rect generation
    qreal currentLineY = -1;
    QRectF currentLineRect;
    
    for (int boxIdx = fromBox; boxIdx <= toBox && boxIdx < m_textBoxCache.size(); ++boxIdx) {
        const PdfTextBox& box = m_textBoxCache[boxIdx];
        
        // Skip empty text boxes (safety check)
        if (box.text.isEmpty()) {
            continue;
        }
        
        // Determine character range for this box
        int startChar = (boxIdx == fromBox) ? fromChar : 0;
        int endChar = (boxIdx == toBox) ? toChar : static_cast<int>(box.text.length() - 1);
        
        // Clamp to valid range (now safe since we checked for empty text)
        int maxCharIdx = static_cast<int>(box.text.length()) - 1;
        startChar = qBound(0, startChar, maxCharIdx);
        endChar = qBound(0, endChar, maxCharIdx);
        
        if (startChar > endChar) {
            continue;  // Invalid range
        }
        
        // Extract text for this range
        QString boxText = box.text.mid(startChar, endChar - startChar + 1);
        if (!selectedText.isEmpty() && !boxText.isEmpty()) {
            // CJK-aware separator: MuPdfProvider emits one PdfTextBox per
            // CJK glyph, so a hard-coded space would turn copied "中文"
            // into "中 文" in the clipboard. Mirrors the same predicate used
            // by PdfSearchEngine::searchPage and the OCR text-join below.
            QChar prevTrailing = selectedText.at(selectedText.length() - 1);
            QChar nextLeading  = boxText.at(0);
            if (!isCjkLikeChar(prevTrailing) && !isCjkLikeChar(nextLeading)) {
                selectedText += QLatin1Char(' ');
            }
        }
        selectedText += boxText;
        
        // Compute highlight rect for this box's selected characters
        QRectF charRect;
        if (!box.charBoundingBoxes.isEmpty()) {
            for (int c = startChar; c <= endChar && c < box.charBoundingBoxes.size(); ++c) {
                if (charRect.isNull()) {
                    charRect = box.charBoundingBoxes[c];
                } else {
                    charRect = charRect.united(box.charBoundingBoxes[c]);
                }
            }
        } else {
            // No char boxes - use whole word box
            charRect = box.boundingBox;
        }
        
        if (charRect.isNull()) {
            continue;
        }
        
        // Check if this box is on the same line as current line rect
        qreal boxCenterY = charRect.center().y();
        if (currentLineY < 0 || qAbs(boxCenterY - currentLineY) > lineThreshold) {
            // New line - save previous line rect and start new one
            if (!currentLineRect.isNull()) {
                m_textSelection.highlightRects.append(currentLineRect);
            }
            currentLineRect = charRect;
            currentLineY = boxCenterY;
        } else {
            // Same line - extend the rect
            currentLineRect = currentLineRect.united(charRect);
        }
    }
    
    // Don't forget the last line
    if (!currentLineRect.isNull()) {
        m_textSelection.highlightRects.append(currentLineRect);
    }
    
    m_textSelection.selectedText = selectedText;
}

void DocumentViewport::updateSelectedTextAndRects_Ocr()
{
    m_textSelection.selectedText.clear();
    m_textSelection.highlightRects.clear();

    if (m_ocrBlockCache.isEmpty() ||
        m_textSelection.startBoxIndex < 0 ||
        m_textSelection.endBoxIndex < 0) {
        return;
    }

    // Normalize selection direction.
    int fromBlock, fromChar, toBlock, toChar;
    if (m_textSelection.startBoxIndex < m_textSelection.endBoxIndex ||
        (m_textSelection.startBoxIndex == m_textSelection.endBoxIndex &&
         m_textSelection.startCharIndex <= m_textSelection.endCharIndex)) {
        fromBlock = m_textSelection.startBoxIndex;
        fromChar  = m_textSelection.startCharIndex;
        toBlock   = m_textSelection.endBoxIndex;
        toChar    = m_textSelection.endCharIndex;
    } else {
        fromBlock = m_textSelection.endBoxIndex;
        fromChar  = m_textSelection.endCharIndex;
        toBlock   = m_textSelection.startBoxIndex;
        toChar    = m_textSelection.startCharIndex;
    }

    // Line-grouping threshold in PAGE coordinates (px). OCR blocks are usually
    // short (single word / phrase), so we regroup consecutive blocks within
    // the same horizontal band into one highlight rect.
    const qreal lineThreshold = 8.0;

    QString selectedText;
    qreal currentLineY = -1;
    QRectF currentLineRect;
    QChar prevTrailingChar;
    bool hasPrevChar = false;

    for (int bIdx = fromBlock; bIdx <= toBlock && bIdx < m_ocrBlockCache.size(); ++bIdx) {
        const OcrBlockRef& ref = m_ocrBlockCache[bIdx];
        if (ref.text.isEmpty()) {
            continue;
        }

        const int maxCharIdx = ref.text.length() - 1;
        int startChar = (bIdx == fromBlock) ? fromChar : 0;
        int endChar   = (bIdx == toBlock)   ? toChar   : maxCharIdx;
        startChar = qBound(0, startChar, maxCharIdx);
        endChar   = qBound(0, endChar,   maxCharIdx);
        if (startChar > endChar) {
            continue;
        }

        // Text joining with CJK-aware spacing between blocks.
        QString blockText = ref.text.mid(startChar, endChar - startChar + 1);
        if (!blockText.isEmpty()) {
            if (hasPrevChar) {
                QChar leadChar = blockText.at(0);
                if (!isCjkLikeChar(prevTrailingChar) && !isCjkLikeChar(leadChar)) {
                    selectedText += QLatin1Char(' ');
                }
            }
            selectedText += blockText;
            prevTrailingChar = blockText.at(blockText.length() - 1);
            hasPrevChar = true;
        }

        // Build the per-character rect for this block's selection range.
        QRectF charRect;
        if (!ref.charRects.isEmpty()) {
            for (int c = startChar; c <= endChar && c < ref.charRects.size(); ++c) {
                if (charRect.isNull()) charRect = ref.charRects[c];
                else                   charRect = charRect.united(ref.charRects[c]);
            }
        } else {
            charRect = ref.blockRect;
        }
        if (charRect.isNull()) {
            continue;
        }

        qreal boxCenterY = charRect.center().y();
        if (currentLineY < 0 || qAbs(boxCenterY - currentLineY) > lineThreshold) {
            if (!currentLineRect.isNull()) {
                m_textSelection.highlightRects.append(currentLineRect);
            }
            currentLineRect = charRect;
            currentLineY = boxCenterY;
        } else {
            currentLineRect = currentLineRect.united(charRect);
        }
    }

    if (!currentLineRect.isNull()) {
        m_textSelection.highlightRects.append(currentLineRect);
    }

    m_textSelection.selectedText = selectedText;
}

void DocumentViewport::finalizeTextSelection()
{
    if (!m_textSelection.isValid()) {
        return;
    }
    
    // Emit signal for UI feedback
    emit textSelected(m_textSelection.selectedText);
    
    // Action Bar: Notify that text selection now exists
    emit textSelectionChanged(true);
    
    // qDebug() << "Text selected:" << m_textSelection.selectedText.left(50) 
             // << (m_textSelection.selectedText.length() > 50 ? "..." : "");
}

