#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从 src/Nodes/**/Doc.md 收集节点文档、从 src/Clips/**/Doc.md 收集时间轴片段文档，
按「一级标题」拆成独立页面并构建 MkDocs 站点。

站点品牌：MergeLink（站点名/favicon/logo 均取自 BRAND_* 常量与 res/icons/merge-link.*）。

稳定 URL 示例（use_directory_urls=false，兼容 file://）：
  html/nodes/AudioDecoder.html
  html/nodes/Inject.html
  html/nodes/Distribute.html
  html/clips/Video.html            ← 片段参考
  html/clips/Curve3D.html

用法:
  pip install -r requirements-mkdocs.txt
  python build_mkdocs.py              # 收集 + 构建 → docs/html
  python build_mkdocs.py --serve      # 收集后本地预览
  python build_mkdocs.py --collect-only
  python build_mkdocs.py --clean

附：每次收集（含 --collect-only）会从 Doc.md 章节表自动生成 AI 知识库
  docs/html/ai-knowledge.json（与帮助站同目录），供 MCP（mergelink-mcp）knowledge.py 加载；
  schema 与旧人工版 docs/ai-knowledge.json 一致，人工别名继承、Doc.md 缺页的旧条目整条保留。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

DOCS_DIR = Path(__file__).resolve().parent
REPO_ROOT = DOCS_DIR.parent
NODES_ROOT = REPO_ROOT / "src" / "Nodes"
CLIPS_ROOT = REPO_ROOT / "src" / "Clips"          # 时间轴片段插件（片段参考数据源）
CLIP_PANEL_DOC_REL = "Common/ClipPanelBase"       # 片段属性面板体系文档（跨目录引用降级为纯文本）
SRC_DIR = DOCS_DIR / "mkdocs_src"
SITE_DIR = DOCS_DIR / "html"
MKDOCS_YML = DOCS_DIR / "mkdocs.yml"
BUILD_YML = DOCS_DIR / "mkdocs.build.yml"
HELP_MAP_PATH = DOCS_DIR / "help-map.json"
HELP_INDEX_PATH = DOCS_DIR / "help-index.json"

# 站点品牌（2026-12-11 品牌改名 MergeLink）
BRAND_NAME = "MergeLink"
FAVICON_SRC = REPO_ROOT / "res" / "res.ico"                 # 主程序图标（MergeLink 品牌 ico）
FAVICON_DST = "assets/images/favicon.ico"
LOGO_SRC = REPO_ROOT / "res" / "icons" / "merge-link.png"   # 品牌 PNG（480x480）
LOGO_DST = "assets/images/logo.png"

# AI 知识库：随构建自动生成，落在 html/ 目录（与帮助站同目录），
# 供 MCP（mergelink-mcp）knowledge.py 加载。旧版 docs/ai-knowledge.json 仅作回退。
KNOWLEDGE_PATH = SITE_DIR / "ai-knowledge.json"
LEGACY_KNOWLEDGE_PATH = DOCS_DIR / "ai-knowledge.json"


def rmtree(path: Path) -> None:
    """递归删除目录；shutil.rmtree 失败时降级为 PowerShell 原生删除。

    沙箱宿主可能拦截 shutil.rmtree（回收站优先、失败即中止），导致重建中断；
    此时回退到原生递归删除，保证脚本可重复执行。
    """
    try:
        shutil.rmtree(path)
        return
    except OSError as exc:
        print(f"warn: shutil.rmtree failed for {path}: {exc}")
        print("warn: falling back to native recursive delete")
    if sys.platform == "win32":
        ps = Path(os.environ.get("SystemRoot", r"C:\Windows")) / (
            "System32/WindowsPowerShell/v1.0/powershell.exe"
        )
        ps_path = str(path).replace("'", "''")
        result = subprocess.run(
            [str(ps), "-NoProfile", "-NonInteractive", "-Command",
             f"Remove-Item -LiteralPath '{ps_path}' -Recurse -Force"],
            check=False,
        )
        if result.returncode != 0:
            print(f"warn: Remove-Item exit {result.returncode}")
    if path.exists():
        raise SystemExit(
            f"error: could not remove {path}; delete it manually and rerun"
        )

PLUGIN_NAME_RE = re.compile(
    r'#\s*define\s+PLUGIN_NAME\s+"([^"]*)"', re.MULTILINE
)
PLUGIN_TAG_RE = re.compile(
    r'#\s*define\s+PLUGIN_TAG\s+"([^"]*)"', re.MULTILINE
)
PLUGIN_DESCRIBE_RE = re.compile(
    r'#\s*define\s+PLUGIN_DESCRIBE\s+"([^"]*)"', re.MULTILINE
)
H1_LINE_RE = re.compile(r"^#\s+(.+?)\s*$")
FENCE_RE = re.compile(r"^(`{3,})")
# 匹配：
#   registerModel<T>("Name", "Tag")
#   registerModel<T>(QStringLiteral("Name"), "Tag")
#   registerModel<T>(QStringLiteral("Name"), QStringLiteral("Tag"))
REGISTER_WITH_TAG_RE = re.compile(
    r"registerModel\s*<[^>]+>\s*\(\s*"
    r"(?:QStringLiteral\s*\(\s*)?\"([^\"]+)\"\s*\)?\s*,\s*"
    r"(?:QStringLiteral\s*\(\s*)?\"([^\"]+)\"",
    re.M,
)


def strip_cpp_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*?$", "", text, flags=re.M)
    return text


def load_model_tag_map() -> dict[str, str]:
    """节点注册名 → 分类（内置节点 + 显式带 Tag 字符串的 registerModel）。"""
    mapping: dict[str, str] = {}
    mgr = (
        REPO_ROOT
        / "src"
        / "Widget"
        / "PluginsMangerWidget"
        / "PluginsManagerWidget.cpp"
    )
    paths = [mgr, *NODES_ROOT.rglob("PluginDefinition.cpp")]
    for path in paths:
        if not path.is_file():
            continue
        text = strip_cpp_comments(path.read_text(encoding="utf-8", errors="replace"))
        for m in REGISTER_WITH_TAG_RE.finditer(text):
            mapping[m.group(1)] = m.group(2)
    return mapping


