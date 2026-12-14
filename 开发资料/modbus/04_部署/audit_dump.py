# -*- coding: utf-8 -*-
"""把板上的操作审计库拉回本地查看 / 导出。

用法:
    python audit_dump.py                 # 最近 30 条
    python audit_dump.py 200             # 最近 200 条
    python audit_dump.py --csv           # 导出 CSV 到当前目录并打开提示
    python audit_dump.py --stats         # 只看统计（各类结果条数）
"""
import os
import sqlite3
import sys
import tempfile

import paramiko

HOST, USER, PWD = "192.168.137.209", "root", "123456"
REMOTE = "/root/qt-app/data/audit/audit.db"
LOCAL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "_audit_pulled.db")


def pull():
    cli = paramiko.SSHClient()
    cli.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    cli.connect(HOST, username=USER, password=PWD, timeout=10)
    sftp = cli.open_sftp()
    sftp.get(REMOTE, LOCAL)
    size = sftp.stat(REMOTE).st_size
    sftp.close()
    cli.close()
    return size


def main():
    args = sys.argv[1:]
    limit, want_csv, want_stats = 30, False, False
    for a in args:
        if a == "--csv":
            want_csv = True
        elif a in ("--stats", "-s"):
            want_stats = True
        elif a.isdigit():
            limit = int(a)

    size = pull()
    print("已从板子拉取 %s (%d B)\n" % (REMOTE, size))

    db = sqlite3.connect(LOCAL)
    db.row_factory = sqlite3.Row

    total = db.execute("SELECT COUNT(*) FROM op_log").fetchone()[0]
    print("库内共 %d 条记录\n" % total)

    if want_stats:
        print("按结果统计:")
        for r in db.execute("SELECT result, COUNT(*) n FROM op_log GROUP BY result ORDER BY n DESC"):
            print("  %-10s %d" % (r["result"], r["n"]))
        print("\n按类别统计:")
        for r in db.execute("SELECT category, COUNT(*) n FROM op_log GROUP BY category ORDER BY n DESC"):
            print("  %-10s %d" % (r["category"], r["n"]))
        db.close()
        return

    rows = db.execute(
        "SELECT ts,category,action,target,val,result,reason,auth,src "
        "FROM op_log ORDER BY id DESC LIMIT ?", (limit,)).fetchall()

    if want_csv:
        out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "操作审计_导出.csv")
        with open(out, "w", encoding="utf-8-sig", newline="") as f:
            f.write("时间,类别,操作,目标,值,结果,原因,认证,来源\n")
            for r in rows:
                vals = [str(r[k] if r[k] is not None else "") for k in
                        ("ts", "category", "action", "target", "val",
                         "result", "reason", "auth", "src")]
                f.write(",".join('"%s"' % v.replace('"', '""') for v in vals) + "\n")
        print("已导出 %d 条 -> %s" % (len(rows), out))
        db.close()
        return

    print("%-19s %-6s %-16s %-16s %-5s %-9s %s" %
          ("时间", "类别", "操作", "目标", "值", "结果", "原因"))
    print("-" * 118)
    for r in rows:
        print("%-19s %-6s %-16s %-16s %-5s %-9s %s" % (
            r["ts"], r["category"], r["action"], r["target"] or "-",
            r["val"] or "-", r["result"], r["reason"] or ""))
    db.close()


if __name__ == "__main__":
    main()
