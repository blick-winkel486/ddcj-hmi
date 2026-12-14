#include "modbusclient.h"
#include "write_state.h"   // ★ K33：链路故障致命性判据（纯逻辑，可单测）

#include <QTcpSocket>
#include <QDebug>
#include <QDateTime>
#include <QSocketNotifier>
#include <QTime>

#include <cmath>
#include <cerrno>

#ifdef Q_OS_LINUX
#  include <fcntl.h>
#  include <unistd.h>
#  include <termios.h>
#  include <sys/ioctl.h>
#  include <linux/serial.h>       // struct serial_rs485；老内核头没有 TIOCSRS485 时下面用宏守卫
#endif

// ============================================================ TCP 传输层
ModbusTcpTransport::ModbusTcpTransport(QObject* parent) : ModbusTransport(parent) {
    m_sock = new QTcpSocket(this);
    connect(m_sock, &QTcpSocket::connected,    this, &ModbusTcpTransport::onConnected);
    connect(m_sock, &QTcpSocket::disconnected, this, &ModbusTcpTransport::onDisconnected);
    connect(m_sock, &QTcpSocket::readyRead,    this, &ModbusTcpTransport::onReadyRead);
    connect(m_sock, &QTcpSocket::errorOccurred, this, &ModbusTcpTransport::onSocketError);
    // ★ G-133（2026-12-10）：连接建立超时。QTcpSocket 自身没有握手超时，
    //   端点不可达（黑洞/网线未接）时会长时间停在 ConnectingState，上层只能反复
    //   定时 abort 重连，日志永远是"操作被取消"，首连原因不可见。
    //   DDCJ_TCP_CONNECT_TIMEOUT 可覆盖（ms），默认 5000。
    int t = qEnvironmentVariableIntValue("DDCJ_TCP_CONNECT_TIMEOUT");
    if (t <= 0) t = 5000;
    m_connectTimeoutMs = t;
    m_connTo = new QTimer(this);
    m_connTo->setSingleShot(true);
    connect(m_connTo, &QTimer::timeout, this, &ModbusTcpTransport::onConnectTimeout);
}

void ModbusTcpTransport::setEndpoint(const QString& host, quint16 port, quint8 unit) {
    m_host = host; m_port = port; m_unit = unit;
}

bool ModbusTcpTransport::open() {
    if (m_host.isEmpty()) { emit linkFailed("未配置从站地址"); return false; }
    if (m_sock->state() == QAbstractSocket::ConnectedState) return true;
    // ★ G-133（2026-12-10）：正在握手就不要每 2s 打断一次 —— 由 m_connTo 的
    //   连接超时统一收尾并给出原因，避免"重连定时器 abort 正在进行的连接"风暴。
    if (m_sock->state() == QAbstractSocket::ConnectingState) return true;
    if (m_sock->state() != QAbstractSocket::UnconnectedState) m_sock->abort();
    m_rx.clear();
    m_connTo->start(m_connectTimeoutMs);
    m_sock->connectToHost(m_host, m_port);      // 异步，结果看信号
    return true;
}

void ModbusTcpTransport::close() {
    m_connTo->stop();
    m_rx.clear();
    m_aborting = true;
    if (m_sock->state() != QAbstractSocket::UnconnectedState) m_sock->abort();
    m_aborting = false;
}

bool ModbusTcpTransport::isConnecting() const {
    return m_sock && m_sock->state() == QAbstractSocket::ConnectingState;
}

void ModbusTcpTransport::onConnectTimeout() {
    if (!m_sock || m_sock->state() != QAbstractSocket::ConnectingState) return;
    m_rx.clear();
    m_aborting = true;
    m_sock->abort();                          // 离开 ConnectingState，下一次 tick 重新发起
    m_aborting = false;
    emit linkFailed(QString("TCP 连接超时（%1:%2，%3 ms 内未完成三次握手：端点不可达/网线未接/从站未启动）")
                    .arg(m_host).arg(m_port).arg(m_connectTimeoutMs));
}

bool ModbusTcpTransport::isOpen() const {
    return m_sock && m_sock->state() == QAbstractSocket::ConnectedState;
}

bool ModbusTcpTransport::hasPendingInput() const {
    return m_sock && m_sock->bytesAvailable() > 0;
}

void ModbusTcpTransport::sendPdu(const QByteArray& pdu) {
    if (!isOpen()) { emit linkFailed("链路未连接"); return; }
    ++m_tid;
    QByteArray mbap;
    mbap.reserve(7 + pdu.size());
    mbap.append(char((m_tid >> 8) & 0xFF));
    mbap.append(char(m_tid & 0xFF));
    mbap.append(char(0));                       // protocol id = 0
    mbap.append(char(0));
    const quint16 len = quint16(pdu.size() + 1);
    mbap.append(char((len >> 8) & 0xFF));
    mbap.append(char(len & 0xFF));
    mbap.append(char(m_unit));
    m_sock->write(mbap + pdu);
    m_sock->flush();
}

void ModbusTcpTransport::onConnected()  { m_connTo->stop(); emit linkOpened(); }

void ModbusTcpTransport::onDisconnected() {
    m_connTo->stop();
    m_rx.clear();
    if (m_aborting) return;                  // 主动 abort（close/超时）不重复报断链
    emit linkClosed();
}

void ModbusTcpTransport::onSocketError() {
    if (m_aborting) return;                  // ★ G-133：超时 abort 触发的错误已由超时路径说明
    m_connTo->stop();
    if (m_sock->error() == QAbstractSocket::RemoteHostClosedError) return;   // 交给 onDisconnected
    emit linkFailed(m_sock->errorString());
}

void ModbusTcpTransport::onReadyRead() {
    m_rx += m_sock->readAll();
    // 按 MBAP 的 length 字段拆包，一次可能到多帧
    while (m_rx.size() >= 7) {
        const quint16 tid = quint16((quint8(m_rx.at(0)) << 8) | quint8(m_rx.at(1)));
        const quint16 len = quint16((quint8(m_rx.at(4)) << 8) | quint8(m_rx.at(5)));
        if (len < 2 || len > 260) { m_rx.clear(); emit linkFailed("MBAP 长度非法"); return; }
        const int total = 6 + len;
        if (m_rx.size() < total) break;                 // 半帧，等下次
        const QByteArray pdu = m_rx.mid(7, len - 1);
        m_rx.remove(0, total);
        if (tid != m_tid) {
            qWarning() << "[Modbus] 事务号不匹配，丢弃帧 tid=" << tid << "期望" << m_tid;
            continue;
        }
        emit pduReceived(pdu);
    }
}

// ============================================================ RTU 传输层
#ifdef Q_OS_LINUX
static speed_t baudToSpeed(int baud) {
    switch (baud) {
    case 1200:   return B1200;
    case 2400:   return B2400;
    case 4800:   return B4800;
    case 9600:   return B9600;
    case 19200:  return B19200;
    case 38400:  return B38400;
    case 57600:  return B57600;
    case 115200: return B115200;
    default:     return speed_t(0);
    }
}
#endif