def make_slug_from_folder(folder_name: str) -> str:
    name = Path(folder_name).name
    if name.endswith("Node") and len(name) > 4:
        name = name[:-4]
    return sanitize_slug(name)


def sanitize_slug(name: str) -> str:
    name = name.replace(" ", "")
    name = re.sub(r"[^\w\-.]", "-", name)
    name = re.sub(r"-{2,}", "-", name).strip("-")
    return name or "page"


def compact_name(display: str) -> str:
    return re.sub(r"\s+", "", display.strip())


def title_to_slug(title: str) -> str:
    """一级标题 → URL slug，如 'Audio Decoder 节点' → AudioDecoder。"""
    t = title.strip()
    t = re.sub(r"[（(].*?[）)]", "", t)
    for suffix in ("节点包", "插件文档", "模块节点", "插件", "节点", "模块", "文档"):
        if t.endswith(suffix) and len(t) > len(suffix):
            t = t[: -len(suffix)]
    t = t.strip(" -_/")
    return sanitize_slug(compact_name(t))


def read_plugin_meta(plugin_dir: Path) -> dict[str, str]:
    meta = {"name": "", "tag": "Other", "describe": ""}
    header = plugin_dir / "PluginDefinition.hpp"
    if not header.is_file():
        return meta
    text = header.read_text(encoding="utf-8", errors="replace")
    if m := PLUGIN_NAME_RE.search(text):
        meta["name"] = m.group(1)
    if m := PLUGIN_TAG_RE.search(text):
        meta["tag"] = m.group(1) or "Other"
    if m := PLUGIN_DESCRIBE_RE.search(text):
        meta["describe"] = m.group(1)
    return meta


def split_by_h1(text: str) -> list[tuple[str, str]]:
    """
    按 Markdown 一级标题拆分（忽略代码围栏内的 # 行）。
    返回 [(title, full_section_markdown), ...]，section 含开头的 # 行。
    """
    text = text.lstrip("\ufeff")
    lines = text.splitlines(keepends=True)
    sections: list[tuple[str, list[str]]] = []
    current_title: str | None = None
    current_lines: list[str] = []
    in_fence = False
    fence_marker = ""

    def flush() -> None:
        nonlocal current_title, current_lines
        if current_title is not None:
            sections.append((current_title, current_lines))
        current_title = None
        current_lines = []

    preamble: list[str] = []

    for line in lines:
        raw = line.rstrip("\r\n")
        # 代码围栏开关（``` / ~~~~）
        fence_m = FENCE_RE.match(raw.lstrip())
        if fence_m:
            marker = fence_m.group(1)
            if not in_fence:
                in_fence = True
                fence_marker = marker
            elif raw.lstrip().startswith(fence_marker):
                in_fence = False
                fence_marker = ""

        h1 = None if in_fence else H1_LINE_RE.match(raw)
        if h1:
            flush()
            current_title = h1.group(1).strip()
            current_lines = [line]
            continue

        if current_title is None:
            preamble.append(line)
        else:
            current_lines.append(line)

    flush()

    # 无 H1 时整篇作为一页
    if not sections:
        body = "".join(preamble).strip()
        if not body:
            return []
        # 尝试用首行非空文本当标题
        first = next((ln.strip() for ln in preamble if ln.strip()), "Untitled")
        first = re.sub(r"^#+\s*", "", first)
        return [(first, f"# {first}\n\n{body}\n")]

    # 文首无 H1 的序言并入第一节
    if preamble and any(p.strip() for p in preamble):
        title, body_lines = sections[0]
        sections[0] = (title, preamble + body_lines)

    return [(t, "".join(ls).rstrip() + "\n") for t, ls in sections]


def discover_docs() -> list[dict]:
    if not NODES_ROOT.is_dir():
        raise SystemExit(f"nodes dir not found: {NODES_ROOT}")

    entries: list[dict] = []
    used_slugs: dict[str, str] = {}
    model_tags = load_model_tag_map()

    for doc in sorted(NODES_ROOT.rglob("Doc.md")):
        plugin_dir = doc.parent
        rel = plugin_dir.relative_to(NODES_ROOT).as_posix()
        meta = read_plugin_meta(plugin_dir)
        text = doc.read_text(encoding="utf-8", errors="replace")
        sections = split_by_h1(text)
        folder_slug = make_slug_from_folder(plugin_dir.name)

        for title, body in sections:
            slug = title_to_slug(title)
            if not slug:
                slug = folder_slug
            # slug 冲突时加插件目录前缀
            if slug in used_slugs and used_slugs[slug] != str(doc):
                alt = f"{folder_slug}-{slug}"
                # 同文件内重复标题也要区分
                n = 2
                candidate = alt
                while candidate in used_slugs:
                    candidate = f"{alt}-{n}"
                    n += 1
                slug = candidate
            elif slug in used_slugs:
                n = 2
                candidate = f"{slug}-{n}"
                while candidate in used_slugs:
                    n += 1
                    candidate = f"{slug}-{n}"
                slug = candidate

            used_slugs[slug] = str(doc)
            # 优先用注册表中的分类（BuildInNodes 等无 PLUGIN_TAG）
            tag = model_tags.get(title) or meta["tag"] or "Other"
            entries.append(
                {
                    "slug": slug,
                    "title": title,
                    "tag": tag,
                    "describe": meta["describe"],
                    "plugin_dir": rel,
                    "source": doc,
                    "body": body,
                    "plugin_name": meta["name"],
                    "folder_slug": folder_slug,
                }
            )

    entries.sort(key=lambda e: (e["tag"].lower(), e["title"].lower(), e["slug"].lower()))
    return entries


# ----------------------------------------------------------------------
# 片段参考（2026-12-16）：src/Clips/**/Doc.md → clips/ 独立 section
# 每个片段插件一篇（H1 形如 "# Video 片段"），无 H1 拆分必要但复用
# split_by_h1 保持与节点文档同构。分组 = CLIP_GROUPS 静态语义分组。
# ----------------------------------------------------------------------
# 片段语义分组：类型名（目录名 = clipType()）→ 展示组；组内顺序即侧栏顺序。
# 未登记的类型兜底进「其他片段」。
CLIP_GROUPS: list[tuple[str, list[str]]] = [
    ("媒体片段", ["Video", "Image", "Audio", "Text", "Live"]),
    ("灯光与映射", ["Artnet", "Mapping"]),
    ("曲线片段", ["Curve3D", "Curve2D", "Curve1D"]),
    ("演出流控", ["Trigger", "Wait", "Jump"]),
]

