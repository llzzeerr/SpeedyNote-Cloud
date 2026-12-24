#pragma once

/**
 * @file IOSPencilInteraction.h
 * @brief Apple Pencil Pro squeeze gesture bridge (iPadOS 17.5+).
 *
 * Wraps UIKit's UIPencilInteraction / UIPencilInteractionDelegate so the Qt
 * side can react to Apple Pencil Pro squeeze without importing Objective-C
 * headers. Only the ended phase of a squeeze is forwarded, with the system's
 * preferredSqueezeAction translated to PencilSqueezeLogic::Action integers:
 *   0 = Ignore / other, 1 = SwitchEraser, 2 = SwitchPrevious.
 *
 * @see source/core/PencilSqueezeLogic.h
 * @see source/Main.cpp (installation after the first window exists)
 */

#include <QtGlobal>
#include <functional>

#ifdef Q_OS_IOS

namespace IOSPencilInteraction {

/**
 * @brief Attach a UIPencilInteraction to the key window and register callback.
 *
 * No-op on iPadOS < 17.5 or when no UIWindow exists yet; in the latter case
 * retries briefly on the main queue. Safe to call multiple times: re-attaches
 * if the key window changed (e.g. Launcher -> MainWindow).
 *
 * @param callback Invoked on the main thread with a PencilSqueezeLogic::Action int.
 */
void install(std::function<void(int)> callback);

/**
 * @brief Current system preferred squeeze action as a PencilSqueezeLogic::Action int.
 * Returns 0 (Ignore) on iPadOS < 17.5.
 */
int preferredSqueezeAction();

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
