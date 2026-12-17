# 七寸 Linux 显控终端 · Qt 应用（`ddcj_terminal`）

> ★ **应用文档索引**：[`docs/guides/Qt应用索引.md`](../docs/guides/Qt%E5%BA%94%E7%94%A8%E7%B4%A2%E5%BC%95.md)（含从开发板搬到真板的配置缺口清单）。

> 开发板上实际运行的 HMI 源码。架构 = **C++ 后端 + QML 纯前端**，目标 RK3568（2G+16G / Debian 11 / Qt 5.15.13）。
>
> **2026-11-27 界面重构**：按《开关柜 HMI 界面设计 · 扁平科技风》重排为 **5 个一级 Tab（总览 / 数据 / 视频 / 记录 / 系统）共 18 页**；新增 `DataHome` / `SystemHome` / `SecurityOps` / `SmokeMonitor` / `TrendPage`，删除右侧抽屉菜单；一次图的高风险按钮移到「系统 → 安全操作」（"遥控分闸"因点表无下发目标已移除）。当前代码规模（统计时点 2026-12-09）：`qt-app/src` 共 **C++ 23 个 `.cpp` + 25 个 `.h` + QML 53 个**，合计 **101 个文件 / 22242 行**（其中 QML 8159 行）。**数字以该时点为准，勿跨文档精确引用。**
>
> 板子接管的完整细节（断电恢复 / IP 定位 / paramiko 模板）见 `开发资料/sdk/开发板接入与现状_给AI.md`；环境导航见 `docs/reference/环境地图.md`。本 README 只保留"改界面 / 编译 / 上板"这条主线。

---

## 〇、接手前先看：项目现状与板上已知缺口

> 这一节写给**下一个接手的人或 AI**。看完再动手，能省掉一轮"以为是代码 bug、其实是数据源没接"的排查。
> 全部数字都是 2026-11-27 从板上实测取的，不是从别的文档抄的。

**一句话现状**：软件侧功能已闭环、且关键环节在真机验过；硬件侧**摄像头和主板这两个数据源都还没接**，所以现在屏上跑的那部分数据是「如实标注过的替身」，不是假数据。

### 0.1 板上现在跑的是什么

| 项 | 实测值 |
|---|---|
| 二进制 | `/root/qt-app/ddcj_terminal`，ELF aarch64，19 MB，md5 与 `~/rk3568/build/` 产物一致 |
| 服务 | `ddcj-hmi` = active，VNC 5900 无密码（同一时刻只接 1 个客户端） |
| 系统 | Debian 11，内核 `5.10.226-g9c65c7824ebe-dirty`，根分区 12 G / 已用 3.9 G（35%） |
| 界面 | 5 个一级 Tab / 18 页在用；截图模式本机 35 张、板上 37 张 |
| 单测 | **85/85 通过**（PC 侧 Qt 5.15.13，见第八节） |
| 数据目录 | `data/record` 30 MB / 16 段、`data/face` 284 KB、`data/audit` 36 KB、`data/log` 2.0 MB |
| AI 模型 | `/root/models/` 三个都在：`yunet.rknn` 434 KB、`helmet.rknn` 3.4 MB、`sface.rknn` 19 MB |
| 板子时钟 | 开发板 RTC 未同步（`date` 显示 2024-08-26）。**不影响功能，也不是缺陷**：时间由主板对时（`0x000D~0x0012`）下发，开发阶段主板没接所以没处校。只是日志/导出 CSV 里的日期看着别扭，别当真实时间用 |

### 0.2 两个没接的数据源（**是配置缺口，不是代码 bug**）

#### ① 摄像头没配 → AI 与录像都没有数据源

- **现象**：整机自检报「视觉 · 取帧来源 = 未配置」「视频 · 录像来源 = 测试画面（未配置摄像头，录的是彩条不是监控）」；认证弹层的 `image://aiface/live` 一直取不到图；`data/record/` 里 16 段全是 SMPTE 彩条。
- **根因**：`ddcj-hmi.service` 只设了 `DDCJ_AI_SOURCE=ipc2`，但 **`DDCJ_IPC1_URL` / `DDCJ_IPC2_URL` / `DDCJ_RECORD_URI` 一个都没设** → `ipc2` 解析出来是空串。
- **补法**：往 `/etc/systemd/system/ddcj-hmi.service` 的 `[Service]` 段加

  ```ini
  Environment=DDCJ_IPC1_URL=rtsp://<user>:<pwd>@<ip>:554/<path>
  Environment=DDCJ_IPC2_URL=rtsp://<user>:<pwd>@<ip>:554/<path>
  Environment=DDCJ_IPC_CODEC=h265
  ```

  然后 `systemctl daemon-reload && systemctl restart ddcj-hmi`。
  ⚠ `DDCJ_IPC_CODEC` 别漏：2026-10-30 接的第一颗真 IPC 推的是 **H.265**，而录像管线默认按 H.264 选 depay，不设就会一直"录不出文件"。
- **没有摄像头也能验 AI**：`DDCJ_AI_SELFTEST=1`，见 §4.4。这条已经在板上验过三模型真推理。

#### ② 主板没接 → Modbus 全超时

- **现象**：自检报「通信 · 主板无应答，收发 成功 0 次 失败 6 次」「事件记录 = 读取中（链路未通）」，顶栏显示通信中断。
- **要点**：`DDCJ_MODBUS=rtu:/dev/ttyS1@115200` 是对的，电气层 2026-10-29 已实测通。日志里那条
  `[WRN] [Modbus] TIOCSRS485 写失败（内核模式未启用，方向由硬件 TX 自动换向，不影响收发）: "对设备不适当的 ioctl 操作"`
  是**预期行为不是故障** —— 本板 dw-apb-uart 对该 ioctl 只读不写（errno 25），DE 翻向走用户态。这条警告是特意加出来的：换核心板后如果 DE 翻向悄悄退化，以前不会有任何提示。
  （更正 2026-12-09，G-116：DE 方向**并非**由用户态翻向——实际由**硬件 TX 自动换向电路独占**，用户态仅 `tcdrain` 到 TC；该警告只说明内核 RS485 模式未启用，不影响收发。日志文案已同步更正。）
