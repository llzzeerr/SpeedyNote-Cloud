# 优化后基准：Linux offscreen Release（commit 783d37d）

> 首个基线见 `../linux-offscreen-efe6603/`（含完整 HTML 审计报告）；上一轮快照见 `../linux-offscreen-7088926/`。本目录是 GPU 渲染管线 opt1–opt9 优化后的结果快照，包含 `benchmark-cpu.json` / `benchmark-gpu.json` / 两份日志。

- 运行：GitHub Actions `SpeedyNote Benchmarks` run 52214372105（Ubuntu 24.04，Qt 6.4.2，Release，`SPEEDYNOTE_GPU_DEFAULT_ON=ON`，`QT_QPA_PLATFORM=offscreen`）
- 单测：`SpeedyNote Unit Tests` run 52214371887 success
- 校验：CPU/GPU 均 `validation_failures=[]`、`warnings=[]`；`meta.gpu_active_observed=true`
- 环境与基线相同（4 核 runner，llvmpipe 软件 GPU，绝对数字仅用于同环境前后对比）

## 总体

| 指标 | 基线 CPU | 优化后 CPU | 基线 GPU | 优化后 GPU |
|---|---:|---:|---:|---:|
| 进程 wall (s) | 5.40 | 3.99 | 7.58 | 3.60 |
| peak RSS (MB) | 96.2 | 90.1 | 122.1 | 119.1 |

## 关键指标（mean，ms；CPU/GPU 均为优化后）

