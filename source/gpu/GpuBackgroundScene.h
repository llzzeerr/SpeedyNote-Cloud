#pragma once

// ============================================================================
// GpuBackgroundScene - Platform-neutral description of one GPU background pass
// ============================================================================
// Layer 1 of the CPU -> GPU migration. DocumentViewport (GUI thread) describes
// the visible page backgrounds as a small list of quads / line batches; the
// Qt Quick scene-graph item turns that into QSG nodes (Metal on macOS/iOS,
// D3D11 on Windows, Vulkan/OpenGL on Linux/Android).
//
// Keeping the description free of Qt Quick types means it can be built and
// unit-tested on headless Linux CI without creating a GPU window.
// ============================================================================

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QRectF>
#include <QString>
#include <QVector>

struct GpuBackgroundLayer {
    enum class Kind {
        Solid,   ///< Filled rectangle using `color`
        Texture, ///< Textured rectangle using `pixmap` (cached by `textureKey`)
        Lines    ///< Grid / ruled lines inside `rect`
    };

    Kind kind = Kind::Solid;

    /// Rectangle in viewport logical coordinates.
    QRectF rect;

    /// Solid fill or line colour.
    QColor color;

    /// Source pixels for Kind::Texture. Empty for the other kinds. `image`
    /// takes precedence when set (document-space content tiles keep a QImage
    /// directly, avoiding a pixmap round-trip on every upload).
    QPixmap pixmap;
    QImage image;

    /// Stable cache identity for a texture. Must change when the pixels change.
    QString textureKey;

    /// Optional source sub-rectangle of `pixmap`/`image`, in texture pixels.
    /// Empty means the whole texture is stretched into `rect` (legacy).
    /// PDF pages with margins or inserted blank bands emit one layer per
    /// vertical slice, each sharing the same textureKey but sampling its own
    /// source slice so the texture is uploaded once.
    QRectF sourceRect;

    /// Optional identity of the logical image a texture represents (e.g. one
    /// document tile). When a newer key for the same group arrives, the item
    /// drops the stale upload immediately instead of letting it sit in the
    /// LRU cache; empty for standalone textures.
    QString textureGroup;

    /// Kind::Lines parameters, all in viewport logical pixels.
    bool drawVerticalLines = false;   ///< Grid: both directions; Lines: horizontal only
    qreal lineSpacing = 0.0;          ///< Distance between adjacent lines
    qreal lineStartX = 0.0;           ///< Offset of the first vertical line from rect.left()
    qreal lineStartY = 0.0;           ///< Offset of the first horizontal line from rect.top()
};
