// ============================================================================
// DocumentViewport - Object selection, z-order, shortcuts and clipboard
// ============================================================================
// Object z-order and layer affinity, selection caches, drag/resize transforms, context shortcut handlers and clipboard operations.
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


// ===== Object Z-Order (Phase O2.8) =====

void DocumentViewport::bringSelectedToFront()
{
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "bringSelectedToFront: called, selectedObjects count =" << m_selectedObjects.size();
    #endif
    if (!m_document || m_selectedObjects.isEmpty()) {
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "bringSelectedToFront: early return - document:" << (m_document != nullptr) 
                 << "selectedObjects empty:" << m_selectedObjects.isEmpty();
        #endif
        return;
    }
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "bringSelectedToFront: processing obj" << obj->id 
                 << "current zOrder =" << obj->zOrder;
        #endif
        // Find the page/tile containing this object
        Page* page = nullptr;
        Document::TileCoord tileCoord = {0, 0};
        
        if (m_document->isEdgeless()) {
            // Search loaded tiles for this object
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    page = tile;
                    tileCoord = coord;
                    break;
                }
            }
        } else {
            page = m_document->page(m_currentPageIndex);
        }
        
        if (!page) {
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "bringSelectedToFront: page not found for obj" << obj->id;
            #endif
            continue;
        }
        
        // Find max zOrder among objects with same affinity
        int affinity = obj->getLayerAffinity();
        int maxZOrder = obj->zOrder;
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "bringSelectedToFront: obj affinity =" << affinity 
                 << "page has" << page->objects.size() << "objects";
        #endif
        for (const auto& otherObj : page->objects) {
            if (otherObj.get() != obj && otherObj->getLayerAffinity() == affinity) {
                #ifdef SPEEDYNOTE_DEBUG
                qDebug() << "  other obj" << otherObj->id << "zOrder =" << otherObj->zOrder;
                #endif
                maxZOrder = qMax(maxZOrder, otherObj->zOrder);
            }
        }
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "bringSelectedToFront: maxZOrder found =" << maxZOrder;
        #endif
        
        // Set zOrder to max + 1
        if (obj->zOrder != maxZOrder + 1) {
            int oldZOrder = obj->zOrder;
            obj->zOrder = maxZOrder + 1;
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "bringSelectedToFront: changed zOrder from" << oldZOrder << "to" << obj->zOrder;
            #endif
            page->rebuildAffinityMap();  // Rebuild since zOrder changed
            
            if (m_document->isEdgeless()) {
                m_document->markTileDirty(tileCoord);
            } else {
                m_document->markPageDirty(m_currentPageIndex);
            }
        } else {
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "bringSelectedToFront: zOrder unchanged (already at max+1)";
            #endif
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::sendSelectedToBack()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        // Find the page/tile containing this object
        Page* page = nullptr;
        Document::TileCoord tileCoord = {0, 0};
        
        if (m_document->isEdgeless()) {
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    page = tile;
                    tileCoord = coord;
                    break;
                }
            }
        } else {
            page = m_document->page(m_currentPageIndex);
        }
        
        if (!page) continue;
        
        // Find min zOrder among objects with same affinity
        int affinity = obj->getLayerAffinity();
        int minZOrder = obj->zOrder;
        
        for (const auto& otherObj : page->objects) {
            if (otherObj.get() != obj && otherObj->getLayerAffinity() == affinity) {
                minZOrder = qMin(minZOrder, otherObj->zOrder);
            }
        }
        
        // Set zOrder to min - 1
        if (obj->zOrder != minZOrder - 1) {
            obj->zOrder = minZOrder - 1;
            page->rebuildAffinityMap();
            
            if (m_document->isEdgeless()) {
                m_document->markTileDirty(tileCoord);
            } else {
                m_document->markPageDirty(m_currentPageIndex);
            }
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::bringSelectedForward()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        // Find the page/tile containing this object
        Page* page = nullptr;
        Document::TileCoord tileCoord = {0, 0};
        
        if (m_document->isEdgeless()) {
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    page = tile;
                    tileCoord = coord;
                    break;
                }
            }
        } else {
            page = m_document->page(m_currentPageIndex);
        }
        
        if (!page) continue;
        
        // Find the object with the next higher zOrder in same affinity group
        int affinity = obj->getLayerAffinity();
        InsertedObject* nextHigher = nullptr;
        int nextHigherZOrder = INT_MAX;
        
        for (const auto& otherObj : page->objects) {
            if (otherObj.get() != obj && 
                otherObj->getLayerAffinity() == affinity &&
                otherObj->zOrder > obj->zOrder &&
                otherObj->zOrder < nextHigherZOrder) {
                nextHigher = otherObj.get();
                nextHigherZOrder = otherObj->zOrder;
            }
        }
        
        // Swap zOrders if found
        if (nextHigher) {
            int temp = obj->zOrder;
            obj->zOrder = nextHigher->zOrder;
            nextHigher->zOrder = temp;
            page->rebuildAffinityMap();
            
            if (m_document->isEdgeless()) {
                m_document->markTileDirty(tileCoord);
            } else {
                m_document->markPageDirty(m_currentPageIndex);
            }
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::sendSelectedBackward()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        // Find the page/tile containing this object
        Page* page = nullptr;
        Document::TileCoord tileCoord = {0, 0};
        
        if (m_document->isEdgeless()) {
            for (const auto& coord : m_document->allLoadedTileCoords()) {
                Page* tile = m_document->getTile(coord.first, coord.second);
                if (tile && tile->objectById(obj->id)) {
                    page = tile;
                    tileCoord = coord;
                    break;
                }
            }
        } else {
            page = m_document->page(m_currentPageIndex);
        }
        
        if (!page) continue;
        
        // Find the object with the next lower zOrder in same affinity group
        int affinity = obj->getLayerAffinity();
        InsertedObject* nextLower = nullptr;
        int nextLowerZOrder = INT_MIN;
        
        for (const auto& otherObj : page->objects) {
            if (otherObj.get() != obj && 
                otherObj->getLayerAffinity() == affinity &&
                otherObj->zOrder < obj->zOrder &&
                otherObj->zOrder > nextLowerZOrder) {
                nextLower = otherObj.get();
                nextLowerZOrder = otherObj->zOrder;
            }
        }
        
        // Swap zOrders if found
        if (nextLower) {
            int temp = obj->zOrder;
            obj->zOrder = nextLower->zOrder;
            nextLower->zOrder = temp;
            page->rebuildAffinityMap();
            
            if (m_document->isEdgeless()) {
                m_document->markTileDirty(tileCoord);
            } else {
                m_document->markPageDirty(m_currentPageIndex);
            }
        }
    }
    
    emit documentModified();
    update();
}

// =============================================================================
// Layer Affinity Shortcuts (Phase O3.5.2)
// =============================================================================

