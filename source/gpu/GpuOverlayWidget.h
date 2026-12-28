#pragma once

// ============================================================================
// GpuOverlayWidget - Transparent sibling above the GPU canvas
// ============================================================================
// Qt widgets paint parent before children and siblings in order, so the GPU
// QQuickWidget sits at the bottom and this transparent child paints the
// remaining (not yet migrated) document/overlay content on top through the
// existing QPainter rendering code.
// ============================================================================

#include <QWidget>

class DocumentViewport;

class GpuOverlayWidget : public QWidget
{
    Q_OBJECT

public:
    explicit GpuOverlayWidget(DocumentViewport* viewport, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    DocumentViewport* m_viewport = nullptr;
};
