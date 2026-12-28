// ============================================================================
// DocumentViewport - object selection, OCR, links and text boxes
// ============================================================================
// Phase 1 pure .cpp cut: object selection tool handlers, OCR/text-box conversion, link object creation and text-box creation moved verbatim from DocumentViewport.cpp.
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


// =============================================================================
// Object Selection Tool Handlers (Phase O2)
// =============================================================================

void DocumentViewport::handlePointerPress_ObjectSelect(const PointerEvent& pe)
{
    if (!m_document) return;

    beginObjectPointerGesture(pe);

    // The right button is a quick inverse of the persistent mode, so a
    // right-press that lands on an object means "act on this one" rather than
    // "stack a new one on top of it". The left button in Create mode still
    // inserts wherever it is pressed.
    InsertedObject* const alternateTarget =
        (pe.source == PointerEvent::Mouse
         && m_objectGestureButton == Qt::RightButton)
        ? objectAtPoint(viewportToDocument(pe.viewportPos))
        : nullptr;
    m_contextMenuObjectId = alternateTarget ? alternateTarget->id : QString();

    // Smart text tool: a plain left click on an existing text box edits it
    // instead of stacking a new empty box on top. This is the common case of
    // forgetting to switch back to the select tool. Right click / Ctrl+click
    // remain the deliberate "force new box" escape hatch (see the policy
    // helper). Only applies when the persistent mode is Create with Text as
    // the insert type; every other tool/mode is untouched.
    if (m_objectGestureActionMode == ObjectActionMode::Create
        && m_objectInsertMode == ObjectInsertMode::Text) {
        InsertedObject* hitText = objectAtPoint(viewportToDocument(pe.viewportPos));
        const bool isTextBox = hitText
            && hitText->type() == QLatin1String("textbox");
        if (textPressEditsExistingBox(m_objectInsertMode, isTextBox,
                                      m_objectGestureButton, pe.source,
                                      pe.modifiers)) {
            cancelObjectPointerGesture();
            deselectAllObjects();
            selectObject(hitText, false);
            startInlineTextEdit(static_cast<TextBoxObject*>(hitText), false);
            return;
        }
    }

    // The right mouse button temporarily uses the opposite action mode without
    // changing the persistent action-bar state.
    if (m_objectGestureActionMode == ObjectActionMode::Create
        && !alternateTarget) {
        PageHit hit = viewportToPage(pe.viewportPos);
        if (hit.pageIndex < 0) {
            // Click not on any page - ignore in paged mode
            if (!m_document->isEdgeless()) {
#ifdef SPEEDYNOTE_DEBUG
                qDebug() << "handlePointerPress_ObjectSelect: Create mode click not on page";
#endif
                cancelObjectPointerGesture();
                return;
            }
            // Edgeless: use document coordinates directly
            QPointF docPos = viewportToDocument(pe.viewportPos);
            auto coord = m_document->tileCoordForPoint(docPos);
            hit.pageIndex = 0;  // Placeholder - edgeless uses tiles
            hit.pagePoint = docPos - QPointF(coord.first * Document::EDGELESS_TILE_SIZE,
                                              coord.second * Document::EDGELESS_TILE_SIZE);
        }
        
        if (m_objectInsertMode == ObjectInsertMode::Image) {
            // Re-entrancy guard: see m_objectInsertDialogActive comment in
            // DocumentViewport.h. Without this, stylus presses leaked into
            // the modal QFileDialog's nested event loop on ChromeOS Crostini /
            // KDE Plasma 6 Wayland re-trigger this branch and open another
            // dialog (stack-of-dialogs crash).
            if (m_objectInsertDialogActive) {
                cancelObjectPointerGesture();
                return;
            }
            m_objectInsertDialogActive = true;
            // Open file dialog and insert image
            // Note: insertImageFromDialog() positions at viewport center for now
            // TODO: Create insertImageAtPosition() for click-to-place
            insertImageFromDialog();   // blocking modal
            // Defer clearing the guard by one event-loop tick so any tablet
            // events delivered during the modal (and still queued when it
            // closes) are drained and rejected by the guard before we accept
            // a fresh canvas tap.
            QTimer::singleShot(0, this, [this]() {
                m_objectInsertDialogActive = false;
            });
            cancelObjectPointerGesture();
        } else if (m_objectInsertMode == ObjectInsertMode::Link) {
            // Create empty LinkObject at position
            // Pass viewportPos so edgeless mode can determine correct tile
            createLinkObjectAtPosition(hit.pageIndex, hit.pagePoint, pe.viewportPos);
            cancelObjectPointerGesture();
        } else if (m_objectInsertMode == ObjectInsertMode::Text) {
            m_isCreatingTextBox = true;
            if (m_document && m_document->isEdgeless()) {
                m_textBoxCreateStartDoc = viewportToDocument(pe.viewportPos);
            } else {
                m_textBoxCreateStartDoc = hit.pagePoint;
            }
            m_textBoxCreatePageIndex = hit.pageIndex;
            m_pointerActive = true;
            return;
        }
        return;
    }
    
    // Phase O3.1.3: Check for resize handle click FIRST (single selection only)
    if (m_selectedObjects.size() == 1) {
        HandleHit handle = objectHandleAtPoint(pe.viewportPos);
        if (handle != HandleHit::None && handle != HandleHit::Inside) {
            InsertedObject* obj = m_selectedObjects.first();
            
            // Annotations don't resize. objectHandleAtPoint() already returns
            // None for them, so this is belt and braces; the click falls
            // through to drag logic.
            if (obj->type() != "link") {
                // Start resize operation (non-LinkObject only)
            m_isResizingObject = true;
            m_objectResizeHandle = handle;
            m_resizeStartViewport = pe.viewportPos;
            m_resizeOriginalSize = obj->size;
            m_resizeOriginalPosition = obj->position;  // Tile-local, for undo
            m_resizeOriginalRotation = obj->rotation;  // Phase O3.1.8.2
            m_resizeObjectPageIndex = -1;              // Resolved by the search below
            m_hasResizeTextBoxState = false;
            m_textBoxResizeActivated = false;
            m_textBoxResizeChanged = false;
            if (obj->type() == QLatin1String("textbox")
                && (handle == HandleHit::Left || handle == HandleHit::Right)) {
                auto* textBox = static_cast<TextBoxObject*>(obj);
                m_resizeOriginalTextBoxState = textBox->captureState();
                m_resizeBaseTextBoxState = m_resizeOriginalTextBoxState;
                m_resizeLastAcceptedTextBoxState = m_resizeOriginalTextBoxState;
                m_hasResizeTextBoxState = true;
            }
            m_pointerActive = true;
            
            // BF: Calculate document-global center for scale calculations
            // In edgeless mode, obj->position is tile-local, but pointer events
            // give document-global coordinates. Must use consistent coordinate system!
            QPointF docPos;
            if (m_document->isEdgeless()) {
                // Find tile containing this object and add tile origin
                for (const auto& coord : m_document->allLoadedTileCoords()) {
                    Page* tile = m_document->getTile(coord.first, coord.second);
                    if (tile && tile->objectById(obj->id)) {
                        QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                                           coord.second * Document::EDGELESS_TILE_SIZE);
                        docPos = tileOrigin + obj->position;
                        break;
                    }
                }
            } else {
                // Paged: find page containing object
                // PERF FIX: Only search loaded pages to avoid triggering lazy loading
                for (int i : m_document->loadedPageIndices()) {
                    Page* page = m_document->page(i);  // Already loaded, no disk I/O
                    if (page && page->objectById(obj->id)) {
                        docPos = pagePosition(i) + obj->position;
                        // Cache for the per-frame page containment clamp
                        m_resizeObjectPageIndex = i;
                        break;
                    }
                }
            }
            m_resizeObjectDocCenter = docPos + QPointF(obj->size.width() / 2.0, 
                                                        obj->size.height() / 2.0);
            
            // Phase O4.1: Capture background for fast resize rendering
            captureObjectDragBackground();
            if (m_hasResizeTextBoxState) {
                // Reflow changes line breaks and height; stretching the old
                // pixmap would visually scale text and contradict the model.
                m_dragObjectRenderedCache = QPixmap();
            }
            
            return;  // Don't start object drag
            }
            // LinkObject: fall through to handle as drag instead
        }
    }
    
    // Convert to document coordinates
    QPointF docPoint = viewportToDocument(pe.viewportPos);
    
    // Hit test for object
    InsertedObject* hitObject = objectAtPoint(docPoint);

    // Ctrl+Click link following (Phase 2E)
    if ((pe.modifiers & Qt::ControlModifier) && hitObject) {
        auto* textBox = dynamic_cast<TextBoxObject*>(hitObject);
        if (textBox && !textBox->text.isEmpty()) {
            QString href;

            // Strategy 1: use the same layout and coordinate transform as
            // rendering/search. The helper also handles rotated text boxes.
            bool foundLocal = false;
            QPointF localPos;
            if (m_document->isEdgeless()) {
                for (const auto& coord : m_document->allLoadedTileCoords()) {
                    Page* tile = m_document->getTile(coord.first, coord.second);
                    if (!tile) continue;
                    for (const auto& obj : tile->objects) {
                        if (obj.get() == hitObject) {
                            const QPointF tileOrigin(
                                coord.first * Document::EDGELESS_TILE_SIZE,
                                coord.second * Document::EDGELESS_TILE_SIZE);
                            localPos =
                                docPoint - tileOrigin - textBox->position;
                            foundLocal = true;
                            break;
                        }
                    }
                    if (foundLocal) break;
                }
            } else {
                const int pageIdx = pageAtPoint(docPoint);
                if (pageIdx >= 0) {
                    localPos =
                        docPoint - pagePosition(pageIdx) - textBox->position;
                    foundLocal = true;
                }
            }
            if (foundLocal)
                href = textBox->anchorAtLocalPoint(localPos, m_zoomLevel);

            // Strategy 2: Regex for Markdown [text](url) links
            if (href.isEmpty()) {
                static const QRegularExpression mdLinkRx(
                    QStringLiteral("\\[([^\\]]*)\\]\\(([^)]+)\\)"));
                QRegularExpressionMatchIterator it = mdLinkRx.globalMatch(textBox->text);
                if (it.hasNext()) {
                    href = it.next().captured(2).trimmed();
                }
            }

            // Strategy 3: Regex for bare URLs (https://..., http://...)
            if (href.isEmpty()) {
                static const QRegularExpression bareUrlRx(
                    QStringLiteral("\\bhttps?://[^\\s)>]+"));
                QRegularExpressionMatch m = bareUrlRx.match(textBox->text);
                if (m.hasMatch()) {
                    href = m.captured(0).trimmed();
                }
            }

            if (!href.isEmpty()) {
                cancelObjectPointerGesture();
                QDesktopServices::openUrl(QUrl(href));
                return;
            }
        }
    }

    // Double-click: edit a user text box, or offer to convert OCR text
    static QElapsedTimer lastObjClickTimer;
    static QPointF lastObjClickPos;
    static int objClickCount = 0;

    if (hitObject && lastObjClickTimer.isValid()
        && lastObjClickTimer.elapsed() < 400
        && QLineF(lastObjClickPos, pe.viewportPos).length() < 5.0) {
        objClickCount++;
    } else {
        objClickCount = 1;
    }
    lastObjClickTimer.restart();
    lastObjClickPos = pe.viewportPos;

    if (objClickCount == 2 && hitObject) {
        const QString t = hitObject->type();
        if (t == QLatin1String("textbox")) {
            cancelObjectPointerGesture();
            if (!m_selectedObjects.contains(hitObject)) {
                deselectAllObjects();
                selectObject(hitObject, false);
            }
            startInlineTextEdit(
                static_cast<TextBoxObject*>(hitObject), false);
            return;
        }
        if (t == QLatin1String("ocr_text")) {
            cancelObjectPointerGesture();
            if (!m_selectedObjects.contains(hitObject)) {
                deselectAllObjects();
                selectObject(hitObject, false);
            }
            emit convertOcrTextRequested(hitObject);
            return;
        }
    }

    bool shiftHeld = (pe.modifiers & Qt::ShiftModifier);
    
    if (hitObject) {
        // Check if clicking on already-selected object (start drag)
        bool alreadySelected = m_selectedObjects.contains(hitObject);
        
        if (shiftHeld) {
            // Shift+click: toggle selection (uses API for signal emission)
            if (alreadySelected) {
                deselectObject(hitObject);
            } else {
                selectObject(hitObject, true);  // Add to selection
            }
        } else {
            // Regular click
            if (!alreadySelected) {
                // Replace selection with this object (uses API for signal emission)
                selectObject(hitObject, false);
            }
            // If already selected, keep selection (allows multi-drag)
        }
        
        // Start dragging if we have a selection
        if (!m_selectedObjects.isEmpty()) {
            // O2.3.2: Store original positions for undo, and so every move can
            // be recomputed from the start position instead of accumulated.
            // Annotations are left out: dragging one off its words leaves a
            // mark that means nothing and exports to the PDF in the wrong
            // place, which is the same reason resize and rotation refuse them.
            // Every loop that moves an object keys off this map, so omitting
            // one here is what refuses it.
            m_objectOriginalPositions.clear();
            for (InsertedObject* obj : m_selectedObjects) {
                if (obj && !isAnnotation(obj)) {
                    m_objectOriginalPositions[obj->id] = obj->position;
                }
            }
            
            // Nothing movable in the selection, so there is no gesture to run.
            // Returning here also skips the drag snapshot an annotation would
            // never use.
            if (!m_objectOriginalPositions.isEmpty()) {
                m_isDraggingObjects = true;
                m_objectDragStartViewport = pe.viewportPos;
                m_objectDragStartDoc = docPoint;
                m_pointerActive = true;
                
                captureObjectDragOriginPages();
                
                // Phase O4.1: Capture background for fast drag rendering
                captureObjectDragBackground();
            }
        }
    } else {
        // Clicked on empty space
        if (!shiftHeld) {
            // Deselect all (uses API for signal emission)
            deselectAllObjects();
            // Post-paste convenience: dismissing the pasted object returns
            // the tool that was active before the paste. The press is
            // disarmed so a pen's trailing moves do not draw with the
            // restored tool.
            returnToPrePasteToolAndCancelGesture();
        }
    }
}

