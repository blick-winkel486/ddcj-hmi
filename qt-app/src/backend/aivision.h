#ifndef AIVISION_H
#define AIVISION_H

// ============================================================
// AI 取帧 + 人脸检测（RKNN）
//
// ★ 为什么单独抽一层「取帧」：
//   板上最终是 **MIPI CSI（GC2053）** 摄像头，现在临时用网络 IPC 顶。
//   两者的差别只在"帧从哪来"——解码之后的处理（letterbox → RKNN → 解码框）
//   完全一样。所以这里把"取帧"和"推理"分开：
//     grabFrame()    —— 换设备只改这一个函数
//     detectFaces()  —— 对 QImage 做推理，与来源无关
//
// ★ 取帧优先级（重要）：
//   1) 复用正在预览的 VideoView 那一帧 —— **不新开 RTSP 会话**。
//   2) 没有预览时（比如没打开视频页）才用 gst 抓一帧，抓完即退。
//
// ★ 2026-12-14 实测更正（旧注释写"这颗 IPC 只能同时给主/子两路、第三路直接被拒"，
//   已否）：那是**开发板时期单台 IPC**的结论；双 IPC 的现场每台独立计配额，实测
//     · 主码流预览 + 2 路子码流（同机 3 个会话）→ 正常，两路各录 450 KB/8 s，
//       预览侧无任何报错；
//     · 主码流预览 + 同路主码流再录 1 路（2 个会话同为 stream=0）→ 正常，
//       8 s 录到 1.7 MB；
//     · 子码流规格 704×576 @ 20 fps H.264。
//   真正会失败的是「同一条流杀进程后立刻重连」→ `not-linked`（旧会话还没拆完），
//   属连接抖动，不是路数上限。
//   所以「复用预览帧、不另开一路」在这里是**省解码算力 / 少占会话**的权衡，
//   不是"硬件不给"。实测依据见 docs/reference/板端环境与外设接入基线.md
//   §「双路 IPC 会话能力实测」。
//
// ★ 取帧来源由 DDCJ_AI_SOURCE 决定，空值规范化后默认 ipc1。
//   ai_source.h 的 canonicalAiSource 是预热/健康/取帧/旋转的唯一入口；
//   ipc1/ipc2 忽略大小写，显式 RTSP 保留原始大小写、路径与凭证。
//      ipc1 / ipc2               → 对应通道的 RTSP
//      rtsp://…                 → 显式 RTSP（原样使用）
//      /dev/video0 …            → V4L2（MIPI 摄像头就是 /dev/video0）
//      /path/xxx.jpg            → 本地图片（离线验模型用）
//
// ★ 预处理口径来自 D:\dws_ai\scripts\yunet_decode.py（PC 已验证 IoU 0.999）：
//      输入 640×640、BGR、float 0~255（不归一化，转换时 --mean 0 --std 1）
//      ★ 必须 **letterbox（保比例 + 黑边）**，不能直接拉伸：
//        实测拉伸成 640×640 时最高分只有 0.11（漏检），
//        改成 letterbox 后同一帧 0.761（正确检出）。
// ============================================================

#include <QImage>
#include <QRectF>
#include <QPointF>
#include <QList>
#include <QVector>
#include <QString>

#include "ai_cfg.h"   // CaptureSpec：取帧分辨率 / ROI（柜内异常确认帧要用）

class AiVision
{
public:
    struct Face {
        QRectF box;        // 原图坐标系（不是 640×640 的）
        float  score = 0.f;
        // YuNet 的 5 个关键点（右眼/左眼/鼻尖/右嘴角/左嘴角），原图坐标。
        // 空 = 未取到；SFace 对齐需要它，检测阶段顺带解出来。
        QVector<QPointF> landmarks;
    };

    // 当前取帧来源的人话描述（界面直接显示，方便现场判断"是不是在用摄像头"）
    static QString sourceDescription();
    // 指定来源的人话描述（面板显示/日志按任务源区分用）。
    static QString sourceDescriptionFor(const QString& source);
    // ★ 审计修复 A3：按 DDCJ_AI_JOBS（缺省 DDCJ_AI_SOURCE）解析任务实际源。
    //   人脸/安全帽/legacy 取帧入口统一走它，不再各自直读 DDCJ_AI_SOURCE。
    static QString sourceForJob(ai_cfg::AiJob job);
    // M22：启动/自检用配置冲突说明；空串表示没有已识别的设备冲突。
    static QString configurationIssue();
    // 编译期是否带 RKNN（板上为 true；本机 WSL 没有 aarch64 runtime）
    static bool rknnBuilt();
    // 模型路径：默认 /root/models/yunet.rknn，可用 DDCJ_AI_MODEL 覆盖
    static QString modelPath();

