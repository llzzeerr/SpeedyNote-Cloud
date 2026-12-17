#include "TimelineModel.h"
#include "../../core/NotebookLibrary.h"

#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QTime>

TimelineModel::TimelineModel(QObject* parent)
    : QAbstractListModel(parent)
    , m_lastKnownDate(QDate::currentDate())
{
    // Connect to library changes
    connect(NotebookLibrary::instance(), &NotebookLibrary::libraryChanged,
            this, &TimelineModel::reload);
    
    // Setup midnight timer for automatic date rollover refresh
    m_midnightTimer = new QTimer(this);
    m_midnightTimer->setSingleShot(true);
    connect(m_midnightTimer, &QTimer::timeout, this, [this]() {
        // Check if date actually changed (handles timezone/DST edge cases)
        QDate today = QDate::currentDate();
        if (today != m_lastKnownDate) {
            m_lastKnownDate = today;
            reload();  // Refresh sections and trigger repaint
        }
        // Schedule next midnight check
        scheduleMidnightRefresh();
    });
    
    // Initial load
    reload();
    
    // Schedule first midnight refresh
    scheduleMidnightRefresh();
}

int TimelineModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(m_items.size());
}

QVariant TimelineModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_items.size()) {
        return QVariant();
    }
    
    const DisplayItem& item = m_items[index.row()];
    
    switch (role) {
        case Qt::DisplayRole:
            if (item.isHeader) {
                // Folder paths read as a single level in the list itself; the
                // breadcrumb above shows where we are.
                const qsizetype slash = item.sectionName.lastIndexOf(QLatin1Char('/'));
                const QString leaf =
                    slash >= 0 ? item.sectionName.mid(slash + 1) : item.sectionName;
                if (item.depth > 0) {
                    return QString(item.depth * 3, QLatin1Char(' ')) + leaf;
                }
                return leaf;
            } else {
                return item.notebook.displayName();
            }

        case Qt::ToolTipRole:
            if (!item.isHeader) {
                return QFileInfo(item.notebook.bundlePath).fileName();
            }
            return QVariant();
            
        case IsSectionHeaderRole:
            return item.isHeader;

        case IsSectionCollapsedRole:
            return item.isHeader && m_collapsedSections.contains(item.sectionName);
            
        case SectionNameRole:
            return item.sectionName;

        case IsHoveredRowRole:
            return index.row() == m_hoveredRow;

        case SectionItemCountRole:
            return item.itemCount;
            
        case NotebookInfoRole:
            if (!item.isHeader) {
                return QVariant::fromValue(item.notebook);
            }
            return QVariant();
            
        case BundlePathRole:
            if (!item.isHeader) {
                return item.notebook.bundlePath;
            }
            return QString();
            
        case DisplayNameRole:
            if (!item.isHeader) {
                return item.notebook.displayName();
            }
            return QString();
            
        case ThumbnailPathRole:
            if (!item.isHeader) {
                return NotebookLibrary::instance()->thumbnailPathFor(item.notebook.bundlePath);
            }
            return QString();
            
        case LastModifiedRole:
            if (!item.isHeader) {
                return item.notebook.lastModified;
            }
            return QVariant();
            
        case LastAccessedRole:
            if (!item.isHeader) {
                return item.notebook.lastAccessed;
            }
            return QVariant();
            
        case IsPdfBasedRole:
            if (!item.isHeader) {
                return item.notebook.isPdfBased;
            }
            return false;
            
        case IsEdgelessRole:
            if (!item.isHeader) {
                return item.notebook.isEdgeless;
            }
            return false;
            
        case IsStarredRole:
            if (!item.isHeader) {
                return item.notebook.isStarred;
            }
            return false;
            
        // Batch select mode roles (L-007)
        case IsInSelectModeRole:
            return m_selectMode;
            
        case IsSelectedInBatchRole:
            if (!item.isHeader) {
                return m_selectedBundlePaths.contains(item.notebook.bundlePath);
            }
            return false;
    }
    
    return QVariant();
}

