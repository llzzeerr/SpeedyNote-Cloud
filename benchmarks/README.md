# SpeedyNote 端到端 Benchmark

SpeedyNote 的核心卖点是**高性能、低延迟**。本目录的 benchmark 把完整用户流程
（打开 → 滚动/缩放 → 写字 → 切工具 → 撤销/重做 → 保存 → 导出 → 关闭）变成可重复、
可对比的数字，任何改动（无论谁写、哪个 AI 写）都应先在相同环境下跑一遍，用数据说话。

> 原则：**没有 benchmark 对比的“优化”不算优化；没有数据支撑的改动不合并。**
> 改动性能敏感路径（`DocumentViewport`、`renderPage`、`VectorLayer`、GPU 合成、
> 保存/导出）时，至少对比 `standard` profile 的 `write/*`、`scroll/*`、`zoom/*`、
> `open/*` 和 `export/*`。

## 快速开始

```bash
# 完整基准（light + standard + heavy 三档，9 个 suite），输出 JSON
speedynote --benchmark --benchmark-out bench.json

# 只跑若干 suite / 档位（逗号分隔）
speedynote --benchmark=open,write,tools --benchmark-profiles=light,standard
speedynote --benchmark=all --benchmark-out bench.json

# CPU / GPU 对比（Linux 无显示器时用 offscreen 平台）
QT_QPA_PLATFORM=offscreen SPEEDYNOTE_GPU=0 speedynote --benchmark --benchmark-out bench-cpu.json
QT_QPA_PLATFORM=offscreen SPEEDYNOTE_GPU=1 speedynote --benchmark --benchmark-out bench-gpu.json
```

- `--benchmark` / `--benchmark=<suites>`：启用基准；suite 名见下表，支持 `all`。
- `--benchmark-profiles=<light,standard,heavy>`：选择场景档位，默认全部。
- `--benchmark-out <path>`：把完整结果写成 JSON（stdout 始终打印 `[BENCH]` 行）。
- 退出码：`0` 全部通过；`1` 有校验失败（功能回归，例如笔画没落到页面上）；
  `2` 参数错误 / 临时目录或 fixture 构建失败。

基准以 `QStandardPaths::setTestModeEnabled(true)` 隔离用户配置，所有临时文件都在
`QTemporaryDir`（`speedynote-bench-XXXXXX`）中，结束后自动清理，不改动真实笔记本。

## 场景档位（profiles）

同一档位的 fixture 由固定种子的 LCG 生成，内容稳定、可重复；fixture 构建耗时不计入
指标（每个档位只构建一次，被所有 suite 复用）。

| profile  | 页数 | 每页笔画 | 每页文本框 | 图片 | 背景                      | bundle 大小（记录在 JSON） |
|----------|-----:|---------:|-----------:|-----:|---------------------------|---------------------------|
| `light`  | 3    | 20       | 1          | 1    | 按页轮换 None/Lines/Grid  | 见 `meta.profiles`        |
| `standard` | 12 | 100      | 3          | 4    | 同上                      | 同上                      |
| `heavy`  | 20   | 240      | 5          | 8    | 同上                      | 同上                      |

页面尺寸 816×1056 逻辑像素；视口固定 1280×800 逻辑像素，`SingleColumn`，初始 zoom 1.0，
`Qt::WA_DontShowOnScreen`（不弹真实窗口，但走完整的 show/paint 路径）。在开始所有测量前
会先做一次不记录的 warm-up（一次性字体/Quick/绘制管线初始化），避免 `light` 档位
（最先运行）吸收进程级初始化成本。

## Suite 与指标

所有指标单位均为 **毫秒（ms）**，每行包含 `n / mean / p50 / p95 / max`（JSON 另有 `total`）。
每个样本都覆盖“操作 + 事件泵 + 可见重绘完成”（`processEvents` ×2 + `DeferredDelete`），
不是只测函数入口耗时。**每帧像素成本取决于当前档位**，跨档位不可直接比较，跨构建配置
（Debug/Release）也不可直接比较。

