#include "videoview.h"
#include "logsys.h"          // G-029：打印 URL 前统一脱敏
#include "frame_watch.h"     // ★ K27：首帧超时 / 静默无帧判据（纯逻辑，可单测）
#include "frame_buffer.h"    // R2-A-25：逐行拷贝前验证最后一行仍在 map 内
#include "ai_device_lease.h" // M22：预览与 AI 共用设备节点租约

#include <QPainter>
#include <QQuickWindow>
#include <QDateTime>
#include <QDebug>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>

// 首帧等待上限。IPC 在网、但地址写错 / 编码不是 H.264 时，管线会一直
// playing 却永不出帧 —— 界面不能就这么停在"正在连接…"，那和"卡死"没区别。
// ★ K27（2026-12-12）：数值已移到 frame_watch.h（kFirstFrameTimeoutSec），
//   与"静默无帧"阈值放在一起，避免两套超时散在两个文件里各改各的。
//   这里只保留原注释说明它当初为什么存在。

VideoView::VideoView(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    // 不做半透明合成：视频区背后就是一块纯黑 Rectangle，画不透明更快
    setOpaquePainting(true);
    setAntialiasing(false);
    // 裁切到自身边界：画面按"裁切填满"缩放，绘制区域可能超出 item
    // （QML 那边的 clip 也开着，这里是双保险 —— 漏一个就会溢出到相邻卡片上）
    setClip(true);

    m_tick.setInterval(33);          // ~30 Hz 取帧；实际以 appsink 的 15 fps 为准
    connect(&m_tick, &QTimer::timeout, this, [this] {
        bool has = false;
        {
            QMutexLocker lk(&m_mtx);
            has = m_fresh;
            m_fresh = false;
        }
        if (!has) return;
        // ★ 首帧一到就立刻撤掉遮罩，不等整秒结算。
        //   等整秒的话，画面已经出来了、遮罩还盖着最多 1 秒 —— 看上去就是
        //   "点了没反应"；截图/巡检抓到的也永远是遮罩那一版。
        if (!m_live)
            setStatus(testPattern()
                      ? QStringLiteral("测试画面（未接 IPC，彩条不是柜内监控）")
                      : QStringLiteral("实时"), true);
        update();
    });

    m_sec.setInterval(1000);
    connect(&m_sec, &QTimer::timeout, this, [this] {
        // fps 用"这一秒真到了几帧"算，不用管线的标称值：标称 15 但网络抖到 3，
        // 界面必须显示 3 —— 那样运维才知道该看码流还是该看线。
        int f = 0;
        {
            QMutexLocker lk(&m_mtx);
            f = m_frames;
            m_frames = 0;
            m_fps = f;
        }
        if (f > 0) {
            // 又出帧了：恢复失败计数；最后帧时间由 onNewSample 在锁内维护，
            // 这里不能借用它设置状态，否则 1 秒采样会把真实帧龄推迟 1 秒。
            m_restartForSilencePending = false;
            m_restartDelaySec = 5;
            m_reconnectFails  = 0;
            setStatus(testPattern()
                      ? QStringLiteral("测试画面（未接 IPC）%1 fps").arg(f)
                      : QStringLiteral("实时 %1 fps").arg(f), true);
        } else {
            // live 只说明上一秒是否有帧，不能用于判断是否曾出帧（K27）。
            qint64 age = -1;
            {
                QMutexLocker lk(&m_mtx);
                if (m_hasFrame && m_lastFrameMs > 0)
                    age = frame_watch::monotonicMs() - m_lastFrameMs;
            }
            if (age >= 0) {
                if (frame_watch::shouldShowStaleHint(true, age))
                    setStatus(QStringLiteral("画面 %1 秒未更新（等待新帧）").arg(age / 1000), false);
                else
                    setStatus(testPattern() ? QStringLiteral("测试画面（未接 IPC）暂停")
                                            : QStringLiteral("画面暂时中断，正在等待…"), false);
            } else if (firstFrameWaitMs() >= 0) {
                setStatus(testPattern() ? QStringLiteral("测试画面（未接 IPC）等待首帧")
                                        : QStringLiteral("正在连接…"), false);
            }
        }
        emit fpsChanged();
    });

    // ★ G-164（2026-12-10）：可取消的重连定时器（见头文件 m_restartTimer）。
    m_restartTimer.setSingleShot(true);
    connect(&m_restartTimer, &QTimer::timeout, this, [this] {
        m_restarting = false;
        buildPipeline();
    });

    m_busTimer.setInterval(200);
    connect(&m_busTimer, &QTimer::timeout, this, &VideoView::pollBus);
}

