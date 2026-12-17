#pragma once
#include <QObject>
#include <QPointer>
#include <QSqlDatabase>
#include <QVariantList>
#include <QVariantMap>
#include <QString>
#include <QVector>
#include <functional>

#include "worker_lifecycle.h"   // K26：后台任务的弱生命周期（与 FaceService/MediaStore 同一套）

class QThread;   // ★ G-104：后台任务线程（定义在 .cpp）
class QTimer;

// ============================================================
// 操作审计（落盘 · SQLite）
//
// 为什么单独一个库，不并进 HistoryStore：
//   ① 职责不同——HistoryStore 是测温时序聚合，审计是"谁在什么时候动了什么、成没成"；
//   ② 可靠性不同——审计要求"不丢、可导出、可单独备份"，不能因为历史库损坏一起丢；
//   ③ 现场取证时审计表要能整表导出交给运维，混在聚合表里没法交。
//
// 一条操作只落一条记录（终态才落）。设计上刻意不记中间态：
//   一次点击如果先"已下发"再"已生效"，日志里出现两条，追溯时会误以为操作了两次。
// ============================================================
class AuditLog : public QObject {
    Q_OBJECT
public:
    // 终态枚举。值会落库（稳定，不许改数字），新增只能往后加。
    enum Result {
        Ok       = 0,   // 已生效（状态位回读确认过了）
        Ack      = 1,   // 已下发（点表没有对应状态位，只能确认"主板应答了"）
        NoChange = 2,   // 主板应答了，但回读状态没变（可能被闭锁条件挡住）
        Fail     = 3,   // 未确认（超时 / 链路断开；执行状态未知，不能说成"没送达"）
        Reject   = 4,   // 主板拒写（收到异常码）
        Blocked  = 5    // 屏侧就拦下了（未认证 / 防连点 / 状态不明 / 点表无目标）
    };
    static QString resultKey(Result r);     // 落库用：ok/ack/nochange/fail/reject/blocked
    static QString resultText(Result r);    // 给人看的中文

    struct Rec {
        QString category;   // 控制 / 参数 / 系统 / 语音
        QString action;     // 挂牌、禁止合闸 投入、对时、语音音量+
        QString target;     // "0x05 coil=14" / "0x06 reg=0x000D"
        QString val;
        Result  result = Ack;
        QString reason;     // 失败 / 拒写 / 拦截的具体原因
        QString auth;       // face / password / none
        QString user;       // 人脸识别出的姓名（没有就空）
        QString src;        // ui / voice / selftest / modbus
    };

    explicit AuditLog(QObject* parent = nullptr);
    ~AuditLog() override;

    // allowRecover=false 只给内部重试用：损坏库改名失败（盘只读/无权限）时
    // 再递归一次就还是失败，无界递归会爆栈，所以只允许恢复一次。
    bool open(const QString& path = QString(), bool allowRecover = true);
    bool ready() const { return m_ready; }
    // ★ G-012（2026-12-09）：审计库可用性的显式状态。它不是 ready() 的补集 ——
    //   运行期写失败会让 ready 仍为 true 但降级：查得到库，新记录却落不进去。
    //   顶栏告警与自检红项都以此为准，避免"以为有审计、实际全丢"的追责真空期。
    // ★ G-141（2026-12-10）：degraded 还包含"启动期安全降级"——PRAGMA/DDL 未生效时
    //   库仍可读写，但掉电安全/索引不达预期。它不能因一次写成功就解除（与运行期
    //   写失败不同），所以单独存放在 m_schemaDegraded，二者取或对外报告。
    bool degraded() const { return m_degraded || m_schemaDegraded; }
    QString degradedReason() const {
        return m_degraded ? m_degradeReason : m_schemaReason;
    }
    QString dbPath() const { return m_path; }
    QString lastError() const { return m_err; }

    // 写一条（不 ready 时静默丢弃，绝不让审计失败影响主流程）
    void write(const Rec& r);

