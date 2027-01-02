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
#include "../objects/ImageObject.h"
#include "../objects/LinkObject.h"
#include "../objects/OcrTextObject.h"  // Phase 1D: OCR text object deletion
#include "../objects/TextBoxObject.h"
#include "../ui/banners/MissingPdfBanner.h"  // Phase R.3: Missing PDF notification
#include "../ui/panels/LinkObjectBar.h"
#include "../ui/panels/InlineTextBoxEditor.h"
#include "../ui/panels/TextBoxFormatBar.h"
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#include "../ui/widgets/ActionBarButton.h"
#include "../gpu/GpuRenderingStatus.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "../gpu/GpuBackgroundItem.h"
#include "../gpu/GpuOverlayWidget.h"
#endif
#ifdef Q_OS_IOS
#include "../ios/IOSTouchTracker.h"
#endif

// App-wide laser preference (defined out of line: nested struct with default
// member initializers cannot be instantiated inside the enclosing class body).
DocumentViewport::LaserConfig DocumentViewport::s_laserConfig;
bool DocumentViewport::s_laserFrameCacheEnabled = true;
#include "../../markdown/qmarkdowntextedit.h"

#include <QPainter>
#include <QPainterPath>
#include <QRegion>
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
#include <QThread>    // GUI-thread check when caching GPU scene revisions
#include <cstdlib>    // For std::malloc / std::free in the GPU raster pool
#include <cstring>    // For std::memcpy in makeGpuTileWritable
#include <mutex>
#include <QClipboard>     // For clipboard access (O2.4)
#include <QGuiApplication> // For clipboard access (O2.4)
#include <QFileInfo>
#include <QImageReader>
#include <QMimeData>      // For clipboard content type check (O2.4)
#include <QSettings>      // Lasso mode persistence
#include <QCryptographicHash>  // Universal paste clipboard fingerprint
#include "PageTransferMime.h"

#include <QUrl>              // For URL handling (Phase C.4.3)

// ===== Constants =====

// PDF_TO_PAGE_SCALE / PAGE_TO_PDF_SCALE live in ViewportObjectHelpers.h

/**
 * @brief Whether an object is an annotation: a link that marks text.
 *
 * Its geometry belongs to the text it marks, which is why it refuses to be
 * dragged, resized or rotated. A link with an empty region is a standalone
 * icon rather than an annotation, and moves as freely as any other object.
 */
// isAnnotation() lives in ViewportObjectHelpers.h (shared with the split
// object-selection translation unit).

// When one clipboard carries BOTH an image and plain text (Excel/Word cells,
// rich text copied from a browser), prefer text by default. A bare screenshot
// carries no text, so it still pastes as an image. The choice is a setting so
// users who routinely paste mixed image+text can flip it back to image-first.
bool DocumentViewport::pastePrefersText(const QMimeData* mimeData)
{
    if (!mimeData || !mimeData->hasText()
        || mimeData->text().trimmed().isEmpty())
        return false;
    QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
    const bool textOverImage =
        settings.value(QStringLiteral("clipboard/textOverImage"), true).toBool();
    if (!textOverImage && mimeData->hasImage())
        return false;  // explicit "image first" preference
    return true;
}

// Pasted text gets a content-sized box instead of the fixed click-creation
// width: measure the widest pasted line with the very font the box will use,
// add the layout padding, then clamp to the page (or a sane edgeless cap).
qreal DocumentViewport::pastedTextWidth(
    const QString& text,
    const TextBoxObject::DefaultTextStyle& style,
    qreal maxWidth)
{
    const qreal cap = qMax<qreal>(TextBoxObject::MINIMUM_WIDTH, maxWidth);
    const qreal size = style.fontSize > 0.0
        ? style.fontSize : TextBoxObject::DEFAULT_BASE_FONT_SIZE;
    const QFont font = TextBoxObject::resolveFont(
        style.fontFamily, qMax(1, qRound(size)));
    const QFontMetricsF metrics(font);

    qreal widest = 0.0;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        // Windows clipboard text uses CRLF; strip the CR so it does not skew
        // the measured advance.
        QString clean = line;
        while (clean.endsWith(QLatin1Char('\r')))
            clean.chop(1);
        widest = qMax(widest, metrics.horizontalAdvance(clean));
    }
    const qreal measured = qCeil(
        widest + 2.0 * TextBoxObject::CONTENT_PADDING);
    const qreal result = qBound(TextBoxObject::MINIMUM_WIDTH, measured, cap);
    return std::isfinite(result) ? result
                                 : TextBoxObject::DEFAULT_CREATION_WIDTH;
}

// First local file URL that Qt can actually decode as an image. Guards the
// paste paths against copying a .txt/.docx/.xlsx file URL and silently
// treating it as an image (and returning true, swallowing the text branch).
QString DocumentViewport::firstReadableImagePath(const QMimeData* mimeData)
{
    if (!mimeData || !mimeData->hasUrls())
        return QString();
    for (const QUrl& url : mimeData->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString filePath = url.toLocalFile();
        if (filePath.isEmpty() || !QFileInfo::exists(filePath))
            continue;
        QImageReader reader(filePath);
        if (reader.canRead())
            return filePath;
    }
    return QString();
}

bool DocumentViewport::textPressEditsExistingBox(
    ObjectInsertMode insertMode,
    bool hitExistingTextBox,
    Qt::MouseButton button,
    PointerEvent::Source source,
    Qt::KeyboardModifiers modifiers)
{
    // Only the Text insertion mode participates; Image/Link keep their
    // create-on-click behaviour untouched.
    if (insertMode != ObjectInsertMode::Text)
        return false;
    if (!hitExistingTextBox)
        return false;
    // Deliberate stacking escape hatch: right click or Ctrl+click forces a
    // new box even on top of an existing one.
    if (modifiers & Qt::ControlModifier)
        return false;
    if (source == PointerEvent::Mouse && button == Qt::RightButton)
        return false;
    return true;
}

// Note: eventMatchesAction() helper was removed - all keyboard shortcuts
// are now handled by MainWindow's QShortcut system for focus-independent operation.

// Static clipboard storage shared across all DocumentViewport instances
DocumentViewport::StrokeClipboard DocumentViewport::s_clipboard;
QList<QJsonObject> DocumentViewport::s_objectClipboard;
QMap<QString, DocumentViewport::ClipboardImageAsset>
    DocumentViewport::s_objectClipboardAssets;

// Universal paste arbitration stamps (see header comment)
qint64 DocumentViewport::s_internalClipboardStamp = 0;
qint64 DocumentViewport::s_systemClipboardStamp = 0;
qint64 DocumentViewport::s_internalCopyEchoGuardUntil = 0;
QString DocumentViewport::s_internalCopyEchoText;
QByteArray DocumentViewport::s_systemClipboardFingerprint;


// ===== Constructor & Destructor =====

DocumentViewport::DocumentViewport(QWidget* parent)
    : QWidget(parent)
{
    // Enable mouse tracking for hover effects (future)
    setMouseTracking(true);
    
    // Accept tablet events
    setAttribute(Qt::WA_TabletTracking, true);
    
    // Enable touch events for touch gesture support (pan, zoom)
    // Note: Touch-synthesized mouse events are still rejected in mouse handlers
    // to prevent touch from triggering drawing (drawing is stylus/mouse only)
    setAttribute(Qt::WA_AcceptTouchEvents, true);
    
    // Plan D2: accept cross-document page-transfer drops onto the canvas.
    setAcceptDrops(true);
    
    // Set focus policy for keyboard shortcuts
    setFocusPolicy(Qt::StrongFocus);
    
    // This widget is a drawing canvas, not a text input field.
    // Explicitly disable input method so that setFocus() on Android doesn't
    // ping the InputMethodManager (which adds ~50-100ms latency on slow devices).
    setAttribute(Qt::WA_InputMethodEnabled, false);
    
    // Performance: we paint the entire widget ourselves (background + pages), so tell Qt
    // not to auto-erase before paintEvent. This eliminates a redundant full-screen fill
    // per frame, which matters on Android where each pixel write goes through an extra
    // buffer copy to the Surface.
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAutoFillBackground(false);
    
    // Lasso selection mode is a global preference persisted by setLassoMode()
    // and seeded here so a fresh viewport starts in the user's chosen mode.
    {
        QSettings settings("SpeedyNote", "App");
        const int mode = settings.value("lasso/mode", 0).toInt();
        m_lassoMode = (mode == 1) ? LassoMode::Rectangle : LassoMode::Freeform;
    }
    
    // PDF preload timer - debounces preload requests during rapid scrolling
    m_pdfPreloadTimer = new QTimer(this);
    m_pdfPreloadTimer->setSingleShot(true);
    connect(m_pdfPreloadTimer, &QTimer::timeout, this, &DocumentViewport::doAsyncPdfPreload);

    m_objectGeometryFeedbackTimer = new QTimer(this);
    m_objectGeometryFeedbackTimer->setSingleShot(true);
    m_objectGeometryFeedbackTimer->setInterval(900);
    connect(m_objectGeometryFeedbackTimer, &QTimer::timeout, this, [this]() {
        const QRect dirty = m_objectGeometryFeedbackAnchor
            .adjusted(-16.0, -16.0, 260.0, 80.0).toAlignedRect();
        m_objectGeometryFeedbackText.clear();
        m_objectGeometryFeedbackAnchor = QRectF();
        update(dirty);
    });
    connect(this, &DocumentViewport::zoomChanged, this,
            [this]() {
        updateInlineTextEditorGeometry();
        updateTextBoxFormatBarGeometry();
        updateLinkObjectBarGeometry();
        updateAddPageButtonGeometry();
    });
    connect(this, &DocumentViewport::panChanged, this,
            [this]() {
        updateInlineTextEditorGeometry();
        updateTextBoxFormatBarGeometry();
        updateLinkObjectBarGeometry();
        updateAddPageButtonGeometry();
    });
    connect(this, &DocumentViewport::objectSelectionChanged,
            this, &DocumentViewport::syncTextBoxFormatBar);
    connect(this, &DocumentViewport::textBoxLayoutCommitted,
            this, &DocumentViewport::syncTextBoxFormatBar);
    // Temporary laser ink is tied to the visible page: clear it on page change.
    connect(this, &DocumentViewport::currentPageChanged,
            this, [this]() { clearLaserOverlay(); });

    connect(this, &DocumentViewport::objectSelectionChanged,
            this, &DocumentViewport::syncLinkObjectBar);
    // Slot contents can change without the selection changing (adding a URL or
    // markdown note, clearing a slot), so the buttons need this second trigger.
    connect(this, &DocumentViewport::linkSlotsChanged,
            this, &DocumentViewport::syncLinkObjectBar);

    // Scroll-settle timer (SP1) - defers heavy housekeeping (preload/evict) until
    // the immediate-pan route (wheel/touchpad/scroll-bar) stops for a beat.
    m_scrollSettleTimer = new QTimer(this);
    m_scrollSettleTimer->setSingleShot(true);
    m_scrollSettleTimer->setInterval(SCROLL_SETTLE_MS);
    connect(m_scrollSettleTimer, &QTimer::timeout, this, &DocumentViewport::onScrollSettled);
    m_scrollActivityClock.invalidate();
    m_gpuScrollDrainClock.invalidate();
    
    // Gesture timeout timer - fallback for detecting gesture end (zoom or pan)
    m_gestureTimeoutTimer = new QTimer(this);
    m_gestureTimeoutTimer->setSingleShot(true);
    connect(m_gestureTimeoutTimer, &QTimer::timeout, this, &DocumentViewport::onGestureTimeout);
    
    // Touch gesture handler (encapsulates pan/zoom/tap logic)
    m_touchHandler = new TouchGestureHandler(this, this);

    // v56: inertia for the Zoom Window finger pan (same feel as normal page
    // scrolling). The Zoom Window has its own touch state machine so the page
    // keeps panning with inertia while a single finger scrolls it.
    m_zoomTouchInertiaTimer = new QTimer(this);
    m_zoomTouchInertiaTimer->setTimerType(Qt::PreciseTimer);
    m_zoomTouchInertiaTimer->setInterval(16);
    connect(m_zoomTouchInertiaTimer, &QTimer::timeout,
            this, &DocumentViewport::stepZoomTouchInertia);
    
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    // Handle app suspend/resume (screen lock, home button, etc.)
    // Resets touch state when app returns to foreground to fix gesture reliability
    connect(qApp, &QGuiApplication::applicationStateChanged,
            this, &DocumentViewport::onApplicationStateChanged);
#endif
    
    // Focus-cache rebuild debounce. When the user is panning or zooming we
    // skip Focus tier (cache-free Direct render) so we don't rebuild the
    // viewport-clipped pixmap every frame. After 150 ms of stillness we
    // clear the suspend flag and trigger one more paint that lets the focus
    // cache build (and stays built across subsequent stationary paints).
    m_focusRebuildTimer = new QTimer(this);
    m_focusRebuildTimer->setSingleShot(true);
    connect(m_focusRebuildTimer, &QTimer::timeout, this, [this]() {
        m_focusCacheSuspended = false;
        if (m_zoomSnapshotActive) {
            // v61: the rapid zoom run ended - drop the scaled snapshot
            // and repaint the settled frame crisp from the real caches.
            endZoomSnapshotSession();
            return;
        }
        // A snapshot cache kept past a jump (without an active session) is
        // released once the view has settled for a beat.
        if (!m_gestureSnapshots.isEmpty()) {
            clearGestureContentSnapshots();
        }
        update();
    });

    // Tablet hover timer - detects when stylus leaves viewport by timeout
    // When stylus hovers to another widget, we stop receiving TabletMove events.
    // This timer fires if no tablet hover event received within the interval.
    m_tabletHoverTimer = new QTimer(this);
    m_tabletHoverTimer->setSingleShot(true);
    m_tabletHoverTimer->setInterval(100);  // 100ms - short enough to feel responsive
    connect(m_tabletHoverTimer, &QTimer::timeout, this, [this]() {
        // No tablet hover event received - stylus must have left
        if (m_pointerInViewport && !m_pointerActive) {
            m_pointerInViewport = false;
            
            // Trigger repaint to hide eraser cursor
            // Use elliptical region to match circular cursor shape
            // Use toAlignedRect() to properly round floating-point to integer coords
            if (m_currentTool == ToolType::Eraser || m_hardwareEraserActive) {
                const qreal eraserRadius = eraserRadiusViewportPixels()
                                           + ERASER_CURSOR_REPAINT_PAD;
                QRectF cursorRectF(m_lastPointerPos.x() - eraserRadius, m_lastPointerPos.y() - eraserRadius,
                                   eraserRadius * 2, eraserRadius * 2);
                update(QRegion(cursorRectF.toAlignedRect(), QRegion::Ellipse));
            }
        }
    });
    
    // Initialize PDF cache capacity based on default layout mode
    updatePdfCacheCapacity();

    // Text-box formatting widgets are created on demand (syncTextBoxFormatBar /
    // startInlineTextEdit). They used to be prewarmed on the first idle turn,
    // but TextBoxFormatBar's QFontComboBox enumerates the platform font
    // database on construction, adding ~10 ms to every document open even when
    // the session never touches a text box.

    // Default-on release builds defer the GPU canvas: the first frame paints
    // on the CPU path immediately and the Qt Quick scene graph warms up once
    // the viewport is idle (see initGpuBackgroundDeferred). Explicit
    // SPEEDYNOTE_GPU=1 / =0 and opt-in developer builds keep the eager path.
    initGpuBackgroundDeferred();
    startZoomBenchIfRequested();
}

DocumentViewport::~DocumentViewport()
{
    m_gpuShuttingDown = true;
    clearGpuTiles();
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuItem) {
        m_gpuItem->setViewport(nullptr);
    }
#endif
    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    commitInlineTextEdit();

    // Cancel any pending preload requests
    if (m_pdfPreloadTimer) {
        m_pdfPreloadTimer->stop();
    }
    
    // Stop gesture timer
    if (m_gestureTimeoutTimer) {
        m_gestureTimeoutTimer->stop();
    }
    
    // Stop tablet hover timer (prevents lambda firing during destruction)
    if (m_tabletHoverTimer) {
        m_tabletHoverTimer->stop();
    }

    // Stop focus-cache rebuild debounce (prevents lambda from firing during
    // destruction and dereferencing this).
    if (m_focusRebuildTimer) {
        m_focusRebuildTimer->stop();
    }
    
    // Stop touch handler gestures (including inertia timer)
    // Must happen before m_gesture.reset() to avoid accessing stale gesture state
    if (m_touchHandler) {
        m_touchHandler->setMode(TouchGestureMode::Disabled);
    }
    
    // Wait for and clean up any active async PDF watchers.
    // Must happen before clearing caches or m_document pointer, since the
    // finished-signal handlers access m_activePdfWatchers and m_pdfCacheMutex.
    cancelAndWaitForBackgroundThreads();
    
    // Clear gesture cached frame (releases memory)
    m_gesture.reset();
    
    // ========== MEMORY FIX: Explicit cache cleanup ==========
    // While these should be cleaned up automatically by member destructors,
    // explicitly clearing them before destruction ensures:
    // 1. Qt's implicit sharing is broken before any other cleanup
    // 2. Large allocations are freed in a deterministic order
    // 3. Any circular references are broken
    
    // Clear PDF cache (can be several MB for multi-page documents)
    {
        QMutexLocker locker(&m_pdfCacheMutex);
        m_pdfCache.clear();
        m_pdfCache.squeeze();  // Release excess capacity
    }
    
    // Clear selection/drag snapshot caches (can be full viewport-sized pixmaps)
    m_selectionBackgroundSnapshot = QPixmap();
    m_objectDragBackgroundSnapshot = QPixmap();
    m_dragObjectRenderedCache = QPixmap();
    
    // Clear stroke rendering caches
    m_selectionStrokeCache = QPixmap();
    m_lassoPathCache = QPixmap();
    m_currentStrokeCache = QPixmap();
    
    // Clear text/link caches
    m_textBoxCache.clear();
    m_textBoxCache.squeeze();
    m_linkCache.clear();
    m_linkCache.squeeze();
    
    // Clear undo/redo stacks (can hold stroke data)
    m_undoStack.clear();
    m_redoStack.clear();
    
    // Clear page layout cache
    m_pageYCache.clear();
    m_pageYCache.squeeze();
    
    // Clear document pointer to prevent any dangling access
    m_document = nullptr;
}

