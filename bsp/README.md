# BSP 板级改动集（`bsp/`）

> **用途**：最终产品 = **核心板 DC-COY568B + 自画底板**，镜像是**我方用 SDK 自己打包**的。
> 本目录把我们相对 RK 原厂 SDK 的**全部板级改动**集中存放，SDK 重装/换机器时一键还原。
>
> **基准 SDK**：`rk356x-linux-20260613`（解压后位于 WSL `/home/<user>/proj/rk356x-linux`）

---

## 一、目录内容

| 路径 | 对应 SDK 里的位置 | 作用 |
|---|---|---|
| `dts/ztl-YM568-linux.dts` | `kernel/arch/arm64/boot/dts/rockchip/` | **板级设备树**（触摸 / 摄像头 / 屏 / IO 域全部覆盖在这里） |
| **`dts/panel-mx070ws115-a0.dtsi`** | 同目录（由 ztl-YM568-linux.dts `#include`） | **屏的 panel 节点**：屏厂原始 init code 转成的 `panel-init-sequence` + 时序 + DSI 链路（2026-11-03 新增） |
| `configs/ztl_YM568_linux_defconfig` | `kernel/arch/arm64/configs/` | 内核配置（已加 `CONFIG_VIDEO_GC2053=y`） |
| `scripts/mk-rootfs.sh` | `device/rockchip/common/scripts/` | 环境适配：有现成 `linaro-rootfs.img` 时跳过 debian 检查 |
| **`scripts/make-custom-rootfs.py`** | — | **把定制内容写进 ext4 rootfs 镜像**（不需要 root/mount，用 debugfs）。见 §五 |
| **`rootfs-payload/`** | — | **白名单源料**（2026-11-20 新增）：进镜像的 735 个文件**只从这里来**，运行数据/日志/中间件一个字节都不进 |
| **`scripts/assemble-rootfs-stage.sh`** | — | **白名单组装 + 审计**（2026-11-20 新增）：缺料立即报错、组装后拦 `.log`/`.o`/`moc_*`/源码/调试工具 |
| `scripts/apply.sh` | — | 一键把上面文件部署回 SDK |

**原则：不修改 RK 公共 dtsi**（`rk3568-evb1-ddr4-v10.dtsi`、`rk3568-pinctrl.dtsi` 等保持原样），
所有板级差异只写在 `ztl-YM568-linux.dts` 的覆盖块里。这样升级 SDK 时冲突面最小。

---

## 二、恢复到新 SDK

```bash
# 在 WSL 里，参数是 SDK 根目录
bash bsp/scripts/apply.sh /home/<user>/proj/rk356x-linux

# 然后完整打包（会重新生成 boot.img / rootfs / update.img）
cd /home/<user>/proj/rk356x-linux && ./build.sh
```

只改内核时用增量：

```bash
./build.sh kernel            # 只重编 boot.img，约 1 分钟
```

---

## 三、板级 dts 里都改了什么（关键项）

### 3.1 触摸 GT911（i2c-1）

```dts
&i2c1 {
    gt1x@14 {
        compatible = "goodix,gt9xx";      // 内核只编了 GT9XX，不是 GT1X
        reg = <0x5d>;                     // 实测地址 0x5D，不是默认 0x14
        status = "okay";
        reset-gpio = <&gpio0 RK_PB6 GPIO_ACTIVE_HIGH>;
        touch-gpio = <&gpio0 RK_PB5 0>;
        max-x = <1024>;  max-y = <600>;  tp-size = <911>;
        tp-supply = <&vcc_3v3>;
    };
};
```

> 驱动认的属性名是 **`reset-gpio` / `touch-gpio`**（不是 gt1x 的 `goodix,rst-gpio` / `goodix,irq-gpio`）。
> 中断实际是 **Edge（下降沿）**，因为 `touch-gpio` 的 flags 是 0。

### 3.2 摄像头 GC2053（i2c-4，地址 0x37）

