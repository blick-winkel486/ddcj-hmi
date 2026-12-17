// ============================================================
// 温度历史库（SQLite）实现
// ============================================================

#include "history_store.h"
#include "backend_util.h"      // uiExportDir()
#include "point_table.h"       // kPointTags（CSV 表头用）
#include "txn_finish.h"        // ★ K37：commit 失败判据（纯逻辑，可单测）

#include <QCoreApplication>
#include <QThread>              // 后台导出按线程 id 起独立连接名
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QMap>
#include <QStringList>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTextStream>
#ifdef Q_OS_WIN
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {
// ★ G-138（2026-12-10）：schema 版本。v1 = 当前结构（raw/minute/day/month +
//   idx_raw_ts / idx_minute_point）。旧库无 user_version（=0）由下面一次性迁移登记。
constexpr int kSchemaVersion = 1;
const char* const kHistConn = "ddcj_hist";

// ★ 2026-12-09 / 审计 G-009：minute 表"按天兜底聚合"只此一份实现 ——
//   主线程 daily() 与后台导出 exportCsvThreadSafe() 共用，避免同一段 SQL 两条路径再漂移。
//   必须带 m>=sinceMin 下界：无下界时单点会把 minute 保留的 90 天全量（约 13 万行）
//   聚合完再 LIMIT，既慢又拉长 G-008 的读写冲突窗口；带上界还能吃到
//   idx_minute_point 的 (point, m) 索引边界。口径与原 daily() 完全一致：
//   sinceMin = 当前分钟 - days*1440。
QVariantList minuteDailyBuckets(const QSqlDatabase& db, int pointId, int days)
{
    QVariantList out;
    const qint64 sinceMin = QDateTime::currentSecsSinceEpoch() / 60 - qint64(days) * 1440;
    QSqlQuery q(db);
    q.prepare("SELECT strftime('%Y-%m-%d', m*60,'unixepoch','localtime'),"
              " MAX(tmax), MIN(tmin), AVG(tavg) FROM minute WHERE point=? AND m>=?"
              " GROUP BY 1 ORDER BY 1 DESC LIMIT ?");
    q.addBindValue(pointId); q.addBindValue(sinceMin); q.addBindValue(days);
    if (q.exec()) while (q.next())
        out.prepend(QVariantMap{{"label", q.value(0).toString().mid(5)},
                                {"max", q.value(1).toDouble()},
                                {"min", q.value(2).toDouble()},
                                {"avg", q.value(3).toDouble()}});
    return out;
}
}  // namespace

// ============================================================
// 1) 温度历史库（SQLite）
//    点表无历史寄存器 → 屏侧自建：1s 采 raw，整分钟聚合 minute，
//    跨日/跨月再聚合到 day/month；读取走 day/month，minute 兜底。
// ============================================================
HistoryStore::HistoryStore(QObject* parent) : QObject(parent) {}

HistoryStore::~HistoryStore()
{
    // ★ 2026-12-09 G-024：退出前补写当前分钟聚合，别把最后不到一分钟的 min/max 带进坟墓。
    rollupMinute();
    flushPending();
    // ★ G-060（2026-12-09）：退出收尾的丢失量必须可观测。flush 失败/主连接已关时
    //   缓冲随析构释放，库里不留任何痕迹 —— 这里最后一条日志给出"这次退出丢了多少"，
    //   并用累计计数把"systemd 频繁重启 → 每次丢一截"的频率暴露出来。
    if (!m_buf.isEmpty()) {
        m_lostSamples += m_buf.size();
        qWarning() << "[历史库] 退出时仍有" << m_buf.size()
                   << "条 raw 未落库（本次丢失），累计丢失" << m_lostSamples << "条";
        m_buf.clear();
    }
    // ★ G-181（2026-12-10）：与 AuditLog 析构同口径，显式 close + removeDatabase。
    //   不 remove 的话连接名会残留在 Qt 连接表里，同一进程重新 open 历史库时
    //   removeDatabase 前仍有活动连接，Qt 会报 "connection is still in use"，
    //   退出顺序不明确时库句柄也不会及时归还。
    if (QSqlDatabase::contains(kHistConn)) {
        {
            QSqlDatabase db = QSqlDatabase::database(kHistConn, false);
            if (db.isOpen()) db.close();
        }
        QSqlDatabase::removeDatabase(kHistConn);
    }
}

