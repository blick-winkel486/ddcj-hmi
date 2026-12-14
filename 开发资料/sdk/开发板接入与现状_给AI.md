# 开发板接入与现状（给后续 AI / 交接手册）

> **一句话**：一块**定昌 DC-YM568**（RK3568 / 2G+16G / Debian 11）开发板，经笔记本 **ICS 直连**，出厂 IP 段 `192.168.137.x`，登录 `root/123456`；AI 用 **paramiko 脚本化 SSH** 接管，用 **Qt VNC 插件 + Windows 版 TightVNC Viewer** 在笔记本上看到 HMI，**全程不需要物理屏**。
>
> **最后更新**：2026-10-27 · **适用对象**：`开发资料/` 里这块开发板（**不是**最终产品板 COY568B，二者同为 RK3568 / 2G+16G，所以开发板跑通即代表产品）
> **读者**：接手本项目的 AI 或人。**先读 §0，断电重启后照着走就行**；首次配置看 §3；原理与坑看 §4~§10。

---

## 目录

| 节 | 内容 | 什么时候看 |
|---|---|---|
| **§0** | **断电重启后的恢复流程（人 3 步 + AI 4 步 + 一键脚本）** | **每次板子重新上电** |
| §1 | 十分钟速览（TL;DR 6 条） | 第一次接手 |
| §2 | 硬件与拓扑 | 接线、认型号 |
| §3 | 网络：ICS 直连（首次配置 / 排障） | 网络不通 |
| §4 | AI 如何接管板子（定位 IP、SSH、传文件、失败对照） | 连不上 |
| §5 | 让 HMI 跑起来（**§5.4 = systemd 开机自启**、Windows 侧看图） | 想看到界面 |
| §6 | 板子系统快照与已有改动（**§6.1 = 静态 IP + 回滚守护**） | 判断现状 / 改网络 |
| §7 | apt 踩坑与修复（会反复遇到） | 装包失败 |
| §8 | qt-app 编译与部署 | 改代码后重编 |
| §9 | 2G+16G 够不够（结论：够） | 资源疑问 |
| §10 | 坑清单速查表 | 出怪问题时扫一眼 |
| §11 | 待办 / 未决 | 接着干什么 |
| §12 | 变更记录 | 追溯 |

---

## 0. 断电重启后的恢复流程 ★最常用

> **前提**：笔记本 ICS 配置**已经做过且没动过**（一次配好长期有效，见 §3）。若重装系统/换网口，回 §3 重配。

### 0.1 人只做 3 件事

| # | 动作 | 要点 |
|---|---|---|
| 1 | **接 12V 电源**（DC-5.5×2.5mm 母座，≥3A）并打开开关 | ⚠️ **开发板是 12V**；最终产品 COY568B 才是 5V，别混 |
| 2 | 确认**网线**插在板子那个能通的 RJ45（对应系统 `eth1`） | 板子有 2 个网口，只有 `eth1` 配了 IP；插错口 PHY 会亮但拿不到地址 |
| 3 | **等 30 秒**，看板子电源灯 + 网口灯是否常亮/闪烁 | 网口灯不亮 = 链路没通，先查网线/口 |

> 之后**全部由 AI 完成**（§0.2）。用户不需要敲任何命令。

### 0.2 AI 做 4 件事（全自动）

```
① 定位板子 IP  ──►  ② SSH 登录自检  ──►  ③ 拉起 HMI(VNC)  ──►  ④ 让用户看到
   §0.2.1            §0.2.2              §0.2.3              §0.2.4
```

#### ① 定位板子 IP

**三级策略，从快到慢，命中即停**：

| 级别 | 方法 | 耗时 | 说明 |
|---|---|---|---|
| L1 | 直连**上次已知 IP** `192.168.137.209` 的 22 端口 | <0.4s | ICS 的 DHCP 按 MAC 分地址，**重启后大概率还是这个** |
| L2 | `arp -a` 里找 `192.168.137.x`（除 `.1`） | 1s | 板子起来后会发 ARP；ARP 表条目会过期，可能需要先 ping 一下网段 |
| L3 | **并发扫** `192.168.137.2~254` 的 22 端口 | ~2s | 兜底。实测断电时扫完 2.1s、0 命中，不卡 |

> ⚠️ **不要在 IDE/聊天里发含 `ping` 字样的命令**——会被当文件引用替换成 `//ping/`，命令直接失效。用 `Test-Connection` 或直接用下面的 Python（不调外部命令，最稳）。

#### ② SSH 登录自检

连上后先跑这几条，确认"是这块板子、系统正常、磁盘够"：

```bash
uname -a                                  # 期望: Linux ztl 5.10.226 ... aarch64
head -3 /etc/os-release                   # 期望: Debian GNU/Linux 11 (bullseye)
ip -br addr                               # 期望: eth1 UP 192.168.137.x/24
df -h / | tail -1                         # 期望: 14G 用 ~3.8G 剩 ~9.4G
date                                      # 期望: ... CST（见坑 #16，UTC 说明时区丢了，要重设）
pgrep -x ddcj_terminal || echo NO-APP     # HMI 是否在跑
```

> **时区会丢**：板子默认 `Etc/UTC`，重启后（或换固件后）可能回到 UTC，界面时间会差 8 小时。若 `date` 显示 `UTC`，按 §6 的"时区"一行重设并**重启 HMI**（HMI 只在启动时取一次本地时区）。

#### ③ 确认 HMI 在跑（已做成 systemd 自启，见 §5.4）

板子上电后 **`ddcj-hmi.service` 会自动拉起 HMI**，所以这一步通常只需要"确认"，不需要手工起：

```bash
systemctl is-active ddcj-hmi                 # 期望: active
systemctl show -p MainPID --value ddcj-hmi   # 期望: 非 0 的 PID
grep -i ':170C' /proc/net/tcp /proc/net/tcp6 # 期望有 0A 状态 = LISTEN（本板没装 ss/netstat）
```

**没起来时**（`inactive`/`failed`）才手工干预：

```bash
systemctl restart ddcj-hmi; sleep 5
tail -20 /root/qt-app/run.log                # 期望: QVncServer created on port 5900
```

