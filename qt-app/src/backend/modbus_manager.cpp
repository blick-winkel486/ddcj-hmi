// ============================================================
// Modbus 主站（LCD_485 通道）实现
// ============================================================

#include "modbus_manager.h"
#include "modbusclient.h"
#include "point_table.h"
#include "record_reader.h"
#include "write_state.h"   // ★ K33：重连判据与链路故障致命性（纯逻辑，可单测）
#include "frame_watch.h"   // K39：通信诊断持续时间使用单调时钟

#include <QDateTime>
#include <QDebug>


ModbusManager::ModbusManager(QObject* parent) : QObject(parent) {
    m_cli  = new ModbusClient(this);

    // 响应超时（DDCJ_MODBUS_TIMEOUT，单位 ms，默认 500）。
    // ★ G-053（2026-12-09）：真主板 60 字读实测 >500 ms 才回。默认值偏小，
    //   后果链是：主站判超时 → 下一帧已发出 → 迟到应答对不上在途请求被丢弃
    //   → m_statLate 攀升 / 界面反复"通信中断"，现场看不出是"该调超时"。
    //   部署时用 DDCJ_MODBUS_TIMEOUT 调大（示例 800；更慢的从站/长帧读用 1200）；
    //   读字数 >=60 的请求还会自动按 2 倍基础超时（含固定 60 字配置区，见 ModbusClient::pump）。
    // 为什么做成可配：这个值同时取决于主板固件处理速度和一次读多少寄存器，
    // 写死就等于每换一种读法都要重编译。
    // ★ 别为了"看上去不超时"调得过分大：超时越长，真断线时界面置灰就越晚，
    //   现场会以为"还在通信"而继续操作。调大要配合观察 stats() 里的超时/迟到帧计数。
    int toMs = qEnvironmentVariableIntValue("DDCJ_MODBUS_TIMEOUT");
    if (toMs <= 0) toMs = 500;
    m_cli->setTimeoutMs(toMs);
    qInfo() << "[Modbus] 响应超时 =" << toMs << "ms（DDCJ_MODBUS_TIMEOUT，缺省 500）";

    m_fast = new QTimer(this);  m_fast->setInterval(500);    // 信息区
    m_slow = new QTimer(this);  m_slow->setInterval(2000);   // 配置区
    m_link = new QTimer(this);  m_link->setInterval(2000);   // 未连时重连

    // 端点来自环境变量 DDCJ_MODBUS，四种写法：
    //   未设置                → 量产默认 rtu:/dev/ttyS1@115200（并打告警，见下）
    //   =none / mock          → 保持 Mock 数据源（不连任何从站，仅调试）
    //   rtu:/dev/ttyS1@115200 → 真串口（LCD_485 通道）；波特率省略时按 115200
    //   其余 host:port        → Modbus TCP（仅开发联调，量产不配）
    // ★ 未设置时不再默认连 192.168.137.1:5020 的 TCP 模拟从站：那台机器只存在于
    //   开发笔记本的 ICS 网口上，真机永远连不上；一旦部署脚本漏配 DDCJ_MODBUS，
    //   表现就是「界面通信中断」而日志指向一个现场根本不存在的 IP，排查方向全错。
    //   量产唯一正确的链路是 LCD_485 → UART4，真板节点固定为 /dev/ttyS1。
    QString ep = qEnvironmentVariable("DDCJ_MODBUS").trimmed();
    if (ep.isEmpty()) {
        ep = QStringLiteral("rtu:/dev/ttyS1@115200");
        qWarning() << "[Modbus] ★ DDCJ_MODBUS 未设置，按量产默认" << ep
                   << "——若本机不是整机（如桌面调试），请显式配 DDCJ_MODBUS=none 或 host:port";
    }
    const bool off = (ep.compare("none", Qt::CaseInsensitive) == 0)
                  || (ep.compare("mock", Qt::CaseInsensitive) == 0);
    if (off) {
        m_enabled = false;
        qInfo() << "[Modbus] 数据源 = Mock（DDCJ_MODBUS=" << ep << "）";
    } else if (ep.startsWith("rtu:", Qt::CaseInsensitive)) {
        QString spec = ep.mid(4).trimmed();
        m_baud = 115200;
        const int at = spec.lastIndexOf('@');
        if (at > 0) {
            // ★ G-184（2026-12-10）：非法波特率不再静默换成 115200 —— 现场看到的是
            //   "设备连不上"，日志里却没有任何"配置写错了"的痕迹。带原值告警后回落。
            const QString baudText = spec.mid(at + 1).trimmed();
            bool ok = false;
            const int b = baudText.toInt(&ok);
            if (!ok || b <= 0) {
                qWarning() << "[Modbus] 端点波特率非法（原值:" << baudText
                           << "，端点:" << ep << "），回落 115200";
                m_baud = 115200;
            } else {
                m_baud = b;
            }
            spec = spec.left(at);
        }
        m_rtuDev = spec.trimmed();
        if (m_rtuDev.isEmpty()) {
            m_rtuDev = QStringLiteral("/dev/ttyS1");
            qWarning() << "[Modbus] RTU 端点未指定设备（原端点:" << ep
                       << "），回落 /dev/ttyS1";
        }
        m_isRtu  = true;
        m_enabled = true;
        m_cli->setRtuEndpoint(m_rtuDev, m_baud, 1);
        // 回显生效值（不是端点字符串里写的值）：解析失败回落时这两者会不同。
        qInfo() << "[Modbus] 数据源 = 真机寄存器，RTU 生效" << m_rtuDev << m_baud
                << "8N1 unit=1（端点:" << ep << "）";
    } else {
        const int c = ep.indexOf(':');
        m_host = (c > 0) ? ep.left(c).trimmed() : ep;
        // ★ G-184：端口溢出/非数字/0 以前被 toUShort 静默吃成 port 0（连接必然失败，
        //   日志却指向一个"看起来正常"的端口）。这里带原值告警并回落 5020。
        const QString portText = (c > 0) ? ep.mid(c + 1).trimmed() : QString();
        bool ok = false;
        const uint p = portText.isEmpty() ? 0u : portText.toUInt(&ok);
        if (portText.isEmpty()) {
            m_port = 5020;
            qWarning() << "[Modbus] 端点未指定端口（原端点:" << ep << "），回落 5020";
        } else if (!ok || p == 0 || p > 65535) {
            m_port = 5020;
            qWarning() << "[Modbus] 端点端口非法（原值:" << portText
                       << "，端点:" << ep << "），回落 5020";
        } else {
            m_port = quint16(p);
        }
        if (m_host.isEmpty())
            qWarning() << "[Modbus] 端点缺少从站地址（原端点:" << ep << "）";
        m_enabled = true;
        m_cli->setEndpoint(m_host, m_port, 1);
        qInfo() << "[Modbus] 数据源 = 真机寄存器，TCP 生效" << m_host << ":" << m_port
                << "unit=1（端点:" << ep << "）";
    }
    // ★ G-184：统一回显最终生效端点，配置写错时一眼能对上解析结果。
    qInfo() << "[Modbus] 生效端点 =" << endpointText();

    connect(m_fast, &QTimer::timeout, this, &ModbusManager::poll);
    connect(m_slow, &QTimer::timeout, this, [this] {
        if (!m_enabled || m_cli->busy()) return;
        m_cli->readHolding(0x0000, 60);
    });
    connect(m_link, &QTimer::timeout, this, [this] {
        // ★ G-133：握手中不重复 open（会 abort 正在进行的连接），由连接超时收尾。
        // ★ 第二轮审计 K33（2026-12-12）：判据从写死的
        //   `!isOpen() && !isConnecting()` 改成 write_state::shouldReconnect()。
        //   原判据的死穴：RTU 的 open() 是 `if (m_fd >= 0) return true`、TCP 在
        //   MBAP 非法时 socket 仍是 ConnectedState —— 致命故障之后 isOpen() 恒真，
        //   重连永不触发，链路永久空转（现场表现：断了就再也回不来，只能重启进程）。
        //   现在只要 linkDead() 首肯，"看起来还开着"也不再阻止重连。
        if (!write_state::shouldReconnect(m_enabled, m_cli->isOpen(),
                                          m_cli->isConnecting(), m_cli->linkDead(),
                                          -1, 0)) return;
        m_cli->connectLink();
    });

    // 记录区 10 秒一次。它和"实时数据"不是一个紧迫度：告警事件是历史留痕，
    // 10 秒延迟对"回看发生了什么"没有影响，而每 500 ms 去读 161 字会把总线占满。
    m_rec = new QTimer(this);  m_rec->setInterval(10000);
    connect(m_rec, &QTimer::timeout, this, &ModbusManager::pollRecords);

    // ★ G-137（2026-12-10）：停读满 1 小时自动试探一次。
    //   主板固件升级补实现后，不能要求现场拔网/断链才恢复读取。
    m_recProbe = new QTimer(this); m_recProbe->setInterval(3600000);
    connect(m_recProbe, &QTimer::timeout, this, [this] {
        // m_recOffSince 无效 = DDCJ_NO_REC 内存定位开关，不参与自动试探。
        if (!m_enabled || !m_recOff || !m_recOffSince.isValid()) return;
        m_recFails = 0;
        m_recOff = false;
        m_recOffSince = QDateTime();
        m_recOffMonoMs = 0;
        qInfo() << "[记录] 记录区停读已满 1 小时，自动试探一次"
                   "（主板固件可能已升级，或该区已实现）";
        if (m_cli->isOpen() && !m_rec->isActive()) m_rec->start();
    });

    connect(m_cli, &ModbusClient::holdingRead, this,
            [this](quint16 addr, const QVector<quint16>& v) {
        m_fail = 0;
        if (!m_comm) { m_comm = true; qInfo() << "[Modbus] 通信恢复"; emit commOk(); }
        if (addr == 0x0100)      emit infoBlock(v);
        else if (addr == 0x0000) emit configBlock(v);
        // 记录区两帧拼接交给 RecordReader（G-036）：只有"在途地址 + 字数"都对上才拼；
        // 乱序帧、另一区的首帧、无关读请求一律丢弃，不再靠 else-if 精确等值匹配。
        const RecordReader::Action act = m_recReader.onRead(addr, v);
        if (act.kind == RecordReader::Action::ReadMore) {
            m_cli->readHolding(act.addr, act.count);
        } else if (act.kind == RecordReader::Action::BlockReady) {
            m_recFails = 0;
            emit recordBlock(act.which, act.data);
        }
    });

    connect(m_cli, &ModbusClient::writeOk, this,
            [this](quint16 addr, quint16 val, bool isCoil) {
        m_fail = 0;
        if (!m_comm) { m_comm = true; emit commOk(); }
        emit writeResult(true, addr, val, isCoil, -1, QString());
    });

    // 写失败单独一路：ModbusClient::failReq 会同时发 requestFailed(做失败计数) 和
    // writeFailed(带原因)。这里只负责把原因原样转给上层，不再动 m_fail，否则计重。
    connect(m_cli, &ModbusClient::writeFailed, this,
            [this](quint16 addr, quint16 val, bool isCoil, int code, const QString& why) {
        emit writeResult(false, addr, val, isCoil, code, why);
    });

    connect(m_cli, &ModbusClient::requestFailed, this,
            [this](quint16 addr, int code, const QString& why) {
        onRequestFailed(addr, code, why);
    });
}

