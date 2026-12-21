#include "TextBoxFormatBar.h"

#include "../widgets/ColorPresetButton.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QButtonGroup>
#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontComboBox>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSettings>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QToolButton>

namespace {
// Font popup width bounds. 0 means "auto" (fit the longest family name).
constexpr int kFontPopupWidthMin = 220;
constexpr int kFontPopupWidthMax = 1400;
const char* const kFontPopupWidthKey = "text/fontPopupWidth";

int popupMouseGlobalX(QMouseEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return qRound(event->globalPosition().x());
#else
    return event->globalX();
#endif
}

int popupMouseLocalX(QMouseEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return qRound(event->position().x());
#else
    return event->pos().x();
#endif
}
} // namespace

TextBoxFormatBar::TextBoxFormatBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("textBoxFormatBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFocusPolicy(Qt::NoFocus);

    m_rootLayout = new QVBoxLayout(this);
    m_rootLayout->setSizeConstraint(QLayout::SetNoConstraint);
    m_rootLayout->setContentsMargins(6, 4, 6, 4);
    m_rootLayout->setSpacing(4);
    m_primaryRow = new QHBoxLayout();
    m_primaryRow->setContentsMargins(0, 0, 0, 0);
    m_primaryRow->setSpacing(4);
    m_secondaryRow = new QHBoxLayout();
    m_secondaryRow->setContentsMargins(0, 0, 0, 0);
    m_secondaryRow->setSpacing(4);
    m_rootLayout->addLayout(m_primaryRow);
    m_rootLayout->addLayout(m_secondaryRow);

    m_sizeLabel = new QLabel(tr("Size"), this);
    m_sizeLabel->setAccessibleName(tr("Base font size label"));
    m_primaryRow->addWidget(m_sizeLabel);

    m_fontSize = new QDoubleSpinBox(this);
    m_fontSize->setRange(6.0, 144.0);
    m_fontSize->setDecimals(1);
    m_fontSize->setSingleStep(1.0);
    m_fontSize->setFixedWidth(96);
    m_fontSize->setMinimumHeight(34);
    m_fontSize->setToolTip(tr("Base font size"));
    m_fontSize->setAccessibleName(tr("Base font size"));
    m_fontSize->installEventFilter(this);
    m_primaryRow->addWidget(m_fontSize);

    m_fontFamily = new QFontComboBox(this);
    // QFontComboBox reads the platform font database, so the list follows the
    // fonts installed on Windows, macOS, Linux, Android, or iOS. Bitmap-only
    // legacy aliases such as "MS Sans Serif" are unsuitable for scalable
    // document text and can make DirectWrite report invalid font metrics.
    m_fontFamily->setFontFilters(QFontComboBox::ScalableFonts);
    m_fontFamily->setMinimumWidth(114);
    m_fontFamily->setMaximumWidth(190);
    m_fontFamily->setMinimumHeight(34);
    m_fontFamily->setToolTip(tr("Font family"));
    m_fontFamily->setAccessibleName(tr("Font family"));
    m_fontFamily->installEventFilter(this);
    // The combo itself stays narrow to fit the floating bar (see
    // reflowControls), but Qt sizes the drop-down popup from this view's
    // sizeHint. Give the popup a starting minimum width so long family names
    // ("PingFang SC", "Helvetica Neue", ...) are not elided; the exact width is
    // re-applied on Show from the saved override or the widest local family.
    m_fontFamily->view()->setMinimumWidth(300);
    m_fontFamily->view()->installEventFilter(this);
    // The viewport (not the view) receives mouse events inside the drop-down,
    // so the resize grip is handled there.
    m_fontFamily->view()->viewport()->installEventFilter(this);
    // QFontComboBox is editable, so keystrokes land on its internal line edit
    // rather than the combo. Without this the bar's Escape and Ctrl+Enter
    // contract silently stops working while the user types a font name.
    if (QLineEdit* fontEdit = m_fontFamily->lineEdit())
        fontEdit->installEventFilter(this);
    m_primaryRow->addWidget(m_fontFamily);

    m_alignmentGroup = new QButtonGroup(this);
    m_alignmentGroup->setExclusive(true);
    auto makeButton = [this](const QString& tooltip) {
        auto* button = new QToolButton(this);
        button->setCheckable(true);
        button->setFixedSize(34, 34);
        button->setIconSize(QSize(19, 19));
        button->setToolTip(tooltip);
        button->setAccessibleName(tooltip);
        button->installEventFilter(this);
        m_primaryRow->addWidget(button);
        return button;
    };
    m_alignLeft = makeButton(tr("Align left"));
    m_alignCenter = makeButton(tr("Align center"));
    m_alignRight = makeButton(tr("Align right"));
    m_alignmentGroup->addButton(m_alignLeft, 0);
    m_alignmentGroup->addButton(m_alignCenter, 1);
    m_alignmentGroup->addButton(m_alignRight, 2);

    m_fontColor = new ColorPresetButton(this);
    m_fontColor->setButtonSize(34);
    m_fontColor->setSelected(true);
    m_fontColor->setToolTip(tr("Text color"));
    m_fontColor->setAccessibleName(tr("Text color"));
    m_fontColor->setFocusPolicy(Qt::StrongFocus);
    m_fontColor->installEventFilter(this);
    m_secondaryRow->addWidget(m_fontColor);

    m_backgroundColor = new ColorPresetButton(this);
    m_backgroundColor->setButtonSize(34);
    m_backgroundColor->setSelected(true);
    m_backgroundColor->setToolTip(tr("Background color"));
    m_backgroundColor->setAccessibleName(tr("Background color"));
    m_backgroundColor->setFocusPolicy(Qt::StrongFocus);
    m_backgroundColor->installEventFilter(this);
    m_secondaryRow->addWidget(m_backgroundColor);

    m_opacityLabel = new QLabel(tr("Opacity"), this);
    m_opacityLabel->setAccessibleName(tr("Background opacity label"));
    m_opacityLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_opacityLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_secondaryRow->addWidget(m_opacityLabel, 0, Qt::AlignVCenter);

    m_backgroundOpacity = new QSlider(Qt::Horizontal, this);
    m_backgroundOpacity->setRange(0, 255);
    m_backgroundOpacity->setFixedWidth(78);
    m_backgroundOpacity->setFixedHeight(22);
    m_backgroundOpacity->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_backgroundOpacity->setToolTip(tr("Background opacity"));
    m_backgroundOpacity->setAccessibleName(tr("Background opacity"));
    m_backgroundOpacity->installEventFilter(this);
    m_secondaryRow->addWidget(m_backgroundOpacity, 0, Qt::AlignVCenter);

    m_border = new QToolButton(this);
    m_border->setCheckable(true);
    m_border->setFixedSize(34, 34);
    m_border->setToolTip(tr("Show border"));
    m_border->setAccessibleName(tr("Show border"));
    m_border->installEventFilter(this);
    m_secondaryRow->addWidget(m_border);

    // ---- Style presets row (Auto / Fixed + three full presets) -------------
    // Auto and Fixed are two explicit, exclusive buttons: clicking either one
    // always selects that mode. The old single toggle plus "preset click ->
    // Fixed" rule meant every preset click forced Fixed and Auto never stuck.
    // A preset click only saves a style into its slot; it never changes mode.
    m_presetRow = new QHBoxLayout();
    m_presetRow->setContentsMargins(0, 0, 0, 0);
    m_presetRow->setSpacing(4);
    m_rootLayout->addLayout(m_presetRow);

    m_styleModeGroup = new QButtonGroup(this);
    m_styleModeGroup->setExclusive(true);
    auto makeModeButton = [this](const QString& label, const QString& tip,
                                 int id) {
        auto* button = new QToolButton(this);
        button->setText(label);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->setCheckable(true);
        button->setMinimumHeight(30);
        button->installEventFilter(this);
        m_styleModeGroup->addButton(button, id);
        m_presetRow->addWidget(button);
        return button;
    };
    m_modeAutoButton = makeModeButton(
        tr("Auto"),
        tr("Auto: new text boxes follow the style last used in this bar."), 0);
    m_modeFixedButton = makeModeButton(
        tr("Fixed"),
        tr("Fixed: new text boxes always use the selected style preset."), 1);
    connect(m_styleModeGroup, QOverload<int>::of(&QButtonGroup::idClicked),
            this, [this](int id) {
        TextBoxObject::setTextStyleMode(
            id == 1 ? TextBoxObject::TextStyleMode::Fixed
                    : TextBoxObject::TextStyleMode::Auto);
        updatePresetControls();
    });

    m_presetGroup = new QButtonGroup(this);
    m_presetGroup->setExclusive(true);
    for (int i = 0; i < TextBoxObject::kStylePresetCount; ++i) {
        auto* button = new QToolButton(this);
        button->setText(QString::number(i + 1));
        button->setCheckable(true);
        button->setFixedSize(30, 30);
        button->setToolTip(tr("Style preset %1 (click to save current style)").arg(i + 1));
        button->setAccessibleName(tr("Style preset %1").arg(i + 1));
        button->installEventFilter(this);
        m_presetGroup->addButton(button, i);
        m_presetRow->addWidget(button);
    }
    connect(m_presetGroup, QOverload<int>::of(&QButtonGroup::idClicked),
            this, &TextBoxFormatBar::onPresetClicked);
    updatePresetControls();

    QWidget::setTabOrder(m_fontSize, m_fontFamily);
    QWidget::setTabOrder(m_fontFamily, m_alignLeft);
    QWidget::setTabOrder(m_alignLeft, m_alignCenter);
    QWidget::setTabOrder(m_alignCenter, m_alignRight);
    QWidget::setTabOrder(m_alignRight, m_fontColor);
    QWidget::setTabOrder(m_fontColor, m_backgroundColor);
    QWidget::setTabOrder(m_backgroundColor, m_backgroundOpacity);
    QWidget::setTabOrder(m_backgroundOpacity, m_border);

    m_burstTimer = new QTimer(this);
    m_burstTimer->setSingleShot(true);
    m_burstTimer->setInterval(300);
    connect(m_burstTimer, &QTimer::timeout, this, [this]() {
        finishInteraction(true);
    });

    connect(m_fontSize,
            QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double value) {
        if (m_syncing)
            return;
        ensureInteractionStarted();
        emit fontSizePreviewRequested(value);
    });
    connect(m_fontSize, &QDoubleSpinBox::editingFinished,
            this, [this]() { finishInteraction(true); });

    connect(m_fontFamily, &QFontComboBox::currentFontChanged,
            this, [this](const QFont& font) {
        if (m_syncing)
            return;
        // interactionStarted() synchronously asks the viewport to snapshot the
        // object and resynchronize every control. Preserve the user's choice
        // before that re-entrant synchronization changes currentFont().
        const QString selectedFamily = font.family();
        ensureInteractionStarted();
        emit fontFamilyPreviewRequested(selectedFamily);
        if (!m_fontFamily->view()->isVisible())
            scheduleBurstFinish();
    });
    connect(m_fontFamily,
            QOverload<int>::of(&QFontComboBox::activated),
            this, [this](int) {
        m_fontChoiceActivated = true;
        finishInteraction(true);
    });

    connect(m_alignmentGroup,
            QOverload<int>::of(&QButtonGroup::idClicked),
            this, [this](int id) {
        ensureInteractionStarted();
        const TextAlignment alignment = id == 1
            ? TextAlignment::Center
            : (id == 2 ? TextAlignment::Right : TextAlignment::Left);
        emit alignmentPreviewRequested(alignment);
        finishInteraction(true);
    });

    auto openFontColor = [this]() { openColorDialog(false); };
    connect(m_fontColor, &ColorPresetButton::clicked,
            this, openFontColor);
    connect(m_fontColor, &ColorPresetButton::editRequested,
            this, openFontColor);
    auto openBackgroundColor = [this]() { openColorDialog(true); };
    connect(m_backgroundColor, &ColorPresetButton::clicked,
            this, openBackgroundColor);
    connect(m_backgroundColor, &ColorPresetButton::editRequested,
            this, openBackgroundColor);

    connect(m_backgroundOpacity, &QSlider::sliderPressed,
            this, &TextBoxFormatBar::ensureInteractionStarted);
    connect(m_backgroundOpacity, &QSlider::valueChanged,
            this, [this](int value) {
        if (m_syncing)
            return;
        ensureInteractionStarted();
        m_currentBackgroundColor.setAlpha(value);
        updateSwatches();
        emit backgroundOpacityPreviewRequested(value);
        if (!m_backgroundOpacity->isSliderDown())
            scheduleBurstFinish();
    });
    connect(m_backgroundOpacity, &QSlider::sliderReleased,
            this, [this]() { finishInteraction(true); });

    connect(m_border, &QToolButton::clicked,
            this, [this](bool checked) {
        ensureInteractionStarted();
        emit borderPreviewRequested(checked);
        finishInteraction(true);
    });

    reflowControls();
    updateAlignmentIcons();
    setDarkMode(false);
}

