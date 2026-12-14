#pragma once
// ============================================================
// Modbus 主站（LCD_485 通道）· 传输层可插拔
// ------------------------------------------------------------
// 分层：
//   ModbusClient  —— 请求队列 / 超时 / 异常码 / 串行化（协议无关）
//    └ Transport  —— 组帧与收发
//        ├ ModbusTcpTransport（MBAP）
//        └ ModbusRtuTransport（RTU：CRC16 + POSIX termios，**不依赖 QtSerialPort**）
//
// 为什么 RTU 不用 QtSerialPort（2026-10-28 定）：
//   ① 本机 WSL 与板上都不能保证装了 libqt5serialport，多一个部署依赖；
//   ② 半双工 DE 转向要用内核 ioctl(TIOCSRS485)，QtSerialPort 根本不暴露，
//      自己 open() 才能同时管住「自动翻向」与「3.5 字符切帧」两件事。
//      ★ 更正（2026-12-09，G-116）：DE 方向实际由**硬件 TX 自动换向电路独占**；
//      本板 dw-apb-uart 的 TIOCSRS485 写直接报 errno 25（只读不写）、内核模式未启用，
//      用户态不做任何 GPIO/DE 翻转，仅保证 tcdrain 到 TC。
//
// 协议硬约束（点表 V1.1，来自 backend.h 的 PT 命名空间）：
//   只用 0x03 读 / 0x06 写单寄存器 / 0x05 写单线圈；0x10、0x0F 不启用；
//   单帧读 ≤125 字（Modbus 标准，真主板实测同样支持到 125）；
//   异常 0x02 非法地址 / 0x03 非法值（★写只读区实测回 0x02，不是 0x03）；
//   CRC 错不响应（本层当超时）。
// ★ 排查提示：**测寄存器时必须独占串口**（先 systemctl stop ddcj-hmi）。
//   两个主站同时读写同一个 tty 时，会读到对方请求的应答，表现为"数量对不上"。
//   2026-10-30 就因此误判出"主板单帧只给 51 个"——独占重测后 60/125 全部正常返回。
// 口径见 开发资料/modbus/02_寄存器映射/寄存器映射表.md 与 README「已知限制」
// ============================================================

#include <QByteArray>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

class QTcpSocket;
class QSocketNotifier;

// ------------------------------------------------------------ 错误码口径（exceptionCode）
// writeFailed() / requestFailed() 共用同一个 int，取值含义必须集中定义：
//   >= 0 : 从站异常码（0x01 非法功能码 / 0x02 非法地址 / 0x03 非法值 /
//          0x04 设备故障 / 0x06 从站忙；0x04/0x06 语义待主板方回复 Q1~Q11）
//   -1   : 超时 / 无应答（含 CRC 错被从站丢弃、链路未连接、断链时在途失败）
//   -2   : 数据源未启用（Mock；ModbusManager 直接回，不经过本类）
//   -3   : 请求队列溢出（链路仍在；不计入断链）
//   -4   : 残缺异常帧（从站回包不完整；帧到了=从站活着，不计 m_fail）
// ★ G-185（2026-12-10）：以前 -2 只在 ModbusManager 里以字面量出现，调用方只能
//   "猜"它和 -1 的区别。新增码一律在这里登记，不要再散落字面量。
namespace ModbusErrCode {
constexpr int Timeout        = -1;
constexpr int SourceDisabled = -2;
constexpr int Overflow       = -3;
constexpr int Malformed      = -4;
}

// ------------------------------------------------------------ 传输层抽象
class ModbusTransport : public QObject {
    Q_OBJECT
public:
    explicit ModbusTransport(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~ModbusTransport() = default;

    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual void sendPdu(const QByteArray& pdu) = 0;   // 只交 PDU，帧头由各传输层自己加
    // ★ 2026-12-09 G-002：接收缓冲里是否还有未派发的数据。
    //   事件循环被长任务压住后，恢复瞬间 QTimer 超时事件可能先于串口/套接字可读事件
    //   被派发 —— 数据明明已到，主站却先判"超时"。onTimeout 用它做一次补偿性让路。
    virtual bool hasPendingInput() const { return false; }

signals:
    void pduReceived(const QByteArray& pdu);
    void linkOpened();          // 物理链路已建立（TCP: 三次握手完成）
    void linkClosed();          // 对端关闭/主动 abort
    void linkFailed(const QString& why);
};

// ------------------------------------------------------------ TCP（MBAP）
class ModbusTcpTransport : public ModbusTransport {
    Q_OBJECT
public:
    explicit ModbusTcpTransport(QObject* parent = nullptr);
    void setEndpoint(const QString& host, quint16 port, quint8 unit);

