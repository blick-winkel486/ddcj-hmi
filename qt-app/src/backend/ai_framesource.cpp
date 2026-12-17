#include "ai_framesource.h"
#include "ai_context.h"
#include "aivision.h"
#include "videoview.h"
#include "logsys.h"
#include "warm_refs.h"      // ★ K22：预热引用计数（纯逻辑，可单测）
#include "ai_device_lease.h" // M22：canonical 设备节点租约
#include "warm_scheduler.h"  // M12：引用/旧进程/重试的纯判据
#include "frame_watch.h"     // K08/K39：帧龄与单调时钟
#include "ai_source.h"       // K21：统一来源规范化入口
#include "ai_cfg.h"          // ★ 2026-12-14：取帧规格（分辨率 / ROI）

#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>      // ★ 2026-12-14：取景按显示尺寸缩放解码
#include <QProcess>
#include <QStandardPaths>
#include <QDebug>
#include <QMutex>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QPointer>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifdef DDCJ_HAVE_GST
// ★ 2026-12-14：MIPI 预热流改进程内 appsink（照 videoview.cpp 的做法，
//   不依赖任何 Qt 的 GStreamer 封装；板上 libgstapp/gst.h 齐备）。
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#endif

// ★ G-037（2026-12-10，阶段二）：本文件承接从 aivision.cpp 迁出的“帧源 / 预热流”实现：
//   · 来源解析（本地图片 / IPC RTSP / V4L2 设备节点、旋转口径）
//   · 冷抓一帧（gst-launch-1.0 + QProcess）
//   · 预热流（startWarm / stopWarm / 健康状态）
//   · 取帧入口与“最近一帧”缓存（grabFrame* / lastFrame / hasReusableFrame）
// 对外入口仍是 aivision.h 的 AiVision 静态方法（签名不变）；
// 跨线程状态经 ai_context.h 的 aiCtx() 共享。
// 行为与注释口径原样保留（只做物理迁移）。

namespace aiframe {
// ★ G-146（2026-12-10）：本地图片源判定**集中在这一处**，且大小写不敏感。
//   原来三处各自写 endsWith(".jpg")/(".png")：Windows 上准备好的样张
//   （DDCJ_AI_SOURCE=D:/x.JPG）在/proc 里路径大小写保持原样，会落进 RTSP 分支 ——
//   白等 4 秒冷抓、最后报"取不到画面"，排查时会怀疑摄像头/接线，方向全错。
bool isLocalImagePath(const QString &src)
{
    const QString s = src.trimmed().toLower();
    return s.endsWith(QLatin1String(".jpg")) || s.endsWith(QLatin1String(".jpeg"))
        || s.endsWith(QLatin1String(".png"));
}

// 返回 RTSP 地址（ipc1/ipc2/rtsp://…）；不是 IPC 来源则返回空
QString ipcUrlForSource(const QString &src)
{
    const QString s = aiframe::canonicalAiSource(src);
    if (s == QLatin1String("ipc1"))
        return qEnvironmentVariable("DDCJ_IPC1_URL").trimmed();
    if (s == QLatin1String("ipc2"))
        return qEnvironmentVariable("DDCJ_IPC2_URL").trimmed();
    if (aiframe::isRtspSource(s))
        return s; // 保留 URL 大小写、路径与凭证，不能再次 lower
    return QString();
}


// ★ 2026-12-10：临时帧改写 /dev/shm（tmpfs，RAM）。常驻取帧后 15 fps 写盘会磨 eMMC
//   （约 450 KB/s ≈ 38 GB/天）；/dev/shm 不落盘，8 张 jpg 约 240 KB 内存。
//   它不存在或不可写时回退 /tmp —— 不能因为没有 tmpfs 就彻底没画面。
QString tmpRoot()
{
    const QFileInfo fi(QStringLiteral("/dev/shm"));
    return (fi.isDir() && fi.isWritable()) ? QStringLiteral("/dev/shm")
                                            : QStringLiteral("/tmp");
}

} // namespace aiframe

// ---------------------------------------------------------------- 取帧

// 用 gst 抓一帧到临时 jpg 再读回来。src 是"源头描述"：RTSP 地址或 /dev/videoN。
// 收尾靠"文件大小连续两次不变"，因为 rtspsrc/v4l2src 都不会录一帧就自己退。
// ★ 2026-12-11（二次修正）：**不再用 VIDIOC_S_CROP**。
//   实测应用启动后 `--get-crop` 变成 `Left 0, Width 640` —— 设进去的 left=640 被
//   启动过程中的 ISP/3A 重配冲掉，结果取的是画面**最左** 1/3：人在正中就被切一半，
//   看起来"错位、只露一部分"。手工设完立刻 get 是 640，所以这不是 ioctl 写错，
//   而是"设置无法在开流/重配后存活"。
//   现改为 gst 管线里 `videocrop left=640 right=640`（见下），不依赖驱动状态；
//   ISP 出全幅 1920×1080（1:1 像素，不缩放），裁完就是真中间 640×1080。

