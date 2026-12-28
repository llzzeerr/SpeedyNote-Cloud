// ============================================================================
// DocumentViewport - PDF page cache and async rendering
// ============================================================================
// Paged/tiled PDF pixmap lookup, DPI invalidation, async render requests/preload, capacity eviction and stroke-cache preloading.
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

// ===== Thread-Local PDF Provider Cache =====
// 
// Each thread in the QThreadPool keeps its own cached PdfProvider to avoid
// re-opening and parsing the PDF file for every page render. This significantly
// improves scrolling performance for large PDFs.
//
// Cache entry: stores the PDF path and the provider instance.
// When the path changes (different document), the old provider is released
// and a new one is created for the new document.

struct ThreadPdfCache {
    QString pdfPath;
    std::unique_ptr<PdfProvider> provider;
    
    PdfProvider* getOrCreate(const QString& path) {
        if (pdfPath != path || !provider || !provider->isValid()) {
            // Different file or invalid provider - create new one
            pdfPath = path;
            provider = PdfProvider::create(path);
        }
        return provider.get();
    }
    
    void clear() {
        pdfPath.clear();
        provider.reset();
    }
};

// Thread-local storage: each worker thread in QThreadPool gets its own cache
static QThreadStorage<ThreadPdfCache> s_threadPdfCache;




// ===== PDF Cache Helpers (Task 1.3.6) =====

QPixmap DocumentViewport::lookupCachedPdfPage(const QString& sourceId, int pageIndex, qreal dpi) const
{
    if (!m_document) {
        return QPixmap();
    }

    // Thread-safe cache lookup. Never renders (SP2): safe on the paint path
    // while scrolling.
    QMutexLocker locker(&m_pdfCacheMutex);
    for (const PdfCacheEntry& entry : m_pdfCache) {
        if (entry.matches(sourceId, pageIndex, dpi)) {
            return entry.pixmap;  // Cache hit
        }
    }
    return QPixmap();  // Miss - caller decides whether to render synchronously
}

QPixmap DocumentViewport::lookupAnyCachedPdfPage(const QString& sourceId, int pageIndex,
                                                 qreal* outDpi) const
{
    QMutexLocker locker(&m_pdfCacheMutex);
    const PdfCacheEntry* best = nullptr;
    for (const PdfCacheEntry& entry : m_pdfCache) {
        if (entry.sourceId != sourceId || entry.pageIndex != pageIndex ||
            entry.pixmap.isNull()) {
            continue;
        }
        if (!best || entry.dpi > best->dpi) {
            best = &entry;
        }
    }
    if (!best) {
        return QPixmap();
    }
    if (outDpi) {
        *outDpi = best->dpi;
    }
    return best->pixmap;
}

void DocumentViewport::pruneStalePdfCacheDpi(qreal keepDpi)
{
    QMutexLocker locker(&m_pdfCacheMutex);
    if (m_pdfCache.size() <= m_pdfCacheCapacity && m_pdfCache.size() <= 2) {
        return;
    }

    QVector<PdfCacheEntry> kept;
    QSet<QPair<QString, int>> seenPages;
    for (const PdfCacheEntry& entry : m_pdfCache) {
        const auto key = qMakePair(entry.sourceId, entry.pageIndex);
        if (seenPages.contains(key)) {
            continue;
        }
        seenPages.insert(key);

        const PdfCacheEntry* exact = nullptr;
        const PdfCacheEntry* fallback = nullptr;
        qreal fallbackDistance = 0;
        for (const PdfCacheEntry& candidate : m_pdfCache) {
            if (candidate.sourceId != entry.sourceId ||
                candidate.pageIndex != entry.pageIndex ||
                candidate.pixmap.isNull()) {
                continue;
            }
            const bool matches = (keepDpi > 0 && candidate.dpi > 0)
                ? qFuzzyCompare(candidate.dpi, keepDpi)
                : (candidate.dpi == keepDpi);
            if (matches) {
                exact = &candidate;
            } else {
                const qreal distance = qAbs(candidate.dpi - keepDpi);
                if (!fallback || distance < fallbackDistance) {
                    fallback = &candidate;
                    fallbackDistance = distance;
                }
            }
        }
        if (exact) {
            kept.append(*exact);
        }
        // Always keep one nearby DPI per page as a no-blank fallback while
        // the settled high-DPI render is in flight.
        if (fallback) {
            kept.append(*fallback);
        }
    }
    m_pdfCache = kept;
    m_cachedDpi = keepDpi;
    evictFurthestCacheEntries();
}