    // 取一帧原始比例的图；失败返回空 QImage。
    // ★ G-071（2026-12-09）：兼容入口，等价 grabFrameBlocking()。主线程上调用时
    //   冷抓分支会被拒绝并打一条告警（只返回可复用帧），不会冻结事件循环。
    static QImage grabFrame();
    // K08：取帧同时返回真实采集单调时刻；预览/预热沿用原时戳，冷抓才用当前时刻。
    static QImage grabFrameWithTime(qint64* capturedAtMs);

    // 只读「便宜」来源（内存里的预览帧 / 预热 jpg / 本地图片），绝不冷抓。
    // 主线程安全：InferenceManager 定时器、AiCameraView 取景都走这个入口。
    static QImage grabFrameQuick();

    // 允许冷抓（起 gst，最长约 4 秒）——**只能在非主线程调用**，命名即警示。
    // 主线程调用会 Q_ASSERT（debug）+ 运行期拒绝（release，只取可复用帧）。
    static QImage grabFrameBlocking(qint64* capturedAtMs = nullptr);

    // ★ 2026-12-14：按**指定来源 + 取帧规格**取帧（柜内异常用）。
    //   上面那些入口是"源=DDCJ_AI_SOURCE、规格=默认(640 宽)"的薄壳，
    //   既有调用点不用改；新代码（多任务）走这四个。
    //   spec.size=(0,0) 时保持既有 640 宽行为；spec.roi 需要 spec.size 才能安全换算像素。
    static QImage grabFrameQuickForSource(const QString& source,
                                          const ai_cfg::CaptureSpec& spec = ai_cfg::CaptureSpec());
    // allowCold=false 等价"只读便宜来源"；true 时**只能在非主线程调**（同 grabFrameBlocking）
    static QImage grabFrameForSource(const QString& source, const ai_cfg::CaptureSpec& spec,
                                     bool allowCold, qint64* capturedAtMs = nullptr);
    static bool   hasReusableFrameFor(const QString& source);
    static QImage lastFrameFor(const QString& source);

    // ★ 2026-12-14：**取景专用**入口 —— 只读"便宜"来源，并直接按 maxWidth 缩放解码。
    //   背景：预热流写的是 640×1080 JPEG（AI 要这个分辨率），而取景框只有 160×270。
    //   原来每帧都按全尺寸解码 + 180° 旋转 + 绘制缩放，三步全在 GUI 线程，
    //   8 fps 下单帧约 26 ms ≈ 吃掉主线程 20% —— 现场观感就是"取景框卡卡的"。
    //   按显示尺寸解码（QImageReader::setScaledSize，JPEG 走 DCT 缩放，又快又不太糊），
    //   三步都小一个量级。失败返回空（调用方退回 lastFrame）。
    static QImage grabPreviewFrameForSource(const QString& source, int maxWidth);

    // ★ 2026-11-02：最近一次真正取到的画面（给认证弹层显示"摄像头看到的是什么"）。
    //   起因：弹层中央原来只有个方块+符号，用户根本不知道摄像头对着哪、
    //   自己的脸在不在框里、有没有背光 —— 刷脸失败 90% 是"人没站对"，
    //   给一帧实时画面比任何文字提示都直观。
    static QImage lastFrame();

    // 是否有一个「便宜」的取帧来源：内存里已经有帧，不需要临时起 gst。
    // 为什么单独暴露：周期性 AI 检测跑在主线程的定时器里，
    // 一旦走「冷抓一路 RTSP」那条路（实测 1~2 秒），会把整个事件循环按住 ——
    // Modbus 的接收通知和超时定时器都在同一条循环上，表现就是"通信中断"。
    static bool hasReusableFrame();

    // 人脸检测（内部做 letterbox / RKNN / 解码 / 坐标还原）
    static QList<Face> detectFaces(const QImage &img);
    // ★ G-065（2026-12-09）：上次 detectFaces **推理阶段**（inputs_set / run /
    //   outputs_get / output_layout / ctx 初始化）的失败原因；空串 = 上次推理正常。
    //   为什么要它：推理失败原先直接返回空列表，界面/自检只看到"0 张脸"，
    //   与"画面里确实没人"无法区分（两者排查方向完全相反）。
    //   每次 detectFaces 开始时清空，成功返回后为空；线程安全。
    static QString lastInferError();
    // 模型是否已就绪；失败原因
    static bool ensureModel();
    static QString lastError();
    // 调试钩子：不依赖摄像头，合成图跑两轮三模型，用来验 ctx 生命周期
    // （ctx 改成每线程常驻之后，唯一能在没有摄像头时自证的手段）。详见实现处注释。
    static QString selfTest();

