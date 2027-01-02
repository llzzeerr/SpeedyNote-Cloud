// ============================================================================
// BenchmarkRunner.cpp - Deterministic, reproducible end-to-end benchmarks
// ============================================================================
// See benchmarks/README.md for the metric definitions, methodology and the
// rules for keeping these scenarios stable over time.
// ============================================================================

#include "BenchmarkRunner.h"

#include "../batch/BatchOperations.h"
#include "../core/Document.h"
#include "../core/DocumentViewport.h"
#include "../core/Page.h"
#include "../core/ToolType.h"
#include "../layers/VectorLayer.h"
#include "../objects/ImageObject.h"
#include "../objects/TextBoxObject.h"
#include "../pdf/MuPdfExporter.h"
#include "../strokes/VectorStroke.h"

#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPointF>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

#if defined(Q_OS_UNIX)
#include <sys/resource.h>
#endif

#if defined(Q_OS_MACOS)
#include <mach/mach.h>
#endif

#if defined(Q_OS_WIN)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#endif

namespace {

// ============================================================================
// Constants / profiles
// ============================================================================

constexpr int kViewportW = 1280;
constexpr int kViewportH = 800;
constexpr qreal kPi = 3.14159265358979323846;

struct ProfileSpec {
    QString name;
    int pages = 1;
    int strokesPerPage = 0;
    int textBoxesPerPage = 0;
    int images = 0;
    quint64 seed = 1;
    bool largeScale = false;  // opt-in via --benchmark-profiles
};

QVector<ProfileSpec> profileCatalog()
{
    QVector<ProfileSpec> all;
    ProfileSpec light;
    light.name = QStringLiteral("light");
    light.pages = 3;
    light.strokesPerPage = 20;
    light.textBoxesPerPage = 1;
    light.images = 1;
    light.seed = 101;
    all.append(light);

    ProfileSpec standard;
    standard.name = QStringLiteral("standard");
    standard.pages = 12;
    standard.strokesPerPage = 100;
    standard.textBoxesPerPage = 3;
    standard.images = 4;
    standard.seed = 202;
    all.append(standard);

    ProfileSpec heavy;
    heavy.name = QStringLiteral("heavy");
    heavy.pages = 20;
    heavy.strokesPerPage = 240;
    heavy.textBoxesPerPage = 5;
    heavy.images = 8;
    heavy.seed = 303;
    all.append(heavy);

    // Large-document profiles: they exercise page-count scaling, lazy
    // loading/eviction, long-document memory use and open/close costs.
    // Opt-in only, so the default benchmark stays fast for regressions.
    auto addLarge = [&](const QString& name, int pages, int strokesPerPage,
                        int textBoxesPerPage, int images, quint64 seed) {
        ProfileSpec spec;
        spec.name = name;
        spec.pages = pages;
        spec.strokesPerPage = strokesPerPage;
        spec.textBoxesPerPage = textBoxesPerPage;
        spec.images = images;
        spec.seed = seed;
        spec.largeScale = true;
        all.append(spec);
    };
    addLarge(QStringLiteral("scale500"), 500, 24, 1, 2, 501);
    addLarge(QStringLiteral("scale1000"), 1000, 16, 1, 2, 1001);
    addLarge(QStringLiteral("scale3000"), 3000, 8, 1, 0, 3001);
    return all;
}

struct Options {
    QStringList suites;    // empty = all
    QStringList profiles;  // empty = all
    QString outPath;
};

QStringList splitCsv(const QString& text)
{
    QStringList out;
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) {
            out.append(trimmed);
        }
    }
    return out;
}

Options parseOptions(int argc, char** argv)
{
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--benchmark")) {
            continue;
        }
        if (arg.startsWith(QLatin1String("--benchmark="))) {
            opt.suites = splitCsv(arg.mid(12));
        } else if (arg == QLatin1String("--benchmark-out") && i + 1 < argc) {
            opt.outPath = QString::fromLocal8Bit(argv[++i]);
        } else if (arg.startsWith(QLatin1String("--benchmark-out="))) {
            opt.outPath = arg.mid(16);
        } else if (arg == QLatin1String("--benchmark-profiles") && i + 1 < argc) {
            opt.profiles = splitCsv(QString::fromLocal8Bit(argv[++i]));
        } else if (arg.startsWith(QLatin1String("--benchmark-profiles="))) {
            opt.profiles = splitCsv(arg.mid(21));
        }
    }
    return opt;
}

// ============================================================================
// Small utilities
// ============================================================================