void ModbusManager::onRecordReadFailed(int code)
{
    // 调用方已用 ModbusRecordPolicy::classify 更新计数，这里只执行停读副作用。
    // 停读阈值只认纯判据的 3 次；异常码和无响应走同一计数，避免两套边界漂移。
    if (m_recFails >= ModbusRecordPolicy::kStopAfterFailures && !m_recOff) {
        m_recOff = true;
        m_recOffSince = QDateTime::currentDateTime();
        m_recOffMonoMs = frame_watch::monotonicMs();
        m_rec->stop();
        if (!m_recProbe->isActive()) m_recProbe->start();
        qInfo() << "[记录] 记录区连续" << m_recFails
                << "次失败" << (code >= 0 ? QStringLiteral("（异常码%1，链路正常）").arg(code)
                                          : QStringLiteral("（无响应）"))
                << "，暂停读取（不影响其他功能；1 小时后自动试探一次）";
    }
    m_recReader.onFail();
}

void ModbusManager::onRequestFailed(quint16 addr, int code, const QString& why)
{
    // R2-F-23：记录区地址必须先于通用异常码分支识别。异常码证明链路通，
    // 但记录区不可用，仍要进入三次停读计数，不能被通用异常的 return 吞掉。
    const bool isRecAddr = ModbusRecordPolicy::isRecordAddress(addr);
    if (code >= 0) {
        qWarning() << "[Modbus] 从站异常码" << code
                   << "addr=0x" << QString::number(addr, 16);
        m_fail = 0;
        if (!m_comm) { m_comm = true; emit commOk(); }
        if (isRecAddr) {
            const auto decision = ModbusRecordPolicy::classify(addr, code, m_recFails);
            m_recFails = decision.failures;
            onRecordReadFailed(code);
        }
        return;
    }
    // 队列溢出 = 从站积压，链路本身还通着；不能计入断链。
    if (code == ModbusClient::kErrOverflow) {
        if (++m_ovf == 1 || m_ovf % 10 == 0)
            qWarning() << "[Modbus] 请求队列溢出（从站积压，链路未断）累计"
                       << m_ovf << "次:" << why;
        return;
    }
    // 残缺异常帧不按超时处理：帧到了就说明从站活着。
    if (code == ModbusClient::kErrMalformed) {
        if (++m_malformed == 1 || m_malformed % 10 == 0)
            qWarning() << "[Modbus] 残缺异常帧（从站回包不完整）累计"
                       << m_malformed << "次:" << why;
        return;
    }
    // 记录区无响应同样只做独立停读，不影响主链路。
    if (isRecAddr) {
        const auto decision = ModbusRecordPolicy::classify(addr, code, m_recFails);
        m_recFails = decision.failures;
        onRecordReadFailed(code);
        return;
    }
    m_fail++;
    if (m_fail == 1 || m_fail == 3)
        qWarning() << "[Modbus] 无响应:" << why;
    if (m_fail >= 3 && m_comm) {
        m_comm = false;
        qWarning() << "[Modbus] 连续 3 次失败 → 判连，界面置灰并禁用控制";
        emit commLost();
    }
}