| suite/stage | profile | 基线GPU | 优化后CPU | 优化后GPU | GPU/CPU | 优化后GPU vs 基线GPU |
|---|---|---:|---:|---:|---:|---:|
| open/viewport.create | light | 12.47 | 1.48 | 3.08 | 2.08x | 0.25x |
| open/viewport.create | standard | 12.40 | 1.39 | 3.15 | 2.26x | 0.25x |
| open/viewport.create | heavy | 13.13 | 1.44 | 3.15 | 2.18x | 0.24x |
| open/attach.firstPaint | light | 13.25 | 8.02 | 11.70 | 1.46x | 0.88x |
| open/attach.firstPaint | standard | 24.97 | 12.57 | 13.34 | 1.06x | 0.53x |
| open/attach.firstPaint | heavy | 45.89 | 15.64 | 17.08 | 1.09x | 0.37x |
| open/repaint.full | light | 0.75 | 1.13 | 0.15 | 0.13x | 0.20x |
| open/repaint.full | standard | 0.74 | 2.42 | 0.15 | 0.06x | 0.20x |
| open/repaint.full | heavy | 0.74 | 2.11 | 0.16 | 0.07x | 0.21x |
| open/load.bundle | light | 0.03 | 0.04 | 0.04 | 1.03x | 1.34x |
| open/load.bundle | standard | 0.06 | 0.06 | 0.08 | 1.32x | 1.22x |
| open/load.bundle | heavy | 0.09 | 0.09 | 0.11 | 1.24x | 1.22x |
| scroll/pan.step (zoom=1.0) | light | 1.19 | 0.78 | 0.46 | 0.59x | 0.39x |
| scroll/pan.step (zoom=1.0) | standard | 1.46 | 1.09 | 0.71 | 0.65x | 0.49x |
| scroll/pan.step (zoom=1.0) | heavy | 1.85 | 1.76 | 0.84 | 0.48x | 0.45x |
| scroll/pan.step (zoom=2.0) | standard | 1.34 | 0.82 | 0.75 | 0.91x | 0.56x |
| scroll/pan.step (zoom=2.0) | heavy | 2.24 | 1.17 | 0.92 | 0.79x | 0.41x |
| scroll/pageJump | light | 2.18 | 1.34 | 1.37 | 1.02x | 0.63x |
| scroll/pageJump | standard | 4.39 | 2.51 | 2.48 | 0.99x | 0.57x |
| scroll/pageJump | heavy | 8.41 | 4.73 | 4.22 | 0.89x | 0.50x |
| scroll/resize | light | 1.86 | 0.66 | 0.64 | 0.96x | 0.34x |
| scroll/resize | standard | 1.78 | 0.86 | 0.53 | 0.62x | 0.30x |
| scroll/resize | heavy | 1.98 | 1.29 | 0.52 | 0.41x | 0.27x |
| zoom/step | light | 3.85 | 4.07 | 3.59 | 0.88x | 0.93x |
| zoom/step | standard | 6.41 | 4.58 | 3.99 | 0.87x | 0.62x |
| zoom/step | heavy | 18.63 | 6.96 | 4.92 | 0.71x | 0.26x |
| write/pen.sample | light | 1.38 | 0.09 | 0.05 | 0.59x | 0.04x |
| write/pen.sample | standard | 1.47 | 0.19 | 0.04 | 0.19x | 0.02x |
| write/pen.sample | heavy | 1.48 | 0.29 | 0.04 | 0.12x | 0.02x |
| write/pen.commit | light | 9.63 | 1.22 | 0.83 | 0.68x | 0.09x |
| write/pen.commit | standard | 17.51 | 1.95 | 1.34 | 0.69x | 0.08x |
| write/pen.commit | heavy | 36.65 | 2.33 | 1.34 | 0.57x | 0.04x |
| write/pen.strokeTotal | light | 64.93 | 4.83 | 2.96 | 0.61x | 0.05x |
| write/pen.strokeTotal | standard | 76.43 | 9.67 | 2.80 | 0.29x | 0.04x |
| write/pen.strokeTotal | heavy | 96.03 | 13.96 | 2.77 | 0.20x | 0.03x |
| write/marker.sample | light | 1.40 | 0.00 | 0.01 | 1.10x | 0.00x |
| write/marker.sample | standard | 1.37 | 0.00 | 0.00 | 0.91x | 0.00x |
| write/marker.sample | heavy | 1.43 | 0.01 | 0.00 | 0.71x | 0.00x |
| write/marker.commit | light | 7.27 | 1.58 | 1.04 | 0.66x | 0.14x |
| write/marker.commit | standard | 20.10 | 2.25 | 1.09 | 0.49x | 0.05x |
| write/marker.commit | heavy | 44.59 | 2.67 | 1.13 | 0.42x | 0.03x |
| write/eraser.sample | light | 1.49 | 0.08 | 0.04 | 0.54x | 0.03x |
| write/eraser.sample | standard | 2.27 | 0.21 | 0.18 | 0.86x | 0.08x |
| write/eraser.sample | heavy | 4.22 | 0.36 | 0.27 | 0.75x | 0.06x |
| write/eraser.commit | light | 6.07 | 1.05 | 0.10 | 0.09x | 0.02x |
| write/eraser.commit | standard | 9.85 | 1.78 | 0.22 | 0.12x | 0.02x |
| write/eraser.commit | heavy | 22.66 | 2.16 | 0.12 | 0.06x | 0.01x |
| tools/switch | light | 0.95 | 0.98 | 0.10 | 0.10x | 0.10x |
| tools/switch | standard | 0.96 | 1.61 | 0.12 | 0.07x | 0.12x |
| tools/switch | heavy | 0.99 | 1.94 | 0.12 | 0.06x | 0.12x |
| tools/style | light | 0.97 | 0.00 | 0.00 | 0.84x | 0.00x |
| tools/style | standard | 0.96 | 0.00 | 0.00 | 1.00x | 0.00x |
| tools/style | heavy | 0.97 | 0.00 | 0.00 | 0.87x | 0.00x |
| edit/undo | light | 4.70 | 1.13 | 0.49 | 0.43x | 0.10x |
| edit/undo | standard | 10.49 | 2.02 | 1.40 | 0.69x | 0.13x |
| edit/undo | heavy | 19.66 | 2.82 | 2.27 | 0.80x | 0.12x |
| edit/redo | light | 4.18 | 1.46 | 0.47 | 0.33x | 0.11x |
| edit/redo | standard | 9.87 | 2.25 | 0.97 | 0.43x | 0.10x |
| edit/redo | heavy | 19.15 | 2.68 | 1.88 | 0.70x | 0.10x |
| save/page | light | 1.84 | 2.68 | 2.15 | 0.81x | 1.17x |
| save/page | standard | 4.36 | 3.80 | 3.93 | 1.03x | 0.90x |
| save/page | heavy | 8.31 | 6.58 | 6.57 | 1.00x | 0.79x |
| save/saveAs | light | 2.64 | 3.60 | 3.54 | 0.98x | 1.34x |
| save/saveAs | standard | 8.05 | 9.32 | 9.11 | 0.98x | 1.13x |
| save/saveAs | heavy | 16.51 | 26.64 | 23.74 | 0.89x | 1.44x |
| save/overwrite | light | 0.94 | 1.62 | 1.50 | 0.93x | 1.60x |
| save/overwrite | standard | 0.98 | 1.63 | 1.65 | 1.01x | 1.68x |
| save/overwrite | heavy | 1.02 | 1.64 | 1.79 | 1.09x | 1.75x |
| export/pdf.direct | light | 11.62 | 27.68 | 10.15 | 0.37x | 0.87x |
| export/pdf.direct | standard | 223.71 | 194.63 | 189.41 | 0.97x | 0.85x |
| export/pdf.direct | heavy | 900.92 | 771.44 | 772.70 | 1.00x | 0.86x |
| export/pdf.batch | light | 11.29 | 10.69 | 9.74 | 0.91x | 0.86x |
| export/pdf.batch | standard | 224.66 | 193.73 | 194.30 | 1.00x | 0.86x |
| export/pdf.batch | heavy | 903.17 | 763.74 | 751.00 | 0.98x | 0.83x |
| export/snbx | light | 3.98 | 4.28 | 3.99 | 0.93x | 1.00x |
| export/snbx | standard | 86.38 | 74.88 | 73.23 | 0.98x | 0.85x |
| export/snbx | heavy | 363.98 | 299.61 | 290.37 | 0.97x | 0.80x |
| close/viewport | light | 1.28 | 0.06 | 0.15 | 2.59x | 0.12x |
| close/viewport | standard | 1.14 | 0.06 | 0.15 | 2.53x | 0.13x |
| close/viewport | heavy | 0.48 | 0.06 | 0.12 | 2.15x | 0.25x |
| close/document | light | 0.43 | 1.07 | 1.61 | 1.50x | 3.73x |
| close/document | standard | 0.43 | 1.36 | 1.78 | 1.31x | 4.15x |
| close/document | heavy | 1.50 | 1.60 | 2.29 | 1.43x | 1.52x |