void pumpEvents()
{
    for (int i = 0; i < 2; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

DocumentViewport::GpuDiagStats gpuDiagOf(const DocumentViewport* viewport)
{
    return viewport ? viewport->gpuDiagStats() : DocumentViewport::GpuDiagStats();
}

void printGpuDiagDelta(const char* label, const char* profile,
                       const DocumentViewport::GpuDiagStats& before,
                       const DocumentViewport::GpuDiagStats& after)
{
    printf("[BENCH][gpu-diag] %s[%s] paintEvents=%llu overlayPaints=%llu "
           "sceneSyncs=%llu sceneSyncMs=%.3f textureUploads=%llu framesSwapped=%llu "
           "tileBuilds=%llu tileBuildCalls=%llu tileBuildMs=%.3f "
           "sceneBuildCalls=%llu sceneBuildMs=%.3f firstShow=%llu firstShowMs=%.3f "
           "tileStrokeMs=%.3f tileObjectMs=%.3f tileSetupMs=%.3f "
           "tileEditCalls=%llu tileEditMs=%.3f\n",
           label, profile,
           (unsigned long long)(after.paintEvents - before.paintEvents),
           (unsigned long long)(after.overlayPaints - before.overlayPaints),
           (unsigned long long)(after.sceneSyncs - before.sceneSyncs),
           double(after.sceneSyncNs - before.sceneSyncNs) / 1e6,
           (unsigned long long)(after.textureUploads - before.textureUploads),
           (unsigned long long)(after.framesSwapped - before.framesSwapped),
           (unsigned long long)(after.tileBuilds - before.tileBuilds),
           (unsigned long long)(after.tileBuildCalls - before.tileBuildCalls),
           double(after.tileBuildNs - before.tileBuildNs) / 1e6,
           (unsigned long long)(after.sceneBuildCalls - before.sceneBuildCalls),
           double(after.sceneBuildNs - before.sceneBuildNs) / 1e6,
           (unsigned long long)(after.firstShowCount - before.firstShowCount),
           double(after.firstShowNs - before.firstShowNs) / 1e6,
           double(after.tileStrokeNs - before.tileStrokeNs) / 1e6,
           double(after.tileObjectNs - before.tileObjectNs) / 1e6,
           double(after.tileSetupNs - before.tileSetupNs) / 1e6,
           (unsigned long long)(after.tileEditCalls - before.tileEditCalls),
           double(after.tileEditNs - before.tileEditNs) / 1e6);
    fflush(stdout);
}

qint64 directoryBytes(const QString& path)
{
    qint64 total = 0;
    QDirIterator it(path, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

QString envText(const char* name)
{
    return QString::fromLocal8Bit(qgetenv(name));
}

double percentileOfSorted(const QVector<double>& sorted, double p)
{
    if (sorted.isEmpty()) {
        return 0.0;
    }
    if (sorted.size() == 1) {
        return sorted.first();
    }
    const double rank = qBound(0.0, p, 1.0) * double(sorted.size() - 1);
    const int lo = int(std::floor(rank));
    const int hi = int(std::ceil(rank));
    if (lo == hi) {
        return sorted[lo];
    }
    const double frac = rank - double(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

double peakRssMb()
{
#if defined(Q_OS_LINUX)
    QFile file(QStringLiteral("/proc/self/status"));
    if (file.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromLatin1(file.readAll());
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            if (line.startsWith(QLatin1String("VmHWM:"))) {
                const QStringList parts = line.simplified().split(QLatin1Char(' '));
                if (parts.size() >= 2) {
                    return parts[1].toDouble() / 1024.0;
                }
            }
        }
    }
    return -1.0;
#elif defined(Q_OS_UNIX)
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
#if defined(Q_OS_MACOS)
        return double(ru.ru_maxrss) / (1024.0 * 1024.0);
#else
        return double(ru.ru_maxrss) / 1024.0;
#endif
    }
    return -1.0;
#elif defined(Q_OS_WIN)
    // Peak working set of this process; requires linking psapi on Windows.
    PROCESS_MEMORY_COUNTERS_EX pmc;
    ZeroMemory(&pmc, sizeof(pmc));
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        return double(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
    return -1.0;
#else
    return -1.0;
#endif
}

double currentRssMb()
{
#if defined(Q_OS_LINUX)
    QFile file(QStringLiteral("/proc/self/status"));
    if (file.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromLatin1(file.readAll());
        for (const QString& line : text.split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("VmRSS:"))) {
                const QStringList parts = line.simplified().split(QLatin1Char(' '));
                if (parts.size() >= 2) {
                    return parts[1].toDouble() / 1024.0;
                }
            }
        }
    }
    return -1.0;
#elif defined(Q_OS_MACOS)
    mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return double(info.resident_size) / (1024.0 * 1024.0);
    }
    return -1.0;
#elif defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS_EX pmc;
    ZeroMemory(&pmc, sizeof(pmc));
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        return double(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return -1.0;
#else
    return -1.0;
#endif
}

// ============================================================================
// Result recording
// ============================================================================

struct RowStats {
    int n = 0;
    double mean = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    double max = 0.0;
    double total = 0.0;
};

RowStats summarize(const QVector<double>& samples)
{
    RowStats s;
    s.n = int(samples.size());
    if (samples.isEmpty()) {
        return s;
    }
    QVector<double> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    double sum = 0.0;
    for (double v : samples) {
        sum += v;
    }
    s.mean = sum / double(samples.size());
    s.total = sum;
    s.p50 = percentileOfSorted(sorted, 0.50);
    s.p95 = percentileOfSorted(sorted, 0.95);
    s.max = sorted.last();
    return s;
}

class Recorder {
public:
    void add(const QString& suite, const QString& stage, const QString& profile,
             const QString& unit, const QVector<double>& samples,
             const QJsonObject& extra = QJsonObject())
    {
        if (samples.isEmpty()) {
            printf("[BENCH][WARN] %s/%s[%s] produced no samples\n",
                   qUtf8Printable(suite), qUtf8Printable(stage),
                   qUtf8Printable(profile));
            return;
        }
        Row row;
        row.suite = suite;
        row.stage = stage;
        row.profile = profile;
        row.unit = unit;
        row.stats = summarize(samples);
        row.extra = extra;
        m_rows.append(row);

        QString extraText;
        if (!extra.isEmpty()) {
            extraText = QStringLiteral(" extra=")
                + QString::fromUtf8(QJsonDocument(extra).toJson(QJsonDocument::Compact));
        }
        printf("[BENCH] %s/%s[%s] n=%d mean=%.3f%s p50=%.3f%s p95=%.3f%s max=%.3f%s%s\n",
               qUtf8Printable(suite), qUtf8Printable(stage),
               qUtf8Printable(profile),
               row.stats.n, row.stats.mean, qUtf8Printable(unit),
               row.stats.p50, qUtf8Printable(unit),
               row.stats.p95, qUtf8Printable(unit),
               row.stats.max, qUtf8Printable(unit),
               qUtf8Printable(extraText));
        fflush(stdout);
    }

    QJsonArray toJson() const
    {
        QJsonArray arr;
        for (const Row& row : m_rows) {
            QJsonObject obj;
            obj.insert(QStringLiteral("suite"), row.suite);
            obj.insert(QStringLiteral("stage"), row.stage);
            obj.insert(QStringLiteral("profile"), row.profile);
            obj.insert(QStringLiteral("unit"), row.unit);
            obj.insert(QStringLiteral("n"), row.stats.n);
            obj.insert(QStringLiteral("mean"), row.stats.mean);
            obj.insert(QStringLiteral("p50"), row.stats.p50);
            obj.insert(QStringLiteral("p95"), row.stats.p95);
            obj.insert(QStringLiteral("max"), row.stats.max);
            obj.insert(QStringLiteral("total"), row.stats.total);
            if (!row.extra.isEmpty()) {
                obj.insert(QStringLiteral("extra"), row.extra);
            }
            arr.append(obj);
        }
        return arr;
    }

private:
    struct Row {
        QString suite;
        QString stage;
        QString profile;
        QString unit;
        RowStats stats;
        QJsonObject extra;
    };
    QVector<Row> m_rows;
};

class Validation {
public:
    void check(bool ok, const QString& message)
    {
        if (!ok) {
            m_failures.append(message);
            printf("[BENCH][FAIL] %s\n", qUtf8Printable(message));
            fflush(stdout);
        }
    }

    void warn(const QString& message)
    {
        m_warnings.append(message);
        printf("[BENCH][WARN] %s\n", qUtf8Printable(message));
        fflush(stdout);
    }

    const QStringList& failures() const { return m_failures; }
    const QStringList& warnings() const { return m_warnings; }

private:
    QStringList m_failures;
    QStringList m_warnings;
};

struct Fixture {
    ProfileSpec spec;
    QString dirPath;
    qint64 bytes = 0;
    int totalStrokes = 0;
    int totalTextBoxes = 0;
    int totalImages = 0;
};

struct RunContext {
    QString tempRoot;
    bool gpuActive = false;
};

QJsonObject fixtureExtra(const Fixture& fx)
{
    QJsonObject extra;
    extra.insert(QStringLiteral("pages"), fx.spec.pages);
    extra.insert(QStringLiteral("strokes"), fx.totalStrokes);
    extra.insert(QStringLiteral("textboxes"), fx.totalTextBoxes);
    extra.insert(QStringLiteral("images"), fx.totalImages);
    extra.insert(QStringLiteral("bundle_bytes"), double(fx.bytes));
    return extra;
}

// ============================================================================
// Fixture generation (deterministic; stable across runs for a given profile)
// ============================================================================

struct Lcg {
    quint64 state;
    explicit Lcg(quint64 seed) : state(seed ? seed : 1ULL) {}
    quint32 next()
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return quint32(state >> 33);
    }
    qreal unit() { return qreal(next() & 0xFFFFFFu) / qreal(0x1000000u); }
    int range(int lo, int hi)
    {
        if (hi <= lo) {
            return lo;
        }
        return lo + int(next() % quint32(hi - lo + 1));
    }
};

VectorStroke makeFixtureStroke(int index, int rowsTotal, const QSizeF& pageSize, Lcg& rng)
{
    static const QColor palette[] = {
        QColor(26, 26, 26), QColor(211, 47, 47), QColor(25, 118, 210),
        QColor(46, 125, 50), QColor(106, 27, 154), QColor(230, 81, 0)
    };

    VectorStroke stroke;
    stroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);

    constexpr int cols = 3;
    const qreal marginX = 60.0;
    const qreal marginTop = 70.0;
    const qreal marginBottom = 60.0;
    const qreal usableW = qMax(10.0, pageSize.width() - 2.0 * marginX);
    const qreal usableH = qMax(10.0, pageSize.height() - marginTop - marginBottom);
    const qreal colW = usableW / qreal(cols);
    const qreal rowH = usableH / qreal(qMax(1, rowsTotal));

    const int col = index % cols;
    const int row = index / cols;
    const qreal x0 = marginX + qreal(col) * colW + 8.0;
    const qreal length = qMax(12.0, colW - 16.0);
    const qreal baseY = marginTop + (qreal(row) + 0.5) * rowH
        + (rng.unit() - 0.5) * rowH * 0.25;
    const qreal amp = qMin(rowH * 0.22, 10.0) * (0.4 + 0.6 * rng.unit());
    const qreal phase = rng.unit() * 2.0 * kPi;

    stroke.color = palette[rng.next() % 6u];
    stroke.baseThickness = 1.5 + qreal(rng.range(0, 3));

    const int pointCount = 12;
    for (int i = 0; i < pointCount; ++i) {
        const qreal t = qreal(i) / qreal(pointCount - 1);
        StrokePoint pt;
        pt.pos = QPointF(x0 + t * length, baseY + qSin(phase + t * 2.0 * kPi) * amp);
        pt.pressure = 0.55 + 0.45 * rng.unit();
        pt.timestamp = qint64(i) * 8;
        stroke.points.append(pt);
    }
    stroke.updateBoundingBox();
    return stroke;
}

std::unique_ptr<TextBoxObject> makeFixtureTextBox(int index, const QSizeF& pageSize)
{
    auto box = std::make_unique<TextBoxObject>();
    const int col = index % 2;
    const int row = index / 2;
    box->position = QPointF(60.0 + qreal(col) * 380.0, 90.0 + qreal(row) * 290.0);
    box->size = QSizeF(320.0, 170.0);
    if (box->position.y() + box->size.height() > pageSize.height()) {
        box->position.setY(qMax(10.0, pageSize.height() - box->size.height() - 10.0));
    }
    QString text;
    for (int line = 0; line < 5; ++line) {
        text += QStringLiteral(
                    "Line %1 of benchmark note %2: the quick brown fox jumps over the lazy dog.\n")
                    .arg(line + 1)
                    .arg(index + 1);
    }
    box->text = text;
    box->fontSize = TextBoxObject::DEFAULT_BASE_FONT_SIZE;
    box->textLayoutVersion = TextBoxObject::CURRENT_TEXT_LAYOUT_VERSION;
    box->showBorder = true;
    return box;
}

QImage makeFixtureImage(int index)
{
    QImage image(480, 320, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int checker = ((x / 20 + y / 20 + index) % 2) ? 238 : 190;
            const int tint = (x * 40 / image.width()) + (index * 13) % 30;
            line[x] = qRgb(qBound(0, checker - tint / 3, 255),
                           qBound(0, checker - tint / 6, 255),
                           qBound(0, checker, 255));
        }
    }
    return image;
}

