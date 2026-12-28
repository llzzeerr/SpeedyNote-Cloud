#pragma once

#include <QColor>
#include <QPolygonF>
#include <QRectF>
#include <QtMath>

#include "../objects/InsertedObject.h"
#include "../objects/LinkObject.h"

/// Whether an object is an annotation: a link that marks text. Its geometry
/// belongs to the text it marks, which is why it refuses to be dragged,
/// resized or rotated. A link with an empty region is a standalone icon.
inline bool isAnnotation(const InsertedObject* obj)
{
    const auto* link = dynamic_cast<const LinkObject*>(obj);
    return link && !link->region.isEmpty();
}

/// 50%-alpha tint used for a highlight link's badge; both creation and
/// recolouring derive it through this helper so they cannot drift apart.
inline QColor badgeTintForHighlight(const QColor& regionColor)
{
    QColor tint = regionColor;
    tint.setRed(tint.red() * 0.5);
    tint.setGreen(tint.green() * 0.5);
    tint.setBlue(tint.blue() * 0.5);
    tint.setAlpha(255);
    return tint;
}

/// Axis-aligned bounds of @p rect after rotating it about @p center.
/// Object bounds are stored unrotated, so anything that positions a widget
/// beside a rotated object has to expand to the rotated hull first or it will
/// anchor to an edge the user cannot see.
inline QRectF rotatedViewportBounds(const QRectF& rect, const QPointF& center,
                                    qreal degrees)
{
    if (qFuzzyIsNull(degrees))
        return rect;

    const qreal radians = qDegreesToRadians(degrees);
    const qreal cosine = qCos(radians);
    const qreal sine = qSin(radians);
    auto rotate = [&](const QPointF& point) {
        const QPointF delta = point - center;
        return center + QPointF(delta.x() * cosine - delta.y() * sine,
                                delta.x() * sine + delta.y() * cosine);
    };

    QPolygonF corners;
    corners << rotate(rect.topLeft()) << rotate(rect.topRight())
            << rotate(rect.bottomRight()) << rotate(rect.bottomLeft());
    return corners.boundingRect();
}
