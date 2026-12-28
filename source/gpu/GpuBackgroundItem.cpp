#include "GpuBackgroundItem.h"

#include "GpuBackgroundScene.h"
#include "../core/DocumentViewport.h"

#include <QElapsedTimer>
#include <QImage>
#include <QQuickWindow>
#include <QSet>
#include <QSGFlatColorMaterial>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>

#include <algorithm>

namespace {

// Video-memory bound for cached textures. Unused textures are evicted in LRU
// order, so panning back to recently seen tiles reuses their upload instead of
// converting and uploading the image again.
constexpr int kMaxCachedTextures = 96;

void syncSolidGeometry(QSGGeometryNode* node, const QRectF& rect)
{
    QSGGeometry* geometry = node->geometry();
    if (!geometry) {
        return;
    }
    QSGGeometry::Point2D* v = geometry->vertexDataAsPoint2D();
    v[0].set(float(rect.left()), float(rect.top()));
    v[1].set(float(rect.right()), float(rect.top()));
    v[2].set(float(rect.left()), float(rect.bottom()));
    v[3].set(float(rect.right()), float(rect.bottom()));
    geometry->markVertexDataDirty();
    node->markDirty(QSGNode::DirtyGeometry);
}

QSGGeometry* makeLinesGeometry(const GpuBackgroundLayer& layer)
{
    if (layer.lineSpacing <= 0.0 || layer.rect.isEmpty()) {
        return nullptr;
    }

    QVector<QPointF> segments;
    const qreal left = layer.rect.left();
    const qreal right = layer.rect.right();
    const qreal top = layer.rect.top();
    const qreal bottom = layer.rect.bottom();

    if (layer.drawVerticalLines) {
        qreal x = left + layer.lineStartX;
        while (x < right) {
            if (x >= left) {
                segments << QPointF(x, top) << QPointF(x, bottom);
            }
            x += layer.lineSpacing;
        }
    }
    qreal y = top + layer.lineStartY;
    while (y < bottom) {
        if (y >= top) {
            segments << QPointF(left, y) << QPointF(right, y);
        }
        y += layer.lineSpacing;
    }
    if (segments.isEmpty()) {
        return nullptr;
    }

    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_Point2D(),
                                     segments.size());
    geometry->setDrawingMode(QSGGeometry::DrawLines);
    geometry->setLineWidth(1.0f);
    QSGGeometry::Point2D* v = geometry->vertexDataAsPoint2D();
    for (int i = 0; i < segments.size(); ++i) {
        v[i].set(float(segments[i].x()), float(segments[i].y()));
    }
    return geometry;
}

} // namespace

GpuBackgroundItem::GpuBackgroundItem(QQuickItem* parent)
    : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
}

GpuBackgroundItem::~GpuBackgroundItem()
{
    clearTextures();
}

void GpuBackgroundItem::setViewport(DocumentViewport* viewport)
{
    m_viewport = viewport;
    update();
}

void GpuBackgroundItem::clearTextures()
{
    for (auto it = m_textures.begin(); it != m_textures.end(); ++it) {
        delete it.value().texture;
    }
    m_textures.clear();
}

void GpuBackgroundItem::releaseResources()
{
    clearTextures();
    // The scene graph discards its node tree around this call; drop our raw
    // node pointers without deleting them.
    m_slots.clear();
}

