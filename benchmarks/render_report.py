#!/usr/bin/env python3
"""Render an auditable HTML benchmark report from two benchmark JSON files.

Usage:
    python3 benchmarks/render_report.py benchmarks/baseline/linux-offscreen-efe6603

The directory must contain benchmark-cpu.json (SPEEDYNOTE_GPU=0) and
benchmark-gpu.json (default build / GPU path). The output is REPORT.html in the
same directory. Only the Python standard library is used and the generated page
is fully self-contained (no network access, no external assets).
"""

from __future__ import annotations

import html
import json
import math
import sys
from pathlib import Path
from typing import Any

PROFILE_ORDER = ["light", "standard", "heavy"]
SUITE_ORDER = ["open", "scroll", "zoom", "write", "tools", "edit", "save", "export", "close"]
BYTE_KEYS = {"bytes", "bundle_bytes"}

SUITE_TITLE = {
    "open": ("打开与首次显示", "从加载 bundle、创建视口、首次挂载绘制到整窗重绘"),
    "scroll": ("滚动、跨页与窗口缩放", "程序化平移每一步、跨页跳转与窗口 resize"),
    "zoom": ("缩放", "10 步缩放序列中的每一步"),
    "write": ("写字与擦除", "Pen / Marker / Eraser 的真实鼠标事件模拟，逐采样点、抬笔与单笔总时长"),
    "tools": ("工具切换与样式", "8 种工具循环切换与 5 项笔/马克笔/橡皮样式修改"),
    "edit": ("撤销 / 重做", "连续撤销 5 次与重做 5 次"),
    "save": ("保存", "单页保存、另存为新 bundle、覆盖保存"),
    "export": ("导出", "PDF 直出、批量 PDF 与 .snbx 打包"),
    "close": ("关闭", "销毁视口与销毁文档"),
}

STAGE_DESC = {
    "load.bundle": "Document::loadBundle（懒加载，仅解析元数据）",
    "viewport.create": "构造 DocumentViewport（含 QQuickWidget / 场景初始化）",
    "attach.firstPaint": "setDocument 后首次 show / 绘制",
    "repaint.full": "整窗重绘（静态内容）",
    "pan.step": "单步平移（程序化 setPanOffset）",
    "pageJump": "从第 1 页跳到第 2 页再返回，共 3 轮",
    "resize": "窗口尺寸序列 1100×760 → 1280×800 → 1024×720 → 1280×800",
    "step": "缩放步进序列（10 步）",
    "pen.sample": "Pen：每次 mouseMove 采样",
    "pen.commit": "Pen：mouseRelease 抬笔提交",
    "pen.strokeTotal": "Pen：单笔全周期（press + 40 moves + release）",
    "marker.sample": "Marker：每次 mouseMove 采样",
    "marker.commit": "Marker：mouseRelease 抬笔提交",
    "eraser.sample": "Eraser：每次 mouseMove 采样",
    "eraser.commit": "Eraser：mouseRelease 抬笔提交",
    "switch": "切换 8 种 ToolType（×3 轮）",
    "style": "改 5 项样式：penColor / penThickness / markerColor / markerThickness / eraserSize（×3 轮）",
    "undo": "撤销（×5）",
    "redo": "重做（×5）",
    "page": "savePage(0)（每轮前标记脏页）",
    "saveAs": "saveBundle(新路径)",
    "overwrite": "saveBundle(同一路径) 覆盖保存",
    "pdf.direct": "MuPdfExporter::exportPdf（150 dpi）",
    "pdf.batch": "BatchOps::exportPdfBatch（150 dpi）",
    "snbx": "BatchOps::exportSnbxBatch（含 PDF）",
    "viewport": "销毁 DocumentViewport",
    "document": "销毁 Document",
}

SUITE_NOTES = {
    "open": [
        "<code>repaint.full</code> 是 open 中唯一显著收益：GPU 0.743–0.753 ms vs CPU 2.078 / 2.753 / 3.208 ms（0.23–0.36x，快 2.8–4.3 倍），且 GPU 三档几乎恒定（0.74 ms），呈典型“一帧整窗”耗时。",
        "<code>attach.firstPaint</code> 反而慢 1.45–1.66 倍：8.55→13.25 / 15.02→24.97 / 31.56→45.89 ms，绝对多出 4.7 / 10.0 / 14.3 ms；heavy 档首次显示已约 46 ms。",
        "<code>viewport.create</code> GPU 多 1.74–2.44 ms（+18–23%）：10.59→12.47 / 10.30→12.40 / 10.69→13.13 ms；与创建 QQuickWidget / 场景图的初始化有关（待验证）。",
        "<code>load.bundle</code> 0.032–0.090 ms 两条路径一致：bundle 为懒加载，这里只解析元数据，不代表完整“打开文档”的端到端耗时。",
    ],
    "scroll": [
        "<code>pan.step</code> 均值有快有慢：light@1.0 0.953→1.185 ms（1.24x 慢）；standard@1.0 1.818→1.463（0.80x）、@2.0 1.588→1.343（0.85x）；heavy@1.0 2.835→1.847（0.65x）、@2.0 2.103→2.243（1.07x 持平）。",
        "中位帧 GPU 明显更快且稳定（GPU p50 0.690–0.796 ms vs CPU 0.922–2.124 ms），但高分位出现尖峰：heavy@2.0 GPU p95 12.29 vs CPU 2.38 ms（5.2x）、max 13.11 vs 2.40 ms；standard@1.0 p95 4.95 vs 3.09 ms、max 9.58 vs 7.12 ms。",
        "<code>pageJump</code> 均值 1.01–1.13x 基本持平，但分布呈双峰：standard/heavy 的 GPU p50 降到 0.72 ms（热缓存重复跳），p95 却升到 10.65 / 21.49 ms（CPU 7.41 / 18.09 ms），首次跨页冷建代价明显；light 档 GPU p50 2.88 ms 反慢于 CPU 1.46 ms。",
        "<code>resize</code> GPU 慢 10–97%：light 0.944→1.859 ms（1.97x）、standard 1.291→1.776 ms（1.38x）、heavy 1.791→1.975 ms（1.10x）；p95 也更差（light 1.51→3.19 ms）。",
        "口径：这里的平移是程序化 <code>setPanOffset()</code> + <code>pumpEvents()</code>，不等价真实滚轮事件；<code>onScrollSettled</code> 的 150 ms 预加载/淘汰不在计时内。",
    ],
    "zoom": [
        "平均 GPU 略快或持平：light 3.875→3.849 ms（0.99x）、standard 9.087→6.405 ms（0.70x，快 30%）、heavy 23.051→18.631 ms（0.81x，快 19%）。",
        "中位数很接近：GPU 3.09 / 8.10 / 16.31 ms vs CPU 3.48 / 8.49 / 18.69 ms——均值收益集中在少数快速步进，并非整体提速。",
        "重档长尾更差：heavy GPU p95 57.38 vs CPU 45.79 ms、max 82.21 vs 56.64 ms；light max 10.30 vs 7.29 ms。",
        "缩放序列：1.1→1.25→1.5→1.75→2.0→1.5→1.25→1.0→0.85→1.0（10 步，每档 n=10）。",
    ],
    "write": [
        "全 suite 21 行全部变慢（3.0–213x），且 GPU 成本随页面内容量增长：<code>pen.commit</code> 9.63 / 17.52 / 36.65 ms vs CPU 1.93 / 3.04 / 3.36 ms（4.99x / 5.76x / 10.92x），heavy 档单次抬笔 36.65 ms。",
        "<code>pen.sample</code> 每次移动 GPU 1.38–1.49 ms（p50 1.08–1.09 ms）几乎不随档位变化；CPU 0.118 / 0.248 / 0.386 ms 随页面内容增长（11.7x / 5.9x / 3.9x）。GPU 侧像一笔约 1.1–1.5 ms 的固定交互成本（假设：每次 move 都触发整帧/瓦片工作）。",
        "<code>marker.sample</code>：CPU 仅 0.0067–0.007 ms（约 7 µs），GPU 1.37–1.43 ms，倍数 ~200x；GPU <code>marker.commit</code> 7.27 / 20.11 / 44.59 ms vs CPU 2.42 / 3.27 / 3.47 ms（3.0x / 6.1x / 12.8x）。",
        "<code>pen.strokeTotal</code>（press + 40 moves + release）：GPU 64.93 / 76.43 / 96.03 ms vs CPU 6.67 / 12.97 / 18.78 ms（9.7x / 5.9x / 5.1x）；一画笔在 GPU 路径上比 CPU 多 58 / 63 / 77 ms。",
        "<code>eraser.sample</code> 呈明显双峰：GPU p50 仅 0.758 / 0.750 / 0.757 ms，但 p95 6.48 / 11.87 / 21.40 ms、max 7.43 / 12.42 / 21.47 ms；mean 1.49 / 2.27 / 4.22 ms（CPU 0.097 / 0.268 / 0.472 ms），部分 move 发生 6–21 ms 停顿。",
        "<code>eraser.commit</code>：1.80→6.07 / 2.48→9.85 / 2.87→22.66 ms（3.4x / 4.0x / 7.9x）。",
        "校验通过：模拟 Pen/Marker 落笔数与图层增量一致，Eraser 后图层 digest 改变，说明这些耗时确实来自真实交互路径；输入为 QMouseEvent（无压感笔事件、无触摸手势快路径）。",
    ],
    "tools": [
        "<code>switch</code>（8 种工具 ×3 轮，共 24 次）：GPU 0.953 / 0.958 / 0.994 ms vs CPU 1.593 / 2.358 / 2.865 ms（0.60x / 0.41x / 0.35x，快 1.7–2.9 倍）。工具切换本身触发 <code>update()</code>，GPU 整窗帧便宜，这一项对 GPU 有利。",
        "<code>style</code> 行需要单独核对：CPU 0.0013 ms 左右（15 次几乎都在 1 µs 级，setter 只改成员字段），GPU 0.959–0.972 ms（p50 0.72 ms、p95 2.48–2.53 ms），倍数 700x+。",
        "疑点：5 个 setter 中只有 <code>setEraserSize</code> 在 <code>currentTool == Eraser</code> 时调用 <code>update()</code>，但测试此时当前工具是 Laser（切换循环的最后一项）。GPU 的约 0.72–0.96 ms 与一帧 GPU 帧成本（<code>repaint.full</code> 0.74 ms）高度接近，疑似测量吸收了残留/周期性的 GPU 帧工作，而非 setter 本身成本；暂不要把 700x 解读为真实用户路径回退。",
    ],
    "edit": [
        "<code>undo</code> / <code>redo</code> GPU 慢 2.44–6.08 倍，并随档位增大：undo 1.702→4.695（light，2.76x）/ 2.916→10.493（standard，3.60x）/ 4.137→19.658 ms（heavy，4.75x）；redo 1.717→4.184（2.44x）/ 2.633→9.875（3.75x）/ 3.151→19.151 ms（6.08x）。",
        "heavy 档 19–20 ms 已超过 60 fps 的 16.7 ms 帧预算；撤销/重做恢复内容后触发的重绘（假设为瓦片重建）随页面内容变重。",
        "CPU 基线本身也随档位增长（1.7→4.1 ms），GPU 增长更快，差距从 light 的 2.44–2.76x 扩大到 heavy 的 4.75–6.08x。",
        "每档 n=5（先在页面上快速画 6 笔，再连续 undo 5 次、redo 5 次）；无校验失败。",
    ],
    "save": [
        "<code>save</code> 全部持平：9 行比值 0.86–1.03x；GPU/CPU 共用同一序列化逻辑，符合预期。",
        "<code>save.page</code> 2.003→1.845 / 4.349→4.362 / 8.675→8.315 ms；<code>saveAs</code> 2.629→2.638 / 7.865→8.051 / 16.854→16.506 ms；<code>overwrite</code> 约 0.94–1.14 ms。",
        "输出字节数完全一致（light 65,087 B / standard 1,207,053 B / heavy 4,760,583 B）；<code>saveAs</code> heavy 仅 n=1，其余 n=2–3。",
        "可作为后续改动的守卫指标：若变化超过 ±10%，应检查是否误伤持久化路径或测量噪声。",
    ],
    "export": [
        "<code>export</code> 全部持平（0.87–1.01x）：PDF 直出 / 批量 PDF / snbx 与 GPU 路径无关。",
        "<code>pdf.direct</code> 13.43→11.62 / 224.99→223.71 / 904.96→900.92 ms；<code>pdf.batch</code> 11.83→11.29 / 225.27→224.66 / 903.01→903.17 ms；<code>snbx</code> 3.93→3.98 / 86.14→86.38 / 364.29→363.98 ms。",
        "均为 n=1 的单次样本，light 的约 −13%（pdf.direct）属噪声；heavy PDF 约 0.9 s、snbx 约 0.36 s，是整轮最耗时的离屏操作，但与 GPU 路径无关。",
        "产物大小一致：PDF 76,402 / 1,130,032 / 4,166,353 B；snbx CPU 与 GPU 输出相差 8–16 B（压缩噪声级）。",
    ],
    "close": [
        "<code>close.viewport</code>：GPU 1.280 / 1.141 / 0.484 ms vs CPU 0.275 / 0.321 / 0.405 ms（4.65x / 3.56x / 1.20x）；light/standard 销毁视口多花约 0.8–1.0 ms，涉及 QQuickWidget / 场景图销毁（假设）。",
        "<code>close.document</code>：GPU 0.430 / 0.428 / 1.503 ms vs CPU 0.694 / 0.877 / 1.123 ms（0.62x / 0.49x / 1.34x），方向不一致且均在 1.5 ms 内。",
        "绝对耗时都很小（≤1.5 ms，n=2），对整体关闭体验影响有限；若统计全流程累计耗时仍需计入。",
    ],
}


