#include "LaserOverlay.h"

#include <QSettings>
#include <QPainter>
#include <QPen>
#include <QBrush>
#include <QRadialGradient>
#include <QDateTime>
#include <QtMath>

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
        beam.points << viewportPos;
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

static void drawBeamPath(QPainter& painter, const QVector<QPointF>& points,
                         qreal width, const QColor& color)
{
    if (points.isEmpty()) return;
    QPen pen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    if (points.size() == 1) {
        painter.drawPoint(points.first());
    } else {
        painter.drawPolyline(points.constData(), points.size());
    }
}

void LaserOverlay::paintBeams(QPainter& painter) const
{
    paintBeamsMapped(painter, [](const QPointF& p) { return p; }, 1.0);
}

void LaserOverlay::paintBeamsMapped(
    QPainter& painter,
    const std::function<QPointF(const QPointF&)>& mapPoint,
    qreal widthScale) const
{
    if (m_beams.isEmpty()) return;

    // The caller's painter has already drawn the document and ink this frame.
    // Never clear here: clearing a translucent child widget's backing store
    // punches through to the viewport and erases the PDF/strokes underneath.
    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qreal wScale = qMax(0.01, widthScale);

    for (const Beam& beam : m_beams) {
        const qreal a = beamAlpha(beam.bornMs, now, beam.fadeMs, beam.fading);
        if (a <= 0.0) continue;

        const qreal w = static_cast<qreal>(clampWidth(beam.width)) * wScale;
        const QColor c = beam.color;
        QVector<QPointF> pts;
        pts.reserve(beam.points.size());
        for (const QPointF& q : beam.points)
            pts.append(mapPoint(q));

        if (beam.dot) {
            // Radial gradient: white core -> red -> transparent red.
            const QPointF p = pts.isEmpty() ? QPointF(0, 0) : pts.first();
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
            // Halo: wide, faint red.
            drawBeamPath(painter, pts, w * 2.4,
                         QColor(c.red(), c.green(), c.blue(), qRound(42 * a)));
            // Body: solid red.
            drawBeamPath(painter, pts, w,
                         QColor(c.red(), c.green(), c.blue(), qRound(245 * a)));
            // Hot core: thin white.
            drawBeamPath(painter, pts, qMax<qreal>(1.5, w * 0.34),
                         QColor(255, 255, 255, qRound(245 * a)));
        }
    }
    painter.restore();
}