**服务彻底不可用时**的应急手工命令（原理见 §5.1）：

```bash
cd /root/qt-app || exit 1
pkill -x ddcj_terminal 2>/dev/null; sleep 1        # 注意是 -x，不能用 -f（会杀掉自己）
setsid env QT_QPA_PLATFORM=vnc:size=600x1024 QT_QUICK_BACKEND=software \
       ./ddcj_terminal >>/root/qt-app/run.log 2>&1 < /dev/null &
sleep 4
```

#### ④ 让用户看到

**A. 若 IP 变了**（≠ `192.168.137.209`），先同步改快捷方式（`.bat` 是纯 ASCII，用 ASCII 读写不会乱码）：

```python
import re
new_ip = "192.168.137.209"          # ← 换成实际扫到的 IP
p = r"D:\软件\TightVNC\连接开发板.bat"
s = open(p, encoding="ascii").read()
s = re.sub(r"set BOARD=.*", "set BOARD=" + new_ip, s)
open(p, "w", encoding="ascii", newline="\r\n").write(s)
print(s)
```

**B. 通知用户**：**双击 `D:\软件\TightVNC\连接开发板.bat`**（等价于 `tvnviewer.exe -host=<IP> -port=5900`）。

**C. ⚠️ 只有一个客户端位**：Qt 的 VNC 插件同一时刻只允许 1 个连接。用户连上后 AI 抓不了屏；AI 用 `vncdotool` 抓屏会把用户踢掉。**需要 AI 截图时，先让用户断开。**

### 0.3 一键脚本（复制即用，AI 可直接跑）

> 放在 `开发资料/sdk/` 下任意文件名，用 **`D:/python/python312/python.exe`** 运行（该解释器已装 `paramiko`）。
> 它会自动找板子 → 连上 → 自检 → 缺 HMI 就拉起 → 打印 VNC 连接信息。

```python
# -*- coding: utf-8 -*-
"""重启后一键接管开发板：找 IP -> SSH 自检 -> 确保 HMI(VNC) 在跑。"""
import socket, time, sys
from concurrent.futures import ThreadPoolExecutor

SUBNET   = "192.168.137."
KNOWN_IP = "192.168.137.209"      # 已设静态，正常永远是它；扫网段只是保险
USER, PWD = "root", "123456"

def tcp_ok(ip, port=22, t=0.35):
    s = socket.socket(); s.settimeout(t)
    try:    return s.connect_ex((ip, port)) == 0
    finally: s.close()

def find_board():
    if tcp_ok(KNOWN_IP):                       # L1
        return KNOWN_IP
    cands = [SUBNET + str(i) for i in range(2, 255)]
    with ThreadPoolExecutor(max_workers=64) as ex:   # L3 并发扫
        for ip, ok in zip(cands, ex.map(tcp_ok, cands)):
            if ok:
                return ip
    return None

def run(c, cmd, t=60):
    i, o, e = c.exec_command(cmd, timeout=t)
    return o.read().decode(errors="replace"), e.read().decode(errors="replace")

def main():
    import paramiko
    ip = find_board()
    if not ip:
        print("BOARD_NOT_FOUND：板子没上电 / 网线没插 eth1 口 / ICS 服务没跑（见 §3）")
        sys.exit(1)
    print("board ip =", ip)

    c = paramiko.SSHClient(); c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    for i in range(6):                                    # sshd 有轻微限速，必须重试
        try:
            c.connect(ip, username=USER, password=PWD, timeout=8,
                      allow_agent=False, look_for_keys=False, banner_timeout=10)
            break
        except Exception as ex:
            print("retry", i, ex); time.sleep(1.2)
    else:
        print("SSH_FAIL"); sys.exit(2)

    for cmd in ["uname -a", "head -2 /etc/os-release", "ip -br addr | grep eth1",
                "df -h / | tail -1", "date",
                "systemctl is-active ddcj-hmi; pgrep -x ddcj_terminal || echo NO-APP"]:
        out, _ = run(c, cmd); print("$", cmd); print(out.strip())

    # ★ 有 systemd 服务就用服务起，别手工 setsid ——
    # 手工起会跟 Restart=always 抢同一个 5900（pkill 后 systemd 又拉一个起来）
    act, _ = run(c, "systemctl is-enabled ddcj-hmi 2>/dev/null")
    if "enabled" in act:
        print(">> 走 systemd 服务 ddcj-hmi")
        run(c, "systemctl restart ddcj-hmi; sleep 5")
    else:
        print(">> 无自启服务，手工拉起")
        run(c, "cd /root/qt-app && pkill -x ddcj_terminal 2>/dev/null; sleep 1; "
               "setsid env QT_QPA_PLATFORM=vnc:size=600x1024 QT_QUICK_BACKEND=software "
               "./ddcj_terminal >>/root/qt-app/run.log 2>&1 < /dev/null & sleep 4")

    print(run(c, "systemctl is-active ddcj-hmi; systemctl show -p MainPID --value ddcj-hmi")[0].strip())
    print(run(c, "tail -3 /root/qt-app/run.log")[0].strip())

    out, _ = run(c, "grep -ci ':170C' /proc/net/tcp /proc/net/tcp6")
    print("VNC listen count =", out.strip(), "(>0 表示 5900 在监听)")
    print("告诉用户双击 D:\\软件\\TightVNC\\连接开发板.bat  ->  host=%s port=5900" % ip)
    c.close()

if __name__ == "__main__":
    main()
```

### 0.4 恢复失败对照表

| 现象 | 最可能原因 | 处理 |
|---|---|---|
| 扫不到任何 IP（0 命中） | 板子没上电 / 插了 `eth0` 那个口 / ICS 服务没启动 | 看网口灯；换另一个 RJ45；`services.msc` 查 **Internet Connection Sharing (ICS)** 是否"正在运行" |
| 扫到 IP 但 22 不通 | 板子还没启动完（sshd 未起） | 等 20s 重试；仍不通 → 只能串口/HDMI 进去看 |
| SSH 报 `Error reading SSH protocol banner ... 10054` | sshd 限速，首次握手被打断 | **加重试**（脚本已内置 6 次） |
| SSH `Permission denied` | 密码不对 | 默认 `root/123456`；若被改过需问人 |
| 连上但 `ip -br addr` 里 eth1 没 IP | DHCP 没发下来 | 等 10s 再看；或 `dhclient eth1` |
| HMI 起来但 VNC 连不上 | 程序没起 / 端口没监听 | 看 `/root/qt-app/run.log`；`pgrep -x ddcj_terminal` |
| VNC 连上黑屏 | 少了 `QT_QUICK_BACKEND=software` | 必须带这个环境变量，VNC 插件没有 GPU 上下文 |
| 用户说"点了没反应/被踢" | Qt VNC 只支持 1 个客户端 | 关闭重复连接 |

