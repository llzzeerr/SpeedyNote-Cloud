// ============================================================================
// DocumentViewport - painting and page rendering
// ============================================================================
// Phase 1 pure .cpp cut: paintEvent / paintScene and the page/tile rendering
// helpers extracted verbatim from DocumentViewport.cpp.
// ============================================================================

// ============================================================================
// DocumentViewport - Implementation
// ============================================================================
// Part of the new SpeedyNote document architecture (Phase 1.3.1)
// ============================================================================

#include "DocumentViewport.h"
#include "ObjectConstraints.h"      // Page containment for inserted objects
#include "TouchGestureHandler.h"
// Note: ShortcutManager.h no longer needed here - all shortcuts handled by MainWindow
#include "../layers/VectorLayer.h"
#include "../pdf/PdfProvider.h"     // Use abstract interface, not concrete impl
#include "../objects/OcrTextObject.h"  // Phase 1D: OCR text object deletion
#include "../objects/TextBoxObject.h"
#include "../ui/panels/TextBoxFormatBar.h"
#include "../ui/panels/LaserOverlay.h"
#include "../ui/panels/ZoomWindowPanel.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "../gpu/GpuBackgroundItem.h"
#include "../gpu/GpuOverlayWidget.h"
#include <QQuickWidget>
#endif
#ifdef Q_OS_IOS
#include "../ios/IOSTouchTracker.h"
#endif

#include "../../markdown/qmarkdowntextedit.h"

#include <QPainter>
#include <QPaintEvent>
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
#include <QSet>       // For efficient ID lookup in eraseAt
#include <QThread>    // GUI-thread check when caching GPU scene revisions
#include <cstdlib>    // For std::malloc / std::free in the GPU raster pool
#include <cstring>    // For std::memcpy in makeGpuTileWritable
#include <mutex>
#include <QElapsedTimer>  // For double/triple click detection (Phase A)
#include "PageTransferMime.h"

#include <QTextDocument>
#include <QTimer>


void DocumentViewport::paintEvent(QPaintEvent* event)
{
    ++m_paintSerial;
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuInitPending && m_document && !m_document->isEdgeless()) {
        // Deferred GPU warm-up (release default-on builds): the first frames
        // are painted by the CPU path immediately; spin up the Qt Quick canvas
        // only once the viewport has been idle for a while, so opening a
        // notebook never waits for scene-graph initialisation and the warm-up
        // burst never lands while the user is still reading the freshly
        // opened page or any open-time background work is still draining.
        // Every repaint restarts the idle timer; a pointer press brings the
        // canvas up immediately (see handlePointerEvent). The CPU path is
        // fast for reading/scrolling/zooming anyway (on Windows its zoom beats
        // the GPU fallback), so a few seconds of quiet is a good warm-up point.
        if (!m_gpuWarmupTimer) {
            m_gpuWarmupTimer = new QTimer(this);
            m_gpuWarmupTimer->setSingleShot(true);
            m_gpuWarmupTimer->setInterval(3000);
            connect(m_gpuWarmupTimer, &QTimer::timeout, this,
                    [this]() { ensureGpuBackgroundReady(); });
        }
        m_gpuWarmupTimer->start();
    }
    if (m_gpuCanvas && m_gpuOverlay) {
        const bool useGpu = gpuBaseInUse();
        if (!useGpu) {
            m_gpuZoomFallbackActive = false;
            m_gpuScrollFallbackActive = false;
            m_gpuScrollUsedFallback = false;
            m_gpuScrollDrainPending.store(false, std::memory_order_relaxed);
        }
        if (!useGpu && !m_gpuCanvas->isHidden()) {
            m_gpuCanvas->setVisible(false);
            m_gpuOverlay->setVisible(false);
            m_gpuCoverPending.store(false, std::memory_order_relaxed);
            m_gpuHandoffStrokes.clear();
        }
        if (useGpu) {
            ++m_gpuDiagPaintEvents;
            // v62: during a rapid zoom run, skip the per-step GPU tile/scene
            // rebuild. The overlay paints the whole frame from the content
            // snapshot (paintGpuOverlay -> full paintScene); the GPU canvas is
            // left showing its previous frame underneath and is re-synced as
            // soon as the session ends or the user starts drawing (a press
            // ends the snapshot session immediately).
            const bool rapidZoomRun = m_zoomSnapshotActive && s_zoomUsesFullRender
                && !m_zoomGestureActive && !m_gesture.isActive()
                && m_document && !m_document->isEdgeless();
            if (rapidZoomRun) {
                if (!m_gpuZoomFallbackActive) {
                    m_gpuZoomFallbackActive = true;
                    // Seed the previous-frame page set so the first fallback
                    // frame may already build a snapshot for pages on screen.
                    m_lastPaintedPages.clear();
                    for (int pageIdx : visiblePages()) {
                        m_lastPaintedPages.insert(pageIdx);
                    }
                }
                if (m_gpuOverlay->isHidden()) {
                    m_gpuOverlay->setVisible(true);
                }
                // No explicit overlay update: the overlay is a child widget in
                // the same backing store and is auto-painted for this dirty
                // region right after this paintEvent. Asking it to update from
                // inside its parent's paint doubles every frame (diagnostics
                // showed 2 paintEvents + 2 overlay paints per step on both
                // Linux and Windows).
                return;
            }
            m_gpuZoomFallbackActive = false;

            // Expire a stale scroll-active flag when the settle timer has not
            // fired yet (synthetic event pumping in benchmarks never waits out
            // the timer). Same end state as onScrollSettled().
            if (m_scrollActive && m_scrollActivityClock.isValid()
                && m_scrollActivityClock.elapsed() >= SCROLL_SETTLE_MS) {
                onScrollSettled();
            }
            // Drop a pending scroll drain as soon as the render thread has
            // synced the settled scene (or as a safety net after 200 ms), so a
            // synthetic run that never emits frame callbacks cannot pin the
            // overlay on the full-frame paint path forever.
            if (m_gpuScrollDrainPending.load(std::memory_order_relaxed)
                && (m_gpuLastSyncedSignature.load(std::memory_order_relaxed)
                        == m_gpuScrollDrainSignature
                    || !m_gpuScrollDrainClock.isValid()
                    || m_gpuScrollDrainClock.elapsed() > 200)) {
                m_gpuScrollDrainPending.store(false, std::memory_order_relaxed);
            }

            // Pan/scroll single-layer fallback: while the viewport is scrolling
            // (wheel, scrollbar, drag pan or touch pan - every setPanOffset()
            // arms the scroll activity flag until SCROLL_SETTLE_MS of quiet),
            // leave the GPU canvas and its layers untouched and let the overlay
            // paint the complete frame on the CPU. One layer paints backdrop,
            // page border, PDF, ink and overlays together, so nothing leads or
            // lags the rest during the drag. No explicit overlay update here:
            // it is a child in the same backing store and repaints with this
            // dirty region (same rule as the zoom fallback above).
            // Only once the canvas has actually presented a frame: before that
            // (open, layout switch) the GPU path must build and present its
            // first frame; the cover fallback handles that window instead.
            const bool gpuFramePresented = !m_gpuCanvas->isHidden()
                && !m_gpuCoverPending.load(std::memory_order_relaxed);
            const bool scrollFallback = gpuFramePresented && isScrolling()
                && m_document && !m_document->isEdgeless();
            if (scrollFallback) {
                if (!m_gpuScrollFallbackActive) {
                    m_gpuScrollFallbackActive = true;
                    m_gpuScrollUsedFallback = true;
                }
                if (m_gpuOverlay->isHidden()) {
                    m_gpuOverlay->setVisible(true);
                }
                return;
            }
            m_gpuScrollFallbackActive = false;

            syncGpuChildrenGeometry();
            const qreal dpr = gpuPixelRatio();
            const bool tilesActive = gpuTileContentUsable();
            const quint64 signature = computeGpuSceneSignature(dpr);
            bool sceneChanged = m_gpuSceneDirty
                || !m_gpuSceneSignatureValid
                || signature != m_gpuSceneSignature;
            bool layersPatchedInPlace = false;
            if (sceneChanged && !m_gpuSceneDirty && m_gpuFrameLayersValid
                && m_gpuSceneSignatureValid
                && qFuzzyCompare(dpr + 1.0, m_gpuFrameLayersDpr + 1.0)
                && gpuSceneLayersValidAfterTilePatches(dpr)) {
                // Tiles were patched into the cached layers after the last
                // build. Keep the list; only the Quick scene graph has to
                // re-sync the new textures.
                layersPatchedInPlace = true;
                sceneChanged = false;
            }
            // Leaving the scroll fallback normally changes the signature (pan
            // moved, isScrolling flipped), so a sync is requested below. If the
            // user scrolled back to exactly the scene the canvas last drew,
            // there is nothing to re-sync and the overlay can drop the full
            // frame right away.
            if (m_gpuScrollUsedFallback && !sceneChanged && !layersPatchedInPlace) {
                m_gpuScrollUsedFallback = false;
            }
            // Keep the overlay painting the whole frame until the canvas has
            // actually presented a frame built from the freshly synced layers.
            auto armScrollDrainIfNeeded = [&]() {
                if (!m_gpuScrollUsedFallback) {
                    return;
                }
                m_gpuScrollUsedFallback = false;
                m_gpuScrollDrainSignature = signature;
                m_gpuScrollDrainClock.start();
                m_gpuScrollDrainPending.store(true, std::memory_order_relaxed);
            };
            m_gpuContentRenderUsable = tilesActive && m_gpuTileContentActive;
            if (sceneChanged) {
                m_gpuSceneDirty = false;
                // Rebuild backgrounds/tiles once on the GUI thread and cache
                // the list for the scene-graph sync below. The signature also
                // covers page revisions, so this is the only place tiles are
                // rebuilt; overlay-only repaints never touch the scene graph.
                QElapsedTimer sceneTimer;
                sceneTimer.start();
                m_gpuFrameLayers = buildGpuBackgroundLayers(dpr);
                ++m_gpuDiagSceneBuildCalls;
                m_gpuDiagSceneBuildNs += sceneTimer.nsecsElapsed();
                m_gpuFrameLayersSignature = signature;
                m_gpuFrameLayersDpr = dpr;
                m_gpuFrameLayersValid = true;
                m_gpuSceneSignature = signature;
                m_gpuSceneSignatureValid = true;
                noteGpuSceneBuilt(dpr);
                m_gpuContentRenderUsable = tilesActive && m_gpuTileContentActive;
                m_gpuLastContentActive = tilesActive;
                armScrollDrainIfNeeded();
                if (m_gpuItem) {
                    m_gpuItem->update();
                }
                m_gpuCanvas->update();
                // The overlay child repaints itself with this dirty region.
            } else if (layersPatchedInPlace) {
                // Same layer list, new pixels for the patched tile layers:
                // publish the new signature so gpuSceneLayers() serves the
                // cached list and ask Qt Quick to re-sync and repaint.
                m_gpuFrameLayersSignature = signature;
                m_gpuFrameLayersDpr = dpr;
                m_gpuFrameLayersValid = true;
                m_gpuSceneSignature = signature;
                m_gpuSceneSignatureValid = true;
                m_gpuLastContentActive = tilesActive;
                armScrollDrainIfNeeded();
                if (m_gpuItem) {
                    m_gpuItem->update();
                }
                m_gpuCanvas->update();
                // The overlay child repaints itself with this dirty region.
            } else {
                // Live stroke, cursor, selection or other overlay-only change:
                // leave the Qt Quick canvas untouched. The overlay sits in the
                // same widget backing store as this viewport, so the normal
                // recursive repaint of the dirty region already repaints it
                // with paintGpuOverlay(); asking for an extra overlay update
                // here marks the region dirty again and makes every frame
                // ping-pong between this paintEvent and the overlay forever.
            }
            // Show the canvas only after the frame layers exist and the first
            // GPU frame has been requested. Showing it before that presented
            // an empty (dark) surface while the scene graph warmed up, which
            // was the black flash on the first note open.
            if (m_gpuCanvas->isHidden()) {
                QElapsedTimer showTimer;
                showTimer.start();
                m_gpuCanvas->setVisible(true);
                m_gpuOverlay->setVisible(true);
                // Until the canvas renders its first frame it presents an
                // empty (black) surface. The overlay above it paints the same
                // backdrop + cached frame layers while m_gpuCoverPending is
                // set, so the fallback needs no extra widget on top of the
                // stack (an opaque sibling there hid live ink and froze the
                // canvas). The flag is cleared by the first rendered frame in
                // DocumentViewportGpu.cpp; this timer is only a safety net so
                // a scene graph that never renders cannot pin it forever.
                if (!m_gpuCoverPending.exchange(true)) {
                    QTimer::singleShot(500, this, [this]() {
                        if (!m_gpuCoverPending.exchange(false)) {
                            return;
                        }
                        if (m_gpuCanvas) {
                            m_gpuCanvas->update();
                        }
                        if (m_gpuOverlay) {
                            m_gpuOverlay->update();
                        }
                        update();
                    });
                }
                ++m_gpuDiagFirstShowCount;
                m_gpuDiagFirstShowNs += showTimer.nsecsElapsed();
            }
            return;
        }
    }
