#pragma once
// ============================================================
// 媒体层纯逻辑（审计 G-022，2026-12-09）
// ------------------------------------------------------------
// 为什么单独拆出来：媒体层的几个判据（配额淘汰 / 录像时长分档 / 尺寸累加 /
// U 盘基设备名 / 文件名穿越检查）出过错但都是"静默算错"——
//   · 2026-10-28 sizeMb 逐位取数字 → 6 GB 上限从上线起没生效；
//   · 2026-11-02 trimType 恒删最新一份（循环结束 oldest 恒为 0）。
// 这些函数只依赖 QtCore（+ backend_util.h 的 sizeMb），放进 tests 工程即可
// 断言，不再需要起 MediaStore / GStreamer / QML。
//
// 约束：本文件**不得**依赖 QtGui / QtQuick（tests.pro 里只链 core/network/sql/gui）。
// ============================================================

#include <QString>
#include <QVariantList>
#include <QVector>

namespace media_logic {

// 录像时长（秒）→ 界面下拉框下标：<=90→0（1 分钟）、<=210→1（2 分钟）、
// <=420→2（5 分钟）、其余→3（10 分钟）。
int recordLenIndexFromSec(int sec);

// 时长合法性夹取：60..600 秒之外一律回默认 120 秒（settings.ini 被手改坏也不采信）。
int clampRecordLenSec(int sec);

// 列表里 type 匹配项的 sizeMb 累加（size 字段是 "1.5 MB"/"340 KB" 这种人读串）。
double sumTypeMB(const QVariantList& files, const QString& type);

// 配额淘汰计划：返回应从列表删除的下标，**降序**（最旧优先）。
// 列表约定为「新 → 旧」（MediaStore 用 prepend），所以同类最后一个匹配项最旧。
// 规则与历史 trimType 一致：段数 n<=maxCount 且容量 mb<=maxMB 即停；
// path 为空的 sim 演示条目同样进删除计划（不占盘，但也要从列表摘掉）。
QVector<int> planTrimIndices(const QVariantList& files, const QString& type,
                             int maxCount, double maxMB);

// 分区 → 基设备名（纯字符串口径，供 /sys 符号链接不可用时的兜底与单测）：
//   /dev/sda1 → sda，/dev/mmcblk1p1 → mmcblk1，/dev/nvme0n1p1 → nvme0n1。
// 无法识别返回空串（调用方不要把空串当设备名）。
QString baseDeviceName(const QString& devPath);

// 文件名是否可作为单个路径分量：非空、不含 '/'、不含 '\\'、不含 ".."。
// 供预览抽帧 / 导出入口复用，挡目录穿越。
bool isSafePathComponent(const QString& s);

// ★ 第二轮审计 K31（2026-12-12）：U 盘导出的持久化判定（纯逻辑，可单测）。
//   为什么把它从 media_store 的 IO 代码里抽出来：这四步的失败语义各有不同，
//   但在原实现里全被吞掉了（flush/fsync 返回值没人看），
//   结果"大小一致"就成了唯一判据 —— 而大小一致完全不代表数据落盘。
//   现场后果：用户看到"已导出"，回 PC 读才发现文件被截断 / 内容陈旧。
enum class PersistStep {
    Flush,      // QFile::flush   用户态缓冲 → 内核
    FileSync,   // fsync(文件 fd) 内核 → 盘
    Close,      // close() 后的 error() 检查
    DirSync,    // fsync(父目录 fd)：vfat 上决定"文件名是否真的存在"
    DirOpen,    // 打不开目录 = 无法确认目录项落盘
    SizeMatch   // 最后一道：盘上大小 == 源大小
};

// 每一步失败后是否必须让整次导出算失败。
// Flush/FileSync/DirSync/DirOpen/SizeMatch 必须失败（否则用户以为成功）；
// Close 只有在 error() 非 NoError 时才失败 —— 这个判定由调用方给 ok 标志。
bool persistStepFatal(PersistStep step);

// 给人看的中文原因（不含 errno 细节，调用方自行拼接系统错误串）。
QString persistStepReason(PersistStep step);

}  // namespace media_logic