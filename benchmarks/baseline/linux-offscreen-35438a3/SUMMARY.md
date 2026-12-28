# 优化后基准：Linux offscreen Release（commit 35438a3）

> 上一轮基线见 `../linux-offscreen-783d37d/`（opt7–opt9）；更早快照见 `../linux-offscreen-7088926/` 与 `../linux-offscreen-efe6603/`（含完整 HTML 审计报告）。本目录是 GPU 渲染管线 opt10–opt13 优化后的结果快照，包含 `benchmark-cpu.json` / `benchmark-gpu.json` / 两份日志。

- 运行：GitHub Actions `SpeedyNote Benchmarks` run 52228863508（Ubuntu 24.04，Qt 6.4.2，Release，`SPEEDYNOTE_GPU_DEFAULT_ON=ON`，`QT_QPA_PLATFORM=offscreen`）
- 单测：`SpeedyNote Unit Tests` run 52228863499 success（含新增 `testGpuTilePoolAndEdit`）
- 校验：CPU/GPU 均 `validation_failures=[]`、`warnings=[]`；`meta.gpu_active_observed=true`
- 环境与基线相同（4 核 runner，llvmpipe 软件 GPU，绝对数字仅用于同环境前后对比）
- ⚠️ 归档跑落在较慢的 runner 上（CPU 进程 wall 5.02 s vs 上一轮 3.99 s，重页 export 阶段亦明显偏慢），因此本表以 **GPU/CPU 同次运行比值** 与诊断计数器为准；同功能提交 36c701c 另有一次快跑（GPU wall 3.31 s、CPU 3.79 s、GPU peak RSS 104.1 MB）作为绝对耗时参考列在 `快跑GPU` 列。

## 总体

| 指标 | 上一轮基线 CPU | 本轮 CPU | 上一轮基线 GPU | 本轮 GPU | 快跑 GPU（36c701c） |
|---|---:|---:|---:|---:|---:|
| 进程 wall (s) | 3.99 | 5.02 | 3.60 | 4.60 | 3.31 |
| peak RSS (MB) | 90.1 | 89.9 | 119.1 | 106.0 | 104.1 |

## 关键指标（mean，ms；CPU/GPU 均为本轮归档跑；快跑 GPU 为同功能提交 36c701c 的参考值）