bool HistoryStore::open(const QString& path) {
    QString p = path;
    if (p.isEmpty()) {
        // ★ G-056（2026-12-09）：默认库路径迁入 <app>/data/history/ —— 与审计库
        //   （data/audit）、导出（data/export）同一"数据面"口径。运维按 README 备份
        //   /root/qt-app/data/ 就能连历史库一起拿到，不用再记 ~/.local/share 那个位置。
        const QString dir = QCoreApplication::applicationDirPath()
                            + QStringLiteral("/data/history");
        QDir().mkpath(dir);
        p = dir + QStringLiteral("/history.db");
        // 旧版默认库在 AppLocalDataLocation（ddcj_history.db）。启动时探测一次：
        // 新路径还没有库、旧库存在 → 复制过来。只复制不删除旧库 —— 搬迁失败/新库
        // 损坏时现场还能人工从旧文件恢复，绝不能因为一次迁移把历史数据弄丢。
        const QString legacyBase =
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!legacyBase.isEmpty()) {
            const QString legacy = legacyBase + QStringLiteral("/ddcj_history.db");
            if (QFileInfo::exists(legacy) && !QFileInfo::exists(p)) {
                if (QFile::copy(legacy, p))
                    qInfo() << "[历史库] 已从旧路径迁移:" << legacy << "->" << p;
                else
                    qWarning() << "[历史库] 旧库迁移失败（旧库保留，可人工恢复）:"
                               << legacy << "->" << p;
            }
        }
    }
    m_path = p;               // 记下来：后台导出要用同一文件开独立连接
    // ★ G-058（2026-12-09）：fresh 改看"open 前库文件是否存在"，不再拿 day 表空判断 ——
    //   day 只在跨日 rollupDay 时写入，运行第一天里任何一次进程重启都会看到 day 空，
    //   被误判"新库"并重灌 30 天演示曲线（Mock 场景），日志也与事实不符。
    //   保留损坏/空库重建语义：文件被删/搬走后再启动 = 文件不存在 = fresh。
    //   必须在 open 之前取：open 会立刻创建空库文件。
    const bool dbFresh = !QFileInfo::exists(p);
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", kHistConn);
    db.setDatabaseName(p);
    if (!db.open()) {
        qWarning() << "[历史库] 打开失败:" << db.lastError().text();
        return false;
    }
    // ★ 2026-12-09 / 审计 G-008：并发窗口来自"后台导出在独立连接上读"与
    //   "主线程跨分钟写事务（flushPending / rollupMinute）"。Qt 的 QSQLITE 驱动
    //   不设 busy_timeout（SQLite 默认 0），锁冲突立即返回 SQLITE_BUSY → 写事务失败。
    //   这里显式 3000ms：写事务等锁最多 3 秒，而不是一撞锁就整批失败。
    //   ★ 不用 WAL：断电一致性与既有"损坏库重建"恢复路径都没评估过，
    //   本次只把"锁冲突立即失败"改成"等待锁最多 3s"，方向显式化。
    //   journal_mode 显式写 DELETE（默认值，写出来便于日后核对，别让行为靠默认值）。
    {
        QSqlQuery pragma(db);
        if (!pragma.exec(QStringLiteral("PRAGMA busy_timeout=3000")))
            qWarning() << "[历史库] busy_timeout 设置失败:" << pragma.lastError().text();
        if (!pragma.exec(QStringLiteral("PRAGMA journal_mode=DELETE")))
            qWarning() << "[历史库] journal_mode 设置失败:" << pragma.lastError().text();
        // ★ G-057（2026-12-09）：synchronous 显式写 FULL。"掉电最多丢 1 分钟"
        //   是本库对外承诺，不能建立在 SQLite 编译默认值上（部分嵌入式发行版默认
        //   NORMAL，掉电可能丢最近若干事务）。FULL = 每个提交 fsync 一次；历史库
        //   写入已由 G-024 降采样（每点每分钟 1 条 + 分钟级聚合），写放大可接受。
        if (!pragma.exec(QStringLiteral("PRAGMA synchronous=FULL")))
            qWarning() << "[历史库] synchronous 设置失败:" << pragma.lastError().text();
    }
    QSqlQuery q(db);
    const char* ddl[] = {
        "CREATE TABLE IF NOT EXISTS raw("
        " ts INTEGER NOT NULL, point INTEGER NOT NULL, temp REAL NOT NULL)",
        "CREATE INDEX IF NOT EXISTS idx_raw_ts ON raw(ts)",
        "CREATE TABLE IF NOT EXISTS minute("
        " m INTEGER NOT NULL, point INTEGER NOT NULL,"
        " tmax REAL, tmin REAL, tavg REAL, n INTEGER, PRIMARY KEY(m, point))",
        // ★ 2026-12-09：主键是 (m,point)，"取某个测点"只能按 m 扫全表。
        //   daily/monthly 兜底聚合按 point 取数（金额可观：minute 留 90 天），
        //   补一条 point 前缀索引，让 WHERE point=? 走索引而不是全表扫。
        "CREATE INDEX IF NOT EXISTS idx_minute_point ON minute(point, m)",
        "CREATE TABLE IF NOT EXISTS day("
        " d TEXT NOT NULL, point INTEGER NOT NULL,"
        " tmax REAL, tmin REAL, tavg REAL, n INTEGER, PRIMARY KEY(d, point))",
        "CREATE TABLE IF NOT EXISTS month("
        " mo TEXT NOT NULL, point INTEGER NOT NULL,"
        " tmax REAL, tmin REAL, tavg REAL, n INTEGER, PRIMARY KEY(mo, point))"
    };
    bool fresh = dbFresh;    // ★ G-058：新库判定改用文件存在性（不再用 day 表空）
    for (const char* s : ddl) if (!q.exec(s)) qWarning() << "[历史库] DDL 失败:" << q.lastError().text();
    // ★ G-138（2026-12-10）：启用 PRAGMA user_version。v0（旧库/新库）→ v1 一次性迁移；
    //   v1 结构就是上面的 DDL（旧库缺的 idx_minute_point 已由 CREATE INDEX IF NOT
    //   EXISTS 补齐）。以后改表结构必须升版本并在下面按版本分支迁移，不再"看表猜版本"。
    {
        QSqlQuery ver(db);
        int schemaVer = 0;
        if (ver.exec(QStringLiteral("PRAGMA user_version")) && ver.next())
            schemaVer = ver.value(0).toInt();
        if (schemaVer < kSchemaVersion) {
            if (!ver.exec(QStringLiteral("PRAGMA user_version=%1").arg(kSchemaVersion))) {
                qWarning() << "[历史库] schema 版本写入失败:" << ver.lastError().text();
            } else {
                qInfo() << "[历史库] schema 版本" << schemaVer << "→" << kSchemaVersion
                        << "（已登记 user_version）";
            }
        } else if (schemaVer > kSchemaVersion) {
            // 旧程序打开新库：结构可能多列/改语义，按当前查询只读兼容运行并明确留痕。
            qWarning() << "[历史库] schema 版本" << schemaVer
                       << "高于本程序支持的" << kSchemaVersion << "，按当前结构兼容运行";
        }
    }
    m_ready = true;
    m_pending = 0;
    m_lastMinute = QDateTime::currentSecsSinceEpoch() / 60;
    m_lastDay  = QDateTime::currentDateTime().date().toString("yyyy-MM-dd");
    m_lastMonth = m_lastDay.left(7);
    if (fresh && m_seedDemo) {
        // ---- Mock 种子：只在 Mock 数据源下灌 30 天 / 3 月演示数据 ----
        // ★ 2026-10-28：原来无条件灌。真机接上后新库照样长出 30 天曲线，
        //   运维打开"温度历史"会以为柜子真有这些记录 —— 和"录像已存 eMMC"
        //   是同一类谎。现在由 AppCore 按数据源决定（见 setSeedDemo）。
        // 720 条逐条 autocommit 在 eMMC 上就是 720 次 fsync，首启能卡好几秒
        db.transaction();
        QSqlQuery ins(db);
        ins.prepare("INSERT OR REPLACE INTO day(d,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
        for (int d = 30; d >= 1; --d) {
            const QString day = QDateTime::currentDateTime().date().addDays(-d).toString("yyyy-MM-dd");
            for (int pt = 1; pt <= 12; ++pt) {
                const double base = 38.0 + pt * 0.7 + ((d * 7 + pt * 3) % 9) * 0.6;
                ins.addBindValue(day); ins.addBindValue(pt);
                ins.addBindValue(base + 4.5); ins.addBindValue(base - 3.0);
                ins.addBindValue(base + 0.4); ins.addBindValue(1440);
                ins.exec();
            }
        }
        QSqlQuery ins2(db);
        ins2.prepare("INSERT OR REPLACE INTO month(mo,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
        for (int m = 3; m >= 1; --m) {
            const QString mo = QDateTime::currentDateTime().date().addMonths(-m).toString("yyyy-MM");
            for (int pt = 1; pt <= 12; ++pt) {
                const double base = 37.0 + pt * 0.8 + m * 1.2;
                ins2.addBindValue(mo); ins2.addBindValue(pt);
                ins2.addBindValue(base + 6.0); ins2.addBindValue(base - 4.0);
                ins2.addBindValue(base); ins2.addBindValue(43200);
                ins2.exec();
            }
        }
        // ★ K37：演示数据灌库同样是事务，commit 失败不能报"已灌入"。
        if (!db.commit()) {
            qWarning() << "[历史库] Mock 演示曲线提交失败:" << db.lastError().text();
            db.rollback();
        } else {
            qInfo() << "[历史库] Mock 模式新库，灌入 30 天演示曲线:" << p;
        }
    } else if (fresh) {
        qInfo() << "[历史库] 新建空库（真机模式不灌演示数据）:" << p;
    } else {
        qInfo() << "[历史库] 已打开:" << p;
    }
    // ★ 审计修复 B3：断电/进程停止跨日、跨月时不会有人调用 rollupDay/rollupMonth，
    //   minute 表里有数据但 day/month 永远缺。启动时对照 minute 补算缺失的日/月聚合，
    //   失败记入重试集，下一分钟边界继续重试。
    catchUpAggregates();
    return true;
}

void HistoryStore::sample(int pointId, double temp) {
    if (!m_ready) return;
    const qint64 ts = QDateTime::currentSecsSinceEpoch();
    const qint64 curMin = ts / 60;

    // 跨分钟：先把上一分钟的聚合写进 minute（1Hz 样本都在 m_acc 里），再清空。
    // 顺序不能反，否则本分钟的样本会混进上一分钟。
    if (curMin != m_lastMinute) {
        flushPending();                 // raw 降采样缓冲
        rollupMinute();                 // 上一分钟 1Hz 聚合 → minute
        m_acc.clear();
        m_lastMinute = curMin;
        const QString day = QDateTime::fromSecsSinceEpoch(curMin * 60).date().toString("yyyy-MM-dd");
        if (day != m_lastDay) {
            // ★ 审计修复 B3：失败不再静默放弃 —— 记入重试集，下一分钟边界继续重试。
            if (!m_lastDay.isEmpty() && !rollupDay(m_lastDay)) m_retryDays.insert(m_lastDay);
            m_lastDay = day;
            if (!m_lastMonth.isEmpty() && !rollupMonth(m_lastMonth))
                m_retryMonths.insert(m_lastMonth);
            m_lastMonth = day.left(7);
        }
        // ★ 审计修复 C3：首轮或距上次清理满 1 小时即清理，不依赖整点那一分钟恰好有样本。
        if (m_lastPruneSec == 0 || ts - m_lastPruneSec >= 3600) {
            prune();
            m_lastPruneSec = ts;
        }
        // ★ 审计修复 B3：每分钟边界重试之前失败的日/月聚合。
        if (!m_retryDays.isEmpty() || !m_retryMonths.isEmpty()) retryFailedAggregates();
    }

    // ★ 2026-12-09 G-024：1Hz 样本只在内存里按分钟聚合（min/max/sum/count），
    //   分钟边界一次事务写 minute。原来每点每秒落一条 raw，12 点日约 106 万行，
    //   eMMC 写放大 10~30 倍；现在 raw 只留 10 秒降采样，聚合精度不降。
    MinuteAcc& a = m_acc[pointId];
    if (a.n == 0) {
        a.tmax = temp; a.tmin = temp;
    } else {
        if (temp > a.tmax) a.tmax = temp;
        if (temp < a.tmin) a.tmin = temp;
    }
    a.sum += temp;
    ++a.n;

    // raw 降采样：同一点 10 秒最多一条，保留 2 天供事故回溯。
    // 在线趋势/报表都走 minute，不依赖 raw 的 1Hz 粒度。
    qint64& last = m_rawLast[pointId];
    if (rawSampleDue(ts, last)) {
        m_buf.append(Sample{ts, pointId, temp});
        ++m_pending;
        last = ts;
    }
    if (m_buf.size() >= 4096) flushPending();   // 防御：异常情况不无限占内存
}

// 把 raw 降采样缓冲一次性写进库（一个事务 = 一次 fsync）。
// ★ 2026-12-09 / 审计 G-008：写失败不再整批丢弃 —— 事务回滚后整批都没落库，
//   保留缓冲等下一次 flush 重试（下一分钟边界/满 4096 条时还会再来）。
//   库长期不可写时缓冲不能无界增长：超过 8192 条丢最旧一半（最新数据更有回溯价值）。
void HistoryStore::flushPending() {
    if (m_buf.isEmpty()) return;
    if (m_buf.size() > 8192) {
        const int drop = m_buf.size() / 2;
        // ★ G-060：上限丢弃也进丢失计数（否则"丢了但日志只说当前水位"不可度量）。
        m_lostSamples += drop;
        qWarning() << "[历史库] 待重试 buff 超过上限，丢弃最旧" << drop
                   << "条 raw（保留最新" << m_buf.size() - drop << "条；累计丢失"
                   << m_lostSamples << "条)";
        m_buf.remove(0, drop);
    }
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    if (!db.isOpen()) {
        // 库已经关了（退出顺序异常）：本次写不进去，保留缓冲 —— 对象析构时随内存释放，
        // 运行中被重新打开则会自然重试。不在这里 clear，避免"退出顺序异常 = 静默丢数据"。
        qWarning() << "[历史库] 主连接未打开，保留" << m_buf.size()
                   << "条 raw 待重试（若此刻退出即丢失；累计已丢"
                   << m_lostSamples << "条）";
        return;
    }
    const bool useTx = db.transaction();
    QSqlQuery q(db);
    q.prepare("INSERT INTO raw(ts,point,temp) VALUES(?,?,?)");
    bool ok = true;
    int written = 0;                 // 无事务时逐条 autocommit，已落库的条数不能重写
    for (const Sample& s : m_buf) {
        // 用 bindValue(位置) 而不是 addBindValue：复用同一条 prepared 语句时，
        // 位置绑定最不容易写错（addBindValue 依赖内部计数在 exec 后的行为）
        q.bindValue(0, qlonglong(s.ts));
        q.bindValue(1, s.point);
        q.bindValue(2, s.temp);
        if (!q.exec()) { ok = false; break; }
        ++written;
    }
    if (useTx) {
        // ★ 第二轮审计 K37（2026-12-12）：commit() 的返回值必须判。
        //   原来写成裸 `if (ok) db.commit();` —— 提交失败（EIO / 磁盘满 /
        //   写保护 / SQLITE_BUSY）时 ok 仍是 true，下面会 m_buf.clear()，
        //   这批 raw 样本就被"确认落库"地丢掉了，而且不会重写。
        if (ok && !db.commit()) {
            qWarning() << "[历史库] raw 批量提交失败:" << db.lastError().text()
                       << "（保留" << m_buf.size() << "条待重试）";
            db.rollback();
            return;
        }
        if (!ok) db.rollback();
    }
    if (!ok) {
        // 有事务：整批已回滚，全部保留重试；无事务：前 written 条已 autocommit，只保留剩下的
        if (!useTx && written > 0) m_buf.erase(m_buf.begin(), m_buf.begin() + written);
        qWarning() << "[历史库] 批量写 raw 失败:" << q.lastError().text()
                   << "（保留" << m_buf.size() << "条待重试）";
        return;
    }
    m_buf.clear();
}

// ★ 2026-12-09 G-024：不再每分钟扫 raw 聚合（那是 1Hz 原始表，越积越大），
//   直接拿上一分钟的内存聚合写 minute。min/max/avg 来自 60 个 1Hz 样本。
// ★ 第二轮审计 K37（2026-12-12）：改成分离的"检查版"，返回是否真的落库。
//   ⚠ 关键设计约束（审计原文点出的坑）：提交失败时**不能简单不清 m_acc 然后
//     继续往同一个容器里加新样本** —— 那是把两个分钟的数据混成一条聚合，
//     写进去的 min/max/avg/n 全错，比丢一分钟更糟。
//   所以失败路径把它整体挪到 m_retryAcc（按分钟键保存），m_acc 该清就清：
//     · 下一分钟的新样本进新的 m_acc，粒度纯净；
//     · m_retryAcc 在之后的 rollupMinute 里连同新数据一起重写（INSERT OR REPLACE 幂等）。
void HistoryStore::rollupMinute() { rollupMinuteChecked(); }

bool HistoryStore::rollupMinuteChecked() {
    // ★ K37：先把上一轮提交失败留下的聚合补写一遍（幂等，按分钟键）。
    //   放在最前面：它失败也不影响本分钟的处置，下一轮还会再来。
    if (!m_retryAcc.isEmpty()) {
        QSqlDatabase rdb = QSqlDatabase::database("ddcj_hist");
        if (rdb.isOpen()) {
            const bool rtx = rdb.transaction();
            QSqlQuery rins(rdb);
            rins.prepare("INSERT OR REPLACE INTO minute(m,point,tmax,tmin,tavg,n)"
                         " VALUES(?,?,?,?,?,?)");
            bool rok = true;
            for (auto it = m_retryAcc.cbegin(); it != m_retryAcc.cend(); ++it) {
                const MinuteAcc& a = it.value();
                if (a.n <= 0) continue;
                rins.addBindValue(qlonglong(m_retryMinute));
                rins.addBindValue(it.key());
                rins.addBindValue(a.tmax);
                rins.addBindValue(a.tmin);
                rins.addBindValue(a.sum / a.n);
                rins.addBindValue(a.n);
                if (!rins.exec()) { rok = false; break; }
            }
            if (rtx) {
                if (rok && rdb.commit()) {
                    qInfo() << "[历史库] 补写上一分钟聚合成功:" << m_retryMinute
                            << "（" << m_retryAcc.size() << "个测点）";
                    m_retryAcc.clear();
                } else {
                    rdb.rollback();
                    qWarning() << "[历史库] 补写上一分钟聚合仍失败，继续保留待重试:"
                               << (rok ? rdb.lastError().text() : rins.lastError().text());
                }
            } else if (rok) {
                m_retryAcc.clear();
            }
        }
    }

    if (m_acc.isEmpty()) return true;   // 没数据 = 无需落库，视为成功（可以清）
    // 本分钟 1Hz 样本总数：写不进去时用它说清"丢了多少个样本"，不只是"写失败"
    int total = 0;
    for (auto it = m_acc.cbegin(); it != m_acc.cend(); ++it) total += it.value().n;
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    if (!db.isOpen()) {
        // ★ K37：库已经关了（退出顺序异常）→ 把这批聚合挪到重试槽，不清掉。
        moveAccToRetry();
        qWarning() << "[历史库] 主连接未打开，本分钟聚合转入重试槽" << total
                   << "个样本（累计已丢" << m_lostSamples << "条）";
        return false;
    }
    const bool tx = db.transaction();
    QSqlQuery ins(db);
    ins.prepare("INSERT OR REPLACE INTO minute(m,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
    bool ok = true;
    for (auto it = m_acc.cbegin(); it != m_acc.cend(); ++it) {
        const MinuteAcc& a = it.value();
        if (a.n <= 0) continue;
        ins.addBindValue(qlonglong(m_lastMinute));
        ins.addBindValue(it.key());
        ins.addBindValue(a.tmax);
        ins.addBindValue(a.tmin);
        ins.addBindValue(a.sum / a.n);
        ins.addBindValue(a.n);
        if (!ins.exec()) { ok = false; break; }
    }
    if (tx) {
        // ★ K37：分钟聚合的 commit 同样必须判。
        if (ok && !db.commit()) {
            const QString e = db.lastError().text();
            qWarning() << "[历史库] 分钟聚合提交失败，转入重试槽:" << e;
            db.rollback();
            moveAccToRetry();
            return false;
        }
        if (!ok) db.rollback();
    }
    if (!ok) {
        const QString e = ins.lastError().text();
        qWarning() << "[历史库] 分钟聚合写入失败:" << e
                   << "（本分钟约" << total << "个样本转入重试槽）";
        moveAccToRetry();
        return false;
    }
    // 新的一分钟已写入 minute → 兜底聚合结果作废，下一分钟重算（不是每次都重扫）
    m_seriesCache.clear();
    return true;
}

// ★ K37：把这批聚合挪到重试槽。
//   只保留"还没被成功写过"的那一份；同一个分钟键上如果已经有更早的失败批次，
//   以**较早的那个分钟键**为准（它还没落库），新批次覆盖会丢掉更早的数据。
//   ⚠ 实际场景里一分钟只 rollup 一次，所以这里几乎总是空槽 → 直接放入。
void HistoryStore::moveAccToRetry()
{
    if (m_acc.isEmpty()) return;
    if (m_retryAcc.isEmpty()) {
        m_retryMinute = m_lastMinute;
        m_retryAcc = m_acc;
    } else {
        // 槽里已有数据：保留旧分钟键（更早、更该先落库），本批计入丢失计数，
        // 避免把两个分钟的数据硬拼成一条。这种情况本身说明连续两分钟写不进去，
        // 已经属于"存储长期不可用"，此时精确性让位于可度量性。
        int dropped = 0;
        for (auto it = m_acc.cbegin(); it != m_acc.cend(); ++it) dropped += it.value().n;
        m_lostSamples += dropped;
        qWarning() << "[历史库] 重试槽已占用（分钟" << m_retryMinute
                   << "），本分钟" << m_lastMinute << "的" << dropped
                   << "个样本计入丢失（累计已丢" << m_lostSamples << "条）";
    }
    m_acc.clear();
}

bool HistoryStore::rollupDay(const QString& day) {
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    if (!db.isOpen()) return false;
    const QDate d = QDate::fromString(day, "yyyy-MM-dd");
    if (!d.isValid()) return false;
    const qint64 t0 = QDateTime(d, QTime(0, 0)).toSecsSinceEpoch();
    const qint64 t1 = t0 + 86400;
    QSqlQuery q(db);
    q.prepare("SELECT point, MAX(tmax), MIN(tmin), AVG(tavg), SUM(n) FROM minute"
              " WHERE m>=? AND m<? GROUP BY point");
    q.addBindValue(qlonglong(t0 / 60)); q.addBindValue(qlonglong(t1 / 60));
    if (!q.exec()) {
        qWarning() << "[历史库] 日聚合查询失败:" << day << q.lastError().text();
        return false;
    }
    QSqlQuery ins(db);
    ins.prepare("INSERT OR REPLACE INTO day(d,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
    // ★ K37：日聚合包事务 + 任一条失败即整体回滚并保留 minute 表（下一轮可重算）。
    const bool dtx = db.transaction();
    bool dok = true;
    int rows = 0;
    while (q.next()) {
        ins.addBindValue(day); ins.addBindValue(q.value(0).toInt());
        ins.addBindValue(q.value(1).toDouble()); ins.addBindValue(q.value(2).toDouble());
        ins.addBindValue(q.value(3).toDouble()); ins.addBindValue(q.value(4).toInt());
        if (!ins.exec()) { dok = false; break; }
        ++rows;
    }
    if (dtx) {
        if (dok && db.commit()) {
            if (rows > 0) qInfo() << "[历史库] 日聚合完成:" << day << rows << "个测点";
            return true;
        }
        db.rollback();
        qWarning() << "[历史库] 日聚合失败，已回滚（minute 表保留，下一轮可重算）:" << day
                   << (dok ? db.lastError().text() : ins.lastError().text());
        return false;
    }
    if (dok) {
        if (rows > 0) qInfo() << "[历史库] 日聚合完成（无事务，逐条 autocommit）:" << day;
        return true;
    }
    qWarning() << "[历史库] 日聚合中途失败（无事务，已写部分无法回滚）:" << day
               << ins.lastError().text();
    return false;
}

bool HistoryStore::rollupMonth(const QString& mo) {
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    if (!db.isOpen()) return false;
    QSqlQuery q(db);
    q.prepare("SELECT point, MAX(tmax), MIN(tmin), AVG(tavg), SUM(n) FROM day"
              " WHERE d LIKE ? GROUP BY point");
    q.addBindValue(mo + "%");
    if (!q.exec()) {
        qWarning() << "[历史库] 月聚合查询失败:" << mo << q.lastError().text();
        return false;
    }
    QSqlQuery ins(db);
    ins.prepare("INSERT OR REPLACE INTO month(mo,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
    // ★ K37：月聚合同样包事务并检查每条 exec。
    const bool mtx = db.transaction();
    bool mok = true;
    int rows = 0;
    while (q.next()) {
        ins.addBindValue(mo); ins.addBindValue(q.value(0).toInt());
        ins.addBindValue(q.value(1).toDouble()); ins.addBindValue(q.value(2).toDouble());
        ins.addBindValue(q.value(3).toDouble()); ins.addBindValue(q.value(4).toInt());
        if (!ins.exec()) { mok = false; break; }
        ++rows;
    }
    if (mtx) {
        if (mok && db.commit()) {
            if (rows > 0) qInfo() << "[历史库] 月聚合完成:" << mo << rows << "个测点";
            return true;
        }
        db.rollback();
        qWarning() << "[历史库] 月聚合失败，已回滚（day 表保留，下一轮可重算）:" << mo
                   << (mok ? db.lastError().text() : ins.lastError().text());
        return false;
    }
    if (mok) {
        if (rows > 0) qInfo() << "[历史库] 月聚合完成（无事务，逐条 autocommit）:" << mo;
        return true;
    }
    qWarning() << "[历史库] 月聚合中途失败（无事务，已写部分无法回滚）:" << mo
               << ins.lastError().text();
    return false;
}

// ★ 审计修复 B3：启动补算 —— minute 保留期内有数据的日期/月份若 day/month 缺行，
//   逐项重算（幂等 INSERT OR REPLACE）；失败放进重试集。
void HistoryStore::catchUpAggregates()
{
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    if (!db.isOpen()) return;

    // 只补 minute 保留窗口内的数据（90 天），避免查询被历史大表拖慢。
    const qint64 sinceMin = QDateTime::currentSecsSinceEpoch() / 60 - 90 * 1440;
    QSqlQuery qd(db);
    qd.prepare("SELECT DISTINCT date(m*60,'unixepoch','localtime') FROM minute"
               " WHERE m>=? ORDER BY 1");
    qd.addBindValue(qlonglong(sinceMin));
    if (qd.exec()) {
        QSet<QString> haveDays;
        QSqlQuery qh(db);
        if (qh.exec("SELECT DISTINCT d FROM day")) {
            while (qh.next()) haveDays.insert(qh.value(0).toString());
        }
        while (qd.next()) {
            const QString day = qd.value(0).toString();
            if (day.isEmpty() || haveDays.contains(day)) continue;
            if (!rollupDay(day)) m_retryDays.insert(day);
        }
    } else {
        qWarning() << "[历史库] 启动补算查询失败(day):" << qd.lastError().text();
    }

    // 月聚合：以 day 表中已有且 month 缺失的月份为准；day 表已在上面补齐。
    QSqlQuery qm(db);
    qm.prepare("SELECT DISTINCT substr(d,1,7) FROM day WHERE d>=? ORDER BY 1");
    qm.addBindValue(QDateTime::fromSecsSinceEpoch(sinceMin * 60).date().toString("yyyy-MM-dd"));
    if (qm.exec()) {
        QSet<QString> haveMonths;
        QSqlQuery qh(db);
        if (qh.exec("SELECT DISTINCT mo FROM month")) {
            while (qh.next()) haveMonths.insert(qh.value(0).toString());
        }
        while (qm.next()) {
            const QString mo = qm.value(0).toString();
            if (mo.isEmpty() || haveMonths.contains(mo)) continue;
            if (!rollupMonth(mo)) m_retryMonths.insert(mo);
        }
    } else {
        qWarning() << "[历史库] 启动补算查询失败(month):" << qm.lastError().text();
    }
}

void HistoryStore::retryFailedAggregates()
{
    // QSet 迭代期间不改原集合：收集成功项后统一删除。
    QVector<QString> doneDays;
    for (const QString& day : m_retryDays)
        if (rollupDay(day)) doneDays.append(day);
    for (const QString& day : doneDays) m_retryDays.remove(day);

    QVector<QString> doneMonths;
    for (const QString& mo : m_retryMonths)
        if (rollupMonth(mo)) doneMonths.append(mo);
    for (const QString& mo : doneMonths) m_retryMonths.remove(mo);
}

void HistoryStore::prune() {
    QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QSqlQuery q(db);
    q.prepare("DELETE FROM raw WHERE ts < ?");                       // raw 保留 2 天
    q.addBindValue(qlonglong(now - 2 * 86400)); q.exec();
    q.prepare("DELETE FROM minute WHERE m < ?");                     // minute 保留 90 天
    q.addBindValue(qlonglong(now / 60 - 90 * 1440)); q.exec();
    q.prepare("DELETE FROM day WHERE d < ?");                        // day 保留 400 天
    q.addBindValue(QDateTime::currentDateTime().date().addDays(-400).toString("yyyy-MM-dd"));
    q.exec();
    q.prepare("DELETE FROM month WHERE mo < ?");                     // month 保留 60 月
    q.addBindValue(QDateTime::currentDateTime().date().addMonths(-60).toString("yyyy-MM"));
    q.exec();
}

QVariantList HistoryStore::daily(int pointId, int days) {
    QVariantList out;
    if (!m_ready) return out;
    // ★ 审计修复 B3：原来只有 day 表整表为空才兜底；断电跨天（或日聚合失败）时
    //   day 表既有旧行又缺新行，界面只显示旧日期、当天永久缺失。
    //   现在按 label 合并：day 表已有日期优先，缺失日期由 minute 现聚合补齐。
    const QString key = QStringLiteral("D%1_%2").arg(pointId).arg(days);
    auto cached = m_seriesCache.constFind(key);
    if (cached != m_seriesCache.constEnd()) return cached.value();

    QMap<QString, QVariantMap> merged;
    QSqlQuery q(QSqlDatabase::database("ddcj_hist"));
    q.prepare("SELECT d,tmax,tmin,tavg FROM day WHERE point=? ORDER BY d DESC LIMIT ?");
    q.addBindValue(pointId); q.addBindValue(days);
    if (q.exec()) while (q.next())
        merged.insert(q.value(0).toString().mid(5),
                      QVariantMap{{"label", q.value(0).toString().mid(5)},
                                  {"max", q.value(1).toDouble()},
                                  {"min", q.value(2).toDouble()},
                                  {"avg", q.value(3).toDouble()}});

    const QVariantList fb = minuteDailyBuckets(QSqlDatabase::database("ddcj_hist"), pointId, days);
    for (const QVariant& v : fb) {
        const QVariantMap m = v.toMap();
        const QString label = m["label"].toString();
        if (!merged.contains(label)) merged.insert(label, m);
    }
    // 只保留最近 days 个桶（合并后补齐项可能使数量略超）
    QStringList keys = merged.keys();
    while (keys.size() > days) keys.removeFirst();
    for (const QString& k : keys) out.append(merged.value(k));
    m_seriesCache.insert(key, out);
    return out;
}

QVariantList HistoryStore::monthly(int pointId, int months) {
    QVariantList out;
    if (!m_ready) return out;
    // ★ 审计修复 B3：与 daily 同理，month 表有旧行时也要用 minute 补齐缺失月份。
    const QString key = QStringLiteral("M%1_%2").arg(pointId).arg(months);
    auto cached = m_seriesCache.constFind(key);
    if (cached != m_seriesCache.constEnd()) return cached.value();

    QMap<QString, QVariantMap> merged;
    QSqlQuery q(QSqlDatabase::database("ddcj_hist"));
    q.prepare("SELECT mo,tmax,tmin,tavg FROM month WHERE point=? ORDER BY mo DESC LIMIT ?");
    q.addBindValue(pointId); q.addBindValue(months);
    if (q.exec()) while (q.next())
        merged.insert(q.value(0).toString().mid(2),
                      QVariantMap{{"label", q.value(0).toString().mid(2)},
                                  {"max", q.value(1).toDouble()},
                                  {"min", q.value(2).toDouble()},
                                  {"avg", q.value(3).toDouble()}});

    const qint64 curMin   = QDateTime::currentSecsSinceEpoch() / 60;
    const qint64 sinceMin = curMin - qint64(months) * 31 * 1440;   // 按 31 天/月留余量
    QSqlQuery q2(QSqlDatabase::database("ddcj_hist"));
    q2.prepare("SELECT strftime('%Y-%m', m*60,'unixepoch','localtime'),"
               " MAX(tmax), MIN(tmin), AVG(tavg) FROM minute WHERE point=? AND m>=?"
               " GROUP BY 1 ORDER BY 1 DESC LIMIT ?");
    q2.addBindValue(pointId); q2.addBindValue(sinceMin); q2.addBindValue(months);
    if (q2.exec()) while (q2.next()) {
        const QString label = q2.value(0).toString().mid(2);
        if (!merged.contains(label))
            merged.insert(label, QVariantMap{{"label", label},
                                             {"max", q2.value(1).toDouble()},
                                             {"min", q2.value(2).toDouble()},
                                             {"avg", q2.value(3).toDouble()}});
    }
    QStringList keys = merged.keys();
    while (keys.size() > months) keys.removeFirst();
    for (const QString& k : keys) out.append(merged.value(k));
    m_seriesCache.insert(key, out);
    return out;
}

// CSV 落盘（主/后台线程共用的纯函数：只依赖 rows + 文件系统，不碰数据库连接）
QString HistoryStore::writeHistoryCsv(const QVariantList& rows, int pointId, int days) {
    if (pointId < 1 || pointId > 12) return QString();
    // 统一落到 <app>/data/export/（原来写 AppLocalDataLocation，跟审计导出
    // 各在一边，运维得记两个位置）。返回**完整路径**而不是文件名：
    // 上层要拿它写进文件列表、再拷到 U 盘。
    const QString dir = uiExportDir();
    const QString stem = QString("温度历史_%1_近%2天_%3").arg(kPointTags[pointId - 1])
        .arg(days).arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));
    // ★ 2026-12-09 / 审计 G-011：文件名只到秒，连点/批量导出同一秒会撞名；
    //   直接 WriteOnly 会截断覆盖前一份（界面还提示"已导出"，运维拿到的是其中一份）。
    //   撞名按 _2/_3/... 追加序号（同审计导出口径），并用 NewOnly 原子创建，
    //   并发线程同秒也不会互相截断。
    QString full = dir + "/" + stem + ".csv";
    QFile f;
    for (int i = 2; i < 1000; ++i) {
        f.setFileName(full);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::NewOnly)) break;
        if (!f.exists()) return QString();                               // 目录不可写等真实错误
        full = dir + "/" + stem + QString("_%1.csv").arg(i);
    }
    if (!f.isOpen()) return QString();
    QTextStream ts(&f);
    // ★ 三件事缺一不可（现场用 Excel 打开这张表）：
    //   ① 显式 UTF-8；② 带 BOM，否则 Excel 按 GBK 猜、中文全乱；
    //   ③ 表头必须 QStringLiteral —— 写成 ts << "日期,..." 会被当 Latin-1
    //      二次编码，变成 "æ¥æ" 这种乱码（2026-10-28 在审计导出上实测到）。
    ts.setCodec("UTF-8");
    ts.setGenerateByteOrderMark(true);
    ts << QStringLiteral("日期,最高(℃),最低(℃),平均(℃)\n");
    for (const QVariant& v : rows) {
        const QVariantMap m = v.toMap();
        ts << m["label"].toString() << "," << QString::number(m["max"].toDouble(), 'f', 1)
           << "," << QString::number(m["min"].toDouble(), 'f', 1)
           << "," << QString::number(m["avg"].toDouble(), 'f', 1) << "\n";
    }
    // ★ 审计修复 C2：不再忽略写入/关闭错误并补 fsync —— 原实现 QTextStream 写失败
    //   （磁盘满/只读）仍照常返回路径，断电时页缓存里的表也可能没落盘。
    ts.flush();
    const bool streamOk = (ts.status() == QTextStream::Ok);
    const bool flushOk = f.flush();
#ifdef Q_OS_WIN
    const bool syncOk = flushOk && (::_commit(f.handle()) == 0);
#else
    const bool syncOk = flushOk && (::fsync(f.handle()) == 0);
#endif
    f.close();
    if (!streamOk || !syncOk) {
        qWarning() << "[历史库] 温度 CSV 落盘失败:" << full
                   << (streamOk ? QStringLiteral("fsync 失败") : QStringLiteral("写入失败"));
        QFile::remove(full);
        return QString();
    }
    return full;
}