void TextBoxFormatBar::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    reflowControls();
}

void TextBoxFormatBar::reflowControls()
{
    if (!m_primaryRow || !m_secondaryRow || !m_fontSize || !m_fontFamily)
        return;

    // A single row needs roughly 700 px. Below that it spills out of the
    // floating bar and covers the text being edited, so split into two compact
    // rows instead of letting the controls overlap the canvas. Measure the
    // viewport, not our own width: placeFloatingBar() resizes us to our
    // sizeHint, so using width() would lock us permanently in compact mode.
    const int availableWidth = parentWidget() ? parentWidget()->width() : width();
    const bool compact = availableWidth > 0 && availableWidth < 760;
    if (m_layoutReady && compact == m_compactLayout)
        return;
    m_compactLayout = compact;
    m_layoutReady = true;

    auto clearRow = [](QHBoxLayout* row) {
        while (QLayoutItem* item = row->takeAt(0)) {
            delete item;  // widgets stay owned by this QWidget
        }
    };
    clearRow(m_primaryRow);
    clearRow(m_secondaryRow);

    m_rootLayout->setSpacing(compact ? 2 : 4);
    m_primaryRow->setSpacing(compact ? 2 : 4);
    m_secondaryRow->setSpacing(compact ? 2 : 4);
    m_sizeLabel->setVisible(!compact);
    m_opacityLabel->setVisible(!compact);

    m_fontSize->setFixedWidth(compact ? 74 : 96);
    m_fontFamily->setMinimumWidth(compact ? 76 : 114);
    m_fontFamily->setMaximumWidth(compact ? 112 : 190);
    m_backgroundOpacity->setFixedWidth(compact ? 60 : 78);
    m_fontColor->setButtonSize(compact ? 28 : 34);
    m_backgroundColor->setButtonSize(compact ? 28 : 34);
    for (QToolButton* button : {m_alignLeft, m_alignCenter, m_alignRight, m_border}) {
        button->setFixedSize(compact ? QSize(28, 28) : QSize(34, 34));
        button->setIconSize(compact ? QSize(16, 16) : QSize(19, 19));
    }

    if (!compact) {
        m_primaryRow->addWidget(m_sizeLabel);
        m_primaryRow->addWidget(m_fontSize);
        m_primaryRow->addWidget(m_fontFamily);
        m_primaryRow->addWidget(m_alignLeft);
        m_primaryRow->addWidget(m_alignCenter);
        m_primaryRow->addWidget(m_alignRight);
        m_primaryRow->addWidget(m_fontColor);
        m_primaryRow->addWidget(m_backgroundColor);
        m_primaryRow->addWidget(m_opacityLabel, 0, Qt::AlignVCenter);
        m_primaryRow->addWidget(m_backgroundOpacity, 0, Qt::AlignVCenter);
        m_primaryRow->addWidget(m_border);
        return;
    }

    m_primaryRow->addWidget(m_fontSize);
    m_primaryRow->addWidget(m_fontFamily);
    m_primaryRow->addWidget(m_alignLeft);
    m_primaryRow->addWidget(m_alignCenter);
    m_primaryRow->addWidget(m_alignRight);
    m_primaryRow->addWidget(m_border);
    m_secondaryRow->addWidget(m_fontColor);
    m_secondaryRow->addWidget(m_backgroundColor);
    m_secondaryRow->addWidget(m_opacityLabel, 0, Qt::AlignVCenter);
    m_secondaryRow->addWidget(m_backgroundOpacity, 0, Qt::AlignVCenter);
}

