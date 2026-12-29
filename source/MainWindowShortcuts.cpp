// ============================================================================
// MainWindow - Keyboard Shortcut Hub
// ============================================================================
// Registry QAction wiring and dispatched keyboard shortcut handlers.
// ============================================================================

#include "MainWindow.h"
#include "ControlPanelDialog.h"
#include "ui/SplitViewManager.h"

TabManager* MainWindow::tabManager() const
{
    return m_splitViewManager ? m_splitViewManager->activeTabManager() : nullptr;
}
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
// Keyboard Shortcut Hub: Setup and Management
// ============================================================================

// Wire every registry QAction's triggered() signal to its handler, dispatched
// through MainWindow::activeMainWindow() so multi-window setups behave
// correctly. Runs ONCE per process (guarded by a static flag) so two
// MainWindows never double-fire on a single keystroke.
//
// Recipe for adding a new shortcut:
//   1. Register the action id + default shortcut in ShortcutManager::registerDefaults().
//   2. Add a wire("category.action", [](MainWindow* w){ ... }) call below.
//   3. Add a bindAction("category.action") in setupManagedShortcuts() so the
//      action's shortcut is registered against this MainWindow's shortcut map.
//   4. (Optional, macOS) Add the QAction to the appropriate menu in
//      source/macos/MacMenuBar.cpp via the local `add(menu, "category.action")`
//      helper — the QAction carries its own shortcut display.
//
// Canonical event flow:
//   keystroke -> Qt shortcut map (active window) -> QAction::triggered ->
//   dispatcher slot (here) -> activeMainWindow() -> handler lambda.
// The format bar's editable controls wrap their own QLineEdit rather than being
// one, so undo/redo has to reach through the spin box or combo to find it.
// Returning nullptr means the focused control has no text to undo, and the
// caller should fall through to document undo.
static QLineEdit* focusedEditableLineEdit()
{
    QWidget* focused = QApplication::focusWidget();
    if (!focused)
        return nullptr;
    if (auto* edit = qobject_cast<QLineEdit*>(focused))
        return edit;
    if (auto* spin = qobject_cast<QAbstractSpinBox*>(focused))
        return spin->findChild<QLineEdit*>();
    if (auto* combo = qobject_cast<QComboBox*>(focused))
        return combo->lineEdit();
    return nullptr;
}

