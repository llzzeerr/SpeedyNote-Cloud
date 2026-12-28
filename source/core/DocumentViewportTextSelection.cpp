// ============================================================================
// DocumentViewport - PDF search, text selection and adjust mode
// ============================================================================
// Search match highlights, text selection overlay/painting, highlight adjust geometry helpers and session lifecycle.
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
// PDF Search Highlighting
// ============================================================================

void DocumentViewport::setSearchMatches(const QVector<PdfSearchMatch>& matches, 
                                         int currentIndex, int pageIndex)
{
    m_searchMatches = matches;
    m_currentSearchMatchIndex = currentIndex;
    m_searchMatchPageIndex = pageIndex;
    
    // Trigger repaint to show highlights
    update();
}

void DocumentViewport::clearSearchMatches()
{
    m_searchMatches.clear();
    m_currentSearchMatchIndex = -1;
    m_searchMatchPageIndex = -1;
    
    // Trigger repaint to remove highlights
    update();
}

void DocumentViewport::selectWordAtPoint(const QPointF& pagePos, int pageIndex)
{
    const bool ocrMode = (m_highlighterMode == HighlighterMode::Ocr);

    if (ocrMode) {
        loadOcrBlocksForPage(pageIndex);
        for (int bIdx = 0; bIdx < m_ocrBlockCache.size(); ++bIdx) {
            const OcrBlockRef& ref = m_ocrBlockCache[bIdx];
            if (ref.text.isEmpty()) continue;
            if (!ref.blockRect.contains(pagePos)) continue;

            m_textSelection.clear();
            m_textSelection.source = TextSelection::Source::Ocr;
            m_textSelection.pageIndex = pageIndex;
            m_textSelection.startBoxIndex = bIdx;
            m_textSelection.startCharIndex = 0;
            m_textSelection.endBoxIndex = bIdx;
            m_textSelection.endCharIndex = ref.text.length() - 1;

            updateSelectedTextAndRects();
            finalizeTextSelection();
            update();
            return;
        }
        return;
    }

    // PDF mode (original implementation)
    loadTextBoxesForPage(pageIndex);
    QPointF pdfPos(pagePos.x() * PAGE_TO_PDF_SCALE, pagePos.y() * PAGE_TO_PDF_SCALE);
    
    for (int boxIdx = 0; boxIdx < m_textBoxCache.size(); ++boxIdx) {
        const PdfTextBox& box = m_textBoxCache[boxIdx];
        if (box.boundingBox.contains(pdfPos)) {
            if (box.text.isEmpty()) {
                continue;
            }
            
            m_textSelection.clear();
            m_textSelection.source = TextSelection::Source::Pdf;
            m_textSelection.pageIndex = pageIndex;
            
            m_textSelection.startBoxIndex = boxIdx;
            m_textSelection.startCharIndex = 0;
            m_textSelection.endBoxIndex = boxIdx;
            m_textSelection.endCharIndex = static_cast<int>(box.text.length()) - 1;
            
            updateSelectedTextAndRects();
            finalizeTextSelection();
            update();
            return;
        }
    }
}

