# SpeedyNote Cloud

<div align="center">

<img src="https://i.imgur.com/tesbk4U.png" width="180" alt="SpeedyNote Logo">

**跨平台手写笔记 · PDF 批注 · WebDAV 双向同步**

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)
[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20Android%20%7C%20iPadOS-brightgreen)]()
[![Qt](https://img.shields.io/badge/Qt-6.x-41CD52?logo=qt)]()

**[⬇️ 下载安装（稳定版 / Nightly 预览版）](https://llzzeerr.github.io/SpeedyNote-Cloud/)**

</div>

---

## 项目简介

SpeedyNote Cloud 是基于 [SpeedyNote](https://github.com/alpha-liu-01/SpeedyNote) 的跨平台手写笔记分支，面向用 iPad / 平板 / 手写笔做 PDF 批注和课堂笔记的用户。它保留原项目轻快、矢量手写、原生 C++ 的特点，并重点补上了云同步、图形加速与超大文档性能：

- **WebDAV 双向同步**：支持 Nextcloud、ownCloud 等 WebDAV 服务，笔记本与 PDF 自动双向同步，多本并行、并发传输，断网重连后自动补齐。
- **图形加速默认开启**：页面按区块缓存绘制结果，写字、平移、缩放只重画改动的小块；开启图形加速时落笔到显示明显更快，并会在设置/关于中显示当前状态与回退原因。
- **PDF 空白带**：可在 PDF 页指定高度插入可调高度的白色空白横带，用于在题目之间留白写答案；插入或调高后下方笔迹自动下移，可撤销，导出 PDF 与缩略图保持一致。
- **手写与批注**：压感笔、荧光笔、局部橡皮擦、多图层、无限画布、文本框与图片、链接对象、设备端手写 OCR、缩放书写窗；Apple Pencil 输入与手掌防误触优先保证跟手延迟。
- **跨平台**：Windows、Linux、macOS、Android、iPadOS 共用同一套 `.snb` / `.snbx` 笔记格式。

## 下载与版本区别

所有安装包统一发布在 **[下载页面](https://llzzeerr.github.io/SpeedyNote-Cloud/)**，并自动识别你的系统与芯片架构，也可在 [GitHub Releases](https://github.com/llzzeerr/SpeedyNote-Cloud/releases) 查看全部历史版本。

| 通道 | 说明 | 适合谁 |
|---|---|---|
| **稳定版（Stable）** | 版本名形如 `v1.6.3-v55`，经过完整验证的正式发布 | 日常记账、上课、工作使用 |
| **Nightly 预览版** | 版本名形如 `nightly-20261228`，每日自动构建，包含最新改动 | 想第一时间试新功能、愿意反馈问题 |

每个版本都在 Release 说明中附有一句简明注释，方便区分稳定版和 Nightly 的具体改动。

## 性能与验证

- **[性能变化表](./docs/PERFORMANCE.md)**：按版本记录编译时间、缓存命中率、每一步操作耗时、内存占用、同步耗时和大文档压力测试数据。
- **测试与基准全部在 GitHub Actions 运行**：Linux / Windows / macOS 三平台均启用编译缓存，单测与基准结果作为产物保留；大文档（500 / 1000 / 3000 页）基准按需触发。

## 快速链接

- [下载页面（GitHub Pages）](https://llzzeerr.github.io/SpeedyNote-Cloud/)
- [性能变化表](./docs/PERFORMANCE.md)
- [全部版本与更新注释](https://github.com/llzzeerr/SpeedyNote-Cloud/releases)
- [原上游项目 SpeedyNote](https://github.com/alpha-liu-01/SpeedyNote)

## 许可

GPL-3.0，详见 [LICENSE](./LICENSE)。
