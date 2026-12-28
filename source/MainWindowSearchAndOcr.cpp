// ============================================================================
// MainWindow - PDF search and OCR
// ============================================================================
// Whole-document streaming search, PDF search bar setup, OCR setup/scan/debounce and result handlers.
// ============================================================================

#include "MainWindow.h"
#include "ui/sync/WebDavSettingsDialog.h"
#include <functional>               // Plan A2: std::function for outline walk
#include "core/DocumentViewport.h"  // Phase 3.1: New viewport architecture
#include "core/Document.h"          // Phase 3.1: Document class
#include "core/Page.h"              // Phase P.4.6: For thumbnail rendering
#include "layers/VectorLayer.h"     // Phase P.4.6: For thumbnail rendering
#include <QPainter>                 // Phase P.4.6: For thumbnail rendering
#include "ui/sidebars/LayerPanel.h" // Phase S1: Moved to sidebars folder
#include "ui/sidebars/OutlinePanel.h" // Phase E.2: PDF outline panel
#include "ui/sidebars/LeftSidebarContainer.h" // Phase S3: Left sidebar container
#include "ui/sidebars/PagePanel.h" // Page Panel: Task 5.1
#include "ui/DebugOverlay.h"        // Debug overlay (toggle with F12)
#include "ui/StyleLoader.h"         // QSS stylesheet loader
#include "ui/subtoolbars/PenSubToolbar.h"
#include "ui/subtoolbars/MarkerSubToolbar.h"
#include "ui/subtoolbars/HighlighterSubToolbar.h"
#include "ui/subtoolbars/EraserSubToolbar.h"
#include "ui/subtoolbars/LassoSubToolbar.h"
#include "ui/actionbars/ActionBarContainer.h"
#include "ui/actionbars/LassoActionBar.h"
#include "ui/actionbars/ObjectSelectActionBar.h"
#include "ui/actionbars/PagePanelActionBar.h"
#include "objects/LinkObject.h"  // For LinkSlot slot state access
#include "core/MarkdownNote.h"   // Phase M.3: For loading markdown notes
#include "core/NotebookLibrary.h" // Phase P.4.6: For saving thumbnails
#include "ui/dialogs/PdfSourcesDialog.h"
#include "ui/dialogs/PageRangeSelectDialog.h"
#include "sharing/NotebookExporter.h" // Phase 1: Export notebooks as .snbx
#include "ui/widgets/PdfSearchBar.h"  // PDF text search bar
#include "pdf/PdfSearchEngine.h"      // PDF text search engine
#include "ocr/OcrWorker.h"            // OCR background worker
#include "objects/OcrTextObject.h"     // OCR text objects (Phase 1D)
#include "ui/subtoolbars/OcrSubToolbar.h"  // OCR subtoolbar
#include "objects/TextBoxObject.h"
#include <QMetaObject>                 // OCR queued invocations
#include "ui/dialogs/BatchExportDialog.h"
#include "pdf/MuPdfExporter.h"                 // Phase 8: PDF export engine
#include <QClipboard>  // For clipboard signal connection
#include <algorithm>   // Phase M.4: For std::sort in searchMarkdownNotes
#include <cmath>       // For std::floor in renderEdgelessThumbnail
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLayout>
#include <QScreen>
#include <QApplication>
#ifdef Q_OS_WIN
#include <windows.h>  // For MSG struct in nativeEvent (theme change detection)
#endif
#ifdef Q_OS_IOS
#include "ios/IOSPencilInteraction.h"
#endif
#include <QGuiApplication>
#include <QTabletEvent>   // Stylus side-button (barrel button) detection in eventFilter
#include <QLineEdit>
#include <QTextBrowser>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QTextCursor>
#include <QPointer>
#include "core/ToolType.h" // Include the header file where ToolType is defined
#include "ui/SplitViewManager.h"
#include "ui/TabManager.h"
#include "ui/MenuPopup.h"
#include "ui/TabBar.h"
#include <QFileDialog>
#include <QDateTime>
#include <QDir>
#include <QImage>
#include <QAbstractSpinBox>
#include <QSpinBox>
#include <QInputDialog>
#include <QStandardPaths>
#include <QRegularExpression>  // BUG-A002: For filename sanitization on Android
#include <QSettings>
#include <QMessageBox>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QLabel>
#include <QDialog>
#include <QDebug>
#include <QInputMethod>
#include <QPropertyAnimation>  // Phase P.4.5: Smooth window transitions
#include <QWindow>             // For windowHandle()->setWindowState() in transitions
#include <QInputMethodEvent>
#include <QLocale>
#include <QSet>
#include <QWheelEvent>
#include <QTimer>
#include <QSplitter>
#include <QShortcut>  // Phase doc-1: Application-wide keyboard shortcuts
#include "core/ShortcutManager.h"  // Keyboard shortcut hub
#include "compat/qt_compat.h"  // Qt5/Qt6 input device shims
#include <QColorDialog>  // Phase 3.1.8: For custom color picker
#include <QProcess>
#include <QLocalSocket>  // For single-instance server communication
#include <QFileInfo>
#include <QFile>
#include <QMimeData>
#include <QJsonDocument>  // Phase doc-1: JSON serialization
#include <QThread>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QJniEnvironment>
#include <QCoreApplication>
#include <QEventLoop>
#include "ui/dialogs/SaveDocumentDialog.h"  // BUG-A002: Touch-friendly save dialog
#include "android/PdfPickerAndroid.h"
#elif defined(Q_OS_IOS)
#include "ui/dialogs/SaveDocumentDialog.h"
#include "ios/PdfPickerIOS.h"
#include "ios/IOSShareHelper.h"
#include "ios/IOSPlatformHelper.h"
#endif // Q_OS_ANDROID / Q_OS_IOS
#ifdef Q_OS_HARMONY
#include "harmony/HarmonyEnvironment.h"
#include "harmony/HarmonyPdfImport.h"
#endif
#include "harmony/HarmonyWindowSwitch.h"

// ============================================================================
// SBS2: whole-document streaming scan (live match count)
// ============================================================================