void MainWindow::wireQActionDispatchers()
{
    static bool s_wired = false;
    if (s_wired) return;
    s_wired = true;

    auto* sm = ShortcutManager::instance();

    // Each migrated action gets:
    //  1. context = ApplicationShortcut (preserves pre-MAC.3 createShortcut
    //     behaviour, where the shortcut fires from any focused app window).
    //  2. ONE connect on triggered, with sm as receiver context (sm lives for
    //     the entire QApplication lifetime so the connection survives every
    //     MainWindow open/close cycle).
    auto wire = [sm](const QString& id, std::function<void(MainWindow*)> handler) {
        // Resolve the QAction once and bail out cleanly if the id is unknown,
        // so a typo produces ONE qWarning (from sm->action()) instead of three
        // cascading ones (setActionContext + action + connect-with-nullptr).
        QAction* a = sm->action(id);
        if (!a) {
            return;
        }
        sm->setActionContext(id, Qt::ApplicationShortcut);
        QObject::connect(a, &QAction::triggered, sm, [h = std::move(handler)]() {
            if (auto* w = MainWindow::activeMainWindow()) h(w);
        });
    };

    // ----- file.* -----
    wire("file.save",         [](MainWindow* w){ w->saveDocument(); });
    wire("file.save_as",      [](MainWindow* w){ w->saveDocumentAs(); });
    wire("file.new_paged",    [](MainWindow* w){ w->addNewTab(); });
    wire("file.new_edgeless", [](MainWindow* w){ w->addNewEdgelessTab(); });
    wire("file.open_pdf",     [](MainWindow* w){ w->openPdfDocument(); });
    wire("file.open_notebook",[](MainWindow* w){ w->loadFolderDocument(); });
    wire("file.export",       [](MainWindow* w){
        if (w->m_navigationBar) emit w->m_navigationBar->shareClicked();
    });
    wire("file.export_pdf",   [](MainWindow* w){ w->showExportDialog(); });
    wire("file.close_tab",    [](MainWindow* w){
        if (auto* tm = w->tabManager(); tm && tm->tabCount() > 0) {
            int idx = tm->currentIndex();
            if (auto* vp = tm->currentViewport()) {
                emit tm->tabCloseAttempted(idx, vp);
            }
        }
    });

    // ----- app.* (Settings + Keyboard Shortcuts) -----
    // app.settings replaces both the pre-MAC.3 #ifndef Q_OS_MACOS createShortcut
    // and the MAC.2 connect inside MacMenuBar::buildAppMenu(). MacMenuBar still
    // adds the QAction to the App menu and sets its PreferencesRole, but the
    // triggered() handler lives here so all dispatch goes through one path.
    wire("app.settings", [](MainWindow* w){
        ControlPanelDialog dlg(w, w);
        dlg.exec();
    });
    wire("app.keyboard_shortcuts", [](MainWindow* w){
        ControlPanelDialog dlg(w, w);
        dlg.switchToKeyboardShortcutsTab();
        dlg.exec();
    });

    // ----- edit.* (MAC.4) -----
    // Handler bodies are 1:1 with the pre-MAC.4 createShortcut() lambdas.
    // edit.select_all and edit.deselect are intentionally NOT migrated: they
    // are registered in ShortcutManager but have no implementation anywhere
    // today, so dispatching them would surface dead UI. Add them here when
    // the underlying feature lands.
    wire("edit.undo", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (QLineEdit* edit = focusedEditableLineEdit()) {
                    edit->undo();
                    return;
                }
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    edit->undo();
                    return;
                }
            }
            vp->undo();
        }
    });
    wire("edit.redo", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (QLineEdit* edit = focusedEditableLineEdit()) {
                    edit->redo();
                    return;
                }
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    edit->redo();
                    return;
                }
            }
            vp->redo();
        }
    });
    // edit.redo_alt is the alternate Redo binding (Ctrl+Y -> Cmd+Y on macOS).
    // Migrated to the dispatcher so the alt binding still fires; intentionally
    // NOT added to the macOS Edit menu (the menu shows the primary edit.redo only).
    wire("edit.redo_alt", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (QLineEdit* edit = focusedEditableLineEdit()) {
                    edit->redo();
                    return;
                }
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    edit->redo();
                    return;
                }
            }
            vp->redo();
        }
    });
    wire("edit.copy", [](MainWindow* w){
        // On Windows a QToolButton (Auto/Fixed or a style preset) keeps focus
        // after a click. Only consume the shortcut when an editable text
        // control in the bar actually has focus; otherwise fall through to the
        // canvas so copy/paste keeps working after clicking a bar button.
        if (auto* vp = w->currentViewport();
            vp && (vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
            if (QLineEdit* edit = focusedEditableLineEdit()) {
                edit->copy();
                return;
            }
        }
        if (auto* vp = w->currentViewport();
            vp && vp->inlineTextEditorHasFocus()) {
            if (auto* edit = qobject_cast<QPlainTextEdit*>(
                    QApplication::focusWidget())) {
                edit->copy();
                return;
            }
        }
        // Preserve the QTextBrowser focus fallback that pre-MAC.4 had inline:
        // if the markdown notes browser has selected text, Cmd+C copies the
        // browser selection rather than canvas objects. Other text widgets
        // (QLineEdit, QTextEdit, QPlainTextEdit) handle Cmd+C internally
        // before the QAction fires, so they don't need an explicit branch.
        if (auto* tb = qobject_cast<QTextBrowser*>(QApplication::focusWidget())) {
            if (tb->textCursor().hasSelection()) {
                tb->copy();
                return;
            }
        }
        if (auto* vp = w->currentViewport()) vp->handleCopyAction();
    });
    wire("edit.cut", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (QLineEdit* edit = focusedEditableLineEdit()) {
                    edit->cut();
                    return;
                }
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    edit->cut();
                    return;
                }
            }
            vp->handleCutAction();
        }
    });
    wire("edit.paste", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            // Do not swallow Ctrl+V when the bar has focus on a button rather
            // than a text field - see the edit.copy comment above.
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (QLineEdit* edit = focusedEditableLineEdit()) {
                    edit->paste();
                    return;
                }
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    edit->paste();
                    return;
                }
            }
            vp->handlePasteAction();
            // Pre-MAC.4 behaviour: clear any pen-tool override that targeted a
            // different viewport, so a paste into the active viewport doesn't
            // leave the override pinned to the wrong canvas.
            if (w->m_toolOverrideViewport && w->m_toolOverrideViewport != vp)
                w->clearToolOverride(true);
        }
    });
    wire("edit.delete", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) {
            if ((vp->textBoxFormatBarHasFocus() || vp->linkObjectBarHasFocus())) {
                if (auto* edit = qobject_cast<QLineEdit*>(
                        QApplication::focusWidget()))
                    edit->del();
                return;
            }
            if (vp->inlineTextEditorHasFocus()) {
                if (auto* edit = qobject_cast<QPlainTextEdit*>(
                        QApplication::focusWidget())) {
                    QTextCursor cursor = edit->textCursor();
                    if (cursor.hasSelection())
                        cursor.removeSelectedText();
                    else
                        cursor.deleteChar();
                    edit->setTextCursor(cursor);
                    return;
                }
            }
            vp->handleDeleteAction();
        }
    });

    // ----- app.find* (MAC.4) -----
    // Find Next / Find Previous use a handler-side gate on m_pdfSearchBar
    // visibility (no widget-scoped QAction context). This preserves pre-MAC.4
    // behaviour: F3 / Shift+F3 fire from anywhere but no-op when the search
    // bar isn't open. The macOS Edit menu items are always enabled and
    // behave the same way (clicking with no active search is a no-op).
    wire("app.find", [](MainWindow* w){ w->showPdfSearchBar(); });
    wire("app.find_next", [](MainWindow* w){
        auto* sb = w->m_pdfSearchBar;
        if (!sb || !sb->isVisible()) return;
        const QString text = sb->searchText();
        if (text.isEmpty()) return;
        emit sb->searchNextRequested(text, sb->caseSensitive(), sb->wholeWord());
    });
    wire("app.find_prev", [](MainWindow* w){
        auto* sb = w->m_pdfSearchBar;
        if (!sb || !sb->isVisible()) return;
        const QString text = sb->searchText();
        if (text.isEmpty()) return;
        emit sb->searchPrevRequested(text, sb->caseSensitive(), sb->wholeWord());
    });

    // ----- document.* (MAC.4, PagedOnly) -----
    // These QActions carry Scope::PagedOnly. ShortcutManager::setActiveDocumentScope()
    // (already plumbed by MAC.1 in MainWindow's tab/viewport-change paths)
    // will auto-disable them when the active tab is an edgeless document, so
    // both the keyboard shortcut and the Document menu item grey out together.
    wire("document.add_page",    [](MainWindow* w){ w->addPageToDocument(); });
    wire("document.insert_page", [](MainWindow* w){ w->insertPageInDocument(); });
    wire("document.delete_page", [](MainWindow* w){ w->deletePageInDocument(); });

    // ----- zoom.* (MAC.5) -----
    // zoom.in (Ctrl++/Cmd+Shift+=) is the menu-visible primary; zoom.in_alt
    // (Ctrl+=/Cmd+=) is the convenience alternate, wired here so the keystroke
    // still fires but intentionally not surfaced in the macOS View menu (same
    // convention as MAC.4's edit.redo_alt).
    wire("zoom.in",        [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomIn(); });
    wire("zoom.in_alt",    [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomIn(); });
    wire("zoom.out",       [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomOut(); });
    wire("zoom.fit",       [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomToFit(); });
    wire("zoom.100",       [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomToActualSize(); });
    wire("zoom.fit_width", [](MainWindow* w){ if (auto* vp = w->currentViewport()) vp->zoomToWidth(); });

    // ----- page navigation (MAC.5, PagedOnly) -----
    // navigation.first_page is a brand-new wire in MAC.5: pre-MAC.5 the Home
    // key was handled exclusively by edgeless.home's createShortcut, which
    // dispatched by document type. Splitting it into its own PagedOnly wire
    // (alongside an EdgelessOnly edgeless.home below) lets the macOS View
    // menu show 'First Page' and 'Return to Origin' as separate items that
    // grey/ungrey together based on the active document's scope. Both share
    // the Home key but only one is enabled at a time, so Qt's shortcut router
    // never sees an ambiguous overload.
    wire("navigation.prev_page", [](MainWindow* w){
        if (auto* vp = w->currentViewport(); vp && vp->document() && !vp->document()->isEdgeless()) {
            const int current = vp->currentPageIndex();
            if (current > 0) vp->scrollToPage(current - 1);
        }
    });
    wire("navigation.next_page", [](MainWindow* w){
        if (auto* vp = w->currentViewport(); vp && vp->document() && !vp->document()->isEdgeless()) {
            const int current = vp->currentPageIndex();
            const int lastPage = vp->document()->pageCount() - 1;
            if (current < lastPage) vp->scrollToPage(current + 1);
        }
    });
    wire("navigation.first_page", [](MainWindow* w){
        if (auto* vp = w->currentViewport(); vp && vp->document() && !vp->document()->isEdgeless()) {
            vp->scrollToPage(0);
        }
    });
    wire("navigation.last_page", [](MainWindow* w){
        if (auto* vp = w->currentViewport(); vp && vp->document() && !vp->document()->isEdgeless()) {
            vp->scrollToPage(vp->document()->pageCount() - 1);
        }
    });
    wire("navigation.go_to_page", [](MainWindow* w){ w->showJumpToPageDialog(); });

    // ----- edgeless navigation (MAC.5, EdgelessOnly) -----
    // edgeless.home is now strictly EdgelessOnly: returnToOrigin only. The
    // pre-MAC.5 dispatch-by-doc-type fallback that called scrollToPage(0) on
    // paged docs has moved to the dedicated navigation.first_page wire above.
    wire("edgeless.home", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) vp->returnToOrigin();
    });
    // edgeless.go_back is now strictly EdgelessOnly: goBackPosition only.
    // The pre-MAC.5 paged-Backspace-as-Delete fallback (calling
    // handleDeleteAction) is intentionally dropped per MAC.5 plan decision Q2.
    // On paged docs, users use the Delete key (edit.delete) for delete
    // operations; the QAction's EdgelessOnly scope makes Backspace inert there.
    wire("edgeless.go_back", [](MainWindow* w){
        if (auto* vp = w->currentViewport()) vp->goBackPosition();
    });

    // ----- layout / sidebars / launcher (MAC.5, Global) -----
    wire("navigation.launcher", [](MainWindow* w){ w->toggleLauncher(); });
    wire("view.left_sidebar", [](MainWindow* w){
        if (w->m_leftSidebar && w->m_navigationBar) {
            const bool newState = !w->m_leftSidebar->isVisible();
            w->m_leftSidebar->setVisible(newState);
            w->m_navigationBar->setLeftSidebarChecked(newState);
            w->updatePagePanelActionBarVisibility();
            // Force layout update so canvas container resizes before we
            // recalculate action bar position.
            if (auto* cw = w->centralWidget()) {
                if (auto* lyt = cw->layout()) {
                    lyt->invalidate();
                    lyt->activate();
                }
            }
            QApplication::processEvents();
            w->updateActionBarPosition();
        }
    });
    wire("view.right_sidebar", [](MainWindow* w){
        // Reuse the full toggle path: besides visibility it restores the panel
        // width, refreshes the note outline and persists the new state.
        w->toggleMarkdownNotesSidebar();
    });
    wire("view.auto_layout", [](MainWindow* w){ w->toggleAutoLayout(); });

    // ----- pane management (MAC.5, Global) -----
    wire("view.split_right", [](MainWindow* w){
        auto* svm = w->m_splitViewManager;
        if (!svm) return;
        auto* tm = w->tabManager();
        if (tm && tm->tabCount() > 1) {
            svm->splitTab(tm->currentIndex(), svm->activePane());
        }
    });
    wire("view.merge_panes", [](MainWindow* w){
        if (auto* svm = w->m_splitViewManager; svm && svm->isSplit()) {
            svm->mergePanes();
        }
    });
    wire("view.focus_left_pane", [](MainWindow* w){
        if (auto* svm = w->m_splitViewManager) svm->setActivePane(SplitViewManager::Left);
    });
    wire("view.focus_right_pane", [](MainWindow* w){
        if (auto* svm = w->m_splitViewManager; svm && svm->isSplit()) {
            svm->setActivePane(SplitViewManager::Right);
        }
    });

    // ----- fullscreen + debug overlay (MAC.5, Global) -----
    // view.fullscreen's macOS default is Ctrl+Meta+F (= Ctrl+Cmd+F = the Mac
    // 'Enter Full Screen' convention), set in MAC.1's
    // ShortcutManager::registerDefaults via setMacosDefault. Nothing more to
    // do for the Mac rebind here.
    wire("view.fullscreen",    [](MainWindow* w){ w->toggleFullscreen(); });
    // view.debug_overlay's wire is unconditional (matching the pre-MAC.5
    // createShortcut behaviour: shortcut works in any build that ships the
    // registry id). The macOS *menu item* is the only thing gated on
    // SPEEDYNOTE_DEBUG, in MacMenuBar::populateViewMenu (per QA Q4.3.a).
    wire("view.debug_overlay", [](MainWindow* w){ w->toggleDebugOverlay(); });
    wire("view.perf_hud",      [](MainWindow* w){ w->togglePerfHud(); });

    // ----- OCR (MAC.6) -----
    // Each handler delegates to OcrSubToolbar's keyboard-shortcut entry points
    // (triggerScanPage / triggerScanAll / toggleAutoOcr / toggleShowText /
    // toggleSnapToGrid), which forward to the corresponding button's click()
    // / toggle() so the existing button-toggled signal path (showTextToggled,
    // autoOcrToggled, snapToGridToggled) drives all downstream sync — incl.
    // the menu-checkmark sync edges established in setupConnections() (see
    // MAC.6 in the ocrST connect block).
    //
    // Bodies are 1:1 with the pre-MAC.6 createShortcut lambdas. The toggle
    // wires intentionally connect to triggered() (no args) rather than
    // triggered(bool): the QAction's check state is not authoritative, the
    // toolbar button is. We just call toggle() and let the button's
    // XxxToggled(bool) signal push the post-toggle state back onto the
    // QAction. See the plan's checkable-sync diagram for the full data flow.
    wire("ocr.scan_page", [](MainWindow* w){
        if (auto* st = w->m_toolbar ? w->m_toolbar->ocrSubToolbar() : nullptr)
            st->triggerScanPage();
    });
    wire("ocr.scan_all", [](MainWindow* w){
        if (auto* st = w->m_toolbar ? w->m_toolbar->ocrSubToolbar() : nullptr)
            st->triggerScanAll();
    });
    wire("ocr.auto_ocr", [](MainWindow* w){
        if (auto* st = w->m_toolbar ? w->m_toolbar->ocrSubToolbar() : nullptr)
            st->toggleAutoOcr();
    });
    wire("ocr.show_text", [](MainWindow* w){
        if (auto* st = w->m_toolbar ? w->m_toolbar->ocrSubToolbar() : nullptr)
            st->toggleShowText();
    });
    wire("ocr.snap_grid", [](MainWindow* w){
        if (auto* st = w->m_toolbar ? w->m_toolbar->ocrSubToolbar() : nullptr)
            st->toggleSnapToGrid();
    });

    // ----- tab navigation (MAC.6) -----
    // Bodies match the pre-MAC.6 createShortcut lambdas. No scope: tabs are a
    // window-level concept and the actions are always enabled; the macOS
    // Window menu surfaces them per QA Q4.7.
    wire("navigation.next_tab", [](MainWindow* w){
        if (auto* tm = w->tabManager()) tm->switchToNextTab();
    });
    wire("navigation.prev_tab", [](MainWindow* w){
        if (auto* tm = w->tabManager()) tm->switchToPrevTab();
    });

    // ----- Tools (MAC.7) -----
    // Letter-key tool shortcuts (B/E/L/T/M/V) and object.mode_image (I) need
    // to be inert while a text-input widget has focus, otherwise typing those
    // letters would switch tools instead of being entered into the field.
    // Pre-MAC.7 the inline createToolShortcut helper at MainWindow.cpp:2037
    // performed this check; we preserve that behaviour here rather than rely
    // on the QA Q6.5.2 hope that Qt::WindowShortcut event-propagation handles
    // it (modifier-bearing actions don't need this guard).
    auto isTextFocused = []() {
        QWidget* f = QApplication::focusWidget();
        if (qobject_cast<QLineEdit*>(f) || qobject_cast<QTextEdit*>(f)
            || qobject_cast<QPlainTextEdit*>(f)) {
            return true;
        }
        for (QWidget* widget = f; widget;
             widget = widget->parentWidget()) {
            if (widget->objectName()
                == QLatin1String("textBoxFormatBar")) {
                return true;
            }
        }
        return false;
    };
    auto wireToolKey = [&wire, isTextFocused](const QString& id, ToolType tool) {
        wire(id, [tool, isTextFocused](MainWindow* w) {
            if (isTextFocused()) return;
            if (w->m_panHoldActive) w->m_panHoldActive = false;
            if (auto* vp = w->currentViewport()) {
                if (w->m_toolOverrideViewport == vp)
                    w->m_toolOverrideViewport = nullptr;
                vp->setCurrentTool(tool);
            }
        });
    };
    wireToolKey("tool.pen",           ToolType::Pen);
    wireToolKey("tool.marker",        ToolType::Marker);
    wireToolKey("tool.highlighter",   ToolType::Highlighter);
    wireToolKey("tool.eraser",        ToolType::Eraser);
    wireToolKey("tool.lasso",         ToolType::Lasso);
    wireToolKey("tool.object_select", ToolType::ObjectSelect);
    // tool.pan (H) is intentionally NOT wired — it is hold-to-activate via
    // the existing event-filter path (m_panHoldKey / changeEvent / eventFilter).
    // Its registry shortcut is read once in setupManagedShortcuts() to seed
    // m_panHoldKey; onShortcutChanged keeps it in sync after user remaps.

    // Ensure `tool` is active on `vp`, using the same override/pan-hold cleanup
    // as wireToolKey. No-op when already active (setCurrentTool also early-returns),
    // so it never disturbs the current object/highlighter sub-mode. Used by the
    // object-mode and highlighter shortcuts below so they auto-switch to their
    // tool instead of no-opping under a different tool.
    auto ensureTool = [](MainWindow* w, DocumentViewport* vp, ToolType tool) {
        if (vp->currentTool() == tool) return;
        if (w->m_panHoldActive) w->m_panHoldActive = false;
        if (w->m_toolOverrideViewport == vp) w->m_toolOverrideViewport = nullptr;
        vp->setCurrentTool(tool);  // emits toolChanged -> toolbar/subtoolbar refresh
    };

    // ----- Cycle color / thickness presets -----
    // Single-key shortcuts that advance the ACTIVE tool's color / thickness
    // preset selection. Gated on the current tool so the key only acts on a
    // tool that owns the relevant preset set (silent no-op otherwise). The
    // isTextFocused guard mirrors the letter-key tools above so typing 'C'/'X'
    // into a text field doesn't cycle presets. Cycling emits the subtoolbar's
    // existing change signal, so the value applies live even when the
    // subtoolbar isn't expanded.
    wire("tool.cycle_color", [isTextFocused](MainWindow* w){
        if (isTextFocused() || !w->m_toolbar) return;
        auto* vp = w->currentViewport();
        if (!vp) return;
        switch (vp->currentTool()) {
            case ToolType::Pen:
                if (auto* st = w->m_toolbar->penSubToolbar()) st->cycleColor();
                break;
            case ToolType::Marker:
                if (auto* st = w->m_toolbar->markerSubToolbar()) st->cycleColor();
                break;
            case ToolType::Highlighter:
                if (auto* st = w->m_toolbar->highlighterSubToolbar()) st->cycleColor();
                break;
            default: break;  // tool has no color presets
        }
    });
    wire("tool.cycle_thickness", [isTextFocused](MainWindow* w){
        if (isTextFocused() || !w->m_toolbar) return;
        auto* vp = w->currentViewport();
        if (!vp) return;
        switch (vp->currentTool()) {
            case ToolType::Pen:
                if (auto* st = w->m_toolbar->penSubToolbar()) st->cycleThickness();
                break;
            case ToolType::Marker:
                if (auto* st = w->m_toolbar->markerSubToolbar()) st->cycleThickness();
                break;
            case ToolType::Eraser:
                if (auto* st = w->m_toolbar->eraserSubToolbar()) st->cycleSize();
                break;
            default: break;  // tool has no thickness presets
        }
    });

    // ----- Highlighter Style (MAC.7) -----
    // Style shortcuts drive the dropdown's QAction::trigger() path so the
    // existing onAutoHighlightStyleTriggered() slot handles persistence,
    // check-state, icon refresh, turning highlight-on-release on, and the
    // autoHighlightStyleChanged emission.
    // These auto-switch to the Highlighter tool first (via ensureTool) so the
    // style/source change takes effect immediately even when another tool is
    // active; the subtoolbar call remains the single source that pushes state
    // to the viewport.
    using HS = HighlighterSubToolbar::HighlightStyle;
    // Legacy id (see ShortcutManager): this is the select-text-only mode, which
    // is now the toggle rather than a style.
    wire("highlighter.style_none", [ensureTool](MainWindow* w){
        if (auto* vp = w->currentViewport()) ensureTool(w, vp, ToolType::Highlighter);
        if (auto* st = w->m_toolbar ? w->m_toolbar->highlighterSubToolbar() : nullptr)
            st->setHighlightOnReleaseFromShortcut(false);
    });
    wire("highlighter.style_cover", [ensureTool](MainWindow* w){
        if (auto* vp = w->currentViewport()) ensureTool(w, vp, ToolType::Highlighter);
        if (auto* st = w->m_toolbar ? w->m_toolbar->highlighterSubToolbar() : nullptr)
            st->selectAutoHighlightStyleFromShortcut(HS::Cover);
    });
    wire("highlighter.style_underline", [ensureTool](MainWindow* w){
        if (auto* vp = w->currentViewport()) ensureTool(w, vp, ToolType::Highlighter);
        if (auto* st = w->m_toolbar ? w->m_toolbar->highlighterSubToolbar() : nullptr)
            st->selectAutoHighlightStyleFromShortcut(HS::Underline);
    });
    wire("highlighter.style_dotted", [ensureTool](MainWindow* w){
        if (auto* vp = w->currentViewport()) ensureTool(w, vp, ToolType::Highlighter);
        if (auto* st = w->m_toolbar ? w->m_toolbar->highlighterSubToolbar() : nullptr)
            st->selectAutoHighlightStyleFromShortcut(HS::DottedUnderline);
    });
    wire("highlighter.toggle_source", [ensureTool](MainWindow* w){
        if (auto* vp = w->currentViewport()) ensureTool(w, vp, ToolType::Highlighter);
        if (auto* st = w->m_toolbar ? w->m_toolbar->highlighterSubToolbar() : nullptr)
            st->toggleSelectionSourceFromShortcut();
    });

    // ----- Insert / Object Mode (MAC.7) -----
    // All five auto-switch to ObjectSelect before arming their mode. Text-focus
    // guards keep both single-key and modifier shortcuts from interrupting an
    // active object-description or text editor.
    wire("object.mode_image", [isTextFocused, ensureTool](MainWindow* w){
        if (isTextFocused()) return;
        if (auto* vp = w->currentViewport()) {
            ensureTool(w, vp, ToolType::ObjectSelect);
            vp->setObjectInsertMode(DocumentViewport::ObjectInsertMode::Image);
        }
    });
    wire("object.mode_text", [isTextFocused, ensureTool](MainWindow* w){
        if (isTextFocused()) return;
        if (auto* vp = w->currentViewport()) {
            ensureTool(w, vp, ToolType::ObjectSelect);
            vp->setObjectInsertMode(DocumentViewport::ObjectInsertMode::Text);
        }
    });
    wire("object.mode_link", [isTextFocused, ensureTool](MainWindow* w){
        if (isTextFocused()) return;
        if (auto* vp = w->currentViewport()) {
            ensureTool(w, vp, ToolType::ObjectSelect);
            vp->setObjectInsertMode(DocumentViewport::ObjectInsertMode::Link);
        }
    });
    wire("object.mode_create", [isTextFocused, ensureTool](MainWindow* w){
        if (isTextFocused()) return;
        if (auto* vp = w->currentViewport()) {
            ensureTool(w, vp, ToolType::ObjectSelect);
            vp->setObjectActionMode(DocumentViewport::ObjectActionMode::Create);
        }
    });
    wire("object.mode_select", [isTextFocused, ensureTool](MainWindow* w){
        if (isTextFocused()) return;
        if (auto* vp = w->currentViewport()) {
            ensureTool(w, vp, ToolType::ObjectSelect);
            vp->setObjectActionMode(DocumentViewport::ObjectActionMode::Select);
        }
    });

    // ----- Object Z-order + Affinity (MAC.7) -----
    // All 7 stay gated inline on currentTool == ObjectSelect && hasSelectedObjects.
    // Visual grey-out is handled by MainWindow::updateObjectActionsEnabled()
    // which is wired to viewport's toolChanged + objectSelectionChanged signals
    // (in connectViewportScrollSignals) and to MainWindow::changeEvent's
    // ActivationChange branch. The handler-side gate is kept as a defence-in-
    // depth safeguard in case the shortcut fires faster than the enable wire.
    //
    // MAC.7 review: factored to a PMF-based helper so the 7 nearly-identical
    // 4-line lambdas collapse to one row each. The pre-refactor version is
    // in git history if anyone needs to inspect the per-action body.
    auto wireSelObj = [&wire](const QString& id, void (DocumentViewport::*op)()) {
        wire(id, [op](MainWindow* w){
            if (auto* vp = w->currentViewport()) {
                if (vp->currentTool() == ToolType::ObjectSelect && vp->hasSelectedObjects())
                    (vp->*op)();
            }
        });
    };
    wireSelObj("object.bring_front",         &DocumentViewport::bringSelectedToFront);
    wireSelObj("object.bring_forward",       &DocumentViewport::bringSelectedForward);
    wireSelObj("object.send_backward",       &DocumentViewport::sendSelectedBackward);
    wireSelObj("object.send_back",           &DocumentViewport::sendSelectedToBack);
    wireSelObj("object.affinity_up",         &DocumentViewport::increaseSelectedAffinity);
    wireSelObj("object.affinity_down",       &DocumentViewport::decreaseSelectedAffinity);
    wireSelObj("object.affinity_background", &DocumentViewport::sendSelectedToBackground);

    // ----- Layers (MAC.7) -----
    // All 6 forward to LayerPanel methods; the m_layerPanel null-guard mirrors
    // pre-MAC.7 createShortcut behaviour for windows where the panel hasn't
    // been built yet (defensive — m_layerPanel is created in setupUi).
    auto wireLayer = [&wire](const QString& id, void (LayerPanel::*op)()) {
        wire(id, [op](MainWindow* w){
            if (w->m_layerPanel) (w->m_layerPanel->*op)();
        });
    };
    wireLayer("layer.new",               &LayerPanel::addNewLayerAction);
    wireLayer("layer.toggle_visibility", &LayerPanel::toggleActiveLayerVisibility);
    wireLayer("layer.select_all",        &LayerPanel::toggleSelectAllLayers);
    wireLayer("layer.select_top",        &LayerPanel::selectTopLayer);
    wireLayer("layer.select_bottom",     &LayerPanel::selectBottomLayer);
    wireLayer("layer.merge",             &LayerPanel::mergeSelectedLayers);

    // ----- Link Slots (MAC.7) -----
    // All 3 are gated on currentTool == ObjectSelect inside the handler.
    auto wireLinkSlot = [&wire](const QString& id, int slot) {
        wire(id, [slot](MainWindow* w){
            if (auto* vp = w->currentViewport()) {
                if (vp->currentTool() == ToolType::ObjectSelect) vp->activateLinkSlot(slot);
            }
        });
    };
    wireLinkSlot("link.slot_1", 0);
    wireLinkSlot("link.slot_2", 1);
    wireLinkSlot("link.slot_3", 2);
}

