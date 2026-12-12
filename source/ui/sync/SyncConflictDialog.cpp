#include "SyncConflictDialog.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

using namespace Sync;

namespace {

QString formatTime(qint64 msecs)
{
    if (msecs <= 0) {
        return QStringLiteral("-");
    }
    return QDateTime::fromMSecsSinceEpoch(msecs).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

}  // namespace

SyncConflictDialog::SyncConflictDialog(const QVector<Sync::SyncConflict>& conflicts,
                                       QWidget* parent)
    : QDialog(parent)
    , m_conflicts(conflicts)
{
    setWindowTitle(tr("WebDAV Sync Conflicts"));
    resize(760, 380);

    auto* layout = new QVBoxLayout(this);

    auto* intro = new QLabel(
        tr("The following notebooks changed both on this device and on the server. "
           "Choose which version to keep."),
        this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    m_table = new QTableWidget(conflicts.size(), 5, this);
    m_table->setHorizontalHeaderLabels(
        {tr("Notebook"), tr("Reason"), tr("Local version"), tr("Server version"),
         tr("Keep")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);

    for (int row = 0; row < conflicts.size(); ++row) {
        const SyncConflict& conflict = conflicts.at(row);

        auto* nameItem = new QTableWidgetItem(
            conflict.notebookName.isEmpty() ? conflict.documentId : conflict.notebookName);
        nameItem->setToolTip(conflict.documentId);
        m_table->setItem(row, 0, nameItem);
        m_table->setItem(row, 1,
                         new QTableWidgetItem(conflictReasonText(conflict.reason)));
        m_table->setItem(row, 2, new QTableWidgetItem(formatTime(conflict.localMtimeMs)));
        m_table->setItem(row, 3, new QTableWidgetItem(formatTime(conflict.remoteMtimeMs)));

        auto* combo = new QComboBox(m_table);
        combo->addItem(tr("Keep local"), static_cast<int>(ConflictChoice::KeepLocal));
        combo->addItem(tr("Keep server"), static_cast<int>(ConflictChoice::KeepRemote));
        if (conflict.reason != ConflictReason::LocalDeletedRemoteChanged
            && conflict.reason != ConflictReason::RemoteDeletedLocalChanged) {
            // Deletion conflicts have only one surviving side, so "keep both"
            // has no meaning there.
            combo->addItem(tr("Keep both"), static_cast<int>(ConflictChoice::KeepBoth));
        }
        const int preferred = conflict.localNewer
                                  ? static_cast<int>(ConflictChoice::KeepLocal)
                                  : static_cast<int>(ConflictChoice::KeepRemote);
        const int preferredIndex = combo->findData(preferred);
        combo->setCurrentIndex(preferredIndex >= 0 ? preferredIndex : 0);
        m_table->setCellWidget(row, 4, combo);
    }

    layout->addWidget(m_table, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    auto* newerButton = new QPushButton(tr("Select newer versions"), this);
    auto* syncButton = new QPushButton(tr("Continue sync"), this);
    syncButton->setDefault(true);
    buttons->addButton(newerButton, QDialogButtonBox::ActionRole);
    buttons->addButton(syncButton, QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);

    connect(newerButton, &QPushButton::clicked, this,
            &SyncConflictDialog::selectNewerVersions);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SyncConflictDialog::selectNewerVersions()
{
    for (int row = 0; row < m_conflicts.size(); ++row) {
        auto* combo = qobject_cast<QComboBox*>(m_table->cellWidget(row, 4));
        if (!combo) {
            continue;
        }
        const SyncConflict& conflict = m_conflicts.at(row);
        const int target = conflict.localNewer
                               ? static_cast<int>(ConflictChoice::KeepLocal)
                               : static_cast<int>(ConflictChoice::KeepRemote);
        const int index = combo->findData(target);
        if (index >= 0) {
            combo->setCurrentIndex(index);
        }
    }
}

QVector<Sync::ConflictResolution> SyncConflictDialog::resolutions() const
{
    QVector<ConflictResolution> result;
    for (int row = 0; row < m_conflicts.size(); ++row) {
        auto* combo = qobject_cast<QComboBox*>(m_table->cellWidget(row, 4));
        if (!combo) {
            continue;
        }
        ConflictResolution resolution;
        resolution.documentId = m_conflicts.at(row).documentId;
        resolution.choice = static_cast<ConflictChoice>(combo->currentData().toInt());
        result.append(resolution);
    }
    return result;
}
