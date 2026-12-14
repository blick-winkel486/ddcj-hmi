#pragma once
// ============================================================
// 日志退出路径的判据（第二轮审计 K40，2026-12-12）
// ------------------------------------------------------------
// 原实现的两个问题：
//   ① stderr 整行写在 **g_mtx 内** 做（G-182 为防多线程插行而加的锁）。而 g_mtx
//      同时是写线程取任务去写盘的锁。journald / 串口 console 一背压：
//        stderr 变慢 → handler 长时间持 g_mtx → 写线程出不了队
//        → 所有线程的 qInfo 一起卡住
//      与首轮"日志只入队不阻塞"的初衷正相反。
//   ② `g_writer.join()` 没有超时 —— 写线程卡在慢盘上时进程只能等 systemd 的
//      10s StopTimeout 后 SIGKILL，录像 EOS 收尾（moov）也被撕掉。
//
// 这里把"退出等待的预算与决策"抽成纯逻辑，便于单测：
//   · 等待必须有上限；
//   · 超时后必须明确放弃，而不是无限等；
//   · 放弃时不得 detach 后销毁静态资源（那是 UB）—— 只能"不等了"。
// ============================================================

#include <QtGlobal>

namespace logsys_shutdown {

// 等写线程的总预算（ms）。取 5s：比同步 flush 的 3s 预算留出余量，
// 又明显小于 systemd 默认 10s 的 StopTimeout，不会被 SIGKILL 撕掉收尾。
constexpr int kJoinBudgetMs = 5000;
// 轮询步长（ms）。写线程收到 stop 后最多再写一批（≤200ms），所以 50ms 粒度足够。
constexpr int kPollStepMs = 50;

// 是否还应继续等待写线程退出。
//   exited  写线程是否已置位"已退出"
//   waited  已等待的毫秒数
inline bool shouldKeepWaiting(bool exited, int waited)
{
    return !exited && waited < kJoinBudgetMs;
}

// 等待结束后的处置：
//   true  = 已退出，可以安全 join()（立即返回）
//   false = 超时，调用方必须**放弃等待**（不等、不 detach、直接走）
// 注意 detach 会在线程仍访问静态对象时销毁它们 → UB，所以只允许"不等"。
inline bool mayJoin(bool exited) { return exited; }

// 超时后是否要留一条警示（一定要留：否则现场只看到"日志少了最后几行"，
// 完全不知道是写线程被放弃）。
inline bool shouldWarnTimeout(bool exited) { return !exited; }

// ============================================================
// ★ 第二轮审计 K40-③（2026-12-12）：flush 失败该怎么处置。
// ------------------------------------------------------------
// `QFile::flush()` 返回 false = 用户态缓冲没写进内核（ENOSPC / EIO / 只读）。
// 原实现四处调用全部忽略返回值，其中 `writeBatchNoLock()` 那处最要命：
// 它拿 flush 结果当"这批写成功了"，于是 write() 全部通过、flush 失败被吞，
// 界面上照样有日志、盘上却是空的 —— 正是"日志看着在、取证时拿不到"这类问题。
//
// 处置分两种，不能一概而论：
//   · 运行期（写线程还在）→ 可以**降级**：置 g_fileOk=false，改走 stderr，
//     让后续日志至少还能从 journald 拿到；
//   · 退出期（写线程要走 / 已走）→ 无法降级，只能**留痕**（stderr 一句），
//     否则现场只看到"最后几行没了"而不知道是落盘失败。
// ============================================================
enum class FlushContext {
    Runtime,     // 写线程在跑，还能降级
    Shutdown     // 退出路径，只能告警
};

// flush 失败时是否应该把文件通道永久降级（只在运行期允许）。
inline bool shouldDegradeOnFlushFail(FlushContext ctx)
{
    return ctx == FlushContext::Runtime;
}

// 无论哪种上下文，失败都必须留痕 —— 这条没有例外。
inline bool mustWarnOnFlushFail(FlushContext ctx)
{
    Q_UNUSED(ctx);
    return true;
}

// 写批的返回值语义：只有 write 全部成功 **且** flush 成功才算这一批成功。
// 这是 writeBatchNoLock() 的判据，单独抽出来便于单测。
inline bool batchSucceeded(bool allWritesOk, bool flushOk)
{
    return allWritesOk && flushOk;
}

}  // namespace logsys_shutdown