void DocumentViewport::handlePointerMove_ObjectSelect(const PointerEvent& pe)
{
    if (!m_document) return;

    // Phase 2C: Rubber-band for text box creation
    if (m_isCreatingTextBox) {
        m_lastPointerPos = pe.viewportPos;
        update();
        return;
    }
    
    // Phase O3.1.3: Handle resize drag
    if (m_isResizingObject) {
        // Phase O4.1.3: Throttle ALL resize/rotate processing to ~60fps
        // This prevents excessive computation, not just excessive repaints
        if (m_dragUpdateTimer.isValid() && 
            m_dragUpdateTimer.elapsed() < DRAG_UPDATE_INTERVAL_MS) {
            return;  // Skip this event entirely - too soon since last update
        }
        m_dragUpdateTimer.restart();
        
        // Calculate new size based on handle being dragged
        updateObjectResize(pe.viewportPos);
        update();
        return;
    }
    
    QPointF docPoint = viewportToDocument(pe.viewportPos);
    
    if (m_isDraggingObjects && !m_selectedObjects.isEmpty()) {
        // Total delta from the drag start, NOT an incremental step: page
        // clamping would otherwise swallow movement and pin the selection to
        // the edge it first touched.
        updateObjectDrag(docPoint - m_objectDragStartDoc);
    } else {
        // Not dragging - update hover state
        InsertedObject* newHover = objectAtPoint(docPoint);
        
        if (newHover != m_hoveredObject) {
            m_hoveredObject = newHover;
            update();  // Repaint for hover feedback
        }
    }
}

void DocumentViewport::handlePointerRelease_ObjectSelect(const PointerEvent& pe)
{
    if (pe.source == PointerEvent::Mouse
        && m_objectGestureButton != Qt::NoButton
        && pe.button != m_objectGestureButton) {
        if (!(pe.buttons & m_objectGestureButton)) {
            // The initiating release was lost (for example during input-source
            // interleaving). Roll back rather than leaving a stuck preview.
            cancelObjectPointerGesture();
        }
        return;
    }

    auto finishGesture = [this]() {
        m_pointerActive = false;
        m_activeSource = PointerEvent::Unknown;
        m_hardwareEraserActive = false;
        resetObjectPointerGesture();
    };

    // Phase 2C: Finalize text box creation
    if (m_isCreatingTextBox) {
        m_isCreatingTextBox = false;

        PageHit releaseHit = viewportToPage(pe.viewportPos);
        QPointF releasePagePoint;
        int pageIndex = m_textBoxCreatePageIndex;

        if (m_document && m_document->isEdgeless()) {
            releasePagePoint = viewportToDocument(pe.viewportPos);
        } else {
            releasePagePoint = (releaseHit.pageIndex == pageIndex && releaseHit.pageIndex >= 0)
                ? releaseHit.pagePoint : m_textBoxCreateStartDoc;
        }

        const QRectF rect = proposedTextBoxCreationRect(
            m_textBoxCreateStartDoc, releasePagePoint, pageIndex);

        finishGesture();
        createTextBoxAtRect(pageIndex, rect, pe.viewportPos);
        return;
    }
    
    // Phase O3.1.3: Finalize resize/rotate operation
    if (m_isResizingObject) {
        InsertedObject* obj = m_selectedObjects.isEmpty() ? nullptr : m_selectedObjects.first();
        // Check if any transform property changed (position, size, or rotation)
        bool changed = m_hasResizeTextBoxState
            ? m_textBoxResizeChanged
            : obj && (obj->size != m_resizeOriginalSize ||
                      obj->position != m_resizeOriginalPosition ||
                      obj->rotation != m_resizeOriginalRotation);
        if (m_hasResizeTextBoxState && !changed && obj
            && obj->type() == QLatin1String("textbox")) {
            static_cast<TextBoxObject*>(obj)->applyState(
                m_resizeOriginalTextBoxState);
        }
        if (changed) {
            // Phase O3.1.5/O3.1.8.3: Create undo entry for resize/rotate
            bool aspectLock = true;
            if (auto* img = dynamic_cast<ImageObject*>(obj))
                aspectLock = img->maintainAspectRatio;
            
            // Mark dirty
            if (m_document) {
                if (m_document->isEdgeless()) {
                    // May need to relocate to different tile if position changed
                    relocateObjectsToCorrectTiles();
                    // Mark tile dirty - use cached tile coord for efficiency
                    m_document->markTileDirty(m_dragObjectTileCoord);
                } else {
                    int pageIdx = m_resizeObjectPageIndex >= 0
                        ? m_resizeObjectPageIndex
                        : ((m_dragObjectPageIndex >= 0)
                            ? m_dragObjectPageIndex
                            : m_currentPageIndex);
                    m_document->markPageDirty(pageIdx);
                    m_pendingThumbnailPages.insert(pageIdx);
                    emit pageModified(pageIdx);
                }
            }
            pushObjectResizeUndo(obj, m_resizeOriginalPosition,
                                 m_resizeOriginalSize,
                                 m_resizeOriginalRotation, aspectLock,
                                 m_hasResizeTextBoxState
                                     ? &m_resizeOriginalTextBoxState
                                     : nullptr);
            
            emit documentModified();
            if (m_hasResizeTextBoxState)
                emit textBoxLayoutCommitted();
        }
        
        m_isResizingObject = false;
        m_objectResizeHandle = HandleHit::None;
        m_resizeObjectPageIndex = -1;
        m_hasResizeTextBoxState = false;
        m_textBoxResizeActivated = false;
        m_textBoxResizeChanged = false;
        finishGesture();
        
        // Phase O4.1: Clear background snapshot and object cache, trigger full re-render
        m_objectDragBackgroundSnapshot = QPixmap();
        m_dragObjectRenderedCache = QPixmap();
        update();
        return;
    }
    
    if (m_isDraggingObjects) {
        // O2.3.2: Finalize drag
        // Check if any object actually moved
        bool moved = false;
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj) continue;
            auto it = m_objectOriginalPositions.find(obj->id);
            if (it != m_objectOriginalPositions.end() && it.value() != obj->position) {
                moved = true;
                break;
            }
        }
        
        if (moved) {
            // Mark pages/tiles dirty and handle tile boundary crossing
            if (m_document) {
                if (m_document->isEdgeless()) {
                    // O2.3.4: Handle tile boundary crossing
                    // This will relocate objects to correct tiles and mark them dirty
                    int relocated = relocateObjectsToCorrectTiles();
                    
                    // Also mark tiles dirty for objects that didn't relocate
                    // (they still moved within their tile)
                    if (relocated < m_selectedObjects.size()) {
                        // PERF: For single selection, use cached tile coord
                        if (m_selectedObjects.size() == 1 && 
                            (m_dragObjectTileCoord.first != 0 || m_dragObjectTileCoord.second != 0 ||
                             m_document->getTile(0, 0))) {
                            m_document->markTileDirty(m_dragObjectTileCoord);
                        } else {
                            // Multi-selection: need to search for each object's tile
                            for (InsertedObject* obj : m_selectedObjects) {
                                if (!obj) continue;
                                // Only what this drag moved; the map is the
                                // record of that, so a refused annotation in
                                // the selection dirties nothing.
                                if (!m_objectOriginalPositions.contains(obj->id)) continue;
                                for (const auto& coord : m_document->allLoadedTileCoords()) {
                                    Page* tile = m_document->getTile(coord.first, coord.second);
                                    if (tile && tile->objectById(obj->id)) {
                                        m_document->markTileDirty(coord);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                } else {
                    // Paged mode: relocate objects that crossed page boundaries
                    relocateObjectsToCorrectPages();
                    
                    // Safety net for objects that were already outside their
                    // page (saved by an older build, or whose origin page was
                    // not loaded when the drag started). Runs before the undo
                    // entries below so the repair is undoable.
                    for (InsertedObject* obj : m_selectedObjects) {
                        if (!obj) continue;
                        // Restricted to what this drag moved. In a mixed
                        // selection an image moving is not licence to nudge a
                        // refused annotation off the text it marks.
                        if (!m_objectOriginalPositions.contains(obj->id)) continue;
                        clampObjectToPage(obj, pageIndexForObject(obj));
                    }
                    
                    int pageIdx = (m_dragObjectPageIndex >= 0) ? m_dragObjectPageIndex : m_currentPageIndex;
                    m_document->markPageDirty(pageIdx);
                }
            }
            
            // Create undo entry for each moved object
            for (InsertedObject* obj : m_selectedObjects) {
                if (!obj) continue;
                auto it = m_objectOriginalPositions.find(obj->id);
                if (it == m_objectOriginalPositions.end()) continue;
                QPointF oldPos = it.value();

                Document::TileCoord oldTile = {0, 0};
                Document::TileCoord newTile = {0, 0};
                int oldPageIdx = -1;
                int newPageIdx = -1;

                if (m_document->isEdgeless()) {
                    if (m_selectedObjects.size() == 1) {
                        newTile = m_dragObjectTileCoord;
                    } else {
                        for (const auto& coord : m_document->allLoadedTileCoords()) {
                            Page* tile = m_document->getTile(coord.first, coord.second);
                            if (tile && tile->objectById(obj->id)) {
                                newTile = coord;
                                break;
                            }
                        }
                    }
                    oldTile = newTile;
                } else {
                    // Per-object origin recorded at drag start. The cached
                    // m_dragObjectPageIndex only covers single selections, so
                    // a multi-select drag across pages used to record the
                    // wrong source page in the undo entry.
                    int srcPage = (m_dragObjectPageIndex >= 0) ? m_dragObjectPageIndex : m_currentPageIndex;
                    oldPageIdx = m_objectOriginalPageIndices.value(obj->id, srcPage);
                    
                    // Where it ended up (relocation may have moved it). Loaded
                    // pages only - Document::page() loads from disk on demand,
                    // so a full sweep would page in the whole notebook.
                    newPageIdx = pageIndexForObject(obj);
                    if (newPageIdx < 0) newPageIdx = oldPageIdx;
                }

                if (oldPos != obj->position || oldPageIdx != newPageIdx) {
                    pushObjectMoveUndo(obj, oldPos, m_currentPageIndex, oldTile, newTile,
                                       oldPageIdx, newPageIdx);
                    if (!m_document->isEdgeless()) {
                        m_pendingThumbnailPages.insert(oldPageIdx >= 0 ? oldPageIdx : m_currentPageIndex);
                        if (newPageIdx >= 0 && newPageIdx != oldPageIdx)
                            m_pendingThumbnailPages.insert(newPageIdx);
                    }
                }
            }
        }
        
        // Clear original positions
        m_objectOriginalPositions.clear();
        m_objectOriginalPageIndices.clear();
        m_isDraggingObjects = false;
        
        if (moved)
            emit documentModified();

        // Phase O4.1: Clear background snapshot and object cache, trigger full re-render
        m_objectDragBackgroundSnapshot = QPixmap();
        m_dragObjectRenderedCache = QPixmap();
        update();
    }
    
    finishGesture();
}

void DocumentViewport::clearObjectSelection()
{
    // The inline editor is anchored to a selected object, so it cannot outlive
    // the selection: leaving it up would float a live editor over a canvas with
    // nothing selected and silently drop whatever the user typed next.
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    // Same reasoning for Adjust: its target is the selected annotation.
    commitHighlightAdjust();

    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    cancelObjectPointerGesture();

    bool hadSelection = !m_selectedObjects.isEmpty();
    m_selectedObjects.clear();
    m_hoveredObject = nullptr;
    if (hadSelection) {
        for (int p : m_pendingThumbnailPages)
            emit pageModified(p);
        m_pendingThumbnailPages.clear();
        emit objectSelectionChanged();
    }
    update();
}

int DocumentViewport::relocateObjectsToCorrectTiles()
{
    if (!m_document || !m_document->isEdgeless() || m_selectedObjects.isEmpty()) {
        return 0;
    }
    
    int relocatedCount = 0;
    const int tileSize = Document::EDGELESS_TILE_SIZE;
    
    // We need to iterate carefully because we're modifying selection pointers
    // Build list of objects that need relocation first
    struct RelocationInfo {
        QString objectId;
        Document::TileCoord currentTile;
        Document::TileCoord targetTile;
        QPointF newLocalPos;
    };
    QVector<RelocationInfo> toRelocate;
    
    // Find which tile each object is currently in and where it should be
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        // Find current tile by searching loaded tiles
        Document::TileCoord currentTile = {0, 0};
        bool foundTile = false;
        
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(obj->id)) {
                currentTile = coord;
                foundTile = true;
                break;
            }
        }
        
        if (!foundTile) continue;  // Object not in any loaded tile?
        
        // Calculate object's document position
        QPointF tileOrigin(currentTile.first * tileSize, currentTile.second * tileSize);
        QPointF docPos = tileOrigin + obj->position;
        
        // Determine which tile it should be in based on top-left corner
        Document::TileCoord targetTile = m_document->tileCoordForPoint(docPos);
        
        if (targetTile != currentTile) {
            // Needs relocation
            QPointF newTileOrigin(targetTile.first * tileSize, targetTile.second * tileSize);
            QPointF newLocalPos = docPos - newTileOrigin;
            
            toRelocate.append({obj->id, currentTile, targetTile, newLocalPos});
        }
    }
    
    // Now perform the relocations
    for (const auto& info : toRelocate) {
        Page* oldTile = m_document->getTile(info.currentTile.first, info.currentTile.second);
        if (!oldTile) continue;
        
        // Extract from old tile
        std::unique_ptr<InsertedObject> extracted = oldTile->extractObject(info.objectId);
        if (!extracted) continue;
        
        // Update position to new tile-local coordinates
        extracted->position = info.newLocalPos;
        
        // Get or create target tile
        Page* newTile = m_document->getOrCreateTile(info.targetTile.first, info.targetTile.second);
        if (!newTile) {
            // Failed to get/create tile, put object back
            oldTile->addObject(std::move(extracted));
            continue;
        }
        
        // Get raw pointer BEFORE std::move (for updating selection)
        InsertedObject* newPtr = extracted.get();
        Q_UNUSED(newPtr);  // Selection update not needed - see note below
        
        // Add to new tile (transfers ownership)
        newTile->addObject(std::move(extracted));
        
        // Note on m_selectedObjects: The raw pointer in m_selectedObjects remains valid
        // because unique_ptr::get() returns the same address before and after moving
        // the unique_ptr. The object itself doesn't move in memory - only ownership
        // is transferred from oldTile to newTile. So m_selectedObjects still points
        // to the same valid object, now owned by newTile.
        
        // Mark both tiles dirty
        m_document->markTileDirty(info.currentTile);
        m_document->markTileDirty(info.targetTile);
        
        relocatedCount++;
    }
    
    return relocatedCount;
}