```dts
&i2c4 {
    clock-frequency = <100000>;           // 杜邦线接法下降速，提高容错

    gc8034@37 {
        compatible = "galaxycore,gc2053"; // 借 gc8034 节点的全部 pinctrl/clocks（同为 0x37）
        status = "okay";
        pinctrl-names = "rockchip,camera_default", "rockchip,camera_sleep";
        pinctrl-0 = <&cif_clk>;           // = GPIO4_C0 = CSI 座 IR_MCLK0
        pinctrl-1 = <&cif_clk>;
        pwdn-gpios = <&gpio4 RK_PB4 GPIO_ACTIVE_LOW>;   // ★ 必须 ACTIVE_LOW，见 §四-2
        port { endpoint { data-lanes = <1 2>; }; };     // GC2053 是 2-lane
    };
};
```

### 3.3 关掉两颗抢资源的无用 sensor

```dts
&ov5695  { status = "disabled"; };   // 与 GC2053 抢 GPIO3_B6 / GPIO4_B4 / cif_clk
&os04a10 { status = "disabled"; };   // 同上，且和 ov5695 同为 0x36
```

### 3.4 屏 MX070WS115-A0（`dts/panel-mx070ws115-a0.dtsi`，底板用）

屏厂 2026-11-03 给的初始化代码（`3756206197ER54477_101新版 BOE7 MIPI 4LANE _20260425(.c`，
驱动 IC 厂商注释 **54477AB101**）已机械转换成 RK 的 `panel-init-sequence`：**24 条命令**，
末尾 `0x11`（sleep out，120ms）→ `0x29`（display on，20ms），payload 共 296 字节。

**转换规则**（对齐 `panel-simple.c` 的 `struct panel_cmd_header { data_type, delay, payload_length }`）：

| 厂商写法 | dts 类型 | 说明 |
|---|---|---|
| `SSD_SEND(0x01, cmd)` | `05` | DCS short write，无参 |
| `SSD_SEND(0x01, cmd, a)` | `15` | DCS short write，1 参 |
| `SSD_SEND(0x01, cmd, a, b, …)` | `39` | DCS long write（≥2 参） |
| `Delay(N)` | 挂到**前一条**命令的 delay 字段 | 单位 ms，十六进制写 |

**两个必须记住的结论**：

1. **屏走 DSI1，不是 DSI0**——原理图把 DSI 接在核心板 **165~174 = MIPI_DSI_TX1**。
   所以是 `&dsi1` / `&dsi1_in_vp0` / `&route_dsi1`。复位脚 `LCD_RESET = pin139 = GPIO4_C6`。
2. **时序**：1024×600@60，HFP160 / HBP160 / HS24，VFP12 / VBP23 / VS2，
   `pclk = 1368 × 637 × 60 = 52,284,960 Hz`；按 4-lane RGB888 算 **DSI 位率 ≈ 313.7 Mbps/lane**
   （规格书要求 100~500，落在区间中段 ✓）。

---

## 四、四条踩坑结论（都是实测，别再踩）

### 1. ★ SDA / SCL 必须**交叉**接

| 模组 GC2053 | 信号 | → | 开发板 CSI 40pin | 信号 |
|---|---|---|---|---|
| pin5 | **SDA** | → | **pin6** | I2C4_SDA |
| pin6 | **SCL** | → | **pin5** | I2C4_SCL |

两边针脚位置是**相反**的。**直连（5→5、6→6）会让时钟跑在数据线上，芯片一个字节都不应答**
——表现为 `gc2053_read_reg failed (-6)`（ENXIO）、`i2cdetect` 一个设备都看不到。

### 2. ★ PWDN 必须是 `GPIO_ACTIVE_LOW`

GC2053 datasheet §9.1 电源状态表原文：

> **Hardware standby**：**No communication with sensor**, **low level on PWDN and RESETB**, and stop MCLK
> Activate: **PWDN low**

