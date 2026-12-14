#ifndef VIDEOVIEW_H
#define VIDEOVIEW_H

// ============================================================
// 视频监控画面（柜内 IPC 实时预览）
//
// 为什么不用 QtMultimedia / qmlglsink：
//   板上没有 libQt5GStreamer*（qmlglsink 那个 QML 插件），但 GStreamer 本体
//   **是齐的** —— libgstreamer-1.0.so / libgstapp-1.0.so / gst.h / pkg-config
//   / appsink / rtspsrc / mppvideodec 全在（2026-10-28 在板上实测）。
//   所以不走"往 QML 塞一个 VideoOutput"，改成自己把解码后的帧画到
//   QQuickPaintedItem 上：appsink 出帧 → QImage → QPainter::drawImage。
//   这条路不依赖任何 Qt 的 GStreamer 封装，也不需要 qmlglsink。
//
// 为什么必须在**板上**编译才有画面：本机 WSL 没装 gstreamer dev 包。
//   没装时本文件退化成空实现（status 直接说明原因），
//   不能因为本机缺库就让整个工程编不过 —— 那会挡住别的功能开发。
//
// 没接 IPC 时：走 videotestsrc 彩条。这是**测试画面**，不是柜内监控，
//   界面必须标出来（和录像那条路一个口径：假数据一律要标或关掉）。
//   ★ 不要因为"彩条看着像画面"就把它当已接入的证据。
// ============================================================

#include <QQuickPaintedItem>
#include <QImage>
#include <QMutex>
#include <QTimer>
#include <QString>
#include <QUrl>
#include <QPair>

class QPainter;

#ifdef DDCJ_HAVE_GST
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>   // ★ G-084（2026-12-09）：GstVideoInfo / PLANE_STRIDE
#endif

class VideoView : public QQuickPaintedItem
{
    Q_OBJECT
    // RTSP 地址；空 = 没有 IPC，走彩条（testPattern 自动为 true）
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    // 是不是在看测试画面（QML 据此显示"测试画面"角标，别让彩条冒充监控）
    Q_PROPERTY(bool testPattern READ testPattern NOTIFY statusChanged)
    // 人话状态：正在连接 / 实时 / 无信号（原因）
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    // 有没有新鲜帧（QML 用它决定要不要盖"无信号"这层遮罩）
    Q_PROPERTY(bool live READ live NOTIFY statusChanged)
    // 实测帧率（用来看管线是不是跑得动，不是设计值）
    Q_PROPERTY(int fps READ fps NOTIFY fpsChanged)
    // 画面旋转，只支持 0 / 180。吸顶或倒装的柜内摄像头需要翻转 180°，
    // 与其让人爬到柜顶去拧摄像头，不如软件翻转（2026-10-30 现场要求）。
    Q_PROPERTY(int rotate READ rotate WRITE setRotate NOTIFY rotateChanged)

public:
    explicit VideoView(QQuickItem *parent = nullptr);
    ~VideoView() override;

    QString source() const { return m_source; }
    void setSource(const QString &s);
    bool    testPattern() const { return m_source.trimmed().isEmpty(); }
    QString status() const { return m_status; }
    bool    live() const { return m_live; }
    int     fps() const { return m_fps; }
    int     rotate() const { return m_rotate; }
    void    setRotate(int deg);

    Q_INVOKABLE void start();
    Q_INVOKABLE void stop();