| suite/stage | profile | 基线GPU | 本轮CPU | 本轮GPU | GPU/CPU | 本轮GPU vs 基线GPU | 快跑GPU |
|---|---|---:|---:|---:|---:|---:|---:|
| open/load.bundle | light | 0.04 | 0.05 | 0.05 | 0.94x | 1.05x | 0.04 |
| open/viewport.create | light | 3.08 | 1.85 | 3.80 | 2.05x | 1.23x | 2.91 |
| open/attach.firstPaint | light | 11.70 | 9.32 | 7.35 | 0.79x | 0.63x | 5.74 |
| open/repaint.full | light | 0.15 | 1.62 | 0.16 | 0.10x | 1.03x | 0.12 |
| scroll/pan.step (zoom=1.0) | light | 0.46 | 0.78 | 0.51 | 0.65x | 1.11x | 0.36 |
| scroll/pageJump | light | 1.37 | 1.82 | 1.38 | 0.76x | 1.01x | 1.11 |
| scroll/resize | light | 0.64 | 0.91 | 0.65 | 0.72x | 1.03x | 0.50 |
| zoom/step | light | 3.59 | 3.87 | 2.48 | 0.64x | 0.69x | 2.09 |
| write/pen.sample | light | 0.05 | 0.12 | 0.05 | 0.42x | 0.97x | 0.03 |
| write/pen.commit | light | 0.83 | 1.86 | 1.57 | 0.84x | 1.89x | 1.30 |
| write/pen.strokeTotal | light | 2.96 | 6.83 | 3.63 | 0.53x | 1.23x | 2.64 |
| write/marker.sample | light | 0.01 | 0.01 | 0.01 | 0.81x | 0.93x | 0.00 |
| write/marker.commit | light | 1.04 | 2.25 | 2.41 | 1.07x | 2.32x | 1.70 |
| write/eraser.sample | light | 0.04 | 0.11 | 0.06 | 0.55x | 1.40x | 0.04 |
| write/eraser.commit | light | 0.10 | 1.67 | 0.14 | 0.08x | 1.43x | 0.10 |
| tools/switch | light | 0.10 | 1.56 | 0.13 | 0.09x | 1.38x | 0.10 |
| tools/style | light | 0.00 | 0.00 | 0.00 | 1.02x | 1.45x | 0.00 |
| edit/undo | light | 0.49 | 1.71 | 0.83 | 0.48x | 1.69x | 0.47 |
| edit/redo | light | 0.47 | 1.70 | 0.87 | 0.51x | 1.84x | 0.80 |
| save/page | light | 2.15 | 2.47 | 4.20 | 1.70x | 1.95x | 3.18 |
| save/saveAs | light | 3.54 | 5.37 | 3.78 | 0.70x | 1.07x | 3.56 |
| save/overwrite | light | 1.50 | 1.77 | 1.74 | 0.98x | 1.16x | 1.47 |
| export/pdf.direct | light | 10.15 | 28.90 | 13.58 | 0.47x | 1.34x | 10.05 |
| export/pdf.batch | light | 9.74 | 13.49 | 13.28 | 0.98x | 1.36x | 9.76 |
| export/snbx | light | 3.99 | 5.23 | 5.24 | 1.00x | 1.31x | 3.97 |
| close/viewport | light | 0.15 | 0.12 | 0.15 | 1.25x | 0.95x | 0.13 |
| close/document | light | 1.61 | 1.14 | 1.37 | 1.20x | 0.85x | 1.12 |
| open/load.bundle | standard | 0.08 | 0.09 | 0.09 | 1.02x | 1.16x | 0.07 |
| open/viewport.create | standard | 3.15 | 1.83 | 3.88 | 2.12x | 1.23x | 2.93 |
| open/attach.firstPaint | standard | 13.34 | 13.58 | 12.62 | 0.93x | 0.95x | 10.04 |
| open/repaint.full | standard | 0.15 | 2.60 | 0.16 | 0.06x | 1.08x | 0.12 |
| scroll/pan.step (zoom=1.0) | standard | 0.71 | 1.52 | 0.68 | 0.45x | 0.96x | 0.55 |
| scroll/pan.step (zoom=2.0) | standard | 0.75 | 1.22 | 0.49 | 0.41x | 0.66x | 0.45 |
| scroll/pageJump | standard | 2.48 | 3.33 | 2.38 | 0.71x | 0.96x | 2.28 |
| scroll/resize | standard | 0.53 | 1.18 | 0.69 | 0.59x | 1.30x | 0.49 |
| zoom/step | standard | 3.99 | 5.49 | 3.63 | 0.66x | 0.91x | 3.00 |
| write/pen.sample | standard | 0.04 | 0.26 | 0.06 | 0.23x | 1.65x | 0.04 |
| write/pen.commit | standard | 1.34 | 2.85 | 1.11 | 0.39x | 0.83x | 0.72 |
| write/pen.strokeTotal | standard | 2.80 | 13.23 | 3.52 | 0.27x | 1.26x | 2.44 |
| write/marker.sample | standard | 0.00 | 0.01 | 0.01 | 0.80x | 1.16x | 0.00 |
| write/marker.commit | standard | 1.09 | 3.15 | 1.44 | 0.46x | 1.32x | 1.14 |
| write/eraser.sample | standard | 0.18 | 0.28 | 0.18 | 0.66x | 1.01x | 0.16 |
| write/eraser.commit | standard | 0.22 | 2.62 | 0.16 | 0.06x | 0.74x | 0.12 |
| tools/switch | standard | 0.12 | 2.46 | 0.14 | 0.06x | 1.18x | 0.10 |
| tools/style | standard | 0.00 | 0.00 | 0.00 | 1.24x | 1.20x | 0.00 |
| edit/undo | standard | 1.40 | 2.94 | 1.68 | 0.57x | 1.20x | 1.37 |
| edit/redo | standard | 0.97 | 2.71 | 1.72 | 0.63x | 1.78x | 1.03 |
| save/page | standard | 3.93 | 4.32 | 4.30 | 1.00x | 1.09x | 3.65 |
| save/saveAs | standard | 9.11 | 13.09 | 27.75 | 2.12x | 3.04x | 8.85 |
| save/overwrite | standard | 1.65 | 1.95 | 1.84 | 0.94x | 1.11x | 1.56 |
| export/pdf.direct | standard | 189.41 | 256.13 | 250.99 | 0.98x | 1.33x | 191.43 |
| export/pdf.batch | standard | 194.30 | 250.69 | 249.20 | 0.99x | 1.28x | 183.61 |
| export/snbx | standard | 73.23 | 98.41 | 98.60 | 1.00x | 1.35x | 70.50 |
| close/viewport | standard | 0.15 | 0.09 | 0.15 | 1.68x | 0.98x | 0.14 |
| close/document | standard | 1.78 | 1.34 | 1.67 | 1.24x | 0.94x | 1.35 |
| open/load.bundle | heavy | 0.11 | 0.12 | 0.13 | 1.03x | 1.15x | 0.09 |
| open/viewport.create | heavy | 3.15 | 1.86 | 3.90 | 2.10x | 1.24x | 2.92 |
| open/attach.firstPaint | heavy | 17.08 | 18.97 | 17.48 | 0.92x | 1.02x | 13.94 |
| open/repaint.full | heavy | 0.16 | 3.13 | 0.16 | 0.05x | 0.99x | 0.12 |
| scroll/pan.step (zoom=1.0) | heavy | 0.84 | 2.39 | 0.87 | 0.36x | 1.03x | 0.66 |
| scroll/pan.step (zoom=2.0) | heavy | 0.92 | 1.72 | 0.84 | 0.49x | 0.91x | 0.58 |
| scroll/pageJump | heavy | 4.22 | 6.17 | 4.82 | 0.78x | 1.14x | 3.86 |
| scroll/resize | heavy | 0.52 | 1.77 | 0.69 | 0.39x | 1.32x | 0.47 |
| zoom/step | heavy | 4.92 | 8.61 | 4.76 | 0.55x | 0.97x | 3.72 |
| write/pen.sample | heavy | 0.04 | 0.39 | 0.05 | 0.13x | 1.45x | 0.04 |
| write/pen.commit | heavy | 1.34 | 3.34 | 1.16 | 0.35x | 0.87x | 0.61 |
| write/pen.strokeTotal | heavy | 2.77 | 18.75 | 3.23 | 0.17x | 1.17x | 2.29 |
| write/marker.sample | heavy | 0.00 | 0.01 | 0.01 | 0.69x | 1.26x | 0.00 |
| write/marker.commit | heavy | 1.13 | 3.69 | 1.44 | 0.39x | 1.28x | 1.03 |
| write/eraser.sample | heavy | 0.27 | 0.61 | 0.34 | 0.56x | 1.26x | 0.26 |
| write/eraser.commit | heavy | 0.12 | 3.14 | 0.16 | 0.05x | 1.32x | 0.11 |
| tools/switch | heavy | 0.12 | 2.95 | 0.13 | 0.04x | 1.06x | 0.10 |
| tools/style | heavy | 0.00 | 0.00 | 0.00 | 1.21x | 1.34x | 0.00 |
| edit/undo | heavy | 2.27 | 4.08 | 3.18 | 0.78x | 1.40x | 2.17 |
| edit/redo | heavy | 1.88 | 3.30 | 2.34 | 0.71x | 1.24x | 1.68 |
| save/page | heavy | 6.57 | 7.92 | 7.64 | 0.96x | 1.16x | 6.95 |
| save/saveAs | heavy | 23.74 | 29.58 | 28.61 | 0.97x | 1.21x | 21.96 |
| save/overwrite | heavy | 1.79 | 1.83 | 1.84 | 1.00x | 1.03x | 1.53 |
| export/pdf.direct | heavy | 772.70 | 1011.48 | 1015.62 | 1.00x | 1.31x | 731.78 |
| export/pdf.batch | heavy | 751.00 | 1008.67 | 1030.26 | 1.02x | 1.37x | 738.18 |
| export/snbx | heavy | 290.37 | 408.77 | 409.97 | 1.00x | 1.41x | 288.11 |
| close/viewport | heavy | 0.12 | 0.10 | 0.16 | 1.72x | 1.33x | 0.35 |
| close/document | heavy | 2.29 | 1.86 | 1.83 | 0.98x | 0.80x | 1.63 |