# 片段 Doc.md 中的跨文档相对链接在站点内改写：
#   ../../Common/ClipPanelBase/Doc.md → 纯文本提示（仓库源码文档，站点不收录）
#   ../Wait/Doc.md（兄弟片段互链）→ clips/Wait.md（站点内页）
CLIP_PANEL_LINK_RE = re.compile(
    rf"\[`?([^`\]]*)`?\]\(\.{{2}}/(?:\.{{2}}/)?{CLIP_PANEL_DOC_REL}/Doc\.md\)"
)
CLIP_SIBLING_LINK_RE = re.compile(
    r"\[`?([^\]`]+)`?\]\(\.\./([A-Za-z0-9_\-]+)/Doc\.md\)"
)


def clip_title_to_slug(title: str) -> str:
    """片段 H1 → slug：'Video 片段' → Video；'Mapping 片段（mapping.plugin）' → Mapping。"""
    t = re.sub(r"[（(].*?[）)]", "", title.strip())
    if t.endswith("片段") and len(t) > len("片段"):
        t = t[: -len("片段")]
    return sanitize_slug(compact_name(t))


def discover_clip_docs() -> list[dict]:
    """收集 src/Clips/**/Doc.md，每篇一页（split_by_h1 与节点文档同构，多 H1 自动拆页）。"""
    if not CLIPS_ROOT.is_dir():
        print(f"warn: clips dir not found: {CLIPS_ROOT}")
        return []

    entries: list[dict] = []
    used_slugs: set[str] = set()
    for doc in sorted(CLIPS_ROOT.rglob("Doc.md")):
        clip_dir = doc.parent
        clip_type = clip_dir.name          # 目录名 = clipType()（硬约定）
        text = doc.read_text(encoding="utf-8", errors="replace")
        sections = split_by_h1(text)

        for idx, (title, body) in enumerate(sections):
            slug = clip_title_to_slug(title)
            if not slug:
                slug = sanitize_slug(clip_dir.name)
            if slug in used_slugs:
                alt = f"{clip_title_to_slug(clip_type) or clip_type}-{slug}" \
                    if idx == 0 else f"{slug}-{idx + 1}"
                n = 2
                candidate = alt
                while candidate in used_slugs:
                    candidate = f"{alt}-{n}"
                    n += 1
                slug = candidate
            used_slugs.add(slug)
            entries.append(
                {
                    "slug": slug,
                    "title": title,
                    "clip_type": clip_type,
                    "plugin_dir": clip_dir.relative_to(REPO_ROOT / "src").as_posix(),
                    "source": doc,
                    "body": body,
                }
            )

    # 排序：按 CLIP_GROUPS 组序 + 组内声明序，未登记类型按字母缀后
    group_order = {g: i for i, (g, _) in enumerate(CLIP_GROUPS)}
    member_order = {t: i for _, names in CLIP_GROUPS for i, t in enumerate(names)}

    def sort_key(e: dict):
        grp = next((g for g, names in CLIP_GROUPS if e["clip_type"] in names), None)
        if grp is None:
            return (99, e["clip_type"].lower(), e["title"].lower())
        return (group_order[grp], member_order.get(e["clip_type"], 99), e["slug"].lower())

    entries.sort(key=sort_key)
    return entries


def rewrite_clip_links(body: str) -> str:
    """片段文档跨仓库相对链接改写：属性面板体系文档降级为纯文本，兄弟片段互链改站内。"""
    # 链接文本本就是相对路径，直接整链替换为仓库规范路径（站内不收录该设计文档）
    body = CLIP_PANEL_LINK_RE.sub("`src/Common/ClipPanelBase/Doc.md`", body)
    # 兄弟片段互链：链接文本统一收敛为片段目录名（'../Wait/Doc.md' → 'Wait'）
    def _sibling(m: re.Match) -> str:
        return f"[{m.group(2)}]({m.group(2)}.md)"
    body = CLIP_SIBLING_LINK_RE.sub(_sibling, body)
    return body


def write_clip_page(entry: dict, dest: Path) -> None:
    title = yaml_escape(entry["title"])
    header = [
        "---",
        f'title: "{title}"',
        'description: "MergeLink 时间轴片段类型参考"',
        "---",
        "",
    ]
    dest.write_text("\n".join(header) + entry["body"].lstrip("\ufeff"), encoding="utf-8")


def yaml_escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def write_node_page(entry: dict, dest: Path) -> None:
    title = yaml_escape(entry["title"])
    desc = yaml_escape(entry["describe"])
    header = [
        "---",
        f'title: "{title}"',
        f'description: "{desc}"',
        "---",
        "",
    ]
    body = entry["body"].lstrip("\ufeff")
    dest.write_text("\n".join(header) + body, encoding="utf-8")


def build_help_map(entries: list[dict]) -> dict[str, str]:
    mapping: dict[str, str] = {}
    for e in entries:
        path = f"nodes/{e['slug']}.html"
        keys = {
            e["slug"],
            e["title"],
            compact_name(e["title"]),
            title_to_slug(e["title"]),
        }
        # 去掉「节点」等后缀后再映射一次
        bare = re.sub(
            r"(节点包|插件文档|模块节点|插件|节点|模块|文档)$",
            "",
            e["title"].strip(),
        ).strip()
        if bare:
            keys.add(bare)
            keys.add(compact_name(bare))
            keys.add(title_to_slug(bare))
        for k in keys:
            if k:
                mapping[k] = path
    return dict(sorted(mapping.items(), key=lambda kv: kv[0].lower()))


def strip_md_inline(text: str) -> str:
    text = re.sub(r"!\[([^\]]*)\]\([^)]+\)", r"\1", text)
    text = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", text)
    text = re.sub(r"[*`_~]", "", text)
    text = re.sub(r"\s+", " ", text).strip()
    return text


