# -*- coding: utf-8 -*-
"""在开发板上跑一段本地 .py 脚本（base64 传输，彻底绕开引号/中文转义）。

用法：
    python ssh_py.py 本地脚本.py [--no-sudo]

为什么不用 `ssh_run.py "python3 - << EOF"`：
    本地 bash 会先解析引号里的括号与换行，稍复杂一点的脚本必炸
    （实测 `syntax error near unexpected token '('`）。base64 之后命令行里
    只剩字母数字，任何 shell 都不会再动它。
"""
import base64
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deploy_qt_app import connect          # 复用同一套连接参数


def main():
    if len(sys.argv) < 2:
        print("用法: python ssh_py.py <本地脚本.py>")
        return 2
    with open(sys.argv[1], "rb") as f:
        payload = base64.b64encode(f.read()).decode("ascii")
    # 单行命令，无引号嵌套；-u 保证输出实时回来
    cmd = ("python3 -u -c \"import base64;exec(compile("
           "base64.b64decode('%s'),'<remote>','exec'))\"" % payload)
    cli = connect()
    _, out, err = cli.exec_command(cmd, timeout=300)
    o = out.read().decode("utf-8", "replace")
    e = err.read().decode("utf-8", "replace")
    rc = out.channel.recv_exit_status()
    if o:
        print(o, end="")
    if e.strip():
        print("[stderr]", e, end="")
    print("[rc] =", rc)
    cli.close()
    return 0 if rc == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