void MainWindow::setupManagedShortcuts()
{
    auto* sm = ShortcutManager::instance();

    // MAC.3: dispatchers wired once app-wide; this no-ops on subsequent calls.
    wireQActionDispatchers();

    // MAC.3: associate each migrated QAction with this MainWindow so its
    // shortcut is registered in this window's shortcut map (required even for
    // ApplicationShortcut context — the action needs at least one widget host).
    // Skip-on-null mirrors wire(): one warning from sm->action(), no cascade
    // through QWidget::insertAction's nullptr-warn path.
    auto bindAction = [this, sm](const QString& id) {
        if (auto* a = sm->action(id)) {
            addAction(a);
        }
    };
    bindAction("file.save");
    bindAction("file.save_as");
    bindAction("file.new_paged");
    bindAction("file.new_edgeless");
    bindAction("file.open_pdf");
    bindAction("file.open_notebook");
    bindAction("file.export");
    bindAction("file.export_pdf");
    bindAction("file.close_tab");
    bindAction("app.settings");
    bindAction("app.keyboard_shortcuts");
    // MAC.4: edit + find + document.* bindings
    bindAction("edit.undo");
    bindAction("edit.redo");
    bindAction("edit.redo_alt");
    bindAction("edit.copy");
    bindAction("edit.cut");
    bindAction("edit.paste");
    bindAction("edit.delete");
    bindAction("app.find");
    bindAction("app.find_next");
    bindAction("app.find_prev");
    bindAction("document.add_page");
    bindAction("document.insert_page");
    bindAction("document.delete_page");
    // MAC.5: zoom + view + page/edgeless navigation + launcher + fullscreen + debug
    bindAction("zoom.in");
    bindAction("zoom.in_alt");
    bindAction("zoom.out");
    bindAction("zoom.fit");
    bindAction("zoom.100");
    bindAction("zoom.fit_width");
    bindAction("navigation.prev_page");
    bindAction("navigation.next_page");
    bindAction("navigation.first_page");
    bindAction("navigation.last_page");
    bindAction("navigation.go_to_page");
    bindAction("edgeless.home");
    bindAction("edgeless.go_back");
    bindAction("navigation.launcher");
    bindAction("view.left_sidebar");
    bindAction("view.right_sidebar");
    bindAction("view.auto_layout");
    bindAction("view.split_right");
    bindAction("view.merge_panes");
    bindAction("view.focus_left_pane");
    bindAction("view.focus_right_pane");
    bindAction("view.fullscreen");
    bindAction("view.debug_overlay");
    bindAction("view.perf_hud");
    // MAC.6: ocr.* + tab navigation bindings
    bindAction("ocr.scan_page");
    bindAction("ocr.scan_all");
    bindAction("ocr.auto_ocr");
    bindAction("ocr.show_text");
    bindAction("ocr.snap_grid");
    bindAction("navigation.next_tab");
    bindAction("navigation.prev_tab");
    // MAC.7: tools + highlighter style + insert + object Z/affinity + layers + links
    bindAction("tool.pen");
    bindAction("tool.marker");
    bindAction("tool.highlighter");
    bindAction("tool.eraser");
    bindAction("tool.lasso");
    bindAction("tool.object_select");
    bindAction("tool.cycle_color");
    bindAction("tool.cycle_thickness");
    bindAction("highlighter.style_none");
    bindAction("highlighter.style_cover");
    bindAction("highlighter.style_underline");
    bindAction("highlighter.style_dotted");
    bindAction("highlighter.toggle_source");
    bindAction("object.mode_image");
    bindAction("object.mode_text");
    bindAction("object.mode_link");
    bindAction("object.mode_create");
    bindAction("object.mode_select");
    bindAction("object.bring_front");
    bindAction("object.bring_forward");
    bindAction("object.send_backward");
    bindAction("object.send_back");
    bindAction("object.affinity_up");
    bindAction("object.affinity_down");
    bindAction("object.affinity_background");
    bindAction("layer.new");
    bindAction("layer.toggle_visibility");
    bindAction("layer.select_all");
    bindAction("layer.select_top");
    bindAction("layer.select_bottom");
    bindAction("layer.merge");
    bindAction("link.slot_1");
    bindAction("link.slot_2");
    bindAction("link.slot_3");

    // Seed the object Z-order + affinity QActions' enable state on first
    // window construction. The viewport-level connects in
    // connectViewportScrollSignals also call this, but those only run after
    // a viewport is added; this initial pass guarantees a sane baseline when
    // no viewport exists yet (e.g. fresh window with launcher visible).
    updateObjectActionsEnabled();

    // ===== Escape — multi-priority dismissal =====
    //
    // The only remaining hand-rolled QShortcut. Kept out of the QAction
    // registry because:
    //  - it doesn't appear in any menu (modal-style dismissal, not a command);
    //  - its handler walks a per-window priority list (modal -> search bar ->
    //    viewport -> launcher) that doesn't fit the activeMainWindow()
    //    dispatch model;
    //  - it uses Qt::WindowShortcut (the dispatcher pattern uses
    //    Qt::ApplicationShortcut), so each window must own its own QShortcut
    //    so Escape only dismisses things in the focused window.
    //
    // onShortcutChanged() updates m_escapeShortcut's key sequence when the
    // user remaps "navigation.escape" via Settings.
    {
        QKeySequence seq = sm->keySequenceForAction("navigation.escape");
        m_escapeShortcut = new QShortcut(seq, this);
        m_escapeShortcut->setContext(Qt::WindowShortcut);
        connect(m_escapeShortcut, &QShortcut::activated, this, [this]() {
            if (QApplication::activeModalWidget()) return;
            if (m_pdfSearchBar && m_pdfSearchBar->isVisible()) {
                hidePdfSearchBar();
                return;
            }
            if (DocumentViewport* vp = currentViewport()) {
                if (vp->handleEscapeKey()) return;
            }
            toggleLauncher();
        });
    }

#ifdef Q_OS_MACOS
    // Alternate Cmd+K binding for Settings on macOS (per QA Q3.2 Option B).
    // The primary binding (Cmd+,) lives on the registry QAction app.settings;
    // this alternate is a hand-rolled QShortcut so users with cross-platform
    // muscle memory keep the Ctrl/Cmd+K binding. Not registered with the
    // registry: it has no display name, no remap support, and intentionally
    // shadows whatever the user binds Cmd+K to elsewhere (per the QA decision).
    {
        auto* alt = new QShortcut(QKeySequence("Ctrl+K"), this);
        alt->setContext(Qt::ApplicationShortcut);
        connect(alt, &QShortcut::activated, this, [this]() {
            ControlPanelDialog dialog(this, this);
            dialog.exec();
        });
    }
#endif

    // ===== v40/v43 experiment: pan+zoom render path A/B toggle (Ctrl+Alt+P) =====
    // Diagnostic only: swaps drag panning and pinch/Ctrl+wheel zoom between
    // the normal re-composite path (default) and the legacy cached-frame fast
    // path. The perf HUD (F10) shows both modes for on-the-fly comparison.
    {
        auto* panPath = new QShortcut(QKeySequence("Ctrl+Alt+P"), this);
        panPath->setContext(Qt::ApplicationShortcut);
        m_panPathShortcut = panPath;
        connect(panPath, &QShortcut::activated, this, [this]() {
            const bool nowFull = !DocumentViewport::panUsesFullRender();
            DocumentViewport::setPanUsesFullRender(nowFull);
            DocumentViewport::setZoomUsesFullRender(nowFull);
            if (m_debugOverlay) {
                m_debugOverlay->update();
            }
        });
    }

    // ===== Pan tool (H, hold-to-activate) =====
    //
    // tool.pan is the only registry id that's NOT wired via wireQActionDispatchers:
    // the H key is hold-to-activate (release switches back to the previous
    // tool), which the QShortcut/QAction model can't express. The hold/release
    // semantics live in MainWindow::eventFilter; this block reads tool.pan's
    // key code once into m_panHoldKey, and onShortcutChanged() keeps it
    // updated after user remaps via Settings.
    {
        QKeySequence panSeq = sm->keySequenceForAction("tool.pan");
        if (!panSeq.isEmpty()) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            m_panHoldKey = panSeq[0].key();
#else
            m_panHoldKey = panSeq[0] & ~Qt::KeyboardModifierMask;
#endif
        }
    }

    // Pick up live shortcut remaps via Settings. Registry QActions update
    // themselves through ShortcutManager's internal connect; this slot only
    // handles the two non-registry cases above (m_panHoldKey, m_escapeShortcut).
    connect(sm, &ShortcutManager::shortcutChanged,
            this, &MainWindow::onShortcutChanged);
}

