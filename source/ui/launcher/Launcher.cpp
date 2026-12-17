#include "Launcher.h"
#include "../../compat/qt_compat.h"
#include "LauncherNavButton.h"
#include "TimelineModel.h"
#include "TimelineDelegate.h"
#include "TimelineListView.h"
#include "../MenuPopup.h"
#include "NotebookCardDelegate.h"
#include "StarredView.h"
#include "SearchView.h"
#include "FloatingActionButton.h"
#include "FolderPickerDialog.h"
#include "../dialogs/PdfLibraryDialog.h"
#include "../ThemeColors.h"
#include "../dialogs/BatchExportDialog.h"
#include "../dialogs/ExportResultsDialog.h"
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
#include "../dialogs/BatchImportDialog.h"
#endif
#include "../widgets/ExportProgressWidget.h"
#include "../sync/WebDavSettingsDialog.h"
#include "../../sync/WebDavSyncManager.h"
#include "../../MainWindow.h"
#include "../../core/NotebookLibrary.h"
#include "../../core/SandboxPdfOwnership.h"
#include "../../core/Document.h"
#include "../../batch/ExportQueueManager.h"
#include "../../android/AndroidShareHelper.h"
#include "../../platform/DocumentsDirectory.h"
#include "../../platform/SystemNotification.h"
#include "../../harmony/HarmonyWindowSwitch.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QShowEvent>
#include <QGraphicsOpacityEffect>
#include <QFile>
#include <QFileDialog>
#include <QApplication>
#include <QScrollBar>
#include <QTime>
#include <QCloseEvent>
#include <QMenu>
#include <QMessageBox>
#include <QInputDialog>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QCursor>
#include <QProcess>
#include <QDesktopServices>
#include <QUrl>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QJsonParseError>
#include <QSettings>
#include <QStandardPaths>
#include <QEventLoop>
#include <QTimer>
#include <QWindow>  // For windowHandle()->setWindowState() in transitions
// QDropEvent/QMimeData are used by the folder-tree drop handler on every
// platform (a card can be dropped on the tree on a tablet too), so they must
// not sit inside the desktop-only block: the mobile Qt headers only forward
// declare them and the build fails with "incomplete type".
#include <QDropEvent>
#include <QMimeData>
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#endif

#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QCoreApplication>
#include <jni.h>
#elif defined(Q_OS_IOS)
#include "ios/IOSShareHelper.h"
#include "ios/SnbxPickerIOS.h"
#include "ios/IOSPlatformHelper.h"
#endif

// ============================================================================
// Android Package Picker (JNI Integration)
// ============================================================================
#ifdef Q_OS_ANDROID

namespace {
    // Static variables for async package picker result
    static QStringList s_pickedPackagePaths;  // Supports multi-file selection
    static bool s_packagePickerCancelled = false;
    static QEventLoop* s_packagePickerLoop = nullptr;
}

// JNI callback: Called from Java when a single package file is picked and copied
extern "C" JNIEXPORT void JNICALL
Java_org_speedynote_app_ImportHelper_onPackageFilePicked(JNIEnv *env, jclass /*clazz*/, jstring localPath)
{
    const char* pathChars = env->GetStringUTFChars(localPath, nullptr);
    s_pickedPackagePaths.clear();
    s_pickedPackagePaths.append(QString::fromUtf8(pathChars));
    env->ReleaseStringUTFChars(localPath, pathChars);
    
    s_packagePickerCancelled = false;
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "JNI callback: Package picked -" << s_pickedPackagePaths;
#endif
    
    if (s_packagePickerLoop) {
        s_packagePickerLoop->quit();
    }
}

// JNI callback: Called from Java when multiple package files are picked and copied
extern "C" JNIEXPORT void JNICALL
Java_org_speedynote_app_ImportHelper_onPackageFilesPicked(JNIEnv *env, jclass /*clazz*/, jobjectArray localPaths)
{
    s_pickedPackagePaths.clear();
    
    int count = env->GetArrayLength(localPaths);
    for (int i = 0; i < count; i++) {
        jstring jPath = (jstring)env->GetObjectArrayElement(localPaths, i);
        const char* pathChars = env->GetStringUTFChars(jPath, nullptr);
        s_pickedPackagePaths.append(QString::fromUtf8(pathChars));
        env->ReleaseStringUTFChars(jPath, pathChars);
        env->DeleteLocalRef(jPath);
    }
    
    s_packagePickerCancelled = false;
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "JNI callback: Multiple packages picked -" << s_pickedPackagePaths.size() << "files";
#endif
    
    if (s_packagePickerLoop) {
        s_packagePickerLoop->quit();
    }
}

// JNI callback: Called from Java when package picking is cancelled or fails
extern "C" JNIEXPORT void JNICALL
Java_org_speedynote_app_ImportHelper_onPackagePickCancelled(JNIEnv * /*env*/, jclass /*clazz*/)
{
    s_pickedPackagePaths.clear();
    s_packagePickerCancelled = true;
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "JNI callback: Package pick cancelled";
#endif
    
    if (s_packagePickerLoop) {
        s_packagePickerLoop->quit();
    }
}

// Helper function to pick .snbx package file(s) on Android via SAF
// Supports multi-file selection (Phase 3: Batch Import)
static QStringList pickSnbxFilesAndroid()
{
    // Reset state
    s_pickedPackagePaths.clear();
    s_packagePickerCancelled = false;
    
    // Get the destination directory for imported packages
    QString destDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/imports";
    QDir().mkpath(destDir);
    
    // Clean up any leftover files from previous failed/interrupted imports
    // This prevents disk space leaks from accumulated import failures
    QDir importsDir(destDir);
    for (const QString& entry : importsDir.entryList(QDir::Files | QDir::NoDotAndDotDot)) {
        QString filePath = importsDir.absoluteFilePath(entry);
        QFile::remove(filePath);
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pickSnbxFilesAndroid: Cleaned up old import:" << filePath;
#endif
    }
    
    // Get the Activity
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        qWarning() << "pickSnbxFilesAndroid: Failed to get Android context";
        return QStringList();
    }
    
    // Call ImportHelper.pickPackageFile(activity, destDir)
    // Java side now enables EXTRA_ALLOW_MULTIPLE for multi-file selection
    QJniObject::callStaticMethod<void>(
        "org/speedynote/app/ImportHelper",
        "pickPackageFile",
        "(Landroid/app/Activity;Ljava/lang/String;)V",
        activity.object<jobject>(),
        QJniObject::fromString(destDir).object<jstring>()
    );
    
    // Wait for the result (file picker is async)
    QEventLoop loop;
    s_packagePickerLoop = &loop;
    loop.exec();
    s_packagePickerLoop = nullptr;
    
    if (s_packagePickerCancelled || s_pickedPackagePaths.isEmpty()) {
        return QStringList();
    }
    
    return s_pickedPackagePaths;
}

#endif // Q_OS_ANDROID

Launcher::Launcher(QWidget* parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("SpeedyNote"));
    // Minimum size: 640x480 allows compact sidebar (60px) + content area (580px)
    // This supports screens as small as 1024x640 @ 125% DPI (= 820x512 logical)
    // with room for window chrome and taskbar
    setMinimumSize(560, 480);
    setWindowIcon(QIcon(":/resources/icons/mainicon.svg"));
    
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    // Enable drag-drop for desktop notebook import (Step 3.10)
    setAcceptDrops(true);
#endif
    
    setupUi();
    applyStyle();
}

Launcher::~Launcher()
{
}

void Launcher::setupUi()
{
    m_centralWidget = new QWidget(this);
    setCentralWidget(m_centralWidget);
    
    // Main horizontal layout: Navigation sidebar | Content area
    auto* mainLayout = new QHBoxLayout(m_centralWidget);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);
    
    // Navigation sidebar
    setupNavigation();
    mainLayout->addWidget(m_navSidebar);
    
    // Content area with content stack
    auto* contentArea = new QWidget(this);
    auto* contentLayout = new QVBoxLayout(contentArea);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);
    
    // Content stack
    m_contentStack = new QStackedWidget(this);
    contentLayout->addWidget(m_contentStack);
    
    // Add views to stack
    m_timelineView = new QWidget(this);
    m_timelineView->setObjectName("TimelineView");
    m_starredView = new StarredView(this);
    m_starredView->setObjectName("StarredViewWidget");
    m_searchView = new SearchView(this);
    m_searchView->setObjectName("SearchViewWidget");
    
    m_contentStack->addWidget(m_timelineView);
    m_contentStack->addWidget(m_starredView);
    m_contentStack->addWidget(m_searchView);
    
    mainLayout->addWidget(contentArea, 1); // Content area stretches
    
    // Setup view content (after views are created)
    setupTimeline();
    setupStarred();
    setupSearch();
    
    // FAB
    setupFAB();

    // WebDAV sync status wiring
    setupSyncUi();
    
    // Export progress widget (Phase 3)
    setupExportProgress();
    
    // Fade animation
    m_fadeAnimation = new QPropertyAnimation(this, "fadeOpacity", this);
    m_fadeAnimation->setDuration(200);
    
    // Set initial view
    switchToView(View::Timeline);
}

void Launcher::setupNavigation()
{
    m_navSidebar = new QWidget(this);
    m_navSidebar->setObjectName("LauncherNavSidebar");
    m_navSidebar->setFixedWidth(LauncherNavButton::EXPANDED_WIDTH + 16); // Button width + margins
    
    auto* navLayout = new QVBoxLayout(m_navSidebar);
    navLayout->setContentsMargins(8, 8, 8, 8);
    navLayout->setSpacing(8);
    
    // Return button (only visible if MainWindow exists)
    m_returnBtn = new LauncherNavButton(m_navSidebar);
    m_returnBtn->setIconName("left_arrow");  // TODO: Replace with actual icon name
    m_returnBtn->setText(tr("Return"));
    m_returnBtn->setCheckable(false);
    navLayout->addWidget(m_returnBtn);
    
    // Check if MainWindow exists and show/hide return button
    bool hasMainWindow = (MainWindow::findExistingMainWindow() != nullptr);
    m_returnBtn->setVisible(hasMainWindow);
    
    // Separator
    auto* separator = new QFrame(m_navSidebar);
    separator->setFrameShape(QFrame::HLine);
    separator->setObjectName("LauncherNavSeparator");
    separator->setFixedHeight(1);
    navLayout->addWidget(separator);
    
    // Timeline button
    m_timelineBtn = new LauncherNavButton(m_navSidebar);
    m_timelineBtn->setIconName("layer_uparrow");  // TODO: Replace with actual icon name
    m_timelineBtn->setText(tr("Timeline"));
    m_timelineBtn->setCheckable(true);
    navLayout->addWidget(m_timelineBtn);
    
    // Starred button
    m_starredBtn = new LauncherNavButton(m_navSidebar);
    m_starredBtn->setIconName("star");  // TODO: Replace with actual icon name
    m_starredBtn->setText(tr("Starred"));
    m_starredBtn->setCheckable(true);
    navLayout->addWidget(m_starredBtn);
    
    // Search button
    m_searchBtn = new LauncherNavButton(m_navSidebar);
    m_searchBtn->setIconName("zoom");  // Uses existing zoom icon
    m_searchBtn->setText(tr("Search"));
    m_searchBtn->setCheckable(true);
    navLayout->addWidget(m_searchBtn);
    
    // Spacer to push the sync controls to the bottom
    navLayout->addStretch();

    // Show/hide the folder pane. On a phone the pane squeezes the grid until
    // nothing is readable, and dragging a splitter handle is not discoverable.
    m_folderPaneBtn = new LauncherNavButton(m_navSidebar);
    m_folderPaneBtn->setIconName("layer_uparrow");
    m_folderPaneBtn->setText(tr("Folders"));
    // Not checkable: a permanently lit button reads as "already on" and gives
    // no clue that it toggles anything.
    m_folderPaneBtn->setCheckable(false);
    navLayout->addWidget(m_folderPaneBtn);
    connect(m_folderPaneBtn, &LauncherNavButton::clicked, this, [this]() {
        if (!m_folderTree || !m_timelineSplitter) {
            return;
        }
        const bool show = !m_folderTree->isVisible();
        m_folderTree->setVisible(show);
        m_timelineSplitter->setSizes(show ? QList<int>{180, qMax(240, width() - 200)}
                                          : QList<int>{0, width()});
    });

    // WebDAV sync controls
    m_syncBtn = new LauncherNavButton(m_navSidebar);
    m_syncBtn->setIconName("cloud");
    m_syncBtn->setText(tr("Sync"));
    m_syncBtn->setCheckable(false);
    navLayout->addWidget(m_syncBtn);

    m_cloudSettingsBtn = new LauncherNavButton(m_navSidebar);
    m_cloudSettingsBtn->setIconName("settings");
    m_cloudSettingsBtn->setText(tr("WebDAV"));
    m_cloudSettingsBtn->setCheckable(false);
    navLayout->addWidget(m_cloudSettingsBtn);

    m_syncStatusLabel = new QLabel(m_navSidebar);
    m_syncStatusLabel->setObjectName("LauncherSyncStatus");
    m_syncStatusLabel->setWordWrap(true);
    m_syncStatusLabel->setMaximumWidth(LauncherNavButton::EXPANDED_WIDTH);
    m_syncStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 10px;"));
    navLayout->addWidget(m_syncStatusLabel);
    
    // Connect navigation buttons
    connect(m_returnBtn, &LauncherNavButton::clicked, this, [this]() {
        // Find and show the existing MainWindow before hiding the Launcher
        MainWindow* mainWindow = MainWindow::findExistingMainWindow();
        if (mainWindow) {
            // hideWithAnimation() below dismisses this window with its own
            // fade-out, so switchTo() must not hide it.
            HarmonyWindowSwitch::switchTo(
                /*incoming*/mainWindow, /*outgoing*/this,
                HarmonyWindowSwitch::OutgoingPolicy::LeaveToCaller);
        }
        hideWithAnimation();
    });
    
    connect(m_timelineBtn, &LauncherNavButton::clicked, this, [this]() {
        switchToView(View::Timeline);
    });
    
    connect(m_starredBtn, &LauncherNavButton::clicked, this, [this]() {
        switchToView(View::Starred);
    });
    
    connect(m_searchBtn, &LauncherNavButton::clicked, this, [this]() {
        switchToView(View::Search);
    });

    connect(m_syncBtn, &LauncherNavButton::clicked, this, [this]() {
        auto* manager = Sync::WebDavSyncManager::instance();
        if (!manager->isEnabled() || !manager->isConfigured()) {
            openWebDavSettings();
            return;
        }
        manager->syncNow(Sync::Trigger::Manual);
    });

    connect(m_cloudSettingsBtn, &LauncherNavButton::clicked, this,
            &Launcher::openWebDavSettings);
}

