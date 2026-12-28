// ============================================================================
// MainWindow - Page transfer and input devices
// ============================================================================
// Cross-document page-transfer drag-and-drop, per-viewport signal wiring, palm rejection, stylus buttons and overlay positioning.
// ============================================================================

#include "MainWindow.h"
#ifdef Q_OS_MACOS
#include "macos/MacPlatformHelper.h"
#endif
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
// Plan D2: cross-document page-transfer drag-and-drop
// ============================================================================

void MainWindow::connectPerViewportSignals(DocumentViewport* vp)
{
    if (!vp) {
        return;
    }
    // Idempotent: safe to call for viewports that are already wired.
    connect(vp, &DocumentViewport::pageTransferDropped,
            this, &MainWindow::handlePageTransferDrop,
            Qt::UniqueConnection);
    connect(vp, &DocumentViewport::addPageRequested,
            this, &MainWindow::handleAddPageRequest,
            Qt::UniqueConnection);
}

void MainWindow::refreshDestinationAfterImport(DocumentViewport* destVp, int destIndex)
{
    if (!destVp) {
        return;
    }
    Document* destDoc = destVp->document();
    if (!destDoc) {
        return;
    }

    destVp->notifyDocumentStructureChanged();
    destVp->scrollToPage(qBound(0, destIndex, qMax(0, destDoc->pageCount() - 1)));
    // OUT1: a cross-document import can add a new PDF source, so fully rebuild the
    // outline (new source roots appear) when the destination owns the panel;
    // otherwise a tab/viewport switch rebuilds it on activation.
    if (currentViewport() && currentViewport()->document() == destDoc) {
        updateOutlinePanelForDocument(destDoc);
    } else {
        refreshOutlineAvailability(destDoc);
    }

    // Mark the owning tab modified (in whichever pane it lives).
    if (m_splitViewManager) {
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            for (int i = 0; i < tm->tabCount(); ++i) {
                if (tm->viewportAt(i) == destVp) {
                    tm->markTabModified(i, true);
                    return;
                }
            }
        });
    }

    // If the destination happens to be the active viewport, also refresh the
    // shared page panel (bound to the active document).
    if (destVp == currentViewport()) {
        notifyPageStructureChanged(destDoc, destVp->currentPageIndex());
    }

    // SB2: an import can add a PDF source and pages, changing accents/markers.
    // Target destVp explicitly so the map refreshes even when the destination
    // lives in the inactive pane.
    if (m_splitViewManager) {
        m_splitViewManager->updateScrollBarDocumentMap(destVp);
    }
}

void MainWindow::handlePageTransferDrop(const QString& srcToken,
                                        const QStringList& srcUuids, int destIndex)
{
    DocumentViewport* destVp = qobject_cast<DocumentViewport*>(sender());
    if (!destVp || !destVp->document() || srcUuids.isEmpty()) {
        return;
    }
    Document* destDoc = destVp->document();

    // Resolve the source token to a live open Document via its sessionId().
    Document* srcDoc = nullptr;
    if (m_splitViewManager) {
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            if (srcDoc) {
                return;
            }
            for (int i = 0; i < tm->tabCount(); ++i) {
                DocumentViewport* vp = tm->viewportAt(i);
                Document* doc = vp ? vp->document() : nullptr;
                if (doc && doc->sessionId() == srcToken) {
                    srcDoc = doc;
                    return;
                }
            }
        });
    }

    // Guard: source no longer open, or same-document drop (defensive).
    if (!srcDoc || srcDoc == destDoc) {
        return;
    }

    const int clampedIndex = qBound(0, destIndex, destDoc->pageCount());
    if (!destVp->importPagesWithUndo(srcDoc, srcUuids, clampedIndex)) {
        return;
    }

    refreshDestinationAfterImport(destVp, clampedIndex);
}

void MainWindow::addPagesFromPdf(const QString& filePath,
                                 DocumentViewport* targetViewport)
{
    DocumentViewport* destination = targetViewport ? targetViewport : currentViewport();
    if (!destination || !destination->document()
        || destination->document()->isEdgeless()) {
        return;
    }
    const QPointer<DocumentViewport> destinationGuard(destination);
    Document* const destinationDocument = destination->document();

    QString pdfPath = filePath;
    if (pdfPath.isEmpty()) {
#ifdef Q_OS_ANDROID
        pdfPath = PdfPickerAndroid::pickPdfFile();
#elif defined(Q_OS_IOS)
        const QPointer<MainWindow> windowGuard(this);
        const QPointer<DocumentViewport> destinationGuard(destination);
        PdfPickerIOS::pickPdfFile([windowGuard, destinationGuard](const QString& picked) {
            if (windowGuard && destinationGuard && !picked.isEmpty()) {
                windowGuard->addPagesFromPdf(picked, destinationGuard);
            }
        });
        return;
#else
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        QString startDir = settings.value(QStringLiteral("FileDialogs/lastOpenDirectory")).toString();
        if (startDir.isEmpty() || !QDir(startDir).exists()) startDir = QDir::homePath();
        pdfPath = QFileDialog::getOpenFileName(
            this, tr("Add Pages from PDF"), startDir,
            tr("PDF Files (*.pdf);;All Files (*)"));
        if (!pdfPath.isEmpty()) {
            settings.setValue(QStringLiteral("FileDialogs/lastOpenDirectory"),
                              QFileInfo(pdfPath).absolutePath());
        }
#ifdef Q_OS_HARMONY
        pdfPath = HarmonyPdfImport::ensureReachable(pdfPath);
#endif
#endif
    }
    if (pdfPath.isEmpty()) return;
    if (!destinationGuard || destinationGuard->document() != destinationDocument) return;

    std::unique_ptr<Document> source =
        Document::createForPdf(QFileInfo(pdfPath).completeBaseName(), pdfPath);
    if (!source || !source->isPdfLoaded() || source->pdfPageCount() <= 0) {
        QMessageBox::critical(
            this, tr("PDF Error"),
            tr("The selected PDF could not be opened:\n%1").arg(pdfPath));
        return;
    }

    PageRangeSelectDialog rangeDialog(
        source->pageCount(), this, tr("Add Pages from PDF"),
        QFileInfo(pdfPath).fileName(), QStringLiteral("all"));
    if (rangeDialog.exec() != QDialog::Accepted) return;
    if (!destinationGuard || destinationGuard->document() != destinationDocument) return;
    destination = destinationGuard.data();

    QStringList sourceUuids;
    for (int index : rangeDialog.selectedIndices()) {
        const QString uuid = source->pageUuidAt(index);
        if (!uuid.isEmpty()) sourceUuids.append(uuid);
    }
    if (sourceUuids.isEmpty()) return;

    const int insertIndex = qBound(
        0, destination->currentPageIndex() + 1,
        destinationDocument->pageCount());
    if (m_searchEngine) {
        m_searchEngine->cancelAndWait();
        m_searchEngine->clearCache();
    }
    if (!destination->importPagesWithUndo(source.get(), sourceUuids, insertIndex)) {
        QMessageBox::warning(
            this, tr("PDF Import"),
            tr("The selected PDF pages could not be added to this document."));
        if (currentViewport() == destination && m_pdfSearchBar
            && m_pdfSearchBar->isVisible()
            && m_pdfSearchBar->searchText().trimmed().size() >= 2
            && m_searchScanDebounce) {
            m_searchScanDebounce->start();
        }
        return;
    }

    refreshDestinationAfterImport(destination, insertIndex);
    destination->scrollToPage(insertIndex);
    updatePdfSourceUi(destination);
    if (currentViewport() != destination) {
        updatePdfSourceUi(currentViewport());
    }
    if (currentViewport() == destination && m_pdfSearchBar
        && m_pdfSearchBar->isVisible()
        && m_pdfSearchBar->searchText().trimmed().size() >= 2
        && m_searchScanDebounce) {
        m_searchScanDebounce->start();
    }
}

