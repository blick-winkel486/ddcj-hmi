# Qt 应用文档（跨阶段，从开发板一直用到真板）

> **2026-11-30 独立成目录**：`qt-app/` 是专门的应用软件，2026-10 在开发板上跑通、11-30 真板回来后继续用，
> 不属"开发板阶段"历史资料，因此按主题独立成 `guides/`（应用文档入口）+ `explanation/Qt/`（代码解读）。**源码在 [`qt-app/`](../../qt-app/)，
> 接手先从 [`qt-app/README.md`](../../qt-app/README.md) §0 看起**（改界面 / 编译 / 上板主线）。

## ★ 从开发板搬到真板：程序本身能用，但配置层要改

真板 11-30 实测：`ddcj-hmi` 服务 Started、`/dev/video0` 抓帧成功、硬件同为 RK3568 + Debian 11 + Qt 5.15.13 —— **二进制兼容没问题**。
但下面三条是**配置缺口，不是代码 bug**，照搬开发板配置会踩：

| # | 缺口 | 依据 | 怎么改 |
|---|---|---|---|
| 1 | 数据源仍是开发板 IPC RTSP（`DDCJ_IPC1_URL` / `DDCJ_IPC2_URL`） | AI 取帧层 `aivision.cpp` 已支持 `/dev/video0`（MIPI 就是它），但**视频预览 / 录像链路只有 RTSP**，源码里搜不到 v4l2 | AI 用 `DDCJ_AI_JOBS` 按任务指定源（如 `face=/dev/video0,helmet=/dev/video0`，未设项回退 `DDCJ_AI_SOURCE=/dev/video0`）；视频页 / 录像要补 V4L2 支持或继续用 IPC |
| 2 | 部署脚本写死开发板 IP `192.168.137.209` | `qt-app/交叉编译.sh` 的 `deploy` 分支 | 真板调试通道 = **Type-C ADB**（`adb push` 二进制 + `systemctl restart ddcj-hmi`，秒级生效）或串口；RNDIS（`192.168.42.1` / `169.254.x`）需手动 `systemctl start ddcj-usbgadget`，**镜像默认不启用**（与 adbd 抢 UDC 会让 ADB 掉线） |
| 3 | 主板 Modbus 已读通、写与语义待回（台账 **P03**） | 12-08 真板 `rtu:/dev/ttyS1@115200` unit 1 已读主板寄存器正常应答；线圈回读位 / `0x0104` 合并态 / Q1~Q11 语义仍待主板方 | 已接；写回执与异常应答语义等 Q1~Q11 回复后再收口（见 `status/项目现状.md` §3.2） |

> 真板系统 / 镜像 / 外设的实测结论在 [`../reference/板端环境与外设接入基线.md`](../reference/%E6%9D%BF%E7%AB%AF%E7%8E%AF%E5%A2%83%E4%B8%8E%E5%A4%96%E8%AE%BE%E6%8E%A5%E5%85%A5%E5%9F%BA%E7%BA%BF.md) 与 [`../history/真板/`](../history/%E7%9C%9F%E6%9D%BF/)，本文只管应用层。

## 读哪篇