#endif
    QPainter painter(this);
    paintScene(painter, event->rect(), event->region(), false, true);
}

void DocumentViewport::paintGpuOverlay(QPainter& painter, const QRect& dirtyRect,
                                       const QRegion& dirtyRegion)
{
    if (!gpuBaseInUse()) {
        return;
    }
    ++m_gpuDiagOverlayPaints;
    if (m_gpuZoomFallbackActive || m_gpuScrollFallbackActive
        || m_gpuScrollDrainPending.load(std::memory_order_relaxed)) {
        // v62: rapid zoom run on the GPU path - paint the complete frame
        // (backdrop, paper, scaled content snapshot) into the overlay so the
        // canvas behind it is fully covered and no tile rebuild is needed.
        // Same for the pan/scroll fallback (and its drain window): the overlay
        // is the only layer painting, so every part of the frame moves in
        // lockstep, and the canvas stays hidden underneath until it has
        // presented the re-synced settled scene.
        paintScene(painter, dirtyRect, dirtyRegion, false, true);
        return;
    }
    // First-frame fallback: the canvas is shown so it starts rendering, but it
    // has nothing to present yet. Paint the backdrop and the cached frame
    // layers here, underneath the overlay content, instead of showing the
    // empty canvas. Live ink keeps drawing on top of it every frame.
    if (m_gpuCoverPending.load(std::memory_order_relaxed)) {
        paintGpuCover(painter, dirtyRect);
    }
    // Committed strokes the GPU canvas has not presented yet stay on the
    // overlay: dropping them at pen-up exposed the old canvas frame for one
    // frame (the ink blinked out and back). They are cleared by the canvas
    // paint event that composes a frame synced after the commit.
    paintGpuHandoffStrokes(painter, dirtyRect);
    // paintScene() will skip static strokes/objects when the GPU tiles are
    // available; m_gpuContentRenderUsable is kept up to date by paintEvent()
    // so this pass never has to rebuild/re-walk the tile layer list.
    paintScene(painter, dirtyRect, dirtyRegion, true, true);
}

void DocumentViewport::paintGpuHandoffStrokes(QPainter& painter, const QRect& dirtyRect)
{
    if (m_gpuHandoffStrokes.isEmpty() || !m_document
        || dirtyRect.isEmpty()) {
        return;
    }
    // The overlay-only scene pass below skips committed ink because the GPU
    // tiles carry it. Only while that is true does the overlay own the
    // handoff; otherwise paintScene() already draws the real stroke and this
    // copy would double a translucent marker.
    if (!m_gpuContentRenderUsable) {
        return;
    }
    painter.save();
    painter.setClipRect(dirtyRect);
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (const GpuHandoffStroke& entry : m_gpuHandoffStrokes) {
        if (entry.pageIndex < 0 || entry.pageIndex >= m_document->pageCount()
            || entry.stroke.points.isEmpty()) {
            continue;
        }
        painter.save();
        // Same mapping as renderCurrentStrokeIncremental(): no pixel snap in
        // the GPU path, page-local points transformed to viewport logical px.
        painter.translate(-m_panOffset.x() * m_zoomLevel,
                          -m_panOffset.y() * m_zoomLevel);
        painter.scale(m_zoomLevel, m_zoomLevel);
        painter.translate(pagePosition(entry.pageIndex));
        const int alpha = entry.stroke.color.alpha();
        if (alpha < 255) {
            painter.setOpacity(alpha / 255.0);
        }
        VectorLayer::renderStroke(painter, entry.stroke);
        painter.restore();
    }
    painter.restore();
}