// ===== Document Management =====

void DocumentViewport::setDocument(Document* doc)
{
    if (m_document == doc) {
        return;
    }

    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    commitInlineTextEdit();
    // The session's target belongs to the outgoing document and the undo stacks
    // are cleared below, so there is nothing to commit into.
    discardHighlightAdjust();
    // Same reasoning: a position link is intra-document, so its armed origin
    // means nothing once the document changes.
    m_positionPairing.clear();
    
    // End any active gesture (cached frame is from old document)
    if (m_gesture.isActive()) {
        m_gesture.reset();
        m_gestureTimeoutTimer->stop();
    }
    m_backtickHeld = false;  // Reset key tracking for new document
    
    // An eraser gesture refers to the outgoing document and the undo stacks
    // are cleared below, so drop it rather than commit into them.
    cancelEraserGesture(false);

    // Cancel live object previews while their source objects are still valid,
    // then clear selection before changing m_document to avoid dangling access.
    cancelObjectPointerGesture();
    bool hadSelection = !m_selectedObjects.isEmpty();
    m_selectedObjects.clear();
    m_hoveredObject = nullptr;
    
    // Clear undo/redo stacks (actions refer to old document)
    bool hadUndo = canUndo();
    bool hadRedo = canRedo();
    m_undoStack.clear();
    m_redoStack.clear();
    
    m_document = doc;
    // Invalidate in-flight background PDF renders of the outgoing document.
    ++m_documentGeneration;
    // Document-space content tiles belong to the outgoing document.
    clearGpuTiles();
    m_gpuHandoffStrokes.clear();
    // v60: cached laser base frame belongs to the outgoing document.
    m_laserBaseCache = QPixmap();
    m_laserBaseCacheValid = false;
    m_laserLastBounds = QRect();
    m_laserOnlyUpdate = false;
    // Gesture snapshots belong to the outgoing document's pages.
    m_zoomSnapshotActive = false;
    m_lastPaintedPages.clear();
    clearGestureContentSnapshots();
    
    // Emit selection changed signal after document change
    if (hadSelection) {
        emit objectSelectionChanged();
    }
    
    // Emit signals if undo/redo availability changed
    if (hadUndo) emit undoAvailableChanged(false);
    if (hadRedo) emit redoAvailableChanged(false);
    
    // Invalidate caches for new document
    invalidatePdfCache();
    invalidatePageLayoutCache();
    
    // Phase A: Clear text selection (refers to old document's text boxes)
    bool hadTextSelection = m_textSelection.isValid();
    m_textSelection.clear();
    if (hadTextSelection) {
        emit textSelectionChanged(false);
    }
    clearTextBoxCache();
    clearLinkCache();  // Phase D.1
    // Drop OCR block cache so hit-testing doesn't reuse stale rects from the
    // previous document (also resets m_ocrBlockCacheTileVersion so the next
    // edgeless press forces a fresh rebuild against the new document's
    // tileLoadVersion stream).
    invalidateOcrBlockCache();
    
    // Reset view state
    m_zoomLevel = 1.0;
    m_panOffset = QPointF(0, 0);
    m_currentPageIndex = 0;
    m_needsPositionRestore = false;  // Reset deferred restore flag for new document
    m_edgelessPositionHistory.clear();  // Clear old position history for new document
    
    // Track if we need to defer update for edgeless position restore
    bool deferUpdateForEdgeless = false;
    
    // If document exists, restore last accessed page/position or set initial view
    if (m_document) {
        if (m_document->isEdgeless()) {
            // Phase 4: Restore edgeless position from document
            QPointF lastPos = m_document->edgelessLastPosition();
            
            // If there's a saved position, defer update and restore in showEvent
            // This ensures the first paint uses the correct pan offset
            if (!lastPos.isNull()) {
                deferUpdateForEdgeless = true;
                // NOTE: We can't calculate the correct pan offset here because
                // width() and height() may not be valid yet. Just set the flag
                // and let showEvent do the proper restore.
            }
            
            // If widget is already visible with valid dimensions, restore now
            // Otherwise mark for restore in showEvent/resizeEvent
            if (isVisible() && width() > 0 && height() > 0) {
                // Widget is visible with valid dimensions - restore now
                applyRestoredEdgelessPosition();
                // Don't set flag - we already restored
            } else {
                // Widget not yet visible - restore in showEvent/resizeEvent
                m_needsPositionRestore = true;
            }
        } else if (m_document->lastAccessedPage > 0) {
            m_currentPageIndex = qMin(m_document->lastAccessedPage, 
                                       m_document->pageCount() - 1);
            
            // Defer scrollToPage to next event loop iteration
            // This ensures the widget has correct dimensions before calculating scroll position
            if (m_currentPageIndex > 0) {
                QTimer::singleShot(0, this, [this, pageToRestore = m_currentPageIndex]() {
                    if (m_document && pageToRestore < m_document->pageCount()) {
                        scrollToPage(pageToRestore);
#ifdef SPEEDYNOTE_DEBUG
                        qDebug() << "Restored last accessed page:" << pageToRestore;
#endif
                    }
                });
            }
        } else {
            // New paged document: zoom to fit page width
            // Deferred to ensure widget has correct dimensions
            QTimer::singleShot(0, this, [this]() {
                if (m_document && !m_document->isEdgeless()) {
                    zoomToWidth();
                }
            });
        }
    }
    
    // Trigger repaint (skip for edgeless with saved position - restore will trigger it)
    if (!deferUpdateForEdgeless) {
        update();
    }
    
    // Emit signals
    emit zoomChanged(m_zoomLevel);
    emit panChanged(m_panOffset);
    emit currentPageChanged(m_currentPageIndex);
    emitScrollFractions();
    syncTextBoxFormatBar();
    syncLinkObjectBar();
    // Paged and edgeless documents disagree about whether the button exists at
    // all, so a document swap has to re-decide rather than just reposition.
    syncAddPageButton();
}

// ===== PDF source warning banner =====

void DocumentViewport::showPdfSourceWarning(int sourceCount, int affectedPages,
                                            const QString& singleSourceName,
                                            const QString& warningSignature,
                                            bool cloudDownloadAvailable)
{
    const int reserveBefore = topBannerReserve();

    m_pdfWarningSourceCount = sourceCount;
    m_pdfWarningAffectedPages = affectedPages;
    m_pdfWarningCloudAvailable = cloudDownloadAvailable;
    m_pdfWarningSingleName = singleSourceName;
    m_pdfWarningSignature = warningSignature;

    emit pdfWarningChanged();
    // Only when the strip genuinely appears or disappears. A re-show carrying
    // the same signature must not make top-anchored overlays jump.
    if (topBannerReserve() != reserveBefore) emit topBannerReserveChanged();
}

void DocumentViewport::hidePdfSourceWarning()
{
    const int reserveBefore = topBannerReserve();

    m_pdfWarningSignature.clear();
    m_dismissedPdfWarningSignature.clear();
    m_pdfWarningCloudAvailable = false;

    emit pdfWarningChanged();
    if (topBannerReserve() != reserveBefore) emit topBannerReserveChanged();
}

DocumentViewport::PdfWarning DocumentViewport::pdfWarning() const
{
    PdfWarning w;
    w.visible = !m_pdfWarningSignature.isEmpty()
             && m_dismissedPdfWarningSignature != m_pdfWarningSignature;
    w.sourceCount = m_pdfWarningSourceCount;
    w.affectedPages = m_pdfWarningAffectedPages;
    w.singleSourceName = m_pdfWarningSingleName;
    w.cloudDownloadAvailable = m_pdfWarningCloudAvailable;
    return w;
}

void DocumentViewport::dismissPdfSourceWarning()
{
    if (m_pdfWarningSignature.isEmpty()) return;
    if (m_dismissedPdfWarningSignature == m_pdfWarningSignature) return;

    m_dismissedPdfWarningSignature = m_pdfWarningSignature;

    emit pdfWarningChanged();
    emit topBannerReserveChanged();
}

int DocumentViewport::topBannerReserve() const
{
    // Derived from the state, not from the widget, which the viewport no longer
    // owns. Reporting a dismissed warning as gone while its slide-out is still
    // playing is deliberate: a top-anchored overlay settles in one move instead
    // of chasing the animation in either direction.
    return pdfWarning().visible ? MissingPdfBanner::BANNER_HEIGHT : 0;
}

// ===== Theme / Dark Mode =====

void DocumentViewport::setDarkMode(bool dark)
{
    if (m_isDarkMode == dark) {
        return;
    }
    
    m_isDarkMode = dark;
    
    // Cache background color to avoid recalculating on every paint
    // Dark mode: dark gray, Light mode: light gray
    // Unified gray colors: dark #4d4d4d (secondary), light #D0D0D0 (secondary)
    m_backgroundColor = dark ? QColor(0x4d, 0x4d, 0x4d) : QColor(0xD0, 0xD0, 0xD0);
    // The GPU canvas paints its own clear colour before the first scene graph
    // frame; keep it in step with the backdrop so switching theme (or the very
    // first paint in light mode) does not flash a stale dark rectangle.
    syncGpuClearColor();
    
    // Update palette for auto-fill background
    QPalette pal = palette();
    pal.setColor(QPalette::Window, m_backgroundColor);
    setPalette(pal);
    
    // PDF dark mode depends on overall dark mode — invalidate cache so pages
    // are re-rendered with or without lightness inversion.
    if (m_pdfDarkModeEnabled) {
        invalidatePdfCache();
    }

    if (m_textBoxFormatBar)
        m_textBoxFormatBar->setDarkMode(dark);
    if (m_linkObjectBar)
        m_linkObjectBar->setDarkMode(dark);
    if (m_addPageButton)
        m_addPageButton->setDarkMode(dark);
    if (m_inlineTextBoxEditor && m_inlineEditSession.active)
        updateInlineTextEditorGeometry();
    updateTextBoxFormatBarGeometry();
    updateLinkObjectBarGeometry();
    updateAddPageButtonGeometry();

    // Trigger repaint
    update();
}

void DocumentViewport::setPdfDarkModeEnabled(bool enabled)
{
    if (m_pdfDarkModeEnabled == enabled) {
        return;
    }
    m_pdfDarkModeEnabled = enabled;

    // Re-render cached PDF pages with/without inversion
    invalidatePdfCache();
    update();
}

void DocumentViewport::setSkipImageMasking(bool skip)
{
    if (m_skipImageMasking == skip) {
        return;
    }
    m_skipImageMasking = skip;

    if (m_isDarkMode && m_pdfDarkModeEnabled) {
        invalidatePdfCache();
        update();
    }
}

// ===== Layout =====

void DocumentViewport::setLayoutMode(LayoutMode mode)
{
    if (m_layoutMode == mode) {
        return;
    }
    
    // Before switching: get the page currently at viewport center
    int currentPage = m_currentPageIndex;
    qreal oldPageY = 0;
    if (m_document && !m_document->isEdgeless() && currentPage >= 0) {
        oldPageY = pagePosition(currentPage).y();
    }
    
    LayoutMode oldMode = m_layoutMode;
    m_layoutMode = mode;
    
    // Invalidate layout cache for new layout mode
    invalidatePageLayoutCache();
    
    // After switching: adjust vertical offset to keep same page visible
    if (m_document && !m_document->isEdgeless() && currentPage >= 0) {
        qreal newPageY = pagePosition(currentPage).y();
        
        // Adjust pan offset to compensate for page position change
        // Keep the same relative position within the viewport
        qreal yDelta = newPageY - oldPageY;
        m_panOffset.setY(m_panOffset.y() + yDelta);
        
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "Layout switch:" << (oldMode == LayoutMode::SingleColumn ? "1-col" : "2-col")
                 << "->" << (mode == LayoutMode::SingleColumn ? "1-col" : "2-col")
                 << "page" << currentPage << "yDelta" << yDelta;
#endif
    }
    
    // Update PDF cache capacity for new layout (Task 1.3.6)
    updatePdfCacheCapacity();
    
    // Recenter content horizontally for new layout width
    recenterHorizontally();
    
    // Recalculate layout and repaint
    clampPanOffset();
    // The button anchors to the last row, which is a different shape and place
    // in the other layout mode.
    updateAddPageButtonGeometry();
    update();
    emitScrollFractions();
}

void DocumentViewport::setPageGap(int gap)
{
    if (m_pageGap == gap) {
        return;
    }
    
    m_pageGap = qMax(0, gap);
    
    // Recalculate layout and repaint
    clampPanOffset();
    update();
    emitScrollFractions();
}

void DocumentViewport::setAutoLayoutEnabled(bool enabled)
{
    if (m_autoLayoutEnabled == enabled) {
        return;
    }
    
    m_autoLayoutEnabled = enabled;
    
    if (enabled) {
        // Immediately check if layout should change
        checkAutoLayout();
    } else {
        // When disabling auto mode, revert to single column
        setLayoutMode(LayoutMode::SingleColumn);
    }
}

void DocumentViewport::checkAutoLayout()
{
    // Only check if auto mode is enabled
    if (!m_autoLayoutEnabled) {
        return;
    }
    
    // Skip for edgeless documents (no pages)
    if (!m_document || m_document->isEdgeless()) {
        return;
    }
    
    // Skip if no pages
    if (m_document->pageCount() == 0) {
        return;
    }
    
    // Get typical page width from first page
    const Page* page = m_document->page(0);
    if (!page) {
        return;
    }
    
    // Calculate required width for 2-column layout (in viewport pixels)
    qreal pageWidth = page->size.width() * m_zoomLevel;
    qreal gapWidth = m_pageGap * m_zoomLevel;
    qreal requiredWidth = 2 * pageWidth + gapWidth;
    
    // Determine target layout mode
    LayoutMode targetMode = (width() >= requiredWidth) 
        ? LayoutMode::TwoColumn 
        : LayoutMode::SingleColumn;
    
    // Only switch if different (avoids redundant invalidation)
    if (targetMode != m_layoutMode) {
        setLayoutMode(targetMode);
    }
}

void DocumentViewport::recenterHorizontally()
{
    // Skip for edgeless documents
    if (!m_document || m_document->isEdgeless()) {
        return;
    }
    
    // Guard against zero zoom
    qreal zoomLevel = m_zoomLevel;
    if (zoomLevel <= 0) zoomLevel = 1.0;
    
    // Get content size in document coordinates
    QSizeF contentSize = totalContentSize();
    
    // Calculate viewport width in document coordinates
    qreal viewportWidth = width() / zoomLevel;
    
    if (contentSize.width() < viewportWidth) {
        // Case 1: Content is narrower than viewport - center it
        // Negative pan X shifts content to the right (toward center)
        qreal centeringOffset = (viewportWidth - contentSize.width()) / 2.0;
        m_panOffset.setX(-centeringOffset);
        emit panChanged(m_panOffset);
    } else {
        // Case 2: Viewport is narrower than content - clamp pan to valid range
        // This ensures we don't show empty space on one side while content
        // is still available on the other side
        
        // Minimum pan: 0 (left edge of content at left edge of viewport)
        // Maximum pan: content.width - viewport.width (right edge at right edge)
        qreal minX = 0.0;
        qreal maxX = contentSize.width() - viewportWidth;
        
        // Clamp current pan to this range (preserves user's horizontal scroll position
        // while preventing unnecessary empty space)
        qreal clampedX = qBound(minX, m_panOffset.x(), maxX);
        
        if (!qFuzzyCompare(m_panOffset.x(), clampedX)) {
            m_panOffset.setX(clampedX);
            emit panChanged(m_panOffset);
        }
    }
}

// ===== Document Change Notifications =====

void DocumentViewport::notifyDocumentStructureChanged()
{
    // Invalidate layout cache - page count or sizes changed
    invalidatePageLayoutCache();
    
    // The last page moved, and the count may have crossed zero in either
    // direction, so re-decide rather than just reposition.
    syncAddPageButton();
    
    // Trigger repaint to show new/removed pages
    update();
    
    // Emit scroll signals (scroll range may have changed)
    emitScrollFractions();
}