void MainWindow::onSearchTextChanged(const QString& text)
{
    if (!m_searchEngine || !m_pdfSearchBar) {
        return;
    }

    // Queries shorter than 2 chars are too broad: cancel + clear rather than
    // scan the whole document on every keystroke.
    if (text.trimmed().size() < 2) {
        m_searchEngine->cancelScan();
        if (m_searchScanDebounce) {
            m_searchScanDebounce->stop();
        }
        m_searchResultsByPage.clear();
        m_searchTotalMatches = 0;
        m_pdfSearchBar->clearStatus();
        // SBS3: drop the scroll-bar ticks along with the aggregate.
        if (m_searchMarkerRefresh) m_searchMarkerRefresh->stop();
        if (m_splitViewManager) {
            m_splitViewManager->clearScrollBarSearchMarkers(currentViewport());
        }
        return;
    }

    // Coalesce rapid typing; the timeout launches the actual scan.
    if (m_searchScanDebounce) {
        m_searchScanDebounce->start();
    }
}

void MainWindow::onSearchScanPage(int pageIndex, const QVector<PdfSearchMatch>& matches)
{
    // A page can only report once per scan, but guard against double-counting
    // if it somehow re-fires (e.g. overlapping scans).
    auto it = m_searchResultsByPage.find(pageIndex);
    if (it != m_searchResultsByPage.end()) {
        m_searchTotalMatches -= it.value().size();
    }
    m_searchResultsByPage.insert(pageIndex, matches);
    m_searchTotalMatches += matches.size();
    updateSearchCountStatus();
    // SBS3: stream ticks in, coalesced so we don't rebuild on every page.
    if (m_searchMarkerRefresh) m_searchMarkerRefresh->start();
}

void MainWindow::onSearchScanComplete(int totalMatches)
{
    m_searchTotalMatches = totalMatches;
    updateSearchCountStatus();
    // SBS3: final, authoritative marker rebuild.
    if (m_searchMarkerRefresh) m_searchMarkerRefresh->stop();
    refreshSearchMarkers();
}

void MainWindow::refreshSearchMarkers()
{
    if (!m_splitViewManager || !m_pdfSearchBar || !m_pdfSearchBar->isVisible()) {
        return;
    }
    DocumentViewport* vp = currentViewport();
    if (!vp) return;
    const int curPage = m_searchState ? m_searchState->currentPageIndex : -1;
    const int curMatch = m_searchState ? m_searchState->currentMatchIndex : -1;
    m_splitViewManager->updateScrollBarSearchMarkers(vp, m_searchResultsByPage,
                                                     curPage, curMatch);
}

void MainWindow::onSearchMarkerActivated(DocumentViewport* vp, int pageIndex,
                                         qreal normY, int matchIndex)
{
    if (!vp || vp != currentViewport() || !m_searchState) {
        return;
    }

    // Adopt the clicked match as the current one so Next/Prev continue from it.
    const QVector<PdfSearchMatch> pageMatches = m_searchResultsByPage.value(pageIndex);
    int idxWithinPage = -1;
    for (int i = 0; i < pageMatches.size(); ++i) {
        if (pageMatches[i].matchIndex == matchIndex) { idxWithinPage = i; break; }
    }

    m_searchState->currentPageIndex = pageIndex;
    m_searchState->currentMatchIndex = matchIndex;
    m_searchState->currentPageMatches = pageMatches;

    // Reveal the exact match (SBS1 path), falling back to the page top.
    if (normY < 0.0) {
        vp->scrollToPage(pageIndex);
    } else {
        vp->scrollToPositionOnPage(pageIndex, QPointF(-1.0, normY));
    }
    vp->setSearchMatches(pageMatches, idxWithinPage, pageIndex);

    refreshSearchMarkers();      // re-emphasize the now-current tick
    updateSearchCountStatus();
}

void MainWindow::updateSearchCountStatus()
{
    if (!m_pdfSearchBar) {
        return;
    }
    // Only show a status when there is an active query worth scanning.
    const QString query = m_pdfSearchBar->searchText().trimmed();
    if (query.size() < 2) {
        m_pdfSearchBar->clearStatus();
        return;
    }
    if (m_searchTotalMatches <= 0) {
        m_pdfSearchBar->setStatus(tr("No results found"));
    } else {
        m_pdfSearchBar->setStatus(tr("%n match(es)", "", m_searchTotalMatches));
    }
}

// =========================================================================
// OCR: Setup, scan actions, debounce, and result handlers
// =========================================================================

void MainWindow::setupOcr()
{
    qRegisterMetaType<QVector<VectorStroke>>("QVector<VectorStroke>");
    qRegisterMetaType<QVector<QString>>("QVector<QString>");
    qRegisterMetaType<QSet<QString>>("QSet<QString>");
    qRegisterMetaType<QVector<QVector<VectorStroke>>>("QVector<QVector<VectorStroke>>");
    qRegisterMetaType<QVector<QSet<QString>>>("QVector<QSet<QString>>");
    qRegisterMetaType<QVector<OcrTextBlock>>("QVector<OcrTextBlock>");
    qRegisterMetaType<OcrSnapParams>("OcrSnapParams");
    qRegisterMetaType<QVector<OcrSnapParams>>("QVector<OcrSnapParams>");

    // Start with OCR disabled; the worker thread will report availability after init.
    // (Avoids creating WinRT COM objects on the main thread.)
    m_toolbar->setOcrAvailable(false);

    m_ocrWorker = new OcrWorker();
    m_ocrThread = new QThread(this);
    m_ocrWorker->moveToThread(m_ocrThread);
    connect(m_ocrThread, &QThread::finished, m_ocrWorker, &QObject::deleteLater);

    connect(m_ocrThread, &QThread::started, m_ocrWorker, &OcrWorker::initEngine);
    connect(m_ocrWorker, &OcrWorker::engineReady, this, [this](bool available) {
        m_toolbar->setOcrAvailable(available);
    }, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::languagesAvailable, this, [this](const QStringList& langs) {
        m_ocrAvailableLanguages = langs;
    }, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::downloadedLanguagesAvailable, this, [this](const QStringList& langs) {
        m_ocrDownloadedLanguages = langs;
    }, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::autoLanguageSupported, this, [this](bool supported) {
        m_ocrAutoLanguageSupported = supported;
    }, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::confidenceSupported, this, [this](bool supported) {
        m_toolbar->setOcrConfidenceSupported(supported);
    }, Qt::QueuedConnection);
    // Engine status (e.g. Linux on-demand model download) -> OCR subtoolbar label.
    connect(m_ocrWorker, &OcrWorker::statusMessage, this, [this](const QString& message) {
        if (m_toolbar && m_toolbar->ocrSubToolbar()) {
            m_toolbar->ocrSubToolbar()->setStatusText(message);
            m_toolbar->ocrSubToolbar()->clearStatusAfterDelay(8000);
        }
    }, Qt::QueuedConnection);

    m_ocrThread->start();

    connect(m_ocrWorker, &OcrWorker::resultsReady,
            this, &MainWindow::onOcrResultsReady, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::batchFinished,
            this, &MainWindow::onOcrBatchFinished, Qt::QueuedConnection);
    connect(m_ocrWorker, &OcrWorker::error,
            this, &MainWindow::onOcrError, Qt::QueuedConnection);

    m_ocrDebounceTimer = new QTimer(this);
    m_ocrDebounceTimer->setSingleShot(true);
    m_ocrDebounceTimer->setInterval(5000);
    connect(m_ocrDebounceTimer, &QTimer::timeout, this, &MainWindow::onDebounceTimeout);
}