void DocumentViewport::selectLineAtPoint(const QPointF& pagePos, int pageIndex)
{
    const bool ocrMode = (m_highlighterMode == HighlighterMode::Ocr);

    if (ocrMode) {
        loadOcrBlocksForPage(pageIndex);
        int clickedIdx = -1;
        for (int i = 0; i < m_ocrBlockCache.size(); ++i) {
            if (m_ocrBlockCache[i].blockRect.contains(pagePos)) {
                clickedIdx = i;
                break;
            }
        }
        if (clickedIdx < 0) {
            return;
        }

        // Page-coord threshold ≈ slightly larger than PDF one because OCR
        // block Y-centers can be noisier than embedded PDF text.
        const qreal lineThreshold = 10.0;
        qreal targetY = m_ocrBlockCache[clickedIdx].blockRect.center().y();

        int firstOnLine = clickedIdx;
        int lastOnLine  = clickedIdx;
        for (int i = 0; i < m_ocrBlockCache.size(); ++i) {
            qreal y = m_ocrBlockCache[i].blockRect.center().y();
            if (qAbs(y - targetY) <= lineThreshold) {
                if (i < firstOnLine) firstOnLine = i;
                if (i > lastOnLine)  lastOnLine  = i;
            }
        }

        m_textSelection.clear();
        m_textSelection.source = TextSelection::Source::Ocr;
        m_textSelection.pageIndex = pageIndex;
        m_textSelection.startBoxIndex = firstOnLine;
        m_textSelection.startCharIndex = 0;
        m_textSelection.endBoxIndex = lastOnLine;

        const OcrBlockRef& lastRef = m_ocrBlockCache[lastOnLine];
        m_textSelection.endCharIndex = lastRef.text.isEmpty() ? 0 : lastRef.text.length() - 1;

        updateSelectedTextAndRects();
        finalizeTextSelection();
        update();
        return;
    }

    // PDF mode (original implementation)
    loadTextBoxesForPage(pageIndex);
    QPointF pdfPos(pagePos.x() * PAGE_TO_PDF_SCALE, pagePos.y() * PAGE_TO_PDF_SCALE);
    
    int clickedBoxIdx = -1;
    for (int i = 0; i < m_textBoxCache.size(); ++i) {
        if (m_textBoxCache[i].boundingBox.contains(pdfPos)) {
            clickedBoxIdx = i;
            break;
        }
    }
    
    if (clickedBoxIdx < 0) {
        return;
    }
    
    const qreal lineThreshold = 5.0;  // PDF points
    qreal targetY = m_textBoxCache[clickedBoxIdx].boundingBox.center().y();
    
    int firstBoxOnLine = clickedBoxIdx;
    int lastBoxOnLine = clickedBoxIdx;
    
    for (int i = 0; i < m_textBoxCache.size(); ++i) {
        qreal boxY = m_textBoxCache[i].boundingBox.center().y();
        if (qAbs(boxY - targetY) <= lineThreshold) {
            if (i < firstBoxOnLine) firstBoxOnLine = i;
            if (i > lastBoxOnLine) lastBoxOnLine = i;
        }
    }
    
    m_textSelection.clear();
    m_textSelection.source = TextSelection::Source::Pdf;
    m_textSelection.pageIndex = pageIndex;
    m_textSelection.startBoxIndex = firstBoxOnLine;
    m_textSelection.startCharIndex = 0;
    m_textSelection.endBoxIndex = lastBoxOnLine;
    
    const PdfTextBox& lastBox = m_textBoxCache[lastBoxOnLine];
    m_textSelection.endCharIndex = lastBox.text.isEmpty() ? 0 : static_cast<int>(lastBox.text.length() - 1);
    
    updateSelectedTextAndRects();
    finalizeTextSelection();
    update();
}

// ============================================================================
// Text Selection Rendering
// ============================================================================