---

## 1. 十分钟速览（TL;DR）

1. **板子**：定昌 **DC-YM568**，RK3568（4×A55），**2GB RAM + 16GB eMMC**，**12V** 供电，出厂 **Debian 11**，主机名 **`ztl`**，kernel **5.10.226**。
2. **网络**：笔记本 Win11 **WiFi 上网 + ICS 共享给有线网口** → 板子网线直连 → 板子 **`eth1`** 拿 `192.168.137.x`（**已改静态 `192.168.137.209/24`，重启不漂**，见 §6.1），笔记本侧固定 `192.168.137.1`。
3. **登录**：`root` / `123456`（厂商默认弱密码，**上线前必须改/换密钥**）。
4. **AI 接管方式**：**不能用交互式 ssh**（打不了密码）→ 用 **paramiko**（`D:/python/python312/python.exe`，已装）脚本化执行；板子 IP 用三级策略自动定位（§0.2、§4）。
5. **看界面**：板上 **`libqvnc.so`** 把 HMI 渲染成 VNC 流 → Windows 侧 **`D:\软件\TightVNC\tvnviewer.exe`**（已装好）连 `IP:5900`，**无密码、可交互**，不需要物理屏。
6. **已具备**：Qt 5.15.2 + qmake + SQLite 驱动 + QML 模块全装好；`qt-app` 已编译为 **aarch64 ELF** 并跑通；**HMI 已做成 systemd 自启（`ddcj-hmi`），上电即出画面**（§5.4）。

---

## 2. 硬件与拓扑

| 项 | 内容 |
|---|---|
| 开发板 | 定昌 **DC-YM568**，RK3568，**2GB + 16GB**，**12V** DC-5.5×2.5mm（≥3A） |
| 出厂系统 | **Debian 11 (bullseye)**，kernel **5.10.226**，aarch64，hostname `ztl` |
| 网口 | 2× RJ45 千兆；**生效的是 `eth1`**（`eth0` 默认 DOWN） |
| 显示输出 | MIPI DSI **40-pin**。⚠ `card0-DSI-1` 虽显示 connected/1920×1080，但那是 **DSI0 → GM8775 → LVDS** 那条在空转，**不是我们这块屏**；接本屏要用 `dsi@fe070000`（**DSI1**），dts 里目前仍 `disabled`。HDMI 可用（`hdmi@fe0a0000` = okay，插显示器能出画，可用 eglfs 验 Qt 真渲染） |
| 屏（**已到货 2026-10-29**） | 美鑫视界 **MX070WS115-A0**，7″ 1024×600，**40pin FPC（0.5 mm 下接）** ⚠ **不是 50pin**（此前误记）/ MIPI-DSI 4-lane / VDD=VDDIO **3.3V 单路** / 背光 **28 颗 4 串 7 并、VF 13.2V(MAX)、If 140mA**、PWM pin27 / −10~+60℃ → 与板 DSI 座**不兼容，必须转接**（板是 D3→D2→CLK→D1→D0 倒序、屏是 D0→D1→CLK→D2→D3 顺序） |
| 摄像头（**已到货 2026-10-29**） | 仁恒 **GC2053**，MIPI-CSI 2-lane，**24pin / 70° 镜头** → 板子 CSI 40pin，**需转接**；24pin 逐脚与转接对应见 `硬件资料/开发板接口引脚清单.md` |
| 调试串口 | **`J9502`，PH2.0 4P（2.0 mm）**，丝印 `UART2_M0 DEBUG TTL`。**★ 实测脚序：`pin1=VCC_3V3 输出 / pin2=TX / pin3=RX / pin4=GND`** —— ⚠ **说明书 6.1.10 把 2/3 脚写反了（写 2=RX2、3=TX2），以实测为准**。接法：模块 **TXD→pin3、RXD→pin2、GND→pin4、VCC 不接**。波特率 **1500000**（乱码再试 115200）。**禁止用 2.54 杜邦线强插 PH2.0**（针不咬合 → 上电只冒几个字节） |
| 笔记本 | Win11 `10.0.22631`，hostname `DESKTOP-58OG054`，用户 `blickwinkel` |

**拓扑**：

```
[路由器] --WiFi--> [笔记本 WLAN 2]
                        │ ICS 共享（Internet 连接共享）
                        ▼
              [笔记本 有线网口 "gk3568以太网" 192.168.137.1/24]
                        │ 普通网线直连（Auto-MDIX，不用交叉线）
                        ▼
              [DC-YM568  eth1  192.168.137.209 (ICS 的 DHCP)]
                        │
                        └── Qt VNC :5900 ──► 笔记本 TightVNC Viewer
```

---

## 3. 网络：ICS 直连（首次配置 / 排障）

### 3.1 配置步骤（一次配好长期有效）

1. 笔记本用 **WiFi** 上网（网卡 `WLAN 2`）。
2. 板子网线插笔记本有线口（系统里显示名 **`gk3568以太网`**）。
3. **开 ICS**：`WLAN 2` → 属性 → **共享** 选项卡 → 勾"**允许其他网络用户通过此计算机的 Internet 连接来连接**" → "家庭网络连接"下拉选 **`gk3568以太网`** → 确定。
   > ⚠️ 常见错误：**给以太网卡设共享**。必须设在**能上网的那块（WLAN）**上。
4. 确认服务：`Win+R` → `services.msc` → **Internet Connection Sharing (ICS)** 状态 = **正在运行**、启动类型 = **自动**。
5. 生效标志：`gk3568以太网` 变成 **`192.168.137.1/24`**、1000 Mbps。
6. 板子起来后 `arp -a` 能看到 `192.168.137.x`（除 `.1`）= 板子。

