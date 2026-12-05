#!/usr/bin/env python3
"""一键编译 LanStream.exe。

用法：
    python scripts\build.py
    python scripts\build.py --no-pause

流程：
    1. 调用 scripts\build.bat（自动查找 VS / Windows SDK）
    2. 检查 bin\LanStream.exe
    3. 复制到 dist\LanStream.exe
    4. 更新 dist\SHA256SUMS.txt

只依赖 Python 3 标准库；编译器仍是现有 MSVC 构建链。
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import subprocess
import sys
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
BUILD_BAT = ROOT / "scripts" / "build.bat"
BIN_EXE = ROOT / "bin" / "LanStream.exe"
DIST_DIR = ROOT / "dist"
DIST_EXE = DIST_DIR / "LanStream.exe"
SHA_FILE = DIST_DIR / "SHA256SUMS.txt"


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def running_hint() -> None:
    """构建失败时，若 LanStream.exe 正在运行，给出明确下一步。"""
    try:
        r = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq LanStream.exe"],
            capture_output=True,
            text=True,
            errors="replace",
        )
        if "LanStream.exe" in (r.stdout or ""):
            print("提示：LanStream.exe 正在运行，请先退出程序再重新编译。")
    except OSError:
        pass


def main() -> int:
    ap = argparse.ArgumentParser(description="一键编译 LanStream.exe")
    ap.add_argument("--no-pause", action="store_true", help="结束时不等待回车")
    ap.add_argument("--pause", action="store_true", help="结束后等待回车")
    args = ap.parse_args()

    if not BUILD_BAT.is_file():
        print(f"[错误] 找不到构建脚本：{BUILD_BAT}")
        return 1

    print(f"[信息] 项目根目录：{ROOT}")
    print("[信息] 开始编译 LanStream.exe ...")
    started = time.perf_counter()

    rc = subprocess.run(["cmd.exe", "/c", str(BUILD_BAT)], cwd=str(ROOT)).returncode
    if rc != 0:
        print(f"[失败] 编译失败，退出码 {rc}。")
        running_hint()
        return rc

    if not BIN_EXE.is_file():
        print(f"[失败] 编译返回成功，但未找到：{BIN_EXE}")
        return 1

    DIST_DIR.mkdir(parents=True, exist_ok=True)
    shutil.copy2(BIN_EXE, DIST_EXE)

    digest = sha256(DIST_EXE)
    size = DIST_EXE.stat().st_size
    with SHA_FILE.open("w", encoding="ascii", newline="\n") as f:
        f.write(f"{digest}  LanStream.exe\n")

    elapsed = time.perf_counter() - started
    print(f"[完成] {DIST_EXE}")
    print(f"       大小：{size:,} 字节")
    print(f"       SHA256：{digest}")
    print(f"       摘要：{SHA_FILE}")
    print(f"       耗时：{elapsed:.1f} 秒")
    return 0


if __name__ == "__main__":
    code = main()
    if "--no-pause" not in sys.argv:
        if len(sys.argv) == 1 or "--pause" in sys.argv:
            try:
                input("按回车退出...")
            except EOFError:
                pass
    sys.exit(code)