void DocumentViewport::renderTextSelectionOverlay(QPainter& painter, int pageIndex)
{
    // Only render if there's a valid selection or actively selecting
    if (m_textSelection.highlightRects.isEmpty() && !m_textSelection.isSelecting) {
        return;
    }

    // Edgeless selections use document-space coordinates and span tiles, so
    // skip the page-index match test. Paged rendering only draws the overlay
    // on the page that actually has the selection.
    const bool edgelessRender = (pageIndex < 0);
    if (!edgelessRender && m_textSelection.pageIndex != pageIndex) {
        return;
    }
    
    painter.save();
    
    // Selection color (Windows selection blue with transparency)
    QColor selectionColor(0, 120, 215, 100);
    painter.setBrush(selectionColor);
    painter.setPen(Qt::NoPen);
    
    // Highlight rectangles are stored in PDF coords for PDF-source selections
    // (need scaling) and in page coords for OCR-source selections (no scaling).
    const bool ocrSelection = (m_textSelection.source == TextSelection::Source::Ocr);
    auto toPageRect = [ocrSelection](const QRectF& rect) {
        if (ocrSelection) {
            return rect;
        }
        return QRectF(rect.x() * PDF_TO_PAGE_SCALE, rect.y() * PDF_TO_PAGE_SCALE,
                      rect.width() * PDF_TO_PAGE_SCALE,
                      rect.height() * PDF_TO_PAGE_SCALE);
    };

    for (const QRectF& rect : m_textSelection.highlightRects) {
        painter.drawRect(toPageRect(rect));
    }

    // Adjust mode gets carets at the two ends, so it is obvious which edges a
    // tap can move. updateSelectedTextAndRects() emits the rects in reading
    // order, so the first rect's left edge is the range's start and the last
    // rect's right edge is its end.
    if (m_adjustSession.active && !m_textSelection.highlightRects.isEmpty()) {
        const QRectF startRect = toPageRect(m_textSelection.highlightRects.first());
        const QRectF endRect = toPageRect(m_textSelection.highlightRects.last());

        QPen caretPen(QColor(0, 90, 190));
        // Constant on-screen thickness: the painter carries the page transform.
        caretPen.setWidthF(m_zoomLevel > 0.0 ? 2.0 / m_zoomLevel : 2.0);
        caretPen.setCapStyle(Qt::FlatCap);
        painter.setPen(caretPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(startRect.topLeft(), startRect.bottomLeft());
        painter.drawLine(endRect.topRight(), endRect.bottomRight());
    }
    
    painter.restore();
}

void DocumentViewport::renderSearchMatchesOverlay(QPainter& painter, int pageIndex)
{
    // Only render if we have matches on this page
    if (m_searchMatches.isEmpty() || m_searchMatchPageIndex != pageIndex) {
        return;
    }
    
    painter.save();
    painter.setPen(Qt::NoPen);
    
    // Draw all matches
    for (int i = 0; i < m_searchMatches.size(); ++i) {
        const PdfSearchMatch& match = m_searchMatches[i];
        
        // Choose color: orange for current, yellow for others
        QColor fillColor = (i == m_currentSearchMatchIndex) 
            ? m_searchHighlightCurrent 
            : m_searchHighlightOther;
        
        painter.setBrush(fillColor);

        QRectF pageRect;
        if (match.source == PdfSearchMatch::PdfText) {
            // PDF coords (72 DPI) → page coords (96 DPI)
            const QRectF& r = match.boundingRect;
            pageRect = QRectF(
                r.x() * PDF_TO_PAGE_SCALE,
                r.y() * PDF_TO_PAGE_SCALE,
                r.width() * PDF_TO_PAGE_SCALE,
                r.height() * PDF_TO_PAGE_SCALE);
        } else {
            // OcrText: already in page coords (96 DPI)
            pageRect = match.boundingRect;
        }
        
        painter.drawRect(pageRect);
    }
    
    painter.restore();
}

void DocumentViewport::renderSearchMatchesOverlayEdgeless(QPainter& painter)
{
    if (m_searchMatches.isEmpty()) return;

    painter.save();
    painter.setPen(Qt::NoPen);

    int tileSize = Document::EDGELESS_TILE_SIZE;

    for (int i = 0; i < m_searchMatches.size(); ++i) {
        const PdfSearchMatch& match = m_searchMatches[i];
        if (match.source != PdfSearchMatch::OcrTextTile
            && match.source != PdfSearchMatch::TextBoxObjTile) continue;

        QColor fillColor = (i == m_currentSearchMatchIndex) 
            ? m_searchHighlightCurrent 
            : m_searchHighlightOther;
        painter.setBrush(fillColor);

        // Convert tile-local rect to document coords
        QRectF docRect(
            static_cast<qreal>(match.tileX) * tileSize + match.boundingRect.x(),
            static_cast<qreal>(match.tileY) * tileSize + match.boundingRect.y(),
            match.boundingRect.width(),
            match.boundingRect.height());

        painter.drawRect(docRect);
    }

    painter.restore();
}

LinkObject* DocumentViewport::commitHighlightAnnotation()
{
    // Validate selection
    if (!m_textSelection.isValid() || m_textSelection.highlightRects.isEmpty()) {
        return nullptr;
    }

    if (!m_document) {
        return nullptr;
    }

    // Nothing to do in select-only mode, or if the style somehow reads None
    // (defensive; the release handler guards both, but we stay safe for future
    // call sites).
    if (!m_highlightOnRelease || m_autoHighlightStyle == HighlightStyle::None) {
        m_textSelection.clear();
        return nullptr;
    }

    const bool ocrSelection = (m_textSelection.source == TextSelection::Source::Ocr);
    const bool edgeless     = m_document->isEdgeless();
    const int pageIndex     = m_textSelection.pageIndex;

    // Only OCR selections reach here in edgeless (PDF mode is disabled).
    if (edgeless && !ocrSelection) {
        m_textSelection.clear();
        return nullptr;
    }

    if (!edgeless && !m_document->page(pageIndex)) {
        return nullptr;
    }

    const QVector<QRectF> regionRects = selectionRectsInContainerSpace();

    if (regionRects.isEmpty()) {
        m_textSelection.clear();
        return nullptr;
    }

    // No ink is emitted: the annotation owns the geometry, so the entire commit
    // is one ObjectInsert entry and undo can never leave half a highlight
    // behind.
    LinkObject* annotation = createLinkObjectForHighlight(pageIndex, regionRects);

    // Clear the text selection
    m_textSelection.clear();

    if (annotation) {
        emit documentModified();
        update();
    }

#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Committed highlight annotation with" << regionRects.size()
             << "rects on page" << pageIndex;
#endif

    return annotation;
}

// ============================================================================
// Stage 3: Adjust mode - geometry helpers
// ============================================================================

QVector<QRectF> DocumentViewport::selectionRectsInContainerSpace() const
{
    // The space the annotation stores its region in: page coordinates when
    // paged, document coordinates when edgeless. PDF text rects are 72 DPI and
    // need scaling; OCR rects already match their container (see
    // loadOcrBlocksForPage).
    const bool ocrSelection =
        (m_textSelection.source == TextSelection::Source::Ocr);

    QVector<QRectF> out;
    out.reserve(m_textSelection.highlightRects.size());
    for (const QRectF& srcRect : m_textSelection.highlightRects) {
        if (srcRect.width() < 0.1 || srcRect.height() < 0.1) {
            continue;
        }
        if (ocrSelection) {
            out.append(srcRect);
        } else {
            out.append(QRectF(srcRect.x() * PDF_TO_PAGE_SCALE,
                              srcRect.y() * PDF_TO_PAGE_SCALE,
                              srcRect.width() * PDF_TO_PAGE_SCALE,
                              srcRect.height() * PDF_TO_PAGE_SCALE));
        }
    }
    return out;
}

bool DocumentViewport::resolveRegionContainer(LinkObject* link, int* pageIndex,
                                              QPointF* containerOrigin,
                                              Document::TileCoord* tileCoordOut)
{
    if (!link || !m_document) {
        return false;
    }

    Document::TileCoord tileCoord{};
    Page* page = findPageContainingObject(link, &tileCoord);
    if (!page) {
        return false;
    }
    if (tileCoordOut) *tileCoordOut = tileCoord;

    if (m_document->isEdgeless()) {
        // The OCR cache is built in document space, but the annotation's rects
        // are tile-local, so callers need the tile origin to bridge them.
        if (pageIndex) *pageIndex = 0;
        if (containerOrigin) {
            *containerOrigin =
                QPointF(tileCoord.first * Document::EDGELESS_TILE_SIZE,
                        tileCoord.second * Document::EDGELESS_TILE_SIZE);
        }
        return true;
    }

    const int idx = m_document->pageIndexByUuid(page->uuid);
    if (idx < 0) {
        return false;
    }
    if (pageIndex) *pageIndex = idx;
    if (containerOrigin) *containerOrigin = QPointF();
    return true;
}

bool DocumentViewport::deriveRegionEndpoints(LinkObject* link,
                                             TextSelection& out)
{
    if (!link || link->region.isEmpty() || !m_document) {
        return false;
    }

    int pageIndex = -1;
    QPointF containerOrigin;
    if (!resolveRegionContainer(link, &pageIndex, &containerOrigin)) {
        return false;
    }

    // Edgeless never had a PDF text layer to select from, so an edgeless region
    // is OCR-sourced regardless of what an imported range claims.
    const bool ocr = m_document->isEdgeless()
                     || link->region.sourceRange.source
                            == HighlightRegion::Source::Ocr;

    out.clear();
    out.source = ocr ? TextSelection::Source::Ocr : TextSelection::Source::Pdf;
    out.pageIndex = pageIndex;

    if (ocr) {
        loadOcrBlocksForPage(pageIndex);
    } else {
        loadTextBoxesForPage(pageIndex);
    }

    // Probe the region's own geometry rather than trusting the stored indices.
    // Box indices address a lazily rebuilt cache, and in edgeless the OCR cache
    // is re-sorted across whichever tiles happen to be loaded, so a stored
    // index can silently mean a different block than it did at commit time.
    const QVector<QRectF> pageRects = link->regionRectsInPageSpace();
    if (!pageRects.isEmpty()) {
        auto probe = [&](const QRectF& rect, bool leftEdge) -> CharacterPosition {
            QRectF r = rect.translated(containerOrigin);
            // Nudge inward so the probe lands on a glyph rather than on the
            // boundary between two of them.
            const qreal inset = qMin(2.0, r.width() * 0.25);
            const QPointF pt(leftEdge ? r.left() + inset : r.right() - inset,
                             r.center().y());
            if (ocr) {
                return findOcrCharAtPoint(pt);
            }
            return findCharacterAtPoint(QPointF(pt.x() * PAGE_TO_PDF_SCALE,
                                                pt.y() * PAGE_TO_PDF_SCALE));
        };

        const CharacterPosition first = probe(pageRects.first(), true);
        const CharacterPosition last = probe(pageRects.last(), false);
        if (first.isValid() && last.isValid()) {
            out.startBoxIndex = first.boxIndex;
            out.startCharIndex = first.charIndex;
            out.endBoxIndex = last.boxIndex;
            out.endCharIndex = last.charIndex;
            return true;
        }
    }

    // Geometry could not be resolved (missing PDF, OCR not run on this page,
    // tiles not loaded). The stored range is the only remaining lead.
    const HighlightRegion::SourceRange& stored = link->region.sourceRange;
    if (stored.isUsable()) {
        out.startBoxIndex = stored.startBoxIndex;
        out.startCharIndex = stored.startCharIndex;
        out.endBoxIndex = stored.endBoxIndex;
        out.endCharIndex = stored.endCharIndex;
        return true;
    }

    out.clear();
    return false;
}

void DocumentViewport::snapEndpointToWord(TextSelection::Source source,
                                          int boxIndex, int& charIndex,
                                          bool toStart) const
{
    if (source == TextSelection::Source::Pdf) {
        // MuPdfProvider emits one PdfTextBox per word, so the box *is* the word
        // and snapping is just picking the right end of it.
        if (boxIndex < 0 || boxIndex >= m_textBoxCache.size()) {
            return;
        }
        const int len = m_textBoxCache[boxIndex].text.length();
        if (len <= 0) {
            return;
        }
        charIndex = toStart ? 0 : len - 1;
        return;
    }

    // An OCR block is a whole paragraph, so word boundaries have to be found
    // inside its text.
    if (boxIndex < 0 || boxIndex >= m_ocrBlockCache.size()) {
        return;
    }
    const QString& text = m_ocrBlockCache[boxIndex].text;
    if (text.isEmpty()) {
        return;
    }

    int i = qBound(0, charIndex, text.length() - 1);
    // CJK is not space-separated: every glyph is its own word, so snapping
    // outward would swallow the rest of the sentence.
    if (isCjkLikeChar(text.at(i))) {
        charIndex = i;
        return;
    }

    auto isBoundary = [](QChar c) { return c.isSpace() || isCjkLikeChar(c); };
    if (toStart) {
        while (i > 0 && !isBoundary(text.at(i - 1))) --i;
    } else {
        while (i + 1 < text.length() && !isBoundary(text.at(i + 1))) ++i;
    }
    charIndex = i;
}

// ============================================================================
// Stage 3: Adjust mode - session lifecycle
// ============================================================================

LinkObject* DocumentViewport::resolveAdjustTarget() const
{
    if (!m_adjustSession.active || !m_document) {
        return nullptr;
    }

    Page* container = nullptr;
    if (m_document->isEdgeless()) {
        container = m_document->getTile(m_adjustSession.tileCoord.first,
                                        m_adjustSession.tileCoord.second);
    } else if (m_adjustSession.pageIndex >= 0
               && m_adjustSession.pageIndex < m_document->pageCount()) {
        container = m_document->page(m_adjustSession.pageIndex);
    }
    if (!container) {
        return nullptr;
    }

    InsertedObject* object = container->objectById(m_adjustSession.objectId);
    if (!object || object->type() != QLatin1String("link")) {
        return nullptr;
    }
    return static_cast<LinkObject*>(object);
}

bool DocumentViewport::beginHighlightAdjust()
{
    if (m_adjustSession.active) {
        return true;
    }

    LinkObject* link = selectedLinkForBar();
    if (!link || link->region.isEmpty() || !m_document) {
        return false;
    }
    if (link->locked) {
        return false;
    }

    int pageIndex = -1;
    Document::TileCoord tileCoord{};
    if (!resolveRegionContainer(link, &pageIndex, nullptr, &tileCoord)) {
        return false;
    }

    // Adjust is a text-range operation and needs the Highlighter's character
    // caches and selection machinery, so it owns the mode. The guard keeps
    // setCurrentTool()'s leave-ObjectSelect deselect from dropping our target.
    if (m_currentTool != ToolType::Highlighter) {
        m_enteringAdjustMode = true;
        setCurrentTool(ToolType::Highlighter);
        m_enteringAdjustMode = false;
    }

    m_adjustSession.clear();
    m_adjustSession.objectId = link->id;
    m_adjustSession.pageIndex = pageIndex;
    m_adjustSession.tileCoord = tileCoord;
    m_adjustSession.startRegion = link->region;
    m_adjustSession.startPosition = link->position;
    m_adjustSession.startSize = link->size;
    m_adjustSession.startIconColor = link->iconColor;
    m_adjustSession.active = true;

    TextSelection derived;
    if (deriveRegionEndpoints(link, derived)) {
        m_textSelection = derived;
        updateSelectedTextAndRects();
        m_adjustSession.endpointsResolved =
            !m_textSelection.highlightRects.isEmpty();
    }
    if (!m_adjustSession.endpointsResolved) {
        // No live range recovered: there is no anchor for tap-moves-the-near-
        // edge to hold, so only drag-redefine remains (the degradation path the
        // design already specifies).
        m_textSelection.clear();
    }

    syncLinkObjectBar();
    updateHighlighterCursor();
    update();
    return true;
}

bool DocumentViewport::applyAdjustedRangeToRegion()
{
    LinkObject* link = resolveAdjustTarget();
    if (!link || !m_document || !m_textSelection.isValid()) {
        return false;
    }

    QVector<QRectF> rects = selectionRectsInContainerSpace();
    if (rects.isEmpty()) {
        return false;
    }

    if (m_document->isEdgeless()) {
        // Region rects are stored tile-local, and the tile is fixed for the
        // whole session; re-homing happens once at commit.
        const QPointF tileOrigin(
            m_adjustSession.tileCoord.first * Document::EDGELESS_TILE_SIZE,
            m_adjustSession.tileCoord.second * Document::EDGELESS_TILE_SIZE);
        for (QRectF& r : rects) {
            r.translate(-tileOrigin);
        }
    }

    const HighlightRegion::Style style = link->region.style;
    const QColor color = link->region.color;
    link->setRegionFromPageRects(rects);
    link->region.style = style;
    link->region.color = color;
    link->region.sourceRange = buildHighlightSourceRange(
        m_document->isEdgeless() ? 0 : m_adjustSession.pageIndex);

    m_document->updateMaxObjectExtent(link);
    if (m_document->isEdgeless()) {
        m_document->markTileDirty(m_adjustSession.tileCoord);
    } else if (m_adjustSession.pageIndex >= 0) {
        m_document->markPageDirty(m_adjustSession.pageIndex);
    }

    updateLinkObjectBarGeometry();
    return true;
}

void DocumentViewport::commitHighlightAdjust()
{
    if (!m_adjustSession.active) {
        return;
    }

    LinkObject* link = resolveAdjustTarget();
    const AdjustSession session = m_adjustSession;
    m_adjustSession.clear();

    if (link && m_document) {
        // Appearance counts too: a recolour or restyle made mid-session folds
        // into this one entry rather than pushing its own.
        const bool changed =
            link->region.rects != session.startRegion.rects
            || link->region.style != session.startRegion.style
            || link->region.color != session.startRegion.color
            || link->position != session.startPosition
            || link->size != session.startSize;

        if (changed) {
            Document::TileCoord newTile = session.tileCoord;
            if (m_document->isEdgeless()) {
                // Re-ranging moves the bounding box, which is the object's
                // position, so the mark may now belong to a different tile.
                relocateObjectsToCorrectTiles();
                for (const auto& coord : m_document->allLoadedTileCoords()) {
                    Page* tile = m_document->getTile(coord.first, coord.second);
                    if (tile && tile->objectById(link->id)) {
                        newTile = coord;
                        break;
                    }
                }
            }

            pushObjectRegionChangeUndo(link, session.startRegion,
                                       session.startPosition, session.startSize,
                                       session.startIconColor,
                                       session.pageIndex, session.tileCoord,
                                       newTile);
            markLinkContainerDirtyAndRefreshOutline(link);
            emit documentModified();
            if (!m_document->isEdgeless() && session.pageIndex >= 0) {
                m_pendingThumbnailPages.insert(session.pageIndex);
                emit pageModified(session.pageIndex);
            }
        }
    }

    if (m_textSelection.isValid()) {
        m_textSelection.clear();
        emit textSelectionChanged(false);
    }

    syncLinkObjectBar();
    updateHighlighterCursor();
    update();
}

void DocumentViewport::discardHighlightAdjust()
{
    if (!m_adjustSession.active) {
        return;
    }

    // Neither commit nor revert: used when the target or the whole document is
    // going away, where a region-change undo entry would be stray noise ahead
    // of the delete and reverting would fight the delete's own snapshot.
    m_adjustSession.clear();
    if (m_textSelection.isValid()) {
        m_textSelection.clear();
        emit textSelectionChanged(false);
    }
}

void DocumentViewport::cancelHighlightAdjust()
{
    if (!m_adjustSession.active) {
        return;
    }

    LinkObject* link = resolveAdjustTarget();
    const AdjustSession session = m_adjustSession;
    m_adjustSession.clear();

    if (link && m_document) {
        const bool tintReverted = session.startIconColor.isValid()
                                  && link->iconColor != session.startIconColor;

        link->region = session.startRegion;
        link->position = session.startPosition;
        link->size = session.startSize;
        if (session.startIconColor.isValid())
            link->iconColor = session.startIconColor;
        m_document->updateMaxObjectExtent(link);
        if (m_document->isEdgeless()) {
            m_document->markTileDirty(session.tileCoord);
        } else if (session.pageIndex >= 0) {
            m_document->markPageDirty(session.pageIndex);
        }

        if (tintReverted) {
            // A recolour mid-session already pushed the new tint into the
            // outline cache and the notes sidebar; both have to come back with
            // it. Only the appearance signal fires: the set of annotations is
            // unchanged, so rebuilding the sidebar would collapse its subtrees
            // for nothing.
            markLinkContainerDirtyAndRefreshOutline(link);
            emit linkObjectAppearanceChanged(link->id, link->description,
                                             link->iconColor);
        }
    }

    if (m_textSelection.isValid()) {
        m_textSelection.clear();
        emit textSelectionChanged(false);
    }

    syncLinkObjectBar();
    updateHighlighterCursor();
    update();
}

void DocumentViewport::copySelectedTextToClipboard()
{
    if (!m_textSelection.isValid() || m_textSelection.selectedText.isEmpty()) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "copySelectedTextToClipboard: No text selected";
        #endif
        return;
    }
    
    QClipboard* clipboard = QGuiApplication::clipboard();
    clipboard->setText(m_textSelection.selectedText);
    
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Copied to clipboard:" << m_textSelection.selectedText.left(50)
             << (m_textSelection.selectedText.length() > 50 ? "..." : "");
    #endif
}