void DocumentViewport::increaseSelectedAffinity()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    int maxAffinity = getMaxAffinity();
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "increaseSelectedAffinity: maxAffinity =" << maxAffinity;
    #endif
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        int currentAffinity = obj->getLayerAffinity();
        if (currentAffinity >= maxAffinity) {
            qDebug() << "  obj" << obj->id << "already at max affinity" << currentAffinity;
            continue;
        }
        
        Document::TileCoord tileCoord = {0, 0};
        Page* page = findPageContainingObject(obj, &tileCoord);
        if (!page) continue;
        
        int oldAffinity = currentAffinity;
        page->updateObjectAffinity(obj->id, currentAffinity + 1);
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "  obj" << obj->id << "affinity:" << oldAffinity 
                 << "->" << obj->getLayerAffinity();
        #endif
        
        // Phase O3.5.3: Push undo entry for affinity change
        pushObjectAffinityUndo(obj, oldAffinity);
        
        if (m_document->isEdgeless()) {
            m_document->markTileDirty(tileCoord);
        } else {
            m_document->markPageDirty(m_currentPageIndex);
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::decreaseSelectedAffinity()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    const int minAffinity = -1;  // Background
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "decreaseSelectedAffinity: minAffinity =" << minAffinity;
    #endif
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        int currentAffinity = obj->getLayerAffinity();
        if (currentAffinity <= minAffinity) {
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "  obj" << obj->id << "already at min affinity" << currentAffinity;
            #endif
            continue;
        }
        
        Document::TileCoord tileCoord = {0, 0};
        Page* page = findPageContainingObject(obj, &tileCoord);
        if (!page) continue;
        
        int oldAffinity = currentAffinity;
        page->updateObjectAffinity(obj->id, currentAffinity - 1);
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "  obj" << obj->id << "affinity:" << oldAffinity 
                 << "->" << obj->getLayerAffinity();
        #endif
        // Phase O3.5.3: Push undo entry for affinity change
        pushObjectAffinityUndo(obj, oldAffinity);
        
        if (m_document->isEdgeless()) {
            m_document->markTileDirty(tileCoord);
        } else {
            m_document->markPageDirty(m_currentPageIndex);
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::toggleImageAspectRatioLock()
{
    if (!m_document || m_selectedObjects.size() != 1) return;
    
    InsertedObject* obj = m_selectedObjects.first();
    if (!obj || obj->type() != "image") return;
    
    auto* img = dynamic_cast<ImageObject*>(obj);
    if (!img) return;
    
    bool oldLock = img->maintainAspectRatio;
    QPointF oldPos = img->position;
    QSizeF oldSize = img->size;
    
    if (!oldLock) {
        // Locking: adjust width to match original aspect ratio, keeping height
        img->maintainAspectRatio = true;
        if (img->originalAspectRatio > 0.0) {
            QPointF oldCenter = img->center();
            img->size.setWidth(img->size.height() * img->originalAspectRatio);
            img->position.setX(oldCenter.x() - img->size.width() / 2.0);
            img->position.setY(oldCenter.y() - img->size.height() / 2.0);
            
            // Restoring the aspect ratio widens the image, which can push it
            // past a page edge
            int pageIndex = pageIndexForObject(obj);
            if (pageIndex >= 0) {
                img->size = ObjectConstraints::shrinkToFit(
                    img->size, m_document->pageSizeAt(pageIndex));
                // Re-derive from the centre: fitting the size would otherwise
                // pin the top-left and undo the centring above
                img->position = oldCenter - QPointF(img->size.width() / 2.0,
                                                    img->size.height() / 2.0);
                clampObjectToPage(img, pageIndex);
            }
        }
    } else {
        // Unlocking: just clear the flag, no size change
        img->maintainAspectRatio = false;
    }
    
    pushObjectResizeUndo(obj, oldPos, oldSize, obj->rotation, oldLock);
    
    if (m_document->isEdgeless()) {
        Document::TileCoord tileCoord = {0, 0};
        findPageContainingObject(obj, &tileCoord);
        m_document->markTileDirty(tileCoord);
    } else {
        m_document->markPageDirty(m_currentPageIndex);
    }
    
    emit objectSelectionChanged();
    emit documentModified();
    update();
}

void DocumentViewport::sendSelectedToBackground()
{
    if (!m_document || m_selectedObjects.isEmpty()) return;
    
    const int backgroundAffinity = -1;
    #ifdef SPEEDYNOTE_DEBUG
    qDebug() << "sendSelectedToBackground: setting affinity to" << backgroundAffinity;
    #endif
    
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        
        int currentAffinity = obj->getLayerAffinity();
        if (currentAffinity == backgroundAffinity) {
            #ifdef SPEEDYNOTE_DEBUG
            qDebug() << "  obj" << obj->id << "already at background";
            #endif
            continue;
        }
        
        Document::TileCoord tileCoord = {0, 0};
        Page* page = findPageContainingObject(obj, &tileCoord);
        if (!page) continue;
        
        int oldAffinity = currentAffinity;
        page->updateObjectAffinity(obj->id, backgroundAffinity);
        
        #ifdef SPEEDYNOTE_DEBUG
        qDebug() << "  obj" << obj->id << "affinity:" << oldAffinity 
                 << "->" << backgroundAffinity;
        #endif
        // Phase O3.5.3: Push undo entry for affinity change
        pushObjectAffinityUndo(obj, oldAffinity);
        
        if (m_document->isEdgeless()) {
            m_document->markTileDirty(tileCoord);
        } else {
            m_document->markPageDirty(m_currentPageIndex);
        }
    }
    
    emit documentModified();
    update();
}

void DocumentViewport::renderObjectSelection(QPainter& painter)
{
    if (!m_document) return;
    
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    
    // BF.4: Helper to find the tile containing an object (edgeless mode).
    // Phase O4.1.2: Use cached tile coord during drag to avoid expensive search!
    auto findTileForObject = [&](InsertedObject* obj) -> Document::TileCoord {
        if (!obj) return {0, 0};
        
        // During drag/resize with single selection, use cached tile coord
        if ((m_isDraggingObjects || m_isResizingObject) && 
            m_selectedObjects.size() == 1 && m_selectedObjects.first() == obj) {
            return m_dragObjectTileCoord;
        }
        
        // Fallback: search all tiles (only when not dragging)
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (tile && tile->objectById(obj->id)) {
                return coord;
            }
        }
        return {0, 0};
    };
    
    // Helper to rotate a point around a center
    auto rotatePoint = [](const QPointF& pt, const QPointF& center, qreal angleDegrees) -> QPointF {
        if (qAbs(angleDegrees) < 0.01) return pt;  // No rotation
        qreal rad = qDegreesToRadians(angleDegrees);
        qreal cosA = qCos(rad);
        qreal sinA = qSin(rad);
        QPointF translated = pt - center;
        return QPointF(
            translated.x() * cosA - translated.y() * sinA + center.x(),
            translated.x() * sinA + translated.y() * cosA + center.y()
        );
    };
    
    // Helper to convert object bounds to viewport coordinates (with rotation!)
    // Uses same approach as objectHandleAtPoint: get viewport rect, then rotate in viewport space
    auto objectToViewportRect = [&](InsertedObject* obj) -> QPolygonF {
        if (!obj) return QPolygonF();
        
        // Get axis-aligned bounding box in viewport coordinates (same as objectBoundsInViewport)
        QRectF vpRect = objectBoundsInViewport(obj);
        if (vpRect.isEmpty()) return QPolygonF();
        
        QPointF vpCenter = vpRect.center();
        
        // Rotate corners in viewport space (consistent with objectHandleAtPoint)
        QPolygonF vpCorners;
        vpCorners << rotatePoint(vpRect.topLeft(), vpCenter, obj->rotation)
                  << rotatePoint(vpRect.topRight(), vpCenter, obj->rotation)
                  << rotatePoint(vpRect.bottomRight(), vpCenter, obj->rotation)
                  << rotatePoint(vpRect.bottomLeft(), vpCenter, obj->rotation);
        
        return vpCorners;
    };
    
    // ===== Draw hover highlight =====
    if (m_hoveredObject && !m_selectedObjects.contains(m_hoveredObject)) {
        QPolygonF hoverPoly = objectToViewportRect(m_hoveredObject);
        if (!hoverPoly.isEmpty()) {
            // Light blue semi-transparent highlight
            painter.setPen(QPen(QColor(0, 120, 215), 2));
            painter.setBrush(QColor(0, 120, 215, 30));
            painter.drawPolygon(hoverPoly);
        }
    }
    
    // ===== Phase 2C: Draw rubber-band rectangle for text box creation =====
    if (m_isCreatingTextBox) {
        const QRectF rubberBand = proposedTextBoxCreationRectInViewport();
        QPen rbPenWhite(Qt::white, 1, Qt::DashLine);
        rbPenWhite.setCosmetic(true);
        QPen rbPenBlack(Qt::black, 1, Qt::DashLine);
        rbPenBlack.setCosmetic(true);
        rbPenBlack.setDashOffset(4);
        painter.setBrush(QColor(0, 120, 215, 30));
        painter.setPen(rbPenWhite);
        painter.drawRect(rubberBand);
        painter.setPen(rbPenBlack);
        painter.drawRect(rubberBand);
    }

    if (!m_objectGeometryFeedbackText.isEmpty()) {
        QFont feedbackFont = painter.font();
        feedbackFont.setBold(true);
        painter.setFont(feedbackFont);
        const QFontMetricsF metrics(feedbackFont);
        const QSizeF textSize(
            metrics.horizontalAdvance(m_objectGeometryFeedbackText) + 20.0,
            metrics.height() + 12.0);
        QPointF topLeft(
            m_objectGeometryFeedbackAnchor.left(),
            m_objectGeometryFeedbackAnchor.bottom() + 8.0);
        topLeft.setX(qBound<qreal>(
            6.0, topLeft.x(), qMax<qreal>(6.0, width() - textSize.width() - 6.0)));
        topLeft.setY(qBound<qreal>(
            6.0, topLeft.y(), qMax<qreal>(6.0, height() - textSize.height() - 6.0)));
        const QRectF messageRect(topLeft, textSize);
        painter.setPen(QPen(QColor(180, 40, 40), 1.0));
        painter.setBrush(QColor(120, 20, 20, 220));
        painter.drawRoundedRect(messageRect, 5.0, 5.0);
        painter.setPen(Qt::white);
        painter.drawText(messageRect.adjusted(10.0, 6.0, -10.0, -6.0),
                         Qt::AlignCenter, m_objectGeometryFeedbackText);
    }

    // ===== Draw selection boxes =====
    if (m_selectedObjects.isEmpty()) {
        painter.restore();
        return;
    }
    
    // Static dash offset for marching ants effect
    static int dashOffset = 0;
    
    QPen blackPen(Qt::black, 1, Qt::DashLine);
    blackPen.setDashOffset(dashOffset);
    QPen whitePen(Qt::white, 1, Qt::DashLine);
    whitePen.setDashOffset(dashOffset + 4);
    
    // Draw bounding box for each selected object
    for (InsertedObject* obj : m_selectedObjects) {
        if (!obj) continue;
        if (m_inlineEditSession.active
            && obj->id == m_inlineEditSession.objectId)
            continue;
        
        QPolygonF vpPoly = objectToViewportRect(obj);
        if (vpPoly.isEmpty()) continue;
        
        // Draw white then black dashed outline for visibility on any background
        painter.setBrush(Qt::NoBrush);
        painter.setPen(whitePen);
        painter.drawPolygon(vpPoly);
        painter.setPen(blackPen);
        painter.drawPolygon(vpPoly);
    }
    
    // ===== Draw handles for single selection =====
    if (m_selectedObjects.size() == 1) {
        InsertedObject* obj = m_selectedObjects.first();
        // Annotations are neither resizable nor rotatable (see
        // objectHandleAtPoint), so drawing handles would only advertise
        // gestures that do nothing. The dashed outline still marks the
        // selection.
        if (obj && obj->type() == QLatin1String("link")) {
            painter.restore();
            return;
        }
        if (obj && (!m_inlineEditSession.active
                    || obj->id != m_inlineEditSession.objectId)) {
            // Get axis-aligned bounding box in viewport coordinates
            // (consistent with objectHandleAtPoint hit testing)
            QRectF vpRect = objectBoundsInViewport(obj);
            if (vpRect.isEmpty()) {
                painter.restore();
                return;
            }
            
            QPointF vpCenter = vpRect.center();
            
            // Handle positions (8 scale handles + 1 rotation) - rotate in viewport space
            QVector<QPointF> handles;
            handles << rotatePoint(vpRect.topLeft(), vpCenter, obj->rotation);                            // 0: TopLeft
            handles << rotatePoint(QPointF(vpRect.center().x(), vpRect.top()), vpCenter, obj->rotation);  // 1: Top
            handles << rotatePoint(vpRect.topRight(), vpCenter, obj->rotation);                           // 2: TopRight
            handles << rotatePoint(QPointF(vpRect.left(), vpRect.center().y()), vpCenter, obj->rotation); // 3: Left
            handles << rotatePoint(QPointF(vpRect.right(), vpRect.center().y()), vpCenter, obj->rotation);// 4: Right
            handles << rotatePoint(vpRect.bottomLeft(), vpCenter, obj->rotation);                         // 5: BottomLeft
            handles << rotatePoint(QPointF(vpRect.center().x(), vpRect.bottom()), vpCenter, obj->rotation);// 6: Bottom
            handles << rotatePoint(vpRect.bottomRight(), vpCenter, obj->rotation);                        // 7: BottomRight
            
            // Rotation handle: offset from top center in the rotated direction
            QPointF topCenter = handles[1];
            qreal rad = qDegreesToRadians(obj->rotation);
            QPointF rotateOffset(ROTATE_HANDLE_OFFSET * qSin(rad), 
                                -ROTATE_HANDLE_OFFSET * qCos(rad));
            QPointF rotatePos = topCenter + rotateOffset;
            handles << rotatePos;  // 8: Rotate
            
            // Draw scale handles (squares) - rotated with the object.
            // User text boxes only expose left/right width handles.
            QPen handlePen(Qt::black, 1);
            painter.setPen(handlePen);
            painter.setBrush(Qt::white);
            
            qreal halfSize = HANDLE_VISUAL_SIZE / 2.0;
            const bool userTextBox =
                obj->type() == QLatin1String("textbox");
            for (int i = 0; i < 8; ++i) {
                if (userTextBox && i != 3 && i != 4)
                    continue;
                // Draw rotated rectangles for handles
                painter.save();
                painter.translate(handles[i]);
                painter.rotate(obj->rotation);
                painter.drawRect(QRectF(-halfSize, -halfSize, HANDLE_VISUAL_SIZE, HANDLE_VISUAL_SIZE));
                painter.restore();
            }
            
            // Draw rotation handle (circle) with connecting line
            painter.drawLine(topCenter, rotatePos);
            painter.drawEllipse(rotatePos, halfSize, halfSize);
        }
    }
    
    painter.restore();
}