QString HistoryStore::exportCsv(int pointId, int days) {
    // 主线程：主连接查询 + 共用落盘
    return writeHistoryCsv(daily(pointId, days), pointId, days);
}

QString HistoryStore::exportCsvThreadSafe(int pointId, int days) {
    // 主线程侧入口：对象在主线程、活着可证，取到路径后转静态实现。
    return exportCsvThreadSafe(m_path, pointId, days);
}

// ★ 2026-12-09 / 审计 G-010：后台线程入口 —— 只用入参（路径是值拷贝），
//   不读任何成员，退出时对象已析构也不会 UAF。
QString HistoryStore::exportCsvThreadSafe(const QString& dbPath, int pointId, int days) {
    // 后台线程（QtConcurrent）：独立 SQLite 连接，查完立刻释放。
    //   Qt 的 QSqlDatabase 连接不能跨线程，用线程 id 起名避免与主连接/其他导出撞名。
    if (pointId < 1 || pointId > 12 || dbPath.isEmpty()) return QString();

    const QString name = QStringLiteral("ddcj_hist_export_%1")
                             .arg(reinterpret_cast<quintptr>(QThread::currentThreadId()));
    QString full;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
        db.setDatabaseName(dbPath);
        if (db.open()) {
            // ★ 2026-12-09 / 审计 G-008：读连接同样要设 busy_timeout ——
            //   主线程分钟写事务持锁时，导出读不能立刻 SQLITE_BUSY（否则导出成空表）。
            //   读也要等写锁，这是 DELETE journal 模式下的必然（不评估 WAL，见 open()）。
            QSqlQuery pragma(db);
            if (!pragma.exec(QStringLiteral("PRAGMA busy_timeout=3000")))
                qWarning() << "[历史库] 导出连接 busy_timeout 设置失败:"
                           << pragma.lastError().text();
            QVariantList rows;
            {
                QSqlQuery q(db);
                q.prepare("SELECT d,tmax,tmin,tavg FROM day WHERE point=? ORDER BY d DESC LIMIT ?");
                q.addBindValue(pointId); q.addBindValue(days);
                if (q.exec()) while (q.next())
                    rows.prepend(QVariantMap{{"label", q.value(0).toString().mid(5)},
                                             {"max", q.value(1).toDouble()},
                                             {"min", q.value(2).toDouble()},
                                             {"avg", q.value(3).toDouble()}});
            }
            if (rows.isEmpty()) {   // day 表还没攒出来 → minute 按天聚合兜底（这一条最慢）
                // ★ 2026-12-09 / 审计 G-009：与主线程 daily() 共用同一段 SQL（含 m>=sinceMin 下界），
                //   行为与查询成本一致，不再扫 90 天全量。
                rows = minuteDailyBuckets(db, pointId, days);
            }
            full = writeHistoryCsv(rows, pointId, days);
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(name);
    return full;
}