// ============================================================================
// CompositeTimelineDelegate - Local delegate for timeline (headers + cards)
// ============================================================================

/**
 * @brief Composite delegate that handles both section headers and notebook cards.
 * 
 * Uses TimelineDelegate for section headers (Today, Yesterday, etc.) and
 * NotebookCardDelegate for notebook cards in a grid layout.
 * 
 * For section headers, returns a wide sizeHint so they span the full viewport
 * width, forcing them onto their own row in IconMode.
 */
namespace {

/// QTreeWidget's default drag carries its internal item-model MIME data, which
/// the library knows nothing about: Qt then performed an "internal move" that
/// inserted a copy of the row, so dragging folder A appeared to create a second
/// A. Advertising our own MIME type keeps a single source of truth (the
/// notebook library) and lets the Launcher's event filter do the move.
class FolderTree : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

    QStringList mimeTypes() const override
    {
        return {QStringLiteral("application/x-speedynote-folder")};
    }

    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override
    {
        auto* mime = new QMimeData;
        if (!items.isEmpty()) {
            mime->setData(QStringLiteral("application/x-speedynote-folder"),
                          items.first()->data(0, Qt::UserRole).toString().toUtf8());
        }
        return mime;
    }
};

}  // namespace

class CompositeTimelineDelegate : public QStyledItemDelegate {
public:
    CompositeTimelineDelegate(NotebookCardDelegate* cardDelegate,
                              TimelineDelegate* headerDelegate,
                              QListView* listView,
                              QObject* parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_cardDelegate(cardDelegate)
        , m_headerDelegate(headerDelegate)
        , m_listView(listView)
    {
    }
    
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        bool isHeader = index.data(TimelineModel::IsSectionHeaderRole).toBool();
        
        if (isHeader) {
            m_headerDelegate->paint(painter, option, index);
        } else {
            m_cardDelegate->paint(painter, option, index);
        }
    }
    
