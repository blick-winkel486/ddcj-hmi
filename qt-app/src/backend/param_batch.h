#pragma once
// ============================================================
// 参数批次终态的判定（第二轮审计 K43 / R2-F-21，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：QML 调 `applySettings()` 后无条件 `draft.commit()`，即使函数
// 因交叉校验失败提前 return 也标"已保存"；后端 `applyParamBatch()` 在
// `todo.isEmpty()` 时，即使 `skipped` 非空也写 Ack + 绿色"无需变更"。
// 于是正常 UI 就能在校验失败、全 skipped 或锁冲突时产生**假成功**，
// 直接破坏参数事实与审计可信度。
//
// 这里把"这一批到底算什么"抽成纯判据。它要回答的问题不只有"成/败"，
// 而是三种必须分开说的结局：
//   Dispatched  真的进入了下发闭环（后续由批次终态决定成败）
//   NothingToDo 一帧没发，但**原因正当**（全部未变）
//   Rejected    一帧没发，且**原因不正当**（校验失败 / 全被跳过 / 被锁）
//
// 关键区分点：**"无需变更"和"没下发"不是一回事**。
//   · 全部项与主板当前值一致 → 确实没什么可做，报成功是诚实的；
//   · 有项被 skip（如波特率枚举未定）或越界被拦 → 用户以为改了、实际没发，
//     报成功是**假成功**，必须按失败/部分处理。
// ============================================================

#include <QString>

namespace param_batch {

enum class Outcome {
    Dispatched,    // 至少一项进入下发闭环
    NothingToDo,   // 全部未变，一帧没发（正当）
    Rejected       // 校验失败 / 全被跳过 / 被锁，一帧没发（不正当）
};

// 根据各项计数推算结局。
//   willSend    真正会下发的项数（不带 skip 且通过白名单）
//   skipped     被跳过的项数（skip 标记 / 白名单拦下）
//   unchanged   与主板当前值一致、无需下发的项数
//   rejected    校验失败项数（>0 表示整批已被拒绝，优先级最高）
inline Outcome decide(int willSend, int skipped, int unchanged, int rejected)
{
    // 校验失败 → 整批拒绝，优先级最高（此时后面几个计数无意义）
    if (rejected > 0) return Outcome::Rejected;
    if (willSend > 0) return Outcome::Dispatched;
    // 一帧都不发：只有"全部未变、没有任何跳过"才算正当的 NothingToDo。
    // 有 skipped 就说明用户改了东西却没发出去 → 假成功，按 Rejected 处理。
    if (skipped > 0) return Outcome::Rejected;
    if (unchanged > 0) return Outcome::NothingToDo;
    // 全零：什么都没改也没跳过 —— 无动作可言，按 NothingToDo（不是失败）
    return Outcome::NothingToDo;
}

// 该结局是否允许把草稿标成"saved"。
// ★ 这是原文"由批次终态驱动 saved"的落点：只有真的进入下发闭环才允许 commit。
//   NothingToDo 不标 saved —— 因为没有任何帧，标 saved 会让"离页回滚"失效，
//   用户下次进来看到的是"已保存"，而主板那边什么都没变。
inline bool mayMarkSaved(Outcome o) { return o == Outcome::Dispatched; }

// 该结局在审计里应记成什么。
//   Dispatched → Ack（已交闭环，终态另记）
//   NothingToDo→ Ack（确实无需变更，可以算成功）
//   Rejected   → NoChange（不是"写失败"，而是"根本没写"，两者责任方不同）
inline const char* auditResult(Outcome o)
{
    switch (o) {
    case Outcome::Dispatched:  return "Ack";
    case Outcome::NothingToDo: return "Ack";
    case Outcome::Rejected:    return "NoChange";
    }
    return "NoChange";
}

// 该结局是否算"用户视角的成功"（决定提示用绿色还是黄色）。
inline bool isSuccessForUser(Outcome o)
{
    return o != Outcome::Rejected;
}

}  // namespace param_batch
