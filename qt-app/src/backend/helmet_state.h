#pragma once
// ============================================================
// 安全帽状态的显式四态（第二轮审计 K24，2026-12-12）
// ------------------------------------------------------------
// 原实现的安全帽只有"未戴计数 > 0"和"false"两种表现：
//   · 模型没加载 / 取不到帧 / 推理失败 → hOk=hNo=0 → 看起来"没人未戴"
//     → **fail-open**：风险操作照常放行；
//   · 未戴检出后靠 30 秒墙钟清除 → 30 秒后即使画面里还站着没戴的人，
//     拦截也自己解除了；
//   · 弹层在打开瞬间快照一次，期间状态变化不影响弹层文案。
//
// 现场代价不对称：把"不知道"当成"没违规"会让人不戴安全帽进柜操作；
// 把"已知违规"迟迟不放，最多多拦几次（有 password_override 兜底）。
// 所以**未知必须按风险侧处理**，而不是按安全侧。
//
// 四态语义：
//   Unknown     还不知道（未启动/无帧/模型故障/首轮还没跑）
//   Compliant   本轮确实检出"都戴着"（有帧、模型在、无未戴）
//   Violation   本轮确实检出未戴（且在保持窗口内）
//   Fault       模型或取帧持续故障（与 Unknown 分开：一个是要等，一个要修）
//
// 抽成纯逻辑是为了单测：这四个状态直接决定"能不能下发高风险动作"。
// ============================================================

#include <QtGlobal>

namespace helmet_state {

enum class State { Unknown, Compliant, Violation, Fault };

// 根据"本轮推理是否有效 + 检出计数"推算新状态。
//   frameOk     本轮是否真的拿到帧
//   modelOk     安全帽模型是否可用
//   helmetNo    本轮检出的未戴人数
// 注意：**不需要上一次状态**。每轮都按本轮的三个事实重新判定 ——
//   状态是"当前事实的函数"，不是累积量；带上 prev 只会引入"上次说合规所以这次
//   也算合规"的粘滞，恰恰是本轮要消除的东西。Uncertain→Fault 的区分靠
//   modelOk，不靠 prev。
inline State next(bool frameOk, bool modelOk, int helmetNo)
{
    // 模型不可用 = Fault（要人去修，不是"再等等"）
    if (!modelOk) return State::Fault;
    // 有模型但没帧 = Unknown（可能是摄像头还没起来，等下一轮）
    if (!frameOk) return State::Unknown;
    // 有效一轮：以本轮检出为准
    if (helmetNo > 0) return State::Violation;
    return State::Compliant;
}

// 推理错误不能与“本轮没有检出”共用 helmetNo==0。
// inferenceOk=false 时：有帧属于模型/推理故障，无帧属于状态未知；两者都继续拦截。
inline State nextFromInference(bool frameOk, bool modelOk, bool inferenceOk, int helmetNo)
{
    if (!inferenceOk) return frameOk ? State::Fault : State::Unknown;
    return next(frameOk, modelOk, helmetNo);
}

// 高风险动作是否必须被**拦住**（fail-closed）。
//   · Violation → 拦
//   · Unknown / Fault → **也拦**（原文的核心：未知不能冒充合规）
//   · Compliant → 放行
//   这个取舍是安全侧的：宁可多拦几次（还有 password_override 兜底），
//   也不让"不知道"变成"没违规"。
inline bool mustBlock(State s)
{
    return s != State::Compliant;
}

// 是否可以在顶栏显示"已戴安全帽/正常"——只有 Compliant 才配显示确定的好消息。
inline bool canClaimCompliant(State s) { return s == State::Compliant; }

// 需要人工介入的故障（模型/取帧持续坏）——与"还在等"的 Unknown 分开提示。
inline bool needsAttention(State s) { return s == State::Fault; }

// 给人看的中文状态名（界面/审计共用一套词，避免两处措辞漂移）。
inline const char* text(State s)
{
    switch (s) {
    case State::Unknown:   return "状态未知（取不到帧）";
    case State::Compliant: return "已戴安全帽";
    case State::Violation: return "未戴安全帽";
    case State::Fault:     return "安全帽检测故障";
    }
    return "状态未知";
}

// 是否可以据此**解除**已有的拦截：只有明确合规才允许解除。
//   原来靠"30 秒没再检出未戴就自己解除"——那在画面静止、人还在的情况下
//   等于假解除。现在只有真检出合规才解。
inline bool mayClearViolation(State s) { return s == State::Compliant; }

// 锁存违规与瞬时计数分离：锁存期间只能显示最近一次真实违规人数。
inline int visibleViolationCount(bool latchedViolation, int latchedCount, int currentCount)
{
    return latchedViolation ? qMax(0, latchedCount) : qMax(0, currentCount);
}

}  // namespace helmet_state
