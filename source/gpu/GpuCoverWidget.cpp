#include "GpuCoverWidget.h"

#include "../core/DocumentViewport.h"

#include <QPainter>
#include <QPaintEvent>

GpuCoverWidget::GpuCoverWidget(DocumentViewport* viewport, QWidget* parent)
    : QWidget(parent)
    , m_viewport(viewport)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::NoFocus);
}

void GpuCoverWidget::paintEvent(QPaintEvent* event)
{
    if (!m_viewport) {
        return;
    }
    QPainter painter(this);
    m_viewport->paintGpuCover(painter, event->rect());
}