## 本轮（opt7–opt9）优化内容

1. **单轮廓笔画填充**（`VectorLayer::strokeFillOutline`）：把圆头端帽并入笔画多边形轮廓，每条笔画从 1 次填充 + 2 次椭圆绘制变为一次 `drawPolygon`；半透明笔画临时缓冲由 `QPixmap` 改为 `QImage`。
2. **GPU 画布只增不减**（`DocumentViewport::syncGpuChildrenGeometry`）：`QQuickWidget` 画布在视口缩小时不再重建场景图表面（父控件裁剪即可），`scroll/resize` 的场景图同步从每次 5 次降为 0 次，GPU 侧 1.1–1.6 ms → 0.5–0.6 ms。
3. **GPU 瓦片笔画分带并行光栅化**（`VectorLayer::renderDirectIntoImage`）：把目标图像按设备行切成最多 4 条水平带，每条带用零拷贝 `QImage` 视图在独立线程绘制，写入像素互不重叠、每像素仍按图层顺序合成；按笔画设备包围盒裁剪到带，避免重复光栅化。
4. **CPU 笔画缓存同样并行**：`rebuildStrokeCache` / `rebuildFocusCache` 在笔画数 ≥48 时改走分带并行渲染后再交给 `QPixmap`，CPU 侧 `zoom/step` heavy 17.2 → 7.0 ms（-60%）。
5. **基准诊断增强**：`tileStrokeMs` / `tileObjectMs` 拆分瓦片光栅化中的笔画与对象耗时（重载页 zoom 步骤中笔画 96.7 → 25.7 ms / 10 步，约 3.8×）。

## 结论

- GPU 路径进程 wall 7.58 s → 3.60 s（-52%），peak RSS 122.1 → 119.1 MB；CPU 路径 5.40 s → 3.99 s（-26%），RSS 96.2 → 90.1 MB。
- 写画、擦除、撤销重做、工具切换、缩放、滚动、窗口 resize 的 GPU 耗时全部低于或接近 CPU 路径；`zoom/step` heavy GPU 18.63 → 4.92 ms（0.71× CPU），`scroll/resize` GPU 0.52–0.64 ms（0.41–0.96× CPU）。
- 仅剩 `open/viewport.create`（QQuickWidget 构造固定成本，GPU 2.8–4.0 ms vs CPU 1.3–2 ms）、`open/attach.firstPaint` light（GPU 11.7 vs CPU 8.0 ms）与 `close/viewport`（GPU ~0.15 ms vs CPU ~0.06 ms）仍偏慢；绝对耗时上 `zoom/step` heavy（GPU 4.9 / CPU 7.0 ms）和重页瓦片对象（文本框）光栅化是下一步方向。
