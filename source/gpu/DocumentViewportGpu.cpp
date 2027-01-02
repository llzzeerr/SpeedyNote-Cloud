// ============================================================================
// DocumentViewport - GPU background canvas and tile cache
// ============================================================================
// Extracted from DocumentViewport.cpp (phase 1 of the viewport split): pure
// .cpp cut of the Layer 1/2/3 GPU background and tile implementation. Member
// declarations, in-class layout and sync semantics are unchanged.
// ============================================================================

#include "../core/DocumentViewport.h"
#include "../core/DarkModeUtils.h"
#include "../layers/VectorLayer.h"
#include "../strokes/VectorStroke.h"
#include "../pdf/PdfProvider.h"
#include "GpuBackgroundScene.h"
#include "GpuRenderingStatus.h"
#include "GpuTileGeometry.h"
#ifdef SPEEDYNOTE_HAS_QUICK
#include "GpuBackgroundItem.h"
#include "GpuOverlayWidget.h"
#include <QQuickWidget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#endif

#include <QPainter>
#include <QPaintEvent>
#include <QRegion>
#include <QResizeEvent>
#include <QtMath>
#include <QThread>
#include <QAtomicInt>
#include <QElapsedTimer>
#include <QDateTime>
#include <QUuid>
#include <QImage>
#include <QTimer>
#include <QPixmap>
#include <QColor>
#include <QVector>
#include <QHash>
#include <QString>
#include <QSet>
#include <QDebug>
#include <cmath>
#include <algorithm>
#include <limits>
#include <cstdlib>
#include <cstring>
#include <mutex>

// Tight page-local bounds of a stroke's rendered ink. The stored boundingBox
// pads the centre line by baseThickness*2 for culling, which is far wider than
// the actual ribbon; dirtying the real ink (plus an antialias margin) keeps a
// commit, erase or undo from touching neighbouring tiles.
QRectF gpuStrokeInkBounds(const VectorStroke& stroke, qreal zoom, qreal dpr)
{
    if (stroke.points.isEmpty()) {
        return QRectF();
    }
    QRectF bounds = stroke.boundingBox;
    const qreal overPad = stroke.baseThickness * 2.0;
    bounds.adjust(overPad, overPad, -overPad, -overPad);
    // Antialiasing (and Catmull-Rom overshoot) spills by a couple of device
    // pixels, which is a zoom-dependent distance in page units. Keep a floor
    // so the rect never collapses at high zoom.
    const qreal scale = qMax(qreal(0.05), zoom * (dpr > 0.0 ? dpr : 1.0));
    const qreal edgePad = qMax(qreal(2.0), qreal(2.5) / scale);
    const qreal inkPad = stroke.maxHalfWidth() + edgePad;
    return bounds.adjusted(-inkPad, -inkPad, inkPad, inkPad);
}

// ============================================================================
// GPU background canvas (Layer 1)
// ============================================================================

bool DocumentViewport::gpuBackendEnvironmentAllowed() const
{
    auto normalized = [](const QByteArray& raw) {
        return raw.trimmed().toLower();
    };
    const QByteArray flag = normalized(qgetenv("SPEEDYNOTE_GPU"));
    // Unset uses the build default: release / nightly packages are built with
    // SPEEDYNOTE_GPU_DEFAULT_ON=1, CI and developer builds stay opt-in.
    bool enabled = false;
    if (flag.isEmpty()) {
#if defined(SPEEDYNOTE_GPU_DEFAULT_ON) && SPEEDYNOTE_GPU_DEFAULT_ON
        enabled = true;
#else
        enabled = false;
#endif
    } else if (flag == "0" || flag == "false" || flag == "off") {
        enabled = false;
    } else {
        enabled = true;
    }
    if (!enabled) {
        return false;
    }
    // The software scene graph cannot host QQuickWidget content reliably;
    // keep the original CPU path instead of painting a blank canvas.
    const QByteArray quickBackend = normalized(qgetenv("QT_QUICK_BACKEND"));
    const QByteArray rhiBackend = normalized(qgetenv("QSG_RHI_BACKEND"));
    if (quickBackend == "software" || rhiBackend == "software") {
        return false;
    }
    return true;
}

void DocumentViewport::syncGpuClearColor()
{
    m_gpuClearColor = m_backgroundColor;
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuCanvas) {
        m_gpuCanvas->setClearColor(m_backgroundColor);
    }
    if (m_gpuOverlay) {
        m_gpuOverlay->update();
    }
#endif
}

void DocumentViewport::addGpuHandoffStroke(const VectorStroke& stroke, int pageIndex)
{
#ifdef SPEEDYNOTE_HAS_QUICK
    if (!m_gpuCanvas || !m_gpuOverlay || !m_gpuItem || m_gpuFailed
        || m_gpuShuttingDown || m_gpuCanvas->isHidden() || !m_document
        || m_document->isEdgeless() || stroke.points.isEmpty() || pageIndex < 0) {
        return;
    }
    // Only the overlay-only pass needs the handoff: it skips static content
    // while the GPU canvas paints it. When the overlay paints the full scene
    // itself the committed stroke is already part of that picture.
    if (!m_gpuContentRenderUsable) {
        return;
    }
    GpuHandoffStroke entry;
    entry.stroke = stroke;
    entry.pageIndex = pageIndex;
    entry.minimumSync = m_gpuItem->sceneSyncCount() + 1;
    if (m_gpuHandoffStrokes.size() >= 16) {
        m_gpuHandoffStrokes.removeFirst();
    }
    m_gpuHandoffStrokes.append(entry);
    if (!m_gpuHandoffTimerArmed) {
        m_gpuHandoffTimerArmed = true;
        // Safety net: a stalled or never-started scene graph must not pin the
        // preview stroke forever. Normal frames acknowledge within a few ms.
        QTimer::singleShot(600, this, [this]() {
            m_gpuHandoffTimerArmed = false;
            if (m_gpuHandoffStrokes.isEmpty()) {
                return;
            }
            m_gpuHandoffStrokes.clear();
            if (m_gpuOverlay) {
                m_gpuOverlay->update();
            }
        });
    }
#else
    Q_UNUSED(stroke);
    Q_UNUSED(pageIndex);
#endif
}

bool DocumentViewport::eventFilter(QObject* watched, QEvent* event)
{
#ifdef SPEEDYNOTE_HAS_QUICK
    if (watched == m_gpuCanvas && event && event->type() == QEvent::Paint
        && m_gpuItem && !m_gpuHandoffStrokes.isEmpty()) {
        // A widget paint event on the QQuickWidget composes its current
        // output texture. Only frames synced after the stroke was committed
        // hold the patched tiles, so clear handoffs that frame has covered.
        const quint64 syncs = m_gpuItem->sceneSyncCount();
        bool cleared = false;
        for (int i = m_gpuHandoffStrokes.size() - 1; i >= 0; --i) {
            if (syncs >= m_gpuHandoffStrokes.at(i).minimumSync) {
                m_gpuHandoffStrokes.removeAt(i);
                cleared = true;
            }
        }
        if (cleared) {
            // Repaint the overlay right after this paint has put the new
            // canvas frame into the backing store, so dropping the duplicate
            // preview never exposes the previous frame.
            QMetaObject::invokeMethod(this, [this]() {
                if (m_gpuShuttingDown) {
                    return;
                }
                if (m_gpuOverlay) {
                    m_gpuOverlay->update();
                }
            }, Qt::QueuedConnection);
        }
    }
#endif
    return QWidget::eventFilter(watched, event);
}

void DocumentViewport::disableGpuRendering(const QString& reason)
{
    if (m_gpuFailed) {
        return;
    }
    m_gpuFailed = true;
    m_gpuContentRenderUsable = false;
    m_gpuTileContentActive = false;
    m_gpuFrameLayersValid = false;
    m_gpuSceneSignatureValid = false;
    m_gpuScrollFallbackActive = false;
    m_gpuScrollUsedFallback = false;
    m_gpuScrollDrainPending.store(false, std::memory_order_relaxed);
    m_gpuSceneDirty = true;
    m_gpuHandoffStrokes.clear();
    clearGpuTiles();
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuCanvas) {
        m_gpuCanvas->hide();
    }
    if (m_gpuOverlay) {
        m_gpuOverlay->hide();
    }
    m_gpuCoverPending.store(false, std::memory_order_relaxed);
#endif
    GpuRenderingStatus::instance().reportFallback(reason);
    update();
}

void DocumentViewport::initGpuBackgroundDeferred()
{
#ifdef SPEEDYNOTE_HAS_QUICK
    const QByteArray flag = qgetenv("SPEEDYNOTE_GPU").trimmed().toLower();
    // An explicit SPEEDYNOTE_GPU=1 wants the canvas synchronously (tests and
    // diagnostics rely on it being there right after construction). Explicit
    // =0 or a software backend still goes through the eager check so the
    // disabled reason is reported as before. Only the implicit default-on of
    // release builds is deferred to the first idle beat after a document has
    // painted its first CPU frame.
    if (!flag.isEmpty() && flag != "0" && flag != "false" && flag != "off") {
        initGpuBackgroundIfRequested();
        return;
    }
    if (!gpuBackendEnvironmentAllowed()) {
        initGpuBackgroundIfRequested();
        return;
    }
    m_gpuInitPending = true;
#else
    initGpuBackgroundIfRequested();
#endif
}

void DocumentViewport::ensureGpuBackgroundReady()
{
    if (m_gpuInitPending) {
        m_gpuInitPending = false;
        if (m_gpuWarmupTimer) {
            m_gpuWarmupTimer->stop();
        }
        if (!m_gpuCanvas && !m_gpuFailed) {
            initGpuBackgroundIfRequested();
        }
        if (m_gpuCanvas) {
            // Let paintEvent run the GPU branch once so the canvas picks up
            // the viewport geometry and the scene layers get built/showed.
            update();
        }
    }
}