void MainWindow::triggerOcrForCurrentPage()
{
    DocumentViewport* vp = currentViewport();
    Document* doc = vp ? vp->document() : nullptr;
    if (!doc || !m_ocrWorker) return;

    QMetaObject::invokeMethod(m_ocrWorker, "setLanguage", Qt::QueuedConnection,
        Q_ARG(QString, resolveOcrLanguage(doc)));

    m_toolbar->ocrSubToolbar()->setStatusText(tr("Scanning..."));

    const QString docTag = doc->sessionId();

    if (doc->isEdgeless()) {
        for (auto coord : doc->allLoadedTileCoords()) {
            Page* tile = doc->getTile(coord.first, coord.second);
            if (!tile) continue;
            QVector<VectorStroke> strokes = collectPageStrokes(tile);
            if (!strokes.isEmpty())
                QMetaObject::invokeMethod(m_ocrWorker, "processPage", Qt::QueuedConnection,
                    Q_ARG(QString, docTag + QStringLiteral("|") +
                                   QString("%1,%2").arg(coord.first).arg(coord.second)),
                    Q_ARG(QVector<VectorStroke>, strokes),
                    Q_ARG(QSet<QString>, tile->suppressedStrokeIds),
                    Q_ARG(OcrSnapParams, buildOcrSnapParams(doc, tile)));
        }
    } else {
        // Scan every page currently in the viewport, not just the centered one,
        // mirroring the edgeless branch (all loaded tiles) and the auto-OCR
        // behavior. Continuous/two-column layouts routinely show 2+ pages, so a
        // single-page scan was surprising. Fall back to the current page when
        // nothing is reported visible (defensive).
        QVector<int> pageIndices = vp->visiblePages();
        if (pageIndices.isEmpty())
            pageIndices.append(vp->currentPageIndex());

        for (int pageIndex : pageIndices) {
            Page* page = doc->page(pageIndex);
            if (!page) continue;
            QVector<VectorStroke> strokes = collectPageStrokes(page);
            QMetaObject::invokeMethod(m_ocrWorker, "processPage", Qt::QueuedConnection,
                Q_ARG(QString, docTag + QStringLiteral("|") + page->uuid),
                Q_ARG(QVector<VectorStroke>, strokes),
                Q_ARG(QSet<QString>, page->suppressedStrokeIds),
                Q_ARG(OcrSnapParams, buildOcrSnapParams(doc, page)));
        }
    }
}

void MainWindow::triggerOcrForAllPages()
{
    Document* doc = currentViewport() ? currentViewport()->document() : nullptr;
    if (!doc || !m_ocrWorker) return;

    // Evict any leftover temp tiles from a previous scan-all that may not have finished
    if (!m_ocrTempLoadedTiles.empty() && m_ocrTempLoadedDoc &&
        m_ocrTempLoadedDoc->isEdgeless()) {
        for (const auto& coord : m_ocrTempLoadedTiles)
            m_ocrTempLoadedDoc->evictTile(coord);
    }
    m_ocrTempLoadedTiles.clear();
    m_ocrTempLoadedDoc = nullptr;

    QMetaObject::invokeMethod(m_ocrWorker, "setLanguage", Qt::QueuedConnection,
        Q_ARG(QString, resolveOcrLanguage(doc)));

    m_toolbar->ocrSubToolbar()->setStatusText(tr("Scanning all pages..."));

    QVector<QString> pageIds;
    QVector<QVector<VectorStroke>> strokeSets;
    QVector<QSet<QString>> suppressedSets;
    QVector<OcrSnapParams> snapParamsVec;

    const QString docTag = doc->sessionId();

    if (doc->isEdgeless()) {
        auto allCoords = doc->allKnownTileCoords();
        auto loadedBefore = doc->allLoadedTileCoords();
        std::set<Document::TileCoord> loadedSet(loadedBefore.begin(), loadedBefore.end());

        for (const auto& coord : allCoords) {
            Page* tile = doc->getTile(coord.first, coord.second);
            if (!tile) continue;
            QVector<VectorStroke> strokes = collectPageStrokes(tile);
            if (strokes.isEmpty()) {
                if (loadedSet.count(coord) == 0)
                    doc->evictTile(coord);
                continue;
            }
            if (loadedSet.count(coord) == 0)
                m_ocrTempLoadedTiles.insert(coord);
            pageIds.append(docTag + QStringLiteral("|") +
                           QString("%1,%2").arg(coord.first).arg(coord.second));
            strokeSets.append(strokes);
            suppressedSets.append(tile->suppressedStrokeIds);
            snapParamsVec.append(buildOcrSnapParams(doc, tile));
        }

        if (!m_ocrTempLoadedTiles.empty())
            m_ocrTempLoadedDoc = doc;
    } else {
        for (int i = 0; i < doc->pageCount(); ++i) {
            Page* page = doc->page(i);
            if (!page) continue;
            pageIds.append(docTag + QStringLiteral("|") + page->uuid);
            strokeSets.append(collectPageStrokes(page));
            suppressedSets.append(page->suppressedStrokeIds);
            snapParamsVec.append(buildOcrSnapParams(doc, page));
        }
    }

    if (!pageIds.isEmpty())
        QMetaObject::invokeMethod(m_ocrWorker, "processBatch", Qt::QueuedConnection,
            Q_ARG(QVector<QString>, pageIds),
            Q_ARG(QVector<QVector<VectorStroke>>, strokeSets),
            Q_ARG(QVector<QSet<QString>>, suppressedSets),
            Q_ARG(QVector<OcrSnapParams>, snapParamsVec));
}