void MainWindow::openPdfDocument(const QString &filePath)
{
    // Phase doc-1.4: Open PDF file and create PDF-backed document
    // Uses DocumentManager for proper document ownership

    if (!m_documentManager || !tabManager()) {
        qWarning() << "openPdfDocument: DocumentManager or TabManager not initialized";
        return;
    }

    QString pdfPath = filePath;

    // If no file path provided, open file dialog for PDF selection
    if (pdfPath.isEmpty()) {
#ifdef Q_OS_ANDROID
        // BUG-A003: Use shared Android PDF picker that handles SAF permissions properly.
        // See source/android/PdfPickerAndroid.cpp for implementation.
        pdfPath = PdfPickerAndroid::pickPdfFile();
        
        if (pdfPath.isEmpty()) {
            // User cancelled or error
            return;
        }
#elif defined(Q_OS_IOS)
        // Async: UIDocumentPickerViewController is a remote VC whose result
        // is delivered via XPC — cannot be received in a nested QEventLoop.
        // Re-call openPdfDocument(path) once the user has picked a file.
        const QPointer<MainWindow> windowGuard(this);
        PdfPickerIOS::pickPdfFile([windowGuard](const QString& picked) {
            if (windowGuard && !picked.isEmpty()) {
                windowGuard->openPdfDocument(picked);
            }
        });
        return;
#else
        QSettings pdfSettings("SpeedyNote", "App");
        QString lastPdfDir = pdfSettings.value("FileDialogs/lastOpenDirectory").toString();
        if (lastPdfDir.isEmpty() || !QDir(lastPdfDir).exists()) {
            lastPdfDir = QDir::homePath();
        }
        
        QString filter = tr("PDF Files (*.pdf);;All Files (*)");
        pdfPath = QFileDialog::getOpenFileName(
            this,
            tr("Open PDF"),
            lastPdfDir,
            filter
        );

        if (pdfPath.isEmpty()) {
            // User cancelled
            return;
        }
        
        pdfSettings.setValue("FileDialogs/lastOpenDirectory", QFileInfo(pdfPath).absolutePath());

#ifdef Q_OS_HARMONY
        // The picker's grant dies with the process, so a path from outside the
        // sandbox has to be copied in before the notebook records it.
        pdfPath = HarmonyPdfImport::ensureReachable(pdfPath);
#endif
#endif
    }
    
    // Use DocumentManager to load the PDF
    // DocumentManager::loadDocument() handles .pdf extension:
    // - Calls Document::createForPdf(baseName, path)
    // - Takes ownership of the document
    // - Adds to recent documents
    Document* doc = m_documentManager->loadDocument(pdfPath);
    if (!doc) {
        QMessageBox::critical(this, tr("PDF Error"),
            tr("Failed to open PDF file:\n%1").arg(pdfPath));
        return;
    }
    
    // Create new tab with the PDF document
    int tabIndex = tabManager()->createTab(doc, doc->displayName());
    
    if (tabIndex >= 0) {
        // Note: zoomToWidth() is called automatically by DocumentViewport::setDocument()
        // for new paged documents, which also handles horizontal centering.
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "openPdfDocument: Loaded PDF with" << doc->pageCount() 
                 << "pages from" << filePath;
#endif
    } else {
        qWarning() << "openPdfDocument: Failed to create tab for document";
    }
}

        
void MainWindow::forceUIRefresh() {
    setWindowState(Qt::WindowNoState);  // Restore first
    setWindowState(Qt::WindowMaximized);  // Maximize again
}

// REMOVED MW7.3: loadPdf function removed - old PDF loading function




    
void MainWindow::addNewTab() {
    // Phase 3.1.1: Simplified addNewTab using DocumentManager and TabManager
    if (!tabManager() || !m_documentManager) {
        qWarning() << "addNewTab: TabManager or DocumentManager not initialized";
        return;
    }
    
    // Create a new blank document
    Document* doc = m_documentManager->createDocument();
    if (!doc) {
        qWarning() << "addNewTab: Failed to create document";
        return;
    }
    
    // Apply default page size and background settings from user preferences
    {
        QSettings settings("SpeedyNote", "App");
        
        // Load page size (default: US Letter at 96 DPI)
        qreal pageWidth = settings.value("page/width", 816).toReal();
        qreal pageHeight = settings.value("page/height", 1056).toReal();
        QSizeF defaultPageSize(pageWidth, pageHeight);
        
        // Load background settings (dark-mode-aware defaults)
        // Default: Grid with 32px spacing (32 divides evenly into 1024px tiles)
        bool dark = isDarkMode();
        Page::BackgroundType defaultStyle = static_cast<Page::BackgroundType>(
            settings.value("background/type", static_cast<int>(Page::BackgroundType::Grid)).toInt());
        QColor defaultBgColor = QColor(settings.value("background/color", dark ? "#2b2b2b" : "#ffffff").toString());
        QColor defaultGridColor = QColor(settings.value("background/gridColor", dark ? "#404040" : "#c8c8c8").toString());
        int defaultGridSpacing = settings.value("background/gridSpacing", 32).toInt();
        int defaultLineSpacing = settings.value("background/lineSpacing", 32).toInt();
        
        // Update document defaults for future pages
        doc->defaultPageSize = defaultPageSize;
        doc->defaultBackgroundType = defaultStyle;
        doc->defaultBackgroundColor = defaultBgColor;
        doc->defaultGridColor = defaultGridColor;
        doc->defaultGridSpacing = defaultGridSpacing;
        doc->defaultLineSpacing = defaultLineSpacing;
        
        // Also apply to the first page (already created by Document::createNew).
        // Use setPageSize() so both the Page object AND the layout metadata
        // (used by pageSizeAt() / viewport layout) are updated together.
        if (doc->pageCount() > 0) {
            doc->setPageSize(0, defaultPageSize);
            Page* firstPage = doc->page(0);
            if (firstPage) {
                firstPage->backgroundType = defaultStyle;
                firstPage->backgroundColor = defaultBgColor;
                firstPage->gridColor = defaultGridColor;
                firstPage->gridSpacing = defaultGridSpacing;
                firstPage->lineSpacing = defaultLineSpacing;
            }
        }
    }
    
    // Create a new tab with DocumentViewport
    QString tabTitle = doc->displayName();
    int tabIndex = tabManager()->createTab(doc, tabTitle);
    
    // Note: zoomToWidth() is called automatically by DocumentViewport::setDocument()
    // for new paged documents, which also handles horizontal centering.
}

void MainWindow::setPdfCanvasMargins()
{
    DocumentViewport* vp = currentViewport();
    if (!vp || !vp->document()) {
        QMessageBox::information(this, tr("PDF page margins"),
            tr("Open a PDF document first."));
        return;
    }
    const int pageIndex = vp->currentPageIndex();
    const Page* page = vp->document()->page(pageIndex);
    if (!page || page->backgroundType != Page::BackgroundType::PDF) {
        QMessageBox::information(this, tr("PDF page margins"),
            tr("The current page is not a PDF page."));
        return;
    }

    const QMarginsF current = vp->pdfCanvasMargins(pageIndex);

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Set PDF Page Margins"));
    auto* root = new QVBoxLayout(&dlg);
    auto* info = new QLabel(tr(
        "Set the blank canvas on each side of this PDF page. The PDF stays "
        "unchanged and existing notes move with it. Set every side to 0 to "
        "remove the margins. Ctrl+Z undoes any change."), &dlg);
    info->setWordWrap(true);
    root->addWidget(info);

    auto makeRow = [&root, &dlg](const QString& label, int initial, QSpinBox*& spin) {
        auto* row = new QHBoxLayout();
        auto* lbl = new QLabel(label, &dlg);
        lbl->setMinimumWidth(90);
        row->addWidget(lbl);
        spin = new QSpinBox(&dlg);
        spin->setRange(0, 4096);
        spin->setSingleStep(50);
        spin->setSuffix(tr(" px"));
        spin->setValue(qBound(0, initial, 4096));
        row->addWidget(spin, 1);
        root->addLayout(row);
    };
    QSpinBox *left = nullptr, *top = nullptr, *right = nullptr, *bottom = nullptr;
    makeRow(tr("Left:"), qRound(current.left()), left);
    makeRow(tr("Top:"), qRound(current.top()), top);
    makeRow(tr("Right:"), qRound(current.right()), right);
    makeRow(tr("Bottom:"), qRound(current.bottom()), bottom);

    auto* buttons = new QDialogButtonBox(&dlg);
    auto* clearBtn = buttons->addButton(tr("Remove all margins"),
                                        QDialogButtonBox::ActionRole);
    buttons->addButton(QDialogButtonBox::Ok);
    buttons->addButton(QDialogButtonBox::Cancel);
    connect(clearBtn, &QPushButton::clicked, &dlg, [&]() {
        left->setValue(0);
        top->setValue(0);
        right->setValue(0);
        bottom->setValue(0);
    });
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    root->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    vp->setPdfCanvasMargins(pageIndex,
                            left->value(), top->value(),
                            right->value(), bottom->value());
}

