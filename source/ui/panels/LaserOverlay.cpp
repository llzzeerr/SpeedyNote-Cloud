#include "LaserOverlay.h"

#include <QSettings>
#include <QPainter>
#include <QPen>
#include <QBrush>
#include <QRadialGradient>
#include <QDateTime>
#include <QLineF>
#include <QtMath>
#include <algorithm>

LaserOverlay::Config LaserOverlay::s_appConfig = LaserOverlay::Config();

LaserOverlay::LaserOverlay(QWidget* parent)
    : QWidget(parent)
{
    // This object is a state container only. It never paints into its own
    // widget backing store: a translucent CHILD widget with CompositionMode_Clear
    // punches through to the parent viewport and erases the PDF/ink underneath.
    // The viewport paints the beams with its own painter at the end of its
    // paintEvent instead. Stay hidden and mouse-transparent at all times.
    hide();
    setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_config = s_appConfig;

    m_fadeTimer.setInterval(33);  // ~30 fps for a short-lived fade
    m_fadeTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_fadeTimer, &QTimer::timeout, this, &LaserOverlay::onFadeTick);
}

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

int LaserOverlay::clampWidth(int width)
{
    return qBound(2, width, 18);
}

int LaserOverlay::normalizeFadeMs(int seconds)
{
    // 0 => never fade; otherwise snap to the three offered durations.
    if (seconds <= 0) return 0;
    if (seconds <= 1) return 1000;
    if (seconds <= 3) return 3000;
    if (seconds <= 15) return 15000;
    return 15000;
}

QColor LaserOverlay::colorForIndex(int index)
{
    switch (index) {
        case 1:  return QColor("#1a7f37");  // green
        case 2:  return QColor("#1a5fd0");  // blue
        case 3:  return QColor("#e0a800");  // yellow
        case 0:
        default: return QColor("#d93025");  // red
    }
}

int LaserOverlay::colorIndex(const QColor& color)
{
    const QRgb rgb = color.rgb();
    if (rgb == colorForIndex(1).rgb()) return 1;
    if (rgb == colorForIndex(2).rgb()) return 2;
    if (rgb == colorForIndex(3).rgb()) return 3;
    return 0;
}

LaserOverlay::Mode LaserOverlay::modeFromKey(const QString& key)
{
    return key == QStringLiteral("dot") ? Mode::Dot : Mode::Trail;
}

QString LaserOverlay::modeKey(Mode mode)
{
    return mode == Mode::Dot ? QStringLiteral("dot") : QStringLiteral("trail");
}

qreal LaserOverlay::beamAlpha(qint64 bornMs, qint64 nowMs, int fadeMs, bool fading)
{
    if (!fading || fadeMs <= 0) return 1.0;
    const qreal elapsed = static_cast<qreal>(nowMs - bornMs);
    if (elapsed <= 0) return 1.0;
    const qreal a = 1.0 - elapsed / static_cast<qreal>(fadeMs);
    return a > 0.0 ? a : 0.0;
}

// v59: bounded-cost trail sampling. Returns true if `points` changed (new
// point appended and/or the trail was downsampled).
bool LaserOverlay::appendTrailPoint(QVector<QPointF>& points, const QPointF& pos,
                                    qreal& minDist, int maxPoints, qreal maxMinDist)
{
    if (maxPoints < 2) maxPoints = 2;
    if (minDist < 0.0) minDist = 0.0;

    // Drop samples that are visually identical to the last kept point.
    if (!points.isEmpty() && minDist > 0.0
        && QLineF(points.constLast(), pos).length() < minDist) {
        return false;
    }
    if (!points.isEmpty() && points.constLast() == pos)
        return false;
    points.append(pos);

    bool changed = true;
    // Never let a trail grow past maxPoints: halve it (keep every other point
    // plus the newest) and double the sampling distance so subsequent samples
    // arrive sparser too. The first point and the trailing edge survive.
    while (points.size() > maxPoints) {
        QVector<QPointF> thinned;
        thinned.reserve(points.size() / 2 + 2);
        for (int i = 0; i < points.size(); i += 2)
            thinned.append(points.at(i));
        if (thinned.isEmpty() || thinned.constLast() != points.constLast())
            thinned.append(points.constLast());
        points.swap(thinned);
        minDist = qMin(maxMinDist, qMax<qreal>(minDist * 2.0, 0.25));
        changed = true;
    }
    return changed;
}

// ---------------------------------------------------------------------------
// Persisted config
// ---------------------------------------------------------------------------