void DocumentViewport::initGpuBackgroundIfRequested()
{
#ifdef SPEEDYNOTE_HAS_QUICK
    if (!gpuBackendEnvironmentAllowed()) {
        const auto normalized = [](const QByteArray& raw) {
            return raw.trimmed().toLower();
        };
        const QByteArray flag = normalized(qgetenv("SPEEDYNOTE_GPU"));
        const QByteArray quickBackend = normalized(qgetenv("QT_QUICK_BACKEND"));
        const QByteArray rhiBackend = normalized(qgetenv("QSG_RHI_BACKEND"));
        QString reason;
        if (flag == "0" || flag == "false" || flag == "off") {
            reason = QStringLiteral("SPEEDYNOTE_GPU=%1").arg(QString::fromLatin1(flag));
        } else if (quickBackend == "software" || rhiBackend == "software") {
            reason = QStringLiteral("software Qt Quick backend");
        } else {
            reason = QStringLiteral("disabled by default (SPEEDYNOTE_GPU unset)");
        }
        GpuRenderingStatus::instance().reportDisabled(reason);
        return;
    }
    auto* canvas = new QQuickWidget(this);
    canvas->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    canvas->setAttribute(Qt::WA_NoSystemBackground, true);
    // Do NOT set WA_OpaquePaintEvent on QQuickWidget: it breaks Qt Quick's
    // offscreen compositing and event forwarding on some platforms, which
    // froze the GPU background and made pen/typing input unresponsive.
    canvas->setFocusPolicy(Qt::NoFocus);
    canvas->setResizeMode(QQuickWidget::SizeRootObjectToView);
    m_gpuClearColor = m_backgroundColor;
    canvas->setClearColor(m_gpuClearColor);

    auto* item = new GpuBackgroundItem;
    item->setViewport(this);
    canvas->setContent(QUrl(), nullptr, item);
    canvas->setGeometry(rect());
    canvas->lower();
    m_gpuCanvas = canvas;
    m_gpuItem = item;

    auto* overlay = new GpuOverlayWidget(this, this);
    overlay->setGeometry(rect());
    m_gpuOverlay = overlay;
    canvas->installEventFilter(this);

    // One-frame fallback: the QQuickWidget shows an empty (black) surface until
    // the scene graph renders its first frame. While m_gpuCoverPending is set,
    // the transparent overlay above the canvas paints the cached frame layers
    // itself (see paintGpuOverlay), so the fallback is composited in the same
    // paint pass as the live ink and needs no extra widget on top. An opaque
    // cover widget is what froze the canvas once it outlived its purpose.
    m_gpuCoverPending.store(false, std::memory_order_relaxed);

    // Runtime guard: the scene graph may fail to create a GPU context or
    // fall back to a software/null renderer on a machine where the graphics
    // driver is unavailable. In that case permanently switch this viewport
    // back to the original CPU painter path instead of showing a blank
    // canvas. Signals may be emitted from a render thread, so all handling
    // is marshalled to the GUI thread and checks the current state again.
    if (QQuickWindow* qw = canvas->quickWindow()) {
        connect(qw, &QQuickWindow::sceneGraphInitialized, this, [this]() {
            QMetaObject::invokeMethod(this, [this]() {
                if (m_gpuShuttingDown || m_gpuFailed || !m_gpuCanvas) {
                    return;
                }
                QQuickWindow* window = m_gpuCanvas->quickWindow();
                QSGRendererInterface* iface = window ? window->rendererInterface() : nullptr;
                const QSGRendererInterface::GraphicsApi api =
                    iface ? iface->graphicsApi() : QSGRendererInterface::Unknown;
                if (api == QSGRendererInterface::Software
                    || api == QSGRendererInterface::Null
                    || api == QSGRendererInterface::Unknown) {
                    disableGpuRendering(QStringLiteral(
                        "scene graph initialized without a GPU backend"));
                } else {
                    GpuRenderingStatus::instance().reportEnabled(
                        GpuRenderingStatus::graphicsApiName(int(api)));
                }
            }, Qt::QueuedConnection);
        });
        connect(qw, &QQuickWindow::sceneGraphError, this,
                [this](QQuickWindow::SceneGraphError, const QString& message) {
            QMetaObject::invokeMethod(this, [this, message]() {
                if (m_gpuShuttingDown) {
                    return;
                }
                disableGpuRendering(message.isEmpty()
                    ? QStringLiteral("scene graph error") : message);
            }, Qt::QueuedConnection);
        });
        // The first rendered frame is the moment the CPU fallback can step
        // aside. QQuickWidget renders through QQuickRenderControl, whose
        // endFrame() emits afterFrameEnd; it never swaps a swapchain, so its
        // frameSwapped is not emitted at all. Hooking only frameSwapped left
        // the fallback active forever, covering the transparent overlay (so
        // live ink vanished) and freezing the canvas. Listen to both.
        auto frameRendered = [this](bool swapped) {
            if (swapped) {
                m_gpuDiagFramesSwapped.fetch_add(1, std::memory_order_relaxed);
            }
            const bool coverPending =
                m_gpuCoverPending.load(std::memory_order_relaxed);
            const bool scrollDrain =
                m_gpuScrollDrainPending.load(std::memory_order_relaxed);
            if (!coverPending && !scrollDrain) {
                return;
            }
            QMetaObject::invokeMethod(this, [this]() {
                if (m_gpuShuttingDown) {
                    return;
                }
                bool changed = false;
                if (m_gpuCoverPending.exchange(false)) {
                    changed = true;
                }
                // The scroll drain only ends once the render thread has synced
                // the settled scene itself: a frame left over from before the
                // settle must not reveal the canvas at the old scroll position.
                if (m_gpuScrollDrainPending.load(std::memory_order_relaxed)
                    && m_gpuLastSyncedSignature.load(std::memory_order_relaxed)
                        == m_gpuScrollDrainSignature) {
                    m_gpuScrollDrainPending.store(false, std::memory_order_relaxed);
                    changed = true;
                }
                if (!changed) {
                    return;
                }
                // The canvas now holds a rendered frame; repaint both layers so
                // the overlay drops its fallback and the canvas shows through.
                if (m_gpuCanvas) {
                    m_gpuCanvas->update();
                }
                if (m_gpuOverlay) {
                    m_gpuOverlay->update();
                }
                update();
            }, Qt::QueuedConnection);
        };
        connect(qw, &QQuickWindow::frameSwapped, this, [frameRendered]() {
            frameRendered(true);
        }, Qt::DirectConnection);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        connect(qw, &QQuickWindow::afterFrameEnd, this, [frameRendered]() {
            frameRendered(false);
        }, Qt::DirectConnection);
#endif
        connect(qw, &QQuickWindow::sceneGraphInvalidated, this, [this]() {
            QMetaObject::invokeMethod(this, [this]() {
                if (m_gpuShuttingDown || m_gpuFailed || !m_gpuCanvas
                    || !m_gpuCanvas->isVisible()) {
                    return;
                }
                disableGpuRendering(QStringLiteral(
                    "scene graph invalidated (device lost)"));
            }, Qt::QueuedConnection);
        });
    }

    // Stay hidden until paintEvent confirms the paged GPU path is active;
    // edgeless documents never show them.
    canvas->hide();
    overlay->hide();
#else
    GpuRenderingStatus::instance().reportDisabled(
        QStringLiteral("Qt Quick is not available in this build"));
#endif
}

bool DocumentViewport::gpuBaseInUse() const
{
    return m_gpuCanvas && m_gpuOverlay && !m_gpuFailed
        && (!m_document || !m_document->isEdgeless());
}

void DocumentViewport::paintGpuCover(QPainter& painter, const QRect& dirtyRect)
{
    // First-frame fallback painted by the overlay (see paintGpuOverlay) while
    // the canvas is shown but has not produced a frame yet: backdrop first,
    // then the cached frame layers, so the empty canvas never flashes.
    painter.fillRect(dirtyRect, m_backgroundColor);
    if (!m_gpuFrameLayersValid || m_gpuFrameLayers.isEmpty()) {
        return;
    }
    painter.save();
    painter.setClipRect(dirtyRect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QRectF clip(dirtyRect);
    for (const GpuBackgroundLayer& layer : m_gpuFrameLayers) {
        if (layer.rect.isEmpty() || !layer.rect.intersects(clip)) {
            continue;
        }
        switch (layer.kind) {
        case GpuBackgroundLayer::Kind::Solid:
            painter.fillRect(layer.rect, layer.color);
            break;
        case GpuBackgroundLayer::Kind::Texture: {
            QRectF src = layer.sourceRect;
            if (!layer.image.isNull()) {
                if (src.isEmpty()) {
                    src = QRectF(0, 0, layer.image.width(), layer.image.height());
                }
                painter.drawImage(layer.rect, layer.image, src);
            } else if (!layer.pixmap.isNull()) {
                if (src.isEmpty()) {
                    src = QRectF(0, 0, layer.pixmap.width(), layer.pixmap.height());
                }
                painter.drawPixmap(layer.rect, layer.pixmap, src);
            }
            break;
        }
        case GpuBackgroundLayer::Kind::Lines: {
            if (layer.lineSpacing <= 0.0) {
                break;
            }
            const qreal left = layer.rect.left();
            const qreal right = layer.rect.right();
            const qreal top = layer.rect.top();
            const qreal bottom = layer.rect.bottom();
            QPen pen(layer.color);
            pen.setWidthF(1.0);
            painter.setPen(pen);
            if (layer.drawVerticalLines) {
                for (qreal x = left + layer.lineStartX; x < right;
                     x += layer.lineSpacing) {
                    if (x >= left) {
                        painter.drawLine(QPointF(x, top), QPointF(x, bottom));
                    }
                }
            }
            for (qreal y = top + layer.lineStartY; y < bottom;
                 y += layer.lineSpacing) {
                if (y >= top) {
                    painter.drawLine(QPointF(left, y), QPointF(right, y));
                }
            }
            break;
        }
        }
    }
    painter.restore();
}

DocumentViewport::GpuDiagStats DocumentViewport::gpuDiagStats() const
{
    GpuDiagStats stats;
    stats.paintEvents = m_gpuDiagPaintEvents;
    stats.overlayPaints = m_gpuDiagOverlayPaints;
    stats.framesSwapped = m_gpuDiagFramesSwapped.load(std::memory_order_relaxed);
    stats.tileBuilds = m_gpuTileBuilds;
    stats.tileBuildCalls = m_gpuDiagTileBuildCalls;
    stats.tileBuildNs = m_gpuDiagTileBuildNs;
    stats.sceneBuildCalls = m_gpuDiagSceneBuildCalls;
    stats.sceneBuildNs = m_gpuDiagSceneBuildNs;
    stats.firstShowCount = m_gpuDiagFirstShowCount;
    stats.firstShowNs = m_gpuDiagFirstShowNs;
    stats.tileStrokeNs = m_gpuDiagTileStrokeNs;
    stats.tileObjectNs = m_gpuDiagTileObjectNs;
    stats.tileSetupNs = m_gpuDiagTileSetupNs;
    stats.tileEditNs = m_gpuDiagTileEditNs;
    stats.tileEditCalls = m_gpuDiagTileEditCalls;
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuItem) {
        stats.sceneSyncs = m_gpuItem->sceneSyncCount();
        stats.sceneSyncNs = m_gpuItem->sceneSyncNs();
        stats.textureUploads = m_gpuItem->textureUploadCount();
    }
#endif
    return stats;
}

