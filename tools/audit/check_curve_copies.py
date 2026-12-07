#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Curve 有意副本同步哨兵（2026-12-07 审计 RED-1/RED-2 落地）。

背景：CurvePath/CurvePalette/CurveViewport 三份有意副本分布在
  * src/Clips/Curve/              （磁盘插件，权威）
  * src/Nodes/CurvesNode/Core/
  * src/Nodes/TimeLineNode/
主程序禁含插件目录源码铁律下允许复制，但漂移是三副本模式的头号风险
（CurvesNode/Core/CurveViewport.cpp 已出现 i18n 漂移——行为等价但漂移
机制已启动）。本脚本把「人工同步」升级为「构建期报警」：

  1) 逐位组：CurvePath.hpp/.cpp、CurvePalette.hpp、CurveViewport.hpp
     —— 三份 md5 必须完全一致；
  2) 归一组：CurveViewport.cpp —— i18n 白名单（tr()/translate ↔
     QStringLiteral 可互换 + 注释/include 级差异豁免），过滤后逐行比对，
     其余任何差异报红；
  3) 特征断言：SendScheduler.cpp 曲线算法复刻段（铁律产物）的锚常量与
     同步义务注释在位——副本改动忘同步主程序复刻时报警。

用法：python tools/audit/check_curve_copies.py [--quiet]
退出码：0 = 全绿；1 = 漂移（列出全部差异）。
"""
import argparse
import hashlib
import re
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

COPIES = [
    ROOT / "src/Clips/Curve",
    ROOT / "src/Nodes/CurvesNode/Core",
    ROOT / "src/Nodes/TimeLineNode",
]

# 逐位比对组（相对副本目录）
BITWISE_FILES = ["CurvePath.hpp", "CurvePath.cpp", "CurvePalette.hpp",
                 "CurveViewport.hpp"]

# 归一比对文件（i18n 白名单）
NORMALIZED_FILE = "CurveViewport.cpp"

# i18n 归一：四种字符串字面量来源 → 统一占位（内容仍保留，双侧行同文
# 即同；一方 tr 一方 literal 同串也归一为同形）
_I18N_PATTERNS = [
    re.compile(r"CurveViewport::tr\(\s*(\"[^\"]*\")\s*\)"),
    re.compile(r"QCoreApplication::translate\(\s*\"CurveViewport\"\s*,\s*(\"[^\"]*\")\s*\)"),
    re.compile(r"QObject::tr\(\s*(\"[^\"]*\")\s*\)"),
    re.compile(r"QStringLiteral\(\s*(\"[^\"]*\")\s*\)"),
]

# i18n 豁免行片段（注释/include 级差异，归一后仍可能不同——直接滤除）
_I18N_LINE_HINTS = ("【i18n】", "#include <QCoreApplication>", "i18n")

SEND_SCHED = ROOT / "src/Widget/TimeLineWidget/SendScheduler.cpp"
# 复刻段锚：常量（宽松空白）+ 同步义务注释 + 原件指引
SCHED_FEATURES = [
    (re.compile(r"kCurveCentripetalAlpha\s*=\s*0\.5f"), "kCurveCentripetalAlpha = 0.5f"),
    (re.compile(r"kCurveSteps\s*=\s*24\b"), "kCurveSteps = 24"),
    (re.compile(r"CurvePath\.cpp（向心 Catmull-Rom"), "复刻来源注释（CurvePath.cpp 向心 Catmull-Rom）"),
    (re.compile(r"同步"), "同步义务注释"),
]

# 三副本头版本戳检查关键词
STAMP_KEY = "副本同步哨兵"


def md5(p: Path) -> str:
    return hashlib.md5(p.read_bytes()).hexdigest()


def normalize_i18n(text: str) -> str:
    out = []
    for line in text.splitlines():
        s = line
        for rx in _I18N_PATTERNS:
            s = rx.sub(r"<S>\1</S>", s)
        out.append(s)
    return "\n".join(out)


def code_lines(text: str):
    """归一化后滤掉 i18n 豁免行 / 注释行 / 空白行，返回剩余行序列。"""
    keep = []
    for line in normalize_i18n(text).splitlines():
        t = line.strip()
        if not t or t.startswith("//"):
            continue
        if any(h in line for h in _I18N_LINE_HINTS):
            continue
        keep.append(t)
    return keep


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    problems = []

    # 0) 存在性
    for base in COPIES:
        for rel in BITWISE_FILES + [NORMALIZED_FILE]:
            if not (base / rel).is_file():
                problems.append(f"[缺失] {(base / rel).relative_to(ROOT)}")

    # 1) 逐位组：两两 md5
    for rel in BITWISE_FILES:
        paths = [b / rel for b in COPIES if (b / rel).is_file()]
        if len(paths) < 2:
            continue
        digests = {md5(p): p for p in paths}
        if len(digests) != 1:
            problems.append(
                f"[逐位漂移] {rel}: " +
                "; ".join(f"{p.relative_to(ROOT)}={d[:8]}"
                          for d, p in sorted(digests.items())))

    # 2) 归一组：CurveViewport.cpp（i18n 白名单后按序比对）
    vps = [b / NORMALIZED_FILE for b in COPIES if (b / NORMALIZED_FILE).is_file()]
    if len(vps) == 3:
        ref_p = vps[0]  # 权威 = src/Clips/Curve
        ref = code_lines(ref_p.read_text(encoding="utf-8", errors="replace"))
        for p in vps[1:]:
            cur = code_lines(p.read_text(encoding="utf-8", errors="replace"))
            if ref == cur:
                continue
            if Counter(ref) == Counter(cur):
                problems.append(
                    f"[顺序漂移] {p.relative_to(ROOT)} —— "
                    f"代码行集合一致但顺序不同，请人工核对")
                continue
            only_ref = [l for l in ref if l not in set(cur)]
            only_cur = [l for l in cur if l not in set(ref)]
            problems.append(
                f"[代码漂移] {p.relative_to(ROOT)}\n" +
                "".join(f"    仅权威: {l}\n" for l in only_ref[:8]) +
                "".join(f"    仅副本: {l}\n" for l in only_cur[:8]))

    # 3) SendScheduler 复刻段特征
    if not SEND_SCHED.is_file():
        problems.append(f"[缺失] {SEND_SCHED.relative_to(ROOT)}")
    else:
        sched = SEND_SCHED.read_text(encoding="utf-8", errors="replace")
        for rx, name in SCHED_FEATURES:
            if not rx.search(sched):
                problems.append(
                    f"[复刻段特征缺失] SendScheduler.cpp 缺 '{name}' "
                    f"——曲线算法复刻可能与 src/Clips/Curve 失同步，请人工核对")

    # 4) 三副本头版本戳在位（防有人删戳）
    for base in COPIES:
        for rel in ("CurvePath.hpp", "CurveViewport.hpp"):
            f = base / rel
            if f.is_file() and STAMP_KEY not in f.read_text(
                    encoding="utf-8", errors="replace"):
                problems.append(f"[版本戳缺失] {f.relative_to(ROOT)}")

    if problems:
        print("== Curve 副本同步哨兵：发现漂移 ==")
        for p in problems:
            print(p)
        return 1

    if not args.quiet:
        print("check_curve_copies: OK —— 三份副本一致，"
              "复刻段特征在位，版本戳齐全")
    return 0


if __name__ == "__main__":
    sys.exit(main())