- **开发期替身**：**未设置 = 量产默认 `rtu:/dev/ttyS1@115200`**（桌面/无此设备时持续失败并告警）；开发期替身必须显式设 `DDCJ_MODBUS=host:port`（如 `192.168.137.1:5020`，配合 `开发资料/modbus/01_模拟从站/modbus_slave_sim.py`）。⚠ 模拟从站的缩放必须和厂商点表一致（温湿度都 ÷10），2026-11-27 刚修过一次湿度漏 ×10 的错。
  （★ 2026-12-09 / G-026 更正：原文“不设就会连 TCP 模拟从站”与 `modbus_manager.cpp` 的缺省（量产 RTU + 告警）相反，已改正。）
- **仍未闭合**：真主板的**异常应答约定 Q1~Q9** 还没拿到主板方回复（见 `开发资料/modbus/03_联调记录/待主板方确认_异常应答约定.md`）。在此之前"异常提示已实现"只能算"机制对了、真实行为未验证"。

### 0.3 已真机验过 / 还没验

| 已在板上验过 | 还没验 |
|---|---|
| 交叉编译 → 部署 → 服务起停 → VNC 全链路 | 真主板 Modbus 应答（卡在 Q1~Q9） |
| RS485 ioctl 退化路径与日志 | MIPI 屏显示（真板已回板在焊，屏是板上直连，等首件 + panel 初始化序列） |
| 录像退出收尾：SIGINT → EOS → moov 写完 | GC2053 影像取流 |
| 编码器后台探测（2 秒内选出 `mpph264enc`，不阻塞首次录像） | 真 IPC 取流与 H.265 录像 |
| AI 三模型真推理 + 每线程常驻 ctx（SFace 单次 243ms → 23ms） | 真 U 盘导出（历史验过 md5 一致，换盘要复验） |
| GT911 触摸 I²C 0x5D / 1024×600 / 5 点 | −20 ℃ 低温（屏本身只到 −10 ℃） |
| 屏背光通路（EN=GPIO3_A5，亮度受检流 3 Ω 限制） | |

### 0.4 给接手 AI 的三条提醒

1. **屏上任何「测试画面 / 演示 / 未配置」字样都是如实标注，不是 bug。** 这个项目的口径是"没有的东西不能显示成有"——历史上因为硬写 `online=true`、灌 30 天演示曲线、录像标 sim 而误导过运维，都改掉了。别为了"界面好看"把它们改回去。
2. **改完必须两个构建都跑**：本机 `build-qt5`（无 RKNN）+ `交叉编译.sh`（有 RKNN）。`#ifdef DDCJ_HAVE_RKNN` 里的代码只有后者编得到，而宏展开错误只有前者报得出——2026-11-27 就踩过一次（两处宏调用漏了 ifdef，交叉编译 0 警告通过，本机构建直接报错）。
3. **本机 Qt 构建的 4 条 `aivision.cpp` "defined but not used" 是假警告**（`helmetModelPath` / `sfaceModelPath` / `estimateAffine2D` / `warpAffineBgr`，调用点都在 `#ifdef` 内）。判死代码一律以交叉编译为准。

---

## 一、当前界面（2026-11-27）

五个一级 Tab，底部导航；每个页面常驻复用，切换只改 `visible`，不重建。

| Tab | 页面 | 说明 |
|---|---|---|
| 总览 | 一次图 | 白色图纸卡 + 浅蓝单线图；只回答"现在是什么状态" |
| 数据 | 实时数据（首页） | 温湿度 / 无线测温 / 局放 / 弧光 / 烟感卡片，点卡片进专题 |
| 数据 | 温湿度 | 断路器室 / 电缆室温湿度 + 加热/排风/除湿状态 |
| 数据 | 无线测温 | 4 组 × 3 相，A/B/C 大数字卡；点卡片看历史 |
| 数据 | 局放监测 | 超声波 / 地电波 / 特高频，三通道 + 5s 采样趋势 |
| 数据 | 弧光监测 | 弧光电压大数字 + 5s 采样趋势 + 告警阈值 |
| 数据 | 烟感监测 | 烟雾浓度 + 5s 采样趋势 + 告警阈值 |
| 数据 | 机械特性 | 选配功能，未接时显示空态 |
| 数据 | 温度历史 | 4 组三相曲线（SQLite 历史库）+ 导出 |
| 视频 | 视频监控 | 双 IPC 预览 / 抓图 / 事件联动录像（告警/操作触发） |
| 记录 | 事件记录 / 操作记录 / 文件管理 | 三页签；操作记录是事件页的筛选，文件管理是独立页 |
| 系统 | 系统（宫格） | 参数设置 / 系统信息 / 装置复归 / 验电自检 / 柜内照明 / 人脸库 / 安全操作 / 运行自检 |
| 系统 | 参数设置 | 密码门禁 + 阈值 / 时间 / 地址下发 |
| 系统 | 系统信息 | 装置状态、继电器输出、开入、外设在线 |
| 系统 | 安全操作 | 挂牌/摘牌、禁止合闸、验电自检、柜内照明（全部走人脸/密码二次确认） |
| 系统 | 人脸库 | 录入 / 删除授权人员 |
| 系统 | 运行自检 | 现场排障第一入口（链路 / 外设 / 数据源） |

验收截图由应用自带截图模式生成，最新 **37 张**归档在 `D:\软件\TightVNC\shot`，旧版在 `shot/_旧版_20261124/`。

---

## 二、目录结构

```
qt-app/
├── qt-app.pro              # qmake 工程（PC / 交叉编译通用；TARGET=ddcj_terminal）
├── qml.qrc                 # 资源清单（所有 QML / 字体 / 贴图编入二进制）
├── README.md
├── 交叉编译.sh              # WSL 交叉编译；加 deploy 参数 = 编译 + 上板 + 重启服务
├── run_qt.sh               # WSL 本机预览（Qt5 / Qt6 双构建）
├── 运行Qt界面.bat           # 双击 = Qt5.15.13（与板同版）；带参数 6 = Qt6.4.2
├── 运行界面_RTU虚拟串口.bat  # 虚拟串口验 RTU 协议
├── build-qt5/              # Qt5 本机构建目录（与板同版本，推荐）
├── assets/
│   ├── fonts/NotoSansSC-VF.ttf   # 随二进制分发，板端不装字体也一致
│   └── tex/brushed_256x72.png、grid_40.png
├── tests/                  # 独立 qmake 单测工程（85 项）
└── src/
    ├── main.cpp            # 入口：AppCore / Theme / 软键盘 / VideoView / 截图模式
    ├── backend/            # 后端按类拆分（无 backend.cpp）
    │   ├── app_core.*      # 装配根：model/modbus/inference/subsys/history/audit
    │   ├── switchboard_model.* / subsystem_model.*
    │   ├── modbus_manager.* / modbusclient.* / point_table.h
    │   ├── record_store.* / history_store.* / media_store.*
    │   ├── face_service.* / facestore.* / aivision.* / inference_manager.*
    │   └── auditlog.* / eventdecode.* / logsys.* / optrace.* / videoview.*
    └── qml/
        ├── main.qml        # 根窗口 600×1024：顶栏 + 页面宿主 + 底栏 + 弹层 + 键盘
        ├── BottomNav.qml   # 底部 5 个一级 Tab
        ├── FaceAuthDialog.qml
        ├── components/     # 24 个：PageBase/PageHeader/Panel/Card/Btn/Tabs/Chip/
        │                   #   DataSubNav/RecordsNav/KeyPad/SoftKeyboard/Icon …
        └── pages/          # 23 个文件：18 个页面在用 + 记录页卡片 3 + Infrared（保留页）等
                            #   + EventLog 拆出的 3 个业务卡（审计/轨迹/板载记录）
```

