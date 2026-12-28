#pragma once

#include <QRectF>

class VectorStroke;

/// Tight page-local bounds of a stroke's rendered ink (shared by the GPU tile
/// cache and the viewport's dirty-region bookkeeping).
QRectF gpuStrokeInkBounds(const VectorStroke& stroke, qreal zoom, qreal dpr);