    // 抓图用：取"当前正在显示的这一帧"（还没出帧就返回空 QImage）。
    // ★ 返回深拷贝：调用方会在锁外写文件，浅拷贝会和 streaming 线程抢同一块缓冲。
    QImage currentFrame() const;
    // K27：返回 (帧, 是否仍在帧龄上限内)。后台线程经登记表锁调用，安全取帧。
    static QPair<QImage, bool> reusableFrameForSource(const QString &source,
                                                      qint64 *capturedAtMs = nullptr);
    qint64 frameAgeMs() const;
    // 按 RTSP 地址找正在预览的实例（抓图走这条路，不再另开一路 RTSP——
    // 摄像头对同时会话数有限制，而且"抓图"本来就该抓眼前这一帧）。
    // ★ 返回的是裸指针：**只能在主线程用**。页面销毁（StackView.replace）会让它悬空。
    static VideoView *instanceFor(const QString &source);
    // ★ 后台线程（AI 取帧）只能用下面两个：内部持登记表锁，析构也持同一把锁摘除映射，
    //   所以既不会撞 QHash 的读写，也不会拿到已析构的对象（2026-11-02 加）。
    static QImage frameForSource(const QString &source);
    static bool   isPreviewing(const QString &source);
    // K27：注册但无帧/超龄也返回 true，供 AI/抓图拒绝另开第三路 RTSP。
    static bool   isRegistered(const QString &source);

signals:
    void sourceChanged();
    void statusChanged();
    void fpsChanged();
    void rotateChanged();

protected:
    // ★ 用 QQuickPaintedItem 的 paint()，不再自己搭 QSG 节点：
    //   原先走 updatePaintNode + QSGSimpleTextureNode，在
    //   QT_QUICK_BACKEND=software 下每帧 createTextureFromImage + ownsTexture
    //   释放旧纹理，会稳定崩在 QSGSimpleTextureNode::setTexture（catchsegv 栈可证）。
    //   QQuickPaintedItem 是 Qt 官方支持的"把 QImage 画上去"的方式，
    //   软件后端原生走 QPainter，不碰纹理生命周期。
    void paint(QPainter *p) override;

private:
    void        setStatus(const QString &s, bool live);
    void        buildPipeline();
    void        teardown();
    void        pollBus();
    qint64      firstFrameWaitMs() const;
    void        scheduleRestart();     // G-086：指数退避重连（5→60s 封顶）

#ifdef DDCJ_HAVE_GST
    static GstFlowReturn onNewSample(GstAppSink *sink, gpointer self);
    GstElement *m_pipe     = nullptr;
    GstElement *m_sink     = nullptr;
    GstBus     *m_bus      = nullptr;
#endif

    QString  m_source;
    QString  m_status   = QStringLiteral("未开始");
    bool     m_live     = false;
    // 建管线时定下的"是不是彩条"。★ 回调在 streaming 线程，那里不能读
    // m_source（QString 隐式共享，跨线程读有竞态），所以缓存成一个 bool。
    bool     m_testMode = true;
    bool     m_logged   = false;      // 首帧日志只打一条
    // ★ G-162（2026-12-10）：m_fps 由 m_sec 结算（持 m_mtx 写），而 fps() 的 Q_PROPERTY
    //   读在 GUI 线程、无锁。单写多读、对齐 32 位读在 aarch64 上是原子的 —— 接受这条
    //   无锁读约定；若将来允许多线程写或换平台，改 QAtomicInteger。
    int      m_fps      = 0;
    int      m_frames   = 0;          // 本秒内累计帧数（算 fps）
    // 帧交换：GStreamer 的 streaming 线程写、GUI 线程读，必须加锁。
    // ★ 复用同一个 QImage，只在尺寸变化时重新分配 —— 每帧 new 一张 640×360
    //   就是每秒 15 次 ~900 KB 的分配/释放，匿名页会一直抖（压测里看到的内存
    //   增长有一部分就是这类"看着像泄漏的碎片"）。
    // mutable：currentFrame() 是 const 方法但也要取锁（抓图在 GUI 线程读、streaming 线程写）
    mutable QMutex   m_mtx;
    QImage   m_frame;
    bool     m_fresh    = false;
    int      m_rotate   = 0;          // 0 或 180（paint 里绕中心转，裁切矩形不变）
    QTimer   m_tick;                  // GUI 侧 33 ms 取帧 → update()
    QTimer   m_sec;                   // 1 s 结算 fps
    QTimer   m_busTimer;              // 轮询 bus（不用 bus watch 线程，少一个线程）
    // ★ G-164（2026-12-10）：可取消的重连定时器。原来 scheduleRestart 用
    //   QTimer::singleShot，teardown（换源/停流）无法取消已排定的那一枪 ——
    //   换地址后新流刚起，5 秒后旧定时器又把管线拆了重建一次（画面黑一下）。
    QTimer   m_restartTimer;
    bool     m_restarting = false;
    // ★ 2026-12-09 / 审计 G-086：重连退避（5→10→20→30→60 封顶）与连续失败计数（日志降频）
    int      m_restartDelaySec = 5;
    int      m_reconnectFails  = 0;
    // K27：首帧等待起点与最后帧均使用单调时钟。m_live 无帧 1 秒即变 false，
    // 不能拿它判断"是否曾出帧"或"最后帧多久没更新"。时间戳的读/写都在 m_mtx 内。
    quint64  m_deviceLease = 0;       // M22：V4L2 canonical 节点租约，RTSP/彩条为 0
    qint64   m_firstFrameMs = 0;       // >0 表示正在等首帧；hasFrame 后归 0
    qint64   m_lastFrameMs = 0;        // streaming 线程写入真实新帧时更新
    bool     m_hasFrame = false;        // 当前管线是否真正收到过至少一帧
    bool     m_restartForSilencePending = false;   // 已就静默问题排过重建，避免重复排
};

#endif // VIDEOVIEW_H
