# 烧录工具使用说明（RK3568）

> 这个目录里的东西是**进下载模式 + 烧写镜像**的唯一通道。
> 下面每一条都是从板上实测/源码里抠出来的，**照做就行，别凭"一般经验"改**。

---

## ⚡ 30 秒速查卡（要进 MASKROM 就看这一段）

```
① 板子断电（拔 DC，指示灯全灭）
② powershell -ExecutionPolicy Bypass -File serial_hotkey.ps1 -Com COM3
   （默认 Ctrl+B，150 秒窗口，每 80ms 一次）
③ 脚本打印 "Precheck OK: serial is silent" → 再打印 "NOW APPLY POWER"
④ 这时才给板子上电
⑤ 成功标志（两处都要看）：
   串口：  SPL Hotkey: ctrl+b
           ctrl+b: Bootrom download!
   PC：   Rockusb Device / USB\VID_2207&PID_350A
⑥ 打开 RKDevTool.exe，底部显示「发现一个 MASKROM 设备」
```

**一句话记法：断电 → 跑脚本 → 等提示 → 上电。顺序错了就白搞。**

---

## ★ 实测成功记录（2026-11-04 09:32，可复现）

完整时序（这次一次就中，全程约 25 秒）：

| 时刻 | 动作 | 现象 |
|---|---|---|
| 09:31:05 | 板子拔 DC | 串口完全静默 |
| 09:31:08 | 启动脚本 `-Key CtrlB -Seconds 150` | `Precheck OK: serial is silent, board is powered off` |
| 09:31:08 | 脚本开始每 80ms 发 `0x02` | `Sending 0x02 every 80 ms ...` / `*** NOW APPLY POWER ***` |
| 09:31:52 | **上电** | — |
| 09:31:5x | SPL 启动 | `DDR 03ea844c5d typ 24/09/03-10:42:57,fwver: v1.23` …（一堆 DDR 训练日志） |
| 09:32:0x | **热键命中** | `U-Boot SPL 2017.09-g606f72bd97a-240527 #lxh (May 30 2024 - 16:08:15), fwver: v1.14`<br>`SPL Hotkey: ctrl+b`<br>`ctrl+b: Bootrom download!` |
| 09:32:02 | PC 认到设备 | `Rockusb Device` / `USB\VID_2207&PID_350A\5&155735EE&0&1` / `Status: OK` |

**注意**：进 MASKROM 后串口就**不再有任何输出**（BootROM 不打印），这是正常现象，不是失败。

---

## ⛔ 四个踩过的坑（每一个都真实发生过，别再踩）

| # | 错误做法 | 后果 | 正确做法 |
|---|---|---|---|
| 1 | **板子还在跑 Linux 就发键** | 串口 `ttyFIQ0` 是控制台，灌 `0x04` 直接 `Kernel panic - Attempted to kill init! exitcode=0x0000000b`，**板子卡死只能断电** | 必须**真断电**（串口静默）。脚本有预检，收到字符就 exit 2 |
| 2 | **用 `Ctrl+D` 代替 `Ctrl+B`** | 依赖 OTG VBUS>0，开发板是 A 型母座检测不到 → 只进 recovery，RKDevTool 永远看不到 | 用 **`Ctrl+B`**，它走 SPL `brom_download()`，不看 VBUS |
| 3 | **先上电再按键** | 热键窗口只有 0.5~1.5 秒，按的时候 SPL 早过了 | **先跑脚本**，让字符上电前就躺在 FIFO 里 |
| 4 | **用编辑器/Write 工具存 `.ps1`（UTF-8 无 BOM）** | PowerShell 5.1 按 ANSI 读，中文注释变乱码 → 引号/反引号边界破坏 → `表达式或语句中包含意外的标记` 一堆语法错 | **本脚本必须保持纯 ASCII**（注释写英文），中文说明放本 README |

> 补充坑 5：**软重启 + 连发热键也不行**。`reboot` 关机途中被灌 EOF 同样会 panic（2026-11-04 试过）。

---

## 一、目录内容

| 文件 / 目录 | 作用 |
|---|---|
| `DriverAssitant_v5.13/DriverInstall.exe` | Rockchip USB 驱动（**第一次必装，管理员运行**） |
| `RKDevTool_Release_v3.36/RKDevTool.exe` | 烧写工具（**走 USB Rockusb 协议，不走串口**） |
| `serial_hotkey.ps1` | 串口热键发送器（让板子进下载模式） |

---

## 二、★★★ 两个热键走完全不同的路，别搞混 ★★★

| 热键 | 字节 | 触发点 | 依赖 | 结果 |
|---|---|---|---|---|
| **Ctrl+B** | `0x02` | **SPL 阶段** `spl.c → brom_download()` | **无依赖**，直接写寄存器 + 复位进 BootROM | ✅ **MASKROM**，PC 出现 `VID_2207&PID_350A`，RKDevTool 显示「发现一个 MASKROM 设备」 |
| Ctrl+D | `0x04` | U-Boot `setup_download_mode()` | **需要 OTG 检测到 VBUS > 0** | vbus=0 时只进 `recovery`，**RKDevTool 永远看不到** |
| Ctrl+A | `0x01` | SPL / U-Boot | 无 | 进 U-Boot 命令行（调试用） |

### 为什么默认用 Ctrl+B

源码依据（`u-boot/arch/arm/mach-rockchip/boot_rkimg.c`）：