## 本轮（opt10–opt13）优化内容

1. **修复共享瓦片光栅引用计数**（`40c8588`）：`releaseSharedTileRaster` 中 `QAtomicInt::deref()` 语义用反导致多次释放，改用 `if (!backing->refCount.deref())`；恢复零拷贝瓦片视图（`QImage(groupBits + offY*bpl + offX*4, ...)`）并让 `GpuBackgroundItem` 接受 `ARGB32_Premultiplied` 免纹理格式转换。
2. **诊断拆分瓦片建立/编辑耗时**（`ef4bd23`）：新增 `tileSetupMs`（组光栅缓冲分配 + 清空）、`tileEditCalls` / `tileEditMs`（向瓦片追加笔画、贴回页面内容的 `QPainter` 绘制）；`VectorLayer::renderDirectIntoImage` 分带并行阈值 48 → 24 条可见笔画，且只对 clip 内可见笔画刷新多边形缓存。
3. **瓦片组光栅缓冲有界池**（`aff598e`）：`GpuRasterPool`（上限 12 MB，按最小可容纳槽复用，跨渲染线程 `std::mutex` 保护；瓦片视图释放时归还）。`zoom/step` 的 `tileSetupMs` 从 ~13.4 ms 降至 ~10.9 ms，`open/attach` light 的 `tileSetupMs` 2.07 → 0.11 ms。
4. **可写瓦片直接写入池缓冲**（`36c701c`）：`DocumentViewport::makeGpuTileWritable` 在编辑共享瓦片前把像素拷到池中的紧致私有缓冲（`bytesPerLine == width*4`），避免 `QPainter` 触发 `QImage::copy()` 的 COW detach 分配，同时让 `QSGPlainTexture` 免去自身行拷贝。`write/pen` light 的 `tileEditMs` 3.94 → 0.34 ms（每瓦片 ~0.45 → ~0.04 ms），`marker.commit` 0.93 → 0.46 ms。
5. **单测补齐**（`58fe4f7` / `35438a3`）：新增 `testGpuTilePoolAndEdit`，覆盖池槽复用后的瓦片像素正确性、`makeGpuTileWritable` 的紧致 pitch/像素/格式不变、绘制不 detach 及幂等性。