void MainWindow::addNewEdgelessTab()
{
    // Phase E7: Create a new edgeless (infinite canvas) document
    if (!tabManager() || !m_documentManager) {
        qWarning() << "addNewEdgelessTab: TabManager or DocumentManager not initialized";
        return;
    }
    
    // Create a new edgeless document
    Document* doc = m_documentManager->createEdgelessDocument();
    if (!doc) {
        qWarning() << "addNewEdgelessTab: Failed to create edgeless document";
        return;
    }
    
    // Apply default background settings from user preferences (dark-mode-aware defaults)
    // Default: Grid with 32px spacing (32 divides evenly into 1024px tiles)
    {
        QSettings settings("SpeedyNote", "App");
        bool dark = isDarkMode();
        Page::BackgroundType defaultStyle = static_cast<Page::BackgroundType>(
            settings.value("background/type", static_cast<int>(Page::BackgroundType::Grid)).toInt());
        QColor defaultBgColor = QColor(settings.value("background/color", dark ? "#2b2b2b" : "#ffffff").toString());
        QColor defaultGridColor = QColor(settings.value("background/gridColor", dark ? "#404040" : "#c8c8c8").toString());
        int defaultGridSpacing = settings.value("background/gridSpacing", 32).toInt();
        int defaultLineSpacing = settings.value("background/lineSpacing", 32).toInt();
        
        // Update document defaults for tiles
        doc->defaultBackgroundType = defaultStyle;
        doc->defaultBackgroundColor = defaultBgColor;
        doc->defaultGridColor = defaultGridColor;
        doc->defaultGridSpacing = defaultGridSpacing;
        doc->defaultLineSpacing = defaultLineSpacing;
    }
    
    // Create a new tab with DocumentViewport
    QString tabTitle = doc->displayName();
    int tabIndex = tabManager()->createTab(doc, tabTitle);
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Created new edgeless tab at index" << tabIndex << "with document:" << tabTitle;
#endif
    
    // For edgeless, center on origin (0,0)
    QTimer::singleShot(0, this, [this, tabIndex]() {
        if (tabManager()) {
            DocumentViewport* viewport = tabManager()->viewportAt(tabIndex);
            if (viewport) {
                // Center on origin - start with a small negative pan so origin is visible
                viewport->setPanOffset(QPointF(-100, -100));
            }
        }
    });
    
    // REMOVED MW7.2: updateDialDisplay removed - dial functionality deleted
}

void MainWindow::loadFolderDocument()
{
    // ==========================================================================
    // UI ENTRY POINT: Shows directory dialog, then delegates to openFileInNewTab
    // ==========================================================================
    // This function ONLY handles the UI dialog. All actual document loading
    // and setup is done by openFileInNewTab() - the single source of truth.
    //
    // Uses directory selection because .snb is a folder, not a single file.
    // TODO: Replace with unified file picker when .snb becomes a single file.
    // ==========================================================================
    
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    // On Android/iOS, just use the regular loadDocument() which shows a list dialog
    loadDocument();
    return;
#endif
    
    // Show directory dialog to select .snb bundle folder
    QSettings bundleSettings("SpeedyNote", "App");
    QString lastBundleDir = bundleSettings.value("FileDialogs/lastOpenDirectory").toString();
    if (lastBundleDir.isEmpty() || !QDir(lastBundleDir).exists()) {
        lastBundleDir = QDir::homePath();
    }
    
    QString bundlePath = QFileDialog::getExistingDirectory(
        this,
        tr("Open SpeedyNote Bundle (.snb folder)"),
        lastBundleDir,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
    );
    
    if (bundlePath.isEmpty()) {
        // User cancelled
        return;
    }
    
    bundleSettings.setValue("FileDialogs/lastOpenDirectory", QFileInfo(bundlePath).absolutePath());
    
    // Validate that it's a .snb bundle (has document.json)
    // This validation is specific to directory-based bundles
    QString manifestPath = bundlePath + "/document.json";
    if (!QFile::exists(manifestPath)) {
        QMessageBox::critical(this, tr("Load Error"),
            tr("Selected folder is not a valid SpeedyNote bundle.\n"
               "Missing document.json manifest.\n\n%1").arg(bundlePath));
        return;
    }
    
    // Delegate to the single implementation
    openFileInNewTab(bundlePath);
}



void MainWindow::removeTabAt(int index) {
    // Phase 3.1.2: Use TabManager to remove tabs
    // Note: Document cleanup happens via tabCloseRequested signal handler (ML-1 fix)
    if (tabManager()) {
        tabManager()->closeTab(index);
    }
}

// Phase 3.1.4: New accessor for DocumentViewport
DocumentViewport* MainWindow::currentViewport() const {
    return m_splitViewManager ? m_splitViewManager->activeViewport() : nullptr;
}

// MAC.1: track the most recently focused MainWindow for action dispatch.
QPointer<MainWindow> MainWindow::s_activeMainWindow;

MainWindow* MainWindow::activeMainWindow() {
    return s_activeMainWindow.data();
}

void MainWindow::focusInEvent(QFocusEvent *event) {
    s_activeMainWindow = this;
    QMainWindow::focusInEvent(event);
}

void MainWindow::changeEvent(QEvent *event) {
    // MAC.4: Window-activation hook. focusInEvent only fires when the
    // MainWindow itself is the focus widget; on multi-window setups the
    // active widget is almost always a child (canvas, QTextBrowser, etc.),
    // so window switches via OS click don't update s_activeMainWindow nor
    // the active-document scope. Without this, every wireQActionDispatchers()
    // handler would dispatch to the previously-focused window and the macOS
    // menu bar (which is global, single-instance) would show the wrong
    // PagedOnly/EdgelessOnly enable state when the user clicks between two
    // MainWindows whose documents differ.
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        s_activeMainWindow = this;
        auto* sm = ShortcutManager::instance();
        if (auto* vp = currentViewport(); vp && vp->document()) {
            sm->setActiveDocumentScope(vp->document()->isEdgeless()
                ? ShortcutManager::Scope::EdgelessOnly
                : ShortcutManager::Scope::PagedOnly);
        } else {
            sm->setActiveDocumentScope(ShortcutManager::Scope::Global);
        }
        // MAC.7: re-sync the 7 object Z-order + affinity QActions to the
        // newly-active window's selection state. The QActions are app-global
        // (owned by ShortcutManager), so switching focus between two windows
        // with different selections must update their enable state here.
        updateObjectActionsEnabled();
        // MAC.6 review fix: same multi-window concern for the 3 checkable
        // OCR menu QActions. Without this, switching from window A (auto-OCR
        // on) to window B (auto-OCR off) would leave the menu checkmark
        // showing A's state until B's user toggled something.
        syncOcrCheckActions();
        syncObjectModeCheckActions();
    }

    // Keep the nav bar's fullscreen toggle in sync with the actual window
    // state. Without this, exiting fullscreen via the macOS green traffic
    // light (or any other OS-level mechanism) leaves the toolbar button stuck
    // in its previous checked state. setFullscreenChecked() is signal-blocked
    // internally, so this won't recurse into toggleFullscreen().
    if (event->type() == QEvent::WindowStateChange && m_navigationBar) {
        m_navigationBar->setFullscreenChecked(isFullScreen());
#ifdef Q_OS_IOS
        // v50: Qt's iOS root view can settle a frame late after a fullscreen
        // transition, leaving the bar half-hidden and a black strip at the
        // bottom with misaligned touch coordinates.
        scheduleIosLayoutRefresh();
#endif
#if defined(Q_OS_MACOS)
        // Native fullscreen recreates the window's backing surface. On some
        // Intel Macs the first frame after the transition is never drawn, so
        // the window stays black until it is forced to repaint.
        QTimer::singleShot(150, this, [this]() {
            if (!isVisible()) {
                return;
            }
            if (DocumentViewport* vp = currentViewport()) {
                vp->update();
            }
            if (QWidget* central = centralWidget()) {
                central->update();
            }
            update();
        });
#endif
    }
    QMainWindow::changeEvent(event);
}

