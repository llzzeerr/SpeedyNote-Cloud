#pragma once

#include <QWidget>
#include <QVector>
#include <QPointF>
#include <QColor>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <functional>

class QPainter;

// ============================================================================
// LaserOverlay - temporary presentation ink drawn above the document
// ============================================================================
// A state container (child QObject of DocumentViewport) that owns the beam
// data and its fade timer. It deliberately NEVER paints into its own widget
// backing store: doing so required CompositionMode_Clear on a translucent
// CHILD widget, which punched through to the parent viewport's backing store
// and erased the PDF page and strokes underneath (they only reappeared once
// the overlay hid and the viewport repainted).
//
// Instead, the viewport calls paintBeams() with its own painter as the last
// step of paintEvent, so the ink composites on top of freshly drawn content.
// Input is captured by the viewport's existing pointer/touch pipeline and
// forwarded here.
//
// Visual: a three-layer "light column" per point — white hot core, red body,
// red halo fading to transparent. Strokes are NOT part of the document: no
// layer, no undo stack, no document.json, no export.
// ============================================================================

class LaserOverlay : public QWidget
{
    Q_OBJECT

public:
    enum class Mode { Dot, Trail };

    struct Config {
        Mode mode = Mode::Trail;
        QColor color = QColor("#d93025");
        int width = 6;          // logical px, 2..18
        int fadeMs = 3000;      // 1000 / 3000 / 15000 / 0 (never)
        bool clearOnNextStroke = true;
    };

    explicit LaserOverlay(QWidget* parent = nullptr);

    // Stroke lifecycle (called by the viewport input pipeline).
    void beginStroke(const QPointF& viewportPos);
    void moveStroke(const QPointF& viewportPos);
    void endStroke();
    void clearAll();

    // Paint all live beams on the GIVEN painter (the viewport's painter).
    // The caller must invoke this as the last step of its paintEvent, after
    // the document/ink has been drawn, so laser ink sits on top.
    void paintBeams(QPainter& painter) const;

    // v56: Paint the same beams into another target (the Zoom Window panel's
    // page-region image). `mapPoint` converts each viewport-space beam point
    // into the target painter's coordinate system; `widthScale` converts the
    // stored viewport-pixel widths into that coordinate system as well.
    void paintBeamsMapped(
        QPainter& painter,
        const std::function<QPointF(const QPointF&)>& mapPoint,
        qreal widthScale) const;

    // v60: conservative bounds of all live beams in viewport pixels (already
    // padded for the round caps + halo). Used by the viewport to update only
    // the laser's dirty rectangle instead of repainting the whole page.
    QRectF beamsBoundingRect() const;

    // Per-instance config (kept in sync with the app-wide static config).
    void setConfig(const Config& config) { m_config = config; }
    Config config() const { return m_config; }

    bool hasBeams() const { return !m_beams.isEmpty(); }
    bool isDrawing() const { return m_drawing; }
    int beamCount() const { return m_beams.size(); }  ///< For regression tests
    int totalPointCount() const;  ///< v60: points across live beams (metrics/tests)

    /// Read-only view of one live beam for the shared paint core (v59).
    struct BeamView {
        const QPointF* points = nullptr;
        int pointCount = 0;
        QColor color;
        int width = 6;
        qreal alpha = 1.0;
        bool dot = false;
    };

    // ---- App-wide persisted config (QSettings "laser/*") ----
    static Config loadConfigFromSettings();
    static void saveConfigToSettings(const Config& config);
    static Config s_appConfig;
    static void setAppConfig(const Config& config) { s_appConfig = config; }
    static Config appConfig() { return s_appConfig; }

    // ---- Trail sampling limits (v59) ----
    // A long stroke used to append every pointer sample for the whole fade
    // window, so the per-frame paint cost grew without bound. Samples closer
    // than kMinTrailDist to the last kept point are dropped, and once a trail
    // exceeds kMaxTrailPoints it is downsampled by two (doubling the spacing)
    // so the painted point count stays bounded while the shape is preserved.
    // v60: measured 3-layer polyline paint cost on CI: 300 pts ~4.3 ms,
    // 750 pts ~11.9 ms, 1500 pts ~21.2 ms per frame. A 400-point cap with a
    // 1.5 px minimum spacing keeps the trail visually smooth on 2-18 px beams
    // while bounding per-frame beam paint to the low end of that scale.
    static constexpr int kMaxTrailPoints = 400;
    static constexpr qreal kMinTrailDist = 1.5;
    static constexpr qreal kMaxMinTrailDist = 8.0;

    // ---- Pure helpers (unit-testable without a widget) ----
    static bool appendTrailPoint(QVector<QPointF>& points, const QPointF& pos,
                                 qreal& minDist, int maxPoints = kMaxTrailPoints,
                                 qreal maxMinDist = kMaxMinTrailDist);
    static int clampWidth(int width);
    static int normalizeFadeMs(int seconds);
    static QColor colorForIndex(int index);   // 0 red, 1 green, 2 blue, 3 yellow
    static int colorIndex(const QColor& color);
    static Mode modeFromKey(const QString& key);
    static QString modeKey(Mode mode);
    static qreal beamAlpha(qint64 bornMs, qint64 nowMs, int fadeMs, bool fading);

signals:
    // Emitted whenever the beam set changes and the viewport must repaint.
    void repaintNeeded();

private:
    struct Beam {
        QVector<QPointF> points;
        QColor color;
        int width = 6;
        int fadeMs = 3000;
        qint64 bornMs = 0;
        bool fading = false;
        bool dot = false;
        qreal minSampleDist = kMinTrailDist;  ///< Grows when the trail is downsampled
    };

    void onFadeTick();

    QVector<Beam> m_beams;
    Config m_config;
    QTimer m_fadeTimer;
    bool m_drawing = false;
    int m_activeIndex = -1;
};
