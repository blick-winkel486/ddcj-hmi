#include "aicameraview.h"
#include "aivision.h"
#include "frame_watch.h"

#include <QPainter>
#include <QDebug>
#include <QElapsedTimer>
#include <QTransform>

namespace {
// 与 FaceService 同档：8 fps 是"顺"与"曝光不被压太短"的折中（见 face_service.cpp 注释）
constexpr int kPreviewWarmFps = 8;
}

AiCameraView::AiCameraView(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setFlag(QQuickItem::ItemHasContents, true);
    m_stats = qEnvironmentVariableIntValue("DDCJ_PREVIEW_STATS") == 1;
    connect(this, &QQuickItem::visibleChanged, this, [this] { updateWarm(); });
    updateWarm();

    // 取景刷新与预热流帧率对齐（15fps → 66ms）；无新帧时 tick 会直接 return，不空转重绘
    m_tick.setInterval(66);
    connect(&m_tick, &QTimer::timeout, this, &AiCameraView::tick);
    m_tick.start();

    m_sec.setInterval(1000);
    connect(&m_sec, &QTimer::timeout, this, [this]() {
        m_fps = m_frames;
        m_frames = 0;
        emit fpsChanged();
        // ★ 2026-12-14：取景统计（仅供诊断，DDCJ_PREVIEW_STATS=1 才开）
        if (m_stats && isVisible()) {
            qInfo().noquote()
                << QStringLiteral("[取景统计] fps=%1 ticks=%2 null=%3 单次均=%4ms 最大=%5ms 帧尺寸=%6x%7")
                       .arg(m_fps).arg(m_ticks).arg(m_nulls)
                       .arg(m_ticks > 0 ? m_workSumMs / m_ticks : 0)
                       .arg(m_workMaxMs)
                       .arg(m_frame.width()).arg(m_frame.height());
        }
        m_ticks = 0; m_nulls = 0; m_workSumMs = 0; m_workMaxMs = 0;
    });
    m_sec.start();
}

AiCameraView::~AiCameraView()
{
    // 组件销毁也要把引用还回去，否则预热流会一直跑在 8 fps（设备/CPU 白占）
    if (m_warmHandle) AiVision::stopWarmHandle(m_warmHandle);
}

void AiCameraView::updateWarm()
{
    const QString src = qEnvironmentVariable("DDCJ_AI_SOURCE");
    if (isVisible()) {
        if (m_warmHandle == 0) {
            m_warmHandle = AiVision::startWarmHandle(src, kPreviewWarmFps);
            qInfo() << "[取景] 预览可见 → 申请预热流" << kPreviewWarmFps << "fps，句柄=" << m_warmHandle;
        }
    } else if (m_warmHandle) {
        AiVision::stopWarmHandle(m_warmHandle);
        m_warmHandle = 0;
        qInfo() << "[取景] 预览隐藏 → 释放预热流引用";
    }
}

void AiCameraView::setRotate(int deg)
{
    const int v = (deg == 180) ? 180 : 0;
    if (v == m_rotate) return;
    m_rotate = v;
    emit rotateChanged();
    update();
}

QImage AiCameraView::currentFrame() const
{
    return m_frame;                         // QImage 隐式共享，调用方要改会 detach
}

