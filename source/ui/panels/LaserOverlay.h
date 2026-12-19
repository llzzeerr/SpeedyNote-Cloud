#pragma once

#include <QWidget>
#include <QVector>
#include <QPointF>
#include <QColor>
#include <QString>
#include <QTimer>

// ============================================================================
// LaserOverlay - temporary presentation ink drawn above the document
// ============================================================================
// A transparent, mouse-transparent child widget of DocumentViewport. It owns
// its own paint + fade timer, so it never touches the viewport's paint fast
// paths (cachedFrame gesture blits). Input is captured by the viewport's
// existing pointer/touch pipeline and forwarded here.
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

    // Per-instance config (kept in sync with the app-wide static config).
    void setConfig(const Config& config) { m_config = config; }
    Config config() const { return m_config; }

    bool hasBeams() const { return !m_beams.isEmpty(); }
    bool isDrawing() const { return m_drawing; }

    // ---- App-wide persisted config (QSettings "laser/*") ----
    static Config loadConfigFromSettings();
    static void saveConfigToSettings(const Config& config);
    static Config s_appConfig;
    static void setAppConfig(const Config& config) { s_appConfig = config; }
    static Config appConfig() { return s_appConfig; }

    // ---- Pure helpers (unit-testable without a widget) ----
    static int clampWidth(int width);
    static int normalizeFadeMs(int seconds);
    static QColor colorForIndex(int index);   // 0 red, 1 green, 2 blue, 3 yellow
    static int colorIndex(const QColor& color);
    static Mode modeFromKey(const QString& key);
    static QString modeKey(Mode mode);
    static qreal beamAlpha(qint64 bornMs, qint64 nowMs, int fadeMs, bool fading);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    struct Beam {
        QVector<QPointF> points;
        QColor color;
        int width = 6;
        int fadeMs = 3000;
        qint64 bornMs = 0;
        bool fading = false;
        bool dot = false;
    };

    void onFadeTick();

    QVector<Beam> m_beams;
    Config m_config;
    QTimer m_fadeTimer;
    bool m_drawing = false;
    int m_activeIndex = -1;
};
