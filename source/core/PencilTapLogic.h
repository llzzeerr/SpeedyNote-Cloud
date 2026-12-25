#ifndef PENCILTAPLOGIC_H
#define PENCILTAPLOGIC_H

#include "ToolType.h"

/**
 * @file PencilTapLogic.h
 * @brief Pure, platform-independent state machine for Apple Pencil double-tap.
 *
 * Apple Pencil (2nd generation and later) reports double-taps on the flat side
 * of the barrel through UIPencilInteractionDelegate (iPadOS 12.1+). Apple's
 * Human Interface Guidelines ask apps to honour the system-wide preferred
 * double-tap action (Settings > Apple Pencil > Double Tap), so SpeedyNote
 * offers three settings:
 *   - FollowSystem: honour the system preference (Switch Eraser / Switch Previous;
 *                   palette and other actions are ignored)
 *   - ForceEraser:  always toggle between the current tool and the eraser
 *   - Disabled:     ignore double-taps
 *
 * Kept header-only and free of Qt/UIKit dependencies so the toggle semantics
 * can be exercised by the offscreen unit-test suite on every platform.
 */
namespace PencilTapLogic {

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
 * @brief Translate a UIPencilPreferredAction raw value into a tool-switching Action.
 *
 * IOSPencilInteraction forwards the system preference as an int:
 * 1 = SwitchEraser, 2 = SwitchPrevious. Every other value (Ignore,
 * ShowColorPalette, ShowInkAttributes, ShowContextualPalette,
 * RunSystemShortcut, unknown) maps to Ignore because SpeedyNote has no system
 * palette to present.
 */
inline Action actionFromRaw(int raw)
{
    switch (raw) {
    case 1: return Action::SwitchEraser;
    case 2: return Action::SwitchPrevious;
    default: return Action::Ignore;
    }
}

/**
 * @brief Resolve one double-tap into a tool change.
 *
 * For SwitchEraser (Apple's "switch between the current tool and the eraser"):
 *   - current != Eraser -> remember current, switch to Eraser
 *   - current == Eraser -> switch back to the remembered tool
 * For SwitchPrevious: exchange current and remembered tool.
 *
 * @param state   Mutable state holding the remembered tool.
 * @param current Tool currently active on the viewport.
 * @param action  Action resolved from the system preference.
 * @param mode    App-level override.
 * @param target  Output: tool to switch to (only meaningful when returning true).
 * @return true if the active tool should change, false otherwise.
 */
inline bool applyTap(State& state, ToolType current,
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

} // namespace PencilTapLogic

#endif // PENCILTAPLOGIC_H