    QSize sizeHint(const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override
    {
        bool isHeader = index.data(TimelineModel::IsSectionHeaderRole).toBool();
        
        if (isHeader) {
            // Section headers should span the full viewport width
            // This forces them onto their own row in IconMode
            QSize baseSize = m_headerDelegate->sizeHint(option, index);
            int viewportWidth = m_listView ? m_listView->viewport()->width() : 600;
            // Subtract spacing to account for IconMode margins
            int headerWidth = qMax(viewportWidth - 24, baseSize.width());
            return QSize(headerWidth, baseSize.height());
        } else {
            return m_cardDelegate->sizeHint(option, index);
        }
    }
    
    void setDarkMode(bool dark)
    {
        m_cardDelegate->setDarkMode(dark);
        m_headerDelegate->setDarkMode(dark);
    }

private:
    NotebookCardDelegate* m_cardDelegate;
    TimelineDelegate* m_headerDelegate;
    QListView* m_listView;
};

void Launcher::setupTimeline()
{
    // Create layout for timeline view
    // One set of spacing values for every row in this view: mixed margins were
    // what made the toolbar and the breadcrumb look like different widgets.
    constexpr int kPageMargin = 16;
    constexpr int kRowSpacing = 8;
    constexpr int kRowGap = 8;

    // File-manager shape: a folder pane on the left that stays put, and the
    // contents of the selected folder on the right. Entering a folder used to
    // replace the whole view, which read like a page jump rather than a
    // hierarchy.
    auto* rootLayout = new QVBoxLayout(m_timelineView);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    m_timelineSplitter = new QSplitter(Qt::Horizontal, m_timelineView);
    m_folderTree = new FolderTree(m_timelineSplitter);
    m_folderTree->setHeaderHidden(true);
    m_folderTree->setRootIsDecorated(true);
    m_folderTree->setIndentation(14);
    m_folderTree->setUniformRowHeights(true);
    m_folderTree->setMinimumWidth(150);
    m_folderTree->setMaximumWidth(280);
    m_folderTree->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    m_folderTree->setColumnCount(2);
    m_folderTree->setColumnWidth(1, 40);
    m_folderTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_folderTree->setAcceptDrops(true);
    m_folderTree->setDragEnabled(true);
    m_folderTree->setDragDropMode(QAbstractItemView::DragDrop);
    m_folderTree->setDefaultDropAction(Qt::MoveAction);
    m_folderTree->installEventFilter(this);

    connect(m_folderTree, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem* item, int) {
        if (!item) {
            return;
        }
        setFolderFilter(item->data(0, Qt::UserRole).toString());
    });
    connect(m_folderTree, &QTreeWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) {
        showFolderTreeMenu(pos);
    });
    connect(NotebookLibrary::instance(), &NotebookLibrary::libraryChanged, this,
            [this]() { rebuildFolderTree(); });

    auto* content = new QWidget(m_timelineSplitter);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kPageMargin, kPageMargin, kPageMargin, kPageMargin);
    layout->setSpacing(kRowGap);
    m_timelineSplitter->setStretchFactor(0, 0);
    m_timelineSplitter->setStretchFactor(1, 1);
    m_timelineSplitter->setCollapsible(0, true);
    rootLayout->addWidget(m_timelineSplitter);
    
    // Setup select mode header (L-007) - initially hidden
    setupTimelineSelectModeHeader();
    layout->addWidget(m_timelineSelectModeHeader);
    m_timelineSelectModeHeader->setVisible(false);
    
    // Create model
    m_timelineModel = new TimelineModel(this);
    {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        const int key = settings.value(QStringLiteral("launcher/sort_key"),
                                       static_cast<int>(TimelineModel::SortKey::Date)).toInt();
        const bool descending =
            settings.value(QStringLiteral("launcher/sort_descending"), true).toBool();
        const auto sortKey = (key >= static_cast<int>(TimelineModel::SortKey::Date)
                              && key <= static_cast<int>(TimelineModel::SortKey::Type))
            ? static_cast<TimelineModel::SortKey>(key)
            : TimelineModel::SortKey::Date;
        m_timelineModel->setSortKey(sortKey, descending);
    }
    
    // Create delegates
    auto* cardDelegate = new NotebookCardDelegate(this);
    m_cardDelegate = cardDelegate;
    m_timelineDelegate = new TimelineDelegate(this);  // Used for section headers only
    
    // CR-P.1: Connect thumbnailUpdated to invalidate card delegate's cache
    connect(NotebookLibrary::instance(), &NotebookLibrary::thumbnailUpdated,
            cardDelegate, &NotebookCardDelegate::invalidateThumbnail);
    
    cardDelegate->setDarkMode(isDarkMode());
    m_timelineDelegate->setDarkMode(isDarkMode());
    
    // Grouping controls: folders are the way to keep a growing library
    // navigable, so they must be reachable without starring anything first.
    auto* timelineTools = new QHBoxLayout();
    timelineTools->setContentsMargins(0, 0, 0, 0);
    timelineTools->setSpacing(kRowSpacing);

    // How the list is grouped is a mode, so it gets its own segmented pair
    // instead of sitting next to actions and view options.
    m_groupByFolderBtn = new QToolButton(m_timelineView);
    m_groupByFolderBtn->setCheckable(true);
    m_groupByFolderBtn->setText(tr("Folders"));
    m_groupByFolderBtn->setToolTip(
        tr("Group notebooks by folder instead of by date"));
    timelineTools->addWidget(m_groupByFolderBtn);

    m_groupByDateBtn = new QToolButton(m_timelineView);
    m_groupByDateBtn->setCheckable(true);
    m_groupByDateBtn->setText(tr("Date"));
    m_groupByDateBtn->setToolTip(tr("Group notebooks by date"));
    timelineTools->addWidget(m_groupByDateBtn);

    auto* grouping = new QButtonGroup(this);
    grouping->setExclusive(true);
    grouping->addButton(m_groupByFolderBtn);
    grouping->addButton(m_groupByDateBtn);
    timelineTools->addSpacing(12);


    m_newFolderBtn = new QToolButton(m_timelineView);
    m_newFolderBtn->setText(tr("+ Folder"));
    m_newFolderBtn->setToolTip(tr("Create a folder to organise your notebooks"));

    timelineTools->addStretch();

    m_listModeBtn = new QToolButton(m_timelineView);
    m_listModeBtn->setCheckable(true);
    m_listModeBtn->setText(tr("List"));
    m_listModeBtn->setToolTip(tr("Show notebooks as file-manager rows"));
    timelineTools->addWidget(m_listModeBtn);

    m_pdfLibraryBtn = new QToolButton(m_timelineView);
    m_pdfLibraryBtn->setText(tr("PDF library"));
    m_pdfLibraryBtn->setToolTip(
        tr("See which PDFs live on the server and clear the unused ones"));
    timelineTools->addWidget(m_pdfLibraryBtn);

    auto* breadcrumbRow = new QHBoxLayout();
    breadcrumbRow->setContentsMargins(0, 0, 0, 0);
    breadcrumbRow->setSpacing(kRowSpacing);

    // Checkable tool buttons must show that they are on: the app already does
    // this for the header buttons, and an unpressed-looking toggle is the
    // reason "Folders" looked like a dead label.
    const bool darkNow = isDarkMode();
    const QString toolButtonStyle = QStringLiteral(
        "QToolButton { border: 1px solid transparent; border-radius: 6px;"
        " padding: 4px 10px; }"
        "QToolButton:hover { background: %1; }"
        "QToolButton:pressed { background: %2; }"
        "QToolButton:checked { background: %3; border-color: %4; color: %5; }")
        .arg(ThemeColors::itemHover(darkNow).name(),
             ThemeColors::pressed(darkNow).name(),
             ThemeColors::selection(darkNow).name(),
             ThemeColors::selectionBorder(darkNow).name(),
             ThemeColors::textPrimary(darkNow).name());
    for (QToolButton* button : {m_groupByFolderBtn, m_groupByDateBtn,
                                m_listModeBtn, m_pdfLibraryBtn, m_newFolderBtn}) {
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setCursor(Qt::PointingHandCursor);
        button->setStyleSheet(toolButtonStyle);
    }

    m_folderBackBtn = new QToolButton(m_timelineView);
    m_folderBackBtn->setText(tr("\u2039 All notebooks"));
    m_folderBackBtn->setToolTip(tr("Leave this folder"));
    m_folderBackBtn->setVisible(false);
    breadcrumbRow->addWidget(m_folderBackBtn);

    // One button per level: any ancestor is one click away instead of pressing
    // "up" repeatedly.
    m_folderCrumbContainer = new QWidget(m_timelineView);
    m_folderCrumbLayout = new QHBoxLayout(m_folderCrumbContainer);
    m_folderCrumbLayout->setContentsMargins(0, 0, 0, 0);
    m_folderCrumbLayout->setSpacing(4);
    m_folderCrumbContainer->setVisible(false);
    breadcrumbRow->addWidget(m_folderCrumbContainer);
    breadcrumbRow->addStretch();
    // Creating a folder acts on the level you are looking at, so it lives here
    // rather than with the view options.
    breadcrumbRow->addWidget(m_newFolderBtn);

    m_contentSyncLabel = new QLabel(m_timelineView);
    m_contentSyncLabel->setWordWrap(true);
    m_contentSyncLabel->setStyleSheet(QStringLiteral("color: gray;"));
    m_contentSyncLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    breadcrumbRow->addWidget(m_contentSyncLabel);
    layout->addLayout(breadcrumbRow);
    layout->addLayout(timelineTools);

    {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        const bool byFolder =
            settings.value(QStringLiteral("launcher/group_by_folder"), false).toBool();
        m_groupByFolderBtn->setChecked(byFolder);
        if (m_groupByDateBtn) {
            m_groupByDateBtn->setChecked(!byFolder);
        }
        if (m_timelineDelegate) {
            m_timelineDelegate->setFolderMode(byFolder);
        }
        m_timelineModel->setGrouping(byFolder ? TimelineModel::Grouping::Folder
                                              : TimelineModel::Grouping::Date);
    }

    connect(m_groupByDateBtn, &QToolButton::toggled, this, [this](bool byDate) {
        if (byDate) {
            m_groupByFolderBtn->setChecked(false);
        }
    });

    connect(m_groupByFolderBtn, &QToolButton::toggled, this, [this](bool byFolder) {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        settings.setValue(QStringLiteral("launcher/group_by_folder"), byFolder);
        if (m_timelineDelegate) {
            m_timelineDelegate->setFolderMode(byFolder);
        }
        if (m_timelineModel) {
            m_timelineModel->setGrouping(byFolder ? TimelineModel::Grouping::Folder
                                                  : TimelineModel::Grouping::Date);
        }
        if (m_groupByDateBtn && m_groupByDateBtn->isChecked() == byFolder) {
            m_groupByDateBtn->setChecked(!byFolder);
        }
        if (!byFolder) {
            setFolderFilter(QString());
        }
    });

    {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        const bool hasListMode = settings.contains(QStringLiteral("launcher/list_mode"));
        // "Text only" was folded into List mode: users who had it on should
        // keep the compact rows rather than silently getting thumbnails back.
        const bool textOnlyLegacy =
            settings.value(QStringLiteral("launcher/text_only"), false).toBool();
        const bool listMode = hasListMode
            ? settings.value(QStringLiteral("launcher/list_mode"), false).toBool()
            : textOnlyLegacy;
        m_listModeBtn->setChecked(listMode);
        m_listModeBtn->setToolTip(listMode
            ? tr("Switch back to the thumbnail grid")
            : tr("Show notebooks as file-manager rows"));
        m_listModeAtStartup = listMode;
        // Delegate / view / header are wired up by applyListMode() after every
        // widget exists (see the end of setupTimeline). Doing it here used to
        // set the delegate's row mode without ever relaying out the view, so a
        // persisted list_mode=true showed a checked button over an empty grid
        // and needed two clicks to become visible.
        if (m_cardDelegate) {
            m_cardDelegate->setTextOnly(false);
        }
        if (hasListMode || textOnlyLegacy) {
            settings.setValue(QStringLiteral("launcher/list_mode"), listMode);
            settings.remove(QStringLiteral("launcher/text_only"));
        }
    }

    connect(m_listModeBtn, &QToolButton::toggled, this, [this](bool listMode) {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        settings.setValue(QStringLiteral("launcher/list_mode"), listMode);
        // applyListMode() is the only place that touches the delegate/view, so
        // startup and user toggles follow exactly the same code path.
        applyListMode(listMode);
    });

    connect(m_pdfLibraryBtn, &QToolButton::clicked, this, [this]() {
        auto* dialog = new PdfLibraryDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
        // exec() on a touch build leaves the dialog invisible behind the main
        // window, the same problem the WebDAV settings dialog had.
        dialog->setWindowModality(Qt::NonModal);
        dialog->show();
        QTimer::singleShot(150, dialog, [dialog]() {
            dialog->raise();
            dialog->activateWindow();
        });
#else
        dialog->exec();
#endif
    });

    connect(m_newFolderBtn, &QToolButton::clicked, this, [this]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, tr("New Folder"), tr("Folder name:"), QLineEdit::Normal,
            QString(), &ok);
        if (!ok || name.trimmed().isEmpty()) {
            return;
        }
        // Inside a folder, "+ Folder" creates a sub-folder of it.
        const QString clean = name.trimmed();
        const QString path = m_folderFilter.isEmpty()
            ? clean
            : m_folderFilter + QLatin1Char('/') + clean;
        NotebookLibrary::instance()->createStarredFolder(path);
        // Show the folder that was just created; otherwise nothing appears to
        // happen because the date grouping has no folder sections.
        if (m_groupByFolderBtn && !m_groupByFolderBtn->isChecked()) {
            m_groupByFolderBtn->setChecked(true);
        }
        if (m_timelineModel) {
            m_timelineModel->reload();
        }
    });

    // Create list view (configured in constructor for IconMode grid layout).
    // The persisted List mode is applied by applyListMode() at the end of
    // setupTimeline(), once the delegate, view and sort header all exist.
    m_timelineList = new TimelineListView(m_timelineView);
    m_timelineList->setObjectName("TimelineList");
    m_timelineList->setTimelineModel(m_timelineModel);
    
    // Create composite delegate that handles both item types
    auto* compositeDelegate = new CompositeTimelineDelegate(
        cardDelegate, m_timelineDelegate, m_timelineList, this);
    m_timelineList->setItemDelegate(compositeDelegate);
    
    // Connect click
    connect(m_timelineList, &QListView::clicked,
            this, &Launcher::onTimelineItemClicked);

    connect(m_timelineList, &TimelineListView::headerTapped, this,
            [this](const QModelIndex& index, const QPoint& pos) {
        const QString section = index.data(TimelineModel::SectionNameRole).toString();
        if (section.isEmpty()) {
            return;
        }
        const bool folderMode = m_groupByFolderBtn && m_groupByFolderBtn->isChecked();
        const bool realFolder = folderMode && section != tr("Unfiled");
        // Use the same geometry the delegate painted. The old hardcoded
        // x <= 30 / x >= width - 60 checks did not match the visible chevron
        // or 3-dot button, so list-mode clicks often hit the wrong action.
        const TimelineDelegate::HeaderAction action =
            TimelineDelegate::headerActionAt(
                m_timelineList->visualRect(index), pos, folderMode, realFolder,
                m_timelineList->font());
        switch (action) {
        case TimelineDelegate::HeaderAction::ShowMenu:
            showFolderContextMenu(section,
                                  m_timelineList->viewport()->mapToGlobal(pos));
            break;
        case TimelineDelegate::HeaderAction::ToggleCollapse:
            m_timelineModel->setSectionCollapsed(
                section, !m_timelineModel->isSectionCollapsed(section));
            break;
        case TimelineDelegate::HeaderAction::EnterFolder:
            setFolderFilter(section);
            break;
        case TimelineDelegate::HeaderAction::None:
            break;
        }
    });

    connect(m_folderBackBtn, &QToolButton::clicked, this, [this]() {
        const qsizetype slash = m_folderFilter.lastIndexOf(QLatin1Char('/'));
        setFolderFilter(slash > 0 ? m_folderFilter.left(slash) : QString());
    });

    // Leaving the timeline filtered on a folder that no longer exists (deleted
    // here or on another device) would show an empty list and a stale crumb.
    connect(NotebookLibrary::instance(), &NotebookLibrary::libraryChanged, this,
            [this]() {
        if (!m_folderFilter.isEmpty()
            && !NotebookLibrary::instance()->starredFolders().contains(m_folderFilter)) {
            setFolderFilter(QString());
        }
    });

    connect(m_timelineList, &TimelineListView::headerMenuRequested, this,
            [this](const QModelIndex& index, const QPoint& globalPos) {
        const bool folderMode = m_groupByFolderBtn && m_groupByFolderBtn->isChecked();
        const QString section = index.data(TimelineModel::SectionNameRole).toString();
        if (folderMode && !section.isEmpty() && section != tr("Unfiled")) {
            showFolderContextMenu(section, globalPos);
        }
    });
    
    // 3-dot menu button or right-click shows context menu (only when NOT in select mode)
    // TimelineListView handles all input and emits menuRequested
    connect(m_timelineList, &TimelineListView::menuRequested,
            this, [this](const QModelIndex& index, const QPoint& globalPos) {
        if (!index.isValid()) return;
        
        QString bundlePath = index.data(TimelineModel::BundlePathRole).toString();
        if (!bundlePath.isEmpty()) {
            showNotebookContextMenu(bundlePath, globalPos);
        }
    });
    
    // Drag to file: a card dropped on a folder row is filed there, a folder
    // dropped on another folder becomes its child.
    connect(m_timelineList, &TimelineListView::notebookDropped, this,
            [this](const QString& bundlePath, const QString& folder) {
        NotebookLibrary* lib = NotebookLibrary::instance();
        const QString target = folder == tr("Unfiled") ? QString() : folder;
        lib->setStarredFolder(bundlePath, target);
        if (m_timelineModel) {
            m_timelineModel->reload();
        }
    });

    connect(m_timelineList, &TimelineListView::folderDropped, this,
            [this](const QString& source, const QString& parent) {
        if (source.isEmpty() || parent == tr("Unfiled")) {
            return;
        }
        NotebookLibrary* lib = NotebookLibrary::instance();
        const QString leaf = source.section(QLatin1Char('/'), -1);
        const QString target =
            parent.isEmpty() ? leaf : parent + QLatin1Char('/') + leaf;
        if (!lib->renameStarredFolder(source, target)) {
            QMessageBox::warning(this, tr("Move Folder"),
                                 tr("Could not move \"%1\" into \"%2\". A folder with "
                                    "that name may already exist there.")
                                     .arg(source, parent.isEmpty() ? tr("All notebooks")
                                                                   : parent));
        }
    });

    // Long-press enters batch select mode (L-007)
    connect(m_timelineList, &TimelineListView::longPressed,
            this, &Launcher::onTimelineLongPressed);
    
    // Connect select mode signals (L-007)
    connect(m_timelineList, &TimelineListView::selectModeChanged,
            this, &Launcher::onTimelineSelectModeChanged);
    connect(m_timelineList, &TimelineListView::batchSelectionChanged,
            this, &Launcher::onTimelineBatchSelectionChanged);
    
    m_timelineList->setToolTip(
        tr("Drag a notebook onto a folder (in the list or the left pane) to file it"));

    // File-manager style column header. Visible only in List mode; clicking a
    // column sorts the notebooks inside the current date/folder section.
    m_listSortHeader = new QWidget(content);
    auto* headerLayout = new QHBoxLayout(m_listSortHeader);
    headerLayout->setContentsMargins(8, 0, 8, 0);
    headerLayout->setSpacing(4);
    auto makeSortButton = [this, headerLayout](const QString& label,
                                               TimelineModel::SortKey key) {
        auto* button = new QToolButton(m_listSortHeader);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setCursor(Qt::PointingHandCursor);
        button->setStyleSheet(QStringLiteral(
            "QToolButton { border: none; background: transparent; padding: 3px 8px; }"
            "QToolButton:checked { color: #316882; font-weight: 600; }"));
        headerLayout->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, key]() {
            const bool sameKey = m_timelineModel->sortKey() == key;
            const bool descending = sameKey ? !m_timelineModel->sortDescending()
                                            : (key == TimelineModel::SortKey::Date);
            m_timelineModel->setSortKey(key, descending);
            QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
            settings.setValue(QStringLiteral("launcher/sort_key"), static_cast<int>(key));
            settings.setValue(QStringLiteral("launcher/sort_descending"), descending);
            updateListSortHeader();
        });
        return button;
    };
    m_sortNameBtn = makeSortButton(tr("Name"), TimelineModel::SortKey::Name);
    m_sortTypeBtn = makeSortButton(tr("Type"), TimelineModel::SortKey::Type);
    m_sortDateBtn = makeSortButton(tr("Modified"), TimelineModel::SortKey::Date);
    headerLayout->addStretch();
    layout->addWidget(m_listSortHeader);
    updateListSortHeader();

    layout->addWidget(m_timelineList);

    // Apply the persisted List mode through the same path a user toggle uses.
    // Critically this forces a model reset + doItemsLayout(), which is what
    // makes the delegate's new row sizes take effect on the very first paint.
    applyListMode(m_listModeBtn && m_listModeBtn->isChecked());

    rebuildFolderTree();
}

void Launcher::applyListMode(bool listMode)
{
    if (m_listModeBtn) {
        m_listModeBtn->setToolTip(listMode
            ? tr("Switch back to the thumbnail grid")
            : tr("Show notebooks as file-manager rows"));
    }
    if (m_cardDelegate) {
        m_cardDelegate->setRowMode(listMode);
    }
    if (m_listSortHeader) {
        m_listSortHeader->setVisible(listMode);
    }
    if (m_timelineList) {
        m_timelineList->setRowMode(listMode);
        m_timelineList->setViewMode(listMode ? QListView::ListMode
                                             : QListView::IconMode);
        m_timelineList->setFlow(listMode ? QListView::TopToBottom
                                         : QListView::LeftToRight);
        m_timelineList->setWrapping(!listMode);
        m_timelineList->setGridSize(QSize());
        m_timelineList->setSpacing(listMode ? 0 : 8);
        // Force the view to discard cached item geometry and re-query the
        // delegate's sizeHint for the new mode. Without this the first paint
        // still uses the old (grid) sizes and rows appear empty until a second
        // click happens to trigger a relayout.
        m_timelineList->doItemsLayout();
        m_timelineList->viewport()->update();
    }
    if (m_timelineModel) {
        m_timelineModel->reload();
    }
}

void Launcher::updateListSortHeader()
{
    if (!m_timelineModel || !m_sortNameBtn || !m_sortTypeBtn || !m_sortDateBtn) {
        return;
    }
    const TimelineModel::SortKey active = m_timelineModel->sortKey();
    const QString arrow = m_timelineModel->sortDescending()
        ? QStringLiteral(" \u25be") : QStringLiteral(" \u25b4");
    auto apply = [&](QToolButton* button, const QString& label,
                     TimelineModel::SortKey key) {
        button->setChecked(active == key);
        button->setText(label + (active == key ? arrow : QString()));
        button->setToolTip(tr("Sort by %1%2").arg(label,
            active == key ? (m_timelineModel->sortDescending()
                                 ? tr(" (descending)") : tr(" (ascending)"))
                          : QString()));
    };
    apply(m_sortNameBtn, tr("Name"), TimelineModel::SortKey::Name);
    apply(m_sortTypeBtn, tr("Type"), TimelineModel::SortKey::Type);
    apply(m_sortDateBtn, tr("Modified"), TimelineModel::SortKey::Date);
}