int MainWindow::tabCount() const {
    return m_splitViewManager ? m_splitViewManager->totalTabCount() : 0;
}

void MainWindow::switchToTabIndex(int index) {
    if (tabManager() && index >= 0 && index < tabManager()->tabCount()) {
        TabBar* bar = (m_splitViewManager->activePane() == SplitViewManager::Left)
            ? m_splitViewManager->leftTabBar()
            : m_splitViewManager->rightTabBar();
        if (bar) bar->setCurrentIndex(index);
    }
}


void MainWindow::scheduleIosLayoutRefresh()
{
#ifdef Q_OS_IOS
    QPointer<MainWindow> guard(this);
    QTimer::singleShot(150, this, [guard]() {
        MainWindow* w = guard.data();
        if (!w || !w->isVisible()) return;
        if (QWidget* central = w->centralWidget()) {
            if (QLayout* layout = central->layout()) {
                layout->invalidate();
                layout->activate();
            }
        }
        w->updateGeometry();
        QApplication::processEvents();
        w->updateActionBarPosition();
        if (DocumentViewport* vp = w->currentViewport()) vp->update();
        w->update();
    });
#endif
}

void MainWindow::toggleFullscreen() {
    bool goingFullscreen = !isFullScreen();
    if (goingFullscreen) {
        showFullScreen();
    } else {
        showNormal();
    }
    if (m_navigationBar) {
        // v50: reflect the actual window state rather than the requested one;
        // if iOS rejects or delays the transition the button won't drift.
        m_navigationBar->setFullscreenChecked(isFullScreen());
    }
#ifdef Q_OS_IOS
    scheduleIosLayoutRefresh();
#endif
}

void MainWindow::showJumpToPageDialog() {
    DocumentViewport* vp = currentViewport();
    if (!vp || !vp->document()) return;
    
    // Edgeless documents have only one infinite canvas - no pages to jump to
    if (vp->document()->isEdgeless()) {
        return;
    }
    
    int currentPage = vp->currentPageIndex() + 1;
    int maxPage = vp->document()->pageCount();
    
    bool ok;
    int newPage = QInputDialog::getInt(this, tr("Jump to Page"), tr("Enter Page Number:"), 
                                       currentPage, 1, maxPage, 1, &ok);
    if (ok) {
        // Convert 1-based user input to 0-based index for switchPage()
        switchPage(newPage - 1);
    }
}

void MainWindow::goToPreviousPage() {
    // Phase S4: Thin wrapper - go to previous page (0-based)
    DocumentViewport* vp = currentViewport();
    if (!vp) return;
    switchPage(vp->currentPageIndex() - 1);
}

void MainWindow::goToNextPage() {
    // Phase S4: Thin wrapper - go to next page (0-based)
    DocumentViewport* vp = currentViewport();
    if (!vp) return;
    switchPage(vp->currentPageIndex() + 1);
}


bool MainWindow::eventFilter(QObject *obj, QEvent *event) {
#ifdef Q_OS_LINUX
    // Palm rejection: catch tablet proximity events at application level.
    // These fire once when stylus enters/leaves the tablet's detection range.
    if (event->type() == QEvent::TabletEnterProximity) {
        onStylusProximityEnter();
        return false;  // Don't consume - let DocumentViewport handle it too
    }
    if (event->type() == QEvent::TabletLeaveProximity) {
        onStylusProximityLeave();
        return false;  // Don't consume
    }
#endif

    // Stylus side buttons (barrel buttons). The filter is installed on every
    // viewport, so this runs before DocumentViewport::tabletEvent and the tool
    // it selects is the one that draws the very same event. Never consume the
    // event: the viewport still needs it.
    if (event->type() == QEvent::TabletPress
        || event->type() == QEvent::TabletRelease
        || event->type() == QEvent::TabletMove) {
        if (auto* te = static_cast<QTabletEvent*>(event)) {
            handleStylusTabletButtons(te->buttons(), te->button(),
                                      event->type() == QEvent::TabletPress,
                                      qobject_cast<DocumentViewport*>(obj));
        }
    }

    // Pan tool hold: cancel if application loses focus (KeyRelease won't arrive)
    if (m_panHoldActive && event->type() == QEvent::ApplicationDeactivate) {
        if (auto* vp = currentViewport()) {
            vp->setCurrentTool(m_toolBeforePanHold);
        }
        m_panHoldActive = false;
    }
    
    // Pan tool hold: H key spring-loaded activation
    // setCurrentTool emits toolChanged which updates the toolbar automatically
    if (m_panHoldKey && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == m_panHoldKey && !ke->isAutoRepeat() && !m_panHoldActive) {
            QWidget* focused = QApplication::focusWidget();
            if (!qobject_cast<QLineEdit*>(focused) && !qobject_cast<QTextEdit*>(focused)
                && !qobject_cast<QPlainTextEdit*>(focused)) {
                if (auto* vp = currentViewport()) {
                    if (vp->currentTool() != ToolType::Pan) {
                        m_toolBeforePanHold = vp->currentTool();
                        m_panHoldActive = true;
                        vp->setCurrentTool(ToolType::Pan);
                    }
                }
            }
        }
    }
    if (m_panHoldActive && event->type() == QEvent::KeyRelease) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == m_panHoldKey && !ke->isAutoRepeat()) {
            if (auto* vp = currentViewport()) {
                vp->setCurrentTool(m_toolBeforePanHold);
            }
            m_panHoldActive = false;
        }
    }

    static bool dragging = false;
    static QPoint lastMousePos;
    static QTimer *longPressTimer = nullptr;

    // Handle IME focus events for text input widgets
    QLineEdit *lineEdit = qobject_cast<QLineEdit*>(obj);
    if (lineEdit) {
        if (event->type() == QEvent::FocusIn) {
            // Ensure IME is enabled when text field gets focus
            lineEdit->setAttribute(Qt::WA_InputMethodEnabled, true);
            QInputMethod *inputMethod = QGuiApplication::inputMethod();
            if (inputMethod) {
                inputMethod->show();
            }
        }
        else if (event->type() == QEvent::FocusOut) {
            // Keep IME available but reset state
            QInputMethod *inputMethod = QGuiApplication::inputMethod();
            if (inputMethod) {
                inputMethod->reset();
            }
        }
    }

    // Handle resize events for canvas container
    // BUG-AB-001/UI-001 FIX: Use m_canvasContainer directly instead of m_viewportStack->parentWidget()
    // The event filter was installed on m_canvasContainer, so compare with that directly
    if (obj == m_canvasContainer && event->type() == QEvent::Resize) {
        updateScrollbarPositions();  // SB1: repositions the action bar + PDF search bar
        return false; // Let the event propagate
    }

    return QObject::eventFilter(obj, event);
}