void DocumentViewport::paintScene(QPainter& painter, const QRect& dirtyRect,
                                  const QRegion& dirtyRegion, bool overlayOnly,
                                  bool allowFastPaths)
{
    ++m_paintEventCallCount;
    m_gpuSkipStaticContent = false;
    // Perf instrumentation. Declared before the QPainter on purpose: the
    // painter must be destroyed (and its work flushed) before the sampler's
    // destructor takes the end timestamp. Recording from a destructor also
    // means the early returns in the fast paths below are all measured.
    ViewportPerfMonitor::FrameSampler perfSample(m_perf, dirtyRect, size(),
                                                 devicePixelRatioF());
    // Note: Antialiasing is deferred until after gesture fast paths.
    // Gesture paths only blit cached pixmaps and don't need it.

    // Laser ink is painted with THIS painter, on top of whatever path below
    // draws, so it composites over a freshly rendered PDF/ink frame instead of
    // a separate translucent child widget whose CompositionMode_Clear tore a
    // transparent hole through the parent backing store. The guard runs on
    // every early-return fast path as well as the normal render path.
    struct LaserInkGuard {
        DocumentViewport* self;
        QPainter& painter;
        ~LaserInkGuard() {
            if (!self->m_suppressLaserInk && self->m_laserOverlay
                && self->m_laserOverlay->hasBeams()) {
                self->m_laserOverlay->paintBeams(painter);
            }
        }
    };
    LaserInkGuard laserInkGuard{this, painter};

    // ========== v60 FAST PATH: laser-only repaint from cached base frame ==========
    // A laser sample used to call update() on the whole viewport, forcing a
    // full renderPage() (all strokes/objects/PDF) for every pointer move. The
    // first laser frame captures the document WITHOUT laser ink into
    // m_laserBaseCache; subsequent laser frames only blit that cached frame
    // and let LaserInkGuard paint the beams on top. Any non-laser repaint
    // clears the validity flag below and renders normally.
    const bool laserOnlyFrame = allowFastPaths && s_laserFrameCacheEnabled
        && !m_suppressLaserInk && m_laserOnlyUpdate
        && dirtyRegion.subtracted(QRegion(m_laserUpdateRect)).isEmpty();
    m_laserOnlyUpdate = false;
    if (laserOnlyFrame) {
        const qreal dpr = devicePixelRatioF();
        const QSize expectedPx(qMax(1, qRound(width() * dpr)),
                               qMax(1, qRound(height() * dpr)));
        if (!m_laserBaseCacheValid && m_laserOverlay) {
            m_suppressLaserInk = true;
            QPixmap base = grabOpaqueViewport();
            m_suppressLaserInk = false;
            if (!base.isNull()) {
                m_laserBaseCache = base;
                m_laserBaseCacheValid = true;
            }
        }
        if (m_laserBaseCacheValid && !m_laserBaseCache.isNull()
            && m_laserBaseCache.size() == expectedPx) {
            painter.setClipRegion(dirtyRegion);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawPixmap(QPointF(0.0, 0.0), m_laserBaseCache);
            return;  // LaserInkGuard destructor paints the beams on top
        }
    }
    // Any other paint path invalidates the cached base frame.
    m_laserBaseCacheValid = false;
    // v60: slow paints reflect the current Zoom Box position; remember it so
    // the next box move repaints the right old area.
    m_zoomBoxSyncedRect = isZoomWindowVisible() ? zoomBoxDirtyRect() : QRect();

    // ========== FAST PATH: Viewport Gesture (Zoom or Pan) ==========
    // During viewport gestures, draw transformed cached frame instead of re-rendering.
    // This provides smooth FPS during rapid zoom/pan operations.
    if (allowFastPaths && m_gesture.isActive() && !m_gesture.cachedFrame.isNull()
        && m_gesture.startZoom > 0) {  // Guard against division by zero
        
        // Background is filled per branch below, not here: the pan path only
        // needs the strip its shifted frame leaves exposed, whereas a scaled
        // frame can leave a border of any shape. Nothing pre-clears for us,
        // since WA_OpaquePaintEvent is set.
        
        // Calculate frame size in LOGICAL pixels (not physical)
        // grab() returns a pixmap at device pixel ratio, so we must divide by DPR
        // to get the logical size that matches the widget's coordinate system
        qreal dpr = m_gesture.frameDevicePixelRatio;
        QSizeF logicalSize(m_gesture.cachedFrame.width() / dpr,
                           m_gesture.cachedFrame.height() / dpr);
        
        // Draw based on gesture type
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);  // Speed over quality
        
        if (m_gesture.activeType == ViewportGestureState::Zoom) {
            perfSample.setPath(ViewportPerfMonitor::FramePath::GestureZoom);
            // A scaled frame can expose a border on any side, so clear it all.
            painter.fillRect(rect(), m_backgroundColor);
            // ZOOM + PAN: Scale the cached frame around zoom center, with pan offset
            qreal relativeScale = m_gesture.targetZoom / m_gesture.startZoom;
            QSizeF scaledSize = logicalSize * relativeScale;
            
            // The zoom center should remain fixed in viewport coords
            QPointF center = m_gesture.zoomCenter;
            QPointF scaledOrigin = center - (center * relativeScale);
            
            // Add pan offset from centroid movement (gallery-style 2-finger gesture)
            // Pan is in document coords, convert to viewport pixels at START zoom level
            // Then scale by relativeScale since the cached frame is being scaled
            if (m_gesture.initialCentroidSet) {
                QPointF panDeltaDoc = m_gesture.targetPan - m_gesture.startPan;
                // Convert to viewport pixels: doc coords * zoom = pixels
                // Use startZoom since we're transforming the original cached frame
                // Negate because pan offset increase = viewport content moves opposite
                QPointF panDeltaPixels = panDeltaDoc * m_gesture.startZoom * -1.0;
                // The pan needs to be applied at the scaled size
                scaledOrigin += panDeltaPixels * relativeScale;
            }
            
            painter.drawPixmap(QRectF(scaledOrigin, scaledSize), m_gesture.cachedFrame, 
                              m_gesture.cachedFrame.rect());
        } else if (m_gesture.activeType == ViewportGestureState::Pan) {
            perfSample.setPath(ViewportPerfMonitor::FramePath::GesturePan);
            // PAN: Shift the cached frame by pan delta
            // Pan delta in document coords → convert to viewport pixels
            QPointF panDeltaDoc = m_gesture.targetPan - m_gesture.startPan;
            QPointF panDeltaPixels = panDeltaDoc * m_gesture.startZoom * -1.0;  // Negate: pan offset increase = viewport moves opposite
            
            // Note: no need to snap panDeltaPixels to whole device pixels. With
            // SmoothPixmapTransform off, QRasterPaintEngine already quantises a
            // pure-translate drawPixmap to the device pixel grid - verified by
            // byte-comparing renders at fractional and integral offsets, which
            // come out identical at both DPR 1 and DPR 2.
            
            // Clear only what the shifted frame won't cover.
            fillBackgroundAround(painter, QRectF(panDeltaPixels, logicalSize));
            
            painter.drawPixmap(panDeltaPixels, m_gesture.cachedFrame);
        } else {
            // Defensive: ViewportGestureState::ZoomAndPan is declared but never
            // assigned. If that changes, clear rather than present a stale
            // backing store.
            painter.fillRect(rect(), m_backgroundColor);
        }
        
        // Skip normal rendering during gesture
        return;
    }
    
    // ========== FAST PATH: Selection Transform ==========
    // During selection transform, draw cached background + transformed selection cache.
    // This avoids re-rendering all tiles/pages, providing smooth transform performance.
    if (allowFastPaths && m_isTransformingSelection
        && !m_selectionBackgroundSnapshot.isNull()
        && m_lassoSelection.isValid() && !m_skipSelectionRendering) {
        
        perfSample.setPath(ViewportPerfMonitor::FramePath::SelectionTransform);
        
        // Draw the cached background (viewport without selection)
        qreal dpr = m_backgroundSnapshotDpr;
        QSizeF logicalSize(m_selectionBackgroundSnapshot.width() / dpr,
                           m_selectionBackgroundSnapshot.height() / dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawPixmap(QRectF(QPointF(0, 0), logicalSize), m_selectionBackgroundSnapshot,
                          m_selectionBackgroundSnapshot.rect());
        
        // Render the selection with its current transform (uses P3 cache)
        renderLassoSelection(painter);
        
        // Draw eraser cursor if needed
        drawEraserCursor(painter);
        
        // Skip normal rendering during transform
        return;
    }
    
    // ========== FAST PATH: Object Drag/Resize (Phase O4.1) ==========
    // During object drag/resize, draw cached background + objects at current position.
    // Same optimization pattern as lasso selection transform above.
    if (allowFastPaths && (m_isDraggingObjects || m_isResizingObject)
        && !m_objectDragBackgroundSnapshot.isNull()
        && !m_skipSelectedObjectRendering) {
        
        perfSample.setPath(ViewportPerfMonitor::FramePath::ObjectDrag);
        
        // Draw the cached background (viewport without selected objects)
        qreal dpr = m_objectDragSnapshotDpr;
        QSizeF logicalSize(m_objectDragBackgroundSnapshot.width() / dpr,
                           m_objectDragBackgroundSnapshot.height() / dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawPixmap(QRectF(QPointF(0, 0), logicalSize), m_objectDragBackgroundSnapshot,
                          m_objectDragBackgroundSnapshot.rect());
        
        // Render only the selected objects at their current positions
        renderSelectedObjectsOnly(painter);
        
        // Skip normal rendering during drag/resize
        return;
    }
    
    // Enable antialiasing for normal (non-gesture) rendering.
    // Deferred to here so gesture fast paths above skip the overhead.
    painter.setRenderHint(QPainter::Antialiasing, true);
    
    // ========== OPTIMIZATION: Dirty Region Rendering ==========
    // Only repaint what's needed. During stroke drawing, the dirty region is small.
    // (dirtyRect is the paint region passed by the caller.)
    // v60: any sub-rect repaint (Zoom Box, panel strip, laser rect) can take
    // the partial path; previously a half-height/width repaint was still
    // treated as full, walking every visible page and stroke unclipped.
    bool isPartialUpdate = (dirtyRect != rect());
    
    // Fill background - only the dirty region for partial updates. In the GPU
    // overlay pass the canvas already painted the backgrounds, so leave the
    // overlay transparent.
    if (!overlayOnly) {
        if (isPartialUpdate) {
            painter.fillRect(dirtyRect, m_backgroundColor);
        } else {
            painter.fillRect(rect(), m_backgroundColor);
        }
    }
    
    if (!m_document) {
        // No document - draw placeholder
        painter.setPen(Qt::white);
        painter.drawText(rect(), Qt::AlignCenter, 
                         tr("No document loaded"));
        return;
    }
    
    // ========== EDGELESS MODE ==========
    // Edgeless uses tiled rendering instead of page-based rendering
    if (m_document->isEdgeless()) {
        renderEdgelessMode(painter, dirtyRect);
        
        // Draw eraser cursor
        if (!m_isDrawing || !isPartialUpdate) {
            drawEraserCursor(painter);
        }
        
        // Debug overlay is now handled by DebugOverlay widget (source/ui/DebugOverlay.cpp)
        // Toggle with Ctrl+Shift+D

        return;  // Done with edgeless rendering
    }
    
    // ========== PAGED MODE ==========
    // Get visible pages to render
    QVector<int> visible = visiblePages();
    
    // Apply view transform
    painter.save();
    painter.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
    painter.scale(m_zoomLevel, m_zoomLevel);
    
    // Render each visible page
    // For partial updates, only render pages that intersect the dirty region
    m_gpuOverlayPass = overlayOnly;
    m_gpuSkipStaticContent = overlayOnly && m_gpuContentRenderUsable;
    for (int pageIdx : visible) {
        Page* page = m_document->page(pageIdx);
        if (!page) continue;
        
        // Get page position once (O(1) with cache, but avoid redundant calls)
        QPointF pos = pagePosition(pageIdx);
        
        // Check if this page intersects the dirty region (optimization for partial updates)
        if (isPartialUpdate) {
            QRectF pageRectInViewport = QRectF(
                (pos.x() - m_panOffset.x()) * m_zoomLevel,
                (pos.y() - m_panOffset.y()) * m_zoomLevel,
                page->size.width() * m_zoomLevel,
                page->size.height() * m_zoomLevel
            );
            if (!pageRectInViewport.intersects(dirtyRect)) {
                continue;  // Skip this page - it doesn't intersect dirty region
            }
        }
        
        painter.save();
        painter.translate(pos);
        
        // Render the page (background + content)
        renderPage(painter, page, pageIdx);
        
        painter.restore();
    }
    if (!isPartialUpdate && !m_gpuOverlayPass && !m_gpuContentOnlyPass) {
        // Remember which pages were on screen for the next frame (see
        // m_lastPaintedPages: snapshot build eligibility during rapid runs).
        m_lastPaintedPages.clear();
        for (int pageIdx : visible) {
            m_lastPaintedPages.insert(pageIdx);
        }
    }
    m_gpuSkipStaticContent = false;
    m_gpuOverlayPass = false;
    
    painter.restore();
    
    // Render current stroke with incremental caching (Task 2.3)
    // This is done AFTER restoring the painter transform because the cache
    // is in viewport coordinates (not document coordinates)
    if (m_isDrawing && !m_currentStroke.points.isEmpty() && m_activeDrawingPage >= 0) {
        renderCurrentStrokeIncremental(painter);
    }
    
    // Task 2.9: Draw straight line preview
    if (m_isDrawingStraightLine) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        
        // Transform coordinates to viewport
        QPointF vpStart, vpEnd;
        if (m_document && m_document->isEdgeless()) {
            // Edgeless: coordinates are in document space
            vpStart = documentToViewport(m_straightLineStart);
            vpEnd = documentToViewport(m_straightLinePreviewEnd);
        } else {
            // Paged: coordinates are in page-local space
            QPointF pageOrigin = pagePosition(m_straightLinePageIndex);
            vpStart = documentToViewport(m_straightLineStart + pageOrigin);
            vpEnd = documentToViewport(m_straightLinePreviewEnd + pageOrigin);
        }
        
        // Use current tool's color and thickness
        QColor previewColor = (m_currentTool == ToolType::Marker) 
                              ? m_markerColor : m_penColor;
        qreal previewThickness = (m_currentTool == ToolType::Marker)
                                 ? m_markerThickness : m_penThickness;
        
        QPen pen(previewColor, previewThickness * m_zoomLevel, 
                 Qt::SolidLine, Qt::RoundCap);
        painter.setPen(pen);
        painter.drawLine(vpStart, vpEnd);
        
        painter.restore();
    }
    
    // Task 2.10: Draw lasso selection path while drawing (regular lasso or eraser lasso)
    // P1: Use incremental rendering for O(1) per frame instead of O(n)
    if ((m_isDrawingLasso || m_isDrawingEraserLasso) && m_lassoPath.size() > 1) {
        renderLassoPathIncremental(painter);
    } else if (m_isDrawingLasso && m_lassoMode == LassoMode::Rectangle
               && m_lassoPath.isEmpty()) {
        // Rectangle marquee: dashed preview between the two drag corners.
        drawLassoRectPreview(painter);
    }

    // Task 2.10.3: Draw lasso selection (selected strokes + bounding box)
    // P5: Skip during background snapshot capture
    if (m_lassoSelection.isValid() && !m_skipSelectionRendering) {
        renderLassoSelection(painter);
    }
    
    // Phase O2: Draw object selection (bounding boxes, handles, hover)
    // Phase O4.1: Skip during background snapshot capture
    if ((m_currentTool == ToolType::ObjectSelect || !m_selectedObjects.isEmpty()) 
        && !m_skipSelectedObjectRendering) {
        renderObjectSelection(painter);
    }
    
    // Draw eraser cursor (Task 2.4)
    // Skip during stroke drawing (partial updates for pen don't need eraser cursor)
    if (!m_isDrawing || !isPartialUpdate) {
        drawEraserCursor(painter);
    }

    // PDF blank-band editing overlay (insert/drag/delete bands)
    if (m_pdfGapEditMode) {
        drawPdfGapEditOverlay(painter);
    }
    
    // Plan D2: cross-document page-transfer drop insertion indicator.
    if (m_dropIndicatorActive && !m_dropIndicatorLine.isNull()) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        QPen indicatorPen(QColor(0, 122, 255), 3.0);
        indicatorPen.setCosmetic(true);
        indicatorPen.setCapStyle(Qt::RoundCap);
        painter.setPen(indicatorPen);
        painter.drawLine(m_dropIndicatorLine);
        painter.restore();
    }
    
    // v52: draw the page-side Zoom Box (mapped region + resize handles) last.
    paintZoomWindowBox(painter);

    // Debug overlay is now handled by DebugOverlay widget (source/ui/DebugOverlay.cpp)
    // Toggle with Ctrl+Shift+D
}


// ============================================================================
// Page and tile rendering
// ============================================================================

