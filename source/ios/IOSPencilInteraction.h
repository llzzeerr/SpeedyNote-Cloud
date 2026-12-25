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
 * @see source/Main.cpp (installation after the first window exists)
 */

#include <QtGlobal>
#include <functional>

#ifdef Q_OS_IOS

namespace IOSPencilInteraction {

/**
 * @brief Attach a UIPencilInteraction to the key window and register callback.
 *
 * No-op on iPadOS < 12.1 or when no UIWindow exists yet; in the latter case
 * retries briefly on the main queue. Safe to call multiple times: re-attaches
 * if the key window changed (e.g. Launcher -> MainWindow).
 *
 * @param callback Invoked on the main thread with a PencilTapLogic::Action int.
 */
void install(std::function<void(int)> callback);

/**
 * @brief Current system preferred double-tap action as a PencilTapLogic::Action int.
 * Returns 0 (Ignore) on iPadOS < 12.1.
 */
int preferredTapAction();

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