QHash<int, QByteArray> TimelineModel::roleNames() const
{
    QHash<int, QByteArray> roles = QAbstractListModel::roleNames();
    roles[NotebookInfoRole] = "notebookInfo";
    roles[BundlePathRole] = "bundlePath";
    roles[DisplayNameRole] = "displayName";
    roles[ThumbnailPathRole] = "thumbnailPath";
    roles[IsStarredRole] = "isStarred";
    roles[IsPdfBasedRole] = "isPdfBased";
    roles[IsEdgelessRole] = "isEdgeless";
    roles[LastModifiedRole] = "lastModified";
    
    // Batch select mode roles (L-007)
    roles[IsInSelectModeRole] = "isInSelectMode";
    roles[IsSelectedInBatchRole] = "isSelectedInBatch";
    
    roles[IsSectionHeaderRole] = "isSectionHeader";
    roles[IsSectionCollapsedRole] = "isSectionCollapsed";
    roles[SectionNameRole] = "sectionName";
    roles[LastAccessedRole] = "lastAccessed";
    roles[IsHoveredRowRole] = "isHoveredRow";
    roles[SectionItemCountRole] = "sectionItemCount";
    return roles;
}

void TimelineModel::setGrouping(Grouping grouping)
{
    if (m_grouping == grouping) {
        return;
    }
    m_grouping = grouping;
    reload();
}

void TimelineModel::setSortKey(SortKey key, bool descending)
{
    if (m_sortKey == key && m_sortDescending == descending) {
        return;
    }
    m_sortKey = key;
    m_sortDescending = descending;
    reload();
}

QString TimelineModel::typeSortKey(const NotebookInfo& notebook)
{
    if (notebook.isPdfBased) {
        return QStringLiteral("c-pdf");
    }
    if (notebook.isEdgeless) {
        return QStringLiteral("b-canvas");
    }
    return QStringLiteral("a-pages");
}

void TimelineModel::sortNotebooks(QList<NotebookInfo>& notebooks) const
{
    std::stable_sort(notebooks.begin(), notebooks.end(),
                     [this](const NotebookInfo& a, const NotebookInfo& b) {
        int compare = 0;
        switch (m_sortKey) {
        case SortKey::Name:
            compare = a.displayName().localeAwareCompare(b.displayName());
            break;
        case SortKey::Type:
            compare = typeSortKey(a).compare(typeSortKey(b));
            if (compare == 0) {
                compare = a.displayName().localeAwareCompare(b.displayName());
            }
            break;
        case SortKey::Date:
            compare = a.lastAccessed.msecsTo(b.lastAccessed) < 0 ? -1
                    : (a.lastAccessed == b.lastAccessed ? 0 : 1);
            break;
        }
        return m_sortDescending ? compare > 0 : compare < 0;
    });
}

void TimelineModel::setFolderFilter(const QString& folder)
{
    if (m_folderFilter == folder) {
        return;
    }
    m_folderFilter = folder;
    reload();
}

void TimelineModel::setSectionCollapsed(const QString& section, bool collapsed)
{
    if (section.isEmpty()) {
        return;
    }
    if (collapsed) {
        m_collapsedSections.insert(section);
    } else {
        m_collapsedSections.remove(section);
    }
    reload();
}

void TimelineModel::reload()
{
    beginResetModel();
    buildDisplayList();
    endResetModel();
    emit dataReloaded();
}

bool TimelineModel::refreshIfDateChanged()
{
    QDate today = QDate::currentDate();
    if (today != m_lastKnownDate) {
        m_lastKnownDate = today;
        reload();
        // Reschedule midnight timer since date changed
        scheduleMidnightRefresh();
        return true;
    }
    return false;
}

QString TimelineModel::sectionForDate(const QDateTime& date) const
{
    if (!date.isValid()) {
        return tr("Unknown");
    }
    
    const QDate today = QDate::currentDate();
    const QDate dateDay = date.date();
    
    // Today
    if (dateDay == today) {
        return tr("Today");
    }
    
    // Yesterday
    if (dateDay == today.addDays(-1)) {
        return tr("Yesterday");
    }
    
    // This Week (within last 7 days, but not today/yesterday)
    if (dateDay >= today.addDays(-7)) {
        return tr("This Week");
    }
    
    // This Month
    if (dateDay.year() == today.year() && dateDay.month() == today.month()) {
        return tr("This Month");
    }
    
    // Last Month
    QDate lastMonth = today.addMonths(-1);
    if (dateDay.year() == lastMonth.year() && dateDay.month() == lastMonth.month()) {
        return tr("Last Month");
    }
    
    // This Year - show month name
    if (dateDay.year() == today.year()) {
        return QLocale().monthName(dateDay.month());
    }
    
    // Previous years - show year (collapsible in UI)
    return QString::number(dateDay.year());
}