// ★ 2026-12-14：加 spec 入参 —— 之前 IPC 分支写死 `videoscale width=640`，
//   于是"给 AI 主码流"其实没生效：1080p 的细节在进模型前就被抹掉了。
//   柜内异常确认帧必须能按 ROI 裁切后再缩放（顺序：scale 到已知尺寸 → crop ROI，
//   而不是先缩再裁），否则小目标（老鼠/手套）在模型里只剩十几像素。
static QImage captureViaGst(const QString &source, const ai_cfg::CaptureSpec &spec)
{
    const QString canonical = aiframe::canonicalAiSource(source);
    const QString gst = QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0"));
    if (gst.isEmpty() || canonical.isEmpty()) return QImage();
    const QString device = aiframe::canonicalDeviceNode(canonical);
    quint64 lease = 0;
    if (!device.isEmpty()) {
        // M22：冷抓与预热共用 canonical 节点租约；被媒体占用时不另起 v4l2src。
        if (!ai_device::deviceLeaseRegistry().acquire(device, QStringLiteral("ai-cold"), &lease)) {
            qWarning() << "[AI] 设备被占用，跳过冷抓:" << device
                       << "owner=" << ai_device::deviceLeaseRegistry().ownerOf(device);
            return QImage();
        }
    }
    struct LeaseRelease {
        quint64 token;
        ~LeaseRelease() { if (token) ai_device::deviceLeaseRegistry().release(token); }
    } leaseRelease{lease};
    // ★ G-016（2026-12-09）：本地设备节点不存在（被拔掉 / 驱动未加载）→ 快速失败，
    //   不要再起 gst 干等 4~8 秒。同一设备只记一条日志，避免每帧刷屏。
    if (!device.isEmpty() && !QFileInfo::exists(device)) {
        static QMutex   warnMx;
        static QString  warnedDev;
        QMutexLocker lk(&warnMx);
        if (warnedDev != device) {
            warnedDev = device;
            qWarning() << "[AI] 视频设备不存在，跳过冷抓:" << device;
        }
        return QImage();
    }
    const QString url = aiframe::ipcUrlForSource(canonical);
    if (device.isEmpty() && url.isEmpty()) return QImage();

    // ★ G-070（2026-12-09）：临时文件名带进程号 + 唯一 UUID。
    //   原来只按 pid 命名，两处并发冷抓会互相覆盖 / 读到半截 JPEG。
    const QString tmp = aiframe::tmpRoot() + QStringLiteral("/ddcj_ai_%1_%2.jpg")
                            .arg(QCoreApplication::applicationPid())
                            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QFile::remove(tmp);

    // ★ G-070：管道参数用 QStringList 逐项传给 QProcess，不再把整条管道按空格
    //   split —— RTSP URL 含空格/引号/凭证时不会再被拆成多个 argv。
    //   注意 gst-launch 内部还会把这些 argv 用空格重新拼成一条管道串，
    //   所以 URL 里真有空格时仍要带引号（下面 propValue 负责），双保险。
    auto propValue = [](const QString &v) {
        return v.contains(QLatin1Char(' '))
                   ? QStringLiteral("\"%1\"").arg(v)
                   : v;
    };
    QStringList args{QStringLiteral("-e")};
    // MIPI 裁切改在管线里做 videocrop（见下方 caps），不再预置 S_CROP
    if (!device.isEmpty())
        // ★ 2026-12-04：**不要**钉 format=YUY2。
        //   真板 rkisp 主路径出的是 NV12，钉 YUY2 会让 v4l2src 协商失败：
        //     streaming stopped, reason not-negotiated (-4)
        //   表现是"预热抓帧已启动"之后再无任何帧、也不报错，界面提示摄像头未连通。
        //   去掉格式帽，让 v4l2src 用它当前的实际格式，统一交给 videoconvert 转。
        args << QStringLiteral("v4l2src") << QStringLiteral("device=") + device
             << QStringLiteral("io-mode=4")
             // ★ 2026-12-14：**只抓一帧就 EOS 退出**。
             //   原来不加这个，filesink 会一直追加帧，下面"文件大小连续两次不变"
             //   的完成判据永远不成立 → 每次冷抓都拖满 4 秒预算。板上实测：
             //   首帧 640 ms 就到了，但 t_app 恒为 4000 ms；加 num-buffers=1 后
             //   整条管线 525~556 ms 自己退出（含 jpegenc 落盘）。
             << QStringLiteral("num-buffers=1")
             << QStringLiteral("!") << QStringLiteral("videoconvert") << QStringLiteral("!");
    else
        args << QStringLiteral("rtspsrc") << QStringLiteral("location=") + propValue(url)
             << QStringLiteral("latency=200")
             << QStringLiteral("!") << QStringLiteral("decodebin")
             << QStringLiteral("!") << QStringLiteral("videoconvert") << QStringLiteral("!");

    // ★ 2026-12-11：MIPI 冷抓同样走"全幅 + videocrop 中间 640×1080"（与预热/取景同一口径）。
    //   原来钉 640×1080 让 ISP 缩放，人会被横向压扁；IPC 横源仍只钉宽度 + PAR=1/1，
    //   写死高宽会把 16:9 拉成正方形（实测相似度 0.62 → 0.07，2026-10-30 踩到）。
    if (!device.isEmpty())
        args << QStringLiteral("video/x-raw,width=1920,height=1080")
             << QStringLiteral("!") << QStringLiteral("videocrop")
             << QStringLiteral("left=640") << QStringLiteral("right=640");
    else {
        const bool haveSize = spec.size.width() > 0 && spec.size.height() > 0;
        if (haveSize) {
            const int W = spec.size.width(), H = spec.size.height();
            args << QStringLiteral("videoscale")
                 << QStringLiteral("!")
                 << QStringLiteral("video/x-raw,width=%1,height=%2,pixel-aspect-ratio=1/1")
                        .arg(W).arg(H);
            // ROI 在**已知像素尺寸**上换算成 videocrop 的四个边（归一化 → 像素）
            if (spec.roi.isValid() && spec.roi.width() > 0.0 && spec.roi.height() > 0.0) {
                const int l = qBound(0, qRound(spec.roi.x() * W), W - 1);
                const int t = qBound(0, qRound(spec.roi.y() * H), H - 1);
                const int cw = qBound(1, qRound(spec.roi.width() * W), W - l);
                const int chh = qBound(1, qRound(spec.roi.height() * H), H - t);
                const int r = qMax(0, W - (l + cw));
                const int b = qMax(0, H - (t + chh));
                if (r > 0 || b > 0) {
                    args << QStringLiteral("!") << QStringLiteral("videocrop")
                         << QStringLiteral("left=%1").arg(l)
                         << QStringLiteral("right=%1").arg(r)
                         << QStringLiteral("top=%1").arg(t)
                         << QStringLiteral("bottom=%1").arg(b);
                }
            }
        } else {
            // 保持既有行为（640 宽 + PAR=1/1，实测能避免 1080p 被横向压扁）
            args << QStringLiteral("videoscale")
                 << QStringLiteral("!")
                 << QStringLiteral("video/x-raw,width=640,pixel-aspect-ratio=1/1");
            if (spec.roi.isValid()) {
                static QMutex roiWarnMx;
                static bool roiWarned = false;
                QMutexLocker lk(&roiWarnMx);
                if (!roiWarned) {
                    roiWarned = true;
                    qWarning() << "[AI] 配了 ROI 但没配 DDCJ_AI_CAPTURE_W/H，"
                                  "无法换算像素 → 本轮忽略 ROI（按 640 宽取全幅）";
                }
            }
        }
    }
    args << QStringLiteral("!") << QStringLiteral("videoconvert")
         << QStringLiteral("!") << QStringLiteral("video/x-raw,format=RGB")
         << QStringLiteral("!") << QStringLiteral("jpegenc")
         << QStringLiteral("!") << QStringLiteral("filesink")
         << QStringLiteral("location=") + tmp;

    QProcess p;
    // ★ G-070：stdout/stderr 分离并丢弃 —— 原来 MergedChannels 把 gst 日志收进
    //   管道却从不读，RTSP 重连/解码报错一多就可能写满管道把子进程堵住。
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.setProgram(gst);
    p.setArguments(args);
    p.start();
    if (!p.waitForStarted(2000)) return QImage();

    // ★ G-016（2026-12-09）：不再"死等 8~12 秒"。设备忙/被占时 gst 可能既不退出
    //   也不出帧，原实现会把调用线程按住 8 秒（弹层里就是"每 8 秒才试一次"的观感）。
    //   现在 200ms 一轮、最多 4 秒；超时 kill 收尾并返回空，让上层尽快落到
    //   "无画面"提示，而不是无限等待。
    if (!device.isEmpty()) {
        // ★ 2026-12-14：MIPI 单帧管线会自己退出（num-buffers=1 + EOS），
        //   以"进程结束"为完成信号，确定性最好；2.5 s 兜底后强杀。
        if (!p.waitForFinished(2500)) {
            p.kill();
            p.waitForFinished(800);
        }
    } else {
        // IPC/RTSP 没有 num-buffers 可用，仍按"文件大小稳定"判完成（实测约 2.4 s）
        qint64 last = -1;
        int stable = 0;
        QElapsedTimer et;
        et.start();
        while (et.elapsed() < 4000) {
            p.waitForFinished(200);
            const qint64 sz = QFileInfo(tmp).size();
            if (sz > 2048 && sz == last) { if (++stable >= 2) break; }
            else stable = 0;
            last = sz;
            if (p.state() == QProcess::NotRunning) break;
        }
        if (p.state() != QProcess::NotRunning) { p.kill(); p.waitForFinished(800); }
    }

    QImage img(tmp);
    QFile::remove(tmp);
    return img;
}

// 与显示旋转共用同一来源口径（VideoView::rotate / VideoPage 用的就是 DDCJ_IPCn_ROTATE）。
// ★ 必须给 AI 也用上，否则模型吃的是**倒着的图**：
//   我们在 paint() 里翻转只影响显示，m_frame 里仍是摄像头原始方向。
//   现场这颗 IPC 是倒装的，不翻转时 YuNet 一张脸都检不出来（实测 0 张）。
// ★ G-066（2026-12-09）：按来源分派。原来"非 ipc2 一律读 DDCJ_IPC1_ROTATE"，
//   板载 MIPI（/dev/video0）倒装时没有任何配置能救，只能改源码重编。
//   MIPI 源用 DDCJ_MIPI_ROTATE；未设置时回退 DDCJ_IPC1_ROTATE，保证旧部署
//   （只有 DDCJ_IPC1_ROTATE 的环境）升级后行为不变。
static int rotationForSource(const QString &src)
{
    const QString s = aiframe::canonicalAiSource(src);
    if (aiframe::isVideoDeviceSource(s))
        return qEnvironmentVariableIsSet("DDCJ_MIPI_ROTATE")
                   ? qEnvironmentVariableIntValue("DDCJ_MIPI_ROTATE")
                   : qEnvironmentVariableIntValue("DDCJ_IPC1_ROTATE");
    if (s == QLatin1String("ipc2"))
        return qEnvironmentVariableIntValue("DDCJ_IPC2_ROTATE");
    return qEnvironmentVariableIntValue("DDCJ_IPC1_ROTATE");
}

// ---------------------------------------------------------------- 预热抓帧

// 一路低频 RTSP → 连续写 jpg。multifilesink 只留最近几张，AI 每次读最新的那张。
// 用 QProcess 而不是进程内 appsink：与预览那条路完全隔离，出问题只影响 AI。
//
// ★ G-037（2026-12-10，阶段一）：预热进程与重试状态已收进 ai_context.h 的
//   AiContext / aiCtx()（m_warm / m_warmDir / m_warmSrc / m_warmActive /
//   m_warmWant / m_warmRestartDelayMs）。口径不变：
//   · G-002：预热是否在跑用显式布尔，不跨线程读 QProcess::state()（QProcess 非线程安全）；
//   · G-016：异常退出后 2s→4s→8s→…最大 30s 退避重启，读到新鲜帧即复位；
//   · 意图位 startWarm 置真、stopWarm 清假，重启 Timer 触发前先查它。

bool AiVision::warmRunning()
{
    QMutexLocker lk(&aiCtx().m_stateMx);
    return aiCtx().m_warmActive;
}