// 逐帧收发追踪：默认关闭（每 500 ms 轮询会刷 4 行，一天几十 MB）。
// 现场排查"通信时好时坏"时 `systemctl set-environment` 或 drop-in 里加 DDCJ_RTU_TRACE=1 再重启即可。
// 2026-11-02 就是靠它定位到「主线程被 AI 冷抓 RTSP 按住 2 秒」的。
static bool rtuTrace()
{
    static const bool on = qEnvironmentVariableIsSet("DDCJ_RTU_TRACE");
    return on;
}
static QString T() { return QTime::currentTime().toString("ss.zzz"); }

#ifdef Q_OS_LINUX
// ★ G-050（2026-12-09）：RTU 帧界按波特率自适应（只影响 Linux RTU，TCP 的 MBAP 拆包不动）。
//   每字节线上时长 = 10 bit / 波特率（8N1：起始 1 + 数据 8 + 停止 1）。
static double rtuCharMs(int baud)
{
    return baud > 0 ? 10000.0 / double(baud) : 1.0;    // 115200 → ≈0.087ms
}

// 由已收到的字节预估整帧长度（含地址与 CRC）；判不出返回 -1。
// 0x03 的字节计数在第 3 字节，只收到 2 字节时还得再等。
static int rtuExpectedLen(const QByteArray& buf)
{
    if (buf.size() < 2) return -1;
    const quint8 fc = quint8(buf.at(1));
    if (fc & 0x80) return 5;                              // addr fc exc crc2
    if (fc == 0x03) return buf.size() >= 3 ? 3 + int(quint8(buf.at(2))) + 2 : -1;
    if (fc == 0x05 || fc == 0x06) return 8;               // addr fc hi lo crc2
    return -1;
}
#endif

ModbusRtuTransport::ModbusRtuTransport(QObject* parent) : ModbusTransport(parent) {
    m_gap = new QTimer(this);
    m_gap->setSingleShot(true);
    connect(m_gap, &QTimer::timeout, this, &ModbusRtuTransport::onFrameGap);
}

ModbusRtuTransport::~ModbusRtuTransport() { close(); }

void ModbusRtuTransport::setEndpoint(const QString& dev, int baud, quint8 unit, bool useRs485) {
    m_dev = dev; m_baud = baud; m_unit = unit; m_useRs485 = useRs485;
}

bool ModbusRtuTransport::isOpen() const { return m_fd >= 0; }

bool ModbusRtuTransport::hasPendingInput() const {
#ifdef Q_OS_LINUX
    // FIONREAD 看内核接收缓冲还有多少字节未读。不用 ::read 探测：
    // 那会把数据从缓冲里取走，绕开 onReadable 的 3.5 字符切帧逻辑。
    int n = 0;
    return m_fd >= 0 && ::ioctl(m_fd, FIONREAD, &n) == 0 && n > 0;
#else
    return false;
#endif
}

bool ModbusRtuTransport::open() {
#ifndef Q_OS_LINUX
    emit linkFailed(QStringLiteral("RTU 通道仅支持 Linux（Windows 侧请用 TCP，或走 WSL）"));
    return false;
#else
    if (m_dev.isEmpty()) { emit linkFailed(QStringLiteral("未配置串口设备")); return false; }
    if (m_fd >= 0) return true;

    const speed_t sp = baudToSpeed(m_baud);
    if (!sp) {
        emit linkFailed(QString("不支持的波特率 %1（可用 9600/19200/38400/57600/115200）").arg(m_baud));
        return false;
    }
    // ★ G-050（2026-12-09）：静默窗口下限 = max(5ms, 2 字符时间)。
    //   115200 下 2 字符 ≈0.17ms、9600 下 ≈2.1ms，都仍取 5ms（QTimer 分辨率）。
    //   "帧内绝不会空 5ms"的旧假设对长帧不成立，onReadable 会按预估帧长再延长窗口。
    m_gapMs = qMax(5, int(std::ceil(2 * rtuCharMs(m_baud))));

    const QByteArray dev = m_dev.toLocal8Bit();
    // O_NONBLOCK：读靠 QSocketNotifier，不在 read 里阻塞事件循环
    m_fd = ::open(dev.constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (m_fd < 0) {
        emit linkFailed(QString("打开 %1 失败：%2")
                        .arg(m_dev, QString::fromLocal8Bit(::strerror(errno))));
        return false;
    }

    struct termios tio;
    if (::tcgetattr(m_fd, &tio) != 0) {
        failAndClose(QString("读取 %1 串口属性失败").arg(m_dev));
        return false;
    }
    ::cfmakeraw(&tio);                        // 关掉回显/换行转换/信号字符 —— RTU 是二进制
    tio.c_cflag |= (CLOCAL | CREAD);          // 忽略调制解调器控制线，允许接收
    tio.c_cflag &= ~(PARENB | CSTOPB | CSIZE | CRTSCTS);   // 8N1、无硬件流控
    tio.c_cflag |= CS8;
    tio.c_iflag &= ~(IXON | IXOFF | IXANY);
    tio.c_cc[VMIN]  = 0;                      // 非阻塞读：有多少拿多少
    tio.c_cc[VTIME] = 0;
    ::cfsetispeed(&tio, sp);
    ::cfsetospeed(&tio, sp);
    if (::tcsetattr(m_fd, TCSANOW, &tio) != 0) {
        failAndClose(QString("设置 %1 为 %2 8N1 失败").arg(m_dev).arg(m_baud));
        return false;
    }
    ::tcflush(m_fd, TCIOFLUSH);               // 丢掉打开前残留在缓冲里的半帧

    // 半双工 DE 转向：交给内核在「发送完成」中断里翻，比用户态 gpio_set() 可靠。
    // ★ 手动翻向必须先 tcdrain() 到 TC，否则末字节被截断、从站 CRC 错不回包。
    // pty 与普通 232 口不支持该 ioctl → 退化(rs485Active=false) 不算错误。
    // ★ 更正（2026-12-09，G-116）：本板 dw-apb-uart 对 TIOCSRS485 只读不写（errno 25），
    //   内核模式实为未启用；DE 方向由**硬件 TX 自动换向电路独占**，用户态无任何翻转动作，
    //   仅 tcdrain 到 TC 保证末字节出清。rs485Active=false 只表示"内核模式未启用"，不是翻向来源。

    m_rs485Active = false;
#if defined(TIOCSRS485) && defined(TIOCGRS485)
    if (m_useRs485) {
        struct serial_rs485 rs;
        memset(&rs, 0, sizeof(rs));
        // ★ 探能力必须用 GET：TIOCSRS485 不会把当前配置回写进结构体。
        //   原来拿全零 flags 去 SET 再判 `rs.flags & SER_RS485_ENABLED`，条件恒假
        //   —— 在支持该 ioctl 的驱动上等于"悄悄清掉内核已有配置后放弃"。
        //   本板 dw-apb-uart 是 SET 返回 errno 25（只读不写），退化路径不变。
        if (::ioctl(m_fd, TIOCGRS485, &rs) == 0) {
            rs.flags |= SER_RS485_ENABLED;            // 发送时 RTS 拉高
            rs.flags |= SER_RS485_RTS_ON_SEND;
            rs.flags &= ~SER_RS485_RTS_AFTER_SEND;    // 收完回低（半双工）
            rs.delay_rts_before_send = 0;
            rs.delay_rts_after_send  = 0;
            if (::ioctl(m_fd, TIOCSRS485, &rs) == 0) {
                m_rs485Active = true;
            } else {
                qWarning() << "[Modbus] TIOCSRS485 写失败（内核模式未启用，方向由硬件 TX 自动换向，不影响收发）:"
                           << QString::fromLocal8Bit(::strerror(errno));
            }
        } else {
            qWarning() << "[Modbus] 该串口不支持 TIOCGRS485（pty / 普通 232 口）；"
                          "内核模式未启用，方向由硬件 TX 自动换向";
        }
    }
#endif
    m_rx.clear();
    m_notify = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_notify, &QSocketNotifier::activated, this, &ModbusRtuTransport::onReadable);

    qInfo() << "[Modbus] RTU 已打开" << m_dev << m_baud << "8N1 unit=" << m_unit
            << "内核RS485=" << (m_rs485Active ? "是" : "否(退化)");
    emit linkOpened();
    return true;
#endif
}

