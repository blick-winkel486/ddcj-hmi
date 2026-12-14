#pragma once
// ============================================================
// 审计导出的纯逻辑（第二轮审计 K36，2026-12-12）
// ------------------------------------------------------------
// 原实现 `exportCsvEx()` 先 `query()` 把**整个结果集**物化成 QVariantList，
// 再逐行写 CSV。两条后果：
//   · 200 MB 库（按报告的年写量上限估算）→ 几十万行 × 11 列 QVariantMap，
//     RSS 峰值可能上百 MB，2 GB 内存的板子上足以把 GUI 卡住甚至 OOM；
//   · 这个函数由 `AppCore` 的 QML 调用点**同步**调用（app_core.cpp:832-867），
//     意味着导出的整个时长里 Modbus 轮询与触控都不响应。
//
// 现场表现：点「导出审计」，界面卡几秒到几十秒，期间通信判超时。
//
// 修法分两层：
//   ① 逐行取、逐行写（forward-only 游标），RSS 与行数无关 —— 这是本次改的重点；
//   ② 是否要真正挪到后台线程，取决于板上实测时长，需真机数据后再定
//      （本文件只提供可判定的阈值，不擅自改调用方的线程模型）。
//
// 这里放的是纯判据：什么时候该提示"数据量大、请稍候"、CSV 头、单行拼装。
// ============================================================

#include <QDate>
#include <QDateTime>
#include <QString>
#include <QStringList>

namespace audit_export {

// 导出规模的提示阈值（行）。达到就该在界面上先给一句"数据量大，正在导出"，
// 而不是让用户对着卡住的界面反复点。
constexpr int kWarnRows = 20000;
// 超过这个量级必须后台化（当前实现仍是同步，这条用于日志告警与后续排期依据）。
constexpr int kMustBackgroundRows = 100000;

// 是否需要给用户"正在导出"的提示。
inline bool shouldWarnLong(int totalRows) { return totalRows >= kWarnRows; }
// 是否已到"必须挪后台"的量级（当前同步实现下，用它决定要不要先告警）。
inline bool mustBackground(int totalRows) { return totalRows >= kMustBackgroundRows; }

// CSV 表头（**必须** QStringLiteral 形态给 QTextStream）。
// 写成 ts << "序号,..." 会走 const char* 重载 → 字节被当 Latin-1 再按 UTF-8 编一遍，
// Excel 打开表头是 "åºå·" 这种乱码、数据行却正常。2026-10-28 实测踩过。
inline QString headerLine()
{
    return QStringLiteral("序号,时间,类别,操作,目标,值,结果,原因,认证方式,操作人,来源\n");
}

// 单行的列名顺序（与 headerLine 必须一一对应；改一处就要改另一处，这里只做记录）。
inline QStringList columns()
{
    return {QStringLiteral("序号"), QStringLiteral("时间"), QStringLiteral("类别"),
            QStringLiteral("操作"), QStringLiteral("目标"), QStringLiteral("值"),
            QStringLiteral("结果"), QStringLiteral("原因"), QStringLiteral("认证方式"),
            QStringLiteral("操作人"), QStringLiteral("来源")};
}

// ============================================================
// ★ 第二轮审计 K36 / R2-A-14（2026-12-12）：区间端点解析的**唯一**实现。
// ------------------------------------------------------------
// 为什么必须只留一份：原本 `AuditLog::query()` 有一份 `isoToEpoch()`（支持
// "yyyy-MM-dd" 整天、含半开上界 +86400），而我这轮改写 exportCsvEx 时又手写了
// 一份 `QDateTime::fromString(Qt::ISODate)` + `epoch <= hi` —— 两套判据立刻漂移：
//   · 纯日期上界：query 走"次日 0 点半开"，export 走"当日 0 点闭区间"
//     → 导出比界面少一整天的数据，而且不会报错；
//   · 格式兼容：query 认 "yyyy-MM-dd HH:mm:ss"，export 只认 ISO。
// 这正是审计原文"同步/异步策略共用纯判定函数，避免继续两套实现漂移"要防的东西。
//
// 语义（与 query() 原有行为逐条一致，不引入新口径）：
//   · "yyyy-MM-dd"        → 下界当天 00:00:00；上界 = 次日 00:00:00（半开）
//   · "yyyy-MM-dd HH:mm:ss" 或 ISO → 下界该秒；上界该秒 +1（半开，含该秒）
//   返回 false = 无法解析，调用方必须**拒绝**而不是忽略边界
//   （R2-A-14 第 ③ 点：非法日期直接拒绝，否则会静默扩大成全量导出）。
// ============================================================
inline bool isoToEpoch(const QString& iso, bool upperExclusive, qint64* outEpoch)
{
    if (!outEpoch) return false;
    const QString s = iso.trimmed();
    if (s.isEmpty()) return false;
    QDateTime dt;
    if (s.length() == 10) {
        const QDate d = QDate::fromString(s, QStringLiteral("yyyy-MM-dd"));
        if (d.isValid()) dt = d.startOfDay();
    } else {
        dt = QDateTime::fromString(s, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!dt.isValid()) dt = QDateTime::fromString(s, Qt::ISODate);
    }
    if (!dt.isValid()) return false;
    qint64 sec = dt.toSecsSinceEpoch();
    if (upperExclusive)
        sec += (s.length() == 10) ? 86400 : 1;   // 纯日期跨整天 / 完整时刻含该秒
    *outEpoch = sec;
    return true;
}

}  // namespace audit_export