| suite   | stage                                      | 测量内容 |
|---------|--------------------------------------------|----------|
| `open`  | `load.bundle`                              | `Document::loadBundle` 解析 manifest（bundle 是懒加载，页面内容要到首次访问才读） |
|         | `viewport.create`                          | 构造/显示 `DocumentViewport`（不含文档），多次采样取 p50 |
|         | `attach.firstPaint`                        | `setDocument` + 布局 + 首次完整绘制 |
|         | `repaint.full`                             | 文档已挂载后的整窗 `update()` 重绘 |
| `scroll`| `pan.step`                                 | 程序化 `setPanOffset` 每步平移 + 重绘（zoom 1.0；非 light 档另测 zoom 2.0） |
|         | `pageJump`                                 | 跨页跳转（pan 到第 3 页再回顶部）×3 |
|         | `resize`                                   | 视口尺寸变化 1100×760 / 1280×800 / 1024×720 / 1280×800 |
| `zoom`  | `step`                                     | zoom 序列 1.1→1.25→1.5→1.75→2.0→1.5→1.25→1.0→0.85→1.0 |
| `write` | `pen.sample`                               | 模拟鼠标按下/移动（每笔 40 个采样点），含每次移动后的重绘 |
|         | `pen.commit`                               | 抬笔提交（落笔存储、标记脏区、入撤销栈） |
|         | `pen.strokeTotal`                          | 单笔完整耗时（press + 所有 move + release） |
|         | `marker.sample` / `marker.commit`          | Marker 工具 32 点一笔 |
|         | `eraser.sample` / `eraser.commit`          | Eraser 工具 24 点横扫页面中部 |
| `tools` | `switch`                                   | 切换全部 8 种 `ToolType`，循环 3 轮 |
|         | `style`                                    | 改笔色/笔粗/荧光笔色/荧光笔粗/橡皮尺寸，循环 3 轮 |
| `edit`  | `undo` / `redo`                            | 画 6 笔后撤销 5 次、重做 5 次 |
| `save`  | `page`                                     | 单页 `savePage(0)`（先标脏） |
|         | `saveAs`                                   | 整本 `saveBundle(newPath)`：1 次不记录预热 + 3 次采样取 p50 |
|         | `overwrite`                                | 对同一目标覆盖保存 |
| `export`| `pdf.direct`                               | `MuPdfExporter::exportPdf`，150 DPI（未编译 MuPDF 时跳过并 WARN） |
|         | `pdf.batch`                                | `BatchOps::exportPdfBatch`，150 DPI |
|         | `snbx`                                     | `BatchOps::exportSnbxBatch` 打包为 `.snbx` |
| `close` | `viewport` / `document`                    | 销毁 viewport、销毁 Document |

### 校验（不是性能指标，是正确性护栏）

- `write`：模拟的 Pen/Marker 笔画必须真的落到当前图层（`strokeCount` 校验）；
  Eraser 扫过必须改变图层 digest，否则 WARN。
- `edit`：画完后撤销栈必须非空。
- `save` / `export`：`savePage` / `saveBundle` / batch 导出必须成功。
- 任何校验失败会打印 `[BENCH][FAIL] ...`、写入 JSON `validation_failures` 并让进程以
  `1` 退出（CI 会红）。

## 输出格式

stdout 每行一条记录（便于 `grep '^\[BENCH\]'` 或肉眼查看）：

```
[BENCH] write/pen.sample[standard] n=160 mean=1.234ms p50=1.101ms p95=2.345ms max=4.567ms extra={"samples_per_stroke":40,"strokes":4}
[BENCH] fixture 'standard': 12 pages, 1200 strokes, 36 textboxes, 4 images, 1234567 bytes
[BENCH] done: 123 rows, wall=12345.6ms, gpuActive=false, peakRss=123.4MB, failures=0, warnings=0
```

失败 / 警告分别以 `[BENCH][FAIL]` / `[BENCH][WARN]` 开头。

JSON 结构（schema 1）：

