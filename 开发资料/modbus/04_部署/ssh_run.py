# -*- coding: utf-8 -*-
"""板子通用执行器：ssh_run.py "<命令>"  —— 只跑一条命令并回显 stdout/stderr。

用途：不落盘地快速查板子状态（日志、进程、文件、寄存器）。
复杂流程请写独立脚本，不要往这里堆逻辑。
"""
import sys, paramiko

HOST, USER, PWD = "192.168.137.209", "root", "123456"


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "echo hello"
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    c.connect(HOST, username=USER, password=PWD, timeout=8,
              banner_timeout=15, auth_timeout=15)
    _, o, e = c.exec_command(cmd, timeout=60)
    out = o.read().decode("utf-8", "replace")
    err = e.read().decode("utf-8", "replace")
    rc = o.channel.recv_exit_status()
    if out.strip():
        print(out.rstrip())
    if err.strip():
        print("[stderr]", err.rstrip())
    c.close()
    sys.exit(rc)


if __name__ == "__main__":
    main()
