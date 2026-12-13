#include "NavigationBar.h"
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QLayout>
#include <QPalette>
#include <QResizeEvent>
#include <QDebug>

NavigationBar::NavigationBar(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
    connectSignals();
    // Note: Don't call updateTheme() here - MainWindow::loadThemeSettings() 
    // will call it after loading user preferences to avoid double initialization
}

void NavigationBar::setupUi()
{
    // Fixed height for navigation bar
    setFixedHeight(44);
    
    auto *mainLayout = new QHBoxLayout(this);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(4);
    
    // === Left side buttons ===
    m_launcherButton = new ActionButton(this);
    m_launcherButton->setThemedIcon("left_arrow");  // Back to launcher/recent
    m_launcherButton->setToolTip(tr("Back to Launcher"));
    mainLayout->addWidget(m_launcherButton);
    
    m_leftSidebarButton = new ToggleButton(this);
    m_leftSidebarButton->setThemedIcon("leftsidebar");
    m_leftSidebarButton->setToolTip(tr("Toggle Left Sidebar"));
    mainLayout->addWidget(m_leftSidebarButton);
    
    m_saveButton = new ActionButton(this);
    m_saveButton->setThemedIcon("save");
    m_saveButton->setToolTip(tr("Save (Ctrl+S)"));
    mainLayout->addWidget(m_saveButton);
    
    m_addButton = new ActionButton(this);
    m_addButton->setThemedIcon("addtab");
    m_addButton->setToolTip(tr("New Document"));
    mainLayout->addWidget(m_addButton);
    
    // === Center - Filename (with stretch on both sides) ===
    mainLayout->addStretch(1);
    
    m_filenameButton = new QPushButton(this);
    m_filenameButton->setText(tr("Untitled"));
    m_filenameButton->setFlat(true);
    m_filenameButton->setCursor(Qt::PointingHandCursor);
    m_filenameButton->setToolTip(tr("Click to toggle tab bar"));
    // Style will be set in updateTheme()
    mainLayout->addWidget(m_filenameButton);
    
    mainLayout->addStretch(1);
    
    // === Right side buttons ===
    m_fullscreenButton = new ToggleButton(this);
    m_fullscreenButton->setThemedIcon("fullscreen");
    m_fullscreenButton->setToolTip(tr("Toggle Fullscreen"));
    mainLayout->addWidget(m_fullscreenButton);
    
    m_shareButton = new ActionButton(this);
    m_shareButton->setThemedIcon("export");
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    m_shareButton->setToolTip(tr("Share Notebook"));
#else
    m_shareButton->setToolTip(tr("Export Notebook"));
#endif
    mainLayout->addWidget(m_shareButton);
    
    m_rightSidebarButton = new ToggleButton(this);
    m_rightSidebarButton->setThemedIcon("rightsidebar");
    m_rightSidebarButton->setToolTip(tr("Toggle Markdown Notes"));
    mainLayout->addWidget(m_rightSidebarButton);
    
    m_menuButton = new ActionButton(this);
    m_menuButton->setThemedIcon("menu");
    m_menuButton->setToolTip(tr("Menu"));
    mainLayout->addWidget(m_menuButton);
}

void NavigationBar::connectSignals()
{
    // Left side
    connect(m_launcherButton, &QPushButton::clicked, 
            this, &NavigationBar::launcherClicked);
    connect(m_leftSidebarButton, &QPushButton::toggled,
            this, &NavigationBar::leftSidebarToggled);
    connect(m_saveButton, &QPushButton::clicked,
            this, &NavigationBar::saveClicked);
    connect(m_addButton, &QPushButton::clicked,
            this, &NavigationBar::addClicked);
    
    // Center
    connect(m_filenameButton, &QPushButton::clicked,
            this, &NavigationBar::filenameClicked);
    
    // Right side
    connect(m_fullscreenButton, &QPushButton::toggled,
            this, &NavigationBar::fullscreenToggled);
    connect(m_shareButton, &QPushButton::clicked,
            this, &NavigationBar::shareClicked);
    connect(m_rightSidebarButton, &QPushButton::toggled,
            this, &NavigationBar::rightSidebarToggled);
    connect(m_menuButton, &QPushButton::clicked,
            this, &NavigationBar::menuRequested);
}

