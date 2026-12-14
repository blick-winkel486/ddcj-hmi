#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
屏侧长时间稳定性压测采样器（零依赖，只读）

为什么要有它
------------
之前所有结论都是"点一下、看一眼"：点导出成功、点录像出 mp4、跑 32 秒看拒帧次数。
但没有一条是"连续跑 N 小时没崩、没涨、没漏"。设备到现场是 7×24 挂在柜子里的，
内存泄漏 / 句柄泄漏 / 日志膨胀 / 数据库无限增长 这几类问题只会在时间尺度上暴露，
点测永远看不见 —— 而且它们不会报错，只会让设备在某个夜里悄悄卡死。

采什么（都是 /proc 与文件系统的只读量，不触碰被测进程）
------------------------------------------------------
进程：RSS、句柄数、线程数、CPU 累计 tick、PID（变了就是重启过）
存储：根分区可用、录制目录文件数与体积、audit.db 体积与行数、历史库体积
链路：run.log 增量解析出的 链路建立/断开/判连/异常码/拒帧 次数
存活：进程还在不在、VNC 端口是否可连

两个实现要点
------------
① 日志计数**记住 offset 只读新增**，不重复 grep 整个文件。24 小时后 run.log
   可能几 MB，每次全量 grep 会让采样器自己变成性能问题，也会把 eMMC 读热。
② 只读到最后一个换行为止，半行留到下次 —— 否则 offset 前进就漏字。

用法
----
  python3 stress_monitor.py                          # 每 30s 一次，跑到 Ctrl+C
  python3 stress_monitor.py --hours 24 --interval 60 # 跑 24 小时
  python3 stress_monitor.py --report /root/stress.csv  # 从 CSV 出结论（不改采集）

