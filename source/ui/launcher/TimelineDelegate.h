#ifndef TIMELINEDELEGATE_H
#define TIMELINEDELEGATE_H

#include <QStyledItemDelegate>

#include <QFont>
#include <QFontMetrics>
#include <QPoint>
#include <QRect>

/**
 * @brief Custom delegate for rendering Timeline section headers.
 * 
 * This delegate only handles section headers (Today, Yesterday, etc.)
 * with bold text and an underline. Notebook cards are rendered by
 * NotebookCardDelegate via the CompositeTimelineDelegate.
 * 
 * Section headers:
 * - Bold text with underline
 * - Full width (spans entire viewport in IconMode)
 * - Smaller height than cards
 * 
 * Phase P.3.3: Part of the new Launcher implementation.
 */
class TimelineDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    enum class HeaderAction {
        None,
        ToggleCollapse,
        EnterFolder,
        ShowMenu,
    };

    /// Shared geometry for a section header's affordances. The delegate paints
    /// from this and the view hit-tests from the same function, so a visible
    /// chevron can never be wired to a different action (the old bug: painted
    /// on the right, hit-tested as x <= 30).
    struct HeaderButtons {
        QRect chevron;
        QRect options;
    };

    explicit TimelineDelegate(QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

    QSize sizeHint(const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override;

    static QFont headerFont(const QFont& base);
    static QRect headerRowRect(const QRect& itemRect);
    static HeaderButtons headerButtons(const QRect& itemRect, bool showOptions,
                                       const QFont& font);
    static HeaderAction headerActionAt(const QRect& itemRect, const QPoint& pos,
                                       bool folderMode, bool realFolder,
                                       const QFont& font);

    /**
     * @brief Set dark mode for theming.
     * @param dark True for dark theme colors.
     */
    void setDarkMode(bool dark);
    /// Folder mode headers get a "..." affordance for rename/delete.
    void setFolderMode(bool folderMode) { m_folderMode = folderMode; }
    
    /**
     * @brief Check if dark mode is enabled.
     */
    bool isDarkMode() const { return m_darkMode; }

private:
    /**
     * @brief Paint a section header item.
     */
    void paintSectionHeader(QPainter* painter, const QRect& rect,
                            const QString& title, bool collapsed, bool hovered,
                            int itemCount, bool folderMode, bool realFolder) const;
    
    bool m_darkMode = false;
    bool m_folderMode = false;
    
    // Layout constants
    static constexpr int HEADER_HEIGHT = 44;
    static constexpr int HEADER_PADDING = 8;
};

#endif // TIMELINEDELEGATE_H
