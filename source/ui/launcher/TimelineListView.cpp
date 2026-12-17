#include "TimelineListView.h"
#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QMimeData>
#include <QPainter>
#include <QMouseEvent>
#include "KineticScrollHelper.h"
#include "TimelineModel.h"
#include "NotebookCardDelegate.h"

TimelineListView::TimelineListView(QWidget* parent)
    : KineticListView(parent)
{
    // Configure view for mixed content (section headers + notebook cards grid)
    // Use IconMode for grid layout of notebook cards.
    // Section headers return a wide sizeHint so they span their own row.
    setViewMode(QListView::IconMode);
    setFlow(QListView::LeftToRight);
    setWrapping(true);
    setResizeMode(QListView::Adjust);
    setSpacing(12);  // Match GRID_SPACING
    setUniformItemSizes(false);  // Different sizes for headers vs cards
    
    // Visual settings
    setSelectionMode(QAbstractItemView::SingleSelection);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFrameShape(QFrame::NoFrame);
    
    // Disable Qt's native selection highlight - delegate handles selection drawing
    // This prevents rectangular selection from showing around rounded cards
    setStyleSheet("QListView::item:selected { background: transparent; }"
                  "QListView::item:selected:active { background: transparent; }");
    
    // Enable mouse tracking for hover effects
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    // Folder moves are drag and drop; the view class decides what a drop
    // target is, but it must announce that it accepts drops.
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
}

void TimelineListView::setTimelineModel(TimelineModel* model)
{
    m_timelineModel = model;
    setModel(model);
}

// -----------------------------------------------------------------------------
// Batch Select Mode (L-007)
// -----------------------------------------------------------------------------

void TimelineListView::enterSelectMode(const QString& firstSelection)
{
    if (m_selectMode) {
        return;  // Already in select mode
    }
    
    m_selectMode = true;
    m_selectedBundlePaths.clear();
    
    // Add the first selection
    if (!firstSelection.isEmpty()) {
        m_selectedBundlePaths.insert(firstSelection);
    }
    
    // Sync with model for delegate painting
    if (m_timelineModel) {
        m_timelineModel->setSelectMode(true);
        m_timelineModel->setSelectedBundlePaths(m_selectedBundlePaths);
    }
    
    emit selectModeChanged(true);
    emit batchSelectionChanged(static_cast<int>(m_selectedBundlePaths.size()));
}

void TimelineListView::exitSelectMode()
{
    if (!m_selectMode) {
        return;  // Not in select mode
    }
    
    m_selectMode = false;
    m_selectedBundlePaths.clear();
    
    // Sync with model for delegate painting
    if (m_timelineModel) {
        m_timelineModel->setSelectMode(false);
    }
    
    emit selectModeChanged(false);
    emit batchSelectionChanged(0);
}

void TimelineListView::toggleSelection(const QString& bundlePath)
{
    if (!m_selectMode || bundlePath.isEmpty()) {
        return;
    }
    
    if (m_selectedBundlePaths.contains(bundlePath)) {
        m_selectedBundlePaths.remove(bundlePath);
    } else {
        m_selectedBundlePaths.insert(bundlePath);
    }
    
    // Sync with model for delegate painting
    if (m_timelineModel) {
        m_timelineModel->setSelectedBundlePaths(m_selectedBundlePaths);
    }
    
    emit batchSelectionChanged(static_cast<int>(m_selectedBundlePaths.size()));
}

void TimelineListView::selectAll()
{
    if (!m_selectMode || !m_timelineModel) {
        return;
    }
    
    // Iterate through all items and select notebook cards (not section headers)
    int rowCount = m_timelineModel->rowCount();
    for (int i = 0; i < rowCount; ++i) {
        QModelIndex index = m_timelineModel->index(i, 0);
        if (!isSectionHeader(index)) {
            QString bundlePath = bundlePathForIndex(index);
            if (!bundlePath.isEmpty()) {
                m_selectedBundlePaths.insert(bundlePath);
            }
        }
    }
    
    // Sync with model for delegate painting
    m_timelineModel->setSelectedBundlePaths(m_selectedBundlePaths);
    
    emit batchSelectionChanged(static_cast<int>(m_selectedBundlePaths.size()));
}

