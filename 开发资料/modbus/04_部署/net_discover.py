#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""网口设备发现（纯标准库，无需 nmap/arp-scan/tcpdump）

两种手段：
  1) 被动嗅探：听 8 秒，把看到的 ARP / IPv4 包的源 IP+MAC 打出来。
     摄像头刚上电通常会发 DHCP DISCOVER / 网关 ARP / ONVIF 组播，能直接暴露它的 IP。
  2) ARP 扫描：对若干 /24 网段逐个地址发 ARP 请求，谁应答就是谁。
     ARP 是二层协议，**不需要双方在同一 IP 网段**（但要探对它真实的 IP），
     所以这里一次扫多个常见网段。

用法：
  python3 net_discover.py eth0            # 先嗅探再扫
  python3 net_discover.py eth0 sniff      # 只嗅探
  python3 net_discover.py eth0 sweep      # 只扫
"""
import fcntl
import socket
import struct
import sys
import time

SIOCGIFHWADDR = 0x8927
SIOCGIFADDR = 0x8915
ETH_P_ALL = 3
ETH_P_ARP = 0x0806
ETH_P_IP = 0x0800

PREFIXES = ["192.168.1", "192.168.0", "192.168.2", "10.0.0", "172.16.0"]


def iface_mac(iface):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        info = fcntl.ioctl(s.fileno(), SIOCGIFHWADDR, struct.pack("256s", iface[:15].encode()))
        return info[18:24]
    finally:
        s.close()


def iface_ip(iface):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        info = fcntl.ioctl(s.fileno(), SIOCGIFADDR, struct.pack("256s", iface[:15].encode()))
        return socket.inet_ntoa(info[20:24])
    except OSError:
        return "0.0.0.0"
    finally:
        s.close()


def mac_str(b):
    return ":".join("%02x" % x for x in b)


def arp_frame(src_mac, src_ip, dst_ip):
    eth = struct.pack("!6s6sH", b"\xff" * 6, src_mac, ETH_P_ARP)
    arp = struct.pack("!HHBBH6s4s6s4s",
                      1, ETH_P_IP, 6, 4, 1,
                      src_mac, socket.inet_aton(src_ip),
                      b"\x00" * 6, socket.inet_aton(dst_ip))
    return eth + arp


def open_raw(iface):
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(ETH_P_ALL))
    s.bind((iface, 0))
    s.settimeout(0.4)
    return s


def sniff(sock, secs=8):
    print("=" * 62)
    print("① 被动嗅探 %d 秒（看摄像头自己暴露身份）" % secs)
    print("=" * 62)
    seen = {}
    t0 = time.time()
    while time.time() - t0 < secs:
        try:
            data = sock.recv(4096)
        except socket.timeout:
            continue
        except OSError:
            break
        if len(data) < 14:
            continue
        etype = struct.unpack("!H", data[12:14])[0]
        smac = data[6:12]
        if etype == ETH_P_ARP and len(data) >= 42:
            op = struct.unpack("!H", data[20:22])[0]
            sip = socket.inet_ntoa(data[28:32])
            tip = socket.inet_ntoa(data[38:42])
            seen[(sip, mac_str(smac))] = "ARP op=%d 说自己是 %s，在问 %s" % (op, sip, tip)
        elif etype == ETH_P_IP and len(data) >= 34:
            ihl = (data[14] & 0x0F) * 4
            proto = data[23]
            sip = socket.inet_ntoa(data[26:30])
            dip = socket.inet_ntoa(data[30:34])
            sport = dport = 0
            if proto in (6, 17) and len(data) >= 14 + ihl + 4:
                sport, dport = struct.unpack("!HH", data[14 + ihl:14 + ihl + 4])
            if sip != "0.0.0.0":
                seen[(sip, mac_str(smac))] = "IPv4 proto=%d %s -> %s ports %d->%d" % (
                    proto, sip, dip, sport, dport)
            elif proto == 17 and dport == 67:
                seen[("0.0.0.0", mac_str(smac))] = "DHCP DISCOVER（还没拿到 IP）"
    if not seen:
        print("  什么都没听到（可能摄像头不发广播、或者网线/供电没到位）")
    for (ip, mac), why in sorted(seen.items()):
        print("  %-15s %s   %s" % (ip, mac, why))
    return seen


def sweep(sock, src_mac, src_ip, prefixes):
    print()
    print("=" * 62)
    print("② ARP 扫描 %s" % ", ".join(p + ".0/24" for p in prefixes))
    print("=" * 62)
    found = {}
    for p in prefixes:
        for i in range(1, 255):
            ip = "%s.%d" % (p, i)
            try:
                sock.send(arp_frame(src_mac, src_ip, ip))
            except OSError:
                pass
    t0 = time.time()
    while time.time() - t0 < 6:
        try:
            data = sock.recv(4096)
        except socket.timeout:
            continue
        except OSError:
            break
        if len(data) < 42:
            continue
        if struct.unpack("!H", data[12:14])[0] != ETH_P_ARP:
            continue
        if struct.unpack("!H", data[20:22])[0] != 2:      # ARP reply
            continue
        ip = socket.inet_ntoa(data[28:32])
        mac = mac_str(data[22:28])
        found[ip] = mac
    if not found:
        print("  没有设备应答（摄像头可能不在这些网段）")
    for ip in sorted(found, key=lambda x: tuple(int(v) for v in x.split("."))):
        print("  ★ %-15s %s" % (ip, found[ip]))
    return found


def main():
    iface = sys.argv[1] if len(sys.argv) > 1 else "eth0"
    mode = sys.argv[2] if len(sys.argv) > 2 else "all"
    mac, ip = iface_mac(iface), iface_ip(iface)
    print("接口 %s  MAC=%s  IP=%s" % (iface, mac_str(mac), ip))
    sock = open_raw(iface)
    try:
        if mode in ("all", "sniff"):
            sniff(sock, 8)
        if mode in ("all", "sweep"):
            sweep(sock, mac, ip, PREFIXES)
    finally:
        sock.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
