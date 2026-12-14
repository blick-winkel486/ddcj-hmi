#include "aicameraview.h"
#include "aivision.h"
#include "frame_watch.h"

#include <QPainter>
#include <QTransform>

AiCameraView::AiCameraView(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setFlag(QQuickItem::ItemHasContents, true);

    // 取景刷新与预热流帧率对齐（15fps → 66ms）；无新帧时 tick 会直接 return，不空转重绘
    m_tick.setInterval(66);
    connect(&m_tick, &QTimer::timeout, this, &AiCameraView::tick);
    m_tick.start();

    m_sec.setInterval(1000);
    connect(&m_sec, &QTimer::timeout, this, [this]() {
        m_fps = m_frames;
        m_frames = 0;
        emit fpsChanged();
    });
    m_sec.start();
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
    QImage f;
    if (AiVision::hasReusableFrame())
        f = AiVision::grabFrame();
    else
        f = AiVision::lastFrame();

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
        // 没有可用新帧就撤掉旧图与实时态，不能继续展示旧画面。
        if (!m_frame.isNull() || m_live) {
            m_frame = QImage();
            m_lastFrameAt = 0;
            m_live = false;
            m_status = QStringLiteral("等待摄像头画面");
            emit stateChanged();
            update();
        }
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