// Static method to update Qt application palette based on Windows dark mode
void MainWindow::updateApplicationPalette() {
#ifdef Q_OS_WIN
    // Detect if Windows is in dark mode
    QSettings settings("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 
                       QSettings::NativeFormat);
    int appsUseLightTheme = settings.value("AppsUseLightTheme", 1).toInt();
    bool isDarkMode = (appsUseLightTheme == 0);
    
    if (isDarkMode) {
        // Switch to Fusion style on Windows for proper dark mode support
        // The default Windows style doesn't respect custom palettes properly
        QApplication::setStyle("Fusion");
        
        // Create a comprehensive dark palette for Qt widgets
        QPalette darkPalette;
        
        // Base colors
        QColor darkGray(53, 53, 53);
        QColor gray(128, 128, 128);
        QColor black(25, 25, 25);
        QColor blue("#316882");  // SpeedyNote default teal accent
        QColor lightGray(180, 180, 180);
        
        // Window colors (main background)
        darkPalette.setColor(QPalette::Window, QColor(45, 45, 45));
        darkPalette.setColor(QPalette::WindowText, Qt::white);
        
        // Base (text input background) colors
        darkPalette.setColor(QPalette::Base, QColor(35, 35, 35));
        darkPalette.setColor(QPalette::AlternateBase, darkGray);
        darkPalette.setColor(QPalette::Text, Qt::white);
        
        // Tooltip colors
        darkPalette.setColor(QPalette::ToolTipBase, QColor(60, 60, 60));
        darkPalette.setColor(QPalette::ToolTipText, Qt::white);
        
        // Button colors (critical for dialogs)
        darkPalette.setColor(QPalette::Button, darkGray);
        darkPalette.setColor(QPalette::ButtonText, Qt::white);
        
        // 3D effects and borders (critical for proper widget rendering)
        darkPalette.setColor(QPalette::Light, QColor(80, 80, 80));
        darkPalette.setColor(QPalette::Midlight, QColor(65, 65, 65));
        darkPalette.setColor(QPalette::Dark, QColor(35, 35, 35));
        darkPalette.setColor(QPalette::Mid, QColor(50, 50, 50));
        darkPalette.setColor(QPalette::Shadow, QColor(20, 20, 20));
        
        // Bright text
        darkPalette.setColor(QPalette::BrightText, Qt::red);
        
        // Link colors
        darkPalette.setColor(QPalette::Link, blue);
        darkPalette.setColor(QPalette::LinkVisited, QColor(blue).lighter());
        
        // Highlight colors (selection)
        darkPalette.setColor(QPalette::Highlight, blue);
        darkPalette.setColor(QPalette::HighlightedText, Qt::white);
        
        // Placeholder text (for line edits, spin boxes, etc.)
        darkPalette.setColor(QPalette::PlaceholderText, gray);
        
        // Disabled colors (all color groups)
        darkPalette.setColor(QPalette::Disabled, QPalette::WindowText, gray);
        darkPalette.setColor(QPalette::Disabled, QPalette::Text, gray);
        darkPalette.setColor(QPalette::Disabled, QPalette::ButtonText, gray);
        darkPalette.setColor(QPalette::Disabled, QPalette::Base, QColor(50, 50, 50));
        darkPalette.setColor(QPalette::Disabled, QPalette::Button, QColor(50, 50, 50));
        darkPalette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(80, 80, 80));
        
        QApplication::setPalette(darkPalette);
    } else {
        // Use default Windows style and palette for light mode
        QApplication::setStyle("windowsvista");
        QApplication::setPalette(QPalette());
    }
#endif
    // On Linux, don't override palette - desktop environment handles it
}

// to support dark mode icon switching.
bool MainWindow::isDarkMode() {
#ifdef Q_OS_WIN
    // On Windows, read the registry to detect dark mode
    // This works on Windows 10 1809+ and Windows 11
    QSettings settings("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 
                       QSettings::NativeFormat);
    
    // AppsUseLightTheme: 0 = dark mode, 1 = light mode
    // If the key doesn't exist (older Windows), default to light mode
    int appsUseLightTheme = settings.value("AppsUseLightTheme", 1).toInt();
    return (appsUseLightTheme == 0);
#elif defined(Q_OS_ANDROID)
    // On Android, query the system via JNI
    // Calls SpeedyNoteActivity.isDarkMode() which checks Configuration.UI_MODE_NIGHT_MASK
    // callStaticMethod<jboolean> returns the primitive directly, not a QJniObject
    return QJniObject::callStaticMethod<jboolean>(
        "org/speedynote/app/SpeedyNoteActivity",
        "isDarkMode",
        "()Z"
    );
#elif defined(Q_OS_IOS)
    return IOSPlatformHelper::isDarkMode();
#elif defined(Q_OS_MACOS)
    // Ask AppKit rather than the palette: nothing forces a palette on macOS
    // (updateApplicationPalette and applyWindowsPalette are both Windows-only),
    // so the heuristic below only reports dark if the Qt build in use happens to
    // pick up the system appearance.
    return MacPlatformHelper::isDarkMode();
#else
    // On Linux and other platforms, use palette-based detection
    QColor bg = palette().color(QPalette::Window);
    return bg.lightness() < 128;  // Lightness scale: 0 (black) - 255 (white)
#endif
}

QColor MainWindow::getDefaultPenColor() {
    return isDarkMode() ? Qt::white : Qt::black;
}

void MainWindow::setPdfDarkModeEnabled(bool /*enabled*/) {
    // The new global value is already persisted to QSettings by the caller. Push
    // the RESOLVED value per viewport so documents with a per-document override
    // keep it, while "inherit" documents follow the new global.
    if (m_splitViewManager) {
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            for (int i = 0; i < tm->tabCount(); ++i) {
                if (DocumentViewport* vp = tm->viewportAt(i))
                    vp->setPdfDarkModeEnabled(resolvePdfDarkMode(vp->document()));
            }
        });
    }
}

void MainWindow::setSkipImageMasking(bool /*skip*/) {
    // See setPdfDarkModeEnabled: resolve per document so overrides are preserved.
    if (m_splitViewManager) {
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            for (int i = 0; i < tm->tabCount(); ++i) {
                if (DocumentViewport* vp = tm->viewportAt(i))
                    vp->setSkipImageMasking(resolvePdfInvertIncludeImages(vp->document()));
            }
        });
    }
}

bool MainWindow::resolvePdfDarkMode(Document* doc) const {
    if (doc && doc->pdfInvertDarkOverride >= 0)
        return doc->pdfInvertDarkOverride == 1;
    return QSettings("SpeedyNote", "App").value("display/pdfDarkMode", true).toBool();
}

bool MainWindow::resolvePdfInvertIncludeImages(Document* doc) const {
    if (doc && doc->pdfInvertIncludeImagesOverride >= 0)
        return doc->pdfInvertIncludeImagesOverride == 1;
    return QSettings("SpeedyNote", "App").value("display/skipImageMasking", false).toBool();
}

void MainWindow::refreshPdfDisplaySettingsForDocument(Document* doc) {
    if (!doc || !m_splitViewManager) return;
    const bool darkInvert = resolvePdfDarkMode(doc);
    const bool includeImages = resolvePdfInvertIncludeImages(doc);
    m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
        for (int i = 0; i < tm->tabCount(); ++i) {
            DocumentViewport* vp = tm->viewportAt(i);
            if (vp && vp->document() == doc) {
                vp->setPdfDarkModeEnabled(darkInvert);
                vp->setSkipImageMasking(includeImages);
                vp->update();
            }
        }
    });
    // Keep the current-document thumbnails in sync when it's the active doc.
    // setPdfDarkMode only updates the renderer flag, so invalidate the cache to
    // force a re-render (otherwise thumbnails keep the old inversion until they
    // happen to regenerate).
    if (m_pagePanel) {
        DocumentViewport* cur = currentViewport();
        if (cur && cur->document() == doc) {
            m_pagePanel->setPdfDarkMode(isDarkMode() && darkInvert);
            m_pagePanel->invalidateAllThumbnails();
        }
    }
}

QColor MainWindow::getAccentColor() const {
    if (useCustomAccentColor && customAccentColor.isValid()) {
        return customAccentColor;
    }
    
    QPalette palette = QGuiApplication::palette();
    QColor systemHighlight = palette.highlight().color();
    
#if defined(Q_OS_ANDROID) || (defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID))
    // Qt's generic fallback Highlight is #0078d7 (Windows 10's blue), used when
    // the platform provides no real accent color (lightweight Linux DEs, Android).
    // Replace with SpeedyNote's own light/dark defaults.
    static const QColor qtFallbackBlue(0, 120, 215);
    if (systemHighlight == qtFallbackBlue) {
        QColor bg = palette.color(QPalette::Window);
        return (bg.lightness() < 128) ? QColor("#316882") : QColor("#cffff5");
    }
#endif
    
    return systemHighlight;
}

void MainWindow::setCustomAccentColor(const QColor &color) {
    if (customAccentColor != color) {
        customAccentColor = color;
        saveThemeSettings();
        // Always update theme if custom accent color is enabled
        if (useCustomAccentColor) {
            updateTheme();
        }
    }
}

void MainWindow::setUseCustomAccentColor(bool use) {
    if (useCustomAccentColor != use) {
        useCustomAccentColor = use;
        updateTheme();
        saveThemeSettings();
    }
}