### 3.2 为什么必须 ICS

电脑直连板子时**没有 DHCP 服务器**，板子拿不到地址（会一直停在"未识别的网络"）。ICS 自带 DHCP + NAT：既发地址又让板子上网（`apt` 需要）。

### 3.3 网络排障顺序

1. `arp -a` → 有没有 `192.168.137.x`；
2. `services.msc` → ICS 服务是否在跑；
3. 板子换另一个 RJ45（`eth1`/`eth0` 只有一个配了 IP）；
4. 板子断电重上电（DHCP 只在启动/链路 up 时请求）；
5. 仍不行 → 上**串口**（PH2.0 4P 线）或串口看控制台，最快定位。

---

## 4. AI 如何接管板子（连接技术细节）

### 4.1 为什么不用 `ssh` 命令

AI 的 Bash/PowerShell 是**非交互**的：`ssh` 会停下来等输入密码，从而卡死。三条可行路径：

| 路径 | 是否可行 | 说明 |
|---|---|---|
| **paramiko（当前方案）** | ✅ 已用 | 纯 Python，密码可编程传入，能 exec / SFTP |
| SSH 密钥 | ✅ 可选 | 先 `ssh-copy-id` 式投放公钥，之后 `BatchMode` 免密。**注意密钥放 Windows 用户目录，路径含中文需注意** |
| `sshpass` | ❌ | Windows 上不好搞，不推荐 |

### 4.2 定位板子 IP 的三级策略

见 §0.2 ①（表格 + 代码）。补充两个事实：

- ICS 的 DHCP **按 MAC 分配**，所以重启后**大概率还是 `192.168.137.209`**；
- ARP 表条目会过期清空（实测断电后 `arp -a` 里 `192.168.137.x` 一条都不剩），**所以 L2 通常不如 L3 扫描可靠**；L3 并发扫 254 个 IP 的 22 端口约 2 秒，直接用它也行。

### 4.3 paramiko 最小模板（含必须的重试）

```python
import paramiko, time
ip, user, pwd = "192.168.137.209", "root", "123456"

c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
for i in range(6):                      # sshd 有轻微限速，首发常被打断，必须重试
    try:
        c.connect(ip, username=user, password=pwd, timeout=8,
                  allow_agent=False, look_for_keys=False, banner_timeout=10)
        break
    except Exception as e:
        print("retry", i, e); time.sleep(1.2)
else:
    raise SystemExit("SSH_FAIL")

def sh(cmd, t=60):
    i, o, e = c.exec_command(cmd, timeout=t)
    return o.read().decode(errors="replace"), e.read().decode(errors="replace")

print(sh("uname -a")[0])
c.close()
```

- 解释器：**`D:/python/python312/python.exe`**（系统 Python 3.12；工作区自带的 3.13 装了包也跑不到，别搞混）。
- 依赖：`pip install paramiko`（已装好）。

### 4.4 传文件（SFTP）

```python
sftp = c.open_sftp()
def ensure(d):                                   # 逐级建目录，已存在跳过
    cur = ""
    for part in d.strip("/").split("/"):
        cur += "/" + part
        try: sftp.stat(cur)
        except IOError: sftp.mkdir(cur)
ensure("/root/qt-app")
sftp.put("D:/it/实习/电卫士/qt-app/qt-app.pro", "/root/qt-app/qt-app.pro")
sftp.close()
```

上传清单：`qt-app.pro`、`qml.qrc`、`src/**`。**必须排除**：`build-qt5/`、`_shots/`、`*.o`、`moc_*`、`qrc_qml.cpp`、`.git`。

### 4.5 失败模式对照

| 报错 | 含义 | 处理 |
|---|---|---|
| `Connection refused` / 扫不到 | 板子没起 / 口插错 / ICS 挂 | §3.3 |
| `Error reading SSH protocol banner ... 10054` | sshd 限速打断握手 | 重试（模板已含） |
| `AuthenticationException` | 密码错 | `root/123456` |
| `Socket is closed` / 命令无输出 | 上一条命令里 `pkill -f` 把自己的 shell 杀了 | 改用 `pkill -x` |
| 命令卡住不返回 | 命令在等 stdin | 命令尾加 `< /dev/null` |

---

## 5. 让 HMI 跑起来（板子侧 + Windows 侧）

### 5.1 板子侧：以 VNC 模式启动

> **★ 2026-10-27 起已改为 systemd 开机自启**，正常情况**不需要手工拉起**——板子上电后 HMI 自己就起来、5900 自己就监听。手工命令只在"服务没起来/要临时换参数"时才用，见 **§5.4**。下面这段留作原理与应急。

```bash
cd /root/qt-app
pkill -x ddcj_terminal 2>/dev/null; sleep 1
setsid env QT_QPA_PLATFORM=vnc:size=600x1024 QT_QUICK_BACKEND=software \
       ./ddcj_terminal >/root/qt-app/run.log 2>&1 < /dev/null &
sleep 4
tail -5 /root/qt-app/run.log          # 期望: QVncServer created on port 5900
```

**三个必须知道的点**：

| 点 | 原因 |
|---|---|
| `QT_QUICK_BACKEND=software` **必须带** | VNC 平台插件没有 GPU 上下文，默认 scenegraph 后端会失败/黑屏 |
| `size=600x1024` | 我们的 HMI 是**竖屏 600×1024**（产品屏 1024×600 竖装） |
| `setsid` + `< /dev/null` | 让进程脱离 SSH 会话（断开不退出），且不抢 stdin |

> 等真屏到货后，把 `vnc:size=600x1024` 换成 **`eglfs`**（直接输出到 DSI），程序不用改。

### 5.2 Windows 侧：TightVNC Viewer（已装好）