```json
{
  "meta": {
    "schema": 1,
    "timestamp": "2026-01-01T00:00:00Z",
    "app_version": "...", "app_build": "...",
    "qt_version": "...", "os": "...", "kernel": "...",
    "cpu_arch": "x86_64", "cpu_cores": 4, "build_type": "release",
    "viewport_logical": [1280, 800],
    "device_pixel_ratio": 1.0,
    "env": { "QT_QPA_PLATFORM": "...", "SPEEDYNOTE_GPU": "...",
             "QT_QUICK_BACKEND": "...", "QSG_RHI_BACKEND": "...",
             "GITHUB_SHA": "...", "RUNNER_OS": "..." },
    "gpu_default_on": true,
    "gpu_active_observed": false,
    "peak_rss_mb": 123.4,
    "run_wall_ms": 12345.6,
    "profiles": { "standard": { "pages": 12, "strokes": 1200, "textboxes": 36, "images": 4, "bundle_bytes": 1234567 } }
  },
  "results": [
    { "suite": "write", "stage": "pen.sample", "profile": "standard",
      "unit": "ms", "n": 160, "mean": 1.234, "p50": 1.101, "p95": 2.345,
      "max": 4.567, "total": 197.44, "extra": { } }
  ],
  "warnings": [],
  "validation_failures": []
}
```

`meta.gpu_active_observed` 记录运行期间首次打开的 viewport 是否真正启用了 GPU 合成
（`DocumentViewport::gpuCompositingActive()`）；若在 offscreen 等无 GPU 的场景图环境里
被回退为 CPU，该字段为 `false`，可据此判断这次结果实际测的是哪条路径。

`peak_rss_mb`：Linux 读 `/proc/self/status` 的 `VmHWM`，其他 Unix 用 `getrusage`，
Windows 用 `GetProcessMemoryInfo`（`PeakWorkingSetSize`，链接 `psapi`）。

## 口径与已知限制

- **同步重绘**：样本包含 `processEvents`，因此测得的是“同步完成一次可见更新”的耗时；
  异步的 scroll settle 定时器（150ms 后触发的缓存预热/瓦片清理）**不在样本内**，
  它会在下一次事件泵时执行，可能落到后续样本里。这是为了稳定性做的取舍。
- `scroll/pan.step` 是程序化 `setPanOffset`，不注入真实滚轮事件；`pageJump` 直接跳到
  目标页原点。
- `write` 用 `QMouseEvent` 模拟（非触控/压感笔），走的是与真实鼠标相同的
  `mousePressEvent/mouseMoveEvent/mouseReleaseEvent` 路径；不覆盖触控手势快速路径。
- 未覆盖：PDF 背景页、暗色模式、双栏布局、edgeless 模式（edgeless 永不启用 GPU）、
  `MainWindow`/Launcher 层级 GUI 流程（依赖完整 UI 状态，不适合 headless CI）。
  新增这些场景时请按下面的方法扩展。
- Debug 与 Release 的数字不可混比；不同 runner/CPU 也不可混比绝对值。**只对比同一
  workflow、同一 runner 标签、同一构建配置下的两次运行。**
- 在 Linux offscreen 平台上 Qt Quick 场景图可能无法初始化，GPU 路径会按运行期回退
  逻辑落到 CPU 并在日志中说明；真实 GPU 帧时间需在桌面真机（Metal/D3D11/OpenGL）
  或带 GPU 的 runner 上运行同一命令获得。

## 对比两次结果

按 `(suite, stage, profile, extra 中的区分字段)` 对齐两份 JSON，比较 `mean` / `p95`：

```python
import json, sys

def key_of(r):
    extra = r.get("extra") or {}
    # 只把“区分子场景”的字段放进 key（例如 pan.step 的 zoom）；
    # 不要用整个 extra（bytes 等随运行略有变化，会导致对不上）。
    return (r["suite"], r["stage"], r["profile"], extra.get("zoom"))

def load(path):
    data = json.load(open(path))
    rows = {}
    for r in data["results"]:
        rows[key_of(r)] = r
    return data, rows

base, b = load(sys.argv[1])
head, h = load(sys.argv[2])
print(f"base={base['meta']['app_build']} head={head['meta']['app_build']}")
for key in sorted(set(b) & set(h), key=lambda t: tuple(str(x) for x in t)):
    bm, hm = b[key]["mean"], h[key]["mean"]
    bp, hp = b[key]["p95"], h[key]["p95"]
    delta = (hm - bm) / bm * 100 if bm else 0.0
    flag = "  <-- REGRESSION" if delta > 10 else ("  (faster)" if delta < -10 else "")
    extra = f" zoom={key[3]}" if key[3] is not None else ""
    print(f"{key[0]}/{key[1]}[{key[2]}]{extra}: mean {bm:.3f} -> {hm:.3f} ({delta:+.1f}%)  p95 {bp:.3f} -> {hp:.3f}{flag}")
```

