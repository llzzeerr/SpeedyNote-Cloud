# 优化后基准：Linux offscreen Release（commit 851b142）

> 上一轮基线见 `../linux-offscreen-35438a3/`（opt10–opt13，GPU 渲染管线）；更早快照见 `../linux-offscreen-783d37d/`、`../linux-offscreen-7088926/` 与 `../linux-offscreen-efe6603/`（含完整 HTML 审计报告）。本目录是导出路径 opt16–opt24 优化后的结果快照，包含 `benchmark-cpu.json` / `benchmark-gpu.json` / 两份日志。

- 运行：GitHub Actions `SpeedyNote Benchmarks` run 52240455872（Ubuntu 24.04，Qt 6.4.2，Release，`SPEEDYNOTE_GPU_DEFAULT_ON=ON`，`QT_QPA_PLATFORM=offscreen`）
- 单测：`SpeedyNote Unit Tests` run 52240455893 success
- 校验：CPU/GPU 均 `validation_failures=[]`、`warnings=[]`（83 rows）；`meta.gpu_active_observed=true`
- 环境与基线相同（4 核 runner，llvmpipe 软件 GPU，绝对数字仅用于同环境前后对比）
- ⚠️ 本轮及此前 opt16–opt24 各次提交落在不同速度的 runner 上（同次代码 GPU wall 1.5–2.4 s、CPU wall 3.0–3.5 s 均有），因此跨提交对比请看耗时与 runner wall 的比值或同机对照；本表的基线列 `35438a3` 与归档列均为实测，GPU/CPU 同次运行比值最稳。

## 总体

| 指标 | 基线 CPU（35438a3） | 本轮 CPU | 基线 GPU（35438a3） | 本轮 GPU |
|---|---:|---:|---:|---:|
| 进程 wall (s) | 5.02 | 3.50 | 4.60 | 2.26 |
| peak RSS (MB) | 89.9 | 95.8 | 106.0 | 116.8 |

## 关键指标（mean，ms；CPU/GPU 均为本轮归档跑；对比列为上一轮基线 35438a3 GPU）