void ModbusRtuTransport::failAndClose(const QString& why) {
    close();
    emit linkFailed(why);
}

void ModbusRtuTransport::close() {
    m_gap->stop();
    m_rx.clear();
    if (m_notify) { m_notify->setEnabled(false); m_notify->deleteLater(); m_notify = nullptr; }
#ifdef Q_OS_LINUX
    if (m_fd >= 0) { ::close(m_fd); m_fd = -1; }
#endif
    m_rs485Active = false;
}

void ModbusRtuTransport::sendPdu(const QByteArray& pdu) {
#ifdef Q_OS_LINUX
    if (m_fd < 0) { emit linkFailed(QStringLiteral("串口未打开")); return; }

    // ★ 发新请求前先丢掉接收缓冲里的残留。
    //   半双工主从：发送期间线上不可能有"这一笔"的响应，缓冲里若还有字节，
    //   只能是上一笔迟到的响应或半截残帧（上一笔已超时判失败）。
    //   不清掉的话，残留会被 onFrameGap 切成帧、当成新请求的响应交上去 ——
    //   而 RTU 没有事务号，事后再也分不出真假。onPdu() 里的事务校验是第二道闸。
    m_gap->stop();
    if (!m_rx.isEmpty()) {
        // ★ 2026-12-09 / 审计 G-025：故障时这条会逐条刷屏（Restart=always 3s 循环再放大），
        //   7×24 会把 eMMC 写满。同一警告 60 秒窗口内最多 1 条，下次输出附节流计数。
        //   只在真要输出时才拼 hex —— 被节流的那些连字符串都不生成。
        static qint64 lastWarnAt = 0;
        static int suppressed = 0;
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (lastWarnAt != 0 && now - lastWarnAt < 60) {
            ++suppressed;
        } else {
            const int n = suppressed;
            suppressed = 0;
            lastWarnAt = now;
            qWarning().noquote() << (QStringLiteral("[Modbus] RTU 发送前丢弃残留 %1 字节 %2")
                                        .arg(m_rx.size()).arg(QString::fromLatin1(m_rx.toHex(' ')))
                                    + (n > 0 ? QStringLiteral("（过去 60s 另有 %1 条同类已节流）").arg(n)
                                             : QString()));
        }
        m_rx.clear();
    }

    QByteArray f;
    f.reserve(pdu.size() + 3);
    f.append(char(m_unit));                   // 从站地址
    f += pdu;
    const quint16 c = modbusCrc16(f);
    f.append(char(c & 0xFF));                 // ★ RTU 的 CRC 是低字节在前
    f.append(char((c >> 8) & 0xFF));

    int off = 0, spins = 0;
    while (off < f.size()) {                  // 非阻塞 fd：写不完整要把剩下的补上
        const ssize_t n = ::write(m_fd, f.constData() + off, size_t(f.size() - off));
        if (n > 0) { off += int(n); spins = 0; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            // 8 字节帧不会把发送缓冲打满；真打满说明串口被拔 / 驱动异常。
            // 原来无上界 usleep 空转，会把主事件循环一起拖住 —— 而 Modbus 的
            // 超时定时器也在同一个循环里，结果是"界面卡死 + 误报通信中断"。
            if (++spins > 50) {               // 50 × 200µs = 10ms 上限
                emit linkFailed(QStringLiteral("串口发送缓冲持续不可写，判链路异常"));
                return;
            }
            ::usleep(200);                    // 短暂退让即可
            continue;
        }
        emit linkFailed(QString("串口写失败：%1").arg(QString::fromLocal8Bit(::strerror(errno))));
        return;
    }
    if (!m_rs485Active)
        ::tcdrain(m_fd);                      // 无内核 RS485 时至少等字节出清再返回
                                              // 更正（2026-12-09，G-116）：tcdrain 只保证末字节到 TC，方向由硬件自动换向电路独占

    // ★ 诊断日志（2026-11-02）：发送时刻与内容，和 RX/切帧/无在途 三条一起还原时序
    if (rtuTrace()) qInfo() << T() << "[RTU] TX" << f.size() << "B";
#else
    Q_UNUSED(pdu)
    emit linkFailed(QStringLiteral("RTU 通道仅支持 Linux"));
#endif
}

void ModbusRtuTransport::onReadable() {
#ifdef Q_OS_LINUX
    if (m_fd < 0) return;
    char buf[512];
    forever {
        const ssize_t n = ::read(m_fd, buf, sizeof(buf));
        if (n > 0) {
            m_rx.append(buf, int(n));
            if (m_rx.size() > 4096) {         // 垃圾灌进来不能无限涨
                // ★ G-130（2026-12-10）：溢出单独计数，不混入 badCrc。
                //   badCrc 只表示"切帧失败"；混用会让自检把"波特率/校验位对不上"
                //   误读成"总线噪声导致帧被切坏"，两者的排查方向不同。
                m_statRxOverflow++;
                m_rx.clear();
                qWarning() << "[Modbus] RTU 接收缓冲溢出，已清空（对端波特率/校验对不上？）"
                              "累计" << m_statRxOverflow << "次";
                if (m_notify) m_notify->setEnabled(true);
                return;
            }
            if (m_rx.size() == int(n))     // 本次是从空开始的（首段）
                if (rtuTrace()) qInfo() << T() << "[RTU] RX +" << int(n) << "B（首段）";
            // ★ G-050（2026-12-09）：帧界窗口不只看"静默多久"，还看"整帧还差多久"。
            //   长帧（51 字应答 = 107B @115200 ≈9.3ms）在固定 5ms gap 下，从站中途
            //   停一下就会被切成两段、各自 CRC 失败后整帧丢弃。这里在首段到达后按
            //   功能码预估整帧长度：只要缓冲还短于预估长度，就把静默窗口延长到
            //   "剩余字节传输时长 + 帧间余量"，等待期内不切帧。
            //   未知功能码 / 估不出长度时退回固定的 m_gapMs（TCP 拆包逻辑完全不动）。
            int waitMs = m_gapMs;
            const int expect = rtuExpectedLen(m_rx);
            if (expect > m_rx.size()) {
                const int needMs = int(std::ceil((expect - m_rx.size()) * rtuCharMs(m_baud)))
                                 + m_gapMs;
                if (needMs > waitMs) waitMs = needMs;
            }
            m_gap->start(waitMs);            // 每收到一段就重置，窗口内不切帧
            if (rtuTrace()) qInfo() << T() << "[RTU] gap start(" << waitMs
                                    << "ms, 预期" << expect << "B) 缓冲" << m_rx.size() << "B";
            continue;
        }
        if (n == 0) break;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        // 读出错（USB 串口被拔掉常见 EIO）：必须让上层知道，否则界面会一直"通信中断"却查不到原因
        failAndClose(QString("串口读失败：%1").arg(QString::fromLocal8Bit(::strerror(errno))));
        return;
    }
#endif
}