void TimelineModel::buildDisplayList()
{
    m_items.clear();
    
    // Track the date when sections were computed
    m_lastKnownDate = QDate::currentDate();

    // Folder grouping works at every level, so it goes first: inside a folder
    // the list shows that folder's notes plus its sub-folders.
    if (m_grouping == Grouping::Folder) {
        if (m_treeMode && m_folderFilter.isEmpty()) {
            buildFolderTree();
        } else {
            buildFolderList();
        }
        return;
    }

    if (!m_folderFilter.isEmpty()) {
        buildFilteredList();
        return;
    }
    
    QList<NotebookInfo> notebooks = NotebookLibrary::instance()->recentNotebooks();
    
    if (notebooks.isEmpty()) {
        return;
    }

    // Keep the time-based section order, but sort the notebooks inside each
    // section. That way choosing "Name" or "Type" behaves like a file manager
    // without destroying the Today/Yesterday grouping.
    QStringList sectionOrder;
    QHash<QString, QList<NotebookInfo>> grouped;
    for (const NotebookInfo& notebook : notebooks) {
        const QString section = sectionForDate(notebook.lastAccessed);
        if (!grouped.contains(section)) {
            sectionOrder.append(section);
        }
        grouped[section].append(notebook);
    }

    for (const QString& section : sectionOrder) {
        DisplayItem header;
        header.isHeader = true;
        header.sectionName = section;
        m_items.append(header);

        if (m_collapsedSections.contains(section)) {
            continue;
        }
        QList<NotebookInfo> sectionItems = grouped.value(section);
        sortNotebooks(sectionItems);
        for (const NotebookInfo& notebook : sectionItems) {
            DisplayItem item;
            item.isHeader = false;
            item.sectionName = section;
            item.notebook = notebook;
            m_items.append(item);
        }
    }
}

void TimelineModel::buildFilteredList()
{
    QList<NotebookInfo> notebooks = NotebookLibrary::instance()->recentNotebooks();
    sortNotebooks(notebooks);
    for (const NotebookInfo& notebook : notebooks) {
        if (notebook.starredFolder != m_folderFilter) {
            continue;
        }
        DisplayItem item;
        item.isHeader = false;
        item.sectionName = m_folderFilter;
        item.notebook = notebook;
        m_items.append(item);
    }
}

void TimelineModel::buildFolderList()
{
    NotebookLibrary* library = NotebookLibrary::instance();
    const QList<NotebookInfo> notebooks = library->recentNotebooks();
    // The library keeps the folder order, including folders that are still
    // empty, so a folder shows up as soon as it is created.
    const QStringList folders = library->starredFolders();

    // Folders are paths ("Math/Algebra"), so show one level at a time: at the
    // top the first segment, inside "Math" its direct children.
    const QString base = m_folderFilter;
    const QString prefix = base.isEmpty() ? QString() : base + QLatin1Char('/');

    QStringList children;
    for (const QString& folder : folders) {
        if (!prefix.isEmpty() && !folder.startsWith(prefix)) {
            continue;
        }
        const QString relative = folder.mid(prefix.size());
        if (relative.isEmpty()) {
            continue; // the folder we are standing in
        }
        const QString child = prefix + relative.section(QLatin1Char('/'), 0, 0);
        if (!children.contains(child)) {
            children.append(child);
        }
    }

    QHash<QString, QList<NotebookInfo>> members;
    QList<NotebookInfo> here;
    QList<NotebookInfo> unfiled;
    for (const NotebookInfo& notebook : notebooks) {
        const QString& folder = notebook.starredFolder;
        if (folder.isEmpty() || !folders.contains(folder)) {
            unfiled.append(notebook);
        } else if (folder == base) {
            here.append(notebook);
        } else if (children.contains(folder)) {
            members[folder].append(notebook);
        }
        // Notebooks in deeper folders belong to a level we are not showing.
    }

    auto appendSection = [this](const QString& title, const QList<NotebookInfo>& items) {
        DisplayItem header;
        header.isHeader = true;
        header.sectionName = title;
        header.itemCount = static_cast<int>(items.size());
        m_items.append(header);
        if (m_collapsedSections.contains(title)) {
            return;
        }
        QList<NotebookInfo> sortedItems = items;
        sortNotebooks(sortedItems);
        for (const NotebookInfo& notebook : sortedItems) {
            DisplayItem item;
            item.isHeader = false;
            item.sectionName = title;
            item.notebook = notebook;
            m_items.append(item);
        }
    };

    if (!base.isEmpty() && !here.isEmpty()) {
        appendSection(base, here);
    }
    for (const QString& child : children) {
        appendSection(child, members.value(child));
    }
    if (base.isEmpty() && !unfiled.isEmpty()) {
        appendSection(tr("Unfiled"), unfiled);
    }
}