void DocumentViewport::notifyPdfChanged()
{
    invalidatePdfCache();
    update();
}

// ===== Tool State Management (Task 2.1) =====

void DocumentViewport::setCurrentTool(ToolType tool)
{
    // Any explicit tool pick (toolbar, shortcut, subtoolbar) ends the
    // post-paste temporary state; only the paste paths keep it alive.
    m_hasPrePasteTool = false;

    if (m_currentTool == tool) {
        return;
    }

    commitInlineTextEdit();
    // Adjust lives inside the Highlighter, so leaving that tool ends the
    // session. Commit rather than discard: every gesture in the session was
    // already applied to the mark, so dropping them would silently revert
    // visible work.
    if (m_adjustSession.active && m_currentTool == ToolType::Highlighter
        && tool != ToolType::Highlighter) {
        commitHighlightAdjust();
    }

    ToolType previousTool = m_currentTool;
    m_currentTool = tool;

    // Leaving the current tool also leaves PDF blank-band editing mode (the
    // toggle is re-armed by clicking the band button again).
    if (m_pdfGapEditMode && tool != previousTool) {
        setPdfGapEditMode(false);
    }
    
    // CR-2B-1: Disable straight line mode when switching to Eraser or Lasso
    // (straight lines only work with Pen and Marker)
    if ((tool == ToolType::Eraser || tool == ToolType::Lasso) && m_straightLineMode) {
        m_straightLineMode = false;
        emit straightLineModeChanged(false);
    }
    
    // Task 2.10.9: Clear lasso selection when switching away from Lasso tool
    if (previousTool == ToolType::Lasso && tool != ToolType::Lasso) {
        // Apply any pending transform before switching
        if (m_lassoSelection.isValid() && m_lassoSelection.hasTransform()) {
            applySelectionTransform();
        } else {
            clearLassoSelection();
        }
    }
    
    // Clear object selection and cancel creation when switching away from ObjectSelect tool.
    // Entering Adjust is the exception: it switches to the Highlighter precisely
    // in order to keep working on the annotation that is selected right now.
    if (previousTool == ToolType::ObjectSelect && tool != ToolType::ObjectSelect
        && !m_enteringAdjustMode) {
        clearObjectSelection();
    }
    
    // Cancel any in-progress eraser lasso when switching away from Eraser
    if (previousTool == ToolType::Eraser && tool != ToolType::Eraser) {
        // Whatever the eraser already removed must still be undoable even if
        // the release arrives after the tool changed (or never arrives).
        cancelEraserGesture();
        if (m_isDrawingEraserLasso) {
            m_isDrawingEraserLasso = false;
            m_eraserLassoPageIndex = -1;
            m_lassoPath.clear();
            m_pointerActive = false;
        }
    }
    
    // Clean up Pan tool state when switching away
    if (previousTool == ToolType::Pan && tool != ToolType::Pan) {
        if (m_isPanToolDragging) {
            endPanGesture();
            m_isPanToolDragging = false;
        }
    }

    // Leaving the Laser tool clears any in-flight temporary ink immediately.
    if (previousTool == ToolType::Laser && tool != ToolType::Laser) {
        m_laserTouchActive = false;
        m_laserStylusDown = false;
        clearLaserOverlay();
    }
    
    // An off-page pan belongs to no tool in particular, so it has to end
    // whichever tool the user switches away from. The hover cursor is reset
    // too, since updateHighlighterCursor() below replaces it with the new
    // tool's and the next hover has to be free to claim it back.
    cancelOffPagePan();
    m_offPageHoverCursor = false;
    
    // Phase A: Clear text selection when switching away from Highlighter
    if (previousTool == ToolType::Highlighter && tool != ToolType::Highlighter) {
        bool hadTextSelection = m_textSelection.isValid();
        m_textSelection.clear();
        if (hadTextSelection) {
            emit textSelectionChanged(false);
        }
        clearTextBoxCache();
        clearLinkCache();  // Phase D.1
    }
    
    // Repaint for tool-specific visuals (eraser cursor, etc.)
    // Only the eraser ring is drawn into the viewport itself; every other
    // tool just swaps the system cursor (setCursor needs no repaint). Skip
    // the full-window repaint when neither the old nor the new tool shows
    // that ring, so a tool switch costs a cursor change instead of a frame.
    auto eraserRingPainted = [this](ToolType toolKind) {
        if (!(toolKind == ToolType::Eraser || m_hardwareEraserActive)) {
            return false;
        }
        if (!eraserModeUsesDisc(m_eraserMode)) {
            return false;
        }
        if (m_eraserSystemCursor && !m_lastHoverWasStylus
            && !m_hardwareEraserActive) {
            return false;
        }
        if (!m_pointerInViewport) {
            return false;
        }
        return rect().contains(m_lastPointerPos.toPoint());
    };
    const bool ringPaintedBefore = eraserRingPainted(previousTool);

    // Update cursor based on tool and page type
    updateHighlighterCursor();

    if (ringPaintedBefore || eraserRingPainted(tool)) {
        update();
    }
    
    emit toolChanged(tool);
}

void DocumentViewport::setPenColor(const QColor& color)
{
    if (m_penColor == color) {
        return;
    }
    
    m_penColor = color;
}

void DocumentViewport::setPenThickness(qreal thickness)
{
    // Clamp to reasonable range
    thickness = qBound(0.5, thickness, 100.0);
    
    if (qFuzzyCompare(m_penThickness, thickness)) {
        return;
    }
    
    m_penThickness = thickness;
}

void DocumentViewport::setPenMinStrokeWidth(qreal minWidth)
{
    // Clamp into a sane range; the preset editor further bounds it to
    // `[0, thickness]` but guard against malformed external callers.
    minWidth = qBound(0.0, minWidth, 100.0);

    if (qFuzzyCompare(m_penMinStrokeWidth, minWidth)) {
        return;
    }

    m_penMinStrokeWidth = minWidth;
    // No repaint needed: the floor only affects strokes captured after this
    // point.  Existing strokes already have their pressure values baked in.
}

qreal DocumentViewport::applyPenPressureFloor(qreal rawPressure) const
{
    // Marker uses a fixed pressure of 1.0; no floor needed and no division
    // concerns.  Callers still wrap marker handling with useFixedPressure,
    // but handle it here defensively so the helper is symmetric.
    if (m_currentTool == ToolType::Marker) {
        return qBound(0.1, rawPressure, 1.0);
    }

    const qreal base = m_currentStroke.baseThickness;
    const qreal minP = (base > 0.0)
        ? qBound(0.1, m_penMinStrokeWidth / base, 1.0)
        : 0.1;
    return qBound(minP, rawPressure, 1.0);
}

void DocumentViewport::setEraserSize(qreal size)
{
    // Clamp to the range the eraser UI offers. Keeping the bounds here (next to
    // the value they describe) is what makes the cursor circle, the hit test
    // and the preset button agree - they previously disagreed (2-100 vs 5-200),
    // so small presets were silently shown smaller than the real eraser.
    size = qBound(ERASER_MIN_SIZE_DOC_UNITS, size, ERASER_MAX_SIZE_DOC_UNITS);
    
    if (qFuzzyCompare(m_eraserSize, size)) {
        return;
    }
    
    m_eraserSize = size;
    
    // Update the ring cursor size; the overlay path (too-big erasers) needs a
    // repaint instead.
    if (m_currentTool == ToolType::Eraser) {
        updateEraserCursor();
        if (!m_eraserSystemCursor) {
            update();
        }
    }
}

// ===== Marker Tool (Task 2.8) =====

void DocumentViewport::setMarkerColor(const QColor& color)
{
    if (m_markerColor == color) {
        return;
    }
    m_markerColor = color;
}

void DocumentViewport::setMarkerThickness(qreal thickness)
{
    // Clamp to reasonable range (marker is typically wider than pen)
    thickness = qBound(1.0, thickness, 100.0);
    
    if (qFuzzyCompare(m_markerThickness, thickness)) {
        return;
    }
    m_markerThickness = thickness;
}

// ===== Straight Line Mode (Task 2.9) =====

void DocumentViewport::setStraightLineMode(bool enabled)
{
    if (m_straightLineMode == enabled) {
        return;
    }
    
    // If disabling while drawing, cancel the current straight line
    if (!enabled && m_isDrawingStraightLine) {
        m_isDrawingStraightLine = false;
        update();  // Clear the preview
    }
    
    // CR-2B-2: If enabling while on Eraser, switch to Pen first
    // (straight lines only work with Pen and Marker)
    if (enabled && m_currentTool == ToolType::Eraser) {
        m_currentTool = ToolType::Pen;
        emit toolChanged(ToolType::Pen);
    }
    
    m_straightLineMode = enabled;
    emit straightLineModeChanged(enabled);
}

// ===== Object Mode Setters (Phase D) =====

void DocumentViewport::setObjectInsertMode(ObjectInsertMode mode)
{
    if (m_objectInsertMode == mode) {
        return;
    }

    // A mode change must not let an in-flight gesture complete under stale UI
    // state (most visibly, a Text rubber band creating after Image is chosen).
    if (hasActiveObjectPointerGesture()) {
        cancelObjectPointerGesture();
    }
    m_objectInsertMode = mode;
    emit objectInsertModeChanged(mode);
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Object insert mode changed to:" << static_cast<int>(mode);
#endif
}

void DocumentViewport::setObjectActionMode(ObjectActionMode mode)
{
    if (m_objectActionMode == mode) {
        return;
    }

    // The effective mode is cached at press time. Cancel the active gesture
    // instead of allowing release to perform the old mode after the toggle.
    if (hasActiveObjectPointerGesture()) {
        cancelObjectPointerGesture();
    }
    m_objectActionMode = mode;
    m_objectGestureActionMode = mode;
    emit objectActionModeChanged(mode);
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Object action mode changed to:" << (mode == ObjectActionMode::Select ? "Select" : "Create");
#endif
}

DocumentViewport::ObjectActionMode
DocumentViewport::effectiveObjectActionModeForPointer(
    ObjectActionMode persistentMode,
    PointerEvent::Source source,
    Qt::MouseButton button)
{
    if (source == PointerEvent::Mouse && button == Qt::RightButton) {
        return persistentMode == ObjectActionMode::Select
            ? ObjectActionMode::Create
            : ObjectActionMode::Select;
    }
    return persistentMode;
}

bool DocumentViewport::hasActiveObjectPointerGesture() const
{
    return m_currentTool == ToolType::ObjectSelect
        && (m_pointerActive || m_objectGestureButton != Qt::NoButton
            || m_isCreatingTextBox || m_isDraggingObjects || m_isResizingObject);
}

void DocumentViewport::beginObjectPointerGesture(const PointerEvent& pe)
{
    m_objectGestureButton =
        pe.source == PointerEvent::Mouse ? pe.button : Qt::NoButton;
    m_objectGestureActionMode = effectiveObjectActionModeForPointer(
        m_objectActionMode, pe.source, pe.button);
}

void DocumentViewport::cancelObjectPointerGesture()
{
    // Drag and resize previews mutate the live object. Restore their snapshots
    // so Escape, a tool switch, or a mode switch is a true cancellation rather
    // than an untracked document edit with no undo entry or dirty signal.
    if (m_isDraggingObjects) {
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj) continue;
            auto it = m_objectOriginalPositions.constFind(obj->id);
            if (it != m_objectOriginalPositions.constEnd()) {
                obj->position = *it;
            }
        }
    }

    if (m_isResizingObject && !m_selectedObjects.isEmpty()) {
        if (InsertedObject* obj = m_selectedObjects.first()) {
            if (m_hasResizeTextBoxState
                && obj->type() == QLatin1String("textbox")) {
                static_cast<TextBoxObject*>(obj)->applyState(
                    m_resizeOriginalTextBoxState);
            } else {
                obj->position = m_resizeOriginalPosition;
                obj->size = m_resizeOriginalSize;
                obj->rotation = m_resizeOriginalRotation;
            }
        }
    }

    m_isDraggingObjects = false;
    m_isCreatingTextBox = false;
    m_isResizingObject = false;
    m_objectResizeHandle = HandleHit::None;
    m_resizeObjectPageIndex = -1;
    m_hasResizeTextBoxState = false;
    m_textBoxResizeActivated = false;
    m_textBoxResizeChanged = false;
    m_objectOriginalPositions.clear();
    m_objectOriginalPageIndices.clear();
    m_objectDragBackgroundSnapshot = QPixmap();
    m_dragObjectRenderedCache = QPixmap();
    m_pointerActive = false;
    m_activeSource = PointerEvent::Unknown;
    m_hardwareEraserActive = false;
    // This is the shared pointer-gesture reset, and it drops the pointer: an
    // eraser pass in flight will never see its release.
    cancelEraserGesture();
    resetObjectPointerGesture();
    update();
}

void DocumentViewport::resetObjectPointerGesture()
{
    m_objectGestureButton = Qt::NoButton;
    m_objectGestureActionMode = m_objectActionMode;
}

void DocumentViewport::setEraserMode(EraserMode mode)
{
    if (m_eraserMode == mode) {
        return;
    }

    // A disc gesture in flight belongs to the old mode: close it as its own
    // undo entry (grouping and the partial/whole distinction are per mode).
    cancelEraserGesture();

    // Cancel any in-progress eraser lasso when switching away from Lasso mode
    if (m_isDrawingEraserLasso) {
        m_isDrawingEraserLasso = false;
        m_eraserLassoPageIndex = -1;
        m_lassoPath.clear();
        m_pointerActive = false;
    }

    m_eraserMode = mode;
    if (m_currentTool == ToolType::Eraser) {
        updateEraserCursor();
    }
    emit eraserModeChanged(mode);
    update();
}

void DocumentViewport::setLassoMode(LassoMode mode)
{
    if (m_lassoMode == mode) {
        return;
    }

    // Switching mid-drag would leave the other mode's state dangling; end the
    // in-flight gesture the same way switching tools does.
    if (m_isDrawingLasso) {
        m_isDrawingLasso = false;
        m_lassoPath.clear();
        m_pointerActive = false;
    }

    m_lassoMode = mode;

    QSettings settings("SpeedyNote", "App");
    settings.setValue("lasso/mode", static_cast<int>(mode));

    emit lassoModeChanged(mode);
    update();
}

bool DocumentViewport::returnToPrePasteTool()
{
    if (!m_hasPrePasteTool) {
        return false;
    }
    const ToolType tool = m_prePasteTool;
    m_hasPrePasteTool = false;
    if (m_currentTool != tool) {
        setCurrentTool(tool);
        return true;
    }
    return false;
}

void DocumentViewport::returnToPrePasteToolAndCancelGesture()
{
    if (!returnToPrePasteTool()) {
        return;
    }
    // The press belongs to the OLD tool's dismissal, not to the restored
    // drawing tool. Two hazards follow this handler:
    // - a pen keeps emitting pressure moves after it returns;
    // - several platforms deliver a real (non-synthesized) mouse press in
    //   addition to the tablet press, and that duplicate arrives AFTER this
    //   handler has restored the tool, looking like a brand-new press.
    // Disarm the current gesture AND swallow everything up to the release so
    // neither hazard can put a mark on the canvas.
    m_pointerActive = false;
    m_activeSource = PointerEvent::Unknown;
    m_activeDrawingPage = -1;
    m_suppressUntilRelease = true;
}

// ===== Universal Paste (clipboard arbitration) =====

void DocumentViewport::noteSystemClipboardChanged()
{
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard) {
        return;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // Our own object copy writes plain text to the system clipboard as a
    // side effect (cross-app paste). That echo must be fully transparent:
    // neither stamped (it would outrank the internal clipboard it came
    // from) nor fingerprinted (a fingerprint recorded during the guard
    // window would swallow the next genuine external copy of the same
    // content forever).
    if (now < s_internalCopyEchoGuardUntil) {
        // Only ignore our own echo. A genuinely different external copy made
        // within the 1 s guard window (common on Windows when copying from
        // another app right after copying inside SpeedyNote) must still stamp
        // the system clipboard so Ctrl+V pastes the external text, not the
        // stale internal object clipboard.
        const QMimeData* echoMime = clipboard->mimeData();
        if (echoMime && echoMime->hasText()
            && echoMime->text() == s_internalCopyEchoText) {
            return;
        }
        s_internalCopyEchoGuardUntil = 0;
    }

    // Fingerprint the content so an activation-time re-check notices a
    // change that happened while the window was unfocused (a dataChanged
    // some platforms do not deliver to background applications).
    const QMimeData* mime = clipboard->mimeData();
    QByteArray fingerprint;
    if (mime) {
        const QStringList formats = mime->formats();
        for (const QString& f : formats) {
            fingerprint += f.toUtf8();
            fingerprint += '\n';
        }
        if (mime->hasText()) {
            fingerprint += QCryptographicHash::hash(
                mime->text().toUtf8(), QCryptographicHash::Md5).toHex();
        }
        if (mime->hasImage()) {
            const QSize imageSize = clipboard->image().size();
            fingerprint += QByteArray::number(imageSize.width());
            fingerprint += 'x';
            fingerprint += QByteArray::number(imageSize.height());
        }
    }

    // Same content as last time: keep the original stamp so re-activating
    // the window does not make a stale external copy outrank a fresh
    // internal one.
    if (fingerprint == s_systemClipboardFingerprint) {
        return;
    }
    s_systemClipboardFingerprint = fingerprint;

    s_systemClipboardStamp = now;
}