std::unique_ptr<ImageObject> makeFixtureImageObject(int index)
{
    const QImage image = makeFixtureImage(index);
    QByteArray png;
    {
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QImageWriter writer(&buffer, "png");
        writer.write(image);
    }
    auto obj = std::make_unique<ImageObject>();
    obj->setSourceImage(image, png, QByteArrayLiteral("png"));
    obj->position = QPointF(470.0, 100.0 + qreal(index % 4) * 230.0);
    obj->size = QSizeF(280.0, 190.0);
    return obj;
}

bool buildFixture(const ProfileSpec& spec, const QString& root,
                  Fixture* out, QString* error)
{
    out->spec = spec;
    out->dirPath = QDir(root).filePath(QStringLiteral("%1.snb").arg(spec.name));

    std::unique_ptr<Document> doc = Document::createNew(
        QStringLiteral("Bench-%1").arg(spec.name));
    if (!doc) {
        *error = QStringLiteral("Document::createNew returned null");
        return false;
    }
    while (doc->pageCount() < spec.pages) {
        if (!doc->addPage()) {
            *error = QStringLiteral("Document::addPage failed");
            return false;
        }
    }

    Lcg rng(spec.seed);
    int imagesPlaced = 0;
    for (int p = 0; p < spec.pages; ++p) {
        Page* page = doc->page(p);
        if (!page) {
            *error = QStringLiteral("missing page %1").arg(p);
            return false;
        }
        page->size = QSizeF(816.0, 1056.0);

        switch (p % 3) {
        case 1:
            page->backgroundType = Page::BackgroundType::Lines;
            page->lineSpacing = 36;
            break;
        case 2:
            page->backgroundType = Page::BackgroundType::Grid;
            page->gridSpacing = 36;
            break;
        default:
            page->backgroundType = Page::BackgroundType::None;
            break;
        }

        VectorLayer* layer = page->activeLayer();
        if (!layer) {
            *error = QStringLiteral("page %1 has no active layer").arg(p);
            return false;
        }
        const int rowsTotal = qMax(1, (spec.strokesPerPage + 2) / 3);
        for (int i = 0; i < spec.strokesPerPage; ++i) {
            layer->addStroke(makeFixtureStroke(i, rowsTotal, page->size, rng));
        }
        for (int i = 0; i < spec.textBoxesPerPage; ++i) {
            page->addObject(makeFixtureTextBox(i, page->size));
        }
        if (imagesPlaced < spec.images && p == (imagesPlaced * spec.pages) / qMax(1, spec.images)) {
            page->addObject(makeFixtureImageObject(imagesPlaced));
            ++imagesPlaced;
        }
    }

    out->totalStrokes = spec.pages * spec.strokesPerPage;
    out->totalTextBoxes = spec.pages * spec.textBoxesPerPage;
    out->totalImages = imagesPlaced;

    if (!doc->saveBundle(out->dirPath)) {
        *error = QStringLiteral("Document::saveBundle failed for %1").arg(out->dirPath);
        return false;
    }
    out->bytes = directoryBytes(out->dirPath);
    return true;
}

// ============================================================================
// Viewport / input helpers
// ============================================================================

std::unique_ptr<DocumentViewport> createViewport(Document* doc)
{
    auto viewport = std::make_unique<DocumentViewport>();
    // Benchmarks measure the finished GPU pipeline: never let the release
    // build's deferred GPU warm-up arm mid-suite.
    viewport->ensureGpuBackgroundReady();
    viewport->resize(kViewportW, kViewportH);
    viewport->setAttribute(Qt::WA_DontShowOnScreen, true);
    viewport->show();
    pumpEvents();
    pumpEvents();  // let deferred constructor work (e.g. text-bar prewarm) settle
    viewport->setDocument(doc);
    viewport->setLayoutMode(LayoutMode::SingleColumn);
    viewport->setZoomLevel(1.0);
    viewport->setPanOffset(QPointF(0.0, 0.0));
    pumpEvents();
    return viewport;
}

void sendMouse(QWidget* widget, QEvent::Type type, const QPointF& pos,
               Qt::MouseButton button, Qt::MouseButtons buttons)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QMouseEvent event(type, pos, pos, button, buttons, Qt::NoModifier);
#else
    QMouseEvent event(type, pos, button, buttons, Qt::NoModifier);
#endif
    QApplication::sendEvent(widget, &event);
}

quint64 layerDigest(const VectorLayer* layer)
{
    quint64 hash = 1469598103934665603ULL;
    auto mix = [&hash](quint64 value) {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    if (!layer) {
        return hash;
    }
    const QVector<VectorStroke>& strokes = layer->strokes();
    mix(quint64(strokes.size()));
    for (const VectorStroke& stroke : strokes) {
        mix(quint64(stroke.points.size()));
        mix(quint64(qHash(stroke.id)));
        mix(quint64(qRound64(stroke.boundingBox.x() * 100.0)));
        mix(quint64(qRound64(stroke.boundingBox.y() * 100.0)));
        mix(quint64(qRound64(stroke.boundingBox.width() * 100.0)));
        mix(quint64(qRound64(stroke.boundingBox.height() * 100.0)));
    }
    return hash;
}

QVector<QPointF> makePenPath(qreal startX, qreal startY, qreal width, int samples)
{
    QVector<QPointF> pts;
    pts.reserve(samples);
    for (int i = 0; i < samples; ++i) {
        const qreal t = samples > 1 ? qreal(i) / qreal(samples - 1) : 0.0;
        pts.append(QPointF(startX + t * width,
                           startY + qSin(t * 2.0 * kPi) * 20.0));
    }
    return pts;
}

// ============================================================================
// Suites
// ============================================================================

void runOpenSuite(const Fixture& fx, Recorder& rec, Validation& val,
                  RunContext& ctx)
{
    const int loadReps = fx.spec.name == QLatin1String("heavy") ? 2
        : (fx.spec.name == QLatin1String("standard") ? 3 : 5);
    QVector<double> loadSamples;
    for (int r = 0; r < loadReps; ++r) {
        QElapsedTimer timer;
        timer.start();
        std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
        const double ms = timer.nsecsElapsed() / 1e6;
        val.check(doc != nullptr, QStringLiteral("open: Document::loadBundle failed"));
        if (!doc) {
            break;
        }
        loadSamples.append(ms);
        doc.reset();
        pumpEvents();
    }
    rec.add(QStringLiteral("open"), QStringLiteral("load.bundle"), fx.spec.name,
            QStringLiteral("ms"), loadSamples, fixtureExtra(fx));

    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("open: load for attach failed"));
    if (!doc) {
        return;
    }

    // viewport.create is sampled several times: a single construction sample
    // mixes allocator state and lazy Qt init into the reported number, while
    // a multi-sample row reports p50 (and p95) over identical fresh viewports.
    {
        const int createReps = fx.spec.name == QLatin1String("heavy") ? 3 : 5;
        QVector<double> createSamples;
        createSamples.reserve(createReps);
        for (int r = 0; r < createReps; ++r) {
            QElapsedTimer createTimer;
            createTimer.start();
            auto tempViewport = std::make_unique<DocumentViewport>();
            tempViewport->ensureGpuBackgroundReady();
            tempViewport->resize(kViewportW, kViewportH);
            tempViewport->setAttribute(Qt::WA_DontShowOnScreen, true);
            tempViewport->show();
            pumpEvents();
            createSamples.append(createTimer.nsecsElapsed() / 1e6);
            tempViewport.reset();
            pumpEvents();
        }
        rec.add(QStringLiteral("open"), QStringLiteral("viewport.create"), fx.spec.name,
                QStringLiteral("ms"), createSamples);
    }

    QElapsedTimer timer;
    auto viewport = std::make_unique<DocumentViewport>();
    // Benchmarks measure the finished GPU pipeline: never let the release
    // build's deferred GPU warm-up arm mid-suite.
    viewport->ensureGpuBackgroundReady();
    viewport->resize(kViewportW, kViewportH);
    viewport->setAttribute(Qt::WA_DontShowOnScreen, true);
    viewport->show();
    pumpEvents();
    pumpEvents();  // deferred constructor prewarm

    const DocumentViewport::GpuDiagStats diagAttach0 = gpuDiagOf(viewport.get());
    timer.start();
    viewport->setDocument(doc.get());
    viewport->setLayoutMode(LayoutMode::SingleColumn);
    viewport->setZoomLevel(1.0);
    pumpEvents();
    const double attachMs = timer.nsecsElapsed() / 1e6;
    ctx.gpuActive = viewport->gpuCompositingActive();
    rec.add(QStringLiteral("open"), QStringLiteral("attach.firstPaint"), fx.spec.name,
            QStringLiteral("ms"), QVector<double>{attachMs});
    printGpuDiagDelta("open.attach", qUtf8Printable(fx.spec.name),
                      diagAttach0, gpuDiagOf(viewport.get()));

    const DocumentViewport::GpuDiagStats diagRepaint0 = gpuDiagOf(viewport.get());
    QVector<double> repaintSamples;
    for (int r = 0; r < 3; ++r) {
        timer.start();
        viewport->update();
        pumpEvents();
        repaintSamples.append(timer.nsecsElapsed() / 1e6);
    }
    rec.add(QStringLiteral("open"), QStringLiteral("repaint.full"), fx.spec.name,
            QStringLiteral("ms"), repaintSamples);
    printGpuDiagDelta("open.repaint", qUtf8Printable(fx.spec.name),
                      diagRepaint0, gpuDiagOf(viewport.get()));

    viewport.reset();
    pumpEvents();
}

