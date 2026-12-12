#include "SyncUiController.h"

#include "SyncConflictDialog.h"
#include "../../sync/WebDavSyncManager.h"

#include <QApplication>
#include <QMessageBox>
#include <QProgressDialog>
#include <QWidget>

using namespace Sync;

SyncUiController::SyncUiController(QObject* parent)
    : QObject(parent)
{
    auto* manager = WebDavSyncManager::instance();
    connect(manager, &WebDavSyncManager::syncStarted, this, &SyncUiController::onSyncStarted);
    connect(manager, &WebDavSyncManager::syncProgress, this, &SyncUiController::onProgress);
    connect(manager, &WebDavSyncManager::syncFinished, this, &SyncUiController::onFinished);
    manager->setConflictHandler(
        [this](const QVector<SyncConflict>& conflicts) { return askConflicts(conflicts); });
}

QWidget* SyncUiController::bestParentWidget() const
{
    if (m_progress) {
        return m_progress;
    }
    if (QWidget* active = QApplication::activeWindow()) {
        return active;
    }
    const QWidgetList windows = QApplication::topLevelWidgets();
    for (QWidget* widget : windows) {
        if (widget->isVisible()) {
            return widget;
        }
    }
    return nullptr;
}

void SyncUiController::showProgressDialog()
{
    if (m_progress) {
        return;
    }
    m_progress = new QProgressDialog(tr("Syncing with WebDAV..."), tr("Cancel"), 0, 0,
                                     bestParentWidget());
    m_progress->setWindowTitle(tr("WebDAV Sync"));
    m_progress->setWindowModality(Qt::NonModal);
    m_progress->setMinimumDuration(0);
    m_progress->setAutoClose(false);
    m_progress->setAutoReset(false);
    connect(m_progress, &QProgressDialog::canceled, this,
            []() { WebDavSyncManager::instance()->cancel(); });
    m_progress->show();
}

void SyncUiController::closeProgressDialog()
{
    if (!m_progress) {
        return;
    }
    m_progress->close();
    m_progress->deleteLater();
    m_progress = nullptr;
}

void SyncUiController::onSyncStarted(Sync::Trigger trigger)
{
    m_trigger = trigger;
    if (trigger == Trigger::Manual) {
        showProgressDialog();
    }
}

void SyncUiController::onProgress(const Sync::SyncProgress& progress)
{
    if (!m_progress) {
        return;
    }
    if (progress.total > 0) {
        m_progress->setMaximum(progress.total);
        m_progress->setValue(progress.current);
    }
    QString text = tr("Syncing with WebDAV...");
    if (!progress.detail.isEmpty()) {
        text = progress.detail;
    }
    m_progress->setLabelText(text);
}

void SyncUiController::onFinished(const Sync::SyncSummary& summary)
{
    closeProgressDialog();

    if (summary.cancelled) {
        if (summary.trigger == Trigger::Manual) {
            QMessageBox::information(bestParentWidget(), tr("WebDAV Sync"),
                                     tr("Sync cancelled."));
        }
        return;
    }

    if (!summary.error.isEmpty()) {
        QMessageBox::warning(bestParentWidget(), tr("WebDAV Sync"),
                             tr("Sync failed:\n%1").arg(summary.error));
        return;
    }

    if (summary.trigger != Trigger::Manual) {
        return;
    }

    QString message = tr("Sync complete.");
    if (summary.uploaded > 0 || summary.downloaded > 0 || summary.conflictsResolved > 0
        || summary.pdfsUploaded > 0 || summary.pdfsDownloaded > 0) {
        message += tr("\n\nUploaded files: %1\nDownloaded files: %2\n"
                      "Conflicts resolved: %3\nPDFs uploaded: %4\nPDFs downloaded: %5")
                       .arg(summary.uploaded)
                       .arg(summary.downloaded)
                       .arg(summary.conflictsResolved)
                       .arg(summary.pdfsUploaded)
                       .arg(summary.pdfsDownloaded);
    }
    if (!summary.warnings.isEmpty()) {
        message += tr("\n\nWarnings:");
        const int shown = qMin<int>(5, static_cast<int>(summary.warnings.size()));
        for (int i = 0; i < shown; ++i) {
            message += QStringLiteral("\n- ") + summary.warnings.at(i);
        }
        if (summary.warnings.size() > shown) {
            message += tr("\n... and %1 more").arg(summary.warnings.size() - shown);
        }
    }
    QMessageBox::information(bestParentWidget(), tr("WebDAV Sync"), message);
}

QVector<Sync::ConflictResolution> SyncUiController::askConflicts(
    const QVector<Sync::SyncConflict>& conflicts)
{
    SyncConflictDialog dialog(conflicts, bestParentWidget());
    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }
    return dialog.resolutions();
}
