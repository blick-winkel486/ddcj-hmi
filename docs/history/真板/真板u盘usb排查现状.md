# 真板 U 盘口（USB3_HOST1）不通 —— 排查现状

> **状态：已结案（2026-12-08）** —— 根因 = **`R54`（D− 串阻 2.2 Ω）虚焊/连锡**。重焊后空载 D+/D− 回 0 V、USB 事件归零；插 U 盘 `high-speed 480M` 枚举、`sda1` vfat 只读挂载成功。详见 §十。
> 对象：真板 `P1` U 盘口（`USB3_HOST1`，核心板 `U10` 231/232 脚）
> 过程：dts 修复（单 PHY + high-speed + 关挂起）已生效但空载仍误报 → 拆转接小板无效 → 重焊 `R54` 后恢复
> 位号口径：已统一为 **v2**（12-07 整理：正文 `U11.2xx` 全部改为 `U10.2xx`，47 µF 由 `C58` 改为 `C59`；真板 `U11` 是触摸座）
> 相关：`板端环境与外设接入基线.md` · `02_过渡阶段/模块设计/M7_USB.md` · `bsp/dts/ztl-YM568-linux.dts`

---

## 一、现象

| 操作 | 内核反应 |
|---|---|
| 插 U 盘 | **完全没有事件**（`lsblk` 无 `sd*`、`dmesg` 无 `new USB device`） |
| 插 USB 鼠标 | `new low-speed USB device` → `Device not responding to setup address` → `error -71`(EPROTO) → `unable to enumerate` |
| Type-C 口（`USB3_OTG0`） | 正常工作（烧录 + RNDIS 调试网口 + **ADB**；12-09 结案：`otg_mode` 曾被 `rc.local` 写成 `host`，见 `板端环境与外设接入基线.md` §9.9） |

U 盘本身是好的：插上后 `D+` 从 0 V 抬到 3.4 V（设备侧 1.5 kΩ 上拉生效），
说明**供电与上拉都正常，是主机侧没认**。

---

## 二、硬件链路（已核对，无异常）

```
供电   +5V_SYS ──[F2 PTC 0.75A]── +5V_USB ──┬── P1.4  (+5V)
                                             ├── C59 47µF ── GND
                                             └── D11.5 (VBUS 钳位)

DP     P1.2 ── D11.6 (I/O1) ══ D11.1 (I/O1) ── R53 2.2Ω ── U10.231  USB3_HOST1_DP
DM     P1.3 ── D11.4 (I/O2) ══ D11.3 (I/O2) ── R54 2.2Ω ── U10.232  USB3_HOST1_DM

P1 脚序：1=GND  2=DP  3=DM  4=+5V   （★ 与 USB-A 的 VBUS/D−/D+/GND 正好反向）
D11 = USBLC6-2SC6（SOT-23-6，pin5 夹在 pin4 / pin6 之间）
```

`D11` 是**串在信号路径里**的（I/O1 走 1↔6、I/O2 走 3↔4），拆掉它数据线即断开。

---

## 三、已确认的事实（都有证据）

| # | 事实 | 证据 |
|---|---|---|
| 1 | 模块 231/232 **确实**是 USB3_HOST1_DP/DM | 厂家 `DC-CY568-V01引脚定义.xlsx` 第 231/232 行，整组标注 "USB 3.0 HOST" |
| 2 | 控制器已起来且在 host 模式 | `/sys/kernel/debug/usb/fd000000.dwc3/mode` = `host`；`xhci-hcd.0.auto` 注册了 usb5(HS)/usb6(SS) |
| 3 | HS PHY 挂载正确 | `/sys/class/phy/phy-fe8a0000.usb2-phy.1/` 的 `consumer` = `platform:fd000000.dwc3` |
| 4 | PHY 没有被挂起 | `GUSB2PHYCFG(0) = 0x00101448`，bit8(SusPHY) = **0** |
| 5 | dwc3 会唤醒 PHY | `drivers/usb/dwc3/core.c:1068` `phy_power_on(dwc->usb2_generic_phy)` |
| 6 | **`phy_set_mode(HOST)` 对主机口是空操作** | `phy-rockchip-inno-usb2.c`：`rockchip_usb2phy_set_mode()` 首行 `if (rport->port_id != USB2PHY_PORT_OTG) return ret;` |
| 7 | 主机口在 probe 时被**主动挂起**，靠 `phy_power_on` 唤醒 | `rockchip_usb2phy_host_port_init()` 末尾：`property_enable(..., phy_sus, true); rport->suspended = true;` |
| 8 | 没有硬短路 | `D−↔VBUS` 0.3 MΩ · `D+↔VBUS` 1.5 MΩ · `D−↔GND` 0.32 MΩ（短路应为 <1 Ω，差 5 个数量级） |
| 9 | 232 脚没有虚焊 | `U10.232 ↔ R54.1` = 0.4 Ω |
| 10 | 网表接线没接反 | DP 走 I/O1、DM 走 I/O2，与 USB-A 座极性一致 |