// 静默 3.5 字符 = 一帧结束。切帧本身在 rtuSplitFrames()（纯函数，可单测），
// 这里只负责：把缓冲交给它、打诊断、把 PDU 往上报。
void ModbusRtuTransport::onFrameGap() {
    if (rtuTrace()) qInfo() << T() << "[RTU] GAP 触发，缓冲" << m_rx.size() << "B";
    if (m_rx.isEmpty()) return;
    const QByteArray buf = m_rx;
    m_rx.clear();

    const RtuSplitResult res = rtuSplitFrames(buf, m_unit);
    for (const QString& w : res.warnings)
        qWarning().noquote() << w;
    if (res.badCrc > 0) {
        const int prev = m_statBadCrc;
        m_statBadCrc += res.badCrc;
        // ★ G-132（2026-12-10）：除了坏帧次数，还量化"一帧坏连带丢了多少字节"。
        //   噪声环境下一帧头部误码会让后续完好帧一起被丢；只数次数看不出放大效应。
        //   单次丢弃超过 256B（约 2 个最大读帧）或累计每跨 4KB 提示一次总线质量。
        if (res.droppedBytes > 0) {
            const int prevBytes = m_statDroppedBytes;
            m_statDroppedBytes += res.droppedBytes;
            if (res.droppedBytes > 256
                || (prevBytes / 4096) != (m_statDroppedBytes / 4096)) {
                qWarning().noquote() << QStringLiteral(
                    "[Modbus] RTU 坏帧连带丢弃字节：本次 %1 B，累计 %2 B。"
                    "该值持续增长说明总线质量差（噪声/接地/波特率或校验位不匹配），"
                    "不只是偶发误切")
                    .arg(res.droppedBytes).arg(m_statDroppedBytes);
            }
        }
        // ★ G-050（2026-12-09）：坏帧丢弃计数按"首次 + 每 10 次"打一条累计告警，
        //   避免真线偶发误切时逐帧刷屏（单帧 hex 已由上面 warnings 输出一次）。
        if (prev == 0 || prev / 10 != m_statBadCrc / 10)
            qWarning().noquote() << QStringLiteral(
                "[Modbus] RTU 坏帧丢弃累计 %1 次（本次 %2，波特率 %3）。"
                "持续增长时检查从站发送连续性 / 波特率与校验位")
                .arg(m_statBadCrc).arg(res.badCrc).arg(m_baud);
    }

    for (const RtuFrame& f : res.frames) {
        if (rtuTrace())
            qInfo() << T() << "[RTU] 切帧 len=" << f.len
                    << "fc=0x" + QString::number(quint8(f.pdu.at(0)), 16)
                    << "addr=" << f.addr << "剩余" << f.rest << "B";
        emit pduReceived(f.pdu);
    }
}

// ============================================================ 主站
ModbusClient::ModbusClient(QObject* parent) : QObject(parent) {
    m_tcp = new ModbusTcpTransport(this);
    m_to = new QTimer(this);
    m_to->setSingleShot(true);
    connect(m_to, &QTimer::timeout, this, &ModbusClient::onTimeout);
    bindTransport(m_tcp);
}

// 换传输层：解绑旧的、接上新的。从站地址/超时/队列都在本类，换层不影响上层任何代码。
void ModbusClient::bindTransport(ModbusTransport* t) {
    if (m_tr) disconnect(m_tr, nullptr, this, nullptr);
    m_tr = t;
    connect(m_tr, &ModbusTransport::pduReceived, this, &ModbusClient::onPdu);
    connect(m_tr, &ModbusTransport::linkOpened, this, [this] {
        if (m_linkUp) return;
        m_linkUp = true;
        m_linkDead = false;     // ★ K33：链路真的建立了，致命标记清除
        // 这里不打印：上层 ModbusManager 会打，两处都打就是同一件事两条日志
        emit linkChanged(true);
    });
    connect(m_tr, &ModbusTransport::linkFailed, this, [this](const QString& why) {
        const bool was = m_linkUp;
        m_linkUp = false;
        m_to->stop();
        failInFlight(was ? QStringLiteral("链路断开，指令可能未送达")
                         : QStringLiteral("链路未连接"));
        // ★ 第二轮审计 K33（2026-12-12）：**明确致命**的故障必须真的 close 传输层。
        //   原实现只发 linkFailed、不改传输层状态：
        //     · RTU：open() 是 `if (m_fd >= 0) return true;` —— fd 还在，isOpen() 仍真；
        //     · TCP：MBAP 长度非法时 socket 仍是 ConnectedState，isOpen() 仍真。
        //   而 ModbusManager 的重连定时器判据是
        //     `if (!m_cli->isOpen() && !m_cli->isConnecting()) connectLink();`
        //   → isOpen() 永远为真 → 重连永不触发，链路**永久空转**，
        //   现场表现是"通信中断后再也恢复不了，必须重启进程"。
        //   判据：这里收到的都是"这帧根本不是一次合法应答"类故障（MBAP 非法、
        //   串口写失败/发送缓冲持续不可写、打开失败…），继续复用同一个 fd/socket
        //   没有意义，必须关掉让重连流程重新走一遍 open。
        //   ⚠ 不能无条件 close：TCP 的 RemoteHostClosedError 已由 onDisconnected
        //   走 linkClosed 分支（那边 close 会重复 abort），所以这里按传输层类型问。
        if (m_tr && write_state::linkFailureIsFatal(
                        write_state::classifyLinkFailure(why))) {
            qWarning().noquote()
                << QStringLiteral("[Modbus] 致命链路故障，主动关闭传输层以触发重连：%1").arg(why);
            m_linkDead = true;      // ★ K33：让上层重连判据忽略"看起来还开着"
            m_tr->close();
        }
        // ★ 2026-12-09 / 审计 G-051：首连失败的原因以前被 `if (!was) return;` 吞掉
        //   （TCP 从站没起、host 不可达、串口不存在/无权限在现场日志里不可见）。
        //   现在：首次失败或原因与上次不同 → 立即打一条带 reason 的 warning；
        //   相同原因重复失败按 60 秒节流聚合（与 rejectFrame 同风格，判定不变）。
        static QString lastFailReason;
        static qint64 lastFailWarnAt = 0;
        static int failSuppressed = 0;
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const bool newReason = (why != lastFailReason);
        if (lastFailWarnAt == 0 || newReason || now - lastFailWarnAt >= 60) {
            const int n = failSuppressed;
            failSuppressed = 0;
            lastFailWarnAt = now;
            lastFailReason = why;
            qWarning().noquote() << (QStringLiteral("[Modbus] 链路连接失败: %1").arg(why)
                                     + (n > 0 ? QStringLiteral("（过去 60s 另有 %1 次同类已节流）").arg(n)
                                              : QString()));
        } else {
            ++failSuppressed;
        }
        // ★ G-133（2026-12-10）：首次连不上也通知上层 —— 否则重连退避拿不到
        //   "连接失败"这个事件，只能按固定 2s 无限重试。首次失败不计入 m_linkDowns
        //   （ModbusManager 用 m_upSince 是否有效区分"，"开机从未连上"）。
        emit linkChanged(false);
    });
    connect(m_tr, &ModbusTransport::linkClosed, this, [this] {
        if (!m_linkUp) return;
        m_linkUp = false;
        m_to->stop();
        failInFlight(QStringLiteral("链路断开，指令可能未送达"));
        emit linkChanged(false);
    });
}

