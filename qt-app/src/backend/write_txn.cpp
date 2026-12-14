// ============================================================
// 下发闭环状态容器实现（审计 G-031 第一阶段）
// ============================================================

#include "write_txn.h"

void BatchAgg::add(AuditLog::Result r, const QString& why, const QString& who)
{
    ++settled;
    switch (r) {
    case AuditLog::Ok:       ++nOk;       break;
    case AuditLog::Ack:      ++nAck;      break;
    case AuditLog::NoChange: ++nNoChange; break;
    case AuditLog::Fail:     ++nFail;     break;
    case AuditLog::Reject:   ++nReject;   break;
    case AuditLog::Blocked:  ++nBlocked;  break;
    }
    if (!why.isEmpty() && problems.size() < 8) problems << who + ":" + why;
}

AuditLog::Result BatchAgg::worst() const
{
    // ★ G-101（2026-12-09）：无 Blocked 帧时由 write_state::worstOf() 汇总；
    //   Blocked 是屏侧拦截（不是"写结果"），不进纯函数参数，仍保持原优先级
    //   Fail > Reject > Blocked > NoChange > Ok > Ack。
    if (nBlocked) {
        if (nFail)   return AuditLog::Fail;
        if (nReject) return AuditLog::Reject;
        return AuditLog::Blocked;
    }
    switch (write_state::worstOf(nOk, nAck, nNoChange, nReject, nFail)) {
    case write_state::WriteOutcome::Fail:     return AuditLog::Fail;
    case write_state::WriteOutcome::Reject:   return AuditLog::Reject;
    case write_state::WriteOutcome::NoChange: return AuditLog::NoChange;
    case write_state::WriteOutcome::Ok:       return AuditLog::Ok;
    case write_state::WriteOutcome::Ack:      break;
    }
    return AuditLog::Ack;
}

QString WriteTxnState::takeNote()
{
    const QString n = m_note;
    m_note.clear();
    return n;
}