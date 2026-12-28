// ============================================================================
// DocumentViewport - Input routing, stroke drawing and lasso
// ============================================================================
// Pointer event normalization, pen/mouse/touch stroke lifecycle, straight-line mode and lasso selection.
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


// ===== Input Routing (Task 1.3.8) =====

PointerEvent DocumentViewport::mouseToPointerEvent(QMouseEvent* event, PointerEvent::Type type)
{
    PointerEvent pe;
    pe.type = type;
    pe.source = PointerEvent::Mouse;
    pe.viewportPos = SN_MOUSE_POS(event);
    pe.pageHit = viewportToPage(pe.viewportPos);
    
    // Mouse has no pressure sensitivity
    pe.pressure = 1.0;
    pe.tiltX = 0;
    pe.tiltY = 0;
    pe.rotation = 0;
    
    // Hardware state
    pe.isEraser = false;
    pe.stylusButtons = 0;
    pe.button = event->button();
    pe.buttons = event->buttons();
    pe.modifiers = event->modifiers();
    pe.timestamp = QDateTime::currentMSecsSinceEpoch();
    
    return pe;
}

PointerEvent DocumentViewport::tabletToPointerEvent(QTabletEvent* event, PointerEvent::Type type)
{
    PointerEvent pe;
    pe.type = type;
    pe.source = PointerEvent::Stylus;
    pe.viewportPos = SN_EVENT_POS(event);
    pe.pageHit = viewportToPage(pe.viewportPos);
    
    // Tablet pressure and tilt
    pe.pressure = event->pressure();
    pe.tiltX = event->xTilt();
    pe.tiltY = event->yTilt();
    pe.rotation = event->rotation();
    
    // Check for eraser - either eraser end of stylus or eraser button
    // Qt6: pointerType() returns the type of pointing device
    // Also check deviceType() as a fallback - some drivers report eraser via device type
    pe.isEraser = SN_IS_ERASER_TABLET(event);

    // Alternative detection: some tablets report eraser via deviceType() instead of pointerType()
    if (!pe.isEraser && SN_IS_STYLUS_TABLET(event)) {
#ifdef SN_HAS_POINTING_DEVICE
        // Qt6 only: check device name for eraser identification
        const QPointingDevice* device = event->pointingDevice();
        if (device && device->name().contains("eraser", Qt::CaseInsensitive)) {
            pe.isEraser = true;
        }
#endif
    }
    
#ifdef Q_OS_ANDROID
    // BUG-A008: Qt on Android doesn't properly translate Android's TOOL_TYPE_ERASER
    // to QPointingDevice::PointerType::Eraser. Query Android directly via JNI.
    // 
    // Performance: JNI class/method lookup is pre-warmed during stylus hover
    // (see initEraserJni()). Only the cheap CallStaticBooleanMethod runs here.
    if (!pe.isEraser) {
        initEraserJni();  // No-op after first call
        
        if (s_eraserActivityClass && s_eraserIsEraserMethod) {
            QJniEnvironment env;
            pe.isEraser = static_cast<bool>(
                env->CallStaticBooleanMethod(s_eraserActivityClass, s_eraserIsEraserMethod));
        }
    }
#endif
    
    // Barrel buttons - Qt provides via buttons()
    // Common mappings: barrel button 1 = Qt::MiddleButton, barrel button 2 = Qt::RightButton
    pe.stylusButtons = static_cast<int>(event->buttons());
    pe.button = event->button();
    pe.buttons = event->buttons();
    pe.modifiers = event->modifiers();
    pe.timestamp = QDateTime::currentMSecsSinceEpoch();
    
    return pe;
}

void DocumentViewport::handlePointerEvent(const PointerEvent& pe)
{
    // v56/v57: track the Apple Pencil contact across the whole event pipeline
    // (page, Zoom Box, and forwarded panel events). Fingers are ignored while
    // it is down (palm rejection), and any running finger gesture is cancelled
    // cleanly so it cannot resume with stale state after the Pencil lifts.
    if (pe.source == PointerEvent::Stylus) {
        if (pe.type == PointerEvent::Press) {
            cancelZoomWindowTouchGesture();
            // A fresh press also abandons any pan/drag whose Release never
            // arrived (the previous sequence can no longer be continued).
            m_zoomPencilTapPending = false;
            if (m_zoomStylusPanActive) {
                m_zoomStylusPanActive = false;
                if (m_zoomStylusPanDragging) {
                    m_zoomStylusPanDragging = false;
                    if (m_gesture.isActive()
                        && m_gesture.activeType == ViewportGestureState::Pan)
                        endPanGesture();
                }
                m_pointerActive = false;
                m_activeSource = PointerEvent::Unknown;
            }
            if (m_zoomBoxHandleDragging) {
                m_zoomBoxHandleDragging = false;
                m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
            }
            m_stylusContactActive = true;
        } else if (pe.type == PointerEvent::Release) {
            m_stylusContactActive = false;
        }
    }

    // Laser is temporary presentation ink: route it to its own overlay before
    // any document/drawing state is touched. It never enters a layer, the undo
    // stack, or the document. Pointer positions stay in viewport coordinates,
    // which is exactly what the overlay paints in.
    if (m_currentTool == ToolType::Laser) {
#ifdef Q_OS_IOS
        // v52: iPadOS touch-synthesized mouse events must not paint laser ink;
        // only Apple Pencil's tablet sequence drives the laser on iPadOS.
        if (pe.source != PointerEvent::Stylus)
            return;
#endif
        // v53/v57: while the Zoom Window is open the page takes no ink at all;
        // laser strokes come only from the bottom Zoom Window panel. On the
        // page the Apple Pencil still drags/resizes the Zoom Box, taps to
        // re-centre it and pans the page under any tool, the laser included.
        if (!m_forwardingZoomWindowEvent && isZoomWindowVisible()) {
            if (pe.source == PointerEvent::Stylus) {
                if (pe.type == PointerEvent::Press) handlePointerPress(pe);
                else if (pe.type == PointerEvent::Move) handlePointerMove(pe);
                else handlePointerRelease(pe);
            }
            return;
        }
        ensureLaserOverlay();
        if (pe.type == PointerEvent::Press) {
            // Pick up any runtime setting change (mode, color, width, fade,
            // clear-on-new-stroke) before starting the stroke.
            syncLaserOverlayConfig();
            m_laserOverlay->beginStroke(pe.viewportPos);
        } else if (pe.type == PointerEvent::Move) {
            m_laserOverlay->moveStroke(pe.viewportPos);
        } else if (pe.type == PointerEvent::Release) {
            m_laserOverlay->endStroke();
        }
        return;
    }

    switch (pe.type) {
        case PointerEvent::Press:
            handlePointerPress(pe);
            break;
        case PointerEvent::Move:
            handlePointerMove(pe);
            break;
        case PointerEvent::Release:
            handlePointerRelease(pe);
            break;
    }
}