void AiCameraView::tick()
{
    // ★ 2026-12-09：弹层关掉 / 页面切走时 isVisible() 会变 false（父项不可见也算），
    //   这里直接不取帧、不 update —— 否则弹层关了，摄像头还在被 33ms 一直拉帧。
    //   定时器本身空转，开销可忽略（一次 bool 判断）。
    if (!isVisible()) return;

    // ★ 2026-12-09：原来只读 lastFrame()，但 g_lastFrame 只在 grabFrame() 里更新 →
    //   取景停在上一帧（v11 实测"视频卡死"）。这里在"有可复用帧"（预热流在跑 /
    //   视频页开着）时主动 grabFrame()：读 jpg 或内存拷贝，非阻塞，不会冷抓。
    // ★ 2026-12-14：取景按**显示尺寸**取帧（原来按 640×1080 全尺寸解码 + 旋转，
    //   8 fps 下单帧约 26 ms 全压在 GUI 线程，现场就是"取景框卡卡的"）。
    //   取 2 倍显示宽度即可（160 宽的框 → 320），够清晰又不浪费。
    QElapsedTimer et;
    if (m_stats) et.start();
    ++m_ticks;

    const int maxW = qMax(160, int(width() * 2));
    QImage f = AiVision::grabPreviewFrameForSource(
        qEnvironmentVariable("DDCJ_AI_SOURCE"), maxW);
    if (f.isNull()) {
        f = AiVision::lastFrame();      // 预热没在跑时退回最近一帧（可能仍是全尺寸）
        // ★ 2026-12-14：回退帧也要按显示尺寸缩 —— 否则偶发一张 640×1080 会触发
        //   一次全尺寸绘制缩放（单帧 ~30 ms），观感就是"隔一会儿顿一下"。
        if (!f.isNull() && maxW > 0 && f.width() > maxW)
            f = f.scaledToWidth(maxW, Qt::SmoothTransformation);
    }
    if (m_stats) {
        const qint64 ms = et.elapsed();
        m_workSumMs += ms;
        m_workMaxMs = qMax(m_workMaxMs, ms);
    }

    // K27：取景层先按单调帧龄过期，再决定是否采用新图。
    //   重复 cacheKey 只表示"同一张图"，不能刷新最后新帧时间；空帧也不能保留旧图。
    if (m_lastFrameAt > 0 && frame_watch::monotonicMs() - m_lastFrameAt > 3000) {
        m_frame = QImage();
        m_lastFrameAt = 0;
        m_frames = 0;
        m_fps = 0;
        if (m_live || m_status != QStringLiteral("等待摄像头画面")) {
            m_live = false;
            m_status = QStringLiteral("等待摄像头画面");
            emit stateChanged();
            emit fpsChanged();
        }
        update();
        return;
    }

    if (f.isNull()) {
        if (m_stats) ++m_nulls;
        // ★ 瞬时读不到新帧（预热流重启、读到半截 jpg）不再清空画面：
        //   原来一次失败就撤图 + 置"等待摄像头画面"，取景框会反复闪黑，
        //   观感就是严重掉帧。撤图交给上面的 3 秒帧龄兜底 —— 帧龄没超就保持
        //   上一帧，超了才撤，K27"不长期展示旧帧"的意图不变。
        return;
    }

    // 同一帧不重绘，也绝不刷新帧龄或 fps。
    if (!m_frame.isNull() && f.cacheKey() == m_frame.cacheKey()) return;
    m_frame = f;
    m_lastFrameAt = frame_watch::monotonicMs();
    if (!m_live) {
        m_live = true;
        m_status = QStringLiteral("实时画面");
        emit stateChanged();
    }
    ++m_frames;
    update();
}

void AiCameraView::paint(QPainter *p)
{
    if (m_frame.isNull()) return;

    // ★ 2026-12-09：等比完整显示（Fit），居中留边。
    //   取景框已按帧比例做成竖框（160×270 / 110×186 ≈ 0.5926，与 384×648 一致），
    //   比例匹配时 Fit 与 Crop 效果相同（铺满、不留边）；万一比例不匹配（改框或
    //   改帧忘了同步），Fit 只留边、不变形也不裁人 —— 取景的用途是"人在不在画面里"，
    //   裁掉上下半张脸比多一条边致命得多。
    const QSizeF img = m_frame.size();
    const QRectF box(0.0, 0.0, width(), height());
    if (img.width() <= 0.0 || img.height() <= 0.0) return;

    const qreal s = qMin(box.width() / img.width(), box.height() / img.height());
    const QSizeF dst(img.width() * s, img.height() * s);

    p->save();
    if (m_rotate == 180) {
        p->translate(width() / 2.0, height() / 2.0);
        p->rotate(180.0);
        p->translate(-width() / 2.0, -height() / 2.0);
    }
    p->drawImage(QRectF((width() - dst.width()) / 2.0,
                        (height() - dst.height()) / 2.0,
                        dst.width(), dst.height()),
                 m_frame);
    p->restore();
}