---

## 三、架构原则

| 层 | 实现 | 说明 |
|---|---|---|
| UI | QML（Qt Quick） | 声明式界面；板端 `vnc`（调试）/ `eglfs`（真屏） |
| 业务/数据 | `SwitchBoardModel` / `SubsystemModel` | 开关柜状态、测温点、事件、文件、人脸库 |
| 通信 | `ModbusManager` / `ModbusClient` | TCP + RTU 双通道；真机 `rtu:/dev/ttyS1@115200`，unit 1 |
| AI | `InferenceManager` / `AiVision` | RKNN：YuNet 人脸 / SFace 1:N / YOLOX 安全帽 |
| 视频 | `VideoView` + GStreamer | appsink → QImage → QSG 纹理，MPP 硬解 |
| 聚合 | `AppCore` | `setContextProperty("AppCore")` 暴露给 QML |

QML 只做绑定与布局，重活全在 C++；页面常驻复用，切页不重建、不重置滚动位置。

---

## 四、WSL 本机预览（改界面用）

环境：WSL2 Ubuntu，**Qt 5.15.13**（`qmake`，与板子同版本）+ Qt 6.4.2（`qmake6`）；经 WSLg 把窗口弹回 Windows。

### 4.1 一键

- 双击 `运行Qt界面.bat` → Qt5.15.13 构建并运行（推荐，和板子同版本）；
- 双击 `运行Qt界面.bat 6`（或命令行带参数 6）→ Qt6.4.2。

`run_qt.sh` 每次都会 `touch qml.qrc` 再 `make`，所以只改 `.qml` 也会生效。

### 4.2 手动

```bash
cd /mnt/d/it/实习/电卫士/qt-app
mkdir -p build-qt5 && cd build-qt5
qmake ..                     # /usr/bin/qmake = Qt 5.15.13
make -j$(nproc)
./ddcj_terminal -platform xcb   # 若 Wayland 报 wl_display 失败，用 xcb
```

注意：

- 改了 QML 必须让 rcc 重编：`touch ../qml.qrc && make`。不 touch 时 make 只追踪 `qml.qrc` 本身，运行的还是旧界面。
- 新建 QML 文件必须同时登记进 `qml.qrc`，否则运行时报 `XXX is not a type`。
- 本机没装 GStreamer dev / 没有 aarch64 RKNN → 视频页显示"本机编译未链接 GStreamer"，AI 不启用；**板上才有**。
- 构建目录在 `/mnt/d` 可以，但 SDK 本体必须放 WSL 原生盘（见第五节）。
- **窗口尺寸**：可用区高 ≥ 1024 时按设计尺寸满铺（设备端 600×1024 就是满的，不再缩成 570×973 留黑边）；
  可用区是横向（真屏未旋转时的 1024×600）时界面整体转 90° 铺满，方向见 §4.4 `DDCJ_UI_ROTATE`。

### 4.3 本机批量截图（验收用）

应用自带截图模式：设置 `DDCJ_SHOT_DIR` 后会依次打开全部页面（含滚动帧、弹窗），跑完自动退出。

```bash
cd /mnt/d/it/实习/电卫士/qt-app/build-qt5
rm -rf /tmp/ddcj_shots && mkdir -p /tmp/ddcj_shots
DDCJ_SHOT_DIR=/tmp/ddcj_shots QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=software \
  ./ddcj_terminal
ls /tmp/ddcj_shots          # 本机约 35 张，板上 37 张
```

### 4.4 调试钩子（都靠环境变量开，生产环境不设即零开销）

| 变量 | 作用 |
|---|---|
| `DDCJ_SELFTEST=1` | 下发闭环自检：按时间轴自动跑线圈/对时/语音/参数/导出/保留策略/写冲突共 17 步，配合模拟从站验证 0x05/0x06 真的发出去了 |
| `DDCJ_AI_SELFTEST=1` | **AI 推理自检，不需要摄像头**：合成图跑两轮三模型，打印每轮耗时与结果数。判据是「第二轮显著快于第一轮 + 两轮结果一致」——用来验证每线程常驻的 RKNN ctx 没被误销毁。板上实测：SFace 243ms → 23ms |
| `DDCJ_MEM_PROBE=1` | 每 30 秒打一次 `mallinfo2` 堆水位，配合 `DDCJ_NO_FAST/SLOW/REC` 逐个关轮询路径来定位泄漏（需 glibc ≥ 2.33，板上没有会跳过） |
| `DDCJ_UI_ROTATE=90\|270` | **横屏面板下的界面旋转方向**（缺省 90＝顺时针）。只在 QScreen 报横向（真屏未做 eglfs 旋转时＝1024×600）时生效；走 `QT_QPA_EGLFS_ROTATION` 让 QScreen 直接报 600×1024 则本项不参与。底栏该在下方还是上方由机箱装配决定，装反了就改这个值 |

```bash
# 板上单独跑 AI 自检（先停服务避免 5900 冲突）
systemctl stop ddcj-hmi
cd /root/qt-app
DDCJ_AI_SELFTEST=1 QT_QPA_PLATFORM=vnc:size=600x1024 QT_QUICK_BACKEND=software \
  timeout 50 ./ddcj_terminal > /tmp/ai_st.log 2>&1
grep -a AI /tmp/ai_st.log
systemctl start ddcj-hmi
```

---

## 五、交叉编译到 RK3568

### 5.1 工具链位置（本机已装好）

