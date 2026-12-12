#pragma once

// ============================================================================
// SyncPlannerTests - Unit tests for the three-way sync decision rules
// ============================================================================

#include "SyncPlanner.h"

#include <QDebug>
#include <QMap>
#include <QString>
#include <QVector>

namespace SyncPlannerTests {

using namespace Sync;

inline bool check(bool condition, const QString& what)
{
    if (!condition) {
        qWarning() << "FAIL:" << what;
    }
    return condition;
}

inline LocalNotebookSnapshot makeLocal(
    const QString& id,
    const QMap<QString, QPair<qint64, qint64>>& files)
{
    LocalNotebookSnapshot snapshot;
    snapshot.documentId = id;
    snapshot.bundlePath = QStringLiteral("/tmp/") + id + QStringLiteral(".snb");
    snapshot.name = QStringLiteral("Notebook ") + id;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        LocalFileInfo info;
        info.mtimeMs = it.value().first;
        info.size = it.value().second;
        snapshot.files.insert(it.key(), info);
    }
    return snapshot;
}

inline RemoteNotebookSnapshot makeRemote(
    const QString& id,
    const QMap<QString, QPair<qint64, qint64>>& files,
    const QString& etagPrefix = QStringLiteral("etag-"))
{
    RemoteNotebookSnapshot snapshot;
    snapshot.documentId = id;
    snapshot.remoteDir = QStringLiteral("notes/") + id;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        RemoteFileInfo info;
        info.mtimeMs = it.value().first;
        info.size = it.value().second;
        info.etag = etagPrefix + it.key() + '-'
            + QString::number(it.value().first) + '-'
            + QString::number(it.value().second);
        snapshot.files.insert(it.key(), info);
    }
    return snapshot;
}

inline NotebookSyncState makeBaseline(
    const QString& id,
    const QMap<QString, QPair<qint64, qint64>>& files)
{
    NotebookSyncState state;
    state.documentId = id;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        SyncedFile synced;
        synced.local.mtimeMs = it.value().first;
        synced.local.size = it.value().second;
        synced.remote.mtimeMs = it.value().first;
        synced.remote.size = it.value().second;
        synced.remote.etag = QStringLiteral("etag-") + it.key() + '-'
            + QString::number(it.value().first) + '-'
            + QString::number(it.value().second);
        state.files.insert(it.key(), synced);
    }
    return state;
}

inline const NotebookPlan* findPlan(const QVector<NotebookPlan>& plans, const QString& id)
{
    for (const NotebookPlan& plan : plans) {
        if (plan.documentId == id) {
            return &plan;
        }
    }
    return nullptr;
}

inline bool hasFileAction(const NotebookPlan& plan, const QString& path, FileActionType type)
{
    for (const FileAction& action : plan.files) {
        if (action.relPath == path) {
            return action.type == type;
        }
    }
    return false;
}

inline bool testNewNotebooks()
{
    qDebug() << "=== Test: new notebooks ===";
    const QString localId = QStringLiteral("11111111-1111-1111-1111-111111111111");
    const QString remoteId = QStringLiteral("22222222-2222-2222-2222-222222222222");

    QMap<QString, LocalNotebookSnapshot> local;
    local.insert(localId, makeLocal(localId, {{QStringLiteral("document.json"), {100, 10}}}));
    QMap<QString, RemoteNotebookSnapshot> remote;
    remote.insert(remoteId, makeRemote(remoteId, {{QStringLiteral("document.json"), {200, 20}}}));

    const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, SyncState());
    const NotebookPlan* localPlan = findPlan(plans, localId);
    const NotebookPlan* remotePlan = findPlan(plans, remoteId);

    bool ok = true;
    ok &= check(localPlan && localPlan->action == NotebookAction::UploadNew,
                QStringLiteral("local-only notebook uploads"));
    ok &= check(remotePlan && remotePlan->action == NotebookAction::DownloadNew,
                QStringLiteral("remote-only notebook downloads"));
    return ok;
}