基线数据保存在 `benchmarks/baseline/` 下：

- `linux-offscreen-efe6603/`：首个基线（含 CPU/GPU 两份 JSON、日志、`SUMMARY.md`，以及
  逐行审计用的 `REPORT.html`；HTML 由 `python3 benchmarks/render_report.py <baseline-dir>`
  生成，自包含无外部依赖）。
- `linux-offscreen-7088926/`：opt1–opt6 优化后的基线（CPU/GPU JSON、日志、`SUMMARY.md`，
  总体 GPU wall 7.58s→3.74s、CPU 5.40s→4.06s，RSS 122.1→119.7 / 96.2→90.2 MB）。
- `linux-offscreen-783d37d/`：opt1–opt9 优化后的基线（CPU/GPU JSON、日志、`SUMMARY.md`，
  总体 GPU wall 7.58s→3.60s、CPU 5.40s→3.99s，RSS 122.1→119.1 / 96.2→90.1 MB）。
- `linux-offscreen-35438a3/`：opt10–opt13 优化后的基线（CPU/GPU JSON、日志、`SUMMARY.md`；
  修复共享瓦片引用计数、瓦片组光栅缓冲有界池 `GpuRasterPool`、可写瓦片直接写入池缓冲
  `makeGpuTileWritable`、分带并行阈值 48→24 与诊断 `tileSetupMs`/`tileEditMs`；
  同功能快跑 GPU wall 3.31s、CPU 3.79s、RSS 119.1→104.1 MB，归档跑在慢机上以
  GPU/CPU 比值与诊断为准），后续对比以该目录为 base。
- `linux-offscreen-851b142/`：opt16–opt24 导出路径优化后的基线（CPU/GPU JSON、日志、`SUMMARY.md`；
  `PdfContentWriter` 批量写入与 `PdfExportDiag`/`SnbxExportDiag` 诊断；PDF 页面流并行预压缩
  + `pdf_save_document` 直出、zlib level 1、容器 `reserve`；SNBX 成员并行 raw deflate 后
  带 `MZ_ZIP_FLAG_COMPRESSED_DATA` 写入；`BackgroundPageStreamCompressor` 后台压缩与页面
  构建重叠、`Document::prewarmPageJson` 预热页面 JSON、小文档跳过线程/预热、压缩后即时
  释放原始流缓冲；PDF heavy 1015.62→135.95 ms、SNBX heavy 409.97→60.28 ms、PDF standard
  250.99→40.20 ms；GPU RSS 106.0→116.8 MB、CPU RSS 89.9→95.8 MB），后续对比以该目录为 base。

## 在 CI 中运行

`.github/workflows/benchmark.yml` 每次向 `feat/**` / `fix/**` / `main` push 或手动触发时，
在 `ubuntu-24.04`、`macos-latest`、`windows-latest` 上分别以 Release
（`SPEEDYNOTE_GPU_DEFAULT_ON=ON`）构建并运行两次：

1. `SPEEDYNOTE_GPU=0`：纯 CPU 基线（`benchmark-cpu.json`）；
2. 构建默认（GPU 开启）：`benchmark-gpu.json`，用 `meta.gpu_active_observed` 判断是否
   真正走了 GPU 路径。

结果 JSON 与日志作为 `benchmark-<os>-<sha>` artifact 保留 30 天，并写入 job summary
（含 `gpu_active_observed` / `peak_rss_mb`）。

## 如何扩展

1. 在 `source/bench/BenchmarkRunner.cpp` 增加 `runXxxSuite(const Fixture&, Recorder&,
   Validation&, RunContext&)`；每个测量点用 `QElapsedTimer` + `pumpEvents()`，调用
   `rec.add(suite, stage, profile, "ms", samples, extra)`。
2. 在 `Bench::run` 的 `knownSuites` 与调度处注册；如需新场景档位，修改
   `profileCatalog()`（保持已有档位内容不变，否则历史数据不可比）。
3. 涉及正确性的行为加 `val.check` / `val.warn`，不要只记录时间。
4. 更新本 README 的 suite 表，并在 `进度.txt` 记录基线数据与对比结论。