void MainWindow::onShortcutChanged(const QString& actionId, const QString& newShortcut)
{
    // Registry QActions (the bulk of our shortcuts) keep themselves in sync
    // via ShortcutManager's internal wiring. This slot only handles the two
    // non-registry cases set up in setupManagedShortcuts():
    //   - tool.pan        -> m_panHoldKey (hold-to-activate, no QShortcut)
    //   - navigation.escape -> m_escapeShortcut (per-window QShortcut)
    if (actionId == QLatin1String("tool.pan")) {
        QKeySequence seq(newShortcut);
        if (seq.isEmpty()) {
            m_panHoldKey = 0;
        } else {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            m_panHoldKey = seq[0].key();
#else
            m_panHoldKey = seq[0] & ~Qt::KeyboardModifierMask;
#endif
        }
        return;
    }
    if (actionId == QLatin1String("navigation.escape") && m_escapeShortcut) {
        m_escapeShortcut->setKey(QKeySequence(newShortcut));
    }
}

MainWindow::~MainWindow() {
    // ✅ FIX: Disconnect TabManager signals BEFORE Qt deletes children
    // This prevents "signal during destruction" crash where TabManager emits
    // currentViewportChanged during child deletion, triggering updateDialDisplay
    // on a partially-destroyed MainWindow.
    if (m_splitViewManager) {
        disconnect(m_splitViewManager, nullptr, this, nullptr);
    }
    
    // CR-2B: Cleanup tool/mode signal connections
    if (m_toolChangedConn) disconnect(m_toolChangedConn);
    if (m_straightLineModeConn) disconnect(m_straightLineModeConn);
    
    // Phase 5.1: Clean up LayerPanel page connection
    if (m_layerPanelPageConn) disconnect(m_layerPanelPageConn);
    if (m_connectedViewport) {
        m_connectedViewport->removeEventFilter(this);
    }
    
    // Note: Do NOT manually delete canvas - it's a child of canvasStack
    // Qt will automatically delete all canvases when canvasStack is destroyed
    // Manual deletion here would cause double-delete and segfault!
    
    if (m_ocrThread && m_ocrThread->isRunning()) {
        m_ocrThread->quit();
        m_ocrThread->wait();
    }
    
    // Phase 3.1: LauncherWindow disconnected
    // if (sharedLauncher) {
    //     sharedLauncher->deleteLater();
    //     sharedLauncher = nullptr;
    // }
    
    // Cleanup single instance resources
    if (localServer) {
        localServer->close();
        localServer = nullptr;
    }
    
    // Use static cleanup method for consistent cleanup
    cleanupSharedResources();
}