// ---- 实例登记表：抓图要按 RTSP 地址找到"正在预览的那一路" ----
// 为什么不在抓图时另开一路 RTSP：① 另起一路要多一份解码开销，且相机会话虽允许多路并发
// （2026-12-14 实测，"只有主/子两路"的旧结论已否），但没必要重复占用；
// ② 另起一路要重新建连、等关键帧，抓到的往往不是眼前这一帧；③ 慢（实测会撞 12s 超时）。
//
// ★ 线程约定（2026-11-02）：这张表同时被主线程（setSource / 析构）和后台线程
//   （AI 取帧）访问，QHash 不是线程安全的，裸指针也会悬空。所以：
//     - 所有增删查都持 m_registryMutex；
//     - 后台线程只走 frameForSource()/isPreviewing()，它们在同一把锁内完成"查 + 取帧"，
//       析构则持锁摘映射后才真正 teardown —— 拿不到"查到了但已经析构"的中间态。
static QMutex &registryMutex()
{
    static QMutex m;
    return m;
}

static QHash<QString, VideoView *> &videoRegistry()
{
    static QHash<QString, VideoView *> s;
    return s;
}

VideoView::~VideoView()
{
    {
        QMutexLocker lk(&registryMutex());
        if (!m_source.trimmed().isEmpty() && videoRegistry().value(m_source.trimmed()) == this)
            videoRegistry().remove(m_source.trimmed());
    }
    teardown();
}

VideoView *VideoView::instanceFor(const QString &source)
{
    const QString key = source.trimmed();
    if (key.isEmpty()) return nullptr;
    QMutexLocker lk(&registryMutex());
    return videoRegistry().value(key, nullptr);
}

bool VideoView::isRegistered(const QString &source)
{
    const QString key = source.trimmed();
    if (key.isEmpty()) return false;
    QMutexLocker lk(&registryMutex());
    return videoRegistry().contains(key);
}

bool VideoView::isPreviewing(const QString &source)
{
    const QString key = source.trimmed();
    if (key.isEmpty()) return false;
    QMutexLocker lk(&registryMutex());
    VideoView *vv = videoRegistry().value(key, nullptr);
    if (!vv) return false;
    QMutexLocker frameLk(&vv->m_mtx);
    return vv->m_hasFrame && vv->m_lastFrameMs > 0
        && frame_watch::mayReuseFrame(true, frame_watch::monotonicMs() - vv->m_lastFrameMs);
}

// 查表 + 取帧必须在同一把锁里：只返回指针的话，主线程可能在两步之间把页面销毁了。
QPair<QImage, bool> VideoView::reusableFrameForSource(const QString &source,
                                                      qint64 *capturedAtMs)
{
    if (capturedAtMs) *capturedAtMs = 0;
    const QString key = source.trimmed();
    if (key.isEmpty()) return {QImage(), false};
    QMutexLocker lk(&registryMutex());
    VideoView *vv = videoRegistry().value(key, nullptr);
    if (!vv) return {QImage(), false};
    // 锁内完成存在性、帧龄检查与深拷贝，避免页面/管线在检查后 teardown。
    QMutexLocker frameLk(&vv->m_mtx);
    if (!vv->m_hasFrame || vv->m_frame.isNull() || vv->m_lastFrameMs <= 0
        || !frame_watch::mayReuseFrame(true, frame_watch::monotonicMs() - vv->m_lastFrameMs))
        return {QImage(), false};
    if (capturedAtMs) *capturedAtMs = vv->m_lastFrameMs;
    return {vv->m_frame.copy(), true};
}

QImage VideoView::frameForSource(const QString &source)
{
    // 兼容旧调用方：无帧/超龄一律返回空图，不再把旧帧当"当前画面"。
    return reusableFrameForSource(source).first;
}

QImage VideoView::currentFrame() const
{
    QMutexLocker lk(&m_mtx);
    if (!m_hasFrame || m_frame.isNull() || m_lastFrameMs <= 0
        || !frame_watch::mayReuseFrame(true, frame_watch::monotonicMs() - m_lastFrameMs))
        return QImage();
    return m_frame.copy();          // 深拷贝：调用方在锁外写文件
}

qint64 VideoView::frameAgeMs() const
{
    QMutexLocker lk(&m_mtx);
    if (!m_hasFrame || m_lastFrameMs <= 0) return -1;
    return frame_watch::checkedFrameAge(true, frame_watch::monotonicMs() - m_lastFrameMs);
}

qint64 VideoView::firstFrameWaitMs() const
{
    QMutexLocker lk(&m_mtx);
    return m_firstFrameMs > 0 ? frame_watch::monotonicMs() - m_firstFrameMs : -1;
}