| suite/stage | profile | 基线GPU | 本轮CPU | 本轮GPU | GPU/CPU | 本轮GPU vs 基线GPU |
|---|---|---:|---:|---:|---:|---:|
| open/load.bundle | light | 0.05 | 0.05 | 0.04 | 0.78x | 0.89x |
| open/viewport.create | light | 3.80 | 1.84 | 3.53 | 1.91x | 0.93x |
| open/attach.firstPaint | light | 7.35 | 9.07 | 6.68 | 0.74x | 0.91x |
| open/repaint.full | light | 0.16 | 1.66 | 0.17 | 0.10x | 1.06x |
| scroll/pan.step | light | 0.51 | 0.77 | 0.51 | 0.67x | 1.02x |
| scroll/pageJump | light | 1.38 | 1.82 | 1.42 | 0.78x | 1.03x |
| scroll/resize | light | 0.65 | 0.96 | 0.68 | 0.71x | 1.04x |
| zoom/step | light | 2.48 | 3.86 | 2.71 | 0.70x | 1.09x |
| write/pen.sample | light | 0.05 | 0.12 | 0.05 | 0.43x | 1.01x |
| write/pen.commit | light | 1.57 | 1.76 | 1.74 | 0.99x | 1.11x |
| write/pen.strokeTotal | light | 3.63 | 6.63 | 3.82 | 0.58x | 1.05x |
| write/marker.sample | light | 0.01 | 0.01 | 0.00 | 0.82x | 0.93x |
| write/marker.commit | light | 2.41 | 2.26 | 2.25 | 0.99x | 0.93x |
| write/eraser.sample | light | 0.06 | 0.11 | 0.06 | 0.56x | 1.01x |
| write/eraser.commit | light | 0.14 | 1.66 | 0.14 | 0.08x | 1.02x |
| tools/switch | light | 0.13 | 1.50 | 0.15 | 0.10x | 1.11x |
| tools/style | light | 0.00 | 0.00 | 0.00 | 0.82x | 0.79x |
| edit/undo | light | 0.83 | 1.71 | 0.82 | 0.48x | 0.99x |
| edit/redo | light | 0.87 | 1.69 | 0.86 | 0.51x | 0.98x |
| save/page | light | 4.20 | 25.08 | 12.59 | 0.50x | 2.99x |
| save/saveAs | light | 3.78 | 48.41 | 3.77 | 0.08x | 1.00x |
| save/overwrite | light | 1.74 | 2.28 | 1.75 | 0.77x | 1.01x |
| export/pdf.direct | light | 13.58 | 15.54 | 6.10 | 0.39x | 0.45x |
| export/pdf.batch | light | 13.28 | 5.44 | 6.02 | 1.11x | 0.45x |
| export/snbx | light | 5.24 | 1.48 | 1.53 | 1.03x | 0.29x |
| close/viewport | light | 0.15 | 0.06 | 0.11 | 1.77x | 0.75x |
| close/document | light | 1.37 | 1.01 | 1.11 | 1.10x | 0.81x |
| open/load.bundle | standard | 0.09 | 0.06 | 0.08 | 1.26x | 0.90x |
| open/viewport.create | standard | 3.88 | 1.75 | 3.56 | 2.03x | 0.92x |
| open/attach.firstPaint | standard | 12.62 | 12.80 | 12.48 | 0.97x | 0.99x |
| open/repaint.full | standard | 0.16 | 2.51 | 0.22 | 0.09x | 1.33x |
| scroll/pan.step | standard | 0.49 | 1.13 | 0.75 | 0.67x | 1.53x |
| scroll/pan.step | standard | 0.49 | 1.13 | 0.52 | 0.46x | 1.06x |
| scroll/pageJump | standard | 2.38 | 3.27 | 2.77 | 0.85x | 1.17x |
| scroll/resize | standard | 0.69 | 1.20 | 0.68 | 0.57x | 0.98x |
| zoom/step | standard | 3.63 | 5.34 | 3.52 | 0.66x | 0.97x |
| write/pen.sample | standard | 0.06 | 0.26 | 0.05 | 0.20x | 0.85x |
| write/pen.commit | standard | 1.11 | 2.73 | 1.17 | 0.43x | 1.05x |
| write/pen.strokeTotal | standard | 3.52 | 13.11 | 3.22 | 0.25x | 0.91x |
| write/marker.sample | standard | 0.01 | 0.01 | 0.01 | 0.89x | 0.97x |
| write/marker.commit | standard | 1.44 | 3.12 | 1.49 | 0.48x | 1.04x |
| write/eraser.sample | standard | 0.18 | 0.28 | 0.16 | 0.57x | 0.86x |
| write/eraser.commit | standard | 0.16 | 2.59 | 0.17 | 0.07x | 1.07x |
| tools/switch | standard | 0.14 | 2.43 | 0.15 | 0.06x | 1.08x |
| tools/style | standard | 0.00 | 0.00 | 0.00 | 0.80x | 0.81x |
| edit/undo | standard | 1.68 | 2.87 | 1.65 | 0.57x | 0.98x |
| edit/redo | standard | 1.72 | 2.66 | 1.49 | 0.56x | 0.86x |
| save/page | standard | 4.30 | 4.34 | 4.29 | 0.99x | 1.00x |
| save/saveAs | standard | 27.75 | 11.14 | 24.61 | 2.21x | 0.89x |
| save/overwrite | standard | 1.84 | 1.86 | 1.81 | 0.97x | 0.99x |
| export/pdf.direct | standard | 250.99 | 40.37 | 40.20 | 1.00x | 0.16x |
| export/pdf.batch | standard | 249.20 | 40.01 | 43.69 | 1.09x | 0.18x |
| export/snbx | standard | 98.60 | 15.19 | 15.78 | 1.04x | 0.16x |
| close/viewport | standard | 0.15 | 0.07 | 0.14 | 2.14x | 0.97x |
| close/document | standard | 1.67 | 1.16 | 1.46 | 1.25x | 0.87x |
| open/load.bundle | heavy | 0.13 | 0.11 | 0.11 | 0.96x | 0.85x |
| open/viewport.create | heavy | 3.90 | 1.77 | 3.95 | 2.22x | 1.01x |
| open/attach.firstPaint | heavy | 17.48 | 18.36 | 17.66 | 0.96x | 1.01x |
| open/repaint.full | heavy | 0.16 | 3.00 | 0.17 | 0.06x | 1.08x |
| scroll/pan.step | heavy | 0.84 | 1.66 | 0.94 | 0.57x | 1.12x |
| scroll/pan.step | heavy | 0.84 | 1.66 | 0.88 | 0.53x | 1.05x |
| scroll/pageJump | heavy | 4.82 | 6.08 | 4.85 | 0.80x | 1.01x |
| scroll/resize | heavy | 0.69 | 1.69 | 0.66 | 0.39x | 0.95x |
| zoom/step | heavy | 4.76 | 8.29 | 5.00 | 0.60x | 1.05x |
| write/pen.sample | heavy | 0.05 | 0.39 | 0.05 | 0.13x | 0.98x |
| write/pen.commit | heavy | 1.16 | 3.23 | 1.17 | 0.36x | 1.00x |
| write/pen.strokeTotal | heavy | 3.23 | 18.64 | 3.19 | 0.17x | 0.99x |
| write/marker.sample | heavy | 0.01 | 0.01 | 0.01 | 1.05x | 1.13x |
| write/marker.commit | heavy | 1.44 | 3.64 | 1.47 | 0.40x | 1.02x |
| write/eraser.sample | heavy | 0.34 | 0.47 | 0.33 | 0.70x | 0.96x |
| write/eraser.commit | heavy | 0.16 | 3.02 | 0.18 | 0.06x | 1.11x |
| tools/switch | heavy | 0.13 | 2.88 | 0.15 | 0.05x | 1.16x |
| tools/style | heavy | 0.00 | 0.00 | 0.00 | 1.01x | 1.04x |
| edit/undo | heavy | 3.18 | 3.97 | 3.08 | 0.78x | 0.97x |
| edit/redo | heavy | 2.34 | 3.17 | 2.19 | 0.69x | 0.93x |
| save/page | heavy | 7.64 | 7.51 | 7.84 | 1.05x | 1.03x |
| save/saveAs | heavy | 28.61 | 33.56 | 397.30 | 11.84x | 13.89x |
| save/overwrite | heavy | 1.84 | 1.85 | 1.84 | 0.99x | 1.00x |
| export/pdf.direct | heavy | 1015.62 | 127.91 | 135.95 | 1.06x | 0.13x |
| export/pdf.batch | heavy | 1030.26 | 125.94 | 120.59 | 0.96x | 0.12x |
| export/snbx | heavy | 409.97 | 60.30 | 60.28 | 1.00x | 0.15x |
| close/viewport | heavy | 0.16 | 0.07 | 0.12 | 1.84x | 0.73x |
| close/document | heavy | 1.83 | 1.41 | 1.61 | 1.14x | 0.88x |

