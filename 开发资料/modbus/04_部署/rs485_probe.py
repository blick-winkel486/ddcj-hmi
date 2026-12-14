#!/usr/bin/env python3
# 板端 ttyS1 RS485 电气层探测（不需要接主板 / 摄像头 / 屏幕）
#
# 用途：真主板到货前，先把"这路对外 RS485 串口能不能用硬件自动翻向"查清楚。
# 结论直接对应 03_联调记录/待主板方确认 里的电气层缺口。
#
# 在板上跑：
#   python3 rs485_probe.py
# 可选：--dev /dev/ttyS1 指定串口（默认 ttyS1）。
#
# 2026-10-28 板上实测结论（见 03_联调记录/联调记录.md §十一）：
#   - TIOCGRS485 读 → 支持，flags=0x2（RTS_ON_SEND 已置位，SER_RS485_ENABLED 未置位）
#   - TIOCSRS485 写 → Errno 25 (Inappropriate ioctl) → dw-apb-uart 驱动**只读不写**，
#     内核不能通过 TIOCSRS485 接管 DE 翻向。
#   → 屏侧要么软件翻向（POSIX termios 手动 RTS），要么硬件用 RTS 引脚直连 DE 芯片自动翻向。
#     这正是 ModbusRtuTransport 用 POSIX termios 而非 QtSerialPort 的原因之一（Qt 不暴露 ioctl）。
import fcntl, termios, os, array, argparse

TIOCGRS485 = 0x542E
TIOCSRS485 = 0x542F
SER_RS485_ENABLED     = 1
SER_RS485_RTS_ON_SEND = 2
SER_RS485_RTS_AFTER_SEND = 4


def get_rs485(fd):
    b = array.array("i", [0] * 5)
    try:
        fcntl.ioctl(fd, TIOCGRS485, b, True)
        return b[0]
    except OSError as e:
        return None


def set_rs485(fd, flags):
    b = array.array("i", [flags, 0, 0, 0, 0])
    try:
        fcntl.ioctl(fd, TIOCSRS485, b, True)
        return True, None
    except OSError as e:
        return False, e


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", default="/dev/ttyS1")
    args = ap.parse_args()

    print("=== %s RS485 电气层探测 ===" % args.dev)
    fd = os.open(args.dev, os.O_RDWR | os.O_NOCTTY | os.O_NDELAY)

    # 1) 读当前 RS485 状态
    f = get_rs485(fd)
    if f is None:
        print("TIOCGRS485 不支持 → 驱动无 RS485 框架，只能软件翻向")
    else:
        print("TIOCGRS485 读：支持，flags=0x%x" % f)
        print("  SER_RS485_ENABLED    :", bool(f & SER_RS485_ENABLED))
        print("  RTS_ON_SEND          :", bool(f & SER_RS485_RTS_ON_SEND))
        print("  RTS_AFTER_SEND       :", bool(f & SER_RS485_RTS_AFTER_SEND))

    # 2) 尝试写（启用硬件自动翻向）
    if f is not None:
        target = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND | SER_RS485_RTS_AFTER_SEND
        ok, err = set_rs485(fd, target)
        if ok:
            a = get_rs485(fd)
            print("TIOCSRS485 写：成功，启用后 flags=0x%x" % (a or 0))
            print("  → 内核可接管 DE 翻向" if (a or 0) & SER_RS485_ENABLED else "  → 置位未生效")
            set_rs485(fd, f)  # 恢复
        else:
            print("TIOCSRS485 写：失败（%s）" % err)
            print("  → 驱动只读不写，内核不能接管 DE 翻向；")
            print("     屏侧需软件翻向，或硬件 RTS 直连 DE 芯片自动翻向")

    # 3) 波特率与帧格式（将来接主板的 115200 8N1）
    attrs = termios.tcgetattr(fd)
    ispd = attrs[4]   # ISPEED 在 termios 里的下标（Linux）
    ospd = attrs[5]   # OSPEED
    print("波特率 ispeed=%d ospeed=%d" % (ispd, ospd))
    print("cflag=0x%x（校验/数据位/停止位位图）" % attrs[2])

    os.close(fd)
    print("=== 探测完成 ===")


if __name__ == "__main__":
    main()