void VideoView::setSource(const QString &s)
{
    if (m_source == s) return;
    // 登记表跟着地址走：改地址后旧的映射必须摘掉，否则抓图会找到已经换了源的那个实例
    {
        QMutexLocker lk(&registryMutex());
        if (!m_source.trimmed().isEmpty() && videoRegistry().value(m_source.trimmed()) == this)
            videoRegistry().remove(m_source.trimmed());
        m_source = s;
        // ★ 这里**不登记**：登记表现在的语义是"这一刻真的在出帧"，
        //   由 buildPipeline() 建起管线时才登记、teardown() 停流时摘除。
    }
    emit sourceChanged();
    // 地址换了就地重连：不重连的话界面还停在旧流上，看着"改了没生效"
    if (m_tick.isActive()) {
        teardown();
        buildPipeline();
    }
}

void VideoView::setRotate(int deg)
{
    // 只归一化成 0/180：90/270 会让"裁切填满"的目标矩形宽高互换，
    // 目前没有这种装机场景（吸顶/倒装只需要翻转 180°），不做没验证过的支持。
    const int v = ((deg % 360) + 360) % 360;
    const int norm = (v == 180) ? 180 : 0;
    if (m_rotate == norm) return;
    m_rotate = norm;
    emit rotateChanged();
    update();
}

void VideoView::setStatus(const QString &s, bool live)
{
    const bool changed = (m_status != s) || (m_live != live);
    m_status = s;
    m_live   = live;
    if (changed) emit statusChanged();
}

void VideoView::start()
{
#ifdef DDCJ_HAVE_GST
    static bool inited = false;
    if (!inited) {
        // ★ 让 videoconvert/videoscale 走 RGA 硬件（RK 专有补丁），否则 1080p 的
        //   NV12→RGBA 软件转换把 CPU 吃满。2026-10-30 实测（6 秒内落帧数）：
        //     先RGBA后缩（原做法）  6 帧  ≈1.0 fps
        //     先缩NV12再转RGBA     11 帧  ≈1.8 fps
        //     先缩NV12 + RGA       86 帧  ≈14.3 fps  ← 摄像头本身 15fps，基本满帧
        //   必须在 gst_init / 建管线之前设，插件在实例化时读这个变量。
        if (!qEnvironmentVariableIsSet("GST_VIDEO_CONVERT_USE_RGA"))
            qputenv("GST_VIDEO_CONVERT_USE_RGA", "1");
        // argv 给空：gst_init 会去读真正的命令行参数，把 Qt 的 -qmljsdebugger
        // 之类当自己的选项会直接报错退出
        gst_init(nullptr, nullptr);
        inited = true;
    }
    if (!m_pipe) buildPipeline();
#else
    // 本机 WSL 没装 gstreamer dev 包。这里必须说清"是编进空实现了"，
    // 而不是"连不上 IPC" —— 否则会让人去查网线和摄像头。
    setStatus(QStringLiteral("本机编译未链接 GStreamer（板上才有），此画面不可用"), false);
    qWarning() << "[视频] 编译时没有 DDCJ_HAVE_GST：本机缺 gstreamer dev 包，"
                  "视频画面为空实现。板上有完整 dev 包，板上编译即可。";
#endif
}

void VideoView::stop()
{
    teardown();
    setStatus(QStringLiteral("已停止"), false);
}

void VideoView::teardown()
{
    // ★ 登记表语义 = "这一刻真的在预览"。停流就要摘掉。
    //   原来只在析构里摘 —— 页面改成常驻复用（切页不再销毁）后，离开视频页
    //   管线已停、登记还在，于是：
    //     · AiVision::startWarm() 以为"视频页正在预览" → 拒绝开预热流
    //       → 人脸认证/刷脸取不到画面（2026-11-02 用户报的就是这个）；
    //     · AiVision::grabFrame() 去取一个已经停掉的预览帧 → 永远拿到空。
    {
        QMutexLocker lk(&registryMutex());
        const QString key = m_source.trimmed();
        if (!key.isEmpty() && videoRegistry().value(key) == this)
            videoRegistry().remove(key);
    }
    m_tick.stop();
    m_sec.stop();
    m_busTimer.stop();
    // ★ G-164（2026-12-10）：停流/换源要取消已排定的重连，并复位重连态 ——
    //   否则换地址后那条旧定时器还会再拆一次刚建起来的管线（画面黑一下）。
    m_restartTimer.stop();
    m_restarting = false;
#ifdef DDCJ_HAVE_GST
    if (m_pipe) {
        // ★ G-083（2026-12-09）：置 NULL 是异步的，旧写法"set_state 后立即 unref"
        //   留下一个窗口：streaming 线程可能仍在跑、onNewSample 仍会回调并访问
        //   成员（m_mtx / m_frame / m_frames），与析构或重建叠加就是花屏/偶发崩溃。
        //   顺序：先断 new-sample 回调 → 置 NULL → 同步等 NULL 生效 → 才 unref。
        if (m_sink) {
            g_signal_handlers_disconnect_by_data(m_sink, this);
            gst_app_sink_set_emit_signals(GST_APP_SINK(m_sink), FALSE);
        }
        gst_element_set_state(m_pipe, GST_STATE_NULL);
        // 200ms 超时兜底：等不到也必须继续释放，不能把 GUI 线程永久卡住。
        gst_element_get_state(m_pipe, nullptr, nullptr, 200 * GST_MSECOND);
        if (m_sink) {                    // get_by_name 的引用，随管线一起释放
            gst_object_unref(m_sink);
            m_sink = nullptr;
        }
        gst_object_unref(m_pipe);
        m_pipe = nullptr;
    }
    if (m_bus) {
        gst_object_unref(m_bus);
        m_bus = nullptr;
    }
#endif
    if (m_deviceLease) {
        ai_device::deviceLeaseRegistry().release(m_deviceLease);
        m_deviceLease = 0;
    }
    {
        QMutexLocker lk(&m_mtx);
        m_frame = QImage();
        m_fresh = false;
        m_frames = 0;
        m_fps = 0;
        m_hasFrame = false;
        m_firstFrameMs = 0;
        m_lastFrameMs = 0;
        m_restartForSilencePending = false;
    }
    emit fpsChanged();
}

