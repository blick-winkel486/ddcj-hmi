#pragma once
// ============================================================
// 模型可用性退避调度（纯逻辑 · 只依赖 QtCore 整数）
// ------------------------------------------------------------
// ★ 第二轮审计 K23（2026-12-12）：从 InferenceManager 抽出来，便于单测。
//
// 要解决的问题：原实现 `InferenceManager::m_available` 在**构造时算一次**，
// 之后 runFrame() 里 `if (!m_available) return;` 早退。于是模型首次加载失败
// （文件还没拷进 /usr/share、NPU 驱动还没就绪、init 偶发失败）就把整条推理链
// **永久关掉**，AiVision 里那套退避重试永远不可达 —— 现场表现是"AI 一直不工作，
// 重启进程才好"，而重启后能不能好还是看运气。
//
// 设计取舍：
//   · 不能每轮都试（5 秒一次 rknn_init 失败会刷屏，也让驱动反复走错误路径）；
//   · 也不能完全不重试（就是上面的缺陷）。
//   → 指数退避：30s → 60s → 120s → 240s，封顶 300s。成功即清零。
//   · 两个模型**各自独立**：人脸坏了不该连累安全帽（反之亦然）。
// ============================================================

#include <QtGlobal>

namespace ai_retry {

constexpr qint64 kBaseMs = 30000;     // 30 秒
constexpr qint64 kMaxMs  = 300000;    // 5 分钟封顶

// failCount = 已连续失败次数（0 或负数视为"刚失败一次"）。
// 返回：下一次允许重试前应等待的毫秒数。
inline qint64 delayMs(int failCount)
{
    if (failCount <= 0) return kBaseMs;
    qint64 d = kBaseMs;
    for (int i = 1; i < failCount && d < kMaxMs; ++i) {
        d *= 2;
        if (d > kMaxMs) d = kMaxMs;
    }
    return d;
}

// 本轮是否还该跳过（now < nextTryAt 表示仍在退避窗口内）。
// nextTryAt <= 0 表示"没排过重试"→ 立即允许尝试。
inline bool inBackoff(qint64 nowMs, qint64 nextTryAtMs)
{
    if (nextTryAtMs <= 0) return false;
    return nowMs < nextTryAtMs;
}

// 失败一次后的新状态：次数 +1，并返回下一次可试时刻。
inline qint64 nextTryAfterFailure(qint64 nowMs, int* failCount)
{
    if (failCount) ++(*failCount);
    return nowMs + delayMs(failCount ? *failCount : 1);
}

// 成功后清零。返回 true 表示"从不可用变成可用"，调用方据此发 stateChanged。
inline bool clearOnSuccess(bool wasAvailable, int* failCount, qint64* nextTryAt)
{
    if (failCount) *failCount = 0;
    if (nextTryAt) *nextTryAt = 0;
    return !wasAvailable;
}

}  // namespace ai_retry
