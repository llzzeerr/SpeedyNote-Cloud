#pragma once

// ============================================================================
// GpuBackgroundItem - Qt Quick scene-graph renderer for page backgrounds
// ============================================================================
// Pulls the current layer list from DocumentViewport during scene-graph sync
// and draws it with QSG nodes. Text, ink strokes and overlays stay on the
// existing Qt painter path until later migration layers move them over.
// ============================================================================

#include <QHash>
#include <QQuickItem>

class DocumentViewport;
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
    void clearTextures();

    DocumentViewport* m_viewport = nullptr;
    QHash<QString, QSGTexture*> m_textures;
};
