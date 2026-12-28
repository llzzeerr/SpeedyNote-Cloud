#pragma once

// ============================================================================
// ViewportTypes - Standalone data types shared by DocumentViewport and its
// split translation units / UI headers
// ============================================================================
// Keeping these out of DocumentViewport.h lets UI headers that only need a
// pointer event, an undo action or a size constant avoid the 6k-line widget
// header and its transitive include fan-out.
// ============================================================================

#include "Document.h"                  // Document::TileCoord
#include "../objects/HighlightRegion.h"
#include "../objects/TextBoxObject.h"  // TextBoxState
#include "../strokes/VectorStroke.h"
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QtGlobal>
#include <set>

#ifndef TOUCHGESTUREMODE_DEFINED
#define TOUCHGESTUREMODE_DEFINED
enum class TouchGestureMode {
    Disabled,     // Touch gestures completely off
    YAxisOnly,    // Only Y-axis panning allowed (X-axis and zoom locked)
    Full          // Full touch gestures (panning and zoom)
};
#endif

// ============================================================================
// UndoAction - Unified undo action for both paged and edgeless modes
// ============================================================================

/**
 * @brief Represents a single undoable action, used in both paged and edgeless modes.
 *
 * In paged mode each stroke has exactly one segment (its page). In edgeless mode
 * a stroke may span multiple tiles, producing multiple segments.  The undo/redo
 * loop iterates segments identically regardless of mode.
 *
 * Memory bound: MAX_UNDO actions. Most actions are compact; an unpersisted
 * clipboard image can temporarily retain a shared full-resolution snapshot
 * so undo/redo remains lossless if its background asset write fails.
 */
struct UndoAction {
    enum Type {
        // ===== Stroke types =====
        AddStroke,
        RemoveStroke,
        RemoveMultiple,
        TransformSelection,
        RecolorStrokes,         ///< In-place color change for a set of strokes (preserves z-order, alpha)
        ErasePartial,           ///< Split eraser: original stroke replaced by its surviving fragments

        // ===== Object types =====
        ObjectInsert,
        ObjectDelete,
        ObjectMove,
        ObjectAffinityChange,
        ObjectResize,
        ObjectTextEdit,
        ObjectRegionChange,     ///< A LinkObject's highlight region was re-ranged by Adjust
        OcrLockChange,
        OcrConvertToTextBox,    ///< One OCR block replaced by an editable text box

        // ===== Page-structure types (Plan A2) =====
        PageDelete,             ///< One or more whole pages removed; undo restores them

        // ===== Page-structure types (Plan B) =====
        PageInsert,             ///< One or more whole pages inserted (import); undo removes them

        // ===== Page canvas margin change =====
        PageMarginsChange,      ///< PDF canvas margins expanded; undo restores the before snapshot

        // ===== PDF blank-band changes =====
        PageGapsChange          ///< PDF blank bands inserted/resized/removed (one or many pages)
    };

    /**
     * @brief Whether undoing/redoing @p type can change text-box text or layout.
     *
     * Search caches match rectangles produced by the text-box layout engine, so
     * they must be dropped whenever this returns true. Erring towards true only
     * costs a cache rebuild; erring the other way leaves stale hits on screen.
     */
    static bool affectsTextLayout(Type type) {
        switch (type) {
        case ObjectInsert:
        case ObjectDelete:
        case ObjectMove:
        case ObjectResize:
        case ObjectTextEdit:
        case OcrConvertToTextBox:
        case PageDelete:
        case PageInsert:
        case PageMarginsChange:
        case PageGapsChange:
            return true;
        default:
            return false;
        }
    }

    /**
     * @brief Before/after page snapshots for an undoable PDF-margin change.
     * Both are full Page::toJson() captures so restoring is a single call to
     * Document::restorePageFromSnapshot().
     */
    struct PageMarginsSnapshot {
        int pageIndex = -1;
        QJsonObject before;
        QJsonObject after;
    };
    PageMarginsSnapshot pageMarginsChange;

    /**
     * @brief Before/after snapshots for an undoable PDF blank-band change.
     * A multi-page insert records one entry per affected page so the whole
     * batch undoes/redoes in a single step.
     */
    struct PageGapsSnapshot {
        QVector<PageMarginsSnapshot> pages;
        int focusPageIndex = -1;
    };
    PageGapsSnapshot pageGapsChange;

    Type type = AddStroke;
    int layerIndex = 0;