void ModbusManager::connectLinkSignals()
{
    connect(m_cli, &ModbusClient::linkChanged, this, [this](bool up) {
        if (!up) {
            // 只有"曾经连上过"才计一次断链。开机时第一次就连不上不算掉线 ——
            // 否则一个从没通过的现场会看到"已断链 87 次"，把接线错误误导成链路不稳，
            // 排查方向直接反了（该去量线，却去查电磁干扰）。
            if (m_upSince.isValid()) { m_linkDowns++; m_upSince = QDateTime(); }
            m_upMonoMs = 0;
            // ★ G-133：指数退避，上限 30s。端点不可达时不再每 2s 发起一次握手。
            m_reconnectMs = qMin(m_reconnectMs * 2, 30000);
            m_link->setInterval(m_reconnectMs);
            // ★ G-134（2026-12-10）：链路断开必须立刻联动 commLost。
            //   原来只等 3 次请求超时（最长 1.5s+）才置 m_comm=false，这期间界面仍显示
            //   "通信正常"、控制按钮仍可按 —— TCP 断链后正是最不该允许操作的窗口。
            if (m_comm) {
                m_comm = false;
                emit commLost();
                qWarning() << "[Modbus] 链路断开 → 立即标记通信中断";
            }
            qWarning() << "[Modbus] 链路断开" << m_reconnectMs
                       << "ms 后自动重连（指数退避，上限 30s）";
        } else {
            m_reconnectMs = 2000;
            m_link->setInterval(m_reconnectMs);
            m_upSince = QDateTime::currentDateTime();
            m_upMonoMs = frame_watch::monotonicMs();
            qInfo()   << "[Modbus] 链路已建立";
            // 断链期间停掉的记录区读取在这里恢复；"读不到"的结论也一并清掉 ——
            // 换了主板或改了点表之后，不该还留着上一次的判断。
            m_recFails = 0;
            m_recOff   = false;
            m_recOffSince = QDateTime();
            m_recOffMonoMs = 0;
            if (m_enabled && !m_rec->isActive()) m_rec->start();
        }
    });
}