void runScrollSuite(const Fixture& fx, Recorder& rec, Validation& val,
                    RunContext&)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("scroll: load failed"));
    if (!doc) {
        return;
    }
    auto viewport = createViewport(doc.get());

    auto panSamples = [&](qreal zoom, int steps, qreal stepDocPx) {
        viewport->setZoomLevel(zoom);
        viewport->setPanOffset(QPointF(0.0, 0.0));
        pumpEvents();
        QVector<double> samples;
        samples.reserve(steps);
        for (int i = 1; i <= steps; ++i) {
            QElapsedTimer timer;
            timer.start();
            viewport->setPanOffset(QPointF(0.0, qreal(i) * stepDocPx));
            pumpEvents();
            samples.append(timer.nsecsElapsed() / 1e6);
        }
        return samples;
    };

    const int steps = fx.spec.name == QLatin1String("heavy") ? 16 : 20;
    {
        const DocumentViewport::GpuDiagStats diagPan0 = gpuDiagOf(viewport.get());
        QVector<double> pan12 = panSamples(1.0, steps, 48.0);
        rec.add(QStringLiteral("scroll"), QStringLiteral("pan.step"), fx.spec.name,
                QStringLiteral("ms"), pan12,
                QJsonObject{{QStringLiteral("zoom"), 1.0}});
        printGpuDiagDelta("scroll.pan1", qUtf8Printable(fx.spec.name),
                          diagPan0, gpuDiagOf(viewport.get()));
    }
    if (fx.spec.name != QLatin1String("light")) {
        rec.add(QStringLiteral("scroll"), QStringLiteral("pan.step"), fx.spec.name,
                QStringLiteral("ms"), panSamples(2.0, steps, 24.0),
                QJsonObject{{QStringLiteral("zoom"), 2.0}});
    }

    viewport->setZoomLevel(1.0);
    viewport->setPanOffset(QPointF(0.0, 0.0));
    pumpEvents();
    const DocumentViewport::GpuDiagStats diagJump0 = gpuDiagOf(viewport.get());
    QVector<double> jumpSamples;
    const int targetPage = qMin(2, fx.spec.pages - 1);
    const QPointF targetOrigin = viewport->pagePosition(targetPage);
    for (int r = 0; r < 3; ++r) {
        QElapsedTimer timer;
        timer.start();
        viewport->setPanOffset(targetOrigin);
        pumpEvents();
        jumpSamples.append(timer.nsecsElapsed() / 1e6);
        viewport->setPanOffset(QPointF(0.0, 0.0));
        pumpEvents();
    }
    rec.add(QStringLiteral("scroll"), QStringLiteral("pageJump"), fx.spec.name,
            QStringLiteral("ms"), jumpSamples,
            QJsonObject{{QStringLiteral("target_page"), targetPage}});
    printGpuDiagDelta("scroll.jump", qUtf8Printable(fx.spec.name),
                      diagJump0, gpuDiagOf(viewport.get()));

    const DocumentViewport::GpuDiagStats diagResize0 = gpuDiagOf(viewport.get());
    QVector<double> resizeSamples;
    const QVector<QSize> sizes = {
        QSize(1100, 760), QSize(kViewportW, kViewportH),
        QSize(1024, 720), QSize(kViewportW, kViewportH)
    };
    QVector<double> resizePartsNs;
    for (const QSize& size : sizes) {
        QElapsedTimer timer;
        timer.start();
        viewport->resize(size);
        const qint64 resizeNs = timer.nsecsElapsed();
        pumpEvents();
        resizeSamples.append(timer.nsecsElapsed() / 1e6);
        resizePartsNs.append(double(resizeNs));
    }
    printf("[BENCH][resize-samples] %s", qUtf8Printable(fx.spec.name));
    for (int i = 0; i < resizeSamples.size(); ++i) {
        printf(" %dx%d=%.3f(resize=%.3f)", sizes.at(i).width(),
               sizes.at(i).height(), resizeSamples.at(i),
               resizePartsNs.at(i) / 1e6);
    }
    printf("\n");
    rec.add(QStringLiteral("scroll"), QStringLiteral("resize"), fx.spec.name,
            QStringLiteral("ms"), resizeSamples);
    printGpuDiagDelta("scroll.resize", qUtf8Printable(fx.spec.name),
                      diagResize0, gpuDiagOf(viewport.get()));

    viewport.reset();
    pumpEvents();
}

void runZoomSuite(const Fixture& fx, Recorder& rec, Validation& val,
                  RunContext&)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("zoom: load failed"));
    if (!doc) {
        return;
    }
    auto viewport = createViewport(doc.get());

    const QVector<qreal> zooms = {1.1, 1.25, 1.5, 1.75, 2.0, 1.5, 1.25, 1.0, 0.85, 1.0};
    const DocumentViewport::GpuDiagStats diagZoom0 = gpuDiagOf(viewport.get());
    QVector<double> samples;
    for (qreal z : zooms) {
        QElapsedTimer timer;
        timer.start();
        viewport->setZoomLevel(z);
        pumpEvents();
        samples.append(timer.nsecsElapsed() / 1e6);
    }
    rec.add(QStringLiteral("zoom"), QStringLiteral("step"), fx.spec.name,
            QStringLiteral("ms"), samples);
    printGpuDiagDelta("zoom.step", qUtf8Printable(fx.spec.name),
                      diagZoom0, gpuDiagOf(viewport.get()));

    viewport.reset();
    pumpEvents();
}

