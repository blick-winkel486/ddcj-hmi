#pragma once
// ============================================================
// 下发闭环的状态判定（纯逻辑 · 仅 QtCore）
// ------------------------------------------------------------
// ★ G-101（2026-12-09）：把"终态汇总 / 事务锁超时 / 回读匹配 / 宽限一次 /
//   防连点冷却"这些安全攸关的判定从 SwitchBoardModel 里抽出来，写成不依赖
//   任何后端类型的纯函数，便于在 ddcj_pure_tests 里直接断言 —— 这部分原来
//   只有 DDCJ_SELFTEST 在板上人工跑，动一下 Modbus 层就可能静默回归坏。
//   刻意不 include auditlog.h：测试工程不该为一个枚举拖进 QSqlDatabase。
// ============================================================

#include <QtGlobal>
#include <QString>

namespace write_state {

// // 写操作终态（与 AuditLog::Result 的前五项一一对应；Blocked 是屏侧拦截，
// // 不属于"写结果"，由调用方在汇总前单独判定）。
enum class WriteOutcome { Ok, Ack, NoChange, Reject, Fail };

// 批量多帧结果的汇总优先级，沿用 BatchAgg::worst 的原有顺序：
//   Fail > Reject > NoChange > Ok（全部生效且无 Ack）> Ack
// 注：Blocked 不在本函数口径内，调用方若有屏蔽帧须先自行判掉（见 BatchAgg::worst）。
WriteOutcome worstOf(int nOk, int nAck, int nNoChange, int nReject, int nFail);

// 事务锁超时：**严格超过** limitMs 才算超时（与既有 txnLocked() 的 `age > limit` 一致）。
bool txnExpired(qint64 ageMs, qint64 limitMs);

// 回读是否命中：先按 mask 取位再与 expect 比较。
//   mask = 0xFFFF → 整字比较；mask = (1u << bit) → 单 bit 比较（expect 需已按位对齐）。
bool readbackMatches(quint16 value, quint16 expect, quint16 mask);

// ★ 2026-12-15：回读"真的发生了这次变化"的证据判据。
//   仅有 `readbackMatches(当前值, 期望)` 不够：0x0104 合并态下，外部机械挂牌
//   已把值置 3，此时再点一次"挂牌"（expect=3）会立刻命中 → 屏侧把外部造成
//   的状态认领成自己下的（写 m_ctrlMask bit1），正是 Q8 歧义要防的事故。
//   必须用"下发前基线 ≠ 当前回读值"证明状态在本次操作期间真的变了。
//   · baselineValid=false → 基线没读到，无法反证，按历史口径放行（不新增误拦）；
//   · rbNotEqual（摘牌"离开某值"）→ 值离开本身就是变化证据，豁免基线（G-042）；
//   · slackMode（对时秒寄存器，rbSlack>0）→ 该寄存器自己会随时间走，
//     "基线≠当前"既可能由写入造成、也可能只是时钟跳了一秒，两边都不能当证据；
//     要求它等于放弃确认（写进去的秒值恰好等于基线就永远等不到），故豁免。
//   · idempotentMode（2026-12-16）→ 合法的幂等写：对时年/月/日/时/分、位域读改写
//     （MODE_SET）、继电器状态已一致、事件计数本来就是 0、单值配置设置 ——
//     这些写"值不变"就是成功，套基线门会把正常成功误判成 3.5s 超时 NoChange。
//     只对非歧义写置位；0x0104 挂牌等闭锁写必须为 false。
//   这些例外与超时复核路径的 rbMoved 判据完全一致，两条路径共用同一函数。
bool readbackShowsChange(bool baselineValid, quint16 baseline,
                         quint16 current, bool notEqualMode,
                         bool slackMode = false, bool idempotentMode = false);

// 超时延长是否可用：只给一次，且必须该帧仍在主站队列/在途。
bool graceEligible(bool graceUsed, bool stillPending);

// 防连点/去抖冷却：lastAtMs <= 0 表示从未发生（直接放行）；否则必须**严格超过**
// cooldownMs 才放行 —— 与既有「来源不明 1.2s 宽限」的 `now - since > 1200` 边界一致。
bool clickCooldownOk(qint64 lastAtMs, qint64 nowMs, qint64 cooldownMs);

// ★ 第二轮审计 K32（2026-12-12）：回读值"读到过没有"。
//   背景：readbackValue() 未命中时返回 0，而"期望值为 0"的写（0x0018 全手动、
//   阈值置 0、任何 expect==0 的帧）会因此立刻回读命中 → 屏上"已生效"、审计 Ok，
//   主板却可能一帧都没收到。必须把"值是 0"与"没有值"分开。
//   参数用两个块长度而不是模型成员，好让这条判据进纯函数单测。
//   infoBase/infoWords 必须与 point_table.h 的 SW1_STATE / INFO_WORDS 一致
//   （由调用方传入，避免纯逻辑层反向依赖点表）。
bool readbackKnown(quint16 addr, int infoBase, int infoWords,
                   int infoSize, int cfgSize);

// ★ 第二轮审计 K02（2026-12-12）：写回显是否与请求一致。
//   背景：0x05/0x06 的应答帧带回显值，原实现只 qWarning 一句就当成功
//   （writeOk → writeResult(true)），界面与审计按"已投入/已保存"落终态。
//   主板明确回显 OFF 了，屏上仍显示"已投入" —— 这是安全动作的事实分裂。
//
//   线圈 0x05：回显是**线上值**（0xFF00=ON / 0x0000=OFF）。判据按语义归一化：
//     非零 = ON、零 = OFF。这样 0x0001/0x00FF 这类非标准但语义明确的回显
//     不会被误判成失败（现场主板实现差异，不该让正常动作全红）。
//   寄存器 0x06：回显是**写入后的值**。主板夹紧（把 500 存成 200）属于
//     "接受了但不是请求值"，必须报出来。
bool coilEchoMatches(bool wantOn, quint16 echoWire);
bool registerEchoMatches(quint16 requestVal, quint16 echoVal);
// 0x06 请求值 → 该功能码的"线上期望回显"。线圈按 0xFF00/0x0000 归一，
// 寄存器原样。给日志/审计统一取一个可比较的值用。
quint16 expectedEcho(bool isCoil, quint16 requestVal);

// ★ 第二轮审计 K05（2026-12-12）：控制是否真的可用 —— 所有写控件的唯一判据。
//   背景：原实现 `m_control["controlEnabled"]` 初值就是 true，`markUnknown()`
//   根本不清它；QML 一堆写入口只查这一个布尔，于是断链、配置区没读到、
//   0x0037 还没读到时按钮照样能点、能下发。现场表现是"屏上能按，柜里没动"。
//
//   四个条件缺一不可，fail-closed：
//     comm          链路在（收到过帧且仍在新鲜窗口内）
//     dataFresh     数据未超龄（不能只看"配置了数据源"）
//     enabledKnown  0x0037 这个字到底读到过没有（没读到 ≠ 允许）
//     enabled       0x0037 .0 的真实值
//   注意 enabledKnown 单独存在的原因：只有"读到并且为 1"才允许；"没读到"必须
//   和"读到 0"一样拦下来 —— 这正是 K05 里"配置区读不到 0x0037 时未知被当成允许"。
bool controlReady(bool comm, bool dataFresh, bool enabledKnown, bool enabled);

// ★ 第二轮审计 K13（2026-12-12）：状态是否需要"未知"呈现。
//   未知不是 false：`known=false` 时所有布尔都必须按 unknown 渲染，
//   不能落到"断开/0/离线"这种确定且看起来安全的取值上。
//   dataAgeMs < 0 表示从未收到过帧（启动未读）→ 同样算未知。
bool stateKnown(bool comm, qint64 dataAgeMs, qint64 freshMs);

// ★ 第二轮审计 K33（2026-12-12）：链路故障是否"致命"（必须 close 传输层）。
//
//   背景：ModbusClient 收到 linkFailed 时只发信号、不改传输层状态。而
//   ModbusManager 的重连判据是 `!isOpen() && !isConnecting()` ——
//   RTU 的 open() 是 `if (m_fd >= 0) return true`、TCP 在 MBAP 非法时 socket
//   仍是 ConnectedState，两者都让 isOpen() 恒真 → 重连永不触发，链路永久空转。
//
//   这里按"故障性质"（而不是按字符串里出现的字眼去猜）判断：
//   · 帧结构类（MBAP 长度非法）→ 该帧根本不是应答，继续复用没有意义 → 致命；
//   · 设备 IO 类（写失败 / 发送缓冲持续不可写 / 打开失败）→ 致命；
//   · 配置类（未配置端点 / 不支持波特率）→ **不致命**：关掉重开也会同样失败，
//     还会让日志每 2 秒刷一次；这类要人去改配置。
//   抽取成纯逻辑是为了可单测 —— 这条判据错了的代价是"永久断链"。
enum class LinkFailureKind {
    FrameStructure,   // 收到的东西不是合法帧
    DeviceIo,         // 设备读写失败
    Config,           // 配置不对，重试无意义
    Unknown
};

// 从故障描述里判定类别（不区分大小写，认中英文关键词）。
LinkFailureKind classifyLinkFailure(const QString& why);

// 该类别是否应当 close 传输层（= 允许/触发重连）。
bool linkFailureIsFatal(LinkFailureKind kind);

// ★ 第二轮审计 K33（2026-12-12）：重连判定 —— "现在该不该发起一次 connectLink()"。
//   原判据写死在 ModbusManager 的定时器里：`!isOpen() && !isConnecting()`。
//   问题：isOpen() 只反映"fd/socket 还在"，不反映"链路是否可信"。一旦传输层
//   因为致命故障进入"开着但不可用"的状态，这个判据永远为假 → 永久空转。
//   现在把"该不该重连"抽出来：markDead 之后无论 isOpen 如何都允许重连。
//   linkDead 由上面 linkFailureIsFatal(kind)==true 时置位，connectLink() 成功
//   建立链路（linkOpened）时清除。
bool shouldReconnect(bool enabled, bool isOpen, bool isConnecting,
                     bool linkDead, qint64 sinceLastTryMs, qint64 minGapMs);

} // namespace write_state