namespace {

QPointer<QProcess> g_warmRetiring; // 已 kill、等待 finished 的旧进程（仅主线程）
bool startWarmPipe(const QString& src, int fps);
void stopWarmPipe();               // 定义在下方；fd 护栏要主动重启时用

#ifdef DDCJ_HAVE_GST
// ============================================================
// 进程内预热管线（仅 MIPI / v4l2；IPC/RTSP 仍走原来的子进程路径）
// ------------------------------------------------------------
// 为什么改：原来 gst-launch 子进程把帧写成 jpg，GUI 线程再读回解码。代价是
//   ① multifilesink 每写一帧漏一个 fd（8 fps ≈ 8 个/秒，默认上限 1024 → 约 2 分钟崩）；
//   ② 多一次 JPEG 编码 + 一次解码。
// 现在帧从 appsink 直接进内存，两者一起消失。
// 线程：new-sample 在 streaming 线程触发，写 m_warmFrame 时持 m_stateMx；
//   读取方持同一把锁取快照，再在锁外缩放。
// ============================================================
GstElement* g_warmPipe = nullptr;
GstElement* g_warmSink = nullptr;
QString     g_warmRotSrc;          // 旋转口径与"读 jpg"那条路共用 rotationForSource()
quint64     g_warmLeaseToken = 0;  // 设备租约随管线生命周期

static GstFlowReturn onWarmSample(GstAppSink* sink, gpointer)
{
    GstSample* s = gst_app_sink_pull_sample(sink);
    if (!s) return GST_FLOW_OK;
    GstBuffer* buf = gst_sample_get_buffer(s);
    GstCaps* caps = gst_sample_get_caps(s);
    GstMapInfo map;
    if (buf && caps && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        GstVideoInfo vi;
        if (gst_video_info_from_caps(&vi, caps)) {
            const int w = GST_VIDEO_INFO_WIDTH(&vi);
            const int h = GST_VIDEO_INFO_HEIGHT(&vi);
            const int stride = GST_VIDEO_INFO_PLANE_STRIDE(&vi, 0);
            if (w > 0 && h > 0 && stride >= w * 3
                && map.size >= guint64(stride) * guint64(h)) {
                // 映射内存随即失效 → 必须深拷贝（640×1080×3 ≈ 2 MB/帧）
                const QImage view(map.data, w, h, stride, QImage::Format_RGB888);
                QImage copy = view.copy();
                const int rot = ((rotationForSource(g_warmRotSrc) % 360) + 360) % 360;
                if (rot == 180) copy = copy.transformed(QTransform().rotate(180));
                QMutexLocker lk(&aiCtx().m_stateMx);
                aiCtx().m_warmFrame = copy;
                aiCtx().m_warmFrameAt = frame_watch::monotonicMs();
            }
        }
        gst_buffer_unmap(buf, &map);
    }
    gst_sample_unref(s);
    return GST_FLOW_OK;
}

static void stopWarmPipeInProcess()
{
    if (g_warmSink) {
        gst_app_sink_set_emit_signals(GST_APP_SINK(g_warmSink), FALSE);
        gst_object_unref(g_warmSink);
        g_warmSink = nullptr;
    }
    if (g_warmPipe) {
        gst_element_set_state(g_warmPipe, GST_STATE_NULL);
        gst_object_unref(g_warmPipe);
        g_warmPipe = nullptr;
    }
    if (g_warmLeaseToken) {
        ai_device::deviceLeaseRegistry().release(g_warmLeaseToken);
        g_warmLeaseToken = 0;
    }
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        aiCtx().m_warmActive = false;
        aiCtx().m_warmFrameAt = 0;   // 图仍保留（重启期间取景停上一帧），但标记失效
    }
    qInfo() << "[AI] 预热（进程内）已停止";
}

static bool startWarmPipeInProcess(const QString& canonical, const QString& device, int fps)
{
    if (g_warmPipe || g_warmSink) stopWarmPipeInProcess();
    if (!gst_is_initialized()) gst_init(nullptr, nullptr);

    // 与"子进程 + jpg"同口径：ISP 全幅 1920×1080 → 中间 640×1080 竖裁 → 限帧率 → RGB
    const QString desc = QStringLiteral(
        "v4l2src device=%1 io-mode=4 ! videoconvert"
        " ! video/x-raw,width=1920,height=1080"
        " ! videocrop left=640 right=640"
        " ! videorate ! video/x-raw,framerate=%2/1"
        " ! videoconvert ! video/x-raw,format=RGB"
        " ! appsink name=ddcjwarm emit-signals=true max-buffers=1 drop=true sync=false")
        .arg(device).arg(fps > 0 ? fps : 15);

    GError* err = nullptr;
    GstElement* pipe = gst_parse_launch(desc.toUtf8().constData(), &err);
    if (!pipe || err) {
        qWarning().noquote() << "[AI] 预热（进程内）gst_parse_launch 失败:"
                             << (err ? QString::fromUtf8(err->message) : QStringLiteral("pipe=null"))
                             << desc;
        if (err) g_error_free(err);
        if (pipe) gst_object_unref(pipe);
        return false;
    }
    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipe), "ddcjwarm");
    if (!sink) {
        qWarning() << "[AI] 预热（进程内）找不到 appsink 元素";
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
        return false;
    }
    g_warmRotSrc = canonical;
    g_signal_connect(sink, "new-sample", G_CALLBACK(onWarmSample), nullptr);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        qWarning() << "[AI] 预热（进程内）切 PLAYING 失败（设备被占？）";
        gst_object_unref(sink);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
        return false;
    }
    g_warmPipe = pipe;
    g_warmSink = sink;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        aiCtx().m_warmActive = true;
        aiCtx().m_warmSrc = canonical;
        aiCtx().m_warmDir.clear();     // 进程内不落盘
        aiCtx().m_warmFps = fps > 0 ? fps : 15;
    }
    qInfo().noquote() << QStringLiteral("[AI] 预热抓帧已请求（进程内 appsink）: %1 %2 fps")
                             .arg(canonical).arg(fps > 0 ? fps : 15);
    return true;
}
#endif   // DDCJ_HAVE_GST

// M12：请求与进程分离。wanted 由引用数决定，retiring 记录已 kill 但尚未 finished 的进程。
// 调用方只在主线程执行；内部锁不跨 gst/QProcess 调用持有。
bool startWarmRequested()
{
    // ★ 2026-12-14：**fd 泄漏护栏**。
    //   `multifilesink` 每写一帧泄漏一个 fd（板上实测：8 fps 时约每秒 8 个，
    //   54 → 295 只用了 27 秒）。到进程 fd 上限（1024）就报
    //   「打开的文件过多」退出，预热流崩溃重启 —— 现场表现是"取景每隔一两分钟
    //   卡死几秒"。这里在 3 秒一次的健康定时器里量 fd，超阈值主动重启，
    //   把"崩溃"换成"可控重启"（重启期间取景保持上一帧，用户只看到一次轻顿）。
    //   根治是把落盘/读回改成进程内 appsink（不经文件），已记入待办。
    {
        // 与 startWarmPipe 里的 ulimit -n 8192 配套：留出余量，别贴着上限重启
        constexpr int kMaxWarmFds = 7000;
        QProcess* warm = nullptr;
        bool active = false;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            warm = aiCtx().m_warm;
            active = aiCtx().m_warmActive;
        }
        if (warm && active) {
            const qint64 pid = warm->processId();
            if (pid > 0) {
                const int fds = QDir(QStringLiteral("/proc/%1/fd").arg(pid))
                                    .entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size();
                if (fds > kMaxWarmFds) {
                    qWarning().noquote()
                        << QStringLiteral("[AI] 预热流 fd 已到 %1（上限护栏 %2），主动重启以免 EMFILE 崩溃")
                               .arg(fds).arg(kMaxWarmFds);
                    stopWarmPipe();
                    return false;   // 下一次健康 tick 会按引用重新拉起
                }
            }
        }
    }

    int fps = 0;
    QString src;
#ifdef DDCJ_HAVE_GST
    // ★ 2026-12-14：进程内管线的看门狗 —— 连续 5 秒没有新帧就主动重启
    //   （v4l2 抖动 / 设备被别的进程抢走时，进程内没有"退出信号"可依赖）。
    if (g_warmPipe) {
        qint64 at = 0;
        bool active = false;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            active = aiCtx().m_warmActive;
            at = aiCtx().m_warmFrameAt;
        }
        if (active && at > 0 && frame_watch::monotonicMs() - at > 5000) {
            qWarning() << "[AI] 预热（进程内）超过 5 秒无新帧，主动重启";
            stopWarmPipe();
            return false;
        }
    }
#endif
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        if (!warm_schedule::stillWanted(aiCtx().m_warmRefs.size())) return false;
        // ★ 2026-12-14：进程内管线不用 QProcess，`m_warm` 恒为 null ——
        //   如果只看它，健康定时器（3 s）会以为"没在跑"，每 3 秒重启一次管线
        //   （实测 60 秒 20 次启停，取景刚稳住就被打断）。这里把进程内管线也算作"已在跑"。
        bool havePipe = (aiCtx().m_warm != nullptr);
#ifdef DDCJ_HAVE_GST
        havePipe = havePipe || (g_warmPipe != nullptr);
