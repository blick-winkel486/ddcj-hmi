#pragma once
// ============================================================
// 密码持久锁的墙钟防护（第二轮审计 K39 / R2-A-17 第③点，2026-12-12）
// ------------------------------------------------------------
// 密码失败计数与锁定截止时间**落在 settings.ini 里**（G-030 的设计），
// 目的是"枚举到锁定 → 重启装置"不能把锁清掉。这个设计是对的。
//
// 但它存的是**墙钟毫秒**，而本机没有 RTC：开机时间来自主板 DS1302（或不可信）。
// 于是墙钟跳变会直接打穿这个防护：
//   · 时钟**前跳**（例如主板时钟错成 2035 年）→ 锁截止时间被算到很远的未来
//     → 现场表现是"密码永远锁定、重启也解不开"，只能改 ini 或刷机；
//   · 时钟**后跳**（校时往回拨）→ 锁提前失效 → 防爆破被绕过。
//
// 本文件只管"从盘上读回来的锁截止时间该怎么钳"。
// 为什么不整体改成单调时钟：持久化的锁**必须**跨进程/跨重启有效，
// 而单调时钟在重启后归零 —— 两者天生不兼容。所以正确做法不是换时钟，
// 而是**给墙钟值加合理性上界**（原文 ③：保留墙钟但限制最大未来值）。
//
// 抽成纯逻辑：钳错了不会报错，只会让"锁定"要么形同虚设、要么永久锁死。
// ============================================================

#include <QtGlobal>

namespace pwd_lock {

// 单次锁定时长（与 G-030 的 60 秒一致）。
constexpr qint64 kLockMs = 60000;
// 允许的**最大**未来偏移：锁只可能来自"刚刚失败 5 次"，再多留一点余量。
// 超过这个值的截止时间一定是时钟跳变造成的异常值，必须钳到 now + kLockMs。
// 取 2 小时：远大于任何合理锁定时长，又远小于"错成 2035 年"这种量级。
constexpr qint64 kMaxFutureMs = 2 * 3600 * 1000;

// 从盘上读回的锁截止时间要不要钳。
//   storedMs  盘上存的值（0 = 没有锁）
//   nowMs     当前墙钟毫秒
inline bool storedLockIsInsane(qint64 storedMs, qint64 nowMs)
{
    if (storedMs <= 0) return false;                       // 没锁
    if (storedMs <= nowMs) return false;                   // 已过期，正常
    return (storedMs - nowMs) > kMaxFutureMs;              // 未来得太离谱
}

// 钳后的锁截止时间。
//   · 原本没锁 → 0
//   · 已过期 → 保持原值（后续判定自然放行，不必改写盘上数据）
//   · 未来得离谱 → 钳成 now + kLockMs（不是直接清零：清零等于把"刚失败 5 次"
//     这件事也一并抹掉，而它确实发生过）
//   · 其余 → 原值
inline qint64 clampStoredLock(qint64 storedMs, qint64 nowMs)
{
    if (storedMs <= 0) return 0;
    if (storedMs <= nowMs) return storedMs;
    if (storedLockIsInsane(storedMs, nowMs)) return nowMs + kLockMs;
    return storedMs;
}

// 把盘上墙钟截止时间换算为本次运行的单调截止时间。
// 只在启动恢复时调用一次；之后校时不得改动这个截止时间。
inline qint64 monoDeadlineFromStored(qint64 storedMs, qint64 nowWallMs, qint64 nowMonoMs)
{
    if (storedMs <= nowWallMs) return 0;
    return nowMonoMs + (storedMs - nowWallMs);
}

// 剩余等待秒数（向上取整；0 = 未锁定或已过期）。
//   界面显示"请 N 秒后再试"用这个，避免各处各算一遍。
inline qint64 remainingSec(qint64 lockUntilMs, qint64 nowMs)
{
    if (lockUntilMs <= nowMs) return 0;
    return (lockUntilMs - nowMs + 999) / 1000;
}

// 失败计数是否合理（防止 ini 被手改成天文数字导致永久锁）。
// 上限取 5（G-030 的口径），超过就当作"刚刚到阈值"。
constexpr int kMaxFailCount = 5;
inline int clampFailCount(int stored)
{
    if (stored < 0) return 0;
    return stored > kMaxFailCount ? kMaxFailCount : stored;
}

}  // namespace pwd_lock
