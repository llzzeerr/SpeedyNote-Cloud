#pragma once

// ============================================================================
// GpuBackgroundItem - Qt Quick scene-graph renderer for page backgrounds
// ============================================================================
// Pulls the current layer list from DocumentViewport during scene-graph sync
// and draws it with QSG nodes. Text, ink strokes and overlays stay on the
// existing Qt painter path until later migration layers move them over.
// ============================================================================

#include "GpuBackgroundScene.h"

#include <QColor>
#include <QHash>
#include <QQuickItem>
#include <QRectF>
#include <QString>
#include <QVector>

#include <atomic>

class DocumentViewport;
class QSGGeometryNode;
class QSGNode;
class QSGTexture;

class GpuBackgroundItem : public QQuickItem
{
    Q_OBJECT

public:
    explicit GpuBackgroundItem(QQuickItem* parent = nullptr);
    ~GpuBackgroundItem() override;

    void setViewport(DocumentViewport* viewport);

    /// Write a layer's flat colour into a solid/lines geometry node's material.
    /// New nodes start from QSGFlatColorMaterial's default white, so creation
    /// has to apply the colour as well - otherwise the slot bookkeeping marks
    /// the colour in sync while the material stays white, and pages that enter
    /// the viewport later (scroll/zoom) never get their paper colour.
    static void applyFlatColor(QSGGeometryNode* node, const QColor& color);

    // Benchmark diagnostics: how often the scene graph actually runs our
    // paint-node update (i.e. how many frames Qt Quick decided to render) and
    // how much time that costs. Atomics because sync may run on a render
    // thread when the platform picks a threaded render loop.
    quint64 sceneSyncCount() const { return m_sceneSyncCount.load(std::memory_order_relaxed); }
    quint64 sceneSyncNs() const { return m_sceneSyncNs.load(std::memory_order_relaxed); }
    quint64 textureUploadCount() const { return m_textureUploadCount.load(std::memory_order_relaxed); }

    friend class DocumentViewportTests;

protected:
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void releaseResources() override;

private:
    struct CachedTexture {
        QSGTexture* texture = nullptr;
        QString group;
        quint64 lastUsed = 0;
    };

    // Bookkeeping for one live QSG child node. Nodes are reused across frames
    // and only their geometry / material / texture reference is updated, so a
    // repaint no longer deletes and recreates the whole QSG tree.
    struct NodeSlot {
        GpuBackgroundLayer::Kind kind = GpuBackgroundLayer::Kind::Solid;
        QSGNode* node = nullptr;
        QString textureKey;
        QRectF rect;
        QRectF sourceRect;
        QColor color;
        bool drawVerticalLines = false;
        qreal lineSpacing = 0.0;
        qreal lineStartX = 0.0;
        qreal lineStartY = 0.0;
    };

    void clearTextures();

    DocumentViewport* m_viewport = nullptr;
    QHash<QString, CachedTexture> m_textures;
    QVector<NodeSlot> m_slots;
    quint64 m_textureFrameSerial = 0;
    std::atomic<quint64> m_sceneSyncCount{0};
    std::atomic<quint64> m_sceneSyncNs{0};
    std::atomic<quint64> m_textureUploadCount{0};
};