inline bool testUnchangedNotebook()
{
    qDebug() << "=== Test: unchanged notebook ===";
    const QString id = QStringLiteral("33333333-3333-3333-3333-333333333333");
    const QMap<QString, QPair<qint64, qint64>> files = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {101, 11}},
    };

    QMap<QString, LocalNotebookSnapshot> local;
    local.insert(id, makeLocal(id, files));
    QMap<QString, RemoteNotebookSnapshot> remote;
    remote.insert(id, makeRemote(id, files));
    SyncState state;
    state.notebooks.insert(id, makeBaseline(id, files));

    const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
    const NotebookPlan* plan = findPlan(plans, id);
    return check(plan && plan->action == NotebookAction::UpToDate,
                 QStringLiteral("no changes means UpToDate"));
}

inline bool testOneSidedChanges()
{
    qDebug() << "=== Test: one-sided changes ===";
    const QString id = QStringLiteral("44444444-4444-4444-4444-444444444444");
    const QMap<QString, QPair<qint64, qint64>> baseFiles = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {101, 11}},
    };
    const QMap<QString, QPair<qint64, qint64>> localChanged = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {150, 12}},
    };
    const QMap<QString, QPair<qint64, qint64>> remoteChanged = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {160, 12}},
    };

    bool ok = true;

    {
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(id, makeLocal(id, localChanged));
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(id, makeRemote(id, baseFiles));
        SyncState state;
        state.notebooks.insert(id, makeBaseline(id, baseFiles));
        const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, id);
        ok &= check(plan && plan->action == NotebookAction::Update,
                    QStringLiteral("local edit plans an Update"));
        ok &= check(plan && hasFileAction(*plan, QStringLiteral("pages/a.json"),
                                          FileActionType::Upload),
                    QStringLiteral("local edit uploads the changed file"));
    }

    {
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(id, makeLocal(id, baseFiles));
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(id, makeRemote(id, remoteChanged));
        SyncState state;
        state.notebooks.insert(id, makeBaseline(id, baseFiles));
        const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, id);
        ok &= check(plan && hasFileAction(*plan, QStringLiteral("pages/a.json"),
                                          FileActionType::Download),
                    QStringLiteral("remote edit downloads the changed file"));
    }

    return ok;
}

inline bool testConflictAndNewerFlag()
{
    qDebug() << "=== Test: both sides changed ===";
    const QString id = QStringLiteral("55555555-5555-5555-5555-555555555555");
    const QMap<QString, QPair<qint64, qint64>> baseFiles = {
        {QStringLiteral("document.json"), {100, 10}},
    };
    const QMap<QString, QPair<qint64, qint64>> localFiles = {
        {QStringLiteral("document.json"), {300, 12}},
    };
    const QMap<QString, QPair<qint64, qint64>> remoteFiles = {
        {QStringLiteral("document.json"), {200, 11}},
    };

    QMap<QString, LocalNotebookSnapshot> local;
    local.insert(id, makeLocal(id, localFiles));
    QMap<QString, RemoteNotebookSnapshot> remote;
    remote.insert(id, makeRemote(id, remoteFiles));
    SyncState state;
    state.notebooks.insert(id, makeBaseline(id, baseFiles));

    const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
    const NotebookPlan* plan = findPlan(plans, id);
    bool ok = true;
    ok &= check(plan && plan->action == NotebookAction::Conflict,
                QStringLiteral("both edits are a conflict"));
    ok &= check(plan && plan->reason == ConflictReason::BothChanged,
                QStringLiteral("conflict reason is BothChanged"));
    ok &= check(plan && plan->localNewer, QStringLiteral("local mtime is newer"));

    const QVector<SyncConflict> conflicts = SyncPlanner::conflictsFromPlan(plans);
    ok &= check(conflicts.size() == 1 && conflicts.first().localNewer,
                QStringLiteral("conflict surfaced with newer flag"));
    return ok;
}