TextBoxFormatBar::~TextBoxFormatBar()
{
    closePopups(false);
}

void TextBoxFormatBar::setValues(const TextBoxState& state)
{
    m_syncing = true;
    const QSignalBlocker sizeBlocker(m_fontSize);
    const QSignalBlocker fontBlocker(m_fontFamily);
    const QSignalBlocker opacityBlocker(m_backgroundOpacity);
    const QSignalBlocker borderBlocker(m_border);
    const QSignalBlocker alignBlocker(m_alignmentGroup);

    m_fontSize->setValue(state.fontSize);
    QString displayedFamily = state.fontFamily.trimmed();
    if (displayedFamily.isEmpty()
        || m_fontFamily->findText(
               displayedFamily, Qt::MatchFixedString) < 0) {
        displayedFamily = QApplication::font().family();
        if (m_fontFamily->findText(
                displayedFamily, Qt::MatchFixedString) < 0
            && m_fontFamily->count() > 0) {
            displayedFamily = m_fontFamily->itemText(0);
        }
    }
    if (!displayedFamily.isEmpty())
        m_fontFamily->setCurrentFont(QFont(displayedFamily));
    const int alignmentId = state.alignment == TextAlignment::Center
        ? 1 : (state.alignment == TextAlignment::Right ? 2 : 0);
    if (auto* button = m_alignmentGroup->button(alignmentId))
        button->setChecked(true);
    m_currentFontColor = state.fontColor;
    m_currentBackgroundColor = state.backgroundColor;
    m_backgroundOpacity->setValue(state.backgroundColor.alpha());
    m_border->setChecked(state.showBorder);
    updateSwatches();

    // Remember what this box actually stores, not the fallback shown in the
    // combo. state.fontFamily may be empty (platform font); the combo displays
    // QApplication::font() in that case, and committing that display value
    // would silently turn the application font into the global default.
    m_baselineStyle.fontSize = state.fontSize;
    m_baselineStyle.fontFamily = state.fontFamily.trimmed();
    m_baselineStyle.fontColor = state.fontColor;
    m_baselineStyle.backgroundColor = state.backgroundColor;
    m_baselineStyle.backgroundOpacity = state.backgroundColor.alpha();
    m_baselineStyle.showBorder = state.showBorder;
    m_fontChoiceActivated = false;
    m_syncing = false;
    updatePresetControls();
}

