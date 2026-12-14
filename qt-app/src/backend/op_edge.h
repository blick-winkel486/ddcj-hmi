#pragma once
// ============================================================
// 开入/人体 边沿检测（第二轮审计 K12 / R2-F-14，2026-12-12）
// ------------------------------------------------------------
// 需求：「有人操作柜内时录柜内 IPC」。触发源是 0x0100 的机械开入位与
// 0x0106.15 的人体位。原实现里 `checkOperationEdges()` 的唯一调用点在
// mock tick 里、还被一个恒为 true 的开关挡着 —— **从来没跑过**，
// 源码末尾也明写着"尚未实现"。于是现场机械操作和仅靠近柜体都不会起段。
//
// 为什么必须抽成纯逻辑：这条判据的错法都是"静默"的 ——
//   · 把**断链恢复**当成一次真实操作 → 白录一段，取证链里多一条假记录；
//   · 把同一轮里多个位的变化算成多次 → 一次操作录好几段，段数配额（≤12）被吃光；
//   · 抖动不去抖 → 触点弹跳一次起好几段。
// 三种都不会报错，只会让录像/记录看起来"有东西"但不可信。所以要在单测里钉住。
//
// 关键不变量：**只有"上一个状态也已知"时，0→1 才算真实上升沿**。
//   prevKnown=false（启动首帧 / 断链刚恢复）→ 无论当前是 0 还是 1，都只
//   "建立基线"，不触发。这正是原文"断链恢复不得把未知→1 当作真实操作"。
// ============================================================

#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace op_edge {

// 一位的变化结果。
enum class Transition {
    None,       // 没变 / 或基线未建立（不触发）
    Rising,     // 真实 0→1（要触发录像/记录）
    Falling     // 1→0（仅记录，通常不单独触发录像）
};

// 单 bit 的边沿判定。
//   prevKnown  上一帧是否可信（false = 首帧或刚断链恢复）
//   prev       上一帧的位值（prevKnown 为 false 时无意义）
//   cur        本帧的位值
// 规则：
//   · !prevKnown        → None（只建立基线，绝不触发）
//   · prev==false&&cur  → Rising
//   · prev&&!cur        → Falling
//   · 其余              → None
inline Transition bitEdge(bool prevKnown, bool prev, bool cur)
{
    if (!prevKnown) return Transition::None;
    if (!prev && cur) return Transition::Rising;
    if (prev && !cur) return Transition::Falling;
    return Transition::None;
}

// 一组 bit 的判定结果：哪些位置出现了上升沿。
//   prevKnown  整块上一帧是否可信（信息区长度不够 / 断链 → false）
//   prev/cur   位向量（调用方按固定顺序填，见 kInputOrder / kHumanIndex）
// 返回：出现上升沿的下标（升序）。空 = 本帧无真实上升沿。
// 注意：一次有效帧里如果同时有多个位上升（例如有人同时动了两路），
// 这里会**全部返回**，由调用方决定合并成一次录像而不是起多段。
inline QVector<int> risingIndices(bool prevKnown,
                                  const QVector<int>& prev,
                                  const QVector<int>& cur)
{
    QVector<int> out;
    if (!prevKnown) return out;                  // 基线未建立 → 一个都不触发
    const int n = qMin(prev.size(), cur.size());
    for (int i = 0; i < n; ++i) {
        if (bitEdge(true, prev.at(i) != 0, cur.at(i) != 0) == Transition::Rising)
            out.append(i);
    }
    return out;
}

// 去抖：连续 N 帧为 1 才算稳定上升沿。
//   streak    该位已连续为 1 的帧数（调用方维护）
//   need      需要连续几帧（信息区 500ms 轮询，2 帧 ≈ 1 秒）
inline bool debouncedRising(int streak, int need)
{
    if (need <= 0) need = 1;
    return streak >= need;
}

// 触发原因 → 给录像/记录用的标签（界面与审计共用一套词）。
inline QString reasonText(int index, bool human)
{
    if (human) return QStringLiteral("人体感应");
    switch (index) {
    case 0: return QStringLiteral("合闸开入");
    case 1: return QStringLiteral("分闸开入");
    case 2: return QStringLiteral("试验位置");
    case 3: return QStringLiteral("工作位置");
    case 4: return QStringLiteral("接地开入");
    case 5: return QStringLiteral("储能开入");
    default: return QStringLiteral("备用开入%1").arg(index);
    }
}

}  // namespace op_edge