#endif
        if (!warm_schedule::canStartNow(havePipe, g_warmRetiring)) return false;
        fps = aiCtx().m_warmFps;
        src = aiCtx().m_warmSrc;
    }
    // ★ 审计修复 A3：兜底源也走 Face 任务源，不再退回裸 DDCJ_AI_SOURCE。
    if (src.isEmpty()) src = aiframe::canonicalAiSource(AiVision::sourceForJob(ai_cfg::AiJob::Face));
    if (src.isEmpty()) return false;
    return startWarmPipe(src, fps > 0 ? fps : 15);
}

// 真正起一条 gst 管道（**不碰引用计数**）。startWarm/stopWarm 的壳与退避重启都走这里，
// 否则重启一次就会把引用计数多加一份、永远停不掉。
bool startWarmPipe(const QString& src, int fps)
{
    // ★ 2026-12-09 G-002：只在主线程调用。锁只保护状态：拿不到就返回，
    //   gst 启动、源解析都在锁外做；也绝不 waitForStarted —— 2026-11-02 实测这一等
    //   最长 3 秒，而它跑在 GUI 主线程，Modbus 的接收通知/超时定时器同一条事件循环，
    //   表现就是"明明收到完整应答帧，主站却判超时、界面显示通信中断"。
    const QString canonical = aiframe::canonicalAiSource(src);
    const QString url = aiframe::ipcUrlForSource(canonical);
    const QString dev = (url.isEmpty() && aiframe::isVideoDeviceSource(canonical)) ? canonical : QString();
    if (url.isEmpty() && dev.isEmpty()) return false;
    const QString device = aiframe::canonicalDeviceNode(canonical);
    quint64 lease = 0;
    if (!device.isEmpty()) {
        if (!ai_device::deviceLeaseRegistry().acquire(device, QStringLiteral("ai-warm"), &lease)) {
            qWarning() << "[AI] MIPI 设备被媒体占用，预热等待释放:" << device
                       << "owner=" << ai_device::deviceLeaseRegistry().ownerOf(device);
            return false; // 引用保留，健康定时器稍后重试
        }
    }
    struct WarmLeaseRelease {
        quint64 token;
        ~WarmLeaseRelease() { if (token) ai_device::deviceLeaseRegistry().release(token); }
    } warmLeaseRelease{lease};
    // 无设备不再丢弃持有者：引用仍在，健康定时器在设备出现后重试。
    if (!device.isEmpty() && !QFileInfo::exists(device)) {
        qWarning() << "[AI] 预热设备暂不存在，保留引用并等待恢复:" << device;
        return false;
    }

    // 视频页正在预览时不要开预热：多一路就多一份解码开销，而且没必要 —— 预览帧就在手边。
    // （2026-12-14 实测更正：相机允许多路并发，"开第三路会把预览挤掉"的旧结论已否）
    if (!url.isEmpty() && VideoView::isPreviewing(url)) return false;

#ifdef DDCJ_HAVE_GST
    // ★ 2026-12-14：MIPI（v4l2）走**进程内 appsink**，不再起 gst-launch 子进程、
    //   不落 JPEG。fd 泄漏与编解码开销一起消失（IPC/RTSP 仍走下面的子进程路径）。
    if (!device.isEmpty()) {
        warmLeaseRelease.token = 0;          // 租约交给管线生命周期（stop 时释放）
        g_warmLeaseToken = lease;
        const bool ok = startWarmPipeInProcess(canonical, device, fps);
        if (!ok) {
            if (g_warmLeaseToken) {
                ai_device::deviceLeaseRegistry().release(g_warmLeaseToken);
                g_warmLeaseToken = 0;
            }
        }
        return ok;
    }
#endif

    // ★ 2026-12-11：不再预置 S_CROP（会被启动过程冲掉，见 captureViaGst 上方说明）。
    //   裁切统一在管线里做 videocrop，冷抓与预热同一口径。

    const QString gst = QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0"));
    if (gst.isEmpty()) return false;

    const QString dir = aiframe::tmpRoot() + QStringLiteral("/ddcj_ai_warm");
    QDir(dir).removeRecursively();
    QDir().mkpath(dir);

    // 缩放/转码统一放到下面 pipe 里做，head 只负责取源
    const QString head = url.isEmpty()
        ? QStringLiteral("v4l2src device=%1 io-mode=4 ! videoconvert").arg(dev)
        : QStringLiteral("rtspsrc location=%1 latency=0 ! decodebin ! videoconvert").arg(url);

    // ★ 2026-12-09：预热流 15fps（原 2fps 在 MIPI 上看着就是"卡死"）。
    // ★ 2026-12-11：jpeg 质量 70 → 85。实测 70 相对"理想缩小"多出 mean|diff| 3.85/255，
    //   384 宽上有可辨的 8x8 块状伪影（取景"有点糊"的可测来源之一）；85 只多约 15 KB/帧，
    //   落在 /dev/shm，不占 eMMC。
    //   缩放/转码全在这一段做完，head 只负责取源。
    //
    //   帧尺寸必须与取景框同比例，否则只能是"裁切"或"留边"二选一：
    //   · MIPI（/dev/video0 = rkisp_mainpath，640×1080 竖图）→ 384×648 竖帧，
    //     对应人脸取景框 160×270 / 110×186（同为 0.5926 竖比例），Crop/Fit 都刚好铺满；
    //   · IPC 横源（16:9）→ 只钉 width + PAR=1/1 保持原比例（与 captureViaGst 同一口径），
    //     硬钉竖尺寸会把横图压成竖条，人脸直接变形。
    //   · videoconvert 明确转 RGB 再 jpegenc：rkisp 出 NV12，不转 RGB 编出来是灰度。
    // ★ 取景帧编码：硬件 mppjpegenc（必须 rc-mode=vbr + 显式 bps，理由见下方 scale 注释）。
    //   软件 jpegenc 在 640×1080 只有 2 fps（CPU 190%）；硬件 8 fps 实测 7.7 fps、90 KB/帧。
    QString convertTail = QStringLiteral(" ! videoconvert ! video/x-raw,format=NV12"
                                         " ! videorate ! video/x-raw,framerate=%1/1"
                                         " ! mppjpegenc rc-mode=vbr bps=40000000"
                                         " ! multifilesink location=%2/f%03d.jpg max-files=8")
                              .arg(fps).arg(dir);
    // ★ 2026-12-11（调研结论修正）：**硬件 JPEG 是能用的，之前"调了没用"是参数问题**。
    //   实测（同一场景、同一 640×1080 裁切帧）：
    //     · 默认（rc-mode=cbr, bps=0 自动算）→ 恒定 11.8 KB，细节/色度被压没（看着又灰又糊）
    //     · q-factor 1 / 85 / 95 → 全 11.8 KB          ← **CBR 下 q-factor 被忽略**
    //     · rc-mode=vbr + bps=40 Mbps → 38 KB，锐度 8.6（软件 154 KB 为 9.0、RGB 均值一致）
    //     · bps 60/80/100 Mbps → 起不来（这套 libgstrockchipmpp.so 的上限就在 40 Mbps）
    //     · RGB 输入 → SIGSEGV（插件的 RGB caps 声明了但没实现，别用）
    //   ⇒ 用 NV12 + `rc-mode=vbr bps=40000000`。8 fps 时限速后每帧预算更大，实测 6 秒 46 帧
    //     = 7.7 fps、约 90 KB/帧，质量高于软件 85 档，CPU 只有软件路径的零头。
    //   取景分辨率保持 640×1080（不再为帧率降到 480）：ISP 全幅 1:1 裁中间，不经二次缩放。
    const QString scale = url.isEmpty()
        ? QStringLiteral(" ! video/x-raw,width=1920,height=1080"
                         " ! videocrop left=640 right=640")
        : QStringLiteral(" ! videoscale ! video/x-raw,width=480,pixel-aspect-ratio=1/1");
    const QString pipe = head + scale + convertTail;

    QProcess* p = new QProcess(QCoreApplication::instance());
    if (lease) p->setProperty("aiDeviceLease", qulonglong(lease));
    warmLeaseRelease.token = 0; // 租约随进程生命周期，由停止/退出回调释放
    p->setProcessChannelMode(QProcess::MergedChannels);
    // 长开预热进程持续消费输出，只留末尾 4 KiB；不能让 GStreamer 日志
    // 在 QProcess 内缓冲区中随弱网/长跑无限增长。
    p->setProperty("aiLogTail", QByteArray());
    QObject::connect(p, &QProcess::readyRead, p, [p]() {
        p->setProperty("aiLogTail", warm_schedule::appendLogTail(
            p->property("aiLogTail").toByteArray(), p->readAll()));
    });
    // ★ 2026-12-14：multifilesink 每写一帧漏一个 fd（实测 8 fps ≈ 8 个/秒），
    //   默认 1024 上限在 8 fps 下约 2 分钟就 EMFILE 退出 → 取景周期性卡死几秒。
    //   这里用 `sh -c 'ulimit -n 8192; exec "$@"'` 抬高子进程上限（不动父进程，
    //   也不改系统级限制），配合 startWarmRequested() 的 fd 护栏，
    //   把"崩溃重启"间隔从 ~2 分钟拉到 ~15 分钟。
    //   根治是把落盘/读回换成进程内 appsink（不经文件），已记入待办。
    QStringList gstArgs = pipe.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList shArgs{QStringLiteral("-c"),
                       QStringLiteral("ulimit -n 8192 2>/dev/null; exec \"$@\""),
                       QStringLiteral("sh"), gst};
    shArgs += gstArgs;
    p->start(QStringLiteral("/bin/sh"), shArgs);

    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        aiCtx().m_warmWant = true;
        aiCtx().m_warm = p;
        aiCtx().m_warmActive = true;       // 先标记；启动失败/进程退出会由下面的信号复位
        aiCtx().m_warmDir = dir;
        aiCtx().m_warmSrc = canonical;
    }
    // 启动失败（找不到 gst / 没执行权限）与异常退出都要复位，否则读帧路径一直判"在跑"。
    // ★ G-016（2026-12-09）：复位之外还要**自动重启**。原实现只复位布尔，于是预热流
    //   死了没人知道，弹层里的 600ms 识别循环静默退化成"每 ~8 秒一次冷抓尝试"，
    //   用户只看到无限"取不到画面"。这里带退避重启（2s→4s→…最大 30s，见
    //   aiCtx().m_warmRestartDelayMs），并先 aiCtx().m_warm=nullptr 防 finished / FailedToStart
    //   两个信号各触发一轮重启（双进程抢同一个摄像头）。
    auto releaseDevice = [p]() {
        const quint64 token = p->property("aiDeviceLease").toULongLong();
        if (token) ai_device::deviceLeaseRegistry().release(token);
    };
    auto scheduleRetry = [](int delay) {
        QTimer::singleShot(delay, QCoreApplication::instance(), []() { startWarmRequested(); });
    };
    QObject::connect(p, &QProcess::errorOccurred, p, [p, releaseDevice, scheduleRetry](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        int delay = 0;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            if (aiCtx().m_warm != p) return;
            aiCtx().m_warmActive = false;
            aiCtx().m_warm = nullptr;
            delay = aiCtx().m_warmRestartDelayMs;
            aiCtx().m_warmRestartDelayMs = warm_schedule::nextDelay(aiCtx().m_warmRestartDelayMs);
        }
        releaseDevice();
        qWarning() << "[AI] 预热流启动失败（FailedToStart），退避重启:"
                   << p->errorString() << "delayMs=" << delay
                   << "tail=" << QString::fromUtf8(p->property("aiLogTail").toByteArray()).right(500);
        p->deleteLater();
        scheduleRetry(delay); // 不捕获 src/fps，重试读当前引用与目标
    });
    QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), p,
                     [p, releaseDevice, scheduleRetry](int exitCode, QProcess::ExitStatus st) {
        int delay = 0;
        bool wanted = false;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            if (aiCtx().m_warm != p) return;          // stopWarm 主动停的，不重启
            aiCtx().m_warmActive = false;
            aiCtx().m_warm = nullptr;
            wanted = aiCtx().m_warmWant && warm_schedule::stillWanted(aiCtx().m_warmRefs.size());
            delay = aiCtx().m_warmRestartDelayMs;
            aiCtx().m_warmRestartDelayMs = warm_schedule::nextDelay(aiCtx().m_warmRestartDelayMs);
        }
        releaseDevice();
        qWarning() << "[AI] 预热流异常退出: exit=" << exitCode
                   << "status=" << int(st) << "delayMs=" << delay
                   << "tail=" << QString::fromUtf8(p->property("aiLogTail").toByteArray()).right(500);
        p->deleteLater();
        if (wanted) scheduleRetry(delay);
    });

    qInfo() << "[AI] 预热抓帧已请求:" << (url.isEmpty() ? dev : QStringLiteral("IPC"))
            << fps << "fps（异步启动，不阻塞主线程）";
    return true;
}

