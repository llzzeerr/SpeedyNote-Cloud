# 首个基准基线：Linux offscreen Release（commit efe6603）

> 逐行审计用的完整 HTML 报告见 [REPORT.html](REPORT.html)（全部 83 行 × 三档、全局倍率图、筛选与口径说明）。

- 运行：GitHub Actions `SpeedyNote Benchmarks` run 52119182306（Ubuntu 24.04，Qt 6.4.2，
  Release，`SPEEDYNOTE_GPU_DEFAULT_ON=ON`，`QT_QPA_PLATFORM=offscreen`）
- 原始数据：同目录 `benchmark-cpu.json`（`SPEEDYNOTE_GPU=0`）、`benchmark-gpu.json`
  （构建默认，`meta.gpu_active_observed=true`）以及两份 `bench-*.log`
- 校验：两次运行均 `validation_failures=[]`、`warnings=[]`（83 行结果）
- 环境：GCC Release，4 核 runner；Linux offscreen 平台的 Qt Quick 场景图走软件/llvmpipe
  光栅化（`gpu_active_observed=true` 表示 GPU 合成路径确实启用，但不等于真实 GPU 硬件
  帧时间；绝对数字只用于同一 workflow/runner 的前后对比）

## 关键指标（mean，单位 ms）

| suite/stage | profile | CPU 基线 | GPU 路径 | 倍率 |
|---|---|---:|---:|---:|
| open/attach.firstPaint | light | 8.55 | 13.25 | 1.55x |
| open/attach.firstPaint | standard | 15.02 | 24.97 | 1.66x |
| open/attach.firstPaint | heavy | 31.56 | 45.89 | 1.45x |
| open/repaint.full | light | 2.08 | 0.75 | 0.36x |
| open/repaint.full | standard | 2.75 | 0.74 | 0.27x |
| open/repaint.full | heavy | 3.21 | 0.74 | 0.23x |
| write/pen.sample | light | 0.12 | 1.38 | 11.68x |
| write/pen.sample | standard | 0.25 | 1.47 | 5.93x |
| write/pen.sample | heavy | 0.39 | 1.49 | 3.85x |
| write/pen.commit | light | 1.93 | 9.63 | 4.99x |
| write/pen.commit | standard | 3.04 | 17.52 | 5.76x |
| write/pen.commit | heavy | 3.36 | 36.65 | 10.92x |
| write/pen.strokeTotal | light | 6.67 | 64.93 | 9.74x |
| write/pen.strokeTotal | standard | 12.97 | 76.43 | 5.89x |
| write/pen.strokeTotal | heavy | 18.78 | 96.03 | 5.11x |
| write/marker.commit | light | 2.42 | 7.27 | 3.00x |
| write/marker.commit | standard | 3.27 | 20.11 | 6.14x |
| write/marker.commit | heavy | 3.47 | 44.59 | 12.84x |
| write/eraser.commit | standard | 2.48 | 9.85 | 3.97x |
| write/eraser.commit | heavy | 2.87 | 22.66 | 7.90x |
| edit/undo | standard | 2.92 | 10.49 | 3.60x |
| edit/undo | heavy | 4.14 | 19.66 | 4.75x |
| edit/redo | standard | 2.63 | 9.88 | 3.75x |
| edit/redo | heavy | 3.15 | 19.15 | 6.08x |
| scroll/pan.step (zoom 1) | standard | 1.82 | 1.46 | 0.80x |
| scroll/pan.step (zoom 2) | standard | 1.59 | 1.34 | 0.85x |
| scroll/pan.step (zoom 1) | heavy | 2.84 | 1.85 | 0.65x |
| zoom/step | standard | 9.09 | 6.41 | 0.70x |
| zoom/step | heavy | 23.05 | 18.63 | 0.81x |
| save/saveAs | standard | 7.87 | 8.05 | 1.02x |
| export/pdf.direct | standard | 224.99 | 223.71 | 0.99x |
| export/pdf.direct | heavy | 904.96 | 900.92 | 1.00x |
| export/snbx | heavy | 364.29 | 363.98 | 1.00x |
| peak RSS (MB) | — | 96.2 | 122.1 | +25.9 MB |

（完整 83 行见两份 JSON；`scroll/pan.step` 每档有两行 zoom=1.0/2.0。）

## 结论

1. **GPU 路径把“写字”相关交互放大了 4–13 倍**：每次 pen move 约 1.4ms（CPU 0.12–0.39ms），
   抬笔 commit 9.6–36.6ms（CPU 1.9–3.4ms），单笔总计 65–96ms（CPU 6.7–18.8ms）；
   Marker / Eraser / undo / redo 同趋势，且随档位（页数与页内对象数）加重。这与用户
   反馈的 V8 体感变卡一致，是该路径当前最主要的性能问题。
2. **GPU 路径只在“整窗静态重绘”上更快**：`open/repaint.full` 0.74ms vs 2–3ms（3–4 倍），
   滚动/缩放略快或持平；但 `open/attach.firstPaint` 反而慢 1.5–1.7 倍，viewport 创建多
   ~2ms，常驻内存多 ~26MB。
3. **保存/导出/加载与 GPU 路径无关**：两次运行一致（差异在噪声内），说明这些路径没有被
   GPU 改动波及，可作为后续守卫指标。
4. 写入路径的 CPU 基线样本低至 0.1–0.4ms/次且校验通过（笔画确实落盘到图层），说明
   benchmark 的同步重绘口径能够区分两条路径，可作为后续修 V8 卡顿的验收标准：
   目标是让 GPU 路径的 `write/*`、`edit/*`、`attach.firstPaint` 回到接近 CPU 基线的水平，
   同时保留 `repaint.full` 与滚动/缩放的收益。

## 复现

同一命令在 CI `.github/workflows/benchmark.yml` 中自动执行；本地/真机复现见
`benchmarks/README.md`。每次改动后用 `benchmark-cpu.json` / `benchmark-gpu.json` 与
本目录同环境 JSON 对齐比较。
