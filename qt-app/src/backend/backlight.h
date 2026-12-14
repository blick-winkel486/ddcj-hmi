#pragma once
// K04：板级背光适配。真板节点见 docs/02_过渡阶段/模块设计/M9_设备树映射.md：
// /sys/class/backlight/backlight-bl/{brightness,max_brightness}，PWM4 + GPIO3_A5。
// host 没有该节点时明确降级，不把“写不到”冒充“已熄屏”。
#include <QObject>
#include <QString>

class BacklightControl : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY statusChanged)
    Q_PROPERTY(bool screenOn READ screenOn NOTIFY statusChanged)
    Q_PROPERTY(int brightness READ brightness NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
public:
    explicit BacklightControl(QObject* parent = nullptr);
    bool available() const { return m_available; }
    bool screenOn() const { return m_on; }
    int brightness() const { return m_brightness; }
    QString status() const { return m_status; }

public slots:
    void setScreenOn(bool on);
    void refresh();
signals:
    void statusChanged();
private:
    bool writeBrightness(int value);
    QString m_node;
    QString m_status;
    int m_max = 0;
    int m_brightness = 0;
    int m_saved = -1;
    bool m_available = false;
    bool m_on = true;
};