void DocumentViewport::handlePointerPress(const PointerEvent& pe)
{
    if (!m_document) return;

    // v56: Zoom Window page gesture mode. Apple Pencil / a real mouse can
    // move or resize the Zoom Box and, outside the box, drag the page just
    // like a finger. Fingers are handled by the viewport's Zoom Window touch
    // state machine (see event()): inside the box they move it, on a handle
    // they resize it, outside they pan the page, two fingers pinch-zoom.
    if (!m_forwardingZoomWindowEvent && isZoomWindowVisible()) {
        bool allowManip = false;
        if (pe.source == PointerEvent::Stylus) {
            allowManip = true;
        } else if (pe.source == PointerEvent::Mouse) {
#ifdef Q_OS_IOS
            // A finger can surface as a synthesized Mouse event; trust Mouse
            // only when no real finger is touching. (The native counter now
            // excludes the Apple Pencil, so a hovering/writing Pencil does not
            // disable real pointer tests.)
            allowManip = IOSTouchTracker::getNativeTouchCount() == 0;
#else
            allowManip = true;
#endif
        }
        if (allowManip) {
            const PageHit pressHit = viewportToPage(pe.viewportPos);
            int handle = ZoomWindowLogic::HandleNone;
            if (hitZoomWindowHandle(pe.viewportPos, handle)) {
                m_zoomBoxHandle = handle;
                m_zoomBoxHandleDragging = true;
                m_zoomBoxDragStartPage = pressHit.pagePoint;
                m_zoomBoxDragStartRect = m_zoomWindowState.box;
                m_pointerActive = true;
                m_activeSource = pe.source;
                return;
            }
            if (touchGestureMode() != TouchGestureMode::Disabled) {
                // v56/v57: outside the box a Pencil / mouse press either taps
                // to re-centre the Zoom Box under the pointer or drags the
                // page. The drag only begins once the movement passes the tap
                // slop; until then (and up to 500 ms) the press stays a tap
                // candidate so a tap never nudges the page.
                m_zoomStylusPanActive = true;
                m_zoomStylusPanDragging = false;
                m_zoomStylusPanLastPos = pe.viewportPos;
                m_zoomPencilTapPending = true;
                m_zoomPencilTapViewport = pe.viewportPos;
                m_zoomPencilTapHit = pressHit;
                m_zoomPencilTapClock.restart();
                m_pointerActive = true;
                m_activeSource = pe.source;
                m_lastPointerPos = pe.viewportPos;
                return;
            }
        }
        return;
    }

    // A post-paste dismissal press swallows the rest of this contact: a
    // duplicate real-mouse press that some platforms deliver alongside the
    // tablet event would otherwise reach the restored drawing tool as a
    // fresh press and mark the canvas.
    if (m_suppressUntilRelease) {
        return;
    }
    
    // Ensure keyboard focus for shortcuts (stylus events don't auto-focus like mouse)
    if (!hasFocus()) {
        setFocus(Qt::OtherFocusReason);
    }
    
    // Set active state
    m_pointerActive = true;
    m_activeSource = pe.source;
    m_lastHoverWasStylus = (pe.source == PointerEvent::Stylus);
    m_lastPointerPos = pe.viewportPos;
    
    // Track hardware eraser state for entire stroke
    // Initialize from the press event's eraser state
    m_hardwareEraserActive = pe.isEraser;
    
    // Determine which page to draw on
    if (pe.pageHit.valid()) {
        m_activeDrawingPage = pe.pageHit.pageIndex;
    } else {
        // Pointer is not on any page (in gap or outside content)
        m_activeDrawingPage = -1;
    }
    
    // Two-column UX: Update current page when touching a page with an editing tool
    // This ensures undo/redo operates on the page the user is actually editing,
    // not just the page at viewport center (which may be incorrect in 2-column mode)
    if (!m_document->isEdgeless() && pe.pageHit.valid()) {
        int touchedPage = pe.pageHit.pageIndex;
        if (touchedPage != m_currentPageIndex) {
            m_currentPageIndex = touchedPage;
            emit currentPageChanged(m_currentPageIndex);
            emit undoAvailableChanged(canUndo());
            emit redoAvailableChanged(canRedo());
        }
    }
    
    // Empty space around the pages acts as the Pan tool, so a stylus user can
    // move the view without reaching for the keyboard or a touchscreen. Only
    // armed here: the gesture becomes a pan on the first move past the slop, so
    // a tap costs no viewport grab and still reaches handleOffPagePanTap().
    if (shouldArmOffPagePan(pe)) {
        m_offPagePanArmed = true;
        m_offPagePanDragging = false;
        m_offPagePanStart = pe.viewportPos;
        m_offPagePanModifiers = pe.modifiers;
        return;
    }
    
    // Handle tool-specific actions
    // Hardware eraser (stylus eraser end) always erases, regardless of selected tool
    bool isErasing = m_hardwareEraserActive || m_currentTool == ToolType::Eraser;
    
    if (isErasing) {
        if (eraserModeIsLasso(m_eraserMode)) {
            // Lasso eraser: start drawing a freeform region
            m_lassoPath.clear();
            resetLassoPathCache();
            
            QPointF pt;
            if (m_document->isEdgeless()) {
                pt = viewportToDocument(pe.viewportPos);
                m_eraserLassoPageIndex = -1;
            } else if (pe.pageHit.valid()) {
                pt = pe.pageHit.pagePoint;
                m_eraserLassoPageIndex = pe.pageHit.pageIndex;
            } else {
                return;
            }
            
            m_lassoPath << pt;
            m_isDrawingEraserLasso = true;
            m_pointerActive = true;
            update();
        } else {
            // The disc test starts at the press point; the first move is then
            // swept from here, so no gap opens up between press and move.
            m_eraserSweepFrom = viewportToDocument(pe.viewportPos);
            m_eraserSweepValid = true;
            // Everything this pass removes becomes a single undo entry when the
            // pen lifts, instead of one entry per pointer event.
            beginEraserGesture();
            eraseAt(pe);
            const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
            QRectF cursorRectF(pe.viewportPos.x() - eraserRadius, pe.viewportPos.y() - eraserRadius,
                               eraserRadius * 2, eraserRadius * 2);
            update(QRegion(cursorRectF.toAlignedRect(), QRegion::Ellipse));
        }
    } else if (m_currentTool == ToolType::Pen || m_currentTool == ToolType::Marker) {
        // Task 2.9: Straight line mode - record start point instead of normal stroke
        if (m_straightLineMode) {
            // Use document coords for edgeless, page coords for paged mode
            if (m_document->isEdgeless()) {
                m_straightLineStart = viewportToDocument(pe.viewportPos);
                m_straightLinePageIndex = -1;  // Not used in edgeless
            } else if (pe.pageHit.valid()) {
                m_straightLineStart = pe.pageHit.pagePoint;
                m_straightLinePageIndex = pe.pageHit.pageIndex;
            } else {
                return;  // No valid page hit in paged mode
            }
            m_straightLinePreviewEnd = m_straightLineStart;
            m_isDrawingStraightLine = true;
            m_pointerActive = true;  // Keep pointer active for move/release
            return;
        }
        
        startStroke(pe);
    } else if (m_currentTool == ToolType::Lasso) {
        // Task 2.10: Lasso selection tool
        handlePointerPress_Lasso(pe);
    } else if (m_currentTool == ToolType::ObjectSelect) {
        // Phase O2: Object selection tool
        handlePointerPress_ObjectSelect(pe);
    } else if (m_currentTool == ToolType::Highlighter) {
        // Phase A: Text selection / highlighter tool
        handlePointerPress_Highlighter(pe);
    } else if (m_currentTool == ToolType::Pan) {
        handlePointerPress_Pan(pe);
    }
}