| 项 | 路径 |
|---|---|
| SDK 本体 | `~/proj/rk356x-linux`（kernel 5.10.226，约 48G） |
| 交叉编译器 | `~/proj/rk356x-linux/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-g++`（GCC 10.3） |
| 目标 Qt | `~/rk3568/host/bin/qmake`（Qt **5.15.13**）+ `~/rk3568/sysroot`（Qt / GStreamer / RKNN 都在里面） |
| mkspec | `linux-aarch64-sdk-g++`（sysroot + SDK 预编译 gcc） |

> SDK 必须解在 WSL 原生 ext4（`~/proj`）。放 `/mnt/d` 会因保留名 / 软链接退化导致编译失败。

### 5.2 一键

```bash
cd /mnt/d/it/实习/电卫士/qt-app
bash 交叉编译.sh            # 只编译
bash 交叉编译.sh deploy     # 编译 + 上传到板子 + 重启 ddcj-hmi
```

脚本会：

1. 清空 `~/rk3568/build` 后重新 `qmake` + `make -j`（**全量重建，QML 改动不会漏**）；
2. 带上 `DEFINES+=DDCJ_HAVE_RKNN LIBS+=-lrknnrt`，GStreamer 由 sysroot 的 pkg-config 自动启用；
3. 产物：`~/rk3568/build/ddcj_terminal`，约 **19 MB**，`ELF 64-bit ARM aarch64`。

校验：

```bash
ls -lh ~/rk3568/build/ddcj_terminal
file  ~/rk3568/build/ddcj_terminal   # ELF 64-bit LSB executable, ARM aarch64
```

---

## 六、网口连接开发板

### 6.1 拓扑与地址

```
笔记本 WiFi ── 上网
     │
     └─ ICS 共享给有线网卡「gk3568以太网」= 192.168.137.1
              │
              └─ 网线直连 ── 开发板 eth1 = 192.168.137.209/24
```

- 开发板：定昌 **DC-YM568**，RK3568 / Debian 11 / 主机名 `ztl`。
- **只有 `eth1` 配了 IP**；板子另一个网口插上会亮灯但拿不到地址。
- 登录：`root / 123456`，IP 已改静态，重启不漂。
- 首次配置 / 换网口：Windows「网络连接」→ WiFi 属性 → 共享 → 勾选有线网卡；并确认 **Internet Connection Sharing (ICS)** 服务在运行。

### 6.2 连通与登录

Windows 侧（推荐用 paramiko，已装在 `D:/python/python312`）：

```python
import paramiko
c = paramiko.SSHClient(); c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("192.168.137.209", username="root", password="123456", timeout=8,
          allow_agent=False, look_for_keys=False)
i, o, e = c.exec_command("uname -a; systemctl is-active ddcj-hmi")
print(o.read().decode())
```

WSL 侧（本机已装 `sshpass`）：

```bash
export SSHPASS=123456
sshpass -e ssh -o StrictHostKeyChecking=no root@192.168.137.209
```

连上后自检：

```bash
uname -a                       # Linux ... 5.10.226 ... aarch64
ip -br addr                    # eth1 UP 192.168.137.209/24
systemctl is-active ddcj-hmi   # active
journalctl -u ddcj-hmi -n 20 --no-pager  # 期望 QVncServer created on port 5900
```

SSH 首次握手偶尔报 `Error reading SSH protocol banner (10054)`：sshd 限速，重试即可。

### 6.3 看界面（VNC）

- 地址：`192.168.137.209:5900`，**无密码**，600×1024 竖屏。
- 双击 `一键启动/0 连开发板看真实界面（VNC·直连）.bat`，或：
  `D:\软件\TightVNC\tvnviewer.exe -host=192.168.137.209 -port=5900`
- **Qt VNC 同一时刻只接 1 个客户端**：用户连上时 AI 抓不了屏，反之亦然；异常断开后若连不上，`systemctl restart ddcj-hmi` 恢复。

### 6.4 板上服务与参数

```ini
# /etc/systemd/system/ddcj-hmi.service
[Service]
WorkingDirectory=/root/qt-app
Environment=HOME=/root
Environment=QT_QPA_PLATFORM=vnc:size=600x1024
Environment=QT_QUICK_BACKEND=software
Environment=DDCJ_MODBUS=rtu:/dev/ttyS1@115200
# ★ G-053：响应超时（ms）。真主板 60 字读实测 >500ms，建议 800；更慢的从站/长帧读用 1200。
#   症状 = 超时 → 迟到应答被丢 → 自检页 late 计数攀升、界面反复"通信中断"（不是接线问题）。
#   另：读字数 >60 的请求会自动按 2 倍基础超时（125 字记录区读 = 1600ms）。
Environment=DDCJ_MODBUS_TIMEOUT=800
Environment=DDCJ_AI_SOURCE=ipc2
# ⚠ 当前缺 DDCJ_IPC1_URL / DDCJ_IPC2_URL / DDCJ_RECORD_URI / DDCJ_IPC_CODEC ——
#   所以 AI 取不到帧、录像录的是 SMPTE 彩条。接摄像头时必须补上，见 §0.2 ①。
ExecStart=/root/qt-app/ddcj_terminal
Restart=always
RestartSec=3
# ★ G-109（2026-12-10）：退出收尾要给录像留够时间。双路在录时退出会把两路 gst 一起
#   SIGINT、等它们写完 moov（并行后最坏约 7 s，再留现场抖动余量）。
#   ⚠ 不要低于 30 s：被 systemd SIGKILL 打断的 gst 只会留下没有 moov 的 mp4（打不开），
#   旧版把每路收尾串起来最坏 14 s，TimeoutStopSec=10 的嵌入式默认值必然踩这个坑。
TimeoutStopSec=40
# ★ G-049（二期，当前未启用）：整机级硬件看门狗。systemd Restart 只兜"进程崩了"，
#   兜不住 systemd 自身卡死 / 内核 panic / 显示驱动挂死。
#   ⚠ 启用前置：应用必须先实现 sd_notify 心跳（READY=1 + 每 <30s WATCHDOG=1）。
#   当前应用（v16）没有 sd_notify —— 直接打开这两行会因等不到 READY=1 启动失败。
#   Type=notify
#   WatchdogSec=30
#   另一条路是不走 systemd、由应用直喂 /dev/watchdog（见下方 DDCJ_WATCHDOG），二者二选一。
# ★ 2026-12-09 / G-025：日志交 journald 单份收。原来 append:/root/qt-app/run.log
#   无轮转无上限（含 debug 全量），7×24 会写满 eMMC；程序内还另写 data/log/run.log = 双份。
#   StandardOutput/Error=journal 时 systemd 会设 JOURNAL_STREAM，程序据此跳过本机文件。
StandardOutput=journal
StandardError=journal
```