void stopWarmPipe()
{
#ifdef DDCJ_HAVE_GST
    // ★ 2026-12-14：进程内管线（MIPI）走自己的收尾；子进程路径不受影响
    if (g_warmPipe || g_warmSink) {
        stopWarmPipeInProcess();
        return;
    }
#endif
    // M12：kill 是异步的。旧进程 finished 前 g_warmRetiring 一直非空，
    // startWarmRequested 不会另起 v4l2src；GUI 不 wait，不阻塞事件循环。
    if (g_warmRetiring) return; // 同一时刻只允许一个退出中的旧进程
    QProcess* p = nullptr;
    QString dir;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        p = aiCtx().m_warm;
        aiCtx().m_warm = nullptr;
        aiCtx().m_warmActive = false;
        aiCtx().m_warmWant = false;       // 引用可能仍在（切档），但当前管道必须退出
        dir = aiCtx().m_warmDir;
        aiCtx().m_warmDir.clear();
        // ★ 审计修复 C6：不要清 m_warmSrc —— 它是"目标源"。startWarmHandle 先写入
        //   新源再调 stopWarmPipe；原来这里清空后，旧进程退出触发的 startWarmRequested
        //   读到空源就退回环境默认源，切源重启会短暂回到错误的相机。
    }
    if (p) {
        p->disconnect(); // 主动停止不进入异常退避；下面单独接 finished 释放设备
        const quint64 lease = p->property("aiDeviceLease").toULongLong();
        g_warmRetiring = p;
        QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), p,
                         [p, lease](int, QProcess::ExitStatus) {
            if (lease) ai_device::deviceLeaseRegistry().release(lease);
            if (g_warmRetiring == p) g_warmRetiring.clear();
            p->deleteLater();
            // 引用仍在 = 帧率切换/短暂关闭后仍需帧；旧进程释放后才允许起新进程。
            startWarmRequested();
        });
        p->kill();
        qInfo() << "[AI] 预热抓帧已停止（等待旧进程释放）";
    }
    if (!dir.isEmpty()) QDir(dir).removeRecursively();
}

// M12：低频健康驱动。即使首次启动时设备不存在/被媒体占用、没有任何 QProcess
// 信号，只要引用仍在就周期性重试；不阻塞 GUI，也不反复立即 kill/start。
QTimer *warmHealthTimer()
{
    static QTimer *timer = [] {
        QTimer *t = new QTimer(QCoreApplication::instance());
        t->setInterval(3000);
        QObject::connect(t, &QTimer::timeout, t, []() { startWarmRequested(); });
        return t;
    }();
    return timer;
}

} // namespace

// ★ 2026-12-10：引用计数 + 帧率档位（见 ai_context.h 的 WarmRef）。
//   安全帽常驻持有 2 fps 一份，人脸弹层开/关各持有 8 fps 一份；管道帧率取所有
//   持有者的最大值，引用归零才真正停 —— 否则弹层一关就把安全帽的流断了。
//
// ★ 第二轮审计 K22（2026-12-12）：引用身份从"帧率数值"改成**句柄**。
//   原实现 append(fps) / indexOf(fps)：startWarm(src, 8) 之后 warmStop() 调
//   stopWarm(15)（默认参数），indexOf(15) 找不到 8 → 那份 8 fps 引用永久残留。
//   弹层反复开关会无限累积 m_warmFpsRefs，安全帽的 2 fps 永远降不下来，
//   取景编码持续按 8 fps 占设备/CPU。
//   现在 startWarmHandle 返回唯一 handle，stopWarmHandle 只认 handle ——
//   就算调用方把 fps 传错也停得掉；帧率只参与"当前该跑多少"的计算。
quint64 AiVision::startWarmHandle(const QString &source, int fps)
{
    // 与 hasReusableFrame()/grabFrameImpl()/旋转共用同一 canonical key。
    const QString src = aiframe::canonicalAiSource(source);
    if (fps <= 0) fps = 15;          // 非法帧率按默认档，但不影响句柄有效性

    quint64 handle = 0;
    int need = 0;
    bool alreadyEnough = false, restart = false;
    bool sourceChanged = false;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        // ★ K22：引用由 warm_refs 纯逻辑维护（同一套判据也进了单测）。
        handle = warm_refs::acquire(aiCtx().m_warmRefs, &aiCtx().m_warmNextHandle, fps);
        need = warm_refs::needFps(aiCtx().m_warmRefs);
        sourceChanged = aiCtx().m_warmActive && !aiCtx().m_warmSrc.isEmpty()
                && aiframe::canonicalAiSource(aiCtx().m_warmSrc) != src;
        if (aiCtx().m_warmActive && aiCtx().m_warmFps >= need && !sourceChanged) {
            alreadyEnough = true;        // 现有管道够用且同源，不再重启
        } else {
            restart = aiCtx().m_warmActive || g_warmRetiring;
            aiCtx().m_warmFps = need;
            aiCtx().m_warmSrc = src; // 旧进程退出后按新源启动
            aiCtx().m_warmWant = true;
        }
    }
    if (alreadyEnough) return handle;
    if (restart) stopWarmPipe();
    // 启动失败不再撤销引用：设备晚到/媒体占用都只是暂时不可用，
    // 引用表达“仍需帧”，健康定时器负责恢复；只有 stopWarmHandle 才撤销需求。
    warmHealthTimer()->start();
    startWarmRequested();
    return handle;
}

