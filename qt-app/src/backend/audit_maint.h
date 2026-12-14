#pragma once
// ============================================================
// 审计库维护的纯判据（第二轮审计 K35，2026-12-12）
// ------------------------------------------------------------
// 背景：AuditLog::maintainAsync 的后台线程原来**每 6 小时无条件 VACUUM**。
// VACUUM 会把整个库文件重写一遍，eMMC 写放大量级 = "库多大就写多少"；
// 而审计库长期只有几百 KB 到几 MB、一天几十条记录 —— 绝大多数轮次其实
// 一行都没删，却照样全库重写一次。这是固定写放大，不是按需维护。
//
// 判据分两件事：
//   1) 这轮到底删掉多少行？（removed）
//   2) 该不该压实？
//        · 删掉的量达到"值得一提"的阈值 → 压实（文件里确实有一大块空闲页）
//        · 或体积**确实超过**上限 → 压实（不压实量不准，体积闸收敛不了）
//        · 其余 → 不压实，省下一次全库重写
// 抽成纯函数是为了可单测：这些数字直接决定 eMMC 寿命。
// ============================================================

#include <QtGlobal>

namespace audit_maint {

// "删得够多才值得压实"的单轮阈值（行）。
// 取值理由：审计记录约 139 B/行（维护代码里的均值兜底），1000 行 ≈ 136 KB；
// 低于这个量级压实的收益小于一次全库重写的代价。
constexpr int kMinRowsToVacuum = 1000;

// 是否应当执行 VACUUM。
//   removedRows  本轮删除行数
//   curBytes     本轮结束时的库文件大小
//   maxBytes     体积上限（<=0 表示不设上限）
inline bool shouldVacuum(int removedRows, qint64 curBytes, qint64 maxBytes)
{
    // 超闸必须压实：DELETE 只把页标空闲，不压实体积闸永远收敛不了。
    if (maxBytes > 0 && curBytes > maxBytes) return true;
    // 删得够多才值得全库重写一次。
    return removedRows >= kMinRowsToVacuum;
}

// 给日志用的一句话分类（便于现场判断"为什么这轮没压"）。
inline const char* vacuumReason(int removedRows, qint64 curBytes, qint64 maxBytes)
{
    if (maxBytes > 0 && curBytes > maxBytes) return "体积超过上限，必须压实才量得准";
    if (removedRows >= kMinRowsToVacuum)     return "本轮删除量达到阈值，压实回收空间";
    return "删除量低于阈值且未超闸，跳过压实（省一次全库重写）";
}

}  // namespace audit_maint
