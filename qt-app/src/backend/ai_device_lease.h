#pragma once
// M22：以 canonical 设备节点为键的租约。仅 V4L2 节点参与，RTSP 不经过此仲裁。
#include <QMutex>
#include <QFileInfo>
#include <QDir>
#include <QHash>
#include <QString>
#include "ai_source.h"

namespace aiframe {

inline QString canonicalDeviceNode(const QString &source)
{
    const QString s = canonicalAiSource(source);
    if (!isVideoDeviceSource(s) && !source.trimmed().startsWith(QLatin1String("/dev/")))
        return QString();
    // 先清理 ..，再判断设备类型；否则 /dev/../dev/video0 会绕过启动配置预检。
    const QFileInfo fi(s);
    const QString absolute = QDir::cleanPath(fi.absoluteFilePath());
    if (!isVideoDeviceSource(absolute)) return QString();
    // /dev/videoN 的符号链接必须归到同一真实节点，否则 /dev/video0 与 /dev/video-by-id/... 会绕过互斥。
    const QString real = fi.canonicalFilePath();
    return real.isEmpty() ? absolute : QDir::cleanPath(real);
}

} // namespace aiframe

namespace ai_device {

// 启动配置预检：只对真实 V4L2 节点判重，RTSP/本地图片不进入设备互斥。
inline QString configurationConflict(const QString& aiSource,
                                     const QString& ipc1Device,
                                     const QString& ipc2Device,
                                     const QString& ipc1Url = QString(),
                                     const QString& ipc2Url = QString())
{
    const QString aiNode = aiframe::canonicalDeviceNode(aiSource);
    if (aiNode.isEmpty()) return QString();
    // MediaStore 以 URL 优先；已走 RTSP 的通道即使残留 DEV 配置也不占 V4L2。
    const QString d1 = ipc1Url.trimmed().isEmpty() ? aiframe::canonicalDeviceNode(ipc1Device) : QString();
    const QString d2 = ipc2Url.trimmed().isEmpty() ? aiframe::canonicalDeviceNode(ipc2Device) : QString();
    if (aiNode == d1)
        return QStringLiteral("AI 取帧设备与通道1预览设备重复（%1）；请改用不同设备或 RTSP").arg(aiNode);
    if (aiNode == d2)
        return QStringLiteral("AI 取帧设备与通道2预览设备重复（%1）；请改用不同设备或 RTSP").arg(aiNode);
    return QString();
}

struct Lease {
    quint64 token = 0;
    QString node;
    QString owner;
};

// 进程内仲裁器。媒体侧与 AI 必须共用同一实例；重复 acquire 同一 owner/node 幂等。
// 这里只提供机制与 AI 接线，media_store/videoview 的调用 hunk 见审计报告建议。
class LeaseRegistry {
public:
    bool acquire(const QString &node, const QString &owner, quint64 *token = nullptr)
    {
        if (node.isEmpty() || owner.isEmpty()) return false;
        QMutexLocker lk(&m_mx);
        for (auto it = m_leases.constBegin(); it != m_leases.constEnd(); ++it) {
            if (it.value().node == node) {
                if (it.value().owner != owner) return false;
                if (token) *token = it.key();
                return true;
            }
        }
        const quint64 t = ++m_next;
        m_leases.insert(t, Lease{t, node, owner});
        if (token) *token = t;
        return true;
    }

    bool release(quint64 token)
    {
        QMutexLocker lk(&m_mx);
        return m_leases.remove(token) > 0;
    }

    bool holds(quint64 token) const
    {
        QMutexLocker lk(&m_mx);
        return m_leases.contains(token);
    }

    QString ownerOf(const QString &node) const
    {
        QMutexLocker lk(&m_mx);
        for (auto it = m_leases.constBegin(); it != m_leases.constEnd(); ++it)
            if (it.value().node == node) return it.value().owner;
        return QString();
    }

private:
    mutable QMutex m_mx;
    QHash<quint64, Lease> m_leases;
    quint64 m_next = 0;
};

inline LeaseRegistry &deviceLeaseRegistry()
{
    static LeaseRegistry registry;
    return registry;
}

} // namespace ai_device
