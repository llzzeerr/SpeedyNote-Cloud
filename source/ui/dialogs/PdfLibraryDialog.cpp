#include "PdfLibraryDialog.h"

#include "../../core/NotebookLibrary.h"
#include "../../sync/WebDavSyncManager.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString humanSize(qint64 bytes)
{
    if (bytes >= 1024LL * 1024 * 1024) {
        return QStringLiteral("%1 GB").arg(bytes / (1024.0 * 1024 * 1024), 0, 'f', 2);
    }
    if (bytes >= 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024), 0, 'f', 1);
    }
    if (bytes >= 1024) {
        return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 0);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

}  // namespace

PdfLibraryDialog::PdfLibraryDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("PDF Library"));
    setMinimumSize(640, 420);

    auto* layout = new QVBoxLayout(this);

    m_summary = new QLabel(tr("Reading the server…"), this);
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(4);
    m_table->setHorizontalHeaderLabels({tr("File"), tr("Size"), tr("Used by"), tr("Changed")});
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(m_table, 1);

    auto* buttons = new QDialogButtonBox(this);
    m_refreshButton = buttons->addButton(tr("Refresh"), QDialogButtonBox::ActionRole);
    m_deleteButton = buttons->addButton(tr("Move to server trash"), QDialogButtonBox::ActionRole);
    m_deleteButton->setEnabled(false);
    QPushButton* close = buttons->addButton(QDialogButtonBox::Close);
    layout->addWidget(buttons);

    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_refreshButton, &QPushButton::clicked, this, &PdfLibraryDialog::refresh);
    connect(m_deleteButton, &QPushButton::clicked, this,
            &PdfLibraryDialog::moveSelectedToTrash);
    connect(m_table, &QTableWidget::itemChanged, this, [this]() {
        m_deleteButton->setEnabled(!m_busy && checkedCount() > 0);
    });

    auto* manager = Sync::WebDavSyncManager::instance();
    if (!manager->isConfigured() || !manager->isEnabled()) {
        m_summary->setText(tr("WebDAV is not configured, so the server library cannot be "
                              "listed."));
        m_refreshButton->setEnabled(false);
        return;
    }

    m_client = new Sync::WebDavClient(this);
    m_client->setConfig(manager->clientConfig());
    refresh();
}

int PdfLibraryDialog::checkedCount() const
{
    int count = 0;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QTableWidgetItem* check = m_table->item(row, 0);
        if (check && check->checkState() == Qt::Checked) {
            ++count;
        }
    }
    return count;
}

void PdfLibraryDialog::setBusy(bool busy)
{
    m_busy = busy;
    m_refreshButton->setEnabled(!busy && m_client != nullptr);
    m_deleteButton->setEnabled(!busy && checkedCount() > 0);
    m_table->setEnabled(!busy);
}

void PdfLibraryDialog::refresh()
{
    if (!m_client) {
        return;
    }
    setBusy(true);
    m_summary->setText(tr("Reading the server…"));
    m_references = Sync::countPdfReferences(NotebookLibrary::instance()->recentNotebooks());
    m_client->list(QStringLiteral("pdfs"), false,
                   [this](bool ok, const QVector<Sync::WebDavEntry>& entries,
                          const QString& error, int) {
        if (!ok) {
            // An empty or missing folder is normal for a fresh server.
            if (error.contains(QStringLiteral("404"))) {
                applyListing({});
                return;
            }
            m_summary->setText(tr("Could not list pdfs/ on the server: %1").arg(error));
            setBusy(false);
            return;
        }
        applyListing(entries);
    });
}

void PdfLibraryDialog::applyListing(const QVector<Sync::WebDavEntry>& entries)
{
    QVector<Sync::WebDavEntry> files;
    for (const Sync::WebDavEntry& entry : entries) {
        if (!entry.isDir && entry.relPath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
            files.append(entry);
        }
    }

    m_table->blockSignals(true);
    m_table->setRowCount(0);
    int orphans = 0;
    qint64 orphanBytes = 0;
    for (const Sync::WebDavEntry& entry : files) {
        const QString name = QFileInfo(entry.relPath).fileName();
        const Sync::PdfReference ref = m_references.value(name);
        const bool used = ref.count > 0;
        if (!used) {
            ++orphans;
            orphanBytes += entry.size;
        }

        const int row = m_table->rowCount();
        m_table->insertRow(row);

        auto* fileItem = new QTableWidgetItem(name);
        if (!used) {
            // Only unused PDFs may be selected: deleting a shared one would
            // break the notebooks that still point at it.
            fileItem->setFlags(fileItem->flags() | Qt::ItemIsUserCheckable);
            fileItem->setCheckState(Qt::Unchecked);
        } else {
            fileItem->setToolTip(ref.notebooks.join(QStringLiteral("\n")));
        }
        m_table->setItem(row, 0, fileItem);
        m_table->setItem(row, 1, new QTableWidgetItem(humanSize(entry.size)));
        m_table->setItem(row, 2,
                         new QTableWidgetItem(used
                                                  ? tr("%1 notebook(s)").arg(ref.count)
                                                  : tr("Not used")));
        m_table->setItem(row, 3,
                         new QTableWidgetItem(
                             entry.mtimeMs > 0
                                 ? QDateTime::fromMSecsSinceEpoch(entry.mtimeMs)
                                       .toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                                 : QString()));
    }
    m_table->blockSignals(false);

    m_summary->setText(
        files.isEmpty()
            ? tr("The server has no PDFs yet.")
            : tr("%1 PDF(s) on the server, %2 not used by any notebook (%3). Tick the "
                 "unused ones and move them to the server trash to free space.")
                  .arg(files.size())
                  .arg(orphans)
                  .arg(humanSize(orphanBytes)));
    setBusy(false);
}

void PdfLibraryDialog::moveSelectedToTrash()
{
    if (!m_client) {
        return;
    }
    QStringList selected;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        QTableWidgetItem* check = m_table->item(row, 0);
        if (check && check->checkState() == Qt::Checked) {
            selected.append(check->text());
        }
    }
    if (selected.isEmpty()) {
        return;
    }

    setBusy(true);
    m_summary->setText(tr("Moving %1 PDF(s) to the server trash…").arg(selected.size()));

    auto index = std::make_shared<int>(0);
    auto failed = std::make_shared<int>(0);
    auto next = std::make_shared<std::function<void()>>();
    *next = [this, selected, index, failed, next]() {
        if (*index >= selected.size()) {
            refresh();
            if (*failed > 0) {
                m_summary->setText(tr("%1 PDF(s) could not be moved; see the sync log.")
                                       .arg(*failed));
            }
            return;
        }
        const QString name = selected.at((*index)++);
        const QString parked = QStringLiteral("trash/pdfs/")
            + QString::number(QDateTime::currentMSecsSinceEpoch())
            + QLatin1Char('_') + name;
        m_client->makeCollection(QStringLiteral("trash/pdfs"),
                                 [this, name, parked, failed, next](bool, const QString&, int) {
            // Never fall back to DELETE: a failed move must leave the file in
            // place so the user can retry.
            m_client->moveFile(QStringLiteral("pdfs/") + name, parked,
                               [this, failed, next](bool ok, const QString& error, int) {
                if (!ok) {
                    ++(*failed);
                    qWarning() << "PdfLibraryDialog: could not trash a PDF:" << error;
                }
                (*next)();
            });
        });
    };
    (*next)();
}