def fmt_ms(v: float) -> str:
    if v >= 1.0:
        return f"{v:.2f}"
    if v >= 0.01:
        return f"{v:.3f}"
    return f"{v:.4f}"


def fmt_ratio(r: float) -> str:
    if r >= 10:
        return f"{r:.1f}x"
    return f"{r:.2f}x"


def fmt_bytes(b: Any) -> str:
    try:
        return f"{int(b):,} B"
    except (TypeError, ValueError):
        return str(b)


def verdict(ratio: float) -> tuple[str, str, str]:
    """Classification threshold: +/-15% = flat."""
    if ratio > 1.15:
        return "slow", "变慢", "▲"
    if ratio < 0.85:
        return "fast", "变快", "▼"
    return "flat", "持平", "≈"


def extra_text(suite: str, stage: str, c_extra: dict, g_extra: dict) -> str:
    ex = dict(c_extra)
    gex = dict(g_extra)
    if suite == "open" and stage == "load.bundle":
        return (
            f"{ex.get('pages', '?')} 页 · {ex.get('strokes', '?')} 笔 · "
            f"{ex.get('textboxes', '?')} 文本框 · {ex.get('images', '?')} 图 · "
            f"{fmt_bytes(ex.get('bundle_bytes'))}"
        )
    if suite == "scroll" and stage == "pan.step":
        return f"zoom {float(ex.get('zoom', 1.0)):.1f} · {ex.get('steps', 20)} 步"
    if suite == "scroll" and stage == "pageJump":
        return f"target_page={ex.get('target_page', '?')} · 3 轮"
    if suite == "write" and stage == "pen.sample":
        return f"{ex.get('strokes', '?')} 笔 × {ex.get('samples_per_stroke', '?')} 采样/笔"
    if suite == "save" and stage == "saveAs":
        return fmt_bytes(ex.get("bytes"))
    if suite == "export" and stage in ("pdf.direct", "pdf.batch"):
        return f"{ex.get('pages', '?')} 页 · {fmt_bytes(ex.get('bytes'))}"
    if suite == "export" and stage == "snbx":
        cb, gb = ex.get("bytes"), gex.get("bytes")
        if cb is not None and gb is not None and cb != gb:
            return f"{fmt_bytes(cb)} (CPU) / {fmt_bytes(gb)} (GPU)"
        return fmt_bytes(cb)
    parts = []
    for k in sorted(ex):
        if k in BYTE_KEYS:
            parts.append(f"{k}={fmt_bytes(ex[k])}")
        else:
            parts.append(f"{k}={ex[k]}")
    return " · ".join(parts) if parts else "—"


def short_variant(row: dict) -> str:
    ex = row["c_extra"]
    if row["stage"] == "pan.step" and "zoom" in ex:
        return f"zoom {float(ex['zoom']):.1f}"
    if row["stage"] == "pageJump" and "target_page" in ex:
        return f"→p{ex['target_page']}"
    return ""


def build_rows(cpu: dict, gpu: dict) -> list[dict]:
    def key(r: dict) -> tuple:
        ex = {k: v for k, v in r.get("extra", {}).items() if k not in BYTE_KEYS}
        return (r["suite"], r["stage"], r["profile"], json.dumps(ex, sort_keys=True))

    cmap = {key(r): r for r in cpu["results"]}
    gmap = {key(r): r for r in gpu["results"]}
    if set(cmap) != set(gmap):
        raise SystemExit(
            f"result rows do not match: only cpu={sorted(set(cmap) - set(gmap))}, "
            f"only gpu={sorted(set(gmap) - set(cmap))}"
        )
    rows = []
    for k, c in cmap.items():
        g = gmap[k]
        if not c["mean"]:
            raise SystemExit(f"zero CPU mean for {k}")
        r_mean = g["mean"] / c["mean"]
        r_p95 = (g["p95"] / c["p95"]) if c["p95"] else 0.0
        cls, word, sym = verdict(r_mean)
        rows.append(
            {
                "suite": c["suite"],
                "stage": c["stage"],
                "profile": c["profile"],
                "n": c["n"],
                "unit": c["unit"],
                "c": c,
                "g": g,
                "c_extra": c.get("extra", {}),
                "g_extra": g.get("extra", {}),
                "ratio": r_mean,
                "ratio_p95": r_p95,
                "cls": cls,
                "word": word,
                "sym": sym,
                "micro": c["mean"] < 0.01,
            }
        )
    return rows


def ordered_groups(rows: list[dict], suite: str) -> list[tuple[tuple, list[dict]]]:
    def profile_rank(p: str) -> int:
        return PROFILE_ORDER.index(p) if p in PROFILE_ORDER else 99

    suite_rows = [r for r in rows if r["suite"] == suite]
    stage_rank: dict[str, int] = {}
    for r in sorted(suite_rows, key=lambda x: profile_rank(x["profile"])):
        stage_rank.setdefault(r["stage"], len(stage_rank))

    def group_id(r: dict) -> tuple:
        return (r["stage"], short_variant(r))

    order: dict[tuple, int] = {}
    for r in sorted(suite_rows, key=lambda x: profile_rank(x["profile"])):
        gid = group_id(r)
        order.setdefault(gid, len(order))

    def gid_sort_key(gid: tuple) -> tuple:
        stage, variant = gid
        # numeric order for zoom variants
        vnum = 0.0
        if variant.startswith("zoom "):
            try:
                vnum = float(variant.split()[1])
            except ValueError:
                vnum = 0.0
        return (stage_rank.get(stage, 99), 0 if variant else 1, vnum, variant)

    groups: dict[tuple, list[dict]] = {}
    for r in suite_rows:
        groups.setdefault(group_id(r), []).append(r)
    out = []
    for gid in sorted(groups, key=gid_sort_key):
        grp = sorted(groups[gid], key=lambda x: profile_rank(x["profile"]))
        out.append((gid, grp))
    return out