    bool open() override;
    void close() override;
    bool isOpen() const override;
    // ★ G-133（2026-12-10）：是否正处于三次握手阶段。上层重连定时器据此避免
    //   每 2s abort 一次正在进行的连接（那会加重 abort 风暴）。
    bool isConnecting() const;
    void sendPdu(const QByteArray& pdu) override;
    bool hasPendingInput() const override;

private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onSocketError();
    void onConnectTimeout();

private:
    QTcpSocket* m_sock = nullptr;
    QString m_host;
    quint16 m_port = 5020;
    quint8  m_unit = 1;
    quint16 m_tid  = 0;
    QByteArray m_rx;
    QTimer* m_connTo = nullptr;       // ★ G-133：连接建立超时（覆盖"端点黑洞不可达"）
    int     m_connectTimeoutMs = 5000;
    bool    m_aborting = false;       // 超时主动 abort 期间抑制 errorOccurred 的重复上报
};

// ------------------------------------------------------------ RTU（CRC16 + termios）
// 与 TCP 的差别不在协议，而在「帧边界怎么切」：
//   TCP 靠 MBAP 的 length 字段，一个字节不多不少；
//   RTU 没有长度字段，只能靠**总线静默 3.5 字符**判帧尾 —— 这是 RTU 唯一真正难的地方。
// 实测：115200 下 3.5 字符只有 0.3 ms，用户态 QTimer 分辨率不够，取 5 ms 保守值
//   （一帧 8 字节约 0.7 ms，帧内绝不会有 5 ms 空隙；宁可多等 4 ms 也不切错帧）。
// ★ 更正（2026-12-09，G-050）：上面"帧内绝不会有 5 ms 空隙"只对短帧成立。
//   51 字应答 = 107B @115200 ≈9.3ms，从站中途停顿超 5ms 就会被误切。现改为：
//   静默下限 = max(5ms, 2 字符时间)，再由 onReadable 按功能码预估整帧长度，
//   缓冲未达预估长度前把等待窗口延长到"剩余字节传输时长 + 余量"，窗口内不切帧。
//   TCP（MBAP 按 length 拆包）完全不受影响。
class ModbusRtuTransport : public ModbusTransport {
    Q_OBJECT
public:
    explicit ModbusRtuTransport(QObject* parent = nullptr);
    ~ModbusRtuTransport() override;

    // dev: /dev/ttyS1 / dev/ttyUSB0；baud: 9600/19200/38400/57600/115200
    void setEndpoint(const QString& dev, int baud, quint8 unit, bool useRs485 = true);

    bool open() override;
    void close() override;
    bool isOpen() const override;
    void sendPdu(const QByteArray& pdu) override;
    bool hasPendingInput() const override;

    QString device()   const { return m_dev; }
    int     baud()     const { return m_baud; }
    // ioctl(TIOCSRS485) 是否真的生效。pty / 普通 232 口会退化 = false（不是错误，
    // 说明 DE 得靠硬件自动翻向或别的手段），联调时要能看到这个区别。
    // ★ 更正（2026-12-09，G-116）：本字段**仅表示内核 RS485 模式是否启用（信息）**，
    //   不代表"谁在翻向"——方向由硬件 TX 自动换向电路独占。本板恒为 false（errno 25），
    //   但串口照常收发，不要据此判断链路好坏。
    bool    rs485Active() const { return m_rs485Active; }
    // ★ G-130（2026-12-10）：两个计数语义分开 —— badCrc 只代表"切帧失败"，
    //   接收缓冲溢出单独计数；二者混在一起时，现场分不清是噪声/误切还是波特率不匹配。
    int     badCrcCount() const { return m_statBadCrc; }
    int     rxOverflowCount() const { return m_statRxOverflow; }
    int     droppedBytesCount() const { return m_statDroppedBytes; }

private slots:
    void onReadable();
    void onFrameGap();

private:
    void failAndClose(const QString& why);

