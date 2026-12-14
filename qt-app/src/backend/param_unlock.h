#pragma once
// ============================================================
// 参数页解锁生命周期（第二轮审计 K14 / R2-F-22，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：`ParamSettings.qml` 的 `unlocked` 只在构造时 false，除手动点"锁定"
// 之外**从不复位**。而本页是常驻 Loader（切走不销毁），于是：
//   用户 A 解锁 → 离开 → 用户 B 直接切回来 → 参数修改区仍可写。
// 现场是同一个柜前的物理终端，"换个人就不算"这个前提并不成立 ——
// 需求写的是"进入参数设置需操作密码"，那就是每次进入都要验。
//
// 三个作废来源（原文"离页/熄屏/密码变更强制重新锁定"）：
//   · 离开页面            → 下次进入必须重验
//   · 熄屏（0x0038 到时） → 屏黑了就没人守着，唤醒后必须重验
//   · 管理员密码已变更    → 改密码本身的意义就是把权限收回来
//
// 为什么抽成纯逻辑：这三条的错法都是"少做一条"，而且少做不会报错 ——
// 界面看着完全正常，只是"密码门禁"变成了装饰。必须在单测里逐条钉住。
// ============================================================

#include <QString>

namespace param_unlock {

// 作废原因（与 AppCore::invalidateParamUnlock(reason) 传入的字符串对应，
// 这里用枚举是为了让"漏掉一个来源"在编译期就能发现）。
enum class InvalidateReason {
    PageLeft,       // 离开页面
    Blanked,        // 熄屏
    AdminCodeChanged,// 管理员密码变更
    Manual          // 用户手动点"锁定"
};

// 该原因是否**必须**作废解锁（三条安全来源都是 true）。
// 预留这个函数是为了将来若加入"临时豁免"时有唯一落点，而不是散在 QML 里。
inline bool mustInvalidate(InvalidateReason r)
{
    switch (r) {
    case InvalidateReason::PageLeft:        return true;
    case InvalidateReason::Blanked:         return true;
    case InvalidateReason::AdminCodeChanged:return true;
    case InvalidateReason::Manual:          return true;
    }
    return true;   // 默认 fail-closed：不认识的来源也当作要作废
}

// 给用户看的中文原因（界面在复位后要说明"为什么又锁上了"，
// 否则用户以为界面抽风，而实际这正是安全边界生效的证据）。
inline QString reasonText(InvalidateReason r)
{
    switch (r) {
    case InvalidateReason::PageLeft:         return QStringLiteral("已离开页面");
    case InvalidateReason::Blanked:          return QStringLiteral("屏幕已熄屏");
    case InvalidateReason::AdminCodeChanged: return QStringLiteral("管理员密码已变更");
    case InvalidateReason::Manual:           return QStringLiteral("已手动锁定");
    }
    return QStringLiteral("已重新锁定");
}

// 解锁状态下，当前是否还应保持解锁。
// 语义：只要触发了任一作废来源，就必须回到未解锁 —— 不接受"再确认一下"之类的中间态。
inline bool remainsUnlocked(bool unlockedBefore, bool invalidateFired)
{
    return unlockedBefore && !invalidateFired;
}

}  // namespace param_unlock