QPixmap DocumentViewport::getCachedPdfPage(const QString& sourceId, int pageIndex, qreal dpi)
{
    if (!m_document) {
        return QPixmap();
    }
    
    // Fast path: return the cached pixmap if present (no render).
    QPixmap cached = lookupCachedPdfPage(sourceId, pageIndex, dpi);
    if (!cached.isNull()) {
        return cached;
    }
    
    // Cache miss - render synchronously (for visible pages that MUST be shown).
    // This should only happen on first paint of a new page (settled state).
    // The expensive render runs without holding the cache mutex; we lock only
    // to insert the result below.
    
#ifdef SPEEDYNOTE_DEBUG
    // Build cache contents string for debug
    QString cacheContents;
    {
        QMutexLocker debugLocker(&m_pdfCacheMutex);
        for (const PdfCacheEntry& e : m_pdfCache) {
            if (!cacheContents.isEmpty()) cacheContents += ",";
            cacheContents += QString::number(e.pageIndex);
        }
    }
    qDebug() << "PDF CACHE MISS: rendering page" << pageIndex 
             << "| cache has [" << cacheContents << "] capacity=" << m_pdfCacheCapacity;
#endif
    
    // Render the page (expensive operation - done outside mutex)
    QElapsedTimer benchRenderTimer;
    if (m_benchMode) {
        benchRenderTimer.start();
    }
    QImage pdfImage = m_document->renderPdfPageToImage(sourceId, pageIndex, dpi);
    if (m_benchMode) {
        m_benchPdfRenderNs += benchRenderTimer.nsecsElapsed();
        m_benchPdfRenders += 1;
    }
    if (pdfImage.isNull()) {
        // Never blank the PDF background: fall back to any already-rendered
        // DPI of this page while the requested resolution fails/retries.
        return lookupAnyCachedPdfPage(sourceId, pageIndex);
    }

    // Apply HSL lightness inversion for PDF dark mode
    if (m_isDarkMode && m_pdfDarkModeEnabled) {
        QVector<QRect> imgRegions;
        if (!m_skipImageMasking) {
            imgRegions = m_document->pdfImageRegions(sourceId, pageIndex, dpi);
        }
        DarkModeUtils::invertImageLightness(pdfImage, imgRegions);
    }
    
    // Throttle MuPDF store shrinking: calling fz_shrink_store(m_ctx, 0) after
    // every single zoom frame throws away decoded images/glyphs and makes
    // consecutive renders much slower (especially on iPad Air).
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (nowMs - m_lastPdfStoreTrimMs >= 1500) {
        m_document->trimPdfStore();
        m_lastPdfStoreTrimMs = nowMs;
    }

    QPixmap pixmap = QPixmap::fromImage(pdfImage);
    
    // If another render of the same (page, dpi) finished first, keep its
    // pixmap. Otherwise insert ours through the shared retention policy.
    {
        QMutexLocker locker(&m_pdfCacheMutex);
        for (const PdfCacheEntry& entry : m_pdfCache) {
            if (entry.matches(sourceId, pageIndex, dpi)) {
                return entry.pixmap;  // Another thread added it
            }
        }
    }
    insertPdfCacheEntry(sourceId, pageIndex, dpi, pixmap);
    return pixmap;
}

// ===== Async PDF raster upgrade (v48) =====

QString DocumentViewport::asyncPdfKey(const QString& sourceId, int pageIndex, qreal dpi)
{
    // dpi is always one of a small set of values (96, 120, 144, 168, up to
    // 300), so two decimals is plenty to keep keys stable and unique.
    return sourceId + QLatin1Char('|') + QString::number(pageIndex)
         + QLatin1Char('|') + QString::number(dpi, 'f', 2);
}

void DocumentViewport::insertPdfCacheEntry(const QString& sourceId, int pageIndex,
                                           qreal dpi, const QPixmap& pixmap)
{
    if (pixmap.isNull()) {
        return;
    }
    QMutexLocker locker(&m_pdfCacheMutex);

    // Exact frame already present: nothing to do.
    for (const PdfCacheEntry& entry : m_pdfCache) {
        if (entry.matches(sourceId, pageIndex, dpi)) {
            return;
        }
    }

    PdfCacheEntry entry;
    entry.sourceId = sourceId;
    entry.pageIndex = pageIndex;
    entry.dpi = dpi;
    entry.pixmap = pixmap;

    // Keep at most one stale-DPI fallback per page so multiple zoom levels
    // of the same page do not crowd out other visible pages (each pixmap is
    // large at high zoom).
    int keepFallbackIndex = -1;
    qreal bestDistance = 0;
    for (int i = 0; i < m_pdfCache.size(); ++i) {
        const PdfCacheEntry& e = m_pdfCache[i];
        if (e.sourceId == sourceId && e.pageIndex == pageIndex &&
            !e.matches(sourceId, pageIndex, dpi) && !e.pixmap.isNull()) {
            const qreal dist = qAbs(e.dpi - dpi);
            if (keepFallbackIndex < 0 || dist < bestDistance
                || (qFuzzyCompare(dist + 1.0, bestDistance + 1.0)
                    && e.dpi > m_pdfCache[keepFallbackIndex].dpi)) {
                keepFallbackIndex = i;
                bestDistance = dist;
            }
        }
    }
    const bool keepFallback = (m_pdfCache.size() < m_pdfCacheCapacity);
    for (int i = m_pdfCache.size() - 1; i >= 0; --i) {
        const PdfCacheEntry& e = m_pdfCache[i];
        if (e.sourceId == sourceId && e.pageIndex == pageIndex &&
            !e.matches(sourceId, pageIndex, dpi)) {
            if (keepFallback && i == keepFallbackIndex) continue;
            m_pdfCache.removeAt(i);
        }
    }

    // If cache is full, evict the page FURTHEST from current page (smart eviction)
    // This prevents evicting pages we're about to need (like the next visible page)
    if (m_pdfCache.size() >= m_pdfCacheCapacity) {
        int evictIndex = 0;
        int maxDistance = -1;
        for (int i = 0; i < m_pdfCache.size(); ++i) {
            int distance = qAbs(m_pdfCache[i].pageIndex - pageIndex);
            if (distance > maxDistance) {
                maxDistance = distance;
                evictIndex = i;
            }
        }
        m_pdfCache.removeAt(evictIndex);
    }

    m_pdfCache.append(entry);
    m_cachedDpi = dpi;
}

