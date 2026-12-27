#include "GpuOverlayWidget.h"

#include "../core/DocumentViewport.h"

#include <QPainter>
#include <QPaintEvent>

GpuOverlayWidget::GpuOverlayWidget(DocumentViewport* viewport, QWidget* parent)
    : QWidget(parent)
    , m_viewport(viewport)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::NoFocus);
}

void GpuOverlayWidget::paintEvent(QPaintEvent* event)
{
    if (!m_viewport) {
        return;
    }
    QPainter painter(this);
    m_viewport->paintGpuOverlay(painter, event->rect(), event->region());
}
