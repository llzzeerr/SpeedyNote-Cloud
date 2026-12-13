#pragma once

// ============================================================================
// PdfLibrary - who uses the PDFs stored under pdfs/ on the server?
// ============================================================================
// PDFs are content addressed (pdfs/<sha256 prefix>_<name>.pdf) and can be
// shared by several notebooks, so a PDF is only safe to delete when nothing
// references it. This computes that reference count from the sync manifests of
// the notebooks the library knows about.
// ============================================================================

#include "SyncTypes.h"
#include "../core/NotebookLibrary.h"

#include <QHash>
#include <QStringList>

namespace Sync {

struct PdfReference {
    int count = 0;
    QStringList notebooks;  ///< Display names, for the UI tooltip
};

/// remoteName -> references, for every PDF named in a local notebook's manifest.
inline QHash<QString, PdfReference> countPdfReferences(
    const QList<NotebookInfo>& notebooks)
{
    QHash<QString, PdfReference> refs;
    for (const NotebookInfo& info : notebooks) {
        const NotebookSyncManifest manifest = NotebookSyncManifest::load(info.bundlePath);
        for (auto it = manifest.pdfs.constBegin(); it != manifest.pdfs.constEnd(); ++it) {
            const QString& remoteName = it.value().remoteName;
            if (remoteName.isEmpty()) {
                continue;
            }
            PdfReference& ref = refs[remoteName];
            ref.count += 1;
            ref.notebooks.append(info.displayName());
        }
    }
    return refs;
}

}  // namespace Sync
