#pragma once
// ============================================================
// 排队写请求的取消判据（第二轮审计 K03 / R2-F-03，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：屏侧 1.5s×2 超时后只把 `Pending` 从 `m_awaitAck` 摘掉、落 Fail，
// 但**主站队列里那一帧还在** —— 稍后 `pump()` 仍会把它发出去并执行。
// 现场后果：屏上已经说"失败"，柜内却动了；用户按"失败"重试就变成**动两次**。
//
// 修法要点（不能一刀切全取消）：
//   · 只在**尚未发出**时才能撤销 —— 那时可以确定柜内没执行；
//   · **已写进总线**（在途 m_cur）绝不能撤销：半双工下那一帧可能已被从站执行，
//     屏侧只能保持"执行状态未知"，假装它没发生就是伪造事实。
//
// 所以"能不能取消"取决于它处于哪个阶段，而屏幕上/审计里的**措辞**
// 又必须跟着这个结论走（"未发送" vs "执行状态未知"）——
// 两件事混起来就会再次出现"屏说失败、柜已动作"。这里把判据钉住。
// ============================================================

#include <QString>

namespace queued_write {

// 一帧写请求此刻所处的阶段
enum class Stage {
    NotEnqueued,   // 没进队列（数据源未启用 / 队列溢出）→ 确定没发
    Queued,        // 在队列里、还没发出 → **可以撤销**
    InFlight,      // 已写进总线、等应答 → **不可撤销**
    Settled        // 已到终态（回执/失败）→ 无需撤销
};

// 该阶段能否从队列里撤销。
//   只有 Queued 可以。InFlight 不行（见文件头）；
//   NotEnqueued 本来就不在队列里，返回 false 表示"没有可撤销的东西"。
inline bool canCancel(Stage s) { return s == Stage::Queued; }

// 撤销成功后，能否断言"柜内未执行"。
//   只有真正从队列撤掉了才可以 —— 这也是下面措辞的依据。
inline bool canAssertNotExecuted(Stage s, bool cancelSucceeded)
{
    return s == Stage::NotEnqueued || (s == Stage::Queued && cancelSucceeded);
}

// 超时结算时该用哪句话。
//   true  = "未发送（柜内未执行）"
//   false = "执行状态未知"
// 这两句在审计里对应完全不同的追责路径，不能互相替代。
inline bool mayClaimNotSent(Stage s, bool cancelSucceeded)
{
    return canAssertNotExecuted(s, cancelSucceeded);
}

// 界面/审计文案。刻意把两句写得区别明显，便于现场一眼分辨。
inline QString timeoutText(bool notSent, const QString& label)
{
    return notSent
        ? QStringLiteral("%1 未发送：排队超时已从队列撤销（柜内未执行）").arg(label)
        : QStringLiteral("%1 下发超时：未确认（执行状态未知）").arg(label);
}

// 撤销成功后是否仍应记 Fail（而不是"没发生所以不算"）。
//   ★ 必须是 true：用户视角这一笔确实没成功，只是原因更准确。
//   若记成"无记录"，就会出现"按了没反应、审计里也查不到"的黑洞。
inline bool shouldStillAuditFail() { return true; }

// 该阶段是否需要把 Pending 从屏侧表里摘掉（超时路径的触发条件）。
inline bool shouldExpire(Stage s)
{
    return s == Stage::NotEnqueued || s == Stage::Queued || s == Stage::InFlight;
}

}  // namespace queued_write
