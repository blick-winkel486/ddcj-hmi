# Qt Modbus 主站代码逐行解析（业务调度 · 主站协议 · TCP/RTU 双传输）

**一句话概括：**&#x8FD9;套代码按三层组织，从上到下依次是「业务调度」→「协议主站」→「传输收发」。**ModbusManager 决定读什么、什么时候读、数据给谁**；**ModbusClient 负责一问一答、超时与异常怎么判**；**Transport（TCP / RTU）负责字节怎么组帧送出去、怎么拆回来**。越往下越贴近硬件，所以把 TCP 换成 485 只需要换最底层，上面两层一行代码都不用改。

**支持功能码：**&#x30;x03 读保持寄存器、0x06 写单寄存器、0x05 写单线圈；不启用 0x0F / 0x10 批量写；单帧读上限 125 个寄存器。

# 整体架构与协议约束

## 目录

- [分层架构](#toc-1)
- [协议硬约束（来自源码文件头注释）](#toc-2)
- [为什么 RTU 不用 QtSerialPort](#toc-3)
- [ModbusTransport：传输层抽象基类](#toc-4)
- [ModbusTcpTransport：TCP（MBAP）传输层](#toc-5)
- [ModbusRtuTransport：RTU（CRC16 + termios）传输层](#toc-6)
- [ModbusClient：主站业务类](#toc-7)
- [RTU 复用件：结构体与纯函数声明](#toc-8)
- [构造函数：绑定 Socket 信号槽](#toc-9)
- [open：异步发起连接](#toc-10)
- [sendPdu：组装 MBAP 头并发送](#toc-11)
- [onReadyRead：按 MBAP length 拆包（解决 TCP 粘包）](#toc-12)
- [辅助函数：波特率映射与调试追踪开关](#toc-13)
- [open：打开串口并配置 termios](#toc-14)
- [内核 RS485：DE 自动转向 ioctl](#toc-15)
- [close 与 failAndClose](#toc-16)
- [sendPdu：RTU 组帧与非阻塞发送](#toc-17)
- [onReadable：串口可读回调](#toc-18)
- [onFrameGap：静默超时后切帧并上报](#toc-19)
- [构造与 bindTransport：绑定可插拔传输层](#toc-20)
- [端点切换与链路开关](#toc-21)
- [对外 API 与请求入队](#toc-22)
- [pump：主站调度状态机（核心）](#toc-23)
- [failReq 与 failInFlight：统一失败出口](#toc-24)
- [onPdu：应答解析与迟到帧过滤（RTU 最复杂部分）](#toc-25)
- [onTimeout：请求超时](#toc-26)
- [stats：诊断快照](#toc-27)
- [职责边界：这一层只做四件事](#toc-28)
- [头文件逐段解析](#toc-29)
- [endpointText 与 diagnose：给现场看的两只眼睛](#toc-30)
- [信号：按分区拆包下发，而不是丢一坨原始数据](#toc-31)
- [四个定时器：把独占的总线时间切开](#toc-32)
- [记录区分片与熔断：161 / 141 字怎么读](#toc-33)
- [写回执：ok=false 为什么必须带原因](#toc-34)
- [通道配置与状态成员](#toc-35)
- [三个类的一次完整读：调用链](#toc-36)
- [这一层的设计收益](#toc-37)
- [这一层引入的新风险](#toc-38)
- [modbusCrc16：标准 Modbus CRC16](#toc-39)
- [rtuSplitFrames：字节流切帧纯函数](#toc-40)
- [TCP 链路](#toc-41)
- [RTU 链路](#toc-42)

---

<a id="toc-1"></a>
## 分层架构

代码按「上层只依赖抽象接口」的方式分层，TCP 与 RTU 可以无缝切换，上层业务代码零改动：

换成日常说法更容易理解这三层各自的活：**ModbusManager 是调度员**，拿着时间表决定这一秒读信息区、两秒读配置区、十秒读记录区，读完把数据按分区打包交给界面；**ModbusClient 是对讲机操作员**，一次只在总线上喊一句话，盯着有没有回话，超时就记一笔失败，喊之前先看上一句有没有答完；**Transport 是话筒和线路**，只管把话按 TCP 或 485 的规矩打包送出去、把回来的字节拆成协议块。三个类不是三份重复实现，而是三个不同职责。

| 层级          | 类 / 函数                       | 职责                                                                                                           |
| ----------- | ---------------------------- | ------------------------------------------------------------------------------------------------------------ |
| **业务调度层**   | ModbusManager                | 决定读哪些地址块、多久读一次；把超过 125 字的记录区拆成两帧再拼回整块；管理链路保活重连；把数据按分区（信息 / 配置 / 记录 / 写回执）分包发给界面；统计掉线次数与在线时长。                 |
| **主站协议层**   | ModbusClient                 | 请求队列、单请求串行化、超时管理、异常码解析、迟到帧过滤、向上层发射成功 / 失败信号；只管一问一答，不关心为什么读这块地址。                                              |
| **传输层抽象**   | ModbusTransport              | 定义 open / close / isOpen / sendPdu 四个接口与 pduReceived / linkOpened / linkClosed / linkFailed 四个信号；上层只与该抽象类交互。 |
| **TCP 传输层** | ModbusTcpTransport           | 基于 QTcpSocket，封装 MBAP 头（事务号 / 协议号 / 长度 / 单元 ID），按 length 字段拆包，靠事务号过滤迟到帧。                                     |
| **RTU 传输层** | ModbusRtuTransport           | 基于 POSIX termios 直接打开串口，计算 CRC16，用总线静默 5ms 判定帧边界，支持内核 TIOCSRS485 的 DE 自动转向；不依赖 QtSerialPort。                 |
| **RTU 复用件** | modbusCrc16 / rtuSplitFrames | 纯函数：CRC 计算与字节流切帧，不触碰 IO，可独立单元测试。                                                                             |

<a id="toc-2"></a>
## 协议硬约束（来自源码文件头注释）

- 只用 0x03 读、0x06 写单寄存器、0x05 写单线圈；0x10、0x0F 批量写不启用。
- 单帧读 ≤ 125 字（Modbus 标准，真机实测同样支持到 125）。
- 异常码：0x02 非法地址、0x03 非法值；实测写只读区回的是 0x02，不是 0x03。
- CRC 错误时从站不应答，本层按超时处理。
- 测寄存器时必须独占串口；两个主站同时读写同一个 tty 会读到对方请求的应答，表现为「数量对不上」。源码注释记录了一次误判：因与另一个 HMI 并发读写同一 tty，曾误判「主板单帧只给 51 个」，独占重测后 60 / 125 全部正常返回。

<a id="toc-3"></a>
## 为什么 RTU 不用 QtSerialPort

1. 本机 WSL 与板子上都不能保证安装了 libqt5serialport，少一个部署依赖。
2. 半双工 DE 转向需要内核 ioctl(TIOCSRS485)，QtSerialPort 没有对外暴露该接口；自己 open() 才能同时管住「自动翻向」与「3.5 字符切帧」两件事。
3. RTU 没有帧长度字段，只能靠总线静默 3.5 字符时间判帧尾；115200 下 3.5 字符仅约 0.3ms，用户态 QTimer 分辨率不够，代码保守取 5ms（一帧 8 字节约 0.7ms，帧内不会出现 5ms 空隙，宁可多等 4ms 也不切错帧）。

# 头文件类设计逐行解析

<a id="toc-4"></a>
## ModbusTransport：传输层抽象基类

```cpp
class ModbusTransport : public QObject {
    Q_OBJECT
public:
    explicit ModbusTransport(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~ModbusTransport() = default;

    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual void sendPdu(const QByteArray& pdu) = 0;   // 只交 PDU，帧头由各传输层自己加

signals:
    void pduReceived(const QByteArray& pdu);
    void linkOpened();          // 物理链路已建立（TCP: 三次握手完成）
    void linkClosed();          // 对端关闭/主动 abort
    void linkFailed(const QString& why);
};
```

**设计关键点：**&#x73;endPdu 的入参是纯 PDU（协议数据单元，不含帧头帧尾）。例如请求 PDU 为 `03 0000 0010`，TCP 传输层负责追加 MBAP 头，RTU 传输层负责追加从站地址与 CRC；收到报文后，传输层剥除帧头，只把 PDU 通过 `pduReceived` 信号向上抛。上层 ModbusClient 看不到任何帧头格式差异。

| 接口 / 信号                                | 含义                                                    |
| -------------------------------------- | ----------------------------------------------------- |
| `open()`                               | 打开链路。TCP 为异步发起连接，返回 true 不代表已连通，真正就绪要等 linkOpened 信号。 |
| `close()` / `isOpen()`                 | 关闭链路 / 查询链路是否处于已连接状态。                                 |
| `sendPdu(pdu)`                         | 发送纯 PDU；组帧（MBAP 头或地址 + CRC）由具体传输层完成。                  |
| `pduReceived(pdu)`                     | 上报剥离帧头后的 PDU，交给主站业务层解析。                               |
| `linkOpened / linkClosed / linkFailed` | 链路就绪、链路被对端关闭、链路出错（附带原因字符串）。                           |

<a id="toc-5"></a>
## ModbusTcpTransport：TCP（MBAP）传输层

```cpp
private:
    QTcpSocket* m_sock = nullptr;
    QString m_host;
    quint16 m_port = 5020;
    quint8  m_unit = 1;
    quint16 m_tid  = 0;        // MBAP 事务 ID，每发一帧自增
    QByteArray m_rx;           // TCP 粘帧接收缓冲区
```

**MBAP 头格式（7 字节）：**

| TID（2B）       | PID（2B）    | LEN（2B）              | UNIT（1B） | PDU      |
| ------------- | ---------- | -------------------- | -------- | -------- |
| 事务 ID，匹配请求与应答 | 协议 ID，固定 0 | 后续字节总长度（单元 ID + PDU） | 单元 ID    | 功能码 + 数据 |

`m_tid` 是 TCP 通道独有的迟到帧兜底：每发一帧自增，应答回来时比对事务号，对不上的旧帧在传输层直接丢弃。

<a id="toc-6"></a>
## ModbusRtuTransport：RTU（CRC16 + termios）传输层

```cpp
private:
    void failAndClose(const QString& why);

    int  m_fd = -1;                      // Linux 串口文件描述符
    QSocketNotifier* m_notify = nullptr; // 把 fd 可读事件接入 Qt 事件循环
    QTimer* m_gap = nullptr;            // 帧间隔定时器：收到字节重置，超时代表总线静默
    QByteArray m_rx;                    // 串口接收缓冲区
    QString m_dev;
    int     m_baud = 115200;
    quint8  m_unit = 1;
    bool    m_useRs485  = true;
    bool    m_rs485Active = false;      // 内核 485 ioctl 是否真正生效
    int     m_gapMs = 5;                // 保守 5ms 代替硬件 3.5 字符时间
    int     m_statBadCrc = 0;           // CRC 校验失败统计
```

头文件还暴露了三个只读诊断接口：`device()` 返回串口路径，`baud()` 返回波特率，`rs485Active()` 返回内核 RS485 是否生效。pty 虚拟串口或普通 232 口上 ioctl 会失败，此时退化为 false（不是错误，说明 DE 要靠硬件自动翻向或其他手段），联调时需要能看到这个区别。

**RTU 与 TCP 的本质差别不在协议，而在帧边界怎么切：**&#x54;CP 靠 MBAP 的 length 字段，一个字节不多不少；RTU 没有长度字段，只能靠总线静默 3.5 字符判帧尾——这是 RTU 实现中唯一真正难的地方。

<a id="toc-7"></a>
## ModbusClient：主站业务类

```cpp
private:
    struct Req { quint8 fc; quint16 addr; quint16 arg; };

    void enqueue(const Req& r);
    void pump();
    void bindTransport(ModbusTransport* t);
    void failReq(const Req& r, int exceptionCode, const QString& why);
    void failInFlight(const QString& why);
    void onPdu(const QByteArray& pdu);
    void onTimeout();

    ModbusTransport*    m_tr  = nullptr;
    ModbusTcpTransport* m_tcp = nullptr;
    ModbusRtuTransport* m_rtu = nullptr;
    QString m_trName = QStringLiteral("TCP");
    QQueue<Req> m_queue;
    Req  m_cur{0, 0, 0};
    bool m_hasCur  = false;
    bool m_linkUp  = false;
    int  m_timeoutMs = 500;
    int  m_statOk = 0, m_statTimeout = 0, m_statExc = 0, m_statLate = 0;
    bool rejectFrame(const QString& why);
    QTimer* m_to = nullptr;
```

**主站模型：**&#x4D;odbus 是半双工串行总线，同一时刻总线上只能有一帧未完成请求，不能流水线并发发送。因此代码设计为：`m_queue` 保存待发送请求，`m_cur` 表示当前在途请求，`m_hasCur` 标记是否已有请求在等待应答。

| 对外信号                                        | 触发条件与参数含义                                                        |
| ------------------------------------------- | ---------------------------------------------------------------- |
| `holdingRead(addr, values)`                 | 0x03 读成功，携带起始地址与寄存器值数组。                                          |
| `writeOk(addr, val, isCoil)`                | 写成功。val 是从站**实际回显**的值，不是主站请求的值；正常应相等，若主板把超范围值夹到边界后回显，这里传的是夹紧后的值。 |
| `writeFailed(addr, val, isCoil, code, why)` | 写请求失败（超时 / 异常码 / 链路未连接 / 队列溢出），与读失败分开，界面要给用户明确回执。                |
| `requestFailed(addr, code, why)`            | 读失败。exceptionCode：-1 表示超时 / 无响应（含 CRC 错被从站丢弃），≥0 为从站异常码。         |
| `linkChanged(bool up)`                      | 链路状态变化。                                                          |

对外 API 三个：`readHolding(addr, qty)`、`writeRegister(addr, val)`、`writeCoil(coil, on)`；另有 `setEndpoint()`（TCP 端点）、`setRtuEndpoint()`（RTU 端点）、`setTimeoutMs()`、`connectLink()`、`disconnectLink()`、`busy()`、`lateFrameCount()`、`stats()`。`MAX_READ_QTY = 125` 为单帧读上限常量。

<a id="toc-8"></a>
## RTU 复用件：结构体与纯函数声明

```cpp
struct RtuFrame {
    int        len  = 0;      // 整帧字节数（含地址 + CRC2）
    quint8     addr = 0;
    QByteArray pdu;           // 去掉地址与 CRC 后的 PDU
    int        rest = 0;      // 本帧之后还剩多少字节（诊断用）
};
struct RtuSplitResult {
    QVector<RtuFrame> frames;
    int         badCrc = 0;   // 无法切出帧的次数
    QStringList warnings;     // 每条一句，调用方原样打日志
};
quint16 modbusCrc16(const QByteArray& data);
RtuSplitResult rtuSplitFrames(const QByteArray& buf, quint8 unit);
```

切帧函数输入一段「总线静默 3.5 字符」攒下来的字节流，unit=0 表示不校验从站地址；输出切出的帧、无法切帧次数与人话诊断。口径与旧实现完全一致，包括「坏帧即丢弃其后全部字节」这条保守策略：宁可不认，也不从噪声里猜出一帧假数据。

# TCP 传输层实现解析

<a id="toc-9"></a>
## 构造函数：绑定 Socket 信号槽

```cpp
ModbusTcpTransport::ModbusTcpTransport(QObject* parent) : ModbusTransport(parent) {
    m_sock = new QTcpSocket(this);
    connect(m_sock, &QTcpSocket::connected,    this, &ModbusTcpTransport::onConnected);
    connect(m_sock, &QTcpSocket::disconnected, this, &ModbusTcpTransport::onDisconnected);
    connect(m_sock, &QTcpSocket::readyRead,    this, &ModbusTcpTransport::onReadyRead);
    connect(m_sock, &QTcpSocket::errorOccurred, this, &ModbusTcpTransport::onSocketError);
}
```

四个信号分别对应：连接建立、连接断开、可读、出错。TCP 全过程异步，状态流转全部靠信号回调。

<a id="toc-10"></a>
## open：异步发起连接

```cpp
bool ModbusTcpTransport::open() {
    if (m_host.isEmpty()) { emit linkFailed("未配置从站地址"); return false; }
    if (m_sock->state() == QAbstractSocket::ConnectedState) return true;
    if (m_sock->state() != QAbstractSocket::UnconnectedState) m_sock->abort();
    m_rx.clear();
    m_sock->connectToHost(m_host, m_port);      // 异步，结果看信号
    return true;
}
```

注意：`open()` 仅仅发起连接，返回 true 不代表连接成功；链路真正就绪是后续收到 connected 信号、再由 `onConnected()` 发射 `linkOpened()`。若 Socket 处于非未连接状态，先 abort 掉旧连接再重连。

<a id="toc-11"></a>
## sendPdu：组装 MBAP 头并发送

```cpp
void ModbusTcpTransport::sendPdu(const QByteArray& pdu) {
    if (!isOpen()) { emit linkFailed("链路未连接"); return; }
    ++m_tid;
    QByteArray mbap;
    mbap.reserve(7 + pdu.size());
    mbap.append(char((m_tid >> 8) & 0xFF));
    mbap.append(char(m_tid & 0xFF));
    mbap.append(char(0));                       // protocol id = 0
    mbap.append(char(0));
    const quint16 len = quint16(pdu.size() + 1); // unit(1) + pdu 长度
    mbap.append(char((len >> 8) & 0xFF));
    mbap.append(char(len & 0xFF));
    mbap.append(char(m_unit));
    m_sock->write(mbap + pdu);
    m_sock->flush();
}
```

流程：先校验链路 → 事务号自增 → 按大端序拼装 TID、PID=0、长度、单元 ID → 追加 PDU 整体写入 Socket 并 flush。长度字段等于 PDU 长度加 1（单元 ID 占 1 字节）。

<a id="toc-12"></a>
## onReadyRead：按 MBAP length 拆包（解决 TCP 粘包）

```cpp
void ModbusTcpTransport::onReadyRead() {
    m_rx += m_sock->readAll();
    // 按 MBAP 的 length 字段拆包，一次可能到多帧
    while (m_rx.size() >= 7) {
        const quint16 tid = quint16((quint8(m_rx.at(0)) << 8) | quint8(m_rx.at(1)));
        const quint16 len = quint16((quint8(m_rx.at(4)) << 8) | quint8(m_rx.at(5)));
        if (len < 2 || len > 260) { m_rx.clear(); emit linkFailed("MBAP 长度非法"); return; }
        const int total = 6 + len;              // 6 字节头 + len 字节(unit+pdu)
        if (m_rx.size() < total) break;         // 半帧，等下次数据到来
        const QByteArray pdu = m_rx.mid(7, len - 1); // 跳过单元 ID，取出纯 PDU
        m_rx.remove(0, total);
        if (tid != m_tid) {                     // 事务号不匹配：迟到应答，直接丢弃
            qWarning() << "[Modbus] 事务号不匹配，丢弃帧 tid=" << tid << "期望" << m_tid;
            continue;
        }
        emit pduReceived(pdu);
    }
}
```

拆包要点：

1. 所有读到的字节先追加到 `m_rx`，再循环判断缓冲区是否够一帧。
2. MBAP 头固定 7 字节；前 6 字节读出 TID 与 len，第 7 字节是单元 ID。整帧总长 = 6 + len。
3. len 非法（小于 2 或大于 260）直接清空缓冲并上报链路失败。
4. 缓冲区不足一帧（半帧）就 break，等待下次 readyRead。
5. 取 PDU：从第 7 字节开始、长度 len-1（去掉单元 ID）；处理完从缓冲区移除整帧。
6. 事务号与当前 `m_tid` 不符则丢弃继续循环；匹配才上报 `pduReceived`。

错误回调 `onSocketError()` 中，RemoteHostClosedError 交给 onDisconnected 处理，其余错误直接发射 linkFailed。

# RTU 传输层实现解析

<a id="toc-13"></a>
## 辅助函数：波特率映射与调试追踪开关

```cpp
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
```

另有两个文件级辅助：`rtuTrace()` 读取环境变量 `DDCJ_RTU_TRACE` 是否存在，控制逐帧收发追踪日志（默认关闭，避免每 500ms 轮询刷出大量日志；现场排查「通信时好时坏」时开启，配合发送 / 接收 / 切帧 / 无在途四条日志还原时序）；`T()` 返回 `ss.zzz` 格式的毫秒时间戳。


<a id="toc-14"></a>
## open：打开串口并配置 termios

构造函数只做一件事：创建单段定时器 `m_gap`，把 timeout 信号挂到 `onFrameGap()`。真正的初始化在 open()。

```cpp
const QByteArray dev = m_dev.toLocal8Bit();
// O_NONBLOCK：读靠 QSocketNotifier，不在 read 里阻塞事件循环
m_fd = ::open(dev.constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);

struct termios tio;
::tcgetattr(m_fd, &tio);
::cfmakeraw(&tio);                        // 关掉回显/换行转换/信号字符 —— RTU 是二进制
tio.c_cflag |= (CLOCAL | CREAD);         // 忽略调制解调器控制线，允许接收
tio.c_cflag &= ~(PARENB | CSTOPB | CSIZE | CRTSCTS);  // 8N1、无硬件流控
tio.c_cflag |= CS8;
tio.c_iflag &= ~(IXON | IXOFF | IXANY);  // 关闭软件流控
tio.c_cc[VMIN]  = 0;                      // 非阻塞读：有多少拿多少
tio.c_cc[VTIME] = 0;
::cfsetispeed(&tio, sp);
::cfsetospeed(&tio, sp);
::tcsetattr(m_fd, TCSANOW, &tio);
::tcflush(m_fd, TCIOFLUSH);               // 丢掉打开前残留在缓冲里的半帧
```

逐行要点：

- **打开标志：**`O_RDWR` 读写；`O_NOCTTY` 不把串口当作控制终端；`O_NONBLOCK` 非阻塞，避免 read 卡住 Qt 主线程；`O_CLOEXEC` exec 时自动关闭 fd。
- `cfmakeraw()` 设为原始二进制模式，关闭回显、换行转换与信号字符——Modbus-RTU 是二进制报文，必须用原始模式，否则换行 / 回显会破坏报文。

|   |   |
| - | - |

- `CLOCAL | CREAD`：忽略调制解调器控制线并允许接收；清掉校验位、停止位、流控位后置 CS8，即 8 数据位、无校验、1 停止位（8N1）、无硬件流控。
- 清掉 IXON/IXOFF/IXANY 关闭软件流控；VMIN=0、VTIME=0 配合非阻塞读，read 立即返回，有多少读多少。
- 输入 / 输出波特率都设为 sp；`tcflush(TCIOFLUSH)` 清空内核收发缓冲，丢弃打开前残留的脏字节。
- 波特率不支持、串口打不开、属性读取或设置失败时，分别通过 linkFailed 上报并关闭；非 Linux 平台直接报错返回。

<a id="toc-15"></a>
## 内核 RS485：DE 自动转向 ioctl

```cpp
m_rs485Active = false;
#ifdef TIOCSRS485
    if (m_useRs485) {
        struct serial_rs485 rs;
        memset(&rs, 0, sizeof(rs));
        if (::ioctl(m_fd, TIOCSRS485, &rs) == 0 && (rs.flags & SER_RS485_ENABLED)) {
            rs.flags |= SER_RS485_ENABLED;            // 发送时 RTS 拉高
            rs.flags |= SER_RS485_RTS_ON_SEND;
            rs.flags &= ~SER_RS485_RTS_AFTER_SEND;   // 收完回低（半双工）
            rs.delay_rts_before_send = 0;
            rs.delay_rts_after_send  = 0;
            if (::ioctl(m_fd, TIOCSRS485, &rs) == 0)
                m_rs485Active = true;
        }
    }
#endif
```

半双工 DE 转向交给内核在「发送完成」中断里翻转 RTS，比用户态 gpio_set() 可靠。先读取现有 RS485 配置确认设备支持，再置位：发送时 RTS 拉高（DE 有效），发送结束自动拉低；收发延迟均为 0。ioctl 成功才把 `m_rs485Active` 置 true。pty 与普通 232 口不支持该 ioctl，退化为 false，不属于错误。

配置完成后：清空缓冲 → 创建 `QSocketNotifier` 监听 fd 可读并挂到 onReadable → 打印 RTU 已打开日志（含内核 RS485 是否生效）→ 发射 linkOpened。

<a id="toc-16"></a>
## close 与 failAndClose

`close()`：停止 gap 定时器、清空缓冲、禁用并 deleteLater 注销 Notifier、关闭 fd 并复位 `m_rs485Active`。`failAndClose(why)` 先 close() 再发射 linkFailed，用于读出错等需要让上层感知的场景（例如 USB 串口被拔掉常见 EIO，不主动上报界面会一直显示「通信中断」却查不到原因）。

<a id="toc-17"></a>
## sendPdu：RTU 组帧与非阻塞发送

```cpp
// 发新请求前先丢掉接收缓冲里的残留
m_gap->stop();
if (!m_rx.isEmpty()) {
    qWarning() << "[Modbus] RTU 发送前丢弃残留" << m_rx.size() << "字节"
               << m_rx.toHex(' ');
    m_rx.clear();
}

QByteArray f;
f.reserve(pdu.size() + 3);
f.append(char(m_unit));                   // 从站地址
f += pdu;
const quint16 c = modbusCrc16(f);
f.append(char(c & 0xFF));                  // ★ RTU 的 CRC 是低字节在前
f.append(char((c >> 8) & 0xFF));

int off = 0;
while (off < f.size()) {                  // 非阻塞 fd：写不完整要把剩下的补上
    const ssize_t n = ::write(m_fd, f.constData() + off, size_t(f.size() - off));
    if (n > 0) { off += int(n); continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        ::usleep(200);                    // 8 字节帧不会把发送缓冲打满，短暂退让即可
        continue;
    }
    emit linkFailed(QString("串口写失败：%1").arg(QString::fromLocal8Bit(::strerror(errno))));
    return;
}
if (!m_rs485Active)
    ::tcdrain(m_fd);                      // 无内核 RS485 时至少等字节出清再返回
```

三个必须记住的坑：

1. **发送前清空接收缓冲：**&#x534A;双工主从结构下，发送期间线上不可能有「这一笔」的响应；缓冲里残留的只能是上一笔迟到响应或半截残帧。不清掉，残留会被 onFrameGap 切成帧、当成新请求的响应交上去——而 RTU 没有事务号，事后再也分不出真假。onPdu() 里的内容校验是第二道闸。
2. **CRC 低字节在前：**&#x52;TU 规定 CRC 低字节放报文末尾、高字节在后，与常规 CRC16 的「高前」相反，最容易写反。
3. **无内核 485 时必须 tcdrain()：**&#x77;rite() 返回只代表数据拷贝进内核缓冲，尚未全部移位到物理线上；用户态翻 DE 必须等 `tcdrain()` 把字节排空，否则末字节被截断，从站 CRC 错不回包。有内核 RS485 时由驱动在发送完成中断翻向，不需要这一步。

非阻塞 write 用循环补齐：返回正数就累加偏移继续写；EAGAIN / EWOULDBLOCK 时退让 200 微秒重试；其余错误上报 linkFailed。

<a id="toc-18"></a>
## onReadable：串口可读回调

```cpp
char buf[512];
forever {
    const ssize_t n = ::read(m_fd, buf, sizeof(buf));
    if (n > 0) {
        m_rx.append(buf, int(n));
        if (m_rx.size() > 4096) {         // 垃圾灌进来不能无限涨
            m_statBadCrc++;
            m_rx.clear();
            qWarning() << "[Modbus] RTU 接收缓冲溢出，已清空（对端波特率/校验对不上？）";
            if (m_notify) m_notify->setEnabled(true);
            return;
        }
        m_gap->start(m_gapMs);            // 每收到一段就重置静默计时
        continue;
    }
    if (n == 0) break;
    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
    // 读出错（USB 串口被拔掉常见 EIO）：必须让上层知道
    failAndClose(QString("串口读失败：%1").arg(QString::fromLocal8Bit(::strerror(errno))));
    return;
}
```

帧间隔机制核心：每收到一段字节，就重新启动 5ms 单段定时器；总线持续有字节，定时器不断被重置；当总线静默超过 5ms，定时器触发 `onFrameGap()`，代表一帧接收完毕。缓冲区超过 4096 字节视为噪声灌入，计数一次 badCrc 并清空，防止内存无限膨胀。

<a id="toc-19"></a>
## onFrameGap：静默超时后切帧并上报

```cpp
void ModbusRtuTransport::onFrameGap() {
    if (m_rx.isEmpty()) return;
    const QByteArray buf = m_rx;
    m_rx.clear();

    const RtuSplitResult res = rtuSplitFrames(buf, m_unit);
    for (const QString& w : res.warnings)
        qWarning().noquote() << w;
    m_statBadCrc += res.badCrc;

    for (const RtuFrame& f : res.frames) {
        emit pduReceived(f.pdu);
    }
}
```

这里只做三件事：把缓冲交给纯函数 `rtuSplitFrames()`、输出告警并累加 CRC 失败计数、把切出的每帧 PDU 向上抛。切帧逻辑全部剥离到纯函数，不依赖 IO 与 Qt，方便用固定字节流做单元测试。

# 主站业务层 ModbusClient 解析

<a id="toc-20"></a>
## 构造与 bindTransport：绑定可插拔传输层

```cpp
ModbusClient::ModbusClient(QObject* parent) : QObject(parent) {
    m_tcp = new ModbusTcpTransport(this);
    m_to = new QTimer(this);
    m_to->setSingleShot(true);
    connect(m_to, &QTimer::timeout, this, &ModbusClient::onTimeout);
    bindTransport(m_tcp);
}
```

默认先建 TCP 传输层；`m_to` 是单段请求超时定时器。`bindTransport()` 负责在切换传输层时解绑旧层全部信号、挂接新层：

```cpp
void ModbusClient::bindTransport(ModbusTransport* t) {
    if (m_tr) disconnect(m_tr, nullptr, this, nullptr);
    m_tr = t;
    connect(m_tr, &ModbusTransport::pduReceived, this, &ModbusClient::onPdu);
    connect(m_tr, &ModbusTransport::linkOpened, this, [this] {
        if (m_linkUp) return;
        m_linkUp = true;
        emit linkChanged(true);
    });
    connect(m_tr, &ModbusTransport::linkFailed, this, [this](const QString& why) {
        const bool was = m_linkUp;
        m_linkUp = false;
        m_to->stop();
        failInFlight(was ? QStringLiteral("链路断开，指令可能未送达")
                         : QStringLiteral("链路未连接"));
        if (!was) return;
        qWarning() << "[Modbus] 链路断开:" << why;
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
```

链路失败 / 关闭时统一动作：置 `m_linkUp=false`、停掉超时定时器、把在途与排队请求全部判失败（failInFlight），再发射 linkChanged(false)。链路未就绪时收到的失败原因记为「链路未连接」，已就绪后断开记为「链路断开，指令可能未送达」。

<a id="toc-21"></a>
## 端点切换与链路开关

- `setEndpoint(host, port, unit)`：确保 TCP 层存在，写入端点后 bindTransport，记录传输层名 `TCP host:port`。
- `setRtuEndpoint(dev, baud, unit, useRs485)`：若当前链路已打开先关闭；确保 RTU 层存在，写入端点后 bindTransport，记录 `RTU dev@baud`。从站地址、超时、队列都在本类，换层不影响上层任何代码。
- `connectLink()` 直接调用 `m_tr->open()`，异步等待 linkOpened；`disconnectLink()` 关闭链路并复位 `m_linkUp`；`isOpen()` 透传传输层状态。

<a id="toc-22"></a>
## 对外 API 与请求入队

```cpp
void ModbusClient::readHolding(quint16 addr, quint16 qty) {
    if (qty > MAX_READ_QTY) {   // 超 125 是真错，告警但不截断（截断会造出错数据）
        qWarning() << "[Modbus] 单帧读超过 Modbus 上限 125：" << qty;
    }
    enqueue({0x03, addr, qty});
}
void ModbusClient::writeRegister(quint16 addr, quint16 val) {
    enqueue({0x06, addr, val});
}
void ModbusClient::writeCoil(quint16 coil, bool on) {
    enqueue({0x05, coil, quint16(on ? 0xFF00 : 0x0000)});
}
```

线圈写值约定：ON 为 0xFF00，OFF 为 0x0000。读数量超过 125 只告警、不改调用方意图——截断请求会制造出错误数据。

```cpp
void ModbusClient::enqueue(const Req& r) {
    if (m_queue.size() > 8) {    // 保护：不无限堆积
        failReq(r, -1, "请求队列溢出（从站无响应？）");
        return;
    }
    m_queue.enqueue(r);
    pump();
}
```

队列上限 8 条，超出直接判失败，防止从站彻底无响应时队列无限膨胀。入队后立即调用 pump() 尝试发送。

<a id="toc-23"></a>
## pump：主站调度状态机（核心）

```cpp
void ModbusClient::pump() {
    if (m_hasCur) return;                 // 已有请求在途，总线不能再发新帧
    if (m_queue.isEmpty()) return;
    if (!isOpen()) {                      // 链路没通：立刻判失败，不挂着等超时
        const Req r = m_queue.dequeue();
        m_statTimeout++;
        failReq(r, -1, "链路未连接");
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
    m_to->start(m_timeoutMs);              // 启动请求超时定时器
    m_tr->sendPdu(pdu);
}
```

pump 是整个主站的调度心脏，保证总线任何时刻最多一帧未完成请求：

1. 有在途请求（`m_hasCur`）直接返回；队列为空返回。
2. 链路未打开：取出队首立即判失败并计超时，不等待超时定时器。
3. 取出队首标记为在途，按「功能码 + 地址（大端）+ 参数（大端）」组装 5 字节 PDU。
4. 启动超时定时器，把 PDU 交给当前传输层发送。

<a id="toc-24"></a>
## failReq 与 failInFlight：统一失败出口

```cpp
void ModbusClient::failReq(const Req& r, int exceptionCode, const QString& why) {
    emit requestFailed(r.addr, exceptionCode, why);
    if (r.fc == 0x05 || r.fc == 0x06)
        emit writeFailed(r.addr, r.arg, r.fc == 0x05, exceptionCode, why);
}

void ModbusClient::failInFlight(const QString& why) {
    if (m_hasCur) {
        m_hasCur = false;
        failReq(m_cur, -1, why);
    }
    while (!m_queue.isEmpty())
        failReq(m_queue.dequeue(), -1, why);
}
```

`failReq` 是读 / 写统一出口：先发 `requestFailed`；写请求（0x05 / 0x06）再补发 `writeFailed`，界面据此区分读写回执。`failInFlight` 在断链时把在途请求与全部排队请求逐条判失败。源码注释记录了旧实现的缺陷：早先这里只清空队列、复位标记，等于把请求悄悄吞掉，上层等不到回执，只能靠 1.5s 兜底定时器才发现没成，且原因被误写成「通道无响应」。

<a id="toc-25"></a>
## onPdu：应答解析与迟到帧过滤（RTU 最复杂部分）

TCP 在传输层靠事务号过滤迟到帧；RTU 没有事务号，迟到响应与当前请求响应在字节层面毫无区别，只能靠「这帧内容跟当前在途请求对不对得上」判断。

```cpp
void ModbusClient::onPdu(const QByteArray& pdu) {
    if (pdu.isEmpty()) return;
    if (!m_hasCur) {
        qInfo() << "[RTU] 无在途请求，丢弃帧 len=" << pdu.size()
                << pdu.toHex(' ').left(44);
        return;
    }

    const quint8 fc = quint8(pdu.at(0));
    const Req r = m_cur;
    const quint8 baseFc = quint8(fc & 0x7F);
    if (baseFc != r.fc) {
        rejectFrame(QString("功能码不符：收到 0x%1，在途是 0x%2")
                    .arg(int(baseFc), 2, 16, QChar('0'))
                    .arg(int(r.fc), 2, 16, QChar('0')));
        return;
    }

    auto accept = [this] { m_to->stop(); m_hasCur = false; };
```


处理顺序：

1. 没有在途请求却收到帧：判定为超时后迟到的旧应答，记日志后丢弃。
2. 取应答功能码，清掉异常位（0x80）后与在途请求功能码比对；不符则 rejectFrame 丢弃。
3. 初步匹配后才定义 `accept` 动作：停超时定时器、清除在途标记。

```cpp
if (fc & 0x80) {                         // 异常响应
    accept();
    const int code = pdu.size() > 1 ? quint8(pdu.at(1)) : -1;
    m_statExc++;
    failReq(r, code, QString("从站异常 0x%1").arg(code, 2, 16, QChar('0')));
    pump();
    return;
}
```

功能码最高位置 1 表示异常应答：accept 后取异常码，计异常计数，走 failReq，再 pump 继续队列。

```cpp
if (r.fc == 0x03) {
    if (pdu.size() < 2) { accept(); failReq(r, -1, "响应过短"); pump(); return; }
    const int bytes = quint8(pdu.at(1));
    // 必须精确等于 qty*2：读响应字节数协议写死，少了就是别的请求的响应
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
}
```

读响应第 2 字节是字节计数，必须精确等于请求寄存器数 ×2；不符即迟到帧丢弃。通过后按大端序拼成寄存器数组，发射 holdingRead。

```cpp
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
    if (v != r.arg)
        qWarning() << "[Modbus] 主板改写了写入值 addr=0x" << QString::number(a, 16)
                   << " 请求" << r.arg << "→ 实际" << v << "(疑似夹边界，须与主板方确认)";
    m_statOk++;
    emit writeOk(a, v, false);       // 传实际生效值，不是请求值
}
```

写响应是请求回显：先比对回显地址，地址不符判迟到帧丢弃；地址匹配即接受。回显值与请求值不同，说明主板把超范围值夹到边界后接受了——这种帧不能丢（它确实是这一笔的响应），但必须告警暴露，否则屏上显示 500、主板实际存 200，属于极难排查的隐性错误。信号抛出的是从站实际回显值。0x05 线圈处理结构相同，比对线圈号后发射 `writeOk(c, v, true)`。

处理完成后统一调用 `pump()` 发送队列下一条。

**rejectFrame 与判失败的根本区别：**&#x88AB;拒的帧只是「跟当前在途请求对不上」，丢掉后继续等真正的那一帧；当前请求还没回。`rejectFrame()` 只累加 `m_statLate` 计数并告警，**不碰超时定时器**——若在这里 stop 掉定时器，一条慢链路能靠不断回错帧把请求吊死在这儿。判失败会把一次正常通信误报成设备故障。

<a id="toc-26"></a>
## onTimeout：请求超时

```cpp
void ModbusClient::onTimeout() {
    if (!m_hasCur) return;
    const Req r = m_cur;
    m_hasCur = false;
    m_statTimeout++;
    failReq(r, -1, QString("超时 %1 ms").arg(m_timeoutMs));
    pump();
}
```

超时后清除在途标记、计超时计数、failReq 上报，再 pump 继续处理队列剩余请求。exceptionCode 记 -1，代表超时 / 无响应（含 CRC 错被从站丢弃）。

<a id="toc-27"></a>
## stats：诊断快照

`stats()` 返回纯读计数器的 QVariantMap，不触发任何 IO，供自检页一眼区分问题类型：线的问题（超时多）、主板的问题（异常码多）、时序的问题（拒帧多）。

| 字段                            | 含义                                                               |
| ----------------------------- | ---------------------------------------------------------------- |
| `transport`                   | 当前传输层名称（TCP host:port / RTU dev@baud）。                           |
| `open / linked`               | 传输层是否打开 / 逻辑链路是否就绪。                                              |
| `ok`                          | 成功应答帧数。                                                          |
| `timeout`                     | 超时 / 无响应次数（含 CRC 错被从站丢弃）。                                        |
| `exc`                         | 从站回异常码次数。                                                        |
| `late`                        | 迟到帧被丢弃次数。TCP 有事务号兜底，正常应为 0；RTU 真 485 上非 0 说明应答慢于超时、或总线上有别的设备在说话。 |
| `queued / inFlight`           | 当前排队数 / 是否有请求在途。                                                 |
| `timeoutMs`                   | 当前超时阈值。                                                          |
| `rs485 / badCrc / dev / baud` | 仅 RTU：内核 485 是否生效、CRC 失败计数、串口设备、波特率。                             |

# 业务调度层 ModbusManager 解析

先回答最容易卡住的那个疑问：**为什么有了 ModbusClient，还要再套一层 ModbusManager？**&#x56E0;为这两类问题根本不是一回事。ModbusClient 只会执行「去 0x0100 读 48 个字」这样一条指令，它不知道这 48 个字是谁的数据、要不要每 500ms 重读一遍、读到之后交给哪个页面；而「读什么、多久读、给谁」恰恰是业务问题。如果把这些问题塞进 ModbusClient，协议层就和界面绑死了，换一个界面就得改通信代码。所以再往上加一层：ModbusManager 持有 ModbusClient 实例（`m_cli`），自己不碰帧头、不碰 CRC、不管串口，只负责**定时、分区、拼块、汇总**四件事。

<a id="toc-28"></a>
## 职责边界：这一层只做四件事

| 职责     | 具体做什么                                                                                           | 为什么放在这一层                         |
| ------ | ----------------------------------------------------------------------------------------------- | -------------------------------- |
| **定时** | 用四个单段定时器把「读信息区 / 读配置区 / 读记录区 / 保活重连」按不同周期排开，互不挤占总线。                                             | 周期是业务节奏（实时性要求），不是协议规定，属于上层决策。    |
| **分区** | 把寄存器空间切成信息区（0x0100 起 51 字，旧 48 字为早期口径）、配置区（0x0000 起 60 字）、告警事件区（0x0200 起 161 字）、操作记录区（0x0D00 起 141 字）四块分别读。 | 哪一段数据属于哪个页面，只有业务层知道。             |
| **拼块** | 超过单帧 125 字上限的记录区拆成两帧顺序读，收到后拼成一个完整数组再向上抛。                                                        | 分片是「协议上限」和「业务要整块」之间的矛盾，只能在中间层消化。 |
| **汇总** | 把底层 stats、链路状态、掉线次数、在线时长汇总成一张诊断快照，并把读到的数据按分区拆成不同信号下发。                                           | 诊断口径面向现场排查，不是协议指标。               |

<a id="toc-29"></a>
## 头文件逐段解析

**文件头注释**交代了运行阶段与硬约束：TCP 阶段先连从站 0x01 把协议跑通，RTU 阶段换 `/dev/ttyS1 115200 8N1`；只用 0x03 / 0x06 / 0x05，0x10、0x0F 不启用；单帧 ≤125 字，所以事件区 161 字必须分两帧读。

```cpp
// 真机：TCP 阶段连 从站 0x01（先跑通协议），RTU 阶段换 /dev/ttyS1 115200 8N1。
// 协议硬约束：只用 0x03 读 / 0x06 写单寄存器 / 0x05 写单线圈；
// 0x10、0x0F 不启用；单帧 ≤125 字（事件区 161 字必须分 2 帧）。
// 传输与组帧见 modbusclient.{h,cpp}（transport 可插拔）。
```

前置声明只有两个：`QTimer`（轮询定时器）与 `ModbusClient`（底层通信实例），用前置声明避免头文件循环包含。

```cpp
class QTimer;
class ModbusClient;

class ModbusManager : public QObject {
    Q_OBJECT
public:
    explicit ModbusManager(QObject* parent = nullptr);
    bool enabled() const { return m_enabled; }
```

`enabled()` 是总开关：**没有配置端点时为 false，保持 Mock 模拟数据，不启动真实通信**。这样界面开发和硬件联调可以并行，也避免现场没接线时反复报错。

<a id="toc-30"></a>
## endpointText 与 diagnose：给现场看的两只眼睛

```cpp
Q_INVOKABLE QString endpointText() const;
    Q_INVOKABLE QVariantMap diagnose() const;
```

**endpointText() 解决什么：**&#x754C;面只显示「通信：正常」时，没人知道当前走的是 TCP 模拟从站还是真 485 硬件。联调最常见的误判就是「以为在验串口，其实还在连模拟从站」。这个接口直接返回通道文本，例如 `TCP 127.0.0.1:5020` 或 `RTU /dev/ttyS1@115200`。

**diagnose() 解决什么：**&#x73B0;场最常问的三个问题是「走的是哪条线」「到底通没通」「时好时坏是哪种坏」。前两个 endpointText() 能答，第三个必须靠分类计数——所以 diagnose() 把底层 `stats()` 的 ok / timeout / exc / late、串口 badCrc 与内核 485 状态，和本层累计的掉线次数、在线时长合并成一张表。

| 现场问题                     | 由哪个字段或接口回答                                                         |
| ------------------------ | ------------------------------------------------------------------ |
| 现在走的是 TCP 还是 485？串口是哪一个？ | `endpointText()`，以及 diagnose 里的 transport / dev / baud。            |
| 现在通不通？                   | modbus 层的 open / linked，以及本层 `m_comm`。                             |
| 是线的问题，还是主板的问题，还是时序的问题？   | timeout 多 → 线路或波特率；exc 多 → 主板拒绝（地址或值非法）；late 多 → 应答慢于超时、或总线上有别的设备。 |
| 链路稳不稳？是不是每隔几分钟偷偷掉一次？     | `m_linkDowns` 累计掉线次数与 `m_upSince` 推算的连续在线时长。                       |

<a id="toc-31"></a>
## 信号：按分区拆包下发，而不是丢一坨原始数据

| 信号                                              | 参数与含义                                                                       | 谁在用                     |
| ----------------------------------------------- | --------------------------------------------------------------------------- | ----------------------- |
| `dataUpdated(regs)`                             | 旧接口兼容，把整包寄存器以 Map 形式抛出。                                                     | 已有老模块，不用改代码。            |
| `commOk() / commLost()`                         | 链路恢复 / 中断事件，供界面显示连接状态。                                                      | 顶部状态栏、报警提示。             |
| `infoBlock(regs)`                               | 信息区 0x0100 起 51 字（`INFO_WORDS=51`，到 0x0132），一帧读完，约 500ms 一次。                                          | 主监控页实时数值。               |
| `configBlock(regs)`                             | 配置区 0x0000 起 60 字，一帧读完，约 2s 一次。                                             | 参数页。                    |
| `recordBlock(which, raw)`                       | 整块记录：which=0 为告警事件（0x0200 起 161 字），which=1 为操作记录（0x0D00 起 141 字）；两帧拼好后一次抛出。 | 历史记录页，按 which 分两个列表。    |
| `writeResult(ok, addr, val, isCoil, code, why)` | 写回执。ok=false 时必须带 exceptionCode 与文字原因。                                      | 参数保存反馈，能说清「失败了」到底为什么失败。 |

为什么要把数据分这么多信号：界面每个页面只关心自己那一块。如果只抛一个包含全部寄存器的大 Map，页面既不知道哪个下标对应哪个字段，也无法在数据没更新时跳过重绘。按分区下发，页面订阅自己那一个信号就够了。

<a id="toc-32"></a>
## 四个定时器：把独占的总线时间切开

| 定时器      | 周期     | 读什么               | 为什么用这个频率                           |
| -------- | ------ | ----------------- | ---------------------------------- |
| `m_fast` | 500 ms | 信息区 0x0100 起 51 字（旧 48 字） | 实时数值，界面刷新要跟得上，但是总线能承受的最快节奏。        |
| `m_slow` | 2 s    | 配置区 0x0000 起 60 字 | 参数几乎不变，读太快没有意义，还会和实时区抢总线。          |
| `m_link` | 2 s    | 不读数据，只做重连         | 链路断开时定期重试 connect，避免界面显示断线后必须人工重启。 |
| `m_rec`  | 10 s   | 记录区，告警与操作轮流，各两帧   | 记录类数据变化慢，间隔拉长到 10s，把总线让给实时数据。      |

**关键约束：**&#x4D;odbus 总线是独占的串行资源，同一时刻只能有一帧在路上。四个定时器到点时都只会调用 `m_cli->readHolding()` 把请求送进队列，真正发出去由 ModbusClient 的 `pump()` 排队调度。这就是定时器周期必须拉开的真正原因——不是怕 CPU 忙，而是怕队列被高频请求塞满（底层队列超过 8 条就直接判失败）。

<a id="toc-33"></a>
## 记录区分片与熔断：161 / 141 字怎么读

单帧最多 125 字，而告警事件区 161 字、操作记录区 141 字都超限，只能拆两帧：第一帧读前 125 字，第二帧读剩余部分。因为 Modbus 主站是单请求模型，不能同时发两帧，所以需要一个顺序状态机来推进——这就是 `pollRecords()` 的由来。

```cpp
QVector<quint16> m_recBuf;     // 正在拼的那一块
    int  m_recWhich = 1;           // 上次读的是哪个区（下次读另一个）
    int  m_recFails = 0;           // 连续读不到的次数
    bool m_recOff = false;         // 熔断：判定主板没有该区，停止轮询
```

| 变量           | 作用                                                                               |
| ------------ | -------------------------------------------------------------------------------- |
| `m_recBuf`   | 分片接收缓冲：第一帧数据先存这里，第二帧回来时追加，拼满整块后才发射 recordBlock 并清空。                              |
| `m_recWhich` | 轮询标记：0 表示本次读告警事件、1 表示读操作记录，每轮切换一次，保证两个区都被读到又不占用额外定时器。                            |
| `m_recFails` | 连续失败计数：任何一帧失败就累加，成功则清零。                                                          |
| `m_recOff`   | 熔断开关：连续失败达到阈值后置位，此后停止记录区轮询。主板可能压根没实现这两个区（点表只给了结构，需求本身还悬着），不能每 10 秒拿两帧去撞一个不存在的地址。 |

分片状态机的推进逻辑：定时器触发 `pollRecords()` → 按 `m_recWhich` 决定读哪个区、发第一帧并把 `m_recBuf` 清空 → `onReadOk` 收到第一帧，存入缓冲并立即发第二帧 → 收到第二帧，追加后拼成完整块，发射 `recordBlock(which, raw)`，切换 `m_recWhich` 等下一轮。任一帧失败则累加 `m_recFails`、丢弃残块，本轮到此为止，避免半块数据被当成整块交给界面。

<a id="toc-34"></a>
## 写回执：ok=false 为什么必须带原因

```cpp
void writeResult(bool ok, quint16 addr, quint16 val, bool isCoil,
                     int exceptionCode, const QString& why);
```

底层已经区分了 `writeOk` 与 `writeFailed`，这一层再把两者合并成统一回执向上抛：`ok=true` 时 `val` 是从站实际生效值；`ok=false` 时 `exceptionCode` 说明失败类型（-1 超时 / 无响应，0x02 非法地址，0x03 非法值），`why` 给人看。没有这个字段，界面只能显示「写入失败」，用户完全不知道该改参数还是查线路。

<a id="toc-35"></a>
## 通道配置与状态成员

```cpp
QString m_host;
    quint16 m_port = 5020;
    bool    m_isRtu = false;       // 通道类型：RTU(LCD_485) 还是 TCP(开发阶段)
    QString m_rtuDev;
    int     m_baud = 115200;
    bool    m_enabled = false;     // 没配置端点时为 false → 保持 Mock
    bool    m_comm = false;
    int     m_fail = 0;
    int     m_linkDowns = 0;       // 累计断链次数
    QDateTime m_upSince;           // 本次 linkChanged(true) 的时刻；无效 = 当前没连
```

| 成员                                              | 说明                                                                                                 |
| ----------------------------------------------- | -------------------------------------------------------------------------------------------------- |
| `m_host / m_port / m_isRtu / m_rtuDev / m_baud` | 通道参数。start() 时按 `m_isRtu` 二选一：TCP 走 `setEndpoint()`，RTU 走 `setRtuEndpoint()`。切换通道只改这几个字段，上层业务代码不动。 |
| `m_enabled`                                     | 总开关，未配置端点时为 false，保持 Mock 数据，不发起任何真实通信。                                                            |
| `m_comm` / `m_fail`                             | 瞬时链路状态与连续失败计数，用于决定是否上报 commLost 与是否触发重连。                                                           |
| `m_linkDowns`                                   | 累计断链次数，判断链路稳不稳的唯一硬指标。界面只显示「正常 / 中断」两个瞬时态，而一条每 5 分钟掉一次、立刻又连上的链路，在任何一次驻足观看时都显示「正常」。                  |
| `m_upSince`                                     | 本次链路上线时刻，diagnose() 里用它算出「已连续在线多久」，与掉线次数配合判断是偶发抖动还是长期稳定。                                           |

<a id="toc-36"></a>
## 三个类的一次完整读：调用链

1. **定时器到点：**`m_fast` 触发，ModbusManager 判断 `m_enabled` 与链路状态，决定是否真的发起。
2. **下发请求：**&#x4D;anager 调 `m_cli->readHolding(0x0100, 48)`，参数是「地址 + 数量」，不带帧格式。
3. **排进队列：**&#x43;lient 的 `enqueue()` 把请求结构体入队，只有队列空闲且没有在途请求时才 `pump()` 真正发出（这就是四个定时器不会撞车的原因）。
4. **组帧发送：**&#x43;lient 拼出 5 字节 PDU 交给当前 Transport；Transport 加 MBAP 头或「地址 + CRC」后写到 socket / 串口。
5. **应答回传：**&#x54;ransport 拆帧、校验后发射 `pduReceived`；Client 的 `onPdu()` 验证功能码、字节数、回显地址，过滤迟到帧，成功则 `emit holdingRead(addr, values)`。
6. **数据上抛：**&#x4D;anager 的 `onReadOk()` 按起始地址判断属于哪个分区：信息区直接 `emit infoBlock`，配置区 `emit configBlock`，记录区则是先入 `m_recBuf` 等第二帧。
7. **界面刷新：**&#x9875;面订阅对应信号，只重绘自己关心的区块。

<a id="toc-37"></a>
## 这一层的设计收益

- **协议与业务解耦：**&#x901A;信层只认「地址 + 数量」，业务层只认「分区 + 周期」，换界面不改通信，换通道不改界面。
- **总线不被挤爆：**&#x56DB;档周期把请求错开，突发的高频需求也不会把底层 8 条队列灌满。
- **超长分区对外透明：**&#x31;61 / 141 字的分片与拼接全部在这一层消化，界面拿到的是完整整块，不用自己管理半块数据。
- **无该区域时不空转：**&#x7194;断机制让固件没实现的记录区自动停读，避免每 10 秒两帧无效请求浪费总线。
- **偶发故障可量化：**&#x6389;线次数与在线时长让「时好时坏」变成可比较的数字，而不是一句主观描述。
- **兼容旧接口：**&#x4FDD;留 `poll()` 与 `dataUpdated`，老模块不用改；新页面走分区信号，各取所需。

<a id="toc-38"></a>
## 这一层引入的新风险

- **定时器叠加造成请求堆积：**&#x5982;果某个分区一次读失败未及时返回，四个定时器可能在同一周期内各入队一条，逼近底层队列上限（超过 8 条即判失败）。需要在 `m_cli->busy()` 为真时跳过本轮发起。
- **分片状态被超时打断：**&#x7B2C;一帧成功、第二帧超时，缓冲里会残留半块数据。必须在失败时清空 `m_recBuf`，否则下一轮拼出来的块会错位。
- **熔断阈值过低会误杀：**&#x9608;值太小可能被临时线路抖动误判为「主板没有该区」，导致该区此后永久不读；应结合成功次数清零与人工复位入口。
- **掉线次数只增不减：**&#x7D2F;计量在长时间运行后会失去参考价值，考虑按班次或手工复位清零。

# RTU 纯函数工具解析

<a id="toc-39"></a>
## modbusCrc16：标准 Modbus CRC16

```cpp
quint16 modbusCrc16(const QByteArray& data) {
    quint16 crc = 0xFFFF;
    for (int i = 0; i < data.size(); ++i) {
        crc ^= quint8(data.at(i));
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x0001) { crc >>= 1; crc ^= 0xA001; }
            else              { crc >>= 1; }
        }
    }
    return crc;
}
```


多项式 0xA001（即 0x8005 的反向表示），初值 0xFFFF；逐字节异或后做 8 次移位，最低位为 1 则右移并异或多项式，否则只右移。计算结果在组帧时低字节在前放入报文末尾。

<a id="toc-40"></a>
## rtuSplitFrames：字节流切帧纯函数

抽出纯函数的原因：粘帧 / 半帧 / 坏 CRC / 错从站号是协议层最容易静默出错的地方，原先焊在串口回调里只能上真机碰运气验；抽成纯函数后测试目录可以用固定字节流把四种情况全部锁住。

```cpp
RtuSplitResult rtuSplitFrames(const QByteArray& buf, quint8 unit)
{
    RtuSplitResult out;
    int pos = 0;
    while (pos + 4 <= buf.size()) {
        const quint8 fc = quint8(buf.at(pos + 1));
        int expect = -1;
        if (fc & 0x80)          expect = 5;                  // addr fc exc crc2
        else if (fc == 0x03)    expect = 3 + int(quint8(buf.at(pos + 2))) + 2;
        else if (fc == 0x06 || fc == 0x05) expect = 8;

        int frameLen = -1;
        if (expect > 0 && pos + expect <= buf.size()) {
            const quint16 want = modbusCrc16(buf.mid(pos, expect - 2));
            const quint16 got  = quint16(quint8(buf.at(pos + expect - 2))
                                       | (quint8(buf.at(pos + expect - 1)) << 8));
            if (want == got) frameLen = expect;
        }
        if (frameLen < 0) {   // 长度不对就全长度试一遍兜底
            for (int L = 4; L <= buf.size() - pos && L <= 256; ++L) {
                const quint16 want = modbusCrc16(buf.mid(pos, L - 2));
                const quint16 got  = quint16(quint8(buf.at(pos + L - 2))
                                           | (quint8(buf.at(pos + L - 1)) << 8));
                if (want == got) { frameLen = L; break; }
            }
        }
        if (frameLen < 0) {  // 一条都对不上：记一次 badCrc，丢弃其后全部字节
            ++out.badCrc;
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
```

切帧三步策略：

1. **按功能码预判长度：**&#x5F02;常帧固定 5 字节（addr fc exc crc2）；0x03 用 PDU 第 1 字节的字节计数推算总长；0x05 / 0x06 固定 8 字节。
2. **CRC 校验预判长度：**&#x7528;预判长度计算 CRC，与报文末尾两字节（低前高后）比对；匹配则确认帧长。
3. **全长度兜底遍历：**&#x9884;判失败则从 4 到 256 逐长度尝试 CRC，谁匹配谁就是这一帧；一条都对不上则记一次 badCrc，**丢弃其后全部字节**，不从噪声里猜假帧。

帧确认后：记录帧长与从站地址，PDU 为去掉地址与末尾 2 字节 CRC 后的内容；unit 非 0 时过滤地址不符的帧。

# 整体数据流总结

下面两条链路都从「上层发起一次读」讲起，起点是 ModbusManager 的定时器或一次写操作，终点是界面收到分区数据。注意三条分界：**Manager 只决定读什么**，**Client 保证一次只有一帧在路上**，**Transport 只管字节**。

<a id="toc-41"></a>
## TCP 链路

1. `readHolding()` 等 API → enqueue 入队列 → pump。
2. pump 组装 PDU，调用 `ModbusTcpTransport::sendPdu()`。
3. 传输层封装 MBAP 头（自增事务号、PID=0、长度、单元 ID），写入 QTcpSocket 并 flush。
4. Socket 收到应答触发 onReadyRead，按 MBAP length 循环拆包；事务号校验过滤迟到帧，剥离 MBAP 后发射 `pduReceived(pdu)`。
5. `ModbusClient::onPdu()` 解析 PDU，比对功能码与长度，发射 holdingRead / writeOk / 失败信号；pump 继续队列。

<a id="toc-42"></a>
## RTU 链路

1. API → enqueue → pump，组装 PDU 后调用 `ModbusRtuTransport::sendPdu()`。
2. 发送前清空接收缓冲；追加从站地址与 CRC（低字节在前），非阻塞 write 循环写完整帧；无内核 485 时 tcdrain 等字节出清。
3. 从站应答字节到达，QSocketNotifier 触发 onReadable，字节存入 m_rx，不断重置 5ms gap 定时器。
4. 总线静默 5ms，onFrameGap 触发；缓冲区交给纯函数 rtuSplitFrames 做 CRC 校验、切帧、过滤从站地址，逐帧发射 `pduReceived(pdu)`。
5. `onPdu()`：RTU 无事务号，通过比对功能码、地址、寄存器数量过滤迟到帧；处理成功 / 异常后 pump 继续。

# 工程设计亮点

- **传输层抽象：**&#x54;CP / RTU 共用同一套主站业务代码，切换端点只换绑定的传输层，上层零改动。
- **RTU 不依赖 QtSerialPort：**&#x76F4;接 Linux 系统调用，支持内核 485 DE 自动转向，少一个部署依赖。
- **切帧逻辑纯函数化：**&#x72;tuSplitFrames 与 modbusCrc16 不绑定 IO，可用固定字节流做单元测试，锁住粘帧 / 半帧 / 坏 CRC / 错地址四类边界。
- **迟到帧防护：**&#x52;TU 无事务号，依靠 PDU 内容逐项比对；丢弃迟到帧而不判失败，超时定时器保留，避免慢链路被错帧吊死。
- **完整诊断计数器：**&#x6210;功 / 超时 / 异常码 / 拒帧 / badCrc / 队列状态均可通过 stats() 快照读取，支撑现场区分线路、主板与时序问题。
- **断链全量回执：**&#x94FE;路断开时在途与排队请求逐条返回失败信号，上层不会卡死等待。
- **写操作回显实际值：**&#x4FE1;号携带从站回显值而非请求值，暴露主板夹边界这类隐性错误。

# 遗留风险与已知坑

| 风险点            | 说明                                                                        | 对策 / 备注                             |
| -------------- | ------------------------------------------------------------------------- | ----------------------------------- |
| 串口独占           | 多进程或多对象打开同一个 tty，会读到互相的报文，造成数量对不上的错乱。                                     | 测试前先停掉占用串口的服务（如 ddcj-hmi），确保单主站独占。  |
| 帧间隔定时器精度<br /> | 3.5 字符时间在高波特率下极短（115200 约 0.3ms），用户态 5ms 定时器是保守值；主线程卡顿会导致 gap 定时器延迟、切帧出错。 | 保持串口收发回调轻量，避免主线程被重任务（如视频拉流）长时间按住。   |
| RTU 应答匹配的理论盲区  | 无事务 ID，完全依赖 PDU 内容比对；极端场景两笔请求 PDU 巧合相同时存在错配可能。                            | 现场以 late 计数与追踪日志辅助判断；必要时拉大请求间隔。     |
| 功能码覆盖范围        | 仅支持 0x03 / 0x06 / 0x05，不支持 0x0F、0x10 批量写。                                 | 上层不要调用批量写；大批量读需在应用层拆成多帧、每帧 ≤125 字。  |
| 队列容量上限         | 队列最多 8 条，超出直接失败，防止从站无响应时内存无限膨胀。                                           | 上层关注队列溢出失败信号，避免高频下发把请求堆满。           |
| 平台限制           | RTU 通道仅支持 Linux；Windows 侧需走 TCP 或 WSL。                                    | 非 Linux 平台 open 直接返回 linkFailed 提示。 |