void DocumentViewport::handlePointerMove(const PointerEvent& pe)
{
    if (!m_document || !m_pointerActive) return;
    if (m_suppressUntilRelease) return;

    if (m_zoomStylusPanActive) {
        if (m_zoomPencilTapPending) {
            const bool withinSlop =
                QLineF(m_zoomPencilTapViewport, pe.viewportPos).length() <= 8.0;
            const bool withinTime = m_zoomPencilTapClock.elapsed() <= 500;
            if (withinSlop && withinTime) {
                // Still a tap candidate: absorb jitter without panning.
                m_lastPointerPos = pe.viewportPos;
                return;
            }
            // It is a drag (or a long hold): abandon the tap and start the
            // pan from the press point so the crossed movement is not lost.
            m_zoomPencilTapPending = false;
            m_zoomStylusPanDragging = true;
            m_zoomStylusPanLastPos = m_zoomPencilTapViewport;
            beginPanGesture();
        }
        const QPointF delta = pe.viewportPos - m_zoomStylusPanLastPos;
        m_zoomStylusPanLastPos = pe.viewportPos;
        m_lastPointerPos = pe.viewportPos;
        QPointF panDelta = -delta / qMax(0.01, m_zoomLevel);
        if (touchGestureMode() == TouchGestureMode::YAxisOnly)
            panDelta.setX(0.0);
        updatePanGesture(panDelta);
        return;
    }

    if (m_zoomBoxHandleDragging) {
        updateZoomWindowHandleDrag(pe.viewportPos);
        return;
    }
    
    // Store old position for cursor update
    QPointF oldPos = m_lastPointerPos;
    
    // Update last pointer position for cursor tracking
    m_lastPointerPos = pe.viewportPos;
    
    // Off-page pan runs ahead of every tool branch, the eraser included: a
    // hardware eraser press sets m_hardwareEraserActive before dispatch, so
    // checking this later would pan and erase at the same time.
    if (m_offPagePanArmed) {
        if (!m_offPagePanDragging) {
            if (QLineF(m_offPagePanStart, pe.viewportPos).length()
                <= OFF_PAGE_PAN_TAP_SLOP_PX) {
                return;  // Still within the tap slop - decide on release
            }
            // Seed the gesture from the press position so the movement that
            // crossed the slop is not swallowed.
            PointerEvent seed = pe;
            seed.viewportPos = m_offPagePanStart;
            handlePointerPress_Pan(seed);
            m_offPagePanDragging = true;
        }
        handlePointerMove_Pan(pe);
        return;
    }
    
    // CRITICAL: Some tablet drivers don't report eraser on Press but DO report it on Move.
    // If ANY event in the stroke has isEraser, treat the whole stroke as eraser.
    // This is the same pattern used in InkCanvas.
    if (pe.isEraser && !m_hardwareEraserActive) {
        m_hardwareEraserActive = true;
    }
    
    // Handle tool-specific actions
    // Hardware eraser: use m_hardwareEraserActive because some tablets
    // don't consistently report pointerType() == Eraser in every move event
    bool isErasing = m_hardwareEraserActive || m_currentTool == ToolType::Eraser;
    
    // Erasing works in edgeless mode even without a valid drawing page
    // (eraseAtEdgeless uses document coordinates, not page coordinates)
    if (isErasing) {
        if (m_isDrawingEraserLasso) {
            // Lasso eraser: append point (mirrors handlePointerMove_Lasso logic)
            QPointF pt;
            if (m_document->isEdgeless()) {
                pt = viewportToDocument(pe.viewportPos);
            } else if (pe.pageHit.valid() && pe.pageHit.pageIndex == m_eraserLassoPageIndex) {
                pt = pe.pageHit.pagePoint;
            } else if (m_eraserLassoPageIndex >= 0) {
                QPointF docPos = viewportToDocument(pe.viewportPos);
                QPointF pageOrigin = pagePosition(m_eraserLassoPageIndex);
                pt = docPos - pageOrigin;
            } else {
                return;
            }
            
            // Point decimation: compare against the last ADDED path point in doc coords
            bool hasLastPoint = !m_lassoPath.isEmpty();
            QPointF lastPt;
            if (hasLastPoint) {
                lastPt = m_lassoPath.last();
                qreal dx = pt.x() - lastPt.x();
                qreal dy = pt.y() - lastPt.y();
                if (dx * dx + dy * dy < 4.0) {
                    return;
                }
            }
            
            m_lassoPath << pt;
            
            // Dirty rect: convert actual path endpoints to viewport coords
            if (hasLastPoint) {
                QPointF vpLast, vpCurrent;
                if (m_document->isEdgeless()) {
                    vpLast = documentToViewport(lastPt);
                    vpCurrent = documentToViewport(pt);
                } else {
                    QPointF pageOrigin = pagePosition(m_eraserLassoPageIndex);
                    vpLast = documentToViewport(lastPt + pageOrigin);
                    vpCurrent = documentToViewport(pt + pageOrigin);
                }
                QRectF dirtyRect = QRectF(vpLast, vpCurrent).normalized();
                dirtyRect.adjust(-4, -4, 4, 4);
                update(dirtyRect.toRect());
            } else {
                QPointF vpPt = m_document->isEdgeless()
                    ? documentToViewport(pt)
                    : documentToViewport(pt + pagePosition(m_eraserLassoPageIndex));
                QRectF dirtyRect(vpPt.x() - 5, vpPt.y() - 5, 10, 10);
                update(dirtyRect.toRect());
            }
            return;
        }
        
        eraseAt(pe);
        const qreal eraserRadius = eraserRadiusViewportPixels() + ERASER_CURSOR_REPAINT_PAD;
        
        QRectF oldRectF(oldPos.x() - eraserRadius, oldPos.y() - eraserRadius,
                        eraserRadius * 2, eraserRadius * 2);
        QRectF newRectF(pe.viewportPos.x() - eraserRadius, pe.viewportPos.y() - eraserRadius,
                        eraserRadius * 2, eraserRadius * 2);
        
        QRegion dirtyRegion(oldRectF.toAlignedRect(), QRegion::Ellipse);
        dirtyRegion += QRegion(newRectF.toAlignedRect(), QRegion::Ellipse);
        update(dirtyRegion);
        
        // Advance the sweep origin: the next move is tested as a capsule from
        // this sample, so fast swipes cannot skip strokes between events.
        m_eraserSweepFrom = viewportToDocument(pe.viewportPos);
        m_eraserSweepValid = true;
        return;
    }
    
    // Task 2.9: Straight line mode - update preview end point
    if (m_isDrawingStraightLine) {
        // Use document coords for edgeless, page coords for paged mode
        if (m_document->isEdgeless()) {
            m_straightLinePreviewEnd = viewportToDocument(pe.viewportPos);
        } else if (pe.pageHit.valid() && pe.pageHit.pageIndex == m_straightLinePageIndex) {
            m_straightLinePreviewEnd = pe.pageHit.pagePoint;
        } else {
            // Moved off the original page - extrapolate position
            QPointF docPos = viewportToDocument(pe.viewportPos);
            QPointF pageOrigin = pagePosition(m_straightLinePageIndex);
            m_straightLinePreviewEnd = docPos - pageOrigin;
        }
        update();  // Trigger repaint for preview
        return;
    }
    
    // Task 2.10: Lasso tool - update lasso path OR handle transform
    // CR-2B-5: Must check m_isTransformingSelection too, not just m_isDrawingLasso
    if (m_isDrawingLasso || m_isTransformingSelection) {
        handlePointerMove_Lasso(pe);
        return;
    }
    
    // Phase O2: ObjectSelect tool - update hover or handle drag
    if (m_currentTool == ToolType::ObjectSelect) {
        handlePointerMove_ObjectSelect(pe);
        return;
    }
    
    // Phase A: Highlighter tool - update text selection
    if (m_currentTool == ToolType::Highlighter && m_textSelection.isSelecting) {
        handlePointerMove_Highlighter(pe);
        return;
    }
    
    if (m_currentTool == ToolType::Pan && m_isPanToolDragging) {
        handlePointerMove_Pan(pe);
        return;
    }
    
    // For stroke drawing, require an active drawing page
    if (m_activeDrawingPage < 0) {
        return;
    }
    
    if (m_isDrawing && (m_currentTool == ToolType::Pen || m_currentTool == ToolType::Marker)) {
        continueStroke(pe);
    }
}