void MainWindow::applyBackgroundSettings(Page::BackgroundType type, const QColor& bgColor,
                                         const QColor& gridColor, int gridSpacing, int lineSpacing) {
    // Apply to current document
    DocumentViewport* viewport = currentViewport();
    if (!viewport) {
        return;
    }
    
    Document* doc = viewport->document();
    if (!doc) {
        return;
    }
    
    // Update document defaults for future pages
    doc->defaultBackgroundType = type;
    doc->defaultBackgroundColor = bgColor;
    doc->defaultGridColor = gridColor;
    doc->defaultGridSpacing = gridSpacing;
    doc->defaultLineSpacing = lineSpacing;
    
    // Apply to all existing pages in the document
    // IMPORTANT: Skip pages with PDF backgrounds - they should never be overwritten
    for (int i = 0; i < doc->pageCount(); ++i) {
        Page* page = doc->page(i);
        if (page) {
            // A PDF page draws only its raster: renderPage() takes the PDF branch
            // of the backgroundType switch and never reaches the grid/lines
            // pattern, and OCR snapping gates on backgroundIsGrid/backgroundIsLines,
            // which are both false here. So none of these settings apply to it,
            // and writing them anyway silently mutated imported pages and left a
            // stale paper colour for MuPdfExporter::renderBlankPage() to find.
            if (page->backgroundType != Page::BackgroundType::PDF) {
                page->backgroundType = type;
                page->backgroundColor = bgColor;
                page->gridColor = gridColor;
                page->gridSpacing = gridSpacing;
                page->lineSpacing = lineSpacing;
            }
        }
    }
    
    // For edgeless documents, also update tiles
    if (doc->mode == Document::Mode::Edgeless) {
        QVector<Document::TileCoord> tileCoords = doc->allTileCoords();
        for (const auto& coord : tileCoords) {
            Page* tile = doc->getTile(coord.first, coord.second);
            if (tile) {
                // Preserve PDF backgrounds - see the page loop above for why the
                // colours and spacings are skipped along with the type.
                if (tile->backgroundType != Page::BackgroundType::PDF) {
                    tile->backgroundType = type;
                    tile->backgroundColor = bgColor;
                    tile->gridColor = gridColor;
                    tile->gridSpacing = gridSpacing;
                    tile->lineSpacing = lineSpacing;
                }
            }
        }
    }
    
    // Mark document as modified and trigger redraw
    doc->markModified();
    viewport->update();

    // Refresh page panel thumbnails so they reflect the new colours
    if (m_pagePanel) {
        m_pagePanel->invalidateAllThumbnails();
    }
}

void MainWindow::updateTheme() {
    // Update control bar background color to match tab list brightness
    QColor accentColor = getAccentColor();
    bool darkMode = isDarkMode();
    
    // Phase A: Update NavigationBar theme
    if (m_navigationBar) {
        m_navigationBar->updateTheme(darkMode, accentColor);
    }
    
    // Phase B: Update Toolbar theme
    if (m_toolbar) {
        m_toolbar->updateTheme(darkMode);
    }
    
    // Phase SV: SplitViewManager handles theming for all tab bars (current + future)
    if (m_splitViewManager) {
        m_splitViewManager->updateTheme(darkMode, accentColor);
    }
    
    // Update all DocumentViewports across both panes (resolve per-document
    // PDF display overrides; falls back to global QSettings).
    if (m_splitViewManager) {
        m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
            for (int i = 0; i < tm->tabCount(); ++i) {
                if (DocumentViewport* vp = tm->viewportAt(i)) {
                    vp->setDarkMode(darkMode);
                    vp->setPdfDarkModeEnabled(resolvePdfDarkMode(vp->document()));
                    vp->setSkipImageMasking(resolvePdfInvertIncludeImages(vp->document()));
                }
            }
        });
    }
    
    // Update OCR text object backgrounds for the new theme
    {
        DocumentViewport* vp = currentViewport();
        Document* doc = vp ? vp->document() : nullptr;
        if (doc) doc->setOcrDarkMode(darkMode);
    }
    if (m_toolbar && m_toolbar->ocrSubToolbar()->isShowTextEnabled()) {
        setOcrTextVisibility(true);
    }

    // Sync thumbnail renderer dark mode state (respect the current document's
    // PDF inversion override).
    if (m_pagePanel) {
        DocumentViewport* vp = currentViewport();
        bool pdfDarkMode = darkMode && resolvePdfDarkMode(vp ? vp->document() : nullptr);
        m_pagePanel->setPdfDarkMode(pdfDarkMode);
    }
    
    // REMOVED MW5.1: controlBar styling removed - replaced by NavigationBar and Toolbar
    
    // Unified gray colors: dark #2a2e32/#3a3e42/#4d4d4d, light #F5F5F5/#E8E8E8/#D0D0D0
    QString tabBgColor = darkMode ? "#2a2e32" : "#F5F5F5";
    QString tabHoverColor = darkMode ? "#3a3e42" : "#E8E8E8";
    QString tabBorderColor = darkMode ? "#4d4d4d" : "#D0D0D0";
    
    // MW2.2: Removed dial toolbar styling
    
    // Phase S3: Floating sidebar tab styling removed - using LeftSidebarContainer
    // Update left sidebar container theme
    if (m_leftSidebar) {
        m_leftSidebar->updateTheme(darkMode);
    }
    
    // Style the resizable sidebar splitter handle
    if (m_contentSplitter) {
        QString handleColor = darkMode ? "#4d4d4d" : "#D0D0D0";
        m_contentSplitter->setStyleSheet(QString(
            "QSplitter::handle:horizontal {"
            "  background-color: %1;"
            "  width: 3px;"
            "}"
        ).arg(handleColor));
    }
    
    // Update ActionBarContainer theme
    if (m_actionBarContainer) {
        m_actionBarContainer->setDarkMode(darkMode);
    }

    // Phase M.8: propagate theme into the right-hand markdown notes sidebar
    // (and through it to NotesTreePanel + NotesTreeDelegate).  Done last so
    // any stylesheet that depends on the global palette sees the final state.
    if (markdownNotesSidebar) {
        markdownNotesSidebar->setDarkMode(darkMode);
    }
}
    
void MainWindow::saveThemeSettings() {
    QSettings settings("SpeedyNote", "App");
    settings.setValue("useCustomAccentColor", useCustomAccentColor);
    if (customAccentColor.isValid()) {
        settings.setValue("customAccentColor", customAccentColor.name());
    }
}

void MainWindow::loadThemeSettings() {
    QSettings settings("SpeedyNote", "App");
    useCustomAccentColor = settings.value("useCustomAccentColor", false).toBool();
    QString colorName = settings.value("customAccentColor", "#316882").toString();
    customAccentColor = QColor(colorName);
    
    // Ensure valid values
    if (!customAccentColor.isValid()) {
        customAccentColor = QColor("#316882"); // Default teal accent
    }
    
    // Apply theme immediately after loading
    updateTheme();
}

TouchGestureMode MainWindow::getTouchGestureMode() const {
    return touchGestureMode;
}

void MainWindow::setTouchGestureMode(TouchGestureMode mode) {
    touchGestureMode = mode;
    
#ifdef Q_OS_LINUX
    // If user explicitly sets Disabled, palm rejection override is no longer needed.
    // If user changes to a non-Disabled mode while palm rejection is active (stylus in
    // proximity), save the preference but keep viewport at Disabled - the restore timer
    // will apply the new preference when the stylus leaves.
    if (m_palmRejectionActive) {
        if (mode == TouchGestureMode::Disabled) {
            // User disabled touch manually - clear palm rejection state entirely
            m_palmRejectionTimer->stop();
            m_palmRejectionActive = false;
        }
        // For non-Disabled modes: save preference (done below), but skip viewport
        // update to keep palm rejection override in effect.
    }
#endif
    
    // TG.6: Apply touch gesture mode to current DocumentViewport
    if (DocumentViewport* vp = currentViewport()) {
#ifdef Q_OS_LINUX
        // Don't override palm rejection - viewport stays Disabled until stylus leaves
        if (m_palmRejectionActive) {
            vp->setTouchGestureMode(TouchGestureMode::Disabled);
        } else
#endif
        vp->setTouchGestureMode(mode);
    }
    
    // Sync toolbar button state (prevents button from being out of sync after settings load)
    if (m_toolbar) {
        m_toolbar->setTouchGestureMode(static_cast<int>(mode));
    }
    
    // TODO: Apply to all viewports when TabManager supports iteration
    // For now, each new viewport gets the mode applied in openDocumentInNewTab()
    
    QSettings settings("SpeedyNote", "App");
    settings.setValue("touchGestureMode", static_cast<int>(mode));
}