void Launcher::setupStarred()
{
    m_starredView->setDarkMode(isDarkMode());
    
    // Connect signals
    connect(m_starredView, &StarredView::notebookClicked, this, [this](const QString& bundlePath) {
        emit notebookSelected(bundlePath);
    });
    
    // 3-dot menu button, right-click, or long-press shows context menu
    connect(m_starredView, &StarredView::notebookMenuRequested, this, [this](const QString& bundlePath) {
        showNotebookContextMenu(bundlePath, QCursor::pos());
    });
    
    // TODO (L-007): notebookLongPressed will enter batch select mode
    // For now, it's handled by notebookMenuRequested
    
    connect(m_starredView, &StarredView::folderLongPressed, this, [this](const QString& folderName) {
        showFolderContextMenu(folderName, QCursor::pos());
    });
    
    // Export signals (Phase 3: Batch Operations)
    connect(m_starredView, &StarredView::exportToPdfRequested, 
            this, &Launcher::showPdfExportDialog);
    connect(m_starredView, &StarredView::exportToSnbxRequested, 
            this, &Launcher::showSnbxExportDialog);
    
    // Delete signal (L-010: Batch Delete)
    // Use lambda so we can conditionally exit select mode based on whether
    // the user confirmed the deletion dialog.
    connect(m_starredView, &StarredView::deleteNotebooksRequested,
            this, [this](const QStringList& paths) {
        if (deleteNotebooks(paths)) {
            m_starredView->exitSelectMode();
        }
    });
}

void Launcher::setupSearch()
{
    m_searchView->setDarkMode(isDarkMode());
    
    // Connect signals
    connect(m_searchView, &SearchView::notebookClicked, this, [this](const QString& bundlePath) {
        emit notebookSelected(bundlePath);
    });
    
    // 3-dot menu button, right-click, or long-press shows context menu
    connect(m_searchView, &SearchView::notebookMenuRequested, this, [this](const QString& bundlePath) {
        showNotebookContextMenu(bundlePath, QCursor::pos());
    });
    
    // L-009: Folder clicked in search results → navigate to StarredView
    connect(m_searchView, &SearchView::folderClicked, this, [this](const QString& folderName) {
        switchToView(View::Starred);
        m_starredView->scrollToFolder(folderName);
    });
}

void Launcher::setupFAB()
{
    // Create FAB on central widget so it overlays content
    m_fab = new FloatingActionButton(m_centralWidget);
    
    m_fab->setDarkMode(isDarkMode());
    
    // Position in bottom-right
    m_fab->positionInParent();
    m_fab->raise();  // Ensure it's above other widgets
    m_fab->show();
    
    // Connect signals
    connect(m_fab, &FloatingActionButton::createEdgeless, this, &Launcher::createNewEdgeless);
    connect(m_fab, &FloatingActionButton::createPaged, this, &Launcher::createNewPaged);
    connect(m_fab, &FloatingActionButton::openPdf, this, &Launcher::openPdfRequested);
    connect(m_fab, &FloatingActionButton::openNotebook, this, &Launcher::openNotebookRequested);
    
    // Import package - platform-specific handling (Phase 3: Batch Import)
    connect(m_fab, &FloatingActionButton::importPackage, this, [this]() {
#ifdef Q_OS_ANDROID
        // Android: Use ImportHelper to pick .snbx file(s) via SAF
        // Supports multi-file selection (Phase 3: Batch Import)
        QStringList packagePaths = pickSnbxFilesAndroid();
        if (!packagePaths.isEmpty()) {
            performBatchImport(packagePaths);
        }
#elif defined(Q_OS_IOS)
        SnbxPickerIOS::pickSnbxFiles([this](const QStringList& packagePaths) {
            if (!packagePaths.isEmpty()) {
                performBatchImport(packagePaths);
            }
        });
#else
        // Desktop: Show BatchImportDialog for full batch import experience
        QString destDir;
        QStringList files = BatchImportDialog::getImportFiles(this, &destDir);
        
        if (!files.isEmpty() && !destDir.isEmpty()) {
            performBatchImport(files, destDir);
        }
#endif
    });
}

bool Launcher::isDarkMode() const
{
    const QPalette& pal = QApplication::palette();
    const QColor windowColor = pal.color(QPalette::Window);
    // Luminance formula: 0.299*R + 0.587*G + 0.114*B
    return (0.299 * windowColor.redF() + 0.587 * windowColor.greenF() + 0.114 * windowColor.blueF()) < 0.5;
}

void Launcher::applyStyle()
{
    bool isDark = isDarkMode();
    
    // Load appropriate stylesheet
    QString stylePath = isDark 
        ? ":/resources/styles/launcher_dark.qss"
        : ":/resources/styles/launcher.qss";
    
    QFile styleFile(stylePath);
    if (styleFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QString styleSheet = QString::fromUtf8(styleFile.readAll());
        setStyleSheet(styleSheet);
        styleFile.close();
    }
}

void Launcher::switchToView(View view)
{
    m_currentView = view;
    
    switch (view) {
        case View::Timeline:
            m_contentStack->setCurrentWidget(m_timelineView);
            break;
        case View::Starred:
            m_contentStack->setCurrentWidget(m_starredView);
            break;
        case View::Search:
            m_contentStack->setCurrentWidget(m_searchView);
            m_searchView->focusSearchInput();
            break;
    }
    
    updateNavigationState();
}

void Launcher::updateNavigationState()
{
    // Update button checked states
    m_timelineBtn->setChecked(m_currentView == View::Timeline);
    m_starredBtn->setChecked(m_currentView == View::Starred);
    m_searchBtn->setChecked(m_currentView == View::Search);
}

void Launcher::setNavigationCompact(bool compact)
{
    m_returnBtn->setCompact(compact);
    m_timelineBtn->setCompact(compact);
    m_starredBtn->setCompact(compact);
    m_searchBtn->setCompact(compact);
    if (m_syncBtn) {
        m_syncBtn->setCompact(compact);
    }
    if (m_cloudSettingsBtn) {
        m_cloudSettingsBtn->setCompact(compact);
    }
    if (m_syncStatusLabel) {
        m_syncStatusLabel->setVisible(!compact);
    }
    
    // Update sidebar width
    if (compact) {
        m_navSidebar->setFixedWidth(LauncherNavButton::BUTTON_HEIGHT + 16);
    } else {
        m_navSidebar->setFixedWidth(LauncherNavButton::EXPANDED_WIDTH + 16);
    }
}

void Launcher::showWithAnimation()
{
    // Note: Return button visibility is updated in showEvent() which is
    // called when show() is invoked below
    
    m_fadeOpacity = 0.0;
    show();
    
    m_fadeAnimation->stop();
    m_fadeAnimation->setStartValue(0.0);
    m_fadeAnimation->setEndValue(1.0);
    m_fadeAnimation->start();
}

void Launcher::hideWithAnimation()
{
    HarmonyWindowSwitch::setLauncherInFront(false);

    if (HarmonyWindowSwitch::mustStayResident(this)) {
        // On HarmonyOS the Launcher owns the app's only ability instance, and
        // hide() would minimise it with nothing able to restore it, so the
        // Launcher stays resident behind whichever MainWindow was just raised
        // over it. Fading it out is skipped too: a resident window left at
        // opacity 0 would come back invisible on the next switch.
        return;
    }

    m_fadeAnimation->stop();
    m_fadeAnimation->setStartValue(1.0);
    m_fadeAnimation->setEndValue(0.0);
    
    // CR-P.3: Qt::SingleShotConnection auto-disconnects after first emit
    SN_CONNECT_ONCE(m_fadeAnimation, &QPropertyAnimation::finished, this, [this]() {
        // Restore to normal windowed state while still visible (opacity 0).
        // setWindowState on the QWidget level works here because the widget
        // is still visible (at opacity 0).  We also update the QWindow level
        // as a safety net in case the WM skips the update for transparent windows.
        if (windowState() != Qt::WindowNoState) {
            setWindowState(Qt::WindowNoState);
            if (QWindow* win = windowHandle()) {
                win->setWindowState(Qt::WindowNoState);
            }
        }
        hide();
    });
    
    m_fadeAnimation->start();
}

void Launcher::setFadeOpacity(qreal opacity)
{
    m_fadeOpacity = opacity;
    setWindowOpacity(opacity);
}

void Launcher::closeEvent(QCloseEvent* event)
{
    MainWindow* mw = MainWindow::findExistingMainWindow();
    if (mw && mw->tabCount() > 0) {
        // bringToFront() rather than show()/raise() so that the switch direction is
        // recorded: if the MainWindow refuses to close below, this window stays open
        // with the MainWindow in front of it, and the next toggle has to know that.
        mw->bringToFront();
        if (!mw->close()) {
            event->ignore();
            return;
        }
    }
    event->accept();
}

void Launcher::paintEvent(QPaintEvent* event)
{
    QMainWindow::paintEvent(event);
}

void Launcher::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    
    // Reposition FAB in bottom-right corner
    if (m_fab) {
        m_fab->positionInParent();
    }
    
    // Trigger compact mode for navigation buttons when:
    // 1. Window width < 768px (narrow window), OR
    // 2. Portrait orientation (height > width)
    const int windowWidth = event->size().width();
    const int windowHeight = event->size().height();
    const bool shouldBeCompact = (windowWidth < 768) || (windowHeight > windowWidth);
    
    setNavigationCompact(shouldBeCompact);
}

// A MainWindow may have been created or destroyed since the Launcher was last in
// front, so the Return button cannot be set once and left alone.
void Launcher::updateReturnButtonVisibility()
{
    if (m_returnBtn) {
        m_returnBtn->setVisible(MainWindow::findExistingMainWindow() != nullptr);
    }
}

void Launcher::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);

    // Coming back to the front is not always a show(): on HarmonyOS the Launcher
    // owns the app's ability instance and is never hidden, so switching to it only
    // raises it and showEvent() below never runs. Activation covers both.
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        updateReturnButtonVisibility();
    }
}

void Launcher::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
    
    updateReturnButtonVisibility();
    
    // Refresh timeline if date has changed since last shown
    // This handles scenarios like system sleep/hibernate during midnight
    if (m_timelineModel) {
        m_timelineModel->refreshIfDateChanged();
    }

#ifdef Q_OS_IOS
    QTimer::singleShot(0, []{ IOSPlatformHelper::disableEditMenuOverlay(); });
#endif
}

// =============================================================================
// Drag-Drop Import (Desktop only - Step 3.10)
// =============================================================================

#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)

static bool isSupportedDropFile(const QString& path)
{
    if (path.endsWith(".pdf", Qt::CaseInsensitive)) return true;
    if (path.endsWith(".snbx", Qt::CaseInsensitive)) return true;
    if (path.endsWith(".snb", Qt::CaseInsensitive) && QFileInfo(path).isDir()) return true;
    return false;
}