// ===== View State Setters =====

void DocumentViewport::setZoomLevel(qreal zoom)
{
    // Apply mode-specific minimum zoom
    qreal minZ = (m_document && m_document->isEdgeless()) 
                 ? minZoomForEdgeless() 
                 : MIN_ZOOM;
    
    // Clamp to valid range
    zoom = qBound(minZ, zoom, MAX_ZOOM);
    
    if (qFuzzyCompare(m_zoomLevel, zoom)) {
        return;
    }

    // Pan/zoom is in flight: suspend the focus cache so the next paint
    // takes the cache-free Direct tier instead of rebuilding a viewport-
    // clipped pixmap every frame. The 150 ms timer will re-enable Focus
    // tier and request one more paint when the user stops moving.
    // A step that lands inside an already-running settle window is part of a
    // rapid zoom run (buttons, shortcuts, wheel): arm the content snapshot so
    // only the first steps rasterise and the rest scale-blit it. Requiring a
    // frame since the previous step keeps setup calls made before the first
    // paint (open, restore zoom/pan) from arming a session.
    const bool rapidZoomRun = m_focusRebuildTimer && m_focusRebuildTimer->isActive()
        && m_paintSerial != m_lastZoomPanPaintSerial;
    m_lastZoomPanPaintSerial = m_paintSerial;
    if (m_focusRebuildTimer) {
        m_focusCacheSuspended = true;
        m_focusRebuildTimer->start(150);
    }

    m_zoomLevel = zoom;

    if (rapidZoomRun && s_zoomUsesFullRender && !m_zoomGestureActive
        && !m_gesture.isActive() && m_document && !m_document->isEdgeless()) {
        m_zoomSnapshotActive = true;
    }

    // The ring cursor is sized in viewport pixels, so it scales with zoom.
    if (m_currentTool == ToolType::Eraser) {
        updateEraserCursor();
    }

    // Keep cached pages across DPI steps: entries are keyed by (source, page,
    // dpi), so a new DPI simply renders on demand while the previous frame
    // stays available as a fallback. Clearing the whole cache on every zoom
    // step used to blank the PDF for one or more frames at large zoom.
    
    // Note: Stroke caches are zoom-aware and will rebuild automatically
    // when ensureStrokeCacheValid() is called with the new zoom level.
    // No explicit invalidation needed - just lazy rebuild on next paint.

    // If we just zoomed back below the divisor-one threshold, no page on
    // screen will pick the Focus tier this paint - so any allocated focus
    // pixmaps are dead weight. Eagerly release them to claw memory back
    // immediately rather than waiting for the next eviction sweep.
    releaseFocusCachesBelowThreshold();

    // Clamp pan offset (bounds change with zoom)
    clampPanOffset();
    
    update();
    emit zoomChanged(m_zoomLevel);
    emitScrollFractions();
}

void DocumentViewport::setPanOffset(QPointF offset, bool steppedScroll)
{
    // Pan in flight: suspend the focus cache (see setZoomLevel for rationale).
    // Panning itself does not arm a snapshot session: the cached stroke
    // layers already make a pan step cheap, while building a full-page
    // snapshot for it costs several pan frames. A snapshot session armed by
    // a zoom run is ended by the first pan step (see below).
    m_lastZoomPanPaintSerial = m_paintSerial;
    if (m_focusRebuildTimer) {
        m_focusCacheSuspended = true;
        m_focusRebuildTimer->start(150);
    }

    m_panOffset = offset;
    clampPanOffset();

    // Any pan step means the rapid zoom run is over: the GPU tile path and
    // the CPU focus cache both pan cheaper than the snapshot blit does, so
    // stop serving snapshots as soon as the user pans (a zoom run followed
    // by a pan would otherwise keep the snapshot for up to the 150 ms settle
    // window and regress pan.step). Snapshots stay cached until the settle
    // timer drops them; the next paint renders normally.
    if (m_zoomSnapshotActive) {
        m_zoomSnapshotActive = false;
    }
    
    updateCurrentPageIndex();
    
    update();
    emit panChanged(m_panOffset);
    emitScrollFractions();
    
    // SP1: defer the heavy housekeeping (PDF preload, stroke-cache preload, tile
    // eviction) to onScrollSettled() so it runs once ~SCROLL_SETTLE_MS after the
    // user stops scrolling instead of on every wheel/touchpad event.
    onScrollActivity(steppedScroll);
}

void DocumentViewport::onScrollActivity(bool steppedScroll)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Qt6: behavior unchanged - always gate rendering to cache-only while
    // scrolling (SP2). The discrete-step distinction below is Qt5-only.
    Q_UNUSED(steppedScroll);
    m_scrollActive = true;
#else
    // Qt5: a discrete mouse-wheel step renders synchronously (its pre-SP2, still
    // instant, behavior). Under SP2 the cache-only-while-scrolling gate leaves
    // the newly revealed page blank until the settle timer fires ~SCROLL_SETTLE_MS
    // later; on the Qt5 build the adjacent-page async preload does not fill the
    // cache in time, so every notch flashes blank and stalls. Do NOT mark the
    // stepped route active so paintEvent takes the synchronous getCachedPdfPage
    // path. Continuous sources (scroll-bar drag, touchpad pixel-delta) keep the
    // deferred cache-only path. Heavy housekeeping stays deferred either way.
    m_scrollActive = steppedScroll ? false : true;
#endif
    m_scrollActivityClock.start();
    if (m_scrollSettleTimer) {
        m_scrollSettleTimer->start();
    }
}

void DocumentViewport::finishScrollActivityNow()
{
    if (!m_scrollActive) {
        return;
    }
    if (m_scrollSettleTimer) {
        m_scrollSettleTimer->stop();
    }
    onScrollSettled();
}

void DocumentViewport::onScrollSettled()
{
    m_scrollActive = false;
    m_scrollActivityClock.invalidate();
    // Safety net: a full-render zoom gesture that ended without an explicit
    // endZoomGesture() must not stay on the low-DPI gesture ladder forever.
    if (m_zoomGestureActive && s_zoomUsesFullRender) {
        m_zoomGestureActive = false;
        clearGestureContentSnapshots();
        m_scrollActive = false;
        pruneStalePdfCacheDpi(effectivePdfDpi());
        update();
    }
    if (!m_document) {
        return;
    }

    // Visible pages may have changed while scrolling: resize the cache first,
    // then preload adjacent pages (async, debounced) and reclaim memory.
    updatePdfCacheCapacity();
    preloadPdfCache();
    preloadStrokeCaches();
    evictDistantTiles();

    // Final clean repaint (matters in SP2, where painting draws cache-only
    // while scrolling and needs one repaint to show freshly rendered pages).
    update();
}

void DocumentViewport::scrollToPage(int pageIndex)
{
    if (!m_document || m_document->pageCount() == 0) return;
    
    pageIndex = qBound(0, pageIndex, m_document->pageCount() - 1);
    
    // Get page position and scroll to show it at top of viewport
    QPointF pos = pagePosition(pageIndex);
    
    // Only change Y position (with margin), preserve X centering
    // This prevents the horizontal pan from resetting when navigating pages,
    // which would cause the page to shift when sidebars are toggled
    m_panOffset.setY(pos.y() - 10);
    
    // Re-center horizontally if content is narrower than viewport
    // If content is wider (user zoomed in), preserve their horizontal pan position
    recenterHorizontally();
    
    // Clamp to valid bounds and emit signal
    clampPanOffset();
    emit panChanged(m_panOffset);
    
    m_currentPageIndex = pageIndex;
    emit currentPageChanged(m_currentPageIndex);
    
    update();
}

void DocumentViewport::scrollToPositionOnPage(int pageIndex, QPointF normalizedPosition)
{
    // Phase E.2: Scroll to a specific position within a page using normalized coordinates
    // Used by OutlinePanel for PDF outline navigation
    //
    // Normalized coordinates: 0-1 range where:
    //   X: 0 = left edge, 1 = right edge
    //   Y: 0 = top edge, 1 = bottom edge (ALREADY converted from PDF coords by MuPdfProvider)
    //   Values < 0 mean "not specified"
    
    if (!m_document || m_document->pageCount() == 0) return;
    
    pageIndex = qBound(0, pageIndex, m_document->pageCount() - 1);
    
    // Get page size and position in document coordinates
    QSizeF pageSz = m_document->pageSizeAt(pageIndex);
    QPointF pagePos = pagePosition(pageIndex);
    
    // Calculate target Y position within the page
    // Only adjust Y if specified; X is handled by centering
    qreal targetY = pagePos.y();
    
    if (normalizedPosition.y() >= 0) {
        // Normalized Y is already in our coordinate system (0 = top, 1 = bottom)
        // Position near top of viewport, not centered, so user sees content below
        targetY += normalizedPosition.y() * pageSz.height();
        // Add small offset so the target line isn't at the very top edge
        targetY -= 20;  // 20px margin from top
    }
    
    // Set pan to show target Y position near top of viewport
    // For Y: we want targetY to be near the top of the viewport, not centered
    QPointF newPan(
        m_panOffset.x(),  // Keep current X (will recenter horizontally below)
        targetY
    );
    
    setPanOffset(newPan);
    
    // Re-center horizontally to keep pages properly centered
    // This ensures the document stays centered regardless of X position in outline
    recenterHorizontally();
    
    // Update current page index
    m_currentPageIndex = pageIndex;
    emit currentPageChanged(m_currentPageIndex);
    
    /*
    qDebug() << "scrollToPositionOnPage: page" << pageIndex 
             << "normalized" << normalizedPosition
             << "-> targetY" << targetY;
                 */
}

qreal DocumentViewport::searchMatchPageYFraction(const PdfSearchMatch& match) const
{
    // SBS1: page-local Y fraction of a match center, for reveal + scroll-bar ticks.
    if (!m_document || match.pageIndex < 0) {
        return -1.0;
    }
    // Tile/edgeless sources have no page-axis position.
    if (match.source == PdfSearchMatch::OcrTextTile ||
        match.source == PdfSearchMatch::TextBoxObjTile) {
        return -1.0;
    }

    const qreal pageHeight = m_document->pageSizeAt(match.pageIndex).height();
    if (pageHeight <= 0.0) {
        return -1.0;
    }

    // Convert the match rect to page coords exactly as renderSearchMatchesOverlay.
    QRectF pageRect = match.boundingRect;
    if (match.source == PdfSearchMatch::PdfText) {
        pageRect = QRectF(pageRect.x() * PDF_TO_PAGE_SCALE,
                          pageRect.y() * PDF_TO_PAGE_SCALE,
                          pageRect.width() * PDF_TO_PAGE_SCALE,
                          pageRect.height() * PDF_TO_PAGE_SCALE);
    }

    const qreal centerY = pageRect.y() + pageRect.height() / 2.0;
    return qBound(0.0, centerY / pageHeight, 1.0);
}

bool DocumentViewport::isPagePositionVisible(int pageIndex, qreal normY) const
{
    // SBS1: is the given page-local Y currently within the viewport (vertical)?
    if (!m_document || m_zoomLevel <= 0.0) {
        return false;
    }
    pageIndex = qBound(0, pageIndex, m_document->pageCount() - 1);

    const qreal docY = pagePosition(pageIndex).y()
                     + qBound(0.0, normY, 1.0) * m_document->pageSizeAt(pageIndex).height();
    const qreal viewTop = m_panOffset.y();
    const qreal viewBottom = viewTop + height() / m_zoomLevel;
    const qreal margin = 20.0 / m_zoomLevel;  // treat matches hugging an edge as off-screen
    return docY >= viewTop + margin && docY <= viewBottom - margin;
}

void DocumentViewport::navigateToPosition(QString pageUuid, QPointF position)
{
    // Phase C.5.1: Navigate to a specific page position (for LinkObject Position slots)
    if (!m_document || pageUuid.isEmpty()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "navigateToPosition: Invalid target";
#endif
        return;
    }
    
    int targetPageIndex = m_document->pageIndexByUuid(pageUuid);
    if (targetPageIndex < 0) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "navigateToPosition: Page not found for UUID" << pageUuid;
#endif
        emit userWarning(tr("Target page not found."));
        return;
    }
    
    // First scroll to bring the page into view
    scrollToPage(targetPageIndex);
    
    // Convert page-local position to document coordinates
    QPointF targetDocPos = pageToDocument(targetPageIndex, position);
    
    // Calculate pan offset to center this position in viewport
    QPointF viewportCenter(width() / 2.0, height() / 2.0);
    QPointF targetViewportPos = documentToViewport(targetDocPos);
    QPointF panDelta = viewportCenter - targetViewportPos;
    
    setPanOffset(m_panOffset + panDelta);
    
    // Re-center horizontally to ensure proper alignment
    recenterHorizontally();
    
    update();
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "navigateToPosition: Navigated to page" << targetPageIndex 
             << "position" << position;
#endif
}

void DocumentViewport::navigateToEdgelessPosition(int tileX, int tileY, QPointF docPosition)
{
    // Navigate to a specific position in an edgeless document
    if (!m_document || !m_document->isEdgeless()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "navigateToEdgelessPosition: Invalid target (not edgeless)";
#endif
        return;
    }
    
    // The tile coordinates are informational - we use docPosition directly
    Q_UNUSED(tileX);
    Q_UNUSED(tileY);
    
    // Calculate pan offset to center the target document position in viewport
    // Goal: documentToViewport(docPosition) should equal viewportCenter
    // documentToViewport(pos) = (pos - panOffset) * zoom
    // So: (docPosition - panOffset) * zoom = viewportCenter
    // Therefore: panOffset = docPosition - viewportCenter / zoom
    QPointF viewportCenter(width() / 2.0, height() / 2.0);
    QPointF newPanOffset = docPosition - viewportCenter / m_zoomLevel;
    
    // setPanOffset already calls update()
    setPanOffset(newPanOffset);
    
#ifdef SPEEDYNOTE_DEBUG
    // Verify: viewportCenter = (docCenter - panOffset) * zoom
    // So: docCenter = viewportCenter/zoom + panOffset
    QPointF actualCenter = viewportCenter / m_zoomLevel + m_panOffset;
    qDebug() << "navigateToEdgelessPosition: target docPosition =" << docPosition
             << "| new panOffset =" << m_panOffset
             << "| actual viewport center (doc coords) =" << actualCenter
             << "| difference =" << (actualCenter - docPosition);
#endif
}

// ============================================================================
// Edgeless Position History (Phase 4)
// ============================================================================

QPointF DocumentViewport::currentCenterPosition() const
{
    // Calculate the document position at the center of the viewport
    QPointF viewportCenter(width() / 2.0, height() / 2.0);
    return viewportCenter / m_zoomLevel + m_panOffset;
}

void DocumentViewport::pushPositionHistory()
{
    // Only applies to edgeless mode
    if (!m_document || !m_document->isEdgeless()) {
        return;
    }
    
    QPointF currentPos = currentCenterPosition();
    
    // Don't push if we're already at this position (avoid duplicates)
    if (!m_edgelessPositionHistory.isEmpty()) {
        QPointF lastPos = m_edgelessPositionHistory.last();
        // Consider positions within 10 pixels as "same"
        if ((currentPos - lastPos).manhattanLength() < 10.0) {
            return;
        }
    }
    
    // Trim history if at capacity - discard oldest entry
    if (m_edgelessPositionHistory.size() >= MAX_POSITION_HISTORY) {
        m_edgelessPositionHistory.removeFirst();
    }
    
    m_edgelessPositionHistory.append(currentPos);
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[PositionHistory] Pushed position:" << currentPos 
             << "| History size:" << m_edgelessPositionHistory.size();
#endif
}

void DocumentViewport::returnToOrigin()
{
    // Only applies to edgeless mode
    if (!m_document || !m_document->isEdgeless()) {
        return;
    }
    
    // Save current position before jumping
    pushPositionHistory();
    
    // Navigate to origin (0, 0)
    QPointF origin(0.0, 0.0);
    
    // Use the existing navigation method with tile (0, 0)
    navigateToEdgelessPosition(0, 0, origin);
    
    // BUG FIX: Mark document as modified so position history is saved
    // This ensures the * indicator shows on the tab
    emit documentModified();
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[PositionHistory] Returned to origin";
#endif
}

void DocumentViewport::goBackPosition()
{
    // Only applies to edgeless mode
    if (!m_document || !m_document->isEdgeless()) {
        return;
    }
    
    if (m_edgelessPositionHistory.isEmpty()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "[PositionHistory] Go back: history empty";
#endif
        return;
    }
    
    QPointF previousPos = m_edgelessPositionHistory.takeLast();
    
    // Calculate tile coordinates from document position
    int tileX = static_cast<int>(std::floor(previousPos.x() / Document::EDGELESS_TILE_SIZE));
    int tileY = static_cast<int>(std::floor(previousPos.y() / Document::EDGELESS_TILE_SIZE));
    
    navigateToEdgelessPosition(tileX, tileY, previousPos);
    
    // BUG FIX: Mark document as modified so position history is saved
    // This ensures the * indicator shows on the tab
    emit documentModified();
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[PositionHistory] Went back to:" << previousPos
             << "| tile:" << tileX << "," << tileY
             << "| Remaining history:" << m_edgelessPositionHistory.size();
#endif
}