void MainWindow::cycleTouchGestureMode() {
    // Cycle: Disabled -> YAxisOnly -> Full -> Disabled
    switch (touchGestureMode) {
        case TouchGestureMode::Disabled:
            setTouchGestureMode(TouchGestureMode::YAxisOnly);
            break;
        case TouchGestureMode::YAxisOnly:
            setTouchGestureMode(TouchGestureMode::Full);
            break;
        case TouchGestureMode::Full:
            setTouchGestureMode(TouchGestureMode::Disabled);
            break;
    }
}

void MainWindow::loadUserSettings() {
    QSettings settings("SpeedyNote", "App");

    // Load touch gesture mode (default to Full for backwards compatibility)
    int savedMode = settings.value("touchGestureMode", static_cast<int>(TouchGestureMode::Full)).toInt();
    touchGestureMode = static_cast<TouchGestureMode>(savedMode);
    setTouchGestureMode(touchGestureMode);
    
#ifdef Q_OS_LINUX
    // Load palm rejection settings (Linux only)
    m_palmRejectionEnabled = settings.value("palmRejection/enabled", false).toBool();
    m_palmRejectionDelayMs = settings.value("palmRejection/delayMs", 500).toInt();
#endif

    // Load stylus side-button mappings (all platforms)
    loadStylusButtonSettings();
    loadPencilTapSettings();

    // Load theme settings
    loadThemeSettings();
}

// ==================== Palm Rejection (Linux Only) ====================

#ifdef Q_OS_LINUX
bool MainWindow::isPalmRejectionEnabled() const {
    return m_palmRejectionEnabled;
}

void MainWindow::setPalmRejectionEnabled(bool enabled) {
    m_palmRejectionEnabled = enabled;
    
    // If disabling while palm rejection is actively suppressing touch, restore immediately
    if (!enabled && m_palmRejectionActive) {
        m_palmRejectionTimer->stop();
        m_palmRejectionActive = false;
        if (DocumentViewport* vp = currentViewport()) {
            vp->setTouchGestureMode(touchGestureMode);
        }
    }
    
    QSettings settings("SpeedyNote", "App");
    settings.setValue("palmRejection/enabled", enabled);
}

int MainWindow::getPalmRejectionDelay() const {
    return m_palmRejectionDelayMs;
}

void MainWindow::setPalmRejectionDelay(int delayMs) {
    m_palmRejectionDelayMs = delayMs;
    
    QSettings settings("SpeedyNote", "App");
    settings.setValue("palmRejection/delayMs", delayMs);
}

void MainWindow::onStylusProximityEnter() {
    if (!m_palmRejectionEnabled) return;
    
    // Only affect active touch gesture modes (YAxisOnly and Full)
    if (touchGestureMode == TouchGestureMode::Disabled) return;
    
    // Cancel any pending restore (stylus came back before delay elapsed)
    m_palmRejectionTimer->stop();
    m_palmRejectionActive = true;
    
    // Directly disable touch on current viewport without changing the user's setting.
    // touchGestureMode remains unchanged so toolbar/settings stay correct.
    if (DocumentViewport* vp = currentViewport()) {
        vp->setTouchGestureMode(TouchGestureMode::Disabled);
    }
}

void MainWindow::onStylusProximityLeave() {
    if (!m_palmRejectionEnabled || !m_palmRejectionActive) return;
    
    // Start delay timer - touch gestures will be restored when it fires.
    // This delay prevents accidental palm touches immediately after lifting the stylus.
    m_palmRejectionTimer->start(m_palmRejectionDelayMs);
}
#endif

// ==================== Stylus Side Buttons ====================
//
// The side/barrel button of a stylus does not arrive as a PointerEvent flag:
// Qt reports it as an ordinary QTabletEvent button (MiddleButton or
// RightButton, depending on the driver). We watch for those button transitions
// here, in the viewport event filter, and swap the viewport's active tool
// accordingly. The viewport then draws/erases with whatever tool is selected
// by the time it processes the same event, so a Hold-mapped eraser erases on
// the very first contact.

void MainWindow::loadStylusButtonSettings() {
    QSettings settings("SpeedyNote", "App");
    m_stylusButtonMappingEnabled =
        settings.value("stylus/sideButtonMappingEnabled", false).toBool();

    // Range-check every enum read back from disk: a hand-edited or stale
    // settings value must not cast into an out-of-range ToolType/Mode.
    const int toolMax = static_cast<int>(ToolType::Pan);
    const int modeMax = static_cast<int>(StylusButtonMode::OneShot);

    const int aTool = settings.value("stylus/buttonA/tool", static_cast<int>(ToolType::Eraser)).toInt();
    const int bTool = settings.value("stylus/buttonB/tool", static_cast<int>(ToolType::Eraser)).toInt();
    m_stylusButtonATool = (aTool >= 0 && aTool <= toolMax) ? static_cast<ToolType>(aTool)
                                                           : ToolType::Eraser;
    m_stylusButtonBTool = (bTool >= 0 && bTool <= toolMax) ? static_cast<ToolType>(bTool)
                                                           : ToolType::Eraser;

    const int aMode = settings.value("stylus/buttonA/mode", static_cast<int>(StylusButtonMode::Hold)).toInt();
    const int bMode = settings.value("stylus/buttonB/mode", static_cast<int>(StylusButtonMode::Hold)).toInt();
    m_stylusButtonAMode = (aMode >= 0 && aMode <= modeMax) ? static_cast<StylusButtonMode>(aMode)
                                                           : StylusButtonMode::Hold;
    m_stylusButtonBMode = (bMode >= 0 && bMode <= modeMax) ? static_cast<StylusButtonMode>(bMode)
                                                           : StylusButtonMode::Hold;

    const int aQt = settings.value("stylus/buttonA/qtButton", static_cast<int>(Qt::MiddleButton)).toInt();
    const int bQt = settings.value("stylus/buttonB/qtButton", static_cast<int>(Qt::RightButton)).toInt();
    m_stylusButtonAQt = (aQt == static_cast<int>(Qt::MiddleButton)
                         || aQt == static_cast<int>(Qt::RightButton))
                            ? static_cast<Qt::MouseButton>(aQt) : Qt::MiddleButton;
    m_stylusButtonBQt = (bQt == static_cast<int>(Qt::MiddleButton)
                         || bQt == static_cast<int>(Qt::RightButton))
                            ? static_cast<Qt::MouseButton>(bQt) : Qt::RightButton;

    // Sanitise: two mappings may not share one physical button.
    if (m_stylusButtonAQt == m_stylusButtonBQt) {
        m_stylusButtonBQt = (m_stylusButtonAQt == Qt::RightButton) ? Qt::MiddleButton
                                                                  : Qt::RightButton;
    }
}

void MainWindow::saveStylusButtonSettings() {
    QSettings settings("SpeedyNote", "App");
    settings.setValue("stylus/sideButtonMappingEnabled", m_stylusButtonMappingEnabled);
    settings.setValue("stylus/buttonA/tool", static_cast<int>(m_stylusButtonATool));
    settings.setValue("stylus/buttonB/tool", static_cast<int>(m_stylusButtonBTool));
    settings.setValue("stylus/buttonA/mode", static_cast<int>(m_stylusButtonAMode));
    settings.setValue("stylus/buttonB/mode", static_cast<int>(m_stylusButtonBMode));
    settings.setValue("stylus/buttonA/qtButton", static_cast<int>(m_stylusButtonAQt));
    settings.setValue("stylus/buttonB/qtButton", static_cast<int>(m_stylusButtonBQt));
}