void MainWindow::onDebounceTimeout()
{
    DocumentViewport* vp = currentViewport();
    Document* doc = vp ? vp->document() : nullptr;
    if (!doc || !m_ocrWorker) return;

    QMetaObject::invokeMethod(m_ocrWorker, "setLanguage", Qt::QueuedConnection,
        Q_ARG(QString, resolveOcrLanguage(doc)));

    const QString docTag = doc->sessionId();

    if (doc->isEdgeless()) {
        auto dirtyTiles = vp->takeOcrDirtyTiles();
        if (dirtyTiles.empty()) return;

        bool anyQueued = false;
        for (const auto& coord : dirtyTiles) {
            Page* tile = doc->getTile(coord.first, coord.second);
            if (!tile) continue;
            QVector<VectorStroke> strokes = collectPageStrokes(tile);
            // Nothing to scan and nothing to clear -> skip. When the last ink on
            // a tile was erased (strokes empty but OCR blocks remain), still queue
            // so the worker returns empty blocks and the overlay/sidecar clear.
            if (strokes.isEmpty() && tile->ocrTextBlocks.isEmpty()) continue;
            if (!anyQueued) {
                m_toolbar->ocrSubToolbar()->setStatusText(tr("Auto-scanning..."));
                anyQueued = true;
            }
            QMetaObject::invokeMethod(m_ocrWorker, "processPageIncremental", Qt::QueuedConnection,
                Q_ARG(QString, docTag + QStringLiteral("|") +
                               QString("%1,%2").arg(coord.first).arg(coord.second)),
                Q_ARG(QVector<VectorStroke>, strokes),
                Q_ARG(QSet<QString>, tile->suppressedStrokeIds),
                Q_ARG(OcrSnapParams, buildOcrSnapParams(doc, tile)));
        }
    } else {
        // Scan every page edited since the last debounce, not just the current
        // one, so writing on multiple pages within one window OCRs them all.
        // Fallback to the current page keeps any stroke path that only emits
        // strokesChanged (without marking a dirty page) working.
        auto dirtyPages = vp->takeOcrDirtyPages();
        if (dirtyPages.empty())
            dirtyPages.insert(vp->currentPageIndex());

        bool anyQueued = false;
        for (int idx : dirtyPages) {
            Page* page = doc->page(idx);
            if (!page) continue;

            QVector<VectorStroke> strokes = collectPageStrokes(page);
            // Nothing to scan and nothing to clear -> skip. When the last ink was
            // erased (strokes empty but OCR blocks remain), still queue so the
            // worker returns empty blocks and the overlay/sidecar clear.
            if (strokes.isEmpty() && page->ocrTextBlocks.isEmpty())
                continue;

            if (!anyQueued) {
                m_toolbar->ocrSubToolbar()->setStatusText(tr("Auto-scanning..."));
                anyQueued = true;
            }
            QMetaObject::invokeMethod(m_ocrWorker, "processPageIncremental", Qt::QueuedConnection,
                Q_ARG(QString, docTag + QStringLiteral("|") + page->uuid),
                Q_ARG(QVector<VectorStroke>, strokes),
                Q_ARG(QSet<QString>, page->suppressedStrokeIds),
                Q_ARG(OcrSnapParams, buildOcrSnapParams(doc, page)));
        }
    }
}

void MainWindow::onOcrResultsReady(const QString& pageId, const QVector<OcrTextBlock>& blocks)
{
    Page* page = nullptr;
    Document* doc = nullptr;
    Document::TileCoord tileCoord{0, 0};
    bool tileCoordResolved = false;

    // Split the tag prefix (docSessionId|localId). The docTag ties this result
    // back to the exact Document that queued it, so sibling edgeless notebooks
    // with the same tile coords can never receive each other's OCR output.
    QString docTag;
    QString localId = pageId;
    const int sep = pageId.indexOf(QLatin1Char('|'));
    if (sep > 0) {
        docTag  = pageId.left(sep);
        localId = pageId.mid(sep + 1);
    }

    Document* targetDoc = nullptr;
    if (!docTag.isEmpty()) {
        for (int d = 0; d < m_documentManager->documentCount(); ++d) {
            Document* candidate = m_documentManager->documentAt(d);
            if (candidate && candidate->sessionId() == docTag) {
                targetDoc = candidate;
                break;
            }
        }
        // Owning document was closed between queue and response -> drop.
        if (!targetDoc) return;
    }

    // Edgeless tile lookup ("tx,ty"). When tagged, restrict to targetDoc;
    // when untagged (legacy), fall back to the first match across all docs.
    QStringList parts = localId.split(',');
    if (parts.size() == 2) {
        bool okX, okY;
        int tx = parts[0].toInt(&okX);
        int ty = parts[1].toInt(&okY);
        if (okX && okY) {
            if (targetDoc) {
                if (targetDoc->isEdgeless()) {
                    if (Page* tile = targetDoc->getTile(tx, ty)) {
                        page = tile;
                        doc = targetDoc;
                        tileCoord = {tx, ty};
                        tileCoordResolved = true;
                    }
                }
            } else {
                for (int d = 0; d < m_documentManager->documentCount(); ++d) {
                    Document* candidate = m_documentManager->documentAt(d);
                    if (candidate && candidate->isEdgeless()) {
                        Page* tile = candidate->getTile(tx, ty);
                        if (tile) {
                            page = tile;
                            doc = candidate;
                            tileCoord = {tx, ty};
                            tileCoordResolved = true;
                            break;
                        }
                    }
                }
            }
        }
    }

    // Fallback: UUID-based lookup (paged mode).
    if (!page) {
        if (targetDoc) {
            int idx = targetDoc->pageIndexByUuid(localId);
            if (idx >= 0) {
                page = targetDoc->page(idx);
                doc = targetDoc;
            }
        } else {
            for (int d = 0; d < m_documentManager->documentCount(); ++d) {
                Document* candidate = m_documentManager->documentAt(d);
                if (!candidate) continue;

                int idx = candidate->pageIndexByUuid(localId);
                if (idx >= 0) {
                    page = candidate->page(idx);
                    doc = candidate;
                    break;
                }
            }
        }
    }
    if (!page || !doc) return;

    // A scan that started before the user deleted or converted a block still
    // reports that block, because the worker filtered its stroke list before
    // the suppression was recorded. Drop those results so they cannot come
    // back through the sidecar, search, or the object overlay.
    QVector<OcrTextBlock> acceptedBlocks;
    acceptedBlocks.reserve(blocks.size());
    for (const auto& block : blocks) {
        if (!isOcrBlockDismissed(block, page->suppressedStrokeIds,
                                 page->dismissedOcrBlockKeys))
            acceptedBlocks.append(block);
    }

    page->ocrTextBlocks = acceptedBlocks;
    page->ocrDirty = false;

    syncOcrTextObjects(doc, page, acceptedBlocks);

    // Invalidate the Highlighter's OCR-block cache on any viewport currently
    // showing this document, so a new drag will see the refreshed OCR data.
    // For tiles we can't cheaply compute a "page index" - invalidate wholesale.
    if (m_splitViewManager) {
        const int pageIdx = tileCoordResolved ? -1 : doc->pageIndexByUuid(localId);
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            if (!tm) return;
            const int n = tm->tabCount();
            for (int i = 0; i < n; ++i) {
                DocumentViewport* vp = tm->viewportAt(i);
                if (vp && vp->document() == doc) {
                    vp->invalidateOcrBlockCache(pageIdx);
                }
            }
        });
    }

    if (tileCoordResolved)
        doc->saveTileOcr(tileCoord);
    else
        doc->savePageOcr(localId, page);

    int wordCount = 0;
    for (const auto& b : acceptedBlocks)
        if (!b.text.isEmpty()) ++wordCount;

    m_toolbar->ocrSubToolbar()->setStatusText(
        tr("Done: %1 words").arg(wordCount));
    m_toolbar->ocrSubToolbar()->clearStatusAfterDelay(5000);

    if (m_toolbar->ocrSubToolbar()->isShowTextEnabled()) {
        if (DocumentViewport* vp = currentViewport())
            vp->update();
    }
}