void DocumentViewport::syncGpuChildrenGeometry()
{
#ifdef SPEEDYNOTE_HAS_QUICK
    // The Quick canvas is allowed to stay larger than the viewport: the
    // parent widget clips it, layer rects are in viewport coordinates starting
    // at its top-left, and only growth needs a new scene-graph surface.
    // Resizing on every shrink made QQuickWidget rebuild its window surface
    // and re-sync the scene graph (~1-3 ms per resize step in the benchmark)
    // for no visual benefit. The overlay stays exact-sized because it paints
    // in its own coordinates.
    if (m_gpuCanvas && !m_gpuCanvas->geometry().contains(rect())) {
        m_gpuCanvas->setGeometry(rect());
    }
    if (m_gpuOverlay && m_gpuOverlay->geometry() != rect()) {
        m_gpuOverlay->setGeometry(rect());
    }
#endif
}

QPixmap DocumentViewport::resolveGpuPdfPixmap(Page* page, qreal dpi)
{
    if (!m_document || !page || page->pdfPageNumber < 0) {
        return QPixmap();
    }
    PdfProvider* prov = m_document->providerForSource(page->pdfSourceId);
    if (!prov || !prov->isValid()) {
        return QPixmap();
    }
    const int resolvedPage = m_document->resolveSourcePageIndex(
        page->pdfSourceId, page->pdfPageNumber);
    if (resolvedPage < 0 || resolvedPage >= prov->pageCount()) {
        return QPixmap();
    }

    QPixmap pdfPixmap;
    if (isScrolling()) {
        pdfPixmap = lookupCachedPdfPage(page->pdfSourceId, page->pdfPageNumber, dpi);
        if (pdfPixmap.isNull()) {
            pdfPixmap = lookupAnyCachedPdfPage(page->pdfSourceId, page->pdfPageNumber);
        }
    } else {
        pdfPixmap = lookupCachedPdfPage(page->pdfSourceId, page->pdfPageNumber, dpi);
        if (pdfPixmap.isNull()) {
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
    return pdfPixmap;
}

QVector<GpuBackgroundLayer> DocumentViewport::buildGpuBackgroundLayers(qreal dpr)
{
    QVector<GpuBackgroundLayer> layers;
    auto addSolid = [&layers](const QRectF& rect, const QColor& color) {
        if (rect.isEmpty()) return;
        GpuBackgroundLayer layer;
        layer.kind = GpuBackgroundLayer::Kind::Solid;
        layer.rect = rect;
        layer.color = color;
        layers.append(layer);
    };

    // The viewport backdrop behind/around pages.
    addSolid(QRectF(rect()), m_backgroundColor);

    if (!m_document || m_document->isEdgeless()) {
        return layers;
    }

    const QRectF viewportRect(rect());
    const QVector<int> visible = visiblePages();
    for (int pageIdx : visible) {
        Page* page = m_document->page(pageIdx);
        if (!page) continue;

        const QPointF pos = pagePosition(pageIdx);
        auto mapPageRect = [this, &pos](const QRectF& local) {
            return QRectF((pos.x() + local.x() - m_panOffset.x()) * m_zoomLevel,
                          (pos.y() + local.y() - m_panOffset.y()) * m_zoomLevel,
                          local.width() * m_zoomLevel,
                          local.height() * m_zoomLevel);
        };
        const QRectF pageLocal(0.0, 0.0, page->size.width(), page->size.height());
        const QRectF pageVp = mapPageRect(pageLocal);
        if (pageVp.isEmpty()) continue;

        // Paper colour is always drawn, even when a PDF/texture covers it.
        addSolid(pageVp, paperColorForPage(page));

        if (pageVp.intersects(viewportRect)) {
            switch (page->backgroundType) {
            case Page::BackgroundType::PDF: {
                if (page->pdfPageNumber >= 0) {
                    const qreal dpi = effectivePdfDpi();
                    QPixmap pdfPixmap = resolveGpuPdfPixmap(page, dpi);
                    if (!pdfPixmap.isNull()) {
                        const QString textureKey = QStringLiteral("pdf:%1:%2:%3:%4:%5")
                            .arg(page->pdfSourceId)
                            .arg(page->pdfPageNumber)
                            .arg(dpi, 0, 'f', 2)
                            .arg(m_isDarkMode ? 1 : 0)
                            .arg(QString::number(pdfPixmap.cacheKey()));
                        if (page->hasPdfMargins() || page->hasPdfGaps()) {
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
                                if (src.width() <= 0.0 || src.height() <= 0.0) continue;
                                GpuBackgroundLayer layer;
                                layer.kind = GpuBackgroundLayer::Kind::Texture;
                                layer.rect = mapPageRect(seg.pageRect);
                                layer.pixmap = pdfPixmap;
                                layer.sourceRect = src;
                                layer.textureKey = textureKey;
                                layer.textureGroup = textureKey;
                                layers.append(layer);
                            }
                        } else {
                            const QRectF targetLocal = pageLocal;
                            GpuBackgroundLayer layer;
                            layer.kind = GpuBackgroundLayer::Kind::Texture;
                            layer.rect = mapPageRect(targetLocal);
                            layer.pixmap = pdfPixmap;
                            layer.textureKey = textureKey;
                            layers.append(layer);
                        }
                    }
                }
                break;
            }
            case Page::BackgroundType::Custom: {
                if (!page->customBackground.isNull()) {
                    GpuBackgroundLayer layer;
                    layer.kind = GpuBackgroundLayer::Kind::Texture;
                    layer.rect = pageVp;
                    layer.pixmap = page->customBackground;
                    layer.textureKey = QStringLiteral("custom:%1:%2")
                        .arg(QString::number(page->customBackground.cacheKey()))
                        .arg(m_isDarkMode ? 1 : 0);
                    layers.append(layer);
                }
                break;
            }
            case Page::BackgroundType::Grid: {
                const qreal spacing = page->gridSpacing * m_zoomLevel;
                if (spacing > 0.0) {
                    GpuBackgroundLayer layer;
                    layer.kind = GpuBackgroundLayer::Kind::Lines;
                    layer.rect = pageVp;
                    layer.color = page->gridColor;
                    layer.drawVerticalLines = true;
                    layer.lineSpacing = spacing;
                    layer.lineStartX = spacing;
                    layer.lineStartY = spacing;
                    layers.append(layer);
                }
                break;
            }
            case Page::BackgroundType::Lines: {
                const qreal spacing = page->lineSpacing * m_zoomLevel;
                if (spacing > 0.0) {
                    GpuBackgroundLayer layer;
                    layer.kind = GpuBackgroundLayer::Kind::Lines;
                    layer.rect = pageVp;
                    layer.color = page->gridColor;
                    layer.drawVerticalLines = false;
                    layer.lineSpacing = spacing;
                    layer.lineStartY = spacing;
                    layers.append(layer);
                }
                break;
            }
            case Page::BackgroundType::None:
                break;
            }
        }
    }

    // Layer 2/3: static ink/text/objects as document-space GPU tiles,
    // composited above every page background once the page loop finishes.
    if (gpuTileContentUsable()) {
        layers += buildGpuTileLayers(dpr);
    }
    return layers;
}

namespace {
void gpuSignatureMix(quint64& hash, quint64 value)
{
    hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
}

quint64 gpuSignatureReal(qreal value)
{
    return quint64(qRound64(value * 256.0));
}
}

quint64 DocumentViewport::computeGpuSceneStructuralSignature(qreal dpr)
{
    quint64 hash = 0xcbf29ce484222325ULL;
    gpuSignatureMix(hash, quint64(width()));
    gpuSignatureMix(hash, quint64(height()));
    gpuSignatureMix(hash, gpuSignatureReal(m_zoomLevel));
    gpuSignatureMix(hash, gpuSignatureReal(m_panOffset.x()));
    gpuSignatureMix(hash, gpuSignatureReal(m_panOffset.y()));
    gpuSignatureMix(hash, quint64(qRound64(dpr * 1024.0)));
    gpuSignatureMix(hash, m_isDarkMode ? 1u : 0u);
    gpuSignatureMix(hash, quint64(m_backgroundColor.rgba()));
    gpuSignatureMix(hash, m_documentGeneration);
    gpuSignatureMix(hash, quint64(reinterpret_cast<quintptr>(m_document)));
    gpuSignatureMix(hash, quint64(static_cast<int>(m_layoutMode)));
    gpuSignatureMix(hash, gpuTileContentUsable() ? 1u : 0u);
    gpuSignatureMix(hash, isScrolling() ? 1u : 0u);
    if (m_document) {
        gpuSignatureMix(hash, m_document->isEdgeless() ? 1u : 0u);
        gpuSignatureMix(hash, quint64(m_document->pageCount()));
        const QVector<int> visible = visiblePages();
        gpuSignatureMix(hash, quint64(visible.size()));
        for (int pageIdx : visible) {
            Page* page = m_document->page(pageIdx);
            if (!page) {
                continue;
            }
            gpuSignatureMix(hash, quint64(pageIdx) + 1);
            gpuSignatureMix(hash, quint64(reinterpret_cast<quintptr>(page)));
            const QPointF pos = pagePosition(pageIdx);
            gpuSignatureMix(hash, gpuSignatureReal(pos.x()));
            gpuSignatureMix(hash, gpuSignatureReal(pos.y()));
            gpuSignatureMix(hash, gpuSignatureReal(page->size.width()));
            gpuSignatureMix(hash, gpuSignatureReal(page->size.height()));
            gpuSignatureMix(hash, quint64(static_cast<int>(page->backgroundType)));
            gpuSignatureMix(hash, quint64(paperColorForPage(page).rgba()));
            gpuSignatureMix(hash, quint64(page->gridColor.rgba()));
            gpuSignatureMix(hash, gpuSignatureReal(page->gridSpacing));
            gpuSignatureMix(hash, gpuSignatureReal(page->lineSpacing));
            gpuSignatureMix(hash, quint64(page->pdfPageNumber + 2));
            gpuSignatureMix(hash, quint64(qHash(page->pdfSourceId)));
            gpuSignatureMix(hash, quint64(qHash(page->customBackground.cacheKey())));
            gpuSignatureMix(hash, page->customBackground.isNull() ? 1u : 0u);
            if (page->backgroundType == Page::BackgroundType::PDF
                && page->pdfPageNumber >= 0) {
                const QRectF content = page->pdfContentRect();
                gpuSignatureMix(hash, gpuSignatureReal(content.x()));
                gpuSignatureMix(hash, gpuSignatureReal(content.y()));
                gpuSignatureMix(hash, gpuSignatureReal(content.width()));
                gpuSignatureMix(hash, gpuSignatureReal(content.height()));
                gpuSignatureMix(hash, quint64(page->pdfGaps.size()));
                for (const Page::PdfGap& gap : page->pdfGaps) {
                    gpuSignatureMix(hash, gpuSignatureReal(gap.y));
                    gpuSignatureMix(hash, gpuSignatureReal(gap.height));
                }
                QPixmap pdfPixmap = resolveGpuPdfPixmap(page, effectivePdfDpi());
                gpuSignatureMix(hash, quint64(pdfPixmap.cacheKey()));
                gpuSignatureMix(hash, pdfPixmap.isNull() ? 1u : 0u);
            }
        }
    } else {
        gpuSignatureMix(hash, 0x5eedULL);
    }
    return hash;
}

quint64 DocumentViewport::computeGpuSceneSignature(qreal dpr)
{
    quint64 hash = computeGpuSceneStructuralSignature(dpr);
    if (m_document) {
        // Content revisions decide whether the cached tiles/layers still match
        // the document. Kept separate from the structural hash so a tile patch
        // can prove nothing else changed and skip the full rebuild.
        const QVector<int> visible = visiblePages();
        for (int pageIdx : visible) {
            Page* page = m_document->page(pageIdx);
            if (!page) {
                continue;
            }
            gpuSignatureMix(hash, quint64(pageIdx) + 1);
            gpuSignatureMix(hash, page->contentRevision);
        }
    }
    return hash;
}

void DocumentViewport::noteGpuSceneBuilt(qreal dpr)
{
    m_gpuFrameStructuralSignature = computeGpuSceneStructuralSignature(dpr);
    m_gpuFramePageRevisions.clear();
    m_gpuTilePatchedDirty.clear();
    m_gpuTilePatchedKeys.clear();
    if (m_document) {
        const QVector<int> visible = visiblePages();
        for (int pageIdx : visible) {
            Page* page = m_document->page(pageIdx);
            if (page) {
                m_gpuFramePageRevisions.insert(pageIdx, page->contentRevision);
            }
        }
    }
}

QVector<GpuBackgroundLayer> DocumentViewport::gpuSceneLayers(qreal dpr)
{
    const quint64 signature = computeGpuSceneSignature(dpr);
    if (m_gpuFrameLayersValid
        && signature == m_gpuFrameLayersSignature
        && qFuzzyCompare(dpr + 1.0, m_gpuFrameLayersDpr + 1.0)) {
        // Record which scene the render thread just synced, so the overlay can
        // tell when a frame built after a scroll settle has been presented.
        m_gpuLastSyncedSignature.store(signature, std::memory_order_relaxed);
        return m_gpuFrameLayers;
    }
    QVector<GpuBackgroundLayer> layers = buildGpuBackgroundLayers(dpr);
    m_gpuFrameLayers = layers;
    m_gpuFrameLayersSignature = signature;
    m_gpuFrameLayersDpr = dpr;
    m_gpuFrameLayersValid = true;
    m_gpuSceneSignature = signature;
    m_gpuSceneSignatureValid = true;
    m_gpuLastSyncedSignature.store(signature, std::memory_order_relaxed);
    // updatePaintNode() calls this from the render thread; keep the revision
    // bookkeeping on the GUI thread only (a missing note merely costs one
    // extra rebuild on the next edit).
    if (QThread::currentThread() == thread()) {
        noteGpuSceneBuilt(dpr);
    }
    return layers;
}

bool DocumentViewport::gpuSceneLayersValidAfterTilePatches(qreal dpr)
{
    if (!m_gpuFrameLayersValid || !m_gpuSceneSignatureValid) {
        return false;
    }
    if (m_document) {
        // Every visible page must still be at the revision the cached layers
        // reflect: baked by the last full build or advanced by
        // publishGpuTilePatches(). Any other edit needs a full rebuild.
        const QVector<int> visible = visiblePages();
        for (int pageIdx : visible) {
            Page* page = m_document->page(pageIdx);
            if (!page) {
                continue;
            }
            if (!m_gpuFramePageRevisions.contains(pageIdx)
                || m_gpuFramePageRevisions.value(pageIdx) != page->contentRevision) {
                return false;
            }
        }
    }
    return computeGpuSceneStructuralSignature(dpr) == m_gpuFrameStructuralSignature;
}

void DocumentViewport::publishGpuTilePatches(Page* page, int pageIndex,
                                             const QRectF& pageLocalDirty,
                                             const QVector<QString>& patchedTiles)
{
    if (!page || patchedTiles.isEmpty()) {
        return;
    }
    // Remember which dirty regions/tiles have been patched into tiles since
    // the last build, whether or not the cached scene layers can be kept.
    QRectF patchedRect = m_gpuTilePatchedDirty.value(pageIndex);
    patchedRect = patchedRect.isNull() ? pageLocalDirty
                                       : patchedRect.united(pageLocalDirty);
    m_gpuTilePatchedDirty.insert(pageIndex, patchedRect);
    QSet<QString>& patchedKeys = m_gpuTilePatchedKeys[pageIndex];
    for (const QString& tileKey : patchedTiles) {
        patchedKeys.insert(tileKey);
    }

    // The cached layers may only skip a rebuild when every edit this page
    // recorded since the last build is covered by tiles patched since then; an
    // edit that only marked the page dirty (no tile patch) still needs the
    // full build.
    const bool allChangesPatched = !page->gpuDirtyAll && page->gpuDirtyRectValid
        && page->gpuDirtyRect == patchedRect;
    const quint64 newRevision = page->contentRevision;

    // The tiles patched by this call match the new revision right away.
    for (const QString& tileKey : patchedTiles) {
        auto tileIt = m_gpuTiles.find(tileKey);
        if (tileIt != m_gpuTiles.end()) {
            tileIt->pageRevision = newRevision;
        }
    }

    // Every cached/visible tile intersecting the patched region must have been
    // patched since the last build; otherwise its pixels would stay stale
    // while the page-level revision claims the cache is current.
    if (allChangesPatched) {
        for (const GpuBackgroundLayer& layer : m_gpuFrameLayers) {
            if (layer.kind != GpuBackgroundLayer::Kind::Texture
                || layer.textureGroup.isEmpty()
                || patchedKeys.contains(layer.textureGroup)) {
                continue;
            }
            auto it = m_gpuTiles.constFind(layer.textureGroup);
            if (it == m_gpuTiles.constEnd()) {
                continue;
            }
            if (it->pageIndex == pageIndex && it->pageRevision != newRevision
                && it->pageLocalRect.intersects(patchedRect)) {
                return;  // stale tile inside the dirty region: full rebuild
            }
        }
    }

    if (!allChangesPatched || !m_gpuFrameLayersValid
        || !m_gpuSceneSignatureValid) {
        return;
    }

    // Tiles outside the patched region were never touched, so their pixels are
    // valid for the new revision exactly as a buildGpuTileLayers() pass would
    // have stamped them. Tiles patched in earlier steps are valid as well.
    // Advancing them keeps the next patch from rebuilding them.
    for (auto it = m_gpuTiles.begin(); it != m_gpuTiles.end(); ++it) {
        GpuTileEntry& entry = it.value();
        if (entry.pageIndex != pageIndex || entry.pageRevision == newRevision
            || entry.pageLocalRect.isNull()) {
            continue;
        }
        if (patchedKeys.contains(entry.structuralKey)
            || !entry.pageLocalRect.intersects(patchedRect)) {
            entry.pageRevision = newRevision;
        }
    }

    // Refresh the cached layer list for every tile patched since the build.
    // Only those layers change; every other layer keeps its QSG node and
    // cached texture, so the render thread has nothing new to upload for them.
    // Work on a shallow copy and swap it in, matching how a full rebuild
    // publishes its list, so a scene-graph sync never sees a half-mutated
    // vector.
    QVector<GpuBackgroundLayer> updated = m_gpuFrameLayers;
    for (GpuBackgroundLayer& layer : updated) {
        if (layer.kind != GpuBackgroundLayer::Kind::Texture
            || layer.textureGroup.isEmpty()
            || !patchedKeys.contains(layer.textureGroup)) {
            continue;
        }
        auto it = m_gpuTiles.find(layer.textureGroup);
        if (it == m_gpuTiles.end()) {
            continue;
        }
        layer.image = it->image;
        layer.textureKey = it->textureKey;
    }
    m_gpuFrameLayers = updated;
    // The cached layers now reflect the page's new revision. paintEvent()
    // verifies the structural signature still matches before trusting them.
    m_gpuFramePageRevisions.insert(pageIndex, newRevision);
}

bool DocumentViewport::gpuTileContentUsable() const
{
    if (!gpuBaseInUse() || !m_document || m_document->isEdgeless()) {
        return false;
    }
    // Pinch/zoom gestures use their own cached-frame fast path; selection,
    // dragging and inline editing hide or move content away from the static
    // tile raster, so those states stay on the CPU overlay painter.
    if (m_gesture.isActive() || m_zoomGestureActive) {
        return false;
    }
    if (m_lassoSelection.isValid() || m_isDrawingLasso || m_isDrawingEraserLasso) {
        return false;
    }
    if (m_isDraggingObjects || m_isResizingObject || m_skipSelectedObjectRendering) {
        return false;
    }
    if (m_inlineEditSession.active) {
        return false;
    }
    return true;
}

qreal DocumentViewport::gpuPixelRatio() const
{
#ifdef SPEEDYNOTE_HAS_QUICK
    if (m_gpuCanvas && m_gpuCanvas->quickWindow()) {
        const qreal dpr = m_gpuCanvas->quickWindow()->effectiveDevicePixelRatio();
        if (dpr > 0.0) {
            return dpr;
        }
    }
#endif
    return devicePixelRatioF();
}

QString DocumentViewport::gpuTileStructuralKey(Page* page, int pageIndex, int col,
                                               int row, int scaleKey) const
{
    const QString pageId = (page && !page->uuid.isEmpty())
        ? page->uuid : QString::number(pageIndex);
    const qreal pageW = page ? page->size.width() : 0.0;
    const qreal pageH = page ? page->size.height() : 0.0;
    return QStringLiteral("%1:%2:%3x%4:%5:%6:%7:%8")
        .arg(m_documentGeneration)
        .arg(pageId)
        .arg(pageW, 0, 'f', 2)
        .arg(pageH, 0, 'f', 2)
        .arg(scaleKey)
        .arg(col)
        .arg(row)
        .arg(m_isDarkMode ? 1 : 0);
}

namespace {
constexpr int kGpuTilePixels = 512;
constexpr int kGpuTileScaleQuantization = 1000;
constexpr int kMaxGpuTileCacheEntries = 96;
constexpr qint64 kMaxGpuTileCacheBytes = qint64(48) * 1024 * 1024;
// Logical tile pitch (page units) for a raster scale. Up to 512 logical pixels
// so a page needs few textures, and snapped so every tile spans a whole number
// of device pixels: tile borders then land on exact pixel boundaries, which
// lets buildGpuTileLayers() rasterise a group of tiles in one pass and slice
// them without sub-pixel drift, and keeps patchGpuTilesWithPageContent()'s
// snapped pixel clear exact.
qreal gpuTileLogicalForScale(qreal rasterScale)
{
    if (rasterScale <= 0.0) {
        return 0.0;
    }
    const qreal logical = qMin(qreal(512.0),
                               qreal(kGpuTilePixels) / rasterScale);
    if (logical <= 0.0) {
        return 0.0;
    }
    qreal pitchPx = qRound(logical * rasterScale);
    pitchPx = qBound(qreal(1.0), pitchPx, qreal(kGpuTilePixels));
    return pitchPx / rasterScale;
}
constexpr qreal kGpuTileMinScale = 0.05;
constexpr qreal kGpuTileMaxScale = 64.0;

// Free-list for GPU tile-group rasters. Every zoom step / scroll rebuild used
// to allocate a fresh multi-megabyte QImage (malloc -> mmap -> thousands of
// first-touch page faults) and free the previous one a frame later; recycling
// the pixel buffers keeps them mapped. Slots are handed out when the requested
// group rect fits inside their stride/rows, so a buffer allocated at a higher
// zoom level is reused at lower zoom levels without touching the kernel.
struct GpuRasterPool {
    struct Slot {
        uchar* data = nullptr;
        int stride = 0;
        int rows = 0;
        qint64 capacityBytes() const { return qint64(stride) * rows; }
        bool canHold(int w, int h) const {
            return data && stride >= w * 4 && rows >= h;
        }
    };
    std::mutex mutex;
    QVector<Slot> freeSlots;
    qint64 freeBytes = 0;
    static constexpr qint64 kMaxPooledBytes = 12 * 1024 * 1024;

    Slot acquire(int w, int h)
    {
        std::lock_guard<std::mutex> lock(mutex);
        int best = -1;
        for (int i = 0; i < freeSlots.size(); ++i) {
            const Slot& s = freeSlots.at(i);
            if (s.canHold(w, h)
                && (best < 0
                    || s.capacityBytes() < freeSlots.at(best).capacityBytes())) {
                best = i;
            }
        }
        if (best >= 0) {
            Slot s = freeSlots.takeAt(best);
            freeBytes -= s.capacityBytes();
            return s;
        }
        Slot s;
        s.stride = w * 4;
        s.rows = h;
        s.data = static_cast<uchar*>(std::malloc(size_t(s.stride) * size_t(s.rows)));
        if (!s.data) {
            s.stride = 0;
            s.rows = 0;
        }
        return s;
    }

    void recycle(Slot s)
    {
        if (!s.data) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (freeBytes + s.capacityBytes() <= kMaxPooledBytes) {
            freeBytes += s.capacityBytes();
            freeSlots.append(s);
        } else {
            std::free(s.data);
        }
    }
};

GpuRasterPool& gpuRasterPool()
{
    // Intentionally never destroyed: tile views may be released from the
    // render thread while the application is tearing down.
    static GpuRasterPool* pool = new GpuRasterPool;
    return *pool;
}

// Backing store shared by the tile views sliced out of one GPU tile-group
// raster. The group image is uploaded tile by tile; the views write nothing,
// so slicing them out costs no copy at all, and the QImage cleanup hook keeps
// the group raster alive exactly as long as any view (or a texture still
// holding one) references it. The pixel buffer belongs to the pool slot; in
// the malloc-failure fallback `image` owns it instead.
struct SharedTileRaster {
    QImage image;
    QAtomicInt refCount {0};
    qint64 bytes = 0;
    GpuRasterPool::Slot slot;
};

void releaseSharedTileRaster(void* info)
{
    auto* backing = static_cast<SharedTileRaster*>(info);
    // QAtomicInt::deref() returns true while references remain; only the
    // last view to go away (false) owns the deletion.
    if (!backing->refCount.deref()) {
        gpuRasterPool().recycle(backing->slot);
        delete backing;
    }
}

}

void DocumentViewport::clearGpuTiles()
{
    m_gpuTiles.clear();
    m_gpuContentPendingRegion = QRegion();
    m_gpuTileContentActive = false;
    m_gpuFrameLayers.clear();
    m_gpuFrameLayersValid = false;
    m_gpuSceneSignatureValid = false;
    m_gpuSceneDirty = true;
    m_gpuTilePatchedDirty.clear();
    m_gpuTilePatchedKeys.clear();
}

void DocumentViewport::evictGpuTiles(quint64 frameSerial)
{
    auto entryBytes = [](const GpuTileEntry& entry) -> qint64 {
        return entry.sharedRasterKey ? qint64(0) : entry.image.sizeInBytes();
    };
    qint64 totalBytes = 0;
    QSet<const void*> countedBackings;
    for (auto it = m_gpuTiles.constBegin(); it != m_gpuTiles.constEnd(); ++it) {
        const GpuTileEntry& entry = it.value();
        totalBytes += entryBytes(entry);
        if (entry.sharedRasterKey && !countedBackings.contains(entry.sharedRasterKey)) {
            countedBackings.insert(entry.sharedRasterKey);
            totalBytes += entry.sharedRasterBytes;
        }
    }
    while (m_gpuTiles.size() > kMaxGpuTileCacheEntries
           || totalBytes > kMaxGpuTileCacheBytes) {
        auto oldest = m_gpuTiles.end();
        for (auto it = m_gpuTiles.begin(); it != m_gpuTiles.end(); ++it) {
            if (it.value().lastUsed == frameSerial) {
                continue;  // used by the frame currently being prepared
            }
            if (oldest == m_gpuTiles.end()
                || it.value().lastUsed < oldest.value().lastUsed) {
                oldest = it;
            }
        }
        if (oldest == m_gpuTiles.end()) {
            break;  // every cached tile is on screen
        }
        totalBytes -= entryBytes(oldest.value());
        if (oldest.value().sharedRasterKey) {
            const void* key = oldest.value().sharedRasterKey;
            bool stillShared = false;
            for (auto it = m_gpuTiles.constBegin(); it != m_gpuTiles.constEnd(); ++it) {
                if (it == oldest) continue;
                if (it.value().sharedRasterKey == key) {
                    stillShared = true;
                    break;
                }
            }
            if (!stillShared) {
                totalBytes -= oldest.value().sharedRasterBytes;
            }
        }
        m_gpuTiles.erase(oldest);
        ++m_gpuTileEvictions;
    }
}

void DocumentViewport::renderGpuTileContentInto(QPainter& painter, Page* page,
                                                int pageIndex,
                                                const QRectF& tileRect)
{
    if (!m_document || !page) {
        return;
    }
    const bool prevOverlay = m_gpuOverlayPass;
    const bool prevSkip = m_gpuSkipStaticContent;
    const bool prevContentOnly = m_gpuContentOnlyPass;
    const bool prevTileActive = m_gpuTileRenderActive;
    const QRectF prevTileRect = m_gpuTileRenderRect;

    m_gpuOverlayPass = false;
    m_gpuSkipStaticContent = false;
    m_gpuContentOnlyPass = true;
    m_gpuTileRenderActive = true;
    m_gpuTileRenderRect = tileRect;
    renderPage(painter, page, pageIndex);

    m_gpuOverlayPass = prevOverlay;
    m_gpuSkipStaticContent = prevSkip;
    m_gpuContentOnlyPass = prevContentOnly;
    m_gpuTileRenderActive = prevTileActive;
    m_gpuTileRenderRect = prevTileRect;
}

QVector<GpuBackgroundLayer> DocumentViewport::buildGpuTileLayers(qreal dpr)
{
    struct TileBuildTimer {
        DocumentViewport* self;
        QElapsedTimer timer;
        explicit TileBuildTimer(DocumentViewport* s) : self(s) { timer.start(); }
        ~TileBuildTimer() {
            ++self->m_gpuDiagTileBuildCalls;
            self->m_gpuDiagTileBuildNs += timer.nsecsElapsed();
        }
    } tileBuildTimer(this);
    QVector<GpuBackgroundLayer> layers;
    if (!m_document || m_document->isEdgeless() || m_document->pageCount() == 0
        || width() <= 0 || height() <= 0 || m_zoomLevel <= 0.0) {
        m_gpuContentPendingRegion = QRegion();
        m_gpuTileContentActive = false;
        return layers;
    }

    const qreal baseDpr = dpr > 0.0 ? dpr : devicePixelRatioF();
    const qreal effectiveScale = qBound(kGpuTileMinScale,
                                        baseDpr * m_zoomLevel,
                                        kGpuTileMaxScale);
    const int scaleKey = qMax(1, qRound(effectiveScale
                                        * qreal(kGpuTileScaleQuantization)));
    const qreal rasterScale = qreal(scaleKey)
        / qreal(kGpuTileScaleQuantization);
    if (rasterScale <= 0.0) {
        m_gpuContentPendingRegion = QRegion();
        m_gpuTileContentActive = false;
        return layers;
    }
    const qreal tileLogical = gpuTileLogicalForScale(rasterScale);
    if (tileLogical <= 0.0) {
        m_gpuContentPendingRegion = QRegion();
        m_gpuTileContentActive = false;
        return layers;
    }

    const QRectF viewportRect(rect());
    const QRectF visibleDoc = visibleRect();
    const QRegion pendingRegion = m_gpuContentPendingRegion;
    const QRect pendingBounds = pendingRegion.boundingRect();
    const bool pendingIsLocal = !pendingRegion.isEmpty()
        && qint64(pendingBounds.width()) * pendingBounds.height()
            <= qint64(width()) * height() * 3 / 4;
    const qreal invZoom = 1.0 / m_zoomLevel;
    const quint64 frameSerial = ++m_gpuTileFrameSerial;

    const QVector<int> visible = visiblePages();
    for (int pageIdx : visible) {
        Page* page = m_document->page(pageIdx);
        if (!page || page->size.width() <= 0.0 || page->size.height() <= 0.0) {
            continue;
        }
        const QPointF pos = pagePosition(pageIdx);
        const QRectF pageLocal(0.0, 0.0, page->size.width(), page->size.height());
        const QRectF pageVp((pos.x() - m_panOffset.x()) * m_zoomLevel,
                            (pos.y() - m_panOffset.y()) * m_zoomLevel,
                            page->size.width() * m_zoomLevel,
                            page->size.height() * m_zoomLevel);
        if (!pageVp.intersects(viewportRect)) {
            continue;
        }
        const QRectF visibleLocal =
            visibleDoc.translated(-pos).intersected(pageLocal);
        if (visibleLocal.isEmpty()) {
            continue;
        }

        QRectF dirtyPageLocal;
        bool pageDirtyKnown = false;
        if (!page->gpuDirtyAll && page->gpuDirtyRectValid) {
            dirtyPageLocal = page->gpuDirtyRect;
            pageDirtyKnown = true;
        }
        if (pendingIsLocal) {
            QRectF fromPending;
            for (const QRect& r : pendingRegion) {
                const QRectF local(
                    r.x() * invZoom + m_panOffset.x() - pos.x(),
                    r.y() * invZoom + m_panOffset.y() - pos.y(),
                    r.width() * invZoom, r.height() * invZoom);
                fromPending = fromPending.isNull()
                    ? local : fromPending.united(local);
            }
            if (!fromPending.isNull()) {
                dirtyPageLocal = dirtyPageLocal.isNull()
                    ? fromPending : dirtyPageLocal.united(fromPending);
                pageDirtyKnown = true;
            }
        }
        if (page->gpuDirtyAll) {
            // Unknown change extent (plain markPageDirty): rebuild every
            // visible tile of this page, ignoring any incidental repaint area.
            dirtyPageLocal = QRectF();
            pageDirtyKnown = false;
        }

        const quint64 pageRevision = page->contentRevision;
        const qreal eps = 1e-6;
        const int colStart = qFloor((visibleLocal.left() + eps) / tileLogical);
        const int colEnd = qFloor((visibleLocal.right() - eps) / tileLogical);
        const int rowStart = qFloor((visibleLocal.top() + eps) / tileLogical);
        const int rowEnd = qFloor((visibleLocal.bottom() - eps) / tileLogical);

        struct TilePlan {
            int col = 0;
            int row = 0;
            QString key;
            QRectF tileRect;
            QRectF tileVp;
            int pxW = 0;
            int pxH = 0;
            bool valid = false;
            bool pending = false;
            QImage image;
            QString textureKey;
        };
        QVector<TilePlan> plans;

        // First pass: classify cached vs needing rasterisation, reuse valid
        // tiles and collect every visible tile in row-major order.
        for (int row = rowStart; row <= rowEnd; ++row) {
            for (int col = colStart; col <= colEnd; ++col) {
                const QRectF gridRect(col * tileLogical, row * tileLogical,
                                      tileLogical, tileLogical);
                const QRectF tileRect = gridRect.intersected(pageLocal);
                if (tileRect.isEmpty()) {
                    continue;
                }
                const QRectF tileVp(
                    (pos.x() + tileRect.x() - m_panOffset.x()) * m_zoomLevel,
                    (pos.y() + tileRect.y() - m_panOffset.y()) * m_zoomLevel,
                    tileRect.width() * m_zoomLevel,
                    tileRect.height() * m_zoomLevel);
                if (!tileVp.intersects(viewportRect)) {
                    continue;
                }

                const QString key =
                    gpuTileStructuralKey(page, pageIdx, col, row, scaleKey);
                TilePlan plan;
                plan.col = col;
                plan.row = row;
                plan.key = key;
                plan.tileRect = tileRect;
                plan.tileVp = tileVp;
                auto it = m_gpuTiles.find(key);
                bool reused = false;
                if (it != m_gpuTiles.end() && !it->image.isNull()) {
                    if (it->pageRevision == pageRevision) {
                        reused = true;
                    } else if (pageDirtyKnown && !dirtyPageLocal.isNull()
                               && !dirtyPageLocal.intersects(tileRect)) {
                        // The page changed, but this tile lies outside the
                        // known dirty region: its pixels are still valid,
                        // only its revision stamp is stale.
                        it->pageRevision = pageRevision;
                        reused = true;
                    }
                }
                if (reused) {
                    it->lastUsed = frameSerial;
                    ++m_gpuTileReuses;
                    plan.valid = true;
                    plan.image = it->image;
                    plan.textureKey = it->textureKey;
                } else {
                    plan.pending = true;
                    plan.pxW = qBound(1, qCeil(tileRect.width() * rasterScale - eps),
                                      kGpuTilePixels);
                    plan.pxH = qBound(1, qCeil(tileRect.height() * rasterScale - eps),
                                      kGpuTilePixels);
                }
                plans.append(plan);
            }
        }

        // Second pass: rasterise the pending tiles of this page.
        //
        // Rendering each tile through renderPage() re-walks every layer and
        // object for every tile (and re-clips every stroke crossing a tile
        // boundary), so a zoom step or first paint paid the page's traversal
        // cost once per tile. Instead rasterise a group of pending tiles in
        // one pass and slice the tiles out of that image.
        //
        // When a tile's pixel pitch is integral (all DPR2 scales and DPR1
        // scales that are multiples of 1/4 of a pixel) tile boundaries land
        // on exact device pixels, so slices match clipped per-tile rasterisation
        // bit for bit; fractional scales keep the per-tile path so sub-pixel
        // phase stays identical to patchGpuTilesWithPageContent().
        const qreal pxPerTileReal = tileLogical * rasterScale;
        const int pxPerTilePitch = qRound(pxPerTileReal);
        const bool integralTiles = qAbs(pxPerTileReal - pxPerTilePitch) < 1e-6;
        QVector<int> pendingIdx;
        pendingIdx.reserve(plans.size());
        for (int i = 0; i < plans.size(); ++i) {
            if (plans[i].pending) {
                pendingIdx.append(i);
            }
        }

        auto renderGroup = [&](const QVector<int>& group) {
            if (group.isEmpty()) {
                return;
            }
            QRectF groupRect = plans[group.first()].tileRect;
            for (int gi = 1; gi < group.size(); ++gi) {
                groupRect = groupRect.united(plans[group[gi]].tileRect);
            }
            const int gx = qCeil(groupRect.width() * rasterScale - eps);
            const int gy = qCeil(groupRect.height() * rasterScale - eps);
            if (gx <= 0 || gy <= 0) {
                return;
            }
            QElapsedTimer setupTimer;
            setupTimer.start();
            GpuRasterPool::Slot rasterSlot = gpuRasterPool().acquire(gx, gy);
            QImage groupImage = rasterSlot.data
                ? QImage(rasterSlot.data, gx, gy, rasterSlot.stride,
                         QImage::Format_ARGB32_Premultiplied)
                : QImage(gx, gy, QImage::Format_ARGB32_Premultiplied);
            if (groupImage.isNull()) {
                gpuRasterPool().recycle(rasterSlot);
                return;
            }
            clearImageToTransparent(groupImage);
            m_gpuDiagTileSetupNs += setupTimer.nsecsElapsed();
            {
                QPainter painter(&groupImage);
                if (!painter.isActive()) {
                    gpuRasterPool().recycle(rasterSlot);
                    return;
                }
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                painter.scale(rasterScale, rasterScale);
                painter.translate(-groupRect.x(), -groupRect.y());
                painter.setClipRect(groupRect);
                QImage* const prevTarget = m_gpuTileTargetImage;
                m_gpuTileTargetImage = &groupImage;
                renderGpuTileContentInto(painter, page, pageIdx, groupRect);
                m_gpuTileTargetImage = prevTarget;
            }
            SharedTileRaster* sharedRaster = nullptr;
            const int groupBpl = groupImage.bytesPerLine();
            uchar* const groupBits = groupImage.bits();
            // First tile of the group claims the pool slot for the backing;
            // tiles skipped below leave it owned by `rasterSlot` so it still
            // goes back to the pool.
            auto ensureBacking = [&]() -> SharedTileRaster* {
                if (!sharedRaster) {
                    sharedRaster = new SharedTileRaster;
                    sharedRaster->image = groupImage;
                    sharedRaster->bytes = qint64(groupBpl) * gy;
                    sharedRaster->slot = rasterSlot;
                    rasterSlot = GpuRasterPool::Slot();
                }
                return sharedRaster;
            };
            for (int pi : group) {
                TilePlan& plan = plans[pi];
                QImage tileImage;
                const void* rasterKey = nullptr;
                qint64 rasterBytes = 0;
                int offX = 0;
                int offY = 0;
                int pxW = gx;
                int pxH = gy;
                if (group.size() > 1) {
                    offX = qRound((plan.tileRect.x() - groupRect.x())
                                  * rasterScale);
                    offY = qRound((plan.tileRect.y() - groupRect.y())
                                  * rasterScale);
                    pxW = plan.pxW;
                    pxH = plan.pxH;
                    const QRect slice(offX, offY, pxW, pxH);
                    if (slice.left() < 0 || slice.top() < 0
                        || slice.right() >= gx || slice.bottom() >= gy) {
                        continue;
                    }
                }
                // Zero-copy view: the tile's pixels are rows of the group
                // raster at the slice offset. Painting on the view later
                // (incremental commit/patch) triggers Qt's copy-on-write
                // detach, so sibling tiles and in-flight texture uploads
                // keep seeing the untouched group raster.
                SharedTileRaster* backing = ensureBacking();
                backing->refCount.ref();
                tileImage = QImage(groupBits + qsizetype(offY) * groupBpl
                                       + qsizetype(offX) * 4,
                                   pxW, pxH, groupBpl,
                                   QImage::Format_ARGB32_Premultiplied,
                                   &releaseSharedTileRaster, backing);
                if (tileImage.isNull()) {
                    releaseSharedTileRaster(backing);
                    continue;
                }
                rasterKey = backing;
                rasterBytes = backing->bytes;
                GpuTileEntry fresh;
                fresh.image = tileImage;
                fresh.sharedRasterKey = rasterKey;
                fresh.sharedRasterBytes = rasterBytes;
                fresh.pageRevision = pageRevision;
                fresh.textureKey = QStringLiteral("tile:%1:%2")
                    .arg(plan.key).arg(++m_gpuTileVersionSerial);
                fresh.structuralKey = plan.key;
                fresh.pageIndex = pageIdx;
                fresh.scaleKey = scaleKey;
                fresh.pageLocalRect = plan.tileRect;
                fresh.documentGeneration = m_documentGeneration;
                fresh.darkMode = m_isDarkMode;
                fresh.lastUsed = frameSerial;
                m_gpuTiles.insert(plan.key, fresh);
                ++m_gpuTileBuilds;
                plan.valid = true;
                plan.pending = false;
                plan.image = fresh.image;
                plan.textureKey = fresh.textureKey;
            }
            if (!sharedRaster) {
                // Every tile was skipped; return the unclaimed pixel buffer.
                gpuRasterPool().recycle(rasterSlot);
            }
        };

        if (!pendingIdx.isEmpty()) {
            if (!integralTiles) {
                for (int pi : pendingIdx) {
                    renderGroup(QVector<int>{pi});
                }
            } else {
                // One union raster for the whole page when it fits a sane
                // temporary size, otherwise one strip per tile row.
                QRectF unionRect = plans[pendingIdx.first()].tileRect;
                for (int k = 1; k < pendingIdx.size(); ++k) {
                    unionRect = unionRect.united(plans[pendingIdx[k]].tileRect);
                }
                const qint64 unionPixels =
                    qint64(qCeil(unionRect.width() * rasterScale))
                    * qint64(qCeil(unionRect.height() * rasterScale));
                constexpr qint64 kMaxGroupPixels = qint64(kGpuTilePixels) * 5120;
                if (unionPixels <= kMaxGroupPixels) {
                    renderGroup(pendingIdx);
                } else {
                    QHash<int, QVector<int>> byRow;
                    for (int pi : pendingIdx) {
                        byRow[plans[pi].row].append(pi);
                    }
                    QList<int> rows = byRow.keys();
                    std::sort(rows.begin(), rows.end());
                    for (int row : rows) {
                        renderGroup(byRow.value(row));
                    }
                }
            }
        }

        // Third pass: emit one texture layer per visible tile, row-major.
        for (const TilePlan& plan : plans) {
            if (!plan.valid || plan.image.isNull()) {
                continue;
            }
            GpuBackgroundLayer layer;
            layer.kind = GpuBackgroundLayer::Kind::Texture;
            layer.rect = plan.tileVp;
            layer.image = plan.image;
            layer.textureKey = plan.textureKey;
            layer.textureGroup = plan.key;
            layers.append(layer);
        }

        // The dirty hints for this page have been consumed by the tile loop.
        page->gpuDirtyAll = false;
        page->gpuDirtyRectValid = false;
        page->gpuDirtyRect = QRectF();
    }

    m_gpuContentPendingRegion = QRegion();
    m_gpuTileContentActive = !layers.isEmpty();
    evictGpuTiles(frameSerial);
    return layers;
}

void DocumentViewport::makeGpuTileWritable(GpuTileEntry& entry)
{
    if (entry.image.isNull() || entry.image.width() <= 0
        || entry.image.height() <= 0) {
        return;
    }
    // A detached QImage is the sole holder of its pixel buffer, so QPainter
    // paints it in place; only views shared with the cached frame layers or
    // sibling state need the pooled private copy below (a tile we already
    // made writable, or an off-screen tile nobody else references, lands here).
    if (entry.image.isDetached()) {
        return;
    }
    const int w = entry.image.width();
    const int h = entry.image.height();
    const QImage::Format fmt = entry.image.format();
    if (fmt != QImage::Format_ARGB32_Premultiplied) {
        return;
    }
    GpuRasterPool::Slot slot = gpuRasterPool().acquire(w, h);
    if (!slot.data) {
        return;
    }
    const int dstBpl = w * 4;
    QImage privateView(slot.data, w, h, dstBpl, fmt);
    if (privateView.isNull()) {
        gpuRasterPool().recycle(slot);
        return;
    }
    const int srcBpl = entry.image.bytesPerLine();
    const uchar* src = entry.image.constBits();
    uchar* dst = privateView.bits();
    const size_t rowBytes = size_t(dstBpl);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + size_t(y) * rowBytes,
                    src + size_t(y) * size_t(srcBpl), rowBytes);
    }
    auto* backing = new SharedTileRaster;
    backing->bytes = qint64(dstBpl) * h;
    backing->slot = slot;
    backing->refCount.ref();
    QImage tileImage(slot.data, w, h, dstBpl, fmt,
                     &releaseSharedTileRaster, backing);
    if (tileImage.isNull()) {
        releaseSharedTileRaster(backing);
        return;
    }
    entry.image = tileImage;
    entry.sharedRasterKey = backing;
    entry.sharedRasterBytes = backing->bytes;
}