LaserOverlay::Config LaserOverlay::loadConfigFromSettings()
{
    QSettings settings("SpeedyNote", "App");
    Config config;
    config.mode = modeFromKey(settings.value("laser/mode", modeKey(Mode::Trail)).toString());
    config.color = colorForIndex(settings.value("laser/colorIndex", 0).toInt());
    config.width = clampWidth(settings.value("laser/width", 6).toInt());
    config.fadeMs = normalizeFadeMs(settings.value("laser/fadeSeconds", 3).toInt());
    config.clearOnNextStroke = settings.value("laser/clearOnNextStroke", true).toBool();
    return config;
}

void LaserOverlay::saveConfigToSettings(const Config& config)
{
    QSettings settings("SpeedyNote", "App");
    settings.setValue("laser/mode", modeKey(config.mode));
    settings.setValue("laser/colorIndex", colorIndex(config.color));
    settings.setValue("laser/width", clampWidth(config.width));
    settings.setValue("laser/fadeSeconds", config.fadeMs == 0 ? 0 : config.fadeMs / 1000);
    settings.setValue("laser/clearOnNextStroke", config.clearOnNextStroke);
}

// ---------------------------------------------------------------------------
// Stroke lifecycle
// ---------------------------------------------------------------------------

void LaserOverlay::beginStroke(const QPointF& viewportPos)
{
    if (m_config.mode == Mode::Trail && m_config.clearOnNextStroke) {
        m_beams.clear();
    }

    Beam beam;
    beam.points << viewportPos;
    beam.color = m_config.color;
    beam.width = clampWidth(m_config.width);
    beam.fadeMs = m_config.fadeMs;
    beam.bornMs = 0;
    beam.fading = false;
    beam.dot = (m_config.mode == Mode::Dot);
    beam.minSampleDist = kMinTrailDist;

    m_beams << beam;
    m_activeIndex = m_beams.size() - 1;
    m_drawing = true;
    m_fadeTimer.stop();
    emit repaintNeeded();
}

void LaserOverlay::moveStroke(const QPointF& viewportPos)
{
    if (!m_drawing || m_activeIndex < 0 || m_activeIndex >= m_beams.size()) {
        return;
    }
    Beam& beam = m_beams[m_activeIndex];
    if (beam.dot) {
        // Dot mode: a single point follows the pointer.
        if (beam.points.isEmpty()) beam.points << viewportPos;
        else beam.points[0] = viewportPos;
    } else {
        // Trail mode: thin + cap the point list so paint cost stays O(1) in
        // stroke length (see appendTrailPoint).
        if (!appendTrailPoint(beam.points, viewportPos, beam.minSampleDist))
            return;  // sample too close to the last kept point: nothing to repaint
    }
    emit repaintNeeded();
}

void LaserOverlay::endStroke()
{
    if (!m_drawing || m_activeIndex < 0 || m_activeIndex >= m_beams.size()) {
        m_drawing = false;
        m_activeIndex = -1;
        return;
    }

    Beam& beam = m_beams[m_activeIndex];
    if (beam.dot) {
        // Dot mode disappears the instant the pointer lifts.
        m_beams.remove(m_activeIndex);
    } else {
        // Trail mode starts its fade countdown from now.
        beam.bornMs = QDateTime::currentMSecsSinceEpoch();
        beam.fading = true;
    }
    m_drawing = false;
    m_activeIndex = -1;
    if (!m_beams.isEmpty()) m_fadeTimer.start();
    emit repaintNeeded();
}

void LaserOverlay::clearAll()
{
    m_beams.clear();
    m_drawing = false;
    m_activeIndex = -1;
    m_fadeTimer.stop();
    emit repaintNeeded();
}

void LaserOverlay::onFadeTick()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool changed = false;
    for (int i = m_beams.size() - 1; i >= 0; --i) {
        Beam& beam = m_beams[i];
        if (beam.fading && beamAlpha(beam.bornMs, now, beam.fadeMs, true) <= 0.0) {
            m_beams.remove(i);
            changed = true;
        }
    }
    if (m_beams.isEmpty()) {
        m_fadeTimer.stop();
        emit repaintNeeded();
    } else if (changed) {
        emit repaintNeeded();
    }
}

// ---------------------------------------------------------------------------
// Painting — three-layer light column
// ---------------------------------------------------------------------------

static void drawBeamPath(QPainter& painter, const QPointF* points, int count,
                         qreal width, const QColor& color)
{
    if (!points || count <= 0) return;
    QPen pen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    if (count == 1) {
        painter.drawPoint(points[0]);
    } else {
        painter.drawPolyline(points, count);
    }
}

