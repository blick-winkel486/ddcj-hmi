#include "write_state.h"

namespace write_state {

WriteOutcome worstOf(int nOk, int nAck, int nNoChange, int nReject, int nFail) {
    if (nFail)     return WriteOutcome::Fail;
    if (nReject)   return WriteOutcome::Reject;
    if (nNoChange) return WriteOutcome::NoChange;
    // 全部生效才算 Ok；只要还有"已下发但无法回读确认"的帧，就退成 Ack
    if (nOk && !nAck) return WriteOutcome::Ok;
    return WriteOutcome::Ack;
}

bool txnExpired(qint64 ageMs, qint64 limitMs) {
    return ageMs > limitMs;
}

bool readbackMatches(quint16 value, quint16 expect, quint16 mask) {
    return (value & mask) == (expect & mask);
}

bool readbackShowsChange(bool baselineValid, quint16 baseline,
                         quint16 current, bool notEqualMode, bool slackMode,
                         bool idempotentMode) {
    // "离开式"口径（摘牌）：值离开 rbLeaveFrom 本身就是变化证据。
    // 停电/接地底态下基线可能本来就等于离开值，不能因此漏判（G-042）。
    if (notEqualMode) return true;
    // 带容差的秒寄存器（对时）：它自己会走，"变了"不能证明是本次写造成的；
    // 要求它反而会把"写入秒值恰好等于基线"的正常成功判成未确认 → 豁免。
    if (slackMode) return true;
    // 幂等写（对时其余 5 帧 / 位域读改写 / 继电器已一致 / 清空已是 0 的计数 /
    // 单值设置）：写前后值相同就是成功，不能要求"必须变"。
    if (idempotentMode) return true;
    // 基线没读到：无法反证，维持历史行为（不凭空新增误拦）。
    if (!baselineValid) return true;
    return baseline != current;
}

bool graceEligible(bool graceUsed, bool stillPending) {
    return !graceUsed && stillPending;
}

bool clickCooldownOk(qint64 lastAtMs, qint64 nowMs, qint64 cooldownMs) {
    if (lastAtMs <= 0) return true;
    return nowMs - lastAtMs > cooldownMs;
}

bool readbackKnown(quint16 addr, int infoBase, int infoWords,
                   int infoSize, int cfgSize) {
    const int a = int(addr);
    // 信息区（0x0100 起 INFO_WORDS 字）：索引必须落在已读到的块内。
    if (a >= infoBase && a < infoBase + infoWords)
        return (a - infoBase) < infoSize;
    // 配置区（含信息区之前的 0x0000~0x003B）：必须以字地址为界。
    //   注意不能写成 addr < cfgSize 之外还要做什么 —— 配置区是"整块读"，
    //   m_cfg 的长度就是"读到第几个字"，超过即未读到。
    return a < cfgSize;
}

bool coilEchoMatches(bool wantOn, quint16 echoWire)
{
    // 0x05 的线上编码是 0xFF00=ON / 0x0000=OFF，但现场实现不一致。
    // 按**语义**判（非零 = ON）而不是按字面比 0xFF00 —— 否则主板回 0x0001
    // 这种"意思是对、编码不标准"的帧会让所有线圈动作误报未确认，
    // 反而掩盖真正回显不一致的那一次。OFF 只有 0x0000 一种语义。
    return (echoWire != 0) == wantOn;
}

bool registerEchoMatches(quint16 requestVal, quint16 echoVal)
{
    // 0x06 没有归一化空间：回显就是写入后的寄存器值，不等就是不等。
    // 夹紧（500→200）属于"接受了但不是你要的"，同样算不一致 —— 屏侧不能
    // 把这笔记成"已保存 500"。是否允许夹紧由产品决定，但默认口径是必须报出来。
    return echoVal == requestVal;
}

quint16 expectedEcho(bool isCoil, quint16 requestVal)
{
    return isCoil ? quint16(requestVal ? 0xFF00 : 0x0000) : requestVal;
}

bool controlReady(bool comm, bool dataFresh, bool enabledKnown, bool enabled)
{
    // 四个条件全都要真。故意不提供"链路断但允许手动急停"之类的例外：
    // 屏侧没有"绕过链路的安全写"这种动作，写了也是让主板收不到。
    return comm && dataFresh && enabledKnown && enabled;
}

bool stateKnown(bool comm, qint64 dataAgeMs, qint64 freshMs)
{
    // 链路断 → 未知；从未收到帧（age<0）→ 未知；超龄 → 未知。
    // 只有"链路在 且 最近一帧在窗口内"才算我们知道当前状态。
    if (!comm) return false;
    if (dataAgeMs < 0) return false;
    return dataAgeMs <= freshMs;
}

LinkFailureKind classifyLinkFailure(const QString& why)
{
    const QString w = why.toLower();
    // ① 帧结构类：收到的东西根本不是一次合法应答。复用同一个 fd/socket 没有意义。
    if (w.contains(QStringLiteral("mbap")) || w.contains(QStringLiteral("长度非法"))
        || w.contains(QStringLiteral("帧结构")))
        return LinkFailureKind::FrameStructure;
    // ② 设备 IO 类：串口写失败、发送缓冲持续不可写、打开失败、拔线。
    //    这些**可能**是瞬态的（拔了再插），必须 close 让重连去试。
    if (w.contains(QStringLiteral("写失败")) || w.contains(QStringLiteral("不可写"))
        || w.contains(QStringLiteral("打开"))   || w.contains(QStringLiteral("未打开"))
        || w.contains(QStringLiteral("超时"))   || w.contains(QStringLiteral("拔"))
        || w.contains(QStringLiteral("eio"))    || w.contains(QStringLiteral("断开")))
        return LinkFailureKind::DeviceIo;
    // ③ 配置类：重试必然同样失败，close 只会让日志每 2 秒刷一次。
    if (w.contains(QStringLiteral("未配置")) || w.contains(QStringLiteral("不支持的波特率"))
        || w.contains(QStringLiteral("未连接"))     // 上层"链路未连接"是状态提示，不是新故障
        || w.contains(QStringLiteral("仅支持 linux")))
        return LinkFailureKind::Config;
    return LinkFailureKind::Unknown;
}

bool linkFailureIsFatal(LinkFailureKind kind)
{
    switch (kind) {
    case LinkFailureKind::FrameStructure: return true;
    case LinkFailureKind::DeviceIo:       return true;
    // 配置错重开也没用；Unknown 保守起见**不**关（宁可少关也别连锁 abort）。
    case LinkFailureKind::Config:         return false;
    case LinkFailureKind::Unknown:        return false;
    }
    return false;
}

bool shouldReconnect(bool enabled, bool isOpen, bool isConnecting,
                     bool linkDead, qint64 sinceLastTryMs, qint64 minGapMs)
{
    if (!enabled) return false;
    // 握手中不重复 open（会 abort 正在进行的连接）
    if (isConnecting) return false;
    // ★ K33 核心：linkDead 时**忽略 isOpen**。
    //   "fd 还在 / socket 仍 Connected" 并不等于链路可用 —— 致命故障之后
    //   这个 isOpen 就是导致永久空转的那个假真值。
    if (isOpen && !linkDead) return false;
    // 重连退避：两次尝试之间至少 minGapMs（避免一断就 2ms 一次 fcntl）
    if (sinceLastTryMs >= 0 && sinceLastTryMs < minGapMs) return false;
    return true;
}

} // namespace write_state