---

## 四、★ 一条重要的判读纠正（避免后人重复踩坑）

**不能用 `D+/D−` 的直流电压判断 PHY 状态。**

| | ESD 的 VBUS 脚 | 空载数据线读数 |
|---|---|---|
| Type-C（`D12.5`） | `VBUS_OTG`，不插线 = **0 V** | **0 V** |
| U 盘口（`D11.5`） | `+5V_USB`，**常通 5 V** | **4.2 V** |

两者唯一**必然**的差别是 ESD 阵列 VBUS 脚有没有电。只要 VBUS 有电，阵列内部漏电
就会把**本来悬空**的数据线顶到 4 V 上下（万用表 10 MΩ 内阻分压）。

推论：

- 「4.2 V」只证明 VBUS 在，**不证明线被拉高**
- 「换新 D11 后 DP 也变成 4.2 V」**不说明任何问题**（换个元件改变了寄生环境而已）
- 真正该看的是"插设备时 PHY 有没有产生端口变化事件"（`USBSTS` 的 PCD 位），不是这个电压

> 参考：USB 中文网《USB2.0 D+/D− 静止态信号》——主机侧 15 kΩ 下拉、设备侧 1.5 kΩ 上拉；
> 差分线未被驱动时，万用表读数为"随机漂移值，毫无判别意义"。

### 4.1 ★ 4.2 V 是怎么来的（含"为什么两根线数值相同"）

**先说结论：4.2 V 不是"被拉上去"的，是"被钳住"的。**

反推一下"纯漏电 + 分压"能不能解释：

| 漏电电阻 | 万用表 10 MΩ 时的读数 |
|---|---|
| 300 kΩ（实测值） | 5 × 10 / 10.3 = **4.85 V** ✗ |
| 1 MΩ | 4.55 V ✗ |
| 1.9 MΩ | 4.2 V ✓（但实测是 0.3 MΩ，对不上） |

而且**两根线不可能刚好漏得一样多**。所以纯漏电说不通。

真正的机理是一条自洽链：

```
① 主机口的 15 kΩ 下拉没生效          → 数据线高阻（悬空）
② ESD 阵列 VBUS(5 V) 侧有微弱漏电     → 把悬空节点往上充
③ 电压涨到 ~4.0 V 时，PHY 引脚内部
   到 3.3 V 轨的 ESD 二极管开始导通    → 被钳住
④ 稳定在 3.3 + 0.7~0.9 = 4.2 V
```

数值对得上：**4.2 ≈ 3.3 V（PHY 的 IO 电源）+ 0.7~0.9 V（二极管压降）**。

**这条最有力的一点**：两根线的钳位点是**同一个 3.3 V 轨**，所以必然读到**完全相同的值** —
这正好解释"DP、DM 都 4.2 V"。两次独立漏电碰巧相等是极小概率，被同一结构钳住是必然。

三件事同时被解释：

| 现象 | 解释 |
|---|---|
| Type-C 读 0 V | `D12.5` 没接 VBUS，**没有电荷源**把节点充上去 |
| 插 U 盘后 D+ 变 3.4 V | 设备 1.5 kΩ 上拉是**低阻源**，压过这点漏电 |
| 断电测电阻全是 MΩ | 那点漏电是**工作状态下的反向漏电**，断电根本测不出来 |

**⇒ 4.2 V 这个读数本身就在说明：这个口的 15 kΩ 下拉没在工作。**（网表级逐节点解释见 §10.4）

而这直接指向 `phy_sus`：`host_port_init` 在 probe 时主动把端口挂起，靠 `phy_power_on` 唤醒；
一旦运行时挂起（`usb5` 曾 `runtime_status=suspended`），`phy_power_off` 会再置 `phy_sus=1`，
下拉又没了——**端口睡下去 → 下拉消失 → 插设备发现不了 → 更不会醒**，形成闭环。

这也是为什么第 7 步先加了 `usbcore.autosuspend=-1`。


---

## 五、已排除的假设