void Launcher::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasUrls()) {
        const QList<QUrl> urls = event->mimeData()->urls();
        for (const QUrl& url : urls) {
            if (url.isLocalFile() && isSupportedDropFile(url.toLocalFile())) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void Launcher::dragMoveEvent(QDragMoveEvent* event)
{
    if (event->mimeData()->hasUrls()) {
        const QList<QUrl> urls = event->mimeData()->urls();
        for (const QUrl& url : urls) {
            if (url.isLocalFile() && isSupportedDropFile(url.toLocalFile())) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void Launcher::dropEvent(QDropEvent* event)
{
    if (!event->mimeData()->hasUrls()) {
        event->ignore();
        return;
    }

    QStringList snbxFiles;
    QStringList directOpenFiles;  // .pdf and .snb — opened via notebookSelected
    const QList<QUrl> urls = event->mimeData()->urls();

    for (const QUrl& url : urls) {
        if (!url.isLocalFile()) continue;
        QString filePath = url.toLocalFile();

        if (filePath.endsWith(".pdf", Qt::CaseInsensitive) && QFile::exists(filePath)) {
            directOpenFiles.append(filePath);
        } else if (filePath.endsWith(".snb", Qt::CaseInsensitive) && QFileInfo(filePath).isDir()) {
            directOpenFiles.append(filePath);
        } else if (filePath.endsWith(".snbx", Qt::CaseInsensitive) && QFile::exists(filePath)) {
            snbxFiles.append(filePath);
        }
    }

    if (snbxFiles.isEmpty() && directOpenFiles.isEmpty()) {
        event->ignore();
        return;
    }

    event->acceptProposedAction();

    // Open PDFs and .snb bundles directly (switch-to-existing or new tab)
    for (const QString& path : directOpenFiles) {
        emit notebookSelected(path);
    }

    // Import .snbx packages via the batch import flow
    if (!snbxFiles.isEmpty()) {
        if (snbxFiles.size() > 1) {
            QString message = tr("Import %1 notebooks?").arg(snbxFiles.size());
            QMessageBox::StandardButton reply = QMessageBox::question(
                this,
                tr("Import Notebooks"),
                message,
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes
            );
            if (reply != QMessageBox::Yes) {
                return;
            }
        }

        QString destDir = PlatformPaths::notebooksDirectory();
        QDir().mkpath(destDir);
        performBatchImport(snbxFiles, destDir);
    }
}

#endif // !Q_OS_ANDROID && !Q_OS_IOS

void Launcher::onTimelineItemClicked(const QModelIndex& index)
{
    // Headers are handled by TimelineListView::headerTapped.
    if (index.data(TimelineModel::IsSectionHeaderRole).toBool()) {
        return;
    }
    
    // Get the bundle path
    QString bundlePath = index.data(TimelineModel::BundlePathRole).toString();
    if (!bundlePath.isEmpty()) {
        emit notebookSelected(bundlePath);
    }
}

void Launcher::keyPressEvent(QKeyEvent* event)
{
    // Escape key: first exit select mode if active, then return to MainWindow
    if (event->key() == Qt::Key_Escape) {
        // Check if any view is in batch select mode and exit it first
        if (m_currentView == View::Timeline && m_timelineList->isSelectMode()) {
            m_timelineList->exitSelectMode();
            return;
        }
        if (m_currentView == View::Starred && m_starredView->isSelectModeActive()) {
            m_starredView->exitSelectMode();
            return;
        }
        
        // No select mode active - request return to MainWindow
        // MainWindow will check if there are open tabs before toggling
        emit returnToMainWindowRequested();
        return;
    }
    
    // Ctrl+L also toggles (launcher shortcut)
    if (event->key() == Qt::Key_L && event->modifiers() == Qt::ControlModifier) {
        emit returnToMainWindowRequested();
        return;
    }
    
    // Ctrl+F switches to search view
    if (event->key() == Qt::Key_F && event->modifiers() == Qt::ControlModifier) {
        switchToView(View::Search);
        return;
    }
    
    QMainWindow::keyPressEvent(event);
}

// ============================================================================
// Context Menus (Phase P.3.8)
// ============================================================================

void Launcher::showNotebookContextMenu(const QString& bundlePath, const QPoint& globalPos)
{
    NotebookLibrary* lib = NotebookLibrary::instance();
    
    // Find notebook info - copy the data we need since recentNotebooks() returns by value
    // (taking address of elements in the returned copy would be a use-after-free bug)
    bool isStarred = false;
    QString currentFolder;
    for (const NotebookInfo& nb : lib->recentNotebooks()) {
        if (nb.bundlePath == bundlePath) {
            isStarred = nb.isStarred;
            currentFolder = nb.starredFolder;
            break;
        }
    }
    
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, isDarkMode());
    
    QAction* starAction = menu.addAction(isStarred ? tr("Unstar") : tr("Star"));
    connect(starAction, &QAction::triggered, this, [this, bundlePath]() {
        toggleNotebookStar(bundlePath);
    });
    
    menu.addSeparator();
    
    // Folders are the library's only structure, so every notebook can be
    // filed whether or not it was starred first.
    {
        QMenu* folderMenu = menu.addMenu(tr("Move to Folder"));
        ThemeColors::styleMenu(folderMenu, isDarkMode());
        
        // Unfiled option
        QAction* unfiledAction = folderMenu->addAction(tr("Unfiled"));
        unfiledAction->setEnabled(!currentFolder.isEmpty());
        connect(unfiledAction, &QAction::triggered, this, [bundlePath]() {
            NotebookLibrary::instance()->setStarredFolder(bundlePath, QString());
        });
        
        folderMenu->addSeparator();
        
        // Recent folders (L-008: quick access to last used folders)
        QStringList recentFolders = lib->recentFolders();
        if (!recentFolders.isEmpty()) {
            for (const QString& folder : recentFolders) {
                // Show with clock icon to indicate recent
                QAction* folderAction = folderMenu->addAction(QString("⏱  %1").arg(folder));
                connect(folderAction, &QAction::triggered, this, [bundlePath, folder]() {
                    NotebookLibrary::instance()->moveNotebooksToFolder({bundlePath}, folder);
                });
            }
            folderMenu->addSeparator();
        }
        
        // More Folders... (opens FolderPickerDialog)
        QAction* moreFoldersAction = folderMenu->addAction(tr("More Folders..."));
        connect(moreFoldersAction, &QAction::triggered, this, [this, bundlePath]() {
            QString folder = FolderPickerDialog::getFolder(this, tr("Move to Folder"));
            if (!folder.isEmpty()) {
                NotebookLibrary::instance()->moveNotebooksToFolder({bundlePath}, folder);
            }
        });
        
        // New Folder...
        QAction* newFolderAction = folderMenu->addAction(tr("+ New Folder..."));
        connect(newFolderAction, &QAction::triggered, this, [this, bundlePath]() {
            bool ok;
            QString name = QInputDialog::getText(this, tr("New Folder"),
                                                  tr("Folder name:"), 
                                                  QLineEdit::Normal, QString(), &ok);
            if (ok && !name.isEmpty()) {
                NotebookLibrary::instance()->createStarredFolder(name);
                NotebookLibrary::instance()->moveNotebooksToFolder({bundlePath}, name);
            }
        });
        
        flattenSubmenu(menu, folderMenu);
        
        menu.addSeparator();
    }
    
    // Rename action
    QAction* renameAction = menu.addAction(tr("Rename"));
    connect(renameAction, &QAction::triggered, this, [this, bundlePath]() {
        renameNotebook(bundlePath);
    });
    
    // Duplicate action
    QAction* duplicateAction = menu.addAction(tr("Duplicate"));
    connect(duplicateAction, &QAction::triggered, this, [this, bundlePath]() {
        duplicateNotebook(bundlePath);
    });
    
    menu.addSeparator();
    
    // Export submenu (Phase 3: Batch Operations)
    QMenu* exportMenu = menu.addMenu(tr("Export"));
    ThemeColors::styleMenu(exportMenu, isDarkMode());
    
    QAction* exportPdfAction = exportMenu->addAction(tr("To PDF..."));
    connect(exportPdfAction, &QAction::triggered, this, [this, bundlePath]() {
        showPdfExportDialog({bundlePath});
    });
    
    QAction* exportSnbxAction = exportMenu->addAction(tr("To SNBX..."));
    connect(exportSnbxAction, &QAction::triggered, this, [this, bundlePath]() {
        showSnbxExportDialog({bundlePath});
    });
    
    flattenSubmenu(menu, exportMenu);
    
    menu.addSeparator();
    
    // Show in file manager action (not available on Android/iOS - sandboxed storage)
#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    QAction* showAction = menu.addAction(tr("Show in File Manager"));
    connect(showAction, &QAction::triggered, this, [this, bundlePath]() {
        showInFileManager(bundlePath);
    });
    
    menu.addSeparator();
#endif
    
    // Delete action
    QAction* deleteAction = menu.addAction(tr("Delete"));
    connect(deleteAction, &QAction::triggered, this, [this, bundlePath]() {
        deleteNotebooks({bundlePath});
    });
    
    execMenuAt(menu, globalPos);
}

void Launcher::showFolderContextMenu(const QString& folderName, const QPoint& globalPos)
{
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, isDarkMode());
    
    // Rename action
    QAction* renameAction = menu.addAction(tr("Rename"));
    connect(renameAction, &QAction::triggered, this, [this, folderName]() {
        bool ok;
        QString newName = QInputDialog::getText(this, tr("Rename Folder"),
                                                 tr("New name:"),
                                                 QLineEdit::Normal, folderName, &ok);
        if (ok && !newName.isEmpty() && newName != folderName) {
            NotebookLibrary* lib = NotebookLibrary::instance();
            if (!lib->renameStarredFolder(folderName, newName.trimmed())) {
                QMessageBox::warning(this, tr("Rename Folder"),
                                     tr("Could not rename \"%1\" to \"%2\".\n\n"
                                        "A folder with that name may already exist, or its "
                                        "parent folder is missing.")
                                         .arg(folderName, newName.trimmed()));
            }
        }
    });
    
    menu.addSeparator();
    
    // Delete action
    QAction* deleteAction = menu.addAction(tr("Delete Folder"));
    connect(deleteAction, &QAction::triggered, this, [this, folderName]() {
        QMessageBox::StandardButton reply = QMessageBox::question(
            this,
            tr("Delete Folder"),
            tr("Delete folder \"%1\"?\n\nNotebooks in this folder will become unfiled.").arg(folderName),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No
        );
        
        if (reply == QMessageBox::Yes) {
            NotebookLibrary::instance()->deleteStarredFolder(folderName);
        }
    });
    
    execMenuAt(menu, globalPos);
}

bool Launcher::deleteNotebooks(const QStringList& bundlePaths)
{
    if (bundlePaths.isEmpty())
        return false;
    
    // --- Build display names for the confirmation dialog ---
    QStringList displayNames;
    displayNames.reserve(bundlePaths.size());
    for (const QString& path : bundlePaths) {
        QString name = path;
        qsizetype lastSlash = path.lastIndexOf('/');
        if (lastSlash >= 0) {
            name = path.mid(lastSlash + 1);
            if (name.endsWith(".snb", Qt::CaseInsensitive))
                name.chop(4);
        }
        displayNames.append(name);
    }
    
    // --- Confirmation dialog (adapts to single vs. batch) ---
    QMessageBox::StandardButton reply;
    if (bundlePaths.size() == 1) {
        // Single notebook — same wording as the original deleteNotebook()
        reply = QMessageBox::warning(
            this,
            tr("Delete Notebook"),
            tr("Permanently delete \"%1\"?\n\nThe server copy is deleted on the next "
               "sync as well, so this also removes it from your other devices.\n\n"
               "This action cannot be undone.").arg(displayNames.first()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No
        );
    } else {
        // Batch — show count and a (possibly truncated) name list
        const int maxShown = 10;
        QString nameList;
        for (int i = 0; i < qMin(displayNames.size(), maxShown); ++i) {
            nameList += QString::fromUtf8("  • ") + displayNames[i] + '\n';
        }
        if (displayNames.size() > maxShown) {
            nameList += tr("  ... and %1 more\n").arg(displayNames.size() - maxShown);
        }
        
        reply = QMessageBox::warning(
            this,
            tr("Delete Notebooks"),
            tr("Permanently delete %1 notebooks?\n\n%2\nThe server copies are deleted on "
               "the next sync as well, so this also removes them from your other devices.\n\n"
               "This action cannot be undone.")
                .arg(bundlePaths.size())
                .arg(nameList),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No
        );
    }
    
    if (reply != QMessageBox::Yes)
        return false;
    
    // --- Perform deletion for each notebook ---
    // Block libraryChanged signals during the batch to avoid N intermediate
    // model reloads.  We do a single explicit reload at the end instead.
    NotebookLibrary* lib = NotebookLibrary::instance();
    const QSignalBlocker blocker(lib);
    
    MainWindow* mainWindow = MainWindow::findExistingMainWindow();
    
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
    // Which imported PDFs go with them. Decided before the loop, while every
    // manifest involved is still on disk, and against the notebooks we are keeping
    // so that a copy shared with one of those survives. See SandboxPdfOwnership.
    const QStringList pdfsToDelete = SandboxPdfOwnership::deletablePdfPaths(
        bundlePaths, survivingNotebookBundles(bundlePaths),
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
#endif

    for (const QString& bundlePath : bundlePaths) {
        // BUG-TAB-002 FIX: If this notebook is open in MainWindow, close it first
        // This prevents undefined behavior (editing deleted files, save failures)
        // Use discardChanges=true because we're deleting - saving is pointless
        QString docId = Document::peekBundleId(bundlePath);
        if (!docId.isEmpty() && mainWindow) {
            mainWindow->closeDocumentById(docId, true);  // discardChanges=true
        }
        // Tell sync this was a deliberate delete. Without it, deleting a whole
        // batch looks like data loss and the notebooks get downloaded back.
        lib->recordNotebookDeletion(docId);
        
        // Before removeFromRecent(), which is what maps this bundle to the document
        // id the cached thumbnail is filed under. Afterwards the file is orphaned:
        // nothing else ever looks at it again, on any platform.
        lib->invalidateThumbnail(bundlePath);

        // Remove from library
        lib->removeFromRecent(bundlePath);
        
        // Delete from disk
        QDir bundleDir(bundlePath);
        if (bundleDir.exists()) {
            bundleDir.removeRecursively();
        }
    }

#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
    // BUG-A003 Storage Cleanup: the PDFs we copied into app storage for these
    // notebooks. Nothing else reclaims them, and the user cannot reach them with a
    // file manager, so leaving them behind costs space that only reinstalling frees.
    for (const QString& pdfToDelete : pdfsToDelete) {
        if (!QFile::exists(pdfToDelete)) {
            continue;
        }
        if (QFile::remove(pdfToDelete)) {
            qInfo() << "Launcher: reclaimed imported PDF" << pdfToDelete;
        } else {
            // Worth a complaint rather than silence: on these platforms this is the
            // only thing that can free the file, so a failure here is permanent.
            qWarning() << "Launcher: could not delete imported PDF" << pdfToDelete;
        }
    }
#endif
    
    // blocker goes out of scope here, re-enabling signals on NotebookLibrary.
    // Now do a single refresh of both views (L-010).
    m_timelineModel->reload();
    m_starredView->reload();
    return true;
}

void Launcher::toggleNotebookStar(const QString& bundlePath)
{
    NotebookLibrary* lib = NotebookLibrary::instance();
    
    // Find current starred state
    bool isCurrentlyStarred = false;
    for (const NotebookInfo& info : lib->recentNotebooks()) {
        if (info.bundlePath == bundlePath) {
            isCurrentlyStarred = info.isStarred;
            break;
        }
    }
    
    lib->setStarred(bundlePath, !isCurrentlyStarred);
}

void Launcher::renameNotebook(const QString& bundlePath)
{
    // Extract current display name
    QString currentName;
    qsizetype lastSlash = bundlePath.lastIndexOf('/');
    if (lastSlash >= 0) {
        currentName = bundlePath.mid(lastSlash + 1);
        if (currentName.endsWith(".snb", Qt::CaseInsensitive)) {
            currentName.chop(4);
        }
    }
    
    bool ok;
    QString newName = QInputDialog::getText(this, tr("Rename Notebook"),
                                             tr("New name:"),
                                             QLineEdit::Normal, currentName, &ok);
    
    if (!ok || newName.isEmpty() || newName == currentName) {
        return;
    }
    
    // Sanitize name (remove invalid characters)
    newName.replace('/', '_');
    newName.replace('\\', '_');
    
    // Build new path
    QDir parentDir(bundlePath);
    parentDir.cdUp();
    QString newPath = parentDir.absolutePath() + "/" + newName + ".snb";
    
    // Check if target exists
    if (QDir(newPath).exists()) {
        QMessageBox::warning(this, tr("Rename Failed"),
                            tr("A notebook named \"%1\" already exists.").arg(newName));
        return;
    }
    
    // BUG-TAB-001 FIX: If this notebook is open in MainWindow, close it first
    // This prevents stale path issues - the folder must not be renamed while open
    QString docId = Document::peekBundleId(bundlePath);
    if (!docId.isEmpty()) {
        MainWindow* mainWindow = MainWindow::findExistingMainWindow();
        if (mainWindow) {
            mainWindow->closeDocumentById(docId);
            // Document was saved and closed if it was open - proceed with rename
        }
    }
    
    // Rename the directory
    QDir bundleDir(bundlePath);
    if (bundleDir.rename(bundlePath, newPath)) {
        // Update document.json with the new name
        // This is necessary because NotebookLibrary reads the name from document.json,
        // and displayName() prioritizes the JSON name over the folder name.
        QString manifestPath = newPath + "/document.json";
        QFile manifestFile(manifestPath);
        if (manifestFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QByteArray data = manifestFile.readAll();
            manifestFile.close();
            
            QJsonParseError parseError;
            QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
            if (parseError.error == QJsonParseError::NoError) {
                QJsonObject obj = doc.object();
                obj["name"] = newName;  // Update the name field
                doc.setObject(obj);
                
                // Write back
                if (manifestFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                    manifestFile.write(doc.toJson(QJsonDocument::Indented));
                    manifestFile.close();
                }
            }
        }
        
        // Update the existing library record in place so launcher-only
        // metadata (including starred state and folder assignment) survives.
        NotebookLibrary* lib = NotebookLibrary::instance();
        if (!lib->updateBundlePath(bundlePath, newPath)) {
            qWarning() << "Launcher::renameNotebook: Failed to migrate library metadata from"
                       << bundlePath << "to" << newPath;
        }
    } else {
        QMessageBox::warning(this, tr("Rename Failed"),
                            tr("Could not rename the notebook."));
    }
}

void Launcher::duplicateNotebook(const QString& bundlePath)
{
    // Extract current name
    QString currentName;
    qsizetype lastSlash = bundlePath.lastIndexOf('/');
    if (lastSlash >= 0) {
        currentName = bundlePath.mid(lastSlash + 1);
        if (currentName.endsWith(".snb", Qt::CaseInsensitive)) {
            currentName.chop(4);
        }
    }
    
    // Generate unique name
    QDir parentDir(bundlePath);
    parentDir.cdUp();
    
    QString newName = currentName + " (Copy)";
    QString newPath = parentDir.absolutePath() + "/" + newName + ".snb";
    int copyNum = 2;
    
    while (QDir(newPath).exists()) {
        newName = QString("%1 (Copy %2)").arg(currentName).arg(copyNum++);
        newPath = parentDir.absolutePath() + "/" + newName + ".snb";
    }
    
    // Copy the directory recursively
    QDir sourceDir(bundlePath);
    if (!sourceDir.exists()) {
        QMessageBox::warning(this, tr("Duplicate Failed"),
                            tr("Source notebook not found."));
        return;
    }
    
    // Create destination directory
    QDir destDir(newPath);
    if (!destDir.mkpath(".")) {
        QMessageBox::warning(this, tr("Duplicate Failed"),
                            tr("Could not create destination directory."));
        return;
    }
    
    // Copy all files and subdirectories
    bool success = true;
    QDirIterator it(bundlePath, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, 
                    QDirIterator::Subdirectories);
    
    while (it.hasNext()) {
        QString sourcePath = it.next();
        QString relativePath = sourcePath.mid(bundlePath.length());
        QString destPath = newPath + relativePath;
        
        QFileInfo fi(sourcePath);
        if (fi.isDir()) {
            QDir().mkpath(destPath);
        } else {
            // Ensure parent directory exists
            QDir().mkpath(QFileInfo(destPath).absolutePath());
            if (!QFile::copy(sourcePath, destPath)) {
                success = false;
            }
        }
    }
    
    if (success) {
        // Add to library
        NotebookLibrary::instance()->addToRecent(newPath);
    } else {
        QMessageBox::warning(this, tr("Duplicate"),
                            tr("Some files could not be copied."));
    }
}

#if !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
void Launcher::showInFileManager(const QString& bundlePath)
{
    // Open the containing folder and select the notebook
    QFileInfo fi(bundlePath);
    QString folderPath = fi.absolutePath();
    
#ifdef Q_OS_WIN
    // Windows: use explorer with /select
    QProcess::startDetached("explorer", QStringList() << "/select," << QDir::toNativeSeparators(bundlePath));
#elif defined(Q_OS_MAC)
    // macOS: use open with -R to reveal in Finder
    QProcess::startDetached("open", QStringList() << "-R" << bundlePath);
#else
    // Linux: use xdg-open on the parent directory
    // Note: Can't select file, just opens folder
    QDesktopServices::openUrl(QUrl::fromLocalFile(folderPath));
#endif
}
#endif // !Q_OS_ANDROID && !Q_OS_IOS

// =============================================================================
// Timeline Select Mode (L-007)
// =============================================================================

void Launcher::setupTimelineSelectModeHeader()
{
    constexpr int HEADER_HEIGHT = 48;
    
    m_timelineSelectModeHeader = new QWidget(m_timelineView);
    m_timelineSelectModeHeader->setFixedHeight(HEADER_HEIGHT);
    m_timelineSelectModeHeader->setObjectName("TimelineSelectModeHeader");
    
    auto* headerLayout = new QHBoxLayout(m_timelineSelectModeHeader);
    headerLayout->setContentsMargins(0, 0, 8, 8);
    headerLayout->setSpacing(8);
    
    // Back button (uses left_arrow.png icon - arrow pointing left)
    m_timelineBackButton = new QPushButton(m_timelineSelectModeHeader);
    m_timelineBackButton->setObjectName("TimelineBackButton");
    m_timelineBackButton->setFixedSize(40, 40);
    m_timelineBackButton->setFlat(true);
    m_timelineBackButton->setCursor(Qt::PointingHandCursor);
    m_timelineBackButton->setIconSize(QSize(24, 24));
    
    connect(m_timelineBackButton, &QPushButton::clicked, this, [this]() {
        m_timelineList->exitSelectMode();
    });
    
    headerLayout->addWidget(m_timelineBackButton);
    
    // Selection count label
    m_timelineSelectionCountLabel = new QLabel(m_timelineSelectModeHeader);
    m_timelineSelectionCountLabel->setObjectName("TimelineSelectionCountLabel");
    
    QFont countFont = m_timelineSelectionCountLabel->font();
    countFont.setPointSize(14);
    countFont.setBold(true);
    m_timelineSelectionCountLabel->setFont(countFont);
    
    headerLayout->addWidget(m_timelineSelectionCountLabel, 1);  // Stretch
    
    // Overflow menu button (uses menu.png icon - three dots)
    m_timelineOverflowMenuButton = new QPushButton(m_timelineSelectModeHeader);
    m_timelineOverflowMenuButton->setObjectName("TimelineOverflowMenuButton");
    m_timelineOverflowMenuButton->setFixedSize(40, 40);
    m_timelineOverflowMenuButton->setFlat(true);
    m_timelineOverflowMenuButton->setCursor(Qt::PointingHandCursor);
    m_timelineOverflowMenuButton->setIconSize(QSize(24, 24));
    
    connect(m_timelineOverflowMenuButton, &QPushButton::clicked, 
            this, &Launcher::showTimelineOverflowMenu);
    
    headerLayout->addWidget(m_timelineOverflowMenuButton);
    
    // Set initial icons based on current theme
    updateTimelineHeaderButtonIcons();
}

void Launcher::showTimelineSelectModeHeader(int count)
{
    // Update count label
    if (count == 1) {
        m_timelineSelectionCountLabel->setText(tr("1 selected"));
    } else {
        m_timelineSelectionCountLabel->setText(tr("%1 selected").arg(count));
    }
    
    // Update icons for current theme
    updateTimelineHeaderButtonIcons();
    
    // Update button styles (hover/press effects)
    bool dark = isDarkMode();
    QString buttonStyle = QString(
        "QPushButton { border: none; background: transparent; }"
        "QPushButton:hover { background: %1; border-radius: 20px; }"
        "QPushButton:pressed { background: %2; border-radius: 20px; }"
    ).arg(ThemeColors::itemHover(dark).name(),
          ThemeColors::pressed(dark).name());
    
    m_timelineBackButton->setStyleSheet(buttonStyle);
    m_timelineOverflowMenuButton->setStyleSheet(buttonStyle);
    
    // Update label color
    QPalette labelPal = m_timelineSelectionCountLabel->palette();
    labelPal.setColor(QPalette::WindowText, ThemeColors::textPrimary(dark));
    m_timelineSelectionCountLabel->setPalette(labelPal);
    
    // Show header
    m_timelineSelectModeHeader->setVisible(true);
}

void Launcher::updateTimelineHeaderButtonIcons()
{
    bool dark = isDarkMode();
    
    // Update back button icon based on theme
    QString backIconPath = dark 
        ? ":/resources/icons/left_arrow_reversed.png" 
        : ":/resources/icons/left_arrow.png";
    m_timelineBackButton->setIcon(QIcon(backIconPath));
    
    // Update overflow menu button icon based on theme
    QString menuIconPath = dark 
        ? ":/resources/icons/menu_reversed.png" 
        : ":/resources/icons/menu.png";
    m_timelineOverflowMenuButton->setIcon(QIcon(menuIconPath));
}

void Launcher::hideTimelineSelectModeHeader()
{
    m_timelineSelectModeHeader->setVisible(false);
}

void Launcher::showTimelineOverflowMenu()
{
    QMenu menu(this);
    ThemeColors::styleMenu(&menu, isDarkMode());
    
    int selectedCount = m_timelineList->selectionCount();
    
    // Select All / Deselect All
    QAction* selectAllAction = menu.addAction(tr("Select All"));
    connect(selectAllAction, &QAction::triggered, this, [this]() {
        m_timelineList->selectAll();
    });
    
    QAction* deselectAllAction = menu.addAction(tr("Deselect All"));
    deselectAllAction->setEnabled(selectedCount > 0);
    connect(deselectAllAction, &QAction::triggered, this, [this]() {
        m_timelineList->deselectAll();
    });
    
    menu.addSeparator();
    
    // Export submenu (Phase 3: Batch Operations)
    QMenu* exportMenu = menu.addMenu(tr("Export"));
    ThemeColors::styleMenu(exportMenu, isDarkMode());
    exportMenu->setEnabled(selectedCount > 0);
    
    QAction* exportPdfAction = exportMenu->addAction(tr("To PDF..."));
    connect(exportPdfAction, &QAction::triggered, this, [this]() {
        QStringList selected = m_timelineList->selectedBundlePaths();
        if (!selected.isEmpty()) {
            showPdfExportDialog(selected);
            m_timelineList->exitSelectMode();
        }
    });
    
    QAction* exportSnbxAction = exportMenu->addAction(tr("To SNBX..."));
    connect(exportSnbxAction, &QAction::triggered, this, [this]() {
        QStringList selected = m_timelineList->selectedBundlePaths();
        if (!selected.isEmpty()) {
            showSnbxExportDialog(selected);
            m_timelineList->exitSelectMode();
        }
    });
    
    flattenSubmenu(menu, exportMenu);
    
    menu.addSeparator();
    
    // Move to Folder... (L-008: opens FolderPickerDialog)
    QAction* moveToFolderAction = menu.addAction(tr("Move to Folder..."));
    moveToFolderAction->setEnabled(selectedCount > 0);
    connect(moveToFolderAction, &QAction::triggered, this, [this]() {
        QStringList selected = m_timelineList->selectedBundlePaths();
        if (selected.isEmpty()) return;
        
        QString title = selected.size() == 1 
            ? tr("Move to Folder") 
            : tr("Move %1 notebooks to...").arg(selected.size());
        
        QString folder = FolderPickerDialog::getFolder(this, title);
        if (!folder.isEmpty()) {
            NotebookLibrary::instance()->moveNotebooksToFolder(selected, folder);
            m_timelineList->exitSelectMode();
        }
    });
    
    // Star Selected (Timeline uses Star instead of Unstar)
    QAction* starAction = menu.addAction(tr("Star Selected"));
    starAction->setEnabled(selectedCount > 0);
    connect(starAction, &QAction::triggered, this, [this]() {
        QStringList selected = m_timelineList->selectedBundlePaths();
        if (!selected.isEmpty()) {
            NotebookLibrary::instance()->starNotebooks(selected);
            m_timelineList->exitSelectMode();
        }
    });
    
    menu.addSeparator();
    
    // Delete Selected (L-010: Batch Delete)
    QAction* deleteAction = menu.addAction(tr("Delete Selected"));
    deleteAction->setEnabled(selectedCount > 0);
    connect(deleteAction, &QAction::triggered, this, [this]() {
        QStringList selected = m_timelineList->selectedBundlePaths();
        if (!selected.isEmpty() && deleteNotebooks(selected)) {
            m_timelineList->exitSelectMode();
        }
    });
    
    // Position menu relative to overflow button
    QPoint menuPos = m_timelineOverflowMenuButton->mapToGlobal(
        QPoint(m_timelineOverflowMenuButton->width(), m_timelineOverflowMenuButton->height()));
    execMenuAt(menu, menuPos);
}

void Launcher::onTimelineSelectModeChanged(bool active)
{
    if (active) {
        showTimelineSelectModeHeader(m_timelineList->selectionCount());
    } else {
        hideTimelineSelectModeHeader();
    }
}

void Launcher::onTimelineBatchSelectionChanged(int count)
{
    if (m_timelineList->isSelectMode()) {
        showTimelineSelectModeHeader(count);
    }
}

void Launcher::onTimelineLongPressed(const QModelIndex& index, const QPoint& globalPos)
{
    Q_UNUSED(globalPos)
    
    if (!index.isValid()) return;
    
    QString bundlePath = index.data(TimelineModel::BundlePathRole).toString();
    if (!bundlePath.isEmpty()) {
        // Enter batch select mode with this notebook as the first selection
        m_timelineList->enterSelectMode(bundlePath);
    }
}

// =============================================================================
// Batch Export Helpers (Phase 3)
// =============================================================================

void Launcher::showPdfExportDialog(const QStringList& bundlePaths)
{
    showExportDialog(bundlePaths, false);
}

void Launcher::showSnbxExportDialog(const QStringList& bundlePaths)
{
    showExportDialog(bundlePaths, true);
}

void Launcher::showExportDialog(const QStringList& bundlePaths, bool preferSnbx)
{
    if (bundlePaths.isEmpty()) return;
    
    BatchExportDialog dialog(
        bundlePaths, this,
        preferSnbx ? BatchExportDialog::Snbx : BatchExportDialog::Pdf);
    if (dialog.exec() != QDialog::Accepted) return;

    if (dialog.selectedFormat() == BatchExportDialog::Snbx) {
        BatchOps::ExportSnbxOptions options;
        options.outputPath = dialog.outputDirectory();
        options.includePdf = dialog.includePdf();
        ExportQueueManager::instance()->enqueueSnbxExport(bundlePaths, options);
        return;
    }

    const QStringList validBundles = dialog.validPdfBundles();
    if (validBundles.isEmpty()) return;

    BatchOps::ExportPdfOptions options;
    options.outputPath = dialog.outputDirectory();
    options.dpi = dialog.dpi();
    options.pageRange = dialog.pageRange();
    options.annotationsOnly = dialog.annotationsOnly();
    options.darkModeBackground = dialog.darkModeBackground();
    options.darkenStrokes = dialog.darkenStrokes();
    options.skipImageMasking = QSettings("SpeedyNote", "App")
        .value("display/skipImageMasking", false).toBool();
    options.preserveMetadata = dialog.includeMetadata();
    options.preserveOutline = dialog.includeOutline();
    ExportQueueManager::instance()->enqueuePdfExport(validBundles, options);
}

// =============================================================================
// Export Progress Widget Integration (Phase 3)
// =============================================================================

void Launcher::setupExportProgress()
{
    // Create progress widget on central widget so it overlays content
    m_exportProgressWidget = new ExportProgressWidget(m_centralWidget);
    m_exportProgressWidget->setDarkMode(isDarkMode());
    m_exportProgressWidget->hide();
    
    // Connect to ExportQueueManager signals
    ExportQueueManager* mgr = ExportQueueManager::instance();
    
    connect(mgr, &ExportQueueManager::progressChanged,
            this, &Launcher::onExportProgress);
    
    connect(mgr, &ExportQueueManager::jobComplete,
            this, &Launcher::onExportJobComplete);
    
    // Connect widget's Details button
    connect(m_exportProgressWidget, &ExportProgressWidget::detailsRequested,
            this, &Launcher::onExportDetailsRequested);
}

void Launcher::onExportProgress(const QString& currentFile, int current, int total, int queuedJobs)
{
    // Extract just the filename for display
    QString displayName = QFileInfo(currentFile).fileName();
    if (displayName.endsWith(".snb")) {
        displayName.chop(4);  // Remove .snb extension
    }
    
    m_exportProgressWidget->showProgress(displayName, current, total, queuedJobs);
}

void Launcher::onExportJobComplete(const BatchOps::BatchResult& result, const QString& outputDir)
{
    // Store for "Details" dialog
    m_lastExportResult = result;
    m_lastExportOutputDir = outputDir;
    
    // Count results and collect successful output paths
    int successCount = 0;
    int failCount = 0;
    int skipCount = 0;
    QStringList successfulOutputs;
    
    for (const auto& r : result.results) {
        switch (r.status) {
            case BatchOps::FileStatus::Success:
                successCount++;
                if (!r.outputPath.isEmpty()) {
                    successfulOutputs.append(r.outputPath);
                }
                break;
            case BatchOps::FileStatus::Skipped:
                skipCount++;
                break;
            case BatchOps::FileStatus::Error:
                failCount++;
                break;
        }
    }
    
    m_exportProgressWidget->showComplete(successCount, failCount, skipCount);
    
    // Show system notification (especially useful when app is backgrounded)
    // Check if notifications are available and app is not in foreground
    if (SystemNotification::isAvailable()) {
        QString title;
        QString message;
        bool success = (failCount == 0);
        
        if (failCount == 0 && skipCount == 0) {
            title = tr("Export Complete");
            message = tr("%n notebook(s) exported successfully", "", successCount);
        } else if (failCount > 0) {
            title = tr("Export Completed with Errors");
            message = tr("%1 succeeded, %2 failed").arg(successCount).arg(failCount);
            if (skipCount > 0) {
                message += tr(", %1 skipped").arg(skipCount);
            }
        } else {
            title = tr("Export Complete");
            message = tr("%1 exported, %2 skipped").arg(successCount).arg(skipCount);
        }
        
        SystemNotification::showExportNotification(title, message, success);
    }
    
#ifdef Q_OS_ANDROID
    // On Android, trigger share sheet with exported files
    if (!successfulOutputs.isEmpty() && AndroidShareHelper::isAvailable()) {
        // Determine MIME type from first output file
        QString firstOutput = successfulOutputs.first();
        QString mimeType = "application/octet-stream";  // Default
        QString chooserTitle = tr("Share Files");
        
        if (firstOutput.endsWith(".pdf", Qt::CaseInsensitive)) {
            mimeType = "application/pdf";
            chooserTitle = successfulOutputs.size() == 1 
                ? tr("Share PDF") 
                : tr("Share %1 PDFs").arg(successfulOutputs.size());
        } else if (firstOutput.endsWith(".snbx", Qt::CaseInsensitive)) {
            mimeType = "application/octet-stream";
            chooserTitle = successfulOutputs.size() == 1 
                ? tr("Share Notebook") 
                : tr("Share %1 Notebooks").arg(successfulOutputs.size());
        }
        
        AndroidShareHelper::shareMultipleFiles(successfulOutputs, mimeType, chooserTitle);
    }
#elif defined(Q_OS_IOS)
    if (!successfulOutputs.isEmpty() && IOSShareHelper::isAvailable()) {
        QString firstOutput = successfulOutputs.first();
        QString mimeType = "application/octet-stream";
        QString title = tr("Share Files");

        if (firstOutput.endsWith(".pdf", Qt::CaseInsensitive)) {
            mimeType = "application/pdf";
            title = successfulOutputs.size() == 1
                ? tr("Share PDF")
                : tr("Share %1 PDFs").arg(successfulOutputs.size());
        } else if (firstOutput.endsWith(".snbx", Qt::CaseInsensitive)) {
            mimeType = "application/octet-stream";
            title = successfulOutputs.size() == 1
                ? tr("Share Notebook")
                : tr("Share %1 Notebooks").arg(successfulOutputs.size());
        }

        IOSShareHelper::shareMultipleFiles(successfulOutputs, mimeType, title);
    }
#else
    Q_UNUSED(successfulOutputs)
#endif
}

void Launcher::onExportDetailsRequested()
{
    ExportResultsDialog dialog(m_lastExportResult, m_lastExportOutputDir, this);
    dialog.setDarkMode(isDarkMode());
    
    // Connect retry signal to re-export failed files
    connect(&dialog, &ExportResultsDialog::retryRequested, this, [this](const QStringList& failedPaths) {
        // Determine if the last export was PDF or SNBX based on output files
        // For now, we assume the user will manually retry through the UI
        // A more robust solution would store the export type with the result
        
        // Show the appropriate export dialog pre-populated with failed paths
        // For simplicity, just show PDF dialog (most common case)
        if (!failedPaths.isEmpty()) {
            showPdfExportDialog(failedPaths);
        }
    });
    
    dialog.exec();
    
    // Dismiss the progress widget after dialog is closed
    if (m_exportProgressWidget) {
        m_exportProgressWidget->dismiss(true);
    }
}

// =============================================================================
// Batch Import (Phase 3)
// =============================================================================

void Launcher::importFiles(const QStringList& snbxFiles)
{
    performBatchImport(snbxFiles);
}

void Launcher::performBatchImport(const QStringList& snbxFiles, const QString& destDir)
{
    if (snbxFiles.isEmpty()) {
        return;
    }
    
    // Determine destination directory
    QString importDestDir = destDir;
    if (importDestDir.isEmpty()) {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
        // Android/iOS: Use app data location for imports
        importDestDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/notebooks";
#else
        // Desktop: Documents/SpeedyNote. On HarmonyOS this resolves to app storage
        // instead when the device has no reachable Documents folder, which is every
        // tablet -- importing into Documents there fails at the first write.
        importDestDir = PlatformPaths::notebooksDirectory();
#endif
    }
    QDir().mkpath(importDestDir);
    
    // Setup import options
    BatchOps::ImportOptions options;
    options.destDir = importDestDir;
    options.addToLibrary = true;  // Always add to library so they appear in timeline
    options.overwrite = false;    // Don't overwrite existing
    
    // Show progress for imports
    int total = static_cast<int>(snbxFiles.size());
    int current = 0;
    
    // Progress callback (with null check for safety)
    auto progressCallback = [this, &current, total](int cur, int tot, const QString& file, const QString& /*status*/) {
        Q_UNUSED(tot)
        current = cur;
        if (m_exportProgressWidget) {
            QString displayName = QFileInfo(file).completeBaseName();
            m_exportProgressWidget->showProgress(displayName, cur, total, 0);
        }
    };
    
    // Show initial progress
    if (m_exportProgressWidget) {
        if (total == 1) {
            QString displayName = QFileInfo(snbxFiles.first()).completeBaseName();
            m_exportProgressWidget->showProgress(displayName, 1, 1, 0);
        } else {
            m_exportProgressWidget->showProgress(tr("Importing..."), 0, total, 0);
        }
    }
    
    // Run import (synchronous for now - imports are typically fast)
    // For very large imports, this could be moved to a background thread
    BatchOps::BatchResult result = BatchOps::importSnbxBatch(snbxFiles, options, progressCallback);
    
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    // Clean up source .snbx files from temp directories after import
    QString importsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/imports";
    QString inboxDir  = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/Inbox";
    for (const QString& snbxFile : snbxFiles) {
        if (snbxFile.startsWith(importsDir) || snbxFile.startsWith(inboxDir)) {
            QFile::remove(snbxFile);
        }
    }
#endif
    
    // Store result for details dialog
    m_lastExportResult = result;
    m_lastExportOutputDir = importDestDir;
    
    // Show completion
    if (m_exportProgressWidget) {
        m_exportProgressWidget->showComplete(result.successCount, result.errorCount, result.skippedCount);
    }
    
    // Show system notification for import completion
    if (SystemNotification::isAvailable()) {
        QString title;
        QString message;
        bool success = (result.errorCount == 0);
        
        if (result.errorCount == 0 && result.skippedCount == 0) {
            title = tr("Import Complete");
            message = tr("%n notebook(s) imported successfully", "", result.successCount);
        } else if (result.errorCount > 0) {
            title = tr("Import Completed with Errors");
            message = tr("%1 succeeded, %2 failed").arg(result.successCount).arg(result.errorCount);
            if (result.skippedCount > 0) {
                message += tr(", %1 skipped").arg(result.skippedCount);
            }
        } else {
            title = tr("Import Complete");
            message = tr("%1 imported, %2 skipped").arg(result.successCount).arg(result.skippedCount);
        }
        
        SystemNotification::showImportNotification(title, message, success);
    }
    
    // Refresh views to show newly imported notebooks
    if (result.successCount > 0) {
        // Force reload of timeline and starred views
        if (m_timelineModel) {
            m_timelineModel->reload();
        }
        if (m_starredView) {
            m_starredView->reload();
        }
        
        // If only one notebook was imported, open it directly
        if (snbxFiles.size() == 1 && result.successCount == 1 && !result.results.isEmpty()) {
            QString importedPath = result.results.first().outputPath;
            if (!importedPath.isEmpty() && QDir(importedPath).exists()) {
                emit notebookSelected(importedPath);
            }
        }
    }
}

// HarmonyOS joins this for the same reason Android needed it: PDFs picked from
// outside the sandbox are copied into app storage, so they are ours to delete along
// with the notebook. See HarmonyPdfImport and SandboxPdfOwnership.
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
// The notebooks that will still exist after this deletion, whose imported PDFs must
// therefore be left alone.
//
// The library is the main source, but app storage is scanned as well, because a
// notebook that is on disk and missing from the library index still opens and still
// needs its PDF -- and if the index is ever lost or rebuilt, every notebook is in
// that state at once. Erring towards keeping a file only wastes space; erring the
// other way blanks the pages of a notebook we were not asked to touch.
QStringList Launcher::survivingNotebookBundles(const QStringList& bundlesBeingDeleted)
{
    QSet<QString> excluded;
    for (const QString& path : bundlesBeingDeleted) {
        excluded.insert(QDir::cleanPath(path));
    }

    QStringList survivors;
    const auto add = [&](const QString& bundlePath) {
        const QString clean = QDir::cleanPath(bundlePath);
        if (!excluded.contains(clean) && !survivors.contains(clean)) {
            survivors << clean;
        }
    };

    const QList<NotebookInfo> tracked = NotebookLibrary::instance()->recentNotebooks();
    for (const NotebookInfo& notebook : tracked) {
        add(notebook.bundlePath);
    }

    const QStringList onDisk = SandboxPdfOwnership::bundlesInDirectories(
        {QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
             + QStringLiteral("/notebooks")});
    for (const QString& bundlePath : onDisk) {
        add(bundlePath);
    }

    return survivors;
}
#endif


// ============================================================================
// WebDAV Sync
// ============================================================================

void Launcher::setupSyncUi()
{
    auto* manager = Sync::WebDavSyncManager::instance();

    connect(manager, &Sync::WebDavSyncManager::syncStarted, this,
            [this](Sync::Trigger) {
                if (m_syncBtn) {
                    m_syncBtn->setEnabled(false);
                }
                if (m_syncStatusLabel) {
                    m_syncStatusLabel->setText(tr("Syncing..."));
                }
                if (m_contentSyncLabel) {
                    m_contentSyncLabel->setText(tr("Syncing..."));
                }
            });

    connect(manager, &Sync::WebDavSyncManager::syncProgress, this,
            [this](const Sync::SyncProgress& progress) {
                if (progress.detail.isEmpty()) {
                    return;
                }
                if (m_syncStatusLabel) {
                    m_syncStatusLabel->setText(progress.detail);
                }
                // Long PDF names wrap here instead of being cut off, and this
                // label stays visible when the sidebar is collapsed.
                if (m_contentSyncLabel) {
                    m_contentSyncLabel->setText(progress.detail);
                }
            });

    connect(manager, &Sync::WebDavSyncManager::syncFinished, this,
            [this](const Sync::SyncSummary& summary) {
                if (m_syncBtn) {
                    m_syncBtn->setEnabled(true);
                }
                // A sync can add notebooks (downloads) or remove them (server
                // deletions), so the visible lists must be rebuilt.
                if (m_timelineModel) {
                    m_timelineModel->reload();
                }
                if (m_starredView) {
                    m_starredView->reload();
                }
                if (!m_syncStatusLabel) {
                    return;
                }
                if (summary.cancelled) {
                    m_syncStatusLabel->setText(tr("Sync cancelled"));
                } else if (!summary.error.isEmpty()) {
                    m_syncStatusLabel->setText(tr("Sync failed"));
                } else if (!summary.warnings.isEmpty()) {
                    m_syncStatusLabel->setText(
                        tr("Synced with warnings at %1").arg(QTime::currentTime().toString(
                            QStringLiteral("HH:mm"))));
                } else {
                    m_syncStatusLabel->setText(
                        tr("Synced at %1").arg(QTime::currentTime().toString(
                            QStringLiteral("HH:mm"))));
                }
                if (m_contentSyncLabel) {
                    m_contentSyncLabel->setText(m_syncStatusLabel->text());
                }
            });

    connect(manager, &Sync::WebDavSyncManager::settingsChanged, this,
            [this]() { updateSyncStatusLabel(); });

    updateSyncStatusLabel();
}

void Launcher::openWebDavSettings()
{
    if (m_webDavDialog) {
        m_webDavDialog->raise();
        m_webDavDialog->activateWindow();
        return;
    }

    auto* dialog = new WebDavSettingsDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    m_webDavDialog = dialog;
    connect(dialog, &QDialog::accepted, this, [this]() { updateSyncStatusLabel(); });

#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS) || defined(Q_OS_HARMONY)
    // A modal exec() started from a touch handler can leave the dialog
    // unmapped on tablets: the app waits in a nested loop with nothing
    // visible. Show it without blocking instead, and do it after the touch
    // event has been delivered so no window work happens inside the handler.
    QTimer::singleShot(0, dialog, [dialog]() {
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        // Android sometimes keeps the new window behind the activity's window
        // until something else touches the window stack; raise it once more
        // after the show has been processed.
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

void Launcher::setFolderFilter(const QString& folder)
{
    m_folderFilter = folder;
    if (m_timelineModel) {
        m_timelineModel->setFolderFilter(folder);
    }
    const bool filtering = !folder.isEmpty();
    if (m_folderBackBtn) {
        m_folderBackBtn->setVisible(filtering);
        const bool nested = folder.contains(QLatin1Char('/'));
        m_folderBackBtn->setText(nested ? tr("\u2039 Up") : tr("\u2039 All notebooks"));
        m_folderBackBtn->setToolTip(nested ? tr("Go to the parent folder")
                                           : tr("Leave this folder"));
    }
    rebuildBreadcrumb(folder);
    if (m_folderTree) {
        const QSignalBlocker blocker(m_folderTree);
        QTreeWidgetItemIterator it(m_folderTree);
        bool matched = false;
        while (*it) {
            if ((*it)->data(0, Qt::UserRole).toString() == folder) {
                m_folderTree->setCurrentItem(*it);
                matched = true;
                break;
            }
            ++it;
        }
        if (!matched && m_folderTree->topLevelItemCount() > 0) {
            m_folderTree->setCurrentItem(m_folderTree->topLevelItem(0));
        }
    }

}

void Launcher::showFolderTreeMenu(const QPoint& pos)
{
    if (!m_folderTree) {
        return;
    }
    QTreeWidgetItem* item = m_folderTree->itemAt(pos);
    const QString path = item ? item->data(0, Qt::UserRole).toString() : QString();

    QMenu menu(this);
    ThemeColors::styleMenu(&menu, isDarkMode());

    QAction* newChild = menu.addAction(item ? tr("New sub-folder…") : tr("New folder…"));
    connect(newChild, &QAction::triggered, this, [this, path]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"),
                                                   QLineEdit::Normal, QString(), &ok);
        if (!ok || name.trimmed().isEmpty()) {
            return;
        }
        const QString full = path.isEmpty() ? name.trimmed()
                                            : path + QLatin1Char('/') + name.trimmed();
        NotebookLibrary::instance()->createStarredFolder(full);
    });

    if (!path.isEmpty()) {
        QAction* rename = menu.addAction(tr("Rename…"));
        connect(rename, &QAction::triggered, this, [this, path]() {
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("Rename Folder"),
                                                       tr("New path:"), QLineEdit::Normal,
                                                       path, &ok);
            if (!ok || name.trimmed().isEmpty() || name.trimmed() == path) {
                return;
            }
            if (!NotebookLibrary::instance()->renameStarredFolder(path, name.trimmed())) {
                QMessageBox::warning(this, tr("Rename Folder"),
                                     tr("Could not rename to \"%1\".").arg(name.trimmed()));
            }
        });
        QAction* remove = menu.addAction(tr("Delete…"));
        connect(remove, &QAction::triggered, this, [this, path]() {
            const auto answer = QMessageBox::question(
                this, tr("Delete Folder"),
                tr("Delete \"%1\" and its sub-folders?\n\nThe notebooks inside become "
                   "unfiled.").arg(path),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer == QMessageBox::Yes) {
                NotebookLibrary::instance()->deleteStarredFolder(path);
            }
        });
    }
    execMenuAt(menu, m_folderTree->viewport()->mapToGlobal(pos));
}

bool Launcher::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != m_folderTree) {
        return QMainWindow::eventFilter(watched, event);
    }
    // Dropping on the tree moves things: a folder onto another folder becomes
    // its child, a notebook card from the list is filed there.
    auto targetPath = [this](const QPoint& pos) {
        QTreeWidgetItem* item = m_folderTree->itemAt(pos);
        return item ? item->data(0, Qt::UserRole).toString() : QString();
    };
    switch (event->type()) {
    case QEvent::DragEnter:
    case QEvent::DragMove: {
        auto* drop = static_cast<QDropEvent*>(event);
        const bool folder = drop->mimeData()->hasFormat(
            QStringLiteral("application/x-speedynote-folder"));
        const bool notebook = drop->mimeData()->hasFormat(
            QStringLiteral("application/x-speedynote-notebook"));
        if (!folder && !notebook) {
            return false;
        }
        if (folder) {
            const QString source = QString::fromUtf8(drop->mimeData()->data(
                QStringLiteral("application/x-speedynote-folder")));
            const QString target = targetPath(drop->position().toPoint());
            if (target == source || target.startsWith(source + QLatin1Char('/'))) {
                drop->ignore();
                return true;
            }
        }
        drop->setDropAction(Qt::MoveAction);
        drop->accept();
        return true;
    }
    case QEvent::Drop: {
        auto* drop = static_cast<QDropEvent*>(event);
        const QString target = targetPath(drop->position().toPoint());
        if (drop->mimeData()->hasFormat(QStringLiteral("application/x-speedynote-notebook"))) {
            const QString bundle = QString::fromUtf8(drop->mimeData()->data(
                QStringLiteral("application/x-speedynote-notebook")));
            NotebookLibrary::instance()->setStarredFolder(bundle, target);
        } else if (drop->mimeData()->hasFormat(
                       QStringLiteral("application/x-speedynote-folder"))) {
            const QString source = QString::fromUtf8(drop->mimeData()->data(
                QStringLiteral("application/x-speedynote-folder")));
            const QString leaf = source.section(QLatin1Char('/'), -1);
            const QString destination =
                target.isEmpty() ? leaf : target + QLatin1Char('/') + leaf;
            NotebookLibrary::instance()->renameStarredFolder(source, destination);
        } else {
            return false;
        }
        drop->setDropAction(Qt::MoveAction);
        drop->accept();
        return true;
    }
    default:
        break;
    }
    return QMainWindow::eventFilter(watched, event);
}

void Launcher::rebuildFolderTree()
{
    if (!m_folderTree) {
        return;
    }
    const QString selected = m_folderFilter;

    QSignalBlocker blocker(m_folderTree);
    m_folderTree->clear();

    auto* all = new QTreeWidgetItem(m_folderTree);
    all->setText(0, tr("All notebooks"));
    all->setIcon(0, style()->standardIcon(QStyle::SP_DirHomeIcon));
    all->setData(0, Qt::UserRole, QString());

    QHash<QString, QTreeWidgetItem*> items;
    QStringList folders = NotebookLibrary::instance()->starredFolders();
    std::sort(folders.begin(), folders.end());
    for (const QString& path : folders) {
        const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
        const QString parent = slash > 0 ? path.left(slash) : QString();
        auto* item = parent.isEmpty() || !items.contains(parent)
            ? new QTreeWidgetItem(m_folderTree)
            : new QTreeWidgetItem(items.value(parent));
        item->setText(0, path.section(QLatin1Char('/'), -1));
        item->setIcon(0, style()->standardIcon(QStyle::SP_DirIcon));
        item->setData(0, Qt::UserRole, path);
        int count = 0;
        for (const NotebookInfo& info : NotebookLibrary::instance()->recentNotebooks()) {
            if (info.starredFolder == path) {
                ++count;
            }
        }
        item->setText(1, count > 0 ? QString::number(count) : QString());
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        items.insert(path, item);
    }
    m_folderTree->expandAll();

    // Keep the tree pointing at whatever the content pane shows.
    if (selected.isEmpty()) {
        m_folderTree->setCurrentItem(all);
    } else if (QTreeWidgetItem* item = items.value(selected)) {
        m_folderTree->setCurrentItem(item);
        m_folderTree->scrollToItem(item);
    }
}

void Launcher::rebuildBreadcrumb(const QString& folder)
{
    if (!m_folderCrumbContainer || !m_folderCrumbLayout) {
        return;
    }
    while (QLayoutItem* item = m_folderCrumbLayout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->deleteLater();
        }
        delete item;
    }

    auto addCrumb = [this](const QString& label, const QString& path, bool current) {
        auto* button = new QToolButton(m_folderCrumbContainer);
        button->setText(label);
        button->setAutoRaise(true);
        button->setCursor(Qt::PointingHandCursor);
        QFont font = button->font();
        font.setBold(current);
        button->setFont(font);
        button->setEnabled(!current);
        button->setToolTip(path);
        connect(button, &QToolButton::clicked, this,
                [this, path]() { setFolderFilter(path); });
        m_folderCrumbLayout->addWidget(button);
    };

    if (folder.isEmpty()) {
        m_folderCrumbContainer->setVisible(false);
        return;
    }

    const QStringList parts = folder.split(QLatin1Char('/'));
    QString prefix;
    for (int i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            auto* separator = new QLabel(QStringLiteral("\u203A"), m_folderCrumbContainer);
            separator->setEnabled(false);
            m_folderCrumbLayout->addWidget(separator);
        }
        prefix = prefix.isEmpty() ? parts.at(i) : prefix + QLatin1Char('/') + parts.at(i);
        addCrumb(parts.at(i), prefix, i == parts.size() - 1);
    }
    m_folderCrumbContainer->setVisible(true);
}

void Launcher::updateSyncStatusLabel()
{
    if (!m_syncStatusLabel) {
        return;
    }
    auto* manager = Sync::WebDavSyncManager::instance();
    if (!manager->isEnabled()) {
        m_syncStatusLabel->setText(tr("Sync is off"));
        if (m_contentSyncLabel) {
            m_contentSyncLabel->setText(m_syncStatusLabel->text());
        }
        return;
    }
    if (!manager->isConfigured()) {
        m_syncStatusLabel->setText(tr("WebDAV not configured"));
        if (m_contentSyncLabel) {
            m_contentSyncLabel->setText(m_syncStatusLabel->text());
        }
        return;
    }

    const Sync::WebDavSettings settings = manager->settings();
    QString text = settings.url.host();
    if (settings.intervalMinutes > 0) {
        text += tr("\nEvery %1 min").arg(settings.intervalMinutes);
    }
    m_syncStatusLabel->setText(text);
    if (m_contentSyncLabel) {
        m_contentSyncLabel->setText(text);
    }
}