def extract_summary(body: str, fallback: str = "") -> str:
    """
    从 Doc 页面正文取首段说明：
    优先「节点说明 / 说明 / 简介」等小节下的第一段；否则取跳过标题后的首段。
    """
    text = body.lstrip("\ufeff")
    if text.startswith("---"):
        end = text.find("\n---", 3)
        if end != -1:
            text = text[end + 4 :]

    lines = text.splitlines()
    # 去掉一级标题行
    if lines and H1_LINE_RE.match(lines[0].strip()):
        lines = lines[1:]

    def is_hr(s: str) -> bool:
        return bool(re.match(r"^-{3,}\s*$", s) or re.match(r"^\*{3,}\s*$", s))

    def is_heading(s: str) -> bool:
        return bool(re.match(r"^#{1,6}\s+", s))

    preferred_idx: int | None = None
    for i, raw in enumerate(lines):
        s = raw.strip()
        if not is_heading(s):
            continue
        title = re.sub(r"^#{1,6}\s+", "", s)
        title = re.sub(r"^\d+[\.、]\s*", "", title)
        if any(k in title for k in ("节点说明", "功能说明", "简介", "概述", "说明", "Description", "Overview")):
            preferred_idx = i + 1
            break

    scan = lines[preferred_idx:] if preferred_idx is not None else lines
    para: list[str] = []
    for raw in scan:
        s = raw.strip()
        if not s or is_hr(s) or is_heading(s):
            if para:
                break
            continue
        if s.startswith("|") or s.startswith("```") or s.startswith("~~~"):
            if para:
                break
            continue
        para.append(s)

    summary = strip_md_inline(" ".join(para))
    if not summary:
        summary = strip_md_inline(fallback or "")
    if len(summary) > 280:
        summary = summary[:277].rstrip() + "…"
    return summary


def help_entry_keys(e: dict) -> set[str]:
    keys = {
        e["slug"],
        e["title"],
        compact_name(e["title"]),
        title_to_slug(e["title"]),
    }
    bare = re.sub(
        r"(节点包|插件文档|模块节点|插件|节点|模块|文档)$",
        "",
        e["title"].strip(),
    ).strip()
    if bare:
        keys.add(bare)
        keys.add(compact_name(bare))
        keys.add(title_to_slug(bare))
    return {k for k in keys if k}


def build_help_index(entries: list[dict]) -> dict[str, dict[str, str]]:
    """节点名 / slug → {html, summary}，供应用内菜单预览使用。"""
    index: dict[str, dict[str, str]] = {}
    for e in entries:
        item = {
            "html": f"nodes/{e['slug']}.html",
            "summary": extract_summary(e["body"], e.get("describe", "")),
        }
        for k in help_entry_keys(e):
            index[k] = item
    return dict(sorted(index.items(), key=lambda kv: kv[0].lower()))


def write_index(entries: list[dict], clip_entries: list[dict], dest: Path) -> None:
    by_tag: dict[str, list[dict]] = defaultdict(list)
    for e in entries:
        by_tag[e["tag"]].append(e)

    clip_lines: list[str] = []
    if clip_entries:
        grouped: dict[str, list[dict]] = defaultdict(list)
        other: list[dict] = []
        for e in clip_entries:
            grp = next((g for g, names in CLIP_GROUPS if e["clip_type"] in names), None)
            (grouped[grp] if grp else other).append(e)
        for g, _ in CLIP_GROUPS:
            if not grouped.get(g):
                continue
            clip_lines.append(f"### {g}")
            clip_lines.append("")
            for e in grouped[g]:
                clip_lines.append(f"- [{e['title']}](clips/{e['slug']}.md)")
            clip_lines.append("")
        if other:
            clip_lines.append("### 其他片段")
            clip_lines.append("")
            for e in other:
                clip_lines.append(f"- [{e['title']}](clips/{e['slug']}.md)")
            clip_lines.append("")

    lines = [
        f"# {BRAND_NAME} 帮助",
        "",
        "文档层级（侧栏同构）：",
        "",
        "1. **用户手册** — 软件怎么用：安装、界面、上手、外控、部署",
        "2. **节点参考** — 全部用户节点说明（210+ 页）",
        "   - **分类** — 与节点库标签相同（Audio / Connect / Property …）",
        "   - **节点名** — 与 `registerModel` 注册名一致，可直接打开对应页面",
        "3. **片段参考** — 时间轴片段类型说明（src/Clips 插件，按语义分组）",
        "",
        f"节点参考当前已收录 **{len(entries)}** 个页面，片段参考 **{len(clip_entries)}** 个页面。名称映射见 `help-map.json`。",
        "",
        "## 用户手册",
        "",
        "| 章 | 内容 |",
        "|----|------|",
        "| [手册首页](manual/index.md) | 产品介绍与术语表 |",
        "| [安装与启动](manual/getting-started.md) | 系统要求、首次启动、恢复对话框 |",
        "| [界面导览](manual/interface-tour.md) | 主窗口与六大面板 |",
        "| [5 分钟上手](manual/quick-start.md) | 搭第一条数据流（新手从这里开始） |",
        "| [工程管理](manual/project.md) | 保存、自动保存、迁移 |",
        "| [节点编辑器](manual/node-editor.md) | 画布、创建菜单、连线 |",
        "| [节点分类速查](manual/node-categories.md) | 10 大类节点地图 |",
        "| [媒体库](manual/media-library.md) | 素材导入与 HAP5/FAP 转码 |",
        "| [时间轴](manual/timeline.md) | 轨道、片段、曲线、同步 |",
        "| [预览画布](manual/preview-canvas.md) | 舞台取景与监看 |",
        "| [终端与计划任务](manual/console-scheduler.md) | 日志与日历定时 |",
        "| [外部控制总览](manual/external-control.md) | OSC 地址规范与外控通道 |",
        "| [Web 远程控制台](manual/web-console.md) | 网页卡片控台 |",
        "| [OSC / MQTT](manual/osc-mqtt.md) | 通道配置 |",
        "| [Art-Net / DMX / 时间码](manual/artnet.md) | 灯光与时钟同步 |",
        "| [输出到屏幕](manual/display-output.md) | 窗口/投影/融合输出 |",
        "| [显示端与多机部署](manual/display-deployment.md) | 多机播放与端口表 |",
        "| [系统设置](manual/settings.md) | 全部设置页详解 |",
        "| [插件管理器](manual/plugins.md) | 插件节点管理 |",
        "| [授权与版本差异](manual/license.md) | 免费版与 Advance |",
        "| [数据目录与工程迁移](manual/data-directories.md) | 日志与迁移清单 |",
        "| [快捷键速查](manual/shortcuts.md) | 全部快捷键 |",
        "| [FAQ](manual/faq.md) | 常见问题排查 |",
        "| [示例工程导览](manual/examples.md) | example/ 目录 20 组示例 |",
        "",
        "## 节点参考",

        "",
    ]
    for tag in sorted(by_tag.keys(), key=str.lower):
        lines.append(f"### {tag}")
        lines.append("")
        for e in by_tag[tag]:
            lines.append(f"- [{e['title']}](nodes/{e['slug']}.md)")
        lines.append("")

    if clip_entries:
        lines.append("## 片段参考")
        lines.append("")
        lines.extend(clip_lines)

    dest.write_text("\n".join(lines), encoding="utf-8")