void TimelineModel::setTreeMode(bool on)
{
    if (m_treeMode == on) {
        return;
    }
    m_treeMode = on;
    reload();
}

void TimelineModel::buildFolderTree()
{
    NotebookLibrary* library = NotebookLibrary::instance();
    const QStringList folders = library->starredFolders();
    QHash<QString, QList<NotebookInfo>> members;
    for (const NotebookInfo& notebook : library->recentNotebooks()) {
        if (folders.contains(notebook.starredFolder)) {
            members[notebook.starredFolder].append(notebook);
        }
    }

    // Path order is depth first ("A" < "A/B" < "AB"), which is exactly how the
    // tree should read, so no explicit recursion is needed.
    QStringList sorted = folders;
    std::sort(sorted.begin(), sorted.end());

    for (const QString& path : sorted) {
        bool insideCollapsed = false;
        for (qsizetype i = path.indexOf(QLatin1Char('/')); i > 0;
             i = path.indexOf(QLatin1Char('/'), i + 1)) {
            if (m_collapsedSections.contains(path.left(i))) {
                insideCollapsed = true;
                break;
            }
        }
        if (insideCollapsed) {
            continue;
        }

        DisplayItem header;
        header.isHeader = true;
        header.sectionName = path;
        header.depth = static_cast<int>(path.count(QLatin1Char('/')));
        const QList<NotebookInfo> items = members.value(path);
        header.itemCount = static_cast<int>(items.size());
        m_items.append(header);
        if (m_collapsedSections.contains(path)) {
            continue;
        }
        QList<NotebookInfo> sortedItems = items;
        sortNotebooks(sortedItems);
        for (const NotebookInfo& notebook : sortedItems) {
            DisplayItem item;
            item.isHeader = false;
            item.sectionName = path;
            item.notebook = notebook;
            m_items.append(item);
        }
    }
}

void TimelineModel::setHoveredRow(int row)
{
    if (row >= m_items.size()) {
        row = -1;
    }
    if (row == m_hoveredRow) {
        return;
    }
    const int previous = m_hoveredRow;
    m_hoveredRow = row;
    if (previous >= 0 && previous < m_items.size()) {
        emit dataChanged(index(previous), index(previous), {IsHoveredRowRole});
    }
    if (m_hoveredRow >= 0 && m_hoveredRow < m_items.size()) {
        emit dataChanged(index(m_hoveredRow), index(m_hoveredRow), {IsHoveredRowRole});
    }
}

void TimelineModel::scheduleMidnightRefresh()
{
    // Calculate milliseconds until midnight + 1 second (to ensure we're past midnight)
    QDateTime now = QDateTime::currentDateTime();
    QDateTime midnight = QDateTime(now.date().addDays(1), QTime(0, 0, 1));
    
    qint64 msUntilMidnight = now.msecsTo(midnight);
    
    // Sanity check: if calculation is negative or too large, use fallback
    if (msUntilMidnight <= 0 || msUntilMidnight > 24 * 60 * 60 * 1000 + 1000) {
        msUntilMidnight = 60 * 60 * 1000;  // Fallback: check in 1 hour
    }
    
    m_midnightTimer->start(static_cast<int>(msUntilMidnight));
}

// -----------------------------------------------------------------------------
// Batch Select Mode (L-007)
// -----------------------------------------------------------------------------

void TimelineModel::setSelectMode(bool selectMode)
{
    if (m_selectMode == selectMode) {
        return;
    }
    
    m_selectMode = selectMode;
    
    // Clear selection when exiting select mode
    if (!selectMode) {
        m_selectedBundlePaths.clear();
    }
    
    // Notify all items that select mode changed (affects visual appearance)
    if (!m_items.isEmpty()) {
        emit dataChanged(index(0), index(static_cast<int>(m_items.size()) - 1), 
                         {IsInSelectModeRole, IsSelectedInBatchRole});
    }
}

void TimelineModel::setSelectedBundlePaths(const QSet<QString>& selectedPaths)
{
    if (m_selectedBundlePaths == selectedPaths) {
        return;
    }
    
    m_selectedBundlePaths = selectedPaths;
    
    // Notify all items that selection changed
    if (!m_items.isEmpty()) {
        emit dataChanged(index(0), index(static_cast<int>(m_items.size()) - 1), 
                         {IsSelectedInBatchRole});
    }
}

bool TimelineModel::isSelected(const QString& bundlePath) const
{
    return m_selectedBundlePaths.contains(bundlePath);
}

