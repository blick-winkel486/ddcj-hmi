# -*- coding: utf-8 -*-
"""往审计库里灌测试数据：20 条 900 天前的 + 300 条昨天的，用来验证保留策略。
只在模拟/联调环境用，真机别跑。"""
import os
import sqlite3
import time

p = "/root/qt-app/data/audit/audit.db"


def main():
    c = sqlite3.connect(p)
    now = int(time.time())

    # ① 900 天前（早就超过 730 天保留期）→ 时间闸应该把它们全删掉
    old = [(now - 900 * 86400 + i * 60,
            "2024-05-%02d 03:00:00" % (i % 28 + 1),
            "控制", "历史遗留操作", "0x05 coil=14", "1", "ok",
            "", "face", "", "modbus") for i in range(20)]

    # ② 昨天 300 条（在保留期内，但足够把库撑到超过体积上限）
    load = [(now - 86400 + i * 120,
             "2026-10-26 %02d:%02d:00" % ((i // 60) % 24, (i * 2) % 60),
             "参数", "压测记录", "0x06 reg=0x0002", str(500 + i), "ok",
             "", "", "", "load") for i in range(300)]

    c.executemany(
        "INSERT INTO op_log(epoch,ts,category,action,target,val,result,reason,auth,user,src)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?)", old + load)
    c.commit()

    n = c.execute("select count(*) from op_log").fetchone()[0]
    cutoff = now - 730 * 86400
    o = c.execute("select count(*) from op_log where epoch < ?", (cutoff,)).fetchone()[0]
    l = c.execute("select count(*) from op_log where src='load'").fetchone()[0]
    c.close()
    print("插入后：共 %d 条（超 730 天 %d 条 / 压测 %d 条），文件 %d B"
          % (n, o, l, os.path.getsize(p)))


main()