bool DocumentViewport::hasPositionHistory() const
{
    return !m_edgelessPositionHistory.isEmpty();
}

bool DocumentViewport::syncPositionToDocument()
{
    // Only applies to edgeless mode
    if (!m_document || !m_document->isEdgeless()) {
        return false;
    }

    // currentCenterPosition() is deterministic w.r.t. m_panOffset/m_zoomLevel,
    // and applyRestoredEdgelessPosition() initialises m_panOffset from
    // lastPosition with the inverse math, so an untouched doc compares byte-
    // for-byte equal here. That lets close-time autosave skip a full bundle
    // rewrite when the user opens and closes without panning.
    const QPointF currentPos = currentCenterPosition();
    QVector<QPointF> historyVec(m_edgelessPositionHistory.cbegin(),
                                m_edgelessPositionHistory.cend());

    bool changed = false;
    if (m_document->edgelessLastPosition() != currentPos) {
        m_document->setEdgelessLastPosition(currentPos);
        changed = true;
    }
    if (m_document->edgelessPositionHistory() != historyVec) {
        m_document->setEdgelessPositionHistory(historyVec);
        changed = true;
    }

#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[PositionHistory] Synced to document: lastPos =" << currentPos
             << "| history size =" << historyVec.size()
             << "| changed =" << changed;
#endif

    return changed;
}

bool DocumentViewport::applyRestoredEdgelessPosition()
{
    // Only applies to edgeless mode with valid dimensions
    if (!m_document || !m_document->isEdgeless()) {
        return false;
    }
    
    if (width() <= 0 || height() <= 0) {
        return false;  // Can't calculate pan offset without valid dimensions
    }
    
    // Restore position history from Document (already in oldest-to-newest order)
    const QVector<QPointF>& savedHistory = m_document->edgelessPositionHistory();
    m_edgelessPositionHistory = QList<QPointF>(savedHistory.cbegin(), savedHistory.cend());
    
    // Calculate pan offset to center the saved position
    QPointF lastPos = m_document->edgelessLastPosition();
    if (lastPos.isNull()) {
        return false;  // No saved position
    }
    
    QPointF viewportCenter(width() / 2.0, height() / 2.0);
    m_panOffset = lastPos - viewportCenter / m_zoomLevel;
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[PositionHistory] Applied restored position: lastPos =" << lastPos
             << "| panOffset =" << m_panOffset
             << "| history size =" << m_edgelessPositionHistory.size();
#endif
    
    return true;
}

void DocumentViewport::scrollBy(QPointF delta, bool steppedScroll)
{
    setPanOffset(m_panOffset + delta, steppedScroll);
}

void DocumentViewport::zoomToFit()
{
    if (!m_document || m_document->pageCount() == 0) {
        setZoomLevel(1.0);
        return;
    }
    
    // Get current page size
    const Page* page = m_document->page(m_currentPageIndex);
    if (!page) {
        setZoomLevel(1.0);
        return;
    }
    
    QSizeF pageSize = page->size;
    
    // Guard against zero-size pages
    if (pageSize.width() <= 0 || pageSize.height() <= 0) {
        setZoomLevel(1.0);
        return;
    }
    
    // Calculate zoom to fit page in viewport with some margin
    qreal marginFraction = 0.05;  // 5% margin on each side
    qreal availWidth = width() * (1.0 - 2 * marginFraction);
    qreal availHeight = height() * (1.0 - 2 * marginFraction);
    
    qreal zoomX = availWidth / pageSize.width();
    qreal zoomY = availHeight / pageSize.height();
    
    // Use the smaller zoom to fit both dimensions
    qreal newZoom = qMin(zoomX, zoomY);
    newZoom = qBound(MIN_ZOOM, newZoom, MAX_ZOOM);
    
    // Set zoom and center on current page
    setZoomLevel(newZoom);
    
    // Center the page in viewport
    QPointF pagePos = pagePosition(m_currentPageIndex);
    QPointF pageCenter = pagePos + QPointF(pageSize.width() / 2, pageSize.height() / 2);
    
    // Calculate pan offset to center the page
    qreal viewWidth = width() / m_zoomLevel;
    qreal viewHeight = height() / m_zoomLevel;
    m_panOffset = pageCenter - QPointF(viewWidth / 2, viewHeight / 2);
    
    clampPanOffset();
    update();
    emit panChanged(m_panOffset);
}

void DocumentViewport::zoomToWidth()
{
    if (!m_document || m_document->pageCount() == 0) {
        setZoomLevel(1.0);
        return;
    }
    
    // Get current page size
    const Page* page = m_document->page(m_currentPageIndex);
    if (!page) {
        setZoomLevel(1.0);
        return;
    }
    
    QSizeF pageSize = page->size;
    
    // Guard against zero-width pages
    if (pageSize.width() <= 0) {
        setZoomLevel(1.0);
        return;
    }
    
    // Calculate zoom to fit page width with some margin
    qreal marginFraction = 0.02;  // 2% margin on each side
    qreal availWidth = width() * (1.0 - 2 * marginFraction);
    
    qreal newZoom = availWidth / pageSize.width();
    newZoom = qBound(MIN_ZOOM, newZoom, MAX_ZOOM);
    
    // Set zoom and adjust pan to keep current page visible
    setZoomLevel(newZoom);
    
    // Center horizontally on current page
    QPointF pagePos = pagePosition(m_currentPageIndex);
    qreal viewWidth = width() / m_zoomLevel;
    m_panOffset.setX(pagePos.x() + pageSize.width() / 2 - viewWidth / 2);
    
    clampPanOffset();
    update();
    emit panChanged(m_panOffset);
}

void DocumentViewport::zoomIn()
{
    // Zoom step factor (1.25x = 25% increase per step)
    static constexpr qreal ZOOM_STEP = 1.25;
    
    qreal newZoom = m_zoomLevel * ZOOM_STEP;
    newZoom = qBound(MIN_ZOOM, newZoom, MAX_ZOOM);
    setZoomLevel(newZoom);
    
    // Recenter content for paged documents (no-op for edgeless)
    recenterHorizontally();
}

void DocumentViewport::zoomOut()
{
    // Zoom step factor (1/1.25 = 20% decrease per step)
    static constexpr qreal ZOOM_STEP = 1.25;
    
    qreal newZoom = m_zoomLevel / ZOOM_STEP;
    newZoom = qBound(MIN_ZOOM, newZoom, MAX_ZOOM);
    setZoomLevel(newZoom);
    
    // Recenter content for paged documents (no-op for edgeless)
    recenterHorizontally();
}

void DocumentViewport::zoomToActualSize()
{
    setZoomLevel(1.0);
    
    // Recenter content for paged documents (no-op for edgeless)
    recenterHorizontally();
}

void DocumentViewport::scrollToHome()
{
    setPanOffset(QPointF(0, 0));
    m_currentPageIndex = 0;
    emit currentPageChanged(m_currentPageIndex);
}

void DocumentViewport::setHorizontalScrollFraction(qreal fraction)
{
    if (!m_document || m_document->pageCount() == 0) {
        return;
    }
    
    // Clamp fraction to valid range
    fraction = qBound(0.0, fraction, 1.0);
    
    // Calculate scrollable width
    QSizeF contentSize = totalContentSize();
    qreal viewportWidth = width() / m_zoomLevel;
    qreal scrollableWidth = contentSize.width() - viewportWidth;
    
    if (scrollableWidth <= 0) {
        // Content fits in viewport - no horizontal scroll needed
        return;
    }
    
    // Set pan offset based on fraction
    qreal newX = fraction * scrollableWidth;
    if (!qFuzzyCompare(m_panOffset.x(), newX)) {
        m_panOffset.setX(newX);
        clampPanOffset();
        emit panChanged(m_panOffset);
        update();
        // SP1: scroll-bar route defers preload/evict to the settle timer too.
        onScrollActivity();
    }
}

void DocumentViewport::setVerticalScrollFraction(qreal fraction)
{
    if (!m_document || m_document->pageCount() == 0) {
        return;
    }
    
    // Clamp fraction to valid range
    fraction = qBound(0.0, fraction, 1.0);
    
    // Calculate scrollable height
    QSizeF contentSize = totalContentSize();
    qreal viewportHeight = height() / m_zoomLevel;
    qreal scrollableHeight = contentSize.height() - viewportHeight;
    
    if (scrollableHeight <= 0) {
        // Content fits in viewport - no vertical scroll needed
        return;
    }
    
    // Set pan offset based on fraction
    qreal newY = fraction * scrollableHeight;
    if (!qFuzzyCompare(m_panOffset.y(), newY)) {
        m_panOffset.setY(newY);
        clampPanOffset();
        updateCurrentPageIndex();
        emit panChanged(m_panOffset);
        update();
        // SP1: scroll-bar route defers preload/evict to the settle timer too.
        onScrollActivity();
    }
}

// ===== Layout Engine (Task 1.3.2) =====

QPointF DocumentViewport::pagePosition(int pageIndex) const
{
    if (!m_document || pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return QPointF(0, 0);
    }
    
    // For edgeless documents, there's only one page at origin
    if (m_document->isEdgeless()) {
        return QPointF(0, 0);
    }
    
    // Ensure cache is valid - O(n) rebuild only when dirty
    ensurePageLayoutCache();
    
    // O(1) lookup from cache
    qreal y = (pageIndex < m_pageYCache.size()) ? m_pageYCache[pageIndex] : 0;
    
    switch (m_layoutMode) {
        case LayoutMode::SingleColumn:
            // X is always 0 for single column
            return QPointF(0, y);
        
        case LayoutMode::TwoColumn: {
            // Y comes from cache, just need to calculate X for right column
            int col = pageIndex % 2;
            qreal x = 0;
            
            if (col == 1) {
                // Right column - offset by left page width + gap
                // PERF FIX: Use pageSizeAt() to avoid triggering lazy loading
                int leftIdx = (pageIndex / 2) * 2;
                QSizeF leftSize = m_document->pageSizeAt(leftIdx);
                if (!leftSize.isEmpty()) {
                    x = leftSize.width() + m_pageGap;
                }
            }
            
            return QPointF(x, y);
        }
    }
    
    return QPointF(0, 0);
}

QRectF DocumentViewport::pageRect(int pageIndex) const
{
    if (!m_document || pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return QRectF();
    }
    
    // PERF FIX: Use pageSizeAt() instead of page()->size to avoid
    // triggering lazy loading from disk. pageSizeAt() uses metadata
    // which is loaded upfront from the manifest.
    QSizeF pageSize = m_document->pageSizeAt(pageIndex);
    if (pageSize.isEmpty()) {
        return QRectF();
    }
    
    QPointF pos = pagePosition(pageIndex);
    return QRectF(pos, pageSize);
}

qreal DocumentViewport::addPageBandHeight() const
{
    // Returning zero when there is no affordance keeps the reserved space and
    // the button itself from ever disagreeing about whether they exist:
    // syncAddPageButton() shows the button on exactly this condition.
    if (!m_document || m_document->isEdgeless() || m_document->pageCount() == 0) {
        return 0.0;
    }
    // Measured in viewport pixels and divided by zoom, so the band is exactly
    // the button's on-screen footprint at every zoom level. A fixed
    // document-space height would be shorter on screen than the button below
    // roughly 0.7x zoom, leaving the button outside the space reserved for it.
    const qreal zoom = m_zoomLevel > 0 ? m_zoomLevel : 1.0;
    return (2 * ADD_PAGE_BUTTON_GAP + ActionBarButton::BUTTON_SIZE) / zoom;
}

QSizeF DocumentViewport::totalContentSize() const
{
    if (!m_document || m_document->pageCount() == 0) {
        return QSizeF(0, 0);
    }
    
    // For edgeless documents, return the single page size
    // (it can grow dynamically, but we report current size)
    if (m_document->isEdgeless()) {
        const Page* page = m_document->edgelessPage();
        return page ? page->size : QSizeF(0, 0);
    }
    
    // PERF FIX: Use cached content size computed during layout pass.
    // ensurePageLayoutCache() computes both page Y positions AND total content size
    // in a single O(n) pass, avoiding repeated O(n) iterations on every scroll.
    ensurePageLayoutCache();
    QSizeF size = m_cachedContentSize;
    // The band is added here rather than in the layout cache on purpose. The
    // cache is also pageTrackFraction()'s denominator, which places the scroll
    // bar's PDF accents and link markers, and it has to stay zoom-independent
    // because only document and layout changes invalidate it.
    size.setHeight(size.height() + addPageBandHeight());
    return size;
}

qreal DocumentViewport::pageTrackFraction(int pageIndex) const
{
    // SB2: normalized top-of-page position in the scroll bar's track space.
    if (!m_document || m_document->isEdgeless()) {
        return -1.0;
    }
    const int count = m_document->pageCount();
    if (count <= 0) {
        return -1.0;
    }

    ensurePageLayoutCache();
    const qreal contentHeight = m_cachedContentSize.height();
    if (contentHeight <= 0.0) {
        return -1.0;
    }

    if (pageIndex <= 0) {
        return 0.0;
    }
    if (pageIndex >= count) {
        return 1.0;  // bottom of the last page
    }
    if (pageIndex >= m_pageYCache.size()) {
        return 1.0;  // defensive: cache smaller than expected
    }
    return qBound(0.0, m_pageYCache[pageIndex] / contentHeight, 1.0);
}

int DocumentViewport::pageAtPoint(QPointF documentPt) const
{
    if (!m_document || m_document->pageCount() == 0) {
        return -1;
    }
    
    // For edgeless documents, the single page covers everything
    if (m_document->isEdgeless()) {
        const Page* page = m_document->edgelessPage();
        if (page) {
            return 0;
        }
        return -1;
    }
    
    // Ensure cache is valid for O(1) page position lookup
    ensurePageLayoutCache();
    
    int pageCount = m_document->pageCount();
    qreal y = documentPt.y();
    
    // For single column: use binary search on Y positions (O(log n))
    if (m_layoutMode == LayoutMode::SingleColumn && !m_pageYCache.isEmpty()) {
        // Binary search to find the page containing this Y coordinate
        int low = 0;
        int high = pageCount - 1;
        int candidate = -1;
        
        while (low <= high) {
            int mid = (low + high) / 2;
            qreal pageY = m_pageYCache[mid];
            
            if (y < pageY) {
                high = mid - 1;
            } else {
                candidate = mid;  // This page starts at or before our Y
                low = mid + 1;
            }
        }
        
        // Check if the point is actually within the candidate page
        if (candidate >= 0) {
            QRectF rect = pageRect(candidate);  // Now O(1)
            if (rect.contains(documentPt)) {
                return candidate;
            }
        }
        
        return -1;
    }
    
    // PERF FIX: For two-column, use binary search on Y cache to find the row
    // Then only check the two pages in that row instead of all 3600+ pages
    if (!m_pageYCache.isEmpty()) {
        qreal targetY = documentPt.y();
        int numRows = (pageCount + 1) / 2;
        
        // Binary search to find the row containing this Y coordinate
        int low = 0;
        int high = numRows - 1;
        int candidateRow = -1;
        
        while (low <= high) {
            int mid = (low + high) / 2;
            int pageIdx = mid * 2;  // First page of row
            qreal rowY = m_pageYCache[pageIdx];
            
            if (targetY < rowY) {
                high = mid - 1;
            } else {
                candidateRow = mid;  // This row or later
                low = mid + 1;
            }
        }
        
        // Check candidate row and neighbors (for edge cases)
        for (int row = qMax(0, candidateRow); row <= qMin(numRows - 1, candidateRow + 1); ++row) {
            int leftIdx = row * 2;
            
            // Check left page
            QRectF leftRect = pageRect(leftIdx);
            if (leftRect.contains(documentPt)) {
                return leftIdx;
            }
            
            // Check right page
            int rightIdx = leftIdx + 1;
            if (rightIdx < pageCount) {
                QRectF rightRect = pageRect(rightIdx);
                if (rightRect.contains(documentPt)) {
                    return rightIdx;
                }
            }
        }
        
        return -1;
    }
    
    // Fallback: linear search if cache not available
    for (int i = 0; i < pageCount; ++i) {
        QRectF rect = pageRect(i);
        if (rect.contains(documentPt)) {
            return i;
        }
    }
    
    return -1;
}

