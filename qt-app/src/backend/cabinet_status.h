#pragma once
// ============================================================
// 柜内位置信号的自洽性检查（纯逻辑，可单测；只依赖 QtCore）
// ------------------------------------------------------------
// 老板说的「触点有没有合上」，在你们系统里**已经是开关量**：
//   主板点表的 0x0100 区带 inClose/inOpen/inTest/inWork/inEarth/inStore 六位
//   （解析见 info_parse.h 的 InfoSnapshot，业务侧用 op_edge.h 的文案）。
//   所以这里不做"看图判合闸"—— 柜内黑暗、机构被遮挡、视觉判合分不可靠，
//   而且真正的判据是电气触点本身。
//
// 本模块只干一件事：**检查信号自己是否自洽**。
//   · 合位与分位同时为真 → 辅助触点接错 / 粘连 / 点表语义不符
//   · 接地位与工作位同时为真 → 手车位置与接地刀闸矛盾（同样不正常）
// 这类矛盾以前只在界面上"两个灯都亮"，没人会当成故障看。
//
// ★ 0x0100 各位的语义仍有 Q8 未回（主板方），所以判据按**当前代码语义**
//   实现，产出文案里带上"语义待确认"，避免被当成最终结论。
// ★ 视觉识别机械指示牌（储能/手车/接地牌）是另一条路，属 Phase 3，
//   本模块不涉及。
// ============================================================

#include <QString>
#include <QStringList>
#include <QVector>

namespace cabinet_status {

struct Positions {
    bool closed = false;   // 合位
    bool open   = false;   // 分位
    bool test   = false;   // 试验位置
    bool work   = false;   // 工作位置
    bool earth  = false;   // 接地
    bool store  = false;   // 储能
};

inline Positions fromBits(bool inClose, bool inOpen, bool inTest,
                          bool inWork, bool inEarth, bool inStore)
{
    Positions p;
    p.closed = inClose;
    p.open   = inOpen;
    p.test   = inTest;
    p.work   = inWork;
    p.earth  = inEarth;
    p.store  = inStore;
    return p;
}

// 是否读到过任何一位为真（全 0 = 主板还没上送 / 未接，不应当成"全都分位"）
inline bool hasAnyKnown(const Positions& p)
{
    return p.closed || p.open || p.test || p.work || p.earth || p.store;
}

struct Anomaly {
    QString code;    // 稳定标识（审计/日志用，别改字面）
    QString text;    // 给人看的一句话
};

inline QVector<Anomaly> anomalies(const Positions& p)
{
    QVector<Anomaly> out;
    if (p.closed && p.open) {
        out.append({QStringLiteral("pos_closed_and_open"),
                    QStringLiteral("合位与分位同时为真（辅助触点接错/粘连，或点表语义待确认）")});
    }
    if (p.earth && p.work) {
        out.append({QStringLiteral("pos_earth_and_work"),
                    QStringLiteral("接地位与工作位同时为真（手车位置与接地刀闸矛盾，或点表语义待确认）")});
    }
    if (p.test && p.work) {
        out.append({QStringLiteral("pos_test_and_work"),
                    QStringLiteral("试验位与工作位同时为真（手车位置矛盾，或点表语义待确认）")});
    }
    return out;
}

// 一句话描述（界面直接用）
inline QString describe(const Positions& p)
{
    if (!hasAnyKnown(p)) return QStringLiteral("位置未知（未读到开入位）");

    QStringList parts;
    if (p.closed) parts << QStringLiteral("合位");
    if (p.open)   parts << QStringLiteral("分位");
    if (p.work)   parts << QStringLiteral("工作位");
    if (p.test)   parts << QStringLiteral("试验位");
    if (p.earth)  parts << QStringLiteral("接地");
    if (p.store)  parts << QStringLiteral("储能");
    return parts.join(QStringLiteral(" · "));
}

} // namespace cabinet_status