void DocumentViewport::requestAsyncPdfRender(const QString& sourceId, int pageIndex, qreal dpi)
{
    if (!m_document || !qIsFinite(dpi) || dpi <= 0.0) {
        return;
    }
    const QString key = asyncPdfKey(sourceId, pageIndex, dpi);
    if (m_pendingAsyncPdf.contains(key)) {
        return;
    }
    // Exact frame already cached (e.g. it arrived while we were deciding).
    if (!lookupCachedPdfPage(sourceId, pageIndex, dpi).isNull()) {
        return;
    }

    const QString pdfPath = m_document->pdfPathForSource(sourceId);
    if (pdfPath.isEmpty()) {
        return;
    }
    const int renderPageNum = m_document->resolveSourcePageIndex(sourceId, pageIndex);
    if (renderPageNum < 0) {
        return;
    }

    // Snapshot the rendering options and generations at request time. Dark
    // mode inversion and image-region masking run in the worker thread: both
    // only touch the worker's own QImage and its own thread-local provider,
    // so the GUI thread never pays for them when the result lands.
    const bool applyDarkInvert = m_isDarkMode && m_pdfDarkModeEnabled;
    const bool maskImages = applyDarkInvert && !m_skipImageMasking;
    const quint64 docGen = m_documentGeneration;
    const quint64 cacheEpoch = m_pdfCacheEpoch;

    auto* watcher = new QFutureWatcher<QImage>(this);
    m_pendingAsyncPdf.insert(key);
    m_activePdfWatchers.append(watcher);

    connect(watcher, &QFutureWatcher<QImage>::finished, this,
            [this, watcher, key, sourceId, pageIndex, dpi, docGen, cacheEpoch]() {
        m_activePdfWatchers.removeOne(watcher);
        m_pendingAsyncPdf.remove(key);
        QImage pdfImage;
        if (!watcher->isCanceled()) {
            pdfImage = watcher->result();
        }
        delete watcher;

        if (pdfImage.isNull() || !m_document) {
            return;
        }
        if (docGen != m_documentGeneration || cacheEpoch != m_pdfCacheEpoch) {
            return;  // Document switched or cache invalidated meanwhile
        }

        // QPixmap::fromImage must happen on the GUI thread (one blit, no
        // MuPDF work). Cache insertion takes the mutex itself.
        insertPdfCacheEntry(sourceId, pageIndex, dpi, QPixmap::fromImage(pdfImage));
        // Repaint so the sharper frame replaces the scaled fallback.
        update();
    });

    QFuture<QImage> future = QtConcurrent::run(
        [renderPageNum, dpi, pdfPath, applyDarkInvert, maskImages]() -> QImage {
            ThreadPdfCache& cache = s_threadPdfCache.localData();
            PdfProvider* threadPdf = cache.getOrCreate(pdfPath);
            if (!threadPdf || !threadPdf->isValid()) {
                return QImage();
            }
            QImage result = threadPdf->renderPageToImage(renderPageNum, dpi);
            if (result.isNull()) {
                return result;
            }
            if (applyDarkInvert) {
                QVector<QRect> imgRegions;
                if (maskImages) {
                    imgRegions = threadPdf->imageRegions(renderPageNum, dpi);
                }
                DarkModeUtils::invertImageLightness(result, imgRegions);
            }
            return result;
        });
    watcher->setFuture(future);
}