void MainWindow::onOcrBatchFinished(int pagesScanned, int pagesWithText)
{
    m_toolbar->ocrSubToolbar()->setStatusText(
        tr("OCR complete: %1 pages scanned, %2 with text")
            .arg(pagesScanned).arg(pagesWithText));
    m_toolbar->ocrSubToolbar()->clearStatusAfterDelay(8000);

    if (!m_ocrTempLoadedTiles.empty() && m_ocrTempLoadedDoc) {
        for (const auto& coord : m_ocrTempLoadedTiles)
            m_ocrTempLoadedDoc->evictTile(coord);
    }
    m_ocrTempLoadedTiles.clear();
    m_ocrTempLoadedDoc = nullptr;
}

void MainWindow::onOcrError(const QString& pageId, const QString& message)
{
    // Drop errors whose owning Document has been closed, and silence errors
    // from a non-current document so user doesn't see A's failure on B's
    // toolbar after switching tabs. Legacy untagged pageIds (no '|') fall
    // through and always surface (backwards-compat safety net).
    const int sep = pageId.indexOf(QLatin1Char('|'));
    if (sep > 0) {
        const QString docTag = pageId.left(sep);
        Document* owningDoc = nullptr;
        for (int d = 0; d < m_documentManager->documentCount(); ++d) {
            Document* candidate = m_documentManager->documentAt(d);
            if (candidate && candidate->sessionId() == docTag) {
                owningDoc = candidate;
                break;
            }
        }
        if (!owningDoc)
            return;

        DocumentViewport* vp = currentViewport();
        if (!vp || vp->document() != owningDoc)
            return;
    }

    m_toolbar->ocrSubToolbar()->setStatusText(tr("OCR error: %1").arg(message));
    m_toolbar->ocrSubToolbar()->clearStatusAfterDelay(8000);
}

QVector<VectorStroke> MainWindow::collectPageStrokes(const Page* page) const
{
    QVector<VectorStroke> allStrokes;
    for (const auto& layer : page->vectorLayers) {
        if (layer && layer->visible)
            allStrokes.append(layer->strokes());
    }
    return allStrokes;
}

void MainWindow::forgetObjectsInViewports(Document* owner,
                                          const QVector<QString>& objectIds)
{
    if (!owner || objectIds.isEmpty() || !m_splitViewManager)
        return;

    m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
        if (!tm) return;
        const int n = tm->tabCount();
        for (int i = 0; i < n; ++i) {
            DocumentViewport* vp = tm->viewportAt(i);
            if (!vp || vp->document() != owner) continue;
            for (const auto& objectId : objectIds)
                vp->forgetObject(objectId);
        }
    });
}