// MW1.5: Kept as stubs - still called from many places
void MainWindow::switchPage(int pageIndex) {
    // Phase S4: Main page switching function - everything goes through here
    // pageIndex is 0-based internally
    DocumentViewport* vp = currentViewport();
    if (!vp) return;
    
    vp->scrollToPage(pageIndex);
}

void MainWindow::updateActiveScrollBarMap()
{
    if (m_splitViewManager) {
        m_splitViewManager->updateScrollBarDocumentMap(currentViewport());
    }
}

void MainWindow::connectViewportScrollSignals(DocumentViewport* viewport) {
    // Connects the current viewport's tool/mode/event signals. Scroll-fraction
    // <-> scroll-bar plumbing now lives per-pane in SplitViewManager (SB1);
    // this method keeps the viewport event filter and tool/mode connections.
    
    // CR-2B: Disconnect tool/mode signal connections
    if (m_toolChangedConn) {
        disconnect(m_toolChangedConn);
        m_toolChangedConn = {};
    }
    if (m_straightLineModeConn) {
        disconnect(m_straightLineModeConn);
        m_straightLineModeConn = {};
    }
    // Phase D: Disconnect auto-highlight sync connection
    if (m_autoHighlightConn) {
        disconnect(m_autoHighlightConn);
        m_autoHighlightConn = {};
    }
    // Disconnect select-vs-highlight sync connection
    if (m_highlightOnReleaseConn) {
        disconnect(m_highlightOnReleaseConn);
        m_highlightOnReleaseConn = {};
    }
    // Disconnect highlighter-mode (PDF/OCR) sync connection
    if (m_highlighterModeConn) {
        disconnect(m_highlighterModeConn);
        m_highlighterModeConn = {};
    }
    // Phase D: Disconnect object mode sync connections
    if (m_insertModeConn) {
        disconnect(m_insertModeConn);
        m_insertModeConn = {};
    }
    if (m_actionModeConn) {
        disconnect(m_actionModeConn);
        m_actionModeConn = {};
    }
    if (m_selectionChangedConn) {
        disconnect(m_selectionChangedConn);
        m_selectionChangedConn = {};
    }
    // Action Bar: Disconnect selection state connections
    if (m_lassoSelectionConn) {
        disconnect(m_lassoSelectionConn);
        m_lassoSelectionConn = {};
    }
    if (m_lassoSwatchSyncConn) {
        disconnect(m_lassoSwatchSyncConn);
        m_lassoSwatchSyncConn = {};
    }
    if (m_objectSelectionForActionBarConn) {
        disconnect(m_objectSelectionForActionBarConn);
        m_objectSelectionForActionBarConn = {};
    }
    if (m_textSelectionConn) {
        disconnect(m_textSelectionConn);
        m_textSelectionConn = {};
    }
    if (m_strokeClipboardConn) {
        disconnect(m_strokeClipboardConn);
        m_strokeClipboardConn = {};
    }
    if (m_objectClipboardConn) {
        disconnect(m_objectClipboardConn);
        m_objectClipboardConn = {};
    }
    if (m_strokeClipboardOverrideConn) {
        disconnect(m_strokeClipboardOverrideConn);
        m_strokeClipboardOverrideConn = {};
    }
    if (m_objectClipboardOverrideConn) {
        disconnect(m_objectClipboardOverrideConn);
        m_objectClipboardOverrideConn = {};
    }
    // Phase E.2: Disconnect outline page tracking connection
    if (m_outlinePageConn) {
        disconnect(m_outlinePageConn);
        m_outlinePageConn = {};
    }
    // Page Panel: Task 5.2: Disconnect page panel connections
    if (m_pagePanelPageConn) {
        disconnect(m_pagePanelPageConn);
        m_pagePanelPageConn = {};
    }
    if (m_pagePanelContentConn) {
        disconnect(m_pagePanelContentConn);
        m_pagePanelContentConn = {};
    }
    if (m_pagePanelPageModConn) {
        disconnect(m_pagePanelPageModConn);
        m_pagePanelPageModConn = {};
    }
    if (m_pagePanelActionBarConn) {
        disconnect(m_pagePanelActionBarConn);
        m_pagePanelActionBarConn = {};
    }
    if (m_pageStructureUndoConn) {
        disconnect(m_pageStructureUndoConn);
        m_pageStructureUndoConn = {};
    }
    // BUG FIX: Disconnect documentModified connection
    if (m_documentModifiedConn) {
        disconnect(m_documentModifiedConn);
        m_documentModifiedConn = {};
    }
    if (m_markdownNotesPageConn) {
        disconnect(m_markdownNotesPageConn);
        m_markdownNotesPageConn = {};
    }
    if (m_markdownNoteOpenConn) {
        disconnect(m_markdownNoteOpenConn);
        m_markdownNoteOpenConn = {};
    }
    if (m_userWarningConn) {
        disconnect(m_userWarningConn);
        m_userWarningConn = {};
    }
    // M.7.3: Disconnect linkObjectList connection
    if (m_linkObjectListConn) {
        disconnect(m_linkObjectListConn);
        m_linkObjectListConn = {};
    }
    if (m_linkAppearanceConn) {
        disconnect(m_linkAppearanceConn);
        m_linkAppearanceConn = {};
    }
    if (m_linkSlotsConn) {
        disconnect(m_linkSlotsConn);
        m_linkSlotsConn = {};
    }
    if (m_pdfBannerReserveConn) {
        disconnect(m_pdfBannerReserveConn);
        m_pdfBannerReserveConn = {};
    }
    if (m_pdfGapEditModeConn) {
        disconnect(m_pdfGapEditModeConn);
        m_pdfGapEditModeConn = {};
    }
    // OCR: Disconnect strokesChanged connection
    if (m_strokesChangedConn) {
        disconnect(m_strokesChangedConn);
        m_strokesChangedConn = {};
    }
    if (m_ocrConvertConn) {
        disconnect(m_ocrConvertConn);
        m_ocrConvertConn = {};
    }
    if (m_textBoxLayoutConn) {
        disconnect(m_textBoxLayoutConn);
        m_textBoxLayoutConn = {};
    }

    // End an inline session before another pane/tab becomes active. This
    // prevents two viewport-owned editors from mutating the same object.
    if (m_connectedViewport && m_connectedViewport != viewport)
        m_connectedViewport->commitInlineTextEdit();

    // Remove event filter from previous viewport (QPointer auto-nulls if deleted)
    if (m_connectedViewport) {
        m_connectedViewport->removeEventFilter(this);
    }
    m_connectedViewport = nullptr;
    
    if (!viewport) {
        return;
    }
    
    // Install event filter on the new viewport for wheel/tablet event handling
    viewport->installEventFilter(this);
    m_connectedViewport = viewport;  // QPointer tracks lifetime

    // SB1: scroll-fraction <-> scroll-bar plumbing is handled per-pane by
    // SplitViewManager (bound to each pane's own viewport), so MainWindow no
    // longer initializes or connects the old overlay sliders here.

    // CR-2B: Connect tool/mode signals for keyboard shortcut sync
    // When tool is changed via keyboard shortcuts or programmatically,
    // update the toolbar button and subtoolbar to match
    // v52: keep the toolbar Zoom Window button in sync with this viewport.
    connect(viewport, &DocumentViewport::zoomWindowVisibilityChanged,
            this, [this](bool visible) {
        if (m_toolbar) m_toolbar->setZoomWindowChecked(visible);
    });
    if (m_toolbar) m_toolbar->setZoomWindowChecked(viewport->isZoomWindowVisible());

    // PDF blank-band editing has two entry points (main toolbar and page
    // panel). The viewport is the single source of truth: sync both toggles
    // whenever the mode changes, including when switching tools exits it.
    m_pdfGapEditModeConn = connect(viewport,
            &DocumentViewport::pdfGapEditModeChanged, this,
            [this](bool enabled) {
        if (m_toolbar) m_toolbar->setPdfGapEditChecked(enabled);
        if (m_pagePanelActionBar)
            m_pagePanelActionBar->setPdfGapEditChecked(enabled);
    });
    if (m_toolbar)
        m_toolbar->setPdfGapEditChecked(viewport->pdfGapEditMode());

    // v52: optional "revert to the previous tool after this eraser pass".
    // Only armed by the Pencil double-tap path; manual eraser selection keeps
    // normal continuous erasing.
    QPointer<DocumentViewport> eraseVp = viewport;
    connect(viewport, &DocumentViewport::eraserStrokeFinished, this, [this, eraseVp]() {
        QSettings settings("SpeedyNote", "App");
        const bool enabled = settings.value("eraser/autoRevertAfterDoubleTap", false).toBool();
        DocumentViewport* vp = eraseVp.data();
        if (!vp) return;
        ToolType target = ToolType::Pen;
        if (PencilTapLogic::applyEraserRevert(m_eraserRevertState, enabled,
                                              vp->currentTool(), target)) {
            vp->setCurrentTool(target);
        }
    });

    m_toolChangedConn = connect(viewport, &DocumentViewport::toolChanged, this, [this, viewport](ToolType tool) {
        // Update toolbar to show correct button selected
        if (m_toolbar) {
            m_toolbar->setCurrentTool(tool);
        }
        // Switching tools also leaves PDF blank-band editing mode.
        if (m_pagePanelActionBar && viewport == currentViewport()
            && !viewport->pdfGapEditMode()) {
            m_pagePanelActionBar->setPdfGapEditChecked(false);
        }
        
        // Update action bar container for tool context
        if (m_actionBarContainer) {
            m_actionBarContainer->onToolChanged(tool);
        }

        // MAC.7: re-evaluate object Z-order + affinity menu enable state.
        // Switching away from ObjectSelect must grey them; switching to
        // ObjectSelect must re-enable iff there's already a selection.
        //
        // MAC.7 review fix: gate on isActiveWindow() — the QActions are
        // app-global so a background window changing its tool would otherwise
        // overwrite the active window's state. The activation handler
        // re-syncs when focus returns.
        if (isActiveWindow()) updateObjectActionsEnabled();
    });
    
    // Phase D: Connect straight line mode sync (viewport → toolbar)
    // When straight line mode changes (e.g., auto-disabled when switching to Eraser/Lasso),
    // update the toolbar toggle button to match
    m_straightLineModeConn = connect(viewport, &DocumentViewport::straightLineModeChanged, 
                                     this, [this](bool enabled) {
        if (m_toolbar) {
            m_toolbar->setStraightLineMode(enabled);
        }
    });
    
    // Also sync the current straight line mode to the toolbar
    if (m_toolbar) {
        m_toolbar->setStraightLineMode(viewport->straightLineMode());
    }
    
    // Phase D: Connect auto-highlight style sync (viewport → subtoolbar)
    // When Ctrl+H or a tab switch changes the style, update the dropdown to match.
    m_autoHighlightConn = connect(viewport, &DocumentViewport::autoHighlightStyleChanged,
                                  this, [this](DocumentViewport::HighlightStyle style) {
        if (m_toolbar->highlighterSubToolbar()) {
            m_toolbar->highlighterSubToolbar()->setAutoHighlightStyle(
                static_cast<HighlighterSubToolbar::HighlightStyle>(style));
        }
    });

    // Connect select-vs-highlight sync (viewport -> subtoolbar)
    m_highlightOnReleaseConn = connect(viewport, &DocumentViewport::highlightOnReleaseChanged,
                                       this, [this](bool enabled) {
        if (m_toolbar && m_toolbar->highlighterSubToolbar()) {
            m_toolbar->highlighterSubToolbar()->setHighlightOnRelease(enabled);
        }
    });

    // Connect highlighter-mode (PDF/OCR) sync (viewport -> subtoolbar)
    m_highlighterModeConn = connect(viewport, &DocumentViewport::highlighterModeChanged,
                                    this, [this](DocumentViewport::HighlighterMode mode) {
        if (m_toolbar && m_toolbar->highlighterSubToolbar()) {
            auto src = (mode == DocumentViewport::HighlighterMode::Ocr)
                           ? HighlighterSubToolbar::SelectionSource::Ocr
                           : HighlighterSubToolbar::SelectionSource::Pdf;
            m_toolbar->highlighterSubToolbar()->setSelectionSourceState(src);
        }
    });

    // Seed the viewport from the subtoolbar rather than the other way round.
    // These three are global tool settings backed by QSettings, like the
    // highlighter colour: pushing viewport -> subtoolbar here is what used to
    // overwrite the persisted values with a fresh viewport's defaults. Both
    // this and applyAllSubToolbarValuesToViewport() now push the same way, so
    // it no longer matters which of the two signal handlers runs first.
    applyHighlighterSettingsToViewport(viewport);

    // Keep the three object toolbar buttons and action-bar mode toggle in sync
    // with per-viewport state (including changes made through shortcuts).
    m_insertModeConn = connect(viewport, &DocumentViewport::objectInsertModeChanged,
                               this, [this](DocumentViewport::ObjectInsertMode mode) {
        if (m_toolbar) m_toolbar->setObjectInsertMode(mode);
        if (isActiveWindow()) syncObjectModeCheckActions();
    });
    
    m_actionModeConn = connect(viewport, &DocumentViewport::objectActionModeChanged,
                               this, [this](DocumentViewport::ObjectActionMode mode) {
        if (m_objectSelectActionBar)
            m_objectSelectActionBar->setActionModeState(mode);
        if (isActiveWindow()) syncObjectModeCheckActions();
    });
    
    if (m_toolbar) {
        m_toolbar->setObjectInsertMode(viewport->objectInsertMode());
        m_toolbar->setCurrentTool(viewport->currentTool());
    }
    if (m_objectSelectActionBar)
        m_objectSelectActionBar->setActionModeState(viewport->objectActionMode());
    if (isActiveWindow())
        syncObjectModeCheckActions();
    
    m_selectionChangedConn = connect(viewport, &DocumentViewport::objectSelectionChanged,
                                     this, [this]() {
        // MAC.7: re-evaluate object Z-order + affinity menu enable state.
        // MAC.7 review fix: gate on isActiveWindow() so background-window
        // selection changes don't pollute the active window's QAction states.
        if (isActiveWindow()) updateObjectActionsEnabled();
    });
    
    // MAC.7: initial sync for the new viewport's selection / tool state.
    // MAC.7 review fix: same isActiveWindow gate as the signal handlers above.
    if (isActiveWindow()) updateObjectActionsEnabled();
    
    // =========================================================================
    // Action Bar: Connect selection state signals to ActionBarContainer
    // =========================================================================
    
    // Lasso selection changed (shows/hides LassoActionBar)
    m_lassoSelectionConn = connect(viewport, &DocumentViewport::lassoSelectionChanged,
                                   m_actionBarContainer, &ActionBarContainer::onLassoSelectionChanged);

    // Sync the recolor swatch on the LassoActionBar to the current pen color
    // every time a fresh selection appears, so the "default" target color
    // tracks what the user is currently drawing with. Tracked in
    // m_lassoSwatchSyncConn so disconnectViewportSignals() can drop it
    // (otherwise we'd accumulate one duplicate per viewport switch and
    // stale viewports would keep stomping the swatch).
    m_lassoSwatchSyncConn = connect(viewport, &DocumentViewport::lassoSelectionChanged,
            this, [this](bool hasSelection) {
        if (hasSelection && m_lassoActionBar && m_toolbar
            && m_toolbar->penSubToolbar()) {
            m_lassoActionBar->setOverrideColor(
                m_toolbar->penSubToolbar()->currentColor());
        }
    });
    
    // Object selection changed (shows/hides ObjectSelectActionBar)
    // Note: objectSelectionChanged has no bool parameter, so we wrap it
    m_objectSelectionForActionBarConn = connect(viewport, &DocumentViewport::objectSelectionChanged,
                                                this, [this, viewport]() {
        // Update image-specific state BEFORE notifying the container,
        // so button visibility is correct when the container computes its size.
        if (m_objectSelectActionBar) {
            const auto& sel = viewport->selectedObjects();
            if (!sel.isEmpty() && sel.size() == 1 && sel.first()->type() == "image") {
                auto* img = dynamic_cast<ImageObject*>(sel.first());
                m_objectSelectActionBar->updateImageSelection(true, img ? img->maintainAspectRatio : true);
            } else {
                m_objectSelectActionBar->updateImageSelection(false, false);
            }
            if (!sel.isEmpty() && sel.size() == 1 && sel.first()->type() == QStringLiteral("ocr_text")) {
                auto* ocr = dynamic_cast<OcrTextObject*>(sel.first());
                m_objectSelectActionBar->updateOcrLockSelection(true, ocr ? ocr->ocrLocked : false);
            } else {
                m_objectSelectActionBar->updateOcrLockSelection(false, false);
            }
            m_objectSelectActionBar->updateLinkSelection(
                sel.size() == 1 && sel.first()->type() == QLatin1String("link"));
        }
        if (m_actionBarContainer) {
            bool hasSelection = !viewport->selectedObjects().isEmpty();
            m_actionBarContainer->onObjectSelectionChanged(hasSelection);
        }
    });
    
    // Text selection changed (brings up ObjectSelectActionBar with just Copy)
    m_textSelectionConn = connect(viewport, &DocumentViewport::textSelectionChanged,
                                  m_actionBarContainer, &ActionBarContainer::onTextSelectionChanged);
    
    // Stroke clipboard changed (shows/hides Paste button in LassoActionBar)
    m_strokeClipboardConn = connect(viewport, &DocumentViewport::strokeClipboardChanged,
                                    m_actionBarContainer, &ActionBarContainer::onStrokeClipboardChanged);
    
    // Object clipboard changed (shows/hides Paste button in ObjectSelectActionBar)
    m_objectClipboardConn = connect(viewport, &DocumentViewport::objectClipboardChanged,
                                    m_actionBarContainer, &ActionBarContainer::onObjectClipboardChanged);
    
    // Smart tool auto-switch: override inactive viewport's tool on copy/cut
    m_strokeClipboardOverrideConn = connect(viewport, &DocumentViewport::strokeClipboardChanged,
                                            this, [this](bool has) {
        if (has) applyToolOverrideForClipboard(ToolType::Lasso);
        else clearToolOverride(true);
    });
    m_objectClipboardOverrideConn = connect(viewport, &DocumentViewport::objectClipboardChanged,
                                            this, [this](bool has) {
        if (has) applyToolOverrideForClipboard(ToolType::ObjectSelect);
        else clearToolOverride(true);
    });

    m_ocrConvertConn = connect(viewport, &DocumentViewport::convertOcrTextRequested,
                               this, &MainWindow::convertOcrTextToTextBox);
    m_textBoxLayoutConn = connect(
        viewport, &DocumentViewport::textBoxLayoutCommitted,
        this, [this, viewport]() {
            if (m_searchEngine) {
                m_searchEngine->cancelAndWait();
                m_searchEngine->clearCache();
            }
            if (m_searchScanDebounce) m_searchScanDebounce->stop();
            if (m_searchMarkerRefresh) m_searchMarkerRefresh->stop();
            m_searchResultsByPage.clear();
            m_searchTotalMatches = 0;
            if (m_searchState) m_searchState->resetMatch();
            if (viewport) viewport->clearSearchMatches();
            if (m_splitViewManager)
                m_splitViewManager->clearScrollBarSearchMarkers(viewport);
        });

    // Sync initial action bar state from viewport
    // CR-AB-2 FIX: Sync ALL context states to prevent stale state from previous tab
    if (m_actionBarContainer) {
        // Trigger tool change to evaluate initial visibility
        m_actionBarContainer->onToolChanged(viewport->currentTool());
        
        // Sync all selection/clipboard states
        m_actionBarContainer->onLassoSelectionChanged(viewport->hasLassoSelection());

        // Sync image/OCR-specific state before object selection so button count is correct
        if (m_objectSelectActionBar) {
            const auto& sel = viewport->selectedObjects();
            if (!sel.isEmpty() && sel.size() == 1 && sel.first()->type() == "image") {
                auto* img = dynamic_cast<ImageObject*>(sel.first());
                m_objectSelectActionBar->updateImageSelection(true, img ? img->maintainAspectRatio : true);
            } else {
                m_objectSelectActionBar->updateImageSelection(false, false);
            }
            if (!sel.isEmpty() && sel.size() == 1 && sel.first()->type() == QStringLiteral("ocr_text")) {
                auto* ocr = dynamic_cast<OcrTextObject*>(sel.first());
                m_objectSelectActionBar->updateOcrLockSelection(true, ocr ? ocr->ocrLocked : false);
            } else {
                m_objectSelectActionBar->updateOcrLockSelection(false, false);
            }
            m_objectSelectActionBar->updateLinkSelection(
                sel.size() == 1 && sel.first()->type() == QLatin1String("link"));
        }
        m_actionBarContainer->onObjectSelectionChanged(viewport->hasSelectedObjects());
        m_actionBarContainer->onTextSelectionChanged(viewport->hasTextSelection());
        m_actionBarContainer->onStrokeClipboardChanged(viewport->hasStrokesInClipboard());
        m_actionBarContainer->onObjectClipboardChanged(viewport->hasObjectsInClipboard());
    }
    
    // =========================================================================
    // Phase E.2: Connect page change to OutlinePanel for section highlighting
    // =========================================================================
    
    if (m_leftSidebar) {
        OutlinePanel* outlinePanel = m_leftSidebar->outlinePanel();
        if (outlinePanel) {
            // Connect viewport's currentPageChanged to outline highlighting.
            // OUT1: resolve the page's owning source + ORIGINAL page and highlight
            // scoped to that source (multi-source aware, no primary PDF required).
            m_outlinePageConn = connect(viewport, &DocumentViewport::currentPageChanged,
                                        this, [outlinePanel, viewport]() {
                Document* doc = viewport->document();
                if (!doc) return;
                
                int notebookPage = viewport->currentPageIndex();
                // OUT1: resolve the page's own source + ORIGINAL page so highlight
                // scopes to the right source (works without a primary PDF).
                QString srcId;
                int origPage = -1;
                if (doc->pdfBindingForNotebookPage(notebookPage, srcId, origPage)) {
                    outlinePanel->highlightPage(srcId, origPage);
                }
                // For inserted blank pages, keep the previous highlight.
            });
            
            // Sync current page state immediately
            Document* doc = viewport->document();
            if (doc) {
                QString srcId;
                int origPage = -1;
                if (doc->pdfBindingForNotebookPage(viewport->currentPageIndex(), srcId, origPage)) {
                    outlinePanel->highlightPage(srcId, origPage);
                }
            }
        }
    }
    
    // =========================================================================
    // Page Panel: Task 5.2: Connect viewport ↔ PagePanel
    // =========================================================================
    
    if (m_pagePanel) {
        // Connect viewport's currentPageChanged to PagePanel
        m_pagePanelPageConn = connect(viewport, &DocumentViewport::currentPageChanged,
                                      m_pagePanel, &PagePanel::onCurrentPageChanged);
        
        // Connect documentModified to invalidate current page's thumbnail
        // This ensures thumbnails update when user draws/erases/pastes
        m_pagePanelContentConn = connect(viewport, &DocumentViewport::documentModified,
                                         this, [this, viewport]() {
            if (m_pagePanel && viewport && !viewport->hasSelectedObjects()) {
                m_pagePanel->invalidateThumbnail(viewport->currentPageIndex());
            }
        });

        m_pagePanelPageModConn = connect(viewport, &DocumentViewport::pageModified,
                                         m_pagePanel, &PagePanel::invalidateThumbnail);
        
        // Sync current page state immediately
        m_pagePanel->onCurrentPageChanged(viewport->currentPageIndex());
    }
    
    // =========================================================================
    // BUG FIX: Connect documentModified to mark document and tab as modified
    // This was missing, causing the save prompt to never show when closing tabs
    // =========================================================================
    if (viewport && m_splitViewManager) {
        m_documentModifiedConn = connect(viewport, &DocumentViewport::documentModified,
                                          this, [this, viewport]() {
            if (!viewport || !m_splitViewManager) return;
            
            Document* doc = viewport->document();
            if (doc) {
                doc->markModified();
                
                // Find which TabManager owns this viewport and mark tab modified
                m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
                    for (int i = 0; i < tm->tabCount(); ++i) {
                        if (tm->viewportAt(i) == viewport) {
                            tm->markTabModified(i, true);
                            return;
                        }
                    }
                });
            }
        });
    }
    
    // Plan A2: React to undo/redo of a page delete (page structure changed).
    // Refresh the page panel, navigate to the focused page, and mark modified.
    m_pageStructureUndoConn = connect(viewport, &DocumentViewport::pageStructureChangedByUndo,
                                      this, [this, viewport](int focusPageIndex) {
        if (!viewport) return;
        Document* doc = viewport->document();
        if (!doc) return;

        viewport->notifyDocumentStructureChanged();

        int newPage = qBound(0, focusPageIndex, doc->pageCount() - 1);
        viewport->scrollToPage(newPage);

        // Refresh page panel + action bar.
        notifyPageStructureChanged(doc, newPage);

        // OUT1: undo/redo of a cross-document import can add/remove a PDF source,
        // so rebuild the outline (source roots appear/disappear) when this doc owns
        // the panel; a plain delete/reorder only needs cheap re-greying.
        if (currentViewport() && currentViewport()->document() == doc) {
            updateOutlinePanelForDocument(doc);
        } else {
            refreshOutlineAvailability(doc);
        }
        updatePdfSourceUi(viewport);
        if (currentViewport() != viewport) {
            updatePdfSourceUi(currentViewport());
        }

        // Mark the owning tab modified.
        if (m_splitViewManager) {
            m_splitViewManager->forEachTabManager([&](TabManager* tm, SplitViewManager::Pane) {
                for (int i = 0; i < tm->tabCount(); ++i) {
                    if (tm->viewportAt(i) == viewport) {
                        tm->markTabModified(i, true);
                        return;
                    }
                }
            });
        }
    });

    // Page Panel: Task 5.3: Sync PagePanelActionBar with viewport
    if (m_pagePanelActionBar) {
        // Connect viewport's currentPageChanged to PagePanelActionBar (tracked connection)
        m_pagePanelActionBarConn = connect(viewport, &DocumentViewport::currentPageChanged,
                this, [this](int pageIndex) {
            if (m_pagePanelActionBar) {
                m_pagePanelActionBar->setCurrentPage(pageIndex);
            }
        });
        
        // Sync current state immediately
        if (Document* doc = viewport->document()) {
            m_pagePanelActionBar->setPageCount(doc->pageCount());
            m_pagePanelActionBar->setCurrentPage(viewport->currentPageIndex());
            m_pagePanelActionBar->setAutoLayoutEnabled(viewport->autoLayoutEnabled());
        }
        m_pagePanelActionBar->setPdfGapEditChecked(viewport->pdfGapEditMode());
    }
    
    // Phase M.3 / M.8: Refresh markdown notes sidebar when page changes
    if (markdownNotesSidebar) {
        Document* doc = viewport->document();
        markdownNotesSidebar->setEdgelessMode(doc && doc->isEdgeless());

        if (doc && !doc->isEdgeless()) {
            markdownNotesSidebar->setCurrentPageInfo(viewport->currentPageIndex(),
                                                     doc->pageCount());
        }

        // Page change no longer reloads the outline (loading is O(#links), and
        // the outline is document-wide); it just moves the L1 highlight.
        m_markdownNotesPageConn = connect(viewport, &DocumentViewport::currentPageChanged,
                this, [this](int pageIndex) {
            if (!markdownNotesSidebar) return;
            DocumentViewport* vp = currentViewport();
            if (vp && vp->document() && !vp->document()->isEdgeless()) {
                markdownNotesSidebar->setCurrentPageInfo(pageIndex,
                                                         vp->document()->pageCount());
                markdownNotesSidebar->highlightPage(pageIndex);
            }
        });

        if (markdownNotesSidebar->isVisible()) {
            refreshNotesOutline();
        }

        // Phase M.5 / M.8: open-note request — expand chain + inflate editor.
        m_markdownNoteOpenConn = connect(viewport, &DocumentViewport::requestOpenMarkdownNote,
                this, [this](const QString& noteId, const QString& linkObjectId) {
            if (!markdownNotesSidebar) return;
            if (!markdownNotesSidebar->isVisible()) {
                toggleMarkdownNotesSidebar();  // also triggers refreshNotesOutline
            } else {
                refreshNotesOutline();
            }
            markdownNotesSidebar->openNoteById(linkObjectId, noteId);
        });
        
        m_userWarningConn = connect(viewport, &DocumentViewport::userWarning,
                this, [this](const QString& message) {
            QMessageBox::warning(this, tr("Warning"), message);
        });

        // M.7.3: Handle linkObjectListMayHaveChanged signal (objects add/remove, tile eviction)
        m_linkObjectListConn = connect(viewport, &DocumentViewport::linkObjectListMayHaveChanged,
                this, [this]() {
            if (markdownNotesSidebar && markdownNotesSidebar->isVisible()) {
                refreshNotesOutline();
            }
            // SB2: link add/remove/move/undo/redo changes the scroll-bar markers.
            updateActiveScrollBarMap();
        });

        // Only one LinkObject's description/color changed, so patch that row in
        // place rather than rebuilding the tree, which would collapse expanded
        // subtrees and drop focus.
        m_linkAppearanceConn = connect(viewport, &DocumentViewport::linkObjectAppearanceChanged,
                this, [this](const QString& linkObjectId, const QString& description,
                             const QColor& color) {
            if (markdownNotesSidebar && markdownNotesSidebar->isVisible()) {
                markdownNotesSidebar->updateLinkObject(linkObjectId, description, color);
            }
            // SB2: the marker's colour and tooltip come from the LinkObject.
            updateActiveScrollBarMap();
        });

        // SB2: filling or clearing a slot can cross the "has content" threshold
        // the marker filter uses, so the bar has to be repainted here too. The
        // notes sidebar is deliberately not touched: a slot edit does not change
        // the set of annotations, and rebuilding that tree would collapse its
        // expanded subtrees.
        m_linkSlotsConn = connect(viewport, &DocumentViewport::linkSlotsChanged,
                this, [this]() { updateActiveScrollBarMap(); });

        // OCR: Restart debounce timer when strokes change
        m_strokesChangedConn = connect(viewport, &DocumentViewport::strokesChanged, this, [this]() {
            if (m_autoOcrEnabled && m_ocrDebounceTimer)
                m_ocrDebounceTimer->start();
        });

        // OCR: Seed the three document-backed toggles from the new document.
        // The document is authoritative for all three (they round-trip through
        // the notebook JSON), so this pushes doc -> toolbar, never the reverse.
        if (Document* doc = viewport->document()) {
            OcrSubToolbar* ocrST = m_toolbar->ocrSubToolbar();
            ocrST->blockSignals(true);
            ocrST->setAutoOcrChecked(doc->ocrAutoRecognize);
            ocrST->setShowTextChecked(doc->ocrTextVisible());
            ocrST->setSnapToGridChecked(doc->ocrSnapToBackground);
            ocrST->blockSignals(false);

            // The debounce flag is otherwise only written when the user clicks
            // the button, so without this it would keep the previous document's
            // value while the button shows this one's.
            m_autoOcrEnabled = doc->ocrAutoRecognize;
            if (!m_autoOcrEnabled && m_ocrDebounceTimer)
                m_ocrDebounceTimer->stop();

            setOcrTextVisibility(doc->ocrTextVisible());
        }

        // Confidence stays a session preference with no document field.
        setOcrConfidenceVisibility(m_toolbar->ocrSubToolbar()->isConfidenceEnabled());

        // MAC.6: Re-sync the 3 checkable OCR menu QActions from the toolbar.
        // Both the restoreTabState path (Toolbar::onTabChanged ->
        // OcrSubToolbar::restoreTabState) and the setSnapToGridChecked block
        // above use blockSignals(true), so the user-driven sync edges set up
        // in the ocrST connect block of setupConnections() never fire on a
        // tab switch. Without this re-sync the menu checkmarks would stay
        // pinned to whatever the previously-active tab's state was.
        //
        // MAC.6 review fix: gate on isActiveWindow() so a background window's
        // tab switch (e.g. from a programmatic open) doesn't overwrite the
        // active window's QAction checked state. The activation handler in
        // changeEvent re-seeds when focus returns.
        if (isActiveWindow()) {
            syncOcrCheckActions();
            syncObjectModeCheckActions();
        }

        // OCR: Sync language for the new document
        if (m_ocrWorker) {
            Document* doc = viewport->document();
            QMetaObject::invokeMethod(m_ocrWorker, "setLanguage", Qt::QueuedConnection,
                Q_ARG(QString, resolveOcrLanguage(doc)));
        }
    }
    
    m_pdfBannerReserveConn = connect(viewport, &DocumentViewport::topBannerReserveChanged,
            this, &MainWindow::updatePdfSearchBarPosition);
    updatePdfSourceUi(viewport);

    // Unconditionally, because the reserve can change without any viewport
    // emitting: arriving at a clean document from a warned one leaves this
    // viewport's own state untouched, so nothing above would fire and the
    // search bar would stay pushed down by the banner that is no longer there.
    updatePdfSearchBarPosition();
}