void DocumentViewport::renderPage(QPainter& painter, Page* page, int pageIndex)
{
    if (!page || !m_document) return;
    ++m_renderPageCallCount;
    
    Q_UNUSED(pageIndex);  // Used for PDF page lookup via page->pdfPageNumber
    
    QSizeF pageSize = page->size;
    QRectF pageRect(0, 0, pageSize.width(), pageSize.height());
    
    // The GPU canvas renders the page background; overlay and content-only
    // passes skip paper/background here.
    if (!m_gpuOverlayPass && !m_gpuContentOnlyPass) {
    // 1. Fill with page background color
    painter.fillRect(pageRect, paperColorForPage(page));
    
    // 2. Render background based on type
    switch (page->backgroundType) {
        case Page::BackgroundType::None:
            // Just the background color (already filled)
            break;
            
        case Page::BackgroundType::PDF:
            // Render PDF page from cache (Task 1.3.6), resolving the page's own source.
            if (page->pdfPageNumber >= 0) {
                PdfProvider* prov = m_document->providerForSource(page->pdfSourceId);
                // Skip pages whose original number can't be served by the resolved
                // provider (e.g. a bundled source without the original PDF where the
                // page isn't in the mini-PDF's page map). Rendering would return null
                // and, since nulls aren't cached, retry on every repaint. Draw blank.
                const int resolvedPage = m_document->resolveSourcePageIndex(page->pdfSourceId, page->pdfPageNumber);
                if (prov && prov->isValid() && resolvedPage >= 0 && resolvedPage < prov->pageCount()) {
                    QElapsedTimer benchStage;
                    if (m_benchMode) benchStage.start();
                    qreal dpi = effectivePdfDpi();
                    QPixmap pdfPixmap;
                    if (isScrolling()) {
                        // SP2: never render synchronously while scrolling - draw
                        // the cached pixmap if present (any DPI), else fall back
                        // to the page background (already filled above). The
                        // settle handler renders the final visible pages once
                        // scrolling stops.
                        pdfPixmap = lookupCachedPdfPage(page->pdfSourceId, page->pdfPageNumber, dpi);
                        if (pdfPixmap.isNull()) {
                            pdfPixmap = lookupAnyCachedPdfPage(page->pdfSourceId,
                                                               page->pdfPageNumber);
                        }
                    } else {
                        pdfPixmap = lookupCachedPdfPage(page->pdfSourceId, page->pdfPageNumber, dpi);
                        if (pdfPixmap.isNull()) {
                            // v48: any frame of this page at another DPI beats a
                            // 50-300 ms MuPDF raster on the GUI thread. Draw it
                            // scaled (never blank) and let a worker render a
                            // sharper frame when even the best cached one is
                            // below the target DPI. A frame at or above the
                            // target is already at least as sharp (downscaled
                            // in hardware), so zooming out needs no render at
                            // all. Only a page with no cached frame (very first
                            // paint) still rasterises synchronously.
                            qreal fallbackDpi = 0.0;
                            pdfPixmap = lookupAnyCachedPdfPage(page->pdfSourceId,
                                                               page->pdfPageNumber,
                                                               &fallbackDpi);
                            if (!pdfPixmap.isNull()) {
                                if (fallbackDpi + 0.5 < dpi) {
                                    requestAsyncPdfRender(page->pdfSourceId,
                                                          page->pdfPageNumber, dpi);
                                }
                            } else {
                                pdfPixmap = getCachedPdfPage(page->pdfSourceId,
                                                              page->pdfPageNumber, dpi);
                            }
                        }
                    }

                    if (!pdfPixmap.isNull()) {
                        if (page->hasPdfMargins() || page->hasPdfGaps()) {
                            // Blank canvas margins / inserted blank bands: keep
                            // the PDF at its natural size and draw each vertical
                            // slice at its mapped page rect. Ink glyphs are never
                            // resampled and objects keep their page coordinates.
                            // Without margins or bands the legacy full-page
                            // stretch below is used unchanged.
                            const QRectF base = page->pdfBaseRect();
                            const qreal pixW = pdfPixmap.width();
                            const qreal pixH = pdfPixmap.height();
                            const QVector<Page::PdfSegment> segments = page->pdfSegments();
                            for (const Page::PdfSegment& seg : segments) {
                                const QRectF src(
                                    seg.pdfRect.x() / base.width() * pixW,
                                    seg.pdfRect.y() / base.height() * pixH,
                                    seg.pdfRect.width() / base.width() * pixW,
                                    seg.pdfRect.height() / base.height() * pixH);
                                if (src.width() > 0.0 && src.height() > 0.0) {
                                    painter.drawPixmap(seg.pageRect, pdfPixmap, src);
                                }
                            }
                        } else {
                            // Legacy: stretch the PDF over the whole page rect.
                            painter.drawPixmap(pageRect.toRect(), pdfPixmap);
                        }
                    }
                    if (m_benchMode) {
                        m_benchStagePdfNs += benchStage.nsecsElapsed();
                    }
                }
            }
            break;
            
        case Page::BackgroundType::Custom:
            // Draw custom background image
            if (!page->customBackground.isNull()) {
                painter.drawPixmap(pageRect.toRect(), page->customBackground);
            }
            break;
            
        case Page::BackgroundType::Grid:
            {
                // Draw grid lines
                painter.setPen(QPen(page->gridColor, 1.0 / m_zoomLevel));  // Constant line width
                qreal spacing = page->gridSpacing;
                
                // Vertical lines
                for (qreal x = spacing; x < pageSize.width(); x += spacing) {
                    painter.drawLine(QPointF(x, 0), QPointF(x, pageSize.height()));
                }
                
                // Horizontal lines
                for (qreal y = spacing; y < pageSize.height(); y += spacing) {
                    painter.drawLine(QPointF(0, y), QPointF(pageSize.width(), y));
                }
            }
            break;
            
        case Page::BackgroundType::Lines:
            {
                // Draw horizontal ruled lines
                painter.setPen(QPen(page->gridColor, 1.0 / m_zoomLevel));  // Constant line width
                qreal spacing = page->lineSpacing;
                
                for (qreal y = spacing; y < pageSize.height(); y += spacing) {
                    painter.drawLine(QPointF(0, y), QPointF(pageSize.width(), y));
                }
            }
            break;
    }
    } // !m_gpuOverlayPass && !m_gpuContentOnlyPass
    
    // 2b. v48: Gesture content snapshot.
    // While a pinch/zoom gesture runs, every step changes the zoom, so the
    // layers would re-trace all strokes (Direct tier) and every text box would
    // re-rasterise its QTextDocument at the new scale - 15-45 ms per frame on
    // an annotation-dense page. Composite strokes and objects once into a
    // page-local pixmap on the first gesture frame and scale-blit it per
    // frame instead. The PDF background above stays live from the cache; the
    // snapshot is dropped in endZoomGesture(), which repaints crisp.
    // v61: a rapid zoom/pan run (m_zoomSnapshotActive) reuses the same
    // snapshot as a pinch gesture, so buttons, shortcuts and the wheel scale
    // one cached bitmap while the run lasts instead of re-tracing every page.
    bool usedGestureSnapshot = false;
    if (s_zoomUsesFullRender && (m_zoomGestureActive || m_zoomSnapshotActive)
        && !m_gpuContentOnlyPass && !m_gpuSkipStaticContent) {
        // A rapid zoom/pan session only snapshots pages that cover a good share
        // of the viewport; a sliver scrolling in at the edge renders clipped.
        bool allowSnapshotBuild = true;
        if (!m_zoomGestureActive) {
            const QRectF pageLocal(QPointF(0, 0), pageSize);
            const QRectF shown = visibleRect().translated(-pagePosition(pageIndex))
                                     .intersected(pageLocal);
            const qreal viewArea = visibleRect().width() * visibleRect().height();
            allowSnapshotBuild = !shown.isEmpty() && viewArea > 0.0
                && shown.width() * shown.height() >= viewArea * 0.5
                && m_lastPaintedPages.contains(pageIndex);
        }
        const GestureContentSnapshot* snap =
            ensureGestureContentSnapshot(page, pageIndex, devicePixelRatioF(),
                                         allowSnapshotBuild);
        if (snap) {
            if (snap->hasInk && !snap->pixmap.isNull()) {
                QElapsedTimer benchSnap;
                if (m_benchMode) benchSnap.start();
                painter.save();
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                painter.drawPixmap(QRectF(QPointF(0, 0), pageSize), snap->pixmap,
                                   QRectF(0, 0, snap->pixmap.width(),
                                          snap->pixmap.height()));
                painter.restore();
                if (m_benchMode) m_benchStageObjectsNs += benchSnap.nsecsElapsed();
            }
            usedGestureSnapshot = true;
        }
    }

    if (!usedGestureSnapshot && !m_gpuSkipStaticContent) {
        // 3. Render objects with affinity = -1 (below all stroke layers)
        // This is for objects like pasted test paper images that should appear
        // underneath all strokes.
        // Phase O3.5.8: Objects with affinity -1 are tied to Layer 0, so check Layer 0 visibility
        VectorLayer* layer0 = page->layer(0);
        bool layer0Visible = layer0 && layer0->visible;
    
        // Phase O4.1: Prepare object exclude set for background snapshot capture
        QSet<QString> objectExcludeIds;
        if (m_skipSelectedObjectRendering) {
            for (InsertedObject* obj : m_selectedObjects) {
                if (obj) objectExcludeIds.insert(obj->id);
            }
        }
        const QSet<QString>* objectExcludePtr = objectExcludeIds.isEmpty() ? nullptr : &objectExcludeIds;
        const QString suppressedTextObjectId =
            m_inlineEditSession.active
            && m_inlineEditSession.document == m_document
            && m_inlineEditSession.pageIndex == pageIndex
                ? m_inlineEditSession.objectId
                : QString();
    
        {
            QElapsedTimer benchObj;
            const bool timeObj = m_benchMode || m_gpuContentOnlyPass;
            if (timeObj) benchObj.start();
            page->renderObjectsWithAffinity(
                painter, 1.0, -1, layer0Visible, objectExcludePtr,
                suppressedTextObjectId);
            if (m_benchMode) m_benchStageObjectsNs += benchObj.nsecsElapsed();
            else if (m_gpuContentOnlyPass) m_gpuDiagTileObjectNs += benchObj.nsecsElapsed();
        }
    
        // 4. Render vector layers with ZOOM-AWARE stroke cache, interleaved with objects
        // The cache is built at pageSize * zoom * dpr physical pixels, ensuring
        // sharp rendering at any zoom level. The cache's devicePixelRatio is set
        // to zoom * dpr, so Qt handles coordinate mapping correctly.
        painter.setRenderHint(QPainter::Antialiasing, true);
        qreal dpr = devicePixelRatioF();
    
        // CR-2B-7: Check if this page has selected strokes that should be excluded
        bool hasSelectionOnThisPage = m_lassoSelection.isValid() && 
                                       m_lassoSelection.sourcePageIndex == pageIndex;
        QSet<QString> excludeIds;
        if (hasSelectionOnThisPage) {
            excludeIds = m_lassoSelection.getSelectedIds();
        }
    
        // Pre-compute the tile-local viewport and tier choice once per page;
        // every layer on the same page gets the same tier and the same focus
        // rect (they share size and origin).
        const QPointF pageOrigin = pagePosition(pageIndex);
        const QRectF tileLocalVp = visibleRect().translated(-pageOrigin);
        QRectF focusRect;
        VectorLayer::RenderTier tier = VectorLayer::RenderTier::Direct;
        if (m_gpuTileRenderActive) {
            // GPU content tiles rasterise directly into a bounded tile image:
            // cache-free Direct tier with the tile as the clip/focus rect.
            focusRect = m_gpuTileRenderRect;
            tier = VectorLayer::RenderTier::Direct;
        } else if (m_regionRenderActive) {
            // v55: Zoom Window offscreen render. Draw only the requested
            // page slice directly at the destination scale (crisp ink, no
            // viewport-sized caches or cache eviction).
            focusRect = m_regionRenderRect.adjusted(-8.0, -8.0, 8.0, 8.0);
        } else {
            tier = chooseRenderTier(pageSize, tileLocalVp, &focusRect);
        }

        for (int layerIdx = 0; layerIdx < page->layerCount(); ++layerIdx) {
            VectorLayer* layer = page->layer(layerIdx);
            bool layerIsVisible = layer && layer->visible;
        
            if (layerIsVisible) {
                // When we won't draw from the capped pixmap this paint, free it
                // outright - holding a 4096^2 pixmap per layer per page burns
                // ~67 MB without serving any frame. (Never while rendering the
                // Zoom Window slice: it must not evict the viewport's caches.)
                if (!m_regionRenderActive
                    && !m_gpuTileRenderActive
                    && tier != VectorLayer::RenderTier::Capped &&
                    layer->hasStrokeCacheAllocated()) {
                    layer->releaseStrokeCache();
                }

                // CR-2B-7: If this layer contains selected strokes, render with
                // exclusion so the originals don't double-render under the lasso
                // overlay. The tiered excluder also gets the high-zoom path under
                // viewport clipping (fixes the previous "DPI cap bypassed when
                // something is selected" symptom). Both dispatchers manage their
                // own painter save/restore, so no extra wrapping needed here.
                if (hasSelectionOnThisPage && layerIdx == m_lassoSelection.sourceLayerIndex) {
                    QElapsedTimer benchStroke;
                    const bool timeStroke = m_benchMode || m_gpuContentOnlyPass;
                    if (timeStroke) benchStroke.start();
                    layer->renderExcludingTiered(painter, excludeIds,
                                                 pageSize, m_zoomLevel, dpr,
                                                 tier, focusRect);
                    if (m_benchMode) m_benchStageStrokesNs += benchStroke.nsecsElapsed();
                    else if (m_gpuContentOnlyPass) m_gpuDiagTileStrokeNs += benchStroke.nsecsElapsed();
                } else {
                    QElapsedTimer benchStroke;
                    const bool timeStroke = m_benchMode || m_gpuContentOnlyPass;
                    if (timeStroke) benchStroke.start();
                    if (m_gpuTileRenderActive && m_gpuTileTargetImage
                        && tier == VectorLayer::RenderTier::Direct) {
                        layer->renderDirectIntoImage(painter, *m_gpuTileTargetImage,
                                                     focusRect);
                    } else {
                        layer->renderTiered(painter, pageSize, m_zoomLevel, dpr,
                                            tier, focusRect);
                    }
                    if (m_benchMode) m_benchStageStrokesNs += benchStroke.nsecsElapsed();
                    else if (m_gpuContentOnlyPass) m_gpuDiagTileStrokeNs += benchStroke.nsecsElapsed();
                }
            }
        
            // Phase O3.5.8: Render objects with affinity = layerIdx
            // Objects with affinity K are tied to Layer K+1, so check visibility of Layer K+1
            VectorLayer* nextLayer = page->layer(layerIdx + 1);
            bool nextLayerVisible = nextLayer ? nextLayer->visible : true;  // If no next layer, show objects
            {
                QElapsedTimer benchObj;
                const bool timeObj = m_benchMode || m_gpuContentOnlyPass;
                if (timeObj) benchObj.start();
                page->renderObjectsWithAffinity(
                    painter, 1.0, layerIdx, nextLayerVisible,
                    objectExcludePtr, suppressedTextObjectId);
                if (m_benchMode) m_benchStageObjectsNs += benchObj.nsecsElapsed();
                else if (m_gpuContentOnlyPass) m_gpuDiagTileObjectNs += benchObj.nsecsElapsed();
            }
        }
    
    }
    
    // 5/5b/6: Overlays and the page border belong to the on-screen canvas,
    // not to the plain page slice the Zoom Window magnifies.
    if (!m_regionRenderActive && !m_gpuContentOnlyPass) {
        // 5. Render text selection overlay (Phase A: Highlighter tool)
        if (m_currentTool == ToolType::Highlighter) {
            renderTextSelectionOverlay(painter, pageIndex);
        }
        
        // 5b. Render PDF search match highlights
        renderSearchMatchesOverlay(painter, pageIndex);
        
        // 6. Draw page border (optional, for visual separation)
        // CUSTOMIZABLE: Page border color (theme setting)
        // The border does not need to be redrawn every time the page is rendered. 
        painter.setPen(QPen(QColor(180, 180, 180), 1.0 / m_zoomLevel));  // Light gray border
        painter.drawRect(pageRect);
    }
}

