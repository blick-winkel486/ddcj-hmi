#pragma once
// ============================================================
// 照片发布的顺序判据（第二轮审计 K18 / R2-M-07，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：录入时**先**把照片写到最终路径，**后**才查重/写库。
// 于是两条路都会破坏库图一致性：
//   ① 查重命中或 SQL 失败 → 照片留在目录里，与 face.db 无对应关系（孤儿）；
//   ② 文件名只到秒 → 同一秒连点两次"录入"，第二次 save 覆盖第一次的图，
//      随后 INSERT OR IGNORE 因 photo_path 的 UNIQUE 回滚 ——
//      库里留着第一次的 embedding，指向的却是第二次的图。
//
// 修法的顺序必须同时满足三个约束（缺一个就会留下不一致）：
//   1. 照片先落到**临时名**（`.part`），此时目录里还不是"一张已登记的照片"；
//   2. 库写成功后**原子改名**发布成正式名；
//   3. 任何一步失败都清理临时文件。
//
// 为什么不是"先入库再写照片"：那样写照片失败会留下"有记录没有图片"的死链，
// 而库是"这张脸存在与否"的唯一真相 —— 让库**最后**确认更安全。
//
// 抽成纯逻辑：这三种失败路径都不会报错（只会静默留下孤儿或错图），
// 只有单测能把顺序约束钉住。
// ============================================================

#include <QtGlobal>

namespace photo_publish {

// publish 的每一步结果
enum class Step {
    TmpSaved,      // 临时文件已写
    DbCommitted,   // 库已提交
    Renamed,       // 原子改名成功（= 正式发布）
    TmpFailed,     // 临时文件写失败
    DbFailed,      // 库写失败
    RenameFailed   // 改名失败（库已写入，文件没就位）
};

// 临时文件是否必须在此时清理。
//   规则：**只要最终没走到 Renamed，就不能把临时文件留在目录里**。
//   而 Renamed 之后临时名已经不存在（改名 = 消失），无需清理。
inline bool mustCleanupTmp(Step s)
{
    switch (s) {
    case Step::TmpFailed:    return false;   // 根本没写成功，没有文件可清
    case Step::DbFailed:     return true;    // 临时文件在，库没成 → 清
    case Step::RenameFailed: return false;   // 改名失败时临时名可能仍在，
                                             // 但**不能**在这里盲删：
                                             // 库已提交指向正式名，删了临时名会
                                             // 把唯一一份图像也弄没（见下方说明）
    case Step::TmpSaved:     return false;   // 中间态，等库结果
    case Step::DbCommitted:  return false;   // 等改名
    case Step::Renamed:      return false;   // 已发布，无临时名
    }
    return false;
}

// 这一步是否已经"照片正式发布完成"（可以认为库图一致）。
inline bool isPublished(Step s) { return s == Step::Renamed; }

// 这一步是否需要向用户报错。
//   ★ 关键：RenameFailed **必须报错**——库记录已写入且指向正式名，
//     而正式名不存在，这是比"录入失败"更严重的状态：
//     用户若以为是失败的而重试，会在库里堆出多条指向不存在文件的记录。
inline bool mustReportError(Step s)
{
    return s == Step::TmpFailed || s == Step::DbFailed || s == Step::RenameFailed;
}

// 失败后是否允许用户直接重试。
//   RenameFailed 不允许：库已有记录，重试会再插一条（UNIQUE 只在 photo_path 上，
//   换了文件名就能插进去），结果更乱。必须先处理那条悬空记录。
inline bool mayRetryDirectly(Step s)
{
    if (s == Step::TmpFailed) return true;
    if (s == Step::DbFailed)  return true;
    return false;    // RenameFailed：库已改，不能盲目重试
}

// 文件名唯一性：毫秒 + 单调序号，同秒内不撞。
// 返回 true 表示这个文件名可以安全用于"新的、尚未登记的"照片。
inline bool fileNameIsUniqueByConstruction(bool hasMillis, bool hasSequence)
{
    return hasMillis && hasSequence;
}

}  // namespace photo_publish
