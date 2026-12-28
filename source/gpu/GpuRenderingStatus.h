#pragma once

#include <QMutex>
#include <QString>

/**
 * @brief Process-wide GPU compositor state for diagnostics and the About UI.
 *
 * A GPU fallback used to exist only as a console qWarning, so a user seeing a
 * different render path had no way to check why. Every viewport reports here
 * when the compositor is enabled, not requested, or falls back to the CPU
 * painter path; the About tab / dialog show the resulting line.
 */
class GpuRenderingStatus
{
public:
    enum class State {
        Unknown,   ///< No viewport has reported yet
        Enabled,   ///< Scene graph runs on a GPU backend
        Disabled,  ///< Compositor not requested (env / platform / build)
        Fallback,  ///< Requested but failed; CPU painter path is active
    };

    struct Snapshot {
        State state = State::Unknown;
        QString backend;  ///< Metal / Vulkan / Direct3D 11 / OpenGL ...
        QString reason;   ///< Why it is disabled or fell back
    };

    static GpuRenderingStatus& instance();

    /// Record that a viewport's scene graph came up on @p backend. Ignored once
    /// any viewport has fallen back: a fallback is the state that matters.
    void reportEnabled(const QString& backend);
    /// Record that the compositor was not requested at all.
    void reportDisabled(const QString& reason);
    /// Record a runtime fallback to the CPU painter path.
    void reportFallback(const QString& reason);

    Snapshot snapshot() const;
    /// Clear the recorded state (tests).
    void reset();

    /// One-line status for the About UI, e.g. "GPU rendering: Enabled (Metal)"
    /// or "GPU rendering: CPU fallback (scene graph error)".
    static QString displayText(const Snapshot& snapshot);
    /// Backend name for a QSGRendererInterface::GraphicsApi value.
    static QString graphicsApiName(int api);

private:
    GpuRenderingStatus() = default;

    mutable QMutex m_mutex;
    Snapshot m_snapshot;
};