    // C++ 侧专用，不暴露给 QML（界面统计走 stats()）
    int count() const;
    // C++ 侧专用，不暴露给 QML（exportCsvEx 取行用）。
    // ★ G-061（2026-12-09）：区间按 epoch 做范围过滤（走 idx_op_epoch），ts 仅作显示列；
    //   fromIso/toIso 只给日期（10 字符）时按本地墙钟补全天边界（上界为半开）。
    QVariantList query(const QString& fromIso, const QString& toIso,
                       const QString& category = QString()) const;
    // C++ 侧专用：多回填"这次实际写了几条"。区间导出时全表条数 ≠ 文件行数，
    // 提示语若用 count() 会说谎（"已导出 28 条"而文件里只有 5 行）。
    // 不带 Q_INVOKABLE：int* 不在 Qt 元类型系统里，moc 不接受指针参数。
    QString exportCsvEx(const QString& fromIso, const QString& toIso, int* outCount);
    // K36：后台独立连接导出；完成后回对象线程交付路径/行数/错误。
    bool exportCsvAsync(const QString& fromIso, const QString& toIso,
                        const std::function<void(const QString&, int, const QString&)>& finished);
    // 库文件实际占用字节（含索引与空闲页）。C++ 侧专用，不暴露给 QML
    qint64 dbBytes() const;
    // ★ AuditLog 整个类都没有暴露给 QML（只有 AppCore / Theme 是 context property，
    //   界面走 AppCore.auditStats/exportAudit/clearAudit 包装），所以下面这些
    //   一律不带 Q_INVOKABLE —— 挂着只会让人以为 QML 能直接调。
    // 界面统计卡用：条数/占用/保留策略/最早最晚时间
    QVariantMap stats() const;
    // 整个清空（DELETE + VACUUM 压回最小）。返回删掉的条数。
    // ★ 只给"清掉测试/演示数据"用，必须二次确认：审计是事后追责的唯一凭据，
    //   正常运维场景绝不该点这个（保留策略是自动的，不需要人清）。
    int purgeAll();
    // ★ 第二轮审计 K36：独立连接后台清空。busy/终态只从 GUI 线程调用；
    //   finished(removed, error) 在主线程交付，removed=-1 表示失败。
    bool purgeAllAsync(const std::function<void(int, const QString&)>& finished);
    bool taskBusy() const { return m_taskBusy; }

    // ---- 保留策略：时间 + 体积「双闸」，哪个先到算哪个 ----
    // 只按时间判不够稳：万一语音指令用得很密、或哪儿出 bug 慢速循环下发，
    // 730 天 × 10 万条/天 = 10 GB，会把 eMMC 填满而没人发现。
    static const int    kRetentionDays = 730;                  // 2 年（电力现场追溯期）
    static const qint64 kMaxBytes      = 200LL * 1024 * 1024;  // 硬上限 200 MB（实测 139 B/行）
    int    retentionDays() const { return kRetentionDays; }
    qint64 maxBytes()      const { return kMaxBytes; }