**PWDN 低电平 = 硬件待机 = 完全无法通信**。驱动里是 `gpiod_set_value(pwdn, 0)`，
所以必须配 `ACTIVE_LOW` 才能输出**高**电平（= 工作）。
配成 `ACTIVE_HIGH` 会输出低 → 芯片一直待在待机 → i2c 全 NACK。

> ⚠ 2026-11-02 曾按「高 = power down」的错误理解改成 `ACTIVE_HIGH`，方向是反的，已更正。

### 3. ★ 判断摄像头“通没通”，看这三行日志

```bash
dmesg | grep -i gc2053
```

| 日志 | 含义 |
|---|---|
| `Detected GC2053 sensor` | ✅ 芯片识别成功，i2c 链路通 |
| `gc2053 read reg(0xf0) failed !` + `read_reg failed (-6)` | ❌ i2c NACK：接线/供电/芯片问题 |
| `Sensor detection failed (0000,0)` | ❌ 读到全 0，通常是时序/极性不对 |

**i2c 通 ≠ 出图**：出图还要 MIPI 那 4 对差分接上（必须用 FPC 排线，杜邦线不行）。

### 4. ★★ 触摸 GT911 必须配 pinctrl 上拉，否则 I2C 地址会漂移（2026-11-04 实测）

**现象**：`i2cdetect -y 1` 扫不到 `0x5D`，`goodix_ts_probe` 报 `I2C communication ERROR`，
但硬件、接线、供电全是好的。

**真因**：dts 的触摸节点**没有 `pinctrl-0`**，INT/RST 两个脚处于 `bias-disable`（内部上下拉全关）。

```
pin 14 (gpio0-14): input bias disabled     ← RST 上下拉被关
pin 13 (gpio0-13): 没有任何配置            ← INT 完全浮空
```

**GT911 的 I2C 地址由“复位释放时 INT 的电平”决定**：

| 上电/复位时 INT | I2C 地址 |
|---|---|
| 高 | **0x5D** |
| 低 | **0x14** |

INT 浮空 → 地址在 0x5D / 0x14 之间随机漂移 → dts 写死 `reg = <0x5d>` 时就时通时不通。
（这次实测漂到 0x14，读 PID 确实是 `911`、但配置版本是 `0x00` 未加载。）

**修复**（已进 `dts/ztl-YM568-linux.dts`）：

```dts
&pinctrl {
    touch {
        gt9xx_int_rst: gt9xx-int-rst {
            rockchip,pins =
                <0 RK_PB5 RK_FUNC_GPIO &pcfg_pull_up>,   /* INT = GPIO0_B5 = 核心板 pin92 */
                <0 RK_PB6 RK_FUNC_GPIO &pcfg_pull_up>;   /* RST = GPIO0_B6 = 核心板 pin62 */
        };
    };
};

&i2c1 {
    gt1x@14 {
        pinctrl-names = "default";
        pinctrl-0 = <&gt9xx_int_rst>;
        reg = <0x5d>;
        ...
    };
};
```

**修复后验证**：地址回到 `0x5D`、`input: goodix-ts` 注册、GPIO 申请为 `GTP_INT_IRQ/GTP_RST_PORT`、
配置版本 `0x83`、按压产生 1575 个事件。

> **给底板的建议**：内部上拉约 50kΩ 够用，但建议 **TP_INT 额外加 10k 外部上拉到 3.3V**，产品上更抗干扰。
> 这类问题的现场表现是“偶尔触摸失灵、重启几次又好了”，极难排查 —— 宁可多一颗电阻。

---

## 五、定制 rootfs（让镜像"烧完即用"）

> **2026-11-04 打通并实测**。SDK 自带的 `debian/linaro-rootfs.img` 是**通用 Debian**，
> 缺我们应用运行所需的一切。不做这一步，每次烧完都要手工配一小时。

### 5.1 通用 rootfs 缺的 8 样（缺一项就跑不起来）

