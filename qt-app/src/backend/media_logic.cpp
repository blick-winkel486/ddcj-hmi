// ============================================================
// 媒体层纯逻辑实现（审计 G-022）
// 只依赖 QtCore + backend_util.h；不碰 QObject / GStreamer / QML。
// ============================================================

#include "media_logic.h"
#include "backend_util.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QVariantMap>

namespace media_logic {

int recordLenIndexFromSec(int sec)
{
    if (sec <=   90) return 0;   // 1 分钟
    if (sec <=  210) return 1;   // 2 分钟（默认）
    if (sec <=  420) return 2;   // 5 分钟
    return 3;                    // 10 分钟
}

int clampRecordLenSec(int sec)
{
    return (sec >= 60 && sec <= 600) ? sec : 120;
}

double sumTypeMB(const QVariantList& files, const QString& type)
{
    double mb = 0;
    for (const QVariant& v : files) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("type")).toString() != type) continue;
        // ★ 审计修复 C4：与 applyQuota 的实际扣减口径统一，均走 sizeMbChecked；
        //   坏尺寸串显式按 0 计（不遮蔽成"占空间/不占空间"的隐式转换）。
        double one = 0.0;
        if (sizeMbChecked(m.value(QStringLiteral("size")).toString(), &one))
            mb += one;
    }
    return mb;
}

QVector<int> planTrimIndices(const QVariantList& files, const QString& type,
                             int maxCount, double maxMB)
{
    // 一次扫描收齐同类下标（升序）。列表新→旧 → 下标大的更旧。
    QVector<int> idx;
    double mb = 0;
    for (int i = 0; i < files.size(); ++i) {
        const QVariantMap m = files.at(i).toMap();
        if (m.value(QStringLiteral("type")).toString() != type) continue;
        idx.append(i);
        // ★ 审计修复 C4：与 applyQuota 同用 sizeMbChecked；解析失败的条目不参与
        //   容量累计（与 applyQuota 不扣减一致），仅按数量配额参与计划。
        double one = 0.0;
        if (sizeMbChecked(m.value(QStringLiteral("size")).toString(), &one))
            mb += one;
    }
    int n = idx.size();
    QVector<int> plan;
    // 从最旧（下标最大）往前删；plan 天然降序，调用方按序 removeAt 不会串位。
    for (int k = n - 1; k >= 0; --k) {
        if (n <= maxCount && mb <= maxMB) break;
        const int at = idx.at(k);
        plan.append(at);
        double one = 0.0;
        if (sizeMbChecked(files.at(at).toMap().value(QStringLiteral("size")).toString(), &one))
            mb -= one;
        --n;
    }
    return plan;
}

QString baseDeviceName(const QString& devPath)
{
    const QString name = QFileInfo(devPath).fileName();
    if (name.isEmpty()) return QString();

    // 整盘名直接认（sda / vda / mmcblk0 / nvme0n1）
    static const QRegularExpression whole(
        QStringLiteral("^(?:sd[a-z]+|vd[a-z]+|hd[a-z]+|mmcblk\\d+|nvme\\d+n\\d+)$"));
    if (whole.match(name).hasMatch()) return name;

    // 分区名：去末尾分区号（mmcblk/nvme 用 "pN"，sd/vd/hd 用纯数字）
    static const QRegularExpression mmc(QStringLiteral("^(mmcblk\\d+)p\\d+$"));
    static const QRegularExpression nvme(QStringLiteral("^(nvme\\d+n\\d+)p\\d+$"));
    static const QRegularExpression sd(QStringLiteral("^((?:sd|vd|hd)[a-z]+)\\d+$"));
    for (const QRegularExpression& re : {mmc, nvme, sd}) {
        const QRegularExpressionMatch m = re.match(name);
        if (m.hasMatch()) return m.captured(1);
    }
    return QString();
}

bool isSafePathComponent(const QString& s)
{
    return !s.isEmpty()
        && !s.contains(QLatin1Char('/'))
        && !s.contains(QLatin1Char('\\'))
        && !s.contains(QStringLiteral(".."));
}

// ★ 第二轮审计 K31（2026-12-12）：U 盘导出持久化判据。
//   原实现的四步收尾（flush / fsync 文件 / close / fsync 目录）返回值全丢，
//   最后只比"大小"—— 而大小一致完全可能是 page cache 里的数字，
//   用户"看到 100% 就拔盘"时尾部还没落盘。这里把"哪一步失败了必须算失败"
//   钉成纯逻辑，IO 代码只负责把真实返回值喂进来。
bool persistStepFatal(PersistStep step)
{
    switch (step) {
    case PersistStep::Flush:     return true;   // 用户态缓冲没下去，写入事实上没完成
    case PersistStep::FileSync:  return true;   // 内核没把数据交给盘，拔盘即丢
    case PersistStep::Close:     return true;   // 调用方只在 error()!=NoError 时问这一条
    case PersistStep::DirSync:   return true;   // vfat 上目录项没落盘 = 文件名可能丢
    case PersistStep::DirOpen:   return true;   // 无法确认 → 不能宣称成功
    case PersistStep::SizeMatch: return true;   // 卷面不一致
    }
    return true;
}

QString persistStepReason(PersistStep step)
{
    switch (step) {
    case PersistStep::Flush:
        return QStringLiteral("U 盘写入收尾失败（缓冲区未落盘）");
    case PersistStep::FileSync:
        return QStringLiteral("U 盘数据未能持久化（fsync 失败）");
    case PersistStep::Close:
        return QStringLiteral("关闭 U 盘文件失败");
    case PersistStep::DirSync:
        return QStringLiteral("U 盘目录项未能持久化（目录 fsync 失败）—— 拔盘后文件名可能丢失");
    case PersistStep::DirOpen:
        return QStringLiteral("无法打开 U 盘目录做持久化校验");
    case PersistStep::SizeMatch:
        return QStringLiteral("U 盘上文件大小与源不一致");
    }
    return QStringLiteral("U 盘导出收尾失败");
}

}  // namespace media_logic