void TimelineListView::deselectAll()
{
    if (!m_selectMode) {
        return;
    }
    
    m_selectedBundlePaths.clear();
    
    // Sync with model for delegate painting
    if (m_timelineModel) {
        m_timelineModel->setSelectedBundlePaths(m_selectedBundlePaths);
    }
    
    emit batchSelectionChanged(0);
}

QStringList TimelineListView::selectedBundlePaths() const
{
    return QStringList(m_selectedBundlePaths.begin(), m_selectedBundlePaths.end());
}

bool TimelineListView::isSelected(const QString& bundlePath) const
{
    return m_selectedBundlePaths.contains(bundlePath);
}

// -----------------------------------------------------------------------------
// Private Helpers
// -----------------------------------------------------------------------------

bool TimelineListView::isSectionHeader(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return false;
    }
    return index.data(TimelineModel::IsSectionHeaderRole).toBool();
}

QString TimelineListView::bundlePathForIndex(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return QString();
    }
    return index.data(TimelineModel::BundlePathRole).toString();
}

bool TimelineListView::isOnMenuButton(const QModelIndex& index, const QPoint& pos) const
{
    if (!index.isValid() || isSectionHeader(index) || m_rowMode) {
        return false;  // Only thumbnail cards have a 3-dot menu button
    }
    
    // In IconMode, visualRect returns the correct card rect
    QRect itemRect = visualRect(index);
    QRect menuRect = NotebookCardDelegate::menuButtonRect(itemRect);
    
    // Add some padding for easier clicking
    constexpr int HIT_PADDING = 8;
    menuRect.adjust(-HIT_PADDING, -HIT_PADDING, HIT_PADDING, HIT_PADDING);
    
    return menuRect.contains(pos);
}

// -----------------------------------------------------------------------------
// Event Handlers
// -----------------------------------------------------------------------------

void TimelineListView::handleItemTap(const QModelIndex& index, const QPoint& pos)
{
    if (!index.isValid()) return;
    
    // Section headers: the caller decides between collapsing and entering a
    // folder, which needs the tap position (chevron vs. rest of the row).
    if (isSectionHeader(index)) {
        emit headerTapped(index, pos);
        return;
    }
    
    // Notebook card
    QString bundlePath = bundlePathForIndex(index);
    if (!bundlePath.isEmpty()) {
        if (m_selectMode) {
            // In select mode: tap toggles selection
            toggleSelection(bundlePath);
        } else {
            // Normal mode: check if tap was on menu button
            if (isOnMenuButton(index, pos)) {
                QPoint globalPos = viewport()->mapToGlobal(pos);
                emit menuRequested(index, globalPos);
            } else {
                emit clicked(index);
            }
        }
    }
}

namespace {
constexpr auto kNotebookMime = "application/x-speedynote-notebook";
constexpr auto kFolderMime = "application/x-speedynote-folder";
}

void TimelineListView::mousePressEvent(QMouseEvent* event)
{
    m_dragStartPos = event->pos();
    KineticListView::mousePressEvent(event);
}

int TimelineListView::folderRowAt(const QPoint& pos, QString* folderPath) const
{
    const QModelIndex index = indexAt(pos);
    if (!index.isValid() || !isSectionHeader(index)) {
        return -1;
    }
    if (folderPath) {
        *folderPath = index.data(TimelineModel::SectionNameRole).toString();
    }
    return index.row();
}

