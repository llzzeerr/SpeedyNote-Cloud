#include "TimelineDelegate.h"
#include "TimelineModel.h"
#include "../ThemeColors.h"

#include <QPainter>
#include <QPainterPath>

TimelineDelegate::TimelineDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
}

void TimelineDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                             const QModelIndex& index) const
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    
    // This delegate only handles section headers
    // Notebook cards are handled by NotebookCardDelegate via CompositeTimelineDelegate
    bool isHeader = index.data(TimelineModel::IsSectionHeaderRole).toBool();
    
    if (isHeader) {
        QString title = index.data(Qt::DisplayRole).toString();
        const int count = index.data(TimelineModel::SectionItemCountRole).toInt();
        const bool collapsed =
            index.data(TimelineModel::IsSectionCollapsedRole).toBool();
        const QString section = index.data(TimelineModel::SectionNameRole).toString();
        paintSectionHeader(painter, option.rect, title, collapsed,
                           index.data(TimelineModel::IsHoveredRowRole).toBool(),
                           count, m_folderMode,
                           !section.isEmpty() && section != QObject::tr("Unfiled"));
    }
    // Non-header items should be dispatched to NotebookCardDelegate by the composite
    
    painter->restore();
}

QFont TimelineDelegate::headerFont(const QFont& base)
{
    QFont font = base;
    font.setPointSize(11);
    font.setBold(true);
    return font;
}

QRect TimelineDelegate::headerRowRect(const QRect& itemRect)
{
    return itemRect.adjusted(0, 3, 0, 3);
}

TimelineDelegate::HeaderButtons TimelineDelegate::headerButtons(
    const QRect& itemRect, bool showOptions, const QFont& font)
{
    const QRect rowRect = headerRowRect(itemRect);
    const QFontMetrics fm(headerFont(font));
    const int optionsWidth = showOptions ? 26 : 0;
    const int chevronWidth = fm.horizontalAdvance(QStringLiteral("\u25BC")) + 8;

    HeaderButtons buttons;
    buttons.chevron = QRect(rowRect.right() - 8 - optionsWidth - chevronWidth,
                            rowRect.top(), chevronWidth, rowRect.height());
    if (showOptions) {
        buttons.options = QRect(rowRect.right() - 34, rowRect.center().y() - 13,
                                26, 26);
    }
    return buttons;
}

TimelineDelegate::HeaderAction TimelineDelegate::headerActionAt(
    const QRect& itemRect, const QPoint& pos, bool folderMode, bool realFolder,
    const QFont& font)
{
    const bool showOptions = folderMode && realFolder;
    const HeaderButtons buttons = headerButtons(itemRect, showOptions, font);
    // If the row shows a 3-dot button, that tiny right-most zone is the only
    // place that opens the folder menu. The chevron immediately to its left
    // must always collapse/expand, in both grid and list mode.
    if (showOptions && buttons.options.contains(pos)) {
        return HeaderAction::ShowMenu;
    }
    if (buttons.chevron.contains(pos)) {
        return HeaderAction::ToggleCollapse;
    }
    if (folderMode && realFolder) {
        return HeaderAction::EnterFolder;
    }
    return HeaderAction::ToggleCollapse;
}

QSize TimelineDelegate::sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const
{
    Q_UNUSED(option)
    Q_UNUSED(index)
    
    // This delegate only provides sizeHint for section headers
    // The CompositeTimelineDelegate handles the full width calculation
    return QSize(100, HEADER_HEIGHT);
}

void TimelineDelegate::setDarkMode(bool dark)
{
    if (m_darkMode != dark) {
        m_darkMode = dark;
    }
}

void TimelineDelegate::paintSectionHeader(QPainter* painter, const QRect& rect,
                                          const QString& title, bool collapsed,
                                          bool hovered, int itemCount,
                                          bool folderMode, bool realFolder) const
{
    // Reads like a list row, not like a decorated line: [folder] name  count …
    // The old "bar + chevron + name" order put two glyphs before the text and
    // pushed the label around on every nesting change.
    const QColor surface = ThemeColors::itemBackground(m_darkMode);
    QColor fill = surface;
    fill.setAlpha(hovered ? 32 : (collapsed ? 22 : 16));

    const QFont font = headerFont(painter->font());
    const QRect rowRect = headerRowRect(rect);
    const bool showOptions = folderMode && realFolder;
    const HeaderButtons buttons = headerButtons(rect, showOptions, font);
    QPainterPath shape;
    shape.addRoundedRect(rowRect, 8, 8);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->fillPath(shape, fill);
    painter->restore();

    painter->setFont(font);

    int left = rowRect.left() + 12;
    const QString glyph = QStringLiteral("\U0001F4C1");
    const int glyphWidth = painter->fontMetrics().horizontalAdvance(glyph) + 8;
    painter->setPen(ThemeColors::textSecondary(m_darkMode));
    painter->drawText(QRect(left, rowRect.top(), glyphWidth, rowRect.height()),
                      Qt::AlignLeft | Qt::AlignVCenter, glyph);
    left += glyphWidth;

    // Chevron and options live on the right, where a file manager puts them.
    const int right = buttons.chevron.left();
    const QString chevron = collapsed ? QStringLiteral("\u25B6") : QStringLiteral("\u25BC");

    QString countText;
    int badgeWidth = 0;
    if (itemCount > 0) {
        countText = QString::number(itemCount);
        QFont badgeFont = font;
        badgeFont.setBold(false);
        badgeFont.setPointSize(9);
        badgeWidth = QFontMetrics(badgeFont).horizontalAdvance(countText) + 12;
    }

    QRect textRect(left, rowRect.top(), qMax(0, right - badgeWidth - 8 - left),
                   rowRect.height());
    painter->setPen(ThemeColors::textPrimary(m_darkMode));
    painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                      painter->fontMetrics().elidedText(title, Qt::ElideRight,
                                                        textRect.width()));

    if (!countText.isEmpty()) {
        QFont badgeFont = font;
        badgeFont.setBold(false);
        badgeFont.setPointSize(9);
        painter->setFont(badgeFont);
        QRect badge(textRect.right() + 8, rowRect.center().y() - 8, badgeWidth, 16);
        QColor badgeFill = ThemeColors::textSecondary(m_darkMode);
        badgeFill.setAlpha(30);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        QPainterPath badgeShape;
        badgeShape.addRoundedRect(badge, 8, 8);
        painter->fillPath(badgeShape, badgeFill);
        painter->setPen(ThemeColors::textSecondary(m_darkMode));
        painter->drawText(badge, Qt::AlignCenter, countText);
        painter->restore();
        painter->setFont(font);
    }

    painter->setPen(ThemeColors::textSecondary(m_darkMode));
    painter->drawText(buttons.chevron, Qt::AlignRight | Qt::AlignVCenter, chevron);

    if (showOptions) {
        if (hovered) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            QColor hoverFill = ThemeColors::textSecondary(m_darkMode);
            hoverFill.setAlpha(28);
            QPainterPath circle;
            circle.addEllipse(buttons.options);
            painter->fillPath(circle, hoverFill);
            painter->restore();
        }
        painter->setPen(ThemeColors::textSecondary(m_darkMode));
        painter->drawText(buttons.options, Qt::AlignCenter, QStringLiteral("\u22EF"));
    }
}