bool AiVision::startWarm(const QString &source, int fps)
{
    // 兼容旧接口：成功即持有（句柄内部丢弃）。新代码应改用 startWarmHandle，
    // 否则又回到"只能按帧率猜身份"的老问题。
    return startWarmHandle(source, fps) != 0;
}

void AiVision::stopWarmHandle(quint64 handle)
{
    if (handle == 0) return;             // 无效句柄：明确不做事，不猜
    QString src;
    int need = 0;
    bool stop = false;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        // ★ K22：按句柄删；找不到 = 幂等（已释放过 / 启动失败过），不猜不误删。
        if (!warm_refs::release(aiCtx().m_warmRefs, handle)) return;
        if (aiCtx().m_warmRefs.isEmpty()) {
            stop = true;
            aiCtx().m_warmFps = 0;
            aiCtx().m_warmWant = false;
        } else {
            need = warm_refs::needFps(aiCtx().m_warmRefs);
            if (!aiCtx().m_warmActive || aiCtx().m_warmFps > need) {
                stop = true;
                aiCtx().m_warmFps = need;
                aiCtx().m_warmWant = true; // 引用仍在，退出中的旧进程结束后由健康/ finished 拉起
                src = aiCtx().m_warmSrc;
            }
        }
    }
    if (!stop) return;
    stopWarmPipe(); // 不在 finished 前直接 start；由 retiring 回调串行拉起
    if (aiCtx().m_warmRefs.isEmpty()) {
        warmHealthTimer()->stop();
    } else {
        warmHealthTimer()->start();
        startWarmRequested();
    }
}

void AiVision::stopWarm(int fps)
{
    // ★ 兼容旧接口（按帧率释放）。保留是为了不动调用方，但内部按"句柄语义"实现：
    //   找一份 fps 相同的引用释放；找不到就打警告 —— **绝不静默**，
    //   静默正是本轮缺陷的成因（indexOf 找不到时什么也没发生）。
    quint64 handle = 0;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        // ★ K22 兼容壳：按帧率找一条，但**找不到要出声**（静默正是原缺陷成因）。
        //   新代码应改用 startWarmHandle/stopWarmHandle 配对。
        for (int i = 0; i < aiCtx().m_warmRefs.size(); ++i) {
            if (aiCtx().m_warmRefs.at(i).fps == fps) {
                handle = aiCtx().m_warmRefs.at(i).handle;
                break;
            }
        }
    }
    if (handle == 0) {
        qWarning() << "[AI] stopWarm(" << fps << ") 没有匹配的预热引用 —— 未释放任何东西。"
                   << "调用方应改用 startWarmHandle/stopWarmHandle 配对，"
                   << "按帧率释放会在获取/释放帧率不一致时永久残留。";
        return;
    }
    stopWarmHandle(handle);
}

// 读某个预热目录里最新的一张（纯文件 IO，调用方负责不持锁，避免挡住取帧）
// ★ 2026-12-14：加 maxWidth —— 取景只要 160×270，没必要按 640×1080 全尺寸解码。
//   maxWidth<=0 表示"按原尺寸"（AI 取帧仍走这条，行为不变）。
static QImage readLatestJpg(const QString &dir, int rotate, qint64* capturedAtMs,
                            int maxWidth = 0)
{
    if (capturedAtMs) *capturedAtMs = 0;
    if (dir.isEmpty()) return QImage();
    const QFileInfoList fs = QDir(dir).entryInfoList(
        QStringList{QStringLiteral("f*.jpg")}, QDir::Files, QDir::Time);
    if (fs.isEmpty()) return QImage();
    const QFileInfo &fi = fs.first();
    // 太旧的帧不要（预热刚起时可能还没有文件，或管线卡住了）
    const qint64 fileAgeMs = fi.lastModified().msecsTo(QDateTime::currentDateTime());
    // 未来时间戳同样不可信，不能折算成“更新鲜”的证据。
    if (fileAgeMs < 0 || fileAgeMs > 3000) return QImage();
    if (capturedAtMs) {
        // 文件时间只有秒级墙钟精度，保守折算为单调时刻，绝不返回“刚读到”的 now。
        // QFileInfo 时间只有秒级精度，额外扣 1 秒，避免把 3.9 秒旧图当 3 秒内证据。
        *capturedAtMs = frame_watch::monotonicMs() - qMax<qint64>(0, fileAgeMs) - 1000;
    }

    // ★ 同文件不重复解码：预热流只有 2~8 fps，而取景按 15 Hz 轮询，同一张 jpg
    //   会被反复解码 + 180° 旋转（640×1080，跑在主线程）。缓存键 = 绝对路径 +
    //   字节数 + mtime(ms)，三者全等才复用上一张成品；旋转并进缓存，同一张图
    //   不会因为每次新解码出的对象而重做一遍变换。
    static QMutex  cacheMx;
    static QString cacheKey;
    static int     cacheRotate = 0;
    static QImage  cacheImg;

    const QString key = QStringLiteral("%1|%2|%3|w%4")
                            .arg(fi.absoluteFilePath())
                            .arg(fi.size())
                            .arg(fi.lastModified().toMSecsSinceEpoch())
                            .arg(maxWidth);
    const int norm = ((rotate % 360) + 360) % 360;
    {
        QMutexLocker lk(&cacheMx);
        if (key == cacheKey && norm == cacheRotate && !cacheImg.isNull())
            return cacheImg;
    }
    QImage img;
    {
        QImageReader rd(fi.absoluteFilePath());
        if (maxWidth > 0) {
            const QSize orig = rd.size();
            if (orig.isValid() && orig.width() > maxWidth) {
                const int h = qMax(1, int(qint64(orig.height()) * maxWidth / orig.width()));
                rd.setScaledSize(QSize(maxWidth, h));   // JPEG 走 DCT 缩放，比读全再缩快得多
            }
        }
        img = rd.read();
    }
    if (img.isNull()) return QImage();   // 读到半截文件：本轮按"无新帧"处理
    if (norm == 180) img = img.transformed(QTransform().rotate(180));
    {
        QMutexLocker lk(&cacheMx);
        cacheKey = key;
        cacheRotate = norm;
        cacheImg = img;
    }
    return img;
}

// 预热流在跑且源匹配时，取它写下的最新一帧。
// 锁只用来读"状态 + 目录"，解码放到锁外 —— 取帧在后台线程，不能因为一次 JPEG 解码
// ------------------------------------------------------------
// ★ 2026-12-14：取景缩放**必须缓存**，否则会用错判据。
//   AiCameraView 用 `cacheKey()` 判断"这一 tick 是不是来了新帧"。
//   如果每次调用都重新 `scaledToWidth()`，就每次都产生一张新 QImage →
//   cacheKey 必变 → **每个 tick 都被当成新帧**：fps 读数变成 tick 频率（≈15），
//   而真实源可能只有 2~8 fps；同时同一帧的缩放被反复白算（每 tick 一次）。
//   这里按（源帧 cacheKey, 目标宽度）缓存，命中就返回**同一个** QImage 对象。
// ------------------------------------------------------------
namespace {
struct PvScaleCache {
    QMutex mx;
    qint64 key   = 0;
    int    width = 0;
    QImage img;
};
PvScaleCache g_pvScale;
}

static QImage scaledForPreview(const QImage& src, int maxWidth)
{
    if (src.isNull()) return QImage();
    if (maxWidth <= 0 || src.width() <= maxWidth) return src;
    const qint64 k = src.cacheKey();
    {
        QMutexLocker lk(&g_pvScale.mx);
        if (g_pvScale.key == k && g_pvScale.width == maxWidth && !g_pvScale.img.isNull())
            return g_pvScale.img;
    }
    QImage s = src.scaledToWidth(maxWidth, Qt::SmoothTransformation);
    {
        QMutexLocker lk(&g_pvScale.mx);
        g_pvScale.key = k;
        g_pvScale.width = maxWidth;
        g_pvScale.img = s;
    }
    return s;
}

// 把主线程的 startWarm/stopWarm 按住。
static bool warmFrameFor(const QString &rawSrc, QImage *out, qint64* capturedAtMs,
                         int maxWidth = 0)
{
    const QString src = aiframe::canonicalAiSource(rawSrc);
#ifdef DDCJ_HAVE_GST
    // ★ 2026-12-14：进程内管线 —— 直接从内存取最新帧（无文件、无解码）
    if (g_warmPipe) {
        QImage f;
        qint64 at = 0;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            if (aiCtx().m_warmActive
                && aiframe::canonicalAiSource(aiCtx().m_warmSrc) == src
                && aiCtx().m_warmFrameAt > 0 && !aiCtx().m_warmFrame.isNull()) {
                f = aiCtx().m_warmFrame;
                at = aiCtx().m_warmFrameAt;
            }
        }
        if (!f.isNull()) {
            if (out) *out = scaledForPreview(f, maxWidth);   // 缓存，保证同帧同对象
            if (capturedAtMs) *capturedAtMs = at;
            QMutexLocker lk(&aiCtx().m_stateMx);
            aiCtx().m_warmRestartDelayMs = 2000;
            return true;
        }
        return false;   // 进程内在跑但还没有帧 —— 明确"暂无"，不回落到 jpg 老路
    }