void DocumentViewport::addPointToStroke(const QPointF& pagePos, qreal pressure, qint64 timestamp)
{
    // ========== OPTIMIZATION: Point Decimation ==========
    // At 360Hz, consecutive points are often <1 pixel apart.
    // Skip points that are too close to reduce memory and rendering work.
    // This typically reduces point count by 50-70% with no visible quality loss.
    // The threshold is zoom-aware: MIN_SCREEN_DISTANCE screen pixels mapped to
    // document space, so decimation granularity stays constant on screen.
    
    // Apply the pen preset's min-width floor here as well so callers that
    // forward raw pressure (e.g. paged-mode startStroke) inherit the floor
    // without every call site having to remember.  For markers this is a
    // no-op since useFixedPressure already clamps pressure to 1.0 upstream.
    const qreal flooredPressure = applyPenPressureFloor(pressure);

    if (!m_currentStroke.points.isEmpty()) {
        const QPointF& lastPos = m_currentStroke.points.last().pos;
        qreal dx = pagePos.x() - lastPos.x();
        qreal dy = pagePos.y() - lastPos.y();
        qreal distSq = dx * dx + dy * dy;

        qreal docThreshold = MIN_SCREEN_DISTANCE / m_zoomLevel;
        if (distSq < docThreshold * docThreshold) {
            // Point too close - but update pressure peak if higher.
            // Compare the *floored* pressure so the stored peak never slips
            // below the preset's min-width floor.
            if (flooredPressure > m_currentStroke.points.last().pressure) {
                m_currentStroke.points.last().pressure = flooredPressure;
            }
            return;  // Skip this point
        }
    }

    StrokePoint pt;
    pt.pos = pagePos;
    pt.pressure = flooredPressure;
    pt.timestamp = timestamp;
    m_currentStroke.points.append(pt);
    
    // ========== OPTIMIZATION: Dirty Region Update ==========
    // Only repaint the small region around the new point instead of the entire widget.
    // This significantly improves performance, especially on lower-end hardware.
    
    // Use current stroke's thickness (may be pen or marker - marker is typically larger)
    qreal padding = m_currentStroke.baseThickness * 2 * m_zoomLevel;  // Extra padding for stroke width
    
    // Convert page position to viewport coordinates
    QPointF vpPos = pageToViewport(m_activeDrawingPage, pagePos);
    QRectF dirtyRect(vpPos.x() - padding, vpPos.y() - padding, padding * 2, padding * 2);
    
    // Include line from previous point if exists
    if (m_currentStroke.points.size() > 1) {
        const auto& prevPt = m_currentStroke.points[m_currentStroke.points.size() - 2];
        QPointF prevVpPos = pageToViewport(m_activeDrawingPage, prevPt.pos);
        QRectF prevRect(prevVpPos.x() - padding, prevVpPos.y() - padding, padding * 2, padding * 2);
        dirtyRect = dirtyRect.united(prevRect);
    }
    
    // Update only the dirty region (much faster than full widget repaint)
    update(dirtyRect.toRect().adjusted(-2, -2, 2, 2));
}

