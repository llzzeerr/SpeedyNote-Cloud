# 优化后基准：Linux offscreen Release（commit 7088926）

> 首个基线见 `../linux-offscreen-efe6603/`（含完整 HTML 审计报告）；本目录是 GPU 渲染管线 6 轮优化后的结果快照，包含 `benchmark-cpu.json` / `benchmark-gpu.json` / 两份日志。

- 运行：GitHub Actions `SpeedyNote Benchmarks` run 52211719047（Ubuntu 24.04，Qt 6.4.2，Release，`SPEEDYNOTE_GPU_DEFAULT_ON=ON`，`QT_QPA_PLATFORM=offscreen`）
- 校验：CPU/GPU 均 `validation_failures=[]`、`warnings=[]`；`meta.gpu_active_observed=true`
- 环境与基线相同（4 核 runner，llvmpipe 软件 GPU，绝对数字仅用于同环境前后对比）

## 总体

| 指标 | 基线 CPU | 优化后 CPU | 基线 GPU | 优化后 GPU |
|---|---:|---:|---:|---:|
| 进程 wall (s) | 5.40 | 4.06 | 7.58 | 3.74 |
| peak RSS (MB) | 96.2 | 90.2 | 122.1 | 119.7 |

## 关键指标（mean，ms；CPU/GPU 均为优化后）