QSGNode* GpuBackgroundItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*)
{
    struct SyncTimer {
        QElapsedTimer timer;
        std::atomic<quint64>* count;
        std::atomic<quint64>* totalNs;
        SyncTimer(std::atomic<quint64>* c, std::atomic<quint64>* n)
            : count(c), totalNs(n) { timer.start(); }
        ~SyncTimer() {
            count->fetch_add(1, std::memory_order_relaxed);
            totalNs->fetch_add(quint64(timer.nsecsElapsed()), std::memory_order_relaxed);
        }
    } syncTimer(&m_sceneSyncCount, &m_sceneSyncNs);

    if (!m_viewport || !window()) {
        if (oldNode) {
            delete oldNode;
        }
        m_slots.clear();
        clearTextures();
        return nullptr;
    }

    if (!oldNode) {
        oldNode = new QSGNode;
        m_slots.clear();
    } else if (oldNode->childCount() != m_slots.size()) {
        // Defensive resync if the scene graph's children and our slots
        // diverged (e.g. after a render-context reset).
        while (QSGNode* child = oldNode->firstChild()) {
            oldNode->removeChildNode(child);
            delete child;
        }
        m_slots.clear();
    }

    const qreal dpr = window()->effectiveDevicePixelRatio();
    const QVector<GpuBackgroundLayer> layers = m_viewport->gpuSceneLayers(dpr);
    ++m_textureFrameSerial;

    QSet<QString> usedKeys;
    QHash<QString, QString> groupKeys;
    QVector<NodeSlot> oldSlots;
    oldSlots.swap(m_slots);
    QVector<bool> reused(oldSlots.size(), false);
    QVector<NodeSlot> nextSlots;
    nextSlots.reserve(layers.size());
    QVector<QSGNode*> desiredNodes;
    desiredNodes.reserve(layers.size());

    auto takeOldSlot = [&](const GpuBackgroundLayer& layer, int preferredIndex) -> int {
        if (preferredIndex >= 0 && preferredIndex < oldSlots.size()
            && !reused[preferredIndex] && oldSlots[preferredIndex].node
            && oldSlots[preferredIndex].kind == layer.kind) {
            return preferredIndex;
        }
        if (layer.kind == GpuBackgroundLayer::Kind::Texture) {
            for (int i = 0; i < oldSlots.size(); ++i) {
                if (!reused[i] && oldSlots[i].node
                    && oldSlots[i].kind == layer.kind
                    && oldSlots[i].textureKey == layer.textureKey) {
                    return i;
                }
            }
        }
        for (int i = 0; i < oldSlots.size(); ++i) {
            if (!reused[i] && oldSlots[i].node && oldSlots[i].kind == layer.kind) {
                return i;
            }
        }
        return -1;
    };

    for (int i = 0; i < layers.size(); ++i) {
        const GpuBackgroundLayer& layer = layers[i];
        if (layer.rect.isEmpty()) {
            continue;
        }

        QSGTexture* texture = nullptr;
        if (layer.kind == GpuBackgroundLayer::Kind::Texture) {
            if ((layer.image.isNull() && layer.pixmap.isNull())
                || layer.textureKey.isEmpty()) {
                continue;
            }
            auto texIt = m_textures.find(layer.textureKey);
            if (texIt != m_textures.end() && texIt.value().texture) {
                texture = texIt.value().texture;
                texIt.value().lastUsed = m_textureFrameSerial;
            } else {
                QImage image = !layer.image.isNull()
                    ? layer.image : layer.pixmap.toImage();
                // QSGPlainTexture consumes both RGBA8888_Premultiplied and
                // ARGB32_Premultiplied directly (the latter via a BGRA8
                // texture where the driver supports it); converting here
                // copied every tile for nothing.
                if (image.format() != QImage::Format_RGBA8888_Premultiplied
                    && image.format() != QImage::Format_ARGB32_Premultiplied) {
                    image = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
                }
                texture = window()->createTextureFromImage(image);
                if (!texture) {
                    continue;
                }
                m_textureUploadCount.fetch_add(1, std::memory_order_relaxed);
                texture->setFiltering(QSGTexture::Linear);
                CachedTexture entry;
                entry.texture = texture;
                entry.group = layer.textureGroup;
                entry.lastUsed = m_textureFrameSerial;
                m_textures.insert(layer.textureKey, entry);
            }
            usedKeys.insert(layer.textureKey);
            if (!layer.textureGroup.isEmpty()) {
                groupKeys.insert(layer.textureGroup, layer.textureKey);
            }
        }

        const int reuseIndex = takeOldSlot(layer, i);
        NodeSlot slot;
        if (reuseIndex >= 0) {
            reused[reuseIndex] = true;
            slot = oldSlots[reuseIndex];
        }

        if (!slot.node) {
            if (layer.kind == GpuBackgroundLayer::Kind::Solid) {
                auto* geometryNode = new QSGGeometryNode;
                auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_Point2D(), 4);
                geometry->setDrawingMode(QSGGeometry::DrawTriangleStrip);
                geometryNode->setGeometry(geometry);
                geometryNode->setMaterial(new QSGFlatColorMaterial);
                geometryNode->setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial);
                syncSolidGeometry(geometryNode, layer.rect);
                slot.node = geometryNode;
            } else if (layer.kind == GpuBackgroundLayer::Kind::Lines) {
                QSGGeometry* geometry = makeLinesGeometry(layer);
                if (!geometry) {
                    continue;
                }
                auto* geometryNode = new QSGGeometryNode;
                geometryNode->setGeometry(geometry);
                geometryNode->setMaterial(new QSGFlatColorMaterial);
                geometryNode->setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial);
                slot.node = geometryNode;
            } else {
                if (!texture) {
                    continue;
                }
                auto* textureNode = new QSGSimpleTextureNode;
                textureNode->setOwnsTexture(false);
                textureNode->setTexture(texture);
                textureNode->setRect(layer.rect);
                if (!layer.sourceRect.isEmpty()) {
                    textureNode->setSourceRect(layer.sourceRect);
                }
                slot.node = textureNode;
            }
            slot.kind = layer.kind;
            slot.textureKey = layer.textureKey;
            slot.rect = layer.rect;
            slot.sourceRect = layer.sourceRect;
            slot.color = layer.color;
            slot.drawVerticalLines = layer.drawVerticalLines;
            slot.lineSpacing = layer.lineSpacing;
            slot.lineStartX = layer.lineStartX;
            slot.lineStartY = layer.lineStartY;
        } else {
            switch (layer.kind) {
            case GpuBackgroundLayer::Kind::Solid: {
                auto* geometryNode = static_cast<QSGGeometryNode*>(slot.node);
                if (slot.rect != layer.rect) {
                    syncSolidGeometry(geometryNode, layer.rect);
                    slot.rect = layer.rect;
                }
                if (slot.color != layer.color) {
                    auto* material = static_cast<QSGFlatColorMaterial*>(
                        geometryNode->material());
                    material->setColor(layer.color);
                    material->setFlag(QSGMaterial::Blending, layer.color.alpha() < 255);
                    geometryNode->markDirty(QSGNode::DirtyMaterial);
                    slot.color = layer.color;
                }
                break;
            }
            case GpuBackgroundLayer::Kind::Lines: {
                auto* geometryNode = static_cast<QSGGeometryNode*>(slot.node);
                const bool geometryChanged = slot.rect != layer.rect
                    || !qFuzzyCompare(slot.lineSpacing + 1.0, layer.lineSpacing + 1.0)
                    || slot.drawVerticalLines != layer.drawVerticalLines
                    || !qFuzzyCompare(slot.lineStartX + 1.0, layer.lineStartX + 1.0)
                    || !qFuzzyCompare(slot.lineStartY + 1.0, layer.lineStartY + 1.0);
                if (geometryChanged) {
                    QSGGeometry* geometry = makeLinesGeometry(layer);
                    if (!geometry) {
                        if (slot.node->parent()) {
                            slot.node->parent()->removeChildNode(slot.node);
                        }
                        delete slot.node;
                        slot.node = nullptr;
                        continue;
                    }
                    geometryNode->setGeometry(geometry);
                    geometryNode->markDirty(QSGNode::DirtyGeometry);
                    slot.rect = layer.rect;
                    slot.drawVerticalLines = layer.drawVerticalLines;
                    slot.lineSpacing = layer.lineSpacing;
                    slot.lineStartX = layer.lineStartX;
                    slot.lineStartY = layer.lineStartY;
                }
                if (slot.color != layer.color) {
                    auto* material = static_cast<QSGFlatColorMaterial*>(
                        geometryNode->material());
                    material->setColor(layer.color);
                    material->setFlag(QSGMaterial::Blending, layer.color.alpha() < 255);
                    geometryNode->markDirty(QSGNode::DirtyMaterial);
                    slot.color = layer.color;
                }
                break;
            }
            case GpuBackgroundLayer::Kind::Texture: {
                auto* textureNode = static_cast<QSGSimpleTextureNode*>(slot.node);
                if (slot.textureKey != layer.textureKey) {
                    textureNode->setTexture(texture);
                    slot.textureKey = layer.textureKey;
                }
                if (slot.rect != layer.rect) {
                    textureNode->setRect(layer.rect);
                    slot.rect = layer.rect;
                }
                if (slot.sourceRect != layer.sourceRect) {
                    textureNode->setSourceRect(layer.sourceRect);
                    slot.sourceRect = layer.sourceRect;
                }
                break;
            }
            }
        }

        if (!slot.node) {
            continue;
        }
        nextSlots.append(slot);
        desiredNodes.append(slot.node);
    }

    // Delete old nodes that were not reused this frame.
    for (int i = 0; i < oldSlots.size(); ++i) {
        if (reused[i] || !oldSlots[i].node) {
            continue;
        }
        if (oldSlots[i].node->parent()) {
            oldSlots[i].node->parent()->removeChildNode(oldSlots[i].node);
        }
        delete oldSlots[i].node;
    }

    // Keep the QSG child order identical to the layer order. Order normally
    // stays stable across frames, so the fast path only walks the list.
    bool orderOk = oldNode->childCount() == desiredNodes.size();
    if (orderOk) {
        int idx = 0;
        for (QSGNode* child = oldNode->firstChild(); child;
             child = child->nextSibling(), ++idx) {
            if (idx >= desiredNodes.size() || child != desiredNodes[idx]) {
                orderOk = false;
                break;
            }
        }
    }
    if (!orderOk) {
        while (QSGNode* child = oldNode->firstChild()) {
            oldNode->removeChildNode(child);
        }
        for (QSGNode* node : desiredNodes) {
            if (node->parent()) {
                node->parent()->removeChildNode(node);
            }
            oldNode->appendChildNode(node);
        }
    }
    m_slots = nextSlots;

    // A tile that was incremented in place gets a new texture key; drop its
    // previous upload right away so repeated stroke commits do not pile up
    // dead tile textures in the LRU cache.
    for (auto it = m_textures.begin(); it != m_textures.end();) {
        const QString& group = it.value().group;
        if (!group.isEmpty() && !usedKeys.contains(it.key())
            && groupKeys.contains(group) && groupKeys.value(group) != it.key()) {
            delete it.value().texture;
            it = m_textures.erase(it);
        } else {
            ++it;
        }
    }

    // LRU-evict textures that the current frame no longer references.
    if (m_textures.size() > kMaxCachedTextures) {
        while (m_textures.size() > kMaxCachedTextures) {
            auto victim = m_textures.end();
            for (auto it = m_textures.begin(); it != m_textures.end(); ++it) {
                if (usedKeys.contains(it.key())) {
                    continue;
                }
                if (victim == m_textures.end()
                    || it.value().lastUsed < victim.value().lastUsed) {
                    victim = it;
                }
            }
            if (victim == m_textures.end()) {
                break;
            }
            delete victim.value().texture;
            m_textures.erase(victim);
        }
    }

    return oldNode;
}