inline bool testNoBaselineConflict()
{
    qDebug() << "=== Test: no baseline ===";
    const QString id = QStringLiteral("66666666-6666-6666-6666-666666666666");
    const QMap<QString, QPair<qint64, qint64>> files = {
        {QStringLiteral("document.json"), {100, 10}},
    };
    QMap<QString, LocalNotebookSnapshot> local;
    local.insert(id, makeLocal(id, files));
    QMap<QString, RemoteNotebookSnapshot> remote;
    remote.insert(id, makeRemote(id, files));

    const QVector<NotebookPlan> plans =
        SyncPlanner::buildPlan(local, remote, SyncState());
    const NotebookPlan* plan = findPlan(plans, id);
    return check(plan && plan->action == NotebookAction::Conflict
                     && plan->reason == ConflictReason::NoBaseline,
                 QStringLiteral("both sides without history is a conflict"));
}

inline bool testDeletions()
{
    qDebug() << "=== Test: deletions ===";
    const QString localDeletedId = QStringLiteral("77777777-7777-7777-7777-777777777777");
    const QString remoteDeletedId = QStringLiteral("88888888-8888-8888-8888-888888888888");
    const QMap<QString, QPair<qint64, qint64>> files = {
        {QStringLiteral("document.json"), {100, 10}},
    };

    bool ok = true;
    {
        QMap<QString, LocalNotebookSnapshot> local;
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(localDeletedId, makeRemote(localDeletedId, files));
        SyncState state;
        state.notebooks.insert(localDeletedId, makeBaseline(localDeletedId, files));
        const QVector<NotebookPlan> plans =
            SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, localDeletedId);
        ok &= check(plan && plan->action == NotebookAction::DeleteRemote,
                    QStringLiteral("deleted local notebook deletes remote copy"));
    }
    {
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(remoteDeletedId, makeLocal(remoteDeletedId, files));
        QMap<QString, RemoteNotebookSnapshot> remote;
        SyncState state;
        state.notebooks.insert(remoteDeletedId, makeBaseline(remoteDeletedId, files));
        const QVector<NotebookPlan> plans =
            SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, remoteDeletedId);
        ok &= check(plan && plan->action == NotebookAction::DeleteLocal,
                    QStringLiteral("deleted remote notebook deletes local copy"));
    }
    return ok;
}

inline bool testDeletionVsEditConflict()
{
    qDebug() << "=== Test: deletion versus edit ===";
    const QString id = QStringLiteral("99999999-9999-9999-9999-999999999999");
    const QMap<QString, QPair<qint64, qint64>> baseFiles = {
        {QStringLiteral("document.json"), {100, 10}},
    };
    const QMap<QString, QPair<qint64, qint64>> editedFiles = {
        {QStringLiteral("document.json"), {200, 11}},
    };

    QMap<QString, LocalNotebookSnapshot> local;
    local.insert(id, makeLocal(id, editedFiles));
    QMap<QString, RemoteNotebookSnapshot> remote;
    SyncState state;
    state.notebooks.insert(id, makeBaseline(id, baseFiles));

    const QVector<NotebookPlan> plans =
        SyncPlanner::buildPlan(local, remote, state);
    const NotebookPlan* plan = findPlan(plans, id);
    return check(plan && plan->action == NotebookAction::Conflict
                     && plan->reason == ConflictReason::RemoteDeletedLocalChanged,
                 QStringLiteral("remote delete plus local edit is a conflict"));
}


