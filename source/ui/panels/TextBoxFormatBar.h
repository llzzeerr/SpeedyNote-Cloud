#ifndef TEXTBOXFORMATBAR_H
#define TEXTBOXFORMATBAR_H

#include "../../objects/TextBoxObject.h"

#include <QPointer>
#include <QWidget>

class ColorPresetButton;
class QButtonGroup;
class QColorDialog;
class QDoubleSpinBox;
class QFontComboBox;
class QHBoxLayout;
class QLabel;
class QSlider;
class QToolButton;
class QTimer;
class QVBoxLayout;

/**
 * Compact, viewport-owned controls for a selected user text box.
 *
 * The bar intentionally keeps no object pointer. DocumentViewport owns the
 * target lookup, constrained preview, and undo transaction.
 */
class TextBoxFormatBar : public QWidget
{
    Q_OBJECT

public:
    explicit TextBoxFormatBar(QWidget* parent = nullptr);
    ~TextBoxFormatBar() override;

    void setValues(const TextBoxState& state);
    void setDarkMode(bool darkMode);
    void closePopups(bool acceptPreview = false);
    bool hasOpenPopup() const;
    bool controlHasFocus() const;
    /// Re-evaluate the one-row/two-row layout after the viewport was resized.
    void reflowControls();

    // ---- Font popup width (unit-testable pure logic) -----------------------
    // The drop-down is sized from the widest family name on this platform, or
    // from a saved user override. 0 means "auto". Bounds keep a drag from
    // collapsing the popup or spanning the whole screen.
    static int clampFontPopupWidth(int width);
    static int fontPopupWidthFromDrag(int startWidth, int deltaX);
    static int loadFontPopupWidth();
    static void saveFontPopupWidth(int width);
    static constexpr int fontPopupGripPx() { return 14; }

signals:
    void interactionStarted();
    void fontSizePreviewRequested(qreal size);
    void fontFamilyPreviewRequested(const QString& family);
    void alignmentPreviewRequested(TextAlignment alignment);
    void fontColorPreviewRequested(const QColor& color);
    void backgroundColorPreviewRequested(const QColor& color);
    void backgroundOpacityPreviewRequested(int opacity);
    void borderPreviewRequested(bool visible);
    void interactionFinished(bool accept);
    void cancelInlineEditRequested();
    void commitInlineEditRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    // Children such as the colour swatches and labels ignore pointer events.
    // Swallow whatever reaches the bar so the canvas underneath never treats
    // an interaction with the bar as an outside click.
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void ensureInteractionStarted();
    void finishInteraction(bool accept);
    void scheduleBurstFinish();
    void openColorDialog(bool background);
    void updateAlignmentIcons();
    void updateSwatches();
    void onPresetClicked(int index);
    void updatePresetControls();
    /// Build a DefaultTextStyle from the current control values.
    TextBoxObject::DefaultTextStyle currentStyleFromControls() const;
    /// Apply the saved-or-auto width to the font combo's popup once shown.
    void applyFontPopupWidth();

    QVBoxLayout* m_rootLayout = nullptr;
    QHBoxLayout* m_primaryRow = nullptr;
    QHBoxLayout* m_secondaryRow = nullptr;
    QHBoxLayout* m_presetRow = nullptr;
    QButtonGroup* m_presetGroup = nullptr;
    QButtonGroup* m_styleModeGroup = nullptr;
    QToolButton* m_modeAutoButton = nullptr;
    QToolButton* m_modeFixedButton = nullptr;
    QLabel* m_sizeLabel = nullptr;
    QLabel* m_opacityLabel = nullptr;
    bool m_compactLayout = false;
    bool m_layoutReady = false;

    QDoubleSpinBox* m_fontSize = nullptr;
    QFontComboBox* m_fontFamily = nullptr;
    QButtonGroup* m_alignmentGroup = nullptr;
    QToolButton* m_alignLeft = nullptr;
    QToolButton* m_alignCenter = nullptr;
    QToolButton* m_alignRight = nullptr;
    ColorPresetButton* m_fontColor = nullptr;
    ColorPresetButton* m_backgroundColor = nullptr;
    QSlider* m_backgroundOpacity = nullptr;
    QToolButton* m_border = nullptr;
    QTimer* m_burstTimer = nullptr;
    QPointer<QColorDialog> m_colorDialog;
    QColor m_currentFontColor;
    QColor m_currentBackgroundColor;
    /// Style captured when setValues() loaded the current box. finishInteraction()
    /// only writes fields the user actually changed, so merely opening the bar
    /// or tweaking alignment cannot drift the remembered default style.
    TextBoxObject::DefaultTextStyle m_baselineStyle;
    bool m_colorDialogIsBackground = false;
    bool m_darkMode = false;
    bool m_syncing = false;
    bool m_interactionActive = false;
    bool m_closingPopups = false;
    /// Set only when the user activates an entry in the font list. Arrow-key
    /// browsing previews live, so a popup dismissed without this must revert.
    bool m_fontChoiceActivated = false;

    // Font popup resize drag. The grip sits in a strip on the LEFT of the
    // vertical scroll bar (the scroll bar owns the rightmost edge), and uses
    // global x so resizing the popup mid-drag cannot corrupt the delta.
    bool m_fontPopupResizing = false;
    int m_fontPopupDragStartGlobalX = 0;
    int m_fontPopupDragStartWidth = 0;
};

#endif // TEXTBOXFORMATBAR_H
