#pragma once
// ============================================================
// AI 推理接口（人脸检测 / 安全帽 / 1:N 比对）
// ------------------------------------------------------------
// 取帧来源见 aivision.h（IPC 现在用、MIPI 以后换，只改那一层）。
// ★ 没有模型/没有 RKNN 时**如实标 sim**，绝不拿随机数冒充检测结果。
// 推理跑在独立线程 ai-infer；比对查库必须回主线程（SQLite 连接归属主线程）。
// ============================================================

#include <QObject>
#include <QImage>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

#include "helmet_state.h"   // ★ K24：安全帽四态（纯逻辑，可单测）

class QTimer;
class QThread;

// ============================================================
// 4) AI 推理接口：真机接 RKNN（人脸检测；比对/安全帽后续接）
//    取帧来源见 aivision.h（IPC 现在用、MIPI 以后换，只改那一层）
//    ★ 没有模型/没有 RKNN 时**如实标 sim**，绝不拿随机数冒充检测结果
// ============================================================
// ------------------------------------------------------------
// AI 后台任务：把「人脸检测 + 安全帽检测」搬出主线程
// ------------------------------------------------------------
// 为什么必须搬：这两个模型一轮约 290 ms，跑在主线程的 QTimer 里就会把整条事件循环按住。
// Modbus 的接收通知（QSocketNotifier）和超时定时器都在那条循环上 ——
// 2026-11-02 实测：AI 每 2 秒冷抓一路 RTSP（1~2 s），配置区轮询 100% 超时，界面显示"通信中断"，
// 而裸串口测主板 12 ms 就回。
//
// 线程安全前提：AiVision::detectFaces / detectHelmet **每次调用自己 rknn_init + rknn_destroy**，
// 不共享 context（见 aivision.cpp），所以只在这一个后台线程里调就没有并发问题。
// 更正（2026-12-09，G-115）：上句"每次调用自己 rknn_init + rknn_destroy"是旧口径。
//   权威实现见 aivision.cpp：每线程 thread_local 常驻 ctx（首次 init 后复用），
//   进程内不重复 init/destroy，thread_local 析构在线程退出时 rknn_destroy。
//   "不共享 ctx" 的纪律不变（ctx 非线程安全），只是改为每线程常驻而非每帧重建。
// 取帧仍留在主线程（VideoView::currentFrame 是内存拷贝、预热帧是读小文件），
// 因为 VideoView 是 QObject，跨线程访问不安全。
class InferenceTask : public QObject {
    Q_OBJECT
public slots:
    // 只做推理，不碰任何 UI；frame 由主线程拷进来（QImage 隐式共享，跨线程安全）。
    // wantCompare=true 时才额外跑 SFace 出 128 维特征（约几百毫秒），
    // 例行检测不跑 —— 这也正是「方案 A」：平时只检测+安全帽，点「立即检测」才比对。
    void process(const QImage &frame, bool wantCompare);
signals:
    // embedding 为空 = 本轮没做比对（没要求 / 没检出脸 / 提特征失败）
    void done(int faceCount, double best, const QVariantList &boxes,
              int helmetOk, int helmetNo, qint64 ms, const QVariantList &embedding);
};

class InferenceManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool    available  READ available  NOTIFY stateChanged)  // RKNN + 模型都就绪
    // ★ 第二轮审计 K23（2026-12-12）：两个模型各自可用。原来的 available 是
    //   构造时算一次的**总闸**，任一模型首次加载失败就把整条推理链永久关掉
    //   （runFrame 里 `if (!m_available) return;` 早退），底层 AiVision 的退避重试
    //   永远不可达 —— 现场表现是"AI 一直不工作，重启才好"。
    Q_PROPERTY(bool    faceAvailable   READ faceAvailable   NOTIFY stateChanged)
    Q_PROPERTY(bool    helmetAvailable READ helmetAvailable NOTIFY stateChanged)
    Q_PROPERTY(QString sourceDesc READ sourceDesc NOTIFY stateChanged)  // "IPC 通道1" / "/dev/video0"
    Q_PROPERTY(int     faceCount  READ faceCount  NOTIFY resultChanged)
    Q_PROPERTY(double  bestScore  READ bestScore  NOTIFY resultChanged)
    Q_PROPERTY(bool    sim        READ sim        NOTIFY resultChanged) // true = 随机数（假的）
    Q_PROPERTY(QString lastInfo   READ lastInfo   NOTIFY resultChanged) // "12:03:41 · 42 ms · 1 张脸"
    // 安全帽（YOLOX-nano）：戴了 / 没戴 的数量。模型是 2 类（0=helmet 1=head）
    Q_PROPERTY(int     helmetOk   READ helmetOk   NOTIFY resultChanged)
    Q_PROPERTY(int     helmetNo   READ helmetNo   NOTIFY resultChanged)
    // ★ 2026-12-10：未戴安全帽的**告警态**（已防抖）。helmetNo 是原始计数、每 5 秒
    //   会被刷新，告警要能挂住 —— 否则现场看到的是每 5 秒闪一次。顶栏告警读这个。
    Q_PROPERTY(bool    helmetViolation READ helmetViolation NOTIFY helmetViolationChanged)
    // ★ 第二轮审计 K24（2026-12-12）：安全帽的**显式四态**。
    //   原来只有 helmetNo(计数) 与 helmetViolation(防抖告警) 两个布尔式量，
    //   "模型没加载 / 取不到帧 / 推理失败" 全都表现为 helmetNo=0 → 看起来"没人未戴"，
    //   高风险动作照常放行（fail-open）。现场代价方向是反的：
    //   把"不知道"当"没违规"会让人不戴帽进柜；把"已知违规"多拦几次有
    //   password_override 兜底。所以未知必须按风险侧处理。
    Q_PROPERTY(int     helmetState READ helmetStateInt NOTIFY helmetStateChanged)
    Q_PROPERTY(QString helmetStateText READ helmetStateText NOTIFY helmetStateChanged)
    // ★ 调试用（正式产品要删的那块 UI 的数据源）：与本地人脸库 1:N 比对的结果
    Q_PROPERTY(QString compareInfo READ compareInfo NOTIFY resultChanged)
public:
    explicit InferenceManager(QObject* parent = nullptr);
    ~InferenceManager() override;

    bool    available()  const { return m_available; }
    // ★ K23：分模型可用性（任一可用就算"这一路在工作"，不再一刀切）
    bool    faceAvailable()   const { return m_faceAvail; }
    bool    helmetAvailable() const { return m_helmetAvail; }
    QString sourceDesc() const { return m_sourceDesc; }
    int     faceCount()  const { return m_faces; }
    double  bestScore()  const { return m_best; }
    bool    sim()        const { return m_sim; }
    QString lastInfo()   const { return m_info; }
    int     helmetOk()   const { return m_helmetOk; }
    // 违规锁存期间显示最近一次真实违规人数，不把瞬时 0 人拼成“未戴 0 人”。
    int     helmetNo()   const {
        return helmet_state::visibleViolationCount(m_helmetViolation, m_helmetViolationNo, m_helmetNo);
    }
    bool    helmetViolation() const { return m_helmetViolation; }
    // ★ K24：四态（0=Unknown 1=Compliant 2=Violation 3=Fault）与中文名。
    int     helmetStateInt() const { return int(m_helmetState); }
    QString helmetStateText() const { return QString::fromUtf8(helmet_state::text(m_helmetState)); }
    helmet_state::State helmetState() const { return m_helmetState; }
    // ★ K24：高风险动作是否必须拦住（Violation / Unknown / Fault 都拦）。
    //   AppCore::executeAuth 用它取代原来的 `helmetViolation()` 判据。
    bool    helmetMustBlock() const { return helmet_state::mustBlock(m_helmetState); }
    QString compareInfo() const { return m_compareInfo; }

    // 上次成功推理距今多少秒（-1 = 从没跑过）。自检用。
    // 为什么需要它：AI 最典型的故障是"界面照旧、其实早就不出结果了"
    // （模型加载失败、取帧一直空、推理线程卡住），只有"多久没出结果"能暴露。
    int     lastRunAgeSec() const;

    // 比对回调：后台只出 128 维特征，**查库必须回主线程**（SQLite 连接归属主线程）。
    // 由 AppCore 构造时注入 SubsystemModel::compareEmbedding。
    void setCompareHook(std::function<QVariantMap(const QVariantList&)> fn) { m_compareHook = std::move(fn); }