## 本轮（opt16–opt24）优化内容

1. **PDF 内容写入快速路径**（`d135f1e`，opt16）：`PdfContentWriter` 改为 8 KiB 批量写 + 整数格式化 `%.4f`；新增 `PdfExportDiag` / `PdfDiagTimer`（`SPEEDYNOTE_BENCH_DIAG=1` 时打印 `[BENCH][pdf-diag]`）。SNBX 打包对已压缩 PDF 成员直存（`isAlreadyCompressed`）并使用 `MZ_DEFAULT_COMPRESSION`；新增 `SnbxExportDiag`（`[BENCH][snbx-diag]`）；`BenchmarkRunner::run()` 开头自动置位 `SPEEDYNOTE_BENCH_DIAG`。结果：heavy PDF 导出 842 ms（save 729 ms 占 87%）、SNBX heavy 273 ms。
2. **PDF 页面流并行预压缩 + 跳过普通笔记本物化扫描**（`fccef6a`，opt17）：新增 `precompressOutputPageStreams`，遍历页面 `Contents`，仅对 `pdf_is_indirect && pdf_is_stream && 无 Filter && 无 DecodeParms && len>=512` 的流批量（6 任务 / 8 MB、≤4 线程）`qCompress` 后以 `pdf_update_stream(..., compressed=1)` 写回，使 `pdf_save_document` 原样输出（MuPDF 见已有 Filter 不再 defer）；`Document::needsMaterialization()` 在 `m_pdfSources` 无 `!primary` 项时直接 `return false`。结果：heavy PDF 842 → 336 ms（standard 208 → 92，light 11.4 → 7.2）；SNBX heavy 273 → 153 ms，体积不变（4168107 bytes）。
3. **诊断扩展**（`9b45290`、`2c5cffb`，opt20）：`PdfExportDiag` 增加 `pageLoadNs` / `modCheckNs` / `precompressRawBytes/CompBytes/Streams`；`Document::loadPageFromDisk` 增加逐页 `[BENCH][page-load]` 分阶段诊断（read / parse / build / images / ocr / outline）。诊断显示 heavy 每页加载 ~3.4 ms（parse ~1.9、`Page::fromJson` ~0.68、images ~1.0 每 4 页一图）。
4. **页面流 deflate 级别降至 1 + 容器预留容量**（`01eae49`，opt18）：`kDeflateLevel = 1`（`streamKb=10787->4625`，比 level 6 大 ~18–27%，但压缩本身快约 6 倍）；`Page::fromJson` / `VectorLayer::fromJson` / `VectorStroke::fromJson` 对 `vectorLayers` / `objects` / `m_strokes` / `points` 按 JSON 数组大小 `reserve`。结果：heavy PDF 337 → 154 ms（standard 91 → 43.7，light 6.4 → 4.3）；体积 heavy 4168107 → 4901352（+17.5%）、standard 1130016 → 1296194、light 76461 → 83500。
5. **SNBX 成员并行预压缩**（`7946b65`，opt19）：`NotebookExporter::exportPackage` 重构为「收集条目 → 并行 raw deflate（`tdefl_create_comp_flags_from_zip_params(MZ_DEFAULT_LEVEL, -15, MZ_DEFAULT_STRATEGY)` + `tdefl_compress_mem_to_heap`，≤4 线程）→ 顺序写 ZIP」，已压缩条目用 `mz_zip_writer_add_mem_ex(..., MZ_ZIP_FLAG_COMPRESSED_DATA, rawSize, crc)` 写入；新增 `packNs` 诊断。结果：SNBX heavy 159 → 55 ms（standard 37.7 → 13.4，light 1.7 → 1.2），体积不变（1412354 bytes）。
6. **PDF 后台压缩与页面构建重叠 + 页面 JSON 预热**（`0ce4061` 编译失败于缺 include，`27572fb` 修复并合并功能，opt21）：新增 `BackgroundPageStreamCompressor`——主线程每 `pdf_insert_page` 后提交任务（MuPDF 调用全在主线程），≤3 个 worker 并行 `qCompress`；`finish()` 幂等，主线程兜底并统一写回流。`Document::prewarmPageJson` 提前并行读取/解析后续页 JSON，`loadPageFromDisk` 优先消费缓存。结果：heavy PDF 154 → 115 ms（load 79.6 → 41.7、precompress 45.6 → 6.0、buildPages 107.5、strokes 21.1），standard 43.8 → 32.8（load 22.6 → 12.5）。
7. **小文档跳过线程/预热**（`8b00e3f`，opt23）：`BackgroundPageStreamCompressor` 在 `totalPages < 4` 时不起 worker；页面 JSON 预热仅在 `total >= 5` 时进行，分块 6 → 3。消除 light 文档 4.3 → 5.7 ms 的线程启动开销回归（回落到 ~6–7.6 ms，含该 runner 较慢因素）。
8. **压缩后立即释放原始流缓冲**（`851b142`，opt24）：`Task` 记录 `rawBytes`，worker 压缩完立即 `task.raw = QByteArray()`（每页 ~0.54 MB raw 不再保留到 `finish()`）。结果：GPU peak RSS 125.9 → 116.8 MB、CPU peak RSS 102.7 → 95.8 MB（同 wall 水平），导出耗时保持（heavy PDF 120–136 ms、SNBX 60 ms）。