    int  m_fd = -1;
    QSocketNotifier* m_notify = nullptr;
    QTimer* m_gap = nullptr;
    QByteArray m_rx;
    QString m_dev;
    int     m_baud = 115200;
    quint8  m_unit = 1;
    bool    m_useRs485  = true;
    bool    m_rs485Active = false;
    int     m_gapMs = 5;              // ★ G-050：启动时按波特率取 max(5ms, 2 字符时间)
    int     m_statBadCrc = 0;         // ★ G-050：坏帧丢弃计数，首次/每 10 次打累计告警
    int     m_statRxOverflow = 0;     // ★ G-130：接收缓冲溢出被清空的次数（不再混入 badCrc）
    int     m_statDroppedBytes = 0;   // ★ G-132：坏帧连带丢弃的累计字节数（总线质量指标）
};

// ------------------------------------------------------------ 主站
class ModbusClient : public QObject {
    Q_OBJECT
public:
    explicit ModbusClient(QObject* parent = nullptr);

    // ★ G-052（2026-12-09）：队列溢出独立错误码。
    //   溢出 = 从站长时间不响应导致请求积压，本链路并未断开；
    //   下游若按普通失败计入连续失败次数，批量下发 + 慢从站就会误判"通信中断"并锁控制。
    static constexpr int kErrOverflow = ModbusErrCode::Overflow;
    // ★ G-131（2026-12-10）：残缺异常帧（只有功能码、缺异常码字节）。
    //   帧到了就证明从站活着，不能按"超时无应答"处理，更不能计入断链次数。
    static constexpr int kErrMalformed = ModbusErrCode::Malformed;

    void setEndpoint(const QString& host, quint16 port, quint8 unit = 1);            // TCP
    void setRtuEndpoint(const QString& dev, int baud = 115200, quint8 unit = 1,
                        bool useRs485 = true);                                        // RTU
    QString transportName() const { return m_trName; }
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }
    bool connectLink();
    void disconnectLink();
    bool isOpen() const;
    // ★ 第二轮审计 K33（2026-12-12）：传输层"开着但不可信"的标记。
    //   致命故障（MBAP 非法 / 串口写失败 / 打开失败）之后置位；链路真正
    //   重新建立（linkOpened）时清除。上层重连判据看它，而不是只看 isOpen()。
    bool linkDead() const { return m_linkDead; }
    void clearLinkDead() { m_linkDead = false; }
    // ★ G-133（2026-12-10）：当前传输层是否正在建立连接（TCP 握手中）。
    //   上层重连定时器用它在握手期间不重复 abort。
    bool isConnecting() const;
    bool busy() const { return m_hasCur || !m_queue.isEmpty(); }
    // ★ G-006（2026-12-09）：该写请求是否还在主站里（在途 m_cur 或队列 m_queue）。
    //   用于区分"还在排队/在途"（可安全延长一次超时）与"已发出未应答"
    //   （半双工下只能证明没收到应答，不能证明指令没送达 → 只能说"未确认"）。
    bool isWritePending(quint16 addr, bool isCoil) const;

    // ★ 第二轮审计 K03 / R2-F-03（2026-12-12）：按请求 ID 从**队列里**取消一帧。
    //   语义严格限定：
    //     · 只删还在 `m_queue` 里、**尚未发出**的那一帧；
    //     · 已在途（`m_cur`，即已写进总线）**绝不**取消 —— 那一帧可能已经被从站执行，
    //       屏侧只能保持"执行状态未知"，不能假装它没发生（原文明确要求这点）；
    //     · 返回 true = 确实从队列里撤掉了；false = 找不到（已发出/已执行/已失败）。
    //   为什么必须做这件事：屏侧 1.5s×2 超时后摘掉 Pending、落 Fail，
    //   而队列里那帧稍后仍会被 pump() 发出去 —— 用户按"失败"重试就变成柜内动两次。
    bool cancelQueuedWrite(quint32 id);