void ModbusClient::setEndpoint(const QString& host, quint16 port, quint8 unit) {
    if (!m_tcp) m_tcp = new ModbusTcpTransport(this);
    m_tcp->setEndpoint(host, port, unit);
    bindTransport(m_tcp);
    m_trName = QString("TCP %1:%2").arg(host).arg(port);
}

void ModbusClient::setRtuEndpoint(const QString& dev, int baud, quint8 unit, bool useRs485) {
    if (m_tr && m_tr->isOpen()) m_tr->close();
    if (!m_rtu) m_rtu = new ModbusRtuTransport(this);
    m_rtu->setEndpoint(dev, baud, unit, useRs485);
    bindTransport(m_rtu);
    m_trName = QString("RTU %1@%2").arg(dev).arg(baud);
}

bool ModbusClient::connectLink() {
    return m_tr->open();      // 异步：连上后由 linkOpened → linkChanged(true)
}

void ModbusClient::disconnectLink() {
    // ★ 2026-12-10 / 审计 G-129：主动停链时先把在途/排队请求判失败并标明"主动断开"。
    //   否则 stop() 后超时定时器仍会走到点，把主动下令停链伪装成"设备无应答超时"，
    //   现场排查会朝从站/线路方向查，而真实原因是我们自己停的。
    //   先置 m_linkUp=false 再 close：TCP abort 触发的 linkClosed 会被上层忽略，不会重复判失败。
    m_to->stop();
    failInFlight(QStringLiteral("链路主动断开"));
    m_linkUp = false;
    m_tr->close();
}

bool ModbusClient::isOpen() const { return m_tr->isOpen(); }

bool ModbusClient::isConnecting() const {
    return m_tcp && m_tr == static_cast<ModbusTransport*>(m_tcp) && m_tcp->isConnecting();
}

QVariantMap ModbusClient::stats() const {
    QVariantMap m;
    m.insert(QStringLiteral("transport"), m_trName);
    m.insert(QStringLiteral("open"),      m_tr->isOpen());
    m.insert(QStringLiteral("linked"),    m_linkUp);
    m.insert(QStringLiteral("ok"),        m_statOk);         // 成功应答帧数
    m.insert(QStringLiteral("timeout"),   m_statTimeout);    // 超时/无响应（含 CRC 错被从站丢弃）
    m.insert(QStringLiteral("exc"),       m_statExc);        // 从站回异常码
    // ★ G-007（2026-12-09）：0x06 从站忙 / 0x04 设备故障单独暴露，供 diagnose() 出提示。
    m.insert(QStringLiteral("excBusy"),   m_statExcBusy);    // 0x06 从站忙（语义未定）
    m.insert(QStringLiteral("excFault"),  m_statExcFault);   // 0x04 设备故障（语义未定）
    m.insert(QStringLiteral("excMalformed"), m_statMalformed); // ★ G-131：残缺异常帧
    m.insert(QStringLiteral("late"),      m_statLate);       // 迟到帧被丢弃
    // ★ G-052（2026-12-09）：队列溢出单独计数。这个数字大 ≠ 链路坏；
    //   现场看到它涨，应调大超时或减少下发密度，而不是去量 485 线。
    m.insert(QStringLiteral("overflow"),  m_statOverflow);   // 队列溢出被拒（不计断链）
    m.insert(QStringLiteral("queued"),    m_queue.size());
    m.insert(QStringLiteral("inFlight"),  m_hasCur);
    m.insert(QStringLiteral("timeoutMs"), m_timeoutMs);
    m.insert(QStringLiteral("timeoutEff"), m_curTimeoutMs);  // ★ G-053：本次请求实际超时
    // RS-485 只有 RTU 才有意义：pty/普通 232 口上 TIOCSRS485 会退化，
    // 这个布尔值就是"DE 到底靠内核还是靠硬件自动翻向"的现场依据。
    // 更正（2026-12-09，G-116）：该值仅表示内核 RS485 模式是否启用（信息）；方向恒由硬件 TX 自动换向电路独占。
    if (m_rtu) {
        m.insert(QStringLiteral("rs485"),    m_rtu->rs485Active());
        m.insert(QStringLiteral("badCrc"),   m_rtu->badCrcCount());
        // ★ G-130：接收缓冲溢出独立暴露，与 badCrc（切帧失败）分开看。
        m.insert(QStringLiteral("rxOverflow"), m_rtu->rxOverflowCount());
        // ★ G-132：坏帧连带丢弃的字节数，用于判断噪声放大效应。
        m.insert(QStringLiteral("droppedBytes"), m_rtu->droppedBytesCount());
        m.insert(QStringLiteral("dev"),      m_rtu->device());
        m.insert(QStringLiteral("baud"),     m_rtu->baud());
    }
    return m;
}

void ModbusClient::readHolding(quint16 addr, quint16 qty) {
    // 单帧上限按 Modbus 标准 125。超了是真错，告警但不改调用方意图（截断会造出错数据）。
    if (qty > MAX_READ_QTY) {
        qWarning() << "[Modbus] 单帧读超过 Modbus 上限 125：" << qty
                   << "addr=0x" << QString::number(addr, 16).rightJustified(4, '0');
    }
    // 读请求不参与"排队取消"语义，id 留 0（不做登记）。
    enqueue({0x03, addr, qty, 0});
}

quint32 ModbusClient::writeRegister(quint16 addr, quint16 val) {
    // ★ K03：写请求带 id，屏侧超时后才能定向取消"还没发出去"的那一帧。
    const quint32 id = nextWriteId();
    enqueue({0x06, addr, val, id});
    return id;
}

quint32 ModbusClient::writeCoil(quint16 coil, bool on) {
    const quint32 id = nextWriteId();
    enqueue({0x05, coil, quint16(on ? 0xFF00 : 0x0000), id});
    return id;
}

// ★ K03：请求 ID 发生器。跳过 0（0 保留给"未登记"的读请求），且不回绕到 0。
quint32 ModbusClient::nextWriteId()
{
    const quint32 id = m_nextReqId++;
    if (m_nextReqId == 0) m_nextReqId = 1;
    return id == 0 ? nextWriteId() : id;
}