void TimelineListView::updateDropTarget(const QPoint& pos, bool draggingFolder,
                                        const QString& draggedPath)
{
    QString folder;
    const int row = folderRowAt(pos, &folder);
    m_dropRow = row;
    m_dropFolder = folder;
    m_dropAllowed = row >= 0;
    // A folder cannot be dropped into itself or into its own subtree.
    if (m_dropAllowed && draggingFolder && !draggedPath.isEmpty()
        && (folder == draggedPath || folder.startsWith(draggedPath + QLatin1Char('/')))) {
        m_dropAllowed = false;
    }
    viewport()->setCursor(m_dropAllowed ? Qt::PointingHandCursor : Qt::ArrowCursor);
    viewport()->update();
}

void TimelineListView::dragEnterEvent(QDragEnterEvent* event)
{
    if (!event->mimeData()->hasFormat(kNotebookMime)
        && !event->mimeData()->hasFormat(kFolderMime)) {
        event->ignore();
        return;
    }
    const bool draggingFolder = event->mimeData()->hasFormat(kFolderMime);
    const QString dragged = QString::fromUtf8(
        event->mimeData()->data(draggingFolder ? kFolderMime : kNotebookMime));
    updateDropTarget(event->position().toPoint(), draggingFolder, dragged);
    event->setDropAction(Qt::MoveAction);
    m_dropAllowed ? event->accept() : event->ignore();
}

void TimelineListView::dragMoveEvent(QDragMoveEvent* event)
{
    const bool draggingFolder = event->mimeData()->hasFormat(kFolderMime);
    const QString dragged = QString::fromUtf8(
        event->mimeData()->data(draggingFolder ? kFolderMime : kNotebookMime));
    updateDropTarget(event->position().toPoint(), draggingFolder, dragged);
    event->setDropAction(Qt::MoveAction);
    m_dropAllowed ? event->accept() : event->ignore();
}

void TimelineListView::dragLeaveEvent(QDragLeaveEvent* event)
{
    m_dropRow = -1;
    m_dropAllowed = false;
    viewport()->update();
    KineticListView::dragLeaveEvent(event);
}

void TimelineListView::dropEvent(QDropEvent* event)
{
    const bool draggingFolder = event->mimeData()->hasFormat(kFolderMime);
    const QString dragged = QString::fromUtf8(
        event->mimeData()->data(draggingFolder ? kFolderMime : kNotebookMime));
    updateDropTarget(event->position().toPoint(), draggingFolder, dragged);
    const QString target = m_dropFolder;
    const bool allowed = m_dropAllowed;
    m_dropRow = -1;
    m_dropAllowed = false;
    viewport()->update();

    if (!allowed) {
        event->ignore();
        return;
    }
    if (draggingFolder) {
        emit folderDropped(dragged, target);
    } else {
        emit notebookDropped(dragged, target);
    }
    event->setDropAction(Qt::MoveAction);
    event->accept();
}

