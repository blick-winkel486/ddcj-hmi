#pragma once
// ============================================================
// 活动录像会话的路径契约（第二轮审计 K28 / R2-M-24，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷（两条，同一根因：**没有"这次录制的文件属于谁"的统一契约**）：
//   ① 扫描/清盘/配额 都不识别 `m_rec`（正在录的会话），只看台账里有什么；
//   ② 手动删除时用 `<stem>.mp4`（会话登记的单文件路径）去和实际 `<stem>_00.mp4`
//      （分段录像的真实文件名）逐个 `==` 比对 —— **分段保护必然失配**，
//      于是"正在录的那一段"可以直接被删掉。
//
// 为什么不能只在删除里加一段 if：删盘、配额淘汰、预览、导出四条路径
//   各写一遍"这个文件是不是活动会话的"，必然漏掉某条（原文说的"规则散在
//   scan/trim/delete 里"就是这个意思）。所以抽成一份判据，四条路径都查它。
//
// 本文件的语义只有一个问题：**给定一个盘上文件名，它是否属于某个正在录的会话？**
//   · 单文件会话：`<stem>.mp4`
//   · 分段会话：  `<stem>_00.mp4`、`<stem>_01.mp4` …（splitmuxsink 的段号）
// 两者都必须命中，否则分段录像的活动段会被当成"可删的旧文件"。
//
// 抽成纯逻辑：这两条的错法都是静默的（删掉正在写的文件不会报错，
// 只表现为"录像结尾放不出来"或"空间没释放"）。
// ============================================================

#include <QString>
#include <QStringList>

namespace rec_session {

// 会话（一次录制）的登记路径是无扩展名的 base，还是带 .mp4 的单文件路径？
// 现有实现登记的是 `<stem>.mp4`，而分段产物是 `<stem>_NN.mp4`。
// 本函数把 `<stem>.mp4` 归一成 `<stem>`，便于统一比对。
inline QString baseOf(const QString& path)
{
    const int dot = path.lastIndexOf(QLatin1Char('.'));
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    // 只在"点在最后一段里"时才当扩展名（避免把目录名里的点当扩展名）
    if (dot > slash) return path.left(dot);
    return path;
}

// 该盘上文件是否属于给定会话的 base。
//   filePath  盘上的文件名（可能是 <stem>.mp4 或 <stem>_00.mp4）
//   sessBase  会话登记路径归一后的 base（不含扩展名）
// 规则：
//   · 完全相同（单文件会话）
//   · 以 `<sessBase>_` 开头且以 `.mp4` 结尾（分段会话）
// 注意必须带下划线：否则 `<stem>2_00.mp4` 会被误判成 `<stem>1` 的段
//   （stem 本身以数字结尾时很常见，见生成处 `..._通道3_...`）。
inline bool fileBelongsToSession(const QString& filePath, const QString& sessBase)
{
    if (sessBase.isEmpty()) return false;
    const QString fb = baseOf(filePath);
    if (fb == sessBase) return true;                       // 单文件
    // 分段：<sessBase>_<seq>
    if (!fb.startsWith(sessBase)) return false;
    const QString suffix = fb.mid(sessBase.size());
    if (suffix.isEmpty() || suffix.at(0) != QLatin1Char('_')) return false;
    // 后半个必须是纯数字段号（允许 00/01…，也允许不补零）
    const QString seq = suffix.mid(1);
    if (seq.isEmpty()) return false;
    for (QChar c : seq) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
    }
    return true;
}

// 给定盘上文件与**所有**活动会话的 base 列表，判断它是否被占用。
//   activeBases  活动会话的 base 列表（由 media_store 从 m_rec 汇总）
inline bool isProtectedByActiveSession(const QString& filePath,
                                       const QStringList& activeBases)
{
    for (const QString& b : activeBases)
        if (fileBelongsToSession(filePath, b)) return true;
    return false;
}

// 删除/淘汰前的统一门禁：该文件能不能动。
//   返回 false 时会带上人话原因，供界面直接显示。
inline bool mayTouch(const QString& filePath, const QStringList& activeBases,
                     QString* why)
{
    if (isProtectedByActiveSession(filePath, activeBases)) {
        if (why) *why = QStringLiteral("该文件属于正在进行的录像，先停录再操作");
        return false;
    }
    if (why) why->clear();
    return true;
}

}  // namespace rec_session