**退出收尾时长（G-109）** —— 双路录像在录时 `systemctl stop/restart` 会走 SIGTERM →
graceful 收尾：两路 gst-launch 同时收 SIGINT 并写完各自的 moov，最坏约 7 s（原来逐路串行
最坏 14 s）。因此 unit 里必须显式写 **`TimeoutStopSec` ≥ 30 s**（示例取 40）。配小了会被
systemd SIGKILL 打断，留下没有 moov、播放器打不开的 mp4 —— 收尾机制白做。真板退出耗时记录项见 §7.5。

**硬件看门狗（G-049）—— 三档，整机级两方案二选一，禁止双喂：**

| 方案 | 配置 | 当前状态 | 前置条件 / 说明 |
|---|---|---|---|
| 进程级自恢复 | `Restart=always` + `RestartSec=3` | ✅ 已启用 | 只兜进程崩溃，兜不住 systemd/内核/驱动挂死 |
| systemd 整机级 | `Type=notify` + `WatchdogSec=30` | ⏳ 二期（示例中注释） | 应用需实现 `sd_notify`（READY=1 + 周期 WATCHDOG=1）；未实现就启用会启动失败 |
| 应用直喂 | `Environment=DDCJ_WATCHDOG=1` | 可选，默认关 | 需 root/`CAP_SYS_ADMIN`、内核 `CONFIG_WATCHDOG`、`/dev/watchdog` 可写；应用每 10s 写 `1` |

- 应用直喂只证明"Qt 事件循环还活着" —— 主线程被长任务阻塞同样会超时复位，这是预期行为。
- 喂狗写失败时应用**停止喂狗**（不 close 设备，避免 magic-close 停表），交给硬件超时复位。
- 与 systemd `WatchdogSec` 同时启用会出现两路喂狗，节奏不一致反而更容易误复位，**只选一个**。

**journald 上限（封死"日志写满 eMMC"）** —— `/etc/systemd/journald.conf`：

```ini
[Journal]
SystemMaxUse=200M          # 总量硬上限；eMMC 根分区 12G，这 200M 可接受
MaxRetentionSec=30day      # 最多留 30 天
```

老 systemd 没有 `MaxRetentionSec` 时改用 `SystemMaxFileSize=50M` + `SystemMaxFiles=4`；
改完 `systemctl restart systemd-journald` 生效。

| 要干什么 | 命令 |
|---|---|
| 看状态 | `systemctl status ddcj-hmi --no-pager` |
| 重启（改参数 / 校时后） | `systemctl restart ddcj-hmi` |
| 停掉（手动抓屏 / 截图模式） | `systemctl stop ddcj-hmi` |
| 看日志 | `journalctl -u ddcj-hmi -n 100 --no-pager` |

程序内另有一份滚动文件 `/root/qt-app/data/log/run.log`（2 MB × 6，本机默认写；
journald 接管时默认不写，临时取证可设 `DDCJ_LOG_FILE=1` 强制写）。

`QT_QUICK_BACKEND=software` 必须带：VNC 平台没有 GPU 上下文，少了会黑屏。
将来接真屏（DSI）时把 `QT_QPA_PLATFORM` 换成 `eglfs`，程序不用改。

**Modbus 超时（`DDCJ_MODBUS_TIMEOUT`，毫秒，缺省 500）** —— 真主板首联调先按 **800** 部署，
仍反复"通信中断"时试 **1200**：

- **症状**：日志里能看到完整应答帧、界面却反复置灰"通信中断"；自检页 `late`（迟到帧）持续攀升。
- **根因**：主站先判超时 → 下一帧已发出 → 迟到的应答与在途请求对不上被丢弃，看着像"链路不稳"。
- **判断**：`timeout` 与 `late` 同时涨 = 该调大超时；只有 `timeout` 涨、`late` 为 0 = 真断线/接线问题。
- **自动放大**：读字数 >60 的请求按 2 倍基础值（125 字记录区读 = 基础值 ×2），51 字信息区轮询不变。

### 6.5 换到自研底板（真板）后要改什么

真板已打样回来、同事在焊。**软件侧只有三处不同，dts 已按 v2 口径改完，应用代码不用动**：

| 项 | 开发板 DC-YM568 | 真板（自研底板） | 说明 |
|---|---|---|---|
| `DDCJ_MODBUS` | `rtu:/dev/ttyS1@115200` | **不变** | 真板 RS485 走 `UART4_M1`（pin 150/151）→ 仍是 uart4 / `ttyS1` |
| 触摸 | I²C1 | **I²C5**（pin 157/158；RST 136、INT 142） | 应用不改；`i2cdetect -y 5` 应见 **0x5D** |
| U 盘口 | `USB2_HOST2` | **`USB3_HOST1`**（pin 231/232） | **⚠ 12-04 更正：dts 不是双 PHY**——`&usbhost30` + `&usbhost_dwc3` 置 okay，但 `&combphy1_usq` 回 **`disabled`**、挂**单 PHY** + `maximum-speed="high-speed"`；原因与验证见 `docs/history/真板/真板u盘usb排查现状.md` |
| 显示 | `vnc:size=600x1024` | 先 `vnc`，稳定后再 `eglfs` | 屏还没点亮过，**第一次上电别直接 eglfs**，起不来就是黑屏、无从判断 |

**第一次上电建议顺序**：只给 12 V → 量 3.3 V / 5 V 轨 → 串口 `ttyFIQ0`（1500000）看到启动日志
→ 网络通 → VNC 出画面 → 再动 eglfs / 点屏。真屏的旋转口径见 §7.3。

---

## 七、部署与板上截图

### 7.1 部署

推荐：`bash 交叉编译.sh deploy`。它做的是：

```text
scp 新二进制 → /root/qt-app/ddcj_terminal.new
systemctl stop ddcj-hmi
mv -f .new ddcj_terminal && chmod +x
systemctl start ddcj-hmi
```

不能直接 scp 覆盖正在运行的可执行文件（`ETXTBSY`，报 `dest open: Failure`），必须"传临时名 → 停服务 → 原子替换 → 启动"。

手动等价：