void DocumentViewport::handlePointerRelease(const PointerEvent& pe)
{
    if (!m_document) return;

    if (m_zoomStylusPanActive) {
        const bool wasTap = m_zoomPencilTapPending
            && QLineF(m_zoomPencilTapViewport, pe.viewportPos).length() <= 8.0
            && m_zoomPencilTapClock.elapsed() <= 500;
        const PageHit tapHit = m_zoomPencilTapHit;
        m_zoomStylusPanActive = false;
        m_zoomPencilTapPending = false;
        if (m_zoomStylusPanDragging) {
            m_zoomStylusPanDragging = false;
            endPanGesture();
        }
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_lastPointerPos = pe.viewportPos;
        if (wasTap)
            placeZoomBoxAtTap(tapHit);
        update();
        return;
    }

    if (m_zoomBoxHandleDragging) {
        m_zoomBoxHandleDragging = false;
        m_zoomBoxHandle = ZoomWindowLogic::HandleNone;
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        saveZoomWindowGeometry();
        update();
        return;
    }

    // Capture the eraser-pass state before commit/reset clears it.
    const bool eraserPassEnded = (m_currentTool == ToolType::Eraser)
                              && !m_hardwareEraserActive
                              && m_pointerActive
                              && !m_suppressUntilRelease
                              && !m_offPagePanArmed;

    // Close the eraser's undo batch before any branch can return: the release
    // itself never erases, so this is the end of the pass.
    commitEraserGesture();
    if (eraserPassEnded && !m_isDrawingEraserLasso)
        emit eraserStrokeFinished();

    // End of a swallowed post-paste dismissal contact: just clean up.
    if (m_suppressUntilRelease) {
        m_suppressUntilRelease = false;
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_activeDrawingPage = -1;
        m_hardwareEraserActive = false;
        update();
        return;
    }
    
    // Off-page pan: either finish the pan, or treat a press that never moved as
    // the tap that used to clear the selection.
    if (m_offPagePanArmed) {
        if (m_offPagePanDragging) {
            handlePointerRelease_Pan(pe);
        } else {
            handleOffPagePanTap();
        }
        
        m_offPagePanArmed = false;
        m_offPagePanDragging = false;
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_activeDrawingPage = -1;
        m_hardwareEraserActive = false;
        
        updateHighlighterCursor();
        update();
        return;
    }
    
    // Eraser lasso: finalize and delete strokes inside the region
    if (m_isDrawingEraserLasso) {
        if (m_lassoPath.size() >= 2) {
            m_lassoPath << m_lassoPath.first();
        }
        finalizeEraserLasso();
        if (eraserPassEnded)
            emit eraserStrokeFinished();
        
        m_isDrawingEraserLasso = false;
        m_eraserLassoPageIndex = -1;
        m_lassoPath.clear();
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_hardwareEraserActive = false;
        
        update();
        preloadStrokeCaches();
        return;
    }
    
    // Task 2.9: Straight line mode - create the actual stroke
    if (m_isDrawingStraightLine) {
        // Get final end point
        QPointF endPoint;
        if (m_document->isEdgeless()) {
            endPoint = viewportToDocument(pe.viewportPos);
        } else if (pe.pageHit.valid() && pe.pageHit.pageIndex == m_straightLinePageIndex) {
            endPoint = pe.pageHit.pagePoint;
        } else {
            // Moved off the original page - extrapolate position
            QPointF docPos = viewportToDocument(pe.viewportPos);
            QPointF pageOrigin = pagePosition(m_straightLinePageIndex);
            endPoint = docPos - pageOrigin;
        }
        
        // Create the straight line stroke
        createStraightLineStroke(m_straightLineStart, endPoint);
        
        // Clear straight line state
        m_isDrawingStraightLine = false;
        m_straightLinePageIndex = -1;
        
        // Clear active state
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_hardwareEraserActive = false;
        
        update();
        preloadStrokeCaches();
        return;
    }
    
    // Task 2.10: Lasso tool - finalize lasso selection OR transform
    // CR-2B-5: Must check m_isTransformingSelection too, not just m_isDrawingLasso
    if (m_isDrawingLasso || m_isTransformingSelection) {
        handlePointerRelease_Lasso(pe);
        return;
    }
    
    // Phase O2: ObjectSelect tool - finalize drag
    if (m_currentTool == ToolType::ObjectSelect) {
        handlePointerRelease_ObjectSelect(pe);
        return;
    }
    
    // Phase A: Highlighter tool - finalize text selection
    if (m_currentTool == ToolType::Highlighter) {
        handlePointerRelease_Highlighter(pe);
        return;
    }
    
    // Pan tool - finalize pan gesture
    if (m_currentTool == ToolType::Pan && m_isPanToolDragging) {
        handlePointerRelease_Pan(pe);
        return;
    }
    
    Q_UNUSED(pe);
    
    // Finish stroke if we were drawing
    if (m_isDrawing) {
        finishStroke();
    }
    
    // Clear active state
    m_pointerActive = false;
    m_activeSource = PointerEvent::Unknown;  // Reset source
    m_activeDrawingPage = -1;
    m_hardwareEraserActive = false;  // Clear hardware eraser state
    // The next press starts a fresh sweep; never bridge two separate contacts.
    m_eraserSweepValid = false;
    // Note: Don't clear m_lastPointerPos - keep it for eraser cursor during hover
    
    // Pre-load stroke caches after interaction (but NOT PDF cache - it causes thrashing during rapid strokes)
    // PDF cache is preloaded during scroll/zoom, not during drawing
    preloadStrokeCaches();
    
    update();
}

// ===== Stroke Drawing (Task 2.2) =====

void DocumentViewport::startStroke(const PointerEvent& pe)
{
    if (!m_document) return;
    
    // Only drawing tools start strokes (Pen, Marker)
    if (m_currentTool != ToolType::Pen && m_currentTool != ToolType::Marker) {
        return;
    }
    
    // Determine stroke properties based on current tool (Task 2.8: Marker support)
    QColor strokeColor;
    qreal strokeThickness;
    bool useFixedPressure = false;  // Marker uses fixed thickness (ignores pressure)
    
    if (m_currentTool == ToolType::Marker) {
        strokeColor = m_markerColor;        // Includes alpha for opacity
        strokeThickness = m_markerThickness;
        useFixedPressure = true;            // Fixed thickness, no pressure variation
    } else {
        strokeColor = m_penColor;
        strokeThickness = m_penThickness;
        useFixedPressure = false;           // Pen uses pressure for thickness
    }

    // v56: brush width is always in page units. Ink written in the Zoom
    // Window therefore has exactly the same on-page thickness as ink written
    // directly on the page; the bottom panel simply magnifies it.

    // For edgeless mode, we don't require a page hit - we use document coordinates
    if (m_document->isEdgeless()) {
        m_isDrawing = true;
        // CR-4: m_activeDrawingPage = 0 is used for edgeless mode to satisfy
        // the m_activeDrawingPage >= 0 checks in renderCurrentStrokeIncremental().
        // The actual tile is tracked in m_edgelessDrawingTile.
        m_activeDrawingPage = 0;
        
        // Initialize new stroke
        m_currentStroke = VectorStroke();
        m_currentStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_currentStroke.color = strokeColor;
        m_currentStroke.baseThickness = strokeThickness;
        
        // Reset incremental rendering cache
        resetCurrentStrokeCache();
        
        // Get document coordinates for the first point
        QPointF docPt = viewportToDocument(pe.viewportPos);
        
        // Store the tile coordinate where stroke starts
        m_edgelessDrawingTile = m_document->tileCoordForPoint(docPt);
        
        // Add first point (stored in DOCUMENT coordinates for edgeless)
        // Marker uses fixed pressure (1.0) for consistent thickness.
        // Pen applies the preset's min-width floor at capture time.
        StrokePoint pt;
        pt.pos = docPt;
        pt.pressure = useFixedPressure ? 1.0 : applyPenPressureFloor(pe.pressure);
        pt.timestamp = pe.timestamp;
        m_currentStroke.points.append(pt);
        return;
    }
    
    // Paged mode - require valid page hit
    if (!pe.pageHit.valid()) return;
    
    m_isDrawing = true;
    m_activeDrawingPage = pe.pageHit.pageIndex;
    
    // Initialize new stroke
    m_currentStroke = VectorStroke();
    m_currentStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_currentStroke.color = strokeColor;
    m_currentStroke.baseThickness = strokeThickness;
    
    // Reset incremental rendering cache (Task 2.3)
    resetCurrentStrokeCache();
    
    // Add first point (in page-local coordinates)
    // Marker uses fixed pressure (1.0) for consistent thickness
    qreal effectivePressure = useFixedPressure ? 1.0 : pe.pressure;
    addPointToStroke(pe.pageHit.pagePoint, effectivePressure, pe.timestamp);
}

void DocumentViewport::continueStroke(const PointerEvent& pe)
{
    if (!m_isDrawing || !m_document) return;
    
    // Task 2.8: Marker uses fixed pressure (1.0) for consistent thickness.
    // Pen applies the active preset's min-width floor (baked into pressure).
    bool useFixedPressure = (m_currentTool == ToolType::Marker);
    qreal effectivePressure = useFixedPressure ? 1.0 : applyPenPressureFloor(pe.pressure);

    // For edgeless mode, use document coordinates directly
    if (m_document->isEdgeless()) {
        QPointF docPt = viewportToDocument(pe.viewportPos);

        // Point decimation (same logic as addPointToStroke but for document coords)
        // Zoom-aware: threshold is constant in screen pixels, not document space.
        if (!m_currentStroke.points.isEmpty()) {
            const QPointF& lastPos = m_currentStroke.points.last().pos;
            qreal dx = docPt.x() - lastPos.x();
            qreal dy = docPt.y() - lastPos.y();
            qreal distSq = dx * dx + dy * dy;

            qreal docThreshold = MIN_SCREEN_DISTANCE / m_zoomLevel;
            if (distSq < docThreshold * docThreshold) {
                // Point too close - but update pressure peak if higher.
                // Compare the floored effective pressure, not the raw reading,
                // so the stored pressure can never slip below the min-width floor.
                if (!useFixedPressure && effectivePressure > m_currentStroke.points.last().pressure) {
                    m_currentStroke.points.last().pressure = effectivePressure;
                }
                return;
            }
        }

        StrokePoint pt;
        pt.pos = docPt;
        pt.pressure = effectivePressure;
        pt.timestamp = pe.timestamp;
        m_currentStroke.points.append(pt);
        
        // Dirty region update for edgeless (document coords → viewport coords)
        // Use current stroke thickness (may be pen or marker)
        qreal padding = m_currentStroke.baseThickness * 2 * m_zoomLevel;
        QPointF vpPos = documentToViewport(docPt);
        QRectF dirtyRect(vpPos.x() - padding, vpPos.y() - padding, padding * 2, padding * 2);
        
        if (m_currentStroke.points.size() > 1) {
            const auto& prevPt = m_currentStroke.points[m_currentStroke.points.size() - 2];
            QPointF prevVpPos = documentToViewport(prevPt.pos);
            dirtyRect = dirtyRect.united(QRectF(prevVpPos.x() - padding, prevVpPos.y() - padding, 
                                                 padding * 2, padding * 2));
        }
        
        update(dirtyRect.toAlignedRect());
        return;
    }
    
    // Paged mode
    if (m_activeDrawingPage < 0) return;
    
    // Get page-local coordinates
    // Note: Even if pointer moves off the active page, we continue drawing
    // to that page (don't switch pages mid-stroke)
    QPointF pagePos;
    if (pe.pageHit.valid() && pe.pageHit.pageIndex == m_activeDrawingPage) {
        pagePos = pe.pageHit.pagePoint;
    } else {
        // Pointer moved off active page - extrapolate position
        QPointF docPos = viewportToDocument(pe.viewportPos);
        QPointF pageOrigin = pagePosition(m_activeDrawingPage);
        pagePos = docPos - pageOrigin;
    }
    
    // Use effective pressure (fixed 1.0 for marker, actual pressure for pen)
    addPointToStroke(pagePos, effectivePressure, pe.timestamp);
}