QVector<DocumentViewport::PageRelocation> DocumentViewport::relocateObjectsToCorrectPages()
{
    QVector<PageRelocation> result;
    if (!m_document || m_document->isEdgeless() || m_selectedObjects.isEmpty())
        return result;

    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;

        // Find which page currently owns this object. Loaded pages only:
        // Document::page() loads from disk on demand, so walking every index
        // would pull an entire notebook into memory on each drag release.
        int currentPage = pageIndexForObject(obj);
        if (currentPage < 0) continue;

        QPointF pageOrigin = pagePosition(currentPage);
        QPointF docCenter = pageOrigin + obj->position + QPointF(obj->size.width() / 2.0,
                                                                  obj->size.height() / 2.0);
        // Resolved by centre; points in a page gap snap to the nearest page
        int targetPage = nearestPageToPoint(docCenter);
        if (targetPage < 0) targetPage = currentPage;

        if (targetPage == currentPage) continue;

        QPointF oldPos = obj->position;
        QPointF targetOrigin = pagePosition(targetPage);
        QPointF newPos = (pageOrigin + obj->position) - targetOrigin;
        
        // Pages can differ in size, so a position that was valid on the old
        // page is not necessarily inside the new one.
        newPos = ObjectConstraints::clampPosition(newPos, obj->size,
                                                  m_document->pageSizeAt(targetPage));

        Page* oldPage = m_document->page(currentPage);
        Page* newPage = m_document->page(targetPage);
        if (!oldPage || !newPage) continue;

        auto extracted = oldPage->extractObject(obj->id);
        if (!extracted) continue;
        extracted->position = newPos;
        InsertedObject* newPtr = extracted.get();
        newPage->addObject(std::move(extracted));

        // Update the pointer in m_selectedObjects (old unique_ptr moved,
        // but Page::addObject takes ownership of a new unique_ptr;
        // the raw pointer is still valid because extractObject returns
        // ownership and addObject takes it, keeping the same heap address).
        Q_UNUSED(newPtr);

        m_document->markPageDirty(currentPage);
        m_document->markPageDirty(targetPage);

        result.append({obj->id, currentPage, targetPage, oldPos, newPos});
    }

    return result;
}

void DocumentViewport::selectObject(InsertedObject* obj, bool addToSelection)
{
    if (!obj) return;

    // Commit a pending description edit while its object is still the selected
    // one. Doing this after the selection moves would apply the text to the
    // newly selected object instead.
    closeLinkObjectBarPopups(true);

    bool changed = false;
    
    if (!addToSelection) {
        // Replace selection
        if (m_selectedObjects.size() != 1 || !m_selectedObjects.contains(obj)) {
            m_selectedObjects.clear();
            m_selectedObjects.append(obj);
            changed = true;
        }
    } else {
        // Add to selection
        if (!m_selectedObjects.contains(obj)) {
            m_selectedObjects.append(obj);
            changed = true;
        }
    }
    
    if (changed) {
        closeTextBoxFormatPopups(true);
        finishTextBoxFormatInteraction(true);
        emit objectSelectionChanged();
        
        // Phase C.2.4: Auto-switch insert mode based on selected object type.
        // Assign directly rather than calling setObjectInsertMode(): selection
        // happens during a Select press, and the public setter intentionally
        // cancels active gestures initiated by an external mode change.
        if (m_selectedObjects.size() == 1) {
            InsertedObject* selected = m_selectedObjects.first();
            ObjectInsertMode newMode = m_objectInsertMode;
            
            if (selected->type() == "image") {
                newMode = ObjectInsertMode::Image;
            } else if (selected->type() == "link") {
                newMode = ObjectInsertMode::Link;
            } else if (selected->type() == "textbox") {
                newMode = ObjectInsertMode::Text;
            }
            
            if (newMode != m_objectInsertMode) {
                m_objectInsertMode = newMode;
                emit objectInsertModeChanged(m_objectInsertMode);
            }
        }
        
        update();
    }
}

void DocumentViewport::deselectObject(InsertedObject* obj)
{
    if (!obj) return;
    
    if (m_selectedObjects.contains(obj)) {
        closeTextBoxFormatPopups(true);
        closeLinkObjectBarPopups(true);
        finishTextBoxFormatInteraction(true);
    }
    if (m_selectedObjects.removeOne(obj)) {
        emit objectSelectionChanged();
        update();
    }
}

void DocumentViewport::deselectAllObjects()
{
    if (hasActiveObjectPointerGesture()) {
        cancelObjectPointerGesture();
    }

    // Commit before the early return: page deletion deselects first and then
    // snapshots the page, so committing here is what puts in-progress text into
    // the undo snapshot instead of losing it behind a still-visible editor.
    if (m_inlineEditSession.active)
        commitInlineTextEdit();
    // Adjust's target is the selection, and its gestures are already applied to
    // the mark, so the session has to land its undo entry here for the same
    // reason.
    commitHighlightAdjust();

    if (m_selectedObjects.isEmpty()) return;

    closeTextBoxFormatPopups(true);
    closeLinkObjectBarPopups(true);
    finishTextBoxFormatInteraction(true);
    m_selectedObjects.clear();
    for (int p : m_pendingThumbnailPages)
        emit pageModified(p);
    m_pendingThumbnailPages.clear();
    emit objectSelectionChanged();
    update();
}

void DocumentViewport::cancelObjectSelectAction()
{
    // Step 1: If objects are selected, deselect them
    if (!m_selectedObjects.isEmpty()) {
        deselectAllObjects();
        return;
    }
    
    // Step 2: If no objects selected but clipboard has content, clear clipboard
    if (!s_objectClipboard.isEmpty()) {
        clearObjectClipboard();
    }
}

void DocumentViewport::clearObjectClipboard()
{
    if (s_objectClipboard.isEmpty()) return;
    
    s_objectClipboard.clear();
    s_objectClipboardAssets.clear();
    emit objectClipboardChanged(false);
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "clearObjectClipboard: Object clipboard cleared";
#endif
}

void DocumentViewport::deselectObjectById(const QString& objectId)
{
    for (int i = static_cast<int>(m_selectedObjects.size()) - 1; i >= 0; --i) {
        if (m_selectedObjects[i] && m_selectedObjects[i]->id == objectId) {
            closeTextBoxFormatPopups(true);
            closeLinkObjectBarPopups(true);
            finishTextBoxFormatInteraction(true);
            m_selectedObjects.removeAt(i);
            emit objectSelectionChanged();
            update();
            return;
        }
    }
}

int DocumentViewport::pageIndexForObject(InsertedObject* obj) const
{
    if (!m_document || !obj || m_document->isEdgeless()) {
        return -1;
    }
    
    // Resolved by ownership rather than from a cache: callers use this after
    // relocation, when any cached page index may be stale. Only loaded pages
    // are searched so this never triggers lazy page loading.
    for (int i : m_document->loadedPageIndices()) {
        Page* page = m_document->page(i);
        if (page && page->objectById(obj->id)) {
            return i;
        }
    }
    
    return -1;
}

void DocumentViewport::captureObjectDragOriginPages()
{
    m_objectOriginalPageIndices.clear();
    if (!m_document || m_document->isEdgeless()) {
        return;
    }
    
    // Build an id set once so the page scan is a single pass
    QSet<QString> wanted;
    for (InsertedObject* obj : m_selectedObjects) {
        if (obj) wanted.insert(obj->id);
    }
    if (wanted.isEmpty()) {
        return;
    }
    
    for (int i : m_document->loadedPageIndices()) {
        Page* page = m_document->page(i);
        if (!page) continue;
        for (const auto& pageObj : page->objects) {
            if (pageObj && wanted.contains(pageObj->id)) {
                m_objectOriginalPageIndices[pageObj->id] = i;
            }
        }
    }
}