### 导出耗时演进（GPU profile，mean ms；括号内为当次 GPU run wall s，反映 runner 快慢）

| 提交 | PDF light | PDF standard | PDF heavy | SNBX light | SNBX standard | SNBX heavy | run wall |
|---|---:|---:|---:|---:|---:|---:|---:|
| 基线 35438a3（opt13） | 13.58 | 250.99 | 1015.62 | 5.24 | 98.60 | 409.97 | 4.60 |
| d135f1e（opt16） | 11.4 | 208 | 842 | 5.4 | 69 | 273 | — |
| fccef6a（opt17） | 7.2 | 92.3 | 336.4 | 2.1 | 36.3 | 153.5 | 2.37 |
| 01eae49（opt18） | 4.3 | 43.8 | 153.8 | 1.7 | 37.7 | 158.9 | 1.90 |
| 7946b65（opt19） | 4.5 | 43.4 | 151.3 | 1.2 | 13.4 | 55.1 | 1.79 |
| 2c5cffb（opt20，诊断） | 4.9 | 42.1 | 128.7 | 1.6 | 16.7 | 46.1 | 1.48 |
| 27572fb（opt21/22） | 5.7 | 32.8 | 115.2 | 1.5 | 13.6 | 57.0 | 1.72 |
| 8b00e3f（opt23） | 7.6 | 52.9 | 169.5 | 1.8 | 16.9 | 70.7 | 2.26 |
| **851b142（opt24，归档）** | **6.1** | **40.2** | **135.9** | **1.5** | **15.8** | **60.3** | **2.26** |