int DocumentViewport::nearestPageToPoint(QPointF documentPt) const
{
    // Edgeless documents have no page layout to search
    if (!m_document || m_document->isEdgeless() || m_document->pageCount() == 0) {
        return -1;
    }
    
    // Exact hit is by definition the nearest page
    int exact = pageAtPoint(documentPt);
    if (exact >= 0) {
        return exact;
    }
    
    const int pageCount = m_document->pageCount();
    
    // Squared distance from the point to a page rect (0 when inside)
    auto distanceSquaredTo = [&](int pageIndex) -> qreal {
        QRectF rect = pageRect(pageIndex);
        qreal dx = qMax(qMax(rect.left() - documentPt.x(), documentPt.x() - rect.right()), 0.0);
        qreal dy = qMax(qMax(rect.top() - documentPt.y(), documentPt.y() - rect.bottom()), 0.0);
        return dx * dx + dy * dy;
    };
    
    // Narrow the search to a window around the point instead of scanning every
    // page -- this runs per frame during object drags, and documents can hold
    // thousands of pages.
    int windowStart = 0;
    int windowEnd = pageCount - 1;
    
    ensurePageLayoutCache();
    if (!m_pageYCache.isEmpty() && m_pageYCache.size() == pageCount) {
        int low = 0;
        int high = pageCount - 1;
        int candidate = 0;
        while (low <= high) {
            int mid = (low + high) / 2;
            if (documentPt.y() < m_pageYCache[mid]) {
                high = mid - 1;
            } else {
                candidate = mid;
                low = mid + 1;
            }
        }
        // Two-column layout puts two pages per row, so widen the window enough
        // to cover the rows on either side of the candidate.
        const int margin = (m_layoutMode == LayoutMode::SingleColumn) ? 1 : 3;
        windowStart = qMax(0, candidate - margin);
        windowEnd = qMin(pageCount - 1, candidate + margin);
    }
    
    int best = windowStart;
    qreal bestDist = std::numeric_limits<qreal>::max();
    for (int i = windowStart; i <= windowEnd; ++i) {
        qreal dist = distanceSquaredTo(i);
        if (dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    
    return best;
}

QPointF DocumentViewport::clampObjectPositionToPage(int pageIndex, QPointF pagePos, QSizeF size) const
{
    // Edgeless mode is an infinite canvas -- nothing to clamp against
    if (!m_document || m_document->isEdgeless()) {
        return pagePos;
    }
    if (pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return pagePos;
    }
    
    return ObjectConstraints::clampPosition(pagePos, size, m_document->pageSizeAt(pageIndex));
}

QVector<int> DocumentViewport::loadedPagesNear(const QPointF& docPoint, int excludePageIndex) const
{
    // An object can only overhang its page by its own extent, so only pages
    // adjacent to the point are plausible owners. Ordered nearest-first, and
    // limited to loaded pages so hover never triggers lazy page loading.
    const int SEARCH_RADIUS = 2;
    
    QVector<int> result;
    if (!m_document || m_document->isEdgeless()) {
        return result;
    }
    
    int anchor = nearestPageToPoint(docPoint);
    if (anchor < 0) {
        return result;
    }
    
    result.reserve(2 * SEARCH_RADIUS + 1);
    const int pageCount = m_document->pageCount();
    
    auto consider = [&](int index) {
        if (index < 0 || index >= pageCount) return;
        if (index == excludePageIndex) return;
        if (!m_document->isPageLoaded(index)) return;
        result.append(index);
    };
    
    consider(anchor);
    for (int offset = 1; offset <= SEARCH_RADIUS; ++offset) {
        consider(anchor - offset);
        consider(anchor + offset);
    }
    
    return result;
}

bool DocumentViewport::clampObjectToPage(InsertedObject* obj, int pageIndex) const
{
    if (!obj) {
        return false;
    }
    
    QPointF clamped = clampObjectPositionToPage(pageIndex, obj->position, obj->size);
    if (clamped == obj->position) {
        return false;
    }
    
    obj->position = clamped;
    return true;
}

InsertedObject* DocumentViewport::objectAtPoint(const QPointF& docPoint) const
{
    if (!m_document) {
        return nullptr;
    }
    
    // Phase O3.5.5: Affinity filtering (Option A - Strict)
    // Only select objects where affinity == activeLayerIndex - 1
    // This ensures users can only select objects "tied to" the current layer.
    int affinityFilter = INT_MIN;  // Default: no filtering (for safety)
    
    if (m_document->isEdgeless()) {
        // Edgeless mode: use viewport-level active layer index
        affinityFilter = m_edgelessActiveLayerIndex - 1;
        
        // Objects are anchored in tile-local coordinates but may extend past
        // their own tile, so a point can be covered by an object anchored up to
        // maxObjectExtent away - and only by those. Walking every loaded tile
        // made hit-testing proportional to canvas size on every pointer move,
        // which the object tools do while merely hovering.
        const int tileSize = Document::EDGELESS_TILE_SIZE;
        const qreal reach = m_document->maxObjectExtent();
        const int minTx = static_cast<int>(std::floor((docPoint.x() - reach) / tileSize));
        const int maxTx = static_cast<int>(std::floor((docPoint.x() + reach) / tileSize));
        const int minTy = static_cast<int>(std::floor((docPoint.y() - reach) / tileSize));
        const int maxTy = static_cast<int>(std::floor((docPoint.y() + reach) / tileSize));
        
        for (int tx = minTx; tx <= maxTx; ++tx) {
            for (int ty = minTy; ty <= maxTy; ++ty) {
                Page* tile = m_document->getTile(tx, ty);
                if (!tile) continue;
                
                const QPointF tileLocal =
                    docPoint - QPointF(tx * tileSize, ty * tileSize);
                if (InsertedObject* obj = tile->objectAtPoint(tileLocal, affinityFilter)) {
                    return obj;
                }
            }
        }
    } else {
        // Paged mode: check the page at the point
        int pageIdx = pageAtPoint(docPoint);
        if (pageIdx >= 0) {
            Page* page = m_document->page(pageIdx);
            if (page) {
                // Paged mode: use page-level active layer index
                affinityFilter = page->activeLayerIndex - 1;
                
                // Convert to page-local coordinates
                QPointF pageLocal = docPoint - pagePosition(pageIdx);
                if (InsertedObject* obj = page->objectAtPoint(pageLocal, affinityFilter)) {
                    return obj;
                }
            }
        }
        
        // Fallback for objects sitting outside their page: current builds keep
        // objects contained, but documents saved before that could not. Without
        // this sweep such an object is visible yet impossible to select, since
        // the point it occupies belongs to no page (or to a different one).
        // Skipped entirely for documents that hold no objects at all, which is
        // the common case for a pointer move that hit nothing.
        if (m_document->maxObjectExtent() <= 0) {
            return nullptr;
        }
        
        for (int neighbour : loadedPagesNear(docPoint, pageIdx)) {
            Page* page = m_document->page(neighbour);
            if (!page) continue;
            
            InsertedObject* obj = page->objectAtPoint(docPoint - pagePosition(neighbour),
                                                      page->activeLayerIndex - 1);
            if (obj) {
                return obj;
            }
        }
    }
    
    return nullptr;
}

// ===== Add-page affordance =====
//
// A round button anchored under the last page, so appending a page does not
// require opening the page panel or having a keyboard attached. Built as a
// viewport-owned child widget rather than painted canvas chrome, following
// TextBoxFormatBar and LinkObjectBar: a widget receives its own clicks, so the
// press pipeline, the per-tool dispatch and off-page pan arming are untouched.
//
// The viewport only asks for a page. MainWindow owns the append itself, since
// that also has to mark the owning tab modified and refresh the page panel.

QRectF DocumentViewport::lastRowRect() const
{
    if (!m_document || m_document->isEdgeless()) {
        return QRectF();
    }
    const int count = m_document->pageCount();
    if (count <= 0) {
        return QRectF();
    }
    QRectF row = pageRect(count - 1);
    // An odd index in two-column mode means the last page is the right half of
    // a full row, so the row spans its left partner too. An even index means it
    // sits alone and the row is just that page.
    if (m_layoutMode == LayoutMode::TwoColumn && (count - 1) % 2 == 1) {
        const QRectF partner = pageRect(count - 2);
        if (!partner.isEmpty()) {
            row = row.united(partner);
        }
    }
    return row;
}

void DocumentViewport::ensureAddPageButton()
{
    if (m_addPageButton)
        return;

    m_addPageButton = new ActionBarButton(this);
    m_addPageButton->setIconName(QStringLiteral("addtab"));
    // Same string as PagePanelActionBar's button, so the two share a translation.
    m_addPageButton->setToolTip(tr("Add Page at End"));
    m_addPageButton->setDarkMode(m_isDarkMode);
    m_addPageButton->hide();

    connect(m_addPageButton, &ActionBarButton::clicked,
            this, &DocumentViewport::addPageRequested);
}

void DocumentViewport::syncAddPageButton()
{
    // Same predicate as the reserved band, so the button never appears without
    // room to scroll to it and the band is never reserved for nothing.
    if (addPageBandHeight() <= 0.0) {
        if (m_addPageButton)
            m_addPageButton->hide();
        return;
    }

    ensureAddPageButton();
    m_addPageButton->show();
    updateAddPageButtonGeometry();
    m_addPageButton->raise();
}

void DocumentViewport::updateAddPageButtonGeometry()
{
    if (!m_addPageButton || m_addPageButton->isHidden())
        return;

    const QRectF row = lastRowRect();
    if (row.isEmpty()) {
        m_addPageButton->hide();
        return;
    }

    // Deliberately not clamped into the viewport the way placeFloatingBar()
    // clamps the object bars: this button belongs to the document's end and
    // should scroll away with it. Qt clips it to the viewport on its own.
    const QPointF anchor = documentToViewport(QPointF(row.center().x(), row.bottom()));
    const int size = ActionBarButton::BUTTON_SIZE;
    m_addPageButton->setGeometry(qRound(anchor.x()) - size / 2,
                                 qRound(anchor.y()) + ADD_PAGE_BUTTON_GAP,
                                 size, size);
}

// ===== Object Resize (Phase O3.1) =====

QRectF DocumentViewport::objectBoundsInViewport(InsertedObject* obj) const
{
    if (!obj || !m_document) {
        return QRectF();
    }
    
    // Get object's document-space position
    QPointF docPos;
    
    // PERF FIX: During drag/resize, use cached tile/page index instead of searching
    // This is called multiple times per frame during drag, so caching is critical
    bool useCachedLocation = (m_isDraggingObjects || m_isResizingObject) &&
                             m_selectedObjects.size() == 1 &&
                             m_selectedObjects.first() == obj;
    
    if (m_document->isEdgeless()) {
        if (useCachedLocation) {
            // Fast path: use cached tile coordinate
            QPointF tileOrigin(m_dragObjectTileCoord.first * Document::EDGELESS_TILE_SIZE,
                               m_dragObjectTileCoord.second * Document::EDGELESS_TILE_SIZE);
            docPos = tileOrigin + obj->position;
        } else {
            // Slow path: search all tiles (only when not dragging)
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                                       coord.second * Document::EDGELESS_TILE_SIZE);
                    docPos = tileOrigin + obj->position;
                    break;
                }
            }
        }
    } else {
        if (useCachedLocation && m_dragObjectPageIndex >= 0) {
            // Fast path: use cached page index
            docPos = pagePosition(m_dragObjectPageIndex) + obj->position;
        } else {
            // Slow path: search pages
            // PERF FIX: Only search loaded pages to avoid triggering lazy loading
            for (int i : m_document->loadedPageIndices()) {
                Page* page = m_document->page(i);  // Already loaded, no disk I/O
                if (page && page->objectById(obj->id)) {
                    docPos = pagePosition(i) + obj->position;
                    break;
                }
            }
        }
    }
    
    // Convert document position to viewport coordinates
    QPointF vpTopLeft = documentToViewport(docPos);
    QSizeF vpSize(obj->size.width() * m_zoomLevel, obj->size.height() * m_zoomLevel);
    
    return QRectF(vpTopLeft, vpSize);
}

DocumentViewport::HandleHit DocumentViewport::objectHandleAtPoint(const QPointF& viewportPos) const
{
    // Only works with single selection
    if (m_selectedObjects.size() != 1) {
        return HandleHit::None;
    }
    
    InsertedObject* obj = m_selectedObjects.first();
    if (!obj) {
        return HandleHit::None;
    }
    if (m_inlineEditSession.active
        && obj->id == m_inlineEditSession.objectId) {
        return HandleHit::None;
    }
    
    // Annotations expose no handles. updateObjectResize() has always rejected
    // them, and a highlight's bounds are its text rects: resizing or rotating
    // them would detach the mark from the text it annotates.
    if (obj->type() == QLatin1String("link")) {
        return HandleHit::None;
    }

    // Get unrotated object bounds in viewport coordinates
    QRectF objRect = objectBoundsInViewport(obj);
    if (objRect.isEmpty()) {
        return HandleHit::None;
    }

    // Helper to rotate a point around center
    auto rotatePoint = [](const QPointF& pt, const QPointF& center, qreal angleDegrees) -> QPointF {
        if (qAbs(angleDegrees) < 0.01) return pt;
        qreal rad = qDegreesToRadians(angleDegrees);
        qreal cosA = qCos(rad);
        qreal sinA = qSin(rad);
        QPointF translated = pt - center;
        return QPointF(
            translated.x() * cosA - translated.y() * sinA + center.x(),
            translated.x() * sinA + translated.y() * cosA + center.y()
        );
    };
    
    QPointF vpCenter = objRect.center();
    
    // Calculate the 8 handle positions with rotation
    QPointF handles[8] = {
        rotatePoint(objRect.topLeft(), vpCenter, obj->rotation),                           // 0: TopLeft
        rotatePoint(QPointF(objRect.center().x(), objRect.top()), vpCenter, obj->rotation),// 1: Top
        rotatePoint(objRect.topRight(), vpCenter, obj->rotation),                          // 2: TopRight
        rotatePoint(QPointF(objRect.left(), objRect.center().y()), vpCenter, obj->rotation),  // 3: Left
        rotatePoint(QPointF(objRect.right(), objRect.center().y()), vpCenter, obj->rotation), // 4: Right
        rotatePoint(objRect.bottomLeft(), vpCenter, obj->rotation),                        // 5: BottomLeft
        rotatePoint(QPointF(objRect.center().x(), objRect.bottom()), vpCenter, obj->rotation),// 6: Bottom
        rotatePoint(objRect.bottomRight(), vpCenter, obj->rotation)                        // 7: BottomRight
    };
    
    // Rotation handle position (offset from top center in rotated direction)
    QPointF topCenter = handles[1];
    qreal rad = qDegreesToRadians(obj->rotation);
    QPointF rotateOffset(ROTATE_HANDLE_OFFSET * qSin(rad), -ROTATE_HANDLE_OFFSET * qCos(rad));
    QPointF rotatePos = topCenter + rotateOffset;
    
    // Use HANDLE_HIT_SIZE for hit testing (touch-friendly)
    qreal hitRadius = HANDLE_HIT_SIZE / 2.0;
    
    // Check rotation handle first (has priority)
    if (QLineF(viewportPos, rotatePos).length() <= hitRadius) {
        return HandleHit::Rotate;
    }

    // User text boxes derive height from content, so only expose width
    // handles. OCR text remains geometry-driven and keeps all handles.
    if (obj->type() == QLatin1String("textbox")) {
        if (QLineF(viewportPos, handles[3]).length() <= hitRadius)
            return HandleHit::Left;
        if (QLineF(viewportPos, handles[4]).length() <= hitRadius)
            return HandleHit::Right;
        return HandleHit::None;
    }
    
    // Check the 8 resize handles
    static const HandleHit handleTypes[8] = {
        HandleHit::TopLeft, HandleHit::Top, HandleHit::TopRight,
        HandleHit::Left, HandleHit::Right,
        HandleHit::BottomLeft, HandleHit::Bottom, HandleHit::BottomRight
    };
    
    for (int i = 0; i < 8; ++i) {
        if (QLineF(viewportPos, handles[i]).length() <= hitRadius) {
            return handleTypes[i];
        }
    }
    
    return HandleHit::None;
}