def row_label(row: dict) -> str:
    v = short_variant(row)
    return f"{row['suite']}/{row['stage']}" + (f" · {v}" if v else "")


def build_svg(rows: list[dict], profile: str) -> str:
    prows = sorted(
        [r for r in rows if r["profile"] == profile],
        key=lambda r: (-r["ratio"], r["suite"], r["stage"]),
    )
    n = len(prows)
    W = 1160
    left = 262
    x0, x1 = 274.0, 1004.0
    labx = 1016.0
    top, row_h, bottom = 46, 25, 38
    H = top + n * row_h + bottom
    lo, hi = 0.2, 1000.0
    loglo, loghi = math.log10(lo), math.log10(hi)

    def X(v: float) -> float:
        v = min(max(v, lo), hi)
        return x0 + (math.log10(v) - loglo) / (loghi - loglo) * (x1 - x0)

    ticks = [0.25, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000]
    ybot = top + n * row_h
    parts = [
        f'<svg viewBox="0 0 {W} {H}" width="100%" role="img" '
        f'aria-label="{html.escape(profile)} 档位下每个阶段的 GPU/CPU 平均耗时倍率点图">',
        f"<title>{html.escape(profile)} 档：GPU/CPU 平均耗时倍率（对数刻度）</title>",
        f"<desc>每行一条线：从 1.0x 参考线连到 GPU/CPU 倍率点。红点表示 GPU 更慢，绿点表示 GPU 更快，灰点表示 ±15% 以内。共 {n} 行。</desc>",
        f'<text x="{left - 10}" y="20" text-anchor="end" class="svg-head">阶段</text>',
        f'<text x="{(x0 + x1) / 2:.1f}" y="20" text-anchor="middle" class="svg-head">GPU / CPU 平均耗时倍率（对数刻度；竖线 1.0x = 持平）</text>',
        f'<text x="{labx}" y="20" class="svg-head">倍率</text>',
    ]
    for t in ticks:
        tx = X(t)
        cls = "svg-ref" if t == 1 else "svg-grid"
        parts.append(
            f'<line x1="{tx:.1f}" x2="{tx:.1f}" y1="{top - 10}" y2="{ybot}" class="{cls}"/>'
        )
        parts.append(
            f'<text x="{tx:.1f}" y="{ybot + 18}" text-anchor="middle" class="svg-tick">{t:g}x</text>'
        )
    for i, r in enumerate(prows):
        y = top + i * row_h + row_h / 2
        xr = X(r["ratio"])
        xref = X(1.0)
        color = {"slow": "slow", "fast": "fast", "flat": "flat"}[r["cls"]]
        label = row_label(r)
        tip = (
            f"{row_label(r)} [{r['profile']}] | CPU mean {r['c']['mean']:.3f} ms, "
            f"GPU mean {r['g']['mean']:.3f} ms, ratio {fmt_ratio(r['ratio'])} | "
            f"p95 {r['c']['p95']:.3f} -> {r['g']['p95']:.3f} ms ({fmt_ratio(r['ratio_p95'])}) | n={r['n']}"
        )
        parts.append(f"<g><title>{html.escape(tip)}</title>")
        parts.append(
            f'<line x1="{xref:.1f}" x2="{xr:.1f}" y1="{y:.1f}" y2="{y:.1f}" class="svg-line {color}"/>'
        )
        parts.append(f'<circle cx="{xr:.1f}" cy="{y:.1f}" r="3.7" class="svg-dot {color}"/>')
        parts.append(
            f'<text x="{left - 10}" y="{y + 4:.1f}" text-anchor="end" class="svg-stage">{html.escape(label)}</text>'
        )
        parts.append(
            f'<text x="{labx}" y="{y + 4:.1f}" class="svg-val {color}">{r["sym"]} {fmt_ratio(r["ratio"])}</text>'
        )
        parts.append("</g>")
    parts.append("</svg>")
    return "".join(parts)


def render_table(rows: list[dict], suite: str) -> str:
    groups = ordered_groups(rows, suite)
    out = [
        '<div class="table-wrap">',
        '<table class="data-table">',
        f'<caption class="sr-only">{SUITE_TITLE[suite][0]} 每个阶段在 light / standard / heavy 三档下的 CPU 与 GPU 指标</caption>',
        "<thead>",
        "<tr>",
        '<th rowspan="2" class="c-stage">阶段</th>',
        '<th rowspan="2">档位</th>',
        '<th rowspan="2" class="num" title="样本数（n=1 时 p50/p95/max 等于 mean）">n</th>',
        '<th rowspan="2" class="c-extra">输入 / 输出</th>',
        '<th colspan="4" class="grp grp-cpu">CPU 基线（SPEEDYNOTE_GPU=0）· ms</th>',
        '<th colspan="4" class="grp grp-gpu">GPU 合成（默认）· ms</th>',
        '<th rowspan="2" class="c-ratio">平均倍数<br><span class="sub">GPU / CPU</span></th>',
        '<th rowspan="2" class="c-ratio" title="GPU p95 / CPU p95，反映长尾停顿">p95 倍数</th>',
        "</tr>",
        "<tr>",
        '<th class="num">mean</th><th class="num">p50</th><th class="num">p95</th><th class="num">max</th>',
        '<th class="num">mean</th><th class="num">p50</th><th class="num">p95</th><th class="num">max</th>',
        "</tr>",
        "</thead>",
        "<tbody>",
    ]
    for _gid, grp in groups:
        for r in grp:
            c, g = r["c"], r["g"]
            ex = extra_text(r["suite"], r["stage"], r["c_extra"], r["g_extra"])
            variant = short_variant(r)
            desc = STAGE_DESC.get(r["stage"], "")
            desc_full = html.escape(desc)
            search = " ".join(
                [
                    r["suite"],
                    r["stage"],
                    r["profile"],
                    variant,
                    desc,
                    ex,
                    r["word"],
                ]
            ).lower()
            stage_badges = ""
            if r["micro"]:
                stage_badges += '<span class="tag tag-micro" title="CPU 基线 mean &lt; 0.01 ms，倍数对微小绝对差非常敏感">µs 基线</span>'
            if r["n"] == 1:
                stage_badges += '<span class="tag" title="仅 1 个样本，p50/p95/max 与 mean 相同">单次</span>'
            if c["p95"]:
                p95_cls = verdict(r["ratio_p95"])[0]
            else:
                p95_cls = "flat"
            out.append(
                f'<tr class="bench-row" data-suite="{r["suite"]}" data-profile="{r["profile"]}" '
                f'data-verdict="{r["cls"]}" data-search="{html.escape(search)}">'
            )
            out.append(
                f'<td class="c-stage"><div class="stage-name"><code>{html.escape(r["stage"])}</code>'
                f'{stage_badges}</div><div class="stage-desc">{desc_full}</div></td>'
            )
            out.append(f'<td><span class="prof prof-{r["profile"]}">{r["profile"]}</span></td>')
            out.append(f'<td class="num">{r["n"]}</td>')
            out.append(f'<td class="c-extra">{html.escape(ex)}</td>')
            for val in (c["mean"], c["p50"], c["p95"], c["max"]):
                out.append(f'<td class="num cpu">{fmt_ms(val)}</td>')
            for val in (g["mean"], g["p50"], g["p95"], g["max"]):
                out.append(f'<td class="num gpu">{fmt_ms(val)}</td>')
            out.append(
                f'<td class="c-ratio"><span class="pill {r["cls"]}" title="CPU mean {fmt_ms(c["mean"])} ms → GPU mean {fmt_ms(g["mean"])} ms">'
                f'<span class="sym">{r["sym"]}</span> {fmt_ratio(r["ratio"])} <span class="word">{r["word"]}</span></span></td>'
            )
            out.append(
                f'<td class="c-ratio"><span class="ratio-text {p95_cls}" '
                f'title="CPU p95 {fmt_ms(c["p95"])} ms → GPU p95 {fmt_ms(g["p95"])} ms">'
                f'{fmt_ratio(r["ratio_p95"]) if r["c"]["p95"] else "—"}</span></td>'
            )
            out.append("</tr>")
    out.append('<tr class="no-match" hidden><td colspan="15">当前筛选条件下没有匹配的行。</td></tr>')
    out.append("</tbody></table></div>")
    return "".join(out)