    // ---- 预热抓帧（授权/录入弹层期间用）----
    // 视频页没开时，每次冷抓一路 RTSP 要 2~4 秒（重连 + 等关键帧）。
    // 授权弹层要连着试很多次，累计就是二三十秒 —— 2026-10-30 实测刷脸通过花了 24 秒。
    // 预热 = 保持一路低频 RTSP（2fps 写 jpg，multifilesink 只留最近 4 张），
    // 之后每次 grabFrame 直接读最新那张，单次降到百毫秒级。
    // ★ 只在"没有预览实例"时才能开（否则会和视频页抢会话）。
    // ★ 2026-12-10：引用计数 + 帧率档位。fps 是"这个持有者需要的帧率"，实际管道帧率
    //   取所有持有者的最大值；归零才真正停管道 —— 否则弹层一关就把安全帽的流断了。
    //
    // ★ 第二轮审计 K22（2026-12-12）：**引用身份从帧率改成句柄**。
    //   原接口 startWarm(src,fps) / stopWarm(fps) 按数值匹配，而人脸弹层的
    //   warmStart() 传 8、warmStop() 走默认 15 —— indexOf(15) 找不到 8，
    //   那份引用永久残留；弹层反复开关会无限累积，安全帽的 2 fps 永远降不下来，
    //   设备/CPU 一直被占。现场表现是"关掉人脸页后摄像头还在跑"。
    //
    //   新接口：startWarmHandle() 返回唯一句柄，stopWarmHandle() 只认句柄 ——
    //   即使调用方把 fps 记错也停得掉，且重复释放是幂等的（不会误删别人的引用）。
    //   旧的 startWarm/stopWarm 保留只为不动既有调用方，内部按句柄语义实现；
    //   stopWarm(fps) 找不到匹配时会**打警告**而不是静默什么都不做。
    static quint64 startWarmHandle(const QString &source, int fps = 15);
    static void    stopWarmHandle(quint64 handle);
    static bool startWarm(const QString &source, int fps = 15);   // 兼容壳（不推荐）
    static void stopWarm(int fps = 15);                            // 兼容壳（不推荐）
    static bool warmRunning();
    // ★ G-016（2026-12-09）：预热流健康状态（空串=正常；未运行/无新画面时给界面一句原因）。
    static QString warmStatus();

    // ---- SFace 人脸比对 ----
    // 把一张已检出的人脸对齐到 112×112 并跑 SFace，返回 128 维**已 L2 归一化**的特征。
    // 失败返回空向量。embedding 只由这里产出，FaceStore 只负责存/比。
    static QVector<float> embedFace(const QImage &img, const Face &face);
    // 比对模型是否就绪（与检测模型分开判断）
    static bool ensureSface();

    // ---- 安全帽检测（YOLOX-nano，输入 416×416，输出 [1,3549,7]）----
    struct HelmetBox {
        QRectF box;        // 原图坐标
        int    cls = 0;    // 0/1 两类（导出时的类别顺序）
        float  score = 0.f;
    };
    static QList<HelmetBox> detectHelmet(const QImage &img);
    static bool ensureHelmet();
    // 类别名（用于界面显示；顺序按训练时的 class 顺序，未知时回落到 clsN）
    static QString helmetClassName(int cls);
    // ★ G-143（2026-12-10）：类别 → "戴了安全帽" 的**唯一**映射。
    //   调用方（inference_manager / 界面统计）不要再写 cls == 0 ——
    //   类别顺序是模型导出时的隐含约定，换模型可能静默反转安全告警语义。
    //   本函数内部固化了顺序（0=helmet 戴 / 1=head 未戴），并支持
    //   DDCJ_HELMET_CLASSES=helmet,head|head,helmet 显式声明。
    static bool helmetIsWearing(int cls);
    // 模型应有的类别数（SHWD 导出 = 2）；detectHelmet 用它核对输出布局。
    static constexpr int kHelmetClassCount = 2;
};

#endif // AIVISION_H
