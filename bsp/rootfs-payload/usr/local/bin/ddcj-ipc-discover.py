#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""DD-CJ 柜内 IPC 自动发现守护：ONVIF(WS-Discovery) -> /run/ddcj-ipc.env -> HMI。

适用现场：板子 eth0 接交换机，交换机上挂 2 台网口摄像头 + 2 个级联口。
要求：相机 IP 变了也要能拉起来，且 1/2 通道始终对应同一个物理柜室。

三条关键口径：
  1) 发现靠 WS-Discovery 组播（239.255.255.250:3702），与相机 IP 无关；
     组播不出路由器，所以只看得到本 L2 段（级联口通到同一广播域的也能看到）。
  2) 通道绑定靠**相机序列号**（ONVIF GetDeviceInformation/SerialNumber），
     不靠 IP 顺序 —— 否则相机换地址后 断路器室/电缆室 两路会互换。
     绑定表 /root/qt-app/data/ipc_roles.json：{"1": "<serial>", "2": "<serial>"}，
     首次发现时按序列号排序自动生成，装柜时改这个文件即可固定对应关系。
  3) 相机换了网段（板子没有该段地址）时，自动给 eth0 补一个同段地址
     （先 ARP 探测确认没人用），否则"扫得到但拉不了流"。
"""
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time
import uuid

OUT = "/run/ddcj-ipc.env"
ROLES = "/root/qt-app/data/ipc_roles.json"
IFACE = "eth0"
DISCOVERY_ADDR = ("239.255.255.250", 3702)
PROBE_TIMEOUT = 4.0
LINK_WAIT_MAX = 90.0
LOOP_INTERVAL = 20.0
EMPTY_CONFIRM = 2
CHANNELS = 2


def log(msg):
    sys.stderr.write("[ipc-discover] %s\n" % msg)
    sys.stderr.flush()


def read_sysfs(name):
    try:
        with open("/sys/class/net/%s/%s" % (IFACE, name)) as f:
            return f.read().strip()
    except OSError:
        return ""


def ipv4_of(iface):
    import fcntl
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        req = struct.pack("256s", iface.encode()[:15])
        return socket.inet_ntoa(fcntl.ioctl(s.fileno(), 0x8915, req)[20:24])
    except OSError:
        return ""
    finally:
        s.close()


def local_subnets():
    """eth0 上已有的 /24 网段（用于判断相机是否同段）。"""
    try:
        r = subprocess.run(["ip", "-4", "-o", "addr", "show", IFACE],
                           capture_output=True, text=True, timeout=5)
    except Exception:
        return set()
    nets = set()
    for m in re.finditer(r"inet (\d+\.\d+\.\d+)\.\d+/(\d+)", r.stdout):
        net, plen = m.group(1), int(m.group(2))
        plen_masked = (0xFFFFFFFF << (32 - plen)) & 0xFFFFFFFF
        ip_int = struct.unpack("!I", socket.inet_aton(net + ".0"))[0]
        nets.add((ip_int & plen_masked, plen))
    return nets


def in_subnet(ip, nets):
    ip_int = struct.unpack("!I", socket.inet_aton(ip))[0]
    for net_int, plen in nets:
        mask = (0xFFFFFFFF << (32 - plen)) & 0xFFFFFFFF
        if (ip_int & mask) == net_int:
            return True
    return False


def arp_in_use(ip, timeout=0.6):
    """原始 ARP 探测：有人应答说明该地址被占用。"""
    try:
        s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))
        s.bind((IFACE, 0))
        s.settimeout(timeout)
        mac = bytes.fromhex("ffffffffffff")
        src_mac = bytes.fromhex(read_mac())
        pkt = (mac + src_mac + b"\x08\x06" + b"\x00\x01\x08\x00\x06\x04\x00\x01"
               + src_mac + socket.inet_aton(ipv4_of(IFACE) or "0.0.0.0")
               + b"\x00" * 6 + socket.inet_aton(ip))
        s.send(pkt)
        end = time.time() + timeout
        while time.time() < end:
            data = s.recv(2048)
            if len(data) >= 42 and data[12:14] == b"\x08\x06" and data[20:22] == b"\x00\x02":
                if socket.inet_ntoa(data[28:32]) == ip:
                    return True
        return False
    except OSError:
        return False
    finally:
        try:
            s.close()
        except Exception:
            pass


def read_mac():
    m = read_sysfs("address")
    return m.replace(":", "") if m else "020000000001"


def ensure_subnet_reachable(cam_ip):
    """相机不在板子任何网段时，给 eth0 补一个同段地址（.250 起试）。"""
    if in_subnet(cam_ip, local_subnets()):
        return True
    prefix = cam_ip.rsplit(".", 1)[0]
    for host in (250, 251, 252):
        cand = "%s.%d" % (prefix, host)
        if arp_in_use(cand):
            continue
        subprocess.run(["ip", "addr", "add", "%s/24" % cand, "dev", IFACE],
                       capture_output=True, timeout=5)
        log("added secondary addr %s/24 for camera subnet %s.0/24" % (cand, prefix))
        return True
    log("cannot reach camera subnet %s.0/24 (no free address)" % prefix)
    return False


def ws_probe(timeout=PROBE_TIMEOUT):
    msg = (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope" '
        'xmlns:w="http://schemas.xmlsoap.org/ws/2004/08/addressing" '
        'xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" '
        'xmlns:dn="http://www.onvif.org/ver10/network/wsdl">'
        '<e:Header><w:MessageID>uuid:%s</w:MessageID>'
        '<w:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To>'
        '<w:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</w:Action>'
        '</e:Header><e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types>'
        '</d:Probe></e:Body></e:Envelope>'
    ) % uuid.uuid4()

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF,
                     socket.inet_aton(ipv4_of(IFACE) or "0.0.0.0"))
    except OSError:
        pass
    s.settimeout(timeout)
    try:
        s.sendto(msg.encode(), DISCOVERY_ADDR)
    except OSError as e:
        log("probe send failed: %s" % e)
        s.close()
        return []
    found = {}
    end = time.time() + timeout
    while time.time() < end:
        try:
            data, addr = s.recvfrom(65535)
        except socket.timeout:
            break
        for x in re.findall(r"<[^>]*XAddrs[^>]*>([^<]+)<", data.decode("utf-8", "replace")):
            for url in x.split():
                found[addr[0]] = url
    s.close()
    return sorted(found.items())


SOAP_NS = ('xmlns:s="http://www.w3.org/2003/05/soap-envelope" '
           'xmlns:tds="http://www.onvif.org/ver10/device/wsdl" '
           'xmlns:trt="http://www.onvif.org/ver10/media/wsdl" '
           'xmlns:tt="http://www.onvif.org/ver10/schema"')


def soap_post(addr, body, timeout=4.0):
    m = re.match(r"http://([^/:]+)(?::(\d+))?(/.*)$", addr)
    if not m:
        return ""
    host, port, path = m.group(1), int(m.group(2) or 80), m.group(3)
    req = ('<?xml version="1.0" encoding="UTF-8"?>'
           '<s:Envelope %s><s:Body>%s</s:Body></s:Envelope>') % (SOAP_NS, body)
    head = ("POST %s HTTP/1.1\r\nHost: %s:%d\r\n"
            "Content-Type: application/soap+xml; charset=utf-8\r\n"
            "Content-Length: %d\r\nConnection: close\r\n\r\n") % (path, host, port, len(req.encode()))
    s = socket.socket()
    s.settimeout(timeout)
    try:
        s.connect((host, port))
        s.sendall((head + req).encode())
        buf = b""
        while True:
            c = s.recv(16384)
            if not c:
                break
            buf += c
        return buf.decode("utf-8", "replace")
    except OSError:
        return ""
    finally:
        s.close()


def tag(text, name):
    m = re.search(r"<[^>]*%s[^>]*>([^<]*)</" % name, text)
    return m.group(1).strip() if m else ""


def camera_info(addr):
    """返回 dict(serial, uri)；任一取不到返回 None。"""
    r = soap_post(addr, '<GetDeviceInformation xmlns="http://www.onvif.org/ver10/device/wsdl"/>')
    serial = tag(r, "SerialNumber")
    r = soap_post(addr, '<GetProfiles xmlns="http://www.onvif.org/ver10/media/wsdl"/>')
    tokens = re.findall(r'<(?:[\w]+:)?Profiles[^>]*token="([^"]+)"', r) or re.findall(r'token="([^"]+)"', r)
    uri = ""
    for t in tokens[:6]:
        body = ('<GetStreamUri xmlns="http://www.onvif.org/ver10/media/wsdl">'
                '<StreamSetup><Stream xmlns:tt="http://www.onvif.org/ver10/schema">RTP-Unicast</Stream>'
                '<Transport xmlns:tt="http://www.onvif.org/ver10/schema"><Protocol>RTSP</Protocol>'
                '</Transport></StreamSetup><ProfileToken>%s</ProfileToken></GetStreamUri>') % t
        m = re.search(r"<[^>]*Uri[^>]*>([^<]+)<", soap_post(addr, body))
        if m:
            uri = m.group(1).replace("&amp;", "&").strip()
            break
    if not serial or not uri:
        return None
    return {"serial": serial, "uri": uri}


def load_roles():
    try:
        with open(ROLES) as f:
            d = json.load(f)
        return {str(k): str(v) for k, v in d.items()}, True
    except (OSError, ValueError):
        return {}, False


def save_roles(roles):
    try:
        os.makedirs(os.path.dirname(ROLES), exist_ok=True)
        tmp = ROLES + ".tmp"
        with open(tmp, "w") as f:
            json.dump(roles, f, ensure_ascii=False, indent=2)
            f.write("\n")
        os.replace(tmp, ROLES)
    except OSError as e:
        log("save roles failed: %s" % e)


def discover_once(max_wait=20.0):
    """发现本段所有 NVT，返回 [{ip, serial, uri}]（按序列号排序）。"""
    cams, seen = [], set()
    deadline = time.time() + max_wait
    probes = 0
    while time.time() < deadline:
        responders = ws_probe()
        probes += 1
        if responders:
            log("probe#%d responders: %s" % (probes, ",".join(ip for ip, _ in responders)))
        for ip, xaddr in responders:
            if ip in seen:
                continue
            seen.add(ip)
            info = camera_info(xaddr)
            if not info:
                log("%s: ONVIF 取流地址失败（非 ONVIF 或需要认证）" % ip)
                continue
            ensure_subnet_reachable(ip)
            cams.append({"ip": ip, "serial": info["serial"], "uri": info["uri"]})
        # 已经找到配置里绑定的那两台就不用再等了
        roles, _ = load_roles()
        need = set(roles.values()) if roles else set()
        if need and need.issubset({c["serial"] for c in cams}):
            break
        if not need and len(cams) >= CHANNELS:
            break
        if len(cams) >= CHANNELS and not need:
            break
        time.sleep(2.0)
    cams.sort(key=lambda c: c["serial"])
    return cams


def map_channels(cams):
    """按序列号把相机映射到 1..N 通道；返回 [(channel, cam)]。"""
    roles, existed = load_roles()
    mapping = []
    used = set()
    for ch in range(1, CHANNELS + 1):
        want = roles.get(str(ch))
        if want:
            for c in cams:
                if c["serial"] == want and c["serial"] not in used:
                    mapping.append((ch, c))
                    used.add(c["serial"])
                    break
    for ch in range(1, CHANNELS + 1):
        if any(m[0] == ch for m in mapping):
            continue
        for c in cams:
            if c["serial"] in used:
                continue
            mapping.append((ch, c))
            used.add(c["serial"])
            break
    if not existed and mapping:
        # 首次发现：把当前顺序固化成绑定表，之后换 IP 也不会串位
        new_roles = {str(ch): c["serial"] for ch, c in mapping}
        save_roles(new_roles)
        log("首次发现，已固化通道绑定 %s（装柜时按实际柜室核对这个文件）"
            % json.dumps(new_roles, ensure_ascii=False))
    mapping.sort(key=lambda x: x[0])
    return mapping


def render(mapping):
    lines = ['DDCJ_IPC%d_URL="%s"' % (ch, cam["uri"]) for ch, cam in mapping]
    if mapping:
        lines.append("DDCJ_IPC_CODEC=h264")
    return "\n".join(lines) + ("\n" if lines else "")


def current_text():
    try:
        with open(OUT) as f:
            return f.read()
    except OSError:
        return ""


def write_text(text):
    tmp = OUT + ".tmp"
    with open(tmp, "w") as f:
        f.write(text)
    os.replace(tmp, OUT)


def wait_link(timeout=LINK_WAIT_MAX):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if read_sysfs("carrier") == "1" and ipv4_of(IFACE):
            return True
        time.sleep(1.0)
    return False


def main():
    if os.environ.get("DDCJ_IPC1_URL", "").strip() or os.environ.get("DDCJ_IPC2_URL", "").strip():
        log("explicit DDCJ_IPCn_URL present, daemon idle")
        while True:
            time.sleep(3600)

    once = "--once" in sys.argv

    applied = current_text()
    empty_streak = 0
    first_pass = True

    while True:
        if not wait_link(12.0 if first_pass else LINK_WAIT_MAX):
            log("link not ready on %s, retry in 10s" % IFACE)
            if first_pass:
                write_text("")
                applied, first_pass = "", False
            if once:
                return 0
            time.sleep(10.0)
            continue

        cams = discover_once()
        mapping = map_channels(cams)
        text = render(mapping)

        if not text and not first_pass:
            empty_streak += 1
            if empty_streak < EMPTY_CONFIRM:
                log("no camera found (%d/%d), keep current" % (empty_streak, EMPTY_CONFIRM))
                if once:
                    return 0
                time.sleep(LOOP_INTERVAL)
                continue
        elif text:
            empty_streak = 0

        if text != applied or first_pass:
            write_text(text)
            applied = text
            first_pass = False
            log("env updated: %d channel(s) %s" % (
                len(mapping), ", ".join("ch%d<-%s" % (ch, cam["ip"]) for ch, cam in mapping)))
            # ★ 2026-12-14：不再重启 HMI —— 应用侧 MediaStore 每 2 秒重读
            #   /run/ddcj-ipc.env，热插拔即时生效（进程不重启、界面不闪回首页）。
            #   这里只负责把"当前实际相机"落盘。
        if once:
            return 0
        time.sleep(LOOP_INTERVAL)


if __name__ == "__main__":
    sys.exit(main())
