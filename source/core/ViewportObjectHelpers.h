#pragma once

#include <QColor>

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