void DocumentViewport::preloadPdfCache()
{
    // Debounce: restart timer on each call
    // Actual preloading happens after user stops scrolling
    if (m_pdfPreloadTimer) {
        m_pdfPreloadTimer->start(PDF_PRELOAD_DELAY_MS);
    }
}

void DocumentViewport::doAsyncPdfPreload()
{
    if (!m_document) {
        return;
    }
    
    QVector<int> visible = visiblePages();
    if (visible.isEmpty()) {
        return;
    }
    
    int first = visible.first();
    int last = visible.last();
    
    // Pre-load buffer depends on layout mode:
    // - Single column: ±1 page (above and below)
    // - Two column: ±2 pages (1 row above + 1 row below = 4 pages)
    int preloadBuffer = (m_layoutMode == LayoutMode::TwoColumn) ? 2 : 1;
    
    int preloadStart = qMax(0, first - preloadBuffer);
    int preloadEnd = qMin(m_document->pageCount() - 1, last + preloadBuffer);
    
    qreal dpi = effectivePdfDpi();
    
    // Collect (sourceId, pdfPageNum) pairs that need preloading, resolving each page
    // to its own PDF source so multi-source documents preload the correct backgrounds.
    // renderPageNum is the index the provider actually uses: for a bundled source it
    // is the compact mini-PDF index (via pageMap); otherwise it equals pdfPageNum.
    struct PreloadItem { QString sourceId; int pdfPageNum; int renderPageNum; QString path; };
    QList<PreloadItem> pagesToPreload;
    {
        QMutexLocker locker(&m_pdfCacheMutex);
        for (int i = preloadStart; i <= preloadEnd; ++i) {
            Page* page = m_document->page(i);
            if (!page || page->backgroundType != Page::BackgroundType::PDF) {
                continue;
            }
            int pdfPageNum = page->pdfPageNumber;
            const QString sourceId = page->pdfSourceId;
            
            // Check if already cached
            bool alreadyCached = false;
            for (const PdfCacheEntry& entry : m_pdfCache) {
                if (entry.matches(sourceId, pdfPageNum, dpi)) {
                    alreadyCached = true;
                    break;
                }
            }
            if (alreadyCached) {
                continue;
            }
            if (m_pendingAsyncPdf.contains(asyncPdfKey(sourceId, pdfPageNum, dpi))) {
                continue;  // Already being rendered by the zoom/paint upgrade path
            }
            
            QString path = m_document->pdfPathForSource(sourceId);
            if (path.isEmpty()) {
                continue;  // Source unavailable (will render placeholder synchronously)
            }
            const int renderPageNum = m_document->resolveSourcePageIndex(sourceId, pdfPageNum);
            if (renderPageNum < 0) {
                continue;  // Bundled source without this page mapped
            }
            pagesToPreload.append({ sourceId, pdfPageNum, renderPageNum, path });
        }
    }
    
    if (pagesToPreload.isEmpty()) {
        return;  // All pages already cached
    }
    
    // Launch async render for each page that needs caching
    for (const PreloadItem& item : pagesToPreload) {
        const QString sourceId = item.sourceId;
        const int pdfPageNum = item.pdfPageNum;
        const int renderPageNum = item.renderPageNum;
        const QString pdfPath = item.path;
        QFutureWatcher<QImage>* watcher = new QFutureWatcher<QImage>(this);
        
        // Track watcher for cleanup
        m_activePdfWatchers.append(watcher);
        
        // THREAD SAFETY FIX: QPixmap must only be created on the main thread.
        // The background thread returns QImage, and we convert to QPixmap here
        // in the finished handler which runs on the main thread.
        connect(watcher, &QFutureWatcher<QImage>::finished, this, [this, watcher, sourceId, pdfPageNum, dpi]() {
            // BUG-A006 FIX: Check if watcher was cancelled (e.g., by invalidatePdfCache)
            // This happens when document/page changes while render is in progress
            m_activePdfWatchers.removeOne(watcher);
            
            bool wasCancelled = watcher->isCanceled();
            QImage pdfImage;
            if (!wasCancelled) {
                pdfImage = watcher->result();
            }
            delete watcher;
            
            if (wasCancelled) {
                return;
            }
            
            // Check if rendering failed
            if (pdfImage.isNull()) {
                return;
            }
            
            // Guard against document changing between render start and signal delivery
            if (!m_document) {
                return;
            }

            // Apply HSL lightness inversion for PDF dark mode
            if (m_isDarkMode && m_pdfDarkModeEnabled) {
                QVector<QRect> imgRegions;
                if (!m_skipImageMasking) {
                    imgRegions = m_document->pdfImageRegions(sourceId, pdfPageNum, dpi);
                }
                DarkModeUtils::invertImageLightness(pdfImage, imgRegions);
            }

            // SAFE: QPixmap::fromImage on main thread
            QPixmap pixmap = QPixmap::fromImage(pdfImage);
            
            // Add to cache (thread-safe access to shared cache)
            QMutexLocker locker(&m_pdfCacheMutex);
            
            // Check if already added (race condition prevention)
            for (const PdfCacheEntry& entry : m_pdfCache) {
                if (entry.matches(sourceId, pdfPageNum, dpi)) {
                    return;  // Already cached by another path
                }
            }
            
            PdfCacheEntry entry;
            entry.sourceId = sourceId;
            entry.pageIndex = pdfPageNum;
            entry.dpi = dpi;
            entry.pixmap = pixmap;
            
            // Evict page FURTHEST from this page (smart eviction)
            if (m_pdfCache.size() >= m_pdfCacheCapacity) {
                int evictIndex = 0;
                int maxDistance = -1;
                for (int i = 0; i < m_pdfCache.size(); ++i) {
                    int distance = qAbs(m_pdfCache[i].pageIndex - pdfPageNum);
                    if (distance > maxDistance) {
                        maxDistance = distance;
                        evictIndex = i;
                    }
                }
                m_pdfCache.removeAt(evictIndex);
            }
            
            m_pdfCache.append(entry);
            m_cachedDpi = dpi;
            
            // Trigger repaint to show newly cached page
            update();
        });
        
        // Background thread: render PDF to QImage (thread-safe)
        // NOTE: QImage is explicitly documented as thread-safe for read operations
        // and can be safely passed between threads.
        QFuture<QImage> future = QtConcurrent::run([renderPageNum, dpi, pdfPath]() -> QImage {
            // Use thread-local cached PDF provider to avoid re-opening the PDF
            // for every page render. Each thread pool worker caches its own provider
            // (keyed by resolved source path).
            ThreadPdfCache& cache = s_threadPdfCache.localData();
            PdfProvider* threadPdf = cache.getOrCreate(pdfPath);
            if (!threadPdf || !threadPdf->isValid()) {
                return QImage();  // Return null image on failure
            }
            
            QImage result = threadPdf->renderPageToImage(renderPageNum, dpi);
            threadPdf->trimStore();
            return result;
        });
        
        watcher->setFuture(future);
    }
    /*
    if (!pagesToPreload.isEmpty()) {
        qDebug() << "PDF async preload: started" << pagesToPreload.size() 
                 << "background renders for pages" << pagesToPreload;
    }
    */
}