    /**
     * @brief Snapshot of a deleted page for PageDelete undo (Plan A2).
     *
     * Stores the page's serialized JSON (via Page::toJson, which captures
     * background, pdfSourceId, layers, objects, bookmarks; images embed a
     * base64 fallback) plus the notebook index it occupied. Restored in
     * ascending index order on undo, re-removed in descending order on redo.
     */
    struct DeletedPageSnapshot {
        int index = -1;         ///< Notebook page index the page occupied
        QJsonObject pageJson;   ///< Page::toJson() snapshot
    };

    // Page-structure payload (grouped: a batch delete/import pushes one action).
    // For PageDelete the snapshots are the removed pages; for PageInsert they are
    // the inserted pages (both use the same {index, pageJson} shape).
    QVector<DeletedPageSnapshot> deletedPages;
    int focusPageIndex = 0;     ///< Page to focus after undo/redo of a PageDelete

    /**
     * @brief A stroke segment residing in a single container (page or tile).
     *
     * pageIndex is used in paged mode; tileCoord is used in edgeless mode.
     */
    struct StrokeSegment {
        int pageIndex = -1;
        Document::TileCoord tileCoord = {0, 0};
        VectorStroke stroke;
        /// Layer this stroke lives in. -1 means "use the action's layerIndex".
        /// Needed once one action can span several containers (an eraser drag
        /// across pages), each with its own active layer.
        int layerIndex = -1;
        /// Draw-order slot in the layer, or -1 to append on top. ErasePartial
        /// records it so undo/redo put fragments back where they were instead
        /// of lifting them above everything drawn later.
        int zIndex = -1;
    };

    // Single-stroke actions
    QVector<StrokeSegment> segments;

    // TransformSelection compound actions
    QVector<StrokeSegment> removedSegments;
    QVector<StrokeSegment> addedSegments;

    // RecolorStrokes: target color. Each per-segment stroke snapshot in
    // `segments` carries the OLD color; redo applies `recolorNewColor` while
    // preserving each stroke's existing alpha (so marker / highlighter
    // opacity is kept).
    QColor recolorNewColor;

    // ===== Object fields =====
    int objectPageIndex = -1;                      ///< Container page (paged mode)
    Document::TileCoord objectTileCoord = {0, 0};  ///< Container tile (edgeless mode)
    QJsonObject objectData;
    QImage objectImageSnapshot;                       ///< Shared full-resolution recovery pixels
    QByteArray objectImageEncodedData;                ///< Original file bytes, when available
    QByteArray objectImageFormat;                     ///< Safe original format/extension
    QString objectId;
    QPointF objectOldPosition;
    QPointF objectNewPosition;
    int objectOldPageIndex = -1;                   ///< Cross-page move: source page
    int objectNewPageIndex = -1;                   ///< Cross-page move: destination page
    Document::TileCoord objectOldTile = {0, 0};    ///< Cross-tile move: source tile
    Document::TileCoord objectNewTile = {0, 0};    ///< Cross-tile move: destination tile
    int objectOldAffinity = -1;
    int objectNewAffinity = -1;
    QSizeF objectOldSize;
    QSizeF objectNewSize;
    qreal objectOldRotation = 0.0;
    qreal objectNewRotation = 0.0;
    bool objectOldAspectLock = true;
    bool objectNewAspectLock = true;
    /// ObjectResize only carries a text-box state when the object is one;
    /// ObjectTextEdit always does.
    bool objectHasTextBoxState = false;
    TextBoxState objectOldTextBoxState;
    TextBoxState objectNewTextBoxState;

    /// ObjectRegionChange: the annotation's highlight geometry before/after an
    /// Adjust session. position/size are carried in objectOld/NewPosition and
    /// objectOld/NewSize, since re-ranging moves the region's bounding box.
    HighlightRegion objectOldRegion;
    HighlightRegion objectNewRegion;
    /// Also carried because recolouring the mark re-derives the badge tint from
    /// it, so the two have to travel together. Equal on both sides for an
    /// Adjust session, which only moves geometry.
    QColor objectOldIconColor;
    QColor objectNewIconColor;

    // OcrLockChange fields
    QVector<QString> ocrLockObjectIds;
    bool ocrLockNewState = false;