void DocumentViewport::updateObjectResize(const QPointF& currentViewport)
{
    // Phase O3.1.4: Resize logic implementation
    // BF-Rotation: Fixed to work correctly with rotated objects by converting
    // delta to local coordinates (same approach as lasso updateScaleFromHandle)
    
    if (m_selectedObjects.size() != 1) return;
    InsertedObject* obj = m_selectedObjects.first();
    if (!obj) return;
    
    // Annotations don't resize - only move is allowed. An icon-only annotation
    // has a fixed 24x24 badge, and a highlight's bounds are its text rects, so
    // either way resizing would only distort it.
    if (obj->type() == "link") {
        return;
    }
    
    // Convert positions to document coordinates
    QPointF currentDoc = viewportToDocument(currentViewport);
    
        // -----------------------------------------------------------------
        // Rotation (Phase O3.1.8.1): Rotate object around its center
        // -----------------------------------------------------------------
    if (m_objectResizeHandle == HandleHit::Rotate) {
        // BF: Use m_resizeObjectDocCenter (document-global) for consistent coordinates
        // with the pointer position from viewportToDocument()
            
            // Angle from center to current pointer (in document coords)
            // atan2 returns radians, with 0 pointing right (+X), positive going counterclockwise
            // We add 90° because the rotation handle starts above the object (at 12 o'clock)
            qreal angle = qRadiansToDegrees(
            qAtan2(currentDoc.y() - m_resizeObjectDocCenter.y(), 
                   currentDoc.x() - m_resizeObjectDocCenter.x())
            ) + 90.0;
            
            // Normalize to 0-360 range
            while (angle < 0) angle += 360.0;
            while (angle >= 360) angle -= 360.0;
            
            // Snap to 15° increments by default
            // TODO O3.1.8.1: Check Shift key for free rotation (no snap)
            angle = qRound(angle / 15.0) * 15.0;
            
            obj->rotation = angle;
            
            // Rotation leaves position/size alone, but clamp anyway so a
            // rotated object near an edge can never end up unreachable.
            clampObjectToPage(obj, m_resizeObjectPageIndex);
            updateTextBoxFormatBarGeometry();
            updateLinkObjectBarGeometry();
            return;  // Don't apply resize logic below
        }
    
    // -----------------------------------------------------------------
    // Scale: Use same approach as lasso selection (updateScaleFromHandle)
    // Convert delta to local coordinates using inverse rotation
    // -----------------------------------------------------------------
    
    // BF: Use m_resizeObjectDocCenter (document-global) for scale factor calculation
    // because the pointer position from viewportToDocument() is document-global.
    // In edgeless mode, m_resizeOriginalPosition is tile-local but currentDoc is
    // document-global - this mismatch caused extreme scaling jumps!
    
    // Tile-local center (for final position calculation - obj->position is tile-local)
    QPointF center = m_resizeOriginalPosition + 
                     QPointF(m_resizeOriginalSize.width() / 2.0, 
                             m_resizeOriginalSize.height() / 2.0);
    
    // Original half-sizes (distances from center to edges in local space)
    qreal halfW = m_resizeOriginalSize.width() / 2.0;
    qreal halfH = m_resizeOriginalSize.height() / 2.0;
    
    // Get current pointer position relative to document-global center
    // (both values are now in document coordinates)
    qreal dx = currentDoc.x() - m_resizeObjectDocCenter.x();
    qreal dy = currentDoc.y() - m_resizeObjectDocCenter.y();
    
    // Convert to local coordinates using inverse rotation
    // (same math as lasso updateScaleFromHandle)
    qreal rotRad = qDegreesToRadians(m_resizeOriginalRotation);
    qreal cosR = qCos(-rotRad);  // Inverse rotation
    qreal sinR = qSin(-rotRad);
    qreal localX = dx * cosR - dy * sinR;
    qreal localY = dx * sinR + dy * cosR;

    if (m_hasResizeTextBoxState
        && (m_objectResizeHandle == HandleHit::Left
            || m_objectResizeHandle == HandleHit::Right)) {
        auto* textBox = static_cast<TextBoxObject*>(obj);
        qreal proposedWidth = m_objectResizeHandle == HandleHit::Right
            ? localX + halfW
            : halfW - localX;
        proposedWidth = qMax(TextBoxObject::MINIMUM_WIDTH, proposedWidth);
        if (m_document && !m_document->isEdgeless()
            && m_resizeObjectPageIndex >= 0) {
            proposedWidth = qMin(
                proposedWidth,
                qMax<qreal>(TextBoxObject::MINIMUM_WIDTH,
                            m_document->pageSizeAt(
                                m_resizeObjectPageIndex).width()));
        }

        if (!m_textBoxResizeActivated
            && qAbs(proposedWidth - m_resizeOriginalSize.width()) < 0.01) {
            return;
        }

        if (!m_textBoxResizeActivated) {
            textBox->applyState(m_resizeOriginalTextBoxState);
            if (textBox->usesLegacyLayout())
                textBox->upgradeToCurrentLayout();
            m_resizeBaseTextBoxState = textBox->captureState();
            m_resizeLastAcceptedTextBoxState =
                m_resizeOriginalTextBoxState;
            m_textBoxResizeActivated = true;
        }

        textBox->applyState(m_resizeBaseTextBoxState);
        textBox->reflowToWidth(proposedWidth);
        TextBoxState candidate = textBox->captureState();

        auto rotatedObjectPoint = [](const TextBoxState& state,
                                     const QPointF& localPoint) {
            const QPointF center(
                state.size.width() / 2.0, state.size.height() / 2.0);
            const QPointF delta = localPoint - center;
            const qreal radians = qDegreesToRadians(state.rotation);
            const QPointF rotated(
                delta.x() * qCos(radians) - delta.y() * qSin(radians),
                delta.x() * qSin(radians) + delta.y() * qCos(radians));
            return state.position + center + rotated;
        };
        auto positionForAnchoredPoint = [](const TextBoxState& state,
                                           const QPointF& localPoint,
                                           const QPointF& targetPoint) {
            const QPointF center(
                state.size.width() / 2.0, state.size.height() / 2.0);
            const QPointF delta = localPoint - center;
            const qreal radians = qDegreesToRadians(state.rotation);
            const QPointF rotated(
                delta.x() * qCos(radians) - delta.y() * qSin(radians),
                delta.x() * qSin(radians) + delta.y() * qCos(radians));
            return targetPoint - center - rotated;
        };

        const bool resizingRight =
            m_objectResizeHandle == HandleHit::Right;
        const QPointF originalAnchor = rotatedObjectPoint(
            m_resizeOriginalTextBoxState,
            resizingRight
                ? QPointF(0.0, 0.0)
                : QPointF(m_resizeOriginalTextBoxState.size.width(), 0.0));
        const QPointF candidateLocalAnchor = resizingRight
            ? QPointF(0.0, 0.0)
            : QPointF(candidate.size.width(), 0.0);
        candidate.position = positionForAnchoredPoint(
            candidate, candidateLocalAnchor, originalAnchor);

        if (!textBoxGeometryProposalAllowed(
                m_resizeOriginalTextBoxState, candidate,
                m_resizeObjectPageIndex)) {
            textBox->applyState(m_resizeLastAcceptedTextBoxState);
            showObjectGeometryFeedback(
                tr("Text box cannot grow beyond the page"),
                objectBoundsInViewport(textBox));
            updateTextBoxFormatBarGeometry();
            return;
        }

        textBox->applyState(candidate);
        m_resizeLastAcceptedTextBoxState = candidate;
        m_textBoxResizeChanged =
            candidate.size != m_resizeOriginalTextBoxState.size
            || candidate.position != m_resizeOriginalTextBoxState.position
            || candidate.textLayoutVersion
                != m_resizeOriginalTextBoxState.textLayoutVersion
            || !qFuzzyCompare(1.0 + candidate.fontSize,
                              1.0 + m_resizeOriginalTextBoxState.fontSize);
        updateTextBoxFormatBarGeometry();
        return;
    }
    
    // Calculate scale factors based on which handle is being dragged
    qreal scaleX = 1.0;
    qreal scaleY = 1.0;
    
    // Determine which edges are being scaled
    // Positive half-size = right/bottom edge, negative = left/top edge
    switch (m_objectResizeHandle) {
        case HandleHit::TopLeft:
            if (halfW > 0.001) scaleX = -localX / halfW;  // Left edge: -halfW
            if (halfH > 0.001) scaleY = -localY / halfH;  // Top edge: -halfH
            break;
        case HandleHit::Top:
            if (halfH > 0.001) scaleY = -localY / halfH;
            break;
        case HandleHit::TopRight:
            if (halfW > 0.001) scaleX = localX / halfW;   // Right edge: +halfW
            if (halfH > 0.001) scaleY = -localY / halfH;
            break;
        case HandleHit::Left:
            if (halfW > 0.001) scaleX = -localX / halfW;
            break;
        case HandleHit::Right:
            if (halfW > 0.001) scaleX = localX / halfW;
            break;
        case HandleHit::BottomLeft:
            if (halfW > 0.001) scaleX = -localX / halfW;
            if (halfH > 0.001) scaleY = localY / halfH;   // Bottom edge: +halfH
            break;
        case HandleHit::Bottom:
            if (halfH > 0.001) scaleY = localY / halfH;
            break;
        case HandleHit::BottomRight:
            if (halfW > 0.001) scaleX = localX / halfW;
            if (halfH > 0.001) scaleY = localY / halfH;
            break;
        default:
            return;
    }
    
    // Aspect ratio enforcement for locked ImageObjects
    if (auto* img = dynamic_cast<ImageObject*>(obj)) {
        if (img->maintainAspectRatio && img->originalAspectRatio > 0.0) {
            bool isCorner = (m_objectResizeHandle == HandleHit::TopLeft ||
                             m_objectResizeHandle == HandleHit::TopRight ||
                             m_objectResizeHandle == HandleHit::BottomLeft ||
                             m_objectResizeHandle == HandleHit::BottomRight);
            bool isHorizontalEdge = (m_objectResizeHandle == HandleHit::Left ||
                                     m_objectResizeHandle == HandleHit::Right);
            if (isCorner) {
                qreal uniform = (scaleX + scaleY) / 2.0;
                scaleX = uniform;
                scaleY = uniform;
            } else if (isHorizontalEdge) {
                scaleY = scaleX;
            } else {
                scaleX = scaleY;
            }
        }
    }
    
    // Clamp scale factors (prevent flip and ensure minimum size)
    const qreal MIN_SCALE = 0.1;
    qreal maxScaleX = 10.0;
    qreal maxScaleY = 10.0;
    
    // Paged mode: cap the scale so the object cannot grow larger than the page.
    // The cap depends only on the page size, not on where the object sits: an
    // object flush against an edge still grows, and the position clamp below
    // slides it inward. Capping the scale rather than the resulting rect keeps
    // this compatible with the aspect-ratio lock above, so a locked image
    // shrinks uniformly instead of distorting.
    if (m_document && !m_document->isEdgeless() && m_resizeObjectPageIndex >= 0) {
        QSizeF pageSize = m_document->pageSizeAt(m_resizeObjectPageIndex);
        qreal pageLimitX = ObjectConstraints::maxScaleToFitPage(
            m_resizeOriginalSize.width(), pageSize.width());
        qreal pageLimitY = ObjectConstraints::maxScaleToFitPage(
            m_resizeOriginalSize.height(), pageSize.height());
        
        // A locked aspect ratio scales both axes together, so the tighter of
        // the two limits has to apply to both.
        auto* lockedImage = dynamic_cast<ImageObject*>(obj);
        if (lockedImage && lockedImage->maintainAspectRatio &&
            lockedImage->originalAspectRatio > 0.0) {
            qreal uniformLimit = qMin(pageLimitX, pageLimitY);
            pageLimitX = uniformLimit;
            pageLimitY = uniformLimit;
        }
        
        // Never cap below MIN_SCALE: an object that already overflows its page
        // must still be shrinkable back into bounds.
        maxScaleX = qMin(maxScaleX, qMax(pageLimitX, MIN_SCALE));
        maxScaleY = qMin(maxScaleY, qMax(pageLimitY, MIN_SCALE));
    }
    
    scaleX = qBound(MIN_SCALE, scaleX, maxScaleX);
    scaleY = qBound(MIN_SCALE, scaleY, maxScaleY);
    
    // Calculate new size
    QSizeF newSize(m_resizeOriginalSize.width() * scaleX,
                   m_resizeOriginalSize.height() * scaleY);
    
    // Enforce minimum size
    const qreal MIN_SIZE = 10.0;
    if (newSize.width() < MIN_SIZE) newSize.setWidth(MIN_SIZE);
    if (newSize.height() < MIN_SIZE) newSize.setHeight(MIN_SIZE);
    
    // Calculate new position (keeping center fixed)
    // Position is top-left corner, which is center - half of new size
    QPointF newPos = center - QPointF(newSize.width() / 2.0, newSize.height() / 2.0);
    
    // Growth is symmetric about the centre, so an object near an edge would
    // spill over it. Sliding the result back in lets it keep growing away from
    // the edge instead of refusing to resize at all.
    newPos = clampObjectPositionToPage(m_resizeObjectPageIndex, newPos, newSize);
    
    // Apply to object
    obj->position = newPos;
    obj->size = newSize;
}

QRectF DocumentViewport::visibleRect() const
{
    // Convert viewport bounds to document coordinates
    qreal viewWidth = width() / m_zoomLevel;
    qreal viewHeight = height() / m_zoomLevel;
    
    return QRectF(m_panOffset, QSizeF(viewWidth, viewHeight));
}

QVector<int> DocumentViewport::visiblePages() const
{
    QVector<int> result;
    
    if (!m_document || m_document->pageCount() == 0) {
        return result;
    }
    
    // For edgeless documents, page 0 is always visible
    if (m_document->isEdgeless()) {
        result.append(0);
        return result;
    }
    
    // Ensure cache is valid for O(1) page position lookup
    ensurePageLayoutCache();
    
    QRectF viewRect = visibleRect();
    int pageCount = m_document->pageCount();
    
    // For single column: use binary search to find visible range (O(log n))
    if (m_layoutMode == LayoutMode::SingleColumn && !m_pageYCache.isEmpty()) {
        qreal viewTop = viewRect.top();
        qreal viewBottom = viewRect.bottom();
        
        // Binary search for first page that might be visible
        int low = 0;
        int high = pageCount - 1;
        int firstCandidate = pageCount;  // Beyond last page
        
        while (low <= high) {
            int mid = (low + high) / 2;
            qreal pageY = m_pageYCache[mid];
            // PERF FIX: Use pageSizeAt() to avoid triggering lazy loading in binary search
            QSizeF pageSize = m_document->pageSizeAt(mid);
            qreal pageBottom = pageY + pageSize.height();
            
            if (pageBottom < viewTop) {
                // Page is entirely above viewport
                low = mid + 1;
            } else {
                // Page might be visible
                firstCandidate = mid;
                high = mid - 1;
            }
        }
        
        // Now iterate from first candidate until pages are below viewport
        for (int i = firstCandidate; i < pageCount; ++i) {
            qreal pageY = m_pageYCache[i];
            if (pageY > viewBottom) {
                // This and all subsequent pages are below viewport
                break;
            }
            
            QRectF rect = pageRect(i);  // O(1) now
            if (rect.intersects(viewRect)) {
                result.append(i);
            }
        }
        
        return result;
    }
    
    // PERF FIX: For two-column, use binary search on Y cache to find visible rows
    // Then only check pages in those rows instead of all 3600+ pages
    if (!m_pageYCache.isEmpty()) {
        qreal viewTop = viewRect.top();
        qreal viewBottom = viewRect.bottom();
        
        // Binary search for first row that might be visible
        // In two-column mode, rows are at even indices (0, 2, 4, ...)
        int numRows = (pageCount + 1) / 2;
        int low = 0;
        int high = numRows - 1;
        int firstRow = numRows;  // Beyond last row
        
        while (low <= high) {
            int mid = (low + high) / 2;
            int pageIdx = mid * 2;  // First page of row
            qreal rowY = m_pageYCache[pageIdx];
            
            // Get row height (max of both pages in row)
            QSizeF leftSize = m_document->pageSizeAt(pageIdx);
            QSizeF rightSize = (pageIdx + 1 < pageCount) ? m_document->pageSizeAt(pageIdx + 1) : QSizeF();
            qreal rowHeight = qMax(leftSize.height(), rightSize.height());
            qreal rowBottom = rowY + rowHeight;
            
            if (rowBottom < viewTop) {
                // Row is entirely above viewport
                low = mid + 1;
            } else {
                // Row might be visible
                firstRow = mid;
                high = mid - 1;
            }
        }
        
        // Now iterate from first visible row until rows are below viewport
        for (int row = firstRow; row < numRows; ++row) {
            int leftIdx = row * 2;
            qreal rowY = m_pageYCache[leftIdx];
            
            if (rowY > viewBottom) {
                // This and all subsequent rows are below viewport
                break;
            }
            
            // Check both pages in row
            QRectF leftRect = pageRect(leftIdx);
            if (leftRect.intersects(viewRect)) {
                result.append(leftIdx);
            }
            
            int rightIdx = leftIdx + 1;
            if (rightIdx < pageCount) {
                QRectF rightRect = pageRect(rightIdx);
                if (rightRect.intersects(viewRect)) {
                    result.append(rightIdx);
                }
            }
        }
        
        return result;
    }
    
    // Fallback: linear search if cache not available
    for (int i = 0; i < pageCount; ++i) {
        QRectF rect = pageRect(i);
        if (rect.intersects(viewRect)) {
            result.append(i);
        }
    }
    
    return result;
}


// ===== Highlighter Tool Methods (Phase A) =====

// Note: PDF_TO_PAGE_SCALE / PAGE_TO_PDF_SCALE live in ViewportObjectHelpers.h.

void DocumentViewport::loadTextBoxesForPage(int pageIndex)
{
    // Already cached?
    if (pageIndex == m_textBoxCachePageIndex && !m_textBoxCache.isEmpty()) {
        return;
    }
    
    m_textBoxCache.clear();
    m_textBoxCachePageIndex = -1;
    
    if (!m_document || pageIndex < 0 || pageIndex >= m_document->pageCount()) {
        return;
    }
    
    // Check if page has PDF background
    Page* page = m_document->page(pageIndex);
    if (!page || page->backgroundType != Page::BackgroundType::PDF) {
        return;
    }
    
    // Resolve the page's own PDF source (empty id = primary), so text selection
    // works for imported/non-primary PDF-backed pages, not just the primary PDF.
    // Mirrors PdfSearchEngine::searchPage and the page-rendering path.
    QString srcId;
    int pdfPageIdx = -1;
    if (!m_document->pdfBindingForNotebookPage(pageIndex, srcId, pdfPageIdx)) {
        return;
    }
    const PdfProvider* pdf = m_document->providerForSource(srcId);
    const int providerPage = m_document->resolveSourcePageIndex(srcId, pdfPageIdx);
    if (!pdf || !pdf->supportsTextExtraction() || providerPage < 0) {
        return;
    }

    m_textBoxCache = pdf->textBoxes(providerPage);
    m_textBoxCachePageIndex = pageIndex;
}

