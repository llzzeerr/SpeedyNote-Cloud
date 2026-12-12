#pragma once

// ============================================================================
// SyncPlanner - Pure three-way diff between local, remote and last-sync state
// ============================================================================
// No I/O happens here, which keeps the decision rules unit-testable. The
// engine feeds snapshots in and executes the returned plans.
// ============================================================================

#include "SyncTypes.h"

namespace Sync {

class SyncPlanner {
public:
    /**
     * @brief Build one plan per notebook known to any of the three sides.
     *
     * @param local   documentId -> local snapshot
     * @param remote  documentId -> remote snapshot
     * @param state   baseline captured after the previous successful sync
     */
    static QVector<NotebookPlan> buildPlan(
        const QMap<QString, LocalNotebookSnapshot>& local,
        const QMap<QString, RemoteNotebookSnapshot>& remote,
        const SyncState& state);

    /**
     * @brief Extract user-visible conflicts from a plan.
     */
    static QVector<SyncConflict> conflictsFromPlan(const QVector<NotebookPlan>& plans);

    /**
     * @brief Human-readable reason for a conflict.
     */
    static QString describe(const SyncConflict& conflict);
};

}  // namespace Sync