```c
vbus = rockchip_u2phy_vbus_detect();
if (vbus > 0) { run_command("download", 0); }        // 进 rockusb
else { printf("entering recovery mode!\n"); ... }    // 进 recovery
```

开发板是 **A 型 USB 母座**、OTG 口 VBUS 检测不到 → 串口会打出
`download hotkey pressed... entering recovery mode!`，**Ctrl+D 白按**。

而 Ctrl+B 走 `spl.c` 的 `brom_download()`：
```c
if (gd->console_evt == 0x02) { writel(BOOT_BROM_DOWNLOAD, BOOT_MODE_REG); do_reset(...); }
```
**不看 VBUS，直接复位进 BootROM**，所以最可靠。

> 2026-10-30 实测：串口打 `SPL Hotkey: ctrl+b.` + `ctrl+b: Bootrom download!.`
> → PC 出现 `VID_2207&PID_350A` / Rockusb Device / Status OK → RKDevTool「发现一个 MASKROM 设备」。

---

## 三、★★★ 安全铁律：绝不能往"运行中的板子"灌 0x04 ★★★

`2026-11-04 09:22 事故实录`：板子在正常关机（`reboot`）过程中，
脚本仍每 100 ms 往串口写 `0x04`（终端 EOF），结果：

```
[  OK  ] Stopped target Network ...
---[ end Kernel panic - not syncing: Attempted to kill init! exitcode=0x0000000b ]---
```

**原因**：`ttyFIQ0` 串口同时是 **printk 控制台 + getty shell + systemd 日志出口**。
持续灌 EOF 会把 init 打崩，板子**卡死不自恢复**，只能断电。

**所以**：
- ✅ 只在 **板子断电、串口完全静默** 的窗口里发键
- ❌ 绝不在板子跑 Linux 时发任何控制字符（`0x01/0x02/0x04` 都不行）
- 脚本已内置**预检**：开场静默监听 3 秒，**只要收到任何字符就拒绝发送并退出**（exit 2）

---

## 四、标准操作步骤（Ctrl+B 进 MASKROM）

```
1. 装驱动（只需一次）
   管理员运行 DriverAssitant_v5.13\DriverInstall.exe

2. 接线（J9502，4pin PH2.0，必须用 PH2.0 转 2.54 转接线，禁止杜邦强插）
   板 pin1 VCC_3V3  ──✗ 不接（永远不接，会烧 USB-TTL 的 LDO）
   板 pin2 TX       ──→ 模块 RXD
   板 pin3 RX       ──→ 模块 TXD
   板 pin4 GND      ──→ 模块 GND
   波特率 1500000（不是 115200）

3. 给板子断电（拔 DC），等指示灯全灭

4. 跑脚本（它会预检，发现串口静默才继续）
   powershell -ExecutionPolicy Bypass -File serial_hotkey.ps1 -Com COM3
   （默认就是 Ctrl+B，90 秒窗口）

5. 看到 ">>> NOW APPLY POWER <<<" 后再上电

6. 验收：
   · 串口出现  SPL Hotkey: ctrl+b.
              ctrl+b: Bootrom download!
   · PC 设备管理器出现 Rockusb Device / VID_2207&PID_350A
   · RKDevTool 底部显示「发现一个 MASKROM 设备」
```

**窗口只有 0.5~1.5 秒**（`board_debug_init()` 里 `tstc()` 非阻塞），
所以字符必须**在上电前就已经躺在串口缓冲里** —— 这就是"先跑脚本再上电"的原因，
不是"先上电再按键"。

---

## 五、进了 MASKROM 之后能做什么

| 动作 | RKDevTool 页签 | 说明 |
|---|---|---|
| 单烧 boot.img | 「下载镜像」 | 只换内核，最快，不动其它分区 |
| 整包升级 | 「升级固件」 | 烧 `update.img`（会覆盖全盘） |
| 擦除 Flash | 「高级功能」 | **慎用**，擦完必须烧整包 |
| 看分区表 | 「高级功能 → 设备分区表」 | 板上真实 GPT 分区 |

> ⚠ **MASKROM 是 BootROM 内置的，不依赖 eMMC 里任何东西**。
> 空片也能进、砖了也能进 —— 这是最后一条退路，比 rockusb / RECOVERY 键都可靠。

---

## 六、备用救援路径（MASKROM 都进不去时）

| 路径 | 前提 | 说明 |
|---|---|---|
| U-Boot 命令行 `ext4load + mmc write` | U-Boot 还活着、能按 Ctrl+A 进去 | 2026-11-02 用它救回过一次（dtb hash 校验失败） |
| SD 卡升级 | U-Boot 支持 `rockchip_cram` | 未验 |

---

## 七、相关文档

| 要查什么 | 看哪份 |
|---|---|
| 烧录/镜像全流程、五种外设就绪清单 | `docs/history/开发板/镜像烧录与外设就绪清单.md` |
| 分区表、boot.img 格式、四条软重启路全废 | `.workbuddy/memory/topics/03-烧录与救砖.md` |
| 走 MASKROM 第一步要备份什么 | 同上 + 整包镜像 `D:\rk-firmware\firmware-custom-20261104-1036.img`（`_backup_20261104/` 已于 11-27 删除） |

---

*本文件 2026-11-04 建。起因：Ctrl+D 连发 180 秒既没进下载模式、又把板子打到 kernel panic —— 两个错都是因为关键操作没写在人能看见的地方。*
