# SpeedyNote CPU 渲染稳定版基线（v1.6.3-v55）

本文档记录最后一个纯 CPU 渲染的稳定版，供以后维护、对比 GPU 版本以及发新版时查阅。

## 基线信息

- 稳定版标签：`v1.6.3-v55`（GitHub Release 非 prerelease）
- 对应源码提交：`f80ff95`（与 `nightly-20261227-7` 为同一份代码）
- 发布对象：全平台 11 个资产（macOS arm64/x86_64、iPadOS IPA/deb、Android arm32/arm64、Windows amd64/arm64、Linux amd64/arm64 deb、fc45 x86_64 rpm）
- 发布渠道：下载页稳定版卡，清单为 `docs/latest.json`（由 `Publish download manifest` 自动生成）
- 定位：**CPU 稳定版**。后续 GPU 渲染实验只在 `nightly-*` 通道进行，不改动此版本。

## 包含的改动

- v60：激光基础帧缓存、Zoom Window 区域缓存与局部重绘（激光 `renderPageCalls` 121 → 1，Zoom 开关约 0.2–0.3 ms）。
- v61：Apple 打包 `CFBundleShortVersionString` / `CFBundleVersion` 保持纯数字 `1.6.3`，避免 Sideloadly 等安装器把 nightly 预发布版本判为降级而卸载重装、清空应用容器数据；CI 增加 plist 数字校验。
- v62：PDF 缺失时从云端按需下载（`Download from Cloud` 按钮，横幅与 PDF 源对话框均可触发），按 `sync.json` 映射从 WebDAV 下载到 `pdfs/` 并重新定位源。
- macOS Intel 构建：官方 universal ccache 预置 + main 分支缓存预热，Intel 构建时间从约 20 分钟降到约 8 分钟量级。
- 下载站点与清单：`docs/index.html` 支持稳定版 / Nightly 双通道，`publish-latest-json.yml` 自动刷新 `latest.json` 与 `nightly.json`。

## 当前渲染架构（重要事实）

- 内容绘制全部在 CPU：Qt Widgets `QWidget::paintEvent` → `QPainter` → `QRasterPaintEngine`，写入 `QImage` / `QPixmap` 后备缓冲；仓库没有 `QOpenGLWidget`、Qt Quick、RHI 或 Metal 绘制路径，GPU 只参与系统最后一步的窗口合成与显示。
- PDF 背景：MuPDF `fz_new_draw_device` + `fz_run_page` 在 CPU 光栅化成 `fz_pixmap`，逐行拷贝为 `QImage`，再 `QPixmap::fromImage` 缓存；缓存容量为可见页数 + 3（双栏 +6，最少 4 页），缩放改变 DPI 时旧缓存作为降级画面并异步重渲染。
- 墨迹：`VectorStroke` → `buildStrokePolygon` → `QPainter` 抗锯齿填充/圆头；`VectorLayer` 使用 Capped / Focus / Direct 三级缓存，单层缓存上限 `4096×4096`（约 64 MB），超过后整数除以下采样或退回 Focus/Direct。
- 文字：每个文本框一个 `QTextDocument`，布局按内容/字体缓存，但每次重绘都调用 `drawContents()` 重新通过 CPU 字形渲染；手势缩放时使用整页快照。
- 手势期间：缩放/平移使用视口缓存帧做缩放/平移 blit，结束后再整页清晰重绘；拖拽选中对象和套索变换使用整屏背景快照。
- 与 GoodNotes 的差距根源：GPU 瓦片墨迹与图层合成 vs Qt CPU 软件光栅、同步 GUI 主线程绘制、高 DPR × 缩放带来的像素量和内存拷贝。

## 已知限制

- 云端下载 PDF 需要：WebDAV 已配置，且该 PDF 曾上传同步、`sync.json` 中存在映射；从未上传过的源只能重新指定本地文件。
- iPad 应用容器被卸载清空后，已丢失的笔记库无法靠应用内按钮找回，只能依赖 iCloud / 本地备份或 WebDAV 同步中的已有数据。
- CPU 光栅架构下，注释密集页的文字整页重绘可达约 15–45 ms/帧（源码注释数据），首次同步 PDF 光栅化约 50–300 ms/页；大页面高缩放下缓存会被限制或降采样。
- 夜间版标签（`nightly-*`）均为 GitHub prerelease；Apple plist 版本仍为纯数字 `1.6.3`，完整版本标签仅体现在下载文件名与关于页。

## 发版与后续约定

- 继续发稳定版：从经 Nightly 验证的提交打下一个标签 `v1.6.3-v56`（或新版本号），由 CI 构建并自动更新 `docs/latest.json`。**不要移动或删除已有 tag / Release**（尤其 `v1.6.3-v55`）。
- 只有 `v*` 标签创建非 prerelease Release；`nightly-*` 标签保持 prerelease，避免覆盖稳定版入口。
- GPU / 新功能只在 `nightly-*` 上实验并验证；稳定版下载入口不会被 Nightly 构建影响。
- `public/main` 主要承载 `docs/` 下载页、清单自动提交和 CI 配置；功能开发在 `feat/ui-font-and-text-modes`，各平台构建直接 checkout 对应 tag，不依赖 main 的源码状态。旧分支（`feat/pdf-canvas-margins`、`fix/rightmost-file-manager-list`、`fix/text-font-paste-assets`）的提交均已包含在当前开发分支历史中，可安全删除远端旧分支引用。
