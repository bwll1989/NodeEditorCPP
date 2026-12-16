#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
manual_screenshot.py — MergeLink 用户手册自动截图工具

驱动已启动的 MergeLink 主窗口，按动作序列自动交互并截图，
输出 PNG 到 docs/mkdocs_src/assets/images/manual/。

用法:
    python tools/manual_screenshot.py actions.json
    python tools/manual_screenshot.py --list           # 只列出窗口矩形
    python tools/manual_screenshot.py --pid 12345 actions.json

actions.json 为动作数组，支持的动作:
    {"act":"activate"}                     前置并激活 MergeLink 主窗口
    {"act":"maximize"}                     最大化主窗口
    {"act":"restore"}                      还原窗口
    {"act":"sleep","ms":500}               等待
    {"act":"shot","name":"main"}           截主窗口保存为 main.png
    {"act":"shot","name":"x","crop":[l,t,r,b]}  截主窗口后按窗口相对坐标裁剪
    {"act":"shot_screen","name":"full"}    截整个虚拟屏幕
    {"act":"click","x":100,"y":30}         屏幕物理坐标单击
    {"act":"dclick","x":100,"y":30}        双击
    {"act":"rclick","x":100,"y":30}        右键单击
    {"act":"move","x":100,"y":30}          移动鼠标（悬停效果）
    {"act":"drag","from":[x,y],"to":[x2,y2]}  按住左键拖拽
    {"act":"key","key":"ctrl+s"}           组合键（+ 分隔，见 KEYMAP）
    {"act":"type","text":"Audio"}          输入文本（ASCII）

KEYMAP: 修饰键 ctrl/alt/shift/win；特殊键 enter/esc/tab/del/back/home/end/
        up/down/left/right/f1..f12；单字符/数字原样；组合如 "ctrl+a"。

