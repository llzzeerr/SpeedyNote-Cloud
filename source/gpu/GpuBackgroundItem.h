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

class DocumentViewport;
class QSGNode;
class QSGTexture;

class GpuBackgroundItem : public QQuickItem
{
    Q_OBJECT

public:
    explicit GpuBackgroundItem(QQuickItem* parent = nullptr);
    ~GpuBackgroundItem() override;

    void setViewport(DocumentViewport* viewport);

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
};