// v55: Render a page-local rectangle into an image of pxSize for the Zoom
// Window. The bottom panel and the on-page Zoom Box share this exact region,
// so what is written in the window lands precisely where it is shown, and it
// works no matter where the page sits in the viewport (or how it is clipped).
QImage DocumentViewport::renderPageRegionImage(int pageIndex,
                                               const QRectF& pageRect,
                                               const QSize& pxSize)
{
    if (!m_document || pxSize.width() <= 0 || pxSize.height() <= 0
        || pageRect.width() <= 1.0 || pageRect.height() <= 1.0)
        return QImage();
    if (pageIndex < 0 || pageIndex >= m_document->pageCount()) return QImage();
    Page* page = m_document->page(pageIndex);
    if (!page) return QImage();

    ++m_regionRenderCallCount;
    QImage image(pxSize, QImage::Format_RGB32);
    if (image.isNull()) return image;
    image.fill(paperColorForPage(page));

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const qreal sx = pxSize.width() / pageRect.width();
    const qreal sy = pxSize.height() / pageRect.height();
    painter.scale(sx, sy);
    painter.translate(-pageRect.left(), -pageRect.top());

    const bool prevRegion = m_regionRenderActive;
    const QRectF prevRect = m_regionRenderRect;
    m_regionRenderActive = true;
    m_regionRenderRect = pageRect;
    renderPage(painter, page, pageIndex);
    m_regionRenderActive = prevRegion;
    m_regionRenderRect = prevRect;

    // Include the still-uncommitted stroke (the panel writes into this page).
    if (m_isDrawing && m_activeDrawingPage == pageIndex
        && !m_currentStroke.points.isEmpty()) {
        painter.save();
        VectorLayer::renderStroke(painter, m_currentStroke);
        painter.restore();
    }
    painter.end();
    return image;
}

// v60: laser ink is temporary presentation ink and is NOT baked into the
// cached Zoom Window region image; the panel composites it on top each paint.
// Same page-local mapping the region image used (viewport pixels -> page-local
// coordinates, then transformed by the panel's letterboxed target rect).
void DocumentViewport::paintZoomWindowLaser(QPainter& painter, int pageIndex,
                                            const QRectF& pageRect,
                                            const QRectF& targetRect) const
{
    if (!m_laserOverlay || !m_laserOverlay->hasBeams() || !m_document) return;
    if (pageRect.width() <= 0.0 || pageRect.height() <= 0.0) return;
    if (pageIndex < 0 || pageIndex >= m_document->pageCount()) return;
    Page* page = m_document->page(pageIndex);
    if (!page) return;

    const QPointF pageOrigin = pageToDocument(pageIndex, QPointF(0.0, 0.0));
    const qreal zoom = qMax(0.01, m_zoomLevel);
    painter.save();
    painter.setClipRect(targetRect);
    painter.translate(targetRect.topLeft());
    painter.scale(targetRect.width() / pageRect.width(),
                  targetRect.height() / pageRect.height());
    painter.translate(-pageRect.left(), -pageRect.top());
    m_laserOverlay->paintBeamsMapped(
        painter,
        [this, pageOrigin](const QPointF& vp) {
            return viewportToDocument(vp) - pageOrigin;
        },
        zoom > 0.0 ? 1.0 / zoom : 1.0);
    painter.restore();
}

// v60: content-only cache key for the Zoom Window region image. Everything
// not listed here that changes the pixels is compared by the panel itself
// (page index, box, pixel size, DPR). Document edits bump Document::revision
// through markModified()/markPageDirty()/markTileDirty(); undo state catches
// undo/redo and committed edits; in-progress stroke state covers live ink.
quint64 DocumentViewport::zoomRegionContentKey(int pageIndex, const QRectF& box,
                                               const QSize& pxSize, qreal dpr) const
{
    quint64 h = 1469598103934665603ULL;
    auto mix = [&h](quint64 v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<quint64>(m_documentGeneration));
    mix(m_document ? m_document->revision : 0);
    mix(static_cast<quint64>(m_undoStack.size()));
    mix(static_cast<quint64>(m_redoStack.size()));
    mix(m_isDrawing ? 1u : 0u);
    mix(static_cast<quint64>(m_activeDrawingPage + 1));
    if (m_isDrawing) {
        mix(static_cast<quint64>(m_currentStroke.points.size()));
        if (!m_currentStroke.points.isEmpty()) {
            const QPointF a = m_currentStroke.points.first().pos;
            const QPointF b = m_currentStroke.points.last().pos;
            mix(static_cast<quint64>(qRound64(a.x() * 100.0)));
            mix(static_cast<quint64>(qRound64(a.y() * 100.0)));
            mix(static_cast<quint64>(qRound64(b.x() * 100.0)));
            mix(static_cast<quint64>(qRound64(b.y() * 100.0)));
        }
    }
    mix(static_cast<quint64>(qRound64(m_zoomLevel * 10000.0)));
    mix(static_cast<quint64>(pageIndex + 1));
    mix(static_cast<quint64>(qRound64(box.x() * 100.0)));
    mix(static_cast<quint64>(qRound64(box.y() * 100.0)));
    mix(static_cast<quint64>(qRound64(box.width() * 100.0)));
    mix(static_cast<quint64>(qRound64(box.height() * 100.0)));
    mix(static_cast<quint64>(pxSize.width()));
    mix(static_cast<quint64>(pxSize.height()));
    mix(static_cast<quint64>(qRound64(dpr * 1000.0)));
    if (m_document && pageIndex >= 0 && pageIndex < m_document->pageCount()) {
        Page* page = m_document->page(pageIndex);
        if (page) {
            mix(static_cast<quint64>(qRound64(page->size.width() * 100.0)));
            mix(static_cast<quint64>(qRound64(page->size.height() * 100.0)));
            mix(static_cast<quint64>(page->backgroundType));
            const QColor paper = paperColorForPage(page);
            mix(static_cast<quint64>(paper.rgba()));
        }
    }
    return h;
}

// ===== Edgeless Mode Rendering (Phase E2) =====