void VideoView::buildPipeline()
{
#ifdef DDCJ_HAVE_GST
    teardown();

    const QString device = aiframe::canonicalDeviceNode(m_source);
    if (!device.isEmpty()) {
        if (!ai_device::deviceLeaseRegistry().acquire(device, QStringLiteral("media-preview"),
                                                       &m_deviceLease)) {
            const QString owner = ai_device::deviceLeaseRegistry().ownerOf(device);
            setStatus(QStringLiteral("摄像头被%1占用，预览未启动")
                          .arg(owner == QStringLiteral("ai-warm") || owner == QStringLiteral("ai-cold")
                               ? QStringLiteral("智能识别") : QStringLiteral("其它媒体任务")), false);
            qWarning() << "[视频] 设备租约冲突:" << device << owner;
            return;
        }
    }

    // 允许整条管线被环境变量覆盖：现场 IPC 若用 H.265 / MJPEG，
    // rtph264depay 这条链就不对了，改代码重编不值当，给个出口。
    // ⚠ DDCJ_IPC_PIPE **仅供现场排障**（临时换 depay/解码链定位问题），不是部署配置项：
    //   它绕过了下面所有针对这颗 IPC 的调优（NV12 先缩后转、PAR=1/1、max-buffers=1…），
    //   配错的典型症状是"界面一直正在连接却没有任何报错"。
    // ★ G-212（2026-12-10）：覆盖管线做最低合法性校验 —— 必须含 appsink 且名字是 sink。
    //   否则 buildPipeline 里 gst_bin_get_by_name("sink") 拿不到节点，会静默"管线里没有
    //   appsink"（甚至更早的解析失败），把排障引入歧途。校验不过就告警并回退默认管线。
    QString pipe = qEnvironmentVariable("DDCJ_IPC_PIPE").trimmed();
    if (!pipe.isEmpty()
        && (!pipe.contains(QLatin1String("appsink"))
            || !pipe.contains(QLatin1String("name=sink")))) {
        qWarning() << "[视频] DDCJ_IPC_PIPE 缺少 appsink name=sink，已忽略该覆盖并回退默认管线"
                      "（该变量仅供排障，正确写法形如 … ! appsink name=sink max-buffers=1 drop=true sync=false）";
        pipe.clear();
    }
    if (pipe.isEmpty()) {
        if (m_source.trimmed().startsWith(QLatin1String("/dev/video"))) {
            // ★ 2026-12-09 / 审计 G-020：板载 MIPI（v4l2）预览。
            //   source 直接给 /dev/videoN（不带 rtsp:// 前缀）；testPattern() 只认空串，
            //   所以设备源不会被当成彩条。
            //   ⚠ /dev/video0 被 AI（AiVision 预热/取帧）独占：v4l2 通常单会话，
            //     AI 在跑时再开预览会报设备忙。二者不要同时开。
            //   与 RTSP 分支同一套 appsink 参数（max-buffers=1 drop=true sync=false）。
            pipe = QStringLiteral(
                "v4l2src device=\"%1\" io-mode=4 ! "
                "videoconvert ! videoscale ! "
                "video/x-raw,format=NV12,width=640,pixel-aspect-ratio=1/1 ! "
                "videoconvert ! video/x-raw,format=RGBA ! "
                "appsink name=sink max-buffers=1 drop=true sync=false").arg(m_source);
        } else if (testPattern()) {
            // 彩条：is-live 让它按实时节奏出帧（不加会拼命快跑，帧率统计失真）
            pipe = QStringLiteral(
                "videotestsrc is-live=true pattern=smpte ! "
                "video/x-raw,width=640,height=360,framerate=15/1 ! "
                "videoconvert ! video/x-raw,format=RGBA ! "
                "appsink name=sink max-buffers=1 drop=true sync=false");
        } else {
            // ★ max-buffers=1 drop=true sync=false 三个都不能省：
            //   - max-buffers=1 + drop：只留最新一帧。监控要的是"现在"，不是
            //     完整帧序；不设的话网络一抖就积压出几秒延迟，人看到的画面
            //     比现场晚半拍 —— 排查故障时这半拍会直接误导判断。
            //   - sync=false：不按时间戳等待，随到随出。
            // ★ location 用引号包住：URL 里的 ! 会被 gst_parse_launch 当分隔符。
            // ★ 用 decodebin 而不是写死 rtph264depay！h264parse：
            //   2026-10-30 接第一颗真 IPC 时踩到——那颗推的是 **H.265**，
            //   写死 H.264 的链路直接 not-negotiated，界面一片黑，
            //   而 gst-launch 手撸 rtph265depay 又能出图，很容易误判成"Qt 的问题"。
            //   decodebin 会按 RTP caps 自动选 depay/parse/decoder，
            //   在 RK 平台上会自动落到 mppvideodec（硬解），H.264/H.265 都吃。
            // ★ 顺序很重要：先在 **NV12** 上缩到 640×360，再转 RGBA。
            //   反过来（先转 RGBA 再缩）等于每帧都要转换 1920×1080×4 字节，
            //   2026-10-30 实测只有 1.0 fps，界面卡成幻灯片；这个顺序 + RGA 能到 14.3 fps。
            // ★ pixel-aspect-ratio=1/1 不能省（同日实测）：
            //   只写 width=640 时，videoscale 会"保持显示比例"但**不改像素数**——
            //   1920×1080 的流被输出成 640×1080 + PAR=3/1。QPainter 不管 PAR，
            //   照着 640×1080 画，画面就被横向压扁成局部特写。
            //   把 PAR 钉成 1/1，videoscale 才会真缩成 640×360。
            pipe = QStringLiteral(
                "rtspsrc location=\"%1\" latency=200 ! "
                "decodebin ! "
                "videoscale ! "
                "video/x-raw,format=NV12,width=640,pixel-aspect-ratio=1/1 ! "
                "videoconvert ! video/x-raw,format=RGBA ! "
                "appsink name=sink max-buffers=1 drop=true sync=false").arg(m_source);
        }
    }

    GError *err = nullptr;
    m_testMode = testPattern();
    m_logged   = false;
    m_pipe = gst_parse_launch(pipe.toUtf8().constData(), &err);
    if (!m_pipe) {
        const QString why = err ? QString::fromUtf8(err->message) : QStringLiteral("未知错误");
        if (err) g_error_free(err);
        setStatus(QStringLiteral("管线建不起来：%1").arg(why), false);
        qWarning() << "[视频] gst_parse_launch 失败:" << why;
        teardown(); // 同时释放已取得的设备租约，失败重试不能永久占用节点
        return;
    }
    if (err) { g_error_free(err); err = nullptr; }   // 有 warning 级错误但管线建成了

    m_sink = gst_bin_get_by_name(GST_BIN(m_pipe), "sink");
    if (!m_sink) {
        setStatus(QStringLiteral("管线里没有 appsink"), false);
        teardown();
        return;
    }
    gst_app_sink_set_emit_signals(GST_APP_SINK(m_sink), TRUE);
    g_signal_connect(m_sink, "new-sample", G_CALLBACK(&VideoView::onNewSample), this);

    m_bus = gst_element_get_bus(m_pipe);

    const GstStateChangeReturn rc = gst_element_set_state(m_pipe, GST_STATE_PLAYING);
    if (rc == GST_STATE_CHANGE_FAILURE) {
        setStatus(QStringLiteral("管线起不来（set_state 失败）"), false);
        qWarning() << "[视频] set_state(PLAYING) 失败";
        teardown();
        return;
    }

    setStatus(testPattern()
              ? QStringLiteral("测试画面（未接 IPC，彩条不是柜内监控）")
              : (m_reconnectFails > 0
                 ? QStringLiteral("无信号：正在重连…")     // G-086：退避期间文案稳定，不闪变
                 : QStringLiteral("正在连接…")), false);
    {
        QMutexLocker lk(&m_mtx);
        m_firstFrameMs = frame_watch::monotonicMs();  // 首帧超时从这一刻算（单调）
    }
    qInfo() << "[视频]"
            << (testPattern() ? "彩条（未配置 IPC）"
                              : (m_source.startsWith(QLatin1String("/dev/video")) ? "V4L2" : "RTSP"))
            // ★ 2026-12-09 / 审计 G-029：rtsp://user:pwd@ip 不能明文进 run.log
            << (testPattern() ? QString() : LogSys::sanitizeUrl(m_source));

    m_tick.start();
    m_sec.start();
    m_busTimer.start();

    // 管线真的在 PLAYING 了，这时才登记"正在预览"（见 teardown 里的说明）
    {
        QMutexLocker lk(&registryMutex());
        const QString key = m_source.trimmed();
        if (!key.isEmpty()) videoRegistry().insert(key, this);
    }
#endif
}