| 假设 | 否证依据 |
|---|---|
| DP/DM 接反 | 网表 + 厂家 xlsx 双证，DP→DP、DM→DM |
| 控制器没起来 | `mode=host`，xhci 已注册 |
| PHY 没挂上 / 没上电 | consumer 链路在，`runtime_status=active` |
| 数据线硬短路 | 电阻全 MΩ 级，且 VCC 仍是干净 5.0 V |
| 232 脚虚焊 | 0.4 Ω 通路 |
| D11 型号错 / 装反 | 装反会把 VCC 短到 GND（5 V 会塌），实际没有 |
| `phy-supply` 缺失 | 驱动**根本不用** `phy-supply`，只查 `vbus`（`devm_regulator_get_optional(..., "vbus")`） |

⚠ **仍存疑但未排除**：`usbcore.autosuspend = 2`，`usb5` 曾出现 `runtime_status = suspended`。
手动 `echo on > /sys/bus/usb/devices/usb5/power/control` 后读数未变——但按第四节，读数
本来就不可靠，**该假设只能靠"插设备看是否枚举"来验证，不能靠电压**。

---

## 六、★ 关键差异（当前最强根因候选）

### 6.1 开发板能通、真板不通：**走的根本不是同一个控制器**

| | U 盘口走的控制器 | 模块引脚 |
|---|---|---|
| **开发板 DC-YM568** | `USB2_HOST2`（纯 EHCI/OHCI） | **99 / 100** |
| **真板（v2 之后）** | `USB3_HOST1` 的 HS 通道（dwc3） | **231 / 232** |

`M7_USB.md` 里遗留的旧接线仍是 `U1.100 USB2_HOST2_DP`，而 `bsp/dts` 注释写明
「2026-11-12 v2：U 盘口从 USB2_HOST2（99/100）改到 USB3_HOST1（231/232）」。

**⇒ 这个口换过控制器，而新路径从未在真板上验证过。**
"开发板能跑通"只能证明**模块的 USB 功能正常**，不能证明**这条新路径可用**。

### 6.2 dtsi 默认挂双 PHY，而 USB2-only 口应挂单 PHY

`rk3568.dtsi` 里 `usbhost_dwc3` 的默认值：

```dts
phys = <&u2phy0_host>, <&combphy1_usq PHY_TYPE_USB3>;
phy-names = "usb2-phy", "usb3-phy";
```

定昌官方 **EVB6**（同为 USB2-only 口）专门覆盖成：

```dts
/* rk3568-evb6-ddr3-v10.dtsi:402 */
&usbhost_dwc3 {
	phys = <&u2phy0_host>;
	phy-names = "usb2-phy";
	maximum-speed = "high-speed";
	status = "okay";
};
```

我们的 dts 只写了 `status = "okay"`，**继承了双 PHY**；并且为了满足 PHY 引用，
把 `combphy1_usq` 也置成 `okay`——**这是绕过引用报错，不是解决根因**。
本板 SS 对（227~230）根本没接。

---

## 七、下一步（按顺序）

| # | 动作 | 预期 | 成本 |
|---|---|---|---|
| 1 | 改 dts 为 EVB6 口径（单 PHY + `maximum-speed="high-speed"`，`combphy1_usq` 回 `disabled`）→ 重打 `boot.img` | 若 U 盘能枚举 → 结案 | 烧 boot 约 10 s |
| 2 | 若 1 无效：在 bootargs 加 `usbcore.autosuspend=-1` | 排除自动挂起 | 同上 |
| 3 | 若 1、2 都无效：把口改回 `USB2_HOST2`（开发板已验证） | 功能可用但**需改 PCB 走线** | 改板 |

**软件侧前提**：`bsp/dts` 与内核树两份 dts 必须同步改（内核树在
`kernel/arch/arm64/boot/dts/rockchip/ztl-YM568-linux.dts`，编译用的是这份）。

### 7.1 第 1、2 步已合并产出（2026-12-04 21:31）

```
D:\rk-firmware\boot-20261204-usbhost1-fix.img
38,474,240 B   md5 a37ef47786b75d8d0593e9b9357c178d
```

一个镜像里同时含两项改动，烧一次即可：

| # | 改动 | dtb 反查结果 |
|---|---|---|
| 1 | `usbhost_dwc3` 改单 PHY + 限速 | `dr_mode=host` · `phys` 只剩一个 phandle · `phy-names="usb2-phy"` · `maximum-speed="high-speed"` |
| 2 | `combphy1_usq` 回 disabled | `phy@fe830000` = `disabled` |
| 3 | bootargs 关掉 usbcore 自动挂起 | `... rootwait **usbcore.autosuspend=-1**`（earlycon/console/root 均保留） |

> ⚠ 改 bootargs 是**整条重写**，`rk3568-linux.dtsi` 里的 `earlycon / console / root=PARTUUID` 必须原样带上，
> 否则开机没有串口日志、也挂不上根分区。