void DocumentViewport::renderEdgelessMode(QPainter& painter, const QRect& dirtyRect)
{
    if (!m_document || !m_document->isEdgeless()) return;
    
    // Confine the tile walk to the damaged area. Qt clips the rasterization
    // either way, but every visible tile's background pattern, stroke layers and
    // objects were still being walked and issued each frame - so a live stroke,
    // whose dirty rect is a few pixels across, paid for the whole viewport.
    // Widened slightly so rounding cannot drop a tile that just reaches in.
    const QRectF dirtyF(dirtyRect);
    const qreal slack = 2.0 / m_zoomLevel;
    const QRectF dirtyDoc = QRectF(viewportToDocument(dirtyF.topLeft()),
                                   viewportToDocument(dirtyF.bottomRight()))
                                .adjusted(-slack, -slack, slack, slack);
    const QRectF viewRect = visibleRect().intersected(dirtyDoc);
    
    // ========== TILE RENDERING STRATEGY ==========
    // With stroke splitting, cross-tile strokes are stored as separate segments in each tile.
    // Each segment is rendered when its tile is rendered - no margin needed for cross-tile!
    // Small margin handles thick strokes extending slightly beyond tile boundary.
    // CR-9: EDGELESS_STROKE_MARGIN is max expected stroke width + anti-aliasing buffer
    
    // Phase O1.5: Object margin - objects can extend beyond tile boundaries
    // Calculate extra margin based on largest object in document
    int objectMargin = m_document->maxObjectExtent();
    
    // Total margin is max of stroke margin and object margin
    int totalMargin = qMax(EDGELESS_STROKE_MARGIN, objectMargin);
    
    // CR-5: Single tilesInRect() call - use total margin for all tiles
    // Background pass will filter to viewRect bounds
    // An empty viewRect means nothing damaged intersects the canvas; leaving the
    // tile list empty skips every tile pass below while the overlays and the
    // in-progress stroke at the end of this function still run.
    QVector<Document::TileCoord> allTiles;
    if (!viewRect.isEmpty()) {
        QRectF strokeRect = viewRect.adjusted(-totalMargin, -totalMargin, totalMargin, totalMargin);
        allTiles = m_document->tilesInRect(strokeRect);
    }
    
    // Pre-calculate visible tile range for background filtering
    int tileSize = Document::EDGELESS_TILE_SIZE;
    int minVisibleTx = static_cast<int>(std::floor(viewRect.left() / tileSize));
    int maxVisibleTx = static_cast<int>(std::floor(viewRect.right() / tileSize));
    int minVisibleTy = static_cast<int>(std::floor(viewRect.top() / tileSize));
    int maxVisibleTy = static_cast<int>(std::floor(viewRect.bottom() / tileSize));
    
    // Apply view transform (same as paged mode)
    painter.save();
    painter.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
    painter.scale(m_zoomLevel, m_zoomLevel);
    
    // ========== PASS 1: Render backgrounds for VISIBLE tiles only ==========
    // This ensures non-blank canvas without wasting time on off-screen tiles.
    // For 1920x1080 viewport with 1024x1024 tiles: up to 9 tiles (3x3 worst case)
    // 
    // Uses Page::renderBackgroundPattern() to share grid/lines logic with Page::renderBackground().
    // Empty tile coordinates use document defaults; existing tiles use their own settings.
    for (const auto& coord : allTiles) {
        // CR-5: Skip tiles outside visible rect (margin tiles are for strokes only)
        if (coord.first < minVisibleTx || coord.first > maxVisibleTx ||
            coord.second < minVisibleTy || coord.second > maxVisibleTy) {
            continue;
        }
        
        QPointF tileOrigin(coord.first * tileSize, coord.second * tileSize);
        QRectF tileRect(tileOrigin.x(), tileOrigin.y(), tileSize, tileSize);
        
        // Check if tile exists - use its settings, otherwise use document defaults
        Page* tile = m_document->getTile(coord.first, coord.second);
        
        if (tile) {
            // Existing tile: use its background settings
            Page::renderBackgroundPattern(
                painter,
                tileRect,
                tile->backgroundColor,
                tile->backgroundType,
                tile->gridColor,
                tile->gridSpacing,
                tile->lineSpacing,
                1.0 / m_zoomLevel  // Constant pen width in screen pixels
            );
        } else {
            // Empty tile coordinate: use document defaults
            Page::renderBackgroundPattern(
                painter,
                tileRect,
                m_document->defaultBackgroundColor,
                m_document->defaultBackgroundType,
                m_document->defaultGridColor,
                m_document->defaultGridSpacing,
                m_document->defaultLineSpacing,
                1.0 / m_zoomLevel  // Constant pen width in screen pixels
            );
        }
    }
    
    // ========== PASS 2: Render objects with default affinity (-1) ==========
    // These render BELOW all stroke layers (e.g., background images, pasted test papers)
    renderEdgelessObjectsWithAffinity(painter, -1, allTiles);
    
    // ========== PASS 3: Interleaved layer strokes and objects ==========
    // For each layer index, render strokes from all tiles, then objects with that affinity.
    // This ensures correct z-order: Layer 0 strokes → Affinity 0 objects → Layer 1 strokes → ...
    
    // First, determine the maximum layer count across all visible tiles
    int maxLayerCount = 0;
    for (const auto& coord : allTiles) {
        Page* tile = m_document->getTile(coord.first, coord.second);
        if (tile) {
            maxLayerCount = qMax(maxLayerCount, tile->layerCount());
        }
    }
    
    // Render layers interleaved with objects
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (int layerIdx = 0; layerIdx < maxLayerCount; ++layerIdx) {
        // PASS 3a: Render this layer's strokes from all tiles
        for (const auto& coord : allTiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile) continue;
            
            QPointF tileOrigin(coord.first * tileSize, coord.second * tileSize);
            
            painter.save();
            painter.translate(tileOrigin);
            renderTileLayerStrokes(painter, tile, layerIdx, coord);
            painter.restore();
        }
        
        // PASS 3b: Render objects with affinity = layerIdx
        renderEdgelessObjectsWithAffinity(painter, layerIdx, allTiles);
    }
    
    // Render text selection overlay (Highlighter tool) in edgeless mode.
    // Cache holds document-space rects, so the active view transform maps
    // them to the screen correctly. pageIndex = -1 signals edgeless.
    if (m_currentTool == ToolType::Highlighter) {
        renderTextSelectionOverlay(painter, -1);
    }

    // Render search match highlights in edgeless mode
    renderSearchMatchesOverlayEdgeless(painter);

    // Draw tile boundary grid (debug)
    if (m_showTileBoundaries) {
        drawTileBoundaries(painter, viewRect);
    }
    
    painter.restore();
    
    // Render current stroke with incremental caching
    if (m_isDrawing && !m_currentStroke.points.isEmpty() && m_activeDrawingPage >= 0) {
        renderCurrentStrokeIncremental(painter);
    }
    
    // Task 2.9: Draw straight line preview (edgeless mode)
    if (m_isDrawingStraightLine) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        
        // Edgeless: coordinates are in document space
        QPointF vpStart = documentToViewport(m_straightLineStart);
        QPointF vpEnd = documentToViewport(m_straightLinePreviewEnd);
        
        // Use current tool's color and thickness
        QColor previewColor = (m_currentTool == ToolType::Marker) 
                              ? m_markerColor : m_penColor;
        qreal previewThickness = (m_currentTool == ToolType::Marker)
                                 ? m_markerThickness : m_penThickness;
        
        QPen pen(previewColor, previewThickness * m_zoomLevel, 
                 Qt::SolidLine, Qt::RoundCap);
        painter.setPen(pen);
        painter.drawLine(vpStart, vpEnd);
        
        painter.restore();
    }
    
    // Task 2.10: Draw lasso selection path (edgeless mode, regular lasso or eraser lasso)
    // P1: Use incremental rendering for O(1) per frame instead of O(n)
    if ((m_isDrawingLasso || m_isDrawingEraserLasso) && m_lassoPath.size() > 1) {
        renderLassoPathIncremental(painter);
    } else if (m_isDrawingLasso && m_lassoMode == LassoMode::Rectangle
               && m_lassoPath.isEmpty()) {
        // Rectangle marquee: dashed preview between the two drag corners.
        drawLassoRectPreview(painter);
    }
    
    // Task 2.10.3: Draw lasso selection (edgeless mode)
    // P5: Skip during background snapshot capture
    if (m_lassoSelection.isValid() && !m_skipSelectionRendering) {
        renderLassoSelection(painter);
    }
    
    // Phase O2: Draw object selection (edgeless mode)
    // Phase O4.1: Skip during background snapshot capture
    if ((m_currentTool == ToolType::ObjectSelect || !m_selectedObjects.isEmpty())
        && !m_skipSelectedObjectRendering) {
        renderObjectSelection(painter);
    }
}

// NOTE: renderTile() was removed (CR-2) - it was dead code duplicating 
// renderEdgelessMode() + renderTileStrokes()

void DocumentViewport::dispatchTileLayer(QPainter& painter, VectorLayer* layer,
                                         int layerIdx,
                                         const QSizeF& tileSize,
                                         Document::TileCoord coord, qreal dpr,
                                         const QSet<QString>& excludeIds)
{
    if (!layer || !layer->visible) return;

    // Tile-local viewport for the tier dispatcher. The painter is already
    // translated to the tile origin (in document coords); we just need to
    // express the visible rect in the same tile-local frame.
    const int tilePx = Document::EDGELESS_TILE_SIZE;
    const QPointF tileOrigin(coord.first * tilePx, coord.second * tilePx);
    const QRectF tileLocalVp = visibleRect().translated(-tileOrigin);
    QRectF focusRect;
    const VectorLayer::RenderTier tier =
        chooseRenderTier(tileSize, tileLocalVp, &focusRect);

    if (tier != VectorLayer::RenderTier::Capped &&
        layer->hasStrokeCacheAllocated()) {
        layer->releaseStrokeCache();
    }

    // CR-2B-7: If there's a selection on the active layer, exclude selected
    // strokes. The lasso source layer goes through the tiered excluder so
    // the high-zoom path also respects the focus rect (and the previous
    // unbounded `renderExcluding` no longer bypasses the DPI cap).
    const bool isLassoSourceLayer =
        !excludeIds.isEmpty() && layerIdx == m_edgelessActiveLayerIndex;
    if (isLassoSourceLayer) {
        layer->renderExcludingTiered(painter, excludeIds,
                                     tileSize, m_zoomLevel, dpr,
                                     tier, focusRect);
    } else {
        layer->renderTiered(painter, tileSize, m_zoomLevel, dpr,
                            tier, focusRect);
    }
}

void DocumentViewport::renderTileStrokes(QPainter& painter, Page* tile, Document::TileCoord coord)
{
    if (!tile) return;
    
    QSizeF tileSize = tile->size;
    
    // Render only vector layers (strokes may extend beyond tile bounds - OK!)
    painter.setRenderHint(QPainter::Antialiasing, true);
    qreal dpr = devicePixelRatioF();
    
    // CR-2B-7: Check if this tile has selected strokes that should be excluded
    // Note: In edgeless mode, selected strokes are stored in document coordinates,
    // but they originated from specific tiles. We check by ID across all tiles
    // since a selection might span multiple tiles.
    QSet<QString> excludeIds;
    if (m_lassoSelection.isValid()) {
        excludeIds = m_lassoSelection.getSelectedIds();
    }
    
    for (int layerIdx = 0; layerIdx < tile->layerCount(); ++layerIdx) {
        dispatchTileLayer(painter, tile->layer(layerIdx), layerIdx,
                          tileSize, coord, dpr, excludeIds);
    }
    
    // NOTE: Objects are now rendered via renderEdgelessObjectsWithAffinity()
    // in the multi-pass rendering loop, not here.
    // tile->renderObjects(painter, 1.0);  // REMOVED - handled by multi-pass
}

void DocumentViewport::renderTileLayerStrokes(QPainter& painter, Page* tile,
                                              int layerIdx,
                                              Document::TileCoord coord)
{
    if (!tile) return;
    if (layerIdx < 0 || layerIdx >= tile->layerCount()) return;

    VectorLayer* layer = tile->layer(layerIdx);
    if (!layer || !layer->visible) return;

    QSizeF tileSize = tile->size;
    qreal dpr = devicePixelRatioF();

    // CR-2B-7: Check if this layer has selected strokes that should be excluded
    QSet<QString> excludeIds;
    if (m_lassoSelection.isValid()) {
        excludeIds = m_lassoSelection.getSelectedIds();
    }

    dispatchTileLayer(painter, layer, layerIdx, tileSize, coord, dpr, excludeIds);
}

/**
 * @brief Render objects with a specific layer affinity across all tiles.
 * 
 * IMPORTANT (BF.4): Objects store position in tile-local coordinates.
 * The render() function internally applies obj->position, so we must ONLY
 * translate the painter to the tile origin, NOT to (tileOrigin + obj->position).
 * Otherwise position gets applied twice, causing objects to appear at 2× distance.
 * 
 * Compare with paged mode: Page::renderObjectsWithAffinity() doesn't translate
 * at all because objects are already in page-local coords and render() handles it.
 */