#ifdef DDCJ_HAVE_GST
GstFlowReturn VideoView::onNewSample(GstAppSink *sink, gpointer self)
{
    // ★ 这个函数跑在 GStreamer 的 streaming 线程里，不是 GUI 线程。
    //   只做"把帧拷进共享槽 + 置标记"，绝不碰任何 QQuickItem / QWidget，
    //   否则就是随机的崩溃或花屏。
    auto *v = static_cast<VideoView *>(self);
    GstSample *s = gst_app_sink_pull_sample(sink);
    if (!s) return GST_FLOW_ERROR;

    GstCaps   *caps = gst_sample_get_caps(s);
    GstBuffer *buf  = gst_sample_get_buffer(s);
    int w = 0, h = 0;
    GstVideoInfo vinfo;
    bool haveInfo = false;
    if (caps) {
        GstStructure *st = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(st, "width",  &w);
        gst_structure_get_int(st, "height", &h);
        // ★ G-084（2026-12-09）：行距从 caps 的 GstVideoInfo 读，不能按 w*4 硬算。
        //   RGA / videoconvert 可能输出带行对齐 padding 的帧，硬算会让整体错位
        //   成花屏/斜纹。取不到（非 video/x-raw）时退回 w*4，每进程只告警一次。
        if (gst_structure_has_name(st, "video/x-raw")
            && gst_video_info_from_caps(&vinfo, caps)
            && GST_VIDEO_INFO_N_PLANES(&vinfo) > 0)
            haveInfo = true;
    }

    GstMapInfo map;
    if (w > 0 && h > 0 && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        constexpr int kBytesPerPixel = 4;       // 管线显式要了 RGBA
        if (qint64(w) * kBytesPerPixel > 0x7fffffffLL) {
            gst_buffer_unmap(buf, &map);
            gst_sample_unref(s);
            return GST_FLOW_ERROR;
        }
        int stride = w * kBytesPerPixel;
        gsize offset = 0;
        if (haveInfo) {
            const gint s = GST_VIDEO_INFO_PLANE_STRIDE(&vinfo, 0);
            const gsize o = GST_VIDEO_INFO_PLANE_OFFSET(&vinfo, 0);
            if (s > 0 && o < map.size) {        // 防御：info 与缓冲区对不上就回退
                stride = s;
                offset = o;
            }
        } else {
            static QAtomicInt warned;
            if (!warned.fetchAndStoreOrdered(1))
                qWarning() << "[视频] caps 取不到 GstVideoInfo，回退按 w*4 估算 stride；"
                              "若花屏请检查 appsink caps 是否为 video/x-raw";
        }
        {
            QMutexLocker lk(&v->m_mtx);
            if (!v->m_logged) {
                v->m_logged = true;
                // 首帧只打一条：这是"管线真的出画面了"的唯一硬证据，
                // 界面上的 fps 是推算的，这条是 GStreamer 亲口说的。
                qInfo() << "[视频] 首帧" << w << "x" << h
                        << (v->m_testMode ? "（彩条）" : "（RTSP）");
            }
            // 尺寸没变就复用同一块内存：每帧新建一张 640×360 的 QImage
            // 就是每秒十几次 ~900 KB 的分配，压测里会被误判成内存泄漏。
            if (v->m_frame.size() != QSize(w, h) || v->m_frame.format() != QImage::Format_RGBA8888)
                v->m_frame = QImage(w, h, QImage::Format_RGBA8888);
            // 目标每行最多只写 QImage 自己的行距；source 行距可能更大（padding），
            // 逐行按真实 stride 取源、按 dst 行距落盘。
            if (v->m_frame.isNull()) {
                gst_buffer_unmap(buf, &map);
                gst_sample_unref(s);
                return GST_FLOW_ERROR;
            }
            const auto plan = frame_buffer::planCopy(
                w, h, stride, v->m_frame.bytesPerLine(), qint64(offset), qint64(map.size));
            if (!plan.valid) {
                qWarning() << "[视频] 拒绝截断/越界帧缓冲：size" << qint64(map.size)
                           << "offset" << qint64(offset) << "stride" << stride
                           << "尺寸" << w << "x" << h;
                gst_buffer_unmap(buf, &map);
                gst_sample_unref(s);
                return GST_FLOW_ERROR;
            }
            for (int y = 0; y < h; ++y)
                memcpy(v->m_frame.scanLine(y),
                       map.data + plan.offset + qint64(y) * plan.stride, size_t(plan.rowBytes));
            v->m_fresh = true;
            ++v->m_frames;
            // K27：帧时间戳必须在写入帧的同锁区更新，保证"新图+新时戳"原子可见。
            v->m_hasFrame = true;
            v->m_firstFrameMs = 0;
            v->m_lastFrameMs = frame_watch::monotonicMs();
        }
        gst_buffer_unmap(buf, &map);
    }
    gst_sample_unref(s);
    return GST_FLOW_OK;
}
#else
// 无 GStreamer 时不需要回调，占位以免 g_signal_connect 的引用出错
#endif

