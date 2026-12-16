#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
merge_manual_md.py — 把 docs/manual/ 手册合并为单文件 Markdown

输出: docs/MergeLink用户手册.md
- 手册内互链 → 同文件标题锚点
- 节点文档链接 ../nodes/X.md → mkdocs_src/nodes/X.md（仓库内仍可点开）
- 图片 ../assets/images/manual/x.png → assets/images/manual/x.png
- mkdocs admonition（!!! tip "T"）→ 通用引用块
用法: python tools/merge_manual_md.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANUAL = ROOT / "docs" / "manual"
OUT = ROOT / "docs" / "MergeLink用户手册.md"

CHAPTERS = [
    ("index.md", "手册首页"),
    ("getting-started.md", "安装与启动"),
    ("interface-tour.md", "界面导览"),
    ("quick-start.md", "5 分钟上手"),
    ("project.md", "工程管理"),
    ("node-editor.md", "节点编辑器"),
    ("node-categories.md", "节点分类速查"),
    ("media-library.md", "媒体库"),
    ("timeline.md", "时间轴"),
    ("preview-canvas.md", "预览画布"),
    ("console-scheduler.md", "终端显示与计划任务"),
    ("external-control.md", "外部控制总览"),
    ("web-console.md", "Web 远程控制台"),
    ("osc-mqtt.md", "OSC / MQTT 控制"),
    ("artnet.md", "Art-Net / DMX / 时间码"),
    ("display-output.md", "输出到屏幕"),
    ("display-deployment.md", "显示端与多机部署"),
    ("settings.md", "系统设置"),
    ("plugins.md", "插件管理器"),
    ("license.md", "授权与版本差异"),
    ("data-directories.md", "数据目录与工程迁移"),
    ("shortcuts.md", "快捷键速查"),
    ("faq.md", "FAQ 与故障排除"),
    ("examples.md", "示例工程导览"),
]

FRONT_RE = re.compile(r"\A---\n.*?\n---\n", re.S)
LINK_RE = re.compile(r"\[([^\]]+)\]\(([^)\s]+)\)")
ADMON_RE = re.compile(r"^!!!\s+(\w+)(?:\s+\"([^\"]*)\")?\s*$")
H1_RE = re.compile(r"^#\s+.*$", re.M)


def slugify(title: str) -> str:
    """GitHub 风格锚点：小写、去标点（保留中英文数字）、空格转 -。"""
    s = title.strip().lower()
    s = re.sub(r"[^\w\u4e00-\u9fff \-]", "", s)
    return re.sub(r"\s+", "-", s).strip("-")


def chapter_title(num: int, title: str) -> str:
    return f"{num}. {title}"


def make_link_sub(titles: dict):
    def sub(m: re.Match) -> str:
        text, target = m.group(1), m.group(2).strip()
        if target.startswith(("#", "http://", "https://", "mailto:")):
            return m.group(0)
        if target.startswith("../assets/"):
            return f"[{text}](assets/{target[len('../assets/'):]}))"
        if target.startswith("../"):
            return f"[{text}](mkdocs_src/{target[3:]})"
        page = target.partition("#")[0]
        if page in titles:
            num = next(i for i, (fn, _t) in enumerate(CHAPTERS, 1) if fn == page)
            return f"[{text}](#{slugify(chapter_title(num, titles[page]))})"
        return m.group(0)
    return sub


def convert_admonitions(body: str) -> str:
    """!!! tip "T" + 缩进正文 → "> **T**" + "> 正文"。"""
    out: list[str] = []
    lines = body.split("\n")
    i = 0
    while i < len(lines):
        m = ADMON_RE.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        kind, title = m.group(1), m.group(2)
        label = title if title else ADMON_CN.get(kind, kind)
        out.append(f"> **{label}**")
        i += 1
        while i < len(lines) and lines[i].startswith("    "):
            line = lines[i].strip()
            out.append(f"> {line}" if line else ">")
            i += 1
        out.append("")
    return "\n".join(out)


def rewrite(body: str, titles: dict) -> str:
    body = LINK_RE.sub(make_link_sub(titles), body)
    return convert_admonitions(body)


def strip_front(text: str) -> str:
    return FRONT_RE.sub("", text, count=1).lstrip("\n")


def main():
    titles = {fn: title for fn, title in CHAPTERS}
    link_sub = make_link_sub(titles)

    doc: list[str] = ["# MergeLink 用户手册", "",
                      "> 单文件合并版（由 `tools/merge_manual_md.py` 从 `docs/manual/` 生成）。",
                      "> 截图占位：图片补入 `docs/assets/images/manual/` 后即显示；节点详细文档见 `docs/mkdocs_src/nodes/`。",
                      "", "---", "", "## 目录", ""]
    for i, (_fn, title) in enumerate(CHAPTERS, 1):
        t = chapter_title(i, title)
        doc.append(f"{i}. [{title}](#{slugify(t)})")
    doc.append("")
    doc.append("---")

    for i, (fn, title) in enumerate(CHAPTERS, 1):
        p = MANUAL / fn
        if not p.exists():
            print(f"[warn] missing: {p}")
            continue
        body = strip_front(p.read_text(encoding="utf-8"))
        body = H1_RE.sub(f"# {chapter_title(i, title)}", body, count=1)
        body = rewrite(body, titles)
        doc.append("")
        doc.append("---")
        doc.append("")
        doc.append(body.rstrip())

    OUT.write_text("\n".join(doc) + "\n", encoding="utf-8")
    print(f"[ok] {OUT} ({OUT.stat().st_size // 1024} KB, {len(CHAPTERS)} chapters)")


if __name__ == "__main__":
    main()