> 跨提交绝对值受 runner 速度影响（同一功能不同 run 的 wall 差可达 1.5×），但相对同 run 的 wall：heavy PDF 从 opt13 的 ~22% wall 降至 opt24 的 ~5.5%，SNBX heavy 从 ~8.9% 降至 ~2.6%；体积代价为 PDF 输出 +17.5%（level 1），SNBX 输出不变。

## 诊断摘要（归档跑 GPU，单位 ms）

| 导出 | 文件 | pages | total | buildPages | load | strokes | images | bg | precompress（streams / KB 前后） | save |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|---:|
| PDF light | 83.5 KB | 3 | 6.0 | 4.2 | 2.6 | 0.5 | 1.0 | 0.1 | 1.5（3 / 137→61） | 0.2 |
| PDF standard | 1.30 MB | 12 | 40.0 | 36.4 | 13.7 | 6.4 | 3.9 | 0.3 | 2.8（12 / 2704→1184） | 0.6 |
| PDF heavy | 4.90 MB | 20 | 135.7 | 127.3 | 47.3 | 27.0 | 8.5 | 0.5 | 6.7（20 / 10787→4625） | 1.5 |
| SNBX light | 24.2 KB | — | 1.5 | read 0.1 | — | — | — | — | pack 1.0 / add 0.1 | — |
| SNBX standard | 373 KB | — | 15.2 | read 0.6 | — | — | — | — | pack 14.1 / add 0.3 | — |
| SNBX heavy | 1.41 MB | — | 59.3 | read 2.2 | — | — | — | — | pack 56.0 / add 0.8 | — |

## 结论

- **导出路径大幅提速**（对比上一轮基线 35438a3 GPU 归档跑，同机对照更稳的 fccef6a/27572fb 快跑约为 5–8×）：本轮归档跑 PDF heavy 1015.62 → 135.95 ms（**~7.5×**）、PDF standard 250.99 → 40.20 ms（**6.2×**）、PDF light 13.58 → 6.10 ms（2.2×）；SNBX heavy 409.97 → 60.28 ms（**6.8×**）、standard 98.60 → 15.78 ms（6.2×）、light 5.24 → 1.53 ms（3.4×）。导出不再是进程 wall 的主导项（heavy PDF+SNBX 合计 ~196 ms，占 GPU wall 2259 ms 的 ~8.7%；基线为 ~1426 ms，占 4598 ms 的 ~31%）。
- **visible 交互路径无回归**：写入、滚动、缩放、撤销/重做等 83 个指标与基线基本持平（GPU/CPU 比值和绝对值在噪声内）；`open/viewport.create` 仍为固定 ~2× CPU（QQuickWidget 构造），`save/saveAs heavy`（397 ms，n=1 单样本）与 `save/page light`（p50 2.85 ms，3 样本均值 25.08 ms）是归档跑的单点噪声（opt23 同项 heavy 24.4 ms / light p50 3.11 ms）。
- **RSS 受控**：GPU peak RSS 106.0 → 116.8 MB（opt22 曾 130.9 MB，opt24 即时释放后回落 -10.8%），CPU 89.9 → 95.8 MB。
- **校验全绿**：两次 profile 均 `validation_failures=[]`、`warnings=[]`，83 rows 完整；单测 run 52240455893 success。
- **仍待优化**：`open/viewport.create`（GPU ~2× CPU，固定构造 ~3.5–3.9 ms）；`zoom/step` 的 `tileObjectMs` / `tileStrokeMs`（~15–20 ms，此前记录）；SNBX `pack`（heavy 56 ms，可考虑降低层级但会增大体积）；PDF `buildPages` 中除 load/strokes/images 外的对象序列化开销（heavy 剩余 ~44 ms）。