void DocumentViewport::finalizeLassoSelection()
{
    if (!m_document || m_lassoPath.size() < 3) {
        // Need at least 3 points to form a valid selection polygon
        m_lassoPath.clear();
        // P1: Reset cache state
        m_lastRenderedLassoIdx = 0;
        m_lassoPathLength = 0;
        return;
    }
    
    // BUG FIX: Save sourcePageIndex BEFORE clearing selection
    // (it was set during handlePointerPress_Lasso)
    int savedSourcePageIndex = m_lassoSelection.sourcePageIndex;
    
    // Clear any existing selection (but we saved the page index)
    m_lassoSelection.clear();
    
    // Restore the source page index for paged mode
    m_lassoSelection.sourcePageIndex = savedSourcePageIndex;
    
    if (m_document->isEdgeless()) {
        // ========== EDGELESS MODE ==========
        // Check strokes across all visible tiles
        // Lasso path is in document coordinates
        // Tile strokes are in tile-local coordinates
        
        m_lassoSelection.sourceLayerIndex = m_edgelessActiveLayerIndex;
        
        // Only tiles the lasso reaches can contribute, and within those, a stroke
        // whose bounds miss the lasso cannot intersect it. Both rejections come
        // before the per-point copy below, which used to be paid for every stroke
        // on the canvas no matter how small the lasso was.
        const QRectF lassoBounds = m_lassoPath.boundingRect();
        const QVector<Document::TileCoord> tiles = m_document->tilesInRect(
            lassoBounds.adjusted(-EDGELESS_STROKE_MARGIN, -EDGELESS_STROKE_MARGIN,
                                 EDGELESS_STROKE_MARGIN, EDGELESS_STROKE_MARGIN));
        
        for (const auto& coord : tiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || m_edgelessActiveLayerIndex >= tile->layerCount()) continue;
            
            VectorLayer* layer = tile->layer(m_edgelessActiveLayerIndex);
            if (!layer || layer->isEmpty()) continue;
            
            // Calculate tile origin in document coordinates
            QPointF tileOrigin(coord.first * Document::EDGELESS_TILE_SIZE,
                               coord.second * Document::EDGELESS_TILE_SIZE);
            
            const auto& strokes = layer->strokes();
            for (int i = 0; i < strokes.size(); ++i) {
                const VectorStroke& stroke = strokes[i];
                
                if (!stroke.boundingBox.translated(tileOrigin).intersects(lassoBounds)) {
                    continue;
                }
                
                // Transform stroke to document coordinates for hit test
                // We create a temporary copy with document coords
                VectorStroke docStroke = stroke;
                for (auto& pt : docStroke.points) {
                    pt.pos += tileOrigin;
                }
                docStroke.updateBoundingBox();
                
                if (strokeIntersectsLasso(docStroke, m_lassoPath)) {
                    // Store the document-coordinate version for rendering
                    m_lassoSelection.selectedStrokes.append(docStroke);
                    m_lassoSelection.originalIndices.append(i);
                    // For edgeless, we store the tile coord; for simplicity,
                    // just store the first tile's coord (cross-tile selection is complex)
                    if (m_lassoSelection.sourceTileCoord == std::pair<int,int>(0,0) && 
                        m_lassoSelection.selectedStrokes.size() == 1) {
                        m_lassoSelection.sourceTileCoord = coord;
                    }
                }
            }
        }
    } else {
        // ========== PAGED MODE ==========
        // Check strokes on the active layer of the current page
        // Lasso path is in page-local coordinates
        
        if (m_lassoSelection.sourcePageIndex < 0 || 
            m_lassoSelection.sourcePageIndex >= m_document->pageCount()) {
            m_lassoPath.clear();
            return;
        }
        
        Page* page = m_document->page(m_lassoSelection.sourcePageIndex);
        if (!page) {
            m_lassoPath.clear();
            return;
        }
        
        VectorLayer* layer = page->activeLayer();
        if (!layer) {
            m_lassoPath.clear();
            return;
        }
        
        m_lassoSelection.sourceLayerIndex = page->activeLayerIndex;
        
        // Bounds rejection first: strokeIntersectsLasso() tests every point of the
        // stroke against the polygon, and each of those tests walks the polygon.
        const QRectF lassoBounds = m_lassoPath.boundingRect();
        const auto& strokes = layer->strokes();
        for (int i = 0; i < strokes.size(); ++i) {
            const VectorStroke& stroke = strokes[i];
            
            if (!stroke.boundingBox.intersects(lassoBounds)) continue;
            
            if (strokeIntersectsLasso(stroke, m_lassoPath)) {
                m_lassoSelection.selectedStrokes.append(stroke);
                m_lassoSelection.originalIndices.append(i);
            }
        }
    }
    
    // Calculate bounding box and transform origin if we have a selection
    if (m_lassoSelection.isValid()) {
        m_lassoSelection.boundingBox = calculateSelectionBoundingBox();
        m_lassoSelection.transformOrigin = m_lassoSelection.boundingBox.center();
        
        // P3: Invalidate selection cache so it rebuilds with new strokes
        invalidateSelectionCache();
        
        // P5: Clear background snapshot (new selection = new excluded strokes)
        m_selectionBackgroundSnapshot = QPixmap();
        
        // Action Bar: Notify that lasso selection now exists
        emit lassoSelectionChanged(true);
    }
    
    // Clear the lasso path now that selection is complete
    m_lassoPath.clear();
    
    // P1: Reset cache state (cache is no longer needed after selection)
    m_lastRenderedLassoIdx = 0;
    m_lassoPathLength = 0;
    
    update();
}

bool DocumentViewport::strokeIntersectsLasso(const VectorStroke& stroke, 
                                              const QPolygonF& lasso) const
{
    // Check if any point of the stroke is inside the lasso polygon
    for (const auto& pt : stroke.points) {
        if (lasso.containsPoint(pt.pos, Qt::OddEvenFill)) {
            return true;
        }
    }
    return false;
}

QRectF DocumentViewport::calculateSelectionBoundingBox() const
{
    if (m_lassoSelection.selectedStrokes.isEmpty()) {
        return QRectF();
    }
    
    QRectF bounds = m_lassoSelection.selectedStrokes[0].boundingBox;
    for (int i = 1; i < m_lassoSelection.selectedStrokes.size(); ++i) {
        bounds = bounds.united(m_lassoSelection.selectedStrokes[i].boundingBox);
    }
    return bounds;
}

QTransform DocumentViewport::buildSelectionTransform() const
{
    // Build transform: rotate/scale around origin, then apply offset
    // 
    // CR-2B-6: Qt transforms are composed in REVERSE order (last added = first applied)
    // To achieve: 1) rotate/scale around origin, 2) then apply offset
    // We must add offset FIRST (so it's applied LAST to points)
    //
    // Application order (to point P):
    //   1. translate(-origin)     -> P - origin
    //   2. scale                  -> scale * (P - origin)
    //   3. rotate                 -> rotate * scale * (P - origin)
    //   4. translate(+origin)     -> origin + rotate * scale * (P - origin)
    //   5. translate(offset)      -> offset + origin + rotate * scale * (P - origin)
    //
    // Qt composition order (reverse):
    QTransform t;
    QPointF origin = m_lassoSelection.transformOrigin;
    
    t.translate(m_lassoSelection.offset.x(), m_lassoSelection.offset.y());  // Applied 5th (last)
    t.translate(origin.x(), origin.y());                                      // Applied 4th
    t.rotate(m_lassoSelection.rotation);                                      // Applied 3rd
    t.scale(m_lassoSelection.scaleX, m_lassoSelection.scaleY);                // Applied 2nd
    t.translate(-origin.x(), -origin.y());                                    // Applied 1st
    
    return t;
}

// ===== P3: Selection Stroke Caching =====

void DocumentViewport::invalidateSelectionCache()
{
    m_selectionCacheDirty = true;
}

void DocumentViewport::captureSelectionBackground()
{
    // P5: Capture viewport without selection for fast transform rendering
    // Uses same pattern as zoom/pan gesture caching
    
    // Temporarily disable selection rendering
    m_skipSelectionRendering = true;
    
    // Capture the viewport (this triggers a paint without selection)
    m_selectionBackgroundSnapshot = grabOpaqueViewport();
    m_backgroundSnapshotDpr = m_selectionBackgroundSnapshot.devicePixelRatio();
    
    // Re-enable selection rendering
    m_skipSelectionRendering = false;
}

// -----------------------------------------------------------------------------
// Phase O4.1: Object Drag/Resize Performance Optimization
// Same pattern as captureSelectionBackground() for lasso selection.
// -----------------------------------------------------------------------------
void DocumentViewport::captureObjectDragBackground()
{
    // Phase O4.1.3: Start throttle timer for drag updates
    m_dragUpdateTimer.start();
    
    // The floating bars need no hiding here: grabOpaqueViewport() captures the
    // canvas without its child widgets, so a bar that follows the object during
    // the drag cannot leave a frozen copy at the drag origin.

    // Temporarily disable selected object rendering
    m_skipSelectedObjectRendering = true;
    
    // Capture the viewport (this triggers a paint without selected objects)
    m_objectDragBackgroundSnapshot = grabOpaqueViewport();
    m_objectDragSnapshotDpr = m_objectDragBackgroundSnapshot.devicePixelRatio();
    
    // Re-enable selected object rendering
    m_skipSelectedObjectRendering = false;
    
    // Phase O4.1.2: Pre-render selected objects to cache at current zoom
    // This is the key optimization - no image scaling needed during drag!
    cacheSelectedObjectsForDrag();
}

void DocumentViewport::renderSelectedObjectsOnly(QPainter& painter)
{
    // Phase O4.1.2: Use pre-rendered cache if available (FAST!)
    // BF-Rotation: Fixed to use quadToQuad for proper rotated object rendering
    // (same approach as lasso selection's renderLassoSelection)
    
    if (!m_dragObjectRenderedCache.isNull() && m_selectedObjects.size() == 1) {
        InsertedObject* obj = m_selectedObjects.first();
        if (obj) {
            
            // Calculate current document position of the object
            // Use cached page/tile location (no searching!)
            QPointF docOrigin;
            if (m_document->isEdgeless()) {
                docOrigin = QPointF(m_dragObjectTileCoord.first * Document::EDGELESS_TILE_SIZE,
                                m_dragObjectTileCoord.second * Document::EDGELESS_TILE_SIZE);
            } else {
                docOrigin = pagePosition(m_dragObjectPageIndex);
            }
            
            // Object's document position (top-left of unrotated local bounds)
            QPointF docPos = docOrigin + obj->position;
            
            // Current object size (may have changed during resize)
            QSizeF currentSize = obj->size;
            
            // Object's center in document coordinates
            QPointF docCenter = docPos + QPointF(currentSize.width() / 2.0, 
                                                  currentSize.height() / 2.0);
            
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
            
            // Calculate the 4 corners of the object in document coordinates
            // These are rotated around the object's center
            qreal rotation = obj->rotation;
            QPolygonF docCorners;
            docCorners << rotatePoint(docPos, docCenter, rotation)
                       << rotatePoint(docPos + QPointF(currentSize.width(), 0), docCenter, rotation)
                       << rotatePoint(docPos + QPointF(currentSize.width(), currentSize.height()), docCenter, rotation)
                       << rotatePoint(docPos + QPointF(0, currentSize.height()), docCenter, rotation);
            
            // Convert corners to viewport coordinates
            QPolygonF vpCorners;
            for (const QPointF& pt : docCorners) {
                vpCorners << documentToViewport(pt);
            }
            
            // Source rect: the cache was rendered at original size at zoom level
            // Cache size in logical pixels (accounting for DPR)
            qreal cacheDpr = m_dragObjectRenderedCache.devicePixelRatio();
            QSizeF cacheLogicalSize(m_dragObjectRenderedCache.width() / cacheDpr,
                                    m_dragObjectRenderedCache.height() / cacheDpr);
            
            // The source rectangle maps to the original object's corners
            // (cache was rendered at m_resizeOriginalSize * m_zoomLevel)
            QPolygonF sourceRect;
            sourceRect << QPointF(0, 0)
                       << QPointF(cacheLogicalSize.width(), 0)
                       << QPointF(cacheLogicalSize.width(), cacheLogicalSize.height())
                       << QPointF(0, cacheLogicalSize.height());
            
            // Use quadToQuad to create transform from cache to viewport polygon
            // This correctly handles rotation, scaling, and perspective
            QTransform blitTransform;
            if (QTransform::quadToQuad(sourceRect, vpCorners, blitTransform)) {
                painter.save();
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                painter.setTransform(blitTransform, true);
                painter.drawPixmap(0, 0, m_dragObjectRenderedCache);
                painter.restore();
            } else {
                // Fallback: simple draw at viewport position (shouldn't normally happen)
                QPointF vpPos = documentToViewport(docPos);
                painter.drawPixmap(vpPos.toPoint(), m_dragObjectRenderedCache);
            }
        }
    } else {
        // Fallback: render objects directly (multi-selection or no cache)
        if (m_selectedObjects.isEmpty()) return;
        
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        
        for (InsertedObject* obj : m_selectedObjects) {
            if (!obj || !obj->visible) continue;
            
            // BF.4 FIX: Only calculate the page/tile ORIGIN, not origin + obj->position.
            QPointF origin;
            
            if (m_document->isEdgeless()) {
                for (const auto& coord : m_document->allLoadedTileCoords()) {
                    Page* tile = m_document->getTile(coord.first, coord.second);
                    if (!tile) continue;
                    
                    for (const auto& tileObj : tile->objects) {
                        if (tileObj.get() == obj) {
                            origin = QPointF(coord.first * Document::EDGELESS_TILE_SIZE,
                                            coord.second * Document::EDGELESS_TILE_SIZE);
                            break;
                        }
                    }
                }
            } else {
                // PERF FIX: Only search loaded pages to avoid triggering lazy loading
                // Selected objects must be on already-loaded pages
                for (int i : m_document->loadedPageIndices()) {
                    Page* page = m_document->page(i);  // Already loaded, no disk I/O
                    if (!page) continue;
                    
                    for (const auto& pageObj : page->objects) {
                        if (pageObj.get() == obj) {
                            origin = pagePosition(i);
                            break;
                        }
                    }
                }
            }
            
            QPointF viewportOrigin = documentToViewport(origin);
            
            painter.save();
            painter.translate(viewportOrigin);
            painter.scale(m_zoomLevel, m_zoomLevel);
            obj->render(painter, 1.0);
            painter.restore();
        }
    }
    
    // Also render the selection handles
    renderObjectSelection(painter);
}