void MainWindow::syncOcrTextObjects(Document* owner, Page* page,
                                    const QVector<OcrTextBlock>& blocks)
{
    if (!page) return;

    // Collect locked stroke IDs to suppress, and remove only unlocked OCR objects
    QSet<QString> suppressedStrokeIds;
    QVector<QString> toRemove;
    for (const auto& obj : page->objects) {
        if (obj && obj->type() == QStringLiteral("ocr_text")) {
            auto* ocr = static_cast<OcrTextObject*>(obj.get());
            if (ocr->ocrLocked) {
                for (const auto& sid : ocr->sourceStrokeIds)
                    suppressedStrokeIds.insert(sid);
            } else {
                toRemove.append(obj->id);
            }
        }
    }
    // Selection and hover point straight at these objects, and a scan can land
    // while the user has one selected (the convert dialog even runs a nested
    // event loop), so clear those references before the memory goes away.
    forgetObjectsInViewports(owner, toRemove);
    for (const auto& oid : toRemove)
        page->removeObject(oid);

    // Read visibility and snapping from the document that owns the page, not
    // from the active viewport: a scan can finish while a different tab is in
    // front, and all three settings are per-document.
    bool showText = owner && owner->ocrTextVisible();
    bool showConf = m_toolbar->ocrSubToolbar()->isConfidenceEnabled();
    bool dark = isDarkMode();

    // Pre-compute snap rendering state once for all blocks
    bool isGrid = (page->backgroundType == Page::BackgroundType::Grid);
    bool isLines = (page->backgroundType == Page::BackgroundType::Lines);
    bool pageSnap = owner && owner->ocrSnapToBackground && (isGrid || isLines);
    bool pageCjk = pageSnap && isGrid && owner->resolveOcrCjkGridMode();
    // Grid spacing only drives the CJK grid-cell overlay; line snapping (every
    // non-CJK case) uses line spacing regardless of background.
    int snapSpacing = pageCjk ? page->gridSpacing : page->lineSpacing;

    for (const auto& block : blocks) {
        if (block.dirty || block.text.isEmpty())
            continue;

        // Skip blocks whose strokes are claimed by locked objects
        bool suppressed = false;
        for (const auto& sid : block.sourceStrokeIds) {
            if (suppressedStrokeIds.contains(sid)) {
                suppressed = true;
                break;
            }
        }
        if (suppressed) continue;

        QColor color = OcrTextObject::dominantStrokeColor(page, block.sourceStrokeIds);
        auto obj = OcrTextObject::createFromBlock(block, color, dark);
        obj->visible = showText;
        obj->showConfidence = showConf;
        obj->layerAffinity = OcrTextObject::resolveLayerAffinity(page, block.sourceStrokeIds);
        obj->ocrSnapEnabled = pageSnap;
        obj->ocrGridSpacing = snapSpacing;
        obj->ocrCjkGridMode = pageCjk;

        page->addObject(std::move(obj));
    }
}

void MainWindow::setOcrTextVisibility(bool visible)
{
    DocumentViewport* vp = currentViewport();
    Document* doc = vp ? vp->document() : nullptr;
    if (!doc) return;

    bool dark = isDarkMode();
    doc->setOcrTextVisible(visible);
    doc->setOcrDarkMode(dark);
    QColor bg = TextBoxObject::defaultBackgroundColor(dark);

    bool snapEnabled = doc->ocrSnapToBackground;
    bool cjkEnabled = snapEnabled && doc->resolveOcrCjkGridMode();

    auto setOnPage = [visible, bg, snapEnabled, cjkEnabled](Page* page) {
        if (!page) return;

        bool isGrid = (page->backgroundType == Page::BackgroundType::Grid);
        bool isLines = (page->backgroundType == Page::BackgroundType::Lines);
        bool pageSnap = snapEnabled && (isGrid || isLines);
        bool pageCjk = pageSnap && cjkEnabled && isGrid;
        int spacing = pageCjk ? page->gridSpacing : page->lineSpacing;

        for (const auto& obj : page->objects) {
            if (obj && obj->type() == QStringLiteral("ocr_text")) {
                obj->visible = visible;
                auto* ocr = static_cast<OcrTextObject*>(obj.get());
                ocr->backgroundColor = bg;
                ocr->ocrSnapEnabled = pageSnap;
                ocr->ocrGridSpacing = spacing;
                ocr->ocrCjkGridMode = pageCjk;
            }
        }
    };

    if (doc->isEdgeless()) {
        for (auto coord : doc->allLoadedTileCoords()) {
            Page* tile = doc->getTile(coord.first, coord.second);
            setOnPage(tile);
        }
    } else {
        for (int i : doc->loadedPageIndices()) {
            setOnPage(doc->page(i));
        }
    }

    vp->update();
}

void MainWindow::setOcrConfidenceVisibility(bool enabled)
{
    DocumentViewport* vp = currentViewport();
    Document* doc = vp ? vp->document() : nullptr;
    if (!doc) return;

    doc->setOcrShowConfidence(enabled);

    auto setOnPage = [enabled](Page* page) {
        if (!page) return;
        for (const auto& obj : page->objects) {
            if (obj && obj->type() == QStringLiteral("ocr_text")) {
                static_cast<OcrTextObject*>(obj.get())->showConfidence = enabled;
            }
        }
    };

    if (doc->isEdgeless()) {
        for (auto coord : doc->allLoadedTileCoords()) {
            Page* tile = doc->getTile(coord.first, coord.second);
            setOnPage(tile);
        }
    } else {
        for (int i : doc->loadedPageIndices()) {
            setOnPage(doc->page(i));
        }
    }

    vp->update();
}

QString MainWindow::ocrAutoLanguageLabel(bool autoDetectSupported)
{
    if (autoDetectSupported)
        return tr("Auto-detect (system default)");

    const QString name = QLocale::system().nativeLanguageName();
    return name.isEmpty() ? tr("System default")
                          : tr("System default (%1)").arg(name);
}

QString MainWindow::ocrAutoLanguageTooltip(bool autoDetectSupported)
{
    if (autoDetectSupported)
        return QString();

    return tr("This engine cannot detect the script it is reading. It uses the "
              "handwriting recognizer Windows picked for your language, so "
              "choose a language below when writing in another script.");
}

void MainWindow::refreshOcrSettingsForDocument(Document* doc)
{
    if (!doc) return;

    DocumentViewport* vp = currentViewport();
    if (!vp || vp->document() != doc)
        return;  // setOcrTextVisibility and the toolbar both act on the active pane

    OcrSubToolbar* ocrST = m_toolbar->ocrSubToolbar();
    ocrST->blockSignals(true);
    ocrST->setAutoOcrChecked(doc->ocrAutoRecognize);
    ocrST->setShowTextChecked(doc->ocrTextVisible());
    ocrST->setSnapToGridChecked(doc->ocrSnapToBackground);
    ocrST->blockSignals(false);

    m_autoOcrEnabled = doc->ocrAutoRecognize;
    if (!m_autoOcrEnabled && m_ocrDebounceTimer)
        m_ocrDebounceTimer->stop();

    // Re-derives visibility, snapping and CJK mode on every loaded OCR object
    // and repaints, so a change here shows up without waiting for a new scan.
    setOcrTextVisibility(doc->ocrTextVisible());

    if (isActiveWindow())
        syncOcrCheckActions();
}

QString MainWindow::resolveOcrLanguage(Document* doc) const
{
    if (doc)
        return doc->resolveOcrLanguage();
    QSettings settings("SpeedyNote", "App");
    return settings.value("ocrLanguage").toString();
}

