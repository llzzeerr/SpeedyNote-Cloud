#include "SyncPlanner.h"

#include <QSet>

namespace Sync {

namespace {

bool localTreeChanged(const LocalNotebookSnapshot& local,
                      const NotebookSyncState& baseline)
{
    if (local.files.size() != baseline.files.size()) {
        return true;
    }
    for (auto it = local.files.constBegin(); it != local.files.constEnd(); ++it) {
        auto base = baseline.files.constFind(it.key());
        if (base == baseline.files.constEnd() || base.value().local != it.value()) {
            return true;
        }
    }
    return false;
}

bool remoteTreeChanged(const RemoteNotebookSnapshot& remote,
                       const NotebookSyncState& baseline)
{
    if (remote.files.size() != baseline.files.size()) {
        return true;
    }
    for (auto it = remote.files.constBegin(); it != remote.files.constEnd(); ++it) {
        auto base = baseline.files.constFind(it.key());
        if (base == baseline.files.constEnd()
            || !base.value().remote.sameVersionAs(it.value())) {
            return true;
        }
    }
    return false;
}

QVector<FileAction> diffFiles(const LocalNotebookSnapshot& local,
                              const RemoteNotebookSnapshot& remote,
                              const NotebookSyncState& baseline,
                              bool* hasConflict)
{
    QVector<FileAction> actions;
    *hasConflict = false;

    QSet<QString> paths;
    for (auto it = local.files.constBegin(); it != local.files.constEnd(); ++it) {
        paths.insert(it.key());
    }
    for (auto it = remote.files.constBegin(); it != remote.files.constEnd(); ++it) {
        paths.insert(it.key());
    }
    for (auto it = baseline.files.constBegin(); it != baseline.files.constEnd(); ++it) {
        paths.insert(it.key());
    }

    QStringList sorted = paths.values();
    sorted.sort();

    for (const QString& relPath : sorted) {
        auto lit = local.files.constFind(relPath);
        auto rit = remote.files.constFind(relPath);
        auto bit = baseline.files.constFind(relPath);

        const bool hasLocal = lit != local.files.constEnd();
        const bool hasRemote = rit != remote.files.constEnd();
        const bool hasBase = bit != baseline.files.constEnd();

        FileAction action;
        action.relPath = relPath;

        if (hasLocal && hasRemote) {
            if (!hasBase) {
                action.type = FileActionType::Conflict;
            } else {
                const bool localChanged = bit.value().local != lit.value();
                const bool remoteChanged =
                    !bit.value().remote.sameVersionAs(rit.value());
                if (localChanged && remoteChanged) {
                    action.type = FileActionType::Conflict;
                } else if (localChanged) {
                    action.type = FileActionType::Upload;
                } else if (remoteChanged) {
                    action.type = FileActionType::Download;
                }
            }
        } else if (hasLocal && !hasRemote) {
            // The file disappeared remotely. If the local copy is unchanged
            // too, the deletion came from the server and propagates.
            if (!hasBase) {
                action.type = FileActionType::Upload;
            } else if (bit.value().local != lit.value()) {
                action.type = FileActionType::Conflict;
            } else {
                action.type = FileActionType::DeleteLocal;
            }
        } else if (!hasLocal && hasRemote) {
            // The file disappeared locally; propagate that deletion remotely
            // unless the server also edited its copy.
            if (!hasBase) {
                action.type = FileActionType::Download;
            } else if (!bit.value().remote.sameVersionAs(rit.value())) {
                action.type = FileActionType::Conflict;
            } else {
                action.type = FileActionType::DeleteRemote;
            }
        }

        if (action.type == FileActionType::Conflict) {
            *hasConflict = true;
        }
        if (action.type != FileActionType::None) {
            actions.append(action);
        }
    }

    return actions;
}

NotebookPlan makePlan(const LocalNotebookSnapshot* local,
                      const RemoteNotebookSnapshot* remote,
                      const QString& documentId)
{
    NotebookPlan plan;
    plan.documentId = documentId;
    plan.remoteDir = QStringLiteral("notes/") + documentId;
    if (local) {
        plan.localPath = local->bundlePath;
        plan.notebookName = local->name;
        plan.localMtimeMs = local->latestMtimeMs();
    }
    if (remote) {
        plan.remoteMtimeMs = remote->latestMtimeMs();
    }
    return plan;
}

}  // namespace

QVector<NotebookPlan> SyncPlanner::buildPlan(
    const QMap<QString, LocalNotebookSnapshot>& local,
    const QMap<QString, RemoteNotebookSnapshot>& remote,
    const SyncState& state)
{
    QVector<NotebookPlan> plans;

    QSet<QString> ids;
    for (auto it = local.constBegin(); it != local.constEnd(); ++it) {
        ids.insert(it.key());
    }
    for (auto it = remote.constBegin(); it != remote.constEnd(); ++it) {
        ids.insert(it.key());
    }
    for (auto it = state.notebooks.constBegin(); it != state.notebooks.constEnd(); ++it) {
        ids.insert(it.key());
    }

    QStringList sortedIds = ids.values();
    sortedIds.sort();

    for (const QString& documentId : sortedIds) {
        const LocalNotebookSnapshot* localSnap = nullptr;
        const RemoteNotebookSnapshot* remoteSnap = nullptr;
        const NotebookSyncState* baseline = nullptr;

        auto lit = local.constFind(documentId);
        if (lit != local.constEnd()) {
            localSnap = &lit.value();
        }
        auto rit = remote.constFind(documentId);
        if (rit != remote.constEnd()) {
            remoteSnap = &rit.value();
        }
        auto bit = state.notebooks.constFind(documentId);
        if (bit != state.notebooks.constEnd()) {
            baseline = &bit.value();
        }

        if (!localSnap && !remoteSnap) {
            // Both sides gone: the engine drops the stale baseline.
            continue;
        }

        NotebookPlan plan = makePlan(localSnap, remoteSnap, documentId);
        plan.localNewer = plan.localMtimeMs > plan.remoteMtimeMs;

        if (!localSnap) {
            if (!baseline) {
                plan.action = NotebookAction::DownloadNew;
            } else if (!remoteTreeChanged(*remoteSnap, *baseline)) {
                plan.action = NotebookAction::DeleteRemote;
            } else {
                plan.action = NotebookAction::Conflict;
                plan.reason = ConflictReason::LocalDeletedRemoteChanged;
            }
            plans.append(plan);
            continue;
        }

        if (!remoteSnap) {
            if (!baseline) {
                plan.action = NotebookAction::UploadNew;
            } else if (!localTreeChanged(*localSnap, *baseline)) {
                plan.action = NotebookAction::DeleteLocal;
            } else {
                plan.action = NotebookAction::Conflict;
                plan.reason = ConflictReason::RemoteDeletedLocalChanged;
            }
            plans.append(plan);
            continue;
        }

        if (!baseline) {
            plan.action = NotebookAction::Conflict;
            plan.reason = ConflictReason::NoBaseline;
            plans.append(plan);
            continue;
        }

        bool hasConflict = false;
        plan.files = diffFiles(*localSnap, *remoteSnap, *baseline, &hasConflict);
        if (hasConflict) {
            plan.action = NotebookAction::Conflict;
            plan.reason = ConflictReason::BothChanged;
        } else if (!plan.files.isEmpty()) {
            plan.action = NotebookAction::Update;
        } else {
            plan.action = NotebookAction::UpToDate;
        }
        plans.append(plan);
    }

    return plans;
}

QVector<SyncConflict> SyncPlanner::conflictsFromPlan(const QVector<NotebookPlan>& plans)
{
    QVector<SyncConflict> conflicts;
    for (const NotebookPlan& plan : plans) {
        if (plan.action != NotebookAction::Conflict) {
            continue;
        }
        SyncConflict conflict;
        conflict.documentId = plan.documentId;
        conflict.notebookName = plan.notebookName;
        conflict.reason = plan.reason;
        conflict.localNewer = plan.localNewer;
        conflict.localMtimeMs = plan.localMtimeMs;
        conflict.remoteMtimeMs = plan.remoteMtimeMs;
        conflicts.append(conflict);
    }
    return conflicts;
}

QString SyncPlanner::describe(const SyncConflict& conflict)
{
    return conflictReasonText(conflict.reason);
}

}  // namespace Sync
