# -*- coding: utf-8 -*-
"""清掉 _seed_audit.py 灌进去的压测记录，只留真实操作。联调环境用。"""
import sqlite3

p = "/root/qt-app/data/audit/audit.db"
c = sqlite3.connect(p)
before = c.execute("select count(*) from op_log").fetchone()[0]
n = c.execute("delete from op_log where src='load' or action='历史遗留操作'").rowcount
c.commit()
c.execute("VACUUM")
after = c.execute("select count(*) from op_log").fetchone()[0]
oldest, newest = c.execute("select min(ts), max(ts) from op_log").fetchone()
c.close()
print("清理压测记录：%d 条 → 删 %d 条 → 剩 %d 条（%s ~ %s）"
      % (before, n, after, oldest, newest))