void DocumentViewport::renderEdgelessObjectsWithAffinity(
    QPainter& painter, int affinity, const QVector<Document::TileCoord>& allTiles)
{
    if (!m_document) return;
    
    // Phase O3.5.8: Check if the tied layer is visible
    // Objects with affinity = K are tied to Layer K+1
    // Special case: affinity = -1 is tied to Layer 0
    int tiedLayerIndex = affinity + 1;
    const auto& layers = m_document->edgelessLayers();
    
    if (tiedLayerIndex >= 0 && tiedLayerIndex < static_cast<int>(layers.size())) {
        if (!layers[tiedLayerIndex].visible) {
            return;  // Layer is hidden, don't render its tied objects
        }
    }
    // If tiedLayerIndex is out of range (no such layer), show objects by default
    
    int tileSize = Document::EDGELESS_TILE_SIZE;
    QRectF viewRect = visibleRect();
    
    // Iterate all loaded tiles and render objects with matching affinity
    for (const auto& coord : allTiles) {
        Page* tile = m_document->getTile(coord.first, coord.second);
        if (!tile) continue;
        
        // Check if this tile has objects with this affinity
        auto it = tile->objectsByAffinity.find(affinity);
        if (it == tile->objectsByAffinity.end() || it->second.empty()) {
            continue;
        }
        
        // Calculate tile origin in document coordinates
        QPointF tileOrigin(coord.first * tileSize, coord.second * tileSize);
        
        // Sort objects by zOrder within this affinity group
        std::vector<InsertedObject*> objs = it->second;
        std::sort(objs.begin(), objs.end(),
                  [](InsertedObject* a, InsertedObject* b) {
                      return a->zOrder < b->zOrder;
                  });
        
        // Render each object
        for (InsertedObject* obj : objs) {
            if (!obj->visible) continue;
            
            // Phase O4.1: Skip selected objects during background snapshot capture
            if (m_skipSelectedObjectRendering && m_selectedObjects.contains(obj)) {
                continue;
            }
            
            // Convert tile-local position to document coordinates for visibility check
            QPointF docPos = tileOrigin + obj->position;
            QRectF objRect(docPos, obj->size);
            
            // Skip if object doesn't intersect visible area (with some margin)
            if (!objRect.intersects(viewRect.adjusted(-200, -200, 200, 200))) {
                continue;
            }
            
            // BF.4: Only translate to tile origin, NOT to docPos.
            // The object's render() function already applies obj->position internally.
            // If we translate to docPos AND render applies position, position gets doubled!
            painter.save();
            painter.translate(tileOrigin);
            if (m_inlineEditSession.active
                && m_inlineEditSession.document == m_document
                && m_inlineEditSession.tileCoord == coord
                && m_inlineEditSession.objectId == obj->id
                && obj->type() == QLatin1String("textbox")) {
                static_cast<TextBoxObject*>(obj)
                    ->renderWithTextSuppressed(painter, 1.0);
            } else {
                obj->render(painter, 1.0);
            }
            painter.restore();
        }
    }
}

void DocumentViewport::drawTileBoundaries(QPainter& painter, QRectF viewRect)
{
    int tileSize = Document::EDGELESS_TILE_SIZE;
    
    // Calculate visible tile range
    int minTx = static_cast<int>(std::floor(viewRect.left() / tileSize));
    int maxTx = static_cast<int>(std::ceil(viewRect.right() / tileSize));
    int minTy = static_cast<int>(std::floor(viewRect.top() / tileSize));
    int maxTy = static_cast<int>(std::ceil(viewRect.bottom() / tileSize));
    
    // Semi-transparent dashed lines
    painter.setPen(QPen(QColor(100, 100, 100, 100), 1.0 / m_zoomLevel, Qt::DashLine));
    
    // Vertical lines
    for (int tx = minTx; tx <= maxTx; ++tx) {
        qreal x = tx * tileSize;
        painter.drawLine(QPointF(x, viewRect.top()), QPointF(x, viewRect.bottom()));
    }
    
    // Horizontal lines
    for (int ty = minTy; ty <= maxTy; ++ty) {
        qreal y = ty * tileSize;
        painter.drawLine(QPointF(viewRect.left(), y), QPointF(viewRect.right(), y));
    }
    
    // Draw origin marker (tile 0,0 corner)
    QPointF origin(0, 0);
    if (viewRect.contains(origin)) {
        painter.setPen(QPen(QColor(255, 100, 100), 2.0 / m_zoomLevel));
        painter.drawLine(QPointF(-20 / m_zoomLevel, 0), QPointF(20 / m_zoomLevel, 0));
        painter.drawLine(QPointF(0, -20 / m_zoomLevel), QPointF(0, 20 / m_zoomLevel));
    }
}

qreal DocumentViewport::minZoomForEdgeless() const
{
    // ========== EDGELESS MIN ZOOM CALCULATION ==========
    // With 1024x1024 tiles, a 1920x1080 viewport can show up to:
    //   - Best case (aligned): 2x2 = 4 tiles
    //   - Worst case (straddling): 3x3 = 9 tiles
    //
    // This limit prevents zooming out so far that too many tiles are visible.
    // We allow ~2 tiles worth of document space per viewport dimension.
    // At worst case (pan straddling tile boundaries), this means up to 9 tiles.
    //
    // Memory: 9 tiles × ~4MB each = ~36MB stroke cache at zoom 1.0, DPR 1.0
    
    constexpr qreal maxVisibleSize = 2.0 * Document::EDGELESS_TILE_SIZE;  // 2048
    
    // Use logical pixels (Qt handles DPI automatically)
    qreal minZoomX = static_cast<qreal>(width()) / maxVisibleSize;
    qreal minZoomY = static_cast<qreal>(height()) / maxVisibleSize;
    
    // Take the larger (more restrictive) value, with 10% floor
    return qMax(qMax(minZoomX, minZoomY), 0.1);
}

qreal DocumentViewport::quantizeGesturePdfDpi(qreal rawDpi, qreal cap)
{
    if (!qIsFinite(rawDpi) || rawDpi <= 0.0) {
        return 96.0;
    }
    if (!qIsFinite(cap) || cap < 96.0) {
        cap = ZOOM_GESTURE_DPI_CAP;
    }
    const qreal capped = qMin(rawDpi, cap);
    // Ladder anchored at 96 DPI: 96, 120, 144, 168 with the default cap.
    // Quantization means a continuous pinch triggers at most 4 PDF renders
    // instead of clearing the PDF cache on every single scale event.
    const qreal ladder = 96.0
        + qFloor((capped - 96.0) / ZOOM_GESTURE_DPI_STEP + 1e-6)
              * ZOOM_GESTURE_DPI_STEP;
    return qBound(96.0, qMin(ladder, cap), cap);
}

qreal DocumentViewport::effectivePdfDpi() const
{
    // Base DPI for 100% zoom on a 1x DPR screen
    constexpr qreal baseDpi = 96.0;
    
    // Get device pixel ratio for high DPI support
    // This handles Retina displays, Windows scaling (125%, 150%, 200%), etc.
    // Qt caches this value internally, so calling it is very fast
    qreal dpr = devicePixelRatioF();
    
    // Scale DPI with zoom level AND device pixel ratio for crisp rendering
    // At zoom > 1.0, we want higher DPI to avoid pixelation
    // At zoom < 1.0, we can use lower DPI to save memory/time
    // On high DPI screens, we need extra resolution to match physical pixels
    // 
    // Example: 200% Windows scaling (dpr=2.0) at zoom 1.0 → 192 DPI
    // Example: 100% scaling (dpr=1.0) at zoom 2.0 → 192 DPI
    qreal scaledDpi = baseDpi * m_zoomLevel * dpr;

    // v46: during a live zoom gesture, spend a bounded PDF DPI budget on a
    // quantized ladder so pinch stays responsive on iPad Air while still
    // drawing real PDF content every frame (never cache-only/lazy).
    if (m_zoomGestureActive) {
        return quantizeGesturePdfDpi(scaledDpi);
    }

    // Cap at reasonable maximum (300 DPI is print quality)
    // This prevents excessive memory usage at very high zoom on high DPI screens
    return qMin(scaledDpi, 300.0);
}

// ===== Private Methods =====

void DocumentViewport::clampPanOffset()
{
    if (!m_document) {
        m_panOffset = QPointF(0, 0);
        return;
    }
    
    // For edgeless documents, allow unlimited pan (infinite canvas)
    if (m_document->isEdgeless()) {
        // No clamping for edgeless - user can pan anywhere
        return;
    }
    
    // Paged mode: require at least one page
    if (m_document->pageCount() == 0) {
        m_panOffset = QPointF(0, 0);
        return;
    }
    
    QSizeF contentSize = totalContentSize();
    qreal viewWidth = width() / m_zoomLevel;
    qreal viewHeight = height() / m_zoomLevel;
    
    // Allow some overscroll (50% of viewport)
    qreal overscrollX = viewWidth * 0.5;
    qreal overscrollY = viewHeight * 0.5;
    
    // Minimum pan: allow some overscroll at start
    qreal minX = -overscrollX;
    qreal minY = -overscrollY;
    
    // Maximum pan: can scroll to show end of content
    // If content is smaller than viewport, center it
    qreal maxX = qMax(0.0, contentSize.width() - viewWidth + overscrollX);
    qreal maxY = qMax(0.0, contentSize.height() - viewHeight + overscrollY);
    
    m_panOffset.setX(qBound(minX, m_panOffset.x(), maxX));
    m_panOffset.setY(qBound(minY, m_panOffset.y(), maxY));
}

void DocumentViewport::updateCurrentPageIndex()
{
    if (!m_document || m_document->pageCount() == 0) {
        m_currentPageIndex = 0;
        return;
    }
    
    // For edgeless documents, always page 0
    if (m_document->isEdgeless()) {
        m_currentPageIndex = 0;
        return;
    }
    
    int oldIndex = m_currentPageIndex;
    
    // Find the page that is most visible (has most area in viewport center)
    QRectF viewRect = visibleRect();
    QPointF viewCenter = viewRect.center();
    
    // First, try to find which page contains the viewport center
    int centerPage = pageAtPoint(viewCenter);
    if (centerPage >= 0) {
        m_currentPageIndex = centerPage;
    } else {
        // No page at center (likely in a gap) - find the closest page
        QVector<int> visible = visiblePages();
        if (!visible.isEmpty()) {
            if (m_layoutMode == LayoutMode::TwoColumn && visible.size() >= 2) {
                // In 2-column mode, when center is in the gap between columns,
                // find the visible page whose center is closest to viewport center
                qreal minDist = std::numeric_limits<qreal>::max();
                int bestPage = visible.first();
                
                for (int pageIdx : visible) {
                    QRectF rect = pageRect(pageIdx);
                    // Distance from viewport center to page center
                    QPointF pageCenter = rect.center();
                    qreal dist = QLineF(viewCenter, pageCenter).length();
                    if (dist < minDist) {
                        minDist = dist;
                        bestPage = pageIdx;
                    }
                }
                m_currentPageIndex = bestPage;
            } else {
                // Single column mode or only one visible page
                m_currentPageIndex = visible.first();
            }
        } else {
            // No visible pages - estimate based on scroll position using binary search
            // PERF FIX: Use cached Y positions for O(log n) lookup instead of O(n)
            ensurePageLayoutCache();
            int pageCount = m_document->pageCount();
            
            if (m_layoutMode == LayoutMode::SingleColumn && !m_pageYCache.isEmpty()) {
                // Binary search to find page closest to viewport center Y
                qreal targetY = viewCenter.y();
                int low = 0;
                int high = pageCount - 1;
            int closestPage = 0;
            
                while (low <= high) {
                    int mid = (low + high) / 2;
                    qreal pageY = m_pageYCache[mid];
                    QSizeF pageSize = m_document->pageSizeAt(mid);
                    qreal pageCenterY = pageY + pageSize.height() / 2.0;
                    
                    if (pageCenterY < targetY) {
                        closestPage = mid;  // This page or later
                        low = mid + 1;
                    } else {
                        high = mid - 1;
                    }
                }
                
                // Check neighboring pages to find the actual closest
                qreal minDist = std::numeric_limits<qreal>::max();
                for (int i = qMax(0, closestPage - 1); i <= qMin(pageCount - 1, closestPage + 1); ++i) {
                QRectF rect = pageRect(i);
                    qreal dist = qAbs(rect.center().y() - viewCenter.y());
                if (dist < minDist) {
                    minDist = dist;
                        m_currentPageIndex = i;
                }
            }
            } else {
                // Two-column fallback: just pick the first page (rare edge case)
                m_currentPageIndex = 0;
            }
        }
    }
    
    if (m_currentPageIndex != oldIndex) {
        // v54: keep an open Zoom Window mapped onto the page that is now
        // current after finger scrolling / page jumps.
        retargetZoomWindowToCurrentPage();
        emit currentPageChanged(m_currentPageIndex);
        // Undo/redo availability may change when page changes
        emit undoAvailableChanged(canUndo());
        emit redoAvailableChanged(canRedo());
        
        // Update cursor if Highlighter tool is active (may toggle enabled/disabled)
        if (m_currentTool == ToolType::Highlighter) {
            updateHighlighterCursor();
        }
    }

}