void DocumentViewport::updateObjectDrag(const QPointF& totalDelta)
{
    if (m_selectedObjects.isEmpty()) {
        return;
    }
    
    // Unclamped ("free") bounding box of the whole selection, in document
    // coordinates. Objects still hold their origin page's local coordinates --
    // ownership only changes on release.
    QRectF freeGroupRect;
    bool haveGroupRect = false;
    int sharedOriginPage = -1;
    bool oneOriginPage = true;
    
    const bool paged = m_document && !m_document->isEdgeless();
    
    if (paged) {
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj) continue;
            auto posIt = m_objectOriginalPositions.constFind(obj->id);
            if (posIt == m_objectOriginalPositions.constEnd()) continue;
            
            int originPage = m_objectOriginalPageIndices.value(obj->id, -1);
            if (originPage < 0) continue;
            
            if (sharedOriginPage < 0) {
                sharedOriginPage = originPage;
            } else if (sharedOriginPage != originPage) {
                oneOriginPage = false;
            }
            
            QRectF objRect(pagePosition(originPage) + *posIt + totalDelta, obj->size);
            freeGroupRect = haveGroupRect ? freeGroupRect.united(objRect) : objRect;
            haveGroupRect = true;
        }
    }
    
    if (paged && !oneOriginPage) {
        // A selection spanning several pages has no single target page, and its
        // bounding box is larger than any page. Clamping that box would yank
        // the whole group to a page centre, so clamp each object against the
        // page it came from instead. The trade-off is that such a selection
        // cannot be carried onto another page in one drag.
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj) continue;
            auto posIt = m_objectOriginalPositions.constFind(obj->id);
            if (posIt == m_objectOriginalPositions.constEnd()) continue;
            
            obj->position = clampObjectPositionToPage(
                m_objectOriginalPageIndices.value(obj->id, -1),
                *posIt + totalDelta, obj->size);
        }
    } else {
        // Correction that keeps the selection inside a page. Stays zero in
        // edgeless mode, which has no edges to clamp against.
        QPointF correction;
        
        if (haveGroupRect) {
            // Resolve the target page from the FREE centre, not the clamped
            // one: that is what lets a drag carry the selection across a page
            // gap onto the next page instead of sticking at the edge.
            int targetPage = nearestPageToPoint(freeGroupRect.center());
            
            if (targetPage >= 0) {
                QRectF localRect = freeGroupRect.translated(-pagePosition(targetPage));
                correction = ObjectConstraints::correctionToPage(
                    localRect, m_document->pageSizeAt(targetPage));
            }
        }
        
        const QPointF appliedDelta = totalDelta + correction;
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj) continue;
            auto posIt = m_objectOriginalPositions.constFind(obj->id);
            if (posIt == m_objectOriginalPositions.constEnd()) continue;
            obj->position = *posIt + appliedDelta;
        }
    }
    
    // Note: Page/tile dirty marking is done on drag release (O2.3.2)
    // to avoid marking dirty on every micro-movement during drag.
    // Tile boundary crossing is handled in O2.3.4.
    updateTextBoxFormatBarGeometry();
    updateLinkObjectBarGeometry();
    
    // Phase O4.1.3: Throttle updates to ~60fps
    // High-DPI mice/tablets can send 100s of events per second.
    // Only trigger repaint if enough time has passed since last update.
    if (!m_dragUpdateTimer.isValid() || 
        m_dragUpdateTimer.elapsed() >= DRAG_UPDATE_INTERVAL_MS) {
        m_dragUpdateTimer.restart();
        update();
    }
    // If throttled, the final position will be rendered on pointer release.
}

void DocumentViewport::moveSelectedObjects(const QPointF& delta)
{
    if (m_selectedObjects.isEmpty() || delta.isNull()) {
        return;
    }
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        // An annotation's geometry belongs to the text it marks, the same
        // reason the drag path refuses it. Unused today, but this is where a
        // keyboard nudge would land and would otherwise reopen the hole.
        if (isAnnotation(obj)) continue;
        obj->position += delta;
        clampObjectToPage(obj, pageIndexForObject(obj));
    }
    updateTextBoxFormatBarGeometry();
    updateLinkObjectBarGeometry();
    
    if (!m_dragUpdateTimer.isValid() || 
        m_dragUpdateTimer.elapsed() >= DRAG_UPDATE_INTERVAL_MS) {
        m_dragUpdateTimer.restart();
        update();
    }
}

void DocumentViewport::pasteForObjectSelect()
{
#ifdef SPEEDYNOTE_DEBUG
    const char* modeName = m_objectInsertMode == ObjectInsertMode::Image ? "Image"
        : m_objectInsertMode == ObjectInsertMode::Link ? "Link" : "Text";
    qDebug() << "pasteForObjectSelect: Called, insertMode =" << modeName;
#endif
    
    // Phase O2.4.2: Tool-aware paste for ObjectSelect tool
    // Paste priority depends on ObjectInsertMode:
    // - Image mode: System clipboard images take priority, then internal clipboard
    // - Link/Text mode: paste internal objects only
    
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard || !clipboard->mimeData()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pasteForObjectSelect: No clipboard or mimeData";
#endif
        return;
    }
    
    const QMimeData* mimeData = clipboard->mimeData();
    
    // ===== Link/Text modes: Internal object clipboard only =====
    // System images belong to the dedicated Image tool and must not interrupt
    // pasting copied objects while another subtype is active.
    if (m_objectInsertMode != ObjectInsertMode::Image) {
        if (!s_objectClipboard.isEmpty()) {
#ifdef SPEEDYNOTE_DEBUG
            qDebug() << "pasteForObjectSelect (non-Image mode): Internal clipboard has"
                     << s_objectClipboard.size() << "objects";
#endif
            pasteObjects();
            return;
        }

#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pasteForObjectSelect (non-Image mode): "
                    "No internal clipboard content, skipping system image";
#endif
        return;
    }
    
    // ===== Image mode: System clipboard takes priority =====
    // Prefer local files because Explorer often advertises both a URL and a
    // decoded image; the URL preserves the original bytes and format.
    // Same readability check as the system-clipboard paste path (bug 4/6):
    // a copied .txt/.docx URL is not an image and must not be swallowed here.
    const QString imagePath = firstReadableImagePath(mimeData);
    if (!imagePath.isEmpty()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pasteForObjectSelect (Image mode): Loading image from file:"
                 << imagePath;
#endif
        insertImageFromFile(imagePath);
        return;  // Only insert first image
    }
#ifdef SPEEDYNOTE_DEBUG
    if (mimeData->hasUrls())
        qDebug() << "pasteForObjectSelect (Image mode): No valid image files in URLs";
#endif

    // Fall back to raw image data for screenshots and application clipboards.
    if (mimeData->hasImage()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pasteForObjectSelect (Image mode): Clipboard has raw image";
#endif
        insertImageFromClipboard();
        return;
    }
    
    // Internal object clipboard
    // Even in Image mode, paste internal objects if no system clipboard image
    if (!s_objectClipboard.isEmpty()) {
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "pasteForObjectSelect (Image mode): Internal clipboard has" 
                 << s_objectClipboard.size() << "objects";
#endif
        pasteObjects();
        return;
    }
    
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "pasteForObjectSelect: Nothing to paste";
#endif
}

bool DocumentViewport::prepareFreshImageForInsertion(ImageObject& imageObject)
{
    if (!m_document || imageObject.pixmap().isNull()) {
        return false;
    }

    const QSizeF insertionBounds = m_document->isEdgeless()
        ? QSizeF(Document::EDGELESS_TILE_SIZE, Document::EDGELESS_TILE_SIZE)
        : m_document->pageSizeAt(m_currentPageIndex);
    if (!insertionBounds.isValid() || insertionBounds.isEmpty()
        || !qIsFinite(insertionBounds.width()) || !qIsFinite(insertionBounds.height())) {
        return false;
    }

    imageObject.size = ObjectConstraints::freshImageInsertSize(
        QSizeF(imageObject.pixmap().size()),
        imageObject.pixmap().devicePixelRatio(),
        devicePixelRatioF(),
        insertionBounds);
    const QPointF center = viewportCenterInDocument();
    imageObject.position = center - QPointF(imageObject.size.width() / 2.0,
                                             imageObject.size.height() / 2.0);
    return true;
}

void DocumentViewport::insertImageFromClipboard()
{
    if (!m_document) {
        return;
    }

    QElapsedTimer timer;
    timer.start();
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard) {
        return;
    }

    QImage image = clipboard->image();
    if (image.isNull()) {
        return;
    }
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[ImageInsert] clipboard transfer:" << timer.elapsed() << "ms"
             << image.size();
#endif
    insertPreparedImage(image);
}

void DocumentViewport::insertImageFromFile(const QString& filePath)
{
    if (!m_document) {
        return;
    }

    QElapsedTimer timer;
    timer.start();
    constexpr qint64 MAX_RETAINED_SOURCE_BYTES = 64LL * 1024 * 1024;
    const qint64 sourceSize = QFileInfo(filePath).size();
    if (sourceSize < 0 || sourceSize > MAX_RETAINED_SOURCE_BYTES) {
        // Avoid duplicating arbitrarily large encoded files in RAM. These rare
        // inputs still get the fast insertion path, but their decoded pixels
        // are persisted as a background PNG instead of preserving source bytes.
        QImageReader reader(filePath);
        QImage image = reader.read();
        if (image.isNull()) {
            qWarning() << "insertImageFromFile: Failed to decode" << filePath
                       << reader.errorString();
            return;
        }
#ifdef SPEEDYNOTE_DEBUG
        qDebug() << "[ImageInsert] streamed large source:" << sourceSize
                 << "bytes, decode:" << timer.elapsed() << "ms";
#endif
        insertPreparedImage(image);
        return;
    }

    QFile source(filePath);
    if (!source.open(QIODevice::ReadOnly)) {
        qWarning() << "insertImageFromFile: Failed to open" << filePath;
        return;
    }
    const QByteArray encodedData = source.readAll();
    if (encodedData.size() != sourceSize) {
        qWarning() << "insertImageFromFile: Incomplete read from" << filePath;
        return;
    }
    source.close();
    const qint64 readMs = timer.elapsed();

    QBuffer sourceBuffer;
    sourceBuffer.setData(encodedData);
    sourceBuffer.open(QIODevice::ReadOnly);
    QImageReader reader(&sourceBuffer);
    const QByteArray format = reader.format();
    QImage image = reader.read();
    if (image.isNull()) {
        qWarning() << "insertImageFromFile: Failed to decode" << filePath
                   << reader.errorString();
        return;
    }
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[ImageInsert] file read:" << readMs << "ms, decode:"
             << (timer.elapsed() - readMs) << "ms, bytes:" << encodedData.size()
             << "format:" << format << "pixels:" << image.size();
#endif
    insertPreparedImage(image, encodedData, format);
}

void DocumentViewport::insertPreparedImage(const QImage& image,
                                           const QByteArray& encodedData,
                                           const QByteArray& encodedFormat)
{
    if (!m_document || image.isNull()) {
        return;
    }

    QElapsedTimer timer;
    timer.start();
    auto imgObj = std::make_unique<ImageObject>();
    imgObj->setSourceImage(image, encodedData, encodedFormat);
    const qint64 pixmapMs = timer.elapsed();

    if (!prepareFreshImageForInsertion(*imgObj)) {
        qWarning() << "insertPreparedImage: Invalid image insertion bounds";
        return;
    }

    const int activeLayer = m_document->isEdgeless()
        ? m_edgelessActiveLayerIndex
        : (m_document->page(m_currentPageIndex)
           ? m_document->page(m_currentPageIndex)->activeLayerIndex : 0);
    const int defaultAffinity = activeLayer - 1;
    imgObj->setLayerAffinity(defaultAffinity);

    ImageObject* rawPtr = imgObj.get();
    Document::TileCoord insertedTileCoord = {0, 0};
    if (m_document->isEdgeless()) {
        const auto coord = m_document->tileCoordForPoint(imgObj->position);
        Page* targetTile = m_document->getOrCreateTile(coord.first, coord.second);
        if (!targetTile) {
            return;
        }
        imgObj->zOrder = getNextZOrderForAffinity(targetTile, defaultAffinity);
        imgObj->position -= QPointF(coord.first * Document::EDGELESS_TILE_SIZE,
                                    coord.second * Document::EDGELESS_TILE_SIZE);
        targetTile->addObject(std::move(imgObj));
        m_document->markTileDirty(coord);
        insertedTileCoord = coord;
    } else {
        Page* targetPage = m_document->page(m_currentPageIndex);
        if (!targetPage) {
            return;
        }
        imgObj->zOrder = getNextZOrderForAffinity(targetPage, defaultAffinity);
        imgObj->position = clampObjectPositionToPage(
            m_currentPageIndex,
            imgObj->position - pagePosition(m_currentPageIndex),
            imgObj->size);
        targetPage->addObject(std::move(imgObj));
        m_document->markPageDirty(m_currentPageIndex);
    }

    m_document->updateMaxObjectExtent(rawPtr);
    const qint64 modelMs = timer.elapsed();

    pushObjectInsertUndo(rawPtr, m_currentPageIndex, insertedTileCoord);
    const qint64 undoMs = timer.elapsed();
    deselectAllObjects();
    selectObject(rawPtr, false);
    emit documentModified();

    const QRect dirty = objectBoundsInViewport(rawPtr)
        .adjusted(-32.0, -32.0, 32.0, 32.0).toAlignedRect();
    update(dirty);

    const qint64 enqueueStart = timer.elapsed();
    if (!m_document->bundlePath().isEmpty()) {
        if (!m_document->enqueueImageAssetWrite(rawPtr, image)) {
            qWarning() << "insertPreparedImage: Background asset write was not queued";
        }
    }
#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "[ImageInsert] pixmap:" << pixmapMs << "ms, model:"
             << (modelMs - pixmapMs) << "ms, undo:" << (undoMs - modelMs)
             << "ms, enqueue:" << (timer.elapsed() - enqueueStart)
             << "ms, visible work total:" << undoMs << "ms";
#endif
}