void DocumentViewport::cancelAndWaitForBackgroundThreads()
{
    if (m_pdfPreloadTimer)
        m_pdfPreloadTimer->stop();
    for (QFutureWatcher<QImage>* watcher : m_activePdfWatchers) {
        watcher->cancel();
        watcher->waitForFinished();
        delete watcher;
    }
    m_activePdfWatchers.clear();
}

void DocumentViewport::invalidatePdfCache()
{
    // Cancel pending async preloads
    if (m_pdfPreloadTimer) {
        m_pdfPreloadTimer->stop();
    }
    
    // Cancel active background PDF render threads but don't wait (non-blocking).
    // Watchers remain in m_activePdfWatchers so the destructor or
    // cancelAndWaitForBackgroundThreads() can properly wait for them.
    for (QFutureWatcher<QImage>* watcher : m_activePdfWatchers) {
        watcher->cancel();
    }
    // Any render that was already running must not reseed the fresh cache.
    ++m_pdfCacheEpoch;
    
    // Thread-safe cache clear
    QMutexLocker locker(&m_pdfCacheMutex);
#ifdef SPEEDYNOTE_DEBUG
    if (!m_pdfCache.isEmpty()) {
        qDebug() << "PDF CACHE INVALIDATED: cleared" << m_pdfCache.size() << "entries";
    }
#endif
    m_pdfCache.clear();
    m_cachedDpi = 0;
}

void DocumentViewport::invalidatePdfCachePage(const QString& sourceId, int pageIndex)
{
    // In-flight renders of this page started before the invalidation must not
    // land in the cache afterwards.
    ++m_pdfCacheEpoch;
    // Thread-safe page removal
    QMutexLocker locker(&m_pdfCacheMutex);
    m_pdfCache.erase(
        std::remove_if(m_pdfCache.begin(), m_pdfCache.end(),
                       [&sourceId, pageIndex](const PdfCacheEntry& entry) {
                           return entry.pageIndex == pageIndex && entry.sourceId == sourceId;
                       }),
        m_pdfCache.end()
    );
}