void runWriteSuite(const Fixture& fx, Recorder& rec, Validation& val,
                   RunContext&)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("write: load failed"));
    if (!doc) {
        return;
    }
    auto viewport = createViewport(doc.get());
    Page* page = doc->page(0);
    if (!page || !page->activeLayer()) {
        val.check(false, QStringLiteral("write: page 0 has no active layer"));
        return;
    }
    VectorLayer* layer = page->activeLayer();
    const QPointF origin = viewport->pagePosition(0);

    auto vpPoint = [&](const QPointF& pageLocal) {
        return viewport->documentToViewport(origin + pageLocal);
    };

    auto playStroke = [&](const QVector<QPointF>& localPts, bool record,
                          QVector<double>* samples,
                          double* totalMsOut = nullptr) -> double {
        QElapsedTimer timer;
        double totalMs = 0.0;
        timer.start();
        sendMouse(viewport.get(), QEvent::MouseButtonPress,
                  vpPoint(localPts.first()), Qt::LeftButton, Qt::LeftButton);
        pumpEvents();
        {
            const double ms = timer.nsecsElapsed() / 1e6;
            totalMs += ms;
            if (record && samples) {
                samples->append(ms);
            }
        }
        for (int i = 1; i < localPts.size(); ++i) {
            timer.start();
            sendMouse(viewport.get(), QEvent::MouseMove,
                      vpPoint(localPts[i]), Qt::NoButton, Qt::LeftButton);
            pumpEvents();
            const double ms = timer.nsecsElapsed() / 1e6;
            totalMs += ms;
            if (record && samples) {
                samples->append(ms);
            }
        }
        timer.start();
        sendMouse(viewport.get(), QEvent::MouseButtonRelease,
                  vpPoint(localPts.last()), Qt::LeftButton, Qt::NoButton);
        pumpEvents();
        const double commitMs = timer.nsecsElapsed() / 1e6;
        totalMs += commitMs;
        if (totalMsOut) {
            *totalMsOut = totalMs;
        }
        return commitMs;
    };

    viewport->setCurrentTool(ToolType::Pen);
    viewport->setPenColor(QColor(20, 20, 20));
    viewport->setPenThickness(3.0);
    pumpEvents();

    // Warm-up stroke (not measured: primes stroke/paint buffers).
    playStroke(makePenPath(120.0, 210.0, 340.0, 16), false, nullptr);

    const DocumentViewport::GpuDiagStats diagPen0 = gpuDiagOf(viewport.get());
    const int beforePen = layer->strokeCount();
    const int penStrokes = fx.spec.name == QLatin1String("light") ? 3 : 4;
    const int penSamplesPerStroke = 40;
    QVector<double> penSamples;
    QVector<double> penCommits;
    QVector<double> penTotals;
    for (int k = 0; k < penStrokes; ++k) {
        const QVector<QPointF> path = makePenPath(120.0, 260.0 + qreal(k) * 70.0,
                                                  360.0, penSamplesPerStroke);
        double totalMs = 0.0;
        const double commitMs = playStroke(path, true, &penSamples, &totalMs);
        penCommits.append(commitMs);
        penTotals.append(totalMs);
    }
    printGpuDiagDelta("write.pen", qUtf8Printable(fx.spec.name), diagPen0, gpuDiagOf(viewport.get()));
    val.check(layer->strokeCount() == beforePen + penStrokes,
              QStringLiteral("write: simulated pen strokes did not land on the page (%1 -> %2, expected +%3)")
                  .arg(beforePen).arg(layer->strokeCount()).arg(penStrokes));
    rec.add(QStringLiteral("write"), QStringLiteral("pen.sample"), fx.spec.name,
            QStringLiteral("ms"), penSamples,
            QJsonObject{{QStringLiteral("strokes"), penStrokes},
                        {QStringLiteral("samples_per_stroke"), penSamplesPerStroke}});
    rec.add(QStringLiteral("write"), QStringLiteral("pen.commit"), fx.spec.name,
            QStringLiteral("ms"), penCommits);
    rec.add(QStringLiteral("write"), QStringLiteral("pen.strokeTotal"), fx.spec.name,
            QStringLiteral("ms"), penTotals);

    // Marker stroke.
    viewport->setCurrentTool(ToolType::Marker);
    viewport->setMarkerColor(QColor(255, 235, 59, 150));
    viewport->setMarkerThickness(18.0);
    pumpEvents();
    const DocumentViewport::GpuDiagStats diagMarker0 = gpuDiagOf(viewport.get());
    const int beforeMarker = layer->strokeCount();
    QVector<double> markerSamples;
    const QVector<QPointF> markerPath = makePenPath(140.0, 600.0, 380.0, 32);
    const double markerCommitMs = playStroke(markerPath, true, &markerSamples);
    val.check(layer->strokeCount() == beforeMarker + 1,
              QStringLiteral("write: simulated marker stroke did not land on the page"));
    rec.add(QStringLiteral("write"), QStringLiteral("marker.sample"), fx.spec.name,
            QStringLiteral("ms"), markerSamples);
    rec.add(QStringLiteral("write"), QStringLiteral("marker.commit"), fx.spec.name,
            QStringLiteral("ms"), QVector<double>{markerCommitMs});
    printGpuDiagDelta("write.marker", qUtf8Printable(fx.spec.name), diagMarker0, gpuDiagOf(viewport.get()));

    // Eraser stroke across the first fixture stroke.
    viewport->setCurrentTool(ToolType::Eraser);
    viewport->setEraserSize(24.0);
    pumpEvents();
    const DocumentViewport::GpuDiagStats diagEraser0 = gpuDiagOf(viewport.get());
    const quint64 digestBefore = layerDigest(layer);
    // Sweep across the middle of the page where every profile has strokes,
    // well away from any top/bottom overlay widgets.
    const QPointF eraseCenter(qBound(120.0, page->size.width() * 0.35, page->size.width() - 120.0),
                              qBound(140.0, page->size.height() * 0.5, page->size.height() - 140.0));
    QVector<QPointF> erasePath;
    for (int i = 0; i < 24; ++i) {
        const qreal t = qreal(i) / 23.0;
        erasePath.append(QPointF(eraseCenter.x() - 80.0 + t * 160.0,
                                 eraseCenter.y()));
    }
    QVector<double> eraserSamples;
    const double eraserCommitMs = playStroke(erasePath, true, &eraserSamples);
    const quint64 digestAfter = layerDigest(layer);
    if (digestAfter == digestBefore) {
        val.warn(QStringLiteral("write: simulated eraser stroke did not change strokes"));
    }
    rec.add(QStringLiteral("write"), QStringLiteral("eraser.sample"), fx.spec.name,
            QStringLiteral("ms"), eraserSamples);
    rec.add(QStringLiteral("write"), QStringLiteral("eraser.commit"), fx.spec.name,
            QStringLiteral("ms"), QVector<double>{eraserCommitMs});
    printGpuDiagDelta("write.eraser", qUtf8Printable(fx.spec.name), diagEraser0, gpuDiagOf(viewport.get()));

    // Partial-eraser sweep: one continuous drag broken into fixed steps. The
    // per-step samples expose per-erase costs (e.g. a full GPU scene rebuild
    // after every move) that a single aggregate stroke number would hide.
    viewport->setEraserMode(DocumentViewport::EraserMode::Partial);
    viewport->setEraserSize(24.0);
    pumpEvents();
    const DocumentViewport::GpuDiagStats diagSweep0 = gpuDiagOf(viewport.get());
    const quint64 sweepDigestBefore = layerDigest(layer);
    const int sweepSteps = 16;
    QVector<QPointF> sweepPath;
    sweepPath.reserve(sweepSteps + 1);
    for (int i = 0; i <= sweepSteps; ++i) {
        const qreal t = qreal(i) / qreal(sweepSteps);
        sweepPath.append(QPointF(page->size.width() * (0.15 + 0.7 * t),
                                 page->size.height() * (0.25 + 0.5 * t)));
    }
    QVector<double> sweepSamples;
    QElapsedTimer sweepTimer;
    sweepTimer.start();
    sendMouse(viewport.get(), QEvent::MouseButtonPress,
              vpPoint(sweepPath.first()), Qt::LeftButton, Qt::LeftButton);
    pumpEvents();
    for (int i = 1; i < sweepPath.size(); ++i) {
        sweepTimer.start();
        sendMouse(viewport.get(), QEvent::MouseMove,
                  vpPoint(sweepPath[i]), Qt::NoButton, Qt::LeftButton);
        pumpEvents();
        sweepSamples.append(sweepTimer.nsecsElapsed() / 1e6);
    }
    sweepTimer.start();
    sendMouse(viewport.get(), QEvent::MouseButtonRelease,
              vpPoint(sweepPath.last()), Qt::LeftButton, Qt::NoButton);
    pumpEvents();
    const double sweepCommitMs = sweepTimer.nsecsElapsed() / 1e6;
    if (layerDigest(layer) == sweepDigestBefore) {
        val.warn(QStringLiteral("write: partial eraser sweep did not change strokes"));
    }
    rec.add(QStringLiteral("write"), QStringLiteral("eraser.sweep"), fx.spec.name,
            QStringLiteral("ms"), sweepSamples,
            QJsonObject{{QStringLiteral("steps"), sweepSteps}});
    rec.add(QStringLiteral("write"), QStringLiteral("eraser.sweepCommit"), fx.spec.name,
            QStringLiteral("ms"), QVector<double>{sweepCommitMs});
    printGpuDiagDelta("write.eraserSweep", qUtf8Printable(fx.spec.name),
                      diagSweep0, gpuDiagOf(viewport.get()));
    viewport->setEraserMode(DocumentViewport::EraserMode::Normal);
    pumpEvents();

    viewport.reset();
    pumpEvents();
}