| 你想问什么 | 看哪篇 |
|---|---|
| 改界面 / 编译 / 上板 / 数据源环境变量 | `qt-app/README.md`（源码目录，本目录不复制） |
| 当前 18 页 / 5 Tab 的 QML 怎么组织 | [`QML界面层代码解读.md`](../explanation/Qt/QML%E7%95%8C%E9%9D%A2%E5%B1%82%E4%BB%A3%E7%A0%81%E8%A7%A3%E8%AF%BB.md)（11-27 后口径最新） |
| 后端模块怎么拆 | [`DDCJ后端核心模块代码解读.md`](../explanation/Qt/DDCJ%E5%90%8E%E7%AB%AF%E6%A0%B8%E5%BF%83%E6%A8%A1%E5%9D%97%E4%BB%A3%E7%A0%81%E8%A7%A3%E8%AF%BB.md) · [`核心模块职责与分工：AppCore 装配层.md`](../explanation/Qt/%E6%A0%B8%E5%BF%83%E6%A8%A1%E5%9D%97%E8%81%8C%E8%B4%A3%E4%B8%8E%E5%88%86%E5%B7%A5%EF%BC%9AAppCore%20%E8%A3%85%E9%85%8D%E5%B1%82.md) |
| 视频 / AI 取帧 | [`HMI 视频与AI模块代码解读.md`](../explanation/Qt/HMI%20%E8%A7%86%E9%A2%91%E4%B8%8EAI%E6%A8%A1%E5%9D%97%E4%BB%A3%E7%A0%81%E8%A7%A3%E8%AF%BB.md) |
| Modbus 主站 | [`Qt Modbus 主站代码逐行解析（业务调度 · 主站协议 · TCP_RTU 双传输）.md`](../explanation/Qt/Qt%20Modbus%20%E4%B8%BB%E7%AB%99%E4%BB%A3%E7%A0%81%E9%80%90%E8%A1%8C%E8%A7%A3%E6%9E%90%EF%BC%88%E4%B8%9A%E5%8A%A1%E8%B0%83%E5%BA%A6%20%C2%B7%20%E4%B8%BB%E7%AB%99%E5%8D%8F%E8%AE%AE%20%C2%B7%20TCP_RTU%20%E5%8F%8C%E4%BC%A0%E8%BE%93%EF%BC%89.md) |
| Qt 模块划分 | [`Qt 应用代码组织（模块划分与协作）.md`](../explanation/Qt/Qt%20%E5%BA%94%E7%94%A8%E4%BB%A3%E7%A0%81%E7%BB%84%E7%BB%87%EF%BC%88%E6%A8%A1%E5%9D%97%E5%88%92%E5%88%86%E4%B8%8E%E5%8D%8F%E4%BD%9C%EF%BC%89.md) |
| QML 语法本身 | [`QML语法与运行机制.md`](../explanation/Qt/QML%E8%AF%AD%E6%B3%95%E4%B8%8E%E8%BF%90%E8%A1%8C%E6%9C%BA%E5%88%B6.md) |
| 界面功能 / 点表 / 文件管理 | [`触摸界面_功能与接口说明.md`](../reference/%E8%A7%A6%E6%91%B8%E7%95%8C%E9%9D%A2_%E5%8A%9F%E8%83%BD%E4%B8%8E%E6%8E%A5%E5%8F%A3%E8%AF%B4%E6%98%8E.md) · [`触摸界面与主板点表一致性分析.md`](../reference/%E8%A7%A6%E6%91%B8%E7%95%8C%E9%9D%A2%E4%B8%8E%E4%B8%BB%E6%9D%BF%E7%82%B9%E8%A1%A8%E4%B8%80%E8%87%B4%E6%80%A7%E5%88%86%E6%9E%90.md) · [`文件与记录管理说明.md`](../reference/%E6%96%87%E4%BB%B6%E4%B8%8E%E8%AE%B0%E5%BD%95%E7%AE%A1%E7%90%86%E8%AF%B4%E6%98%8E.md) |
| 软件方案 / 架构 | [`软件方案_七寸智能操作终端.md`](../explanation/Qt/%E8%BD%AF%E4%BB%B6%E6%96%B9%E6%A1%88_%E4%B8%83%E5%AF%B8%E6%99%BA%E8%83%BD%E6%93%8D%E4%BD%9C%E7%BB%88%E7%AB%AF.md)（评审用完整方案）· [`软件架构设计方案_v3_七寸智能操作终端.md`](../explanation/Qt/%E8%BD%AF%E4%BB%B6%E6%9E%B6%E6%9E%84%E8%AE%BE%E8%AE%A1%E6%96%B9%E6%A1%88_v3_%E4%B8%83%E5%AF%B8%E6%99%BA%E8%83%BD%E6%93%8D%E4%BD%9C%E7%BB%88%E7%AB%AF.md)（现行架构，含 v2 附录） |

> 2026-12-13 重构后：入口留 `guides/`，代码解读归 `explanation/Qt/`，功能/点表/文件管理归 `reference/`；`需求确认文档.md` 是跨阶段需求权威，在 `docs/reference/`。