public slots:
    void runFrame(bool wantCompare = false);
    void start();
    void stop();
    Q_INVOKABLE void detectNow();     // 界面「立即检测」
signals:
    void resultReady(const QVariantMap& r);
    void stateChanged();
    void resultChanged();
    void helmetViolationChanged();
    void helmetStateChanged();   // ★ K24：四态变化（含进入 Fault）    // 主线程 → 后台线程：请算这一帧（wantCompare 决定要不要顺带跑 SFace）
    void requestProcess(const QImage &frame, bool wantCompare);
private slots:
    void onTaskDone(int faceCount, double best, const QVariantList &boxes,
                    int helmetOk, int helmetNo, qint64 ms, const QVariantList &embedding);
private:
    // 取不到帧时 onTaskDone 不跑，告警要靠它按时消退（否则摄像头一断就永远挂着）
    void expireHelmetViolation();

public:
    // ★ 第二轮审计 K23（2026-12-12）：模型重试退避的**纯函数**，供单测断言。
    //   区间 30s → 60s → 120s → 240s → 封顶 300s。failCount<=0 视为"刚失败一次"。
    //   放 public 只是为了让测试能直接调，业务代码只走 probeXxxModel()。
    static qint64 modelRetryDelayMs(int failCount);

private:
    // ★ K23：模型可用性探活（按模型各自退避）。
    //   返回"本轮是否值得尝试"。失败后按 30s→60s→120s… 上限 5 分钟退避，
    //   成功则立刻清零重试计数 —— 这样"模型文件晚到/被替换/上次 init 偶发失败"
    //   都能在不重启进程的情况下自己恢复。
    bool    probeFaceModel();
    bool    probeHelmetModel();

    QTimer* m_timer = nullptr;
    QThread* m_thread = nullptr;      // 推理线程（只此一条）
    InferenceTask* m_task = nullptr;  // 活在上面那条线程里
    bool     m_busy = false;          // 后台还没算完 → 本轮跳过，不排队积压
    // ★ K23：分模型可用性与退避状态
    bool     m_faceAvail   = false;
    bool     m_helmetAvail = false;
    int      m_faceFailCnt   = 0;     // 连续失败次数（成功清零）
    int      m_helmetFailCnt = 0;
    qint64   m_faceNextTryAt   = 0;   // 下一次允许重试的时刻（ms）
    qint64   m_helmetNextTryAt = 0;
    bool     m_curWantCompare = false;// 当前这一轮要不要比对（回填文案时区分"没人"和"没要求"）
    QString  m_compareInfo;           // "命中 张三 0.62" / "未命中（最高 0.31 < 0.363）"
    std::function<QVariantMap(const QVariantList&)> m_compareHook;
    bool    m_available  = false;
    QString m_sourceDesc;
    int     m_faces  = 0;
    double  m_best   = 0.0;
    bool    m_sim    = true;
    QString m_info;
    int     m_helmetOk = 0;
    int     m_helmetNo = 0;
    // ★ 2026-12-10：安全帽告警防抖（参数见 .cpp 的 kHelmetStreakNeed / kHelmetHoldMs）
    int     m_helmetNoStreak    = 0;   // 连续检出未戴的次数
    bool    m_helmetViolation   = false;
    qint64  m_helmetViolationAt = 0;   // 最近一次检出未戴的时刻
    int     m_helmetViolationNo = 0;    // 锁存告警对应的真实人数
    // ★ 第二轮审计 K24（2026-12-12）：显式四态。初值 Unknown（还没跑过一轮），
    //   不是 false/"没人未戴" —— 那正是 fail-open 的起点。
    helmet_state::State m_helmetState = helmet_state::State::Unknown;
    void updateHelmetState();          // 由 onTaskDone / 取帧失败路径调用
    qint64  m_lastRunMs = 0;          // 上次推理成功的时刻（自检看"多久没出结果"）
};
