#pragma once
// ============================================================
// Modbus 主站（LCD_485 通道）
// ------------------------------------------------------------
// 真机：TCP 阶段连 从站 0x01（先跑通协议），RTU 阶段换 /dev/ttyS1 115200 8N1。
// 协议硬约束：只用 0x03 读 / 0x06 写单寄存器 / 0x05 写单线圈；
// 0x10、0x0F 不启用；单帧 ≤125 字（事件区 161 字必须分 2 帧）。
// 传输与组帧见 modbusclient.{h,cpp}（transport 可插拔）。
// ============================================================

#include <QObject>
#include <QString>
#include <QVector>
#include <QVariantMap>
#include <QDateTime>

#include "point_table.h"
#include "record_reader.h"
#include "modbusclient.h"   // ★ G-185：writeResult 的 exceptionCode 口径（ModbusErrCode）

class QTimer;
class ModbusClient;

namespace ModbusRecordPolicy {
constexpr int kStopAfterFailures = 3;
struct ReadFailureDecision {
    int failures = 0;
    bool stopReading = false;
    bool linkFailure = false;
};
// R2-F-23 纯判据：记录区异常码和无响应都累计记录区失败，但不计主链路断连；
// 普通区域的失败（含异常码）才映射为 linkFailure。
inline bool isRecordAddress(quint16 addr)
{
    return (addr >= PT::EVENT_BASE && addr < PT::EVENT_BASE + PT::EVENT_TOTAL)
        || (addr >= PT::OP_BASE && addr < PT::OP_BASE + PT::OP_TOTAL);
}
inline ReadFailureDecision classify(quint16 addr, int code, int previousFailures)
{
    Q_UNUSED(code);
    if (isRecordAddress(addr))
        return {previousFailures + 1, previousFailures + 1 >= kStopAfterFailures, false};
    return {previousFailures, false, true};
}
} // namespace ModbusRecordPolicy

// ============================================================
class ModbusManager : public QObject {
    Q_OBJECT
public:
    explicit ModbusManager(QObject* parent = nullptr);
    bool enabled() const { return m_enabled; }
    // 给 QML 用：现场/本机都要能一眼看出"当前走的是哪条通道"。
    // 不暴露的话，界面显示"通信:正常"但没人知道是 TCP 还是 485，
    // 联调时最容易出现的误判就是"以为在验串口，其实还在连模拟从站"。
    QString endpointText() const;

    // 通信诊断快照（自检页用）。聚合"通道是什么 / 通不通 / 各项错误各多少次"。
    // 现场最常问的三个问题是"走的是哪条线""到底通没通""时好时坏是哪种坏"，
    // 前两个 endpointText() 能答，第三个必须靠分类计数。
    QVariantMap diagnose() const;
    // ★ G-006（2026-12-09）：转发 ModbusClient::isWritePending；无客户端时 false。
    bool isWritePending(quint16 addr, bool isCoil) const;

// ★ R2-A-24：启动/轮询只给 C++ 装配层调用，不再作为 QML 元对象槽暴露。
public:
    void start();
    void stop();
    void poll();
    // ★ 第二轮审计 K03（2026-12-12）：改为返回**请求 ID**。
    //   屏侧超时摘掉 Pending 后，必须能把这个 id 交给 cancelQueuedWrite()，
    //   把"还没发出去"的那一帧从主站队列里撤掉 —— 否则它稍后仍会被 pump()
    //   发出并执行，用户按"失败"重试就变成柜内动两次。
    //   返回 0 = 没进队列（数据源未启用/队列溢出），调用方不必登记。
    // ★ R2-A-24：普通 public C++ 接口，不再出现在 slots/meta-object 中。
    //   授权/白名单/审计由 SwitchBoardModel 与 AppCore 授权链负责，QML 不可直达。
    quint32 writeRegister(quint16 addr, quint16 val);
    quint32 writeCoil(quint16 coil, bool on);
    // 取消一帧尚未发出的写请求（已在途的不取消，见 ModbusClient::cancelQueuedWrite）。
    bool    cancelQueuedWrite(quint32 id);

signals:
    void dataUpdated(const QVariantMap& regs);     // 保留旧接口
    void commLost();
    void commOk();
    void infoBlock(const QVector<quint16>& regs);    // 0x0100 起 48 字
    void configBlock(const QVector<quint16>& regs);  // 0x0000 起 60 字
    // 记录区整块：which 0 = 告警事件（0x0200 起 161 字），1 = 操作记录（0x0D00 起 141 字）
    void recordBlock(int which, const QVector<quint16>& raw);
    // 写回执：ok=false 时必须带上原因，否则界面只能说"失败了"说不清为什么
    void writeResult(bool ok, quint16 addr, quint16 val, bool isCoil,
                     int exceptionCode, const QString& why);

private:
    void onRequestFailed(quint16 addr, int code, const QString& why);
    // R2-F-23：异常码/超时共用记录区停读判定。异常码已证明链路通，
    // 但记录区仍按连续失败三次停读，且绝不计入主链路断连次数。
    void onRecordReadFailed(int code);
    void connectLinkSignals();
    bool m_linkSignalsConnected = false;  // 防重复 start() 造成 linkChanged 重复接线
    void onReadOk(const QVector<quint16>& regs);
    // 记录区一帧最多 125 字，161/141 字必须拆两帧读：轮换与拼接状态在 RecordReader 里，
    // 这里只负责"轮到哪个区"并发起第一帧。
    void pollRecords();

