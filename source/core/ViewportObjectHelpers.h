#pragma once

#include <QColor>
#include <QPolygonF>
#include <QRectF>
#include <QtMath>

#include "../objects/InsertedObject.h"
#include "../objects/LinkObject.h"

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>

// File-scope JNI cache for eraser detection (BUG-A008), shared across all
// split DocumentViewport translation units. Inline static members guarantee
// one cache instance program-wide; pre-warmed during stylus hover so the
// expensive FindClass/GetStaticMethodID does not hit pen-down latency.
struct AndroidEraserJni {
    static inline jclass activityClass = nullptr;
    static inline jmethodID isEraserMethod = nullptr;
    static inline bool initialized = false;

    static void init()
    {
        if (initialized) return;
        initialized = true;
        QJniEnvironment env;
        jclass localClass = env->FindClass("org/speedynote/app/SpeedyNoteActivity");
        if (localClass) {
            activityClass = static_cast<jclass>(env->NewGlobalRef(localClass));
            isEraserMethod = env->GetStaticMethodID(
                activityClass, "isEraserToolActive", "()Z");
            env->DeleteLocalRef(localClass);
        }
    }
};
#endif

// PDF uses 72 DPI, Page uses 96 DPI - scale factor for coordinate conversion.
// Shared by all split DocumentViewport translation units.
static constexpr qreal PDF_TO_PAGE_SCALE = 96.0 / 72.0;  // PDF coords → Page coords
static constexpr qreal PAGE_TO_PDF_SCALE = 72.0 / 96.0;  // Page coords → PDF coords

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