QString ModbusManager::endpointText() const {
    if (!m_enabled) return QStringLiteral("Mock");
    if (m_isRtu)    return QString("%1 @%2").arg(m_rtuDev).arg(m_baud);
    return QString("%1:%2").arg(m_host).arg(m_port);
}

QVariantMap ModbusManager::diagnose() const {
    QVariantMap m;
    m.insert(QStringLiteral("enabled"),  m_enabled);
    // channel 用中文短名：自检页是给现场人看的，"RTU/TCP"要跟着一句人话，
    // 否则拿着屏的人不知道 RTU 指的是那根 485 线。
    m.insert(QStringLiteral("channel"),
             !m_enabled ? QStringLiteral("未启用（Mock）")
                        : (m_isRtu ? QStringLiteral("RTU · LCD_485") : QStringLiteral("TCP · 网口")));
    m.insert(QStringLiteral("endpoint"), endpointText());
    m.insert(QStringLiteral("comm"),     m_comm);
    m.insert(QStringLiteral("failStreak"), m_fail);      // 连续失败次数（≥3 判中断）
    // ★ G-131：残缺异常帧单独可见，避免与超时混成同一个"无应答"印象。
    m.insert(QStringLiteral("malformed"),  m_malformed);
    m.insert(QStringLiteral("linkDowns"),  m_linkDowns);
    m.insert(QStringLiteral("upSince"),    m_upSince.isValid()
               ? m_upSince.toString(QStringLiteral("MM-dd HH:mm:ss")) : QStringLiteral("—"));
    m.insert(QStringLiteral("upForSec"),   m_upMonoMs > 0
               ? int((frame_watch::monotonicMs() - m_upMonoMs) / 1000) : 0);
    m.insert(QStringLiteral("pollFast"), m_fast->isActive());   // 500 ms 信息区
    m.insert(QStringLiteral("pollSlow"), m_slow->isActive());   // 2 s  配置区
    // 记录区状态要能在屏上说清楚：现场会问"为什么事件列表不动"，
    // 答案可能是"主板没实现这个区"（我们已自动停读），也可能是"还在读但没新事件"。
    m.insert(QStringLiteral("pollRec"),  m_rec->isActive());
    m.insert(QStringLiteral("recOff"),   m_recOff);
    m.insert(QStringLiteral("recFails"), m_recFails);
    // ★ G-137：停读已持续多久（秒）。现场问"为什么事件不动"时，这里能区分
    //   "刚停 2 分钟"与"已停 1 小时、马上自动试探"。
    m.insert(QStringLiteral("recOffForSec"),
             (m_recOff && m_recOffMonoMs > 0)
                 ? int((frame_watch::monotonicMs() - m_recOffMonoMs) / 1000) : 0);
    if (m_cli) {
        const QVariantMap s = m_cli->stats();
        for (auto it = s.constBegin(); it != s.constEnd(); ++it)
            m.insert(it.key(), it.value());
        // ★ G-007（2026-12-09）：把"异常语义未定"直接摆到自检页上。
        //   0x04/0x06 的确切含义要靠主板方回 Q1~Q11，期间现场看到拒写时，
        //   这里是第一处能区分"链路坏 / 主板忙 / 设备故障 / 参数非法"的地方。
        //   联调第一周用该字段 + DDCJ_RTU_TRACE 抓逐帧对照 Q 清单。
        //   计数放在值里（0x04 N 次 / 0x06 M 次），一行就能对上日志。
        const int busy  = s.value(QStringLiteral("excBusy")).toInt();
        const int fault = s.value(QStringLiteral("excFault")).toInt();
        m.insert(QStringLiteral("excNote"),
                 (busy > 0 || fault > 0)
                     ? QString("已收到 0x04/0x06 异常码（设备故障/从站忙），语义未定——"
                               "需主板方回复 Q1~Q11；这些异常按链路通处理、不计断连"
                               "（0x04 %1 次 / 0x06 %2 次）").arg(fault).arg(busy)
                     : QString());
    }
    return m;
}