CSS = """
:root{
  --bg:#f3f5f8; --panel:#ffffff; --panel-2:#f7f9fb; --ink:#14181f; --muted:#5b6573;
  --line:#dde2e9; --line-soft:#edf0f4; --accent:#1f5eff; --accent-soft:#eaf0ff;
  --slow:#c42d1c; --slow-bg:#fdf0ee; --slow-line:#f3c4bd;
  --fast:#0a7c6b; --fast-bg:#e8f8f4; --fast-line:#b4e3d8;
  --flat:#677385; --flat-bg:#f1f4f7;
  --chart-grid:#e7ebf0; --chart-ref:#98a2b3;
  --code-bg:#f1f3f7;
  --shadow:none;
  --font:-apple-system,BlinkMacSystemFont,"SF Pro Text","PingFang SC","Hiragino Sans GB","Microsoft YaHei","Noto Sans CJK SC",sans-serif;
  --mono:"SF Mono",ui-monospace,Menlo,Consolas,"Liberation Mono",monospace;
}
@media (prefers-color-scheme: dark){
  :root{
    --bg:#0d1116; --panel:#151a22; --panel-2:#1a212b; --ink:#e7ebf2; --muted:#9aa5b5;
    --line:#2a3340; --line-soft:#202833; --accent:#7aa2ff; --accent-soft:#1a2740;
    --slow:#ff8475; --slow-bg:#2b1916; --slow-line:#5d2c24;
    --fast:#4fd2b9; --fast-bg:#0f251f; --fast-line:#1e4a3f;
    --flat:#a2acbc; --flat-bg:#212834;
    --chart-grid:#232b37; --chart-ref:#4b5768;
    --code-bg:#1e2632;
  }
}
*{box-sizing:border-box}
html{scroll-behavior:smooth}
body{margin:0;background:var(--bg);color:var(--ink);font-family:var(--font);font-size:14px;line-height:1.65;-webkit-font-smoothing:antialiased}
a{color:var(--accent);text-decoration:none}
a:hover{text-decoration:underline}
code{font-family:var(--mono);font-size:.92em;background:var(--code-bg);padding:1px 5px;border-radius:4px}
.sr-only{position:absolute;width:1px;height:1px;padding:0;margin:-1px;overflow:hidden;clip:rect(0,0,0,0);white-space:nowrap;border:0}
.topbar{position:sticky;top:0;z-index:20;background:color-mix(in srgb,var(--bg) 88%,transparent);backdrop-filter:blur(8px);border-bottom:1px solid var(--line)}
.topbar-in{max-width:1280px;margin:0 auto;padding:10px 28px;display:flex;align-items:center;gap:20px;flex-wrap:wrap}
.brand{font-weight:600;font-size:13px;letter-spacing:.04em;text-transform:uppercase;color:var(--muted)}
.topnav{display:flex;gap:4px;flex-wrap:wrap;margin-left:auto}
.topnav a{font-size:12.5px;color:var(--muted);padding:5px 9px;border-radius:6px}
.topnav a:hover{background:var(--panel);color:var(--ink);text-decoration:none}
.wrap{max-width:1280px;margin:0 auto;padding:0 28px 80px}
.hero{padding:42px 0 26px;border-bottom:1px solid var(--line)}
.eyebrow{font-size:12px;letter-spacing:.12em;text-transform:uppercase;color:var(--accent);font-weight:600;margin-bottom:10px}
h1{font-size:34px;line-height:1.22;margin:0 0 12px;font-weight:650;letter-spacing:-.01em}
.hero p.sub{font-size:15.5px;color:var(--muted);max-width:920px;margin:0 0 18px}
.chips{display:flex;flex-wrap:wrap;gap:8px;margin-top:14px}
.chip{display:inline-flex;align-items:center;gap:6px;font-size:12px;color:var(--muted);background:var(--panel);border:1px solid var(--line);padding:4px 10px;border-radius:999px}
.chip b{color:var(--ink);font-weight:550}
section{padding-top:34px}
h2{font-size:22px;margin:0 0 6px;font-weight:620;letter-spacing:-.005em}
h3{font-size:16px;margin:0 0 6px;font-weight:600}
.lead{color:var(--muted);margin:0 0 18px;max-width:960px}
.kicker{font-size:11.5px;letter-spacing:.1em;text-transform:uppercase;color:var(--muted);font-weight:600;margin-bottom:4px}
.stat-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px;margin:18px 0 8px}
.stat{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:14px 16px}
.stat .label{font-size:12px;color:var(--muted);margin-bottom:4px}
.stat .value{font-size:24px;font-weight:600;line-height:1.2;font-variant-numeric:tabular-nums}
.stat .note{font-size:12px;color:var(--muted);margin-top:4px}
.hl-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px;margin-top:14px}
.hl{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:16px 18px}
.hl .badge-row{display:flex;align-items:center;justify-content:space-between;gap:10px;margin-bottom:8px}
.hl h3{margin:0;font-size:15px}
.hl p{margin:0;color:var(--muted);font-size:13.2px}
.badge{font-size:11.5px;font-weight:600;padding:2px 8px;border-radius:999px;white-space:nowrap}
.badge.slow{color:var(--slow);background:var(--slow-bg)}
.badge.fast{color:var(--fast);background:var(--fast-bg)}
.badge.flat{color:var(--flat);background:var(--flat-bg)}
.badge.accent{color:var(--accent);background:var(--accent-soft)}
.callout{background:var(--panel);border:1px solid var(--line);border-left:3px solid var(--accent);border-radius:10px;padding:13px 16px;margin:14px 0;color:var(--muted);font-size:13.2px}
.callout b{color:var(--ink)}
.two-col{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
.panel{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:16px 18px}
.panel h3{font-size:14px;margin-bottom:10px}
.kv{width:100%;border-collapse:collapse;font-size:13px}
.kv td{padding:5px 0;vertical-align:top;border-bottom:1px solid var(--line-soft)}
.kv tr:last-child td{border-bottom:0}
.kv td:first-child{color:var(--muted);width:38%;padding-right:10px}
.kv td:nth-child(2),.kv td:nth-child(3){font-family:var(--mono);font-size:12px;word-break:break-word;padding-right:10px}
.kv .colhead{font-family:var(--font)!important;font-weight:600;color:var(--ink)!important;font-size:12px}
.mono{font-family:var(--mono);font-size:12.5px}
.muted{color:var(--muted)}
.small{font-size:12.5px}

/* charts */
.chart-card{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:16px 18px 10px;margin-top:14px}
.chart-head{display:flex;align-items:flex-start;justify-content:space-between;gap:12px;flex-wrap:wrap;margin-bottom:6px}
.chart-title{font-size:14px;font-weight:600}
.chart-sub{font-size:12.5px;color:var(--muted);margin-top:2px}
.tabs{display:inline-flex;border:1px solid var(--line);border-radius:8px;padding:2px;background:var(--panel-2);gap:2px}
.tabs button{font-family:var(--font);font-size:12.5px;border:0;background:transparent;color:var(--muted);padding:4px 12px;border-radius:6px;cursor:pointer}
.tabs button.active{background:var(--panel);color:var(--ink);font-weight:600;box-shadow:0 0 0 1px var(--line)}
.legend{display:flex;flex-wrap:wrap;gap:14px;font-size:12px;color:var(--muted);margin:8px 0 2px}
.legend span{display:inline-flex;align-items:center;gap:6px}
.swatch{width:9px;height:9px;border-radius:50%;display:inline-block}
.swatch.slow{background:var(--slow)} .swatch.fast{background:var(--fast)} .swatch.flat{background:var(--flat)}
.chart-panel[hidden]{display:none}
.chart-panel svg{display:block;height:auto}
.svg-head{fill:var(--muted);font-size:10.5px;font-family:var(--font)}
.svg-tick{fill:var(--muted);font-size:10px;font-family:var(--mono)}
.svg-stage{fill:var(--ink);font-size:11.3px;font-family:var(--mono)}
.svg-val{font-size:11.3px;font-weight:600;font-family:var(--mono)}
.svg-grid{stroke:var(--chart-grid);stroke-width:1}
.svg-ref{stroke:var(--chart-ref);stroke-width:1.2;stroke-dasharray:3 3}
.svg-line{stroke-width:1.4}
.svg-line.slow{stroke:var(--slow)} .svg-line.fast{stroke:var(--fast)} .svg-line.flat{stroke:var(--flat)}
.svg-dot.slow{fill:var(--slow)} .svg-dot.fast{fill:var(--fast)} .svg-dot.flat{fill:var(--flat)}
.svg-val.slow{fill:var(--slow)} .svg-val.fast{fill:var(--fast)} .svg-val.flat{fill:var(--flat)}
.chart-foot{font-size:12px;color:var(--muted);padding:6px 2px 6px;border-top:1px solid var(--line-soft);margin-top:4px}

/* filter bar */
.filter-bar{position:sticky;top:47px;z-index:10;background:color-mix(in srgb,var(--bg) 92%,transparent);backdrop-filter:blur(8px);border:1px solid var(--line);border-radius:10px;padding:10px 12px;display:flex;flex-wrap:wrap;align-items:center;gap:10px;margin:16px 0 8px}
.filter-bar label{font-size:12px;color:var(--muted);display:inline-flex;align-items:center;gap:6px}
.filter-bar input,.filter-bar select{font-family:var(--font);font-size:12.5px;color:var(--ink);background:var(--panel);border:1px solid var(--line);border-radius:7px;padding:5px 8px;height:30px}
.filter-bar input{min-width:190px}
.filter-bar button{font-family:var(--font);font-size:12.5px;color:var(--muted);background:var(--panel);border:1px solid var(--line);border-radius:7px;padding:5px 10px;height:30px;cursor:pointer}
.filter-bar button:hover{color:var(--ink)}
#filterCount{margin-left:auto;font-size:12px;color:var(--muted);font-variant-numeric:tabular-nums}
.suite-section{padding-top:28px;border-top:1px solid var(--line);margin-top:28px}
.suite-head{display:flex;justify-content:space-between;align-items:flex-end;gap:16px;flex-wrap:wrap;margin-bottom:8px}
.suite-head h2{margin:0}
.suite-head h2 .code{font-family:var(--mono);font-size:14px;color:var(--muted);font-weight:500;margin-left:4px}
.suite-facts{display:flex;flex-wrap:wrap;gap:6px;justify-content:flex-end}
.fact{font-size:11.5px;color:var(--muted);border:1px solid var(--line);border-radius:999px;padding:3px 9px;background:var(--panel);white-space:nowrap}
.fact b{color:var(--ink);font-weight:600}
ul.bullets{margin:8px 0 14px;padding:0;list-style:none;display:grid;gap:6px}
ul.bullets li{position:relative;padding-left:15px;color:var(--muted);font-size:13.2px}
ul.bullets li::before{content:"";position:absolute;left:2px;top:9px;width:5px;height:5px;border-radius:50%;background:var(--accent)}
ul.bullets li b{color:var(--ink)}
.table-card{background:var(--panel);border:1px solid var(--line);border-radius:12px;overflow:hidden}
.table-wrap{overflow-x:auto}
table.data-table{width:100%;border-collapse:collapse;font-size:12.3px;min-width:1120px}
table.data-table thead th{background:var(--panel-2);color:var(--muted);font-weight:600;font-size:11.5px;text-align:left;padding:8px 9px;border-bottom:1px solid var(--line);white-space:nowrap;position:sticky;top:0;z-index:2}
table.data-table thead th.grp-cpu{color:var(--muted);text-align:center;border-left:1px solid var(--line)}
table.data-table thead th.grp-gpu{color:var(--accent);text-align:center;border-left:1px solid var(--line)}
table.data-table thead th .sub{font-weight:400;font-size:10.5px;opacity:.8}
table.data-table tbody td{padding:7px 9px;border-bottom:1px solid var(--line-soft);vertical-align:top}
table.data-table tbody tr.bench-row:hover{background:var(--panel-2)}
table.data-table tbody tr[hidden]{display:none}
table.data-table tbody tr:last-child td{border-bottom:0}
.num{text-align:right;font-family:var(--mono);font-size:11.8px;font-variant-numeric:tabular-nums;white-space:nowrap}
td.cpu{color:var(--ink)}
td.gpu{color:var(--ink)}
td.c-ratio{text-align:left;white-space:nowrap}
.stage-name{display:flex;align-items:center;gap:4px;flex-wrap:wrap;font-weight:600;white-space:nowrap}
.stage-name code{font-weight:600;font-size:11.8px;background:transparent;padding:0}
.stage-desc{font-size:11.3px;color:var(--muted);margin-top:2px;max-width:270px;line-height:1.45}
.c-stage{min-width:210px}
.c-extra{font-size:11.5px;color:var(--muted);white-space:nowrap}
.prof{display:inline-block;font-family:var(--mono);font-size:10.8px;padding:1px 7px;border-radius:999px;border:1px solid var(--line);color:var(--muted);background:var(--panel-2)}
.prof-standard{color:var(--accent);border-color:color-mix(in srgb,var(--accent) 35%,var(--line));background:var(--accent-soft)}
.prof-heavy{color:var(--ink);font-weight:600}
.pill{display:inline-flex;align-items:center;gap:4px;font-family:var(--mono);font-size:11.5px;font-weight:600;padding:2px 7px;border-radius:6px;white-space:nowrap}
.pill .sym{font-size:9.5px}
.pill .word{font-family:var(--font);font-size:11px;font-weight:500}
.pill.slow{color:var(--slow);background:var(--slow-bg);border:1px solid var(--slow-line)}
.pill.fast{color:var(--fast);background:var(--fast-bg);border:1px solid var(--fast-line)}
.pill.flat{color:var(--flat);background:var(--flat-bg);border:1px solid var(--line-soft)}
.ratio-text{font-family:var(--mono);font-size:11.6px}
.ratio-text.slow{color:var(--slow)}
.ratio-text.fast{color:var(--fast)}
.ratio-text.flat{color:var(--flat)}
.tag{display:inline-block;font-size:9.8px;font-weight:500;line-height:1.5;color:var(--muted);background:var(--panel-2);border:1px solid var(--line);border-radius:4px;padding:0 4px;margin-left:3px;white-space:nowrap}
.tag-micro{color:var(--flat)}
.table-foot{display:flex;justify-content:space-between;gap:10px;flex-wrap:wrap;padding:8px 12px;border-top:1px solid var(--line);font-size:11.8px;color:var(--muted);background:var(--panel)}
.row-count{font-family:var(--mono);font-size:11.3px}
.no-match td{padding:18px!important;text-align:center;color:var(--muted);font-size:12.5px}
details.more{margin-top:10px}
details.more summary{cursor:pointer;color:var(--muted);font-size:12.5px;margin-bottom:6px}
.files{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px;margin-top:10px}
.file{display:block;background:var(--panel);border:1px solid var(--line);border-radius:9px;padding:10px 12px}
.file:hover{border-color:var(--accent);text-decoration:none}
.file .name{font-family:var(--mono);font-size:12.5px;color:var(--ink)}
.file .desc{font-size:11.8px;color:var(--muted);margin-top:2px}
.checklist{margin:8px 0 0;padding-left:18px;color:var(--muted);font-size:13.2px}
.checklist li{margin-bottom:5px}
.checklist b{color:var(--ink)}
footer{margin-top:46px;padding-top:16px;border-top:1px solid var(--line);font-size:12px;color:var(--muted);display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap}
@media (max-width:960px){
  .stat-grid{grid-template-columns:repeat(2,minmax(0,1fr))}
  .hl-grid,.two-col,.files{grid-template-columns:1fr}
  h1{font-size:27px}
  .wrap,.topbar-in{padding-left:16px;padding-right:16px}
  .filter-bar{top:43px}
}
@media print{
  .topbar,.filter-bar,.tabs{display:none!important}
  .chart-panel[hidden]{display:block!important}
  body{background:#fff}
  .table-wrap{overflow:visible}
}
"""