// ★ K03：从**队列**里撤掉一帧尚未发出的写请求。
//   刻意不做的事：绝不取消 `m_cur`（已写进总线）——
//   半双工下那一帧可能已被从站执行，屏侧只能保持"执行状态未知"，
//   假装它没发生会让"柜内动了但屏上说没动"成为可能。
bool ModbusClient::cancelQueuedWrite(quint32 id)
{
    if (id == 0) return false;
    for (int i = 0; i < m_queue.size(); ++i) {
        if (m_queue.at(i).id == id) {
            const Req r = m_queue.takeAt(i);
            qWarning() << "[Modbus] 已从队列撤下未发出的写请求 id=" << id
                       << "fc=0x" << QString::number(r.fc, 16)
                       << "addr=0x" << QString::number(r.addr, 16).rightJustified(4, '0');
            ++m_statCanceled;
            return true;
        }
    }
    return false;
}

// ★ G-006（2026-12-09）：该写是否还在主站里（在途 m_cur 或队列 m_queue）。
//   只按"同地址 + 同功能码"判：同一目标被防连点拦过，队列里不会有重复；
//   这里回答的是"本帧发出去了没有"，供超时路径区分排队/在途与已发出未应答。
bool ModbusClient::isWritePending(quint16 addr, bool isCoil) const {
    const quint8 fc = isCoil ? 0x05 : 0x06;
    if (m_hasCur && m_cur.fc == fc && m_cur.addr == addr) return true;
    for (const Req& r : m_queue)
        if (r.fc == fc && r.addr == addr) return true;
    return false;
}

void ModbusClient::enqueue(const Req& r) {
    if (m_queue.size() > 8) {                 // 保护：不无限堆积
        // ★ G-052（2026-12-09）：用独立错误码而不是 -1（超时样式）。
        //   溢出是从站无响应导致请求积压，链路本身还通着；走 -1 会让下游把它
        //   计入连续失败次数，批量下发叠加轮询时 3 次溢出就误判"通信中断"并锁控制。
        ++m_statOverflow;
        failReq(r, kErrOverflow, "请求队列溢出（从站无响应导致积压，链路未断）");
        return;
    }
    m_queue.enqueue(r);
    pump();
}

void ModbusClient::failReq(const Req& r, int exceptionCode, const QString& why) {
    emit requestFailed(r.addr, exceptionCode, why);
    if (r.fc == 0x05 || r.fc == 0x06)
        emit writeFailed(r.addr, r.arg, r.fc == 0x05, exceptionCode, why);
}

// 断链时必须把在途/排队请求全部判失败。
// 早先这里只是 m_queue.clear() + m_hasCur=false，等于把请求悄悄吞了 ——
// 上层等不到任何回执，只能靠 1.5s 兜底定时器才发现"没成"，用户点了按钮
// 一秒半才看到红条，而且原因写成"通道无响应"（其实是链路断了）。
void ModbusClient::failInFlight(const QString& why) {
    if (m_hasCur) {
        m_hasCur = false;
        failReq(m_cur, -1, why);
    }
    while (!m_queue.isEmpty())
        failReq(m_queue.dequeue(), -1, why);
}

void ModbusClient::pump() {
    if (m_hasCur) return;
    if (m_queue.isEmpty()) return;
    if (!isOpen()) {
        // 链路没通：把排队的一起判失败，不要挂着等超时。
        // ★ 原来这里只 dequeue 一帧就 return，剩下的要等下一次 enqueue 才动 ——
        //   批量下发（对时 6 帧）在"链路还没连上"时被卡住，后 5 帧就一直挂着，
        //   上层 1.5 s 后统一报"通道无响应"，把"链路未连接"这个真实原因盖掉了。
        while (!m_queue.isEmpty()) {
            const Req r = m_queue.dequeue();
            m_statTimeout++;
            failReq(r, -1, "链路未连接");
        }
        return;
    }
    m_cur = m_queue.dequeue();
    m_hasCur = true;
    QByteArray pdu;
    pdu.append(char(m_cur.fc));
    pdu.append(char((m_cur.addr >> 8) & 0xFF));
    pdu.append(char(m_cur.addr & 0xFF));
    pdu.append(char((m_cur.arg >> 8) & 0xFF));
    pdu.append(char(m_cur.arg & 0xFF));
    m_graceUsed = false;
    // ★ G-053 + R2-F-24（2026-12-12）：读字数 >=60 的请求按 2 倍基础超时。
    //   固定 60 字配置区也实测需要长帧窗口；旧 >60 恰好把 60 字漏在基础 500 ms。
    //   51 字信息区仍用基础值，基础值由 DDCJ_MODBUS_TIMEOUT 覆盖，规则确定可解释。
    m_curTimeoutMs = timeoutForRequest(m_cur.fc, m_cur.arg, m_timeoutMs);
    m_to->start(m_curTimeoutMs);
    m_tr->sendPdu(pdu);
}

// 丢掉一帧"跟当前在途请求对不上"的响应，继续等真正的那一帧。
// ★ 与 failReq 的区别是根本性的：丢掉的可能只是一帧迟到的旧响应，
//   当前请求还没回。判失败会把一次正常通信误报成设备故障。
bool ModbusClient::rejectFrame(const QString& why) {
    ++m_statLate;
    // ★ 2026-12-09 / 审计 G-025：断链/重连后"丢弃不匹配响应"会逐条刷屏；
    //   60 秒窗口内最多 1 条，下次输出附节流计数（判定与返回值不变）。
    static qint64 lastWarnAt = 0;
    static int suppressed = 0;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (lastWarnAt != 0 && now - lastWarnAt < 60) {
        ++suppressed;
    } else {
        const int n = suppressed;
        suppressed = 0;
        lastWarnAt = now;
        qWarning().noquote() << (QStringLiteral("[Modbus] 丢弃不匹配响应: %1 (累计 %2 次；RTU 无事务号，只能靠内容比对)")
                                     .arg(why).arg(m_statLate)
                                 + (n > 0 ? QStringLiteral("（过去 60s 另有 %1 条同类已节流）").arg(n)
                                          : QString()));
    }
    return false;
}