void TextBoxFormatBar::setDarkMode(bool darkMode)
{
    m_darkMode = darkMode;
    updateAlignmentIcons();
    const QString background = darkMode
        ? QStringLiteral("#303030") : QStringLiteral("#f7f7f7");
    const QString foreground = darkMode
        ? QStringLiteral("#eeeeee") : QStringLiteral("#202020");
    const QString border = darkMode
        ? QStringLiteral("#5b5b5b") : QStringLiteral("#bdbdbd");
    const QString hover = darkMode
        ? QStringLiteral("#484848") : QStringLiteral("#e1e1e1");
    const QString checked = darkMode
        ? QStringLiteral("#52627a") : QStringLiteral("#c9d8ec");
    setStyleSheet(QStringLiteral(
        "#textBoxFormatBar { background: %1; border: 1px solid %3;"
        " border-radius: 7px; }"
        "#textBoxFormatBar QLabel { color: %2; }"
        "#textBoxFormatBar QToolButton { color: %2; background: transparent;"
        " border: 1px solid %3; border-radius: 4px; }"
        "#textBoxFormatBar QToolButton:hover { background: %4; }"
        "#textBoxFormatBar QToolButton:checked { background: %5; }")
        .arg(background, foreground, border, hover, checked));
}

void TextBoxFormatBar::closePopups(bool acceptPreview)
{
    m_burstTimer->stop();
    m_closingPopups = true;
    if (m_fontFamily && m_fontFamily->view())
        m_fontFamily->hidePopup();
    if (m_colorDialog) {
        m_colorDialog->disconnect(this);
        m_colorDialog->close();
        m_colorDialog->deleteLater();
        m_colorDialog.clear();
    }
    m_closingPopups = false;
    finishInteraction(acceptPreview);
}

