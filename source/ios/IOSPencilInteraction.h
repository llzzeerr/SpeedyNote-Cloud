#pragma once

/**
 * @file IOSPencilInteraction.h
 * @brief Apple Pencil double-tap gesture bridge (iPadOS 12.1+).
 *
 * Wraps UIKit's UIPencilInteraction / UIPencilInteractionDelegate so the Qt
 * side can react to a double-tap on the flat side of the pencil without
 * importing Objective-C headers. The system's preferredTapAction is
 * translated to PencilTapLogic::Action integers:
 *   0 = Ignore / palette / other, 1 = SwitchEraser, 2 = SwitchPrevious.
 *
 * @see source/core/PencilTapLogic.h
 * @see source/MainWindow.cpp (callback + attach), source/Main.cpp (cold-start attach)
 */

#include <QtGlobal>
#include <functional>

#ifdef Q_OS_IOS

#include <QString>

namespace IOSPencilInteraction {

/**
 * @brief Register the global callback and/or (re)attach the interaction.
 *
 * Pass a callback once at startup to route taps; pass no callback to simply
 * ensure the interaction is attached to the current frontmost view (called
 * from MainWindow's constructor so the Launcher -> Notebook path works too).
 * Attaches to rootViewController.view when available (Apple HIG recommends a
 * view rather than the UIWindow itself), falling back to keyWindow.
 * Re-attaches automatically on app activation and window changes.
 */
void install(std::function<void(int)> callback = nullptr);

/**
 * @brief Current system preferred double-tap action as a PencilTapLogic::Action int.
 * Returns 0 (Ignore) on iPadOS < 12.1.
 */
int preferredTapAction();

/**
 * @brief Human-readable state for the in-app diagnostics panel.
 */
QString diagnosticSummary();

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