void VideoView::pollBus()
{
#ifdef DDCJ_HAVE_GST
    if (!m_bus || !m_pipe) return;
    GstMessage *msg = gst_bus_pop_filtered(
        m_bus, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    if (!msg) {
        qint64 age = -1;
        bool has = false;
        {
            QMutexLocker lk(&m_mtx);
            has = m_hasFrame && m_lastFrameMs > 0;
            if (has) age = frame_watch::monotonicMs() - m_lastFrameMs;
        }
        const qint64 waitMs = firstFrameWaitMs();
        // 没消息也可能只是"没画面"：超过阈值就如实报无信号，别一直写"正在连接"
        // ★ 第二轮审计 K27 / R2-M-21（2026-12-12）：这里原来只判**首帧**超时
        //   （`m_waitSince > 0`）。而 m_waitSince 在收到首帧时就归 0 了 ——
        //   于是"首帧到了、之后 IPC 静默不推帧"这条路**完全没人管**：
        //   不重建、不报错，画面永远停在最后一帧，而界面上看不出是旧图。
        //   现在两种情况分开判（判据在 frame_watch.h）：
        //     · 首帧超时 → 指向地址/编码（从来没通）
        //     · 静默无帧 → 指向链路抖动（通过、但又不推了）
        if (frame_watch::shouldReportFirstFrameTimeout(has, waitMs)) {
            {
                QMutexLocker lk(&m_mtx);
                m_firstFrameMs = 0;
            }
            setStatus(QStringLiteral("无信号：%1 秒内没有画面（IPC 不可达 / 地址不对 / "
                                     "编码不是 H.264，可用 DDCJ_IPC_PIPE 换管线）")
                      .arg(frame_watch::kFirstFrameTimeoutSec), false);
            qWarning() << "[视频] 首帧超时：" << LogSys::sanitizeUrl(m_source);   // G-029：凭据脱敏
            // 重建一次：IPC 重启后旧管线的 socket 已经死了，不重建就永远黑
            scheduleRestart();
        } else if (!m_restartForSilencePending
                   && frame_watch::shouldReportSilentGap(has, age)) {
            // ★ K27：已经出过帧但静默超阈值 → 画面是旧的，必须重建而不是继续显示。
            //   文案刻意点明"画面已过期"，因为这是最误导人的情况：
            //   画面上有画面，看着一切正常，实际是几分钟前的。
            m_restartForSilencePending = true;
            const qint64 ageSec = age / 1000;
            setStatus(QStringLiteral("画面已过期：%1 秒未收到新帧，正在重建管线"
                                     "（链路抖动 / IPC 卡死 / 丢包）").arg(ageSec), false);
            qWarning() << "[视频] 静默无帧" << ageSec << "秒，重建管线:"
                       << LogSys::sanitizeUrl(m_source);
            scheduleRestart();
        } else if (frame_watch::shouldShowStaleHint(has, age)) {
            // 还没到重建阈值，但画面已经在变旧 —— 先如实提示，别等到 20 秒。
            //   与"重建"分开：抖动几秒就重建会反复打断画面。
            const qint64 ageSec = age / 1000;
            setStatus(QStringLiteral("画面 %1 秒未更新（等待新帧）").arg(ageSec), false);
        }
        return;
    }

    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = nullptr;
        gchar  *dbg = nullptr;
        gst_message_parse_error(msg, &err, &dbg);
        const QString why = err ? QString::fromUtf8(err->message) : QStringLiteral("未知");
        if (err) g_error_free(err);
        g_free(dbg);
        qWarning() << "[视频] 管线错误:" << why;
        setStatus(QStringLiteral("无信号：%1").arg(why), false);
    } else {
        qInfo() << "[视频] 管线 EOS（流结束了）";
        setStatus(QStringLiteral("流已结束（EOS）"), false);
    }
    gst_message_unref(msg);

    // 出错就重连。★ 2026-12-09 / G-086：改成指数退避（原来固定 5 秒无限重建）。
    //   不重连的话 IPC 一重启画面就永久黑；但固定 5 秒在长期掉线时会把日志/CPU 打满。
    scheduleRestart();
#endif
}