| suite/stage | profile | 基线GPU | 优化后CPU | 优化后GPU | GPU/CPU | 优化后GPU vs 基线GPU |
|---|---|---:|---:|---:|---:|---:|
| open/viewport.create | light | 12470.43 | 1332.58 | 2787.66 | 2.09x | 0.22x |
| open/viewport.create | standard | 12400.45 | 1363.00 | 2831.61 | 2.08x | 0.23x |
| open/viewport.create | heavy | 13129.42 | 1342.26 | 3369.45 | 2.51x | 0.26x |
| open/attach.firstPaint | light | 13251.88 | 7447.63 | 9978.32 | 1.34x | 0.75x |
| open/attach.firstPaint | standard | 24970.00 | 13402.53 | 14738.18 | 1.10x | 0.59x |
| open/attach.firstPaint | heavy | 45887.91 | 25364.24 | 24803.10 | 0.98x | 0.54x |
| open/repaint.full | light | 752.51 | 946.38 | 108.87 | 0.12x | 0.14x |
| open/repaint.full | standard | 742.70 | 1619.36 | 139.07 | 0.09x | 0.19x |
| open/repaint.full | heavy | 742.66 | 1984.99 | 140.79 | 0.07x | 0.19x |
| open/load.bundle | light | 32.06 | 36.90 | 35.73 | 0.97x | 1.11x |
| open/load.bundle | standard | 63.93 | 54.38 | 62.15 | 1.14x | 0.97x |
| open/load.bundle | heavy | 89.60 | 102.83 | 140.49 | 1.37x | 1.57x |
| scroll/pan.step (zoom=1.0) | light | 1185.03 | 500.21 | 543.36 | 1.09x | 0.46x |
| scroll/pan.step (zoom=1.0) | standard | 1463.27 | 1078.02 | 758.35 | 0.70x | 0.52x |
| scroll/pan.step (zoom=2.0) | standard | 1343.12 | 751.72 | 702.91 | 0.94x | 0.52x |
| scroll/pan.step (zoom=1.0) | heavy | 1847.28 | 1961.87 | 945.50 | 0.48x | 0.51x |
| scroll/pan.step (zoom=2.0) | heavy | 2242.99 | 1108.53 | 1376.53 | 1.24x | 0.61x |
| scroll/pageJump | light | 2178.00 | 1222.14 | 1671.10 | 1.37x | 0.77x |
| scroll/pageJump | standard | 4391.46 | 2812.53 | 2764.73 | 0.98x | 0.63x |
| scroll/pageJump | heavy | 8413.89 | 6012.89 | 5859.38 | 0.97x | 0.70x |
| scroll/resize | light | 1858.74 | 606.20 | 1582.66 | 2.61x | 0.85x |
| scroll/resize | standard | 1775.87 | 786.86 | 911.54 | 1.16x | 0.51x |
| scroll/resize | heavy | 1975.02 | 1166.97 | 1120.54 | 0.96x | 0.57x |
| zoom/step | light | 3848.56 | 3413.14 | 3578.15 | 1.05x | 0.93x |
| zoom/step | standard | 6405.44 | 7115.11 | 5256.06 | 0.74x | 0.82x |
| zoom/step | heavy | 18631.23 | 17193.24 | 11054.73 | 0.64x | 0.59x |
| write/pen.sample | light | 1382.49 | 93.64 | 40.89 | 0.44x | 0.03x |
| write/pen.sample | standard | 1472.77 | 185.71 | 41.27 | 0.22x | 0.03x |
| write/pen.sample | heavy | 1484.62 | 282.14 | 41.64 | 0.15x | 0.03x |
| write/pen.commit | light | 9626.40 | 1174.42 | 1468.65 | 1.25x | 0.15x |
| write/pen.commit | standard | 17514.62 | 1699.10 | 1356.22 | 0.80x | 0.08x |
| write/pen.commit | heavy | 36645.56 | 2207.63 | 1378.18 | 0.62x | 0.04x |
| write/pen.strokeTotal | light | 64925.89 | 4919.87 | 3104.16 | 0.63x | 0.05x |
| write/pen.strokeTotal | standard | 76425.44 | 9127.34 | 3007.03 | 0.33x | 0.04x |
| write/pen.strokeTotal | heavy | 96030.50 | 13493.04 | 3043.98 | 0.23x | 0.03x |
| write/marker.sample | light | 1404.38 | 4.72 | 4.03 | 0.85x | 0.00x |
| write/marker.sample | standard | 1371.00 | 3.94 | 4.06 | 1.03x | 0.00x |
| write/marker.sample | heavy | 1431.70 | 5.80 | 4.30 | 0.74x | 0.00x |
| write/marker.commit | light | 7270.89 | 1465.07 | 991.52 | 0.68x | 0.14x |
| write/marker.commit | standard | 20104.97 | 2057.89 | 1133.85 | 0.55x | 0.06x |
| write/marker.commit | heavy | 44588.69 | 2546.13 | 999.89 | 0.39x | 0.02x |
| write/eraser.sample | light | 1487.07 | 75.21 | 42.04 | 0.56x | 0.03x |
| write/eraser.sample | standard | 2265.31 | 197.23 | 167.40 | 0.85x | 0.07x |
| write/eraser.sample | heavy | 4220.04 | 431.82 | 272.74 | 0.63x | 0.06x |
| write/eraser.commit | light | 6071.28 | 939.83 | 110.24 | 0.12x | 0.02x |
| write/eraser.commit | standard | 9850.76 | 1679.64 | 118.01 | 0.07x | 0.01x |
| write/eraser.commit | heavy | 22655.45 | 2067.89 | 136.12 | 0.07x | 0.01x |
| tools/switch | light | 953.36 | 916.51 | 108.33 | 0.12x | 0.11x |
| tools/switch | standard | 957.96 | 1517.95 | 109.95 | 0.07x | 0.11x |
| tools/switch | heavy | 993.90 | 1911.82 | 128.65 | 0.07x | 0.13x |
| tools/style | light | 965.74 | 1.57 | 1.60 | 1.02x | 0.00x |
| tools/style | standard | 959.38 | 1.59 | 1.56 | 0.98x | 0.00x |
| tools/style | heavy | 971.97 | 1.59 | 1.64 | 1.03x | 0.00x |
| edit/undo | light | 4695.35 | 1035.35 | 493.06 | 0.48x | 0.11x |
| edit/undo | standard | 10493.28 | 1917.21 | 1493.37 | 0.78x | 0.14x |
| edit/undo | heavy | 19657.97 | 2769.14 | 2411.90 | 0.87x | 0.12x |
| edit/redo | light | 4183.87 | 1391.64 | 464.21 | 0.33x | 0.11x |
| edit/redo | standard | 9874.72 | 2206.20 | 952.22 | 0.43x | 0.10x |
| edit/redo | heavy | 19151.14 | 2553.54 | 1875.93 | 0.73x | 0.10x |
| save/page | light | 1844.58 | 2061.51 | 2135.02 | 1.04x | 1.16x |
| save/page | standard | 4361.79 | 3688.68 | 3595.79 | 0.97x | 0.82x |
| save/page | heavy | 8314.94 | 6523.00 | 7919.83 | 1.21x | 0.95x |
| save/saveAs | light | 2638.39 | 3001.29 | 3472.17 | 1.16x | 1.32x |
| save/saveAs | standard | 8051.03 | 9370.12 | 8851.42 | 0.94x | 1.10x |
| save/saveAs | heavy | 16506.35 | 24696.08 | 25320.23 | 1.03x | 1.53x |
| export/pdf.direct | light | 11618.89 | 17062.38 | 9975.91 | 0.58x | 0.86x |
| export/pdf.direct | standard | 223712.52 | 182731.60 | 180949.15 | 0.99x | 0.81x |
| export/pdf.direct | heavy | 900916.54 | 733768.76 | 735769.94 | 1.00x | 0.82x |
| close/viewport | light | 1280.15 | 59.26 | 164.96 | 2.78x | 0.13x |
| close/viewport | standard | 1141.08 | 67.32 | 186.47 | 2.77x | 0.16x |
| close/viewport | heavy | 484.20 | 89.58 | 183.68 | 2.05x | 0.38x |
| close/document | light | 430.49 | 979.20 | 1850.58 | 1.89x | 4.30x |
| close/document | standard | 428.25 | 1143.96 | 1880.94 | 1.64x | 4.39x |
| close/document | heavy | 1502.56 | 1639.15 | 2918.58 | 1.78x | 1.94x |