void DocumentViewport::updatePdfCacheCapacity()
{
    // Calculate visible page count
    QVector<int> visible = visiblePages();
    int visibleCount = static_cast<int>(visible.size());
    
    // Buffer: 3 pages for 1-column (1 above + 2 below or vice versa)
    //         6 pages for 2-column (1 row above + 1 row below = 4, plus margin)
    int buffer = (m_layoutMode == LayoutMode::TwoColumn) ? 6 : 3;
    
    // New capacity with minimum of 4
    int newCapacity = qMax(4, visibleCount + buffer);
    
    // Thread-safe capacity update and eviction
    // Acquire mutex BEFORE updating capacity to prevent race conditions
    QMutexLocker locker(&m_pdfCacheMutex);
    
    // Only update if changed
    if (m_pdfCacheCapacity != newCapacity) {
        m_pdfCacheCapacity = newCapacity;
        
        // Immediately evict if over new capacity
        evictFurthestCacheEntries();
    }
}

void DocumentViewport::evictFurthestCacheEntries()
{
    // Must be called with m_pdfCacheMutex locked
    
    // Get reference page for distance calculation
    int centerPage = m_currentPageIndex;
    
    // Evict furthest entries until within capacity
    while (m_pdfCache.size() > m_pdfCacheCapacity) {
        int evictIdx = 0;
        int maxDistance = -1;
        
        for (int i = 0; i < m_pdfCache.size(); ++i) {
            int dist = qAbs(m_pdfCache[i].pageIndex - centerPage);
            if (dist > maxDistance) {
                maxDistance = dist;
                evictIdx = i;
            }
        }
        
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "PDF cache evict: page" << m_pdfCache[evictIdx].pageIndex 
                 << "distance" << maxDistance << "new size" << (m_pdfCache.size() - 1);
#endif
        m_pdfCache.removeAt(evictIdx);
    }
}

// ===== Page Layout Cache (Performance Optimization) =====

void DocumentViewport::ensurePageLayoutCache() const
{
    if (!m_pageLayoutDirty || !m_document) {
        return;
    }
    
    int pageCount = m_document->pageCount();
    m_pageYCache.resize(pageCount);
    
    if (m_document->isEdgeless() || pageCount == 0) {
        m_cachedContentSize = QSizeF(0, 0);
        m_pageLayoutDirty = false;
        return;
    }
    
    // Build cache based on layout mode
    // Phase O1.7.5: Use pageSizeAt() instead of page()->size to avoid loading full page content
    // This is critical for paged lazy loading - layout can be calculated from metadata alone
    // PERF: Also compute totalContentSize during this single O(n) pass
    qreal totalWidth = 0;
    qreal totalHeight = 0;
    
    switch (m_layoutMode) {
        case LayoutMode::SingleColumn: {
            qreal y = 0;
            for (int i = 0; i < pageCount; ++i) {
                m_pageYCache[i] = y;
                QSizeF pageSize = m_document->pageSizeAt(i);
                if (!pageSize.isEmpty()) {
                    totalWidth = qMax(totalWidth, pageSize.width());
                    totalHeight = y + pageSize.height();  // Track total height
                    y += pageSize.height() + m_pageGap;
                }
            }
            break;
        }
        
        case LayoutMode::TwoColumn: {
            // For two-column, we store the Y of each row
            // Y position is same for both pages in a row
            qreal y = 0;
            for (int i = 0; i < pageCount; ++i) {
                QSizeF pageSize = m_document->pageSizeAt(i);
                
                if (i % 2 == 0) {
                    // First page of row - calculate and store Y
                    m_pageYCache[i] = y;
                } else {
                    // Second page of row - same Y as first
                    m_pageYCache[i] = m_pageYCache[i - 1];
                    
                    // After second page, advance Y using metadata sizes
                    qreal rowHeight = 0;
                    QSizeF leftSize = m_document->pageSizeAt(i - 1);
                    QSizeF rightSize = pageSize;
                    if (!leftSize.isEmpty()) rowHeight = qMax(rowHeight, leftSize.height());
                    if (!rightSize.isEmpty()) rowHeight = qMax(rowHeight, rightSize.height());
                    
                    // Track total width (both pages + gap)
                    qreal rowWidth = 0;
                    if (!leftSize.isEmpty()) rowWidth += leftSize.width();
                    if (!rightSize.isEmpty()) rowWidth += m_pageGap + rightSize.width();
                    totalWidth = qMax(totalWidth, rowWidth);
                    
                    totalHeight = y + rowHeight;  // Track total height
                    y += rowHeight + m_pageGap;
                }
            }
            // Handle odd page count (last page is alone)
            if (pageCount % 2 == 1 && pageCount > 0) {
                QSizeF lastSize = m_document->pageSizeAt(pageCount - 1);
                if (!lastSize.isEmpty()) {
                    totalWidth = qMax(totalWidth, lastSize.width());
                    totalHeight = m_pageYCache[pageCount - 1] + lastSize.height();
                }
            }
            break;
        }
    }
    
    m_cachedContentSize = QSizeF(totalWidth, totalHeight);
    m_pageLayoutDirty = false;
}

// ===== Stroke Cache Helpers (Task 1.3.7) =====