QVector<QString> DocumentViewport::appendStrokeIntoGpuTiles(Page* page, int pageIndex,
                                                            const VectorStroke& stroke,
                                                            quint64 expectedRevision)
{
    QVector<QString> patched;
    if (!page || !m_document || m_document->isEdgeless()
        || stroke.points.isEmpty() || stroke.boundingBox.isEmpty()) {
        return patched;
    }
    // Only useful while tiles are the live content path: otherwise the
    // frame still goes through the CPU painter, and a pending full-page
    // rebuild would re-rasterise these tiles anyway.
    if (!gpuTileContentUsable() || page->gpuDirtyAll) {
        return patched;
    }
    const int activeLayerIdx = page->activeLayerIndex;
    VectorLayer* activeLayer = page->activeLayer();
    if (!activeLayer || !activeLayer->visible
        || activeLayerIdx != page->layerCount() - 1) {
        return patched;
    }
    // Objects with affinity >= active layer are drawn after this layer, so a
    // stroke patched on top would cover them.
    for (auto it = page->objectsByAffinity.lower_bound(activeLayerIdx);
         it != page->objectsByAffinity.end(); ++it) {
        if (!it->second.empty()) {
            return patched;
        }
    }

    const qreal baseDpr = gpuPixelRatio();
    const qreal effectiveScale = qBound(kGpuTileMinScale,
                                        (baseDpr > 0.0 ? baseDpr : devicePixelRatioF())
                                            * m_zoomLevel,
                                        kGpuTileMaxScale);
    const int currentScaleKey = qMax(1, qRound(effectiveScale
                                               * qreal(kGpuTileScaleQuantization)));
    const QRectF pageLocal(0.0, 0.0, page->size.width(), page->size.height());
    const QRectF strokeBounds = stroke.boundingBox;
    // One polygon for all tiles this stroke touches (it commonly crosses a
    // tile boundary; rebuilding Catmull-Rom per tile was pure waste).
    const VectorLayer::StrokePolygonResult strokePoly =
        VectorLayer::buildStrokePolygon(stroke);

    for (auto it = m_gpuTiles.begin(); it != m_gpuTiles.end(); ++it) {
        GpuTileEntry& entry = it.value();
        if (entry.pageIndex != pageIndex || entry.scaleKey != currentScaleKey
            || entry.documentGeneration != m_documentGeneration
            || entry.darkMode != m_isDarkMode
            || entry.pageRevision != expectedRevision
            || entry.image.isNull() || entry.structuralKey.isEmpty()
            || entry.pageLocalRect.isEmpty()
            || !entry.pageLocalRect.intersects(strokeBounds)) {
            continue;
        }
        const qreal tileScale = qreal(entry.scaleKey)
            / qreal(kGpuTileScaleQuantization);
        if (tileScale <= 0.0) {
            continue;
        }
        const qreal tileLogical = gpuTileLogicalForScale(tileScale);
        if (tileLogical <= 0.0) {
            continue;
        }
        const int col = qRound(entry.pageLocalRect.x() / tileLogical);
        const int row = qRound(entry.pageLocalRect.y() / tileLogical);
        const QRectF gridRect(col * tileLogical, row * tileLogical,
                              tileLogical, tileLogical);
        if (entry.pageLocalRect != gridRect.intersected(pageLocal)
            || entry.structuralKey
                != gpuTileStructuralKey(page, pageIndex, col, row,
                                        entry.scaleKey)) {
            continue;
        }

        // Make the tile writable before timing/painting so the copy into a
        // pooled tight buffer is part of the measured edit cost.
        makeGpuTileWritable(entry);
        // Mirror exactly how buildGpuTileLayers() sets up its tile painter.
        QElapsedTimer editTimer;
        editTimer.start();
        QPainter painter(&entry.image);
        if (!painter.isActive()) {
            continue;
        }
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.scale(tileScale, tileScale);
        painter.translate(-entry.pageLocalRect.x(), -entry.pageLocalRect.y());
        painter.setClipRect(entry.pageLocalRect);
        // Topmost element on the page: replaying only the new stroke over the
        // cached pixels is identical to re-rendering the whole tile.
        VectorLayer::renderStrokeWithPolygon(painter, stroke, strokePoly);
        painter.end();
        ++m_gpuDiagTileEditCalls;
        m_gpuDiagTileEditNs += editTimer.nsecsElapsed();

        // Painting may have detached the view into a private buffer; the tile
        // no longer necessarily aliases the shared group raster.
        entry.sharedRasterKey = nullptr;
        entry.sharedRasterBytes = 0;

        // New key so the Qt Quick item uploads the updated pixels; the old
        // texture for this tile group is dropped by GpuBackgroundItem.
        entry.textureKey = QStringLiteral("tile:%1:%2")
            .arg(entry.structuralKey).arg(++m_gpuTileVersionSerial);
        patched.append(it.key());
    }
    return patched;
}