```bash
export SSHPASS=123456
sshpass -e scp ~/rk3568/build/ddcj_terminal root@192.168.137.209:/root/qt-app/ddcj_terminal.new
sshpass -e ssh root@192.168.137.209 \
  'systemctl stop ddcj-hmi; mv -f /root/qt-app/ddcj_terminal.new /root/qt-app/ddcj_terminal;
   chmod +x /root/qt-app/ddcj_terminal; systemctl start ddcj-hmi'
```

### 7.2 板上批量截图（应用自带）

```bash
# 板上执行（先停服务，避免 5900 冲突）
systemctl stop ddcj-hmi
cd /root/qt-app
rm -rf shots_new && mkdir -p shots_new
env QT_QPA_PLATFORM=vnc:size=600x1024 QT_QUICK_BACKEND=software \
    DDCJ_MODBUS=rtu:/dev/ttyS1@115200 \
    DDCJ_SHOT_DIR=/root/qt-app/shots_new \
    ./ddcj_terminal
systemctl start ddcj-hmi
ls /root/qt-app/shots_new | wc -l    # 37
```

取回 Windows：

```bash
sshpass -e scp 'root@192.168.137.209:/root/qt-app/shots_new/*.png' /mnt/d/软件/TightVNC/shot/
```

### 7.3 换真屏（DSI + eglfs）——旋转只在一处做

真屏 MX070WS115-A0 原生 **1024×600 横向**，设计稿是 **600×1024 竖向**，两者差 90°。
**旋转由系统层做，界面代码不参与**——这样方向只有一个来源，不会两边各转一次变成 180°。

`/etc/systemd/system/ddcj-hmi.service` 的 `[Service]` 段：

```ini
Environment=QT_QPA_PLATFORM=eglfs          # 不再是 vnc:size=600x1024
Environment=QT_QPA_EGLFS_ROTATION=90       # 90 或 270，按装配方向定
Environment=QT_QUICK_BACKEND=            # 清空：eglfs 有 GPU 上下文，别再走 software
```

装完 `systemctl daemon-reload && systemctl restart ddcj-hmi`，然后核两件事：

1. **界面正立、底栏在物理下方**。`journalctl -u ddcj-hmi` 的 `[启动]` 行会打印 `screenAvail`——
   配对了就是 **600×1024**（QScreen 已被系统转成竖向）。若仍报 1024×600，说明旋转没生效，
   界面会自己兜底转一次（见 §4.4 `DDCJ_UI_ROTATE`），这种"系统没转、代码转了"也能用，但方向可能反。
2. **触摸落点跟不跟着转** —— ⚠ **未验证，真屏首件必须实测**：点四个角，看落点是否偏 90°。
   偏了就补一层（二选一，按板上实际用的是 evdev 还是 libinput）：
   - evdevtouch：`Environment=QT_QPA_EVDEV_TOUCHSCREEN_PARAMETERS=rotate=90`
   - libinput：`Environment=LIBINPUT_CALIBRATION_MATRIX="0 1 0 -1 0 1 0 0 1"`（90° 的一种写法，实测再定）

> **★ 唯一原则：显示和触摸的旋转要么都由系统给，要么都由校准给；不要一处系统转、另一处界面再转。**
> `DDCJ_UI_ROTATE` 那段只在 QScreen 报横向时才激活，是"系统没配旋转"的保险丝，正常部署下永不触发。

### 7.4 rotate 模式的弹窗/键盘截图基线清单（G-110）

**为什么单列一份**：竖装屏（`QT_QPA_EGLFS_ROTATION=90/270`，或 `DDCJ_UI_ROTATE` 兜底）下，
`main.qml` 把 `Overlay.overlay` 的 parent 改挂到 `canvas` —— 一处改动覆盖全部弹层
（DialogCard / FaceAuthDialog / Select / FaceLibrary / 软键盘）。这依赖 `QQuickOverlay` 的
两个**内部行为**：① overlay 在窗口完成时已创建；② 框架不会在后续布局/窗口事件里把它的
parent 复位。**不是公开契约**：Qt 升级或弹窗懒创建顺序变化时会静默失效 —— 主界面仍是正的，
所有弹窗/软键盘重新横置，界面上没有任何报错。本仓库单测不链接 Qt Quick、截不了屏，
所以用下面这份**截图基线**当闸门（`main.qml` 里重挂后另有一处自检告警，两道保险）。

**执行（rotate 必须真的开着；开发板/真板都照此跑）**

```bash
cd <build dir>
rm -rf /tmp/shots_rotate && mkdir -p /tmp/shots_rotate
QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=software DDCJ_UI_ROTATE=90   DDCJ_MODBUS=none DDCJ_SHOT_DIR=/tmp/shots_rotate ./ddcj_terminal
ls /tmp/shots_rotate | wc -l
```

真板 eglfs 下把 `QT_QPA_PLATFORM=xcb` 换成 `eglfs`，旋转由 `QT_QPA_EGLFS_ROTATION`
（systemd unit 里）给，`DDCJ_UI_ROTATE` 不设。⚠ **本清单在真板 eglfs 下尚未上板验证**，
首次执行按 §7.3 的顺序（先 VNC 出画面、再 eglfs、再截图）。

**基线核对项（全部通过才算 overlay 重挂仍有效）**

| # | 检查点 | 期望 | 不通过的含义 |
|---|---|---|---|
| 1 | 截图数量 | 与 rotate 关闭时**完全一致**（页面/滚动/弹窗三类都出图，弹窗文件名含 `_弹窗NN`） | 弹窗没被 `shotDialogList` 驱动 → 弹窗未创建或点击落点错 |
| 2 | 弹窗位置 | 任一 `_弹窗01` 图里卡片**在画面正中**、四周留白对称 | overlay 不在 canvas 坐标系里（parent 被复位） |
| 3 | 弹窗方向 | 卡片标题/正文与页面截图**同向**（竖排可读，不是转了 90°） | G-110 原始故障复现 |
| 4 | 遮挡关系 | 弹窗完整盖住页面，边缘不出现"横向露边/被裁一半" | scale/rotation 只作用了一半 |
| 5 | 模态遮罩 | 弹窗外的页面变暗（DialogCard 自带遮罩也在 canvas 内） | overlay 的遮罩层留在 canvas 外 |
| 6 | 软键盘方向（人工） | 参数设置 → 改密码：键盘从**底部**升起，按键文字与页面同向 | 键盘与弹层坐标系不一致 |
| 7 | 软键盘不穿透 | 点键盘左下角/屏幕最下沿不跳页（全屏吸收层在 z 1999999） | 吸收层没跟着 canvas 走 |

