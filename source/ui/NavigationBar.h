#ifndef NAVIGATIONBAR_H
#define NAVIGATIONBAR_H

#include <QWidget>
#include <QColor>
#include <QPushButton>
#include "ToolbarButtons.h"

/**
 * NavigationBar - Top bar for global/app-wide actions.
 * 
 * Layout:
 * ┌──────────────────────────────────────────────────────────────────────────┐
 * │ [←][📁][💾][+]          document_name.snb          [⛶][📤][📝][⋮]      │
 * └──────────────────────────────────────────────────────────────────────────┘
 *   Left side              Center (clickable)           Right side
 * 
 * Left: Launcher, Left Sidebar Toggle, Save, Add
 * Center: Filename (click to toggle tab bar)
 * Right: Fullscreen, Share, Right Sidebar Toggle, Menu
 */
class NavigationBar : public QWidget {
    Q_OBJECT

public:
    explicit NavigationBar(QWidget *parent = nullptr);
    
    /**
     * Set the displayed filename.
     * Long names are elided with "..." in the middle.
     */
    void setFilename(const QString &filename);

    /// Unsave marker. The tab bar is hidden while only one notebook is open, so
    /// this is the only always-visible place to see it.
    void setModified(bool modified);
    
    /**
     * Update theme colors.
     * @param darkMode True for dark theme icons
     * @param accentColor Background color for the navigation bar
     */
    void updateTheme(bool darkMode, const QColor &accentColor);
    
    /**
     * Set left sidebar toggle state (for external sync).
     */
    void setLeftSidebarChecked(bool checked);
    
    /**
     * Set right sidebar toggle state (for external sync).
     */
    void setRightSidebarChecked(bool checked);
    
    /**
     * Set fullscreen toggle state (for external sync).
     */
    void setFullscreenChecked(bool checked);
    
    /**
     * Get the add button widget for positioning menus.
     * Phase P.4.3: Used to position the "New" dropdown menu.
     */
    QWidget* addButton() const { return m_addButton; }

signals:
    // Left side
    void launcherClicked();
    void leftSidebarToggled(bool checked);
    void saveClicked();
    void addClicked();  // Stubbed - will show menu in future
    
    // Center
    void filenameClicked();  // Toggle tab container visibility
    
    // Right side
    void fullscreenToggled(bool checked);
    void shareClicked();  // Opens the combined PDF/package export dialog
    void rightSidebarToggled(bool checked);  // Markdown notes
    void menuRequested();

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void setupUi();
    void connectSignals();
    /// Re-elide against the width the layout actually gives the button.
    void updateFilenameDisplay();
    /// Space left for the name once every other control is placed.
    int filenameSpace() const;
    
    // Left buttons
    ActionButton *m_launcherButton;
    ToggleButton *m_leftSidebarButton;
    ActionButton *m_saveButton;
    ActionButton *m_addButton;
    
    // Center
    QPushButton *m_filenameButton;
    QString m_fullFilename;  // Store full name for tooltip
    bool m_modified = false;  // Draws the unsaved marker next to the name
    
    // Right buttons
    ToggleButton *m_fullscreenButton;
    ActionButton *m_shareButton;
    ToggleButton *m_rightSidebarButton;
    ActionButton *m_menuButton;
    
    // State
    bool m_darkMode = false;
    QColor m_accentColor = QColor(0x31, 0x68, 0x82);  // #316882 default
};

#endif // NAVIGATIONBAR_H