坐标约定: click/drag/rclick 使用屏幕物理坐标；shot.crop 使用窗口内相对坐标。
"""
import ctypes
import ctypes.wintypes as wt
import json
import sys
import time
from pathlib import Path

import win32com.client
import win32con
import win32gui
import win32process
from PIL import ImageGrab

PRODUCT_TITLE = "MergeLink"
DEFAULT_OUT = Path(__file__).resolve().parent.parent / "docs" / "assets" / "images" / "manual"

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

# --------------------------------------------------------------- DPI awareness
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)  # PER_MONITOR_DPI_AWARE
except Exception:
    user32.SetProcessDPIAware()

KEYMAP = {
    "enter": 0x0D, "esc": 0x1B, "escape": 0x1B, "tab": 0x09, "del": 0x2E,
    "delete": 0x2E, "back": 0x08, "backspace": 0x08, "space": 0x20,
    "home": 0x24, "end": 0x23, "up": 0x26, "down": 0x28, "left": 0x25,
    "right": 0x27, "pgup": 0x21, "pgdn": 0x22,
}
for _i in range(1, 13):
    KEYMAP[f"f{_i}"] = 0x6F + _i
MODS = {"ctrl": 0x11, "alt": 0x12, "shift": 0x10, "win": 0x5B}

MOUSE_LEFTDOWN = 0x0002
MOUSE_LEFTUP = 0x0004
MOUSE_RIGHTDOWN = 0x0008
MOUSE_RIGHTUP = 0x0010
MOUSE_MOVE = 0x0001


def find_window(pid=None):
    """返回 (hwnd, pid)。pid 为 None 时按标题找第一个。"""
    found = []

    def cb(h, _):
        if not win32gui.IsWindowVisible(h):
            return
        title = win32gui.GetWindowText(h)
        if PRODUCT_TITLE not in title:
            return
        # 排除无主窗口标题的工具窗（如CEF辅助进程）
        _, proc_id = win32process.GetWindowThreadProcessId(h)
        found.append((h, proc_id, title))

    win32gui.EnumWindows(cb, None)
    if pid is not None:
        found = [f for f in found if f[1] == pid]
    if not found:
        raise SystemExit("ERROR: MergeLink main window not found (is it running?)")
    return found[0][0], found[0][1]


def activate(hwnd, pid):
    shell = win32com.client.Dispatch("WScript.Shell")
    shell.AppActivate(int(pid))
    time.sleep(0.15)
    try:
        win32gui.SetForegroundWindow(hwnd)
    except Exception:
        pass
    time.sleep(0.25)


def window_rect(hwnd):
    l, t, r, b = win32gui.GetWindowRect(hwnd)
    return l, t, r - l, b - t


def do_shot(hwnd, name, crop=None, out_dir=DEFAULT_OUT):
    out_dir.mkdir(parents=True, exist_ok=True)
    l, t, w, h = window_rect(hwnd)
    # Qt frameless 阴影边: 缩进 8px 物理像素, 去掉透明边
    pad = 8
    img = ImageGrab.grab(bbox=(l + pad, t + pad, l + w - pad, t + h - pad), all_screens=True)
    if crop:
        cl, ct, cr, cb = crop
        img = img.crop((cl, ct, cr, cb))
    path = out_dir / f"{name}.png"
    img.save(path)
    print(f"[shot] {name} -> {path} ({img.width}x{img.height})")


def send_key(vk, down=True):
    user32.keybd_event(vk, 0, 0 if down else 2, 0)


def press_combo(spec):
    parts = [p.strip().lower() for p in spec.split("+")]
    vks = []
    for p in parts:
        if p in MODS:
            vks.append(MODS[p])
        elif p in KEYMAP:
            vks.append(KEYMAP[p])
        elif len(p) == 1:
            vk = win32gui.VkKeyScan(p)
            if vk == -1:
                raise SystemExit(f"KEYMAP: cannot map {p!r}")
            vks.append(vk & 0xFF)
        else:
            raise SystemExit(f"KEYMAP: unknown key {p!r}")
    mods, mains = vks[:-1], vks[-1:]
    for v in mods:
        send_key(v, True)
    for v in mains:
        send_key(v, True)
        send_key(v, False)
    for v in reversed(mods):
        send_key(v, False)


def click(x, y, right=False):
    user32.SetCursorPos(int(x), int(y))
    time.sleep(0.06)
    down, up = (MOUSE_RIGHTDOWN, MOUSE_RIGHTUP) if right else (MOUSE_LEFTDOWN, MOUSE_LEFTUP)
    user32.mouse_event(down, 0, 0, 0, 0)
    time.sleep(0.05)
    user32.mouse_event(up, 0, 0, 0, 0)
    time.sleep(0.1)


def drag(x1, y1, x2, y2, steps=25):
    user32.SetCursorPos(int(x1), int(y1))
    time.sleep(0.1)
    user32.mouse_event(MOUSE_LEFTDOWN, 0, 0, 0, 0)
    time.sleep(0.08)
    for i in range(1, steps + 1):
        fx = x1 + (x2 - x1) * i / steps
        fy = y1 + (y2 - y1) * i / steps
        user32.SetCursorPos(int(fx), int(fy))
        time.sleep(0.015)
    time.sleep(0.12)
    user32.mouse_event(MOUSE_LEFTUP, 0, 0, 0, 0)
    time.sleep(0.15)


def type_text(text):
    import win32api
    for ch in text:
        vk = win32gui.VkKeyScan(ch)
        if vk == -1:
            continue
        shift = bool(vk & 0x100)
        code = vk & 0xFF
        if shift:
            send_key(0x10, True)
        send_key(code, True)
        send_key(code, False)
        if shift:
            send_key(0x10, False)
        time.sleep(0.012)


def run(actions, pid=None):
    hwnd, wpid = find_window(pid)
    print(f"[win] hwnd={hwnd} pid={wpid} rect={window_rect(hwnd)}")
    for i, a in enumerate(actions):
        act = a.get("act")
        if act == "activate":
            activate(hwnd, wpid)
        elif act == "maximize":
            win32gui.ShowWindow(hwnd, win32con.SW_MAXIMIZE)
            time.sleep(0.4)
        elif act == "restore":
            win32gui.ShowWindow(hwnd, win32con.SW_RESTORE)
            time.sleep(0.4)
        elif act == "sleep":
            time.sleep(a.get("ms", 500) / 1000.0)
        elif act == "shot":
            do_shot(hwnd, a["name"], a.get("crop"))
        elif act == "shot_screen":
            img = ImageGrab.grab(all_screens=True)
            out_dir = DEFAULT_OUT
            out_dir.mkdir(parents=True, exist_ok=True)
            p = out_dir / f"{a['name']}.png"
            img.save(p)
            print(f"[shot-screen] {a['name']} -> {p}")
        elif act == "click":
            click(a["x"], a["y"])
        elif act == "dclick":
            click(a["x"], a["y"])
            click(a["x"], a["y"])
        elif act == "rclick":
            click(a["x"], a["y"], right=True)
        elif act == "move":
            user32.SetCursorPos(int(a["x"]), int(a["y"]))
            time.sleep(0.3)
        elif act == "drag":
            x1, y1 = a["from"]
            x2, y2 = a["to"]
            drag(x1, y1, x2, y2)
        elif act == "key":
            press_combo(a["key"])
            time.sleep(0.2)
        elif act == "type":
            type_text(a.get("text", ""))
        else:
            raise SystemExit(f"unknown action: {a}")
        if act in ("click", "dclick", "rclick", "key", "drag"):
            time.sleep(0.35)  # 界面动画余量
    print("[done]")


if __name__ == "__main__":
    if "--list" in sys.argv:
        h, p = find_window(None)
        print(window_rect(h))
        raise SystemExit(0)
    args = [x for x in sys.argv[1:] if not x.startswith("--")]
    pid = None
    if "--pid" in sys.argv:
        pid = int(sys.argv[sys.argv.index("--pid") + 1])
    if not args:
        raise SystemExit("usage: manual_screenshot.py actions.json [--pid N]")
    plan = json.loads(Path(args[0]).read_text(encoding="utf-8"))
    run(plan, pid)