**位置：`D:\软件\TightVNC\`**

| 文件 | 说明 |
|---|---|
| `tvnviewer.exe` | TightVNC Viewer 2.8.89，**单文件绿色版**，1,076,240 B |
| `连接开发板.bat` | 双击即连（内含 `set BOARD=<IP>` 与 `-port=5900`） |
| `tightvnc-license.txt` | 许可 |

命令行等价：
```
D:\软件\TightVNC\tvnviewer.exe -host=192.168.137.209 -port=5900
```

**为什么是"绿色解包"而不是常规安装**：`winget install GlavSoft.TightVNC` 报 **1618（另一个安装正在进行）**——Windows Installer 的 `_MSIExecute` 互斥量被一个 Console 会话的僵死 `msiexec` 占住，杀不掉（Services 会话的 `msiexec` 需管理员）。绕过办法：**从 MSI 里抽 CAB 再解包**（任意 MSI 通用的绿色提取招法）：

```bash
pip install olefile
python - <<'PY'
import olefile
ole = olefile.OleFileIO(r"D:\tmp\pkg\app.msi")
name, size = max((( "/".join(e), ole.get_size("/".join(e)) ) for e in ole.listdir()
                  if not "/".join(e).startswith('\x05')), key=lambda x: x[1])
open(r"D:\tmp\pkg\payload.cab", "wb").write(ole.openstream(name).read())
print(name, size)          # CAB 的 magic 应为 MSCF
PY
expand -F:* "D:\tmp\pkg\payload.cab" "D:\tmp\pkg\out"   # Windows 自带，不需要 7-Zip
```
> MSI 内部流名是编码过的（olefile 会显示成乱码汉字），不用管，**只按大小挑最大的流**即可。TightVNC viewer 是静态单文件，不需要附带 DLL；`tvnserverEXE` / `screenHooks*` / `sasDllFile` 都是服务端组件，viewer 用不到。

**两个限制**：

1. ⚠️ Qt 的 `libqvnc` **同一时刻只接 1 个客户端**——用户连上时 AI 抓不了屏，反之亦然。
2. ✅ 板子 IP **已改成静态 `192.168.137.209/24`**（§6.1），重启不再漂，`.bat` 不用改。只有在"换了网段/重刷固件"时才需要重新处理。

### 5.3 AI 侧截图（用户没连的时候）

```python
# D:/python/python312/python.exe，已装 vncdotool
from vncdotool import api
c = api.connect("192.168.137.209::5900"); c.captureScreen(r"C:\Users\blickwinkel\shot.png"); c.disconnect()
```

### 5.4 ★ HMI 开机自启（systemd service，已装好）

**板子上已建 `/etc/systemd/system/ddcj-hmi.service` 并 `enable`**，上电自动拉起 HMI（VNC 调试模式），不需要再 `setsid` 手工起。

```ini
[Unit]
Description=DD-CJ Terminal HMI (VNC debug mode, 600x1024)
After=network.target
Wants=network.target

[Service]
Type=simple
User=root
WorkingDirectory=/root/qt-app
Environment=HOME=/root
Environment=QT_QPA_PLATFORM=vnc:size=600x1024
Environment=QT_QUICK_BACKEND=software
ExecStart=/root/qt-app/ddcj_terminal
Restart=always
RestartSec=3
StandardOutput=append:/root/qt-app/run.log
StandardError=append:/root/qt-app/run.log

[Install]
WantedBy=multi-user.target
```

**常用操作**：

| 要干什么 | 命令 |
|---|---|
| 看状态（`active` + 有 MainPID 才算真跑） | `systemctl status ddcj-hmi --no-pager` / `systemctl is-active ddcj-hmi` / `systemctl show -p MainPID --value ddcj-hmi` |
| 重启（改完参数/改完时区后用） | `systemctl restart ddcj-hmi` |
| 停掉（AI 要手动跑一次抓屏时） | `systemctl stop ddcj-hmi` |
| 取消开机自启 | `systemctl disable --now ddcj-hmi` |
| 看日志 | `tail -20 /root/qt-app/run.log`（`append:` 追加，不会滚掉旧日志） |

**设计要点（为什么这么写）**：

| 项 | 原因 |
|---|---|
| `Restart=always` + `RestartSec=3` | 程序崩了 3 秒后自愈；即使手误 `pkill` 也会自动回来 |
| 三个 `Environment=` 全部落在 unit 里 | 不依赖登录 shell 的环境变量；`QT_QUICK_BACKEND=software` 少了会黑屏（§5.1） |
| `StandardOutput=append:` | systemd ≥240 才支持；本板 247 可用。比 `journal` 好排查，且不会滚掉 |
| `WantedBy=multi-user.target` | 不依赖图形会话，VNC 后端不需要 X |
| `HOME=/root` | 否则 `QStandardPaths` 找不到 `~/.local/share/DD-CJ Terminal/ddcj_history.db` |

**⚠️ 接真屏（DSI）时的收尾动作**——这一步别忘，否则 VNC 那套会一直占着：

1. 把 unit 里的 `Environment=QT_QPA_PLATFORM=vnc:size=600x1024` 改成 **`eglfs`**（真屏走 DRM/eglfs，不再需要 VNC 服务端）；
   ```bash
   sudo sed -i 's|^Environment=QT_QPA_PLATFORM=.*|Environment=QT_QPA_PLATFORM=eglfs|' /etc/systemd/system/ddcj-hmi.service
   sudo systemctl daemon-reload && sudo systemctl restart ddcj-hmi
   ```
2. 如果**量产固件**不需要 HMI 自启（由上层应用管理器/开机脚本统一管），直接 `systemctl disable --now ddcj-hmi` 并删掉 unit 文件；
3. 顺带确认 **lightdm**（板上有图形会话，占 tty1）不会跟 eglfs 抢 DRM —— eglfs 单独占 `/dev/dri/card0`，若冲突则 `systemctl disable lightdm`（开发板调试期已存在 lightdm，暂未冲突）。

---

## 6. 板子系统快照与已有改动（2026-10-27 实测）

```text
$ uname -a
Linux ztl 5.10.226 #55 SMP Mon Sep 21 17:25:15 CST 2026 aarch64 GNU/Linux

$ head -3 /etc/os-release
PRETTY_NAME="Debian GNU/Linux 11 (bullseye)"   VERSION_ID="11"

$ free -h                 # 总 1.9Gi / 可用 ~1.4Gi
$ df -h /
/dev/root  14G  3.8G  9.4G  29%  /            # 装完 Qt 开发包后
$ df -h /userdata
/dev/mmcblk0p6  28M  296K  27M  2%  /userdata  # 注意：只有 28M，别往里写数据！

