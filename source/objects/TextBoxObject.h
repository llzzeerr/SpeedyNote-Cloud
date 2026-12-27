#pragma once

#include "InsertedObject.h"
#include <QColor>
#include <QFont>
#include <QVector>
#include <memory>

class QTextDocument;

enum class TextAlignment { Left, Center, Right };

struct TextBoxState {
    QString text;
    QString fontFamily;
    qreal fontSize = 0.0;
    QColor fontColor;
    QColor backgroundColor;
    TextAlignment alignment = TextAlignment::Left;
    bool showBorder = true;
    int textLayoutVersion = 0;
    QPointF position;
    QSizeF size;
    qreal rotation = 0.0;
};

struct TextBoxLayoutInput {
    QString text;
    QString fontFamily;
    qreal fontSize = 0.0;
    QColor fontColor;
    TextAlignment alignment = TextAlignment::Left;
    QSizeF objectSize;
    int textLayoutVersion = 0;
    bool userTextBox = true;
    qreal legacyZoom = 1.0;
};

/**
 * A caller-thread-owned text layout. PdfSearchEngine deliberately builds one
 * of these locally instead of touching the viewport's cached QTextDocument.
 */
struct TextBoxLayoutResult {
    TextBoxLayoutResult();
    ~TextBoxLayoutResult();

    std::unique_ptr<QTextDocument> document;
    QRectF contentRect;
    QFont plainFont;
    Qt::Alignment plainAlignment = Qt::AlignLeft;
    qreal renderScale = 1.0;
    qreal normalizedHeight = 0.0;
    bool versioned = false;
    bool markdownDocument = false;
    bool legacySingleLine = false;

    QVector<QRectF> findTextRects(const QString& query,
                                  bool caseSensitive,
                                  bool wholeWord) const;
    QString anchorAtObjectPoint(const QPointF& objectPoint) const;
};

class TextBoxObject : public InsertedObject {
public:
    static constexpr int CURRENT_TEXT_LAYOUT_VERSION = 1;
    static constexpr qreal DEFAULT_BASE_FONT_SIZE = 16.0;
    static constexpr qreal DEFAULT_CREATION_WIDTH = 220.0;
    static constexpr qreal MINIMUM_WIDTH = 40.0;
    static constexpr qreal CONTENT_PADDING = 6.0;
    static constexpr qreal LEGACY_SCREEN_PADDING = 2.0;

    /**
     * Style remembered for newly created text boxes. Stored globally in
     * QSettings so a device keeps the user's font/opacity choices across
     * restarts and new notebooks.
     */
    struct DefaultTextStyle {
        qreal fontSize = DEFAULT_BASE_FONT_SIZE;
        QString fontFamily;              ///< empty = platform/application font
        QColor fontColor;                ///< invalid = follow the current pen
        QColor backgroundColor;          ///< invalid = follow the page backdrop
        int backgroundOpacity = 160;
        bool showBorder = true;
    };
    static DefaultTextStyle loadDefaultStyle();
    static void saveDefaultStyle(const DefaultTextStyle& style);

    /**
     * @brief How new text boxes pick their style.
     *
     * Auto   - follow the style last used in the format bar (the historical
     *          behaviour; convenient if you keep tweaking per note).
     * Fixed  - always use the active style preset, so routine edits to a box
     *          can never drift the style of boxes you create afterwards.
     */
    enum class TextStyleMode { Auto = 0, Fixed = 1 };
    static constexpr int kStylePresetCount = 3;

    static TextStyleMode textStyleMode();
    static void setTextStyleMode(TextStyleMode mode);
    static int activeStylePresetIndex();
    static void setActiveStylePresetIndex(int index);

    /// Load / save one of the three full style presets (index 0..2).
    /// An out-of-range index is clamped. Presets start empty (invalid colours,
    /// default size) and are only written when the user edits them.
    static DefaultTextStyle loadStylePreset(int index);
    static void saveStylePreset(int index, const DefaultTextStyle& style);

    /// An explicit, stable default font chosen by the user. Unlike the
    /// "last used style" remembered by saveDefaultStyle(), this is only ever
    /// written from a dedicated settings action, so routine format-bar edits
    /// cannot drift it. Empty means "no explicit preference"; font size <= 0
    /// means "no explicit preference".
    static QString preferredFontFamily();
    static qreal preferredFontSize();
    static void setPreferredFont(const QString& family, qreal size);

    /// The single font factory shared by the inline editor and the renderer.
    /// Starting from the application font keeps the platform fallback chain
    /// (and thus glyph advances for mixed CJK/Latin text) identical in edit
    /// and view mode; an explicit family overrides it when present.
    static QFont resolveFont(const QString& family, qreal pixelSize);

    QString text;
    QString fontFamily;
    /// Base size in document units. Version-1 boxes always carry a real value;
    /// only legacy (version 0) boxes use 0 to mean "fit to the rectangle".
    qreal fontSize = 0.0;
    QColor fontColor = QColor(60, 60, 60);
    QColor backgroundColor = QColor(255, 255, 255, 160);
    TextAlignment alignment = TextAlignment::Left;
    bool showBorder = true;   // true for manual textbox, false for ocr_text
    int textLayoutVersion = 0; ///< 0/missing = legacy rectangle-driven layout

    TextBoxObject() = default;
    ~TextBoxObject() override;

    /**
     * @brief Backdrop for a text box created under the given theme.
     *
     * Pages themselves are created dark in dark mode, so a fixed paper-white
     * fill would sit on the page as a bright slab. OCR text objects draw the
     * same kind of backdrop and share this so both stay in step.
     */
    static QColor defaultBackgroundColor(bool darkMode);

    void render(QPainter& painter, qreal zoom) const override;
    void renderWithTextSuppressed(QPainter& painter, qreal zoom) const;
    QString type() const override { return QStringLiteral("textbox"); }
    QJsonObject toJson() const override;
    void loadFromJson(const QJsonObject& obj) override;

    bool isMarkdown() const;
    bool usesCurrentLayout() const;
    bool usesLegacyLayout() const;

    TextBoxLayoutInput layoutInput(qreal legacyZoom = 1.0) const;
    static std::unique_ptr<TextBoxLayoutResult> buildLayout(
        const TextBoxLayoutInput& input);
    const TextBoxLayoutResult* ensureLayout(qreal legacyZoom = 1.0) const;

    QSizeF normalizedSizeForWidth(qreal width) const;
    /**
     * Geometry/text callers must also invalidate active PdfSearchEngine
     * results; cached match rectangles are tied to this layout.
     */
    void reflowToWidth(qreal width);
    bool upgradeToCurrentLayout(TextBoxState* before = nullptr,
                                TextBoxState* after = nullptr);

    TextBoxState captureState() const;
    void applyState(const TextBoxState& state);

    QString anchorAtLocalPoint(const QPointF& localPoint,
                               qreal legacyZoom = 1.0) const;

    void invalidateLayoutCache() const;
    void invalidateDocCache() const { invalidateLayoutCache(); }

protected:
    void renderInternal(QPainter& painter, qreal zoom,
                        bool suppressText) const;
    mutable std::unique_ptr<TextBoxLayoutResult> m_cachedLayout;
    mutable TextBoxLayoutInput m_cachedLayoutInput;
    mutable bool m_hasCachedLayoutInput = false;
};