bool TextBoxFormatBar::hasOpenPopup() const
{
    return !m_colorDialog.isNull()
        || (m_fontFamily && m_fontFamily->view()
            && m_fontFamily->view()->isVisible());
}

bool TextBoxFormatBar::controlHasFocus() const
{
    // An open popup grabs focus for its own window, so checking only the bar's
    // widget tree would report "not focused" while the user is browsing fonts
    // and hand their Ctrl+Z to the document instead.
    if (hasOpenPopup())
        return true;

    QWidget* focused = QApplication::focusWidget();
    return focused && (focused == this || isAncestorOf(focused)
        || (m_colorDialog
            && (focused == m_colorDialog
                || m_colorDialog->isAncestorOf(focused))));
}

bool TextBoxFormatBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_fontFamily->view()) {
        if (event->type() == QEvent::Show) {
            m_fontChoiceActivated = false;
            // Qt finalises the popup geometry after show(); defer so our
            // saved-or-auto width wins over the initial sizeHint.
            QTimer::singleShot(0, this, [this]() { applyFontPopupWidth(); });
        } else if (event->type() == QEvent::Hide && !m_closingPopups
                   && m_interactionActive) {
            // Keyboard browsing previews each font it passes over, so a popup
            // dismissed by clicking away must roll back to the original font
            // instead of committing whatever was last highlighted.
            // Qt hides the popup before emitting activated, so the flag is
            // read from the deferred slot rather than captured here.
            QTimer::singleShot(0, this, [this]() {
                finishInteraction(m_fontChoiceActivated);
            });
        }
    }

    // Resize the popup by dragging a grip strip on the LEFT of the vertical
    // scroll bar. The scroll bar owns the rightmost edge, so we deliberately
    // place the grip just inside it. Global x is used throughout: resizing the
    // popup mid-drag changes the viewport's local coordinate system, which is
    // exactly what made the earlier local-x implementation fail.
    if (watched == m_fontFamily->view()->viewport()
        && (event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseMove
            || event->type() == QEvent::MouseButtonRelease)) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        QWidget* popup = m_fontFamily->view()->window();
        const int globalX = popupMouseGlobalX(mouse);

        // Grip width in viewport-local coordinates: the last gripPx pixels
        // before the scroll bar. When there is no visible scroll bar the
        // viewport reaches the popup's right edge, so the grip sits there.
        const int gripPx = fontPopupGripPx();
        if (event->type() == QEvent::MouseButtonPress) {
            if (mouse->button() == Qt::LeftButton && popup) {
                const int localX = popupMouseLocalX(mouse);
                const QWidget* vp = m_fontFamily->view()->viewport();
                if (localX >= vp->width() - gripPx) {
                    m_fontPopupResizing = true;
                    m_fontPopupDragStartGlobalX = globalX;
                    m_fontPopupDragStartWidth = popup->width();
                    return true;
                }
            }
        } else if (event->type() == QEvent::MouseMove
                   && m_fontPopupResizing) {
            if (popup) {
                const int width = fontPopupWidthFromDrag(
                    m_fontPopupDragStartWidth,
                    globalX - m_fontPopupDragStartGlobalX);
                popup->setMinimumWidth(width);
                popup->resize(width, popup->height());
            }
            return true;
        } else if (event->type() == QEvent::MouseButtonRelease
                   && m_fontPopupResizing) {
            m_fontPopupResizing = false;
            if (popup)
                saveFontPopupWidth(popup->width());
            return true;
        }
    }
    if (event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            if (hasOpenPopup() || m_interactionActive) {
                const bool hadColorDialog = !m_colorDialog.isNull();
                const bool backgroundDialog =
                    m_colorDialogIsBackground;
                const bool hadFontPopup =
                    m_fontFamily->view()->isVisible();
                closePopups(false);
                if (hadColorDialog) {
                    (backgroundDialog
                         ? static_cast<QWidget*>(m_backgroundColor)
                         : static_cast<QWidget*>(m_fontColor))
                        ->setFocus(Qt::PopupFocusReason);
                } else if (hadFontPopup) {
                    m_fontFamily->setFocus(Qt::PopupFocusReason);
                }
                return true;
            }
            emit cancelInlineEditRequested();
            return true;
        }
        if ((keyEvent->modifiers() & Qt::ControlModifier)
            && (keyEvent->key() == Qt::Key_Return
                || keyEvent->key() == Qt::Key_Enter)) {
            if (hasOpenPopup())
                closePopups(true);
            else
                finishInteraction(true);
            emit commitInlineEditRequested();
            return true;
        }
        if ((watched == m_fontColor || watched == m_backgroundColor)
            && (keyEvent->key() == Qt::Key_Space
                || keyEvent->key() == Qt::Key_Return
                || keyEvent->key() == Qt::Key_Enter)) {
            openColorDialog(watched == m_backgroundColor);
            return true;
        }
    } else if (event->type() == QEvent::Wheel
               || event->type() == QEvent::KeyRelease) {
        if (watched == m_fontSize || watched == m_backgroundOpacity) {
            ensureInteractionStarted();
            scheduleBurstFinish();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TextBoxFormatBar::mousePressEvent(QMouseEvent* event)
{
    event->accept();
}

void TextBoxFormatBar::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
}

void TextBoxFormatBar::mouseDoubleClickEvent(QMouseEvent* event)
{
    event->accept();
}

void TextBoxFormatBar::wheelEvent(QWheelEvent* event)
{
    event->accept();
}

void TextBoxFormatBar::ensureInteractionStarted()
{
    if (m_syncing || m_interactionActive)
        return;
    m_interactionActive = true;
    emit interactionStarted();
}

void TextBoxFormatBar::finishInteraction(bool accept)
{
    m_burstTimer->stop();
    if (!m_interactionActive)
        return;
    m_interactionActive = false;

    // Remember the accepted style for new boxes, but only for fields the user
    // actually changed in this interaction. Starting from the saved defaults
    // (instead of the current box) stops routine edits such as alignment or a
    // border toggle from silently rewriting the remembered font.
    if (accept && m_fontSize && m_fontFamily && m_backgroundOpacity) {
        TextBoxObject::DefaultTextStyle style = TextBoxObject::loadDefaultStyle();

        // Font size: commit only when it moved from the value this box loaded.
        const qreal currentSize = m_fontSize->value();
        if (qAbs(currentSize - m_baselineStyle.fontSize) > 0.01)
            style.fontSize = currentSize;

        // Font family: commit only when the user picked a family from the list.
        // The combo shows QApplication::font() for an empty-family box; without
        // m_fontChoiceActivated that fallback would be frozen as the default.
        if (m_fontChoiceActivated) {
            const QString chosen = m_fontFamily->currentFont().family().trimmed();
            if (!chosen.isEmpty())
                style.fontFamily = chosen;
        }

        if (m_currentFontColor.isValid()
            && m_currentFontColor != m_baselineStyle.fontColor)
            style.fontColor = m_currentFontColor;
        if (m_currentBackgroundColor.isValid()
            && m_currentBackgroundColor.name(QColor::HexArgb)
                   != m_baselineStyle.backgroundColor.name(QColor::HexArgb))
            style.backgroundColor = m_currentBackgroundColor;
        const int opacity = m_backgroundOpacity->value();
        if (opacity != m_baselineStyle.backgroundOpacity)
            style.backgroundOpacity = opacity;
        const bool border = m_border && m_border->isChecked();
        if (border != m_baselineStyle.showBorder)
            style.showBorder = border;

        TextBoxObject::saveDefaultStyle(style);
    }

    emit interactionFinished(accept);
}

void TextBoxFormatBar::scheduleBurstFinish()
{
    if (m_interactionActive)
        m_burstTimer->start();
}

void TextBoxFormatBar::openColorDialog(bool background)
{
    if (m_colorDialog)
        return;
    ensureInteractionStarted();
    m_colorDialogIsBackground = background;
    const QColor initial = background
        ? m_currentBackgroundColor : m_currentFontColor;
    auto* dialog = new QColorDialog(initial, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setOption(QColorDialog::DontUseNativeDialog, true);
    dialog->setOption(QColorDialog::ShowAlphaChannel, false);
    dialog->setWindowTitle(background
        ? tr("Background color") : tr("Text color"));
    m_colorDialog = dialog;
    dialog->installEventFilter(this);
    const auto dialogChildren = dialog->findChildren<QWidget*>();
    for (QWidget* child : dialogChildren)
        child->installEventFilter(this);

    connect(dialog, &QColorDialog::currentColorChanged,
            this, [this](const QColor& selected) {
        if (!selected.isValid())
            return;
        if (m_colorDialogIsBackground) {
            QColor color = selected;
            color.setAlpha(m_currentBackgroundColor.alpha());
            m_currentBackgroundColor = color;
            updateSwatches();
            emit backgroundColorPreviewRequested(color);
        } else {
            m_currentFontColor = selected;
            updateSwatches();
            emit fontColorPreviewRequested(selected);
        }
    });
    connect(dialog, &QColorDialog::accepted,
            this, [this]() {
        m_colorDialog.clear();
        finishInteraction(true);
        (m_colorDialogIsBackground
             ? static_cast<QWidget*>(m_backgroundColor)
             : static_cast<QWidget*>(m_fontColor))
            ->setFocus(Qt::PopupFocusReason);
    });
    connect(dialog, &QColorDialog::rejected,
            this, [this]() {
        m_colorDialog.clear();
        finishInteraction(false);
        (m_colorDialogIsBackground
             ? static_cast<QWidget*>(m_backgroundColor)
             : static_cast<QWidget*>(m_fontColor))
            ->setFocus(Qt::PopupFocusReason);
    });
    connect(dialog, &QObject::destroyed,
            this, [this]() {
        m_colorDialog.clear();
        // accepted/rejected already finished the interaction in the normal
        // paths; this catches a dialog torn down by anything else, which
        // would otherwise strand the viewport transaction open forever.
        finishInteraction(false);
    });
    dialog->open();
}

void TextBoxFormatBar::updateAlignmentIcons()
{
    const QString suffix =
        m_darkMode ? QStringLiteral("_reversed") : QString();
    m_alignLeft->setIcon(QIcon(
        QStringLiteral(":/resources/icons/alignleft%1.png").arg(suffix)));
    m_alignCenter->setIcon(QIcon(
        QStringLiteral(":/resources/icons/aligncenter%1.png").arg(suffix)));
    m_alignRight->setIcon(QIcon(
        QStringLiteral(":/resources/icons/alignright%1.png").arg(suffix)));
    m_border->setIcon(QIcon(
        QStringLiteral(":/resources/icons/borders%1.png").arg(suffix)));
}

void TextBoxFormatBar::updateSwatches()
{
    m_fontColor->setColor(m_currentFontColor);
    m_backgroundColor->setColor(m_currentBackgroundColor);
}

TextBoxObject::DefaultTextStyle TextBoxFormatBar::currentStyleFromControls() const
{
    TextBoxObject::DefaultTextStyle style;
    style.fontSize = m_fontSize ? m_fontSize->value() : TextBoxObject::DEFAULT_BASE_FONT_SIZE;
    style.fontFamily = m_fontFamily ? m_fontFamily->currentFont().family().trimmed() : QString();
    style.fontColor = m_currentFontColor;
    style.backgroundColor = m_currentBackgroundColor;
    style.backgroundOpacity = m_backgroundOpacity ? m_backgroundOpacity->value() : 160;
    style.showBorder = m_border ? m_border->isChecked() : true;
    return style;
}

void TextBoxFormatBar::onPresetClicked(int index)
{
    if (index < 0 || index >= TextBoxObject::kStylePresetCount)
        return;
    // Save the bar's current style into this slot and select it, but never
    // override the user's Auto/Fixed choice: the old "preset click -> Fixed"
    // rule made every slot click end in Fixed, so Auto could not stick.
    const TextBoxObject::DefaultTextStyle style = currentStyleFromControls();
    TextBoxObject::saveStylePreset(index, style);
    TextBoxObject::setActiveStylePresetIndex(index);
    if (TextBoxObject::textStyleMode() == TextBoxObject::TextStyleMode::Auto) {
        // Auto follows the last-used style; mirror the chosen preset there so
        // the click has a visible effect without switching modes.
        TextBoxObject::saveDefaultStyle(style);
    }
    updatePresetControls();
}

void TextBoxFormatBar::updatePresetControls()
{
    if (!m_styleModeGroup || !m_presetGroup)
        return;
    const bool fixed = TextBoxObject::textStyleMode()
        == TextBoxObject::TextStyleMode::Fixed;
    QSignalBlocker modeBlock(m_styleModeGroup);
    if (auto* button = m_styleModeGroup->button(fixed ? 1 : 0))
        button->setChecked(true);

    QSignalBlocker groupBlock(m_presetGroup);
    const int active = TextBoxObject::activeStylePresetIndex();
    if (auto* button = m_presetGroup->button(active))
        button->setChecked(true);
}

int TextBoxFormatBar::clampFontPopupWidth(int width)
{
    return qBound(kFontPopupWidthMin, width, kFontPopupWidthMax);
}

int TextBoxFormatBar::fontPopupWidthFromDrag(int startWidth, int deltaX)
{
    return clampFontPopupWidth(startWidth + deltaX);
}

int TextBoxFormatBar::loadFontPopupWidth()
{
    QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
    const int saved = settings.value(QLatin1String(kFontPopupWidthKey), 0).toInt();
    // 0 means "auto"; only clamp a real override so it cannot collapse or
    // span the screen.
    return saved > 0 ? clampFontPopupWidth(saved) : 0;
}

void TextBoxFormatBar::saveFontPopupWidth(int width)
{
    QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
    settings.setValue(QLatin1String(kFontPopupWidthKey),
                      width > 0 ? clampFontPopupWidth(width) : 0);
    settings.sync();
}

void TextBoxFormatBar::applyFontPopupWidth()
{
    if (!m_fontFamily || !m_fontFamily->view())
        return;
    QWidget* popup = m_fontFamily->view()->window();
    if (!popup || popup == this)
        return;

    int width = loadFontPopupWidth();
    if (width <= 0) {
        // Auto: fit the widest family name on this platform plus room for the
        // scroll bar and the resize grip.
        QFontMetrics metrics(m_fontFamily->font());
        int widest = 0;
        for (int i = 0; i < m_fontFamily->count(); ++i)
            widest = qMax(widest, metrics.horizontalAdvance(m_fontFamily->itemText(i)));
        width = clampFontPopupWidth(widest + 2 * fontPopupGripPx() + 24);
    }
    popup->setMinimumWidth(width);
    popup->resize(width, popup->height());
}