    // ===== OcrConvertToTextBox fields =====
    // objectData holds the produced text box, objectId its (fresh) id, and the
    // container fields locate both objects. Everything below restores the OCR
    // side of the conversion, including the derived-cache state that lives in
    // the .ocr.json sidecar rather than in page JSON.
    QJsonObject ocrSourceObjectData;                 ///< OcrTextObject::toJson snapshot
    QJsonObject ocrSourceBlock;                      ///< Removed OcrTextBlock, when one existed
    bool ocrSourceBlockValid = false;
    int ocrSourceBlockIndex = -1;                    ///< Position the block occupied
    QVector<QString> ocrSuppressedStrokeIdsAdded;    ///< Only the newly suppressed ids
    /// Fingerprint recorded for a block with no source strokes; empty otherwise.
    QString ocrDismissedBlockKeyAdded;
};

/**
 * @brief Layout mode for page arrangement.
 */
enum class LayoutMode {
    SingleColumn,   ///< Vertical scroll, 1 page wide (default)
    TwoColumn       ///< Vertical scroll, 2 pages side-by-side
    // Future: Grid, Horizontal, etc.
};

/**
 * @brief Result of viewport-to-page coordinate conversion.
 */
struct PageHit {
    int pageIndex = -1;     ///< Page index, or -1 if no page hit
    QPointF pagePoint;      ///< Point in page-local coordinates
    
    bool valid() const { return pageIndex >= 0; }
};

/**
 * @brief Cache entry for a rendered PDF page (Task 1.3.6).
 */
struct PdfCacheEntry {
    QString sourceId;       ///< PDF source id (empty = primary source)
    int pageIndex = -1;     ///< Which page this is (-1 = invalid)
    qreal dpi = 0;          ///< DPI at which it was rendered
    QPixmap pixmap;         ///< The rendered PDF image
    
    bool isValid() const { return pageIndex >= 0 && !pixmap.isNull(); }
    bool matches(const QString& source, int page, qreal targetDpi) const {
        // Note: qFuzzyCompare doesn't work well near 0, so use relative comparison
        if (sourceId != source) return false;
        if (pageIndex != page) return false;
        if (dpi == 0 || targetDpi == 0) return dpi == targetDpi;
        return qFuzzyCompare(dpi, targetDpi);
    }
};

/**
 * @brief Unified pointer event for all input types (Task 1.3.8).
 * 
 * This abstracts mouse, tablet, and single-touch input into a common format.
 * Multi-touch gestures are handled separately by GestureState.
 */
struct PointerEvent {
    enum Type { Press, Move, Release };
    enum Source { Mouse, Stylus, Touch, Unknown };
    
    Type type = Move;
    Source source = Unknown;
    
    QPointF viewportPos;      ///< Position in widget/viewport coordinates
    PageHit pageHit;          ///< Resolved page index + page-local coords
    
    // Pressure-sensitive input (mouse defaults to 1.0)
    qreal pressure = 1.0;     ///< 0.0 to 1.0
    qreal tiltX = 0;          ///< Stylus tilt X (-90 to 90 degrees)
    qreal tiltY = 0;          ///< Stylus tilt Y (-90 to 90 degrees)
    qreal rotation = 0;       ///< Stylus rotation (0 to 360 degrees)
    
    // Hardware state
    bool isEraser = false;    ///< True if using eraser end OR eraser button
    int stylusButtons = 0;    ///< Barrel button bitmask
    Qt::MouseButton button = Qt::NoButton;  ///< Button that caused press/release
    Qt::MouseButtons buttons = Qt::NoButton;  ///< Mouse/stylus buttons
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;  ///< Keyboard modifiers (Ctrl, Shift, etc.)
    
    // Timestamp for velocity calculations
    qint64 timestamp = 0;
};

/**
 * @brief State for multi-touch gesture recognition (Task 1.3.8 stub).
 * 
 * Full implementation comes in Phase 2/4.
 */
struct GestureState {
    enum Type { None, Pan, PinchZoom, TwoFingerTap };
    Type activeGesture = None;
    
    QPointF panDelta;         ///< Accumulated pan delta
    qreal zoomFactor = 1.0;   ///< Pinch zoom factor
    QPointF zoomCenter;       ///< Center point of pinch
    
    // Inertia scrolling (future)
    QPointF velocity;
    bool inertiaActive = false;
    
    void reset() {
        activeGesture = None;
        panDelta = QPointF();
        zoomFactor = 1.0;
        zoomCenter = QPointF();
        velocity = QPointF();
        inertiaActive = false;
    }
};

namespace ViewportLimits {
static constexpr qreal kEraserMinSizeDocUnits = 2.0;
static constexpr qreal kEraserMaxSizeDocUnits = 100.0;
}  // namespace ViewportLimits