    ModbusClient* m_cli = nullptr;
    QTimer* m_fast = nullptr;      // 500 ms 信息区
    QTimer* m_slow = nullptr;      // 2 s  配置区
    QTimer* m_link = nullptr;      // 2 s  未连时重连
    QTimer* m_rec  = nullptr;      // 10 s 记录区（告警/操作轮流，各 2 帧）
    // ★ G-137（2026-12-10）：记录区停读后的自动试探。主板固件升级后区可能已实现，
    //   但旧逻辑只能靠断链恢复才重试，现场表现为"事件页永远不动"。
    QTimer* m_recProbe = nullptr;  // 1 小时
    qint64   m_recOffMonoMs = 0;   // K39：停读起始单调毫秒；diagnose 呈现已停多久
    QDateTime m_recOffSince;       // 停读起始墙钟，仅用于显示
    RecordReader m_recReader;      // 记录区两帧拼接（G-036：地址集合在类内构造时声明）
    int  m_recWhich = 1;           // 上次读的是哪个区（下次读另一个）
    int  m_recFails = 0;           // 连续读不到的次数
    // 主板可能压根没实现这两个区（点表只给了结构，Q7/Q11 都还悬着）。
    // 连续读不到就停下来，别每 10 秒拿两帧去撞一个不存在的区。
    bool m_recOff = false;
    QString m_host;
    quint16 m_port = 5020;
    bool    m_isRtu = false;       // 通道类型：RTU(LCD_485) 还是 TCP(开发阶段)
    QString m_rtuDev;
    int     m_baud = 115200;
    bool    m_enabled = false;     // 没配置端点时为 false → 保持 Mock
    bool    m_comm = false;
    int     m_fail = 0;
    int     m_ovf  = 0;            // ★ G-052：队列溢出被拒次数（不计 m_fail / 断链）
    int     m_malformed = 0;       // ★ G-131：残缺异常帧次数（帧到了=从站活着，不计 m_fail）
    // 自检用的累计量：断链次数与本次连着多久。
    // 断链次数是判断"链路稳不稳"的唯一硬指标 —— 界面只显示"正常/中断"两个瞬时态，
    // 而一个每 5 分钟掉一次、立刻又连上的链路，在任何一次驻足观看时都是"正常"的。
    int       m_linkDowns = 0;
    QDateTime m_upSince;           // 本次连通的墙钟时刻，仅用于显示
    qint64   m_upMonoMs = 0;       // K39：本次连通持续时长
    // ★ G-133（2026-12-10）：重连间隔指数退避（2s → 4s → … → 30s）。
    //   端点不可达时固定 2s 重连 + TCP 握手超时会形成 abort 风暴，日志全是
    //   "操作被取消"，真正的首连失败原因被埋掉。
    int       m_reconnectMs = 2000;
};
