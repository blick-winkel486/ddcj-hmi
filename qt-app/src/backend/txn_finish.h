#pragma once
// ============================================================
// 数据库事务收尾的纯判据（第二轮审计 K37，2026-12-12）
// ------------------------------------------------------------
// 为什么需要它：Qt 的 `QSqlDatabase::commit()` 返回 bool，但历史库/审计库里
// 有多处写成裸 `db.commit();` —— 返回 false 时（底噪 EIO、eMMC 写保护、
// SQLITE_BUSY、磁盘满）调用方毫无察觉，随后照样 `m_acc.clear()` / `m_buf.clear()`：
// 已经"确认落库"的样本其实没落库，而且下一轮不会重写。
//
// 这里的判据回答两个问题，分开答是因为处置方式不同：
//   1) 这次 commit 到底成没成？（不能只看 exec 成功）
//   2) commit 失败之后，哪些内存状态还能丢、哪些必须保留重试？
//
// 抽成纯函数是为了能单测：真起作用的是"决定留哪些数据"，不是 SQL 本身。
// ============================================================

#include <QtGlobal>

namespace txn_finish {

// exec 阶段是否全部成功（false 表示某条 INSERT 就失败了，连 commit 都不用试）
inline bool execPhaseOk(bool useTx, bool allExecOk) { Q_UNUSED(useTx); return allExecOk; }

// commit 是否真的成功。useTx=false（事务没起来、走 autocommit）时不存在这一步，
// 视为成功 —— 但调用方必须已经按"逐条 autocommit"口径处理掉已写部分。
inline bool commitOk(bool useTx, bool commitReturned)
{
    return useTx ? commitReturned : true;
}

// 提交成功后，内存缓冲是否可以清空。
// ★ 关键：**必须 exec 全成功 且 commit 成功** 才能清。
//   原实现只判 exec（`if (!ok) return;` 之后无条件 clear），commit 失败也照清。
inline bool mayClearAfterCommit(bool allExecOk, bool commitReturned, bool useTx)
{
    if (!allExecOk) return false;
    return commitOk(useTx, commitReturned);
}

// 提交失败时给出的可行动原因（不含具体 SQL 错误文本，调用方自行拼接）。
inline const char* commitFailReason()
{
    return "事务提交失败，本批数据保留待重试（存储可能已满或写保护）";
}

}  // namespace txn_finish