void MainWindow::applySubToolbarValuesToViewport(ToolType tool)
{
    // Phase D: Apply subtoolbar's current preset values to the viewport (via signals)
    // This is used when the current tool changes and we want to emit signals
    // For new viewports, use applyAllSubToolbarValuesToViewport() instead
    
    switch (tool) {
        case ToolType::Pen:
            if (m_toolbar->penSubToolbar()) {
                m_toolbar->penSubToolbar()->emitCurrentValues();
            }
            break;
        case ToolType::Marker:
            if (m_toolbar->markerSubToolbar()) {
                m_toolbar->markerSubToolbar()->emitCurrentValues();
            }
            break;
        case ToolType::Highlighter:
            if (m_toolbar->highlighterSubToolbar()) {
                m_toolbar->highlighterSubToolbar()->emitCurrentValues();
            }
            break;
        default:
            // Other tools don't have color/thickness presets
            break;
    }
}

void MainWindow::applyHighlighterSettingsToViewport(DocumentViewport* viewport)
{
    auto* highlighterST = m_toolbar ? m_toolbar->highlighterSubToolbar() : nullptr;
    if (!viewport || !highlighterST) {
        return;
    }

    // Colour, style, select-vs-highlight and PDF/OCR source are global tool
    // settings backed by QSettings, so the subtoolbar is the source and the
    // viewport is the sink. Everything except the colour used to be pushed the
    // other way, which meant the persisted values were loaded into the
    // subtoolbar and then immediately overwritten by a fresh viewport's
    // hardcoded defaults: the Highlighter came up in select-only PDF mode after
    // every restart no matter what the user had chosen.
    viewport->setHighlighterColor(highlighterST->currentColor());
    viewport->setAutoHighlightStyle(
        static_cast<DocumentViewport::HighlightStyle>(
            highlighterST->currentAutoHighlightStyle()));
    viewport->setHighlightOnRelease(highlighterST->highlightOnRelease());
    viewport->setHighlighterMode(
        highlighterST->currentSelectionSource()
                == HighlighterSubToolbar::SelectionSource::Ocr
            ? DocumentViewport::HighlighterMode::Ocr
            : DocumentViewport::HighlighterMode::Pdf);
}

