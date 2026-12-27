#pragma once

#include <QHash>
#include <QPointF>
#include <QRectF>
#include <QVector>
#include <functional>

// ============================================================================
// TouchZoneTracker - latches which side of a two-zone split a finger started on
// ============================================================================
// Qt's touch routing (QApplicationPrivate::translateRawTouchEvent +
// findClosestTouchPointTarget) keeps active QEventPoints in a device-wide map
// and, for a new Pressed point, overrides the hit-test widget with the target
// of the nearest OTHER active point when the two widgets are ancestor and
// descendant. A cancelled touch (QEvent::TouchCancel) never removes its points
// from that map in Qt 6.8/6.9, so after one cancelled touch on the bottom Zoom
// Window panel every later page touch can be routed to the panel (or vice
// versa) until the viewport is destroyed.
//
// This tracker lets both widgets recover without private Qt APIs: each new
// point is classified once (on its first non-released appearance) according to
// the widget that actually owns it, and the widget that received an event can
// then tell whether ALL of the event's active points belong to the other side.
// Callers use that to re-dispatch misrouted sequences with the right
// coordinate offset (ZoomWindowPanel <-> DocumentViewport).
//
// Latching on first appearance is what keeps a drag that leaves the zone
// (e.g. a finger that started on the panel drifting onto the page) owned by
// the widget it started on.
// ============================================================================

struct TouchZoneSample {
    int id = -1;
    QPointF pos;
    bool released = false;
};

class TouchZoneTracker
{
public:
    struct Decision {
        bool anyActive = false;       ///< Event had at least one non-released point
        bool allProxied = false;      ///< Every active point (or, on a pure release
                                      ///< event, every released point) is on the
                                      ///< proxied side. Meaningful when hasPoints.
        bool anyReleased = false;     ///< Event had at least one Released point
        bool anyTrackedProxied = false; ///< Any still-active tracked point is proxied
                                      ///< (used for TouchCancel, whose event carries
                                      ///< no points on iOS)
        bool hasPoints = false;       ///< Event carried at least one point
    };

    /// Forget all point classifications.
    void clear() { m_proxied.clear(); }

    /// Feed one event.
    /// @param points         samples extracted from the QTouchEvent (position in
    ///                       this widget's own local coordinates)
    /// @param isCancel       true for QEvent::TouchCancel
    /// @param forceProxied   when true every new point counts as proxied (e.g.
    ///                       the hidden panel: any touch Qt still delivers to it
    ///                       actually belongs to the page)
    /// @param isProxiedAt    classifies a point's position for the proxied side
    Decision update(const QVector<TouchZoneSample>& points, bool isCancel,
                    bool forceProxied,
                    const std::function<bool(const QPointF&)>& isProxiedAt)
    {
        Decision d;
        if (isCancel) {
            d.anyTrackedProxied = forceProxied;
            for (auto it = m_proxied.constBegin(); it != m_proxied.constEnd(); ++it) {
                if (it.value()) d.anyTrackedProxied = true;
            }
            clear();
            return d;
        }

        QVector<int> releasedIds;
        bool anyActive = false, allActiveProxied = true;
        bool anyReleased = false, allReleasedProxied = true;
        for (const TouchZoneSample& s : points) {
            bool proxied;
            if (s.released) {
                if (m_proxied.contains(s.id)) {
                    proxied = m_proxied.value(s.id);
                } else {
                    proxied = forceProxied || isProxiedAt(s.pos);
                }
                releasedIds.append(s.id);
                anyReleased = true;
                if (!proxied) allReleasedProxied = false;
            } else {
                const auto it = m_proxied.constFind(s.id);
                if (it == m_proxied.constEnd()) {
                    proxied = forceProxied || isProxiedAt(s.pos);
                    m_proxied.insert(s.id, proxied);
                } else {
                    proxied = it.value();
                }
                anyActive = true;
                if (!proxied) allActiveProxied = false;
            }
        }
        for (int id : releasedIds)
            m_proxied.remove(id);

        d.anyActive = anyActive;
        d.anyReleased = anyReleased;
        d.hasPoints = !points.isEmpty();
        d.allProxied = anyActive ? allActiveProxied
                                 : (anyReleased ? allReleasedProxied : false);
        for (auto it = m_proxied.constBegin(); it != m_proxied.constEnd(); ++it) {
            if (it.value()) {
                d.anyTrackedProxied = true;
                break;
            }
        }
        return d;
    }

    bool hasTrackedPoints() const { return !m_proxied.isEmpty(); }

private:
    QHash<int, bool> m_proxied;
};