void ModbusClient::onPdu(const QByteArray& pdu) {
    if (pdu.isEmpty()) return;
    if (!m_hasCur) {
        // ★ 诊断日志（2026-11-02 加）：切出了一帧，但此刻没有在途请求。
        //   这正是「应答比超时更晚到」的特征 —— 旧代码在这里静默 return，
        //   现场只能看到"发送前丢弃残留 N 字节"，看不出到底是没收到还是收到晚了。
        //   ★ 2026-11-24：这条只在 DDCJ_RTU_TRACE=1 时打。断链/重连后迟到帧是常态，
        //     不设开关时每帧一条 INFO 会把 run.log 冲成噪声，真正的事件反而被埋掉。
        if (rtuTrace())
            qInfo() << "[RTU] 无在途请求，丢弃帧 len=" << pdu.size()
                    << pdu.toHex(' ').left(44);
        ++m_statLate;
        return;
    }

    const quint8 fc = quint8(pdu.at(0));
    const Req r = m_cur;

    // ------------------------------------------------------------
    // 事务校验（2026-10-28 补，RTU 通道的真缺陷）
    // ------------------------------------------------------------
    // TCP 有 MBAP 事务号，迟到的旧响应在 Transport 层就被 tid 挡掉了。
    // RTU 没有事务号 —— 迟到的响应和当前请求的响应在字节层面毫无区别，
    // 唯一能判断的依据是「这帧的内容跟我现在等的这个请求对不对得上」。
    //
    // 反例（原实现真会中招）：主站超时 500 ms、从站 800 ms 才回。
    //   第一笔"读 0x0100 共 48 字"超时判失败，随即发第二笔"读 0x0000 共 60 字"；
    //   第一笔的响应此刻才到 —— 原来只检查 `qty > r.arg`，48 > 60 为假 → 通过，
    //   于是设备信息区的数据被当成配置区送给 applyConfigBlock，
    //   参数页显示一堆错值，用户一点"保存"就把垃圾写回主板。
    // 所以三类响应都必须逐项比对，对不上就丢，不判成功也不判失败。
    //
    // ★ 被拒的帧**不碰** m_to：超时定时器继续走到点，该超时还是超时。
    //   若在这里 stop 掉定时器，一条慢链路能靠不断回错帧把请求吊死在这儿。
    const quint8 baseFc = quint8(fc & 0x7F);
    if (baseFc != r.fc) {
        rejectFrame(QString("功能码不符：收到 0x%1，在途是 0x%2")
                    .arg(int(baseFc), 2, 16, QChar('0'))
                    .arg(int(r.fc), 2, 16, QChar('0')));
        return;
    }

    // 到这里才认这一帧属于当前请求
    auto accept = [this] { m_to->stop(); m_hasCur = false; };

    if (fc & 0x80) {                                     // 异常响应
        accept();
        // ★ G-131（2026-12-10）：异常帧至少要有功能码 + 异常码两字节。
        //   只有功能码的残缺帧以前落成 code=-1，被上层当"超时无应答"计入 m_fail，
        //   连打三次就误判"通信中断"——但帧明明到了，从站是活着的。单独 reason，
        //   不计 m_fail（见 ModbusManager::requestFailed 对 kErrMalformed 的处理）。
        if (pdu.size() < 2) {
            ++m_statMalformed;
            failReq(r, kErrMalformed,
                    QStringLiteral("残缺异常帧（仅收到功能码，缺异常码字节）"));
            pump();
            return;
        }
        const int code = quint8(pdu.at(1));
        m_statExc++;
        // ★ G-007（2026-12-09）：0x04/0x06 单独计数并打专项日志。
        //   语义未定（Q1~Q11 待主板方回复）：0x06 可能是"忙，稍后再试"，
        //   0x04 可能是设备故障——但帧到了、也回来了，都不能据此判定链路坏。
        //   本次只做区分与留痕，不自动重试（语义未定前重试会把"真的拒写"
        //   变成连环重发，在合闸/挂牌这类安全操作上更危险）。
        if (code == 0x06) {
            ++m_statExcBusy;
            qWarning() << "[Modbus] 从站忙（0x06）语义未定：主板可能暂时拒写，"
                          "Q1~Q11 待确认；本次按失败处理、不计断连 addr=0x"
                       << QString::number(r.addr, 16).rightJustified(4, '0')
                       << "fc=0x" << QString::number(r.fc, 16);
        } else if (code == 0x04) {
            ++m_statExcFault;
            qWarning() << "[Modbus] 设备故障（0x04）语义未定：不能据此判定链路坏；"
                          "本次按失败处理、不计断连 addr=0x"
                       << QString::number(r.addr, 16).rightJustified(4, '0')
                       << "fc=0x" << QString::number(r.fc, 16);
        }
        failReq(r, code, QString("从站异常 0x%1")
                .arg(code, 2, 16, QChar('0')));
        pump();
        return;
    }

    if (r.fc == 0x03) {
        if (pdu.size() < 2) { accept(); failReq(r, -1, "响应过短"); pump(); return; }
        const int bytes = quint8(pdu.at(1));
        // ★ 必须**精确**等于 qty*2。读响应的字节数是协议写死的，
        //   不存在"善意地少回几个字"——少了就是别的请求的响应。
        if (bytes != r.arg * 2 || pdu.size() < 2 + bytes) {
            rejectFrame(QString("字节数不符：收到 %1，在途请求 %2 字（应为 %3 字节）")
                        .arg(bytes).arg(r.arg).arg(r.arg * 2));
            return;
        }
        accept();
        const int qty = bytes / 2;
        QVector<quint16> vals;
        vals.reserve(qty);
        for (int i = 0; i < qty; ++i) {
            const int o = 2 + i * 2;
            vals.append(quint16((quint8(pdu.at(o)) << 8) | quint8(pdu.at(o + 1))));
        }
        m_statOk++;
        emit holdingRead(r.addr, vals);
    } else if (r.fc == 0x06) {
        if (pdu.size() < 5) { accept(); failReq(r, -1, "写响应过短"); pump(); return; }
        const quint16 a = quint16((quint8(pdu.at(1)) << 8) | quint8(pdu.at(2)));
        const quint16 v = quint16((quint8(pdu.at(3)) << 8) | quint8(pdu.at(4)));
        if (a != r.addr) {
            rejectFrame(QString("写回显地址不符：收到 0x%1，在途写 0x%2")
                        .arg(a, 4, 16, QChar('0')).arg(r.addr, 4, 16, QChar('0')));
            return;
        }
        accept();
        // 地址对、值不同 = 主板把超范围的值夹到边界后接受了（Q2 里最危险的一种）。
        // 这种情况**不能丢帧**（它确实是这一笔的响应），但必须让人看见 ——
        // 否则屏上显示 500、主板实际存 200，属于隐性错误，排查时极难发现。
        if (v != r.arg)
            qWarning() << "[Modbus] 主板改写了写入值 addr=0x" << QString::number(a, 16)
                       << " 请求" << r.arg << "→ 实际" << v << "(疑似夹边界，须与主板方确认)";
        m_statOk++;
        emit writeOk(a, v, false);       // 传**实际生效值**，不是我们请求的值
    } else if (r.fc == 0x05) {
        if (pdu.size() < 5) { accept(); failReq(r, -1, "线圈响应过短"); pump(); return; }
        const quint16 c = quint16((quint8(pdu.at(1)) << 8) | quint8(pdu.at(2)));
        const quint16 v = quint16((quint8(pdu.at(3)) << 8) | quint8(pdu.at(4)));
        if (c != r.addr) {
            rejectFrame(QString("线圈回显不符：收到 %1，在途是 %2").arg(c).arg(r.addr));
            return;
        }
        accept();
        // ★ 2026-12-09 / 审计 G-055：0x05 线圈回显值也要与请求值比对（与 0x06 对称）。
        //   请求 ON(0xFF00)/OFF(0x0000) 而主板回显不同时告警；帧仍算成功，
        //   writeOk 判定不变（禁止合闸/挂牌这类安全操作全是 0x05，差异必须第一现场可见）。
        if (v != r.arg)
            qWarning() << "[Modbus] 线圈回显与请求不符 addr=0x" << QString::number(c, 16)
                       << " 请求" << QString::number(r.arg, 16)
                       << "→ 回显" << QString::number(v, 16) << "(安全类线圈操作，须与主板方确认)";
        m_statOk++;
        emit writeOk(c, v, true);
    } else {
        accept();
    }
    pump();
}