void MainWindow::applyAllSubToolbarValuesToViewport(DocumentViewport* viewport)
{
    // Phase D: Apply ALL subtoolbar preset values DIRECTLY to a specific viewport
    // This is called when a new tab is created or when switching tabs
    // It bypasses signals and applies values directly to avoid timing issues
    
    if (!viewport) {
        return;
    }
    
    // Apply pen settings
    if (m_toolbar->penSubToolbar()) {
        viewport->setPenColor(m_toolbar->penSubToolbar()->currentColor());
        viewport->setPenThickness(m_toolbar->penSubToolbar()->currentThickness());
        viewport->setPenMinStrokeWidth(m_toolbar->penSubToolbar()->currentMinStrokeWidth());
    }
    
    // Apply marker settings
    if (m_toolbar->markerSubToolbar()) {
        viewport->setMarkerColor(m_toolbar->markerSubToolbar()->currentColor());
        viewport->setMarkerThickness(m_toolbar->markerSubToolbar()->currentThickness());
    }
    
    // Apply highlighter settings (uses separate m_highlighterColor in viewport)
    // Note: Highlighter and Marker share the same color PRESETS (QSettings),
    // but the Highlighter tool uses a separate color variable in DocumentViewport
    applyHighlighterSettingsToViewport(viewport);
    
    // Apply eraser size and mode
    if (m_toolbar->eraserSubToolbar()) {
        viewport->setEraserSize(m_toolbar->eraserSubToolbar()->currentSize());
        viewport->setEraserMode(
            static_cast<DocumentViewport::EraserMode>(
                m_toolbar->eraserSubToolbar()->currentModeIndex()));
    }
    
    // Apply lasso selection mode (viewport constructor already seeds from
    // QSettings; this keeps the bar and viewport consistent if they diverge).
    if (m_toolbar->lassoSubToolbar()) {
        viewport->setLassoMode(
            static_cast<DocumentViewport::LassoMode>(
                m_toolbar->lassoSubToolbar()->currentModeIndex()));
    }
}

