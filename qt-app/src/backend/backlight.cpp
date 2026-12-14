#include "backlight.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDebug>

namespace {
int readNumber(const QString& path, bool* ok = nullptr)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (ok) *ok = false;
        return -1;
    }
    bool good = false;
    const int value = f.readAll().trimmed().toInt(&good);
    if (ok) *ok = good;
    return good ? value : -1;
}
}

BacklightControl::BacklightControl(QObject* parent) : QObject(parent)
{
    const QString base = QStringLiteral("/sys/class/backlight");
    QDir dir(base);
    // 板级固定为 backlight-bl；找不到时允许单一候选，避免猜多个 PWM 通道。
    QString node = dir.filePath(QStringLiteral("backlight-bl"));
    if (!QFileInfo::exists(node)) {
        const QStringList candidates = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        if (candidates.size() == 1) node = dir.filePath(candidates.first());
    }
    bool maxOk = false;
    const int max = readNumber(node + QStringLiteral("/max_brightness"), &maxOk);
    bool currentOk = false;
    const int current = readNumber(node + QStringLiteral("/brightness"), &currentOk);
    m_available = maxOk && currentOk && max > 0;
    if (m_available) {
        m_node = node;
        m_max = max;
        m_brightness = qBound(0, current, max);
        // 节点有效但启动时为 0（DTS 默认灭）也要能唤醒，不能把 0 当用户期望亮度保存。
        m_saved = m_brightness > 0 ? m_brightness : m_max / 2;
        m_on = m_brightness > 0;
        m_status = QStringLiteral("背光节点可用：%1（当前 %2/%3）").arg(node).arg(m_brightness).arg(m_max);
    } else {
        m_status = QStringLiteral("背光节点不可用：%1（保留视觉遮罩，不能宣称真实熄屏）").arg(node);
    }
    qInfo().noquote() << "[背光]" << m_status;
}

void BacklightControl::refresh()
{
    bool ok = false;
    const int value = readNumber(m_node + QStringLiteral("/brightness"), &ok);
    if (!ok) {
        const bool wasAvailable = m_available;
        m_available = false;
        m_on = false;
        m_status = QStringLiteral("背光节点读取失败：%1").arg(m_node);
        if (wasAvailable) emit statusChanged();
        return;
    }
    m_brightness = qBound(0, value, m_max);
    m_on = m_brightness > 0;
    m_available = true;
    emit statusChanged();
}

bool BacklightControl::writeBrightness(int value)
{
    if (!m_available || m_node.isEmpty()) return false;
    QFile f(m_node + QStringLiteral("/brightness"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_status = QStringLiteral("背光写入失败：%1（%2）").arg(f.fileName(), f.errorString());
        emit statusChanged();
        return false;
    }
    const QByteArray data = QByteArray::number(qBound(0, value, m_max));
    if (f.write(data) != data.size()) {
        m_status = QStringLiteral("背光写入不完整：%1（%2）").arg(f.fileName(), f.errorString());
        emit statusChanged();
        return false;
    }
    return true;
}

void BacklightControl::setScreenOn(bool on)
{
    if (!m_available) {
        m_status = QStringLiteral("背光节点不可用，无法执行真实熄屏/唤醒");
        emit statusChanged();
        return;
    }
    if (on) {
        if (m_saved < 0) m_saved = m_max / 2;
        if (!writeBrightness(m_saved)) return;
        m_brightness = m_saved;
        m_on = true;
        m_status = QStringLiteral("背光已恢复（%1/%2）").arg(m_brightness).arg(m_max);
    } else {
        if (m_on && m_brightness > 0) m_saved = m_brightness;
        if (!writeBrightness(0)) return;
        m_brightness = 0;
        m_on = false;
        m_status = QStringLiteral("背光已关闭（PWM/使能由 backlight-bl 统一控制）");
    }
    emit statusChanged();
}