CSV 每行一次采样，`--report` 会把首末对比、增长速率、重启次数算出来。
"""

import argparse
import csv
import os
import socket
import sqlite3
import sys
import time

# ---------------------------------------------------------------- 进程采集

def find_pid(prefer="ddcj_terminal"):
    """按 comm 找进程；多个同名时取 RSS 最大的那个（.bak 不会被运行，但手工起过
    的残留实例会，取最大的能对应到真正的界面进程）。"""
    best, best_rss = 0, -1
    for d in os.listdir("/proc"):
        if not d.isdigit():
            continue
        try:
            with open("/proc/%s/comm" % d) as f:
                if f.read().strip() != prefer:
                    continue
            with open("/proc/%s/status" % d) as f:
                rss = 0
                for line in f:
                    if line.startswith("VmRSS:"):
                        rss = int(line.split()[1])
                        break
            if rss > best_rss:
                best, best_rss = int(d), rss
        except (IOError, OSError, ValueError):
            continue
    return best


def read_proc(pid):
    """返回 dict；进程不在了返回 None。"""
    try:
        st = {}
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    st["rss_kb"] = int(line.split()[1])
                elif line.startswith("Threads:"):
                    st["threads"] = int(line.split()[1])
                elif line.startswith("VmData:"):
                    # VmData = 堆 + 匿名 mmap（不含文件映射）。真正的"堆"只有 brk，
                    # 而 Qt 的容器、QString 全走 malloc 的小块，大多落在 mmap 的 arena 里，
                    # 所以 VmData 比 VmRSS 更接近"我们自己申请的内存"。
                    st["vmdata_kb"] = int(line.split()[1])
        with open("/proc/%d/stat" % pid) as f:
            parts = f.read().rsplit(") ", 1)[1].split()
        # utime=11 stime=12（以 ) 之后第一个字段为 index 0）
        st["cpu_ticks"] = int(parts[11]) + int(parts[12])
        st["fds"] = len(os.listdir("/proc/%d/fd" % pid))
        # 内存构成：只看 RSS 总数分不清"泄漏"和"碎片/缓存"。
        #   Anonymous    → 匿名页（堆/栈/malloc arena），涨这里基本就是泄漏或碎片
        #   Private_Dirty→ 同上，但只算已改写的私有页（更贴近"实际占用物理内存"）
        #   Pss          → 按共享比例折算，跨进程共享的库不算进来
        #   RssFile      → 文件映射（.so / 字体 / QML 资源），涨这里是加载了新东西，不是漏
        st.update({"anon_kb": -1, "privdirty_kb": -1, "pss_kb": -1, "rssfile_kb": -1})
        try:
            with open("/proc/%d/smaps_rollup" % pid) as f:
                for line in f:
                    if line.startswith("Anonymous:"):
                        st["anon_kb"] = int(line.split()[1])
                    elif line.startswith("Private_Dirty:"):
                        st["privdirty_kb"] = int(line.split()[1])
                    elif line.startswith("Pss:"):
                        st["pss_kb"] = int(line.split()[1])
                    elif line.startswith("RssFile:"):
                        st["rssfile_kb"] = int(line.split()[1])
        except (IOError, OSError):
            pass
        # 进程启动时刻（开机后的 jiffies/100），用来算真实运行时长
        with open("/proc/uptime") as f:
            up = float(f.read().split()[0])
        st["uptime_s"] = int(up)          # 先用系统 uptime，下面覆盖为进程龄
        with open("/proc/%d/stat" % pid) as f:
            starttime = int(f.read().rsplit(") ", 1)[1].split()[19])
        st["proc_age_s"] = int(up - starttime / 100.0)
        return st
    except (IOError, OSError, ValueError, IndexError):
        return None


# ---------------------------------------------------------------- 文件系统采集

def dir_size(path):
    """返回 (文件数, 字节数)。只统计普通文件，不进符号链接。"""
    n = total = 0
    try:
        for root, _dirs, files in os.walk(path):
            for fn in files:
                p = os.path.join(root, fn)
                try:
                    if os.path.islink(p):
                        continue
                    total += os.path.getsize(p)
                    n += 1
                except OSError:
                    pass
    except OSError:
        pass
    return n, total


def db_rows(path):
    """只读查行数。用 URI + mode=ro，绝不写；失败返回 -1（不是 0，要区分"空库"和"查不了"）。"""
    if not os.path.exists(path):
        return -1, -1
    try:
        con = sqlite3.connect("file:%s?mode=ro" % path, uri=True, timeout=2.0)
        try:
            rows = 0
            for (t,) in con.execute("SELECT name FROM sqlite_master WHERE type='table'"):
                try:
                    rows += con.execute("SELECT COUNT(*) FROM \"%s\"" % t).fetchone()[0]
                except sqlite3.Error:
                    pass
            return rows, 0
        finally:
            con.close()
    except sqlite3.Error as e:
        return -1, str(e)[:40]


def disk_avail_mb(path):
    try:
        s = os.statvfs(path)
        return s.f_bavail * s.f_frsize // (1024 * 1024)
    except OSError:
        return -1


def vnc_alive(host="127.0.0.1", port=5900, timeout=1.0):
    """界面还在不在渲染。进程活着 ≠ 界面没卡死，VNC 端口能握手才算真活着。"""
    try:
        s = socket.create_connection((host, port), timeout)
        try:
            banner = s.recv(12)
        finally:
            s.close()
        return 1 if banner.startswith(b"RFB") else 0
    except (socket.error, OSError):
        return 0


# ---------------------------------------------------------------- 日志增量计数

KEYS = [
    ("link_up",   "链路已建立"),
    ("link_down", "链路断开"),
    ("comm_lost", "判连，界面置灰"),
    ("no_resp",   "无响应:"),
    ("exc",       "从站异常码"),
    ("reject",    "丢弃不匹配响应"),
    ("crc_err",   "CRC 不匹配"),
]


class LogCounter(object):
    def __init__(self, path, from_start=False):
        self.path = path
        self.off = 0
        self.n = dict((k, 0) for k, _ in KEYS)
        self.lost_lines = 0
        if os.path.exists(path) and not from_start:
            self.off = os.path.getsize(path)
        self.poll()          # 先吃一遍（from_start 时把历史算进去）

    def poll(self):
        try:
            size = os.path.getsize(self.path)
        except OSError:
            return
        if size < self.off:      # 被截断/轮转过
            self.off = 0
        if size <= self.off:
            return
        try:
            with open(self.path, "rb") as f:
                f.seek(self.off)
                chunk = f.read(size - self.off)
        except OSError:
            return
        cut = chunk.rfind(b"\n")
        if cut < 0:
            # 只写了半行：不前进 offset，否则这半行永久丢掉
            return
        chunk = chunk[:cut + 1]
        self.off += len(chunk)
        text = chunk.decode("utf-8", "replace")
        for k, kw in KEYS:
            self.n[k] += text.count(kw)

    def as_dict(self):
        return dict(self.n)


# ---------------------------------------------------------------- 采样主循环

FIELDS = [
    "ts", "wall", "proc_age_s", "pid", "rss_kb", "fds", "threads", "cpu_ticks",
    "vmdata_kb", "anon_kb", "privdirty_kb", "pss_kb", "rssfile_kb",
    "vnc", "record_files", "record_kb", "audit_kb", "audit_rows", "audit_err",
    "hist_kb", "export_files", "root_avail_mb", "log_kb",
    "link_up", "link_down", "comm_lost", "no_resp", "exc", "reject", "crc_err",
]


def sample(args, pid_cache, lc):
    st = read_proc(pid_cache["pid"]) if pid_cache["pid"] else None
    if st is None:
        # 进程换了（重启）或没了 —— 重新找，并把 PID 变化记下来
        newpid = find_pid()
        if newpid and newpid != pid_cache["pid"]:
            pid_cache["restarts"].append((time.time(), pid_cache["pid"], newpid))
        pid_cache["pid"] = newpid
        st = read_proc(newpid) if newpid else None
    if st is None:
        st = {"rss_kb": -1, "fds": -1, "threads": -1, "cpu_ticks": -1, "proc_age_s": -1,
              "vmdata_kb": -1, "anon_kb": -1, "privdirty_kb": -1, "pss_kb": -1, "rssfile_kb": -1}

    rec_n, rec_b = dir_size(os.path.join(args.app, "data", "record"))
    exp_n, _ = dir_size(os.path.join(args.app, "data", "export"))
    audit_db = os.path.join(args.app, "data", "audit", "audit.db")
    audit_kb = os.path.getsize(audit_db) // 1024 if os.path.exists(audit_db) else -1

    # 行数每 10 分钟才查一次：只读打开也会拿共享锁，没必要每次采样都打扰主程序
    pid_cache["tick"] += 1
    if pid_cache["tick"] % 20 == 1 or "audit_rows" not in pid_cache:
        rows, err = db_rows(audit_db)
        pid_cache["audit_rows"] = rows
        pid_cache["audit_err"] = err
    hist_db = os.path.expanduser("~/.local/share/DD-CJ Terminal/ddcj_history.db")
    hist_kb = os.path.getsize(hist_db) // 1024 if os.path.exists(hist_db) else -1

    lc.poll()
    cnt = lc.as_dict()

    row = {
        "ts": int(time.time()),
        "wall": time.strftime("%Y-%m-%d %H:%M:%S"),
        "proc_age_s": st["proc_age_s"],
        "pid": pid_cache["pid"],
        "rss_kb": st["rss_kb"],
        "fds": st["fds"],
        "threads": st["threads"],
        "cpu_ticks": st["cpu_ticks"],
        "vmdata_kb": st.get("vmdata_kb", -1),
        "anon_kb": st.get("anon_kb", -1),
        "privdirty_kb": st.get("privdirty_kb", -1),
        "pss_kb": st.get("pss_kb", -1),
        "rssfile_kb": st.get("rssfile_kb", -1),
        "vnc": 0 if args.no_vnc else vnc_alive(port=args.vnc_port),
        "record_files": rec_n,
        "record_kb": rec_b // 1024,
        "audit_kb": audit_kb,
        "audit_rows": pid_cache.get("audit_rows", -1),
        "audit_err": pid_cache.get("audit_err", ""),
        "hist_kb": hist_kb,
        "export_files": exp_n,
        "root_avail_mb": disk_avail_mb(args.app),
        "log_kb": os.path.getsize(args.log) // 1024 if os.path.exists(args.log) else -1,
    }
    row.update(cnt)
    return row


def run(args):
    lc = LogCounter(args.log, from_start=args.from_start)
    pid_cache = {"pid": find_pid(), "restarts": [], "tick": 0}
    if not pid_cache["pid"]:
        print("[压测] 找不到 %s 进程，是不是服务没起？" % args.proc_name, file=sys.stderr)
        return 2
    print("[压测] 目标 pid=%d，每 %ds 采样一次，写 %s" % (pid_cache["pid"], args.interval, args.out))
    print("[压测] 日志基线 offset=%d（之前的日志不计入）" % lc.off)

    deadline = time.time() + args.hours * 3600 if args.hours > 0 else 0
    newfile = not os.path.exists(args.out) or os.path.getsize(args.out) == 0
    f = open(args.out, "a", newline="")
    w = csv.DictWriter(f, fieldnames=FIELDS, extrasaction="ignore")
    if newfile:
        w.writeheader()
        f.flush()

    n = 0
    try:
        while True:
            row = sample(args, pid_cache, lc)
            w.writerow(row)
            f.flush()                       # 每行都落盘：压测中途掉电也不丢已采数据
            n += 1
            if n % 10 == 1:                 # 每 10 次打一行人看的
                print("[%s] age=%ds rss=%dKB fd=%d thr=%d vnc=%d rec=%d个/%dKB "
                      "audit=%dKB/%d行 free=%dMB log=%dKB | up=%d down=%d lost=%d "
                      "noresp=%d exc=%d rej=%d" % (
                          row["wall"], row["proc_age_s"], row["rss_kb"], row["fds"],
                          row["threads"], row["vnc"], row["record_files"],
                          row["record_kb"], row["audit_kb"], row["audit_rows"],
                          row["root_avail_mb"], row["log_kb"], row["link_up"],
                          row["link_down"], row["comm_lost"], row["no_resp"],
                          row["exc"], row["reject"]))
                sys.stdout.flush()
            if deadline and time.time() >= deadline:
                print("[压测] 到点（%g 小时），结束。" % args.hours)
                break
            time.sleep(args.interval)
    except KeyboardInterrupt:
        print("\n[压测] Ctrl+C，结束。")
    finally:
        f.close()
    if pid_cache["restarts"]:
        print("[压测] ！期间重启过 %d 次：" % len(pid_cache["restarts"]))
        for ts, a, b in pid_cache["restarts"]:
            print("        %s  pid %s → %s" % (time.strftime("%H:%M:%S", time.localtime(ts)), a, b))
    else:
        print("[压测] 期间无重启。")
    return 0


# ---------------------------------------------------------------- 出报告

def report(path):
    rows = list(csv.DictReader(open(path, encoding="utf-8")))
    if len(rows) < 2:
        print("样本不足（%d 行），再多跑一会儿。" % len(rows))
        return 1

    def f(r, k):
        try:
            return float(r.get(k) or 0)
        except ValueError:
            return 0.0

    a, b = rows[0], rows[-1]
    span = (f(b, "ts") - f(a, "ts")) / 3600.0
    print("=" * 66)
    print("压测报告  %s → %s   跨度 %.1f 小时   样本 %d" % (a["wall"], b["wall"], span, len(rows)))
    print("=" * 66)
    print("进程龄    %ds → %ds" % (f(a, "proc_age_s"), f(b, "proc_age_s")))
    print("")

    print("【资源】")
    drss = f(b, "rss_kb") - f(a, "rss_kb")
    print("  RSS      %8d KB → %8d KB   %+8d KB (%.2f MB)" % (
        f(a, "rss_kb"), f(b, "rss_kb"), drss, drss / 1024.0))
    if span > 0:
        print("           速率 %+.1f KB/小时%s" % (
            drss / span, "   ← 正数就是泄漏，24h 会 %+.1f MB" % (drss / span * 24 / 1024) if drss > 0 else ""))
    d = f(b, "fds") - f(a, "fds")
    print("  句柄数   %8d → %8d   %+8d%s" % (
        f(a, "fds"), f(b, "fds"), d, "   ← 涨就是漏 fd" if d > 0 else ""))
    d = f(b, "threads") - f(a, "threads")
    print("  线程数   %8d → %8d   %+8d%s" % (
        f(a, "threads"), f(b, "threads"), d, "   ← 涨就是线程没回收" if d != 0 else ""))
    print("")

    # ---------------- 内存构成 + 斜率是否收敛 ----------------
    # 只看 RSS 总数没法定性：malloc 碎片、QML 图片缓存、加载了新库，三种都表现为"RSS 涨"。
    # 分开看才知道该不该修。
    if "anon_kb" in rows[0] and f(b, "anon_kb") > 0:
        print("【内存构成】")
        for key, name, hint in (
                ("anon_kb",      "匿名页",   "堆/栈/malloc arena —— 涨这里才是真泄漏或碎片"),
                ("privdirty_kb", "私有脏页", "已改写的私有内存，最贴近实际占用"),
                ("pss_kb",       "PSS",     "按共享比例折算，已扣掉共用库"),
                ("vmdata_kb",    "VmData",  "堆 + 匿名 mmap（另一口径）"),
                ("rssfile_kb",   "文件映射", "so/字体/QML 资源 —— 涨这里是加载了新东西，不是漏")):
            va, vb = f(a, key), f(b, key)
            if va <= 0 and vb <= 0:
                continue
            d = vb - va
            rate = ("%+8.1f MB/24h" % (d / span * 24 / 1024)) if span > 0 else ""
            print("  %-8s %8d → %8d KB %+7d KB %11s  %s" % (name, va, vb, d, rate, hint))
        if f(a, "rss_kb") > 0 and f(b, "rss_kb") > 0:
            print("  匿名页占比  首 %.1f%% → 末 %.1f%%%s" % (
                f(a, "anon_kb") / f(a, "rss_kb") * 100,
                f(b, "anon_kb") / f(b, "rss_kb") * 100,
                "   ← 占比在涨：增长来自我们自己分配的内存" if
                f(b, "anon_kb") / f(b, "rss_kb") > f(a, "anon_kb") / f(a, "rss_kb") + 0.02 else ""))
        print("")

        # 前后两半各算一次速率。后半明显小于前半 → 在收敛（缓存/预热）；
        # 两段接近 → 线性增长，是真泄漏；后半更大 → 有东西越跑越糟。
        half = len(rows) // 2
        print("【斜率是否收敛】（后半段速率明显小于前半段 = 预热；两段接近 = 泄漏）")
        for key, name in (("anon_kb", "匿名页"), ("rss_kb", "RSS"), ("privdirty_kb", "私有脏页")):
            seg = []
            for chunk in (rows[:half + 1], rows[half:]):
                if len(chunk) < 2:
                    seg.append(None)
                    continue
                dt = (f(chunk[-1], "ts") - f(chunk[0], "ts")) / 3600.0
                dv = f(chunk[-1], key) - f(chunk[0], key)
                seg.append(dv / dt if dt > 0 else None)
            if seg[0] is None or seg[1] is None:
                continue
            if seg[0] > 60 and abs(seg[1]) < seg[0] * 0.5:
                verdict = "← 在收敛（像缓存预热，不是泄漏）"
            elif seg[1] > seg[0] * 1.2:
                verdict = "← 越跑越快，要查"
            elif seg[1] > 60:
                verdict = "← 前后接近：线性增长，按泄漏处理"
            else:
                verdict = "← 基本平（噪声量级）"
            print("  %-8s 前半 %+8.0f KB/h   后半 %+8.0f KB/h   %s" % (
                name, seg[0], seg[1], verdict))
        print("")

    print("【存储】")
    print("  根分区可用 %6d MB → %6d MB  (最低 %d MB)" % (
        f(a, "root_avail_mb"), f(b, "root_avail_mb"),
        min(f(r, "root_avail_mb") for r in rows)))
    print("  录制       %3d 个/%6d KB → %3d 个/%6d KB" % (
        f(a, "record_files"), f(a, "record_kb"), f(b, "record_files"), f(b, "record_kb")))
    print("  audit.db   %6d KB/%5d 行 → %6d KB/%5d 行" % (
        f(a, "audit_kb"), f(a, "audit_rows"), f(b, "audit_kb"), f(b, "audit_rows")))
    print("  历史库     %6d KB → %6d KB" % (f(a, "hist_kb"), f(b, "hist_kb")))
    print("  run.log    %6d KB → %6d KB" % (f(a, "log_kb"), f(b, "log_kb")))
    if span > 0 and f(b, "log_kb") > f(a, "log_kb"):
        print("           日志速率 %.2f MB/天%s" % (
            (f(b, "log_kb") - f(a, "log_kb")) / span * 24 / 1024,
            "   ← 无界增长，长期会占满 eMMC" if (f(b, "log_kb") - f(a, "log_kb")) / span * 24 / 1024 > 50 else ""))
    print("")

    print("【链路】")
    for k, label in (("link_up", "链路建立"), ("link_down", "链路断开"),
                     ("comm_lost", "判连(置灰)"), ("no_resp", "无响应"),
                     ("exc", "从站异常码"), ("reject", "拒帧"), ("crc_err", "CRC 错")):
        print("  %-10s %6d" % (label, f(b, k)))
    print("")

    print("【存活】")
    pids = sorted(set(int(f(r, "pid")) for r in rows if f(r, "pid") > 0))
    vnc = sum(1 for r in rows if f(r, "vnc") == 1)
    print("  pid 出现过 %d 个：%s%s" % (
        len(pids), ",".join(str(p) for p in pids),
        "   ← 换过 pid，中途重启了！" if len(pids) > 1 else ""))
    print("  VNC 可连 %d/%d 次%s" % (
        vnc, len(rows), "   ← 有连不上的时候，界面卡过" if vnc < len(rows) else ""))
    print("=" * 66)
    return 0


def main():
    ap = argparse.ArgumentParser(description="屏侧长时间稳定性压测采样器")
    ap.add_argument("--app", default="/root/qt-app", help="程序目录")
    ap.add_argument("--log", default="/root/qt-app/run.log", help="程序日志")
    ap.add_argument("--out", default="/root/stress.csv", help="CSV 输出")
    ap.add_argument("--interval", type=int, default=30, help="采样间隔秒")
    ap.add_argument("--hours", type=float, default=0, help="跑多少小时，0=不限")
    ap.add_argument("--proc-name", default="ddcj_terminal", help="进程 comm 名")
    ap.add_argument("--vnc-port", type=int, default=5900)
    ap.add_argument("--no-vnc", action="store_true", help="不探 VNC（端口没开时省得每轮超时）")
    ap.add_argument("--from-start", action="store_true", help="日志从头统计（默认只统计启动后的新增）")
    ap.add_argument("--report", metavar="CSV", help="只出报告，不采集")
    args = ap.parse_args()
    if args.report:
        return report(args.report)
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