## 诊断摘要（本轮归档跑 / 36c701c 快跑；单位 ms，瓦片阶段为累计）

| 阶段 | tileBuildMs（基线 → 本轮） | tileSetupMs（本轮） | tileEditMs（本轮） | 备注 |
|---|---:|---:|---:|---|
| open.attach light | 6.01 → 2.50 | 0.15 | 0 | 快跑 1.86（tileSetup 0.11） |
| open.attach standard | 6.75 → 5.82 | 1.74 | 0 | 快跑 4.65（tileSetup 1.52） |
| open.attach heavy | 8.01 → 8.00 | 1.76 | 0 | 快跑 6.14（tileSetup 1.53） |
| zoom.step light | 27.39 → 20.68 | 9.24 | 0 | 快跑 17.74（tileSetup 8.88） |
| zoom.step standard | 31.55 → 30.08 | 10.74 | 0 | 快跑 25.63（tileSetup 8.80） |
| zoom.step heavy | 41.91 → 42.45 | 10.81 | 0 | 快跑 33.12（tileSetup 8.88） |
| write.pen light | — | — | 0.34–0.44（8 次） | 优化前 3.94 |
| write.marker light | — | — | 0.46–0.60（2 次） | 优化前 0.93 |

## 结论

- 绝对耗时（快跑 36c701c）：GPU 路径进程 wall 3.60 s → 3.31 s，peak RSS 119.1 → 104.1 MB（-12.6%）；CPU 路径 3.99 → 3.79 s，RSS 90.1 → 90.2 MB。
- 归档跑（35438a3，慢机）以同次运行 GPU/CPU 比值评估：`open/attach.firstPaint` GPU/CPU 从基线 1.46 / 1.06 / 1.09× 降至 0.79 / 0.93 / 0.92×（本轮 GPU 首次在三种 profile 全部低于 CPU）；`zoom/step` 从 0.88 / 0.87 / 0.71× 降至 0.64 / 0.66 / 0.55×；`scroll/pan.step` 降至 0.65×（light）、0.41–0.45×（standard）、0.36–0.49×（heavy）；`write/pen.commit` 0.84 / 0.39 / 0.35×、`write/marker.commit` 1.07 / 0.46 / 0.39×（light 为单次提交样本，噪声较大）；`edit/undo` 0.48 / 0.57 / 0.78× 与基线比值（0.43 / 0.69 / 0.80×）基本持平。
- 快跑中 `zoom/step` heavy 4.92 → 3.72 ms、light 3.59 → 2.09 ms、standard 3.99 → 3.00 ms；`open/attach.firstPaint` light 11.70 → 5.74 ms、heavy 17.08 → 13.94 ms；`write/pen.commit` standard 1.34 → 0.72 ms、heavy 1.34 → 0.61 ms。
- 仍待优化：`open/viewport.create`（GPU ~2.0–2.1× CPU，~3–4 ms，固定 `QQuickWidget` 构造成本）、`zoom/step` 剩余的 `tileStrokeMs`（14.9–19.1 ms）与 `tileObjectMs`（7.7–12.2 ms，文本框/图片对象每瓦片重放）、`close/document`（GPU 略高于 CPU）、`write/marker.commit` light 样本噪声。
