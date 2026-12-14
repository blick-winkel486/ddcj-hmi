#pragma once
// ============================================================
// 媒体文件台账与配额（审计 G-040 拆分第一步，2026-12-10）
// ------------------------------------------------------------
// 从 MediaStore（1424 行巨石）里把"纯账目"这部分单拎出来：
//   · 目录扫描 → 条目列表（排序键、去重）
//   · 配额判定（选哪些删）与执行（删盘上文件 + 同步列表）
//   · 容量汇总 / 目录占用统计
// 录像会话、RTSP 源解析、抓图、导出、预览仍留在 MediaStore ——
// 那些与 QProcess / VideoView / 后台线程强耦合，不属"账目"。
//
// 依赖只到 QtCore + backend_util/media_logic，不碰 QtQuick/GStreamer，
// 以后可直接在本机单测（与 media_logic 同一套路）。
// 注意：排序与配额语义的**判据**仍在 media_logic（G-022 已有单测），
// 本模块只负责"拿到目录/列表后怎么用"这一层。
// ============================================================

#include <QFileInfo>
#include <QFileInfoList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace media_files {

// 目录扫描：只列文件，按 (lastModified, fileName) **升序**。
// ★ G-161 口径：QDir::Time 只到秒，同秒多文件顺序由文件系统决定；
//   升序 + 调用方 prepend 才能"最新在最上面"且结果可回归。
QFileInfoList sortedEntries(const QString& dirPath, const QStringList& nameFilters);

// 列表里已登记的路径集合（一次 O(n) 建 set，替代逐条线性查找）。
QSet<QString> knownPaths(const QVariantList& files);

// 单条文件记录。字段名/顺序即 QML 契约（name/size/time/type/path/sim），不得改名。
// sim 的语义：文件是真的，内容是测试画面 —— 由调用方按当前部署判断后传入。
QVariantMap makeEntry(const QFileInfo& fi, const QString& type, bool sim);

// 目录占用（MB，含子目录）。log/audit/face 只统计、不自动清理，见 MediaStore 配额表注释。
double dirSizeMb(const QString& dirPath);

// 某类文件的累计容量（MB，四舍五入到整数）。尺寸串解析走 backend_util::sizeMbChecked。
int totalMBofType(const QVariantList& files, const QString& type);

// 配额裁剪计划：应从列表删除的下标，**降序**（最旧优先）。
// 实现转发 media_logic::planTrimIndices（那里是唯一判据且有单测），
// 这里作为"台账视角"的统一入口，MediaStore 不再直接依赖 media_logic。
QVector<int> quotaPlan(const QVariantList& files, const QString& type,
                       int maxCount, int maxMB);

struct TrimReport {
    int removed = 0;               // 实际摘除的条目数（跳过导出中文件的不计）
    QStringList removedNames;
    // ★ 第二轮审计 K30（2026-12-12）：删除失败的条目。它们**必须留在列表里**，
    //   否则"账上少了一条、盘上还在"——界面显示的已用容量会凭空变小，
    //   用户以为清出了空间，下一轮配额又按同样的账继续判"还超"，永远清不完。
    //   调用方拿到这个列表应当提示用户（只读文件系统 / 被占用 / 权限），
    //   并在故障消失后靠下一轮配额自动重试。
    int failed = 0;
    QStringList failedNames;
};

// 按 quotaPlan 执行：删盘上文件 → 从列表 removeAt → 打日志。
// skipPaths：正在导出的源文件，本轮跳过（G-082，避免 worker 读到一半被删）。
// 不 emit 任何信号 —— 由调用方决定何时 fileChanged。
TrimReport applyQuota(QVariantList& files, const QString& type,
                      int maxCount, int maxMB, const QStringList& skipPaths);

}  // namespace media_files