namespace {
// Draw one already-positioned beam with its three layers: halo, body, core
// (or the radial dot). Shared by the direct and mapped paint paths so the
// identity path can pass the beam's own point array with zero copying.
void drawBeamGeometry(QPainter& painter, const QPointF* pts, int count,
                      const QColor& c, qreal w, qreal a, bool dot)
{
    if (!pts || count <= 0) return;
    if (dot) {
        const QPointF p = pts[0];
        const qreal radius = w * 2.0;
        QRadialGradient gradient(p, radius);
        gradient.setColorAt(0.0, QColor(255, 255, 255, qRound(250 * a)));
        gradient.setColorAt(0.26, QColor(255, 255, 255, qRound(235 * a)));
        gradient.setColorAt(0.30, QColor(c.red(), c.green(), c.blue(), qRound(250 * a)));
        gradient.setColorAt(0.62, QColor(c.red(), c.green(), c.blue(), qRound(180 * a)));
        gradient.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
        painter.setBrush(gradient);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(p, radius, radius);
    } else {
        // Halo: wide, faint. Body: solid. Hot core: thin white.
        drawBeamPath(painter, pts, count, w * 2.4,
                     QColor(c.red(), c.green(), c.blue(), qRound(42 * a)));
        drawBeamPath(painter, pts, count, w,
                     QColor(c.red(), c.green(), c.blue(), qRound(245 * a)));
        drawBeamPath(painter, pts, count, qMax<qreal>(1.5, w * 0.34),
                     QColor(255, 255, 255, qRound(245 * a)));
    }
}
} // namespace

void LaserOverlay::paintBeams(QPainter& painter) const
{
    if (m_beams.isEmpty()) return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::Antialiasing, true);

    // Identity path: draw straight from the stored beam points (no per-point
    // copy, no std::function indirection).
    for (const Beam& beam : m_beams) {
        const qreal a = beamAlpha(beam.bornMs, now, beam.fadeMs, beam.fading);
        if (a <= 0.0) continue;
        const qreal w = static_cast<qreal>(clampWidth(beam.width));
        drawBeamGeometry(painter, beam.points.constData(), beam.points.size(),
                         beam.color, w, a, beam.dot);
    }
    painter.restore();
}

void LaserOverlay::paintBeamsMapped(
    QPainter& painter,
    const std::function<QPointF(const QPointF&)>& mapPoint,
    qreal widthScale) const
{
    if (m_beams.isEmpty()) return;

    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const qreal wScale = qMax(0.01, widthScale);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVector<QPointF> pts;
    for (const Beam& beam : m_beams) {
        const qreal a = beamAlpha(beam.bornMs, now, beam.fadeMs, beam.fading);
        if (a <= 0.0) continue;
        const qreal w = static_cast<qreal>(clampWidth(beam.width)) * wScale;
        if (beam.dot) {
            const QPointF p = beam.points.isEmpty() ? QPointF(0, 0)
                                                    : mapPoint(beam.points.first());
            drawBeamGeometry(painter, &p, 1, beam.color, w, a, true);
            continue;
        }
        pts.clear();
        pts.reserve(beam.points.size());
        for (const QPointF& p : beam.points)
            pts.append(mapPoint(p));
        drawBeamGeometry(painter, pts.constData(), pts.size(),
                         beam.color, w, a, false);
    }
    painter.restore();
}

int LaserOverlay::totalPointCount() const
{
    int total = 0;
    for (const Beam& beam : m_beams)
        total += beam.points.size();
    return total;
}

QRectF LaserOverlay::beamsBoundingRect() const
{
    bool any = false;
    QRectF total;
    for (const Beam& beam : m_beams) {
        if (beam.points.isEmpty()) continue;
        qreal minX = beam.points.first().x();
        qreal maxX = minX;
        qreal minY = beam.points.first().y();
        qreal maxY = minY;
        for (int i = 1; i < beam.points.size(); ++i) {
            const QPointF& p = beam.points.at(i);
            if (p.x() < minX) minX = p.x();
            else if (p.x() > maxX) maxX = p.x();
            if (p.y() < minY) minY = p.y();
            else if (p.y() > maxY) maxY = p.y();
        }
        QRectF bounds(minX, minY, maxX - minX, maxY - minY);
        // Halo half-width is 1.2*w, round caps extend by the same amount and
        // dot mode's radial glow reaches 2*w. Padding covers antialiasing too.
        const qreal margin = 4.0 + static_cast<qreal>(clampWidth(beam.width))
                                      * (beam.dot ? 2.2 : 1.4);
        bounds.adjust(-margin, -margin, margin, margin);
        total = any ? total.united(bounds) : bounds;
        any = true;
    }
    return any ? total : QRectF();
}