// ★ 2026-12-09 / 审计 G-086：RTSP 断流重连 —— 指数退避 5→10→20→30→60 封顶；
//   连续失败每 5 次才打一条日志（原来每轮一条，run.log 7×24 会持续膨胀）。
//   出帧成功时把退避/计数归零（见 fps 结算处）。
void VideoView::scheduleRestart()
{
    if (m_restarting) return;
    m_restarting = true;
    const int delay = m_restartDelaySec;
    m_restartDelaySec = qMin(60, m_restartDelaySec * 2);
    ++m_reconnectFails;
    if (m_reconnectFails == 1 || m_reconnectFails % 5 == 0)
        qWarning() << "[视频] 第" << m_reconnectFails << "次重连（" << delay
                   << "秒后重试）:" << LogSys::sanitizeUrl(m_source);
    // ★ G-164（2026-12-10）：改用成员定时器而不是 QTimer::singleShot ——
    //   teardown（换源/停流）能取消这一枪，避免"新流刚起、5 秒后又被重建"。
    m_restartTimer.start(delay * 1000);
}

void VideoView::paint(QPainter *p)
{
    // ★ 为什么从 QSGSimpleTextureNode 换成 QQuickPaintedItem（2026-10-30 实测）
    //   原来的 updatePaintNode 每帧 window()->createTextureFromImage() 再
    //   node->setTexture()（节点 ownsTexture），在 QT_QUICK_BACKEND=software 下
    //   稳定崩在 QSGSimpleTextureNode::setTexture+0x70，catchsegv 栈：
    //     QSGSimpleTextureNode::setTexture ← ddcj_terminal ← updateDirtyNode
    //   换成 QQuickPaintedItem 后由 QPainter 直接画 QImage，软件后端原生支持，
    //   完全不碰 QSGTexture 的创建/释放，这条崩溃路径彻底消失。
    //
    // ★ 画面在 m_mtx 保护下直接画，不做 QImage 深拷贝：
    //   640×360 RGBA 一张 900 KB，每帧 copy 一次就是每秒十几次大块分配；
    //   而 streaming 线程写帧也只需要等这一次 drawImage（几毫秒），代价更小。
    //
    // ★ G-200（2026-12-10）——**先记录、暂不实施**：锁内 drawImage（含
    //   SmoothPixmapTransform 软件缩放）会持有 m_mtx 数毫秒，streaming 线程的
    //   onNewSample 只能等这把锁 —— 单路时无感，但"双路预览 + AI 取帧"并存时
    //   锁等待叠加，真板实测若出现掉帧再改。
    //   候选方案：双缓冲交换 —— streaming 线程写 back 缓冲，GUI 线程在锁内只做
    //   指针交换（swap），drawImage 移到锁外画 front 缓冲；代价是每帧多一张
    //   900 KB 的常驻 QImage（双路 ≈1.8 MB），且 teardown/换源要多清一块。
    //   现在不值得为未实测的掉帧付这份内存与生命周期复杂度。
    QMutexLocker lk(&m_mtx);
    if (m_frame.isNull())
        return;                     // 没帧就不画，QML 那层"无信号"遮罩会显示

    // ★ 保持宽高比并按"裁切填满"缩放。直接铺满会把 640×360 拉成卡片那个
    //   又宽又扁的形状 —— 彩条看着不明显，但真实柜内画面被横向拉扁后
    //   人脸/仪表都会变形，比例不对就是一眼假。
    //   用 Crop 而不是 Fit：监控画面宁可切掉边缘，也不要两侧留黑边。
    const QRectF br = boundingRect();
    const qreal s = qMax(br.width() / m_frame.width(), br.height() / m_frame.height());
    const QSizeF sz(m_frame.width() * s, m_frame.height() * s);
    const QRectF target((br.width() - sz.width()) / 2.0,
                        (br.height() - sz.height()) / 2.0,
                        sz.width(), sz.height());
    // SmoothPixmapTransform：缩小时不做平滑会有明显锯齿，人脸尤其糊
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    if (m_rotate == 180) {
        // 绕 item 中心转 180°。target 是以 br 中心为基准算出来的居中矩形，
        // 旋转后仍然落在同一个 target 上，所以裁切逻辑不用改。
        p->save();
        p->translate(br.center());
        p->rotate(180.0);
        p->translate(-br.center());
        p->drawImage(target, m_frame);
        p->restore();
    } else {
        p->drawImage(target, m_frame);
    }
}