    // C++ 侧专用，不暴露给 QML（保留策略由 maintain() 统一驱动）
    int purgeOlderThan(int days);
    // 超体积就从最老的开始删，直到压到上限以内（返回删掉的条数）。C++ 侧专用，不暴露给 QML
    int enforceSizeCap(qint64 maxBytes = kMaxBytes);
    // 双闸一起执行；删除量超过 15% 时补一次 VACUUM（DELETE 模式下删行不缩文件）
    int maintain(int days = kRetentionDays, qint64 maxBytes = kMaxBytes);
    // ★ G-104（2026-12-09）：维护/VACUUM 改后台线程执行（独立连接，不阻塞主线程）。
    //   VACUUM 是全库重写，200MB 库在 eMMC 上可到秒级；同步跑期间通信超时定时器
    //   全部停摆（必然误报"通信中断"+界面冻结）。同一时刻只允许一轮。
    void maintainAsync(int days = kRetentionDays, qint64 maxBytes = kMaxBytes);
    // C++ 侧专用，不暴露给 QML（清理后压实文件）
    bool vacuum();

signals:
    void appended();
    // ★ G-012（2026-12-09）：降级/恢复的状态跳变。只在跳变时发（首次写失败 / 写恢复），
    //   AppCore 接到后同步顶栏与自检，不做逐条失败刷屏。
    void healthChanged(bool healthy, const QString& why);

private:
    // ★ 2026-12-15：一个串行后台任务通道。worker 是**在后台线程里执行**的实体
    //   （旧签名 TaskConnection 只把 worker 当参数交给调用线程同步跑，
    //    QThread 空转 → 导出/清空仍卡 GUI，假异步）。
    //   ★ 可中断性与生命周期：worker 只收 WeakContext，绝不捕获裸 this ——
    //   析构先 detach()，此后 worker 的阶段检查（alive()）与结果回投（deliver）
    //   都会自行作废；导出还额外逐行查 isInterruptionRequested()。
    bool startTask(std::function<void(const worker_lifecycle::WeakContext&)> worker);
    void finishTask();
    static QString exportCsvOnConnection(QSqlDatabase db, const QString& path,
                                         const QString& fromIso, const QString& toIso,
                                         int* outCount, QString* error);
    QSqlDatabase db() const;
    void tryRecoverCorrupt(const QString& path);
    qint64 bytesUncached() const;
    int    execDelete(const QString& sql, int bindLimit);

    // 统计卡每 8 s 刷一次，而条数/占用/最早最晚在两次写入之间不会变 ——
    // 缓存到下一次写入或清理为止，省掉一轮 COUNT/MIN/MAX/page_count 查询。
    void invalidateStats() { m_statsValid = false; }
    mutable QVariantMap m_statsCache;
    mutable bool        m_statsValid = false;

    bool    m_ready = false;
    // ★ G-012（2026-12-09）：降级状态机。m_degraded = 审计记录落不进去
    //   （启动打不开，或运行期写失败）；m_degradeReason 是给人看的原因。
    bool    m_degraded = false;
    QString m_degradeReason;
    int     m_writeFailStreak = 0;      // 运行期连续写失败次数（恢复时清零）
    qint64  m_lastFailWarnAt  = 0;      // 上次降级后刷警告的时刻（60 s 节流）
    // ★ G-141：启动期 PRAGMA/DDL 未生效（掉电安全/索引降级）。库照常能用，
    //   但状态必须显式，且不随"写成功"解除。
    bool    m_schemaDegraded = false;
    QString m_schemaReason;
    // ★ 审计修复 B7：长导出/VACUUM 持锁超过 busy_timeout 时，主线程审计写入不能丢行。
    //   失败记录连同原始时间戳进入待补写队列，定时重试直到成功；成功后按原时间落库。
    struct PendingWrite { Rec rec; qint64 epoch = 0; QString ts; };
    QVector<PendingWrite> m_pendingWrites;
    QTimer* m_retryTimer = nullptr;
    void flushPendingWrites();
    void scheduleWriteRetry();
    QString m_path, m_err;
    // ★ G-104：后台维护线程（finished → deleteLater）。用 QPointer：对象被事件循环回收后
    //   指针自动变空，析构与 isRunning 守卫都不会再碰已释放的 QThread（裸指针会段错误）。
    QPointer<QThread> m_maintThread;
    // K36：导出/清空共用串行任务门禁。析构有界等待，避免线程继续访问本对象。
    QPointer<QThread> m_taskThread;
    bool m_taskBusy = false;
    // ★ K26 / 2026-12-15：任务线程的弱生命周期。析构先 detach()，
    //   此后 worker 的 alive() 检查与结果回投全部失效 —— 这是"等不到 3 秒就
    //   放弃等待"仍然安全的前提（此前 worker 捕获裸 this，超时即悬空）。
    worker_lifecycle::LifetimeGate m_lifecycle;
};
