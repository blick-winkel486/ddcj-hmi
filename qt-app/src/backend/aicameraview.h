#ifndef AICAMERAVIEW_H
#define AICAMERAVIEW_H

// ============================================================
// MIPI 摄像头的实时取景（人脸录入 / 刷脸授权弹层用）
// ------------------------------------------------------------
// 为什么不用 CameraPreview 原来的 image://aiface/live?<时间戳>：
//   每 500ms 换一次 URL → Qt 每次重新异步加载 → status 回 Loading
//   → "加载中…"一闪、画面一顿；还要 480×480 缩放 + 软件渲染。
//
// 这里照 VideoView 的成熟做法（QQuickPaintedItem + 33ms tick + paint），
// 只是源换成 AiVision::lastFrame()（MIPI/v4l2 或 IPC 都走它）：
//   无 URL 变换、无图片解码、无额外缩放，帧到了就 drawImage。
//
// 线程：AiVision::lastFrame() 内部有锁，这里只在主线程读，安全。
// ============================================================

#include <QQuickPaintedItem>
#include <QImage>
#include <QTimer>
#include <QString>


class AiCameraView : public QQuickPaintedItem
{
    Q_OBJECT
    // 有没有鲜活帧（QML 用它判断"能不能点采集"）
    Q_PROPERTY(bool live READ live NOTIFY stateChanged)
    // 实测帧率，方便现场判断"是 15fps 还是 2fps"
    Q_PROPERTY(int fps READ fps NOTIFY fpsChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    // 画面旋转，只支持 0 / 180（吸顶/倒装场景）
    Q_PROPERTY(int rotate READ rotate WRITE setRotate NOTIFY rotateChanged)

public:
    explicit AiCameraView(QQuickItem *parent = nullptr);
    ~AiCameraView() override;

    bool    live() const { return m_live; }
    int     fps() const { return m_fps; }
    QString status() const { return m_status; }
    int     rotate() const { return m_rotate; }
    void    setRotate(int deg);

    // 抓"眼前这一帧"（录入采集时用），没帧返回空
    QImage currentFrame() const;

protected:
    void paint(QPainter *p) override;

signals:
    void stateChanged();
    void fpsChanged();
    void rotateChanged();

private:
    void tick();
    // ★ 2026-12-14：取景自己申请/释放预热流引用（8 fps 档）。
    //   原来靠弹层 onOpened 调 faceWarmStart()，但板上实测弹层打开后预热流仍是
    //   2 fps（日志里没有 8 fps 请求）—— 取景只有 1~3 帧/秒，观感就是"卡"。
    //   让"需要画面的组件"自己表达需求，比依赖某个弹层有没有记得调更可靠。
    void updateWarm();

    QTimer  m_tick;      // 33 ms 取帧
    QTimer  m_sec;       // 1 s 结算 fps
    QImage  m_frame;
    qint64  m_lastFrameAt = 0;   // K27：真实新画面的单调毫秒时戳；重复 cacheKey 不刷新
    bool    m_live    = false;
    int     m_fps     = 0;
    int     m_frames  = 0;
    int     m_rotate  = 0;
    QString m_status  = QStringLiteral("等待摄像头画面");
    // ★ 2026-12-14：取景性能统计（DDCJ_PREVIEW_STATS=1 才打日志）。
    //   现场反馈"取景卡"，但卡在"帧率不够"还是"主线程被解码拖住"是两回事，
    //   先量再改 —— 每秒输出一次 ticks/null/单次耗时。
    bool    m_stats   = false;
    int     m_ticks   = 0;
    int     m_nulls   = 0;
    qint64  m_workSumMs = 0;
    qint64  m_workMaxMs = 0;
    quint64 m_warmHandle = 0;   // 预热流引用句柄（可见时持有，隐藏时释放）
};

#endif // AICAMERAVIEW_H
