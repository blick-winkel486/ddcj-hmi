#pragma once
// ============================================================
// 视频帧龄判据（第二轮审计 K27 / R2-M-21，2026-12-12）
// ------------------------------------------------------------
// 原缺陷：m_waitSince 收到首帧即归 0，而静默超时依赖 m_waitSince>0；
// 因此首帧后 IPC 停止推帧却不报 ERROR/EOS 时，永远不重建、一直显示旧图。
//
// 这里只接受**已经算好的单调毫秒帧龄**，不在判据内部读时钟：
//   · hasFrame = 最后帧时戳 > 0，不能再用 m_live（无帧 1 秒后它就被置 false）；
//   · ageMs 由 steady_clock 单调毫秒源提供，校时/手动改系统时间都不能让旧帧重新变新鲜；
//   · 预览、AI、抓图共用 kMaxFrameAgeMs，避免三个入口各自解释"当前帧"。
// ============================================================

#include <QtGlobal>
#include <chrono>

namespace frame_watch {

// 全进程统一的单调毫秒源。调用方把读取与自己的共享状态更新放在同一把锁内，
// 避免跨线程 start/elapsed 同一个 QElapsedTimer 对象。
inline qint64 monotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr int kFirstFrameTimeoutSec = 15;
constexpr int kSilentTimeoutSec = 20;
constexpr int kStaleHintSec = 8;
constexpr qint64 kMaxFrameAgeMs = qint64(kSilentTimeoutSec) * 1000;

// 首帧超时：hasFrame=false 且 waitAgeMs 已超 15 秒。
inline bool shouldReportFirstFrameTimeout(bool hasFrame, qint64 waitAgeMs)
{
    return !hasFrame && waitAgeMs >= 0
        && waitAgeMs > qint64(kFirstFrameTimeoutSec) * 1000;
}

// 静默无帧：hasFrame=true 且最后帧年龄超过上限。
// 刻意不接收 live：live 只表示"上一秒有帧"，不能代表"从未有过帧"。
inline bool shouldReportSilentGap(bool hasFrame, qint64 ageMs)
{
    return hasFrame && ageMs > kMaxFrameAgeMs;
}

// 预览实例是否还能对外提供"当前帧"。无帧、超龄都不可复用。
inline bool mayReuseFrame(bool hasFrame, qint64 ageMs)
{
    return hasFrame && ageMs >= 0 && ageMs <= kMaxFrameAgeMs;
}

inline bool shouldShowStaleHint(bool hasFrame, qint64 ageMs)
{
    return hasFrame && ageMs > qint64(kStaleHintSec) * 1000;
}

// 未收到过帧或时钟数据异常时返回 -1，调用方不得把它当 0 毫秒新帧。
inline qint64 checkedFrameAge(bool hasFrame, qint64 ageMs)
{
    return hasFrame && ageMs >= 0 ? ageMs : qint64(-1);
}

}  // namespace frame_watch