void TimelineListView::paintDropIndicator()
{
    if (m_dropRow < 0 || !model()) {
        return;
    }
    const QModelIndex index = model()->index(m_dropRow, 0);
    if (!index.isValid()) {
        return;
    }
    const QRect rect = visualRect(index).adjusted(2, 2, -2, -2);
    if (rect.isEmpty()) {
        return;
    }
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(m_dropAllowed ? QColor(0x1a, 0x73, 0xe8) : QColor(0xd0, 0x40, 0x40),
                        2, m_dropAllowed ? Qt::DashLine : Qt::DotLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(rect, 8, 8);
}

bool TimelineListView::viewportEvent(QEvent* event)
{
    // Drops and drag moves are delivered to the viewport, not to the view, so
    // the handlers below would never run (and dropping did nothing) without
    // forwarding them here. The drop outline is painted in the same pass as
    // the items.
    switch (event->type()) {
    case QEvent::DragEnter:
        dragEnterEvent(static_cast<QDragEnterEvent*>(event));
        return true;
    case QEvent::DragMove:
        dragMoveEvent(static_cast<QDragMoveEvent*>(event));
        return true;
    case QEvent::DragLeave:
        dragLeaveEvent(static_cast<QDragLeaveEvent*>(event));
        return true;
    case QEvent::Drop:
        dropEvent(static_cast<QDropEvent*>(event));
        return true;
    case QEvent::Paint: {
        const bool handled = KineticListView::viewportEvent(event);
        paintDropIndicator();
        return handled;
    }
    default:
        break;
    }
    return KineticListView::viewportEvent(event);
}

void TimelineListView::mouseMoveEvent(QMouseEvent* event)
{
    KineticListView::mouseMoveEvent(event);
    if (!m_timelineModel) {
        return;
    }

    // Drag to move: folders onto folders, cards onto folders. Touch keeps
    // scrolling, so this only arms for a real mouse.
    if ((event->buttons() & Qt::LeftButton) && !KineticScrollHelper::isTouchInput(event)
        && (event->pos() - m_dragStartPos).manhattanLength()
               > QApplication::startDragDistance()) {
        const QModelIndex pressed = indexAt(m_dragStartPos);
        if (pressed.isValid()) {
            const bool folder = isSectionHeader(pressed);
            const QString payload =
                folder ? pressed.data(TimelineModel::SectionNameRole).toString()
                       : bundlePathForIndex(pressed);
            if (!payload.isEmpty()) {
                auto* drag = new QDrag(this);
                auto* mime = new QMimeData();
                mime->setData(folder ? kFolderMime : kNotebookMime, payload.toUtf8());
                drag->setMimeData(mime);
                const QRect rowRect = visualRect(pressed);
                QPixmap preview = viewport()->grab(rowRect);
                if (!preview.isNull()) {
                    drag->setPixmap(preview.scaled(preview.width() / 2, preview.height() / 2,
                                                   Qt::KeepAspectRatio,
                                                   Qt::SmoothTransformation));
                }
                drag->exec(Qt::MoveAction);
                return;
            }
        }
    }

    // Only a real mouse gets a hover highlight: a finger tap would otherwise
    // leave a row looking selected until something else is touched.
    const QModelIndex index =
        KineticScrollHelper::isTouchInput(event) ? QModelIndex() : indexAt(event->pos());
    const int row = index.isValid() ? index.row() : -1;
    if (row != m_hoveredRow) {
        m_hoveredRow = row;
        m_timelineModel->setHoveredRow(row);
        viewport()->setCursor(index.isValid() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }
}

void TimelineListView::leaveEvent(QEvent* event)
{
    KineticListView::leaveEvent(event);
    if (m_timelineModel && m_hoveredRow != -1) {
        m_hoveredRow = -1;
        m_timelineModel->setHoveredRow(-1);
    }
}

void TimelineListView::handleRightClick(const QModelIndex& index, const QPoint& globalPos)
{
    if (!index.isValid()) {
        return;
    }
    if (isSectionHeader(index)) {
        // Folder headers need Rename/Delete; the Launcher decides whether the
        // header actually names a folder.
        emit headerMenuRequested(index, globalPos);
        return;
    }
    
    // In select mode, right-click does nothing (3-dot menu is hidden)
    if (m_selectMode) {
        return;
    }
    
    emit menuRequested(index, globalPos);
}

void TimelineListView::handleLongPress(const QModelIndex& index, const QPoint& globalPos)
{
    if (!index.isValid()) {
        return;
    }
    if (isSectionHeader(index)) {
        emit headerMenuRequested(index, globalPos);
        return;
    }
    
    QString bundlePath = bundlePathForIndex(index);
    if (!bundlePath.isEmpty()) {
        if (m_selectMode) {
            // Already in select mode: long-press toggles selection
            toggleSelection(bundlePath);
        } else {
            // Not in select mode: emit signal to enter select mode
            emit longPressed(index, globalPos);
        }
    }
}

