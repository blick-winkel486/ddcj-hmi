#pragma once
// ============================================================
// 下发闭环状态容器（审计 G-031 拆分第一步，2026-12-10）
// ------------------------------------------------------------
// 从 SwitchBoardModel（1972 行巨石）里把"事务状态"单拎出来：
//   Pending   —— 一帧写出去之后在等什么（回执 / 回读 / 终态）
//   BatchAgg —— 批量帧的结果聚合（一次点击只落一条审计）
//   WriteTxnState —— 原来散在模型里的 8 个成员（待回读 / 等回执 / 批次 / 事务锁）
//
// 边界：下发、回读扫描、审计落库、超时判断仍在 SwitchBoardModel —— 它们要读
// ModbusManager 与 AuditLog、要 emit QML 信号，整体搬走等于把整条闭环搬走，
// 超出本阶段。第一阶段只做"状态容器"，判据仍走 write_state 纯函数（G-101）。
//
// 成员映射（旧 → 新：model 成员 → m_txn.<name>）：
//   m_pending/m_awaitAck/m_batches/m_curBatch
//   m_txnLock→m_lock · m_txnLockAt→m_lockAt · m_txnWarned→m_warned
//   m_txnNote→m_note · m_pendTimer
// ============================================================

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "auditlog.h"    // BatchAgg::add/worst 用到 AuditLog::Result
#include "write_state.h"

class QTimer;

// 一条已发出/在排队的写。审计所需上下文必须在**下发时刻**固定下来 ——
// 回执是异步到的，那时用户可能已经点了别的按钮，读模型成员会张冠李戴。
struct Pending {
    QString label;                 // 给用户看的动作名
    quint16 addr   = 0;            // 线圈号或寄存器地址
    quint16 expect = 0;            // 期望写入值（线圈 0/1）
    bool    isCoil = false;
    // ★ 第二轮审计 K03（2026-12-12）：主站侧请求 ID。
    //   屏侧二次超时摘掉 Pending 时，拿它去 cancelQueuedWrite() 撤掉"还没发出去"
    //   的那一帧；否则队列里那帧稍后仍会被 pump() 发出并执行 ——
    //   用户按"失败"重试就变成柜内动两次。0 = 没登记（未进队列/旧调用点）。
    quint32 reqId  = 0;
    qint64  sentAt = 0;            // K39：单调毫秒（frame_watch::monotonicMs）
    bool    hasRb  = false;        // 是否有回读确认
    quint16 rbAddr = 0;
    int     rbBit  = -1;           // -1 = 整字比较
    quint16 rbExpect = 0;
    // ★ G-042（2026-12-09）："离开某值即生效"的回读口径。
    //   0x0104 是多值枚举（0 停电 / 1 送电 / 2 已接地 / 3 禁止合闸 / 4 未知）。
    //   摘牌后外部底态可能本来就是 0 或 2，硬算"期望值"必然整字比较失败、
    //   误报"被闭锁条件挡住"。置位后只要回读值 != rbLeaveFrom 即视为生效；
    //   rbExpect 此时仅用于日志/审计展示（建议填 rbLeaveFrom 便于读）。
    bool    rbNotEqual  = false;
    quint16 rbLeaveFrom = 0;
    // ★ G-043（2026-12-09）：整字回读的秒级容差（仅秒寄存器帧使用）。
    //   对时写入的是 0x000D~0x0012 设定值，但若主板把该区实现成"影子时钟"
    //   （读回的是 DS1302 当前值），秒字在 3.5s 回读窗口内自然前进数秒 ——
    //   严格整字比较必然误报"未生效"。给 ±rbSlack 容差（含 60 回绕），
    //   年/月/日/时/分帧仍严格比较。该假设屏侧无法单方验证，
    //   联调按 RK-04（DS1302 写→读闭环）核对。
    int     rbSlack = 0;
    // ★ 2026-12-16：幂等写豁免基线门。基线门（见 write_state::readbackShowsChange）
    //   要求"写前基线 ≠ 当前回读"来证明状态真变了；但有些写本来就是合法的幂等写
    //   （对时 6 帧、位域读改写 MODE_SET、继电器状态已一致、清空已是 0 的事件计数、
    //   单值配置设置）—— 写前后值相同是正常成功，不是"未生效"。
    //   只对非歧义写置位；0x0104 挂牌必须保持 false，否则会认领外部机械挂牌（Q8）。
    bool    rbIdempotent = false;
    // ★ G-006（2026-12-09）：超时延长的唯一一次机会。1.5s 到点时若该帧
    //   仍在主站队列/在途（还没轮到发送），给一次延长；再超时按"未确认"落 Fail。
    bool    grace  = false;
    // ★ G-006：下发前的回读基线。超时回读复核用 "当前值==期望" 还不够 ——
    //   重复下发同一个值（如再点一次"挂牌"）会让基线也等于期望，
    //   只有基线不匹配才能证明"这次超时期间状态真的变了"，因果才站得住。
    quint16 rbBaseline = 0;
    bool    rbBaselineValid = false;
    // 批量下发（对时 6 帧等）的成员：成功回执不逐条上屏，由发起方汇总一条；
    // 否则 4 秒内刷 12 条提示条，屏上只剩闪烁。失败仍然逐条报，不能被吞。
    bool    quiet  = false;
    // 该下发影响哪一路闭锁（"noClose"/"listing"，空=无关）。
    // 回读确认成功后才知道 0x0104=3 是谁造成的，用来解 Q8 那个合并态的歧义。
    QString ctrl;
    // 幂等键：同一按钮在途时拒绝重复下发（防连点把线圈连发多次）
    QString key;
    // 审计所需上下文，必须在**下发时刻**就固定下来（见上）。
    QString cat  = QStringLiteral("控制");   // 控制 / 参数 / 系统 / 语音
    QString auth;                            // face / password / 空
    QString batch;                           // 所属批次 id，空 = 单条
    // 「过程异常」附注：这次下发本身可能成功，但过程中的某个异常必须留痕。
    // 目前只有一种：事务锁超时强制放行。若只写 result=ok，事后追溯完全看不出
    // 「同时进行的另一个操作可能被打断」—— 而这正是最需要解释的一件事。
    QString note;
    // 密码类下发：审计里只留动作、不留数值。
    // 审计库会被导成 CSV 交运维，明文密码写进去等于泄露。
    bool    secret = false;
};

