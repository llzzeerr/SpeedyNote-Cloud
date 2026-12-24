#ifndef PENCILSQUEEZELOGIC_H
#define PENCILSQUEEZELOGIC_H

#include "ToolType.h"

/**
 * @file PencilSqueezeLogic.h
 * @brief Pure, platform-independent state machine for Apple Pencil squeeze.
 *
 * iPadOS 17.5+ reports squeeze gestures from Apple Pencil Pro through
 * UIPencilInteractionDelegate. Apple's Human Interface Guidelines ask apps
 * to honour the system-wide preferred squeeze action (Settings > Apple Pencil
 * > Actions > Squeeze). SpeedyNote offers three settings:
 *   - FollowSystem: honour the system preference (SwitchEraser / SwitchPrevious)
 *   - ForceEraser:  always toggle between the current tool and the eraser
 *   - Disabled:     ignore squeezes
 *
 * Kept header-only and free of Qt/UIKit dependencies so the toggle semantics
 * can be exercised by the offscreen unit-test suite on every platform.
 */
namespace PencilSqueezeLogic {

/// Subset of UIPencilPreferredAction that maps to tool switching.
enum class Action {
    Ignore = 0,
    SwitchEraser = 1,
    SwitchPrevious = 2,
};

enum class Mode {
    FollowSystem = 0,
    ForceEraser = 1,
    Disabled = 2,
};

struct State {
    ToolType previousTool = ToolType::Pen;
};

/**
 * @brief Resolve one squeeze event into a tool change.
 *
 * For SwitchEraser (Apple's "switch between the current tool and the eraser"):
 *   - current != Eraser -> remember current, switch to Eraser
 *   - current == Eraser -> switch back to the remembered tool
 * For SwitchPrevious: exchange current and remembered tool.
 *
 * @param state   Mutable state holding the remembered tool.
 * @param current Tool currently active on the viewport.
 * @param action  Action reported by UIPencilInteraction.preferredSqueezeAction.
 * @param mode    App-level override.
 * @param target  Output: tool to switch to (only meaningful when returning true).
 * @return true if the active tool should change, false otherwise.
 */
inline bool applySqueeze(State& state, ToolType current,
                         Action action, Mode mode, ToolType& target)
{
    if (mode == Mode::Disabled)
        return false;

    const Action effective = (mode == Mode::ForceEraser)
        ? Action::SwitchEraser : action;

    if (effective == Action::SwitchEraser) {
        if (current != ToolType::Eraser) {
            state.previousTool = current;
            target = ToolType::Eraser;
        } else {
            target = state.previousTool == ToolType::Eraser
                ? ToolType::Pen : state.previousTool;
        }
        return target != current;
    }

    if (effective == Action::SwitchPrevious) {
        const ToolType prev = state.previousTool;
        state.previousTool = current;
        target = prev;
        return target != current;
    }

    return false;
}

} // namespace PencilSqueezeLogic

#endif // PENCILSQUEEZELOGIC_H