| # | 缺什么 | 症状 |
|---|---|---|
| 1 | 网络配置 | 无 IP，ssh 不通 |
| 2 | `libQt5Sql.so.5` | 应用启动即退出 |
| 3 | `libQt5QuickTemplates2/QuickControls2` | `plugin cannot be loaded` |
| 4 | QML 模块（Controls/Controls.2/Layouts/Window.2/Templates.2） | 界面加载失败 |
| 5 | `libqsqlite.so` | 数据库打不开 |
| 6 | qt-app + 三个 rknn + systemd 单元 | `/root` 空、无自启 |
| 7 | `/etc/localtime` | 时间是 UTC |
| 8 | `/etc/timezone` | `date` 对了但部分程序仍按 UTC |

### 5.2 用法（**2026-11-20 重写：禁止再从板子上 rsync**）

> ⚠ **更正**：2026-11-04 那版的做法是"从板子上 rsync 整个 `/root`，再整理成 staging"。
> 结果 847 个文件里混进了 `src.old/` 整棵源码树、`moc_*.cpp` 中间件、`run.log`、
> `aiprobe` 调试工具、**24 MB 测试录像、人脸库、审计记录** —— 都被打进出厂镜像。
> 现在改成白名单：源料只在 `bsp/rootfs-payload/`，脚本只认这份，缺料报错、混入垃圾审计拦。

```bash
# 1) 更新源料（只改需要改的那一项）
#    应用二进制：
bash qt-app/交叉编译.sh
cp ~/rk3568/build/ddcj_terminal bsp/rootfs-payload/root/qt-app/
#    模型 / 配置：直接编辑 bsp/rootfs-payload/ 下的对应文件

# 2) 白名单组装（校验 + 审计，缺料或混入垃圾都会失败）
bash bsp/scripts/assemble-rootfs-stage.sh          # 默认输出 /tmp/rootfs-stage

# 3) 基线用「上一版已增量过的 rootfs」写入（v14 起；.orig 只在全新重建时用）
cp debian/linaro-rootfs.img /tmp/rootfs.img
python3 bsp/scripts/make-custom-rootfs.py /tmp/rootfs.img /tmp/rootfs-stage
e2fsck -f -y /tmp/rootfs.img
cp /tmp/rootfs.img debian/linaro-rootfs.img

# 4) 重新打包
cd /home/<user>/proj/rk356x-linux && \
  PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin ./build.sh
```

**为什么从「上一版 rootfs」起步（2026-12-09 更正，取代原来"必须从 `.orig`"那条）**：
`make-custom-rootfs.py` 遇到已存在文件会跳过（debugfs `write` 不覆盖），所以"在改过的镜像上叠加会改了没生效"
这一点仍然成立；但**不能因此从 `.orig` 重建** —— v7~v13 的零散增量（`ddcj-hmi.service.d/zzz-ai.conf`、
touch/rkaiq 服务、usb-mount 三件套）没有全部进 payload，从 `.orig` 重建会丢（实测：AI 取景源退回 `ipc2`、触摸服务消失）。
正确做法：**在上一版 rootfs 上增量 + 把要换的文件列进 `make-custom-rootfs.py` 的 `OVERWRITE`（先 unlink 再写）**。
`.orig` 只用于"全新 SDK 重建"，那时需人工补全所有增量。

**白名单怎么加东西**：文件放进 `rootfs-payload/` 对应镜像路径 → 单件加进
`assemble-rootfs-stage.sh` 的 `SINGLES` 数组，整目录加进 `DIRS` → 跑一遍确认审计通过。
需要空目录的（如 `data/record`）加进 `RUNTIME_DIRS`，脚本会建空目录。

**v14 新增的白名单项**：`etc/rc.local`（ADB `otg_mode` 固化）、
`etc/systemd/system/ddcj-hmi.service.d/zzz-ai.conf`（AI 取帧源 → `/dev/video0`）、
`usb-mount-all/usb-mount@/usb-umount@` 三个服务、`etc/udev/rules.d/99-usb-automount.rules`、`usr/local/bin/usb-mount.sh`。
`ddcj-usbgadget.service` 只保留文件、**不进 `multi-user.target.wants`**：RNDIS 与 adbd 抢同一个 UDC，
一起上会让 ADB 枚举掉线（Type-C 固定 UFP：烧录 + ADB）。
**版本管理口径**：文本配置（服务 / rc.local / udev / nmconnection / layout json）入库可 diff；
大二进制（`usr/lib/` Qt 库、`root/models/`、`root/qt-app/ddcj_terminal`）可再生、仍忽略。