OcrSnapParams MainWindow::buildOcrSnapParams(Document* doc, Page* page) const
{
    OcrSnapParams snap;
    if (!doc || !page) return snap;

    snap.enabled = doc->ocrSnapToBackground;
    snap.cjkGridMode = doc->resolveOcrCjkGridMode();
    snap.gridSpacing = page->gridSpacing;
    snap.lineSpacing = page->lineSpacing;
    snap.backgroundIsGrid = (page->backgroundType == Page::BackgroundType::Grid);
    snap.backgroundIsLines = (page->backgroundType == Page::BackgroundType::Lines);
    return snap;
}

// MAC.7: Sync the 7 selection-gated object QActions' enabled state to the
// active viewport. Called from connectViewportScrollSignals (initial + via
// the existing m_toolChangedConn / m_selectionChangedConn lambdas), from
// MainWindow::changeEvent's ActivationChange branch (multi-window sync), and
// once after binding in setupManagedShortcuts (initial state on startup).
//
// ShortcutManager owns the QActions so they live across all MainWindows; the
// "active window's selection" semantics are realized by always reading
// MainWindow::activeMainWindow() / its currentViewport() at update time.
// Reading from `this` is OK here because every call site is reached only on
// behalf of the now-active window (tab switch, activation change, etc.).
//
// Insert mode + link slot QActions stay always-enabled; their inline gate in
// the wire handler keeps them silent no-ops on the wrong tool. See plan's
// "Out of scope" note for the rationale.
void MainWindow::updateObjectActionsEnabled()
{
    auto* sm = ShortcutManager::instance();
    if (!sm) return;
    auto* vp = currentViewport();
    const bool isObjSel = vp && vp->currentTool() == ToolType::ObjectSelect;
    const bool hasSel   = isObjSel && vp->hasSelectedObjects();
    static const QStringList kSelGated = {
        QStringLiteral("object.bring_front"),
        QStringLiteral("object.bring_forward"),
        QStringLiteral("object.send_backward"),
        QStringLiteral("object.send_back"),
        QStringLiteral("object.affinity_up"),
        QStringLiteral("object.affinity_down"),
        QStringLiteral("object.affinity_background"),
    };
    for (const QString& id : kSelGated) {
        if (auto* a = sm->action(id)) a->setEnabled(hasSel);
    }
}

// MAC.6 review fix: Re-seed the 3 checkable OCR QActions' checked state from
// this window's OcrSubToolbar button state.
//
// Two call sites:
//   - connectViewportScrollSignals: tab switches inside this window flip the
//     toolbar buttons via OcrSubToolbar::restoreTabState() which uses
//     blockSignals(true), so the user-driven autoOcrToggled / showTextToggled /
//     snapToGridToggled edges in setupConnections never fire here. Without
//     this re-sync the menu checkmarks would stay pinned to the previous
//     tab's state.
//   - changeEvent::ActivationChange: the QActions are owned by the
//     ShortcutManager singleton (app-global), so two MainWindows toggling
//     their respective toolbars race for the same checked state. Re-seed on
//     activation so the menu always reflects the now-foreground window.
void MainWindow::syncOcrCheckActions()
{
    if (!m_toolbar) return;
    auto* ocrST = m_toolbar->ocrSubToolbar();
    if (!ocrST) return;
    auto* sm = ShortcutManager::instance();
    if (!sm) return;
    if (auto* a = sm->action(QStringLiteral("ocr.auto_ocr")))
        a->setChecked(ocrST->isAutoOcrEnabled());
    if (auto* a = sm->action(QStringLiteral("ocr.show_text")))
        a->setChecked(ocrST->isShowTextEnabled());
    if (auto* a = sm->action(QStringLiteral("ocr.snap_grid")))
        a->setChecked(ocrST->isSnapToGridEnabled());
}

void MainWindow::syncObjectModeCheckActions()
{
#ifdef Q_OS_MACOS
    DocumentViewport* viewport = currentViewport();
    auto* sm = ShortcutManager::instance();
    if (!viewport || !sm) return;

    const auto insertMode = viewport->objectInsertMode();
    if (auto* a = sm->action(QStringLiteral("object.mode_image")))
        a->setChecked(insertMode == DocumentViewport::ObjectInsertMode::Image);
    if (auto* a = sm->action(QStringLiteral("object.mode_link")))
        a->setChecked(insertMode == DocumentViewport::ObjectInsertMode::Link);
    if (auto* a = sm->action(QStringLiteral("object.mode_text")))
        a->setChecked(insertMode == DocumentViewport::ObjectInsertMode::Text);

    const auto actionMode = viewport->objectActionMode();
    if (auto* a = sm->action(QStringLiteral("object.mode_create")))
        a->setChecked(actionMode == DocumentViewport::ObjectActionMode::Create);
    if (auto* a = sm->action(QStringLiteral("object.mode_select")))
        a->setChecked(actionMode == DocumentViewport::ObjectActionMode::Select);
#endif
}

// Refresh both the OS window title (per-platform format with Qt's native
// [*] modified marker) and the NavigationBar filename label from the active
// pane's current tab. See the header comment for format details.
void MainWindow::updateWindowTitle()
{
    QString displayName;
    bool modified = false;
    QString filePath;

    if (auto* tm = tabManager()) {
        const int idx = tm->currentIndex();
        if (idx >= 0) {
            if (auto* vp = currentViewport()) {
                if (auto* doc = vp->document()) {
                    displayName = doc->displayName();
                    filePath = doc->bundlePath();
                }
            }
            modified = tm->isTabModified(idx);
        }
    }

    if (displayName.isEmpty()) {
        setWindowTitle(QStringLiteral("SpeedyNote"));
        setWindowModified(false);
    } else {
#ifdef Q_OS_MACOS
        // Apple HIG: title is just the document name; setWindowModified
        // drives the bullet edit-marker on the close button.
        setWindowTitle(tr("%1[*]").arg(displayName));
#else
        setWindowTitle(tr("%1[*] \xE2\x80\x94 SpeedyNote").arg(displayName));
#endif
        setWindowModified(modified);
    }

#ifdef Q_OS_MACOS
    // Empty path is a valid no-op (clears any existing proxy icon).
    setWindowFilePath(filePath);
#endif

    if (m_navigationBar) {
        m_navigationBar->setFilename(displayName.isEmpty() ? tr("Untitled") : displayName);
        m_navigationBar->setModified(modified);
    }
}