void DocumentViewport::emitScrollFractions()
{
    if (!m_document || m_document->pageCount() == 0) {
        emit horizontalScrollChanged(0.0);
        emit verticalScrollChanged(0.0);
        return;
    }
    
    QSizeF contentSize = totalContentSize();
    qreal viewportWidth = width() / m_zoomLevel;
    qreal viewportHeight = height() / m_zoomLevel;
    
    // Calculate horizontal scroll fraction
    qreal scrollableWidth = contentSize.width() - viewportWidth;
    qreal hFraction = 0.0;
    if (scrollableWidth > 0) {
        hFraction = qBound(0.0, m_panOffset.x() / scrollableWidth, 1.0);
    }
    
    // Calculate vertical scroll fraction
    qreal scrollableHeight = contentSize.height() - viewportHeight;
    qreal vFraction = 0.0;
    if (scrollableHeight > 0) {
        vFraction = qBound(0.0, m_panOffset.y() / scrollableHeight, 1.0);
    }
    
    emit horizontalScrollChanged(hFraction);
    emit verticalScrollChanged(vFraction);
}

// ===== Pinch-zoom profiling harness (env SPEEDYNOTE_ZOOM_BENCH=1) =====
// Development-only: drives updateZoomGesture() through a scripted pinch and
// reports per-frame cost so optimisations are measured, not guessed. The
// script mirrors what a macOS trackpad pinch does: one ZoomNativeGesture per
// step (~2% scale), a synchronous paint right after each step, then the
// EndNativeGesture settle at 3.0x, then the reverse pinch back to 1.0x, and a
// second pinch-in on the now-warm cache. Output goes to stderr as [ZOOMBENCH].
// Optional env: SPEEDYNOTE_ZOOM_BENCH_BIGWIN=1 (resize to desktop-like window),
// SPEEDYNOTE_ZOOM_BENCH_PAGE=<n> (jump to page n first).
void DocumentViewport::startZoomBenchIfRequested()
{
    if (!qEnvironmentVariableIsSet("SPEEDYNOTE_ZOOM_BENCH")) {
        return;
    }
    m_benchMode = true;
    auto* poll = new QTimer(this);
    poll->setInterval(100);
    connect(poll, &QTimer::timeout, this, [this, poll]() {
        if (!m_document || m_document->pageCount() == 0 || !isVisible()
            || width() < 200 || height() < 200) {
            return;
        }
        poll->stop();
        poll->deleteLater();
        QTimer::singleShot(1500, this, [this]() { runZoomBench(); });
    });
    poll->start();
}

void DocumentViewport::runZoomBench()
{
    FILE* out = stderr;
    const QPointF center(width() * 0.5, height() * 0.45);

    if (qEnvironmentVariableIsSet("SPEEDYNOTE_ZOOM_BENCH_BIGWIN")) {
        if (QWidget* w = window()) {
            w->resize(1900, 1150);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
    }
    if (qEnvironmentVariableIsSet("SPEEDYNOTE_ZOOM_BENCH_PAGE")) {
        bool ok = false;
        const int pg = qEnvironmentVariableIntValue("SPEEDYNOTE_ZOOM_BENCH_PAGE", &ok);
        if (ok && m_document && pg >= 0 && pg < m_document->pageCount()) {
            scrollToPage(pg);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
    }

    auto resetCounters = [this]() {
        m_benchPdfRenderNs = 0;
        m_benchPdfRenders = 0;
        m_benchStagePdfNs = 0;
        m_benchStageStrokesNs = 0;
        m_benchStageObjectsNs = 0;
    };

    struct Row { qreal paint; qreal handler; qreal pdfRender; qreal stroke; };
    QVector<Row> rows;

    auto oneStep = [&](const char* tag, qreal factor, int idx) {
        resetCounters();
        QElapsedTimer ht;
        ht.start();
        updateZoomGesture(factor, center);
        const qreal handlerMs = ht.nsecsElapsed() / 1e6;
        QElapsedTimer pt;
        pt.start();
        repaint();
        const qreal paintMs = pt.nsecsElapsed() / 1e6;
        rows.append(Row{paintMs, handlerMs, m_benchPdfRenderNs / 1e6,
                        m_benchStageStrokesNs / 1e6});
        fprintf(out,
                "[ZOOMBENCH] %s %02d zoom=%.3f dpi=%.0f handler=%.2f paint=%.2f "
                "pdfRender=%.2f(%d) pdfStage=%.2f strokes=%.2f objs=%.2f\n",
                tag, idx, m_zoomLevel, effectivePdfDpi(),
                handlerMs, paintMs, m_benchPdfRenderNs / 1e6, m_benchPdfRenders,
                m_benchStagePdfNs / 1e6, m_benchStageStrokesNs / 1e6,
                m_benchStageObjectsNs / 1e6);
        fflush(out);
    };

    auto settleStep = [&](const char* tag) {
        resetCounters();
        QElapsedTimer ht;
        ht.start();
        endZoomGesture();
        const qreal handlerMs = ht.nsecsElapsed() / 1e6;
        QElapsedTimer pt;
        pt.start();
        repaint();
        const qreal paintMs = pt.nsecsElapsed() / 1e6;
        const qreal pdfRenderMs = m_benchPdfRenderNs / 1e6;
        const int pdfRenders = m_benchPdfRenders;
        const qreal strokeMs = m_benchStageStrokesNs / 1e6;
        // Wait (bounded) for any background PDF upgrades to land, then paint
        // once more to see what the settled frame costs once crisp.
        QElapsedTimer wt;
        wt.start();
        while (!m_pendingAsyncPdf.isEmpty() && wt.elapsed() < 3000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        const qreal sharpenMs = wt.nsecsElapsed() / 1e6;
        resetCounters();
        QElapsedTimer st;
        st.start();
        repaint();
        const qreal sharpPaintMs = st.nsecsElapsed() / 1e6;
        fprintf(out,
                "[ZOOMBENCH] %s zoom=%.3f dpi=%.0f handler=%.2f paint=%.2f "
                "pdfRender=%.2f(%d) strokes=%.2f sharpenWait=%.0fms pending=%d "
                "sharpPaint=%.2f\n",
                tag, m_zoomLevel, effectivePdfDpi(), handlerMs, paintMs,
                pdfRenderMs, pdfRenders, strokeMs, sharpenMs,
                int(m_pendingAsyncPdf.size()), sharpPaintMs);
        fflush(out);
    };

    auto summarize = [&](const char* label) {
        if (rows.isEmpty()) {
            return;
        }
        QVector<qreal> paints;
        qreal pdfSum = 0.0, strokeSum = 0.0, strokeMax = 0.0;
        int renders = 0;
        int over16 = 0;
        for (const Row& r : rows) {
            paints.append(r.paint);
            pdfSum += r.pdfRender;
            strokeSum += r.stroke;
            strokeMax = qMax(strokeMax, r.stroke);
            if (r.pdfRender > 0.0) {
                ++renders;
            }
            if (r.paint > 16.0) {
                ++over16;
            }
        }
        std::sort(paints.begin(), paints.end());
        qreal sum = 0.0;
        for (qreal v : paints) {
            sum += v;
        }
        const int n = paints.size();
        fprintf(out,
                "[ZOOMBENCH] summary %s frames=%d paintMs avg=%.2f p50=%.2f "
                "p90=%.2f max=%.2f over16ms=%d | pdfRenderTotal=%.0fms renders=%d | "
                "stroke avg=%.2f max=%.2f\n",
                label, n, sum / n, paints[n / 2], paints[(n * 9) / 10],
                paints[n - 1], over16, pdfSum, renders, strokeSum / n, strokeMax);
        fflush(out);
        rows.clear();
    };

    repaint();  // settled baseline frame
    fprintf(out,
            "[ZOOMBENCH] viewport=%dx%d window=%dx%d dpr=%.2f zoom=%.3f dpi=%.1f pages=%d\n",
            width(), height(), window() ? window()->width() : 0,
            window() ? window()->height() : 0, devicePixelRatioF(), m_zoomLevel,
            effectivePdfDpi(), m_document ? m_document->pageCount() : -1);
    fflush(out);

    if (qEnvironmentVariableIsSet("SPEEDYNOTE_ZOOM_BENCH_VERIFY")) {
        // v48 verification: starting a gesture at the settled zoom makes the
        // snapshot blit 1:1, so that frame must match the normal render
        // pixel-for-pixel (modulo 8-bit premultiply rounding).
        repaint();
        const QPixmap settled = grab();
        updateZoomGesture(1.0, center);
        repaint();
        const QPixmap snapFrame = grab();
        endZoomGesture();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        const QImage a = settled.toImage().convertToFormat(QImage::Format_ARGB32);
        const QImage b = snapFrame.toImage().convertToFormat(QImage::Format_ARGB32);
        int differing = 0;
        int big = 0;
        int maxDiff = 0;
        if (a.size() == b.size()) {
            for (int y = 0; y < a.height(); ++y) {
                const QRgb* ra = reinterpret_cast<const QRgb*>(a.constScanLine(y));
                const QRgb* rb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
                for (int x = 0; x < a.width(); ++x) {
                    const int d = qMax(qMax(qAbs(qRed(ra[x]) - qRed(rb[x])),
                                            qAbs(qGreen(ra[x]) - qGreen(rb[x]))),
                                       qAbs(qBlue(ra[x]) - qBlue(rb[x])));
                    if (d > 0) ++differing;
                    if (d > 16) ++big;
                    if (d > maxDiff) maxDiff = d;
                }
            }
        }
        fprintf(out,
                "[ZOOMBENCH] verify size=%dx%d/%dx%d differing=%d big=%d maxDiff=%d\n",
                a.width(), a.height(), b.width(), b.height(), differing, big, maxDiff);
        fflush(out);
        if (qEnvironmentVariableIsSet("SPEEDYNOTE_ZOOM_BENCH_VERIFY_DUMP")) {
            settled.save(QStringLiteral("/tmp/zoombench_settled.png"));
            snapFrame.save(QStringLiteral("/tmp/zoombench_gesture.png"));
        }
        QCoreApplication::quit();
        return;
    }

    const qreal inFactor = 1.02;
    const qreal startZoom = m_zoomLevel;

    for (int pass = 0; pass < 2; ++pass) {
        // Pinch IN: startZoom -> 3.0x, then release.
        int idx = 0;
        while (m_zoomLevel < 3.0 - 1e-6 && idx < 200) {
            oneStep("in ", inFactor, idx++);
        }
        settleStep("settle@3x");
        summarize(pass == 0 ? "in-cold" : "in-warm");

        // Pinch OUT: 3.0x -> startZoom, then release.
        idx = 0;
        while (m_zoomLevel > startZoom + 1e-4 && idx < 200) {
            oneStep("out", 1.0 / inFactor, idx++);
        }
        settleStep("settle@1x");
        summarize(pass == 0 ? "out-cold" : "out-warm");
    }

    fflush(out);
    QCoreApplication::quit();
}

