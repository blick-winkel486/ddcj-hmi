# HMI 视频与AI模块代码解读

本文解读 5 个源文件、共 3394 行代码：一套跑在 RK3568（Debian + Qt5/QML + GStreamer + RKNN）上的断路器柜 HMI，负责柜内视频预览、AI 检测（人脸/安全帽）、事件录像、文件管理与维保授权。

代码里真正值得学的不只是 API 用法，而是三条被反复用注释固化的工程纪律：

- **帧只有一个来源**：AI 只复用正在预览的那一帧。相机本身允许多路并发（12-14 实测，见 [`reference/板端环境与外设接入基线.md`](../../reference/%E6%9D%BF%E7%AB%AF%E7%8E%AF%E5%A2%83%E4%B8%8E%E5%A4%96%E8%AE%BE%E6%8E%A5%E5%85%A5%E5%9F%BA%E7%BA%BF.md) §14），但"顺手再开一路"要多付一路解码与带宽，且抓到的未必是眼前这一帧。
- **耗时操作绝不压主线程**：Modbus 轮询（2000 ms 周期）与界面共用同一条事件循环，主线程被按住 1.5 秒，现场看到的就是"通信中断"。
- **没有的东西不能显示成有**：没配 IPC 就标"测试画面"，模型没加载就说"模型不可用"，文件没落盘就不登记。这条纪律是全篇出现次数最多的注释主题。

## 目录

