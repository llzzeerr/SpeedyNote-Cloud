#include "GpuBackgroundItem.h"

#include "GpuBackgroundScene.h"
#include "../core/DocumentViewport.h"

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

// Video-memory bound for cached page textures. Old textures are only freed
// when the scene-graph root is rebuilt, never while a node still references
// them, so eviction is deliberately lazy and generous.
constexpr int kMaxCachedTextures = 48;

QSGGeometryNode* makeSolidNode(const QRectF& rect, const QColor& color)
{
    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_Point2D(), 4);
    geometry->setDrawingMode(QSGGeometry::DrawTriangleStrip);
    QSGGeometry::Point2D* v = geometry->vertexDataAsPoint2D();
    v[0].set(float(rect.left()), float(rect.top()));
    v[1].set(float(rect.right()), float(rect.top()));
    v[2].set(float(rect.left()), float(rect.bottom()));
    v[3].set(float(rect.right()), float(rect.bottom()));

    auto* material = new QSGFlatColorMaterial;
    material->setColor(color);
    if (color.alpha() < 255) {
        material->setFlag(QSGMaterial::Blending, true);
    }

    auto* node = new QSGGeometryNode;
    node->setGeometry(geometry);
    node->setMaterial(material);
    node->setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial);
    return node;
}

QSGGeometryNode* makeLinesNode(const GpuBackgroundLayer& layer)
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

    auto* material = new QSGFlatColorMaterial;
    material->setColor(layer.color);
    if (layer.color.alpha() < 255) {
        material->setFlag(QSGMaterial::Blending, true);
    }

    auto* node = new QSGGeometryNode;
    node->setGeometry(geometry);
    node->setMaterial(material);
    node->setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial);
    return node;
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
    for (QSGTexture* texture : m_textures) {
        delete texture;
    }
    m_textures.clear();
}

void GpuBackgroundItem::releaseResources()
{
    clearTextures();
}

QSGNode* GpuBackgroundItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*)
{
    if (!m_viewport || !window()) {
        if (oldNode) {
            delete oldNode;
        }
        clearTextures();
        return nullptr;
    }

    // Replace the child list; textures remain cached in m_textures.
    if (oldNode) {
        while (QSGNode* child = oldNode->firstChild()) {
            delete child;
        }
    } else {
        oldNode = new QSGNode;
    }

    const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    const QVector<GpuBackgroundLayer> layers =
        m_viewport->buildGpuBackgroundLayers(dpr);

    QSet<QString> usedKeys;
    for (const GpuBackgroundLayer& layer : layers) {
        if (layer.rect.isEmpty()) {
            continue;
        }
        switch (layer.kind) {
        case GpuBackgroundLayer::Kind::Solid:
            oldNode->appendChildNode(makeSolidNode(layer.rect, layer.color));
            break;
        case GpuBackgroundLayer::Kind::Lines:
            if (auto* node = makeLinesNode(layer)) {
                oldNode->appendChildNode(node);
            }
            break;
        case GpuBackgroundLayer::Kind::Texture: {
            if ((layer.image.isNull() && layer.pixmap.isNull())
                || layer.textureKey.isEmpty()) {
                break;
            }
            usedKeys.insert(layer.textureKey);
            QSGTexture* texture = m_textures.value(layer.textureKey, nullptr);
            if (!texture) {
                QImage image = !layer.image.isNull()
                    ? layer.image : layer.pixmap.toImage();
                if (image.format() != QImage::Format_RGBA8888_Premultiplied) {
                    image = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
                }
                texture = window()->createTextureFromImage(image);
                if (!texture) {
                    break;
                }
                texture->setFiltering(QSGTexture::Linear);
                m_textures.insert(layer.textureKey, texture);
            }
            auto* node = new QSGSimpleTextureNode;
            node->setTexture(texture);
            node->setOwnsTexture(false);
            node->setRect(layer.rect);
            oldNode->appendChildNode(node);
            break;
        }
        }
    }

    // Document-space content tiles and viewport snapshots are regenerated
    // by the viewport's own cache. Textures not referenced by this frame's
    // nodes are stale (the CPU side keeps the pixels it wants), so release
    // them immediately instead of letting them occupy video memory.
    for (auto it = m_textures.begin(); it != m_textures.end();) {
        const bool ownedByViewportCache =
            it.key().startsWith(QLatin1String("content:"))
            || it.key().startsWith(QLatin1String("tile:"));
        if (ownedByViewportCache && !usedKeys.contains(it.key())) {
            delete it.value();
            it = m_textures.erase(it);
        } else {
            ++it;
        }
    }

    // Lazy LRU-ish eviction: only when the cache grows past the cap, drop
    // textures not used by this frame. Old nodes were deleted above.
    if (m_textures.size() > kMaxCachedTextures) {
        for (auto it = m_textures.begin(); it != m_textures.end();) {
            if (!usedKeys.contains(it.key())) {
                delete it.value();
                it = m_textures.erase(it);
            } else {
                ++it;
            }
        }
    }

    return oldNode;
}