    // 给写请求分配一个新的请求 ID（单调递增，不回绕到 0）。
    quint32 nextWriteId();
    // 迟到帧计数：响应内容与当前在途请求对不上而被丢弃的次数。
    // TCP 有事务号兜底，这个数字正常应该一直是 0；RTU 上真 485 若出现非 0，
    // 说明从站应答慢于超时、或总线上有别的设备在说话 —— 是要查的现场问题。
    int lateFrameCount() const { return m_statLate; }

    // R2-F-24：长帧超时的唯一纯判据，pump() 与反例测试共用，避免测试另抄一份边界。
    // 60 字配置区与更长的记录区读均使用 2 倍基础超时；51 字信息区保持基础值。
    static int timeoutForRequest(quint8 functionCode, quint16 wordCount, int baseTimeoutMs)
    {
        return (functionCode == 0x03 && wordCount >= 60) ? baseTimeoutMs * 2 : baseTimeoutMs;
    }

    // 诊断快照（自检页用）。纯读计数器，不触发任何 IO。
    // 为什么要有它：这些数字一直存在 m_statXxx 里，但只在日志里零星露面。
    // 现场"通信时好时坏"这种问题，靠翻 run.log 一条条数是不现实的 ——
    // 必须有一个"一眼看到超时/异常码/拒帧各多少次"的地方，才能区分
    // 「线的问题（超时多）」「主板的问题（异常码多）」「时序的问题（拒帧多）」。
    QVariantMap stats() const;

    // 单帧读上限：按 Modbus 标准 125 字（真主板实测同样支持 125）。
    // ★ 曾经误判成 51 并在这里硬卡过，结果把记录区正常的 125 字读截成 51，
    //   等于自伤。误判原因见文件头：与另一个主站（HMI）并发读写同一 tty。
    static constexpr quint16 MAX_READ_QTY = 125;

    void readHolding(quint16 addr, quint16 qty);
    // ★ K03：返回请求 ID（0 = 未进队列）。供上层超时后定向取消。
    quint32 writeRegister(quint16 addr, quint16 val);
    quint32 writeCoil(quint16 coil, bool on);

signals:
    void holdingRead(quint16 addr, const QVector<quint16>& values);
    // val = 从站**实际回显**的值（不是我们请求的值）。正常应相等；
    // 若主板把超范围的值夹到边界后再回显，这里传的就是夹紧后的值 —— 上层要能看出来。
    void writeOk(quint16 addr, quint16 val, bool isCoil);
    // 写请求失败（超时/异常码/链路未连接/队列溢出/残缺帧）——与读失败分开，
    // 界面要给用户明确回执；exceptionCode 口径见文件顶部 ModbusErrCode。
    void writeFailed(quint16 addr, quint16 val, bool isCoil, int exceptionCode, const QString& why);
    // exceptionCode 口径见文件顶部 ModbusErrCode：>=0 从站异常码；-1 超时/无应答；
    //   -3 队列溢出（从站积压 ≠ 链路断）；-4 残缺异常帧（不计断链）。
    void requestFailed(quint16 addr, int exceptionCode, const QString& why);
    void linkChanged(bool up);

private:
    // ★ 第二轮审计 K03 / R2-F-03（2026-12-12）：加**请求 ID**。
    //   原来 `Req{fc,addr,arg}` 没有身份，队列里的请求无法定向取消 ——
    //   屏侧二次超时只能把 Pending 摘掉，而主站队列里那一帧稍后仍会被 pump()
    //   发出并执行：用户看到"失败"却又按一次，柜内实际动了两次。
    //   加 id 之后，"取消排队请求"才是一个可以实现的语义（见 cancelQueuedWrite）。
    struct Req {
        quint8  fc;
        quint16 addr;
        quint16 arg;
        quint32 id;      // 单调递增，0 = 未登记（内部读请求可用 0）
    };