- [1. 代码全景：五个文件各管什么](#toc-1)
- [2. 全局约束：锁与"跨线程"的三条铁律](#toc-2)
- [3. VideoView：一个"会自己看病"的视频控件](#toc-3)
- [4. AiVision：取帧策略比模型更值得学](#toc-4)
- [5. InferenceManager：调度层的三个早退](#toc-5)
- [6. MediaStore：把"文件"当成一笔账来管](#toc-6)
- [7. FaceService：三段拼图与一条线程红线](#toc-7)
- [8. 横向专题：这批代码真正可迁移的经验](#toc-8)

---

<a id="toc-1"></a>
## 1. 代码全景：五个文件各管什么

| 文件               | 类 / 职责                                | 核心入口                                               | 依赖                           |
| ---------------- | ------------------------------------- | -------------------------------------------------- | ---------------------------- |
| videoview.cpp    | VideoView，QQuickPaintedItem 视频预览控件    | start / buildPipeline / paint                      | gst_parse_launch + appsink   |
| aivision.cpp（上）  | AiVision，取帧策略 + 三个 RKNN 模型推理          | grabFrame / detectFaces / detectHelmet / embedFace | RKNN + gst-launch 子进程        |
| aivision.cpp（补）  | InferenceManager / InferenceTask，推理调度 | runFrame / process / onTaskDone                    | QThread + AiVision + 比对钩子    |
| media_store.cpp  | MediaStore，录像、抓图、文件台账、U 盘导出           | startEventRecord / saveSnapshot / exportFile       | QProcess + /proc/mounts      |
| face_service.cpp | FaceService，人脸库 CRUD 与采集识别            | recognizeAsync / enrollAsync                       | FaceStore(SQLite) + AiVision |

### 1.1 一帧画面有四条消费路径

理解这套代码的关键，是先看清"一帧"怎么被复用：

1. **预览**：VideoView 自己的 appsink 拿到 NV12→RGBA 帧，`m_frame` 是唯一副本。
2. **AI**：不另开流，按优先级取「预热流最新 jpg → 预览实例的 `currentFrame()` → 无人占会话时冷抓一帧」。
3. **抓图/录像**：抓图优先取预览当前帧；录像走独立 gst 子进程（depay + mp4mux，不解码）。
4. **人脸采集**：复用 AI 取帧，再走 YuNet → SFace。

这四条路径的取舍逻辑是一致的：**能复用就复用，不能复用就明确失败，而不是悄悄再开一条路。**

### 1.2 三条线程

| 线程                     | 谁在里面跑                                              | 允许做什么                        |
| ---------------------- | -------------------------------------------------- | ---------------------------- |
| GUI/主线程                | QML、VideoView 定时器、InferenceManager 调度、FaceStore 查库 | 碰 QObject、碰 SQLite、做内存拷贝级操作  |
| GStreamer streaming 线程 | `VideoView::onNewSample`                           | 只拷帧 + 置标志，绝不碰 QQuickItem     |
| 后台工作线程                 | 抽帧、导出、AI 推理、人脸识别                                   | 只做文件 IO / 纯计算，不碰库、不碰 QObject |

<a id="toc-2"></a>
## 2. 全局约束：锁与"跨线程"的三条铁律

代码里有 5 把锁，职责划分得很干净，这是阅读顺序上应该先掌握的东西：

| 锁                        | 保护对象                                        | 谁用                |
| ------------------------ | ------------------------------------------- | ----------------- |
| `registryMutex()`（文件级静态） | `videoRegistry()`：RTSP 地址 → VideoView* 的登记表 | 主线程增删，后台线程查询      |
| `m_mtx`（成员）              | `m_frame / m_fresh / m_frames / m_fps`      | streaming 写、GUI 读 |
| `g_stateMx`（文件级静态）       | 预热进程 `g_warm`、`g_warmDir`、`g_aiErr`、模型探测缓存  | 主线程 + 后台线程        |
| `g_frameMx`              | `g_lastFrame`（给认证弹层显示用）                     | 任意线程              |
| `static QMutex mx`（函数内）  | 编码器探测结果缓存                                   | 后台探测 + 录制取结果      |

三条铁律：

- **查表 + 取帧必须在同一把锁内完成**（`frameForSource`）。只返回裸指针的话，两步之间页面可能已被销毁，后台线程会踩空。
- **锁内不做慢操作**。`warmFrameFor` 只在锁里读"目录字符串"，JPEG 解码放到锁外；`readLatestJpg` 的注释写得很直白："避免挡住取帧"。
- **QSqlDatabase 连接归属创建线程**。AI 后台线程只产 128 维特征，查库/写库一律 `invokeMethod` 回主线程 —— 破例一次就是随机的 `database is locked`。

<a id="toc-3"></a>
## 3. VideoView：一个"会自己看病"的视频控件

### 3.1 构造：三个定时器分担三件事

```cpp
m_tick.setInterval(33);   // ~30Hz：只负责"有帧就重绘 + 撤遮罩"
m_sec.setInterval(1000);  // 1s：算实测帧率、判实时性
m_busTimer.setInterval(200); // 200ms：轮询 gst bus 的错误/EOS
```

拆成三个周期是有道理的：重绘要快（33 ms），帧率统计只需秒级，总线轮询要跟上错误但不必每帧一次。

- `m_tick` 里先取 `m_fresh` 再复位，只有新帧才 `update()`，避免无帧时空转重绘。
- 首帧一到**立刻**把 `m_waitSince` 清零并撤掉遮罩。注释给了理由：等整秒结算的话，"画面已经出来了、遮罩还盖着最多 1 秒"，用户感知就是"点了没反应"，巡检截图也永远抓到遮罩那版。
- `m_sec` 用"这一秒真到了几帧"算 fps，而不是管线的标称值：网络抖动时标称 15 实际 3，界面必须显示 3，运维才知道该查码流还是查线。

> 这里有一处小瑕疵值得记：`else if (m_live)` 分支里直接 `m_live = false; emit statusChanged();`，没有走 `setStatus()`，状态文案其实还是上一秒的"实时 N fps"。要等 15 秒后 `pollBus` 才把它换成"无信号"。从"不假装"的原则看，这一秒的文案是滞后的。

### 3.2 登记表：一张被两个线程共用的 QHash

```cpp
static QMutex &registryMutex();          // 一把文件级静态锁
static QHash<QString, VideoView*> &videoRegistry();  // 地址 → 实例
```

为什么不抓图时另开一路 RTSP？注释列了三条：会话数受限、另起一路拿到的往往不是眼前这帧、慢（实测撞 12 s 超时）。

登记表的语义演进过一次，这是全篇最有教学价值的一处：

- **旧语义**：`setSource` 时就登记，只在析构里摘除。
- **新语义**：登记 = "这一刻真的在出帧"，由 `buildPipeline()` 登记、`teardown()` 摘除。

触发这次修正的是一个真实故障：页面改成常驻复用后，离开视频页只停管线不停登记，于是 `AiVision::startWarm()` 以为"视频页正在预览"而拒绝开预热流，人脸认证拿不到画面；`grabFrame()` 则去取一个已停掉的预览帧，永远拿到空。

**教训很通用：登记表的语义必须是"当前事实"，而不是"曾经创建过"。**

### 3.3 管线设计：一行一行的性能账

默认 RTSP 管线（`buildPipeline`）：

```cpp
rtspsrc location="%1" latency=200 !
decodebin !
videoscale !
video/x-raw,format=NV12,width=640,pixel-aspect-ratio=1/1 !
videoconvert ! video/x-raw,format=RGBA !
appsink name=sink max-buffers=1 drop=true sync=false
```

六个看似多余的细节，每个都对应一次实测踩坑：

| 写法                              | 不这么写会怎样                                                                              |
| ------------------------------- | ------------------------------------------------------------------------------------ |
| `decodebin` 而非写死 `rtph264depay` | 第一颗真 IPC 推的是 H.265，写死链路直接 not-negotiated，界面全黑，手撸 rtph265depay 又能出图，极易误判成"Qt 的问题"     |
| 先缩 NV12 再转 RGBA                 | 反过来是每帧转换 1920×1080×4 字节，实测 1.0 fps；正确顺序 + RGA 到 14.3 fps                             |
| `pixel-aspect-ratio=1/1`        | 只写 width=640 时 videoscale 保持显示比例但不改像素数，输出 640×1080 + PAR=3/1，QPainter 不管 PAR，画面被横向压扁 |
| `max-buffers=1 drop=true`       | 网络一抖就积压出几秒延迟，人看到的画面比现场晚半拍，排查故障时会直接误导判断                                               |
| `sync=false`                    | 按时间戳等待，同样引入延迟                                                                        |
| `location` 加引号                  | URL 里的 `!` 会被 `gst_parse_launch` 当成管线分隔符                                             |

另外还有两个"启动前的一次性开关"：

```cpp
if (!qEnvironmentVariableIsSet("GST_VIDEO_CONVERT_USE_RGA"))
    qputenv("GST_VIDEO_CONVERT_USE_RGA", "1");
gst_init(nullptr, nullptr);
```

- 必须在 `gst_init` / 建管线**之前**设，插件在实例化时读这个变量；不设的话 1080p NV12→RGBA 软件转换把 CPU 吃满。
- `gst_init` 的 argv 给空是故意的：真传命令行的话，Qt 的 `-qmljsdebugger` 会被 gst 当自己的选项，直接报错退出。

### 3.4 onNewSample：streaming 线程里只做三件事

```cpp
gst_app_sink_pull_sample → 读 caps 的 w/h → map → 拷进 m_frame
```

细节都在"不做什么"上：

- 不碰任何 `QQuickItem`/`QWidget`，否则随机崩溃或花屏。
- 尺寸没变就复用同一块内存：640×360 RGBA 每帧新建一次 ≈ 900 KB，每秒十几次分配，压测时会被误判成内存泄漏。
- 首帧只打一条 `qInfo`：界面上的 fps 是推算的，这条日志才是"管线真出画面"的硬证据。
- `rowBytes = qMin(stride, map.size/h)` 是对行跨距的保护，防止 caps 跨距与缓冲区长度不一致时越界读。

### 3.5 pollBus：把"黑屏"翻译成可执行的结论

|                     |                   |
| ------------------- | ----------------- |
| 200 ms 轮询只取 \`ERROR | EOS\` 两类消息，然后分三路： |

1. **没有消息但超过 15 秒仍无首帧** → 报"无信号：15 秒内没有画面（IPC 不可达 / 地址不对 / 编码不是 H.264，可用 DDCJ_IPC_PIPE 换管线）"，并 5 秒后重建管线。理由是 IPC 重启后旧管线的 socket 已经死了，不重建就永远黑。
2. **ERROR** → 解析 `GError`，把错误原因直接显示在状态行。
3. **EOS** → "流已结束"。

管道重建用 `m_restarting` 加锁式布尔量防重入，`QTimer::singleShot(5000, ...)` 执行。

> 一处可以更严谨的地方：`teardown()` 不清 `m_restarting`，`setSource()` 里"就地重连"会立刻 `buildPipeline()`，而挂起的 5 秒重建定时器仍会再触发一次 `buildPipeline()`。功能上不会泄漏（`buildPipeline` 内部先 `teardown`），但等于换地址后 5 秒又被无谓重启一次流。

### 3.6 paint：为什么从 QSG 换成 QPainter

注释记录了一次稳定崩溃：`updatePaintNode` 每帧 `createTextureFromImage` + `node->setTexture()`，在 `QT_QUICK_BACKEND=software` 下稳定崩在 `QSGSimpleTextureNode::setTexture+0x70`。换成 `QQuickPaintedItem` 后由 QPainter 直接画 QImage，软件后端原生支持，彻底不碰 QSGTexture 的创建释放。

绘制本身只有三步：算"裁切填满"的目标矩形、开平滑、按需旋转 180°。

```cpp
const qreal s = qMin(box.width()/img.width(), box.height()/img.height());   // 等比 Fit（12-09 起）
```

- **12-09 由 Crop 改为 Fit**：原来 `qMax` 铺满是为 16:9 横帧设计的；取景改竖幅后，
  横框铺满会把竖图上下裁掉大半张脸（录入框只留中段约 32%）。Fit 完整显示、居中留边。
- 真正决定"裁不裁"的是**框与帧的比例**：MIPI 现出 **640×1080**（≈0.5926；ISP 全幅裁中间、不缩放），
  取景框仍是同比例竖框（录入 `160×270`、授权 `110×186`）——比例一致时 Fit 与 Crop 等价，都铺满；
  比例万一漂移，Fit 只留边、不变形也不裁人。
  （2026-12-11：早先的 384×648 是"全幅缩到 384"的产物，人脸会被横向压扁；现由 `videocrop` 居中裁 640 宽。）
- 旋转只支持 0/180：90/270 会让裁切目标矩形宽高互换，现场没有这种装机场景，不做没验证过的支持 —— 这同样是"不假装支持"。
- `m_rotate` 只影响显示，`m_frame` 里仍是摄像头原始方向，所以 AI 侧必须单独处理翻转（见 4.4）。

> 这里在 `m_mtx` 锁内直接 `drawImage`，注释明说这是权衡：省掉每帧 900 KB 的深拷贝，代价是 streaming 线程可能要等一次 drawImage（几毫秒）。可接受，但如果要再优化，正确做法是双缓冲指针交换，而不是加锁粒度。

<a id="toc-4"></a>
## 4. AiVision：取帧策略比模型更值得学

这个文件有两半：前半（1122 行）是"怎么在不干扰预览的前提下拿到一帧" + 三个 RKNN 模型推理，后半（240 行）是推理调度。

### 4.1 来源解析：一个字符串映射四种物理源

```cpp
static QString ipcUrlForSource(const QString &src)
```

`DDCJ_AI_SOURCE` 支持四种写法：`ipc`/`ipc1` → `DDCJ_IPC1_URL`、`ipc2` → `DDCJ_IPC2_URL`、完整 `rtsp://`、`/dev/videoN`（MIPI/CSI）、本地 jpg/png（离线验模型）。现行多任务配置优先读 `DDCJ_AI_JOBS`（例 `face=/dev/video0,helmet=/dev/video0,cabinet1=ipc1:sub,cabinet2=ipc2:sub`），逐任务解析、未设项回退 `DDCJ_AI_SOURCE`；统一入口为 `AiVision::sourceForJob(job)`（底层纯函数 `ai_cfg::resolvedJobSource()`），人脸/安全帽门控、预热、取帧与柜内任务都走它，不再各自直读 `DDCJ_AI_SOURCE`。`sourceDescription()` 按 Face 任务源翻译成一句人话显示在界面，离线验模型也能复用同一条链路 —— 这是把"配置"当"接口"设计的典型好处。

### 4.2 冷抓帧 captureViaGst：为什么要用"文件大小稳定"收尾

```cpp
rtspsrc location=%1 latency=200 ! decodebin ! videoconvert ! videoscale
! video/x-raw,width=640,pixel-aspect-ratio=1/1 ! jpegenc ! filesink location=%2
```

- `rtspsrc` 和 `v4l2src` 都不会"录一帧就自己退"，没有 `num-buffers` 可用（`rtspsrc` 根本没这个属性），所以只能靠"文件大小连续两次不变且 > 2 KB"判断写完，最长等 8 秒再 kill。
- **只定宽度 + 钉 PAR=1/1**：写死 `width=640,height=640` 会把 16:9 拉成正方形，脸被压扁，实测同一张脸相似度从 0.62 掉到 0.07。
- **柜内确认帧只在网格化时裁一次 ROI**：冷抓不再把 ROI 填进 `CaptureSpec` 交给 `videocrop` 先裁，随后 `gridFromImage` 又用同一 ROI 二次裁切；现冷抓全幅，再按归一化 ROI 网格化一次，与基线/实时预览保持同一坐标空间。
- **写盘原子化**：`saveSnapshot` 先写同目录 `.tmp` 再重命名成最终 `.jpg`，失败/中断删除临时文件，不残留半截 JPG。
- **台账扫描覆盖审计导出子目录**：`scanAuxDirs`/`reconcileManagedFiles` 对 `data/audit` 递归一层，`audit/export/*.csv` 重启后仍在文件管理台账中。

### 4.3 预热流：把"随时能看一眼"变成常态

```
MIPI（/dev/video0）：v4l2src device=/dev/video0 io-mode=4 ! videoconvert
                    ! videoscale ! video/x-raw,width=384,height=648
IPC（rtspsrc）：     rtspsrc latency=0 ! decodebin ! videoconvert
                    ! videoscale ! video/x-raw,width=480,pixel-aspect-ratio=1/1
两者之后统一：       ! videoconvert ! video/x-raw,format=RGB
                    ! videorate ! video/x-raw,framerate=15/1
                    ! jpegenc quality=70 ! multifilesink location=<dir>/f%03d.jpg max-files=8
```

设计要点：

- 预热目标源取 `sourceForJob(Face)`；`stopWarmPipe` 只停管道、不清 `m_warmSrc`，切源重启不会回退到环境默认源。预热流现行已改进程内 appsink（见 `reference/板端环境与外设接入基线.md` §16.4）；首帧未落盘时 `FaceService::acquireFrame` 会等待重试直到首帧或超时，不再第一次 grab 空帧就返回空。
- **帧率分档（2026-12-11）**：取景弹层 **8 fps**（原 15 fps 会把曝光时间压到 1/15 s，暗光下"越看越糊"）；
  常驻检测 **2 fps**。只留最近 8 张。
- **两条分支的比例必须分开**：MIPI 走「ISP 全幅 1920×1080 → `videocrop left=640 right=640`（中间 640×1080）」；
  IPC 是 16:9 横图 → 只钉宽度并保持 PAR，硬钉竖尺寸会把横图压成竖条、人脸直接变形（与冷抓同一口径）。
- **编码：硬件 `mppjpegenc rc-mode=vbr bps=40000000`（NV12 输入）**。软件 `jpegenc` 在 640×1080 只有
  2 fps、CPU 190%；硬件 8 fps、CPU 约 19%。⚠ `mppjpegenc` 默认 `rc-mode=cbr` + `bps=0` 会把单帧压到
  约 11.8 KB（细节/色度全丢，看着又灰又糊），且此时 `q-factor` 完全无效；RGB 输入会 SIGSEGV。
  详见《板端调试/取景画质与编码链路排查.md》。
- 早期"必须显式转 RGB"的说法不成立：真实原因是 IQ 强制灰度（2026-12-11 已修，见 `docs/history/真板/GC2053彩色排查与修复.md`），
  现在 NV12 直供硬件编码，色彩正常。
- `max-files=8` 只留最近 8 张；`readLatestJpg` 再按 `lastModified` 过滤掉超过 3 秒的旧帧，防止预热卡住时喂给模型一张"陈年旧照"。
- **视频页正在预览时拒绝开预热**：预览帧就在手边，没必要多开一路解码（会话数不是瓶颈，12-14 实测）。

### 4.4 取帧决策：三级优先 + 一条硬性拒绝

```cpp
⓪ 预热流在跑 → 读最新 jpg，必要时旋转 180°
① 有预览实例 → 用它的 currentFrame()；**空帧就直接返回空**
② 没有预览实例 → 冷抓一帧（这时摄像头会话是空的，不会挤掉谁）
③ 非 IPC 源（V4L2）→ 冷抓，无会话限制
```

第 ① 步的"直接返回空"是全篇最值得记的一条：**AI 是"顺带看一眼"，不能为了它把操作员正在看的画面干掉。** 2026-10-30 的现象是 AI 跑一次、断路器室变"无信号·正在连接…"。

> 注意这里有个逻辑边界：走冷抓（②）前判断的是"有没有预览实例"，不是"有没有人在看"。视频页关了但页面对象还活着（登记表未摘）时，理论上仍会判成"有预览"。代码靠"停流即摘登记"来保证这两者等价，属于靠约定维持的不变式，迁移代码时要小心。

第四个细节是**翻转**：

```cpp
if ((rotationForSource(src) % 360 + 360) % 360 == 180)
    img = img.transformed(QTransform().rotate(180));
```

`paint()` 里的翻转只影响显示，`m_frame` 仍是原始方向。现场这颗 IPC 是倒装的，AI 侧不翻转时 YuNet 一张脸都检不出来（实测 0 张）。

### 4.5 hasReusableFrame：给主线程定时器加的门禁

```cpp
本地图片 → true；预热流在跑 → true；视频页开着 → true；其余 → false
```

这个函数存在的唯一目的，是让 `InferenceManager` 的 5 秒定时器**绝不在定时器里冷抓 RTSP**。冷抓一次 1~2 秒，而这轮跑在主线程，结果就是日志里"明明收到完整 125 字节应答帧"、主站却判超时。注释给了对照数据：裸串口读同一配置区 12 ms 回，HMI 里 1500 ms 都收不到。

### 4.6 YuNet 人脸检测（detectFaces）

流程六步，每步都有可讲的东西：

1. **letterbox 到 640×640**：等比缩放 + 居中 + 四周补 0，输出 BGR888 连续缓冲，`0~255` 不归一化（与离线 `yunet_decode.py` 严格对齐）。预处理与离线脚本一致，是"板上和 PC 结果对不上"这类问题的第一道保险。
2. **u8 → float32**：`fin[i] = float(bgr[i])`，**不除 255**。
3. **RKNN 前向**：`pass_through=0`、`FLOAT32`、`NHWC`（模型输入 dims=[1,640,640,3]）。
4. **按名字绑定 12 个输出**：实测名字形如 `cls_8/obj_8/bbox_8/kps_8`，用"前缀 + 后缀"两个 lambda 匹配到 `PerStride{stride, grid, cls, obj, bbox, kps}`。按名字而不是按序号，是因为导出顺序会变。
5. **解码**：

```cpp
score = sqrtf(cls * obj);                       // 几何平均，与离线脚本一致
cx = (gx + bbox[4i+0]) * stride;  w = expf(bbox[4i+2]) * stride;
lm = (gx + kps[10i+2j]) * stride;               // 关键点是"相对本格左上角的偏移"
```

1. **NMS + 坐标还原**：按分数排序，IoU > 0.3 抑制，最多留 16 个；框与关键点都先减 pad 再除 scale 回到原图坐标。

值得注意的对比：**YuNet 输出是"相对网格的 t"，YOLOX（4.7）输出是"绝对像素坐标"**。同一个工程里两个模型的解码方式相反，这是最容易写错的地方。

### 4.7 安全帽检测（YOLOX-nano，detectHelmet）

416×416 letterbox、BGR、0~255，输出 `[1,3549,7]`（3549 = 52²+26²+13²，对应 stride 8/16/32），每锚点 `cx, cy, w, h, obj, cls0, cls1`，`score = obj × max(cls)`，阈值 0.35 进候选、NMS 0.45、最多 32 个。

这个函数里集中了三个典型 BUG，注释保留得很完整，建议逐条当"避坑教材"读：

| 现象                                | 根因                                                                                | 修法                                          |
| --------------------------------- | --------------------------------------------------------------------------------- | ------------------------------------------- |
| 戴 0 未戴 0，最高 score 只有 0.0363       | 预处理多除了 255，YOLOX 官方是 mean 0 / std 1，输入应保持 0~255                                   | 去掉归一化；旁证是同文件的 YuNet 也不除 255                 |
| 同一画面时而判戴、时而判未戴，日志出现 `最高score=inf` | 先 `rknn_outputs_release()` 再遍历 `o[0].buf`，读的是已释放内存                                | 先 `memcpy` 到本地 vector，再 release             |
| 人检得出，安全帽一个都检不出                    | 模型导出时 `decode_in_inference=True`，输出已是绝对坐标，代码又做了一次 `(t+grid)*stride/exp(t)*stride` | 直接取 `a[0..3]`；判据是 top1 的 a0..a3 在百级像素而非 0~1 |

随后是三道后过滤，全部来自实测样本，不是拍脑袋：

1. **分数 ≥ 0.55**（真样本最低 0.88，误报 0.43，取中间）。
2. **宽高比 0.45~1.9**（安全帽/人头接近方形；误报是 164×62 的横条，宽高比 2.6，其实是额头发际线被当成帽子）。


1. **框与 letterbox 真实内容区的交集 ≥ 85%**：贴边时模型会把"物体 + 灰边"当整体，实测人头顶在画面顶边会给出 score=0.81 的假框，而这个框 1/3 落在灰边里。

三次诊断日志（`[帽子诊断]`、`[帽子框]`、`[帽子框] 过滤后`）各只打前 8 次/一次，是刻意设计的"现场取证"：没有这些日志，就分不清"模型没加载""模型全错""过滤过头"三种完全不同的故障。

### 4.8 SFace 特征（embedFace）：没有 OpenCV 也要做人脸对齐

三段纯手写数学，替代 `cv::estimateAffinePartial2D` + `cv::warpAffine`：

1. **五点仿射估计**（`estimateAffine2D`）：构造正规方程 `AᵀA·x = Aᵀb`（6×6），列主元高斯消元求解 `[a,b,tx,c,d,ty]`，即 `dst = M·src`。奇异（共线）时返回 false，不硬凑结果。
2. **逆映射最近邻采样**（`warpAffineBgr`）：求 M 的逆，遍历 112×112 目标像素反查源图坐标，越界填 0。
3. **目标模板**：OpenCV `FaceRecognizerSF` 的标准 5 点（右眼/左眼/鼻尖/右嘴角/左嘴角），与 YuNet 输出顺序一致。

还有一个易漏的对齐陷阱：

```cpp
if (src[0].x() > src[1].x()) { std::swap(src[0], src[1]); std::swap(src[2], src[4]); }
```

右眼跑到左眼左边说明画面是镜像的，此时交换关键点顺序（并连带交换嘴角），否则对齐出来是"反脸"。这与离线脚本 `align()` 一致。

最后是**128 维 + L2 归一化**，因为后续用余弦相似度比阈值；归一化前后保证 `dot(a,b) ∈ [-1,1]`。

### 4.9 一个必须点出的性能问题

`detectFaces`、`detectHelmet`、`embedFace` 每次都 `rknn_init` 然后 `rknn_destroy`。一次 5 秒轮里就是 2~3 次模型加载。RKNN 的 init 是"把模型搬进 NPU 上下文"，属于重操作；这里之所以"能跑"，是因为 AI 已经挪到后台线程了，不在关键路径上。

**改进方向很明确**：按模型缓存 `rknn_context`（AI 线程独占，无并发），或用 `rknn_init` 的 `RKNN_FLAG_...` 复用；把"探测"和"常驻"分开。这也顺带解决"每次 init 失败都要重新报错"的问题。

**更正（2026-12-09，G-115）**：以上"每次都 `rknn_init`/`rknn_destroy` + 改进方向"描述的是重构前旧行为，现按方向已落地。现状：每线程 thread_local 常驻 ctx（权威实现 `aivision.cpp`），首次 init 后复用、进程内不重复 init/destroy，thread_local 析构在线程退出时 `rknn_destroy`；"不共享 ctx" 的纪律不变。

<a id="toc-5"></a>
## 5. InferenceManager：调度层的三个早退

`runFrame(bool wantCompare)` 只有 20 行，但三道闸门决定整套 AI 的行为：

```cpp
if (!AiVision::hasReusableFrame()) { ...清空结果 + 写一句原因...; return; }   // ① 没便宜帧源
if (!m_available) return;                                                   // ② 没真推理能力
if (m_busy) return;                                                         // ③ 上一轮没算完
```

- ① 不只是"跳过"，还要把界面上的旧数字清掉并写"未检测（视频页未打开，不为此单独起一路 RTSP）"。否则界面上留着一分钟前的"2 张脸"，看起来像还在工作。
- ② 没有 RKNN 时**不造随机数冒充检测**，只在日志里说明一次 —— 与"不假装"同一条纪律。
- ③ 跳过而不是排队：帧是"现在"的，排队算完可能已是几十秒前。

`onTaskDone` 在主线程做三件事：跑比对钩子（碰 SQLite 必须主线程）、生成人类可读的文案、发 `resultReady`。

文案规则有一处很细的产品考虑：

```cpp
} else if (m_compareInfo.isEmpty()) {
    m_compareInfo = "例行检测不比对（点「立即检测」）";
}
```

原来是每轮例行检测都覆盖成"例行检测不比对"，结果点「立即检测」算出的"命中 张三 0.62"最多显示 5 秒就没了，看着就像"点了没反应"。现在只在从未比对过时才给提示。

`InferenceTask::process`（后台线程）只做纯计算：

- YuNet 检脸 → 统计最高分 + 输出框；
- 安全帽独立跑，模型不可用时**打一次日志**说明"模型没加载"，而不是静默返回 0/0（两者排查方向完全不同）；
- 只有 `wantCompare`（点了「立即检测」）才对**面积最大的那张脸**出 SFace 特征 —— 一张脸几百毫秒，每 5 秒跑一次会把 AI 线程占满。

定时器周期从 2000 ms 改成 5000 ms 的原因也值得记：原来与 Modbus 配置区轮询（2000 ms）周期一模一样，两轮锁在一起每次都撞车；推理挪到后台后不至于阻塞，但"两个任务同时抢 CPU"仍会拉长两边时间，错开更稳。

<a id="toc-6"></a>
## 6. MediaStore：把"文件"当成一笔账来管

1248 行，是这批代码里最重的一块：视频通道模型、事件录像、抓图、录像帧预览、U 盘导出、删除、台账。

### 6.1 构造：三件开机自检

1. **编码器探测放到后台线程**：它要真跑三条 gst 管线（最坏 3×12 秒），等第一次录像再做就会把主线程连同 Modbus 轮询一起按住，表现就是"通信中断"。
2. **通道模型来自环境变量**：`DDCJ_IPC1_URL` / `DDCJ_IPC2_URL`，没填就是 `online=false`。注释写得很硬："以前这里硬写 online=true，界面上两颗绿点亮着，看着像两路都在线，实际一个摄像头都没接。"
3. **启动扫盘 + 启动淘汰**：只记账不扫盘的话，重启后 `m_totalRecMB` 归 0，12 段/6 GB 的保留策略形同虚设，eMMC 会被慢慢写满。

出厂演示条目的判据演进过一次，是个典型的"默认值陷阱"：

```cpp
const bool mockMode = modbusEp.compare("none", Qt::CaseInsensitive) == 0
                   || modbusEp.compare("mock", Qt::CaseInsensitive) == 0;
```

必须是**显式选了 Mock** 才算模拟。用 `isEmpty()` 判断的话，`DDCJ_MODBUS` 缺省改为真机 RTU 之后，三条假文件就铺到真机上了 —— 正是"看着像文件丢了"那次的复现条件。

### 6.2 台账的三层一致性

这份代码对"账"很敏感，因为它踩过亏：

- `scanRecordDir()`：容量**以盘上为准**，列表条目不算；`QDir::Time` 是新的在前，而 `addLocalFile` 是 prepend，所以**倒序遍历**才能得到"最新在最上面"。
- `recalcRecMB()`：不再手工 `+=`，每次改动后按类型重算，保证"容量显示"与"列表"同源。
- `trimType()`：按类型淘汰，段数或容量任一超限就删最旧一条。

`trimType` 里有个让数据凭空消失的 BUG 值得记：`m_files` 是「新→旧」，**最后一个匹配项才是最旧的**。原代码倒序遍历并每轮覆盖 `oldest`，循环结束时 `oldest` 恒为 0 —— 每次都删掉最新那份。现象是"录完立刻落盘 10.1 MB，但列表里就是找不到它"。

### 6.3 录像链路：四个"必须"

**① 编码器探测必须真产出可用 mp4。** 判据演进三版：

| 版本 | 判据                                                   | 为什么不够                                     |
| -- | ---------------------------------------------------- | ----------------------------------------- |
| ①  | `gst-inspect` 是否列出                                   | `mpph264enc` 列着、caps 也能协商，但一个 buffer 都不产出 |
| ②  | `fakesink` 试编 5 帧                                    | 它也能退出码 0，因为不要求 EOS 时真有数据落地                |
| ③  | 真跑 `… ! h264parse ! mp4mux ! filesink`，看文件 > 4096 字节 | 能揭穿 595 字节的空容器                            |

偏好顺序 `mpph264enc`（VPU 硬编）→ `x264enc`（软编，640×360@15 ≈ 2 Mbps）→ `openh264enc`。

**② 录像必须不解码不重编码。** 真实 IPC 路只做 `rtph264depay/rtph265depay` + `h264parse/h265parse` + `mp4mux`，CPU 几乎为零；现场用 `DDCJ_IPC_CODEC=h265` 指定。

**③ 收尾必须是 SIGINT。**

```cpp
::kill(pid, SIGINT);   // 不能 terminate()/kill()
```

`gst-launch` 的 `-e` 只对 SIGINT 生效，收到才发 EOS、把 `moov` 写进文件尾。SIGTERM 直接打死 → 文件尾部残缺 → 播放器打不开。析构里也补了这一手：实测被杀掉的 gst 会留下 `ftyp+free+mdat(size=0)`、没有 moov 的 mp4，12 段里 7 段打不开。

**④ 启动后 400 ms 自检。** 语法错、编码器名错、sink 不可写，gst 都会在几十毫秒内退出；先等 400 ms 看它还活着，比等 2 分钟再发现"0 字节"好得多。

### 6.4 事件录像的状态机

`startEventRecord` → `RecSession{proc, path, reason, sim, start}` + 每通道一个单次 QTimer → `stopRecorder`（SIGINT 收尾）→ `finishRecord`（验真、登记、回算、淘汰）。

分支条件很清楚：

| 条件                 | 时长                      | 命名前缀 |
| ------------------ | ----------------------- | ---- |
| `reason` 含"告警"     | 触发后 8 秒（无预录）             | 告警短录 |
| 其余（有人操作柜内）         | `m_recLenSec`（默认 120 秒） | 操作录像 |
| `DDCJ_REC_SECS` 覆盖 | 任意（测试用）                 | 同上   |

`finishRecord` 的验真是关键：文件不存在或 < 1024 字节 → **删掉空壳 + 报失败 + 不登记**。理由写得很直白："595 字节的 mp4 是空容器，留在盘上只会让下一个人以为录到了东西。"

### 6.5 抓图 saveSnapshot：优先"眼前这一帧"

```cpp
if (!sim && VideoView *vv = VideoView::instanceFor(uri)) {
    const QImage img = vv->currentFrame();   // 直接用预览的当前帧
    ...
    return;
}
```

为什么不再另起一路 gst：原来那条管线写的是 `rtspsrc … num-buffers=1`，但 **rtspsrc 没有这个属性**，只能靠外层 12 秒 timeout 到点后 `-e` 补发 EOS，所以这个按钮对真 IPC 从来没成功过，"必然报 GStreamer 没在 12 秒内完成"。而用户点这个按钮的本意就是"抓屏幕上这帧"。

兜底路径才用 gst 单帧，同样靠"文件大小连续两次不变"判写完（JPEG 末尾有 EOI，光看"文件存在"会抓到半张）。

还有一个分类 BUG 的连锁反应：截图原本登记成 `type="录像"`。看似只是标签错，实际会 —— ① 占掉 12 段录像配额，超限时删的是最旧的**真 mp4**，连拍 12 张就能把录像顶掉；② 文件管理页给"录像"显示「预览」，点了会拿 .jpg 去抽帧必然失败。现在单独成"图片"类。

### 6.6 录像帧预览：为什么不做内嵌播放

|               |                                                                                                                           |
| ------------- | ------------------------------------------------------------------------------------------------------------------------- |
| \`gst-inspect | grep qmlgl`能列出`qmlglsink`，但那是给已链接 QtGStreamer 的应用用的，板上没有 `libQt5GStreamer*\` 也没有 QML 插件目录 —— **视频没法嵌进 QML 连续播放，不是"懒得做"**。 |

退一步做抽帧：5 秒一帧、宽 300、jpeg，2 分钟录像 24 帧，足够判断"有没有人动过柜子、动的是哪一路"。两条管线依次试：`qtdemux ! h264parse ! mppvideodec`（硬解）→ `decodebin`（开发机没 mpp 时能验）。

这段有几个工程细节：

- 路径穿越必须挡：`name` 含 `/`、`\`、`..` 一律拒。注释点明理由："这个接口将来可能被别处调用"。
- 预览目录**独占**：只留当前这一份，其余 `removeRecursively`（12 段 × 24 帧 × 12 KB 会慢慢吃 eMMC）。
- `stepSec` 必须在任何 `return` 之前 insert，否则界面会显示"每 undefined 秒取一帧"。
- 抽帧改到后台线程 + `m_previewBusy` 单飞：原来在 QML 里同步调（最长 2 条管线 × 20 秒），把 Modbus 轮询一起按住。

### 6.7 U 盘导出：三重判据与 `qt_temp` 事故

**假 U 盘判据的演化**是这份代码里最精彩的排查记录。上一版判据是"扫 /media、/run/media 下任意可写目录就当 U 盘"，太松：RK3568 的 Debian 镜像自带 `/media/ztl`（烘焙在 rootfs 里的普通目录），于是**没插盘也会"导出成功"**，文件其实落在 eMMC 上 —— "最坏的一类错：用户以为盘里有备份，真到现场拉不出来"。

现在三条同时成立才算真盘：

1. 该路径**本身**是 `/proc/mounts` 里的挂载点（不是挂在它下面的子目录）；
2. 挂载源是 `/dev` 下的真块设备（排除 tmpfs/overlay/网络盘/loop）；
3. 内核认为可移动：`/sys/class/block/<基设备>/removable == 1`，**或**设备在 USB 总线上。

第 3 条的"或"是必须的：不少 USB 盘（单 LUN U 盘、USB-SATA 硬盘盒）`removable` 实测是 0，只认 removable 会"插了盘也说没插"。

两个藏在细节里的坑：

- `/proc/mounts`**不能用 QTextStream + atEnd() 读**：procfs 文件 `stat size=0`，`atEnd()` 恒 true，一行都读不到。必须 `readAll()` 再按行切（插真 U 盘才暴露，之前一直走 fake 分支这条路径根本没跑过）。
- 基设备名**不靠字符串裁**：`mmcblk0` 里有 p、`nvme` 里也有 p，走 `/sys/class/block` 的符号链接取上一级目录名。

**拷写的 `qt_temp` 事故**：现场日志说"已导出"，`ls` 也看得到中文名，插到 Windows 上却只有一个 `qt_temp.yqbcnD`，中文名那条不见了。查下来这个串在源码和二进制里都不存在 —— 它来自 `QFile::copy`：先建 `qt_temp.XXXXXX` 写数据，再 rename 成最终名；这颗 vfat U 盘上 rename 的目录项没落稳（拔盘早于 FAT 刷盘），留下临时名、丢掉最终名。

所以改成 `writeFileToUsb`：`open(dst)` 直接写 → `fsync(fd)` → **`fsync(父目录)`** → 关文件 → 校验大小。全程没有"改名"这一步，失败也能说清具体原因。

### 6.8 删除与登记：5 类拒绝，每类一句人话

`deleteFile` 的注释定了调："现场最烦的是'点了没反应'"。所以五种失败各有独立提示：

1. 列表里没有这条；
2. 只有登记没有实体文件（`path` 为空或不存在）；
3. **正在录制**（进程还占着 fd，unlink 后名字消失但空间不释放）；
4. 不在本机 `data/` 目录内（防止顺手删掉点表/布局/配置）；
5. 删不掉（占用或无权限）。

### 6.9 `addLocalFile` 的 sim 语义

```cpp
// sim 的语义：文件是**真的**（盘上有、大小是实测），但内容是**模拟的**
// （videotestsrc 测试画面，不是柜内监控）。
// 判"有没有文件"要看 path 是否为空，不是看 sim —— 两者别再混用。
```

这段注释是整个文件管理模块的"类型契约"。同时它给出一个反向的 bug 记录：旧判据只看 `DDCJ_RECORD_URI`，而现场配的是 `DDCJ_IPC1_URL/IPC2_URL`，导致真拍的图和录像重启后被标成「测试画面」—— "等于把真数据说成假的，和把假的标成真的，一样是错"。

<a id="toc-7"></a>
## 7. FaceService：三段拼图与一条线程红线

### 7.1 设计定位

`FaceStore`（SQLite，独立连接 `ddcj_face`）早就写好了 enroll/match；`AiVision` 能检脸了；**中间缺的"检测到的人脸怎么变成 128 维特征"就是这一段的由来**。所以 `grabBestFace` 是一个拼装函数：

```
ensureModel → grabFrame → detectFaces → 挑面积最大 → embedFace(128)
```

失败时 `r["reason"]` 一定写清卡在哪一步，且用**机器可读的枚举**（`no_model` / `no_frame` / `no_face` / `no_embed` / `unknown` / `empty_db` / `db_unavailable` / `bad_name` / `save_failed` / `enroll_failed`），`detail` 再给人话。这个是"界面按 reason 分支显示、日志按 detail 取证"的标准做法。

### 7.2 一条不能破的红线

```cpp
// FaceStore 的 QSqlDatabase 连接属于创建它的线程，**绝不能在后台线程里用**
```

`recognizeAsync` / `enrollAsync` 的写法因此固定为：

- 后台线程：取帧 + 检测 + 特征 + 照片落盘（IO 慢）；
- `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 回主线程：查库、比对、写库、发信号。

两条约束的来源都是实测：① 冷抓帧 1~4 秒，同步跑会堵 GUI，连带 Modbus 读超时（实测"通道无响应（1.5s 内无回执）"）；② 跨线程用 SQLite 就是随机的 `database is locked`。

### 7.3 库里存什么、界面显示什么

- `load()` 把 `FaceStore::Person` 转成 QML 能绑的列表；`role` 存 `operator/admin`，界面显示"运维/管理员"，未知角色**原样透传**（"宁可露原值不造词"）。
- 屏侧 `id` 用序号 1..N 生成，真实库 id 不暴露；`removeFace(id)` 先映射回姓名再删库。
- 同名多张脸在 `FaceStore::loadAll()` 里已经平均 + 归一化，这里不重复做。
- `info()` 明确区分"库不可用 → 授权走密码兜底（0x0039）"，人脸只是**增强**，不是唯一入口。

<a id="toc-8"></a>
## 8. 横向专题：这批代码真正可迁移的经验

### 8.1 Bug 档案（按"现象 → 根因 → 修法"整理）

| 编号 | 现象                         | 根因                                     | 修法                           |
| -- | -------------------------- | -------------------------------------- | ---------------------------- |
| 1  | 软件后端稳定崩在 `setTexture+0x70` | QSG 节点每帧建纹理                            | 换 QQuickPaintedItem          |
| 2  | 真 IPC 全黑，not-negotiated    | 写死 H.264 链路，实际 H.265                   | 用 decodebin 自适应              |
| 3  | 预览 1.0 fps                 | 先转 RGBA 再缩，每帧转 1080p×4B                | 先缩 NV12 + RGA，14.3 fps       |
| 4  | 画面被横向压扁                    | 缺 `pixel-aspect-ratio=1/1`，输出 640×1080 | 钉 PAR 1/1                    |
| 5  | 点开视频"没反应"                  | 遮罩等整秒结算                                | 收到首帧立即撤                      |
| 6  | 刷脸取不到画面 / 取到空              | 停流未摘登记表，AI 误判"正在预览"                    | 登记语义改为"真在出帧"                 |
| 7  | 抓图必然 12 秒超时                | `rtspsrc` 没有 `num-buffers` 属性          | 改用预览当前帧                      |
| 8  | 连拍 12 张顶掉真录像               | 截图登记成"录像"，占配额                          | 单独成"图片"类                     |
| 9  | 安全帽 score 全塌到 0.036        | 预处理多除 255                              | 保持 0~255                     |
| 10 | 同一画面结果乱跳、`score=inf`       | release 后读缓冲区（use-after-free）          | 先拷贝再释放                       |
| 11 | 框位置尺寸全错                    | 对已 decode 的输出做了二次解码                    | 直接取绝对坐标                      |
| 12 | "没戴"被判成"戴"                 | 灰边被当目标 + 发际线横条误报                       | 交并比 ≥85% + 分数/宽高比过滤          |
| 13 | 录完找不到刚录的文件                 | 淘汰逻辑删"最新"而非"最旧"                        | 取最后一个匹配项                     |
| 14 | 导出的中文名丢失，只剩 `qt_temp.XXXX` | `QFile::copy` 依赖 rename，vfat 目录项没落稳    | 直接写 + fsync 文件与目录            |
| 15 | 没插盘也"导出成功"                 | `/media/ztl` 是 rootfs 里的普通目录           | 三重判据验真盘                      |
| 16 | U 盘路径一行都读不到                | QTextStream 读 procfs，`atEnd()` 恒 true  | `readAll()` 按行切              |
| 17 | 录像"打不开"                    | SIGTERM 打死 gst，moov 没写                 | 只发 SIGINT（配合 `-e`）           |
| 18 | 录出 595 字节空 mp4             | `mpph264enc` 在该 SDK 上不产出 sample        | 真跑 mp4mux 探测 + 删空壳           |
| 19 | 人脸相似度 0.62→0.07            | 抓图写死 640×640，16:9 被拉方                  | 只定宽 + 钉 PAR                  |
| 20 | 倒装摄像头一张脸都检不出               | 翻转只作用于显示，没作用于 AI 输入                    | AI 侧再翻 180°                  |
| 21 | AI 跑一次，预览变"无信号"            | 另开一路 RTSP + 会话抖动（旧结论误判为"第三路被拒"） | 宁可返回空帧                       |
| 22 | HMI 内 1500 ms 收不到应答        | 主线程冷抓 RTSP / 抽帧 / 导出被按住                | 后台线程 + `hasReusableFrame` 门禁 |
| 23 | "立即检测"结果闪一下就没了             | 例行检测覆盖比对文案                             | 只在从未比对时写提示                   |
| 24 | 重启后"已用 120 MB"却"0 段"       | 只记账不扫盘                                 | 启动 `scanRecordDir`           |
| 25 | 真数据被标成「测试画面」               | sim 判据只看 `DDCJ_RECORD_URI`             | 三变量联合判断                      |

### 8.2 环境变量台账（这套系统的全部"配置面"）

| 变量                                      | 作用                                       | 默认                         |
| --------------------------------------- | ---------------------------------------- | -------------------------- |
| `DDCJ_IPC1_URL` / `DDCJ_IPC2_URL`       | 两路 RTSP 地址                               | 空 = 通道不在线                  |
| `DDCJ_IPC1_ROTATE` / `DDCJ_IPC2_ROTATE` | 画面翻转（0/180）                              | 0                          |
| `DDCJ_IPC_PIPE`                         | 整条预览管线覆盖（换 H.265/MJPEG 的出口）              | 内置 H.264 链路                |
| `DDCJ_IPC_CODEC`                        | 录像 depay 选择（h264/h265）                   | h264                       |
| `DDCJ_RECORD_URI`                       | 老配置的录像地址兜底                               | 空                          |
| `DDCJ_REC_SECS`                         | 覆盖录像时长（验证用）                              | 空                          |
| `DDCJ_AI_JOBS` | AI 多任务取帧源（逐任务优先，未设项回退 `DDCJ_AI_SOURCE`） | 不设 |
| `DDCJ_AI_SOURCE` | AI 默认取帧源（ipc1/ipc2/rtsp/`/dev/videoN`/jpg） | 空 |
| `DDCJ_AI_MODEL`                         | YuNet rknn 路径                            | `/root/models/yunet.rknn`  |
| `DDCJ_HELMET_MODEL`                     | 安全帽 rknn 路径                              | `/root/models/helmet.rknn` |
| `DDCJ_SFACE_MODEL`                      | SFace rknn 路径                            | `/root/models/sface.rknn`  |
| `DDCJ_MODBUS`                           | `none`/`mock` 时才铺演示条目                    | 真机 RTU                     |
| `DDCJ_FAKE_USB_DIR`                     | 模拟 U 盘（仅接口自测，交付前必须 unset）                | 空                          |
| `GST_VIDEO_CONVERT_USE_RGA`             | 让 videoconvert/scale 走 RGA               | 由程序设 1                     |
| `DDCJ_HAVE_GST` / `DDCJ_HAVE_RKNN`      | 编译期开关（没链接时给"本机编译未链接"的空实现）                | 板上编译开启                     |

`DDCJ_HAVE_GST` 缺失时的处理也值得学：状态行写"本机编译未链接 GStreamer（板上才有）"，而不是让人去查网线和摄像头 —— **明确区分"能力缺失"和"外部故障"**。

### 8.3 如果只记三句话

1. **先确定"资源上限"，再设计功能**。摄像头会话数、eMMC 容量、主线程事件循环时长，这三个上限决定了"复用优先、拒绝次优、后台执行"的全部写法。
2. **失败必须能被分辨**。状态机里的每一句文案都要能回答"下一步查哪里"：没接 IPC 和编码不对是两件事，模型没加载和模型全错也是两件事。
3. **降级要标注，成功要验真**。模拟数据必须标 sim，导出必须校验大小和文件名，录像必须验文件可用 —— 不标假的比没有这个功能更坏。
