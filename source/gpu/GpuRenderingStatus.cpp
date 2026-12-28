#include "GpuRenderingStatus.h"

#include <QDebug>
#include <QMutexLocker>
#include <QtGlobal>

#ifdef SPEEDYNOTE_HAS_QUICK
#include <QSGRendererInterface>
#endif

GpuRenderingStatus& GpuRenderingStatus::instance()
{
    static GpuRenderingStatus status;
    return status;
}

void GpuRenderingStatus::reportEnabled(const QString& backend)
{
    QMutexLocker locker(&m_mutex);
    if (m_snapshot.state == State::Fallback) {
        // A working viewport must not hide another one's fallback.
        return;
    }
    const QString name = backend.isEmpty() ? QStringLiteral("Unknown") : backend;
    if (m_snapshot.state == State::Enabled && m_snapshot.backend == name) {
        return;
    }
    m_snapshot.state = State::Enabled;
    m_snapshot.backend = name;
    m_snapshot.reason.clear();
    qInfo("%s", qUtf8Printable(displayText(m_snapshot)));
}

void GpuRenderingStatus::reportDisabled(const QString& reason)
{
    QMutexLocker locker(&m_mutex);
    if (m_snapshot.state != State::Unknown) {
        // Enabled or fallback already decided what this process is doing.
        return;
    }
    m_snapshot.state = State::Disabled;
    m_snapshot.backend.clear();
    m_snapshot.reason = reason;
    qInfo("%s", qUtf8Printable(displayText(m_snapshot)));
}

void GpuRenderingStatus::reportFallback(const QString& reason)
{
    QMutexLocker locker(&m_mutex);
    if (m_snapshot.state == State::Fallback && m_snapshot.reason == reason) {
        return;
    }
    m_snapshot.state = State::Fallback;
    m_snapshot.backend.clear();
    m_snapshot.reason = reason;
    qWarning("%s", qUtf8Printable(displayText(m_snapshot)));
}

GpuRenderingStatus::Snapshot GpuRenderingStatus::snapshot() const
{
    QMutexLocker locker(&m_mutex);
    return m_snapshot;
}

void GpuRenderingStatus::reset()
{
    QMutexLocker locker(&m_mutex);
    m_snapshot = Snapshot();
}

QString GpuRenderingStatus::displayText(const Snapshot& snapshot)
{
    switch (snapshot.state) {
    case State::Enabled:
        return QStringLiteral("GPU rendering: Enabled (%1)")
            .arg(snapshot.backend.isEmpty() ? QStringLiteral("Unknown")
                                            : snapshot.backend);
    case State::Disabled:
        return QStringLiteral("GPU rendering: Disabled (%1)")
            .arg(snapshot.reason);
    case State::Fallback:
        return QStringLiteral("GPU rendering: CPU fallback (%1)")
            .arg(snapshot.reason);
    case State::Unknown:
        break;
    }
    return QStringLiteral("GPU rendering: Not reported yet");
}

QString GpuRenderingStatus::graphicsApiName(int api)
{
#ifdef SPEEDYNOTE_HAS_QUICK
    switch (api) {
    case QSGRendererInterface::OpenGL:
        return QStringLiteral("OpenGL");
    case QSGRendererInterface::Metal:
        return QStringLiteral("Metal");
    case QSGRendererInterface::Vulkan:
        return QStringLiteral("Vulkan");
    case QSGRendererInterface::Direct3D11:
        return QStringLiteral("Direct3D 11");
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    case QSGRendererInterface::Direct3D12:
        return QStringLiteral("Direct3D 12");
#endif
    case QSGRendererInterface::OpenVG:
        return QStringLiteral("OpenVG");
    case QSGRendererInterface::Software:
        return QStringLiteral("Software");
    case QSGRendererInterface::Null:
        return QStringLiteral("Null");
    default:
        break;
    }
#endif
    Q_UNUSED(api);
    return QStringLiteral("Unknown");
}
