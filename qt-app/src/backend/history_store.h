#pragma once
// ============================================================
// 温度历史库（SQLite）
// ------------------------------------------------------------
// 点表里没有任何"温度历史"寄存器 —— 按天 30 天 / 按月 3 月必须屏侧自建。
// 策略：1s 采样先进内存，**按分钟聚合**后一次事务写 minute；raw 只留 10 秒
// 降采样（事故回溯用），跨日/跨月由 minute 聚合到 day/month。
// minute 保留 90 天，day 400 天，month 60 月。
//
// ★ 为什么批量（2026-11-02）：原来每秒每个测点一次独立 INSERT + 自动提交，
//   12 点就是每秒 12 次 fsync，既伤 eMMC 也在主线程上抖。现在一分钟一次事务。
// ★ 2026-12-09 G-024：12 点 × 1Hz 日约 106 万行，eMMC 写放大 10~30 倍。
//   改为只落 10 秒降采样 raw（日约 10.4 万行，-90%），minute 聚合直接来自
//   1Hz 内存样本（min/max/avg 精度不降）。raw 仍保留 2 天供事故回溯。
// ============================================================

#include <QObject>
#include <QString>
#include <QHash>
#include <QSet>
#include <QVariantList>
#include <QVector>

// ============================================================
class HistoryStore : public QObject {
    Q_OBJECT
public:
    explicit HistoryStore(QObject* parent = nullptr);
    // 退出前把还没落盘的采样刷进库，别把最后不到一分钟的数据带进坟墓
    ~HistoryStore() override;
    // 新库首次创建时要不要灌 30 天演示曲线。
    // ★ 只有 Mock 数据源才该灌：真机接上后灌假曲线，运维会以为柜子真有 30 天记录。
    //   由 AppCore 装配时按 ModbusManager::enabled() 决定（默认关）。
    void setSeedDemo(bool on) { m_seedDemo = on; }
    bool open(const QString& path = QString());
    bool ready() const { return m_ready; }

// ★ R2-A-24：本对象不再作为 QML 宽对象暴露，全部收为普通 C++ 接口。
//   QML 只通过 AppCore.history（HistoryView）查询 daily/monthly；采样由 AppCore
//   驱动层调用，CSV 导出走 SubsystemModel 的后台台账，不开放同步写盘入口。
public:
    void sample(int pointId, double temp);                 // 1s 轮询调用（驱动层）
    QVariantList daily(int pointId, int days);             // 按天聚合（最近 N 天）
    QVariantList monthly(int pointId, int months);         // 按月聚合（最近 N 月）
    QString      exportCsv(int pointId, int days);         // C++ 兼容入口；QML 不可达
    // ★ 2026-12-09：后台线程专用（QtConcurrent）。
    //   Qt 的 SQLite 连接不能跨线程，所以这里用独立连接（按线程 id 起名），
    //   导出完立刻 close + removeDatabase。主线程请用 exportCsv()。
    QString      exportCsvThreadSafe(int pointId, int days);
    // ★ 2026-12-09 / 审计 G-010：给后台任务的静态入口 —— 只吃库文件路径的**值拷贝**，
    //   不碰 HistoryStore 对象本身。后台任务与对象生命周期从此解耦：
    //   任务对象构造后即使 HistoryStore 先被析构，也没有任何成员访问可落到已释放内存。
    static QString exportCsvThreadSafe(const QString& dbPath, int pointId, int days);
    QString      dbPath() const { return m_path; }
    int          sampleCount() const { return m_pending; }
    // ★ G-060（2026-12-09）：累计"因退出/flush 失败或缓冲上限"而丢失的 raw 条数。
    qint64       lostSamples() const { return m_lostSamples; }
private:
    // CSV 落盘（主线程/后台线程共用的纯函数，不碰数据库连接）
    // ★ 2026-12-09 / G-010：static —— 只依赖 rows + 文件系统，不读任何成员
    static QString writeHistoryCsv(const QVariantList& rows, int pointId, int days);
    QString  m_path;          // 打开时的库文件路径（后台导出用独立连接）
    void rollupMinute();      // 上一分钟内存聚合 → minute 表
public:
    // ★ 第二轮审计 K37（2026-12-12）：rollupMinute 的返回语义必须是明确的
    //   成功/失败 —— 原实现是 void，调用方 sample() 里不管成没成都接着
    //   m_acc.clear()，于是"提交失败"和"写成功"在调用点长得一模一样。
    //   现在返回 true = 已落库、可以清；false = 已转入重试槽。
    //   供测试与诊断直接调用；正常路径由 sample() 内部调无参版本。
    bool rollupMinuteChecked();
    // ★ 审计修复 B3：补算 minute 有数据但 day/month 缺失的聚合（open 时自动调用，也供测试/诊断调用）。
    void catchUpAggregates();
private:
    // ★ K37：把 m_acc 挪到重试槽（按分钟键保存，下一轮幂等重写）。
    void moveAccToRetry();
    // ★ 审计修复 B3：返回是否落库成功；失败由调用方记入重试集，下一分钟边界重试。
    //   参数化日期/月份，支持启动时补算断电期间缺失的历史聚合。
    bool rollupDay(const QString& day);     // 指定日 → day 表（由 minute 聚合）
    bool rollupMonth(const QString& mo);    // 指定月 → month 表（由 day 聚合）
    void retryFailedAggregates();           // 重试上次失败的日/月聚合
    void prune();             // 过期数据清理
    void flushPending();      // raw 降采样缓冲 → raw（一个事务）
    struct Sample { qint64 ts; int point; double temp; };
    struct MinuteAcc { double tmax = 0; double tmin = 0; double sum = 0; int n = 0; };
    QVector<Sample> m_buf;     // 待落盘 raw 降采样（满一分钟或退出时 flush）
    QHash<int, MinuteAcc> m_acc;      // 当前分钟的 1Hz 聚合（min/max/sum/count）
    QHash<int, qint64>    m_rawLast;  // 每个点上次落 raw 的秒级时间戳（10s 降采样）
    bool m_ready = false;
    int  m_pending = 0;
    qint64 m_lostSamples = 0;  // ★ G-060：累计丢失 raw 条数（退出/flush 失败/上限丢弃）
    bool m_seedDemo = false;   // 默认不灌演示数据（真机安全默认）
    qint64 m_lastMinute = 0;
    // ★ 审计修复 C3：按距上次清理的经过时间触发 prune，不再依赖整点恰好有采样。
    qint64 m_lastPruneSec = 0;
    // ★ 第二轮审计 K37（2026-12-12）：分钟聚合的"待重试槽"。
    //   提交失败时把那一分钟整批挪到这里（连同它的分钟键），而不是留在 m_acc
    //   里跟下一分钟的样本混成一条 —— 那会把 min/max/avg 全算错。
    //   下一轮 rollupMinute() 先幂等补写它，再处理新的 m_acc。
    QHash<int, MinuteAcc> m_retryAcc;
    qint64 m_retryMinute = 0;
    QString m_lastDay, m_lastMonth;
    // ★ 审计修复 B3：失败待重试的日/月聚合键（跨日写失败或断电补算失败后，下一分钟边界重试）。
    QSet<QString> m_retryDays;
    QSet<QString> m_retryMonths;
    // 兜底聚合缓存：day/month 表还没攒出来时，daily/monthly 要现扫 minute 表聚合。
    // 数据页首屏（Trend 一次拉 3 个测点）和来回切页会重复触发同一次重扫 ——
    // 同一分钟内 minute 数据不变，结果可以复用。每次 rollupMinute 写进新的一分钟
    // 就清空，保证下一分钟自动重算。键 = "D<point>_<days>" / "M<point>_<months>"。
    QHash<QString, QVariantList> m_seriesCache;
};