void DocumentViewport::finishStroke()
{
    if (!m_isDrawing) return;
    
    // Don't save empty strokes
    if (m_currentStroke.points.isEmpty()) {
        m_isDrawing = false;
        m_currentStroke = VectorStroke();
        m_currentStrokeCache = QPixmap();  // Release cache memory
        return;
    }
    
    // Finalize stroke
    m_currentStroke.updateBoundingBox();
    
    // Branch for edgeless mode
    if (m_document && m_document->isEdgeless()) {
        finishStrokeEdgeless();
        return;
    }
    
    // Paged mode: add to page's active layer
    Page* page = m_document ? m_document->page(m_activeDrawingPage) : nullptr;
    if (page) {
        VectorLayer* layer = page->activeLayer();
        if (layer) {
            const quint64 previousRevision = page->contentRevision;
            layer->addStroke(m_currentStroke);
            
            // Mark page dirty for lazy save (BUG FIX: was missing, causing strokes to not save).
            // Report the actual ink bounds so GPU tiles only rebuild tiles the
            // stroke touches.
            const QRectF strokeDirty = gpuStrokeInkBounds(m_currentStroke, m_zoomLevel, devicePixelRatioF());

            // Paint the new stroke straight into cached GPU tiles when it is
            // the topmost element on the page; the tile builder then reuses
            // those pixels instead of re-rasterising the whole tile.
            const QVector<QString> patchedTiles = appendStrokeIntoGpuTiles(
                page, m_activeDrawingPage, m_currentStroke, previousRevision);

            m_document->markPageDirtyRect(m_activeDrawingPage, strokeDirty);
            publishGpuTilePatches(page, m_activeDrawingPage, strokeDirty, patchedTiles);
            
            // Push to undo stack
            pushPageStrokeUndo(m_activeDrawingPage, UndoAction::AddStroke, m_currentStroke, page->activeLayerIndex);
        }
    }
    
    // Clear stroke state
    m_currentStroke = VectorStroke();
    m_isDrawing = false;
    m_lastRenderedPointIndex = 0;  // Reset incremental rendering state
    
    // Keep m_currentStrokeCache allocated for reuse by the next stroke.
    // resetCurrentStrokeCache() will clear it with fill(Qt::transparent).
    // This avoids a costly 4MB+ dealloc+realloc cycle on every stroke start,
    // which matters on bandwidth-limited devices (Cortex-A9, etc.).
    // The cache is released on resize or when the widget is hidden.
    
    emit documentModified();
}

void DocumentViewport::finishStrokeEdgeless()
{
    // In edgeless mode, stroke points are in DOCUMENT coordinates.
    // We split the stroke at tile boundaries so each segment is stored in its home tile.
    // This allows the stroke cache to work per-tile while strokes can span multiple tiles.
    
    if (m_currentStroke.points.isEmpty()) {
        m_isDrawing = false;
        m_currentStroke = VectorStroke();
        m_currentStrokeCache = QPixmap();
        return;
    }
    
    // ========== STROKE SPLITTING AT TILE BOUNDARIES ==========
    // Strategy: Walk through all points, group consecutive points by tile.
    // Split stroke into tile segments using the common helper
    // (handles boundary crossings with overlapping points for visual continuity)
    QVector<TileSegment> segments = splitStrokeIntoTileSegments(m_currentStroke.points);
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "Edgeless: Stroke split into" << segments.size() << "segments";
#endif
    
    // ========== ADD EACH SEGMENT TO ITS TILE ==========
    QVector<QPair<Document::TileCoord, VectorStroke>> addedStrokes;  // For undo
    
    for (const TileSegment& seg : segments) {
        // Get or create tile
        Page* tile = m_document->getOrCreateTile(seg.coord.first, seg.coord.second);
        if (!tile) continue;
        
        // Ensure tile has enough layers
        while (tile->layerCount() <= m_edgelessActiveLayerIndex) {
            tile->addLayer(QString("Layer %1").arg(tile->layerCount() + 1));
        }
        
        VectorLayer* layer = tile->layer(m_edgelessActiveLayerIndex);
        if (!layer) continue;
        
        // Create local stroke (convert from document coords to tile-local)
        VectorStroke localStroke = m_currentStroke;  // Copy base properties (color, width, etc.)
        localStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);  // New unique ID for each segment
        localStroke.points.clear();
        
        QPointF tileOrigin(seg.coord.first * Document::EDGELESS_TILE_SIZE,
                           seg.coord.second * Document::EDGELESS_TILE_SIZE);
        
        for (const StrokePoint& pt : seg.points) {
            StrokePoint localPt = pt;
            localPt.pos -= tileOrigin;
            localStroke.points.append(localPt);
        }
        localStroke.updateBoundingBox();
        
        // Add to tile's layer (addStroke handles cache update incrementally)
        layer->addStroke(localStroke);
        
        // Mark tile as dirty for persistence (Phase E5)
        m_document->markTileDirty(seg.coord);
        
        addedStrokes.append({seg.coord, localStroke});
        
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "  -> Tile" << seg.coord.first << "," << seg.coord.second
                 << "points:" << localStroke.points.size();
#endif
    }
    
    if (!addedStrokes.isEmpty()) {
        UndoAction undoAction;
        undoAction.type = UndoAction::AddStroke;
        undoAction.layerIndex = m_edgelessActiveLayerIndex;
        for (const auto& pair : addedStrokes) {
            UndoAction::StrokeSegment seg;
            seg.tileCoord = pair.first;
            seg.stroke = pair.second;
            undoAction.segments.append(seg);
            m_ocrDirtyTiles.insert(pair.first);
        }
        pushUndoAction(undoAction);
        emit strokesChanged();
    }
    
    // Clear stroke state
    m_currentStroke = VectorStroke();
    m_isDrawing = false;
    m_lastRenderedPointIndex = 0;
    // Keep m_currentStrokeCache for reuse (see finishStroke() comment)
    
    // Trigger repaint
    update();
    
    emit documentModified();
}