### 5.3 三个 debugfs 坑（都踩过）

| 坑 | 现象 | 正确做法 |
|---|---|---|
| **symlink 参数顺序** | `Ext2 file already exists` | 语法是 **`symlink <链接路径> <目标>`**，链接路径在前 |
| **mkdir 报"已存在"** | 满屏 `Ext2 directory already exists` | **无害**，debugfs 会继续执行后续 write |
| **留 unlinked inode** | `e2fsck` 报 `Unattached inode` | 正常（unlink 旧文件产生），`e2fsck -f -y` 清理 |

**为什么不用 mount**：WSL 的 `sudo` 要密码，`mount -o loop` 走不通；
`debugfs` 是 e2fsprogs 自带工具，普通权限即可读写 ext4。

### 5.4 实测验收（2026-11-04 首烧）

烧完**不做任何配置**，六项全过：网络自动 .209、`ddcj-hmi` 自动 active、
QVncServer 5900、`audit.db` + 三个模型齐全、摄像头 `0x37=UU`、时区 CST。
详见 `docs/history/开发板/镜像烧录与外设就绪清单.md` §3。

---

## 六、变更历史

| 日期 | 改了什么 |
|---|---|
| 2026-10-29 | 触摸 GT911 打通（0x5D、1024×600、5 点）；背光通路验通 |
| 2026-11-02 | 摄像头节点改为 `galaxycore,gc2053`（复用 gc8034 的 pinctrl/clocks）、2-lane；defconfig 加 `CONFIG_VIDEO_GC2053=y` |
| 2026-11-03 | **PWDN 极性改回 ACTIVE_LOW**（之前改反了）；禁用 `ov5695` / `os04a10`；`i2c4` 降 100kHz；**实测确认 SDA/SCL 必须交叉**，摄像头 i2c 打通 |
| 2026-11-03 | **新增 `dts/panel-mx070ws115-a0.dtsi`**：屏厂 init code → `panel-init-sequence`（24 条，payload 长度逐条校验通过）；确认屏走 **DSI1**（TX1，核心板 pin165~174） |
| 2026-11-04 | **新增 `scripts/make-custom-rootfs.py`**：定制 rootfs 写入工具（debugfs）；`linaro-rootfs.img` 已固化 8 项定制，烧完即用实测通过 |
| 2026-11-04 | **触摸 GT911 修好**：dts 加 `gt9xx_int_rst` pinctrl（INT/RST 都配 `pcfg_pull_up`）。原缺 pinctrl → 引脚 `bias-disable` → INT 浮空 → I2C 地址漂移到 0x14，驱动报 `I2C communication ERROR` |
| 2026-11-20 | **定制层改为白名单组装**：新增 `rootfs-payload/`（735 个文件）和 `scripts/assemble-rootfs-stage.sh`（校验 + 审计）。起因是 11-04 那版从板子 rsync，出厂镜像里混进了 `src.old/` 源码树、`moc_*.cpp`、`run.log`、`aiprobe`、24 MB 录像、人脸库、审计记录（847 文件里 112 个是垃圾）。重建后 735 文件 / 37 MB，运行数据 0 字节 |
| 2026-12-09 | **v14 起 rootfs 改为"上一版增量 + 覆盖表"**（不再从 `.orig` 重建，否则丢 v7~v13 零散增量）；白名单新增 `rc.local`（ADB `otg_mode`→`peripheral`）、`zzz-ai.conf`、usb-mount 三件套、udev 规则；`ddcj-usbgadget` 不进 wants（与 adbd 抢 UDC 会让 ADB 掉线）；文本配置入库、大二进制仍忽略 |