void DocumentViewport::preloadStrokeCaches()
{
    if (!m_document) {
        return;
    }
    
    // Skip for edgeless mode - uses tile-based loading
    if (m_document->isEdgeless()) {
        return;
    }
    
    QVector<int> visible = visiblePages();
    if (visible.isEmpty()) {
        return;
    }
    
    int first = visible.first();
    int last = visible.last();
    int pageCount = m_document->pageCount();
    
    // Pre-load ±1 pages beyond visible
    int preloadStart = qMax(0, first - 1);
    int preloadEnd = qMin(pageCount - 1, last + 1);
    
    // MEMORY OPTIMIZATION: Keep caches/pages for visible ± buffer pages, evict the rest.
    // At high zoom * dpr each page cache is large (capped at MAX_STROKE_CACHE_DIM),
    // so the buffer shrinks to limit total memory while remaining safe for panning.
    qreal effectiveScale = m_zoomLevel * devicePixelRatioF();
    int pageBuffer;
    if (effectiveScale <= 2.0)
        pageBuffer = 2;
    else if (effectiveScale <= 4.0)
        pageBuffer = 1;
    else
        pageBuffer = 0;
    int keepStart = qMax(0, first - pageBuffer);
    int keepEnd = qMin(pageCount - 1, last + pageBuffer);

    // Never preload beyond the eviction keep window, otherwise the next
    // preload/scroll evicts these pages and we reload (and re-decode every
    // image asset) on the following stroke. At high zoom pageBuffer == 0, so
    // this clamps preload to the visible pages only.
    preloadStart = qMax(preloadStart, keepStart);
    preloadEnd   = qMin(preloadEnd, keepEnd);
    
    // Phase O1.7.5: Evict pages far from visible area (lazy loading mode)
    // Only evict if lazy loading is enabled (bundle format)
    bool lazyLoadingEnabled = m_document->isLazyLoadEnabled();
    
    // PERF FIX: Only check pages that are actually loaded to avoid O(n) iterations
    // For documents with 3600 pages, iterating through all of them on every scroll is slow
            if (lazyLoadingEnabled) {
        // Get list of currently loaded page indices and evict those outside keep range
        QVector<int> loadedIndices = m_document->loadedPageIndices();
        for (int i : loadedIndices) {
            if (i < keepStart || i > keepEnd) {
                if (m_inlineEditSession.active
                    && m_inlineEditSession.document == m_document
                    && m_inlineEditSession.pageIndex == i) {
                    continue;
                }
                // CR-O1: Clear selection for objects on pages about to be evicted
                Page* page = m_document->page(i);  // Already loaded, no disk I/O
                if (page && !page->objects.empty()) {
                    bool selectionChanged = false;
                    for (const auto& obj : page->objects) {
                        if (m_hoveredObject == obj.get()) {
                            m_hoveredObject = nullptr;
                        }
                        if (m_selectedObjects.removeOne(obj.get())) {
                            selectionChanged = true;
                        }
                    }
                    if (selectionChanged) {
                        emit objectSelectionChanged();
                    }
                }
                
                // Evict entire page (saves if dirty, removes from memory)
                m_document->evictPage(i);
            }
        }
            } else {
        // Legacy mode: only evict stroke caches for pages outside keep range
        // Still need to iterate all pages, but page() access is cheap (already in memory)
        for (int i = 0; i < pageCount; ++i) {
            if (i < keepStart || i > keepEnd) {
                Page* page = m_document->page(i);
                if (page && page->hasLayerCachesAllocated()) {
                    page->releaseLayerCaches();
                }
            }
        }
    }
    
    // Get device pixel ratio for cache
    qreal dpr = devicePixelRatioF();
    const qreal effScale = m_zoomLevel * dpr;

    // Phase O1.7.5: Preload nearby pages (triggers lazy loading if needed)
    // page() will automatically load from disk if not already in memory
    for (int i = preloadStart; i <= preloadEnd; ++i) {
        Page* page = m_document->page(i);  // This triggers lazy load
        if (!page) continue;

        // Skip building the capped cache when this page would switch to
        // Focus tier on the next paint. The capped pixmap (~67 MB at high
        // zoom) would be allocated here only to be `releaseStrokeCache()`'d
        // immediately by `dispatchTileLayer` / `renderPage`. Off-screen-but-
        // nearby pages keep using Capped (chooseRenderTier returns Capped
        // when the tile doesn't intersect the viewport), so they still get
        // the smooth-pan benefit of preload.
        const qreal pageMaxDim = qMax(page->size.width(), page->size.height());
        const bool wouldBeBlurred =
            effScale * pageMaxDim > VectorLayer::MAX_STROKE_CACHE_DIM;
        if (wouldBeBlurred && i >= first && i <= last) {
            continue;
        }

        // Pre-generate zoom-aware stroke cache for all layers on this page
        for (int layerIdx = 0; layerIdx < page->layerCount(); ++layerIdx) {
            VectorLayer* layer = page->layer(layerIdx);
            if (layer && layer->visible && !layer->isEmpty()) {
                // Build cache at current zoom level for sharp rendering
                layer->ensureStrokeCacheValid(page->size, m_zoomLevel, dpr);
            }
        }
    }
}