void ModbusClient::onTimeout() {
    if (!m_hasCur) return;

    // ★ 2026-12-09 G-002：事件循环被长任务压住后，恢复瞬间 QTimer 超时事件可能先于
    //   串口/套接字可读事件被派发。此时数据其实已在接收缓冲里，直接判超时会得出
    //   "明明收到完整应答帧、主站却判通信中断"的错误结论（2026-11-02 实际发生）。
    //   给接收侧一次 50ms 的补偿让路；每笔请求只让一次，避免靠残留字节把请求吊死。
    if (!m_graceUsed && m_tr && m_tr->hasPendingInput()) {
        m_graceUsed = true;
        m_to->start(50);
        return;
    }
    m_graceUsed = false;

    const Req r = m_cur;
    m_hasCur = false;
    m_statTimeout++;
    failReq(r, -1, QString("超时 %1 ms").arg(m_curTimeoutMs));
    pump();
}

// ============================================================ RTU 复用件
namespace {
// ★ G-196（2026-12-10）：CRC 改 256 项查表（比逐位循环快约 8 倍），
//   噪声帧触发切帧兜底时 RK3568 主线程不再出现数十 ms 尖峰。
//   结果与逐位实现逐位一致（tests 的 crc16 用例锁死已知值）。
quint16 crc16Update(quint16 crc, quint8 b) {
    crc ^= b;
    for (int i = 0; i < 8; ++i)
        crc = (crc & 0x0001) ? quint16((crc >> 1) ^ 0xA001) : quint16(crc >> 1);
    return crc;
}

struct ModbusCrcTable {
    quint16 t[256];
    ModbusCrcTable() {
        for (int i = 0; i < 256; ++i) {
            quint16 c = quint16(i);
            for (int b = 0; b < 8; ++b)
                c = (c & 0x0001) ? quint16((c >> 1) ^ 0xA001) : quint16(c >> 1);
            t[i] = c;
        }
    }
};
}  // namespace

// 标准 Modbus CRC16：多项式 0xA001，初值 0xFFFF，结果低字节在前
quint16 modbusCrc16(const QByteArray& data) {
    static const ModbusCrcTable tab;   // 函数内静态：C++11 保证初始化线程安全
    quint16 crc = 0xFFFF;
    for (int i = 0; i < data.size(); ++i)
        crc = quint16((crc >> 8) ^ tab.t[(crc ^ quint8(data.at(i))) & 0xFF]);
    return crc;
}

// ------------------------------------------------------------ RTU 切帧（纯函数）
// 为什么从 onFrameGap 里抽出来：这段是整个协议层最容易"静默出错"的地方
// （粘帧 / 半帧 / 坏 CRC / 错从站号），但原先焊在串口回调里，只能上真机碰运气验。
// 抽成纯函数后，tests/ 可以用固定字节流把四种情况全锁住。
//
// 切法（与旧实现逐行等价）：
//   ① 先按功能码猜长度：0x03 用字节计数、0x05/0x06 固定 8、异常帧固定 5；
//   ② 猜不中就把 4~256 的所有长度都试一遍，谁 CRC 对得上谁就是这一帧；
//   ③ 一条都对不上 → 记一次 badCrc，**丢弃其后全部字节**（不从噪声里猜）。
RtuSplitResult rtuSplitFrames(const QByteArray& buf, quint8 unit)
{
    RtuSplitResult out;
    int pos = 0;
    while (pos + 4 <= buf.size()) {
        const quint8 fc = quint8(buf.at(pos + 1));
        int expect = -1;
        if (fc & 0x80)          expect = 5;                 // addr fc exc crc2
        else if (fc == 0x03)    expect = 3 + int(quint8(buf.at(pos + 2))) + 2;
        else if (fc == 0x06 || fc == 0x05) expect = 8;

        int frameLen = -1;
        if (expect > 0 && pos + expect <= buf.size()) {
            const quint16 want = modbusCrc16(buf.mid(pos, expect - 2));
            const quint16 got  = quint16(quint8(buf.at(pos + expect - 2))
                                       | (quint8(buf.at(pos + expect - 1)) << 8));
            if (want == got) frameLen = expect;
        }
        if (frameLen < 0) {                                 // 长度不对就全长度试一遍兜底
            // ★ G-196：增量式兜底。逐长度 L 只把"新进入 CRC 范围的一个字节"
            //   查表叠加，总代价 O(n)，不再每个长度都重算一遍 mid()（原 O(n²)）。
            quint16 crc = crc16Update(0xFFFF, quint8(buf.at(pos)));   // L=4 前的首字节
            const int maxL = qMin(buf.size() - pos, 256);
            for (int L = 4; L <= maxL; ++L) {
                crc = crc16Update(crc, quint8(buf.at(pos + L - 3)));
                const quint16 got = quint16(quint8(buf.at(pos + L - 2))
                                          | (quint8(buf.at(pos + L - 1)) << 8));
                if (crc == got) { frameLen = L; break; }
            }
        }
        if (frameLen < 0) {
            ++out.badCrc;
            // ★ G-132：坏帧之后全部字节都会被丢弃，这里把丢弃量记出来（策略不变）。
            out.droppedBytes += buf.size() - pos;
            out.warnings << QStringLiteral("[Modbus] RTU 帧 CRC 不匹配，丢弃 %1")
                                .arg(QString::fromLatin1(buf.mid(pos).toHex(' ')));
            break;
        }
        RtuFrame f;
        f.len  = frameLen;
        f.addr = quint8(buf.at(pos));
        f.pdu  = buf.mid(pos + 1, frameLen - 3);
        pos += frameLen;
        f.rest = buf.size() - pos;
        if (unit != 0 && f.addr != unit) {
            out.warnings << QStringLiteral("[Modbus] RTU 从站地址不符，丢弃 addr=%1（期望 %2）")
                                .arg(f.addr).arg(unit);
            continue;
        }
        out.frames.append(f);
    }
    return out;
}

// ------------------------------------------------------------
// 【RTU 实测口径（2026-10-28，WSL 虚拟串口端到端已通）】
//   切真机：环境变量 DDCJ_MODBUS=rtu:/dev/ttyS1@115200（见 backend.cpp 的 ModbusManager）
//   本机自测（无 485 硬件）：用 04_部署/rtu_virtual_link.py 起一对 pty，
//     从站接 master 端、Qt 接 slave 端，跑 verify_rtu_loop.py。
//   ★ 三条硬约束：
//     ① CRC **低字节在前**（与 CRC16 常规的"高前"相反，最容易写反）；
//     ② 帧边界只能靠 3.5 字符静默，TCP 的"按 length 拆包"在 RTU 不存在；
//     ③ 半双工 DE 必须走内核 TIOCSRS485（驱动在 TC 中断里翻），
//        用户态 gpio_set 必须等 tcdrain() 到 TC，否则末字节被截断 → 从站 CRC 错不回包。
//        更正（2026-12-09，G-116）：本板内核模式未启用，DE 方向由硬件 TX 自动换向电路独占，用户态仅 tcdrain 到 TC。
// ------------------------------------------------------------