// -----------------------------------------------------------------------------
// Phase O4.1.2: Pre-render selected objects to cache at current zoom level
// BF-Rotation: Renders at IDENTITY rotation (like lasso selection cache).
// The rotation is applied during rendering via quadToQuad in renderSelectedObjectsOnly().
// -----------------------------------------------------------------------------
void DocumentViewport::cacheSelectedObjectsForDrag()
{
    
    if (m_selectedObjects.isEmpty() || !m_document) {
        m_dragObjectRenderedCache = QPixmap();
        return;
    }
    
    // For now, only cache single object selection (most common case)
    if (m_selectedObjects.size() != 1) {
        m_dragObjectRenderedCache = QPixmap();
        return;
    }
    
    InsertedObject* obj = m_selectedObjects.first();
    if (!obj || !obj->visible) {
        m_dragObjectRenderedCache = QPixmap();
        return;
    }
    
    // Find and cache which page/tile contains this object
    m_dragObjectPageIndex = -1;
    m_dragObjectTileCoord = {0, 0};
    
    if (m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile) continue;
            
            for (const auto& tileObj : tile->objects) {
                if (tileObj.get() == obj) {
                    m_dragObjectTileCoord = coord;
                    break;
                }
            }
        }
    } else {
        // PERF FIX: Only search loaded pages to avoid triggering lazy loading
        // Selected objects must be on already-loaded pages
        for (int i : m_document->loadedPageIndices()) {
            Page* page = m_document->page(i);  // Already loaded, no disk I/O
            if (!page) continue;
            
            for (const auto& pageObj : page->objects) {
                if (pageObj.get() == obj) {
                    m_dragObjectPageIndex = i;
                    break;
                }
            }
        }
    }
    
    // Calculate the size of the rendered object at current zoom
    // FIX: Only create cache for the object SIZE, not position + size!
    qreal dpr = devicePixelRatioF();
    QSizeF objectSize = obj->size * m_zoomLevel;
    
    // Cache should only be the size of the object itself
    QSize cacheSize(qCeil(objectSize.width() * dpr) + 2,
                    qCeil(objectSize.height() * dpr) + 2);
    
    if (cacheSize.width() <= 0 || cacheSize.height() <= 0) {
        m_dragObjectRenderedCache = QPixmap();
        return;
    }
    
    // Create the cache pixmap
    m_dragObjectRenderedCache = QPixmap(cacheSize);
    m_dragObjectRenderedCache.setDevicePixelRatio(dpr);
    m_dragObjectRenderedCache.fill(Qt::transparent);
    
    // BF-Rotation: Render at IDENTITY rotation (rotation = 0)
    // This matches the lasso selection approach where cache is at identity
    // and the transform is applied during rendering via quadToQuad.
    qreal originalRotation = obj->rotation;
    obj->rotation = 0.0;  // Temporarily set to identity
    
    // Render the object to the cache
    // IMPORTANT: Translate by -position so object renders at (0,0) in cache
    // ImageObject::render() internally draws at (position.x * zoom, position.y * zoom)
    QPainter cachePainter(&m_dragObjectRenderedCache);
    cachePainter.setRenderHint(QPainter::Antialiasing, true);
    cachePainter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    cachePainter.scale(m_zoomLevel, m_zoomLevel);
    cachePainter.translate(-obj->position);  // Offset so object renders at (0,0)
    obj->render(cachePainter, 1.0);
    cachePainter.end();
    
    // Restore original rotation
    obj->rotation = originalRotation;
}

void DocumentViewport::rebuildSelectionCache()
{
    if (!m_lassoSelection.isValid()) {
        m_selectionStrokeCache = QPixmap();
        m_selectionCacheDirty = true;
        m_selectionHasTransparency = false;
        return;
    }
    
    qreal dpr = devicePixelRatioF();
    QRectF bounds = m_lassoSelection.boundingBox;
    
    // Add padding for stroke thickness (strokes may extend beyond bounding box)
    constexpr qreal STROKE_PADDING = 20.0;
    bounds.adjust(-STROKE_PADDING, -STROKE_PADDING, STROKE_PADDING, STROKE_PADDING);
    
    // Calculate cache size at current zoom with high DPI support
    int cacheW = qCeil(bounds.width() * m_zoomLevel * dpr);
    int cacheH = qCeil(bounds.height() * m_zoomLevel * dpr);
    
    // Safety check: prevent excessively large caches
    constexpr int MAX_CACHE_DIM = 4096;
    if (cacheW > MAX_CACHE_DIM || cacheH > MAX_CACHE_DIM || cacheW <= 0 || cacheH <= 0) {
        // Fall back to non-cached rendering for very large selections
        m_selectionStrokeCache = QPixmap();
        m_selectionCacheDirty = true;
        m_selectionHasTransparency = false;
        return;
    }
    
    // P4: Detect semi-transparent strokes
    // We need to handle semi-transparent strokes specially to prevent alpha compounding
    // But we must preserve the relative opacity between different strokes
    m_selectionHasTransparency = false;
    for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
        if (stroke.color.alpha() < 255) {
            m_selectionHasTransparency = true;
            break;
        }
    }
    
    // Create cache pixmap
    m_selectionStrokeCache = QPixmap(cacheW, cacheH);
    m_selectionStrokeCache.setDevicePixelRatio(dpr);
    m_selectionStrokeCache.fill(Qt::transparent);
    
    // Render strokes to cache at identity transform
    QPainter cachePainter(&m_selectionStrokeCache);
    cachePainter.setRenderHint(QPainter::Antialiasing, true);
    
    // Scale to current zoom and offset to cache origin
    cachePainter.scale(m_zoomLevel, m_zoomLevel);
    cachePainter.translate(-bounds.topLeft());
    
    // P4: Render each stroke at identity (no selection transform)
    // For semi-transparent strokes, render to a temp buffer with full opacity,
    // then composite with the stroke's alpha. Opaque strokes render directly.
    for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
        int strokeAlpha = stroke.color.alpha();
        
        if (strokeAlpha < 255) {
            // Semi-transparent stroke: render opaque to temp buffer, then composite
            // This prevents alpha compounding within the stroke's self-intersections
            QRectF strokeBounds = stroke.boundingBox;
            strokeBounds.adjust(-stroke.baseThickness, -stroke.baseThickness,
                               stroke.baseThickness, stroke.baseThickness);
            
            // Create temp buffer for this stroke
            int tempW = qCeil(strokeBounds.width() * m_zoomLevel * dpr) + 4;
            int tempH = qCeil(strokeBounds.height() * m_zoomLevel * dpr) + 4;
            
            // Safety check for temp buffer size
            if (tempW > 0 && tempH > 0 && tempW <= 4096 && tempH <= 4096) {
                QPixmap tempBuffer(tempW, tempH);
                tempBuffer.setDevicePixelRatio(dpr);
                tempBuffer.fill(Qt::transparent);
                
                QPainter tempPainter(&tempBuffer);
                tempPainter.setRenderHint(QPainter::Antialiasing, true);
                tempPainter.scale(m_zoomLevel, m_zoomLevel);
                tempPainter.translate(-strokeBounds.topLeft());
                
                // Render stroke with full opacity
                VectorStroke opaqueStroke = stroke;
                opaqueStroke.color.setAlpha(255);
                VectorLayer::renderStroke(tempPainter, opaqueStroke);
                tempPainter.end();
                
                // Composite temp buffer to cache with stroke's alpha
                cachePainter.save();
                cachePainter.resetTransform();  // Work in cache pixel coords
                cachePainter.setOpacity(strokeAlpha / 255.0);
                
                // Calculate where to blit in cache coordinates
                QPointF cachePos = (strokeBounds.topLeft() - bounds.topLeft()) * m_zoomLevel;
                cachePainter.drawPixmap(cachePos, tempBuffer);
                
                cachePainter.setOpacity(1.0);
                cachePainter.restore();
            } else {
                // Fallback: render directly (may have alpha compounding)
                VectorLayer::renderStroke(cachePainter, stroke);
            }
        } else {
            // Opaque stroke: render directly
            VectorLayer::renderStroke(cachePainter, stroke);
        }
    }
    
    cachePainter.end();
    
    // Store cache metadata
    m_selectionCacheBounds = bounds;
    m_selectionCacheZoom = m_zoomLevel;
    m_selectionCacheDirty = false;
}

void DocumentViewport::renderLassoSelection(QPainter& painter)
{
    if (!m_lassoSelection.isValid()) {
        return;
    }
    
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    
    // P3: Check if cache needs rebuild (dirty or zoom changed)
    bool useCache = true;
    if (m_selectionCacheDirty || !qFuzzyCompare(m_selectionCacheZoom, m_zoomLevel)) {
        rebuildSelectionCache();
    }
    
    // If cache is still invalid (very large selection), fall back to direct rendering
    if (m_selectionStrokeCache.isNull()) {
        useCache = false;
    }
    
    if (useCache) {
        // P3: Render using cached pixmap with transform applied
        QTransform selectionTransform = buildSelectionTransform();
        
        // Calculate page origin for paged mode
        QPointF pageOrigin;
        if (!m_document->isEdgeless()) {
            pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        }
        
        // The cache was rendered at identity with cache bounds as origin.
        // We need to:
        // 1. Position at cache bounds origin (in document coords)
        // 2. Apply selection transform (rotate/scale around selection center, then offset)
        // 3. Convert to viewport coordinates
        
        // Transform the cache bounds corners through the selection transform
        QRectF cacheBounds = m_selectionCacheBounds;
        QPolygonF corners;
        corners << cacheBounds.topLeft() << cacheBounds.topRight()
                << cacheBounds.bottomRight() << cacheBounds.bottomLeft();
        
        // Apply selection transform to corners
        QPolygonF transformedCorners = selectionTransform.map(corners);
        
        // Convert to viewport coordinates
        QPolygonF vpCorners;
        for (const QPointF& pt : transformedCorners) {
            if (m_document->isEdgeless()) {
                vpCorners << documentToViewport(pt);
            } else {
                vpCorners << documentToViewport(pt + pageOrigin);
            }
        }
        
        // Use QTransform::quadToQuad to map the cache rectangle to the transformed polygon
        QPolygonF sourceRect;
        sourceRect << QPointF(0, 0)
                   << QPointF(cacheBounds.width() * m_zoomLevel, 0)
                   << QPointF(cacheBounds.width() * m_zoomLevel, cacheBounds.height() * m_zoomLevel)
                   << QPointF(0, cacheBounds.height() * m_zoomLevel);
        
        QTransform blitTransform;
        if (QTransform::quadToQuad(sourceRect, vpCorners, blitTransform)) {
            painter.save();
            painter.setTransform(blitTransform, true);
            // P4: Alpha is now baked into the cache per-stroke, no uniform alpha needed
            painter.drawPixmap(0, 0, m_selectionStrokeCache);
            painter.restore();
        } else {
            // Fallback: simple positioning (no rotation/scale - shouldn't normally happen)
            QPointF vpOrigin = m_document->isEdgeless() 
                ? documentToViewport(selectionTransform.map(cacheBounds.topLeft()))
                : documentToViewport(selectionTransform.map(cacheBounds.topLeft()) + pageOrigin);
            // P4: Alpha is now baked into the cache per-stroke, no uniform alpha needed
            painter.drawPixmap(vpOrigin, m_selectionStrokeCache);
        }
    } else {
        // Fallback: Direct rendering for very large selections
        QTransform transform = buildSelectionTransform();
        
        for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
            VectorStroke transformedStroke;
            transformedStroke.id = stroke.id;
            transformedStroke.color = stroke.color;
            transformedStroke.baseThickness = stroke.baseThickness;
            
            for (const StrokePoint& pt : stroke.points) {
                StrokePoint tPt;
                tPt.pos = transform.map(pt.pos);
                tPt.pressure = pt.pressure;
                transformedStroke.points.append(tPt);
            }
            transformedStroke.updateBoundingBox();
            
            painter.save();
            
            if (m_document->isEdgeless()) {
                painter.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
                painter.scale(m_zoomLevel, m_zoomLevel);
            } else {
                QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
                painter.translate(-m_panOffset.x() * m_zoomLevel, -m_panOffset.y() * m_zoomLevel);
                painter.scale(m_zoomLevel, m_zoomLevel);
                painter.translate(pageOrigin);
            }
            
            VectorLayer::renderStroke(painter, transformedStroke);
            painter.restore();
        }
    }
    
    // Draw the bounding box
    drawSelectionBoundingBox(painter);
    
    // Draw transform handles
    drawSelectionHandles(painter);
    
    painter.restore();
}

