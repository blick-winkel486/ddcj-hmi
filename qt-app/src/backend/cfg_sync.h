#pragma once
// ============================================================
// 配置回填的时机判据（第二轮审计 K06 / R2-F-06，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：`m_cfgAnnounced`（SwitchBoardModel）与 `m_settingsSynced`
// （SubsystemModel）都是**一次性 guard** —— 只允许第一次全量回填。
// 之后配置区 2s 轮询只更新 `m_cfg`，不更新页面要显示的 `m_settings`。
//
// 现场后果（这是本条要点）：
//   用户改了参数 → 本地 m_settings 立即变成请求值 → 主板**拒写/夹值** →
//   后续配置回读被 guard 丢掉 → 页面长期显示那个"没生效的请求值"。
//   用户以为改好了，实际柜里是旧值；下次保存还会以这个假显示值为基准。
//
// 但"每次都覆盖"也不行 —— 那会冲掉用户正在编辑的草稿（原文明确要求
// "必须避免简单每次覆盖用户正在编辑的值"）。所以判据要同时满足：
//   · 没有编辑中的草稿（draft 不 dirty）
//   · 没有在途的参数批次（避免批次跑到一半被回读打断）
//   · 配置内容确实变了（避免每 2s 无谓刷新 + 无谓通知）
//
// 抽成纯逻辑：这几条的错法都是静默的（要么显示假值、要么吃掉用户输入），
// 只有单测能钉住"两种错都不能犯"。
// ============================================================

#include <QVector>
#include <QtGlobal>

namespace cfg_sync {

// 回读快照是否与上次推出的内容不同。
//   用整块比较而不是只看某几个字段：点表会扩，漏一个字段就是漏一次刷新。
inline bool snapshotChanged(const QVector<quint16>& prev,
                            const QVector<quint16>& cur)
{
    if (prev.size() != cur.size()) return true;
    for (int i = 0; i < cur.size(); ++i)
        if (prev.at(i) != cur.at(i)) return true;
    return false;
}

// 是否允许用主板真值覆盖页面显示值。
//   hasDirtyDraft   用户有未提交的编辑（必须保护，否则吃掉输入）
//   hasPendingBatch 有在途的参数批次（必须等它到终态，否则显示半截状态）
//   changed         回读内容与上次推出的不同
//
// 三者缺一不可。特别注意 hasDirtyDraft 优先级：**哪怕主板值变了也不覆盖**，
// 因为用户正在改的那一项可能正是主板刚改的 —— 覆盖会让人以为自己没输入成功。
inline bool mayRefreshDisplay(bool hasDirtyDraft, bool hasPendingBatch, bool changed)
{
    if (hasDirtyDraft)   return false;
    if (hasPendingBatch) return false;
    return changed;
}

// 批次失败后是否必须强制刷新（即使 draft 还脏）。
// 原文："批次失败后强制回读并回滚未确认项" —— 这是**例外通道**：
// 批次已经失败，留着用户请求值显示只会让假值继续挂着；
// 此时宁可打断草稿，也要把主板的真实值显示出来。
inline bool mustForceRefreshAfterFailure(bool batchFailed)
{
    return batchFailed;
}

// 刷新后 draft 的基线要不要跟着换。
// 刷新意味着"页面显示值 = 主板真值"，草稿的 orig 快照也应当以新值为基准，
// 否则"改回原值 = 不再 dirty"这条判断会失效（对比的是过期快照）。
inline bool shouldRebaseDraft(bool refreshedDisplay)
{
    return refreshedDisplay;
}

}  // namespace cfg_sync