QVector<QPair<Document::TileCoord, VectorStroke>> DocumentViewport::addStrokeToEdgelessTiles(
    const VectorStroke& stroke, int layerIndex)
{
    // ========== STROKE SPLITTING AT TILE BOUNDARIES ==========
    // This method is shared by finishStrokeEdgeless() and applySelectionTransform()
    // to ensure consistent behavior when strokes cross tile boundaries.
    //
    // Input: stroke with points in DOCUMENT coordinates
    // Output: multiple segments, each added to appropriate tile in tile-local coords
    
    QVector<QPair<Document::TileCoord, VectorStroke>> addedStrokes;
    
    if (!m_document || stroke.points.isEmpty()) {
        return addedStrokes;
    }
    
    // Split stroke into tile segments using the common helper
    // (handles boundary crossings with overlapping points for visual continuity)
    QVector<TileSegment> segments = splitStrokeIntoTileSegments(stroke.points);
    
#ifdef SPEEDYNOTE_DEBUG
    if (segments.size() > 1) {
        qDebug() << "addStrokeToEdgelessTiles: stroke split into" << segments.size() << "segments";
    }
#endif
    
    // ========== ADD EACH SEGMENT TO ITS TILE ==========
    for (const TileSegment& seg : segments) {
        // Get or create tile
        Page* tile = m_document->getOrCreateTile(seg.coord.first, seg.coord.second);
        if (!tile) continue;
        
        // Ensure tile has enough layers
        while (tile->layerCount() <= layerIndex) {
            tile->addLayer(QString("Layer %1").arg(tile->layerCount() + 1));
        }
        
        VectorLayer* layer = tile->layer(layerIndex);
        if (!layer) continue;
        
        // Create local stroke (convert from document coords to tile-local)
        VectorStroke localStroke = stroke;  // Copy base properties (color, width, etc.)
        localStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);  // New unique ID
        localStroke.points.clear();
        
        QPointF tileOrigin(seg.coord.first * Document::EDGELESS_TILE_SIZE,
                           seg.coord.second * Document::EDGELESS_TILE_SIZE);
        
        for (const StrokePoint& pt : seg.points) {
            StrokePoint localPt = pt;
            localPt.pos -= tileOrigin;
            localStroke.points.append(localPt);
        }
        localStroke.updateBoundingBox();
        
        // Add to tile's layer (addStroke handles cache update incrementally)
        layer->addStroke(localStroke);
        
        // Mark tile as dirty for persistence
        m_document->markTileDirty(seg.coord);
        
        addedStrokes.append({seg.coord, localStroke});
    }
    
    return addedStrokes;
}

// ===== Straight Line Mode (Task 2.9) =====

void DocumentViewport::createStraightLineStroke(const QPointF& start, const QPointF& end)
{
    if (!m_document) return;
    
    // Don't create zero-length lines
    if ((start - end).manhattanLength() < 1.0) {
        return;
    }
    
    // Determine color and thickness based on current tool
    QColor strokeColor;
    qreal strokeThickness;
    if (m_currentTool == ToolType::Marker) {
        strokeColor = m_markerColor;
        strokeThickness = m_markerThickness;
    } else {
        strokeColor = m_penColor;
        strokeThickness = m_penThickness;
    }
    
    // Create stroke with just two points (start and end)
    VectorStroke stroke;
    stroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    stroke.color = strokeColor;
    stroke.baseThickness = strokeThickness;
    
    // Both points have pressure 1.0 (no pressure variation for straight lines)
    StrokePoint startPt;
    startPt.pos = start;
    startPt.pressure = 1.0;
    stroke.points.append(startPt);
    
    StrokePoint endPt;
    endPt.pos = end;
    endPt.pressure = 1.0;
    stroke.points.append(endPt);
    
    stroke.updateBoundingBox();
    
    if (m_document->isEdgeless()) {
        // ========== EDGELESS MODE: Handle tile splitting ==========
        // A straight line may cross multiple tiles. We use a simplified approach:
        // Find all tiles the line passes through and add the appropriate segment.
        
        Document::TileCoord startTile = m_document->tileCoordForPoint(start);
        Document::TileCoord endTile = m_document->tileCoordForPoint(end);
        
        if (startTile == endTile) {
            // Simple case: line is within one tile
            Page* tile = m_document->getOrCreateTile(startTile.first, startTile.second);
            if (!tile) return;
            
            // Ensure tile has enough layers
            while (tile->layerCount() <= m_edgelessActiveLayerIndex) {
                tile->addLayer(QString("Layer %1").arg(tile->layerCount() + 1));
            }
            
            VectorLayer* layer = tile->layer(m_edgelessActiveLayerIndex);
            if (!layer) return;
            
            // Convert to tile-local coordinates
            QPointF tileOrigin(startTile.first * Document::EDGELESS_TILE_SIZE,
                               startTile.second * Document::EDGELESS_TILE_SIZE);
            VectorStroke localStroke = stroke;
            localStroke.points[0].pos -= tileOrigin;
            localStroke.points[1].pos -= tileOrigin;
            localStroke.updateBoundingBox();
            
            layer->addStroke(localStroke);
            m_document->markTileDirty(startTile);
            
            {
                UndoAction undoAction;
                undoAction.type = UndoAction::AddStroke;
                undoAction.layerIndex = m_edgelessActiveLayerIndex;
                UndoAction::StrokeSegment seg;
                seg.tileCoord = startTile;
                seg.stroke = localStroke;
                undoAction.segments.append(seg);
                m_ocrDirtyTiles.insert(startTile);
                pushUndoAction(undoAction);
                emit strokesChanged();
            }
        } else {
            // Line crosses tile boundaries - sample points along the line
            // and split at tile boundaries (same algorithm as freehand strokes)
            
            // Generate intermediate points along the line
            qreal lineLength = std::sqrt(std::pow(end.x() - start.x(), 2) + 
                                         std::pow(end.y() - start.y(), 2));
            int numPoints = qMax(2, static_cast<int>(lineLength / 10.0));  // ~10px spacing
            
            QVector<StrokePoint> linePoints;
            for (int i = 0; i <= numPoints; ++i) {
                qreal t = static_cast<qreal>(i) / numPoints;
                StrokePoint pt;
                pt.pos = start + t * (end - start);
                pt.pressure = 1.0;
                linePoints.append(pt);
            }
            
            // Split at tile boundaries using the common helper
            // (handles boundary crossings with overlapping points for visual continuity)
            QVector<TileSegment> segments = splitStrokeIntoTileSegments(linePoints);
            
            // Add each segment to its tile
            QVector<QPair<Document::TileCoord, VectorStroke>> addedStrokes;
            
            for (const TileSegment& seg : segments) {
                Page* tile = m_document->getOrCreateTile(seg.coord.first, seg.coord.second);
                if (!tile) continue;
                
                while (tile->layerCount() <= m_edgelessActiveLayerIndex) {
                    tile->addLayer(QString("Layer %1").arg(tile->layerCount() + 1));
                }
                
                VectorLayer* layer = tile->layer(m_edgelessActiveLayerIndex);
                if (!layer) continue;
                
                VectorStroke localStroke;
                localStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                localStroke.color = strokeColor;
                localStroke.baseThickness = strokeThickness;
                
                QPointF tileOrigin(seg.coord.first * Document::EDGELESS_TILE_SIZE,
                                   seg.coord.second * Document::EDGELESS_TILE_SIZE);
                
                for (const StrokePoint& pt : seg.points) {
                    StrokePoint localPt = pt;
                    localPt.pos -= tileOrigin;
                    localStroke.points.append(localPt);
                }
                localStroke.updateBoundingBox();
                
                layer->addStroke(localStroke);
                m_document->markTileDirty(seg.coord);
                
                addedStrokes.append({seg.coord, localStroke});
            }
            
            if (!addedStrokes.isEmpty()) {
                UndoAction undoAction;
                undoAction.type = UndoAction::AddStroke;
                undoAction.layerIndex = m_edgelessActiveLayerIndex;
                for (const auto& pair : addedStrokes) {
                    UndoAction::StrokeSegment seg;
                    seg.tileCoord = pair.first;
                    seg.stroke = pair.second;
                    undoAction.segments.append(seg);
                    m_ocrDirtyTiles.insert(pair.first);
                }
                pushUndoAction(undoAction);
                emit strokesChanged();
            }
        }
    } else {
        // ========== PAGED MODE: Add directly to page ==========
        if (m_straightLinePageIndex < 0 || m_straightLinePageIndex >= m_document->pageCount()) {
            return;
        }
        
        Page* page = m_document->page(m_straightLinePageIndex);
        if (!page) return;
        
        VectorLayer* layer = page->activeLayer();
        if (!layer) return;
        
        const quint64 previousRevision = page->contentRevision;
        layer->addStroke(stroke);
        
        // Mark page dirty for lazy save (BUG FIX: was missing)
        const QRectF strokeDirty = gpuStrokeInkBounds(stroke, m_zoomLevel, devicePixelRatioF());
        const QVector<QString> patchedTiles = appendStrokeIntoGpuTiles(
            page, m_straightLinePageIndex, stroke, previousRevision);
        m_document->markPageDirtyRect(m_straightLinePageIndex, strokeDirty);
        publishGpuTilePatches(page, m_straightLinePageIndex, strokeDirty, patchedTiles);
        
        // Push to undo stack (same pattern as finishStroke)
        pushPageStrokeUndo(m_straightLinePageIndex, UndoAction::AddStroke, stroke, page->activeLayerIndex);
    }
    
    emit documentModified();
}

// ===== Lasso Selection Tool (Task 2.10) =====

