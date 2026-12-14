#pragma once
// K21：AI 来源的唯一规范化入口。只依赖 QtCore，可进纯逻辑测试。
// 不变量：空来源与 ipc1 完全等价；别名忽略大小写；显式 URL/设备/图片路径保留原字符。
#include <QString>

namespace aiframe {

inline QString canonicalAiSource(const QString &raw)
{
    const QString src = raw.trimmed();
    if (src.isEmpty()) return QStringLiteral("ipc1");
    const QString alias = src.toLower();
    if (alias == QLatin1String("ipc")) return QStringLiteral("ipc1");
    if (alias == QLatin1String("ipc1") || alias == QLatin1String("ipc2"))
        return alias;
    // 不能对整串 toLower 后返回：RTSP 路径、查询参数和凭证可能区分大小写。
    return src;
}

inline bool isVideoDeviceSource(const QString &canonicalSource)
{
    return canonicalSource.startsWith(QLatin1String("/dev/video"));
}

inline bool isRtspSource(const QString &canonicalSource)
{
    return canonicalSource.left(7).compare(QLatin1String("rtsp://"), Qt::CaseInsensitive) == 0;
}

} // namespace aiframe
