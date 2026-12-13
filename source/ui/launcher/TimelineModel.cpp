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
                return item.sectionName;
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

    if (!m_folderFilter.isEmpty()) {
        buildFilteredList();
        return;
    }

    if (m_grouping == Grouping::Folder) {
        buildFolderList();
        return;
    }
    
    QList<NotebookInfo> notebooks = NotebookLibrary::instance()->recentNotebooks();
    
    if (notebooks.isEmpty()) {
        return;
    }
    
    QString currentSection;
    
    for (const NotebookInfo& notebook : notebooks) {
        // Determine section based on lastAccessed
        QString section = sectionForDate(notebook.lastAccessed);
        
        // Insert section header if this is a new section
        if (section != currentSection) {
            DisplayItem header;
            header.isHeader = true;
            header.sectionName = section;
            m_items.append(header);
            currentSection = section;
        }

        if (m_collapsedSections.contains(section)) {
            continue;
        }
        
        // Add notebook item
        DisplayItem item;
        item.isHeader = false;
        item.sectionName = section;
        item.notebook = notebook;
        m_items.append(item);
    }
}

void TimelineModel::buildFilteredList()
{
    for (const NotebookInfo& notebook
         : NotebookLibrary::instance()->recentNotebooks()) {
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

    QHash<QString, QList<NotebookInfo>> byFolder;
    QList<NotebookInfo> unfiled;
    for (const NotebookInfo& notebook : notebooks) {
        if (!notebook.starredFolder.isEmpty()
            && folders.contains(notebook.starredFolder)) {
            byFolder[notebook.starredFolder].append(notebook);
        } else {
            unfiled.append(notebook);
        }
    }

    auto appendSection = [this](const QString& title, const QList<NotebookInfo>& members) {
        DisplayItem header;
        header.isHeader = true;
        header.sectionName = title;
        m_items.append(header);
        if (m_collapsedSections.contains(title)) {
            return;
        }
        for (const NotebookInfo& notebook : members) {
            DisplayItem item;
            item.isHeader = false;
            item.sectionName = title;
            item.notebook = notebook;
            m_items.append(item);
        }
    };

    for (const QString& folder : folders) {
        appendSection(folder, byFolder.value(folder));
    }
    if (!unfiled.isEmpty()) {
        appendSection(tr("Unfiled"), unfiled);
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