// P1: Reset lasso path cache for new drawing session
void DocumentViewport::resetLassoPathCache()
{
    // Create cache at viewport size with device pixel ratio for high DPI
    qreal dpr = devicePixelRatioF();
    m_lassoPathCache = QPixmap(static_cast<int>(width() * dpr), 
                               static_cast<int>(height() * dpr));
    m_lassoPathCache.setDevicePixelRatio(dpr);
    m_lassoPathCache.fill(Qt::transparent);
    
    m_lastRenderedLassoIdx = 0;
    m_lassoPathCacheZoom = m_zoomLevel;
    m_lassoPathCachePan = m_panOffset;
    m_lassoPathLength = 0;
}

// P1: Incrementally render lasso path with consistent dash pattern
void DocumentViewport::renderLassoPathIncremental(QPainter& painter)
{
    if (m_lassoPath.size() < 2) return;
    
    // Check if cache needs reset (zoom/pan changed)
    if (m_lassoPathCache.isNull() ||
        !qFuzzyCompare(m_lassoPathCacheZoom, m_zoomLevel) ||
        m_lassoPathCachePan != m_panOffset) {
        // Zoom or pan changed - need to re-render everything
        resetLassoPathCache();
    }
    
    // Render new segments to cache
    if (m_lastRenderedLassoIdx < m_lassoPath.size() - 1) {
        QPainter cachePainter(&m_lassoPathCache);
        cachePainter.setRenderHint(QPainter::Antialiasing, true);
        
        // Determine coordinate conversion based on mode
        bool isEdgeless = m_document && m_document->isEdgeless();
        QPointF pageOrigin;
        if (!isEdgeless) {
            int srcPage = m_isDrawingEraserLasso ? m_eraserLassoPageIndex
                                                 : m_lassoSelection.sourcePageIndex;
            if (srcPage >= 0)
                pageOrigin = pagePosition(srcPage);
        }
        
        // Render each new segment with proper dash offset
        for (int i = m_lastRenderedLassoIdx; i < m_lassoPath.size() - 1; ++i) {
            QPointF pt1 = m_lassoPath.at(i);
            QPointF pt2 = m_lassoPath.at(i + 1);
            
            // Convert to viewport coordinates
            QPointF vp1, vp2;
            if (isEdgeless) {
                vp1 = documentToViewport(pt1);
                vp2 = documentToViewport(pt2);
            } else {
                vp1 = documentToViewport(pt1 + pageOrigin);
                vp2 = documentToViewport(pt2 + pageOrigin);
            }
            
            // Calculate segment length in viewport coordinates
            qreal segLen = QLineF(vp1, vp2).length();
            
            // Create pen with dash offset for continuous pattern
            // Qt dash pattern: [dash, gap] - default DashLine is [4, 2] (in pen width units)
            // For 1.5px pen: [6, 3] pixel pattern
            QPen lassoPen(QColor(0, 120, 215), 1.5, Qt::DashLine);
            lassoPen.setCosmetic(true);  // Constant width regardless of transform
            lassoPen.setDashOffset(m_lassoPathLength / 1.5);  // Offset in pen-width units
            cachePainter.setPen(lassoPen);
            
            cachePainter.drawLine(vp1, vp2);
            
            // Accumulate path length for next segment's dash offset
            m_lassoPathLength += segLen;
        }
        
        m_lastRenderedLassoIdx = static_cast<int>(m_lassoPath.size()) - 1;
    }
    
    // Blit cache to painter
    painter.drawPixmap(0, 0, m_lassoPathCache);
}

// Rectangle lasso mode: dashed preview from the pressed corner to the current
// pointer corner, in the same blue as the freeform path.
void DocumentViewport::drawLassoRectPreview(QPainter& painter) const
{
    const bool isEdgeless = m_document && m_document->isEdgeless();
    QPointF pageOrigin;
    if (!isEdgeless && m_lassoSelection.sourcePageIndex >= 0) {
        pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
    }
    const QPointF vp1 = isEdgeless
        ? documentToViewport(m_lassoRectStart)
        : documentToViewport(m_lassoRectStart + pageOrigin);
    const QPointF vp2 = isEdgeless
        ? documentToViewport(m_lassoRectCurrent)
        : documentToViewport(m_lassoRectCurrent + pageOrigin);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen lassoPen(QColor(0, 120, 215), 1.5, Qt::DashLine);
    lassoPen.setCosmetic(true);
    painter.setPen(lassoPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(vp1, vp2).normalized());
    painter.restore();
}

void DocumentViewport::handlePointerPress_Lasso(const PointerEvent& pe)
{
    if (!m_document) return;
    
    // Task 2.10.5: Check for handle/transform hit on existing selection
    if (m_lassoSelection.isValid()) {
        HandleHit hit = hitTestSelectionHandles(pe.viewportPos);
        
        if (hit != HandleHit::None) {
            // Start transform operation
            startSelectionTransform(hit, pe.viewportPos);
            m_pointerActive = true;
            return;
        }
        
        // Task 2.10.6: Click outside selection - apply transform (if any) and clear
        if (m_lassoSelection.hasTransform()) {
            applySelectionTransform();  // This also clears the selection
        } else {
            clearLassoSelection();
        }
        // Post-paste convenience: a click that only dismissed the pasted
        // selection is the user saying "done" - hand the tool back. If the
        // restored tool draws (Pen), disarm the press so the pen's trailing
        // moves do not leave a mark.
        returnToPrePasteToolAndCancelGesture();
        if (!m_hasPrePasteTool && m_currentTool != ToolType::Lasso) {
            return;
        }
    } else if (m_hasPrePasteTool && !m_isDrawingLasso) {
        // A click on empty space with nothing to dismiss ends the temporary
        // tool state instead of starting a fresh lasso.
        returnToPrePasteToolAndCancelGesture();
        if (!m_hasPrePasteTool && m_currentTool != ToolType::Lasso) {
            return;
        }
    }
    
    // Start new lasso path
    m_lassoPath.clear();
    resetLassoPathCache();  // P1: Initialize cache for incremental rendering
    
    // Use appropriate coordinates based on mode
    QPointF pt;
    if (m_document->isEdgeless()) {
        pt = viewportToDocument(pe.viewportPos);
    } else if (pe.pageHit.valid()) {
        pt = pe.pageHit.pagePoint;
        m_lassoSelection.sourcePageIndex = pe.pageHit.pageIndex;
    } else {
        return;  // No valid page hit in paged mode
    }
    
    if (m_lassoMode == LassoMode::Rectangle) {
        // Rectangle marquee: remember the first corner and preview a dashed
        // rectangle while dragging. m_lassoPath stays empty until release,
        // where it is filled with the four corners so the regular selection
        // pipeline (hit testing, action bar, copy/cut) runs unchanged.
        m_lassoRectStart = pt;
        m_lassoRectCurrent = pt;
        m_isDrawingLasso = true;
        m_pointerActive = true;
        update();
        return;
    }
    
    m_lassoPath << pt;
    m_isDrawingLasso = true;
    m_pointerActive = true;
    
    update();
}