烧写只动 boot 分区，rootfs 不变；若验证失败，重烧 v7 的 boot 或整包即可回退。


---

## 八、给下一版硬件设计的结论

1. **U 盘口不应走 USB3_HOST1 的 HS 通道**。若确实要 USB3，就把 SS 对（227~230）一起接上并保留双 PHY；
   若只做 USB2.0，**直接用 `USB2_HOST2`（99/100）**——开发板已验证，且是纯 EHCI/OHCI，路径最短、风险最低。
2. **`P1` 用 XH2.54 4P 排针引出 U 盘口，对 USB2.0 高速信号不友好**（无差分阻抗控制、需转接线）。
   量产建议改成板上直插 USB-A 座，或至少把排线控制在 5 cm 内并用屏蔽线。
3. 装配**不要用空载 `D+/D−` 电压给 PHY 定性**（第四节：读数无判别意义）；空载电压只用于筛连锡/漏电。
   真正的装配判据是**插设备后是否产生 PCD 端口变化事件**（`USBSTS` 的 PCD 位 / `dmesg` 枚举）。
4. `D11 USBLC6-2SC6` 的 `pin5(VBUS)` 夹在 `pin4(D−)/pin6(D+)` 之间，**手工烙铁极易连锡**，
   焊后需显微镜检查，建议改锡膏 + 热风。

---

## 九、附：测量记录（2026-12-04 实测）

| 条件 | VBUS | D+ | D− | 备注 |
|---|---|---|---|---|
| 空载（旧 D11） | 5.0 V | 0 V | 4.2 V | |
| 空载（换新 D11 后） | 5.0 V | 4.2 V | 4.2 V | 见第四节：读数不可用于定性 |
| 插 U 盘 | 5.0 V | 3.4 V | 4.2 V | D+ 上拉生效 ⇒ 设备活着 |
| 断电阻值 | — | 1.5 MΩ（D+↔VBUS） | 0.3 MΩ（D−↔VBUS）· 0.32 MΩ（D−↔GND） | 全高阻，无短路 |

寄存器快照（`/sys/kernel/debug/usb/fd000000.dwc3/`）：

```
mode           = host
GUSB2PHYCFG(0) = 0x00101448   （bit8 SusPHY = 0，PHY 未挂起）
GCTL           = 0x30c11004
USBCMD         = 0x00000005   （Run/Stop=1）
```

> ⚠ 纠正：`/sys/kernel/debug/usb/fd000000.dwc3/` 下实际只有 `link_state` / `lsp_dump` / `mode` / `regdump` / `testmode`，
> **没有 `USBSTS` / `USBCMD` 文件**；上面的 `USBSTS=0` 是从 `regdump` 里读的，不能单独作为“无端口变化”的证据。
> 真正的判据是 §十 的空载/插盘 dmesg。

---

## 十、结案（2026-12-08 实测）

### 10.1 根因

**`R54`（D− 串阻 2.2 Ω）虚焊/连锡**。重焊后：

- 空载 **D+ = 0 V、D− = 0 V**（此前 4.2 V）；
- 断电重上电后，**空载 dmesg 的 `usb 5-1` 事件 = 0 次**（此前每次启动 4 次 `new full-speed` + `-71` + `unable to enumerate`）。

### 10.2 排除过程（按时间）

| 步骤 | 结果 | 结论 |
|---|---|---|
| 烧 `boot-20261204-usbhost1-fix.img`（只 boot 分区） | 分区前 38,474,240 B md5 = `a37ef477…`；`phy-names=usb2-phy`、`maximum-speed=high-speed`、cmdline 含 `autosuspend=-1` | dts 修复已生效 |
| 空载复测 | 仍 4 次 `new full-speed → -71` | **dts 不是根因** |
| 拆掉 `P1` 转接小板/排线 | 仍 4 次 | 小板/排线排除 |
| 重焊 `R54` | 空载 D+/D− 回 0 V；启动 USB 事件 0 次 | **根因锁定 R54** |
| 装回小板 + 插 U 盘 | `new high-speed USB device`（048d:04d2）、`sda` 117 GiB、`sda1` vfat 只读挂载可读 | **功能通，结案** |

### 10.3 当前判据与教训

- **判据**：空载 dmesg 无 `usb 5-1` 事件；插盘后 `lsusb -t` 为 **480M Mass Storage**、`lsblk` 出现 `sda1`。
- **教训**：空载就在报 `new device` 时，先怀疑 D+/D− 串阻虚焊/连锡，不要只盯 dts。
- **4.2 V 的定性**：它确实是外部上拉/钳位的结果，但本案例里 **R54 虚焊** 就足以产生；不能只凭数值去猜 D11。
- **遗留**：应用层「文件管理 → 导出到 U 盘」的真板 md5 复验还没做（硬件通路已通）。
### 10.4 为什么"一根虚焊"会让 D+ / D− 都读到 4.2 V（网表级解释）