void MainWindow::setStylusButtonMappingEnabled(bool enabled) {
    m_stylusButtonMappingEnabled = enabled;

    // Turning the feature off while a mapping is applied must not strand the
    // viewport on the temporary tool.
    if (!enabled) {
        if (m_stylusButtonAActive) revertStylusButtonMapping(m_stylusButtonAQt);
        if (m_stylusButtonBActive) revertStylusButtonMapping(m_stylusButtonBQt);
    }
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonActionA(int toolIndex) {
    m_stylusButtonATool = static_cast<ToolType>(toolIndex);
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonActionB(int toolIndex) {
    m_stylusButtonBTool = static_cast<ToolType>(toolIndex);
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonModeA(StylusButtonMode mode) {
    m_stylusButtonAMode = mode;
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonModeB(StylusButtonMode mode) {
    m_stylusButtonBMode = mode;
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonAQt(Qt::MouseButton button) {
    if (button != Qt::MiddleButton && button != Qt::RightButton) return;
    // Two mappings cannot share one physical button.
    if (button == m_stylusButtonBQt) {
        m_stylusButtonBQt = (button == Qt::RightButton) ? Qt::MiddleButton : Qt::RightButton;
    }
    m_stylusButtonAQt = button;
    saveStylusButtonSettings();
}

void MainWindow::setStylusButtonBQt(Qt::MouseButton button) {
    if (button != Qt::MiddleButton && button != Qt::RightButton) return;
    if (button == m_stylusButtonAQt) {
        m_stylusButtonAQt = (button == Qt::RightButton) ? Qt::MiddleButton : Qt::RightButton;
    }
    m_stylusButtonBQt = button;
    saveStylusButtonSettings();
}

void MainWindow::applyStylusButtonMapping(Qt::MouseButton button, DocumentViewport* viewport) {
    if (button == Qt::NoButton) return;

    const bool isA = (button == m_stylusButtonAQt);
    const bool isB = (button == m_stylusButtonBQt);
    if (!isA && !isB) return;

    const bool active = isA ? m_stylusButtonAActive : m_stylusButtonBActive;
    if (active) return;

    DocumentViewport* vp = viewport ? viewport : currentViewport();
    if (!vp) return;
    m_stylusButtonMappedViewport = vp;

    const ToolType targetTool = isA ? m_stylusButtonATool : m_stylusButtonBTool;

    // Remember what to restore. For OneShot there is no automatic restore, but
    // keeping the value costs nothing and simplifies the code paths.
    if (isA) {
        m_stylusButtonAPreviousTool = vp->currentTool();
        m_stylusButtonAActive = true;
    } else {
        m_stylusButtonBPreviousTool = vp->currentTool();
        m_stylusButtonBActive = true;
    }

    if (vp->currentTool() != targetTool) {
        vp->setCurrentTool(targetTool);
    }
}

void MainWindow::revertStylusButtonMapping(Qt::MouseButton button) {
    if (button == Qt::NoButton) return;

    const bool isA = (button == m_stylusButtonAQt);
    const bool isB = (button == m_stylusButtonBQt);
    if (!isA && !isB) return;

    const bool active = isA ? m_stylusButtonAActive : m_stylusButtonBActive;
    if (!active) return;

    DocumentViewport* vp = m_stylusButtonMappedViewport;
    const ToolType previous = isA ? m_stylusButtonAPreviousTool : m_stylusButtonBPreviousTool;

    if (isA) {
        m_stylusButtonAActive = false;
    } else {
        m_stylusButtonBActive = false;
    }

    if (vp && vp->currentTool() != previous) {
        vp->setCurrentTool(previous);
    }
}

void MainWindow::handleStylusTabletButtons(Qt::MouseButtons buttons,
                                           Qt::MouseButton changedButton,
                                           bool isPress,
                                           DocumentViewport* viewport) {
    Q_UNUSED(changedButton);
    Q_UNUSED(isPress);
    if (!m_stylusButtonMappingEnabled) return;

    // Derive the currently-down state of each mapped button from the full
    // button mask, then compare with the previous event's state to find edges.
    // Using the mask (rather than press/release event types) also catches a
    // side button pressed or released mid-stroke, which arrives as a
    // TabletMove with a changed buttons() value.
    const bool aDown = (buttons & m_stylusButtonAQt) != 0;
    const bool bDown = (buttons & m_stylusButtonBQt) != 0;

    const bool aPressEdge = aDown && !m_stylusButtonAHeld;
    const bool aReleaseEdge = !aDown && m_stylusButtonAHeld;
    const bool bPressEdge = bDown && !m_stylusButtonBHeld;
    const bool bReleaseEdge = !bDown && m_stylusButtonBHeld;

    m_stylusButtonAHeld = aDown;
    m_stylusButtonBHeld = bDown;

    if (!aPressEdge && !aReleaseEdge && !bPressEdge && !bReleaseEdge) return;

    auto processButton = [this, viewport](bool isA, bool pressEdge, bool releaseEdge) {
        const StylusButtonMode mode = isA ? m_stylusButtonAMode : m_stylusButtonBMode;
        const Qt::MouseButton qtButton = isA ? m_stylusButtonAQt : m_stylusButtonBQt;
        const bool active = isA ? m_stylusButtonAActive : m_stylusButtonBActive;

        switch (mode) {
            case StylusButtonMode::Hold:
                if (pressEdge && !active) {
                    applyStylusButtonMapping(qtButton, viewport);
                } else if (releaseEdge && active) {
                    revertStylusButtonMapping(qtButton);
                }
                break;

            case StylusButtonMode::Toggle:
                // Act on the press edge only; ignore the release.
                if (!pressEdge) break;
                if (active) revertStylusButtonMapping(qtButton);
                else        applyStylusButtonMapping(qtButton, viewport);
                break;

            case StylusButtonMode::OneShot:
                // Press once to switch; stays until the user switches back
                // manually. Never auto-reverts on release or re-press.
                if (pressEdge) applyStylusButtonMapping(qtButton, viewport);
                break;
        }
    };

    processButton(true, aPressEdge, aReleaseEdge);
    processButton(false, bPressEdge, bReleaseEdge);
}

// ==================== Apple Pencil double-tap ====================

void MainWindow::loadPencilTapSettings() {
    QSettings settings("SpeedyNote", "App");
    const int raw = settings.value(
        "pencilTap/mode",
        static_cast<int>(PencilTapLogic::Mode::FollowSystem)).toInt();
    m_pencilTapMode = (raw >= 0 && raw <= 2)
        ? static_cast<PencilTapLogic::Mode>(raw)
        : PencilTapLogic::Mode::FollowSystem;
}

void MainWindow::savePencilTapSettings() {
    QSettings settings("SpeedyNote", "App");
    settings.setValue("pencilTap/mode", static_cast<int>(m_pencilTapMode));
    settings.sync();
}

void MainWindow::setPencilTapMode(int mode) {
    if (mode < 0 || mode > 2) return;
    m_pencilTapMode = static_cast<PencilTapLogic::Mode>(mode);
    savePencilTapSettings();
}

void MainWindow::handlePencilTap(int systemAction) {
    DocumentViewport* vp = currentViewport();
    if (!vp) return;

    // A Hold/Toggle side-button mapping must not cancel the double-tap switch.
    if (m_stylusButtonAActive) revertStylusButtonMapping(m_stylusButtonAQt);
    if (m_stylusButtonBActive) revertStylusButtonMapping(m_stylusButtonBQt);

    const auto action = PencilTapLogic::actionFromRaw(systemAction);
    const ToolType before = vp->currentTool();
    ToolType target = before;
    const bool applied = PencilTapLogic::applyTap(
        m_pencilTapState, before, action, m_pencilTapMode, target);
#ifdef Q_OS_IOS
    qDebug() << "[PencilTap] systemAction=" << systemAction
             << "action=" << static_cast<int>(action)
             << "mode=" << static_cast<int>(m_pencilTapMode)
             << "current=" << static_cast<int>(before)
             << "target=" << static_cast<int>(target)
             << "applied=" << applied;
#endif
    if (!applied) return;

    // v52: arm one-shot eraser revert only when the double-tap itself turned
    // on the eraser; any other tool change disarms it.
    if (target == ToolType::Eraser && before != ToolType::Eraser)
        PencilTapLogic::armEraserRevert(m_eraserRevertState, before);
    else if (target != ToolType::Eraser)
        PencilTapLogic::disarmEraserRevert(m_eraserRevertState);

    vp->setCurrentTool(target);
}

void MainWindow::wheelEvent(QWheelEvent *event) {
    // MW2.2: Forward to base class - dial wheel handling removed
    QMainWindow::wheelEvent(event);
}

// ==================== Floating overlay positioning ====================

void MainWindow::updateScrollbarPositions() {
    // SB1: The overlay scroll bars are now per-pane children of the viewport
    // stacks (owned by SplitViewManager), so this method only repositions the
    // remaining floating overlays that share the canvas container: the action
    // bar and the PDF search bar. The name is kept for its existing callers
    // (canvasContainer resize + initial layout).
    updateActionBarPosition();
    updatePdfSearchBarPosition();
}

