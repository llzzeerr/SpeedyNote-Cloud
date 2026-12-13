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
        paintSectionHeader(painter, option.rect, title, collapsed,
                           index.data(TimelineModel::IsHoveredRowRole).toBool(),
                           count);
    }
    // Non-header items should be dispatched to NotebookCardDelegate by the composite
    
    painter->restore();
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
                                          bool hovered, int itemCount) const
{
    // Same visual language as a notebook card: rounded surface, steady padding,
    // a container marker on the left. Without this a folder row reads like a
    // stray line of text next to the cards.
    const QColor surface = ThemeColors::itemBackground(m_darkMode);
    QColor fill = surface;
    fill.setAlpha(hovered ? 32 : (collapsed ? 22 : 16));

    const QRect rowRect = rect.adjusted(0, 3, 0, 3);
    QPainterPath shape;
    shape.addRoundedRect(rowRect, 8, 8);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->fillPath(shape, fill);

    const QRect accent(rowRect.left() + 1, rowRect.top() + 8, 4, rowRect.height() - 16);
    QPainterPath accentShape;
    accentShape.addRoundedRect(accent, 2, 2);
    QColor accentColor = ThemeColors::selectionBorder(m_darkMode);
    accentColor.setAlpha(150);
    painter->fillPath(accentShape, accentColor);
    painter->restore();

    QFont font = painter->font();
    font.setPointSize(11);
    font.setBold(true);
    painter->setFont(font);

    const int left = rowRect.left() + 14;
    // A folder has to look like a folder: the chevron alone reads as "a
    // collapsible text section", not as a container you can open.
    const QString glyph = QStringLiteral("\U0001F4C1");
    const int glyphWidth = painter->fontMetrics().horizontalAdvance(glyph) + 6;
    painter->setPen(ThemeColors::textSecondary(m_darkMode));
    painter->drawText(QRect(left, rowRect.top(), glyphWidth, rowRect.height()),
                      Qt::AlignLeft | Qt::AlignVCenter, glyph);

    const QString chevron = collapsed ? QStringLiteral("\u25B6") : QStringLiteral("\u25BC");
    const int chevronWidth = painter->fontMetrics().horizontalAdvance(chevron) + 8;
    const int chevronLeft = left + glyphWidth;
    painter->drawText(QRect(chevronLeft, rowRect.top(), chevronWidth, rowRect.height()),
                      Qt::AlignLeft | Qt::AlignVCenter, chevron);

    // The count sits in its own badge instead of inside the title text.
    int rightReserve = 40;  // the options button
    QString countText;
    if (itemCount > 0) {
        countText = QString::number(itemCount);
        rightReserve += painter->fontMetrics().horizontalAdvance(countText) + 22;
    }

    QRect textRect(chevronLeft + chevronWidth, rowRect.top(),
                   rowRect.width() - glyphWidth - chevronWidth - 12 - rightReserve,
                   rowRect.height());
    painter->setPen(ThemeColors::textPrimary(m_darkMode));
    const QString elided =
        painter->fontMetrics().elidedText(title, Qt::ElideRight, textRect.width());
    painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);

    if (!countText.isEmpty()) {
        QFont badgeFont = font;
        badgeFont.setBold(false);
        badgeFont.setPointSize(9);
        painter->setFont(badgeFont);
        const int badgeWidth = painter->fontMetrics().horizontalAdvance(countText) + 12;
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

    if (m_folderMode) {
        QRect optionsRect(rowRect.right() - 36, rowRect.center().y() - 14, 28, 28);
        if (hovered) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            QColor hoverFill = ThemeColors::textSecondary(m_darkMode);
            hoverFill.setAlpha(28);
            QPainterPath circle;
            circle.addEllipse(optionsRect);
            painter->fillPath(circle, hoverFill);
            painter->restore();
        }
        painter->setPen(ThemeColors::textSecondary(m_darkMode));
        painter->drawText(optionsRect, Qt::AlignCenter, QStringLiteral("\u22EF"));
    }
}