void DocumentViewport::drawSelectionBoundingBox(QPainter& painter)
{
    if (!m_lassoSelection.isValid()) {
        return;
    }
    
    QRectF box = m_lassoSelection.boundingBox;
    QTransform transform = buildSelectionTransform();
    
    // Transform the four corners
    QPolygonF corners;
    corners << box.topLeft() << box.topRight() 
            << box.bottomRight() << box.bottomLeft();
    corners = transform.map(corners);
    
    // Convert to viewport coordinates
    QPolygonF vpCorners;
    if (m_document->isEdgeless()) {
        for (const QPointF& pt : corners) {
            vpCorners << documentToViewport(pt);
        }
    } else {
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        for (const QPointF& pt : corners) {
            vpCorners << documentToViewport(pt + pageOrigin);
        }
    }
    
    // Draw dashed bounding box (marching ants style)
    // Use static offset that increments for animation effect
    static int dashOffset = 0;
    
    QPen blackPen(Qt::black, 1, Qt::DashLine);
    blackPen.setDashOffset(dashOffset);
    QPen whitePen(Qt::white, 1, Qt::DashLine);
    whitePen.setDashOffset(dashOffset + 4);  // Offset for contrast
    
    painter.setPen(whitePen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPolygon(vpCorners);
    
    painter.setPen(blackPen);
    painter.drawPolygon(vpCorners);
    
    // Note: For animated marching ants, call update() from a timer
    // and increment dashOffset. For now, static dashed line.
    // dashOffset = (dashOffset + 1) % 16;
}

QVector<QPointF> DocumentViewport::getHandlePositions() const
{
    // Returns 9 positions: 8 scale handles + 1 rotation handle
    // Positions are in document/page coordinates (before transform)
    QRectF box = m_lassoSelection.boundingBox;
    
    QVector<QPointF> positions;
    positions.reserve(9);
    
    // Scale handles: TL, T, TR, L, R, BL, B, BR (8 handles)
    positions << box.topLeft();                                    // 0: TopLeft
    positions << QPointF(box.center().x(), box.top());             // 1: Top
    positions << box.topRight();                                   // 2: TopRight
    positions << QPointF(box.left(), box.center().y());            // 3: Left
    positions << QPointF(box.right(), box.center().y());           // 4: Right
    positions << box.bottomLeft();                                 // 5: BottomLeft
    positions << QPointF(box.center().x(), box.bottom());          // 6: Bottom
    positions << box.bottomRight();                                // 7: BottomRight
    
    // Rotation handle: above top center
    // Use a fixed offset in document coords (will scale with zoom)
    qreal rotateOffset = ROTATE_HANDLE_OFFSET / m_zoomLevel;
    positions << QPointF(box.center().x(), box.top() - rotateOffset);  // 8: Rotate
    
    return positions;
}

void DocumentViewport::drawSelectionHandles(QPainter& painter)
{
    if (!m_lassoSelection.isValid()) {
        return;
    }
    
    QTransform transform = buildSelectionTransform();
    QVector<QPointF> handlePositions = getHandlePositions();
    
    // Determine page origin for coordinate conversion
    QPointF pageOrigin;
    if (!m_document->isEdgeless()) {
        pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
    }
    
    // Convert handle positions to viewport coordinates
    auto toViewport = [&](const QPointF& docPt) -> QPointF {
        QPointF transformed = transform.map(docPt);
        if (m_document->isEdgeless()) {
            return documentToViewport(transformed);
        } else {
            return documentToViewport(transformed + pageOrigin);
        }
    };
    
    // Draw style for handles
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen handlePen(Qt::black, 1);
    painter.setPen(handlePen);
    painter.setBrush(Qt::white);
    
    // Draw the 8 scale handles (squares)
    qreal halfSize = HANDLE_VISUAL_SIZE / 2.0;
    for (int i = 0; i < 8; ++i) {
        QPointF vpPos = toViewport(handlePositions[i]);
        QRectF handleRect(vpPos.x() - halfSize, vpPos.y() - halfSize,
                          HANDLE_VISUAL_SIZE, HANDLE_VISUAL_SIZE);
        painter.drawRect(handleRect);
    }
    
    // Draw rotation handle (circle) and connecting line
    QPointF topCenterVp = toViewport(handlePositions[1]);  // Top center
    QPointF rotateVp = toViewport(handlePositions[8]);     // Rotation handle
    
    // Line from top center to rotation handle
    painter.setPen(QPen(Qt::black, 1));
    painter.drawLine(topCenterVp, rotateVp);
    
    // Rotation handle circle
    painter.setBrush(Qt::white);
    painter.drawEllipse(rotateVp, halfSize, halfSize);
    
    // Draw a small rotation indicator inside the circle
    painter.setPen(QPen(Qt::black, 1));
    QPointF arrowStart(rotateVp.x() - halfSize * 0.4, rotateVp.y());
    QPointF arrowEnd(rotateVp.x() + halfSize * 0.4, rotateVp.y() - halfSize * 0.3);
    painter.drawLine(arrowStart, rotateVp);
    painter.drawLine(rotateVp, arrowEnd);
}

DocumentViewport::HandleHit DocumentViewport::hitTestSelectionHandles(const QPointF& viewportPos) const
{
    if (!m_lassoSelection.isValid()) {
        return HandleHit::None;
    }
    
    QTransform transform = buildSelectionTransform();
    QVector<QPointF> handlePositions = getHandlePositions();
    
    // Determine page origin for coordinate conversion
    QPointF pageOrigin;
    if (!m_document->isEdgeless()) {
        pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
    }
    
    // Convert handle positions to viewport coordinates
    auto toViewport = [&](const QPointF& docPt) -> QPointF {
        QPointF transformed = transform.map(docPt);
        if (m_document->isEdgeless()) {
            return documentToViewport(transformed);
        } else {
            return documentToViewport(transformed + pageOrigin);
        }
    };
    
    // Touch-friendly hit area (larger than visual)
    qreal hitRadius = HANDLE_HIT_SIZE / 2.0;
    
    // Map handle indices to HandleHit enum
    // Order matches getHandlePositions(): TL(0), T(1), TR(2), L(3), R(4), BL(5), B(6), BR(7), Rotate(8)
    static const HandleHit handleTypes[] = {
        HandleHit::TopLeft, HandleHit::Top, HandleHit::TopRight,
        HandleHit::Left, HandleHit::Right,
        HandleHit::BottomLeft, HandleHit::Bottom, HandleHit::BottomRight,
        HandleHit::Rotate
    };
    
    // Test rotation handle first (highest priority, on top visually)
    {
        QPointF vpPos = toViewport(handlePositions[8]);
        qreal dx = viewportPos.x() - vpPos.x();
        qreal dy = viewportPos.y() - vpPos.y();
        if (dx * dx + dy * dy <= hitRadius * hitRadius) {
            return HandleHit::Rotate;
        }
    }
    
    // Test scale handles in reverse order (corners have priority over edges)
    // Test corners: TL, TR, BL, BR (indices 0, 2, 5, 7)
    int cornerIndices[] = {0, 2, 5, 7};
    for (int idx : cornerIndices) {
        QPointF vpPos = toViewport(handlePositions[idx]);
        qreal dx = viewportPos.x() - vpPos.x();
        qreal dy = viewportPos.y() - vpPos.y();
        if (dx * dx + dy * dy <= hitRadius * hitRadius) {
            return handleTypes[idx];
        }
    }
    
    // Test edge handles: T, L, R, B (indices 1, 3, 4, 6)
    int edgeIndices[] = {1, 3, 4, 6};
    for (int idx : edgeIndices) {
        QPointF vpPos = toViewport(handlePositions[idx]);
        qreal dx = viewportPos.x() - vpPos.x();
        qreal dy = viewportPos.y() - vpPos.y();
        if (dx * dx + dy * dy <= hitRadius * hitRadius) {
            return handleTypes[idx];
        }
    }
    
    // Test if inside bounding box (for move)
    // Transform the bounding box corners and check if point is inside
    QRectF box = m_lassoSelection.boundingBox;
    QPolygonF corners;
    corners << box.topLeft() << box.topRight() 
            << box.bottomRight() << box.bottomLeft();
    corners = transform.map(corners);
    
    // Convert to viewport
    QPolygonF vpCorners;
    for (const QPointF& pt : corners) {
        if (m_document->isEdgeless()) {
            vpCorners << documentToViewport(pt);
        } else {
            vpCorners << documentToViewport(pt + pageOrigin);
        }
    }
    
    if (vpCorners.containsPoint(viewportPos, Qt::OddEvenFill)) {
        return HandleHit::Inside;
    }
    
    return HandleHit::None;
}

void DocumentViewport::startSelectionTransform(HandleHit handle, const QPointF& viewportPos)
{
    if (!m_lassoSelection.isValid() || handle == HandleHit::None) {
        return;
    }
    
    m_isTransformingSelection = true;
    m_transformHandle = handle;
    m_transformStartPos = viewportPos;
    
    // P5: Capture background snapshot for fast transform rendering
    // Only capture if we don't already have a valid snapshot
    // (consecutive transforms reuse the existing snapshot)
    if (m_selectionBackgroundSnapshot.isNull()) {
        captureSelectionBackground();
    }
    
    // Store document position for coordinate-independent calculations
    if (m_document->isEdgeless()) {
        m_transformStartDocPos = viewportToDocument(viewportPos);
    } else {
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        m_transformStartDocPos = viewportToDocument(viewportPos) - pageOrigin;
    }
    
    // CR-2B-8 + CR-2B-9: Before starting a new transform, "bake in" only the OFFSET.
    // 
    // We must NOT bake in rotation or scale because:
    // - Rotation: Baking creates an axis-aligned bounding box, losing the tilt.
    //   Subsequent operations would use X/Y axes instead of the rotated axes.
    // - Scale: Similar issue - we'd lose the local coordinate orientation.
    //
    // ONLY offset is safe to bake in because it's pure translation.
    // Rotation and scale remain as cumulative values.
    if (!m_lassoSelection.offset.isNull()) {
        // Translate bounding box and origin by the offset
        m_lassoSelection.boundingBox.translate(m_lassoSelection.offset);
        m_lassoSelection.transformOrigin += m_lassoSelection.offset;
        
        // Translate stored strokes to match
        for (VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
            for (StrokePoint& pt : stroke.points) {
                pt.pos += m_lassoSelection.offset;
            }
            stroke.updateBoundingBox();
        }
        
        // Reset offset only (rotation and scale remain)
        m_lassoSelection.offset = QPointF(0, 0);
        
        // P3: Strokes changed, invalidate cache so it rebuilds with new positions
        invalidateSelectionCache();
    }
    
    // Store current transform state so we can compute deltas
    m_transformStartBounds = m_lassoSelection.boundingBox;
    m_transformStartRotation = m_lassoSelection.rotation;
    m_transformStartScaleX = m_lassoSelection.scaleX;
    m_transformStartScaleY = m_lassoSelection.scaleY;
    m_transformStartOffset = m_lassoSelection.offset;
}

void DocumentViewport::updateSelectionTransform(const QPointF& viewportPos)
{
    if (!m_isTransformingSelection || !m_lassoSelection.isValid()) {
        return;
    }
    
    // Get current document position
    QPointF currentDocPos;
    if (m_document->isEdgeless()) {
        currentDocPos = viewportToDocument(viewportPos);
    } else {
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        currentDocPos = viewportToDocument(viewportPos) - pageOrigin;
    }
    
    switch (m_transformHandle) {
        case HandleHit::Inside: {
            // Move: offset by delta in document coordinates
            QPointF delta = currentDocPos - m_transformStartDocPos;
            m_lassoSelection.offset = m_transformStartOffset + delta;
            break;
        }
        
        case HandleHit::Rotate: {
            // Rotate around transform origin
            // Calculate angle from origin to start and current positions
            QPointF origin = m_lassoSelection.transformOrigin;
            
            // Use viewport coordinates for angle calculation (more intuitive for user)
            QPointF originVp;
            if (m_document->isEdgeless()) {
                originVp = documentToViewport(origin);
            } else {
                QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
                originVp = documentToViewport(origin + pageOrigin);
            }
            
            qreal startAngle = std::atan2(m_transformStartPos.y() - originVp.y(),
                                          m_transformStartPos.x() - originVp.x());
            qreal currentAngle = std::atan2(viewportPos.y() - originVp.y(),
                                            viewportPos.x() - originVp.x());
            
            qreal deltaAngle = (currentAngle - startAngle) * 180.0 / M_PI;
            m_lassoSelection.rotation = m_transformStartRotation + deltaAngle;
            break;
        }
        
        case HandleHit::TopLeft:
        case HandleHit::Top:
        case HandleHit::TopRight:
        case HandleHit::Left:
        case HandleHit::Right:
        case HandleHit::BottomLeft:
        case HandleHit::Bottom:
        case HandleHit::BottomRight:
            // Scale handles
            updateScaleFromHandle(m_transformHandle, viewportPos);
            break;
            
        case HandleHit::None:
            break;
    }
    
    // P2: Dirty region update - only repaint selection area + handles
    // Calculate visual bounds in viewport coordinates
    QRectF visualBoundsVp = getSelectionVisualBounds();
    if (!visualBoundsVp.isEmpty()) {
        // Expand for handles and rotation handle offset
        visualBoundsVp.adjust(
            -HANDLE_HIT_SIZE, 
            -ROTATE_HANDLE_OFFSET - HANDLE_HIT_SIZE,  // Rotation handle above
            HANDLE_HIT_SIZE, 
            HANDLE_HIT_SIZE
        );
        update(visualBoundsVp.toRect());
    } else {
        update();  // Fallback to full update
    }
}

QRectF DocumentViewport::getSelectionVisualBounds() const
{
    // Calculate the visual bounding box of the selection in viewport coordinates
    if (!m_lassoSelection.isValid()) {
        return QRectF();
    }
    
    QRectF box = m_lassoSelection.boundingBox;
    QTransform transform = buildSelectionTransform();
    
    // Transform the four corners
    QPolygonF corners;
    corners << box.topLeft() << box.topRight() 
            << box.bottomRight() << box.bottomLeft();
    corners = transform.map(corners);
    
    // Convert to viewport coordinates and get bounding rect
    QPolygonF vpCorners;
    if (m_document && m_document->isEdgeless()) {
        for (const QPointF& pt : corners) {
            vpCorners << documentToViewport(pt);
        }
    } else {
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        for (const QPointF& pt : corners) {
            vpCorners << documentToViewport(pt + pageOrigin);
        }
    }
    
    return vpCorners.boundingRect();
}

void DocumentViewport::updateScaleFromHandle(HandleHit handle, const QPointF& viewportPos)
{
    // Get current document position
    QPointF currentDocPos;
    if (m_document->isEdgeless()) {
        currentDocPos = viewportToDocument(viewportPos);
    } else {
        QPointF pageOrigin = pagePosition(m_lassoSelection.sourcePageIndex);
        currentDocPos = viewportToDocument(viewportPos) - pageOrigin;
    }
    
    QPointF origin = m_lassoSelection.transformOrigin;
    QRectF startBounds = m_transformStartBounds;
    
    // Calculate original distances from center to edges
    qreal origLeft = startBounds.left() - origin.x();
    qreal origRight = startBounds.right() - origin.x();
    qreal origTop = startBounds.top() - origin.y();
    qreal origBottom = startBounds.bottom() - origin.y();
    
    // Calculate new distance from origin to current position
    qreal dx = currentDocPos.x() - origin.x();
    qreal dy = currentDocPos.y() - origin.y();
    
    // Apply rotation to get the position relative to the unrotated bounds
    qreal rotRad = m_transformStartRotation * M_PI / 180.0;
    qreal cosR = std::cos(-rotRad);
    qreal sinR = std::sin(-rotRad);
    qreal localX = dx * cosR - dy * sinR;
    qreal localY = dx * sinR + dy * cosR;
    
    // Calculate scale factors based on which handle is being dragged
    qreal newScaleX = m_transformStartScaleX;
    qreal newScaleY = m_transformStartScaleY;
    
    switch (handle) {
        case HandleHit::TopLeft:
            if (std::abs(origLeft) > 0.001) newScaleX = localX / origLeft;
            if (std::abs(origTop) > 0.001) newScaleY = localY / origTop;
            break;
            
        case HandleHit::Top:
            if (std::abs(origTop) > 0.001) newScaleY = localY / origTop;
            break;
            
        case HandleHit::TopRight:
            if (std::abs(origRight) > 0.001) newScaleX = localX / origRight;
            if (std::abs(origTop) > 0.001) newScaleY = localY / origTop;
            break;
            
        case HandleHit::Left:
            if (std::abs(origLeft) > 0.001) newScaleX = localX / origLeft;
            break;
            
        case HandleHit::Right:
            if (std::abs(origRight) > 0.001) newScaleX = localX / origRight;
            break;
            
        case HandleHit::BottomLeft:
            if (std::abs(origLeft) > 0.001) newScaleX = localX / origLeft;
            if (std::abs(origBottom) > 0.001) newScaleY = localY / origBottom;
            break;
            
        case HandleHit::Bottom:
            if (std::abs(origBottom) > 0.001) newScaleY = localY / origBottom;
            break;
            
        case HandleHit::BottomRight:
            if (std::abs(origRight) > 0.001) newScaleX = localX / origRight;
            if (std::abs(origBottom) > 0.001) newScaleY = localY / origBottom;
            break;
            
        default:
            break;
    }
    
    // Clamp scale to reasonable values (prevent inversion and extreme scaling)
    // Use 0.1 minimum to allow shrinking but prevent disappearance
    newScaleX = qBound(0.1, newScaleX, 10.0);
    newScaleY = qBound(0.1, newScaleY, 10.0);
    
    m_lassoSelection.scaleX = newScaleX;
    m_lassoSelection.scaleY = newScaleY;
}

void DocumentViewport::finalizeSelectionTransform()
{
    m_isTransformingSelection = false;
    m_transformHandle = HandleHit::None;
    // Transform is applied visually; actual stroke modification happens on:
    // - Click elsewhere (apply and clear)
    // - Paste (apply to new location)
    // - Delete (remove originals)
    update();
}

void DocumentViewport::transformStrokePoints(VectorStroke& stroke, const QTransform& transform)
{
    for (StrokePoint& pt : stroke.points) {
        pt.pos = transform.map(pt.pos);
    }
    stroke.updateBoundingBox();
}

void DocumentViewport::applySelectionTransform()
{
    if (!m_lassoSelection.isValid() || !m_document) {
        return;
    }
    
    QTransform transform = buildSelectionTransform();
    
    UndoAction undoAction;
    undoAction.type = UndoAction::TransformSelection;
    undoAction.layerIndex = m_lassoSelection.sourceLayerIndex;

    if (m_document->isEdgeless()) {
        // ========== EDGELESS MODE ==========
        auto tiles = m_document->allLoadedTileCoords();
        for (const auto& coord : tiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || m_lassoSelection.sourceLayerIndex >= tile->layerCount()) continue;
            VectorLayer* layer = tile->layer(m_lassoSelection.sourceLayerIndex);
            if (!layer) continue;

            QVector<VectorStroke>& layerStrokes = layer->strokes();
            for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
                for (const VectorStroke& selectedStroke : m_lassoSelection.selectedStrokes) {
                    if (layerStrokes[i].id == selectedStroke.id) {
                        UndoAction::StrokeSegment seg;
                        seg.tileCoord = coord;
                        seg.stroke = layerStrokes[i];
                        undoAction.removedSegments.append(seg);
                        layerStrokes.removeAt(i);
                        layer->invalidateStrokeCache();
                        m_document->markTileDirty(coord);
                        break;
                    }
                }
            }
        }

        for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
            VectorStroke transformedStroke = stroke;
            transformStrokePoints(transformedStroke, transform);
            auto addedSegments = addStrokeToEdgelessTiles(transformedStroke, m_lassoSelection.sourceLayerIndex);
            for (const auto& s : addedSegments) {
                UndoAction::StrokeSegment seg;
                seg.tileCoord = s.first;
                seg.stroke = s.second;
                undoAction.addedSegments.append(seg);
            }
        }
    } else {
        // ========== PAGED MODE (with cross-page relocation) ==========
        int srcPage = m_lassoSelection.sourcePageIndex;
        if (srcPage < 0 || srcPage >= m_document->pageCount()) return;

        Page* page = m_document->page(srcPage);
        if (!page) return;
        VectorLayer* layer = page->layer(m_lassoSelection.sourceLayerIndex);
        if (!layer) return;

        // Remove original strokes from source page
        QVector<VectorStroke>& layerStrokes = layer->strokes();
        for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
            for (const VectorStroke& selectedStroke : m_lassoSelection.selectedStrokes) {
                if (layerStrokes[i].id == selectedStroke.id) {
                    UndoAction::StrokeSegment seg;
                    seg.pageIndex = srcPage;
                    seg.stroke = layerStrokes[i];
                    undoAction.removedSegments.append(seg);
                    layerStrokes.removeAt(i);
                    break;
                }
            }
        }
        layer->invalidateStrokeCache();

        // Add transformed strokes -- each may land on a different page
        QPointF srcOrigin = pagePosition(srcPage);
        for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
            VectorStroke transformedStroke = stroke;
            transformStrokePoints(transformedStroke, transform);
            transformedStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            transformedStroke.updateBoundingBox();

            // Determine destination page by stroke centre in document coords
            QPointF docCenter = srcOrigin + transformedStroke.boundingBox.center();
            int destPage = pageAtPoint(docCenter);
            if (destPage < 0) {
                // Landed in page gap -- snap to nearest page
                qreal minDist = std::numeric_limits<qreal>::max();
                for (int p = 0; p < m_document->pageCount(); ++p) {
                    QRectF pr = pageRect(p);
                    qreal dist = qAbs(docCenter.y() - pr.center().y());
                    if (dist < minDist) { minDist = dist; destPage = p; }
                }
                if (destPage < 0) destPage = srcPage;
            }

            // If destination differs, translate stroke points to destination-local coords
            if (destPage != srcPage) {
                QPointF dstOrigin = pagePosition(destPage);
                QPointF offset = srcOrigin - dstOrigin;
                for (auto& pt : transformedStroke.points)
                    pt.pos += offset;
                transformedStroke.updateBoundingBox();
            }

            Page* dstPageObj = m_document->page(destPage);
            if (!dstPageObj) continue;
            while (dstPageObj->layerCount() <= m_lassoSelection.sourceLayerIndex)
                dstPageObj->addLayer(QString("Layer %1").arg(dstPageObj->layerCount() + 1));
            VectorLayer* dstLayer = dstPageObj->layer(m_lassoSelection.sourceLayerIndex);
            if (!dstLayer) continue;
            dstLayer->addStroke(transformedStroke);
            dstLayer->invalidateStrokeCache();
            m_document->markPageDirty(destPage);

            UndoAction::StrokeSegment seg;
            seg.pageIndex = destPage;
            seg.stroke = transformedStroke;
            undoAction.addedSegments.append(seg);
        }

        m_document->markPageDirty(srcPage);
    }

    if (!undoAction.removedSegments.isEmpty() || !undoAction.addedSegments.isEmpty()) {
        markOcrDirtyTiles(undoAction);
        pushUndoAction(undoAction);
        emit strokesChanged();
    }
    
    clearLassoSelection();
    emit documentModified();

    if (!m_document->isEdgeless()) {
        QSet<int> pages;
        for (const auto& s : undoAction.removedSegments) if (s.pageIndex >= 0) pages.insert(s.pageIndex);
        for (const auto& s : undoAction.addedSegments) if (s.pageIndex >= 0) pages.insert(s.pageIndex);
        for (int p : pages) emit pageModified(p);
    }
}