    void enqueue(const Req& r);
    void pump();
    void bindTransport(ModbusTransport* t);    // 换传输层：解绑旧的、接上新的
    void finish(const QString& why, int exceptionCode);
    void failReq(const Req& r, int exceptionCode, const QString& why);   // 读/写统一出口
    void failInFlight(const QString& why);   // 断链时把在途+排队请求立刻判失败
    void onPdu(const QByteArray& pdu);
    void onTimeout();

    ModbusTransport*    m_tr  = nullptr;      // 当前生效的传输层（不持有所有权，父对象是自己）
    ModbusTcpTransport* m_tcp = nullptr;
    ModbusRtuTransport* m_rtu = nullptr;
    QString m_trName = QStringLiteral("TCP");
    QQueue<Req> m_queue;
    Req  m_cur{0, 0, 0, 0};
    bool m_hasCur  = false;
    bool m_linkUp  = false;
    bool m_linkDead = false;   // ★ K33：致命故障后为 true，直到链路重新建立
    // 本笔请求是否已给过接收侧一次"补偿让路"（见 onTimeout）。发新请求时复位。
    bool m_graceUsed = false;
    int  m_timeoutMs = 500;
    int  m_curTimeoutMs = 500; // ★ G-053：本次在途请求实际生效的超时（>60 字读按 2 倍）
    int  m_statOk = 0, m_statTimeout = 0, m_statExc = 0, m_statLate = 0;
    int  m_statOverflow = 0;   // ★ G-052：队列溢出被拒的请求数（不计断链）
    int  m_statCanceled = 0;   // ★ K03：从队列里成功撤下的未发出写请求数
    // ★ K03：写请求 ID 发生器（单调递增，跳过 0）。
    quint32 m_nextReqId = 1;
    // ★ G-007（2026-12-09）：异常码细分计数。0x06=从站忙、0x04=设备故障，
    //   两者语义未定（Q1~Q11 待主板方回复），单独计数才能把"主板忙/设备故障"
    //   与普通非法地址/非法值（0x02/0x03）区分开，避免联调期把参数问题误诊成设备故障。
    int  m_statExcBusy = 0;
    int  m_statExcFault = 0;
    int  m_statMalformed = 0;  // ★ G-131：残缺异常帧（计入异常，不计超时/断链）
    // 响应与在途请求对不上 → 丢弃这一帧、继续等真正的那一帧。
    // 与"判失败"是两回事：丢掉的可能只是一帧迟到的旧响应，当前请求还没回。
    bool rejectFrame(const QString& why);

    QTimer* m_to = nullptr;
};

// ------------------------------------------------------------ RTU 复用件
// 组帧用纯函数先写好，等板上装了 QtSerialPort 再补 transport 的 open/send。
quint16 modbusCrc16(const QByteArray& data);

// ------------------------------------------------------------ RTU 切帧（纯函数，可单测）
// 输入：一段"总线静默 3.5 字符"攒下来的字节流；unit=0 表示不校验从站地址。
// 输出：切出的帧 + 无法切帧次数 + 人话诊断（调用方原样打日志）。
// ★ 口径与旧 onFrameGap 完全一致，包括"坏帧即丢弃其后全部字节"这条保守策略
//   （宁可不认，也不从噪声里猜出一帧假数据）。
struct RtuFrame {
    int        len  = 0;      // 整帧字节数（含地址 + CRC2）
    quint8     addr = 0;
    QByteArray pdu;           // 去掉地址与 CRC
    int        rest = 0;      // 本帧之后还剩多少字节（诊断用）
};
struct RtuSplitResult {
    QVector<RtuFrame> frames;
    int     badCrc = 0;   // 无法切出帧的次数
    // ★ G-132（2026-12-10）：坏帧后"连带丢弃"的字节数。
    //   切帧策略是坏帧即丢其后全部字节（保守）；噪声下这会放大损失，
    //   所以把丢弃量单独量化，超阈值时提示总线质量，而不是只数坏帧次数。
    int     droppedBytes = 0;
    QStringList warnings;     // 每条一句，调用方原样输出
};
RtuSplitResult rtuSplitFrames(const QByteArray& buf, quint8 unit);