void DocumentViewport::insertImageFromDialog()
{
    // Phase C.0.5: Open file dialog to select an image.
    // Parent to the top-level window (not `this`) so Qt applies its
    // strongest available modal grab; on platforms that respect it this
    // helps suppress stray tablet events leaking to widgets behind the
    // dialog. The m_objectInsertDialogActive guard is the actual safety
    // net for platforms that ignore the grab.
    QString filePath = QFileDialog::getOpenFileName(
        window(),
        tr("Insert Image"),
        QString(),
        tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp);;All Files (*)")
    );
    
    if (filePath.isEmpty()) {
        return;  // User cancelled
    }
    
    // Insert at viewport center (handled by insertImageFromFile)
    insertImageFromFile(filePath);
}

void DocumentViewport::deleteSelectedObjects()
{
    // Phase O2.5.2: Delete all selected objects
    if (!m_document || m_selectedObjects.isEmpty()) {
        return;
    }
    closeTextBoxFormatPopups(true);
    // Discard: the object is about to be deleted, so committing text to it is
    // pointless and would push a stray undo entry ahead of the delete.
    closeLinkObjectBarPopups(false);
    finishTextBoxFormatInteraction(true);
    if (m_inlineEditSession.active) {
        endInlineTextEdit(false, true);
        if (m_selectedObjects.isEmpty())
            return;
    }
    // Same reasoning as the popup discard above: the delete snapshot already
    // captures the adjusted region, so undo restores what was on screen.
    discardHighlightAdjust();

    // A half-made position link whose origin is among the doomed objects has no
    // other end left to write, so it goes with them.
    if (m_positionPairing.active) {
        for (InsertedObject* obj : m_selectedObjects) {
            if (obj && obj->id == m_positionPairing.originObjectId) {
                cancelPositionLinkPairing();
                break;
            }
        }
    }

    // Separate OcrTextObjects (derived cache — no undo) from regular objects
    QVector<InsertedObject*> regularObjects;
    QVector<InsertedObject*> ocrObjects;
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        if (obj->type() == QStringLiteral("ocr_text"))
            ocrObjects.append(obj);
        else
            regularObjects.append(obj);
    }
    
    // Handle OcrTextObject deletion (no undo, update suppressedStrokeIds)
    int ocrDeletedCount = 0;
    for (InsertedObject* obj : ocrObjects) {
        auto* ocrObj = static_cast<OcrTextObject*>(obj);
        
        auto deleteOcrFromPage = [&](Page* page, const QString& pageId,
                                     int pageIndex, Document::TileCoord tileCoord) {
            if (!page || !page->objectById(ocrObj->id))
                return false;
            
            for (const auto& sid : ocrObj->sourceStrokeIds)
                page->suppressedStrokeIds.insert(sid);
            
            // Remove matching OcrTextBlock
            bool removedBlock = false;
            for (int b = page->ocrTextBlocks.size() - 1; b >= 0; --b) {
                if (page->ocrTextBlocks[b].id == ocrObj->id) {
                    // A block with no strokes cannot be kept out by stroke
                    // suppression, so remember it by fingerprint instead.
                    if (ocrObj->sourceStrokeIds.isEmpty()) {
                        page->dismissedOcrBlockKeys.insert(
                            ocrBlockDismissalKey(page->ocrTextBlocks[b]));
                    }
                    page->ocrTextBlocks.removeAt(b);
                    removedBlock = true;
                    break;
                }
            }

            // Keep the Highlighter's OCR cache in sync for this page/tile.
            if (removedBlock) {
                invalidateOcrBlockCache(pageIndex);
            }
            
            page->removeObject(ocrObj->id);
            
            if (m_document->isEdgeless()) {
                m_document->markTileDirty(tileCoord);
                m_document->saveTileOcr(tileCoord);
            } else {
                m_document->markPageDirty(pageIndex);
                m_document->savePageOcr(pageId, page);
            }
            ocrDeletedCount++;
            return true;
        };
        
        if (m_document->isEdgeless()) {
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && deleteOcrFromPage(tile, tile->uuid, -1, coord))
                    break;
            }
        } else {
            Page* currentPage = m_document->page(m_currentPageIndex);
            if (currentPage && deleteOcrFromPage(currentPage, currentPage->uuid,
                                                  m_currentPageIndex, {})) {
                // found on current page
            } else {
                for (int i : m_document->loadedPageIndices()) {
                    Page* page = m_document->page(i);
                    if (page && deleteOcrFromPage(page, page->uuid, i, {}))
                        break;
                }
            }
        }
    }
    
    // Phase M.2: Cascade delete markdown notes linked to LinkObjects
    int noteCount = 0;
    for (InsertedObject* obj : regularObjects) {
        if (LinkObject* link = dynamic_cast<LinkObject*>(obj)) {
            for (int i = 0; i < LinkObject::SLOT_COUNT; ++i) {
                if (link->linkSlots[i].type == LinkSlot::Type::Markdown) {
                    noteCount++;
                }
            }
        }
    }
    
    if (noteCount > 0) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "deleteSelectedObjects: Cascade deleting" << noteCount << "markdown note(s)";
        #endif
    }
    
    // Delete markdown note files before removing LinkObjects
    for (InsertedObject* obj : regularObjects) {
        if (LinkObject* link = dynamic_cast<LinkObject*>(obj)) {
            for (int i = 0; i < LinkObject::SLOT_COUNT; ++i) {
                if (link->linkSlots[i].type == LinkSlot::Type::Markdown) {
                    QString noteId = link->linkSlots[i].markdownNoteId;
                    if (!noteId.isEmpty()) {
                        m_document->deleteNoteFile(noteId);
                    }
                }
            }
        }
    }
    
    int deletedCount = 0;
    // Phase M.9: Track containers whose outline contribution may have
    // changed, so we can refresh the cache without rescanning the world.
    std::set<Document::TileCoord> touchedTiles;
    std::set<int>                 touchedPages;

    if (m_document->isEdgeless()) {
        // ========== EDGELESS MODE ==========
        for (InsertedObject* obj : regularObjects) {
            if (!obj) continue;
            
            bool found = false;
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    pushObjectDeleteUndo(obj, -1, coord);
                    tile->removeObject(obj->id);
                    m_document->markTileDirty(coord);
                    touchedTiles.insert(coord);
                    deletedCount++;
                    found = true;
                    break;
                }
            }
            
            if (!found) {
                #ifdef SPEEDYNOTE_DEBUG
                qWarning() << "deleteSelectedObjects: Object" << obj->id << "not found in any tile";
                #endif
            }
        }
    } else {
        // ========== PAGED MODE ==========
        Page* currentPage = m_document->page(m_currentPageIndex);
        if (currentPage) {
            for (InsertedObject* obj : regularObjects) {
                if (!obj) continue;
                
                if (currentPage->objectById(obj->id)) {
                    pushObjectDeleteUndo(obj, m_currentPageIndex, {});
                    currentPage->removeObject(obj->id);
                    m_document->markPageDirty(m_currentPageIndex);
                    touchedPages.insert(m_currentPageIndex);
                    deletedCount++;
                } else {
                    bool found = false;
                    for (int i : m_document->loadedPageIndices()) {
                        Page* page = m_document->page(i);
                        if (page && page->objectById(obj->id)) {
                            pushObjectDeleteUndo(obj, i, {});
                            page->removeObject(obj->id);
                            m_document->markPageDirty(i);
                            touchedPages.insert(i);
                            deletedCount++;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        qWarning() << "deleteSelectedObjects: Object" << obj->id << "not found on any loaded page";
                    }
                }
            }
        }
    }
    
    // Recalculate max object extent (removed object might have been largest)
    m_document->recalculateMaxObjectExtent();
    
    // Clear selection (objects are now deleted, pointers are invalid)
    m_selectedObjects.clear();
    m_hoveredObject = nullptr;
    emit objectSelectionChanged();
    
    // Emit modification signal
    if (deletedCount > 0 || ocrDeletedCount > 0) {
        emit documentModified();
        // Phase M.9: refresh per-container so the subsequent sidebar
        // query is O(#entries) not O(total-tiles).
        for (const auto& c : touchedTiles) m_document->refreshLinkOutlineFor(c);
        for (int p : touchedPages) m_document->refreshLinkOutlineFor(p);
        emit linkObjectListMayHaveChanged();  // M.7.3: Refresh sidebar
    }
    
    update();
    
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "deleteSelectedObjects: Deleted" << deletedCount << "regular +" << ocrDeletedCount << "OCR objects";
    #endif
}

// ===== OCR to text box conversion =====

Page* DocumentViewport::locateObjectContainer(
    const QString& objectId, int& pageIndex,
    Document::TileCoord& tileCoord) const
{
    pageIndex = -1;
    tileCoord = {0, 0};
    if (!m_document || objectId.isEmpty())
        return nullptr;

    if (m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(objectId)) {
                tileCoord = coord;
                return tile;
            }
        }
        return nullptr;
    }

    Page* current = m_document->page(m_currentPageIndex);
    if (current && current->objectById(objectId)) {
        pageIndex = m_currentPageIndex;
        return current;
    }
    for (int i : m_document->loadedPageIndices()) {
        Page* page = m_document->page(i);
        if (page && page->objectById(objectId)) {
            pageIndex = i;
            return page;
        }
    }
    return nullptr;
}

InsertedObject* DocumentViewport::objectById(const QString& objectId) const
{
    int pageIndex = -1;
    Document::TileCoord tileCoord = {0, 0};
    Page* container = locateObjectContainer(objectId, pageIndex, tileCoord);
    return container ? container->objectById(objectId) : nullptr;
}

void DocumentViewport::forgetObject(const QString& objectId)
{
    if (objectId.isEmpty())
        return;

    if (m_inlineEditSession.active
        && m_inlineEditSession.objectId == objectId) {
        // The object is already doomed, so the session cannot commit into it.
        endInlineTextEdit(false, true);
    }

    if (m_textBoxFormatTransaction.active
        && m_textBoxFormatTransaction.objectId == objectId) {
        closeTextBoxFormatPopups(false);
        finishTextBoxFormatInteraction(false);
    }

    // The object is being destroyed, so a pending description edit has nowhere
    // to land.
    closeLinkObjectBarPopups(false);

    // A half-made position link whose origin is being deleted has no other end
    // left to write, so drop it rather than let it strand.
    if (m_positionPairing.active
        && m_positionPairing.originObjectId == objectId) {
        cancelPositionLinkPairing();
    }

    if (m_hoveredObject && m_hoveredObject->id == objectId)
        m_hoveredObject = nullptr;

    deselectObjectById(objectId);
}

void DocumentViewport::persistOcrSidecar(Page* container, int pageIndex,
                                         Document::TileCoord tileCoord)
{
    if (!m_document || !container)
        return;

    if (m_document->isEdgeless()) {
        m_document->markTileDirty(tileCoord);
        m_document->saveTileOcr(tileCoord);
    } else {
        if (pageIndex >= 0)
            m_document->markPageDirty(pageIndex);
        m_document->savePageOcr(container->uuid, container);
    }
    invalidateOcrBlockCache(pageIndex);
}

void DocumentViewport::applyOcrConversion(const UndoAction& action)
{
    if (!m_document)
        return;

    // The container may have been evicted since the action was recorded, so
    // reload it the way the other object undo paths do.
    Page* container = m_document->isEdgeless()
        ? m_document->getOrCreateTile(action.objectTileCoord.first,
                                      action.objectTileCoord.second)
        : m_document->page(action.objectPageIndex);
    if (!container)
        return;

    const QString ocrId =
        action.ocrSourceObjectData.value(QStringLiteral("id")).toString();

    for (const auto& strokeId : action.ocrSuppressedStrokeIdsAdded)
        container->suppressedStrokeIds.insert(strokeId);
    if (!action.ocrDismissedBlockKeyAdded.isEmpty()) {
        container->dismissedOcrBlockKeys.insert(
            action.ocrDismissedBlockKeyAdded);
    }

    for (int i = container->ocrTextBlocks.size() - 1; i >= 0; --i) {
        if (container->ocrTextBlocks[i].id == ocrId) {
            container->ocrTextBlocks.removeAt(i);
            break;
        }
    }

    if (!ocrId.isEmpty()) {
        forgetObject(ocrId);
        container->removeObject(ocrId);
    }

    auto textBox = InsertedObject::fromJson(action.objectData);
    if (textBox) {
        m_document->updateMaxObjectExtent(textBox.get());
        container->addObject(std::move(textBox));
    }

    m_document->recalculateMaxObjectExtent();
    persistOcrSidecar(container, action.objectPageIndex,
                      action.objectTileCoord);
}