def build_nav(entries: list[dict], clip_entries: list[dict] | None = None) -> list:
    """
    侧栏层级（三层规划）：
      首页
      用户手册 section        ← manual/ 用户使用手册，分组为手册章节
      节点参考 section        ← 全部节点文档收拢于此，与「用户手册」同为顶级
        <分类> section        ← Material section（与节点库标签一致）
          <节点名> ...
      片段参考 section        ← src/Clips 时间轴片段文档，按语义分组
    分类不与手册平级：文档层（手册）与参考层（节点/片段）一目了然。
    """
    # 用户手册 nav（新增章节时在 manual_nav 里加一项即可；("标题", 路径或[子项]) 元组统一转 mkdocs dict）
    def _nav(item):
        if isinstance(item, str):
            return item
        title, value = item
        if isinstance(value, str):
            return {title: value}
        return {title: [_nav(i) for i in value]}

    manual_nav = [
        ("手册首页", "manual/index.md"),
        ("开始使用", [
            ("安装与启动", "manual/getting-started.md"),
            ("界面导览", "manual/interface-tour.md"),
            ("5 分钟上手", "manual/quick-start.md"),
            ("工程管理", "manual/project.md"),
        ]),
        ("核心面板", [
            ("节点编辑器", "manual/node-editor.md"),
            ("节点分类速查", "manual/node-categories.md"),
            ("媒体库", "manual/media-library.md"),
            ("时间轴", "manual/timeline.md"),
            ("预览画布", "manual/preview-canvas.md"),
            ("终端显示与计划任务", "manual/console-scheduler.md"),
        ]),
        ("外部控制", [
            ("外部控制总览", "manual/external-control.md"),
            ("Web 远程控制台", "manual/web-console.md"),
            ("OSC / MQTT 控制", "manual/osc-mqtt.md"),
            ("Art-Net / DMX / 时间码", "manual/artnet.md"),
        ]),
        ("显示与部署", [
            ("输出到屏幕", "manual/display-output.md"),
            ("显示端与多机部署", "manual/display-deployment.md"),
        ]),
        ("系统与维护", [
            ("系统设置", "manual/settings.md"),
            ("插件管理器", "manual/plugins.md"),
            ("授权与版本差异", "manual/license.md"),
            ("数据目录与工程迁移", "manual/data-directories.md"),
        ]),
        ("附录", [
            ("快捷键速查", "manual/shortcuts.md"),
            ("FAQ 与故障排除", "manual/faq.md"),
            ("示例工程导览", "manual/examples.md"),
        ]),
    ]

    by_tag: dict[str, list[dict]] = defaultdict(list)
    for e in entries:
        by_tag[e["tag"]].append(e)

    nav: list = [{"首页": "index.md"}, {"用户手册": [_nav(item) for item in manual_nav]}]
    node_sections: list = []
    for tag in sorted(by_tag.keys(), key=str.lower):
        children = [{e["title"]: f"nodes/{e['slug']}.md"} for e in by_tag[tag]]
        node_sections.append({tag: children})
    nav.append({"节点参考": node_sections})

    # 片段参考：src/Clips 时间轴片段文档，按 CLIP_GROUPS 语义分组（未登记类型进「其他片段」）
    clip_entries = clip_entries or []
    if clip_entries:
        grouped: dict[str, list[dict]] = defaultdict(list)
        other: list[dict] = []
        for e in clip_entries:
            grp = next((g for g, names in CLIP_GROUPS if e["clip_type"] in names), None)
            (grouped[grp] if grp else other).append(e)
        clip_sections: list = [
            {g: [{e["title"]: f"clips/{e['slug']}.md"} for e in grouped[g]]}
            for g, _ in CLIP_GROUPS if grouped.get(g)
        ]
        if other:
            clip_sections.append({"其他片段": [{e["title"]: f"clips/{e['slug']}.md"} for e in other]})
        nav.append({"片段参考": clip_sections})
    return nav


def write_build_config(entries: list[dict], clip_entries: list[dict] | None = None) -> Path:
    try:
        import yaml
    except ImportError as exc:
        raise SystemExit(
            "PyYAML required. Run: pip install -r requirements-mkdocs.txt"
        ) from exc

    base = yaml.safe_load(MKDOCS_YML.read_text(encoding="utf-8"))
    if not isinstance(base, dict):
        raise SystemExit(f"invalid {MKDOCS_YML}")
    # 站点品牌兜底：缺失时补品牌默认值（mkdocs.yml 为权威来源，此处仅防缺省）
    base.setdefault("site_name", f"{BRAND_NAME} 帮助")
    base["nav"] = build_nav(entries, clip_entries)
    BUILD_YML.write_text(
        yaml.dump(base, allow_unicode=True, default_flow_style=False, sort_keys=False),
        encoding="utf-8",
    )
    return BUILD_YML


ASSET_EXTS = {".png", ".jpg", ".jpeg", ".gif", ".svg", ".webp", ".bmp"}
MD_IMG_RE = re.compile(r"!\[[^\]]*\]\(\s*<?([^)\s>]+)>?\s*(?:\"[^\"]*\")?\s*\)")
HTML_IMG_RE = re.compile(r"<img[^>]+src=[\"']([^\"']+)[\"']", re.I)


def iter_local_asset_refs(body: str) -> list[str]:
    refs: list[str] = []
    for m in MD_IMG_RE.finditer(body):
        refs.append(m.group(1).strip())
    for m in HTML_IMG_RE.finditer(body):
        refs.append(m.group(1).strip())
    return refs