inline bool testFileDeletions()
{
    qDebug() << "=== Test: file deletions ===";
    const QString id = QStringLiteral("aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa");
    const QMap<QString, QPair<qint64, qint64>> baseFiles = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {101, 11}},
    };
    const QMap<QString, QPair<qint64, qint64>> oneFile = {
        {QStringLiteral("document.json"), {100, 10}},
    };
    const QMap<QString, QPair<qint64, qint64>> editedOneFile = {
        {QStringLiteral("document.json"), {100, 10}},
        {QStringLiteral("pages/a.json"), {200, 12}},
    };

    bool ok = true;

    {
        // File removed on the server, local copy untouched.
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(id, makeLocal(id, baseFiles));
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(id, makeRemote(id, oneFile));
        SyncState state;
        state.notebooks.insert(id, makeBaseline(id, baseFiles));
        const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, id);
        ok &= check(plan && hasFileAction(*plan, QStringLiteral("pages/a.json"),
                                          FileActionType::DeleteLocal),
                    QStringLiteral("remote deletion removes the local file"));
    }

    {
        // File removed locally, server copy untouched.
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(id, makeLocal(id, oneFile));
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(id, makeRemote(id, baseFiles));
        SyncState state;
        state.notebooks.insert(id, makeBaseline(id, baseFiles));
        const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, id);
        ok &= check(plan && hasFileAction(*plan, QStringLiteral("pages/a.json"),
                                          FileActionType::DeleteRemote),
                    QStringLiteral("local deletion removes the remote file"));
    }

    {
        // File removed locally, but the server edited its copy.
        QMap<QString, LocalNotebookSnapshot> local;
        local.insert(id, makeLocal(id, oneFile));
        QMap<QString, RemoteNotebookSnapshot> remote;
        remote.insert(id, makeRemote(id, editedOneFile));
        SyncState state;
        state.notebooks.insert(id, makeBaseline(id, baseFiles));
        const QVector<NotebookPlan> plans = SyncPlanner::buildPlan(local, remote, state);
        const NotebookPlan* plan = findPlan(plans, id);
        ok &= check(plan && plan->action == NotebookAction::Conflict,
                    QStringLiteral("delete versus remote edit is a conflict"));
    }

    return ok;
}

inline bool testPathSafety()
{
    qDebug() << "=== Test: remote path safety ===";
    bool ok = true;
    ok &= check(!isSafeRelativePath(QString()), QStringLiteral("empty path rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("../evil")),
                QStringLiteral("parent traversal rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("pages/../../evil")),
                QStringLiteral("nested traversal rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("pages/./x")),
                QStringLiteral("dot segment rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("pages//x")),
                QStringLiteral("empty segment rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("pages\\\\x")),
                QStringLiteral("backslash rejected"));
    ok &= check(!isSafeRelativePath(QStringLiteral("C:escape.txt")),
                QStringLiteral("drive-relative path rejected"));
    ok &= check(isSafeRelativePath(QStringLiteral("pages/page-1.json")),
                QStringLiteral("normal relative path accepted"));
    ok &= check(isSafeRelativePath(QStringLiteral("document.json")),
                QStringLiteral("top-level file accepted"));
    ok &= check(!isSafeFileName(QStringLiteral("../x.pdf")),
                QStringLiteral("unsafe file name rejected"));
    ok &= check(!isSafeFileName(QStringLiteral("a/b.pdf")),
                QStringLiteral("file name with separator rejected"));
    ok &= check(isSafeFileName(QStringLiteral("0123456789abcdef_paper.pdf")),
                QStringLiteral("content-addressed name accepted"));
    return ok;
}

inline bool testVanishedNotebook()
{
    qDebug() << "=== Test: notebook deleted on both sides ===";
    const QString id = QStringLiteral("bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb");
    const QMap<QString, QPair<qint64, qint64>> files = {
        {QStringLiteral("document.json"), {100, 10}},
    };
    SyncState state;
    state.notebooks.insert(id, makeBaseline(id, files));

    const QVector<NotebookPlan> plans =
        SyncPlanner::buildPlan({}, {}, state);
    return check(plans.isEmpty(),
                 QStringLiteral("stale baseline alone produces no plan"));
}

inline bool runAllTests()

{
    bool success = true;
    success &= testNewNotebooks();
    success &= testUnchangedNotebook();
    success &= testOneSidedChanges();
    success &= testConflictAndNewerFlag();
    success &= testNoBaselineConflict();
    success &= testDeletions();
    success &= testDeletionVsEditConflict();
    success &= testFileDeletions();
    success &= testPathSafety();
    success &= testVanishedNotebook();
    if (success) {
        qDebug() << "SyncPlannerTests: ALL PASSED";
    }
    return success;
}

}  // namespace SyncPlannerTests
