// ============================================================
// 媒体文件台账与配额实现（审计 G-040）
// ============================================================

#include "media_files.h"

#include "backend_util.h"
#include "media_logic.h"

#include <algorithm>

#include <QDebug>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>

namespace media_files {

QFileInfoList sortedEntries(const QString& dirPath, const QStringList& nameFilters)
{
    QDir d(dirPath);
    if (!d.exists()) return QFileInfoList();
    QFileInfoList list = d.entryInfoList(nameFilters, QDir::Files);
    std::stable_sort(list.begin(), list.end(),
                     [](const QFileInfo& a, const QFileInfo& b) {
        if (a.lastModified() != b.lastModified())
            return a.lastModified() < b.lastModified();
        return a.fileName() < b.fileName();
    });
    return list;
}

QSet<QString> knownPaths(const QVariantList& files)
{
    QSet<QString> known;
    known.reserve(files.size());
    for (const QVariant& v : files)
        known.insert(v.toMap().value(QStringLiteral("path")).toString());
    return known;
}

QVariantMap makeEntry(const QFileInfo& fi, const QString& type, bool sim)
{
    return QVariantMap{
        {"name", fi.fileName()},
        {"size", sizeText(fi.size())},
        {"time", fi.lastModified().toString(QStringLiteral("MM-dd hh:mm"))},
        {"type", type},
        {"path", fi.absoluteFilePath()},
        {"sim",  sim}};
}

double dirSizeMb(const QString& dirPath)
{
    double mb = 0.0;
    QDirIterator it(dirPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        mb += double(it.fileInfo().size()) / 1048576.0;
    }
    return mb;
}

int totalMBofType(const QVariantList& files, const QString& type)
{
    return int(media_logic::sumTypeMB(files, type) + 0.5);
}

QVector<int> quotaPlan(const QVariantList& files, const QString& type,
                       int maxCount, int maxMB)
{
    return media_logic::planTrimIndices(files, type, maxCount, double(maxMB));
}

TrimReport applyQuota(QVariantList& files, const QString& type,
                      int maxCount, int maxMB, const QStringList& skipPaths)
{
    TrimReport rep;
    const QVector<int> plan = quotaPlan(files, type, maxCount, maxMB);
    if (plan.isEmpty()) return rep;

    double mb = media_logic::sumTypeMB(files, type);
    int n = 0;
    for (const QVariant& v : files)
        if (v.toMap().value(QStringLiteral("type")).toString() == type) ++n;

    // plan 是降序（下标大 = 更旧），按序 removeAt 不会让剩余下标串位。
    for (int at : plan) {
        if (at < 0 || at >= files.size()) continue;
        const QVariantMap m = files.at(at).toMap();
        // ★ G-178：尺寸串解析失败不再与"0 MB"折叠。按 0 扣减会让容量账少算，
        //   这里显式判 ok：坏串只告警、不扣减，容量真值由总量回算兜底。
        double thisMb = 0.0;
        if (!sizeMbChecked(m.value(QStringLiteral("size")).toString(), &thisMb)) {
            qWarning().noquote() << "[文件] 尺寸串无法解析，本条不计入容量扣减:"
                                 << m.value(QStringLiteral("name")).toString()
                                 << m.value(QStringLiteral("size")).toString();
        }
        const QString path = m.value(QStringLiteral("path")).toString();
        // ★ G-082：正在导出的源文件跳过（超出的配额等导出完成后的下一轮再清）
        if (!path.isEmpty() && skipPaths.contains(path)) {
            qInfo() << "[文件] 跳过导出中的文件（本轮不清）:" << path;
            continue;
        }
        // path 为空的是演示条目（sim），本来就没占盘，直接摘掉不算删除
        // ★ 第二轮审计 K30（2026-12-12）：`QFile::remove` 失败必须 continue。
        //   原实现失败只 qWarning，紧接着照样 removeAt + 扣容量 + ++removed ——
        //   盘上文件还在，账上却已经消失。两个后果都很难查：
        //     ① 界面"已用 x MB"凭空变小，用户以为清出了空间；
        //     ② 下一轮配额又按同样的列表判超，同样的文件被判"最旧"再删一次，
        //        日志里反复出现同一行，容量却永远降不下来。
        //   现在只有"实体确删"或"本来就没实体（sim/不存在）"才改账；失败保留
        //   条目并记入 failed，由调用方提示 + 下一轮自动重试。
        if (!path.isEmpty() && QFile::exists(path) && !QFile::remove(path)) {
            qWarning().noquote() << "[文件] 删不掉旧文件（只读文件系统/被占用/权限？），"
                                    "条目保留、容量不扣减:" << path;
            ++rep.failed;
            rep.failedNames << m.value(QStringLiteral("name")).toString();
            continue;                       // ★ 不改账：条目留在列表里
        }
        files.removeAt(at);
        qInfo().noquote() << QStringLiteral("[文件] %1 超配额（%2 个 / %3 MB），"
                                            "清掉最旧：%4")
                                 .arg(type).arg(n).arg(int(mb + 0.5))
                                 .arg(m.value(QStringLiteral("name")).toString());
        mb -= thisMb;
        --n;
        ++rep.removed;
        rep.removedNames << m.value(QStringLiteral("name")).toString();
    }
    return rep;
}

}  // namespace media_files