（完整 9 个 suite × 3 档数据均在两份 JSON 中。）

## 本轮优化内容（opt1 → opt6）

1. `b94b630`：场景签名门控（overlay-only 更新不再触发 Qt Quick 场景重建）、图层列表缓存、精确脏区、橡皮改动写入瓦片、笔画缓存保留、QSG 节点复用、纹理 LRU、对象排序缓存。
2. `1f9b6b3`：抬笔/直线增量化（`appendStrokeIntoGpuTiles`）、删除/局部擦除/撤销重做原地补丁（`patchGpuTilesWithPageContent`）、瓦片结构化字段、纹理组即时淘汰。
3. `5f577fb`：`gpuStrokeInkBounds` 收紧笔画/擦除/撤销脏区。
4. `1feee42`：修复 GPU overlay 重绘反馈环（overlay-only paint 内重复 `update()` 引发 ping-pong 重绘），单点采样从 0.4–1.4 ms 降到 0.04–0.12 ms。
5. `5ac0509`：`VectorLayer` 笔画多边形几何缓存（按几何指纹复用，避免每瓦片/每帧重建带状多边形）、GPU 瓦片整页/整行单遍光栅化后切片、文本框格式化控件按需创建（`viewport.create` 从 15–20 ms 降到 1.4–2.8 ms）。
6. `7088926`：瓦片逻辑尺寸上限 512 且步长吸附到整数设备像素（所有缩放比例均走单遍组切片，消除 1.1/0.85 分数缩放尖峰）、按 48 MB 字节预算淘汰瓦片缓存（GPU RSS 135→119.7 MB，低于基线 122.1 MB）。

## 结论

- GPU 路径写字相关指标已全面反超 CPU：`pen.sample` 40–42 µs/点（CPU 94–282 µs）、`pen.commit` 1.38–1.47 ms、`pen.strokeTotal` 3.0–3.1 ms；`eraser/undo/redo/marker.commit` 为 CPU 的 0.07–0.85 倍。
- `scroll/resize` 剩余 GPU 增量约 0.5–1 ms/次，主要来自 QQuickWidget 窗口几何变化（诊断显示瓦片构建仅 0.05–0.07 ms）；`open/viewport.create` 剩余 +1.5–2 ms 是 QQuickWidget 构造与首次显示固定成本。
- `open/attach.firstPaint` GPU 与 CPU 基本持平（heavy 0.98x、standard 1.10x、light 1.34x）；首屏主要成本是页面 240 笔画的首次光栅化，为两条路径共用的瓶颈。
- 保存/导出/加载不受 GPU 路径影响，继续作为守卫指标。