$ nproc                   # 4

$ ip -br addr
lo     UNKNOWN  127.0.0.1/8
bond0  DOWN      can0  DOWN      eth0  DOWN
eth1   UP       192.168.137.209/24     # ← 生效的就是 eth1
wlan0  DOWN

$ for f in /sys/class/drm/card*/status; do echo "$f: $(cat $f)"; done
card0-DSI-1: connected            # DSI 已配好（物理屏未接）
card0-HDMI-A-1: disconnected
card0-Writeback-1: connected

$ ls /dev/dri                    # card0 card1 renderD128 renderD129
$ ls /usr/lib/aarch64-linux-gnu/qt5/plugins/platforms/
libqeglfs.so libqlinuxfb.so libqminimalegl.so libqminimal.so libqoffscreen.so libqvnc.so libqxcb.so
```

**SSH**：`OpenSSH_8.4p1 Debian-5+deb11u7`，`publickey,password`。

**已在板子上做的改动**：

| 改动 | 详情 |
|---|---|
| apt 源 | 由 `mirrors.ustc.edu.cn` 改为**清华主源**（去掉 security/backports），原文备份在 `/root/sources.list.bak*` |
| Qt 版本 | 显式锁在 **`5.15.2+dfsg-9+deb11u1`**（避开 security 源 404，见 §7） |
| 已装包 | `qtbase5-dev` `qtbase5-dev-tools` `qt5-qmake` `qtdeclarative5-dev` `qtquickcontrols2-5-dev` `libqt5sql5-sqlite` + 4 个 QML 模块 |
| 应用 | `/root/qt-app/`（源码 + `ddcj_terminal` aarch64 可执行 + `run.log`） |
| 数据库 | `~/.local/share/DD-CJ Terminal/ddcj_history.db`（在 `/` 分区，没问题） |
| **时区** | 原为 `Etc/UTC` → 已改 **`Asia/Shanghai`** 并用 Windows 当前时间 `date -s` 校准、`hwclock -w` 写入 RTC。**改后必须重启 HMI**，否则顶栏还显示旧时间。命令：`timedatectl set-timezone Asia/Shanghai && date -s 'YYYY-MM-DD HH:MM:SS' && hwclock -w` |
| **HMI 开机自启** | 新增 `/etc/systemd/system/ddcj-hmi.service` 并 `enable`（VNC 调试模式，`Restart=always`）。详见 **§5.4** |
| **静态 IP** | eth1（NetworkManager 连接 **「有线连接 2」**）由 DHCP 改 **manual**：`192.168.137.209/24` / 网关 `192.168.137.1` / DNS `192.168.137.1,8.8.8.8`。详见 **§6.1** |

**已装好的运行时/工具**：
```text
qmake                      -> /usr/bin/qmake (QMake 3.1, Qt 5.15.2)
SQLite 驱动                 -> .../plugins/sqldrivers/libqsqlite.so
QML Controls2              -> .../qml/QtQuick/Controls.2
```

> 板上**没有** `ss` / `netstat` / `lsof` / `file` / `7z` → 查端口用 `/proc/net/tcp`，查文件类型用 `head -c 4 | od -An -tx1`。

### 6.1 静态 IP（已做，含"改坏了自己回滚"的保护）

**为什么做**：DHCP 分来的地址会漂，一漂用户双击 `.bat` 就连不上、AI 每次也得重新扫。改成静态后 **IP 永远是 `192.168.137.209`**。

**板子的网络栈**（别搞错，用的是 NetworkManager 不是 `interfaces`）：
```text
PID 1 = systemd 247
NetworkManager = active / enabled        ← eth1 由它管
/etc/network/interfaces 只有一行 source  ← 里面没有任何 eth 配置，改了没用
连接名（中文）= 「有线连接 2」绑定 eth1；「有线连接 1」未绑定
```

**做法**（`nmcli`，改现有连接而不是新建）：
```bash
CON="有线连接 2"
nmcli con show "$CON" > /root/nm_eth1_backup.txt        # 先备份原配置
nmcli con mod "$CON" ipv4.method manual \
  ipv4.addresses 192.168.137.209/24 \
  ipv4.gateway 192.168.137.1 \
  ipv4.dns "192.168.137.1,8.8.8.8" \
  connection.autoconnect yes
nmcli con up "$CON"                                      # ← 这一步会断开 SSH，属正常
```

**⚠️ 改网络必须带"回滚守护"**（这是能远程安全改网络的关键，AI 请照抄）：改之前先在后台挂一个延时脚本，到点检查"预期 IP 在不在"，不在就自动退回 DHCP。否则配置写错一次，板子就失联（这块板子当时**既没屏也没串口**，失联等于要重刷）。

```bash
setsid sh -c 'sleep 150; if ! ip -4 -o addr show eth1 2>/dev/null | grep -q "192.168.137.209/24"; then
  nmcli con mod "有线连接 2" ipv4.method auto ipv4.addresses "" ipv4.gateway "" ipv4.dns ""
  nmcli con up "有线连接 2"