// MAC.6: Lock every unlocked OCR-text object on the active page (paged docs)
// or every loaded tile (edgeless docs). Body lifted verbatim from the inline
// lambda that previously lived in setupUi()'s overflow menu connect, so the
// new macOS OCR menu and the legacy overflow menu share one implementation.
void MainWindow::showWebDavSettings()
{
    auto* dialog = new WebDavSettingsDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
    // Non-blocking on tablets: a modal loop started from a touch handler can
    // leave the dialog unmapped. Show it once the handler has returned.
    QTimer::singleShot(0, dialog, [dialog]() {
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        QPointer<WebDavSettingsDialog> guard(dialog);
        QTimer::singleShot(150, dialog, [guard]() {
            if (!guard) {
                return;
            }
            guard->raise();
            guard->activateWindow();
        });
    });
#else
    dialog->exec();
#endif
}

void MainWindow::lockAllOcrText()
{
    DocumentViewport* vp = currentViewport();
    if (!vp || !vp->document()) return;

    auto lockOnPage = [](Page* page) -> QVector<QString> {
        QVector<QString> ids;
        if (!page) return ids;
        for (const auto& obj : page->objects) {
            if (obj->type() == QStringLiteral("ocr_text")) {
                auto* ocr = static_cast<OcrTextObject*>(obj.get());
                if (!ocr->ocrLocked) {
                    ocr->ocrLocked = true;
                    ids.append(ocr->id);
                }
            }
        }
        return ids;
    };

    QVector<QString> lockedIds;
    Document* doc = vp->document();
    if (doc->isEdgeless()) {
        for (auto coord : doc->allLoadedTileCoords()) {
            Page* tile = doc->getTile(coord.first, coord.second);
            lockedIds += lockOnPage(tile);
        }
    } else {
        Page* page = doc->page(vp->currentPageIndex());
        lockedIds = lockOnPage(page);
    }

    if (!lockedIds.isEmpty()) {
        vp->pushOcrLockUndo(lockedIds, true);
        vp->update();
    }
}

void MainWindow::showOcrLanguageDialog()
{
    DocumentViewport* vp = currentViewport();
    Document* doc = vp ? vp->document() : nullptr;

    QDialog dlg(this);
    dlg.setWindowTitle(tr("OCR Language"));
    dlg.setMinimumWidth(380);

    auto* layout = new QVBoxLayout(&dlg);

    if (doc) {
        auto* docLabel = new QLabel(tr("Document: %1").arg(doc->name), &dlg);
        docLabel->setStyleSheet("font-weight: bold;");
        layout->addWidget(docLabel);
        layout->addSpacing(8);
    }

    auto* label = new QLabel(tr("Handwriting recognition language for this document:"), &dlg);
    label->setWordWrap(true);
    layout->addWidget(label);

    auto* combo = new QComboBox(&dlg);
    combo->addItem(tr("Use global setting"), QStringLiteral(""));
    combo->addItem(ocrAutoLanguageLabel(m_ocrAutoLanguageSupported),
                   QStringLiteral("auto"));
    combo->setItemData(combo->count() - 1,
                       ocrAutoLanguageTooltip(m_ocrAutoLanguageSupported),
                       Qt::ToolTipRole);

    // Partition languages: common first, then the rest sorted by display name
    static const QStringList commonTags = {
        QStringLiteral("en-US"), QStringLiteral("en-GB"),
        QStringLiteral("zh-Hani-CN"), QStringLiteral("zh-Hani-TW"),
        QStringLiteral("ja"), QStringLiteral("ko"),
        QStringLiteral("es-ES"), QStringLiteral("fr-FR"),
        QStringLiteral("de-DE"), QStringLiteral("pt-BR"),
        QStringLiteral("it-IT"), QStringLiteral("ru"), QStringLiteral("ar"),
    };

    auto displayNameForTag = [](const QString& tag) -> QString {
        QLocale locale(QString(tag).replace(QLatin1Char('-'), QLatin1Char('_')));
        QString name = locale.nativeLanguageName();
        if (name.isEmpty() || name == QLatin1String("C"))
            return tag;
        return QStringLiteral("%1 (%2)").arg(name, tag);
    };

    QStringList common, rest;
    for (const auto& lang : m_ocrAvailableLanguages) {
        if (commonTags.contains(lang))
            common.append(lang);
        else
            rest.append(lang);
    }

    // Sort rest alphabetically by display name
    std::sort(rest.begin(), rest.end(), [&](const QString& a, const QString& b) {
        return displayNameForTag(a).toLower() < displayNameForTag(b).toLower();
    });

    // Preserve the order of commonTags for the common section
    for (const auto& tag : commonTags) {
        if (common.contains(tag))
            combo->addItem(displayNameForTag(tag), tag);
    }
    if (!common.isEmpty() && !rest.isEmpty())
        combo->insertSeparator(combo->count());
    for (const auto& tag : rest)
        combo->addItem(displayNameForTag(tag), tag);

    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    if (combo->completer())
        combo->completer()->setFilterMode(Qt::MatchContains);

    layout->addWidget(combo);

    // Pre-select current value
    if (doc) {
        int idx = combo->findData(doc->ocrLanguage);
        if (idx >= 0) combo->setCurrentIndex(idx);
    }

    layout->addSpacing(8);

    auto* globalNote = new QLabel(
        tr("\"Use global setting\" inherits from Settings > Language > Handwriting Recognition Language."),
        &dlg);
    globalNote->setWordWrap(true);
    globalNote->setStyleSheet("color: gray; font-size: 11px;");
    layout->addWidget(globalNote);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    applyDocumentOcrLanguage(doc, combo->currentData().toString());
}

void MainWindow::applyDocumentOcrLanguage(Document* doc, const QString& lang)
{
    if (doc) {
        doc->ocrLanguage = lang;
        doc->modified = true;
    }

    QString effective = resolveOcrLanguage(doc);
    if (m_ocrWorker) {
        QMetaObject::invokeMethod(m_ocrWorker, "setLanguage", Qt::QueuedConnection,
            Q_ARG(QString, effective));
    }
}