QVector<QString> DocumentViewport::patchGpuTilesWithPageContent(
    Page* page, int pageIndex, const QRectF& pageLocalRegion,
    quint64 expectedRevision)
{
    QVector<QString> patched;
    if (!page || !m_document || m_document->isEdgeless()
        || pageLocalRegion.isEmpty()) {
        return patched;
    }
    if (!gpuTileContentUsable() || page->gpuDirtyAll) {
        return patched;
    }
    const qreal baseDpr = gpuPixelRatio();
    const qreal effectiveScale = qBound(kGpuTileMinScale,
                                        (baseDpr > 0.0 ? baseDpr : devicePixelRatioF())
                                            * m_zoomLevel,
                                        kGpuTileMaxScale);
    const int currentScaleKey = qMax(1, qRound(effectiveScale
                                               * qreal(kGpuTileScaleQuantization)));
    const QRectF pageLocal(0.0, 0.0, page->size.width(), page->size.height());

    for (auto it = m_gpuTiles.begin(); it != m_gpuTiles.end(); ++it) {
        GpuTileEntry& entry = it.value();
        if (entry.pageIndex != pageIndex || entry.scaleKey != currentScaleKey
            || entry.documentGeneration != m_documentGeneration
            || entry.darkMode != m_isDarkMode
            || entry.pageRevision != expectedRevision
            || entry.image.isNull() || entry.structuralKey.isEmpty()
            || entry.pageLocalRect.isEmpty()
            || !entry.pageLocalRect.intersects(pageLocalRegion)) {
            continue;
        }
        const qreal tileScale = qreal(entry.scaleKey)
            / qreal(kGpuTileScaleQuantization);
        if (tileScale <= 0.0) {
            continue;
        }
        const qreal tileLogical = gpuTileLogicalForScale(tileScale);
        if (tileLogical <= 0.0) {
            continue;
        }
        const int col = qRound(entry.pageLocalRect.x() / tileLogical);
        const int row = qRound(entry.pageLocalRect.y() / tileLogical);
        const QRectF gridRect(col * tileLogical, row * tileLogical,
                              tileLogical, tileLogical);
        if (entry.pageLocalRect != gridRect.intersected(pageLocal)
            || entry.structuralKey
                != gpuTileStructuralKey(page, pageIndex, col, row,
                                        entry.scaleKey)) {
            continue;
        }

        const QRectF tileRect = entry.pageLocalRect;
        const int imgW = entry.image.width();
        const int imgH = entry.image.height();
        if (imgW <= 0 || imgH <= 0) {
            continue;
        }
        const QRectF sub = pageLocalRegion.intersected(tileRect);
        if (sub.isEmpty()) {
            continue;
        }
        // Snap to whole tile pixels with a small safety margin. Clearing and
        // redrawing a pixel-aligned sub-rect produces the same pixels a full
        // tile raster would, so untouched border pixels stay seamless.
        int x0 = qFloor((sub.left() - tileRect.left()) * tileScale) - 2;
        int y0 = qFloor((sub.top() - tileRect.top()) * tileScale) - 2;
        int x1 = qCeil((sub.right() - tileRect.left()) * tileScale) + 2;
        int y1 = qCeil((sub.bottom() - tileRect.top()) * tileScale) + 2;
        x0 = qBound(0, x0, imgW);
        y0 = qBound(0, y0, imgH);
        x1 = qBound(x0, x1, imgW);
        y1 = qBound(y0, y1, imgH);
        if (x1 <= x0 || y1 <= y0) {
            continue;
        }
        const QRectF snapped(tileRect.left() + qreal(x0) / tileScale,
                             tileRect.top() + qreal(y0) / tileScale,
                             qreal(x1 - x0) / tileScale,
                             qreal(y1 - y0) / tileScale);

        makeGpuTileWritable(entry);
        QElapsedTimer editTimer;
        editTimer.start();
        QPainter painter(&entry.image);
        if (!painter.isActive()) {
            continue;
        }
        // Clear the exact device-pixel rect first (aliased clear avoids
        // bleeding into neighbouring rows/columns), then replay all page
        // content clipped to the same device rect from bottom to top. Setting
        // the clip before the scale transform keeps its edges exactly on the
        // cleared pixels so nothing outside is composited twice.
        const QRect patchPx(x0, y0, x1 - x0, y1 - y0);
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.fillRect(patchPx, Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setClipRect(patchPx);
        painter.scale(tileScale, tileScale);
        painter.translate(-tileRect.x(), -tileRect.y());
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        renderGpuTileContentInto(painter, page, pageIndex, snapped);
        painter.end();
        ++m_gpuDiagTileEditCalls;
        m_gpuDiagTileEditNs += editTimer.nsecsElapsed();

        entry.sharedRasterKey = nullptr;
        entry.sharedRasterBytes = 0;

        entry.textureKey = QStringLiteral("tile:%1:%2")
            .arg(entry.structuralKey).arg(++m_gpuTileVersionSerial);
        patched.append(it.key());
    }
    return patched;
}