void DocumentViewport::revertOcrConversion(const UndoAction& action)
{
    if (!m_document)
        return;

    Page* container = m_document->isEdgeless()
        ? m_document->getOrCreateTile(action.objectTileCoord.first,
                                      action.objectTileCoord.second)
        : m_document->page(action.objectPageIndex);
    if (!container)
        return;

    forgetObject(action.objectId);
    container->removeObject(action.objectId);

    // Only the ids this conversion added: a stroke suppressed by an earlier
    // OCR deletion must stay suppressed.
    for (const auto& strokeId : action.ocrSuppressedStrokeIdsAdded)
        container->suppressedStrokeIds.remove(strokeId);
    if (!action.ocrDismissedBlockKeyAdded.isEmpty()) {
        container->dismissedOcrBlockKeys.remove(
            action.ocrDismissedBlockKeyAdded);
    }

    if (action.ocrSourceBlockValid) {
        const int index = qBound(0, action.ocrSourceBlockIndex,
                                 container->ocrTextBlocks.size());
        container->ocrTextBlocks.insert(
            index, OcrTextBlock::fromJson(action.ocrSourceBlock));
    }

    auto ocrObject = InsertedObject::fromJson(action.ocrSourceObjectData);
    if (auto* restored = dynamic_cast<OcrTextObject*>(ocrObject.get())) {
        restored->showConfidence = action.ocrSourceObjectData
            .value(QStringLiteral("uiShowConfidence")).toBool(false);
        restored->ocrSnapEnabled = action.ocrSourceObjectData
            .value(QStringLiteral("uiSnapEnabled")).toBool(false);
        restored->ocrCjkGridMode = action.ocrSourceObjectData
            .value(QStringLiteral("uiCjkGridMode")).toBool(false);
        restored->ocrGridSpacing = action.ocrSourceObjectData
            .value(QStringLiteral("uiGridSpacing")).toInt(32);
    }
    if (ocrObject) {
        m_document->updateMaxObjectExtent(ocrObject.get());
        container->addObject(std::move(ocrObject));
    }

    m_document->recalculateMaxObjectExtent();
    persistOcrSidecar(container, action.objectPageIndex,
                      action.objectTileCoord);
}

bool DocumentViewport::convertOcrTextToTextBox(OcrTextObject* ocr,
                                               bool startEditing)
{
    if (!ocr || !m_document)
        return false;

    int pageIndex = -1;
    Document::TileCoord tileCoord = {0, 0};
    Page* container = locateObjectContainer(ocr->id, pageIndex, tileCoord);
    if (!container)
        return false;

    closeTextBoxFormatPopups(true);
    finishTextBoxFormatInteraction(true);
    if (m_inlineEditSession.active)
        commitInlineTextEdit();

    // Build the replacement first: a paged conversion whose reflowed height
    // does not fit must leave the OCR block and its sidecar untouched.
    TextBoxObject textBox;
    textBox.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    textBox.position = ocr->position;
    textBox.rotation = ocr->rotation;
    textBox.setLayerAffinity(ocr->getLayerAffinity());
    // Conversion replaces the block in place, so it keeps the stacking the user
    // already sees. Promoting it to the top would reorder it against unrelated
    // neighbours on every convert.
    textBox.zOrder = ocr->zOrder;
    textBox.visible = true;
    textBox.text = ocr->text;
    textBox.fontFamily = ocr->fontFamily;
    textBox.fontColor = ocr->fontColor;
    textBox.backgroundColor = ocr->backgroundColor;
    textBox.alignment = ocr->alignment;
    textBox.showBorder = ocr->showBorder;
    textBox.fontSize = ocr->estimateBaseFontSize();
    textBox.textLayoutVersion = TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;

    qreal width = qMax(ocr->size.width(), TextBoxObject::MINIMUM_WIDTH);
    if (!m_document->isEdgeless() && pageIndex >= 0) {
        const qreal pageWidth =
            qMax<qreal>(1.0, m_document->pageSizeAt(pageIndex).width());
        width = qMin(width, pageWidth);
    }
    textBox.size = QSizeF(width, 1.0);
    textBox.reflowToWidth(width);

    const QRectF ocrBounds = objectBoundsInViewport(ocr);
    if (!m_document->isEdgeless() && pageIndex >= 0) {
        const QSizeF pageSize = m_document->pageSizeAt(pageIndex);
        textBox.position = clampObjectPositionToPage(
            pageIndex, textBox.position, textBox.size);
        const QRectF bounds(textBox.position, textBox.size);
        if (bounds.bottom() > pageSize.height() + 0.01
            || bounds.right() > pageSize.width() + 0.01) {
            showObjectGeometryFeedback(
                tr("Not enough room on this page to convert this text"),
                ocrBounds);
            return false;
        }
    }

    UndoAction action;
    action.type = UndoAction::OcrConvertToTextBox;
    action.objectPageIndex = pageIndex;
    action.objectTileCoord = tileCoord;
    action.objectId = textBox.id;
    action.objectData = textBox.toJson();
    action.ocrSourceObjectData = ocr->toJson();
    // Display-only flags are driven by the OCR toolbar and are deliberately
    // absent from the persisted OCR schema, so carry them in the snapshot.
    action.ocrSourceObjectData[QStringLiteral("uiShowConfidence")] =
        ocr->showConfidence;
    action.ocrSourceObjectData[QStringLiteral("uiSnapEnabled")] =
        ocr->ocrSnapEnabled;
    action.ocrSourceObjectData[QStringLiteral("uiCjkGridMode")] =
        ocr->ocrCjkGridMode;
    action.ocrSourceObjectData[QStringLiteral("uiGridSpacing")] =
        ocr->ocrGridSpacing;

    for (int i = 0; i < container->ocrTextBlocks.size(); ++i) {
        if (container->ocrTextBlocks[i].id == ocr->id) {
            action.ocrSourceBlock = container->ocrTextBlocks[i].toJson();
            action.ocrSourceBlockValid = true;
            action.ocrSourceBlockIndex = i;
            break;
        }
    }
    for (const auto& strokeId : ocr->sourceStrokeIds) {
        if (!container->suppressedStrokeIds.contains(strokeId))
            action.ocrSuppressedStrokeIdsAdded.append(strokeId);
    }

    // Without stroke ids there is nothing to suppress, so the block is recorded
    // by geometry fingerprint instead; otherwise a scan already in flight would
    // hand the block straight back.
    if (ocr->sourceStrokeIds.isEmpty() && action.ocrSourceBlockValid) {
        const QString key = ocrBlockDismissalKey(
            OcrTextBlock::fromJson(action.ocrSourceBlock));
        if (!container->dismissedOcrBlockKeys.contains(key))
            action.ocrDismissedBlockKeyAdded = key;
    }

    applyOcrConversion(action);
    pushUndoAction(action);

    InsertedObject* created = container->objectById(action.objectId);
    deselectAllObjects();
    if (created)
        selectObject(created, false);

    if (!m_document->isEdgeless() && pageIndex >= 0) {
        m_pendingThumbnailPages.insert(pageIndex);
        emit pageModified(pageIndex);
    }
    emit documentModified();
    emit textBoxLayoutCommitted();
    update();

    if (startEditing && created)
        startInlineTextEdit(static_cast<TextBoxObject*>(created), false);
    return true;
}

void DocumentViewport::copySelectedObjects()
{
    // Phase O2.6.2: Copy selected objects to internal clipboard
    if (m_selectedObjects.isEmpty()) {
        return;
    }
    
    // Built locally so a selection holding nothing copyable can leave the
    // existing clipboard alone rather than silently emptying it.
    QList<QJsonObject> copied;
    QMap<QString, ClipboardImageAsset> copiedAssets;
    
    // Serialize each selected object to JSON
    QImage loneImage;   // set when the selection is exactly one image object
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        if (obj->type() == QStringLiteral("ocr_text")) continue;
        // A link object is not meaningful at a second location: its slots point
        // at places, and a duplicated markdown note would be one file under two
        // annotations. Its copyable content is its text, which Copy reaches
        // through copyAnnotationText() instead.
        if (obj->type() == QStringLiteral("link")) continue;
        
        copied.append(obj->toJson());
        
        // Cache image assets for cross-document paste
        if (auto* img = dynamic_cast<ImageObject*>(obj)) {
            if (m_selectedObjects.size() == 1) {
                loneImage = img->pixmap().toImage();
            }
            if (img->isLoaded() && !img->imagePath.isEmpty()) {
                ClipboardImageAsset asset;
                asset.pixmap = img->pixmap();
                asset.encodedData = img->encodedAssetData();
                asset.format = img->assetFormat();
                constexpr qint64 MAX_CLIPBOARD_SOURCE_BYTES =
                    64LL * 1024 * 1024;
                if (asset.encodedData.isEmpty() && m_document
                    && !m_document->bundlePath().isEmpty()) {
                    QFile source(img->fullPath(m_document->bundlePath()));
                    if (source.size() <= MAX_CLIPBOARD_SOURCE_BYTES
                        && source.open(QIODevice::ReadOnly)) {
                        asset.encodedData = source.readAll();
                    }
                }
                copiedAssets[img->imagePath] = std::move(asset);
            }
        }
    }
    
    if (copied.isEmpty()) {
        // Nothing was copyable, so whatever was on the clipboard is still the
        // most recent thing the user actually copied. A selection of only links
        // or only recognized text lands here, and so does the plain-text step
        // below, since a text box would have been copied above.
        return;
    }
    
    s_objectClipboard = std::move(copied);
    s_objectClipboardAssets = std::move(copiedAssets);

    // ===== System clipboard update (universal-paste arbitration) =====
    //
    // Order matters. The system clipboard is written FIRST, the internal
    // stamp LAST, so an in-app paste resolves to the internal clipboard:
    //
    // - Lone image: only the system clipboard receives the image. The
    //   internal object clipboard is deliberately left empty so Ctrl-V
    //   pastes the picture (into this note or any other app) instead of a
    //   duplicating object.
    // - Text boxes: the text lands on the system clipboard (cross-app),
    //   while the objects go to the internal clipboard - the newer stamp
    //   makes an in-app paste reconstruct the editable objects, and the
    //   text is what other applications see.
    // - Mixed or other objects: objects internally, text on the system
    //   clipboard (same as the text-box case above).
    //
    // The echo guard is only needed for the text/object cases where one
    // user action writes both clipboards; a lone image write is a genuine
    // system-clipboard event and stamps normally through dataChanged.
    QClipboard* clipboard = QGuiApplication::clipboard();

    QString plainText;
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        auto* textBox = dynamic_cast<TextBoxObject*>(obj);
        if (textBox && !textBox->text.isEmpty()) {
            if (!plainText.isEmpty()) plainText += QLatin1Char('\n');
            plainText += textBox->text;
        }
    }

    const bool imageOnly = s_objectClipboard.size() == 1 && !loneImage.isNull();

    if (imageOnly) {
        // Drop the object-copy echo guard: this system write is the real
        // copy, not a side effect of an internal one.
        s_internalCopyEchoGuardUntil = 0;
        clipboard->setImage(loneImage);
        // The lone image must not be pasteable as an object, and supersedes
        // any previously copied strokes.
        s_objectClipboard.clear();
        s_objectClipboardAssets.clear();
        s_clipboard.clear();
        emit strokeClipboardChanged(false);
        s_internalClipboardStamp = 0;
        // The system write above bumps the stamp asynchronously via
        // dataChanged; stamp synchronously so an immediate Ctrl-V in THIS
        // process already sees the new system stamp.
        s_systemClipboardStamp = QDateTime::currentMSecsSinceEpoch();
    } else {
        // Text/objects: the system clipboard receives the text FIRST, then
        // the internal clipboard is written. The internal stamp is artificially
        // advanced past the system write (+1s) so the arbitration is decisive
        // even though the dataChanged for the text lands inside the echo
        // guard and never stamps the system side.
        if (!plainText.isEmpty()) {
            clipboard->setText(plainText);
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        s_internalClipboardStamp = now + 1000;
        s_internalCopyEchoGuardUntil = now + 1000;
        s_internalCopyEchoText = plainText;
        // Strokes and objects share one internal stamp; a fresh object copy
        // supersedes any previously copied strokes (and vice versa).
        s_clipboard.clear();
        emit strokeClipboardChanged(false);
    }

#ifdef SPEEDYNOTE_DEBUG
    qDebug() << "copySelectedObjects: Copied" << s_objectClipboard.size() << "objects to internal clipboard";
#endif

    // Notify that object clipboard has content (for action bar paste button)
    emit objectClipboardChanged(!s_objectClipboard.isEmpty());
}