void DocumentViewport::cancelSelectionTransform()
{
    // Simply clear the selection without applying the transform
    // The original strokes remain untouched
    clearLassoSelection();
}

bool DocumentViewport::handleEscapeKey()
{
    // Handle Escape key for cancelling selections/states.
    // Returns true if something was cancelled, false if nothing to cancel.
    // Called by MainWindow to determine whether to toggle to launcher.
    if (m_inlineEditSession.active) {
        cancelInlineTextEdit();
        return true;
    }

    // Adjust ranks with the inline editor rather than with the plain text
    // selection below: it is a modal session over a real object, and Esc is the
    // only way to abandon a botched re-range without leaving an undo entry.
    if (m_adjustSession.active) {
        cancelHighlightAdjust();
        return true;
    }
    
    // Priority 1: Cancel lasso selection or drawing (Lasso tool only)
    // Note: Lasso selection is cleared when switching away from Lasso tool,
    // so this check only needs to handle the Lasso tool.
    if (m_currentTool == ToolType::Lasso) {
        if (m_lassoSelection.isValid() || m_isDrawingLasso) {
            cancelSelectionTransform();
            return true;
        }
    }
    
    // Priority 2: Cancel an in-progress ObjectSelect gesture.
    if (m_currentTool == ToolType::ObjectSelect
        && (m_isCreatingTextBox || m_isDraggingObjects || m_isResizingObject)) {
        cancelObjectPointerGesture();
        return true;
    }

    // Priority 3: Abandon a half-made position link. Ranked above deselection
    // because it is the more specific state and is not tied to a tool, and
    // because deselecting is still one more Esc away.
    if (m_positionPairing.active) {
        cancelPositionLinkPairing();
        return true;
    }

    // Priority 4: Deselect objects or clear object clipboard (ObjectSelect tool only)
    if (m_currentTool == ToolType::ObjectSelect) {
        if (hasSelectedObjects() || !s_objectClipboard.isEmpty()) {
            cancelObjectSelectAction();
            return true;
        }
    }
    
    // Priority 5: Cancel text selection (Highlighter tool only)
    // Note: Text selection is cleared when switching away from Highlighter tool.
    if (m_currentTool == ToolType::Highlighter) {
        if (m_textSelection.isValid() || m_textSelection.isSelecting) {
            bool hadValidSelection = m_textSelection.isValid();
            m_textSelection.clear();
            if (hadValidSelection) {
                emit textSelectionChanged(false);
            }
            update();
            return true;
        }
    }
    
    // Nothing to cancel
    return false;
}