void DocumentViewport::evictDistantTiles()
{
    // Only applies to edgeless mode with lazy loading
    if (!m_document || !m_document->isEdgeless() || !m_document->isLazyLoadEnabled()) {
        return;
    }
    
    QRectF viewRect = visibleRect();
    
    // Dynamic margin: at high zoom * dpr, each tile cache is large (up to
    // MAX_STROKE_CACHE_DIM^2 * 4 bytes) but the viewport covers a tiny
    // fraction of a tile. Reduce the margin to limit total memory.
    // At low effective scale the caches are small, so a generous margin
    // is affordable and ensures smooth panning without disk-load stutters.
    qreal effectiveScale = m_zoomLevel * devicePixelRatioF();
    int keepMargin;
    if (effectiveScale <= 2.0)
        keepMargin = 2;
    else if (effectiveScale <= 4.0)
        keepMargin = 1;
    else
        keepMargin = 0;
    int tileSize = Document::EDGELESS_TILE_SIZE;
    
    QRectF keepRect = viewRect.adjusted(
        -keepMargin * tileSize, -keepMargin * tileSize,
        keepMargin * tileSize, keepMargin * tileSize);
    
    // Get all loaded tiles and check which to evict
    QVector<Document::TileCoord> loadedTiles = m_document->allLoadedTileCoords();
    
    int evictedCount = 0;
    bool selectionChanged = false;
    
    for (const auto& coord : loadedTiles) {
        if (m_inlineEditSession.active
            && m_inlineEditSession.document == m_document
            && m_inlineEditSession.tileCoord == coord) {
            continue;
        }
        // Phase 5.6.5: No longer need to protect origin tile - layer structure comes from manifest
        
        QRectF tileRect(coord.first * tileSize, coord.second * tileSize,
                        tileSize, tileSize);
        
        if (!keepRect.intersects(tileRect)) {
            // CR-O1: Clear selection for objects on tiles about to be evicted
            // This prevents dangling pointers in m_selectedObjects and m_hoveredObject
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && !tile->objects.empty()) {
                for (const auto& obj : tile->objects) {
                    if (m_hoveredObject == obj.get()) {
                        m_hoveredObject = nullptr;
                    }
                    if (m_selectedObjects.removeOne(obj.get())) {
                        selectionChanged = true;
                    }
                }
            }
            
            m_document->evictTile(coord);
            ++evictedCount;
        }
    }
    
    if (selectionChanged) {
        emit objectSelectionChanged();
    }
    
    // M.7.3 / Phase M.9: Eviction no longer changes the outline — the
    // persistent link-outline cache in Document already has every tile
    // on disk, regardless of memory residency.  No emit needed.
    
#ifdef SPEEDYNOTE_DEBUG
    if (evictedCount > 0) {
        qDebug() << "Evicted" << evictedCount << "tiles, remaining:" << m_document->tileCount();
    }
#endif
}

void DocumentViewport::releaseFocusCachesBelowThreshold()
{
    if (!m_document) return;

    const qreal effScale = m_zoomLevel * devicePixelRatioF();

    auto maybeRelease = [effScale](Page* page) {
        if (!page) return;
        const qreal pageMaxDim = qMax(page->size.width(), page->size.height());
        // Same predicate as `chooseRenderTier`: when this is false, no tile
        // on this page would have picked Focus tier on the next paint.
        if (effScale * pageMaxDim <= VectorLayer::MAX_STROKE_CACHE_DIM) {
            for (int i = 0; i < page->layerCount(); ++i) {
                if (auto* layer = page->layer(i)) {
                    if (layer->hasFocusCacheAllocated()) {
                        layer->releaseFocusCache();
                    }
                }
            }
        }
    };

    if (m_document->isEdgeless()) {
        // Tiles all share `EDGELESS_TILE_SIZE`; check once, then sweep.
        const qreal pageMaxDim = Document::EDGELESS_TILE_SIZE;
        if (effScale * pageMaxDim > VectorLayer::MAX_STROKE_CACHE_DIM) {
            return;  // Tiles still pick Focus tier; nothing to release.
        }
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            maybeRelease(m_document->getTile(coord.first, coord.second));
        }
    } else {
        // Paged: only the visible page set could possibly hold focus caches
        // (eviction sweep already cleared the rest); checking visible pages
        // is enough.
        for (int idx : visiblePages()) {
            maybeRelease(m_document->page(idx));
        }
    }
}
