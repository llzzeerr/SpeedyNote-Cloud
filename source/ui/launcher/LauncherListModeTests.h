#pragma once

// ============================================================================
// LauncherListModeTests - regression tests for the notebook list view
// ============================================================================
// Notebooks are permanently shown as file-manager rows: the thumbnail grid and
// its List toggle are retired. These tests construct a real Launcher offscreen
// with an isolated QSettings store and assert that, regardless of any legacy
// persisted list_mode/text_only keys, the button stays hidden, the delegate is
// in row mode, the view is a non-wrapping ListMode and the sort header is in
// sync. Also covers the section-header hit targets in the compact rows.
// ============================================================================

#include "Launcher.h"
#include "TimelineDelegate.h"
#include "TimelineListView.h"
#include "NotebookCardDelegate.h"

#include <QAbstractItemView>
#include <QDebug>
#include <QDir>
#include <QFont>
#include <QListView>
#include <QSettings>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWidget>

namespace LauncherListModeTests {

inline bool check(bool condition, const QString& message)
{
    if (!condition) {
        qWarning() << "FAIL:" << message;
    }
    return condition;
}

/// Point QSettings at an isolated NativeFormat store under `dir` so the test
/// never touches the user's real SpeedyNote preferences.
inline void isolateSettings(QTemporaryDir& dir)
{
    const QString path = dir.path() + QStringLiteral("/settings");
    QDir().mkpath(path);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, path);
    QSettings::setDefaultFormat(QSettings::NativeFormat);
}

inline QToolButton* findListButton(Launcher& launcher)
{
    // The List button is the only checkable tool button whose tooltip mentions
    // the thumbnail grid; findChild by walking all tool buttons is stable
    // without exposing a private member for tests.
    const QList<QToolButton*> buttons = launcher.findChildren<QToolButton*>();
    for (QToolButton* button : buttons) {
        if (button->text() == QObject::tr("List")) {
            return button;
        }
    }
    return nullptr;
}

inline QListView* findTimelineList(Launcher& launcher)
{
    return launcher.findChild<QListView*>(QStringLiteral("TimelineList"));
}

inline NotebookCardDelegate* findCardDelegate(Launcher& launcher)
{
    return launcher.findChild<NotebookCardDelegate*>();
}

inline bool testHeaderClickTargetsMatchPaintedButtons()
{
    const QRect itemRect(0, 0, 600, 44);
    const QFont font;
    const auto buttons = TimelineDelegate::headerButtons(itemRect, true, font);

    bool ok = true;
    ok &= check(buttons.chevron.right() < buttons.options.left(),
                QStringLiteral("chevron and 3-dot button must not overlap"));
    ok &= check(buttons.options.right() < itemRect.right(),
                QStringLiteral("folder menu button must stay inside the row"));

    const QPoint chevronPos = buttons.chevron.center();
    ok &= check(TimelineDelegate::headerActionAt(itemRect, chevronPos, true, true, font)
                    == TimelineDelegate::HeaderAction::ToggleCollapse,
                QStringLiteral("clicking the painted chevron must collapse/expand"));
    ok &= check(TimelineDelegate::headerActionAt(itemRect, chevronPos, false, false, font)
                    == TimelineDelegate::HeaderAction::ToggleCollapse,
                QStringLiteral("date sections must still collapse from the chevron"));

    const QPoint menuPos = buttons.options.center();
    ok &= check(TimelineDelegate::headerActionAt(itemRect, menuPos, true, true, font)
                    == TimelineDelegate::HeaderAction::ShowMenu,
                QStringLiteral("clicking the painted 3-dot button must open the folder menu"));
    ok &= check(TimelineDelegate::headerActionAt(itemRect, menuPos, true, false, font)
                    == TimelineDelegate::HeaderAction::ToggleCollapse,
                QStringLiteral("Unfiled has no folder menu, even when the row is wide"));
    ok &= check(TimelineDelegate::headerActionAt(itemRect, QPoint(120, 22), true, true, font)
                    == TimelineDelegate::HeaderAction::EnterFolder,
                QStringLiteral("clicking a folder title still enters that folder"));
    return ok;
}