def copy_doc_images(plugin_dir: Path, body: str, nodes_dir: Path, slug: str) -> tuple[str, int]:
    """
    把 Doc.md 旁的本地图片拷到 mkdocs_src/nodes/，并改写为同目录相对路径。
    同名冲突时加 slug 前缀。
    """
    copied = 0
    for ref in iter_local_asset_refs(body):
        if not ref or ref.startswith(("http://", "https://", "data:", "#")):
            continue
        # 绝对站点路径不处理
        if ref.startswith("/") and not ref.startswith("//"):
            continue

        clean = ref.replace("\\", "/").split("?")[0].split("#")[0]
        clean = clean[2:] if clean.startswith("./") else clean
        src = (plugin_dir / clean).resolve()
        if not src.is_file():
            src = plugin_dir / Path(clean).name
        if not src.is_file() or src.suffix.lower() not in ASSET_EXTS:
            print(f"warn: doc image not found: {ref} ({plugin_dir})")
            continue

        dest_name = src.name
        dest = nodes_dir / dest_name
        if dest.is_file():
            # 已存在且内容不同 → 加前缀避免覆盖
            try:
                if dest.read_bytes() != src.read_bytes():
                    dest_name = f"{slug}-{src.name}"
                    dest = nodes_dir / dest_name
            except OSError:
                dest_name = f"{slug}-{src.name}"
                dest = nodes_dir / dest_name

        if not dest.is_file():
            shutil.copy2(src, dest)
            copied += 1

        if dest_name != ref:
            # 替换 markdown / html 中的原引用
            body = body.replace(f"]({ref})", f"]({dest_name})")
            body = body.replace(f']({ref} "', f']({dest_name} "')
            body = re.sub(
                rf'(<img[^>]+src=["\']){re.escape(ref)}(["\'])',
                rf"\1{dest_name}\2",
                body,
                flags=re.I,
            )

    return body, copied


def copy_static_assets() -> None:
    for name in ("stylesheets", "javascripts", "assets"):
        src = DOCS_DIR / name
        if src.is_dir():
            dst = SRC_DIR / name
            if dst.exists():
                rmtree(dst)
            shutil.copytree(src, dst)

    # 站点图标（MergeLink 品牌）：favicon=res.ico（多尺寸 ico），logo=merge-link.png
    img_dir = SRC_DIR / "assets" / "images"
    img_dir.mkdir(parents=True, exist_ok=True)
    for src, dst_name in ((FAVICON_SRC, Path(FAVICON_DST).name),
                          (LOGO_SRC, Path(LOGO_DST).name)):
        if src.is_file():
            shutil.copy2(src, img_dir / dst_name)
        else:
            print(f"warn: site icon not found: {src}")


def copy_manual() -> None:
    """
    把用户手册源目录 docs/manual/ 拷入 mkdocs_src/manual/。
    手册源文件是人工维护的持久内容（区别于生成的 nodes/），
    放在 DOCS_DIR 下随构建一起拷入，构建产物与软件内 help-index 联动。
    """
    src = DOCS_DIR / "manual"
    if not src.is_dir():
        return
    dst = SRC_DIR / "manual"
    if dst.exists():
        rmtree(dst)
    shutil.copytree(src, dst)