void runToolsSuite(const Fixture& fx, Recorder& rec, Validation& val,
                   RunContext&)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("tools: load failed"));
    if (!doc) {
        return;
    }
    auto viewport = createViewport(doc.get());

    const QVector<ToolType> tools = {
        ToolType::Pen, ToolType::Marker, ToolType::Eraser,
        ToolType::Highlighter, ToolType::Lasso, ToolType::ObjectSelect,
        ToolType::Pan, ToolType::Laser
    };
    const DocumentViewport::GpuDiagStats diagSwitch0 = gpuDiagOf(viewport.get());
    QVector<double> switchSamples;
    for (int cycle = 0; cycle < 3; ++cycle) {
        for (ToolType tool : tools) {
            QElapsedTimer timer;
            timer.start();
            viewport->setCurrentTool(tool);
            pumpEvents();
            switchSamples.append(timer.nsecsElapsed() / 1e6);
        }
    }
    rec.add(QStringLiteral("tools"), QStringLiteral("switch"), fx.spec.name,
            QStringLiteral("ms"), switchSamples);
    printGpuDiagDelta("tools.switch", qUtf8Printable(fx.spec.name), diagSwitch0, gpuDiagOf(viewport.get()));

    const DocumentViewport::GpuDiagStats diagStyle0 = gpuDiagOf(viewport.get());
    QVector<double> styleSamples;
    auto measure = [&](const std::function<void()>& fn) {
        QElapsedTimer timer;
        timer.start();
        fn();
        pumpEvents();
        styleSamples.append(timer.nsecsElapsed() / 1e6);
    };
    for (int cycle = 0; cycle < 3; ++cycle) {
        measure([&]() { viewport->setPenColor(QColor(10, 20, 30)); });
        measure([&]() { viewport->setPenThickness(4.0); });
        measure([&]() { viewport->setMarkerColor(QColor(255, 235, 59)); });
        measure([&]() { viewport->setMarkerThickness(18.0); });
        measure([&]() { viewport->setEraserSize(24.0); });
    }
    rec.add(QStringLiteral("tools"), QStringLiteral("style"), fx.spec.name,
            QStringLiteral("ms"), styleSamples);
    printGpuDiagDelta("tools.style", qUtf8Printable(fx.spec.name), diagStyle0, gpuDiagOf(viewport.get()));

    viewport.reset();
    pumpEvents();
}

void runEditSuite(const Fixture& fx, Recorder& rec, Validation& val,
                  RunContext&)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("edit: load failed"));
    if (!doc) {
        return;
    }
    auto viewport = createViewport(doc.get());
    viewport->setCurrentTool(ToolType::Pen);
    viewport->setPenColor(QColor(20, 20, 20));
    viewport->setPenThickness(3.0);
    pumpEvents();

    const QPointF origin = viewport->pagePosition(0);
    auto vpPoint = [&](const QPointF& pageLocal) {
        return viewport->documentToViewport(origin + pageLocal);
    };
    auto drawQuick = [&](int idx) {
        const QVector<QPointF> path = makePenPath(120.0, 240.0 + qreal(idx) * 65.0,
                                                  320.0, 14);
        sendMouse(viewport.get(), QEvent::MouseButtonPress, vpPoint(path.first()),
                  Qt::LeftButton, Qt::LeftButton);
        pumpEvents();
        for (int i = 1; i < path.size(); ++i) {
            sendMouse(viewport.get(), QEvent::MouseMove, vpPoint(path[i]),
                      Qt::NoButton, Qt::LeftButton);
            pumpEvents();
        }
        sendMouse(viewport.get(), QEvent::MouseButtonRelease, vpPoint(path.last()),
                  Qt::LeftButton, Qt::NoButton);
        pumpEvents();
    };

    const int strokeCount = 6;
    for (int i = 0; i < strokeCount; ++i) {
        drawQuick(i);
    }
    val.check(viewport->canUndo(), QStringLiteral("edit: undo stack is empty after drawing"));

    QVector<double> undoSamples;
    for (int i = 0; i < 5; ++i) {
        QElapsedTimer timer;
        timer.start();
        viewport->undo();
        pumpEvents();
        undoSamples.append(timer.nsecsElapsed() / 1e6);
    }
    QVector<double> redoSamples;
    for (int i = 0; i < 5; ++i) {
        QElapsedTimer timer;
        timer.start();
        viewport->redo();
        pumpEvents();
        redoSamples.append(timer.nsecsElapsed() / 1e6);
    }
    rec.add(QStringLiteral("edit"), QStringLiteral("undo"), fx.spec.name,
            QStringLiteral("ms"), undoSamples);
    rec.add(QStringLiteral("edit"), QStringLiteral("redo"), fx.spec.name,
            QStringLiteral("ms"), redoSamples);

    viewport.reset();
    pumpEvents();
}

void runSaveSuite(const Fixture& fx, Recorder& rec, Validation& val,
                  RunContext& ctx)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("save: load failed"));
    if (!doc) {
        return;
    }
    // Bundles are lazily loaded: touch page 0 so it is in memory before
    // savePage(0) measures writing it back (savePage refuses unloaded pages).
    val.check(doc->page(0) != nullptr, QStringLiteral("save: page 0 did not load"));

    QVector<double> pageSamples;
    for (int r = 0; r < 3; ++r) {
        doc->markPageDirty(0);
        QElapsedTimer timer;
        timer.start();
        const bool ok = doc->savePage(0);
        pageSamples.append(timer.nsecsElapsed() / 1e6);
        val.check(ok, QStringLiteral("save: Document::savePage(0) failed"));
    }
    rec.add(QStringLiteral("save"), QStringLiteral("page"), fx.spec.name,
            QStringLiteral("ms"), pageSamples);

    // saveBundle(newPath) writes a fresh directory tree: filesystem metadata
    // and cache state make the first call slower than steady state, so pay it
    // in an unrecorded warm-up and then report the p50 of >= 3 samples.
    {
        const QString warmupPath = QDir(ctx.tempRoot).filePath(
            QStringLiteral("saveas_%1_warmup.snb").arg(fx.spec.name));
        const bool ok = doc->saveBundle(warmupPath);
        val.check(ok, QStringLiteral("save: Document::saveBundle(saveAs warmup) failed"));
        QDir(warmupPath).removeRecursively();
    }

    const int saveAsReps = 3;
    QVector<double> saveAsSamples;
    saveAsSamples.reserve(saveAsReps);
    QString savedPath;
    qint64 savedBytes = 0;
    for (int r = 0; r < saveAsReps; ++r) {
        const QString path = QDir(ctx.tempRoot).filePath(
            QStringLiteral("saveas_%1_%2.snb").arg(fx.spec.name).arg(r));
        QElapsedTimer timer;
        timer.start();
        const bool ok = doc->saveBundle(path);
        saveAsSamples.append(timer.nsecsElapsed() / 1e6);
        val.check(ok, QStringLiteral("save: Document::saveBundle(saveAs) failed"));
        savedPath = path;
        savedBytes = directoryBytes(path);
    }
    rec.add(QStringLiteral("save"), QStringLiteral("saveAs"), fx.spec.name,
            QStringLiteral("ms"), saveAsSamples,
            QJsonObject{{QStringLiteral("bytes"), double(savedBytes)}});

    if (!savedPath.isEmpty()) {
        QVector<double> overwriteSamples;
        for (int r = 0; r < 3; ++r) {
            doc->markModified();
            QElapsedTimer timer;
            timer.start();
            const bool ok = doc->saveBundle(savedPath);
            overwriteSamples.append(timer.nsecsElapsed() / 1e6);
            val.check(ok, QStringLiteral("save: Document::saveBundle(overwrite) failed"));
        }
        rec.add(QStringLiteral("save"), QStringLiteral("overwrite"), fx.spec.name,
                QStringLiteral("ms"), overwriteSamples);
    }
}

