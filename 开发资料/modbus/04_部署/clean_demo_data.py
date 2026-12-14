#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""清掉屏侧运行时数据（审计库 / 导出文件 / 测温历史库）。

用途只有一个：**交付或演示前把测试痕迹擦干净**。
平时不需要跑它 —— 审计库有 730 天 + 200 MB 双闸自己管，历史库也有轮转。

清什么：
    <app>/data/audit/audit.db          屏侧操作审计库（SQLite）
    <app>/data/audit/audit.db.corrupt_* 损坏留证副本
    <app>/data/audit/export/*.csv      导出的审计表
    <app>/data/export/*                导出的报表 / 温度历史 CSV
    ~/.local/share/DD-CJ Terminal/*    测温历史库（历史版本落在 QStandardPaths，
                                       不在 data/ 下，所以单列一项）

不清什么：
    - 程序本体、QML、配置

用法：
    python3 clean_demo_data.py                 # 自动找 build-qt5 / /root/qt-app
    python3 clean_demo_data.py --app /root/qt-app
    python3 clean_demo_data.py --dry-run       # 只列，不删
    python3 clean_demo_data.py --yes           # 免确认
    python3 clean_demo_data.py --keep-history  # 测温历史库保留
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def guess_app():
    """按可能性从高到低找"程序目录"（data/ 的父目录）。"""
    cands = [
        "/root/qt-app",                                   # 板上
        os.path.normpath(os.path.join(HERE, "..", "..", "..", "qt-app", "build-qt5")),
        os.path.normpath(os.path.join(HERE, "..", "..", "..", "qt-app")),
    ]
    for c in cands:
        if os.path.isdir(os.path.join(c, "data")):
            return c
    return cands[0]


def human(n):
    if n < 1024:
        return "%d B" % n
    if n < 1024 * 1024:
        return "%.1f KB" % (n / 1024.0)
    return "%.1f MB" % (n / 1048576.0)


def collect(app_dir, keep_history):
    """返回 [(路径, 所属根)] —— 只动这两处运行时数据目录。"""
    roots = [os.path.join(app_dir, "data")]
    appdata = os.path.join(os.path.expanduser("~"), ".local", "share", "DD-CJ Terminal")
    if not keep_history:
        roots.append(appdata)
    targets = []
    for root_dir in roots:
        if not os.path.isdir(root_dir):
            continue
        for root, dirs, files in os.walk(root_dir):
            for name in files:
                targets.append((os.path.join(root, name), root_dir))
    return targets


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", default=None, help="程序目录（data/ 的父目录）")
    ap.add_argument("--keep-history", action="store_true", help="保留测温历史库")
    ap.add_argument("--dry-run", action="store_true", help="只列出，不删除")
    ap.add_argument("--yes", "-y", action="store_true", help="免交互确认")
    a = ap.parse_args()

    app_dir = a.app or guess_app()
    print("[目标] %s" % app_dir)
    if not os.path.isdir(app_dir):
        print("[ERR] 目录不存在")
        return 1
    print("[注意] 程序必须已停止，否则 SQLite 会边删边写回")
    print()

    targets = collect(app_dir, a.keep_history)
    if not targets:
        print("没有需要清理的文件（data/ 不存在或已空）。")
        return 0

    total = 0
    roots_seen = []
    for p, root_dir in targets:
        try:
            sz = os.path.getsize(p)
        except OSError:
            sz = 0
        total += sz
        if root_dir not in roots_seen:
            roots_seen.append(root_dir)
        print("  %-9s %s" % (human(sz), p))

    print()
    print("共 %d 个文件，%s" % (len(targets), human(total)))
    if a.dry_run:
        print("[dry-run] 未删除任何文件。")
        return 0
    if not a.yes:
        try:
            ans = input("确认删除？输入 yes 继续: ").strip().lower()
        except EOFError:
            ans = ""
        if ans != "yes":
            print("已取消。")
            return 2

    n_ok = 0
    for p, _ in targets:
        try:
            os.remove(p)
            n_ok += 1
        except OSError as e:
            print("  [FAIL] %s (%s)" % (p, e))

    # 把删空的子目录收掉（data/audit/export 这类），根目录本身保留
    for root_dir in roots_seen:
        for root, dirs, files in os.walk(root_dir, topdown=False):
            if root == root_dir:
                continue
            try:
                if not os.listdir(root):
                    os.rmdir(root)
            except OSError:
                pass

    freed = total
    print()
    print("[完成] 删除 %d/%d 个文件，释放约 %s" % (n_ok, len(targets), human(freed)))
    print("       下次启动程序会自己重建 data/ 与空库，界面显示 0 条是正常的。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