void NavigationBar::setFilename(const QString &filename)
{
    m_fullFilename = filename;
    updateFilenameDisplay();
}

void NavigationBar::setModified(bool modified)
{
    if (m_modified == modified) {
        return;
    }
    m_modified = modified;
    updateFilenameDisplay();
}

int NavigationBar::filenameSpace() const
{
    // The name shares the bar with eight icon buttons and two stretch items.
    // Measuring the siblings (not the label itself) keeps this stable: the
    // result never depends on the text currently displayed.
    int siblings = 0;
    if (const auto* layout = qobject_cast<const QBoxLayout*>(this->layout())) {
        for (int i = 0; i < layout->count(); ++i) {
            const QWidget* widget = layout->itemAt(i)->widget();
            if (widget && widget != m_filenameButton) {
                siblings += widget->width();
            }
        }
        siblings += layout->spacing() * qMax(0, layout->count() - 1);
        const QMargins margins = layout->contentsMargins();
        siblings += margins.left() + margins.right();
    }
    // Button padding plus a little air so the text never touches the icon row.
    return qMax(60, width() - siblings - 24);
}

void NavigationBar::updateFilenameDisplay()
{
    if (!m_filenameButton) {
        return;
    }
    const int space = filenameSpace();
    QFontMetrics fm(m_filenameButton->font());
    m_filenameButton->setMaximumWidth(space);
    const QString marked = m_modified ? m_fullFilename + QStringLiteral(" *")
                                      : m_fullFilename;
    const QString displayName =
        fm.horizontalAdvance(marked) <= space
            ? marked
            : fm.elidedText(marked, Qt::ElideMiddle, space);

    // Updating the text inside a resize can re-trigger layout work; only touch
    // it when the elided form actually changed.
    if (m_filenameButton->text() != displayName) {
        m_filenameButton->setText(displayName);
    }
    const QString tooltipName =
        m_modified ? m_fullFilename + tr(" (unsaved)") : m_fullFilename;
    m_filenameButton->setToolTip(
        displayName == marked
            ? tr("Click to toggle tab bar")
            : tooltipName + "\n" + tr("Click to toggle tab bar"));
}

void NavigationBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateFilenameDisplay();
}

void NavigationBar::updateTheme(bool darkMode, const QColor &accentColor)
{
    m_darkMode = darkMode;
    m_accentColor = accentColor;
    
    // Clear any existing stylesheet that might interfere with palette
    setStyleSheet(QString());
    
    // Apply background color using palette ONLY (most reliable for custom widgets)
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, accentColor);
    setPalette(pal);
    
    // Apply button stylesheets (hover effects, sizing, etc.)
    ButtonStyles::applyToWidget(this, darkMode);
    
    // Update all button icons for theme
    m_launcherButton->setDarkMode(darkMode);
    m_leftSidebarButton->setDarkMode(darkMode);
    m_saveButton->setDarkMode(darkMode);
    m_addButton->setDarkMode(darkMode);
    m_fullscreenButton->setDarkMode(darkMode);
    m_shareButton->setDarkMode(darkMode);
    m_rightSidebarButton->setDarkMode(darkMode);
    m_menuButton->setDarkMode(darkMode);
    
    // Style filename button to match theme
    QString textColor = darkMode ? "#ffffff" : "#000000";
    m_filenameButton->setStyleSheet(QString(
        "QPushButton { "
        "   color: %1; "
        "   background: transparent; "
        "   border: none; "
        "   padding: 4px 12px; "
        "   font-weight: normal; "
        "   font-size: 18px; "
        "} "
        "QPushButton:hover { "
        "   background: rgba(%2, 30); "
        "}"
    ).arg(textColor)
     .arg(darkMode ? "255, 255, 255" : "0, 0, 0"));
}

void NavigationBar::setLeftSidebarChecked(bool checked)
{
    const QSignalBlocker blocker(m_leftSidebarButton);
    m_leftSidebarButton->setChecked(checked);
}

void NavigationBar::setRightSidebarChecked(bool checked)
{
    const QSignalBlocker blocker(m_rightSidebarButton);
    m_rightSidebarButton->setChecked(checked);
}

void NavigationBar::setFullscreenChecked(bool checked)
{
    const QSignalBlocker blocker(m_fullscreenButton);
    m_fullscreenButton->setChecked(checked);
}