inline bool testPersistedListModeShowsImmediately()
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return check(false, QStringLiteral("could not create temp dir"));
    }
    isolateSettings(dir);
    {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        settings.setValue(QStringLiteral("launcher/list_mode"), true);
        settings.remove(QStringLiteral("launcher/text_only"));
        settings.sync();
    }

    Launcher launcher;
    QToolButton* button = findListButton(launcher);
    QListView* view = findTimelineList(launcher);

    if (!check(button != nullptr, QStringLiteral("List button not found")) ||
        !check(view != nullptr, QStringLiteral("TimelineList not found"))) {
        return false;
    }

    NotebookCardDelegate* delegate = findCardDelegate(launcher);
    bool ok = true;
    ok &= check(!button->isVisible(),
                QStringLiteral("the retired List toggle must stay hidden"));
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("rows are the only view, regardless of persisted list_mode"));
    ok &= check(!view->isWrapping(),
                QStringLiteral("rows must not wrap like the old grid"));
    ok &= check(view->flow() == QListView::TopToBottom,
                QStringLiteral("row flow must be TopToBottom"));
    ok &= check(delegate != nullptr && delegate->isRowMode(),
                QStringLiteral("only compact rows, never thumbnail cards"));
    if (delegate) {
        ok &= check(delegate->sizeHint(QStyleOptionViewItem(), QModelIndex()).height()
                        == NotebookCardDelegate::ROW_HEIGHT,
                    QStringLiteral("rows stay one compact row high (no preview)"));
    }
    return ok;
}

inline bool testRowsArePermanent()
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return check(false, QStringLiteral("could not create temp dir"));
    }
    isolateSettings(dir);
    {
        // Even a persisted "grid" preference must be ignored: the grid is gone.
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        settings.setValue(QStringLiteral("launcher/list_mode"), false);
        settings.setValue(QStringLiteral("launcher/text_only"), true);
        settings.sync();
    }

    Launcher launcher;
    QToolButton* button = findListButton(launcher);
    QListView* view = findTimelineList(launcher);
    if (!check(button != nullptr, QStringLiteral("List button object not found")) ||
        !check(view != nullptr, QStringLiteral("TimelineList not found"))) {
        return false;
    }

    bool ok = true;
    ok &= check(!button->isVisible(),
                QStringLiteral("the List toggle must be hidden, not just unchecked"));
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("startup must be rows even with list_mode=false persisted"));

    NotebookCardDelegate* delegate = findCardDelegate(launcher);
    auto* timeline = qobject_cast<TimelineListView*>(view);
    ok &= check(delegate != nullptr && delegate->isRowMode(),
                QStringLiteral("delegate must use compact rows"));
    ok &= check(timeline != nullptr && timeline->isRowMode(),
                QStringLiteral("the card-only 3-dot hit zone must stay disabled"));
    ok &= check(delegate != nullptr && !delegate->isTextOnly(),
                QStringLiteral("textOnly is retired; rows omit thumbnails via row mode"));

    // A programmatic toggle (old callers / tests) can never bring back the grid.
    button->setChecked(false);
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("unchecking the hidden toggle must not restore the grid"));
    ok &= check(button->isChecked(),
                QStringLiteral("the toggle snaps back to checked (rows are permanent)"));
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("rows remain after any toggle attempt"));
    return ok;
}

inline bool runAllTests()
{
    qDebug() << "";
    qDebug() << "########################################";
    qDebug() << "# Launcher List-Mode Tests";
    qDebug() << "########################################";
    qDebug() << "";

    int passed = 0;
    int failed = 0;
    auto run = [&passed, &failed](bool result) {
        if (result) ++passed; else ++failed;
        qDebug() << "";
    };

    run(testHeaderClickTargetsMatchPaintedButtons());
    run(testPersistedListModeShowsImmediately());
    run(testRowsArePermanent());

    qDebug() << "=== Results:" << passed << "passed," << failed << "failed ===";
    return failed == 0;
}

} // namespace LauncherListModeTests