fi' </dev/null >/dev/null 2>&1 &
```

> **为什么判据是"IP 在不在"而不是"能不能 ping 通网关"**：Windows 防火墙默认拦 ICMP（ICS 那条网通常被当作"公用网络"），
> 网络明明是好的 `ping 192.168.137.1` 也会失败 → 用 ping 判活会**误回滚**。而"地址有没有配上"是纯本地事实，不会误判。

**验证**：
```bash
ip -4 -o addr show eth1        # 期望 192.168.137.209/24
ip route                       # 期望 default via 192.168.137.1 ... proto static   （注意是 static 不是 dhcp）
nmcli -f ipv4.method,ipv4.addresses,ipv4.gateway,ipv4.dns con show "有线连接 2"
getent hosts deb.debian.org    # 期望能解析（说明 ICS 的 DNS/上网仍通）
cat /root/net_change.log       # 改动记录；正常结尾应有 "OK ... static ip alive, watchdog exit"
```

**要退回 DHCP 时**：
```bash
nmcli con mod "有线连接 2" ipv4.method auto ipv4.addresses "" ipv4.gateway "" ipv4.dns ""
nmcli con up "有线连接 2"
```
> 原配置备份在 `/root/nm_eth1_backup.txt`（`nmcli con show` 全量输出）。

**副作用**：ICS 那边 `192.168.137.209` 不再由 DHCP 分配，所以**路由器/ICS 的 DHCP 租约表里看不到它**了——`arp -a` 仍能看到（板子会主动发 ARP），找板子时按 §0.2 ① 的 L1 直连即可。

---

## 7. apt 踩坑与修复（会反复遇到）

### 7.1 症状与根因

- **症状**：`apt-get install qtbase5-dev` 失败，报某个 `5.15.2+dfsg-9+deb11u2` 的 `.deb` **404**。
- **根因**：`debian-security` 源把 `qtbase` 运行时升到了 `+deb11u2`，但对应的 `-dev` 包在镜像里**已被下架**（索引还指着它）；而**主源只有 `+deb11u1`**，版本对不上 → 依赖解不开。

### 7.2 解法（已执行）

只留**主源 + updates**，把 qtbase 一整套**显式降到 `+deb11u1`**：

```bash
cat > /etc/apt/sources.list <<'EOF'
deb http://mirrors.tuna.tsinghua.edu.cn/debian bullseye main contrib
deb http://mirrors.tuna.tsinghua.edu.cn/debian bullseye-updates main contrib
EOF

VER=5.15.2+dfsg-9+deb11u1
apt-get update -qq
apt-get install -y --allow-downgrades \
  libqt5core5a=$VER libqt5dbus5=$VER libqt5gui5=$VER libqt5network5=$VER \
  libqt5opengl5=$VER libqt5widgets5=$VER libqt5sql5=$VER libqt5xml5=$VER \
  libqt5concurrent5=$VER libqt5test5=$VER libqt5printsupport5=$VER \
  qtbase5-dev=$VER qtbase5-dev-tools=$VER qt5-qmake=$VER qt5-qmake-bin=$VER \
  libqt5sql5-sqlite=$VER \
  qtdeclarative5-dev qtquickcontrols2-5-dev \
  qml-module-qtquick2 qml-module-qtquick-controls2 qml-module-qtquick-layouts qml-module-qtquick-window2