void ModbusManager::start() {
    if (!m_enabled) return;                 // Mock 模式：什么都不做
    // ★ 2026-12-15：linkChanged 接线原本写在 connectLinkSignals() 里却从未调用 ——
    //   记录区 m_rec->start()、断链即时 commLost()、指数退避全挂在这条信号上，
    //   等于整套断链状态机是死代码（记录区页永远"还没读到"，断链 1.5s 内控制仍可按）。
    //   在这里接一次；start() 万一被重复调用也不重复接线（避免断链时收到两次 commLost）。
    if (!m_linkSignalsConnected) {
        connectLinkSignals();
        m_linkSignalsConnected = true;
    }
    m_cli->connectLink();
    m_link->start();
    // ★ 内存泄漏定位开关（配合 DDCJ_MEM_PROBE=1 二分用）：
    //   DDCJ_NO_FAST=1 关信息区 500ms、DDCJ_NO_SLOW=1 关配置区 2s、DDCJ_NO_REC=1 关记录区 10s。
    //   生产环境不设这些变量，行为完全不变。
    if (!qEnvironmentVariableIsSet("DDCJ_NO_FAST")) m_fast->start();
    if (!qEnvironmentVariableIsSet("DDCJ_NO_SLOW")) m_slow->start();
    m_recProbe->start();                     // ★ G-137：停读满 1 小时自动试探
    if (qEnvironmentVariableIsSet("DDCJ_NO_REC")) {
        m_recOff = true;                     // 关记录区：置位 m_recOff，pollRecords 直接 return
        m_recOffSince = QDateTime();
        m_recOffMonoMs = 0;         // 内存定位开关不参与"停读自动试探"
        qInfo() << "[Modbus] DDCJ_NO_REC=1：记录区轮询已关（内存定位）";
    }
    if (qEnvironmentVariableIsSet("DDCJ_NO_FAST"))
        qInfo() << "[Modbus] DDCJ_NO_FAST=1：信息区轮询已关（内存定位）";
    if (qEnvironmentVariableIsSet("DDCJ_NO_SLOW"))
        qInfo() << "[Modbus] DDCJ_NO_SLOW=1：配置区轮询已关（内存定位）";
    // 记录区读取不在这里无条件打开：等链路真的通了一次（linkChanged(true)）再开，
    // 否则开机顺序上会先往一个还没连上的从站连甩好几帧。
}