void DocumentViewport::pasteObjects()
{
    // Phase O2.6.3: Paste objects from internal clipboard
    if (!m_document || s_objectClipboard.isEmpty()) {
        return;
    }
    
    // Select mode so the follow-up empty-space tap dismisses the pasted
    // objects instead of inserting new ones.
    setObjectActionMode(ObjectActionMode::Select);
    
    // Clear current selection - we'll select the pasted objects
    deselectAllObjects();
    
    // Track newly pasted objects for selection
    QList<InsertedObject*> pastedObjects;
    // Phase M.9: containers touched by this paste, for per-container
    // outline cache refresh below.
    std::set<Document::TileCoord> touchedTiles;
    std::set<int>                 touchedPages;
    
    // Calculate paste position based on mouse cursor
    QPoint cursorViewport = mapFromGlobal(QCursor::pos());
    bool useCursorPosition = false;
    QPointF pastePagePos;
    
    if (rect().contains(cursorViewport)) {
        // Cursor is within the viewport - use its position
        if (m_document->isEdgeless()) {
            // Edgeless: convert to document coordinates
            pastePagePos = viewportToDocument(cursorViewport);
            useCursorPosition = true;
        } else {
            // Paged: convert to page-local coordinates using PageHit
            PageHit hit = viewportToPage(QPointF(cursorViewport));
            if (hit.valid() && hit.pageIndex == m_currentPageIndex) {
                // Containment is applied per object below, once each one's
                // size is known - clamping the bare cursor point here would
                // still let a large object overhang the page.
                pastePagePos = hit.pagePoint;
                useCursorPosition = true;
            }
        }
    }
    
    // Fallback: paste at top-left with offset
    constexpr qreal PASTE_OFFSET = 20.0;
    if (!useCursorPosition) {
        pastePagePos = QPointF(PASTE_OFFSET, PASTE_OFFSET);
    }
    
    for (const QJsonObject& jsonObj : s_objectClipboard) {
        // Deserialize object
        std::unique_ptr<InsertedObject> obj = InsertedObject::fromJson(jsonObj);
        if (!obj) {
            qWarning() << "pasteObjects: Failed to deserialize object from clipboard";
            continue;
        }
        
        // Assign new UUID (critical for uniqueness)
        obj->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        
        // Set position to paste location (cursor or fallback)
        obj->position = pastePagePos;
        
        // Phase O2.C: Load any external assets (type-agnostic)
        bool assetLoaded = false;
        if (!m_document->bundlePath().isEmpty()) {
            assetLoaded = obj->loadAssets(m_document->bundlePath());
        }
        
        // Cross-document fallback: use cached pixmap from clipboard
        if (!assetLoaded) {
            if (auto* img = dynamic_cast<ImageObject*>(obj.get())) {
                auto it = s_objectClipboardAssets.find(img->imagePath);
                if (it != s_objectClipboardAssets.end()) {
                    if (!it->encodedData.isEmpty()) {
                        QImage source;
                        source.loadFromData(it->encodedData);
                        if (!source.isNull()) {
                            img->setSourceImage(source, it->encodedData, it->format);
                        } else {
                            img->setPixmap(it->pixmap);
                        }
                    } else {
                        img->setPixmap(it->pixmap);
                    }
                }
            }
        }
        
        // Store raw pointer BEFORE std::move
        InsertedObject* rawPtr = obj.get();
        
        // Add to appropriate page/tile
        // Track tile coord for undo (edgeless mode)
        Document::TileCoord insertedTileCoord = {0, 0};
        
        if (m_document->isEdgeless()) {
            // Calculate which tile the object belongs to based on its position
            auto coord = m_document->tileCoordForPoint(obj->position);
            Page* targetTile = m_document->getOrCreateTile(coord.first, coord.second);
            if (!targetTile) {
                qWarning() << "pasteObjects: Failed to get/create tile";
                continue;
            }
            
            // Set zOrder so pasted object appears on top of existing objects with same affinity
            int affinity = obj->getLayerAffinity();
            obj->zOrder = getNextZOrderForAffinity(targetTile, affinity);
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "pasteObjects: assigned zOrder =" << obj->zOrder << "for affinity =" << affinity;
            #endif
            
            // Convert to tile-local coordinates
            obj->position = obj->position - QPointF(
                coord.first * Document::EDGELESS_TILE_SIZE,
                coord.second * Document::EDGELESS_TILE_SIZE
            );
            
            targetTile->addObject(std::move(obj));
            m_document->markTileDirty(coord);
            insertedTileCoord = coord;
            touchedTiles.insert(coord);
        } else {
            // Paged mode: add to current page
            Page* targetPage = m_document->page(m_currentPageIndex);
            if (!targetPage) {
                qWarning() << "pasteObjects: No page at index" << m_currentPageIndex;
                continue;
            }
            
            // Set zOrder so pasted object appears on top of existing objects with same affinity
            int affinity = obj->getLayerAffinity();
            obj->zOrder = getNextZOrderForAffinity(targetPage, affinity);
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "pasteObjects: assigned zOrder =" << obj->zOrder << "for affinity =" << affinity;
            #endif
            
            // Objects copied from a larger page (or another document) can be
            // too big for this one, so fit before clamping.
            obj->size = ObjectConstraints::shrinkToFit(obj->size, targetPage->size);
            obj->position = clampObjectPositionToPage(m_currentPageIndex, obj->position, obj->size);
            
            targetPage->addObject(std::move(obj));
            m_document->markPageDirty(m_currentPageIndex);
            touchedPages.insert(m_currentPageIndex);
        }
        
        // Update max object extent
        m_document->updateMaxObjectExtent(rawPtr);
        
        // Create undo entry for this pasted object
        pushObjectInsertUndo(rawPtr, m_currentPageIndex, insertedTileCoord);

        // Preserve the responsive insertion path for cross-document images.
        // Other asset-bearing object types retain their existing synchronous
        // persistence contract.
        if (!m_document->bundlePath().isEmpty()) {
            if (auto* image = dynamic_cast<ImageObject*>(rawPtr)) {
                const QImage source = image->encodedAssetData().isEmpty()
                    ? image->pixmap().toImage() : QImage();
                if (!image->assetPersisted()
                    && !m_document->enqueueImageAssetWrite(image, source)) {
                    qWarning() << "pasteObjects: Background image write was not queued";
                }
            } else {
                rawPtr->saveAssets(m_document->bundlePath());
            }
        }
        
        // Track for selection
        pastedObjects.append(rawPtr);
    }
    
    // Select all pasted objects
    for (InsertedObject* obj : pastedObjects) {
        selectObject(obj, true);  // addToSelection = true
    }
    
    if (!pastedObjects.isEmpty()) {
        emit documentModified();
        // Phase M.9: refresh outline cache for each touched container.
        for (const auto& c : touchedTiles) m_document->refreshLinkOutlineFor(c);
        for (int p : touchedPages) m_document->refreshLinkOutlineFor(p);
        emit linkObjectListMayHaveChanged();  // M.7.3: Refresh sidebar

        // documentModified alone is not enough: the thumbnail refresh it drives
        // is skipped while the pasted objects are still selected, and the search
        // cache only listens for a layout commit. Pasted text would otherwise
        // stay unsearchable until something else committed.
        for (int p : touchedPages) {
            m_pendingThumbnailPages.insert(p);
            emit pageModified(p);
        }
        emit textBoxLayoutCommitted();
    }
    
    update();
    
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "pasteObjects: Pasted" << pastedObjects.size() << "objects from internal clipboard";
    #endif
}

// ===== LinkObject Creation (Phase C.3.2 & C.4.5) =====

// The badge is a 24x24 icon in the margin, so it cannot carry the mark's own
// 50%-alpha tint and stay legible on a white page. Both the creation path and
// the post-hoc recolour derive it through badgeTintForHighlight() in
// ViewportObjectHelpers.h so the two cannot drift apart.

HighlightRegion::SourceRange
DocumentViewport::buildHighlightSourceRange(int pageIndex) const
{
    HighlightRegion::SourceRange range;
    range.source = static_cast<HighlightRegion::Source>(m_textSelection.source);
    range.startBoxIndex = m_textSelection.startBoxIndex;
    range.startCharIndex = m_textSelection.startCharIndex;
    range.endBoxIndex = m_textSelection.endBoxIndex;
    range.endCharIndex = m_textSelection.endCharIndex;

    // Paged only: the page is identified by UUID, never by index, so the range
    // survives page reordering. Edgeless addresses its OCR cache by tile and
    // has no page UUID to record.
    if (m_document && !m_document->isEdgeless()) {
        if (const Page* page = m_document->page(pageIndex)) {
            range.pageUuid = page->uuid;
        }
    }
    return range;
}

LinkObject* DocumentViewport::createLinkObjectForHighlight(
    int pageIndex, const QVector<QRectF>& regionRects)
{
    if (!m_document || regionRects.isEmpty()) {
        return nullptr;
    }

    const bool edgeless = m_document->isEdgeless();

    auto linkObj = std::make_unique<LinkObject>();
    // Auto-derived from the selection, so descriptionUserEdited stays false and
    // the annotation counts as "nothing worth opening" until the user acts.
    linkObj->description = m_textSelection.selectedText;

    linkObj->iconColor = badgeTintForHighlight(m_highlighterColor);

    linkObj->region.style =
        static_cast<HighlightRegion::Style>(m_autoHighlightStyle);
    linkObj->region.color = m_highlighterColor;
    linkObj->region.sourceRange = buildHighlightSourceRange(pageIndex);

    if (edgeless) {
        // Positions are stored tile-local, so rebase the document-space rects
        // onto the tile that owns the region's top-left corner. The region may
        // extend past that tile; objects render unclipped and both the render
        // and hit-test paths widen their tile query by maxObjectExtent(), which
        // the updateMaxObjectExtent() call below keeps current.
        QRectF bounds;
        for (const QRectF& r : regionRects) {
            bounds = bounds.isNull() ? r : bounds.united(r);
        }

        auto coord = m_document->tileCoordForPoint(bounds.topLeft());
        Page* targetTile = m_document->getOrCreateTile(coord.first, coord.second);
        if (!targetTile) {
            return nullptr;
        }

        const QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                                 coord.second * Document::EDGELESS_TILE_SIZE);
        QVector<QRectF> tileRects;
        tileRects.reserve(regionRects.size());
        for (const QRectF& r : regionRects) {
            tileRects.append(r.translated(-tileOrigin));
        }
        linkObj->setRegionFromPageRects(tileRects);

        int activeLayer = m_edgelessActiveLayerIndex;
        int defaultAffinity = activeLayer - 1;
        linkObj->setLayerAffinity(defaultAffinity);
        linkObj->zOrder = getNextZOrderForAffinity(targetTile, defaultAffinity);

        LinkObject* rawPtr = linkObj.get();
        targetTile->addObject(std::move(linkObj));
        m_document->markTileDirty(coord);
        m_document->updateMaxObjectExtent(rawPtr);

        pushObjectInsertUndo(rawPtr, pageIndex, coord);

        // Surface the annotation's controls straight away, without making the
        // user switch to ObjectSelect and hunt for a badge.
        selectObject(rawPtr, false);

#ifdef QT_DEBUG
        qDebug() << "Created highlight annotation on edgeless tile"
                 << coord.first << coord.second
                 << "rects:" << rawPtr->region.rects.size()
                 << "description:" << rawPtr->description.left(30);
#endif
        return rawPtr;
    }

    // ---------- Paged path ----------
    Page* page = m_document->page(pageIndex);
    if (!page) {
        return nullptr;
    }

    // Deliberately NOT clamped to the page. ObjectConstraints::clampAxis()
    // centres anything wider than the page and otherwise shifts it inward,
    // either of which would drag the mark off the text it annotates. The rects
    // come from text inside the page, so only the badge overhangs, and
    // objectAtPoint()'s neighbour-page sweep already reaches overhanging
    // objects.
    linkObj->setRegionFromPageRects(regionRects);

    int activeLayer = page->activeLayerIndex;
    int defaultAffinity = activeLayer - 1;
    linkObj->setLayerAffinity(defaultAffinity);
    linkObj->zOrder = getNextZOrderForAffinity(page, defaultAffinity);

    LinkObject* rawPtr = linkObj.get();
    page->addObject(std::move(linkObj));
    m_document->markPageDirty(pageIndex);
    m_document->updateMaxObjectExtent(rawPtr);

    pushObjectInsertUndo(rawPtr, pageIndex, {});

    // SB2: keep the outline cache current and notify listeners (scroll bar +
    // notes sidebar). A brand-new highlight has no filled slot and no
    // user-written description, so the marker filter drops it until it does.
    m_document->refreshLinkOutlineFor(pageIndex);
    emit linkObjectListMayHaveChanged();

    // Surface the annotation's controls straight away, without making the user
    // switch to ObjectSelect and hunt for a badge.
    selectObject(rawPtr, false);

