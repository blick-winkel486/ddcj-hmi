#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把定制内容写进 ext4 rootfs 镜像（不需要 root / mount）
============================================================
用途：给 SDK 的 debian/linaro-rootfs.img 塞入我们自己的东西，
      使 build.sh 打出来的 update.img **烧完即用**，不用再手工配。

为什么用 debugfs 而不是 mount：
  - 目标机（WSL）的 sudo 需要密码，mount -o loop 走不通
  - debugfs 是 e2fsprogs 自带工具，普通用户即可读写 ext4 镜像

用法：
  python3 make-custom-rootfs.py <rootfs.img> <staging_dir>

  staging_dir 里按目标路径组织，例如：
    staging/root/qt-app/...           -> 镜像 /root/qt-app/...
    staging/etc/systemd/system/...    -> 镜像 /etc/systemd/system/...

镜像里已存在的同名文件会被跳过（debugfs write 不覆盖），
需要覆盖的先手工 unlink（见 OVERWRITE 列表）。

生成日期：2026-11-04
"""
import os
import subprocess
import sys

# 需要覆盖的已存在文件（先 unlink 再写）
# ★ 2026-12-09（v14）：把 12-04/12-09 已进过镜像的增量也列进来 ——
#   v14 以 v13 的 rootfs 为基线（不能从 .orig 重建，否则会丢 dts 相关的
#   touch/rkaiq 等 12-04 增量），这些文件在基线里已存在，必须 unlink 才能换新。
OVERWRITE = [
    "/etc/localtime",
    # ★ 2026-12-14（v20 回归）：/etc/timezone 原来只进了 staging 白名单、**没进本列表**。
    #   基线 rootfs 里已有 /etc/timezone（Etc/UTC），debugfs write 遇到已存在文件**
    #   静默跳过** → 烧 v20 后 /etc/localtime 是 Asia/Shanghai（561 B，对），
    #   但 /etc/timezone 仍是 Etc/UTC：`timedatectl` 显示 UTC、读 /etc/timezone 的
    #   程序与界面时区判定都不对。凡是"基线里已存在"的定制文件，都必须列在这里。
    "/etc/timezone",
    "/root/qt-app/ddcj_terminal",            # 每次交付都要换新应用，不能因“已存在”被跳过
    "/etc/systemd/system/ddcj-hmi.service",  # Modbus 端点随载体变（真板 ttyS1 / 开发板 ttyS4）
    "/etc/rc.local",                         # ★ ADB 断链修复：otg_mode host → peripheral
    "/etc/systemd/system/ddcj-hmi.service.d/zzz-ai.conf",   # AI 取帧源 → /dev/video0
    # ★ 2026-12-15：渲染后端 eglfs（覆盖基线里的 VNC debug 配置）
    "/etc/systemd/system/ddcj-hmi.service.d/zzz-eglfs.conf",
    "/etc/systemd/system/usb-mount-all.service",
    "/etc/systemd/system/usb-mount@.service",
    "/etc/systemd/system/usb-umount@.service",
    "/etc/udev/rules.d/99-usb-automount.rules",
    "/usr/local/bin/usb-mount.sh",
    # ★ 2026-12-11（v17）：/etc/iqfiles 是厂商 rootfs 自带的（原 IQ 290129 B，灰度），
    #   debugfs write 不覆盖已存在文件 —— 不 unlink 就会静默保留原灰度 IQ，彩色修复白做。
    "/etc/iqfiles/gc2053_default_JX8006.json",
    # ★ 2026-12-14（v19）：柜内 IPC 自动发现 + 配置热加载。这几个文件在 v19 之前
    #   的基线里不存在，列进来是为了后续版本能正常覆盖（同名即换新）。
    "/etc/systemd/system/ddcj-ipc-discover.service",
    "/etc/systemd/system/ddcj-hmi.service.d/zzz-ipc-auto.conf",
    "/usr/local/bin/ddcj-ipc-discover.py",
    "/usr/local/bin/wait-ipc-env.sh",
    "/etc/NetworkManager/system-connections/eth0-cameras.nmconnection",
]

# 需要 755 权限的文件
EXECUTABLE = {"ddcj_terminal", "usb-mount.sh", "rc.local",
              "ddcj-ipc-discover.py", "wait-ipc-env.sh"}

# 需要显式设权限的非可执行文件（名字 → 八进制 mode）
# ★ 2026-12-14（v19）：payload 走 9p 进来时权限一律是 0777，debugfs 照抄会让
#   systemd 报 "marked world-writable"、NetworkManager 报 "permissions are insecure"。
#   unit/conf 给 0644，nmconnection 必须是 0600（NM 要求），否则钥匙串/连接被拒。
MODES = {
    "ddcj-hmi.service":                 0o644,
    "ddcj-ipc-discover.service":        0o644,
    "zzz-ai.conf":                      0o644,
    "zzz-eglfs.conf":                   0o644,
    "zzz-ipc-auto.conf":                0o644,
    "usb-mount-all.service":            0o644,
    "usb-mount@.service":               0o644,
    "usb-umount@.service":              0o644,
    "ddcj-usbgadget.service":           0o644,
    "99-usb-automount.rules":           0o644,
    "eth0-cameras.nmconnection":        0o600,
    "eth1.nmconnection":                0o600,
}

# 需要建的符号链接： (链接路径, 指向的目标)
# ⚠ debugfs 的 symlink 语法是  symlink <link_path> <target>  —— 顺序不要写反！
#   写反会报 "Ext2 file already exists"（因为它把已有库名当成了要创建的链接名）
SYMLINKS = [
    ("/usr/lib/aarch64-linux-gnu/libQt5Sql.so.5",             "libQt5Sql.so.5.15.2"),
    ("/usr/lib/aarch64-linux-gnu/libQt5Sql.so.5.15",          "libQt5Sql.so.5"),
    ("/usr/lib/aarch64-linux-gnu/libQt5QuickTemplates2.so.5", "libQt5QuickTemplates2.so.5.15.2"),
    ("/usr/lib/aarch64-linux-gnu/libQt5QuickControls2.so.5",  "libQt5QuickControls2.so.5.15.2"),
    ("/etc/systemd/system/multi-user.target.wants/ddcj-hmi.service",
     "/etc/systemd/system/ddcj-hmi.service"),
    ("/etc/systemd/system/multi-user.target.wants/usb-mount-all.service",
     "/etc/systemd/system/usb-mount-all.service"),
    # ★ 2026-12-14（v19）：IPC 自动发现守护开机自启
    ("/etc/systemd/system/multi-user.target.wants/ddcj-ipc-discover.service",
     "/etc/systemd/system/ddcj-ipc-discover.service"),
]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    img, stage = sys.argv[1], sys.argv[2]
    if not os.path.isfile(img):
        print("image not found: %s" % img)
        return 1
    if not os.path.isdir(stage):
        print("staging not found: %s" % stage)
        return 1

    cmds = []

    # 1) 覆盖列表：只在 staging 里确实带了同名文件时才删
    #    ★ 2026-12-09 修复：原来无条件 unlink，staging 没带该文件时会把镜像里
    #      原有的 ddcj-hmi.service / localtime 直接删掉（v9 首版就踩了，
    #      烧完 ddcj-hmi.service 找不到、应用没起来）。
    stage_files = set()
    for root, dirs, files in os.walk(stage):
        rel = root[len(stage):]
        for f in files:
            stage_files.add((rel + "/" + f) if rel else ("/" + f))
    for p in OVERWRITE:
        if p in stage_files:
            cmds.append("unlink %s" % p)

    # 2) 目录（os.walk topdown 保证父目录在子目录之前）
    for root, dirs, files in os.walk(stage):
        rel = root[len(stage):]
        if rel:
            cmds.append("mkdir %s" % rel)

    # 3) 文件
    nfiles = 0
    for root, dirs, files in os.walk(stage):
        rel = root[len(stage):]
        for f in sorted(files):
            src = os.path.join(root, f)
            if os.path.islink(src):
                continue
            dst = ("%s/%s" % (rel, f)) if rel else ("/" + f)
            cmds.append("write %s %s" % (src, dst))
            if f in EXECUTABLE:
                cmds.append("sif %s mode 0100755" % dst)
            elif f in MODES:
                cmds.append("sif %s mode 0100%03o" % (dst, MODES[f]))
            nfiles += 1

    # 4) 符号链接
    for linkpath, target in SYMLINKS:
        cmds.append("symlink %s %s" % (linkpath, target))

    cmdfile = "/tmp/_debugfs_cmds.txt"
    with open(cmdfile, "w") as fp:
        fp.write("\n".join(cmds) + "\n")

    print("commands = %d (dirs+files+links), files = %d" % (len(cmds), nfiles))
    print("running debugfs ...")

    r = subprocess.run(
        ["debugfs", "-w", "-f", cmdfile, img],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = r.stdout.decode("utf-8", "replace")
    # 只打印错误相关行
    bad = [l for l in out.splitlines()
           if l.strip() and ("error" in l.lower() or "exists" in l.lower()
                             or "not found" in l.lower() or "denied" in l.lower())]
    print("debugfs rc = %d" % r.returncode)
    if bad:
        print("--- suspicious lines (first 20) ---")
        for l in bad[:20]:
            print("  " + l)
    else:
        print("no error lines")

    # ★ 2026-12-14（v20 踩到）：debugfs 的 write 遇到**已存在文件**只是静默跳过，
    #   输出里不会报错，只在上面那些 "suspicious lines" 里混着一堆 mkdir 噪声。
    #   于是 /etc/timezone 没进 OVERWRITE 就**悄悄没生效**（镜像里仍是 Etc/UTC），
    #   直到烧完上板才发现。这里专门把"写文件被跳过"挑出来，作为显式 WARNING。
    skipped = [l for l in out.splitlines()
               if ("already exists" in l.lower() or "file exists" in l.lower())
               and "creating directory" not in l.lower()
               and "mkdir" not in l.lower()]
    if skipped:
        print("""
  ⚠⚠ WARNING: %d 个写文件被跳过（目标里已存在）—— 这些定制**没有生效**：
      解决办法：把对应路径加进本脚本的 OVERWRITE 列表（先 unlink 再写）。
""" % len(skipped))
        for l in skipped[:40]:
            print("    " + l)
    else:
        print("✅ 无'文件已存在被跳过'的情况")
    return 0


if __name__ == "__main__":
    sys.exit(main())