// ===== Context-Dependent Shortcut Handlers =====
// Called by MainWindow's QShortcut system

void DocumentViewport::handleCopyAction()
{
    // Copy behavior depends on current tool and selection state
    switch (m_currentTool) {
        case ToolType::Lasso:
            if (m_lassoSelection.isValid()) {
                copySelection();
            }
            break;
            
        case ToolType::ObjectSelect:
            // An annotation's copyable content is its text, not the object. The
            // object itself carries link slots that mean nothing at a second
            // location, which is why it has no object-copy path at all.
            if (selectedLinkForBar()) {
                copyAnnotationText();
            } else if (hasSelectedObjects()) {
                copySelectedObjects();
            }
            break;
            
        case ToolType::Highlighter:
            // Tap-to-select clears the text selection, so these two are
            // normally exclusive; the annotation wins if an Adjust session has
            // both live at once.
            if (selectedLinkForBar()) {
                copyAnnotationText();
            } else if (m_textSelection.isValid()) {
                copySelectedTextToClipboard();
            }
            break;
            
        default:
            // No copy action for other tools
            break;
    }
}

void DocumentViewport::handleCutAction()
{
    switch (m_currentTool) {
        case ToolType::Lasso:
            if (m_lassoSelection.isValid()) {
                cutSelection();
            }
            break;
            
        case ToolType::ObjectSelect:
            // Gated the way the context menu's Cut is, so the key and the menu
            // offer it on exactly the same selections. A link is excluded
            // because cutting is an object operation and a link has none; its
            // text is reachable through Copy.
            if (!selectedLinkForBar() && hasSelectedObjects()) {
                handleCopyAction();
                handleDeleteAction();
            }
            break;
            
        default:
            break;
    }
}

void DocumentViewport::handlePasteAction()
{
    if (!m_document) {
        return;
    }

    // Universal paste: whichever clipboard was written last wins. A tie
    // (both zero, or an internal copy that echoed to the system clipboard
    // in the same millisecond) prefers the internal clipboard, matching
    // the pre-universal behavior for strokes/objects.
    const bool internalNewer = s_internalClipboardStamp >= s_systemClipboardStamp;

    // Remember the tool to return to on the next empty-space click. Only the
    // first paste of a chain records it, so pasting twice in a row then
    // tapping empty space still lands back where the user started.
    if (!m_hasPrePasteTool) {
        m_hasPrePasteTool = true;
        m_prePasteTool = m_currentTool;
    }

    if (internalNewer) {
        if (pasteInternalClipboard()) {
            return;
        }
        pasteSystemClipboard();
    } else {
        if (pasteSystemClipboard()) {
            return;
        }
        pasteInternalClipboard();
    }

    // Nothing was pasted (empty clipboards): drop the pending return state.
    m_hasPrePasteTool = false;
}

bool DocumentViewport::pasteInternalClipboard()
{
    // Strokes first: an internal copy that carries both is the common case.
    if (s_clipboard.hasContent && !s_clipboard.strokes.isEmpty()) {
        // Stay on the lasso tool (or switch to it): the pasted strokes are
        // selected afterwards so they can be moved/resized right away.
        if (m_currentTool != ToolType::Lasso) {
            setCurrentTool(ToolType::Lasso);
            m_hasPrePasteTool = true;  // setCurrentTool() cleared it
        }
        pasteSelection();
        return true;
    }
    if (!s_objectClipboard.isEmpty()) {
        if (m_currentTool != ToolType::ObjectSelect) {
            setCurrentTool(ToolType::ObjectSelect);
            m_hasPrePasteTool = true;  // setCurrentTool() cleared it
        }
        pasteObjects();
        return true;
    }
    return false;
}

bool DocumentViewport::pasteSystemClipboard()
{
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard || !clipboard->mimeData()) {
        return false;
    }
    const QMimeData* mimeData = clipboard->mimeData();

    const QString textPayload = mimeData->hasText() ? mimeData->text() : QString();
    const bool hasTextContent = !textPayload.trimmed().isEmpty();
    const bool preferText = pastePrefersText(mimeData);

    // Helper: select mode so the follow-up empty-space tap dismisses the
    // pasted object instead of starting a new drag / opening a file dialog.
    auto prepareObjectTool = [this](ObjectInsertMode mode) {
        setObjectActionMode(ObjectActionMode::Select);
        if (m_currentTool != ToolType::ObjectSelect) {
            setObjectInsertMode(mode);
            setCurrentTool(ToolType::ObjectSelect);
            m_hasPrePasteTool = true;  // setCurrentTool() cleared it
        } else if (m_objectInsertMode != mode) {
            setObjectInsertMode(mode);
        }
    };

    // Text first when the clipboard carries usable text and the user prefers
    // it (the default). Excel/Word place both a cell bitmap and text/plain on
    // the clipboard; without this check the image branch won and cells pasted
    // as a picture. A pure screenshot has no text, so it is unaffected.
    if (preferText) {
        prepareObjectTool(ObjectInsertMode::Text);
        pasteTextAtPointer(textPayload);
        return true;
    }

    // Images: screenshots and copied pictures are the common non-stroke paste
    // source. Raw image data on the clipboard.
    if (mimeData->hasImage()) {
        prepareObjectTool(ObjectInsertMode::Image);
        insertImageFromClipboard();
        return true;
    }

    // Local files (Explorer/Dolphin copies): insert the first file that is
    // actually a readable image. A .txt/.docx/.xlsx URL is not an image and
    // must fall through rather than be silently swallowed here.
    const QString imagePath = firstReadableImagePath(mimeData);
    if (!imagePath.isEmpty()) {
        prepareObjectTool(ObjectInsertMode::Image);
        insertImageFromFile(imagePath);
        return true;
    }

    // Text fallback: reached when "image first" was chosen but no image was
    // actually present, so the text still gets pasted rather than lost.
    if (hasTextContent) {
        prepareObjectTool(ObjectInsertMode::Text);
        pasteTextAtPointer(textPayload);
        return true;
    }

    return false;
}

void DocumentViewport::pasteTextAtPointer(const QString& text)
{
    // Prefer the last pointer position (mouse or pen) when it is inside the
    // viewport; fall back to the viewport center.
    QPointF anchor = m_lastPointerPos;
    if (!rect().contains(anchor.toPoint())) {
        anchor = QPointF(width() / 2.0, height() / 2.0);
    }

    // Unlike a Text-tool click (fixed DEFAULT_CREATION_WIDTH), pasted text is
    // measured so the box follows its content. The cap keeps a long paragraph
    // inside the page; createTextBoxAtRect() still clamps the final position.
    const TextBoxObject::DefaultTextStyle style =
        TextBoxObject::loadDefaultStyle();
    const qreal edgelessCap =
        TextBoxObject::DEFAULT_CREATION_WIDTH * 2.0;

    if (m_document->isEdgeless()) {
        // Edgeless: document coordinates double as page coordinates.
        const QPointF docPt = viewportToDocument(anchor);
        const qreal textWidth = pastedTextWidth(text, style, edgelessCap);
        const QRectF rect(docPt.x() - textWidth / 2.0, docPt.y(),
                          textWidth, 1.0);
        createTextBoxAtRect(0, rect, anchor, text);
    } else {
        PageHit hit = viewportToPage(anchor);
        if (!hit.valid()) {
            // Pointer is off-page: fall back to the viewport center.
            const QPointF centerDoc = viewportCenterInDocument();
            hit = documentToPage(centerDoc);
            if (!hit.valid()) {
                return;
            }
            anchor = documentToViewport(
                pagePosition(hit.pageIndex) + hit.pagePoint);
        }
        const qreal pageWidth = m_document->pageSizeAt(hit.pageIndex).width();
        const qreal cap = pageWidth > 0.0 ? pageWidth : edgelessCap;
        const qreal textWidth = pastedTextWidth(text, style, cap);
        const QRectF rect(hit.pagePoint.x() - textWidth / 2.0,
                          hit.pagePoint.y(), textWidth, 1.0);
        createTextBoxAtRect(hit.pageIndex, rect, anchor, text);
    }
}

void DocumentViewport::handleDeleteAction()
{
    // Delete behavior depends on current tool and selection state
    switch (m_currentTool) {
        case ToolType::Lasso:
            if (m_lassoSelection.isValid()) {
                deleteSelection();
            }
            break;
            
        case ToolType::ObjectSelect:
            if (hasSelectedObjects()) {
                deleteSelectedObjects();
            }
            break;
            
        case ToolType::Highlighter:
            // An annotation selected by tapping its highlight is deletable here,
            // the same as it would be under ObjectSelect. With no annotation
            // selected there is nothing to delete: PDF text is not ours to
            // remove, and Escape is what drops a text selection.
            if (hasSelectedObjects()) {
                deleteSelectedObjects();
            }
            break;
            
        default:
            break;
    }
}

// ===== Clipboard Operations (Task 2.10.7) =====

void DocumentViewport::copySelection()
{
    if (!m_lassoSelection.isValid()) {
        return;
    }
    
    s_clipboard.clear();
    
    // Get current transform and apply it to strokes before copying
    QTransform transform = buildSelectionTransform();
    
    for (const VectorStroke& stroke : m_lassoSelection.selectedStrokes) {
        VectorStroke transformedStroke = stroke;
        transformStrokePoints(transformedStroke, transform);
        // Give new ID to avoid conflicts when pasting
        transformedStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        s_clipboard.strokes.append(transformedStroke);
    }
    
    s_clipboard.hasContent = true;
    
    // Action Bar: Notify that stroke clipboard now has content
    emit strokeClipboardChanged(true);
    
    // Universal paste: this internal copy is now the newest clipboard event.
    // Strokes and objects share one internal stamp; a fresh stroke copy
    // supersedes any previously copied objects.
    s_internalClipboardStamp = QDateTime::currentMSecsSinceEpoch() + 1000;
    if (!s_objectClipboard.isEmpty()) {
        s_objectClipboard.clear();
        s_objectClipboardAssets.clear();
        emit objectClipboardChanged(false);
    }
}