先把网表里的真实连接摆出来（v2 真板网表）：

```
U10.231 ──USB3_HOST1_DP── R53.1 │ R53.2 ──AUTO_D11_1── D11.1
                                                      D11.1 ⇄ D11.6（芯片内部直通）
                                                      D11.6 ──USB_A_DP── P1.2
U10.232 ──USB3_HOST1_DM── R54.1 │ R54.2 ──AUTO_D11_3── D11.3
                                                      D11.3 ⇄ D11.4（内部直通）
                                                      D11.4 ──USB_A_DM── P1.3
D11.5 ──+5V_USB── P1.4        D11.2 ── GND
```

`D11` = USBLC6-2SC6（双路 ESD）：每个 I/O 都有一个到 `VBUS` 的上钳位二极管、一个到 `GND` 的下钳位二极管。
注意 **R53 / R54 都是串联 2.2 Ω，不是下拉电阻**。

**① R54 虚焊 = 把 D− 切成两段悬空**

`R54` 一虚焊，D− 就分成：

- PHY 段：`U10.232` + `R54.1`；
- 座子段：`R54.2` + `D11.3/4` + `P1.3`。

两段都变成"只连一个器件"的高阻节点。悬空节点没有确定电平，**任何微安级漏电都能把它慢慢充上去**。

**② 悬空节点是被"钳"在 4.2 V，不是被"分压"到 4.2 V**

两个电荷源，数值刚好都落在 4.2 V：

| 路径 | 算式 | 结果 |
|---|---|---|
| `D11.5`(VBUS 5 V) 的微弱反向漏电把节点往上充，碰到 PHY 引脚到 **3.3 V 轨**的 ESD 二极管导通 | 3.3 + 0.7~0.9 | **4.2 V** |
| 座子段里，`D11` 的 I/O→VBUS 二极管反向漏电把节点从 5 V 往下拉 | 5.0 − 0.8 | **4.2 V** |

所以 4.2 V 只是「**悬空 + 有微弱注入 + 被某个 PN 结接住**」的指纹，**不能区分是 R54 虚焊、D11 连锡还是 PHY 下拉失效** —— 三者都能给出同一个读数。

**③ 为什么 D+ 也是 4.2 V（R54 管不到 D+）**

D+ 走独立的 `R53`，R54 虚焊不会直接断开它。它当时也读 4.2 V，说明 **D+ 侧同时存在另一个“悬空”条件**：

- 当时板上跑的是 11-27 旧 boot（双 PHY、未关运行时挂起）。PHY 一旦 `phy_sus=1`，内部 15 kΩ 下拉被关掉，D+ 在 PHY 侧就等效悬空，被同一个 3.3 V 轨钳到 4.2 V；
- 或者 `R53` 与 `R54` 同批焊接不良（两颗都是 0603 / 2.2 Ω，位置相邻）。

现有数据不能把这两者拆开，但**不影响结案**：R54 是 D− 的决定性故障，D+ 的 4.2 V 是伴随现象。

**④ 为什么重焊 R54 + 烧 fix 后两根都回 0 V**

- 重焊 `R54` → D− 重新接回 PHY，15 kΩ 下拉把 D− 拉回 0 V；
- 烧入修复 dts（单 PHY + `autosuspend=-1`）→ PHY 不再被运行时挂起，D+ 的下拉恢复 → 0 V。

两件事各修一半，合起来才是两根都 0 V。

**⑤ 主机为什么“看见一个假的全速设备”**

全速设备靠 **D+ 上拉 1.5 kΩ 到 3.0~3.6 V** 宣告自己。D+ 被钳在 4.2 V，主机虽偏高但仍判为“有设备连接”，
于是复位、读设备描述符；线上没有真实设备应答，于是一路 `-71` / `device not responding` / `unable to enumerate`。
重焊后 D+ 回 0 V，主机判定“端口空”，日志立刻干净。

**⑥ 一句话**

> 虚焊不是"把 5 V 直接短到数据线"，而是**把数据线从 PHY 上摘下来变成悬空**；悬空节点被 ESD/VBUS 的微安级漏电充到 4.2 V，主机就把这段悬空当成设备。两根都 4.2 V，是因为它们最后都被**同一个 3.3 V 轨**接住，而不是因为两根线互相漏电。