def collect() -> list[dict]:
    entries = discover_docs()
    clip_entries = discover_clip_docs()
    if SRC_DIR.exists():
        rmtree(SRC_DIR)
    nodes_dir = SRC_DIR / "nodes"
    nodes_dir.mkdir(parents=True)
    clips_dir = SRC_DIR / "clips"
    clips_dir.mkdir(parents=True)

    asset_count = 0
    for e in entries:
        plugin_dir = Path(e["source"]).parent
        body, n = copy_doc_images(plugin_dir, e["body"], nodes_dir, e["slug"])
        e["body"] = body
        asset_count += n
        write_node_page(e, nodes_dir / f"{e['slug']}.md")

    for e in clip_entries:
        e["body"] = rewrite_clip_links(e["body"])
        write_clip_page(e, clips_dir / f"{e['slug']}.md")

    write_index(entries, clip_entries, SRC_DIR / "index.md")
    copy_manual()
    copy_static_assets()
    write_build_config(entries, clip_entries)

    help_map = build_help_map(entries)
    HELP_MAP_PATH.write_text(
        json.dumps(help_map, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    help_index = build_help_index(entries)
    HELP_INDEX_PATH.write_text(
        json.dumps(help_index, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    # AI 知识库随构建导出（--collect-only 也会生成）
    _export_knowledge(entries)

    # 统计来源
    by_file: dict[str, int] = defaultdict(int)
    for e in entries:
        by_file[e["plugin_dir"]] += 1
    multi = {k: v for k, v in by_file.items() if v > 1}

    print(f"collected {len(entries)} node pages (from Doc.md H1 titles) -> {SRC_DIR}")
    print(f"collected {len(clip_entries)} clip pages (from src/Clips/**/Doc.md) -> {clips_dir}")
    print(f"copied {asset_count} doc images -> {nodes_dir}")
    if multi:
        print(f"{len(multi)} Doc.md split into multiple pages, e.g.:")
        for k, v in sorted(multi.items(), key=lambda kv: -kv[1])[:8]:
            print(f"  - {k}: {v} pages")
    print(f"build config -> {BUILD_YML}")
    print(f"name map -> {HELP_MAP_PATH}")
    print(f"summary index -> {HELP_INDEX_PATH}")
    return entries


def run_mkdocs(extra: list[str]) -> int:
    cmd = [sys.executable, "-m", "mkdocs", *extra, "-f", str(BUILD_YML)]
    print("run:", " ".join(cmd))
    return subprocess.call(cmd, cwd=DOCS_DIR)


def clean() -> None:
    for p in (SRC_DIR, SITE_DIR, BUILD_YML, HELP_MAP_PATH, HELP_INDEX_PATH):
        if p.is_dir():
            rmtree(p)
            print(f"removed {p}")
        elif p.is_file():
            p.unlink()
            print(f"removed {p}")


def ensure_mkdocs() -> None:
    try:
        import mkdocs  # noqa: F401
    except ImportError:
        print(
            "mkdocs not installed. Run first:\n"
            f"  pip install -r {DOCS_DIR / 'requirements-mkdocs.txt'}",
            file=sys.stderr,
        )
        raise SystemExit(1)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="按一级标题收集节点 Doc.md 并构建 MkDocs 站点"
    )
    parser.add_argument("--collect-only", action="store_true", help="只收集，不构建")
    parser.add_argument("--serve", action="store_true", help="收集后启动本地预览")
    parser.add_argument("--clean", action="store_true", help="清理生成目录")
    parser.add_argument("--strict", action="store_true", help="mkdocs build --strict")
    args = parser.parse_args()

    if args.clean:
        clean()
        if not (args.collect_only or args.serve):
            return 0

    collect()

    if args.collect_only:
        return 0

    ensure_mkdocs()
    if args.serve:
        return run_mkdocs(["serve"])

    build_args = ["build"]
    if args.strict:
        build_args.append("--strict")
    rc = run_mkdocs(build_args)
    if rc == 0:
        for src in (HELP_MAP_PATH, HELP_INDEX_PATH):
            if src.is_file():
                shutil.copy2(src, SITE_DIR / src.name)
                print(f"copied {src.name} -> {SITE_DIR / src.name}")
        print(f"site output: {SITE_DIR}")
        print("example: html/nodes/AudioDecoder.html / html/nodes/Inject.html")
    return rc


def build_help_index(entries: list[dict]) -> dict[str, dict[str, str]]:
    """节点名 / slug → {html, summary}，供应用内菜单预览使用。"""
    index: dict[str, dict[str, str]] = {}
    for e in entries:
        item = {
            "html": f"nodes/{e['slug']}.html",
            "summary": extract_summary(e["body"], e.get("describe", "")),
        }
        for k in help_entry_keys(e):
            index[k] = item
    return dict(sorted(index.items(), key=lambda kv: kv[0].lower()))


# ----------------------------------------------------------------------
# AI 知识库导出（2026-12-16）：Doc.md → docs/html/ai-knowledge.json
# schema 与旧人工版完全一致：{"keys": {别名: 注册名}, "nodes": {注册名: {
#   tag, summary, ports:{in,out:[{name,type,desc}]}, props:[{name,desc}]}}}
# 数据源 = Doc.md 章节表（节点说明 / 端口说明 / 界面与属性），
# 旧库同名条目中自动解析为空的 ports/props 沿用旧值，人工别名全部继承。
# ----------------------------------------------------------------------
H3_RE = re.compile(r"^###\s+(.+?)\s*$")
TITLE_SUFFIX_RE = re.compile(r"(节点包|插件文档|模块节点|插件|节点|模块|文档)$")


def _grab_section(body: str, keywords: tuple[str, ...], level: int) -> str:
    """取第一个标题为 level 级且标题含关键词的小节正文（不含该标题行，到同级/更高止）。"""
    lines = body.lstrip("\ufeff").splitlines()
    out: list[str] = []
    in_sec = False
    for raw in lines:
        m = re.match(r"^(#{1,6})\s+(.+?)\s*$", raw.strip())
        if m:
            lvl, title = len(m.group(1)), m.group(2)
            if in_sec and lvl <= level:
                break
            if not in_sec and lvl == level and any(k in title for k in keywords):
                in_sec = True
                continue
            if in_sec:
                out.append(raw)  # 子级标题保留（如 ### 输入 / ### 输出）
            continue
        if in_sec:
            out.append(raw)
    return "\n".join(out)


def _h3_blocks(sec: str) -> list[tuple[str, list[str]]]:
    blocks: list[tuple[str, list[str]]] = []
    cur_title: str | None = None
    cur: list[str] = []
    for raw in sec.splitlines():
        m = H3_RE.match(raw.strip())
        if m:
            if cur_title is not None:
                blocks.append((cur_title, "\n".join(cur)))
            cur_title, cur = m.group(1), []
        elif cur_title is not None:
            cur.append(raw)
    if cur_title is not None:
        blocks.append((cur_title, "\n".join(cur)))
    return blocks


def _first_table(text: str) -> tuple[list[str], list[list[str]]] | None:
    """解析第一张 markdown 表，返回 (表头, 数据行)；无表返回 None。"""
    lines = text.splitlines()
    start = next((i for i, raw in enumerate(lines) if raw.strip().startswith("|")), None)
    if start is None:
        return None
    block: list[list[str]] = []
    for raw in lines[start:]:
        s = raw.strip()
        if not s.startswith("|"):
            break
        cells = [c.strip() for c in s.strip("|").split("|")]
        block.append(cells)
    if len(block) < 2 or not all(re.fullmatch(r":?-{2,}:?", c or "-") for c in block[1] if c):
        return None
    return block[0], [r for r in block[1:] if not all(re.fullmatch(r":?-{2,}:?", c or "-") for c in r)]


def _cells_to_entry(header: list[str], cells: list[str]) -> dict:
    """表格行 -> {name, type, desc}：name/类型取前两列，说明列从第 3 列拼接（跳过「必接」列）。"""
    name = strip_md_inline(cells[0]) if cells else ""
    typ = strip_md_inline(cells[1]) if len(cells) > 1 else ""
    parts: list[str] = []
    for j in range(2, len(header)):
        if "必接" in header[j]:
            continue
        if j < len(cells) and cells[j]:
            parts.append(cells[j])
    return {"name": name, "type": typ, "desc": strip_md_inline("；".join(parts))}


def _parse_direction(sec: str, direction: str) -> list[dict]:
    out: list[dict] = []
    for title, text in _h3_blocks(sec):
        if direction not in title:
            continue
        table = _first_table(text)
        if not table:
            continue
        header, rows = table
        for cells in rows:
            if not cells or not cells[0] or not strip_md_inline(cells[0]):
                continue
            entry = _cells_to_entry(header, cells)
            if entry["name"]:
                out.append(entry)
        break  # 只认第一个命中的方向小节
    return out


def _parse_props(body: str) -> list[dict]:
    """从标题含「属性」的章节表格解析属性条目：{name, desc}（默认值/范围/说明合并进 desc）。"""
    sec = _grab_section(body, ("属性",), level=2)
    if not sec:
        return []
    table = _first_table(sec)
    if not table:
        return []
    header, rows = table
    props: list[dict] = []
    for cells in rows:
        if not cells or not cells[0]:
            continue
        parts = [cells[j] for j in range(1, len(header))
                 if j < len(cells) and cells[j] and "属性" not in header[j]]
        props.append({"name": strip_md_inline(cells[0]),
                      "desc": strip_md_inline("；".join(parts) if parts else "")})
    return props


def _summary_from_body(body: str, fallback: str) -> str:
    """节点说明节全部段落压平（含边界说明）；无则回退 fallback。"""
    sec = _grab_section(body, ("节点说明", "功能说明", "简介", "概述"), level=2)
    lines = sec.splitlines()
    para: list[str] = []
    for raw in lines:
        s = raw.strip()
        if not s:
            continue
        if re.match(r"^#{1,6}\s+", s) or s.startswith(("|", "```", "~~~")):
            continue
        para.append(s.lstrip("> ").strip())
    text = strip_md_inline(" ".join(para))
    if len(text) > 280:
        text = text[:277].rstrip() + "…"
    return text or strip_md_inline(fallback or "")


# 人工别名：用户/外部口述叫法 → 规范注册名（注册名与压缩名命中优先，人工别名其次，
# 旧库继承兜底）。仅收录「叫法与注册名语义错位」的高频映射，泛词勿收（别名用于精确归一化）。
# 例：控制 MergePlayer（display 播放面）的节点注册名是 "Display Controller"，
#     按产品名搜/查都应归到它；"FlowDisplay" 是 display 程序前身名（2026-12-11 改名）。
MANUAL_KNOWLEDGE_ALIASES: dict[str, str] = {
    "MergePlayer": "Display Controller",
    "FlowDisplay": "Display Controller",
    "MergePlayer 控制": "Display Controller",
    "播放控制": "Display Controller",
}


def _export_knowledge(entries: list[dict]) -> None:
    model_tags = load_model_tag_map()
    old_nodes: dict = {}
    old_keys: dict = {}
    if LEGACY_KNOWLEDGE_PATH.is_file():
        try:
            legacy = json.loads(LEGACY_KNOWLEDGE_PATH.read_text(encoding="utf-8"))
            old_nodes = legacy.get("nodes", {}) or {}
            old_keys = legacy.get("keys", {}) or {}
        except (json.JSONDecodeError, OSError) as exc:
            print(f"warn: legacy knowledge not loaded: {exc}")

    nodes: dict[str, dict] = {}
    skipped: list[str] = []
    for e in entries:
        title = e["title"].strip()
        bare = TITLE_SUFFIX_RE.sub("", title).strip()
        # 注册名对齐：H1 精确命中注册表/旧库优先；否则剥「节点」等总览后缀再对齐；
        # 仍不中时——H1 带总览后缀的页视为包总览跳过，无后缀页按 Doc 铁律「H1=注册名」信任收录
        reg = ""
        if title in model_tags or title in old_nodes:
            reg = title
        elif bare in model_tags or bare in old_nodes:
            reg = bare
        elif TITLE_SUFFIX_RE.search(title):
            skipped.append(f"{title}  [{e['plugin_dir']}]")
            continue
        else:
            reg = title
        if not reg:
            skipped.append(f"{title}  [{e['plugin_dir']}]")
            continue
        body = e["body"]
        sec_ports = _grab_section(body, ("端口",), level=2)
        summary = _summary_from_body(body, e.get("describe", ""))
        ports_in = _parse_direction(sec_ports, "输入")
        ports_out = _parse_direction(sec_ports, "输出")
        props = _parse_props(body)
        old = old_nodes.get(reg, {})
        if not summary and old.get("summary"):
            summary = old["summary"]
        if not ports_in and (old.get("ports") or {}).get("in"):
            ports_in = old["ports"]["in"]
        if not ports_out and (old.get("ports") or {}).get("out"):
            ports_out = old["ports"]["out"]
        if not props and old.get("props"):
            props = old["props"]
        nodes[reg] = {
            "tag": model_tags.get(reg) or e["tag"],
            "summary": summary,
            "ports": {"in": ports_in, "out": ports_out},
            "props": props,
        }
    # 旧库有而本次未覆盖的节点（Doc.md 缺页）：整条继承旧数据，保证知识库不倒退
    missing = [k for k in old_nodes if k not in nodes]
    for reg in missing:
        nodes[reg] = old_nodes[reg]
    if missing:
        print(f"  note: {len(missing)} legacy node(s) have no Doc.md page, inherited as-is: "
              + ", ".join(missing[:8]))

    keys: dict[str, str] = {}
    for reg in nodes:
        keys[reg] = reg
        comp = compact_name(reg)
        if comp and comp != reg:
            keys[comp] = reg
    # 人工别名（叫法≠注册名，如 MergePlayer→Display Controller）：注册名/压缩名不冲突时并入
    for alias, target in MANUAL_KNOWLEDGE_ALIASES.items():
        if alias not in keys and target in nodes:
            keys[alias] = target
    for alias, target in old_keys.items():
        if alias not in keys and target in nodes:
            keys[alias] = target

    KNOWLEDGE_PATH.parent.mkdir(parents=True, exist_ok=True)
    nodes_sorted = {k: nodes[k] for k in sorted(nodes, key=str.lower)}
    keys_sorted = dict(sorted(keys.items(), key=lambda kv: kv[0].lower()))
    KNOWLEDGE_PATH.write_text(
        json.dumps({"keys": keys_sorted, "nodes": nodes_sorted}, ensure_ascii=False, indent=1) + "\n",
        encoding="utf-8",
    )
    pin = sum(1 for v in nodes_sorted.values() if v["ports"]["in"])
    pout = sum(1 for v in nodes_sorted.values() if v["ports"]["out"])
    pprint_count = sum(len(v["props"]) for v in nodes_sorted.values())
    print(f"ai-knowledge -> {KNOWLEDGE_PATH}")
    print(f"  nodes {len(nodes_sorted)} (ports in {pin} / out {pout}, props {pprint_count} entries), keys {len(keys_sorted)}")
    if skipped:
        print(f"  skipped {len(skipped)} page(s) whose H1 is not a registered node name:")
        for s in skipped[:10]:
            print(f"    - {s}")
        if len(skipped) > 10:
            print(f"  ... and {len(skipped) - 10} more")


if __name__ == "__main__":
    raise SystemExit(main())