// 批量下发聚合。
// 对时是 6 帧、参数保存是十几帧。逐帧落审计会让"按一次按钮"在记录里变成十几条，
// 追溯时看着像按了十几次 —— 违反"一条操作只落一条"。所以帧级结果先攒着，
// 全部到终态后再汇总成一条（结果取最坏的那一帧，失败明细进 reason）。
struct BatchAgg {
    QString cat, label, target, val, src, auth;
    int total = 0, settled = 0;
    int nOk = 0, nAck = 0, nNoChange = 0, nFail = 0, nReject = 0, nBlocked = 0;
    QStringList problems;          // 失败帧明细（最多带 3 条，多了截断）
    QString     note;              // 附加说明（例：某几项因编码未确认故意没下发）
    void add(AuditLog::Result r, const QString& why, const QString& who);
    AuditLog::Result worst() const;
};

// 下发闭环的全部可变状态（原 SwitchBoardModel 私有成员）。
struct WriteTxnState {
    QList<Pending> m_pending;       // 已发出、等回读确认的写
    QList<Pending> m_awaitAck;      // 已排队、等 writeResult 回执的写
    QHash<QString, BatchAgg> m_batches;
    QString m_curBatch;             // 非空时，后续 doWrite 归入该批次
    // ---- 多帧事务锁 ----
    // 对时 6 帧、参数保存十几帧、测点地址高低字 2 帧：这些是**一个逻辑操作**，
    // 中间插进别的写会让主板上半帧新半帧旧，审计也会被劈开。
    // 批次可以要求独占：从 beginBatch 到该批全部帧到终态，拒绝其他写。
    // ★ 一定要有超时兜底（SwitchBoardModel::txnLocked）—— 任何一帧没到终态就
    //   永久锁死，现场表现是"所有按钮都按不动"，比冲突本身严重得多。
    QString m_lock;                 // 持锁的批次 id（原 m_txnLock）
    qint64  m_lockAt = 0;           // K39：加锁单调毫秒（原 m_txnLockAt）
    bool    m_warned = false;       // 本次持锁是否已提示过超时放行（原 m_txnWarned）
    QString m_note;                 // 超时放行留痕，由下一次 doWrite 取走（原 m_txnNote）
    QTimer* m_pendTimer = nullptr;  // 200ms 扫一次超时

    // 取走并清空"过程异常"附注：结果只应污染紧跟着的那一帧。
    QString takeNote();
};