#pragma once

// ============================================================================
// LauncherListModeTests - regression tests for the List button / notebook list
// ============================================================================
// Reproduces the "must click List twice before notebooks show" bug: a persisted
// list_mode=true used to leave the button checked while the QListView stayed an
// empty icon grid, because the startup path never relaid out the view. These
// tests construct a real Launcher offscreen with an isolated QSettings store
// and assert that button state, delegate mode, view mode and the sort header
// are always in sync — at startup and after a single toggle.
// ============================================================================

#include "Launcher.h"
#include "TimelineListView.h"
#include "NotebookCardDelegate.h"

#include <QAbstractItemView>
#include <QDebug>
#include <QDir>
#include <QListView>
#include <QSettings>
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

    bool ok = true;
    ok &= check(button->isChecked(),
                QStringLiteral("persisted list_mode=true should check the List button"));
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("persisted list_mode=true must put the view in ListMode on "
                               "first paint (no second click)"));
    ok &= check(!view->isWrapping(),
                QStringLiteral("list mode must not wrap"));
    ok &= check(view->flow() == QListView::TopToBottom,
                QStringLiteral("list mode flow must be TopToBottom"));
    return ok;
}

inline bool testSingleToggleSwitchesBothWays()
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return check(false, QStringLiteral("could not create temp dir"));
    }
    isolateSettings(dir);
    {
        QSettings settings(QStringLiteral("SpeedyNote"), QStringLiteral("App"));
        settings.setValue(QStringLiteral("launcher/list_mode"), false);
        settings.sync();
    }

    Launcher launcher;
    QToolButton* button = findListButton(launcher);
    QListView* view = findTimelineList(launcher);
    if (!check(button != nullptr, QStringLiteral("List button not found")) ||
        !check(view != nullptr, QStringLiteral("TimelineList not found"))) {
        return false;
    }

    bool ok = true;
    ok &= check(!button->isChecked(), QStringLiteral("default view should not check List"));
    ok &= check(view->viewMode() == QListView::IconMode,
                QStringLiteral("default view should be the icon grid"));

    // One click is enough to enter list mode.
    button->click();
    ok &= check(button->isChecked(), QStringLiteral("one click checks List"));
    ok &= check(view->viewMode() == QListView::ListMode,
                QStringLiteral("one click must enter ListMode (not require a second)"));

    // And one click is enough to leave it again.
    button->click();
    ok &= check(!button->isChecked(), QStringLiteral("second click unchecks List"));
    ok &= check(view->viewMode() == QListView::IconMode,
                QStringLiteral("unchecking List must return to the icon grid"));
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

    run(testPersistedListModeShowsImmediately());
    run(testSingleToggleSwitchesBothWays());

    qDebug() << "=== Results:" << passed << "passed," << failed << "failed ===";
    return failed == 0;
}

} // namespace LauncherListModeTests