**升级检查项（Qt 版本变更时必须跑）**

1. 上表 1~3 逐张人工核对；把通过的图连同 `Qt.application.version` 一起归档当基线。
2. `journalctl -u ddcj-hmi | grep overlay` 不应出现
   `[overlay] ... 未生效` / `[overlay] Overlay.overlay 尚未创建` 告警。
3. 出现告警时：改回"每个弹窗自己 `parent: canvas`"，或换宿主；同步更新本清单。

### 7.5 真板 eglfs 视频性能复验清单（G-107）

**为什么必须复验**：早期"双路 15/20 fps"是在**开发板 + VNC + `QT_QUICK_BACKEND=software`**
上量的。12-14 真板已用两颗 IPC 验通**并发会话与同显**（板端基线 §14，两路 1080p 同显约 3 Mbps、拔插即显），
但那不等于 eglfs 下的渲染性能。真板走 `eglfs`（Mali-G52），而 `VideoView` 是 `QQuickPaintedItem`：每帧先 CPU 光栅成
QImage、再整帧上传成纹理（1024×600×3B×15fps ≈ 27 MB/s），与 software 后端完全不是一条路径。
**⚠ 本节所有阈值都是待验证口径，真板 eglfs 下尚未实测**（AGENTS.md 亦列为未验项）。

**测试拓扑（三负载同开）**：两路真 IPC（主/子码流各一）+ 录像在录一路 + AI 三模型常驻
（`DDCJ_AI_JOBS` 按任务指定 `face/helmet` 取 MIPI `/dev/video0` 或回退 `DDCJ_AI_SOURCE`），连续 30 分钟。

```bash
# 板上：手工起（别走 systemd，方便看 stderr）
systemctl stop ddcj-hmi
cd /root/qt-app
QT_QPA_PLATFORM=eglfs QT_QPA_EGLFS_ROTATION=90 DDCJ_MODBUS=rtu:/dev/ttyS1@115200 DDCJ_IPC1_URL='rtsp://<ipc1>' DDCJ_IPC2_URL='rtsp://<ipc2>' DDCJ_AI_SOURCE=/dev/video0 DDCJ_RECORD_URI='rtsp://<ipc1子码流>' DDCJ_MEM_PROBE=1 DDCJ_LOG_LEVEL=debug ./ddcj_terminal
```

```bash
# 另一终端：30 分钟采样（180 次 × 10 s，有界，不会挂死）
mkdir -p /root/perf && cd /root/perf
for i in $(seq 1 180); do
  { date +%T; cat /proc/loadavg; grep -E 'MemAvailable|CmaFree|CmaTotal' /proc/meminfo;
    ps -C gst-launch-1.0 -o pid,rss,pcpu,comm --no-headers;
    journalctl -u ddcj-hmi -n 40 --no-pager 2>/dev/null | grep -E 'fps|commLost|中断' ; } >> perf.log 2>&1
  sleep 10
done
```

**观测项与合格阈值**

| 观测项 | 采集方式 | 合格阈值（待真板确认） | 不达标含义 |
|---|---|---|---|
| 每路预览 fps | 视频页角标 / 日志 `[video] fps` | 主码流 ≥ **15**、子码流 ≥ **20**；三负载同开每路 ≥ **12** | CPU 光栅/纹理上传成瓶颈，或 IPC 给流不足 |
| 总 CPU | `top -b -n 1`（3~5 次取峰值） | 进程峰值 < **300%**（4 核占 3 核） | 光栅路径吃满核，需换 QSG/RGA |
| 负载 | `/proc/loadavg` | 1 分钟 < **3.0** | 同上；同时说明 AI 与视频争核 |
| commLost / 通信中断 | `journalctl` 30 分钟 | **0 次**误报 | 主线程被渲染/解码拖住 → Modbus 超时 |
| 渲染延迟 | 肉眼看切页/弹窗 | 切页 < **1 s**，无撕裂 | eglfs 下的 vsync/缓冲问题 |
| 退出收尾 | `time systemctl stop`（或 Ctrl+C 后到进程退出） | < **10 s**（两路并行后 ≈ 7 s + 余量） | 收尾串行或 gst 卡 EOS，见 §6.4 `TimeoutStopSec` |
| 内存 | 见 §7.6 | 见 §7.6 | — |

**不达标时的候选方向（按代价从低到高）**：① 降预览帧率/分辨率（子码流）；② `VideoView`
回归 `QSGSimpleTextureNode`（GL 纹理，跳过 QImage 中转）；③ RGA 直接把 NV12 转 RGBA 交纹理；
④ AI 与预览二选一（现在是 `/dev/video0` 单会话，本来就不能同时开）。

**归档**：把 `perf.log`、30 分钟末的 `cat /proc/meminfo`、`journalctl -u ddcj-hmi` 全量与本文
阈值表一起归档；表头写板型/镜像版本（`v14`）/IPC 型号，否则下次不可比。

### 7.6 真板双路 + 录像 + AI 内存基线测量清单（G-108）

**为什么单列**：真板只有 **2 GB RAM**，而"双路硬解 + 两路录像 gst 子进程 + AI 三模型常驻"
三件事同时吃内存：VPU 解码与 RGA 转换都从 **CMA/DMA 堆**分配，AI 的 RKNN 输入输出也要物理连续
内存。竞争失败的现场表现是**偶发黑帧 / gst 管线起不来**，日志里没有"内存不足"四个字，极难排查。
**⚠ 本清单尚未在真板上执行**，阈值是待验证口径。

**与 §7.5 用同一次压测**（同一进程、同 30 分钟、同三负载），额外打开两个内存观测源：
应用侧 `DDCJ_MEM_PROBE=1`（每 30 s 打 `[内存探针] arena/hblkhd/uordblks`），系统侧
`/proc/meminfo`（含 `CmaTotal` / `CmaFree`）。

```bash
# 起进程时（其余参数同 §7.5）
DDCJ_MEM_PROBE=1 DDCJ_LOG_LEVEL=debug ./ddcj_terminal

# 另一终端：30 分钟采样（180 次 × 10 s，有界）
mkdir -p /root/perf && cd /root/perf
for i in $(seq 1 180); do
  { date +%T
    grep -E 'MemTotal|MemAvailable|CmaTotal|CmaFree|CmaUsed' /proc/meminfo
    ps -C ddcj_terminal,gst-launch-1.0 -o pid,rss,pcpu,comm --no-headers
  } >> mem.log 2>&1
  sleep 10
done
# 应用侧堆水位（30 s 一条，直接抓日志即可）
journalctl -u ddcj-hmi --since '-35 min' --no-pager | grep '\[内存探针\]' > memprobe.log
journalctl -u ddcj-hmi --since '-35 min' --no-pager   | grep -iE 'cannot allocate|failed to allocate|分配失败|pipeline' > memerr.log
```