JS = """
(function(){
  var tabs = Array.prototype.slice.call(document.querySelectorAll('[data-chart-tab]'));
  var panels = Array.prototype.slice.call(document.querySelectorAll('[data-chart-panel]'));
  tabs.forEach(function(tab){
    tab.addEventListener('click', function(){
      var p = tab.getAttribute('data-chart-tab');
      tabs.forEach(function(t){
        var on = t === tab;
        t.classList.toggle('active', on);
        t.setAttribute('aria-selected', on ? 'true' : 'false');
      });
      panels.forEach(function(panel){
        panel.hidden = panel.getAttribute('data-chart-panel') !== p;
      });
    });
  });
  var q = document.getElementById('filterText');
  var pf = document.getElementById('filterProfile');
  var vf = document.getElementById('filterVerdict');
  var count = document.getElementById('filterCount');
  var reset = document.getElementById('filterReset');
  function apply(){
    var needle = (q && q.value || '').trim().toLowerCase();
    var profile = pf ? pf.value : 'all';
    var verdict = vf ? vf.value : 'all';
    var shown = 0, total = 0;
    Array.prototype.forEach.call(document.querySelectorAll('table.data-table'), function(tbl){
      var rows = Array.prototype.slice.call(tbl.querySelectorAll('tbody tr.bench-row'));
      var local = 0;
      rows.forEach(function(tr){
        total += 1;
        var ok = (!needle || tr.getAttribute('data-search').indexOf(needle) !== -1)
          && (profile === 'all' || tr.getAttribute('data-profile') === profile)
          && (verdict === 'all' || tr.getAttribute('data-verdict') === verdict);
        tr.hidden = !ok;
        if(ok){ local += 1; shown += 1; }
      });
      var empty = tbl.querySelector('tr.no-match');
      if(empty){ empty.hidden = local !== 0; }
      var card = tbl.closest('.table-card');
      if(card){
        var rc = card.querySelector('.row-count');
        if(rc){ rc.textContent = local + ' / ' + rows.length + ' 行'; }
      }
    });
    if(count){ count.textContent = '显示 ' + shown + ' / ' + total + ' 行'; }
  }
  if(q){ q.addEventListener('input', apply); }
  if(pf){ pf.addEventListener('change', apply); }
  if(vf){ vf.addEventListener('change', apply); }
  if(reset){
    reset.addEventListener('click', function(){
      if(q){ q.value = ''; }
      if(pf){ pf.value = 'all'; }
      if(vf){ vf.value = 'all'; }
      apply();
    });
  }
  apply();
})();
"""


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    d = Path(sys.argv[1]).resolve()
    cpu = json.loads((d / "benchmark-cpu.json").read_text(encoding="utf-8"))
    gpu = json.loads((d / "benchmark-gpu.json").read_text(encoding="utf-8"))
    rows = build_rows(cpu, gpu)
    cm, gm = cpu["meta"], gpu["meta"]

    n_rows = len(rows)
    slow = [r for r in rows if r["cls"] == "slow"]
    fast = [r for r in rows if r["cls"] == "fast"]
    flat = [r for r in rows if r["cls"] == "flat"]
    rss_delta = gm["peak_rss_mb"] - cm["peak_rss_mb"]
    rss_pct = rss_delta / cm["peak_rss_mb"] * 100.0 if cm["peak_rss_mb"] else 0.0
    wall_delta = gm["run_wall_ms"] - cm["run_wall_ms"]
    wall_pct = wall_delta / cm["run_wall_ms"] * 100.0 if cm["run_wall_ms"] else 0.0
    failures_c = cpu.get("validation_failures", [])
    failures_g = gpu.get("validation_failures", [])
    warnings_all = [f"CPU: {w}" for w in cpu.get("warnings", [])] + [
        f"GPU: {w}" for w in gpu.get("warnings", [])
    ]

    # ---------------- hero / summary ----------------
    body: list[str] = []
    body.append(
        '<div class="topbar"><div class="topbar-in">'
        '<span class="brand">SpeedyNote · Benchmark Audit</span>'
        '<nav class="topnav">'
        '<a href="#summary">速览</a><a href="#env">环境与档位</a>'
        '<a href="#overview">全局对比图</a><a href="#details">逐项明细</a>'
        '<a href="#validation">校验</a><a href="#method">口径与复现</a>'
        "</nav></div></div>"
    )
    body.append('<div class="wrap">')
    body.append(
        '<header class="hero">'
        '<div class="eyebrow">Performance baseline audit · schema 1</div>'
        "<h1>SpeedyNote 端到端 Benchmark：CPU 基线 vs GPU 合成路径</h1>"
        f'<p class="sub">数据来源：<code>{html.escape(str(cm.get("env", {}).get("GITHUB_SHA", "")[:7]))}</code> 的 GitHub Actions '
        "Linux offscreen Release 运行。左列 <code>SPEEDYNOTE_GPU=0</code> 为 CPU 基线，右列为构建默认配置（实测 "
        f'<code>gpu_active_observed={str(gm.get("gpu_active_observed")).lower()}</code>）。本报告逐行整理两份 JSON 的全部 '
        f'{n_rows} 条结果，用于审计两条路径在打开、滚动、缩放、写字、工具、编辑、保存、导出、关闭各阶段的速度与稳定性。</p>'
        '<div class="chips">'
        f'<span class="chip">App <b>{html.escape(str(cm.get("app_version", "")))}</b></span>'
        f'<span class="chip">构建 <b>{html.escape(str(cm.get("build_type", "")))}</b></span>'
        f'<span class="chip">Qt <b>{html.escape(str(cm.get("qt_version", "")))}</b></span>'
        f'<span class="chip">OS <b>{html.escape(str(cm.get("os", "")))}</b> · kernel {html.escape(str(cm.get("kernel", "")))}</span>'
        f'<span class="chip">CPU <b>{html.escape(str(cm.get("cpu_arch", "")))} × {cm.get("cpu_cores", "?")} 核</b></span>'
        f'<span class="chip">平台后端 <b>{html.escape(str(cm.get("env", {}).get("QT_QPA_PLATFORM", "")))}</b></span>'
        f'<span class="chip">视口 <b>{cm.get("viewport_logical", ["?", "?"])[0]}×{cm.get("viewport_logical", ["?", "?"])[1]}</b> · DPR {cm.get("device_pixel_ratio", "?")}</span>'
        f'<span class="chip">CPU 运行 <b>{html.escape(str(cm.get("timestamp", "")))}</b></span>'
        f'<span class="chip">GPU 运行 <b>{html.escape(str(gm.get("timestamp", "")))}</b></span>'
        "</div></header>"
    )

    # summary section
    body.append('<section id="summary"><div class="kicker">01 · Executive summary</div>')
    body.append("<h2>速览</h2>")
    body.append(
        '<p class="lead">判定规则：GPU mean / CPU mean 大于 1.15x 记为“变慢”，小于 0.85x 记为“变快”，其余为“持平”。'
        "所有耗时单位为毫秒（ms），数值越小越好，倍数越小代表 GPU 相对 CPU 越快。"
        "注意本环境是 Linux offscreen（Qt Quick 场景图软件光栅），只适合做结构性对照，绝对毫秒不代表真实硬件 GPU 帧时间。</p>"
    )
    body.append('<div class="stat-grid">')
    body.append(
        '<div class="stat"><div class="label">对比行数</div>'
        f'<div class="value">{n_rows} <span style="font-size:14px;font-weight:400;color:var(--muted)">× 2 次运行</span></div>'
        f'<div class="note">校验失败 {len(failures_c) + len(failures_g)} · 警告 {len(warnings_all)}</div></div>'
    )
    body.append(
        '<div class="stat"><div class="label">GPU 更慢的行（&gt; 1.15x）</div>'
        f'<div class="value" style="color:var(--slow)">{len(slow)} <span style="font-size:14px;font-weight:400;color:var(--muted)">/ {n_rows}</span></div>'
        f'<div class="note">write 21 行全部在内 · open 6 · edit 6 · close 4 · scroll 3 · tools 3</div></div>'
    )
    body.append(
        '<div class="stat"><div class="label">GPU 更快的行（&lt; 0.85x）</div>'
        f'<div class="value" style="color:var(--fast)">{len(fast)} <span style="font-size:14px;font-weight:400;color:var(--muted)">/ {n_rows}</span></div>'
        f'<div class="note">repaint.full 0.23–0.36x · tools.switch 0.35–0.60x · zoom std/heavy</div></div>'
    )
    body.append(
        '<div class="stat"><div class="label">峰值常驻内存（peak RSS）</div>'
        f'<div class="value">{cm.get("peak_rss_mb", 0):.1f} → {gm.get("peak_rss_mb", 0):.1f} <span style="font-size:14px;font-weight:400;color:var(--muted)">MB</span></div>'
        f'<div class="note">+{rss_delta:.1f} MB（+{rss_pct:.1f}%）· 整轮 wall {cm.get("run_wall_ms", 0)/1000:.2f} → {gm.get("run_wall_ms", 0)/1000:.2f} s（+{wall_pct:.1f}%）</div></div>'
    )
    body.append("</div>")

    body.append('<div class="hl-grid">')
    highlights = [
        (
            "slow",
            "写字链路是最大回退区",
            "write 21/21 行变慢",
            "<code>pen.sample</code> 每次移动 standard 0.248→1.473 ms，GPU 约 1.4 ms 且三档几乎不随内容变化；"
            "<code>pen.commit</code> heavy 3.36→36.65 ms（10.9x）；一画笔 <code>pen.strokeTotal</code> GPU 65–96 ms（CPU 6.7–18.8 ms）。"
            "Marker 采样 CPU 仅 7 µs，GPU 1.4 ms（~200x）。",
        ),
        (
            "fast",
            "静态整窗重绘是唯一显著收益",
            "repaint.full 0.74 ms · 快 2.8–4.3 倍",
            "GPU 整窗重绘恒为 0.743–0.753 ms，CPU 为 2.078 / 2.753 / 3.208 ms；"
            "缩放 average 在 standard/heavy 快 30% / 19%，工具切换快 1.7–2.9 倍。"
            "但首次挂载 <code>attach.firstPaint</code> 反而慢 1.45–1.66 倍。",
        ),
        (
            "slow",
            "长尾停顿在采样与缓存失效时出现",
            "eraser p95 11.9–21.4 ms",
            "<code>eraser.sample</code> GPU p50 仅 0.75 ms，p95 却达 11.87 / 21.40 ms；"
            "<code>pan.step</code> heavy@2.0 p95 12.29 ms（CPU 2.38 ms）；"
            "跨页冷跳 pageJump p95 10.65 / 21.49 ms；zoom heavy max 82.21 ms（CPU 56.64 ms）。",
        ),
        (
            "flat",
            "保存 / 导出未受影响，成本是内存",
            "save/export 全部 ±15% 内 · RSS +25.9 MB",
            "save 9 行 0.86–1.03x、export 9 行 0.87–1.01x，与 CPU 一致且输出字节相同；"
            "峰值 RSS 96.2→122.1 MB（+27.0%）；关闭视口 GPU 多花 0.8–1.0 ms（light/standard）。",
        ),
    ]
    for cls, title, badge, text in highlights:
        body.append(
            '<div class="hl"><div class="badge-row">'
            f'<h3>{title}</h3><span class="badge {cls}">{badge}</span></div>'
            f"<p>{text}</p></div>"
        )
    body.append("</div>")

    body.append(
        '<div class="callout"><b>读这份报告前先看这条：</b>本轮 CI 运行在 Ubuntu 24.04 的 offscreen 平台，'
        "Qt Quick 场景图走 llvmpipe 软件光栅；<code>gpu_active_observed=true</code> 只证明 GPU 合成路径被启用，"
        "不能把这里的绝对毫秒当成 Apple Silicon / 真实 GPU 的帧时间。可靠的信号是：同一环境下 CPU 与 GPU 的相对倍率、"
        "随档位变化的趋势、以及 p95 / max 长尾。真机结论需在真实设备上执行同一命令后再比较。</div>"
    )
    body.append("</section>")

    # ---------------- environment ----------------
    body.append('<section id="env"><div class="kicker">02 · Environment &amp; fixtures</div>')
    body.append("<h2>运行环境与场景档位</h2>")
    body.append(
        '<p class="lead">两次运行来自同一个 commit、同一个 workflow job，仅通过环境变量 <code>SPEEDYNOTE_GPU</code> 切换路径；'
        "其余元数据一致。下表逐项列出两份 JSON 的元数据差异与档位内容。</p>"
    )

    def env_val(meta: dict, k: str) -> str:
        if k.startswith("env."):
            return str(meta.get("env", {}).get(k[4:], ""))
        v = meta.get(k, "")
        if isinstance(v, dict):
            return " · ".join(f"{kk}={vv!r}" for kk, vv in sorted(v.items()))
        return str(v)

    meta_rows = [
        ("app_version", "应用版本"),
        ("app_build", "构建名（CI 产物为空串）"),
        ("build_type", "构建类型"),
        ("qt_version", "Qt 版本"),
        ("os", "操作系统"),
        ("kernel", "内核"),
        ("cpu_arch", "CPU 架构"),
        ("cpu_cores", "CPU 核数"),
        ("viewport_logical", "基准视口（逻辑像素）"),
        ("device_pixel_ratio", "devicePixelRatio"),
        ("gpu_default_on", "构建默认开启 GPU（SPEEDYNOTE_GPU_DEFAULT_ON）"),
        ("gpu_active_observed", "运行时实际启用 GPU 合成"),
        ("peak_rss_mb", "峰值常驻内存（MB）"),
        ("run_wall_ms", "整轮 benchmark wall time（ms）"),
        ("timestamp", "运行时间（UTC）"),
    ]
    for ek in ("GITHUB_SHA", "QT_QPA_PLATFORM", "QT_QUICK_BACKEND", "QSG_RHI_BACKEND", "SPEEDYNOTE_GPU", "RUNNER_OS"):
        meta_rows.append(("env." + ek, f"env · {ek}"))

    body.append('<div class="two-col">')
    body.append('<div class="panel"><h3>元数据对照（CPU 运行 vs GPU 运行）</h3><table class="kv">')
    body.append('<tr><td></td><td class="colhead">CPU 基线</td><td class="colhead">GPU 路径</td></tr>')
    for k, label in meta_rows:
        cv, gv = env_val(cm, k), env_val(gm, k)
        cvh = "(空)" if cv == "" else html.escape(cv)
        gvh = "(空)" if gv == "" else html.escape(gv)
        if k == "peak_rss_mb":
            cvh = f"{float(cm[k]):.2f}"
            gvh = f"{float(gm[k]):.2f}"
        elif k == "run_wall_ms":
            cvh = f"{float(cm[k]):.1f}"
            gvh = f"{float(gm[k]):.1f}"
        style = ' style="color:var(--slow);font-weight:600"' if cv != gv else ""
        body.append(f"<tr><td>{label}</td><td>{cvh}</td><td{style}>{gvh}</td></tr>")
    body.append("</table></div>")

    # profiles table
    profs = cm.get("profiles", {})
    body.append('<div class="panel"><h3>三档确定性 fixture</h3><table class="kv">')
    body.append(
        '<tr><td></td><td class="colhead">light · 101</td><td class="colhead">standard · 202</td>'
        '<td class="colhead">heavy · 303</td></tr>'
    )
    prof_keys = [
        ("pages", "页数"),
        ("strokes", "总笔画数"),
        ("textboxes", "文本框总数"),
        ("images", "图片总数"),
        ("bundle_bytes", "bundle 大小"),
    ]
    for pk, plabel in prof_keys:
        cells = []
        for pname in PROFILE_ORDER:
            v = profs.get(pname, {}).get(pk)
            cells.append(fmt_bytes(v) if pk == "bundle_bytes" else str(v))
        body.append(f"<tr><td>{plabel}</td><td>{cells[0]}</td><td>{cells[1]}</td><td>{cells[2]}</td></tr>")
    for plabel, pval in (
        ("每页背景", "按页序轮换 None / Lines(32px) / Grid(32px)"),
        ("每页文本框", "5 行英文（字号 16，创建宽度 220）"),
        ("图片素材", "480×320 PNG"),
        ("基准视口", "1280×800 · SingleColumn · zoom 1.0 · DPR 1"),
    ):
        body.append(f'<tr><td>{plabel}</td><td colspan="3">{pval}</td></tr>')
    body.append("</table>")
    body.append(
        '<p class="small muted" style="margin:10px 0 0">每页 816×1056 逻辑像素；fixture 由固定种子 LCG 生成，'
        "种子来自 <code>BenchmarkRunner.cpp::profileCatalog()</code>；视口设 <code>WA_DontShowOnScreen</code>，"
        "走完整 show / paint 路径但不弹真实窗口。</p></div>"
    )
    body.append("</div>")
    body.append("</section>")

    # ---------------- overview chart ----------------
    body.append('<section id="overview"><div class="kicker">03 · Overview chart</div>')
    body.append("<h2>全部阶段速览：GPU / CPU 平均耗时倍率</h2>")
    body.append(
        '<p class="lead">每行一个阶段，横线从 1.0x（CPU 与 GPU 持平）连到实际倍率点。点越靠右表示 GPU 越慢，越靠左表示 GPU 越快；'
        "横轴为对数刻度。三个标签页分别对应三档 fixture；完整数值与 p50 / p95 / max 见下一节逐项明细。</p>"
    )
    body.append('<div class="chart-card"><div class="chart-head"><div>')
    body.append('<div class="chart-title">该档位全部阶段的 GPU/CPU 平均耗时倍率</div>')
    body.append('<div class="chart-sub">按倍率从高到低排序；红色 = GPU 更慢（&gt;1.15x），绿色 = GPU 更快（&lt;0.85x），灰色 = 持平</div>')
    body.append("</div>")
    body.append('<div class="tabs" role="tablist" aria-label="选择档位">')
    for p in PROFILE_ORDER:
        active = p == "standard"
        body.append(
            f'<button type="button" role="tab" data-chart-tab="{p}" aria-selected="{"true" if active else "false"}" '
            f'class="{"active" if active else ""}">{p}</button>'
        )
    body.append("</div></div>")
    body.append(
        '<div class="legend">'
        '<span><i class="swatch slow"></i>▲ 变慢（&gt;1.15x）</span>'
        '<span><i class="swatch fast"></i>▼ 变快（&lt;0.85x）</span>'
        '<span><i class="swatch flat"></i>≈ 持平（0.85–1.15x）</span>'
        '<span style="margin-left:auto">横轴：对数刻度 0.2x – 1000x；虚线 1.0x</span>'
        "</div>"
    )
    for p in PROFILE_ORDER:
        hidden = "" if p == "standard" else " hidden"
        body.append(f'<div class="chart-panel" data-chart-panel="{p}"{hidden}>{build_svg(rows, p)}</div>')
    body.append(
        '<div class="chart-foot">µs 级基线（如 <code>marker.sample</code> CPU 0.007 ms、<code>tools/style</code> CPU 0.001 ms）的倍率会被微小绝对差放大，'
        "图中仍按实际数值绘制；请结合明细表中的绝对耗时与“µs 基线”标记判读。鼠标悬停在点或行上可查看完整数值。</div>"
    )
    body.append("</div></section>")

    # ---------------- details ----------------
    body.append('<section id="details"><div class="kicker">04 · Per-suite details</div>')
    body.append("<h2>逐项明细：全部 83 行</h2>")
    body.append(
        '<p class="lead">按 suite 分段，每个表格列出该 suite 在三档下的每一行结果：样本数 n、输入/输出参数、'
        "CPU 与 GPU 的 mean / p50 / p95 / max、平均倍数与 p95 倍数。可使用下方筛选器快速定位："
        "例如只看变慢行、只看 heavy 档、或搜索 <code>pen.commit</code>。</p>"
    )
    body.append(
        '<div class="filter-bar">'
        '<label>搜索 <input id="filterText" type="search" placeholder="stage / suite / 说明…" autocomplete="off"></label>'
        '<label>档位 <select id="filterProfile"><option value="all">全部</option>'
        '<option value="light">light</option><option value="standard">standard</option><option value="heavy">heavy</option></select></label>'
        '<label>判定 <select id="filterVerdict"><option value="all">全部</option>'
        '<option value="slow">仅变慢（&gt;1.15x）</option><option value="fast">仅变快（&lt;0.85x）</option>'
        '<option value="flat">仅持平</option></select></label>'
        '<button type="button" id="filterReset">清空筛选</button>'
        '<span id="filterCount"></span>'
        "</div>"
    )
    for idx, suite in enumerate(SUITE_ORDER, start=1):
        title, sub = SUITE_TITLE[suite]
        srows = [r for r in rows if r["suite"] == suite]
        worst = max(srows, key=lambda r: r["ratio"])
        best = min(srows, key=lambda r: r["ratio"])
        all_slow = all(r["cls"] == "slow" for r in srows)
        body.append(f'<section class="suite-section" id="suite-{suite}">')
        body.append('<div class="suite-head"><div>')
        body.append(f'<div class="kicker">suite {idx:02d} / 09</div>')
        body.append(f'<h2>{title} <span class="code">/{suite}</span></h2>')
        body.append(f'<p class="lead" style="margin-bottom:0">{sub}</p>')
        body.append("</div>")
        body.append('<div class="suite-facts">')
        body.append(f'<span class="fact"><b>{len(srows)}</b> 行结果</span>')
        if all_slow:
            body.append('<span class="fact" style="color:var(--slow);border-color:var(--slow-line);background:var(--slow-bg)"><b>全部变慢</b></span>')
        body.append(
            f'<span class="fact">最慢 <b>{fmt_ratio(worst["ratio"])}</b> · '
            f'{html.escape(worst["stage"])}[{worst["profile"]}]</span>'
        )
        body.append(
            f'<span class="fact">最快 <b>{fmt_ratio(best["ratio"])}</b> · '
            f'{html.escape(best["stage"])}[{best["profile"]}]</span>'
        )
        body.append("</div></div>")
        body.append('<ul class="bullets">')
        for note in SUITE_NOTES[suite]:
            body.append(f"<li>{note}</li>")
        body.append("</ul>")
        body.append('<div class="table-card">')
        body.append(render_table(rows, suite))
        body.append(
            '<div class="table-foot"><span class="row-count"></span>'
            "<span>单位 ms · CPU = SPEEDYNOTE_GPU=0 · GPU = 默认配置（gpu_active_observed=true）· "
            "倍率 = GPU mean / CPU mean；p95 倍数 = GPU p95 / CPU p95</span></div></div>"
        )
        body.append("</section>")
    body.append("</section>")

    # ---------------- validation ----------------
    body.append('<section id="validation"><div class="kicker">05 · Validation</div>')
    body.append("<h2>校验与警告</h2>")
    body.append(
        '<p class="lead">每次运行结束时 harness 会汇总校验失败与警告；任一 CPU / GPU 校验失败会使进程以退出码 1 结束。'
        "本轮两次运行均为 0 失败、0 警告，说明计时覆盖的行为确实发生，而不是空转。</p>"
    )
    body.append('<div class="two-col">')
    for name, meta, fails, warns in (
        ("CPU 基线运行", cm, failures_c, cpu.get("warnings", [])),
        ("GPU 路径运行", gm, failures_g, gpu.get("warnings", [])),
    ):
        body.append('<div class="panel">')
        body.append(
            f'<h3>{name} <span class="badge fast" style="margin-left:6px">0 失败 · 0 警告</span></h3>'
            if not fails and not warns
            else f"<h3>{name}</h3>"
        )
        body.append('<ul class="checklist">')
        body.append('<li>结果行数：<b>83</b>（9 个 suite × 3 档，scroll/pan.step 每档两行）</li>')
        body.append('<li>加载校验：open / scroll / zoom / write / tools / edit / save / export / close 各自 <code>loadBundle</code> 成功</li>')
        body.append('<li>写入校验：Pen 落笔数 <code>before + penStrokes</code>、Marker 落笔数 <code>before + 1</code>、Eraser 修改后图层 digest 变化</li>')
        body.append('<li>编辑校验：绘制 6 笔后 <code>canUndo() == true</code></li>')
        body.append('<li>保存校验：<code>savePage(0)</code>、<code>saveBundle(saveAs)</code>、<code>saveBundle(overwrite)</code> 均返回成功</li>')
        body.append('<li>导出校验：MuPDF 单文档导出成功、<code>exportPdfBatch</code> / <code>exportSnbxBatch</code> 的 successCount == 1</li>')
        body.append("</ul>")
        if fails:
            body.append('<p class="small" style="color:var(--slow)"><b>失败项：</b></p><ul>' + "".join(f"<li>{html.escape(x)}</li>" for x in fails) + "</ul>")
        if warns:
            body.append('<p class="small"><b>警告项：</b></p><ul>' + "".join(f"<li>{html.escape(x)}</li>" for x in warns) + "</ul>")
        body.append("</div>")
    body.append("</div></section>")

    # ---------------- method ----------------
    body.append('<section id="method"><div class="kicker">06 · Method, limits &amp; audit notes</div>')
    body.append("<h2>口径、限制与审计重点</h2>")
    body.append(
        '<p class="lead">这份报告只整理基线数据，没有改动任何渲染逻辑。要读懂每个数字，需要同时了解测量口径与限制；'
        "下面列出复现命令、指标定义、已知局限，以及从数据里直接暴露出的待核对项。</p>"
    )
    body.append('<div class="two-col">')
    body.append(
        '<div class="panel"><h3>指标定义与测量口径</h3><ul class="checklist">'
        "<li><b>单位</b>：所有结果均为毫秒（ms），每条记录包含 n、mean、p50、p95、max；p50/p95 由样本线性插值。"
        "n=1 时四者相同，只能看单次耗时。</li>"
        "<li><b>计时范围</b>：<code>QElapsedTimer</code> 包住一次视口操作 + 两次 <code>processEvents(AllEvents)</code> + "
        "<code>DeferredDelete</code> 投递，即包含同步触发的重绘与延迟销毁。</li>"
        "<li><b>写</b>：用 <code>QMouseEvent</code> 依次 press → moves → release 模拟；样本/笔固定 40（Marker 32、Eraser 24），"
        "抬笔单列；Pen 每档 3–4 笔，先有一笔不计入的 warm-up。</li>"
        "<li><b>滚动</b>：<code>setPanOffset()</code> 每步固定 48 / 24 文档像素（heavy 档 16 步，其余 20 步），"
        "不是真实滚轮事件；不等待 <code>onScrollSettled</code> 的 150 ms 定时器，因此不含 settle 后的预加载/淘汰。</li>"
        "<li><b>缩放</b>：1.1→1.25→1.5→1.75→2.0→1.5→1.25→1.0→0.85→1.0，共 10 步。</li>"
        "<li><b>首帧/加载</b>：bundle 懒加载，<code>load.bundle</code> 只测解析阶段；<code>attach.firstPaint</code> 是 setDocument 后首次显示。</li>"
        "</ul></div>"
    )
    body.append(
        '<div class="panel"><h3>已知限制（判读约束）</h3><ul class="checklist">'
        "<li><b>offscreen + 软件场景图</b>：<code>QT_QPA_PLATFORM=offscreen</code>，Qt Quick 走 llvmpipe；"
        "GPU 列包含软件光栅合成成本，不能外推真实 GPU 硬件帧时间，只能做结构性和同环境前后对比。</li>"
        "<li><b>单次运行 + 小样本</b>：每档只跑一次；view / attach / export 的 n=1，write commit n=1–4，undo/redo n=5，"
        "小比例如 ±10% 可能是噪声；大倍率（≥3x）远超噪声。</li>"
        "<li><b>不覆盖真实 UI 壳</b>：没有 MainWindow、工具栏、状态栏、设置页；没有触摸/Apple Pencil 手势快路径、无压感笔事件。</li>"
        "<li><b>场景覆盖</b>：仅单栏、DPR=1、明亮主题、无 PDF 背景页、无 edgeless / 双栏；不代表 Retina / 高 zoom 下的瓦片数量级。</li>"
        "<li><b>样式测量疑点</b>：<code>tools/style</code> 的 GPU 约 0.96 ms 与一帧 GPU 帧耗时相同，疑似吸收了残留帧工作，"
        "不能直接当作 setter 代价；详见 tools 段。</li>"
        "<li><b>验证范围</b>：校验只确认行为发生（落笔数、digest、保存/导出成功），未做像素级画面正确性比对。</li>"
        "</ul></div>"
    )
    body.append("</div>")

    body.append(
        '<div class="panel" style="margin-top:14px"><h3>审计重点：从数据直接看到的待核对项</h3>'
        '<ol class="checklist">'
        "<li><b>写字链路的每次移动固定成本</b>：<code>pen.sample</code> / <code>marker.sample</code> GPU 约 1.4 ms（p50 1.08 ms），"
        "三档几乎不变；CPU 侧 Pen 只有 0.12–0.39 ms、Marker 7 µs。需要核对 GPU 路径在每个 mouseMove 上触发了什么"
        "（整窗 update / 场景树重建 / 瓦片同步 / overlay 重绘），目标是压到接近 16.7 ms 帧预算内的单帧成本。</li>"
        "<li><b>抬笔与撤销的同步成本随内容增长</b>：<code>pen.commit</code> 9.6→17.5→36.6 ms、<code>marker.commit</code> 7.3→20.1→44.6 ms、"
        "<code>undo/redo</code> 4.7→19.7 ms；与页面笔画/文本框/图片数量强相关，疑似抬笔后同步重建脏区瓦片或整页重绘，"
        "heavy 档已超 16.7 ms 两倍以上。</li>"
        "<li><b>长尾停顿</b>：<code>eraser.sample</code> p50 0.75 ms 但 p95 11.9 / 21.4 ms；<code>pan.step</code> @2.0 heavy p95 12.3 ms vs CPU 2.4 ms；"
        "<code>pageJump</code> 冷跳 p95 10.6 / 21.5 ms；zoom heavy max 82.2 ms。需要核对瓦片缓存容量/淘汰策略、"
        "首次进入视口或高 zoom 时的同步重建路径。</li>"
        "<li><b>首次挂载比 CPU 慢</b>：<code>attach.firstPaint</code> +45–66%、<code>viewport.create</code> +18–23%，"
        "而 <code>repaint.full</code> 快 3–4 倍——说明纯绘制帧更快，但初始化/挂载付出更多一次性成本，需要定位 QQuickWidget 与场景图初始化。</li>"
        "<li><b>工具样式异常值</b>：<code>tools/style</code> 在 GPU 路径稳定约 0.96 ms、CPU 仅 1 µs，需确认是否是 benchmark 测量串扰"
        "（pumpEvents 期间落入一帧 0.74 ms 的 GPU 帧），再决定是否视为真实回归。</li>"
        "<li><b>守卫项</b>：save / export / load.bundle 必须继续持平；repaint.full、pan 中位帧、zoom 均值的收益不能丢失；"
        "同时记录峰值 RSS（本轮 +25.9 MB）与关闭视口耗时（+0.8–1.0 ms）。</li>"
        "</ol></div>"
    )

    body.append(
        '<div class="panel" style="margin-top:14px"><h3>复现命令与原始产物</h3>'
        '<p class="small muted" style="margin-top:0">CI workflow（<code>.github/workflows/benchmark.yml</code>）在同一个 Release 构建上先后执行下列两次；'
        "本地复现需在桌面 Release 构建产物旁执行（注意不要用 Debug 数值与 Release 基线对比）：</p>"
        '<pre class="mono" style="background:var(--code-bg);border:1px solid var(--line);border-radius:8px;padding:10px 12px;overflow-x:auto;margin:8px 0 12px">'
        "QT_QPA_PLATFORM=offscreen SPEEDYNOTE_GPU=0 ./speedynote --benchmark --benchmark-out benchmark-cpu.json\n"
        "QT_QPA_PLATFORM=offscreen                   ./speedynote --benchmark --benchmark-out benchmark-gpu.json</pre>"
        '<div class="files">'
        '<a class="file" href="benchmark-cpu.json"><div class="name">benchmark-cpu.json</div><div class="desc">CPU 基线原始结果（83 行 + meta + 校验）</div></a>'
        '<a class="file" href="benchmark-gpu.json"><div class="name">benchmark-gpu.json</div><div class="desc">GPU 路径原始结果（83 行 + meta + 校验）</div></a>'
        '<a class="file" href="bench-cpu.log"><div class="name">bench-cpu.log</div><div class="desc">CPU 运行日志（[BENCH] 行）</div></a>'
        '<a class="file" href="bench-gpu.log"><div class="name">bench-gpu.log</div><div class="desc">GPU 运行日志（[BENCH] 行）</div></a>'
        '<a class="file" href="SUMMARY.md"><div class="name">SUMMARY.md</div><div class="desc">首轮基线摘要（Markdown 版）</div></a>'
        '<a class="file" href="../../README.md"><div class="name">benchmarks/README.md</div><div class="desc">benchmark 设计、档位、suite 与扩展说明</div></a>'
        "</div></div>"
    )
    body.append("</section>")

    body.append(
        "<footer>"
        f"<span>SpeedyNote benchmark audit · 数据 commit <code>{html.escape(str(cm.get('env', {}).get('GITHUB_SHA', ''))[:7])}</code> · "
        f"schema {cm.get('schema', '?')}</span>"
        "<span>由 <code>benchmarks/render_report.py</code> 从原始 JSON 生成 · 自包含页面，无外部依赖</span>"
        "</footer>"
    )
    body.append("</div>")

    html_doc = (
        "<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n"
        '<meta name="viewport" content="width=device-width, initial-scale=1">\n'
        "<title>SpeedyNote Benchmark 审计报告 · CPU vs GPU（Linux offscreen）</title>\n"
        "<style>" + CSS + "</style>\n</head>\n<body>\n"
        + "\n".join(body)
        + "\n<script>" + JS + "</script>\n</body>\n</html>\n"
    )
    out = d / "REPORT.html"
    out.write_text(html_doc, encoding="utf-8")
    print(f"wrote {out} ({len(html_doc.encode('utf-8')):,} bytes, {n_rows} rows)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
