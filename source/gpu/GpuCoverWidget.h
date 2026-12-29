#pragma once

// ============================================================================
// GpuCoverWidget - One-frame fallback painted over the GPU canvas
// ============================================================================
// The QQuickWidget presents an empty (black) surface for the first frames
// after it is shown, before the scene graph has rendered and swapped its
// first frame. On a note open that showed up as the canvas flashing black.
// This opaque sibling sits on top of the canvas (and the transparent overlay)
// and paints the already-built GPU frame layers with QPainter until the
// canvas reports its first frameSwapped; the viewport then deletes it.
// ============================================================================

#include <QWidget>

class DocumentViewport;

class GpuCoverWidget : public QWidget
{
    Q_OBJECT

public:
    explicit GpuCoverWidget(DocumentViewport* viewport, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    DocumentViewport* m_viewport = nullptr;
};
