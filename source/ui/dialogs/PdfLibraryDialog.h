#pragma once

#include <QDialog>
#include <QHash>
#include <QVector>

#include "../../sync/PdfLibrary.h"
#include "../../sync/WebDavClient.h"

class QLabel;
class QPushButton;
class QTableWidget;

/**
 * @brief Lists the PDFs stored under pdfs/ on the WebDAV server.
 *
 * PDFs are shared between notebooks, so deleting one is only offered when no
 * local notebook references it. Deleting moves the file to trash/pdfs/ on the
 * server, where the normal 30-day / 20-entry pruning applies, so a mistake is
 * recoverable.
 */
class PdfLibraryDialog : public QDialog
{
    Q_OBJECT

public:
    explicit PdfLibraryDialog(QWidget* parent = nullptr);

private:
    void refresh();
    void applyListing(const QVector<Sync::WebDavEntry>& entries);
    void moveSelectedToTrash();
    void setBusy(bool busy);
    int checkedCount() const;

    Sync::WebDavClient* m_client = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_summary = nullptr;
    QPushButton* m_refreshButton = nullptr;
    QPushButton* m_deleteButton = nullptr;
    QHash<QString, Sync::PdfReference> m_references;
    bool m_busy = false;
};
