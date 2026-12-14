#pragma once
// ============================================================
// 测点地址配对的前置校验（第二轮审计 K44 / R2-U-10，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：`pages/TempMonitor.qml` 的地址配对每行直接调
// `pairWirelessPoint(index, hi.text || "0", lo.text || "0")`：
//   · **空框按 0 成对下发** —— 用户误留空、误点某行，温度点映射就被改成 0；
//   · 没有参数权限（不进密码门禁）；
//   · 没有对象确认（点一下就写主板）；
//   · 没有行级在途态（连点会重复下发成对写）。
// 地址配对改错后，现场看到的是"某个测点温度不对"，而根因是地址映射 ——
// 排查方向会被引到传感器上，代价很大。
//
// 这里把"什么输入才允许下发"抽成纯判据。要点：
//   · 空串 ≠ 0。必须显式拒绝，不能靠 `|| "0"` 兜底；
//   · 高低字各 16 位（1~4 个十六进制字符），且必须都能解析；
//   · 0x0000 是保留地址（从站广播），配对到它等于让该测点永远读不到。
// 抽成纯逻辑：这几种错法都是静默的（点一下就把错地址写进去了）。
// ============================================================

#include <QString>
#include <QtGlobal>

namespace point_addr {

// 保留地址：0x0000 是从站广播地址，任何测点都不能映射到它。
//   后端用整数参数时靠这个常量比对（int 参数无法表达"空"，所以
//   "空 vs 0" 的区分必须在 QML 侧完成）。
constexpr quint16 kReservedAddr = 0x0000;

// 地址合法性
enum class Verdict {
    Ok,             // 可以下发
    Empty,          // 至少一侧为空（★ 不许当 0 处理）
    BadFormat,      // 含非十六进制字符 / 过长
    Reserved,       // 0x0000 保留地址
    Duplicate       // 与另一个测点重复（同一地址两处映射，读数会打架）
};

// 解析 1~4 位十六进制。失败返回 false，**不把空串当成功**。
inline bool parseHex16(const QString& s, quint16* out)
{
    if (!out) return false;
    const QString t = s.trimmed();
    if (t.isEmpty() || t.size() > 4) return false;
    for (QChar c : t) {
        const ushort u = c.unicode();
        const bool hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f')
                      || (u >= 'A' && u <= 'F');
        if (!hex) return false;
    }
    bool ok = false;
    const uint v = t.toUInt(&ok, 16);
    if (!ok) return false;
    *out = quint16(v & 0xFFFF);
    return true;
}

// 单侧（高字或低字）校验：空 → Empty，格式错 → BadFormat，其余 Ok。
inline Verdict checkPart(const QString& s)
{
    const QString t = s.trimmed();
    if (t.isEmpty()) return Verdict::Empty;
    quint16 v = 0;
    if (!parseHex16(t, &v)) return Verdict::BadFormat;
    // 单侧为 0 是合法的（例如地址 0x0007 的低字就是 7，高字 0 也常见）
    return Verdict::Ok;
}

// 整对校验：两侧都要过，且合成后的地址不能是保留地址 0x0000。
//   hi/lo 是用户框里的原文
//   addrOut 合成结果（Ok 时有效）
inline Verdict checkPair(const QString& hi, const QString& lo, quint16* addrOut)
{
    const Verdict vh = checkPart(hi);
    if (vh != Verdict::Ok) return vh;
    const Verdict vl = checkPart(lo);
    if (vl != Verdict::Ok) return vl;
    quint16 h = 0, l = 0;
    if (!parseHex16(hi, &h) || !parseHex16(lo, &l)) return Verdict::BadFormat;
    const quint16 addr = quint16((h << 8) | (l & 0xFF));
    if (addr == 0x0000) return Verdict::Reserved;   // 0x0000 = 从站广播/保留
    if (addrOut) *addrOut = addr;
    return Verdict::Ok;
}

// 该输入是否允许启用"写入"按钮。
inline bool mayEnableWrite(const QString& hi, const QString& lo)
{
    return checkPair(hi, lo, nullptr) == Verdict::Ok;
}

// 给人看的中文原因（界面直接上屏，不要只说"格式错误"）。
inline QString verdictText(Verdict v)
{
    switch (v) {
    case Verdict::Ok:         return QString();
    case Verdict::Empty:      return QStringLiteral("高字/低字不能为空（空值不会被当成 0 下发）");
    case Verdict::BadFormat:  return QStringLiteral("只能填 1~4 位十六进制（0-9 / A-F）");
    case Verdict::Reserved:   return QStringLiteral("0x0000 是保留地址（从站广播），不能用于测点");
    case Verdict::Duplicate:  return QStringLiteral("该地址已被另一个测点占用，不能重复映射");
    }
    return QStringLiteral("地址不合法");
}

}  // namespace point_addr