#ifdef QT_DEBUG
    qDebug() << "Created highlight annotation on page" << pageIndex
             << "rects:" << rawPtr->region.rects.size()
             << "description:" << rawPtr->description.left(30);
#endif
    return rawPtr;
}

void DocumentViewport::createLinkObjectAtPosition(int pageIndex, const QPointF& pagePos, const QPointF& viewportPos)
{
    // Phase C.4.5: Create empty LinkObject at specified position
    if (!m_document) return;
    
    auto linkObj = std::make_unique<LinkObject>();
    linkObj->position = pagePos;
    linkObj->description = QString();  // Empty for manual creation
    
    // Store raw pointer BEFORE std::move
    LinkObject* rawPtr = linkObj.get();
    
    // Track tile coord for undo (edgeless mode)
    Document::TileCoord insertedTileCoord = {0, 0};
    
    if (m_document->isEdgeless()) {
        // Edgeless mode: pagePos is already tile-local from handlePointerPress_ObjectSelect
        // BUG FIX: Use viewportPos from the input event to determine tile coordinate.
        // Previously used QCursor::pos() which gives wrong results for tablet/stylus input
        // (cursor position can differ from tablet event position, causing objects to be
        // placed on the wrong tile - typically 1 tile to the right on leftmost tiles).
        QPointF docPos = viewportToDocument(viewportPos);
        auto coord = m_document->tileCoordForPoint(docPos);
        
        Page* targetTile = m_document->getOrCreateTile(coord.first, coord.second);
        if (!targetTile) {
            qWarning() << "createLinkObjectAtPosition: Failed to get/create tile";
            return;
        }
        
        // Default affinity based on active layer
        int activeLayer = m_edgelessActiveLayerIndex;
        int defaultAffinity = activeLayer - 1;
        linkObj->setLayerAffinity(defaultAffinity);
        
        // Set zOrder so new object appears on top of existing objects with same affinity
        linkObj->zOrder = getNextZOrderForAffinity(targetTile, defaultAffinity);
        
        targetTile->addObject(std::move(linkObj));
        m_document->markTileDirty(coord);
        insertedTileCoord = coord;
    } else {
        // Paged mode
        Page* page = m_document->page(pageIndex);
        if (!page) {
            qWarning() << "createLinkObjectAtPosition: No page at index" << pageIndex;
            return;
        }
        
        // Default affinity based on active layer
        int activeLayer = page->activeLayerIndex;
        int defaultAffinity = activeLayer - 1;
        linkObj->setLayerAffinity(defaultAffinity);
        
        // Set zOrder so new object appears on top of existing objects with same affinity
        linkObj->zOrder = getNextZOrderForAffinity(page, defaultAffinity);
        
        // A click near the right/bottom edge would otherwise leave part of the
        // 24pt icon hanging off the page
        linkObj->position = clampObjectPositionToPage(pageIndex, linkObj->position, linkObj->size);
        
        page->addObject(std::move(linkObj));
        m_document->markPageDirty(pageIndex);
    }
    
    // Push undo action
    pushObjectInsertUndo(rawPtr, pageIndex, insertedTileCoord);
    
    // Select the new object
    deselectAllObjects();
    selectObject(rawPtr, false);
    
    emit documentModified();
    // SB2: a brand-new LinkObject adds a scroll-bar marker. Refresh the outline
    // cache for the owning container and notify listeners (scroll bar + notes).
    markLinkContainerDirtyAndRefreshOutline(rawPtr);
    emit linkObjectListMayHaveChanged();
    update();
    
#ifdef SPEEDYNOTE_DEBUG
    if (m_document && m_document->isEdgeless()) {
        QPointF docPos = viewportToDocument(viewportPos);
        auto coord = m_document->tileCoordForPoint(docPos);
        QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                           coord.second * Document::EDGELESS_TILE_SIZE);
        qDebug() << "createLinkObjectAtPosition (edgeless): "
                 << "pagePos (stored as position) =" << pagePos
                 << "tile =" << coord.first << "," << coord.second
                 << "docPos from viewportPos =" << docPos
                 << "tileOrigin =" << tileOrigin;
    } else {
    qDebug() << "createLinkObjectAtPosition: Created LinkObject at" << pagePos;
    }
#endif
}

// ===== Phase 2C: Text Box Creation =====

bool DocumentViewport::hasActiveInlineTextEdit() const
{
    return m_inlineEditSession.active;
}

bool DocumentViewport::inlineEditTargetContains(
    const QPointF& viewportPos) const
{
    if (!m_inlineEditSession.active || !m_inlineTextBoxEditor)
        return false;
    if (m_inlineTextBoxEditor->isVisible()
        && m_inlineTextBoxEditor->geometry().contains(
               viewportPos.toPoint())) {
        return true;
    }
    TextBoxObject* textBox = resolveInlineTextBox();
    return textBox
        && objectBoundsInViewport(textBox).contains(viewportPos);
}

bool DocumentViewport::inlineTextEditorHasFocus() const
{
    return m_inlineTextBoxEditor && m_inlineEditSession.active
        && (m_inlineTextBoxEditor->hasFocus()
            || m_inlineTextBoxEditor->isAncestorOf(
                QApplication::focusWidget()));
}

bool DocumentViewport::textBoxFormatBarHasFocus() const
{
    return m_textBoxFormatBar && m_textBoxFormatBar->controlHasFocus();
}

TextBoxObject* DocumentViewport::selectedTextBoxForFormatting() const
{
    if (!m_document || m_selectedObjects.size() != 1)
        return nullptr;
    InsertedObject* selected = m_selectedObjects.first();
    if (!selected || selected->type() != QLatin1String("textbox"))
        return nullptr;
    auto* textBox = static_cast<TextBoxObject*>(selected);
    int pageIndex = -1;
    Document::TileCoord tileCoord = {0, 0};
    return locateTextBoxObject(textBox, pageIndex, tileCoord)
        ? textBox : nullptr;
}

bool DocumentViewport::locateTextBoxObject(
    TextBoxObject* textBox, int& pageIndex,
    Document::TileCoord& tileCoord) const
{
    pageIndex = -1;
    tileCoord = {0, 0};
    if (!m_document || !textBox)
        return false;

    if (m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(textBox->id) == textBox) {
                tileCoord = coord;
                return true;
            }
        }
        return false;
    }

    pageIndex = pageIndexForObject(textBox);
    return pageIndex >= 0 && pageIndex < m_document->pageCount();
}

TextBoxObject* DocumentViewport::resolveTextBoxFormatTarget() const
{
    if (!m_textBoxFormatTransaction.active || !m_document
        || m_textBoxFormatTransaction.document != m_document) {
        return nullptr;
    }

    Page* container = nullptr;
    if (m_document->isEdgeless()) {
        const auto coord = m_textBoxFormatTransaction.tileCoord;
        container = m_document->getTile(coord.first, coord.second);
    } else if (m_textBoxFormatTransaction.pageIndex >= 0
               && m_textBoxFormatTransaction.pageIndex
                    < m_document->pageCount()) {
        container = m_document->page(
            m_textBoxFormatTransaction.pageIndex);
    }
    InsertedObject* object = container
        ? container->objectById(m_textBoxFormatTransaction.objectId)
        : nullptr;
    if (!object) {
        // The transaction pins the page/tile it started on, but an edgeless
        // object can relocate mid-preview. Losing the target here would strand
        // the preview mutations with no undo record and no way to roll back,
        // so fall back to an id search across everything loaded.
        object = objectById(m_textBoxFormatTransaction.objectId);
    }
    if (!object || object->type() != QLatin1String("textbox"))
        return nullptr;
    return static_cast<TextBoxObject*>(object);
}

void DocumentViewport::ensureTextBoxFormatBar()
{
    if (m_textBoxFormatBar)
        return;

    m_textBoxFormatBar = new TextBoxFormatBar(this);
    m_textBoxFormatBar->setDarkMode(m_isDarkMode);
    m_textBoxFormatBar->hide();

    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::interactionStarted,
            this, &DocumentViewport::beginTextBoxFormatInteraction);
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::fontSizePreviewRequested,
            this, [this](qreal value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::FontSize, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::fontFamilyPreviewRequested,
            this, [this](const QString& value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::FontFamily, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::alignmentPreviewRequested,
            this, [this](TextAlignment value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::Alignment,
            static_cast<int>(value));
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::fontColorPreviewRequested,
            this, [this](const QColor& value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::FontColor, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::backgroundColorPreviewRequested,
            this, [this](const QColor& value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::BackgroundColor, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::backgroundOpacityPreviewRequested,
            this, [this](int value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::BackgroundOpacity, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::borderPreviewRequested,
            this, [this](bool value) {
        applyTextBoxFormatPreview(
            TextBoxFormatChange::Border, value);
    });
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::interactionFinished,
            this, &DocumentViewport::finishTextBoxFormatInteraction);
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::cancelInlineEditRequested,
            this, &DocumentViewport::cancelInlineTextEdit);
    connect(m_textBoxFormatBar,
            &TextBoxFormatBar::commitInlineEditRequested,
            this, &DocumentViewport::commitInlineTextEdit);
}

void DocumentViewport::ensureInlineTextBoxEditor()
{
    if (m_inlineTextBoxEditor)
        return;
    m_inlineTextBoxEditor = new InlineTextBoxEditor(this);
    connect(m_inlineTextBoxEditor,
            &InlineTextBoxEditor::sourceChanged,
            this, &DocumentViewport::handleInlineTextSourceChanged);
    connect(m_inlineTextBoxEditor,
            &InlineTextBoxEditor::commitRequested,
            this, &DocumentViewport::commitInlineTextEdit);
    connect(m_inlineTextBoxEditor,
            &InlineTextBoxEditor::cancelRequested,
            this, &DocumentViewport::cancelInlineTextEdit);
}

void DocumentViewport::syncLaserOverlayConfig()
{
    if (!m_laserOverlay)
        return;
    // Re-read the app-wide static config every time. The control panel calls
    // setLaserConfig() at runtime (e.g. toggling "Clear previous trail when a
    // new stroke starts"), and the overlay must not keep a stale copy.
    LaserOverlay::Config cfg;
    cfg.mode = s_laserConfig.mode == 1
        ? LaserOverlay::Mode::Dot : LaserOverlay::Mode::Trail;
    cfg.color = LaserOverlay::colorForIndex(s_laserConfig.colorIndex);
    cfg.width = LaserOverlay::clampWidth(s_laserConfig.width);
    cfg.fadeMs = LaserOverlay::normalizeFadeMs(s_laserConfig.fadeSeconds);
    cfg.clearOnNextStroke = s_laserConfig.clearOnNextStroke;
    m_laserOverlay->setConfig(cfg);
}

void DocumentViewport::ensureLaserOverlay()
{
    if (m_laserOverlay)
        return;
    m_laserOverlay = new LaserOverlay(this);
    m_laserOverlay->setGeometry(rect());
    m_laserOverlay->raise();
    syncLaserOverlayConfig();
    // Beam data lives in the overlay but is painted by THIS viewport's painter
    // (see paintEvent). Any beam change asks the viewport to repaint only the
    // area the old and new beams cover (prev -> new), so the cached base frame
    // is blitted and the document is not re-rendered per laser sample.
    connect(m_laserOverlay, &LaserOverlay::repaintNeeded,
            this, [this]() {
        QRect now;
        if (m_laserOverlay && m_laserOverlay->hasBeams()) {
            now = m_laserOverlay->beamsBoundingRect()
                      .toAlignedRect().intersected(rect());
        }
        QRect dirty;
        if (now.isEmpty()) dirty = m_laserLastBounds;
        else if (m_laserLastBounds.isEmpty()) dirty = now;
        else dirty = now.united(m_laserLastBounds);
        m_laserLastBounds = now;
        if (dirty.isEmpty()) {
            // No visible beam before or after (e.g. off-screen): nothing to erase.
            if (isZoomWindowVisible() && m_zoomWindowPanel)
                m_zoomWindowPanel->update();
            return;
        }
        dirty = dirty.adjusted(-2, -2, 2, 2).intersected(rect());
        if (dirty.isEmpty()) dirty = rect();
        m_laserOnlyUpdate = true;
        m_laserUpdateRect = dirty;
        update(dirty);
        if (isZoomWindowVisible() && m_zoomWindowPanel)
            m_zoomWindowPanel->update();
    });
}

void DocumentViewport::clearLaserOverlay()
{
    if (m_laserOverlay)
        m_laserOverlay->clearAll();
}