```
> 对开发板而言，降这一点安全补丁无影响。安装体积：qtbase5-dev ~15MB + qtdeclarative5-dev ~5MB + 其余 <1MB + apt 缓存 16MB ≈ **35MB**，可忽略。
> 装完可 `apt-get clean` 回收缓存。

---

## 8. qt-app 编译与部署

- `.pro`：`QT += quick qml quickcontrols2 sql`，`CONFIG += c++17`，`TARGET = ddcj_terminal`。
- QML：`QtQuick 2.15` / `QtQuick.Controls 2.15` / `QtQuick.Layouts 1.15` / `QtQuick.Window 2.15`。
- 目录：`qt-app/qt-app.pro` + `qt-app/qml.qrc` + `qt-app/src/{main.cpp, backend/backend.{h,cpp}, qml/**}`。

**板上原生编译**（推荐，简单）：
```bash
cd /root/qt-app
rm -f Makefile *.o moc_* qrc_qml.cpp
qmake && make -j4          # 约 1~2 分钟，4 核
ls -l ddcj_terminal        # 300KB 左右，ELF aarch64
```

**为什么不在电脑上编**：电脑编出的是 **x86**，板子是 **aarch64**，跑不了。要么板上原生编（当前做法），要么配 ARM 交叉工具链（更麻烦，量产才做）。

> 即便"只运行"，QML 程序也需要 `QtQuick.Controls2` 等 **QML 运行时模块** + **SQLite 驱动**——这些不是开发包，是运行必需，别误删。

---

## 9. 2G+16G 够不够（结论：够，开发板可代表产品）

- **同规格**：需求文档定的产品核心板 **DC-COY568B = RK3568 / 2GB+16GB**，与开发板一致 → 板上跑通即代表产品。
- **磁盘**：`/` 14G，装完 Qt 后**剩 9.4G**；开发包仅 ~35MB。录像按需求 **≤12 段 且 ≤6GB** 双上限，绰绰有余；SQLite 历史库很小。
- **内存**：1.9G / 可用 1.4G。QML HMI + Modbus 轮询 + SQLite + 2 路柜内 IPC（VPU/RGA 硬解）+ NPU 人脸（1 TOPS）为设计基线，2G 已按需求认可。
- **CPU**：4×A55，`make -j4` 够用。
- **吃空间的是录像，不是工具链**；量产不在板上编译（交叉编译 / 打进 rootfs）。

---

## 10. 坑清单速查表

| # | 坑 | 正确做法 |
|---|---|---|
| 1 | 电脑 HDMI 是**输出**口 | 想"看"板子画面只能：USB HDMI 采集卡 / VNC（当前用 VNC） |
| 2 | 调试口是 **PH2.0 2.0mm 4P**，2.54 杜邦插不进 | 买"PH2.0 4P 公头 → 2.54 杜邦母"转接线；**pin1 VCC 空着** |
| 3 | 板子两个网口，只有 `eth1` 有 IP | 插另一个口会亮灯但没地址 |
| 4 | 直连没 DHCP | 必须开 ICS（设在 **WiFi 那块**上，不是以太网） |
| 5 | 聊天里发 `ping` 会被替换成 `//ping/` | 用 `Test-Connection` 或纯 Python socket |
| 6 | `arp -a` 断电后**全清空** | 别依赖 ARP，直接并发扫 22 端口 |
| 7 | `/userdata` 只有 **28MB** | 数据写 `/` 下的目录 |
| 8 | `pkill -f ddcj_terminal` 会**杀掉自己的 shell** | 用 `pkill -x ddcj_terminal` |
| 9 | VNC 黑屏 | 必须 `QT_QUICK_BACKEND=software` |
| 10 | Qt VNC 只接 1 个客户端 | 用户和 AI 不要同时连 |
| 11 | 板上无 `ss`/`netstat`/`file`/`7z` | 查端口 `grep -i ':170C' /proc/net/tcp*` |
| 12 | sshd 首次握手常 10054 | 重试 6 次 |
| 13 | apt security 源 qtbase 404 | 降到 `+deb11u1`（§7） |
| 14 | 板子是 **12V**，产品板才 5V | 别拿错电源 |
| 15 | 板子 IP 是 DHCP，会漂 | 每次连接按 §0.2 ① 重新定位；变了同步改 `.bat` |
| 16 | 板子时区是 `Etc/UTC` → 界面时间差 8h | `timedatectl set-timezone Asia/Shanghai` + `date -s` 校准 + `hwclock -w`，**然后重启 HMI**（Qt 只在启动时取时区） |
| 17 | 想改网络配置却改了 `/etc/network/interfaces` | **无效**——eth1 由 **NetworkManager** 管，必须 `nmcli`；连接名是**中文**「有线连接 2」 |
| 18 | `pkill` 掉 HMI 后它自己又回来了 | 正常——`ddcj-hmi.service` 有 `Restart=always`；要停就 `systemctl stop ddcj-hmi` |
| 19 | 远程改 IP 把板子改失联（本板当时无屏无串口＝要重刷） | 改前先挂**延时回滚守护**，判据用"IP 在不在"不要用 ping（Windows 防火墙拦 ICMP）→ §6.1 |

---

## 11. 待办 / 未决

| 项 | 状态 | 说明 |
|---|---|---|
| `qt-app` 在板上编译跑通 | ✅ 2026-10-27 | aarch64 ELF，VNC 出画面 |
| Windows 侧 VNC 看图 | ✅ 2026-10-27 | `D:\软件\TightVNC` |
| **HMI 开机自启（systemd service）** | ✅ 2026-10-27 | `/etc/systemd/system/ddcj-hmi.service`，`enabled` + `Restart=always`。接真屏时把 `QT_QPA_PLATFORM` 由 `vnc:size=600x1024` 改 `eglfs`，或不需要自启时 `disable --now`（§5.4） |
| **板子 IP 固定** | ✅ 2026-10-27 | eth1（NM「有线连接 2」）改 static `192.168.137.209/24`，备份 `/root/nm_eth1_backup.txt`，改动日志 `/root/net_change.log`（§6.1） |
| **改掉弱密码 `root/123456`** | ⬜ 未做 | 联调可用，上线前必须改 + 建议密钥登录 |
| 7″ 屏点亮（40→50 转接板） | ⏳ 等硬件 | 到货后接 DSI，把 `vnc:size=...` 换成 `eglfs` |
| 摄像头（40→24 转接板） | ⏳ 等硬件 | GC2053，CSI 2-lane |
| **Modbus TCP 打通（PC 模拟从站）** | ✅ 2026-10-27 | 板侧真帧轮询（500ms 读 `0x0100` 起 48 字 / 2s 读 `0x0000` 起 60 字），断连置灰 + 2s 自动重连实测通过。代码与工具见 **`开发资料/modbus/`**（目录内 README 是入口） |
| **数据源切换** | ✅ 2026-10-27 | 环境变量 `DDCJ_MODBUS`：**未设置 = 量产默认 `rtu:/dev/ttyS1@115200`（启动打告警，防漏配）**；开发期替身须显式设 `DDCJ_MODBUS=192.168.137.1:5020`；`none`/`mock`=回内置 Mock。改 `systemctl edit ddcj-hmi`。（2026-12-09 / G-026 更正：原文“不设=连 192.168.137.1:5020”与代码相反） |
| RS485 ↔ GD32 主板 Modbus **RTU** 联调 | ⬜ 未做 | 板子 `/dev/ttyS1` 一侧（待接线确认）；只差 transport，`modbusclient.cpp` 末尾有补法 |
| 写操作闭环（0x06/0x05 真下发） | ⬜ 未做 | `ModbusManager::writeRegister/writeCoil` 已就绪，8 个控制槽仍是改本地变量 |
| 录像回放页 | ⬜ 未做 | app 侧功能 |

---

## 12. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-10-27 | 建立本文件：ICS 直连方案、板子 IP/账号、硬件状态、apt security 404 修复（降 `deb11u1`）、Qt 开发包与 QML 模块安装、2G+16G 评估、VNC 看图方案 |
| 2026-10-27 | 补 §7.1 Windows 侧 VNC 客户端（绿色解包绕过 winget 1618）、`连接开发板.bat`、板上实际启动/排障命令 |
| 2026-10-27 | **全文重构**：新增 **§0 断电重启恢复流程**（人 3 步 / AI 4 步 / 一键脚本 / 失败对照），按"每次重启必读"重排目录；补齐 IP 三级定位、SSH 失败模式、坑清单 15 条、待办表 |
| 2026-10-27 | **重启后实测复连成功**（板子断电→上电，IP 仍 `.209`，二进制与历史库都在）。发现**时区为 `Etc/UTC`**（界面时间差 8h）→ 已改 `Asia/Shanghai` + 校准 + 写 RTC；§0.2 ② 自检加 `date`，坑清单加 #16 |
| 2026-10-27 | **HMI 做成 systemd 开机自启**（§5.4 新增：unit 全文 + 启停命令 + 接真屏时改 `eglfs`/`disable` 的收尾动作）；**eth1 改静态 IP**（§6.1 新增：nmcli 做法 + **延时回滚守护** + 判据为何不用 ping）；§0.2 ③ 由"手工拉起"改为"确认服务在跑"；TL;DR、改动表、坑清单（+#17~#19）、待办表同步 |
| 2026-10-27 | **Modbus TCP 打通**：新增 `开发资料/modbus/`（模拟从站 + 寄存器映射表 + 联调记录 + 部署脚本）；新增 `qt-app/src/backend/modbusclient.{h,cpp}`（transport 抽象，TCP 已实现、RTU 预留）；重写 `ModbusManager`；`SwitchBoardModel` 加 `applyInfoBlock/applyConfigBlock` + `tick()` 双路径（真数据源下不造数）；修 `main.qml` 顶栏断连后不恢复 + 置灰改到 `StackView`(0.45)。板上一次编译通过，三态实测通过。**默认已改走真数据源**，不跑从站会显示"通信:中断"（设计如此） |