void DocumentViewport::handlePointerMove_Lasso(const PointerEvent& pe)
{
    if (!m_document) return;
    
    // Task 2.10.5: Handle transform updates
    if (m_isTransformingSelection) {
        updateSelectionTransform(pe.viewportPos);
        return;
    }
    
    if (!m_isDrawingLasso) return;
    
    // Resolve the pointer into page/document coordinates (same rules as the
    // freeform path: extrapolate when the pointer leaves the source page).
    QPointF pt;
    if (m_document->isEdgeless()) {
        pt = viewportToDocument(pe.viewportPos);
    } else if (pe.pageHit.valid() && pe.pageHit.pageIndex == m_lassoSelection.sourcePageIndex) {
        pt = pe.pageHit.pagePoint;
    } else if (m_lassoSelection.sourcePageIndex >= 0) {
        // Pointer moved off page - extrapolate
        QPointF docPos = viewportToDocument(pe.viewportPos);
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        pt = docPos - pageOrigin;
    } else {
        return;
    }
    
    if (m_lassoMode == LassoMode::Rectangle) {
        // Rectangle marquee: move the opposite corner and repaint the union
        // of the old and new rectangles - a partial dirty region would leave
        // stale dashed edges behind and smear the preview.
        const QPointF oldCorner = m_lassoRectCurrent;
        m_lassoRectCurrent = pt;
        
        const QPointF pageOrigin = m_document->isEdgeless()
            ? QPointF()
            : pagePosition(m_lassoSelection.sourcePageIndex);
        const QPointF vpOld1 = documentToViewport(m_lassoRectStart + pageOrigin);
        const QPointF vpOld2 = documentToViewport(oldCorner + pageOrigin);
        const QPointF vpNew1 = documentToViewport(m_lassoRectStart + pageOrigin);
        const QPointF vpNew2 = documentToViewport(pt + pageOrigin);
        
        QRectF dirtyRect = QRectF(vpOld1, vpOld2).normalized();
        dirtyRect = dirtyRect.united(QRectF(vpNew1, vpNew2).normalized());
        dirtyRect.adjust(-6, -6, 6, 6);
        update(dirtyRect.toRect());
        return;
    }
    
    // Point decimation for lasso path (similar to stroke)
    QPointF lastPt;
    bool hasLastPoint = !m_lassoPath.isEmpty();
    if (hasLastPoint) {
        lastPt = m_lassoPath.last();
        qreal dx = pt.x() - lastPt.x();
        qreal dy = pt.y() - lastPt.y();
        if (dx * dx + dy * dy < 4.0) {  // 2px minimum distance
            return;  // Skip this point
        }
    }
    
    m_lassoPath << pt;
    
    // P2: Dirty region update - only repaint the new segment's bounding rect
    if (hasLastPoint) {
        // Convert both points to viewport coordinates
        QPointF vpLast, vpCurrent;
        if (m_document->isEdgeless()) {
            vpLast = documentToViewport(lastPt);
            vpCurrent = documentToViewport(pt);
        } else {
            QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
            vpLast = documentToViewport(lastPt + pageOrigin);
            vpCurrent = documentToViewport(pt + pageOrigin);
        }
        
        // Calculate dirty rect with padding for line width and antialiasing
        QRectF dirtyRect = QRectF(vpLast, vpCurrent).normalized();
        dirtyRect.adjust(-4, -4, 4, 4);  // Account for line width (1.5) + padding
        update(dirtyRect.toRect());
    } else {
        // First point - update a small region around it
        QPointF vpPt = m_document->isEdgeless() 
            ? documentToViewport(pt)
            : documentToViewport(pt + pagePosition(m_lassoSelection.sourcePageIndex));
        QRectF dirtyRect(vpPt.x() - 5, vpPt.y() - 5, 10, 10);
        update(dirtyRect.toRect());
    }
}

void DocumentViewport::handlePointerRelease_Lasso(const PointerEvent& pe)
{
    if (!m_document) return;
    
    // Task 2.10.5: Finalize transform if active
    if (m_isTransformingSelection) {
        finalizeSelectionTransform();
        m_pointerActive = false;
        return;
    }
    
    if (m_isDrawingLasso) {
        if (m_lassoMode == LassoMode::Rectangle) {
            // Rectangle marquee: build the selection polygon from the drag
            // corners so finalizeLassoSelection() and every downstream
            // consumer (action bar, copy/cut/delete) runs unchanged.
            m_lassoPath.clear();
            m_lassoPath << m_lassoRectStart;
            m_lassoPath << QPointF(m_lassoRectCurrent.x(), m_lassoRectStart.y());
            m_lassoPath << m_lassoRectCurrent;
            m_lassoPath << QPointF(m_lassoRectStart.x(), m_lassoRectCurrent.y());
            finalizeLassoSelection();
            m_isDrawingLasso = false;
            m_pointerActive = false;
            update();
            return;
        }
        
        // Add final point
        QPointF pt;
        if (m_document->isEdgeless()) {
            pt = viewportToDocument(pe.viewportPos);
        } else if (pe.pageHit.valid()) {
            pt = pe.pageHit.pagePoint;
        } else if (m_lassoSelection.sourcePageIndex >= 0) {
            QPointF docPos = viewportToDocument(pe.viewportPos);
            QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
            pt = docPos - pageOrigin;
        }
        
        if (!pt.isNull()) {
            m_lassoPath << pt;
        }
        
        // Task 2.10.2: Find strokes within the lasso path
        finalizeLassoSelection();
        m_isDrawingLasso = false;
    }
    
    m_pointerActive = false;
    update();
}


void DocumentViewport::syncTextBoxFormatBar()
{
    TextBoxObject* textBox = selectedTextBoxForFormatting();
    if (!textBox) {
        closeTextBoxFormatPopups(true);
        finishTextBoxFormatInteraction(true);
        if (m_textBoxFormatBar)
            m_textBoxFormatBar->hide();
        return;
    }

    ensureTextBoxFormatBar();
    if (!m_textBoxFormatTransaction.active)
        m_textBoxFormatBar->setValues(textBox->captureState());
    m_textBoxFormatBar->show();
    updateTextBoxFormatBarGeometry();
    m_textBoxFormatBar->raise();
}

bool DocumentViewport::pointerOverViewportWidget(const QPointF& viewportPos) const
{
    // childAt() is the same hit test Qt uses to deliver the event in the first
    // place: deepest visible child, skipping anything transparent for mouse
    // events. Naming individual widgets here is what left the missing-PDF
    // banner unreachable with a stylus, so let the widget tree answer instead.
    const QWidget* child = childAt(viewportPos.toPoint());
    // The laser overlay is a transparent paint-only layer; it must never be
    // treated as an interactive child (laser drawing keeps m_pointerActive
    // false, so this guard runs on every move).
    if (child == m_laserOverlay) {
        return false;
    }
    return child && child != this;
}

// rotatedViewportBounds() lives in ViewportObjectHelpers.h (shared with the
// split link-controls translation unit).

void DocumentViewport::updateTextBoxFormatBarGeometry()
{
    if (!m_textBoxFormatBar || m_textBoxFormatBar->isHidden())
        return;
    TextBoxObject* textBox = selectedTextBoxForFormatting();
    if (!textBox) {
        m_textBoxFormatBar->hide();
        return;
    }

    const QRectF unrotated = objectBoundsInViewport(textBox);
    if (unrotated.isEmpty())
        return;
    const QRectF objectRect = rotatedViewportBounds(
        unrotated, unrotated.center(), textBox->rotation);

    placeFloatingBar(m_textBoxFormatBar, objectRect);
}

void DocumentViewport::placeFloatingBar(QWidget* bar, const QRectF& anchorRect)
{
    if (!bar || anchorRect.isEmpty())
        return;

    const int inset = 8;
    const qreal gap = 8.0;
    const QRectF available = QRectF(rect()).adjusted(
        inset, inset, -inset, -inset);
    QSize size = bar->sizeHint();
    size.setWidth(qMin(size.width(),
                       qMax(1, available.toAlignedRect().width())));
    size.setHeight(qMin(size.height(),
                        qMax(1, available.toAlignedRect().height())));

    const qreal centeredX = anchorRect.center().x()
        - size.width() / 2.0;
    const qreal centeredY = anchorRect.center().y()
        - size.height() / 2.0;
    const QVector<QRectF> candidates = {
        QRectF(centeredX, anchorRect.top() - gap - size.height(),
               size.width(), size.height()),
        QRectF(centeredX, anchorRect.bottom() + gap,
               size.width(), size.height()),
        QRectF(anchorRect.right() + gap, centeredY,
               size.width(), size.height()),
        QRectF(anchorRect.left() - gap - size.width(), centeredY,
               size.width(), size.height())
    };

    QRectF chosen;
    for (const QRectF& candidate : candidates) {
        if (available.contains(candidate)) {
            chosen = candidate;
            break;
        }
    }
    if (chosen.isEmpty()) {
        auto overflowScore = [&available](const QRectF& candidate) {
            return qMax<qreal>(0.0, available.left() - candidate.left())
                + qMax<qreal>(0.0, candidate.right() - available.right())
                + qMax<qreal>(0.0, available.top() - candidate.top())
                + qMax<qreal>(0.0, candidate.bottom()
                              - available.bottom());
        };
        chosen = candidates.first();
        qreal bestScore = overflowScore(chosen);
        for (int i = 1; i < candidates.size(); ++i) {
            const qreal score = overflowScore(candidates.at(i));
            if (score < bestScore) {
                chosen = candidates.at(i);
                bestScore = score;
            }
        }
        chosen.moveLeft(qBound(available.left(), chosen.left(),
                               available.right() - chosen.width()));
        chosen.moveTop(qBound(available.top(), chosen.top(),
                              available.bottom() - chosen.height()));
    }

    bar->setGeometry(chosen.toAlignedRect());
    bar->raise();
}

