# -*- coding: utf-8 -*-
"""把 qt-app 源码推到开发板并编译，可选重启 HMI。

★ 踩坑（2026-10-27）：早先这里写死了一张 FILES 清单，只列了 main.qml，
  漏掉 pages/*.qml —— 于是改了页面也"怎么改都没变化"，误判成"按钮点不动"。
  现在改成整树同步：src/ 下所有 .cpp/.h/.qml 全量上传，qml.qrc 一起传。
"""
import paramiko, sys, os, time

HOST, USER, PWD = "192.168.137.209", "root", "123456"
LOCAL = r"D:\it\实习\电卫士\qt-app"
SUFFIX = (".qml", ".cpp", ".h", ".qrc")
EXTRA = ["qt-app.pro", "qml.qrc"]   # 根目录下的工程文件单独列出（不在 src/ 里）


def collect():
    """→ [(本地绝对路径, 板子绝对路径)]，整树同步，别再漏文件。"""
    out = []
    for rel in EXTRA:
        out.append((os.path.join(LOCAL, rel), "/root/qt-app/" + rel))
    for base, _dirs, files in os.walk(os.path.join(LOCAL, "src")):
        for f in files:
            if not f.endswith(SUFFIX):
                continue
            full = os.path.join(base, f)
            rel = os.path.relpath(full, LOCAL).replace(os.sep, "/")
            out.append((full, "/root/qt-app/" + rel))
    return out


def connect():
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    for i in range(4):
        try:
            c.connect(HOST, username=USER, password=PWD, timeout=8,
                      banner_timeout=15, auth_timeout=15)
            return c
        except Exception as e:
            if i == 3:
                raise
            time.sleep(2)


def run(cli, cmd, timeout=600, show=True):
    _, o, e = cli.exec_command(cmd, timeout=timeout)
    out = o.read().decode("utf-8", "replace")
    err = e.read().decode("utf-8", "replace")
    rc = o.channel.recv_exit_status()
    if show:
        if out.strip():
            print(out.rstrip())
        if err.strip():
            print("[stderr]", err.rstrip()[:2000])
    return rc, out, err


def main():
    do_build = "--build" in sys.argv
    do_restart = "--restart" in sys.argv

    cli = connect()
    sftp = cli.open_sftp()
    print("== 上传（整树同步）==")
    items = collect()
    for src, dst in items:
        try:
            sftp.stat(os.path.dirname(dst))
        except IOError:
            run(cli, "mkdir -p " + os.path.dirname(dst), show=False)
        sftp.put(src, dst)
        print("  %-46s -> %s  (%d B)" % (os.path.relpath(src, LOCAL), dst,
                                         os.path.getsize(src)))
    print("  共 %d 个文件" % len(items))
    sftp.close()

    if do_build:
        print("\n== 备份旧二进制 ==")
        run(cli, "cp -f /root/qt-app/ddcj_terminal /root/qt-app/ddcj_terminal.bak 2>/dev/null; ls -l /root/qt-app/ddcj_terminal.bak 2>/dev/null || echo '(无旧二进制)'")

        print("\n== qmake ==")
        rc, out, err = run(cli, "cd /root/qt-app && qmake qt-app.pro 2>&1 | tail -20")
        if rc != 0:
            print("qmake 失败 rc=", rc)

        print("\n== make -j4（首次会久一点）==")
        rc, out, err = run(cli, "cd /root/qt-app && make -j4 2>&1 | tail -60")
        print("\n[make rc] =", rc)
        if rc == 0:
            run(cli, "ls -l /root/qt-app/ddcj_terminal")
    if do_restart:
        print("\n== 重启 ddcj-hmi ==")
        run(cli, "systemctl restart ddcj-hmi && sleep 3 && systemctl is-active ddcj-hmi")
        run(cli, "journalctl -u ddcj-hmi -n 15 --no-pager 2>/dev/null | tail -15")
    cli.close()


if __name__ == "__main__":
    main()