void runExportSuite(const Fixture& fx, Recorder& rec, Validation& val,
                    RunContext& ctx)
{
    std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
    val.check(doc != nullptr, QStringLiteral("export: load failed"));
    if (!doc) {
        return;
    }

#ifdef SPEEDYNOTE_MUPDF_EXPORT
    {
        const QString outPath = QDir(ctx.tempRoot).filePath(
            QStringLiteral("export_%1.pdf").arg(fx.spec.name));
        MuPdfExporter exporter;
        exporter.setDocument(doc.get());
        PdfExportOptions options;
        options.outputPath = outPath;
        options.dpi = 150;
        QElapsedTimer timer;
        timer.start();
        const PdfExportResult result = exporter.exportPdf(options);
        const double ms = timer.nsecsElapsed() / 1e6;
        val.check(result.success, QStringLiteral("export: MuPdfExporter failed: %1")
                      .arg(result.errorMessage));
        rec.add(QStringLiteral("export"), QStringLiteral("pdf.direct"), fx.spec.name,
                QStringLiteral("ms"), QVector<double>{ms},
                QJsonObject{{QStringLiteral("pages"), result.pagesExported},
                            {QStringLiteral("bytes"), double(result.fileSizeBytes)}});
    }

    {
        BatchOps::ExportPdfOptions options;
        options.outputPath = QDir(ctx.tempRoot).filePath(
            QStringLiteral("batch_%1.pdf").arg(fx.spec.name));
        options.dpi = 150;
        options.overwrite = true;
        QElapsedTimer timer;
        timer.start();
        const BatchOps::BatchResult result = BatchOps::exportPdfBatch({fx.dirPath}, options);
        const double ms = timer.nsecsElapsed() / 1e6;
        val.check(result.successCount == 1, QStringLiteral("export: exportPdfBatch failed"));
        const int pages = result.results.isEmpty() ? 0 : result.results.first().pagesProcessed;
        rec.add(QStringLiteral("export"), QStringLiteral("pdf.batch"), fx.spec.name,
                QStringLiteral("ms"), QVector<double>{ms},
                QJsonObject{{QStringLiteral("pages"), pages},
                            {QStringLiteral("bytes"), double(result.totalOutputSize)}});
    }
#else
    val.warn(QStringLiteral("export: MuPDF export not compiled in; PDF metrics skipped"));
#endif

    {
        BatchOps::ExportSnbxOptions options;
        options.outputPath = QDir(ctx.tempRoot).filePath(
            QStringLiteral("package_%1.snbx").arg(fx.spec.name));
        options.overwrite = true;
        QElapsedTimer timer;
        timer.start();
        const BatchOps::BatchResult result = BatchOps::exportSnbxBatch({fx.dirPath}, options);
        const double ms = timer.nsecsElapsed() / 1e6;
        val.check(result.successCount == 1, QStringLiteral("export: exportSnbxBatch failed"));
        rec.add(QStringLiteral("export"), QStringLiteral("snbx"), fx.spec.name,
                QStringLiteral("ms"), QVector<double>{ms},
                QJsonObject{{QStringLiteral("bytes"), double(result.totalOutputSize)}});
    }
}

void runMemorySuite(const Fixture& fx, Recorder& rec, Validation& val,
                    RunContext&)
{
    // Repeated open → visit pages → close cycles reveal page-cache or
    // GPU-tile leaks that a single pass cannot distinguish from one-time
    // allocator growth.
    const int cycles = 3;
    QVector<double> openMs;
    QVector<double> closeMs;
    QVector<double> jumpMs;
    QVector<double> rssLoaded;
    QVector<double> rssAfterJump;
    QVector<double> rssAfterClose;
    QVector<double> rssDelta;

    for (int c = 0; c < cycles; ++c) {
        const double rssBefore = currentRssMb();
        QElapsedTimer timer;
        timer.start();
        std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
        val.check(doc != nullptr, QStringLiteral("memory: load failed"));
        if (!doc) {
            break;
        }
        auto viewport = createViewport(doc.get());
        openMs.append(timer.nsecsElapsed() / 1e6);
        rssLoaded.append(currentRssMb());

        timer.start();
        for (int k = 0; k < 5; ++k) {
            const int pageIdx = (fx.spec.pages - 1) * k / 4;
            viewport->scrollToPage(pageIdx);
            pumpEvents();
        }
        jumpMs.append(timer.nsecsElapsed() / 1e6);
        rssAfterJump.append(currentRssMb());

        timer.start();
        viewport.reset();
        doc.reset();
        pumpEvents();
        closeMs.append(timer.nsecsElapsed() / 1e6);
        const double rssEnd = currentRssMb();
        rssAfterClose.append(rssEnd);
        rssDelta.append(rssEnd - rssBefore);
    }

    const QJsonObject extra = fixtureExtra(fx);
    rec.add(QStringLiteral("memory"), QStringLiteral("cycle.open"), fx.spec.name,
            QStringLiteral("ms"), openMs, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("jump.traverse"), fx.spec.name,
            QStringLiteral("ms"), jumpMs, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("cycle.close"), fx.spec.name,
            QStringLiteral("ms"), closeMs, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("rss.loaded"), fx.spec.name,
            QStringLiteral("MB"), rssLoaded, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("rss.afterJump"), fx.spec.name,
            QStringLiteral("MB"), rssAfterJump, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("rss.afterClose"), fx.spec.name,
            QStringLiteral("MB"), rssAfterClose, extra);
    rec.add(QStringLiteral("memory"), QStringLiteral("rss.delta"), fx.spec.name,
            QStringLiteral("MB"), rssDelta, extra);

    if (rssDelta.size() >= 3 && rssDelta.last() > 32.0) {
        val.warn(QStringLiteral(
            "memory: RSS grew %.1f MB over an open/close cycle on '%s'")
                     .arg(rssDelta.last()).arg(fx.spec.name));
    }
}

void runCloseSuite(const Fixture& fx, Recorder& rec, Validation& val,
                   RunContext&)
{
    const int reps = 2;
    QVector<double> viewportDestroySamples;
    QVector<double> documentDestroySamples;
    for (int r = 0; r < reps; ++r) {
        std::unique_ptr<Document> doc = Document::loadBundle(fx.dirPath);
        val.check(doc != nullptr, QStringLiteral("close: load failed"));
        if (!doc) {
            break;
        }
        auto viewport = createViewport(doc.get());
        {
            QElapsedTimer timer;
            timer.start();
            viewport.reset();
            pumpEvents();
            viewportDestroySamples.append(timer.nsecsElapsed() / 1e6);
        }
        {
            QElapsedTimer timer;
            timer.start();
            doc.reset();
            pumpEvents();
            documentDestroySamples.append(timer.nsecsElapsed() / 1e6);
        }
    }
    rec.add(QStringLiteral("close"), QStringLiteral("viewport"), fx.spec.name,
            QStringLiteral("ms"), viewportDestroySamples);
    rec.add(QStringLiteral("close"), QStringLiteral("document"), fx.spec.name,
            QStringLiteral("ms"), documentDestroySamples);
}

} // namespace

// ============================================================================
// Entry points
// ============================================================================

namespace Bench {

bool isBenchmarkInvocation(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--benchmark")
            || arg.startsWith(QLatin1String("--benchmark="))) {
            return true;
        }
    }
    return false;
}