void ModbusManager::stop() {
    m_fast->stop(); m_slow->stop(); m_link->stop(); m_rec->stop();
    m_recProbe->stop();
    m_cli->disconnectLink();
    m_comm = false;
}

void ModbusManager::poll() {
    if (!m_enabled) return;
    if (m_cli->busy()) return;              // 上一帧还没回，本轮跳过（不堆积）
    // ★ 必须是 51 字（0x0100~0x0132），不能是 48。
    //   0x0130/0x0131/0x0132 是主板的时/分/秒（点表 A 区到 0x0132 为止）。
    //   早先只读 48 字到 0x012F，applyInfoBlock() 里取时分秒时越界，
    //   W() 越界返回 0 → 屏上"主板时钟"永远是 YYYY-MM-DD 00:00:00，
    //   而且不报错、不告警，看起来只是"屏没对时"，极难发现。
    //   51 字 = 102 字节，远低于单帧 125 字上限，无副作用。
    m_cli->readHolding(PT::SW1_STATE, PT::INFO_WORDS);   // 0x0100~0x0132
}

// 记录区读取：两个区轮流，每区两帧（单帧上限 125 字）。
// 之所以"轮流"而不是"一次读两个区"：一个区 2 帧，两个区 4 帧会长时间占着总线，
// 把 500 ms 的信息区轮询挤掉，界面就会开始跳数。
void ModbusManager::pollRecords() {
    if (!m_enabled || m_recOff) return;
    if (m_cli->busy()) return;              // 上一帧还在路上，这一轮跳过
    m_recWhich = (m_recWhich == 0) ? 1 : 0;
    const RecordReader::Action a = m_recReader.start(m_recWhich);
    if (a.kind == RecordReader::Action::ReadMore) m_cli->readHolding(a.addr, a.count);
}

quint32 ModbusManager::writeRegister(quint16 addr, quint16 val) {
    if (!m_enabled) {
        emit writeResult(false, addr, val, false, ModbusErrCode::SourceDisabled, "数据源未启用");
        return 0;
    }
    return m_cli ? m_cli->writeRegister(addr, val) : 0;
}

quint32 ModbusManager::writeCoil(quint16 coil, bool on) {
    if (!m_enabled) {
        emit writeResult(false, coil, on ? 1 : 0, true, ModbusErrCode::SourceDisabled, "数据源未启用");
        return 0;
    }
    return m_cli ? m_cli->writeCoil(coil, on) : 0;
}

// ★ K03：取消一帧尚未发出的写请求。未装配客户端时 false（没有队列可撤）。
bool ModbusManager::cancelQueuedWrite(quint32 id)
{
    return m_cli && m_cli->cancelQueuedWrite(id);
}
// ★ G-006（2026-12-09）：转发给 ModbusClient；未装配客户端时 false（没有在途可谈）。
bool ModbusManager::isWritePending(quint16 addr, bool isCoil) const {
    return m_cli && m_cli->isWritePending(addr, isCoil);
}
