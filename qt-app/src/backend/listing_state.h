#pragma once
// ============================================================
// 闭锁态的三态呈现（第二轮审计 K07 / R2-F-07，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：安全操作页只看 `ctl.listed / ctl.noClose` 两个布尔：
//   · 外部机械挂牌让 0x0104=3 而本机掩码为 0 时，页面显示"未挂牌"并只给"挂牌"入口
//     —— 现场明明挂着牌，屏上却说没挂，还引导用户再挂一次；
//   · 线圈 13（禁止合闸）主板**没有回读位**，上电默认 false 就显示"已解除"
//     —— 那是"没下发过"，不是"柜内已解除"；
//   · `listingUnknown` 只在一次图用过，安全页完全没消费；
//   · `noCloseVerified` 每轮都写，QML 里从来没有读过。
// 于是"确定状态"与"其实不知道"在安全页长得一模一样，而这里正是误操作代价最大的页面。
//
// 为什么必须分这么细：0x0104 是**合并态**（点表缺口 Q8）——
//   3 = "禁止合闸有人操作"，但没说清是"禁止合闸"还是"挂牌"。
//   屏侧只能靠自己的掩码推断"是不是我下的"；掩码为空而值为 3 就是**来源不明**，
//   这时唯一正确的动作是"让操作员到柜前确认"，而不是猜一个再下发。
//
// 判据抽成纯逻辑：这几种状态的区分错法都是静默的（界面看着完全正常），
// 只有单测能钉住"不许把未知显示成确定值"。
// ============================================================

#include <QString>

namespace listing_state {

// 挂牌（线圈 14 / 0x0104）的五态
enum class Listed {
    Unknown,      // 0x0104 还没读到（上电窗口 / 断链）—— 不许显示成"未挂牌"
    NotListed,    // 读到且明确未挂牌
    Listed,       // 读到且确认已挂牌
    SourceUnknown,// 0x0104=3 但本机没有下发记录 —— 外部机械挂牌（Q8 合并态）
    NotVerified   // 刚下发、主板还没回读确认
};

// 禁止合闸（线圈 13）的四态 —— 它**没有回读位**，所以永远不可能"确认已解除"
enum class NoClose {
    Unknown,        // 还不知道（上电 / 断链）
    Applied,        // 屏侧下发过投入，掩码位在
    Released,       // 屏侧下发过解除，掩码位已清（仍只是"屏侧认知"）
    NotVerified     // 刚下发、回执到了但语义未确认
};

// 由后端字段推算挂牌态。
//   listingKnown     0x0104 是否读到过
//   listingState     0x0104 原值（0/1/2/3/4）
//   listingUnknown   后端判定的"来源不明"
//   maskListed       屏侧掩码里的挂牌位
//   pendingConfirm   有在途的挂牌/摘牌请求
inline Listed decideListed(bool listingKnown, int listingState,
                           bool listingUnknown, bool maskListed,
                           bool pendingConfirm)
{
    if (pendingConfirm) return Listed::NotVerified;
    if (!listingKnown)  return Listed::Unknown;
    // 来源不明优先级高于"值本身"：0x0104=3 但掩码为空时，
    // 无论怎么解读都不能给"已挂牌/未挂牌"的确定结论。
    if (listingUnknown) return Listed::SourceUnknown;
    if (listingState == 3) return maskListed ? Listed::Listed : Listed::SourceUnknown;
    return maskListed ? Listed::Listed : Listed::NotListed;
}

// 由后端字段推算禁止合闸态。
//   无回读位 → 只能表达"屏侧下发过什么"，不能表达"柜内现在是什么"。
inline NoClose decideNoClose(bool stateKnown, bool maskNoClose, bool pendingConfirm)
{
    if (pendingConfirm) return NoClose::NotVerified;
    if (!stateKnown)    return NoClose::Unknown;
    return maskNoClose ? NoClose::Applied : NoClose::Released;
}

// 该状态是否允许显示"确定"的结论（否则界面必须用灰/未知样式）。
// ★ 这是原文"来源不明时解除必须柜前确认，线圈 13 上电和断链恢复后不得显示确定已解除"的判据。
//   两个函数**故意不同名**：重载在 QML 侧无法区分，同名的 `isDefinite()`
//   会让调用方以为语义相同 —— 而它们的结论恰好相反（挂牌可以确定，禁止合闸永远不确定）。
inline bool listedIsDefinite(Listed s)
{
    return s == Listed::Listed || s == Listed::NotListed;
}
inline bool noCloseIsDefinite(NoClose s)
{
    // 禁止合闸**永远不可能是"确定"** —— 主板没有回读位，
    // Applied/Released 都只是屏侧认知，界面必须带"未确认"的语义。
    Q_UNUSED(s);
    return false;
}

// 挂牌动作按钮该显示什么文案（而不是简单的"已挂牌/未挂牌"二选一）。
inline QString listedChipText(Listed s)
{
    switch (s) {
    case Listed::Unknown:       return QStringLiteral("状态未知");
    case Listed::NotListed:     return QStringLiteral("未挂牌");
    case Listed::Listed:        return QStringLiteral("已挂牌");
    case Listed::SourceUnknown: return QStringLiteral("来源不明");
    case Listed::NotVerified:   return QStringLiteral("已下发未确认");
    }
    return QStringLiteral("状态未知");
}

inline QString noCloseChipText(NoClose s)
{
    switch (s) {
    case NoClose::Unknown:      return QStringLiteral("状态未知");
    case NoClose::Applied:      return QStringLiteral("已投入");
    case NoClose::Released:     return QStringLiteral("已解除（未确认）");
    case NoClose::NotVerified:  return QStringLiteral("已下发未确认");
    }
    return QStringLiteral("状态未知");
}

// 需要"到柜前确认"的警示（来源不明时解除挂牌是二次确认级风险）
inline bool listedNeedsCabinetCheck(Listed s)  { return s == Listed::SourceUnknown; }
inline bool noCloseNeedsCabinetCheck(NoClose s) { return s != NoClose::Unknown; }

}  // namespace listing_state