void DocumentViewport::clearTextBoxCache()
{
    m_textBoxCache.clear();
    m_textBoxCachePageIndex = -1;
    m_lastHitBoxIndex = -1;  // Reset locality hint
}

// ===== Incremental Stroke Rendering (Task 2.3) =====

void DocumentViewport::resetCurrentStrokeCache()
{
    // Create cache at viewport size with high DPI support
    qreal dpr = devicePixelRatioF();
    QSize physicalSize(static_cast<int>(width() * dpr), 
                       static_cast<int>(height() * dpr));
    
    // Reuse existing pixmap if size and DPR match (avoids expensive reallocation).
    // At 1280x800 this is a 4MB alloc+free cycle; at 4K it's ~33MB.
    // On memory-bandwidth-limited devices (e.g. Cortex-A9), avoiding the
    // reallocation saves significant time at stroke start.
    if (m_currentStrokeCache.isNull()
        || m_currentStrokeCache.size() != physicalSize
        || !qFuzzyCompare(m_currentStrokeCache.devicePixelRatio(), dpr)) {
        m_currentStrokeCache = QPixmap(physicalSize);
        m_currentStrokeCache.setDevicePixelRatio(dpr);
    }
    m_currentStrokeCache.fill(Qt::transparent);
    m_lastRenderedPointIndex = 0;
    m_lastRenderedEndPressure = -1.0;
    
    // Track the transform state when cache was created
    m_cacheZoom = m_zoomLevel;
    m_cachePan = m_panOffset;
}

QRect DocumentViewport::currentStrokeTailRect(int fromIndex, const QTransform& toCache) const
{
    const int n = static_cast<int>(m_currentStroke.points.size());
    if (fromIndex < 0 || fromIndex >= n) {
        return QRect();
    }
    
    qreal minX = m_currentStroke.points[fromIndex].pos.x();
    qreal maxX = minX;
    qreal minY = m_currentStroke.points[fromIndex].pos.y();
    qreal maxY = minY;
    for (int i = fromIndex + 1; i < n; ++i) {
        const QPointF& pos = m_currentStroke.points[i].pos;
        minX = qMin(minX, pos.x());
        maxX = qMax(maxX, pos.x());
        minY = qMin(minY, pos.y());
        maxY = qMax(maxY, pos.y());
    }
    
    // A full thickness of padding: half covers the outline's own half-width at
    // maximum pressure, the rest absorbs the Catmull-Rom curve bowing outside the
    // control points it was built from.
    const qreal pad = m_currentStroke.baseThickness + 2.0;
    const QRectF bounds(minX - pad, minY - pad,
                        (maxX - minX) + pad * 2.0, (maxY - minY) + pad * 2.0);
    
    // Two more pixels after mapping for the antialiased fringe.
    return toCache.mapRect(bounds).toAlignedRect().adjusted(-2, -2, 2, 2)
        .intersected(QRect(0, 0, width(), height()));
}

QVector<QPair<int, int>> DocumentViewport::currentStrokeRangesTouching(
    const QRect& cacheRect, const QTransform& toCache) const
{
    QVector<QPair<int, int>> merged;
    const int n = static_cast<int>(m_currentStroke.points.size());
    if (n < 2) {
        return merged;
    }

    // Padding around a segment's control points: half the widest outline
    // (baseThickness/2 at full pressure) plus Catmull-Rom overshoot and the
    // antialiased fringe.
    const qreal pad = m_currentStroke.baseThickness + 2.0;
    const qreal halfWidth = m_currentStroke.baseThickness * 0.5 + 2.0;
    const QRectF target(cacheRect);

    auto pointsTouch = [&](int first, int last, qreal margin) {
        first = qMax(0, first);
        last = qMin(n - 1, last);
        if (first > last) {
            return false;
        }
        qreal minX = m_currentStroke.points[first].pos.x();
        qreal maxX = minX;
        qreal minY = m_currentStroke.points[first].pos.y();
        qreal maxY = minY;
        for (int i = first + 1; i <= last; ++i) {
            const QPointF& pos = m_currentStroke.points[i].pos;
            minX = qMin(minX, pos.x());
            maxX = qMax(maxX, pos.x());
            minY = qMin(minY, pos.y());
            maxY = qMax(maxY, pos.y());
        }
        const QRectF box(minX - margin, minY - margin,
                         (maxX - minX) + margin * 2.0,
                         (maxY - minY) + margin * 2.0);
        return toCache.mapRect(box).adjusted(-2.0, -2.0, 2.0, 2.0)
            .intersects(target);
    };

    // A sliced sub-stroke reproduces the full stroke's outline exactly for
    // every interior segment; only the splice ends differ (clamped Catmull-Rom
    // control point, endpoint tangent, round cap), and those differences sit
    // within half a stroke width of the first/last spliced points. Walk each
    // run's ends outward along the path until the deviating region is
    // completely outside the region being repainted. A fixed four-point
    // context was only enough for thin pens: with wide ink the deviation
    // stayed inside the repainted tail, so every incremental step baked a
    // small shape error the committed full-stroke outline did not have.
    auto startDeviationTouches = [&](int c) {
        return pointsTouch(c - 1, c + 2, halfWidth);
    };
    auto endDeviationTouches = [&](int e) {
        return pointsTouch(e - 2, e + 1, halfWidth);
    };

    int runStart = -1;
    auto flushRun = [&](int runEndSegment) {
        if (runStart < 0) {
            return;
        }
        int first = runStart;
        int last = runEndSegment + 1;  // point index
        while (first > 0 && startDeviationTouches(first)) {
            --first;
        }
        // A range that already ends at the stroke's true end needs no trailing
        // context: the committed stroke ends there too.
        if (last < n - 1) {
            while (last < n - 1 && endDeviationTouches(last)) {
                ++last;
            }
        }
        if (!merged.isEmpty() && first <= merged.last().second) {
            merged.last().second = qMax(merged.last().second, last);
        } else {
            merged.append({first, last});
        }
    };

    for (int i = 0; i + 1 < n; ++i) {
        // Testing segments rather than points keeps a long segment that merely
        // passes through the region from being missed.
        const bool touches = pointsTouch(i, i + 1, pad);
        if (touches && runStart < 0) {
            runStart = i;
        } else if (!touches && runStart >= 0) {
            flushRun(i - 1);
            runStart = -1;
        }
    }
    if (runStart >= 0) {
        flushRun(n - 2);
    }
    return merged;
}

void DocumentViewport::renderCurrentStrokeIncremental(QPainter& painter)
{
    // ========== In-Progress Stroke Rendering ==========
    // Renders the current stroke to m_currentStrokeCache using the same
    // VectorLayer::renderStroke() path as finalized strokes, giving it
    // Catmull-Rom smoothed curves. New points rewrite only the tail of the
    // cache (tracked via m_lastRenderedPointIndex); repaints that added no
    // points reuse it as-is.
    
    const int n = static_cast<int>(m_currentStroke.points.size());
    if (n < 1) return;
    
    // For paged mode, require valid drawing page
    bool isEdgeless = m_document && m_document->isEdgeless();
    if (!isEdgeless && m_activeDrawingPage < 0) return;
    
    // Ensure cache is valid (may need recreation after resize or transform change)
    qreal dpr = devicePixelRatioF();
    QSize expectedSize(static_cast<int>(width() * dpr), 
                       static_cast<int>(height() * dpr));
    
    // Check if cache needs full rebuild (size changed, or transform changed during drawing)
    bool needsRebuild = m_currentStrokeCache.isNull() || 
                        m_currentStrokeCache.size() != expectedSize ||
                        !qFuzzyCompare(m_cacheZoom, m_zoomLevel) ||
                        m_cachePan != m_panOffset;
    
    if (needsRebuild) {
        resetCurrentStrokeCache();
        // Must re-render all points since transform changed
    }
    
    // ========== Sub-Pixel Grid Alignment ==========
    // In the CPU path the layer zoom cache rasterizes strokes in page-local
    // coordinates where the page origin is always at physical pixel (0,0), so
    // snapping the live origin to the nearest integer physical pixel keeps the
    // live stroke aligned with the committed stroke.
    // In the GPU path tiles are rasterized at the exact page coordinates and
    // placed at fractional viewport positions; snapping the live overlay to a
    // different grid made ink appear shifted left by up to a pixel (most
    // visible at 125%/150% Windows scaling) and jump on pen-up. No snap there.
    QPointF snapOrigin;
    if (isEdgeless) {
        int tileSize = Document::EDGELESS_TILE_SIZE;
        int tx = static_cast<int>(std::floor(m_currentStroke.points[0].pos.x() / tileSize));
        int ty = static_cast<int>(std::floor(m_currentStroke.points[0].pos.y() / tileSize));
        snapOrigin = QPointF(tx * tileSize, ty * tileSize);
    } else {
        snapOrigin = pagePosition(m_activeDrawingPage);
    }
    QPointF snapCorrection(0.0, 0.0);
    if (!gpuBaseInUse()) {
        const QPointF originPhysical = (snapOrigin - m_panOffset) * m_zoomLevel * dpr;
        snapCorrection = QPointF(std::round(originPhysical.x()) - originPhysical.x(),
                                 std::round(originPhysical.y()) - originPhysical.y());
    }
    
    // Pre-compute the snap translate in logical pixels (reused by cache painter and end cap)
    qreal snapTxLogical = snapCorrection.x() / dpr;
    qreal snapTyLogical = snapCorrection.y() / dpr;
    
    // ========== Semi-Transparent Stroke Rendering ==========
    // For strokes with alpha < 255 (e.g., marker at 50% opacity), we draw
    // with FULL OPACITY to the cache, then blit with the desired opacity.
    // This prevents alpha compounding at segment joints / cap overlaps.
    
    int strokeAlpha = m_currentStroke.color.alpha();
    bool hasSemiTransparency = (strokeAlpha < 255);
    
    // Update the cache when new points arrive, rewriting only the tail whose
    // shape can still change and leaving the settled prefix in place. Redrawing
    // the whole stroke per point costs O(n) each frame and O(n^2) across the
    // stroke, which is what drags a long stroke below 1 fps on slower tablets.
    // A pointer sample that lands inside the decimation radius can also raise
    // the last point's pressure without adding a point; that changes the tail's
    // width just like a new point does, so it redraws the tail too (otherwise
    // the live tip kept the old width while the committed stroke used the new).
    const qreal endPressure = n >= 1 ? m_currentStroke.points[n - 1].pressure : -1.0;
    const bool grew = n > m_lastRenderedPointIndex;
    const bool endPressureChanged = n >= 2 && n == m_lastRenderedPointIndex
        && !qFuzzyCompare(m_lastRenderedEndPressure + 1.0, endPressure + 1.0);
    if ((grew || endPressureChanged) && n >= 2) {
        // Same mapping the cache was rasterized with, kept as a QTransform so the
        // tail bounds can be carried into cache pixels by exactly that mapping.
        QTransform toCache;
        toCache.translate(snapTxLogical, snapTyLogical);
        toCache.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
        toCache.scale(m_zoomLevel, m_zoomLevel);
        if (!isEdgeless) {
            toCache.translate(snapOrigin.x(), snapOrigin.y());
        }
        
        // Everything drawn into the cache is fully opaque; the stroke's own alpha
        // is applied once at blit time, so overlapping ranges, caps and joints
        // cannot compound and repainting a region twice is harmless.
        auto renderRange = [&](QPainter& cachePainter, int first, int last) {
            // Copying the stroke shares its point vector, so slicing a range out
            // of the copy costs only that range.
            VectorStroke segment = m_currentStroke;
            segment.points = m_currentStroke.points.mid(first, last - first + 1);
            if (hasSemiTransparency) {
                segment.color.setAlpha(255);
            }
            VectorLayer::renderStroke(cachePainter, segment);
        };
        
        // A reset cache holds nothing, so there is no settled content to preserve.
        if (m_lastRenderedPointIndex <= 0) {
            m_currentStrokeCache.fill(Qt::transparent);
            
            QPainter cachePainter(&m_currentStrokeCache);
            cachePainter.setRenderHint(QPainter::Antialiasing, true);
            cachePainter.setWorldTransform(toCache);
            renderRange(cachePainter, 0, n - 1);
        } else {
            // Whatever the previous render left volatile has to be redone, along
            // with every point added since (or the whole tail when only the head
            // pressure moved).
            const int anchor = endPressureChanged ? n : m_lastRenderedPointIndex;
            const int redrawFrom =
                qBound(0, anchor - 1 - STROKE_TAIL_VOLATILE_POINTS, n - 1);
            const QRect tailRect = currentStrokeTailRect(redrawFrom, toCache);
            
            // An empty rect means the new points are off-screen; the cache only
            // spans the viewport, so there is nothing to repaint.
            if (!tailRect.isEmpty()) {
                // Clearing the region also removes any older part of the stroke
                // that crosses it, so the repaint covers every range reaching in,
                // not just the tail.
                const QVector<QPair<int, int>> ranges =
                    currentStrokeRangesTouching(tailRect, toCache);
                
                QPainter cachePainter(&m_currentStrokeCache);
                cachePainter.setCompositionMode(QPainter::CompositionMode_Clear);
                cachePainter.fillRect(tailRect, Qt::transparent);
                cachePainter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                
                // A hard-edged clip keeps settled pixels outside the region
                // untouched, and the context points make the geometry inside it
                // identical to a full render, so the two meet without a seam.
                cachePainter.setClipRect(tailRect);
                cachePainter.setRenderHint(QPainter::Antialiasing, true);
                cachePainter.setWorldTransform(toCache);
                
                if (ranges.size() == 1) {
                    // Single sub-stroke: the exact same call the committed
                    // stroke uses, so the pixels match a full render bit for bit.
                    renderRange(cachePainter, ranges.first().first,
                                ranges.first().second);
                } else if (ranges.size() > 1) {
                    // Several parts of the stroke cross the tail (loops,
                    // zigzags). Filling them as separate polygons would blend
                    // their antialiased edges with SourceOver on top of each
                    // other, while the committed stroke is one winding-filled
                    // polygon; merge them into one winding path instead.
                    QPainterPath combined;
                    combined.setFillRule(Qt::WindingFill);
                    for (const QPair<int, int>& range : ranges) {
                        VectorStroke segment = m_currentStroke;
                        segment.points = m_currentStroke.points.mid(
                            range.first, range.second - range.first + 1);
                        if (segment.points.size() < 2) {
                            continue;
                        }
                        const VectorLayer::StrokePolygonResult poly =
                            VectorLayer::buildStrokePolygon(segment);
                        if (poly.isSinglePoint) {
                            continue;
                        }
                        const QPolygonF outline =
                            poly.fillOutlineValid ? poly.fillOutline
                                                  : VectorLayer::strokeFillOutline(poly);
                        combined.addPolygon(outline);
                        combined.closeSubpath();
                    }
                    QColor ink = m_currentStroke.color;
                    ink.setAlpha(255);
                    cachePainter.setPen(Qt::NoPen);
                    cachePainter.setBrush(ink);
                    cachePainter.drawPath(combined);
                }
            }
        }
        
        m_lastRenderedPointIndex = n;
        m_lastRenderedEndPressure = endPressure;
    }
    
    // Blit the cached current stroke to the viewport
    // For semi-transparent strokes, apply the alpha here (not per-segment)
    if (hasSemiTransparency) {
        painter.setOpacity(strokeAlpha / 255.0);
    }
    painter.drawPixmap(0, 0, m_currentStrokeCache);
    if (hasSemiTransparency) {
        painter.setOpacity(1.0);  // Restore full opacity
    }
    
    // The cached body of a two-or-more-point stroke already ends with the
    // polygon's folded round end cap - exactly the cap the committed stroke
    // gets. Drawing a second ellipse on top of it used to double-render the
    // tip: its independent antialiasing and its unclamped radius
    // (qMax(width, 1.0)/2 vs the polygon's clamped pressure) made thick pens
    // look slightly different while writing than after pen-up. Only the
    // single-point stroke is not in the cache yet and still needs its dot.
    if (n == 1) {
        painter.save();
        
        // Apply same sub-pixel snap so the dot aligns with the cached stroke body
        painter.translate(snapTxLogical, snapTyLogical);
        
        painter.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
        painter.scale(m_zoomLevel, m_zoomLevel);
        
        // For paged mode, translate to page position
        // For edgeless, stroke points are already in document coords
        if (!isEdgeless) {
            painter.translate(snapOrigin);
        }
        
        qreal endRadius = m_currentStroke.baseThickness * m_currentStroke.points[0].pressure / 2.0;
        painter.setPen(Qt::NoPen);
        painter.setBrush(m_currentStroke.color);
        painter.drawEllipse(m_currentStroke.points[0].pos, endRadius, endRadius);
        
        painter.restore();
    }
}