#endif
    QString dir;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        // ★ 2026-12-09 G-002：只读显式状态，不跨线程碰 QProcess（非线程安全）。
        if (!aiCtx().m_warmActive || aiframe::canonicalAiSource(aiCtx().m_warmSrc) != src)
            return false;
        dir = aiCtx().m_warmDir;
    }
    *out = readLatestJpg(dir, rotationForSource(src), capturedAtMs, maxWidth);
    // ★ G-016（2026-12-09）：读到新鲜一帧才算"成功"，复位重启退避 ——
    //   "进程起起来了"不算（设备被占时进程活着但永不出图，那时退避应继续爬升）。
    if (!out->isNull()) {
        QMutexLocker lk(&aiCtx().m_stateMx);
        aiCtx().m_warmRestartDelayMs = 2000;
    }
    return true;
}

// ★ G-016（2026-12-09）：预热流健康状态（给界面一句话；空串 = 正常）。
//   预热死了 / 在跑但帧不更新，界面不能再假报"请正对摄像头"——要直接指向接线/占用。
QString AiVision::warmStatus()
{
#ifdef DDCJ_HAVE_GST
    // ★ 2026-12-14：进程内模式没有 jpg 目录，按"最后一帧的帧龄"判健康
    if (g_warmPipe) {
        qint64 at = 0;
        bool active = false, want = false;
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            active = aiCtx().m_warmActive;
            want   = aiCtx().m_warmWant;
            at     = aiCtx().m_warmFrameAt;
        }
        if (!active)
            return want ? QStringLiteral("摄像头预热流未运行（正在自动重试）") : QString();
        if (at <= 0)
            return QStringLiteral("摄像头无新画面（预热尚未出图），请检查接线/设备占用");
        const qint64 age = frame_watch::monotonicMs() - at;
        if (age > 3000)
            return QStringLiteral("摄像头无新画面（%1 秒未更新），请检查接线/设备占用")
                .arg(age / 1000);
        return QString();
    }
#endif
    QString dir;
    bool active = false, want = false;
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        active = aiCtx().m_warmActive;
        want   = aiCtx().m_warmWant;
        dir    = aiCtx().m_warmDir;
    }
    if (!active) {
        // want=false 时（弹层未开/已关）不说"正在重试"，那是误报。
        return want ? QStringLiteral("摄像头预热流未运行（正在自动重试）") : QString();
    }
    const QFileInfoList fs = QDir(dir).entryInfoList(
        QStringList{QStringLiteral("f*.jpg")}, QDir::Files, QDir::Time);
    if (fs.isEmpty())
        return QStringLiteral("摄像头无新画面（预热尚未出图），请检查接线/设备占用");
    const qint64 age = fs.first().lastModified().msecsTo(QDateTime::currentDateTime());
    if (age > 3000)
        return QStringLiteral("摄像头无新画面（%1 秒未更新），请检查接线/设备占用")
            .arg(age / 1000);
    return QString();
}

// ★ 审计修复 A3：任务源解析（环境变量 → 实际源）。
//   人脸/安全帽/legacy 取帧入口统一用 Face 任务源，不再各自直读 DDCJ_AI_SOURCE。
static QHash<QString, QString> aiJobEnv()
{
    static const char* kKeys[] = {
        "DDCJ_AI_SOURCE", "DDCJ_AI_JOBS", "DDCJ_CABINET_SEC",
        "DDCJ_IPC1_URL", "DDCJ_IPC2_URL", "DDCJ_IPC1_SUB_URL", "DDCJ_IPC2_SUB_URL"
    };
    QHash<QString, QString> env;
    for (const char* k : kKeys) {
        const QString key = QString::fromLatin1(k);
        env.insert(key, qEnvironmentVariable(k));
    }
    return env;
}

QString AiVision::sourceForJob(ai_cfg::AiJob job)
{
    return ai_cfg::resolvedJobSource(aiJobEnv(), job);
}

// ★ 2026-12-14：抽成按源的实现，供 hasReusableFrame()（旧入口）与
//   hasReusableFrameFor(src)（柜内任务）共用 —— 两份拷贝迟早会分叉。
static bool hasReusableFrameForImpl(const QString &canonicalSrc)
{
    const QString src = aiframe::canonicalAiSource(canonicalSrc);
    // 本地图片：读盘是毫秒级，随便取
    if (aiframe::isLocalImagePath(src))
        return true;
    // 预热流在跑：直接读它写下的最新那张 jpg
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        if (aiCtx().m_warmActive
            && aiframe::canonicalAiSource(aiCtx().m_warmSrc) == src)
            return true;
    }
    // 视频页开着：currentFrame() 是内存拷贝
    const QString url = aiframe::ipcUrlForSource(src);
    if (!url.isEmpty() && VideoView::isRegistered(url))
        return VideoView::isPreviewing(url);
    // 其余情况（没开视频页且没预热）= 只能冷抓，代价 1~2 秒，不能在定时器里做。
    // ★ G-071：调用方拿到 false 时只能用 lastFrame()；主线程再调 grabFrame* 也
    //   不会冷抓（会被 grabFrameBlocking 的运行期检查拒绝）。
    return false;
}

bool AiVision::hasReusableFrame()
{
    // ★ 审计修复 A3：无参旧入口按 Face 任务源判定（配置 DDCJ_AI_JOBS 后
    //   不再被 DDCJ_AI_SOURCE 架空）；空源等价 ipc1 由 canonicalAiSource 处理。
    return hasReusableFrameForImpl(AiVision::sourceForJob(ai_cfg::AiJob::Face));
}

// ★ G-071（2026-12-09）：allowCold=false 时只读"便宜"来源（本地图片 / 预热 jpg /
//   预览内存帧），绝不启动 gst；allowCold=true 才允许冷抓（最长约 4 秒）。
// ★ 2026-12-14：源与取帧规格改成**入参**（原来内部自读 DDCJ_AI_SOURCE），
//   这样人脸/安全帽(MIPI) 与柜内异常(IPC) 才能各用各的源与分辨率。
static QImage grabFrameImpl(const QString &rawSource, const ai_cfg::CaptureSpec &spec,
                            bool allowCold, qint64* capturedAtMs)
{
    if (capturedAtMs) *capturedAtMs = 0;
    const QString src = aiframe::canonicalAiSource(rawSource);

    // 本地图片：离线验模型用，不作为实时授权证据
    if (aiframe::isLocalImagePath(src))
        return QImage(src);

    const QString url = aiframe::ipcUrlForSource(src);
    QImage img;

    // ⓪ 预热流优先：授权/录入弹层期间它一直在跑，直接读最新一帧（百毫秒级）
    if (warmFrameFor(src, &img, capturedAtMs)) {
        if (img.isNull()) {
            // ★ 2026-12-09 G-002：预热流在跑但首帧还没落盘。主线程（InferenceManager
            //   定时器 / AiCameraView 取景）宁可跳一轮：往下面走会冷抓一路 RTSP，
            //   实测 1~2 秒且曾长达 8 秒，把 Modbus 接收通知/超时定时器一起压住 →
            //   "明明收到完整应答帧，主站却判超时、界面显示通信中断"（2026-11-02）。
            //   后台录入/识别线程允许冷抓，否则预热刚起时首次录入只能空手而归。
            // ★ G-071：allowCold=false（快速路径）一律不往下走冷抓。
            if (!allowCold || QThread::currentThread() == QCoreApplication::instance()->thread())
                return QImage();
        } else {
            return img;   // 旋转已在 readLatestJpg 里按来源做完并缓存
        }
    }

    if (!url.isEmpty()) {
        // ① 有预览实例 → 只用它的帧（frameForSource 内部持登记表锁，可从后台线程调）
        if (VideoView::isRegistered(url)) {
            const auto reusable = VideoView::reusableFrameForSource(url, capturedAtMs);
            if (reusable.second) img = reusable.first;
            // ★ K27：有预览实例但无帧/帧已超龄 → 直接返回空，绝不把旧帧送去推理，
            //   也绝不为此另开一路 RTSP（多一路解码，且抓到的未必是眼前这一帧）。
            if (img.isNull()) {
                qWarning() << "[AI] 预览帧缺失或已超龄，本轮停用旧帧:"
                           << LogSys::sanitizeUrl(url);
                return QImage();
            }
        } else if (allowCold) {
            // ② 没有任何预览实例 = 视频页已关（StackView.replace 会把页面销毁），
            //    这时摄像头那两路会话是空的，自己抓一帧不会挤掉谁。
            //    这条路是「人脸库录入 / 授权弹层在别的页面」时必须能走通的。
            img = captureViaGst(url, spec);
        } else {
            return QImage();      // ★ G-071：快速路径不冷抓
        }
    } else if (allowCold) {
        // M22：同一 canonical V4L2 节点在预热存续期间不再另起冷抓。
        bool warmOwnsDevice = false;
        if (aiframe::isVideoDeviceSource(src)) {
            const QString node = aiframe::canonicalDeviceNode(src);
            const QString owner = ai_device::deviceLeaseRegistry().ownerOf(node);
            warmOwnsDevice = owner == QLatin1String("ai-warm");
        }
        if (warmOwnsDevice) {
            qWarning() << "[AI] 预热已占用该设备，本轮跳过冷抓，避免双 v4l2src";
            return QImage();
        }
        img = captureViaGst(src, spec);
    } else {
        return QImage();          // ★ G-071：快速路径不冷抓
    }

    // 倒装摄像头：AI 看到的必须和操作员看到的一致
    if (!img.isNull() && (rotationForSource(src) % 360 + 360) % 360 == 180)
        img = img.transformed(QTransform().rotate(180));

    if (!img.isNull() && capturedAtMs && *capturedAtMs <= 0)
        *capturedAtMs = frame_watch::monotonicMs(); // 只有冷抓帧没有上游采集时戳
    return img;
}