**判据（全部满足才算基线合格）**

| 观测项 | 采集来源 | 合格阈值（待真板确认） | 不通过的含义 |
|---|---|---|---|
| 可用内存 | `MemAvailable` | 三负载同开稳定期 ≥ **250 MB** | 系统侧已无余量，下一次分配随机失败 |
| CMA 余量 | `CmaFree` | ≥ **20 MB** 且 ≥ `CmaTotal` 的 **10%** | VPU/RGA 下一次起流会失败（黑帧/管线起不来） |
| 30 分钟净增长 | `MemAvailable` 首末差（去掉前 2 分钟预热） | 降幅 < **20 MB** | 疑似泄漏，配合 `[内存探针] uordblks` 二分 |
| 应用堆水位 | `[内存探针] uordblks` | 30 分钟增幅 < **5 MB** | 同上，可切 `DDCJ_NO_FAST/NO_SLOW/NO_REC` 定位 |
| gst 子进程 | `ps rss` | 每路 < **120 MB** | 硬解未生效（在软解）/ 多缓冲堆积 |
| 错误日志 | `memerr.log` | **0 行**（无分配失败/管线起不来） | 内存预算已破，需先减负载 |

**基线归档表（每次复验填一行，缺板型/镜像/IPC 型号则不可比）**

| 日期 | 镜像 | 板型 | IPC 主/子码流 | 稳定期 MemAvailable | CmaFree/CmaTotal | gst1 RSS | gst2 RSS | uordblks 增幅 | 结论 |
|---|---|---|---|---|---|---|---|---|---|
| — | v14 | 真板 | 待填 | — | — | — | — | — | 未上板验证 |

**结论用途**：这张表直接决定"AI 是否必须限单路"。若 `CmaFree` 长期低于 10%，即使当前没崩，
也应按 §7.5 的候选方向 ④ 把 AI 与预览拆开（板载 MIPI 单会话，本来就是二选一）。

---

## 八、单测

```bash
cd /mnt/d/it/实习/电卫士/qt-app/tests
qmake && make -j$(nproc)
./ddcj_pure_tests        # 85 项：CRC / RTU 切帧 / 记录区布局 / 信息区解析 / 加热启停校验 / raw 降采样
```

---

## 九、常见问题

| 现象 | 原因 / 处理 |
|---|---|
| 改了 QML 但界面没变 | 没重编 rcc：`touch qml.qrc && make`（`交叉编译.sh` 全量重建，不受影响） |
| 运行报 `XXX is not a type` | 新 QML 没登记进 `qml.qrc` |
| WSL 里窗口弹不出来 / `wl_display` 失败 | `-platform xcb` |
| 本机视频页写"未链接 GStreamer" | 本机没装 GStreamer dev；板上正常 |
| VNC 黑屏 | 缺 `QT_QUICK_BACKEND=software` |
| VNC 连不上 / 把上一个客户端踢了 | Qt VNC 只接 1 个客户端；`systemctl restart ddcj-hmi` |
| 部署报 `dest open: Failure` | 正在运行的可执行文件不能覆盖；走"临时名 + 停服务 + mv" |
| `pkill -f ddcj_terminal` 把 SSH 会话杀掉 | 用 `pkill -x ddcj_terminal` 或 `systemctl stop ddcj-hmi` |
| 板上查端口没有 `ss`/`netstat` | `grep ':170C' /proc/net/tcp /proc/net/tcp6`（170C = 5900） |
| 界面时间差 8 小时 | 板子时区/RTC：`timedatectl set-timezone Asia/Shanghai` + 校时，再重启 HMI |
| 找不到板子 IP | 确认插的是 `eth1`；ICS 是否运行；必要时并发扫 `192.168.137.2~254` 的 22 端口 |
| 屏上写「测试画面」/ 认证弹层没有实时画面 | 摄像头没配（`DDCJ_IPC*_URL` 为空），见 §0.2 ①；不是解码坏了 |
| 日志和记录里的时间是 2024 年 | 开发板 RTC 未同步，见 §0.1。时间本来就靠主板对时下发，开发阶段没接主板所以没处校，不影响功能 |
| 日志里出现 `TIOCSRS485 写失败` | **预期行为**：本板该 ioctl 只读不写，DE 方向由硬件 TX 自动换向电路独占（用户态仅 `tcdrain`），见 §0.2 ②（更正 2026-12-09，G-116） |
| AI 一直不出结果 | 先看 `DDCJ_AI_JOBS` 对应任务源（未设则回退 `DDCJ_AI_SOURCE`）指向的 URL/设备有没有配；没摄像头时用 `DDCJ_AI_SELFTEST=1` 自证推理链路（§4.4） |

---

## 十、板上数据与文件

| 内容 | 路径 |
|---|---|
| 可执行 / 运行日志 | `/root/qt-app/ddcj_terminal`；运行日志走 journald（`journalctl -u ddcj-hmi`），程序内滚动文件 `/root/qt-app/data/log/run.log`（2 MB × 6） |
| 报表 / 温度历史导出 | `/root/qt-app/data/export/` |
| 审计 CSV | `/root/qt-app/data/audit/export/` |
| 录像 / 抓图 | `/root/qt-app/data/record/` |
| 人脸库 | `/root/qt-app/data/face/face.db` + `data/face/<姓名>/*.jpg` |
| AI 模型 | `/root/models/{yunet,sface,helmet}.rknn` |

这些文件都会出现在屏上「文件管理」页，可从那里再导出到 U 盘。

---

## 十一、延伸阅读

| 文档 | 内容 |
|---|---|
| `开发资料/sdk/开发板接入与现状_给AI.md` | 断电恢复 / IP 三级定位 / paramiko / 静态 IP 回滚守护 |
| `docs/reference/环境地图.md` | 目录地图 / 硬件软件位置 / 一键启动入口 / 连板速查 |
| `docs/reference/触摸界面_功能与接口说明.md` | 逐页功能、后端接口、数据面真假、排版铁律（§0.2 = 2026-11-27 重构口径） |
| `docs/history/过渡/M9_设备树映射.md` | 原理图 ↔ dts 对照与上板验证命令 |