int run(int argc, char** argv)
{
    const Options options = parseOptions(argc, argv);

    // Enable optional phase diagnostics (PDF/SNBX export breakdowns) for
    // benchmark runs only; normal app runs keep them off.
    qputenv("SPEEDYNOTE_BENCH_DIAG", "1");

    // Keep benchmark runs deterministic and isolated from the user's real
    // settings (matches what the unit tests do).
    QStandardPaths::setTestModeEnabled(true);

    QTemporaryDir tempDir(QDir(QDir::tempPath()).filePath(
        QStringLiteral("speedynote-bench-XXXXXX")));
    if (!tempDir.isValid()) {
        fprintf(stderr, "benchmark: could not create temporary directory\n");
        return 2;
    }

    RunContext ctx;
    ctx.tempRoot = tempDir.path();

    QVector<ProfileSpec> catalog = profileCatalog();
    QStringList knownProfiles;
    for (const ProfileSpec& spec : catalog) {
        knownProfiles.append(spec.name);
    }
    QStringList wantedProfiles = options.profiles;
    if (wantedProfiles.isEmpty()) {
        for (const ProfileSpec& spec : catalog) {
            if (!spec.largeScale) {
                wantedProfiles.append(spec.name);
            }
        }
    }
    for (const QString& name : wantedProfiles) {
        if (!knownProfiles.contains(name)) {
            fprintf(stderr, "benchmark: unknown profile '%s' (known: %s)\n",
                    qUtf8Printable(name),
                    qUtf8Printable(knownProfiles.join(QLatin1String(", "))));
            return 2;
        }
    }

    const QStringList knownSuites = {
        QStringLiteral("open"), QStringLiteral("scroll"), QStringLiteral("zoom"),
        QStringLiteral("write"), QStringLiteral("tools"), QStringLiteral("edit"),
        QStringLiteral("save"), QStringLiteral("export"), QStringLiteral("close"),
        QStringLiteral("memory")
    };
    QStringList suites = options.suites;
    if (suites.isEmpty()) {
        suites = knownSuites;
    } else if (suites.contains(QStringLiteral("all"))) {
        suites = knownSuites;
    }
    for (const QString& suite : suites) {
        if (!knownSuites.contains(suite)) {
            fprintf(stderr, "benchmark: unknown suite '%s'\n", qUtf8Printable(suite));
            return 2;
        }
    }

    QElapsedTimer totalTimer;
    totalTimer.start();

    Recorder recorder;
    Validation validation;

    // Fixtures are built once per profile (saved bundles are reused by every
    // suite; setup time is not part of the reported metrics).
    QVector<Fixture> fixtures;
    for (const ProfileSpec& spec : catalog) {
        if (!wantedProfiles.contains(spec.name)) {
            continue;
        }
        Fixture fx;
        QString error;
        printf("[BENCH] building fixture '%s'...\n", qUtf8Printable(spec.name));
        fflush(stdout);
        if (!buildFixture(spec, ctx.tempRoot, &fx, &error)) {
            fprintf(stderr, "benchmark: fixture '%s' failed: %s\n",
                    qUtf8Printable(spec.name), qUtf8Printable(error));
            return 2;
        }
        printf("[BENCH] fixture '%s': %d pages, %d strokes, %d textboxes, %d images, %lld bytes\n",
               qUtf8Printable(fx.spec.name), fx.spec.pages, fx.totalStrokes,
               fx.totalTextBoxes, fx.totalImages, (long long)fx.bytes);
        fflush(stdout);
        fixtures.append(fx);
    }

    // One-time process warm-up: the very first DocumentViewport creation pays
    // global initialisation costs (font database, Qt Quick/RHI scene graph,
    // first paint pipeline). Do it outside every measured stage so `light`
    // (which runs first) does not absorb them.
    if (!fixtures.isEmpty()) {
        std::unique_ptr<Document> warmDoc = Document::loadBundle(fixtures.first().dirPath);
        if (warmDoc) {
            auto warmViewport = createViewport(warmDoc.get());
            warmViewport.reset();
            pumpEvents();
        }
    }

    for (const Fixture& fx : fixtures) {
        if (suites.contains(QStringLiteral("open"))) {
            runOpenSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("scroll"))) {
            runScrollSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("zoom"))) {
            runZoomSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("write"))) {
            runWriteSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("tools"))) {
            runToolsSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("edit"))) {
            runEditSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("save"))) {
            runSaveSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("export"))) {
            runExportSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("close"))) {
            runCloseSuite(fx, recorder, validation, ctx);
        }
        if (suites.contains(QStringLiteral("memory"))) {
            runMemorySuite(fx, recorder, validation, ctx);
        }
    }

    const double totalMs = totalTimer.nsecsElapsed() / 1e6;

    QJsonObject meta;
    meta.insert(QStringLiteral("schema"), 1);
    meta.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    meta.insert(QStringLiteral("app_version"), QString::fromLatin1(APP_VERSION));
    meta.insert(QStringLiteral("app_build"), QString::fromLatin1(APP_BUILD));
    meta.insert(QStringLiteral("qt_version"), QString::fromLatin1(qVersion()));
    meta.insert(QStringLiteral("os"), QSysInfo::prettyProductName());
    meta.insert(QStringLiteral("kernel"), QSysInfo::kernelVersion());
    meta.insert(QStringLiteral("cpu_arch"), QSysInfo::currentCpuArchitecture());
    meta.insert(QStringLiteral("cpu_cores"), QThread::idealThreadCount());
#ifdef QT_NO_DEBUG
    meta.insert(QStringLiteral("build_type"), QStringLiteral("release"));
#else
    meta.insert(QStringLiteral("build_type"), QStringLiteral("debug"));
#endif
    meta.insert(QStringLiteral("viewport_logical"),
                QJsonArray{kViewportW, kViewportH});
    meta.insert(QStringLiteral("device_pixel_ratio"), 1.0);
    QJsonObject env;
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), envText("QT_QPA_PLATFORM"));
    env.insert(QStringLiteral("SPEEDYNOTE_GPU"), envText("SPEEDYNOTE_GPU"));
    env.insert(QStringLiteral("QT_QUICK_BACKEND"), envText("QT_QUICK_BACKEND"));
    env.insert(QStringLiteral("QSG_RHI_BACKEND"), envText("QSG_RHI_BACKEND"));
    env.insert(QStringLiteral("GITHUB_SHA"), envText("GITHUB_SHA"));
    env.insert(QStringLiteral("RUNNER_OS"), envText("RUNNER_OS"));
    meta.insert(QStringLiteral("env"), env);
#if defined(SPEEDYNOTE_GPU_DEFAULT_ON) && SPEEDYNOTE_GPU_DEFAULT_ON
    meta.insert(QStringLiteral("gpu_default_on"), true);
#else
    meta.insert(QStringLiteral("gpu_default_on"), false);
#endif
    meta.insert(QStringLiteral("gpu_active_observed"), ctx.gpuActive);
    meta.insert(QStringLiteral("peak_rss_mb"), peakRssMb());
    meta.insert(QStringLiteral("run_wall_ms"), totalMs);

    QJsonObject profiles;
    for (const Fixture& fx : fixtures) {
        profiles.insert(fx.spec.name, fixtureExtra(fx));
    }
    meta.insert(QStringLiteral("profiles"), profiles);

    QJsonArray warnings;
    for (const QString& warning : validation.warnings()) {
        warnings.append(warning);
    }
    QJsonArray failures;
    for (const QString& failure : validation.failures()) {
        failures.append(failure);
    }

    QJsonObject root;
    root.insert(QStringLiteral("meta"), meta);
    root.insert(QStringLiteral("results"), recorder.toJson());
    root.insert(QStringLiteral("warnings"), warnings);
    root.insert(QStringLiteral("validation_failures"), failures);

    const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (!options.outPath.isEmpty()) {
        QFile file(options.outPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || file.write(json) != json.size()) {
            fprintf(stderr, "benchmark: could not write %s\n", qUtf8Printable(options.outPath));
            return 2;
        }
        printf("[BENCH] wrote %s\n", qUtf8Printable(options.outPath));
    }

    printf("[BENCH] meta: gpu_active_observed=%s peak_rss_mb=%.1f "
           "gpu_default_on=%s build_type=%s\n",
           ctx.gpuActive ? "true" : "false", peakRssMb(),
#if defined(SPEEDYNOTE_GPU_DEFAULT_ON) && SPEEDYNOTE_GPU_DEFAULT_ON
           "true",
#else
           "false",
#endif
#ifdef QT_NO_DEBUG
           "release");
#else
           "debug");
#endif
    fflush(stdout);

    printf("[BENCH] done: %d rows, wall=%.1fms, gpuActive=%s, peakRss=%.1fMB, failures=%d, warnings=%d\n",
           int(recorder.toJson().size()), totalMs,
           ctx.gpuActive ? "true" : "false", peakRssMb(),
           int(validation.failures().size()), int(validation.warnings().size()));
    fflush(stdout);

    return validation.failures().isEmpty() ? 0 : 1;
}

} // namespace Bench