// ---- 最近一帧：给认证弹层显示"摄像头看到的是什么" ----
// ★ G-037（2026-12-10，阶段一）：缓存在 ai_context.h 的 AiContext::m_lastFrame，
//   由 m_frameMx 保护。

namespace {
// 取帧 + 刷新"最近一帧"缓存（认证弹层显示用）。两条路径共用一个收尾。
QImage takeFrame(const QString& source, const ai_cfg::CaptureSpec& spec,
                 bool allowCold, qint64* capturedAtMs)
{
    const QImage f = grabFrameImpl(source, spec, allowCold, capturedAtMs);
    if (!f.isNull()) {
        QMutexLocker lk(&aiCtx().m_frameMx);
        aiCtx().m_lastFrame = f;
    }
    return f;
}
}   // namespace

// ------------------------------------------------------------------
// 2026-12-14：按源 / 按规格的入口（柜内异常用）
//   src 用 DDCJ_AI_SOURCE、spec 用默认(640 宽) —— 既有调用点行为不变。
// ------------------------------------------------------------------
QImage AiVision::grabFrameQuickForSource(const QString& source, const ai_cfg::CaptureSpec& spec)
{
    return takeFrame(source, spec, false, nullptr);
}

QImage AiVision::grabFrameForSource(const QString& source, const ai_cfg::CaptureSpec& spec,
                                    bool allowCold, qint64* capturedAtMs)
{
    if (capturedAtMs) *capturedAtMs = 0;
    if (!allowCold) return takeFrame(source, spec, false, capturedAtMs);
    // 冷抓的主线程禁令与 grabFrameBlocking 完全一致：这里多一道，避免新调用点绕过。
    const bool onMainThread =
        (QThread::currentThread() == QCoreApplication::instance()->thread());
    Q_ASSERT(!onMainThread);
    if (onMainThread) {
        qWarning() << "[AI] grabFrameForSource(allowCold=true) 在主线程被调用：已拒绝冷抓";
        return takeFrame(source, spec, false, capturedAtMs);
    }
    return takeFrame(source, spec, true, capturedAtMs);
}

bool AiVision::hasReusableFrameFor(const QString& source)
{
    return hasReusableFrameForImpl(aiframe::canonicalAiSource(source));
}

QImage AiVision::lastFrameFor(const QString& source)
{
    // 与 lastFrame() 同口径：只给"最近一次成功取到的帧"，不做帧龄判定
    Q_UNUSED(source);
    QMutexLocker lk(&aiCtx().m_frameMx);
    return aiCtx().m_lastFrame;
}

// ★ 2026-12-14：取景专用（缩放解码）。只在 GUI 线程调用，且绝不冷抓。
QImage AiVision::grabPreviewFrameForSource(const QString& source, int maxWidth)
{
    const QString src = aiframe::canonicalAiSource(source);

    // ① 预热流（弹层打开期间一直在跑）—— 按显示尺寸解码
    QImage img;
    if (warmFrameFor(src, &img, nullptr, maxWidth) && !img.isNull())
        return img;

    // ② 视频页开着：复用它的内存帧（640×360，已经比全尺寸小）
    const QString url = aiframe::ipcUrlForSource(src);
    if (!url.isEmpty() && VideoView::isRegistered(url)) {
        return scaledForPreview(VideoView::frameForSource(url), maxWidth);
    }
    // ③ 兜底：最近一次取到的帧（可能全尺寸）—— 也走同一缓存，
    //    否则会和 ①② 一样每 tick 产生新对象，把 fps 判据带偏。
    return scaledForPreview(AiVision::lastFrame(), maxWidth);
}

// ★ G-071（2026-12-09）：三个入口的语义边界：
//   grabFrame()          —— 旧入口（兼容既有调用点）。等价 grabFrameBlocking()：
//                           主线程上冷抓会被拒绝 + 告警，不会冻结事件循环。
//   grabFrameQuick()     —— 只读便宜来源，绝不冷抓；主线程安全（定时器/取景用它）。
//   grabFrameBlocking()  —— 允许冷抓（QProcess + 最长 4 秒）；**只能在非主线程调**。
namespace {
// ★ 审计修复 A3：旧入口的"源"统一取 Face 任务源（DDCJ_AI_JOBS 优先，缺省
//   DDCJ_AI_SOURCE），规格仍为默认(640 宽) —— 集中一处，不再另读环境变量。
inline QString legacySource() { return AiVision::sourceForJob(ai_cfg::AiJob::Face); }
}   // namespace

QImage AiVision::grabFrameWithTime(qint64* capturedAtMs)
{
    if (capturedAtMs) *capturedAtMs = 0;
    const QString src = legacySource();
    if (hasReusableFrameFor(src)) return takeFrame(src, ai_cfg::CaptureSpec(), false, capturedAtMs);
    return grabFrameBlocking(capturedAtMs);
}

QImage AiVision::grabFrame()
{
    return grabFrameWithTime(nullptr);
}

QImage AiVision::grabFrameQuick()
{
    return takeFrame(legacySource(), ai_cfg::CaptureSpec(), false, nullptr);
}

QImage AiVision::grabFrameBlocking(qint64* capturedAtMs)
{
    if (capturedAtMs) *capturedAtMs = 0;
    // 断言 + 运行期拒绝：主线程上冷抓 = 最长 4 秒事件循环冻结（2026-11-02 事故），
    // 防线必须在这里，而不是靠"每个调用点都恰好先做了 hasReusableFrame 预检"。
    const bool onMainThread =
        (QThread::currentThread() == QCoreApplication::instance()->thread());
    Q_ASSERT(!onMainThread);
    if (onMainThread) {
        const QImage f = takeFrame(legacySource(), ai_cfg::CaptureSpec(), false, capturedAtMs);
        // 只有"本来必须冷抓"才算误用。旧调用点 AiCameraView::tick 在预热首帧
        // 还没落盘时会走到这里（30Hz 一次），不能每次都告警 —— 真正拒绝冷抓时
        // 每 10 秒最多提示一次，避免把日志刷满。
        if (f.isNull() && !hasReusableFrameFor(legacySource())) {
            static QMutex warnMx;
            static qint64 lastWarnMs = 0;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            QMutexLocker lk(&warnMx);
            if (now - lastWarnMs >= 10000) {
                lastWarnMs = now;
                qWarning() << "[AI] grabFrameBlocking 在主线程被调用：已拒绝冷抓（G-071）";
            }
        }
        return f;
    }
    return takeFrame(legacySource(), ai_cfg::CaptureSpec(), true, capturedAtMs);
}

QImage AiVision::lastFrame()
{
    // ★ G-155（2026-12-10）——**取景层帧龄判定保留未实施**：
    //   本接口只返回"最近一次成功取到的帧"，**不带时间戳**。断流后它一直返回
    //   断流前那一帧，而识别侧按时报"取不到画面" —— 取景框里还是旧画面，
    //   两个信息源互相矛盾（看起来"有画面却识别不出人"）。
    //   正确修法在取景层：AiCameraView 已有 m_lastFrameAt，但 tick() 里取到空帧时
    //   只置 live=false，没有按帧龄兜底（>2 s 未更新就该显示"等待摄像头画面"）。
    //   该文件（aicameraview.cpp）不在本轮允许修改的文件内，故只在此处记录结论；
    //   若以后要在取景层之外的入口判帧龄，可在此加 lastFrameAgeMs()。
    QMutexLocker lk(&aiCtx().m_frameMx);
    return aiCtx().m_lastFrame;
}