void DocumentViewport::cutSelection()
{
    if (!m_lassoSelection.isValid()) {
        return;
    }
    
    // Copy first
    copySelection();
    
    // Then delete
    deleteSelection();
}

void DocumentViewport::pasteSelection()
{
    if (!s_clipboard.hasContent || s_clipboard.strokes.isEmpty() || !m_document) {
        return;
    }
    
    // Calculate clipboard bounding box
    QRectF clipboardBounds;
    for (const VectorStroke& stroke : s_clipboard.strokes) {
        if (clipboardBounds.isNull()) {
            clipboardBounds = stroke.boundingBox;
        } else {
            clipboardBounds = clipboardBounds.united(stroke.boundingBox);
        }
    }
    
    // Calculate paste offset: center clipboard content at viewport center
    QPointF viewCenter(width() / 2.0, height() / 2.0);
    QPointF docCenter = viewportToDocument(viewCenter);
    QPointF clipboardCenter = clipboardBounds.center();
    QPointF offset = docCenter - clipboardCenter;
    
    if (m_document->isEdgeless()) {
        UndoAction undoAction;
        undoAction.type = UndoAction::AddStroke;
        undoAction.layerIndex = m_edgelessActiveLayerIndex;

        // The pasted strokes become THE selection: drop whatever was selected
        // before (the copy-source selection, or an earlier paste) so the new
        // content is selected alone.
        m_lassoSelection.clear();
        m_lassoSelection.sourceLayerIndex = m_edgelessActiveLayerIndex;

        for (const VectorStroke& stroke : s_clipboard.strokes) {
            VectorStroke pastedStroke = stroke;
            for (StrokePoint& pt : pastedStroke.points)
                pt.pos += offset;
            pastedStroke.updateBoundingBox();

            auto addedSegments = addStrokeToEdgelessTiles(pastedStroke, m_edgelessActiveLayerIndex);
            for (const auto& seg : addedSegments) {
                UndoAction::StrokeSegment s;
                s.tileCoord = seg.first;
                s.stroke = seg.second;
                undoAction.segments.append(s);
            }
            // Keep the pasted strokes selected so they can be moved or
            // resized without re-lassoing them first. Store the DOCUMENT-
            // coordinate stroke: the selection transform pipeline re-runs
            // addStrokeToEdgelessTiles on these, so tile-local segments
            // would be double-offset.
            m_lassoSelection.selectedStrokes.append(pastedStroke);
        }
        if (!undoAction.segments.isEmpty())
            pushUndoAction(undoAction);
    } else {
        int pageIndex = currentPageIndex();
        if (pageIndex < 0 || pageIndex >= m_document->pageCount()) return;
        Page* page = m_document->page(pageIndex);
        if (!page) return;
        VectorLayer* layer = page->activeLayer();
        if (!layer) return;

        UndoAction undoAction;
        undoAction.type = UndoAction::AddStroke;
        undoAction.layerIndex = page->activeLayerIndex;

        // Same as edgeless: the pasted strokes alone form the new selection.
        m_lassoSelection.clear();
        m_lassoSelection.sourcePageIndex = pageIndex;
        m_lassoSelection.sourceLayerIndex = page->activeLayerIndex;

        QPointF pageOrigin = pagePosition(pageIndex);
        QPointF pageCenter = docCenter - pageOrigin;
        offset = pageCenter - clipboardCenter;

        for (const VectorStroke& stroke : s_clipboard.strokes) {
            VectorStroke pastedStroke = stroke;
            for (StrokePoint& pt : pastedStroke.points)
                pt.pos += offset;
            pastedStroke.updateBoundingBox();
            pastedStroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            layer->addStroke(pastedStroke);

            UndoAction::StrokeSegment seg;
            seg.pageIndex = pageIndex;
            seg.stroke = pastedStroke;
            undoAction.segments.append(seg);
            // Keep the pasted strokes selected so they can be moved or
            // resized without re-lassoing them first.
            m_lassoSelection.selectedStrokes.append(pastedStroke);
        }
        m_document->markPageDirty(pageIndex);
        pushUndoAction(undoAction);
    }
    
    // The pasted strokes stay selected: recompute the selection bounds so the
    // action bar and transform handles operate on them immediately.
    if (m_lassoSelection.isValid()) {
        m_lassoSelection.boundingBox = calculateSelectionBoundingBox();
        m_lassoSelection.transformOrigin = m_lassoSelection.boundingBox.center();
        invalidateSelectionCache();
        m_selectionBackgroundSnapshot = QPixmap();
        emit lassoSelectionChanged(true);
    }
    
    update();
    emit documentModified();
}

void DocumentViewport::deleteSelection()
{
    if (!m_lassoSelection.isValid() || !m_document) {
        return;
    }
    
    UndoAction undoAction;
    undoAction.type = UndoAction::RemoveMultiple;
    undoAction.layerIndex = m_lassoSelection.sourceLayerIndex;

    if (m_document->isEdgeless()) {
        auto tiles = m_document->allLoadedTileCoords();
        for (const auto& coord : tiles) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || m_lassoSelection.sourceLayerIndex >= tile->layerCount()) continue;
            VectorLayer* layer = tile->layer(m_lassoSelection.sourceLayerIndex);
            if (!layer) continue;

            QVector<VectorStroke>& layerStrokes = layer->strokes();
            bool modified = false;
            for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
                for (const VectorStroke& selectedStroke : m_lassoSelection.selectedStrokes) {
                    if (layerStrokes[i].id == selectedStroke.id) {
                        UndoAction::StrokeSegment seg;
                        seg.tileCoord = coord;
                        seg.stroke = layerStrokes[i];
                        undoAction.segments.append(seg);
                        layerStrokes.removeAt(i);
                        modified = true;
                        break;
                    }
                }
            }
            if (modified) {
                layer->invalidateStrokeCache();
                m_document->markTileDirty(coord);
            }
        }
    } else {
        int srcPage = m_lassoSelection.sourcePageIndex;
        if (srcPage < 0 || srcPage >= m_document->pageCount()) return;
        Page* page = m_document->page(srcPage);
        if (!page) return;
        VectorLayer* layer = page->layer(m_lassoSelection.sourceLayerIndex);
        if (!layer) return;

        QVector<VectorStroke>& layerStrokes = layer->strokes();
        for (int i = static_cast<int>(layerStrokes.size()) - 1; i >= 0; --i) {
            for (const VectorStroke& selectedStroke : m_lassoSelection.selectedStrokes) {
                if (layerStrokes[i].id == selectedStroke.id) {
                    UndoAction::StrokeSegment seg;
                    seg.pageIndex = srcPage;
                    seg.stroke = layerStrokes[i];
                    undoAction.segments.append(seg);
                    layerStrokes.removeAt(i);
                    break;
                }
            }
        }
        layer->invalidateStrokeCache();
        if (!undoAction.segments.isEmpty())
            m_document->markPageDirty(srcPage);
    }

    if (!undoAction.segments.isEmpty())
        pushUndoAction(undoAction);
    
    clearLassoSelection();
    update();
    emit documentModified();
}

// =========================================================================
// Public Clipboard Operations (Action Bar support)
// =========================================================================

void DocumentViewport::copyLassoSelection()
{
    copySelection();
}

void DocumentViewport::cutLassoSelection()
{
    cutSelection();
}

void DocumentViewport::pasteLassoSelection()
{
    pasteSelection();
}

void DocumentViewport::deleteLassoSelection()
{
    deleteSelection();
}

void DocumentViewport::recolorLassoSelection(const QColor& newColor)
{
    if (!m_lassoSelection.isValid() || !m_document || !newColor.isValid()) {
        return;
    }

    // Build the set of selected stroke IDs once for O(1) lookup per layer
    // stroke (the existing selection stores strokes by value, not just by id).
    const QSet<QString>& selectedIds = m_lassoSelection.getSelectedIds();

    UndoAction action;
    action.type = UndoAction::RecolorStrokes;
    action.layerIndex = m_lassoSelection.sourceLayerIndex;
    action.recolorNewColor = newColor;

    // Apply NEW color to one stroke, preserving its existing alpha so marker /
    // highlighter opacity is kept. Snapshots the old stroke into action.segments
    // first so undo() can restore the previous color.
    auto patchStroke = [&](VectorStroke& stroke,
                           int pageIndex,
                           Document::TileCoord coord) {
        UndoAction::StrokeSegment seg;
        seg.pageIndex = pageIndex;
        seg.tileCoord = coord;
        seg.stroke    = stroke;             // OLD color baked in here
        action.segments.append(seg);

        QColor c = newColor;
        c.setAlpha(stroke.color.alpha());
        stroke.color = c;
    };

    // Walk one container's layer, patch every stroke whose id is selected,
    // and invalidate the layer cache if anything changed. Returns true iff
    // at least one stroke was patched, so the caller can mark just the
    // affected page/tile dirty.
    auto applyToLayer = [&](VectorLayer* layer,
                            int pageIndex,
                            Document::TileCoord coord) -> bool {
        if (!layer) return false;
        QVector<VectorStroke>& strokes = layer->strokes();
        bool modified = false;
        for (int i = 0; i < strokes.size(); ++i) {
            if (selectedIds.contains(strokes[i].id)) {
                patchStroke(strokes[i], pageIndex, coord);
                modified = true;
            }
        }
        if (modified) layer->invalidateStrokeCache();
        return modified;
    };

    if (m_document->isEdgeless()) {
        for (const auto& coord : m_document->allLoadedTileCoords()) {
            Page* tile = m_document->getTile(coord.first, coord.second);
            if (!tile || action.layerIndex >= tile->layerCount()) continue;
            if (applyToLayer(tile->layer(action.layerIndex), -1, coord))
                m_document->markTileDirty(coord);
        }
    } else {
        int srcPage = m_lassoSelection.sourcePageIndex;
        if (srcPage < 0 || srcPage >= m_document->pageCount()) return;
        Page* page = m_document->page(srcPage);
        if (!page) return;
        if (applyToLayer(page->layer(action.layerIndex), srcPage, {0, 0}))
            m_document->markPageDirty(srcPage);
    }

    if (action.segments.isEmpty()) {
        return;
    }

    // Also patch the selection's own cached stroke copies so subsequent
    // recolors / transforms see the up-to-date colors. This keeps the
    // selection stroke cache (rendered overlay) consistent with the layer.
    for (VectorStroke& s : m_lassoSelection.selectedStrokes) {
        QColor c = newColor;
        c.setAlpha(s.color.alpha());
        s.color = c;
    }

    pushUndoAction(action);
    // No markOcrDirtyTiles call: stroke color does not affect OCR text content.
    emit strokesChanged();
    emit documentModified();

    // Selection stays active so the user can re-recolor or transform.
    // Invalidate the selection overlay cache so the new color paints.
    m_selectionStrokeCache = QPixmap();
    m_selectionCacheDirty = true;
    update();

    if (!m_document->isEdgeless()) {
        QSet<int> pages;
        for (const auto& s : action.segments) {
            if (s.pageIndex >= 0) pages.insert(s.pageIndex);
        }
        for (int p : pages) emit pageModified(p);
    }
}

void DocumentViewport::copyAnnotationText()
{
    LinkObject* link = selectedLinkForBar();
    if (!link || link->description.isEmpty()) {
        // An icon-only annotation with no note typed has nothing to copy.
        return;
    }
    QGuiApplication::clipboard()->setText(link->description);
}

void DocumentViewport::clearLassoSelection()
{
    bool hadSelection = m_lassoSelection.isValid();
    
    m_lassoSelection.clear();
    m_lassoPath.clear();
    m_isDrawingLasso = false;
    
    // P1: Reset cache state
    m_lastRenderedLassoIdx = 0;
    m_lassoPathLength = 0;
    
    // P3: Clear selection stroke cache
    m_selectionStrokeCache = QPixmap();
    m_selectionCacheDirty = true;
    
    // P5: Clear background snapshot
    m_selectionBackgroundSnapshot = QPixmap();
    
    // Action Bar: Notify that lasso selection was cleared
    if (hadSelection) {
        emit lassoSelectionChanged(false);
    }
    
    update();
}