void MainWindow::centerViewportContent(int tabIndex) {
    // Phase 3.3: One-time horizontal centering for new tabs
    // Sets initial pan X to a negative value so content appears centered
    // when it's narrower than the viewport.
    //
    // This is called ONCE when a tab is created. User can then pan freely.
    // The DocumentViewport debug overlay will show negative pan X values.
    
    if (!tabManager()) return;
    
    DocumentViewport* viewport = tabManager()->viewportAt(tabIndex);
    if (!viewport) return;
    
    // Get content and viewport dimensions in document units
    QSizeF contentSize = viewport->totalContentSize();
    qreal zoomLevel = viewport->zoomLevel();
    
    // Guard against zero zoom
    if (zoomLevel <= 0) zoomLevel = 1.0;
    
    qreal viewportWidth = viewport->width() / zoomLevel;
    
    // Only center if content is narrower than viewport
    if (contentSize.width() < viewportWidth) {
        // Calculate the offset needed to center content
        // Negative pan X shifts content to the right (toward center)
        qreal centeringOffset = (viewportWidth - contentSize.width()) / 2.0;
        
        // Set initial pan with negative X to center horizontally
        QPointF currentPan = viewport->panOffset();
        viewport->setPanOffset(QPointF(-centeringOffset, currentPan.y()));
        /*
        qDebug() << "centerViewportContent: tabIndex=" << tabIndex
                 << "contentWidth=" << contentSize.width()
                 << "viewportWidth=" << viewportWidth
                 << "centeringOffset=" << centeringOffset
                 << "newPanX=" << -centeringOffset;
        */
    }
}

