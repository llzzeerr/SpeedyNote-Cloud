#pragma once

#include <QtGlobal>

// ============================================================================
// ViewportToolEnums - Tool mode enums shared with UI toolbars/action bars
// ============================================================================
// Declared in a lightweight Q_NAMESPACE header so UI headers only need these
// enums instead of pulling in the full DocumentViewport widget header.
// DocumentViewport exposes them as nested aliases for compatibility.
// ============================================================================

namespace ViewportTool {
Q_NAMESPACE

/**
 * @brief Object insertion mode for ObjectSelect tool (Phase C.2.4).
 * Determines what type of object is created when clicking in create mode.
 */
enum class ObjectInsertMode {
    Image,  ///< Insert ImageObject (default)
    Link,   ///< Insert LinkObject
    Text    ///< Insert TextBoxObject
};
Q_ENUM_NS(ObjectInsertMode)

/**
 * @brief Object action mode for ObjectSelect tool (Phase C.4.1).
 * Determines whether clicking creates new objects or selects existing ones.
 */
enum class ObjectActionMode {
    Select,  ///< Click selects existing objects (default)
    Create   ///< Click creates new object at position
};
Q_ENUM_NS(ObjectActionMode)

}  // namespace ViewportTool
