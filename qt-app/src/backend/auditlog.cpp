#include "auditlog.h"
#include "audit_maint.h"   // ★ K35：压实判据（纯逻辑，可单测）
#include "audit_export.h"  // ★ K36：导出判据与 CSV 头（纯逻辑，可单测）
#include "backend_util.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QTextStream>
#include <QDebug>
#include <QMetaObject>
#include <QTimer>
#ifdef Q_OS_WIN
#include <io.h>
#else
#include <unistd.h>
#endif

static const char* kConn = "ddcj_audit";
// ★ 审计修复 B7：长导出（共享读锁）与大库 VACUUM（排他锁）可能持续超过 3 s，
//   主连接等待写锁的上限提高到 15 s；配合 write() 的待补写队列，超时也不丢行。
constexpr int kAuditBusyTimeoutMs = 15000;
// ★ G-138（2026-12-10）：schema 版本。v1 = 当前 op_log 结构 + 两个索引。
//   旧库无 user_version（=0）→ 一次性登记为 v1（结构由 CREATE IF NOT EXISTS 补齐）。
constexpr int kSchemaVersion = 1;

static QString kbText(qint64 bytes);   // 定义在下方（enforceSizeCap / maintain 都要用）

// ★ G-061（2026-12-09）：把查询区间端点换算成 epoch 秒，供 query() 用范围过滤。
//   纯日期（yyyy-MM-dd）补当天 00:00:00，口径与旧实现一致；上界统一换算成
//   **排他**值（纯日期 → 次日 00:00:00，完整时刻 → 该秒 +1），这样 SQL 侧只需
//   `epoch < ?` 就能覆盖整天/该秒，不必再靠 ts 字符串比较。
//   解析失败返回 false —— 调用方把该端点当作不限，并打警告（不静默丢边界）。
// ★ K36：区间端点解析已迁到 audit_export::isoToEpoch（query 与 export 共用一份，
//   避免 R2-A-14 点出的"两套实现漂移"）。

AuditLog::AuditLog(QObject* parent) : QObject(parent) {}

AuditLog::~AuditLog() {
    // ★ 2026-12-15 / K26：**先**撤销逻辑所有权，再有界等待。
    //   detach 之后：worker 的阶段检查 alive() 一律为假（会提前收尾），
    //   迟到结果走 WeakContext::deliver 时也直接丢弃 —— 所以下面即使
    //   wait(3000) 超时、对象照常析构，工作线程也不会再解引用已销毁的 this。
    //   这正是"导出/清空是后台可丢失动作，退出时宁可放弃也不能卡住关机"的
    //   安全前提（旧实现只 requestInterruption，线程里没人检查，超时即悬空）。
    m_lifecycle.detach();
    // ★ G-104（2026-12-09）：后台维护线程收尾。不 wait 就析构，线程随后还会用
    //   m_path/类静态去开连接（悬空状态）；requestInterruption + 有界等待，
    //   最多 3 秒（维护是后台可丢失的动作，退出时宁可放弃也不能卡住关机）。
    if (m_maintThread) {
        m_maintThread->requestInterruption();
        m_maintThread->wait(3000);
        m_maintThread = nullptr;      // finished → deleteLater 会由事件循环回收
    }
    if (m_taskThread) {
        m_taskThread->requestInterruption();
        if (!m_taskThread->wait(3000)) {
            // 走到这里说明卡在不可中断的 SQLite 调用里（如 VACUUM）。
            // 因为已 detach，放弃等待是安全的：线程醒来后只会清理自己的
            // 数据库连接并退出，不会再回投任何结果。
            qWarning() << "[审计] 后台任务 3 秒内未退出（可能在 VACUUM），"
                          "已 detach 并放弃等待；结果不会回投到已销毁对象";
        }
        m_taskThread = nullptr;
    }
    if (QSqlDatabase::contains(kConn)) {
        {
            QSqlDatabase d = QSqlDatabase::database(kConn, false);
            if (d.isOpen()) d.close();
        }
        QSqlDatabase::removeDatabase(kConn);
    }
}

QString AuditLog::resultKey(Result r) {
    switch (r) {
    case Ok:       return QStringLiteral("ok");
    case Ack:      return QStringLiteral("ack");
    case NoChange: return QStringLiteral("nochange");
    case Fail:     return QStringLiteral("fail");
    case Reject:   return QStringLiteral("reject");
    case Blocked:  return QStringLiteral("blocked");
    }
    return QStringLiteral("ack");
}

QString AuditLog::resultText(Result r) {
    switch (r) {
    case Ok:       return QStringLiteral("已生效");
    case Ack:      return QStringLiteral("已下发");
    case NoChange: return QStringLiteral("未生效");
    case Fail:     return QStringLiteral("未确认（执行状态未知）");
    case Reject:   return QStringLiteral("被拒写");
    case Blocked:  return QStringLiteral("已拦截");
    }
    return QStringLiteral("未知");
}

// ★ G-139（2026-12-10）：CSV 导出的 result key → 中文文案。
//   旧实现用一串三元表达式把任何不认识的 key 都落到 Blocked（"已拦截"），
//   等于把"读不懂"渲染成最严重的拦截语义；未知 key 现在保留原始文本，便于追查
//   点表/版本不一致，也不再对用户说谎。
static QString resultTextFromKey(const QString& key)
{
    if (key == QStringLiteral("ok"))       return AuditLog::resultText(AuditLog::Ok);
    if (key == QStringLiteral("ack"))      return AuditLog::resultText(AuditLog::Ack);
    if (key == QStringLiteral("nochange")) return AuditLog::resultText(AuditLog::NoChange);
    if (key == QStringLiteral("fail"))     return AuditLog::resultText(AuditLog::Fail);
    if (key == QStringLiteral("reject"))   return AuditLog::resultText(AuditLog::Reject);
    if (key == QStringLiteral("blocked"))  return AuditLog::resultText(AuditLog::Blocked);
    return QStringLiteral("unknown:%1").arg(key);
}

QSqlDatabase AuditLog::db() const {
    return QSqlDatabase::database(kConn, false);
}

bool AuditLog::open(const QString& path, bool allowRecover) {
    QString p = path;
    if (p.isEmpty())
        p = QCoreApplication::applicationDirPath() + "/data/audit/audit.db";
    QDir().mkpath(QFileInfo(p).absolutePath());
    m_path = p;
    m_schemaDegraded = false;      // ★ G-141：每次打开重新评估启动期安全降级
    m_schemaReason.clear();

    if (QSqlDatabase::contains(kConn)) QSqlDatabase::removeDatabase(kConn);
    QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), kConn);
    d.setDatabaseName(p);
    if (!d.open()) {
        m_err = d.lastError().text();
        // ★ G-012（2026-12-09）：启动降级必须显式。不发信号（AppCore 在 open 后
        //   主动读取状态），但告警升级 qCritical —— 审计是事后追责唯一凭据，
        //   启动就落不了库不能让运维在 warning 洪流里错过。
        m_degraded = true;
        m_degradeReason = m_err;
        qCritical() << "[审计] 打开失败（审计库不可用，操作不落库）:" << m_err << p;
        return false;
    }

    // 掉电安全优先于写入速度：审计是低频写（一天几十条），FULL 的开销无所谓。
    // DELETE 模式比 WAL 保守——WAL 在掉电后需要 -wal 文件才能恢复，现场断电更怕这个。
    // ★ G-141（2026-12-10）：PRAGMA/DDL 不能"exec 了就算生效"。逐条回读验证，
    //   未生效时 qCritical + 显式降级标记（库仍可用，不能拖崩整机）。
    // ★ 每条 PRAGMA 用独立 QSqlQuery：复用同一个对象时，前一条
    //   journal_mode 的结果集状态会让随后的 synchronous 回读失准（实测读到 0）。
    bool durabilityOk = true;
    QString durabilityWhy;
    // ★ 第二轮审计 K35（2026-12-12）：**busy_timeout 必须设**。
    //   原来主连接没有任何 busy_timeout（默认 0）：后台维护线程（同库文件、
    //   不同连接）一旦持写锁，主线程这条审计写立刻返回 SQLITE_BUSY 并失败 ——
    //   而这正是"操作已经发生了、审计却没落库"的窗口。审计是事后追责的唯一
    //   凭据，宁可等 3 秒也不能直接丢。维护连接同样要设（见 maintainAsync）。
    {
        QSqlQuery bt(d);
        if (!bt.exec(QStringLiteral("PRAGMA busy_timeout=15000"))) {
            // 设不上不降级（缺它只是并发窗口更脆，不影响单写正确性），但要留痕。
            qWarning() << "[审计] PRAGMA busy_timeout 设置失败:" << bt.lastError().text();
        } else {
            QSqlQuery chk(d);
            if (chk.exec(QStringLiteral("PRAGMA busy_timeout")) && chk.next()
                && chk.value(0).toInt() < 1000)
                qWarning() << "[审计] busy_timeout 回读偏小（实际"
                           << chk.value(0).toInt() << "ms，期望 15000）";
        }
    }
    {
        QSqlQuery jm(d);
        if (!jm.exec(QStringLiteral("PRAGMA journal_mode=DELETE")) || !jm.next()
            || jm.value(0).toString().compare(QStringLiteral("delete"), Qt::CaseInsensitive) != 0) {
            durabilityOk = false;
            durabilityWhy = QStringLiteral("journal_mode 未生效（期望 DELETE，实际 %1）")
                                .arg(jm.value(0).toString());
            qCritical() << "[审计] PRAGMA journal_mode 回读失败:" << durabilityWhy;
        }
    }
    {
        bool setOk = false;
        {
            QSqlQuery set(d);
            setOk = set.exec(QStringLiteral("PRAGMA synchronous=FULL"));
            if (!setOk)
                qCritical() << "[审计] PRAGMA synchronous=FULL 执行失败:" << set.lastError().text();
        }
        QSqlQuery chk(d);
        if (!setOk || !chk.exec(QStringLiteral("PRAGMA synchronous")) || !chk.next()
            || chk.value(0).toInt() != 2) {  // 2 = FULL
            durabilityOk = false;
            const QString w = QStringLiteral("synchronous 未生效（期望 FULL=2，实际 %1）")
                                  .arg(chk.value(0).toInt());
            durabilityWhy += (durabilityWhy.isEmpty() ? w : QStringLiteral("；") + w);
            qCritical() << "[审计] PRAGMA synchronous 回读失败:" << w;
        }
    }

    bool schemaOk = true;
    QString schemaWhy;
    const char* ddl[] = {
        "CREATE TABLE IF NOT EXISTS op_log("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " epoch INTEGER NOT NULL,"
        " ts TEXT NOT NULL,"
        " category TEXT NOT NULL,"
        " action TEXT NOT NULL,"
        " target TEXT,"
        " val TEXT,"
        " result TEXT NOT NULL,"
        " reason TEXT,"
        " auth TEXT,"
        " user TEXT,"
        " src TEXT)",
        "CREATE INDEX IF NOT EXISTS idx_op_epoch ON op_log(epoch)",
        "CREATE INDEX IF NOT EXISTS idx_op_cat ON op_log(category, epoch)"
    };
    QSqlQuery dq(d);
    for (const char* s : ddl) {
        if (!dq.exec(QString::fromLatin1(s))) {
            schemaOk = false;
            schemaWhy = dq.lastError().text();
            // DDL 失败时表可能仍可用（如索引建不出），但必须与"一切正常"区分开。
            qCritical() << "[审计] DDL 失败（schema 降级）:" << schemaWhy;
        }
    }

    QSqlQuery chk(d);
    if (!chk.exec(QStringLiteral("SELECT COUNT(*) FROM op_log"))) {
        // 表建不出来 = 文件损坏（断电写坏是现场真实场景），改名留证后重建
        m_err = chk.lastError().text();
        d.close();
        QSqlDatabase::removeDatabase(kConn);
        if (!allowRecover) {
            // 改名没成功（盘只读 / 无权限）时重建只会再失败一次。
            // 降级运行：审计写不进也不能把整机拖崩，但状态必须显式化（G-012）。
            m_ready = false;
            m_degraded = true;
            m_degradeReason = m_err;
            qCritical() << "[审计] 恢复失败，本次运行不记审计（审计库不可用）:" << m_err << p;
            return false;
        }
        qWarning() << "[审计] 库不可用，尝试恢复:" << m_err;
        tryRecoverCorrupt(p);
        return open(p, false);
    }
    // ★ G-138（2026-12-10）：schema 版本登记。放在表可用性验证之后 —— 损坏库在
    //   上面已走改名重建，不会把版本号写进坏文件。以后结构演进按版本分支迁移。
    {
        QSqlQuery ver(d);
        int schemaVer = 0;
        if (ver.exec(QStringLiteral("PRAGMA user_version")) && ver.next())
            schemaVer = ver.value(0).toInt();
        if (schemaVer < kSchemaVersion) {
            if (!ver.exec(QStringLiteral("PRAGMA user_version=%1").arg(kSchemaVersion))) {
                qWarning() << "[审计] schema 版本写入失败:" << ver.lastError().text();
            } else {
                qInfo() << "[审计] schema 版本" << schemaVer << "→" << kSchemaVersion
                        << "（已登记 user_version）";
            }
        } else if (schemaVer > kSchemaVersion) {
            qWarning() << "[审计] schema 版本" << schemaVer
                       << "高于本程序支持的" << kSchemaVersion << "，按当前结构兼容运行";
        }
    }
    // ★ G-141：启动期安全降级必须显式落状态（不阻断使用，但不能悄悄运行）。
    if (!durabilityOk || !schemaOk) {
        m_schemaDegraded = true;
        m_schemaReason = durabilityOk ? schemaWhy : durabilityWhy;
        if (!durabilityOk && !schemaOk)
            m_schemaReason += QStringLiteral("；") + schemaWhy;
        qCritical() << "[审计] 启动安全降级（审计库仍可写，但掉电安全/索引不达预期）:"
                    << m_schemaReason;
    }
    m_ready = true;
    m_err.clear();
    // ★ G-012（2026-12-09）：打开成功 → 清降级状态（含运行期写失败留下的降级）。
    //   ★ G-141：这里只清运行期降级，启动期的 m_schemaDegraded 保留。
    m_degraded = false;
    m_degradeReason.clear();
    m_writeFailStreak = 0;
    qInfo() << "[审计] 已打开:" << p;
    return true;
}

void AuditLog::tryRecoverCorrupt(const QString& path) {
    const QString bak = path + ".corrupt_"
        + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
    if (QFile::exists(path) && QFile::rename(path, bak))
        qWarning() << "[审计] 损坏库已改名留证:" << bak;
    else
        qWarning() << "[审计] 损坏库改名失败（可能无权）:" << path;
}

void AuditLog::scheduleWriteRetry() {
    if (!m_retryTimer) {
        m_retryTimer = new QTimer(this);
        m_retryTimer->setSingleShot(true);
        QObject::connect(m_retryTimer, &QTimer::timeout, this, [this]() {
            flushPendingWrites();
        });
    }
    if (!m_retryTimer->isActive()) m_retryTimer->start(1000);
}

// ★ 审计修复 B7：把待补写队列按原始时间顺序补写进库。任何一条失败即停下保留
//   剩余项并安排 1 s 后重试 —— 长导出/大库 VACUUM 持锁超时不再丢审计行。
void AuditLog::flushPendingWrites() {
    if (!m_ready || m_pendingWrites.isEmpty()) return;
    QSqlDatabase d = db();
    if (!d.isOpen()) {
        scheduleWriteRetry();
        return;
    }
    int done = 0;
    bool failed = false;
    QSqlError failErr;
    for (int i = 0; i < m_pendingWrites.size(); ++i) {
        const PendingWrite& p = m_pendingWrites.at(i);
        QSqlQuery q(d);
        q.prepare(QStringLiteral(
            "INSERT INTO op_log(epoch,ts,category,action,target,val,result,reason,auth,user,src)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,?)"));
        q.addBindValue(p.epoch);
        q.addBindValue(p.ts);
        q.addBindValue(p.rec.category);
        q.addBindValue(p.rec.action);
        q.addBindValue(p.rec.target);
        q.addBindValue(p.rec.val);
        q.addBindValue(resultKey(p.rec.result));
        q.addBindValue(p.rec.reason);
        q.addBindValue(p.rec.auth);
        q.addBindValue(p.rec.user);
        q.addBindValue(p.rec.src);
        if (!q.exec()) {
            failErr = q.lastError();
            failed = true;
            break;
        }
        qInfo() << "[审计]" << p.rec.action << "=>" << resultKey(p.rec.result)
                << (p.rec.reason.isEmpty() ? "" : p.rec.reason);
        ++done;
    }
    if (done > 0) {
        m_pendingWrites.remove(0, done);
        invalidateStats();
        emit appended();
    }
    if (failed) {
        m_err = failErr.text();
        // ★ G-012：运行期写失败显式降级；区别是这次记录仍在队列里，锁释放后会补写。
        ++m_writeFailStreak;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (!m_degraded) {
            m_degraded = true;
            m_degradeReason = m_err;
            invalidateStats();
            emit healthChanged(false, m_degradeReason);
            qCritical() << "[审计] 写入受阻，已排队" << m_pendingWrites.size()
                        << "条待补写:" << m_err;
            m_lastFailWarnAt = nowMs;
        } else if (nowMs - m_lastFailWarnAt >= 60000) {
            m_lastFailWarnAt = nowMs;
            qWarning() << "[审计] 仍写入受阻（已排队" << m_pendingWrites.size()
                       << "条，60 s 内只报一条）:" << m_err;
        }
        scheduleWriteRetry();
        return;
    }
    // ★ G-012：写成功。若此前是运行期降级（库还在、只是刚才写不进）则恢复状态。
    if (m_degraded && m_ready) {
        m_degraded = false;
        m_degradeReason.clear();
        m_writeFailStreak = 0;
        invalidateStats();
        // ★ G-141：若启动期安全降级仍在，写恢复不能对外报"健康"。
        if (m_schemaDegraded)
            emit healthChanged(false, m_schemaReason);
        else
            emit healthChanged(true, QString());
        qInfo() << "[审计] 写入恢复，审计库降级解除"
                << (m_schemaDegraded ? "（启动安全降级仍生效）" : "");
    }
}

void AuditLog::write(const Rec& r) {
    if (!m_ready) return;                       // 审计失败绝不影响主流程
    // ★ 审计修复 B7：先入队再尝试落库；落库失败（SQLITE_BUSY/LOCKED 等）时保留
    //   原始时间戳并由定时重试补写，避免导出/VACUUM 持锁期间审计行直接丢失。
    const QDateTime now = QDateTime::currentDateTime();
    m_pendingWrites.append(PendingWrite{r, now.toSecsSinceEpoch(),
                                        now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))});
    flushPendingWrites();
}

// ★ G-140（2026-12-10）：-1 = 条数不可知（库未打开 / 查询失败），0 = 真空库。
//   旧实现两种都返回 0，自检页会对着一个坏库说"本来就是空的"，追责凭据已丢却看不出来。
int AuditLog::count() const {
    if (!m_ready) return -1;
    QSqlQuery q(db());
    if (q.exec(QStringLiteral("SELECT COUNT(*) FROM op_log")) && q.next())
        return q.value(0).toInt();
    qWarning() << "[审计] 条数统计失败（返回值按 -1 处理）:" << q.lastError().text();
    return -1;
}

QVariantList AuditLog::query(const QString& fromIso, const QString& toIso,
                             const QString& category) const {
    QVariantList out;
    if (!m_ready) return out;
    const QString from = fromIso.trimmed();
    const QString to   = toIso.trimmed();

    // ★ G-061（2026-12-09）：时间过滤改走 epoch 范围（idx_op_epoch），ts 仅作显示列。
    //   旧实现按 ts >=/<= 做字符串字典序比较：依赖"同格式定长"的脆弱前提，一旦时钟
    //   回跳使 ts 与 epoch 脱钩就静默漏记录；且 ts 无索引，区间查询退化为全表扫。
    //   起止端点按本地墙钟换算，上界走半开区间（< 次日/次秒），"近 N 天"语义不变。
    qint64 lo = 0, hi = 0;
    const bool hasLo = !from.isEmpty() && audit_export::isoToEpoch(from, false, &lo);
    const bool hasHi = !to.isEmpty()   && audit_export::isoToEpoch(to,   true,  &hi);
    if (!from.isEmpty() && !hasLo)
        qWarning() << "[审计] 查询起始时间无法解析，忽略下界:" << from;
    if (!to.isEmpty() && !hasHi)
        qWarning() << "[审计] 查询截止时间无法解析，忽略上界:" << to;

    QString sql = QStringLiteral(
        "SELECT id,ts,category,action,target,val,result,reason,auth,user,src FROM op_log WHERE 1=1");
    if (hasLo) sql += QStringLiteral(" AND epoch >= ?");
    if (hasHi) sql += QStringLiteral(" AND epoch < ?");
    if (!category.isEmpty()) sql += QStringLiteral(" AND category = ?");
    sql += QStringLiteral(" ORDER BY id DESC");

    QSqlQuery q(db());
    q.prepare(sql);
    if (hasLo) q.addBindValue(lo);
    if (hasHi) q.addBindValue(hi);
    if (!category.isEmpty()) q.addBindValue(category);
    if (!q.exec()) return out;
    while (q.next()) {
        QVariantMap m;
        m["id"]       = q.value(0).toInt();
        m["time"]     = q.value(1).toString();
        m["category"] = q.value(2).toString();
        m["action"]   = q.value(3).toString();
        m["target"]   = q.value(4).toString();
        m["value"]    = q.value(5).toString();
        m["result"]   = q.value(6).toString();
        m["reason"]   = q.value(7).toString();
        m["auth"]     = q.value(8).toString();
        m["user"]     = q.value(9).toString();
        m["src"]      = q.value(10).toString();
        out.append(m);
    }
    return out;
}

QString AuditLog::exportCsvEx(const QString& fromIso, const QString& toIso, int* outCount) {
    if (outCount) *outCount = 0;
    if (!m_ready) return QString();
    return exportCsvOnConnection(db(), m_path, fromIso, toIso, outCount, nullptr);
}

QString AuditLog::exportCsvOnConnection(QSqlDatabase db, const QString& path,
                                        const QString& fromIso, const QString& toIso,
                                        int* outCount, QString* error) {
    if (outCount) *outCount = 0;
    if (error) error->clear();

    // ★ 第二轮审计 K36（2026-12-12）：改成**逐行读、逐行写**。
    //   原实现先 query() 把整个结果集物化成 QVariantList（几十万行 × 11 列
    //   的 QVariantMap），再遍历写 CSV —— RSS 与行数成正比。
    //   200 MB 库按报告的年写量估算是几十万行，2 GB 板子上足以把 GUI 卡住。
    //   现在用 forward-only 游标：内存占用与行数无关，
    //   同时保留原有的区间过滤语义（与 query() 同一套 epoch 范围条件）。
    //   ★ 端点解析必须走 audit_export::isoToEpoch（与 query() 同一份实现）：
    //     我最初在这里手写了 QDateTime::fromString(Qt::ISODate)+半边闭区间，
    //     结果与 query() 漂移 —— 纯日期上界会少一整天，且格式兼容范围也不同。
    qint64 lo = 0, hi = 0;
    const bool hasLo = !fromIso.isEmpty() && audit_export::isoToEpoch(fromIso, false, &lo);
    const bool hasHi = !toIso.isEmpty()   && audit_export::isoToEpoch(toIso,   true,  &hi);
    // ★ R2-A-14 第 ③ 点：非法日期**直接拒绝**，不能"忽略边界" ——
    //   忽略下界/上界等于把一次区间导出静默扩大成全量导出，
    //   用户以为导的是"最近一周"，实际拿到整库。
    if (!fromIso.isEmpty() && !hasLo) {
        const QString why = QStringLiteral("起始时间无法解析：%1").arg(fromIso);
        qWarning() << "[审计] 导出被拒：" << why;
        if (error) *error = why;
        return QString();
    }
    if (!toIso.isEmpty() && !hasHi) {
        const QString why = QStringLiteral("截止时间无法解析：%1").arg(toIso);
        qWarning() << "[审计] 导出被拒：" << why;
        if (error) *error = why;
        return QString();
    }

    QString where;
    if (hasLo) where += QStringLiteral(" AND epoch >= ?");
    if (hasHi) where += QStringLiteral(" AND epoch < ?");   // ★ 半开区间，与 query() 一致

    if (!db.isOpen()) {
        const QString why = QStringLiteral("数据库连接未打开");
        if (error) *error = why;
        return QString();
    }
    QSqlQuery q(db);
    q.setForwardOnly(true);       // ★ 关键：不把结果集整体缓存到客户端
    q.prepare(QStringLiteral("SELECT ts,category,action,target,val,result,reason,auth,user,src"
                             " FROM op_log WHERE 1=1") + where
              + QStringLiteral(" ORDER BY id ASC"));
    if (hasLo) q.addBindValue(lo);
    if (hasHi) q.addBindValue(hi);
    if (!q.exec()) {
        const QString why = q.lastError().text();
        qWarning() << "[审计] 导出查询失败:" << why;
        if (error) *error = why;
        return QString();
    }

    const QString dir = QFileInfo(path).absolutePath() + "/export";
    if (!QDir().mkpath(dir)) {
        const QString why = QStringLiteral("无法创建导出目录：%1").arg(dir);
        if (error) *error = why;
        return QString();
    }
    const QString stem = dir + "/操作记录_"
        + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
    // 同一秒内点两次"导出"会撞名，早先是直接覆盖 —— 运维拿到的可能是上一次那份，
    // 而界面上还显示"已导出 N 条"，属于最难发现的一类错。撞名就加 _2/_3。
    QString fn = stem + ".csv";
    for (int i = 2; QFile::exists(fn); ++i)
        fn = stem + QString("_%1.csv").arg(i);
    // ★ 审计修复 C8：导出写入同目录 .tmp 临时文件，完整写完并 fsync 后原子重命名；
    //   中断/写失败删除临时文件，不残留半成品 CSV。
    const QString tmpFn = fn + QStringLiteral(".tmp");
    QFile::remove(tmpFn);
    QFile f(tmpFn);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString why = f.errorString();
        qWarning() << "[审计] 导出失败，无法写文件:" << tmpFn << why;
        if (error) *error = why;
        return QString();
    }
    QTextStream ts(&f);
    ts.setCodec("UTF-8");
    // ★ 必须带 BOM：不带的话 Excel 按 GBK 打开，中文全乱码（现场就靠 Excel 看这个表）
    ts.setGenerateByteOrderMark(true);
    // ★ 必须走 audit_export::headerLine()（QStringLiteral 形态）：写成
    //   ts << "序号,..." 会走 QTextStream 的 const char* 重载，
    //   字节被当 Latin-1 再按 UTF-8 编一遍 → Excel 表头乱码、数据行正常。
    ts << audit_export::headerLine();
    int n = 0;
    // ★ K36：边读边写，绝不累积到容器里。
    while (q.next()) {
        if (QThread::currentThread()->isInterruptionRequested()) {
            ts.flush();
            f.close();
            QFile::remove(tmpFn);
            const QString why = QStringLiteral("任务已中止，未生成导出文件（不登记为成功导出）");
            if (error) *error = why;
            return QString();
        }
        ts << ++n << ','
           << csvCell(q.value(0).toString()) << ','    // ts
           << csvCell(q.value(1).toString()) << ','    // category
           << csvCell(q.value(2).toString()) << ','    // action
           << csvCell(q.value(3).toString()) << ','    // target
           << csvCell(q.value(4).toString()) << ','    // val
           << csvCell(resultTextFromKey(q.value(5).toString())) << ','  // result
           << csvCell(q.value(6).toString()) << ','    // reason
           << csvCell(q.value(7).toString()) << ','    // auth
           << csvCell(q.value(8).toString()) << ','    // user
           << csvCell(q.value(9).toString()) << '\n';  // src
        // 后台任务只在线程内检查退出请求，不 processEvents，更不能跨线程刷新 GUI。
    }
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
        QFile::remove(tmpFn);
        const QString why = QStringLiteral("写入失败：%1")
                                .arg(streamOk ? QStringLiteral("fsync 失败") : f.errorString());
        qWarning() << "[审计] 导出落盘失败:" << tmpFn << why;
        if (error) *error = why;
        return QString();
    }
    if (!QFile::rename(tmpFn, fn)) {
        QFile::remove(tmpFn);
        const QString why = QStringLiteral("导出文件重命名失败");
        qWarning() << "[审计] 导出落盘失败:" << tmpFn << "->" << fn;
        if (error) *error = why;
        return QString();
    }
    if (outCount) *outCount = n;
    qInfo() << "[审计] 已导出" << n << "条 ->" << fn;
    return fn;
}

bool AuditLog::exportCsvAsync(const QString& fromIso, const QString& toIso,
                              const std::function<void(const QString&, int, const QString&)>& finished) {
    if (!m_ready || m_path.isEmpty() || !finished) return false;
    const QString path = m_path;
    return startTask([path, fromIso, toIso, finished](const worker_lifecycle::WeakContext& weak) {
        int written = 0;
        QString error;
        const QString conn = QStringLiteral("ddcj_audit_export");
        QString file;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
            db.setDatabaseName(path);
            if (!db.open()) {
                error = db.lastError().text();
            } else {
                {
                    QSqlQuery bt(db);
                    if (!bt.exec(QStringLiteral("PRAGMA busy_timeout=15000")))
                        error = bt.lastError().text();
                }
                if (error.isEmpty())
                    file = exportCsvOnConnection(db, path, fromIso, toIso, &written, &error);
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(conn);
        // ★ 2026-12-15 / K26：结果回投走 WeakContext —— 对象已 detach 或已销毁时
        //   直接丢弃，不会再像旧的 `invokeMethod(this, …)` 那样投给悬空对象。
        //   逐行导出本身已有 isInterruptionRequested() 检查（见 exportCsvOnConnection），
        //   所以"中断"在这里是真的能提前结束写文件的。
        weak.deliver([file, written, error, finished](const worker_lifecycle::WeakContext& w) {
            const QPointer<AuditLog> self = w.guard<AuditLog>();
            if (!self) return;
            finished(file, written, error);
        });
    });
}

int AuditLog::purgeAll() {
    // ★ G-140：-1 = 清空失败或成功但条数不可知；不能拿 0 同时表示"空库"和"失败"。
    if (!m_ready) return -1;
    const int before = count();          // 可能为 -1（统计失败），删除仍可继续尝试
    {
        QSqlQuery q(db());
        if (!q.exec(QStringLiteral("DELETE FROM op_log"))) {
            qWarning() << "[审计] 清空失败:" << q.lastError().text();
            return -1;
        }
    }   // ★ 2026-12-15：DELETE 的 QSqlQuery 必须先析构（语句结束），否则下面
        //   VACUUM 会被 SQLite 拒绝（"SQL statements in progress"），压实永不生效。
    // DELETE 模式删行不缩文件（page_count 不变），要压回最小必须 VACUUM。
    // 不压的话界面会显示"0 条但占 20 KB"，运维以为没清干净。
    QSqlQuery v(db());
    if (!v.exec(QStringLiteral("VACUUM")))
        qWarning() << "[审计] 清空后 VACUUM 失败（文件未压缩）:" << v.lastError().text();
    qInfo() << "[审计] 手动清空"
            << (before >= 0 ? QString::number(before) : QStringLiteral("未知"))
            << "条，库压回" << bytesUncached() << "B";
    invalidateStats();
    return before;
}

bool AuditLog::startTask(std::function<void(const worker_lifecycle::WeakContext&)> worker) {
    if (m_taskBusy) return false;
    m_taskBusy = true;
    // ★ 2026-12-15：worker 现在就是线程体（与 maintainAsync 同款 QThread::create）。
    //   旧实现 `connectWorker(...)` 在调用线程同步执行完整导出/清空，
    //   thread->start() 反在工作做完之后才调用 —— GUI 冻结期间 Modbus 超时
    //   定时器停摆，闭锁屏会误报"通信中断"，且 requestInterruption 指向空转线程。
    //   ★ K26：worker 只拿 WeakContext，不捕获裸 this；析构 detach 后自然作废。
    const worker_lifecycle::WeakContext weak =
        worker_lifecycle::makeWeakContext(this, m_lifecycle);
    m_taskThread = QThread::create([weak, worker]() {
        worker(weak);                   // 整条 SQLite 导出/清空跑在后台线程
    });
    QObject::connect(m_taskThread, &QThread::finished, this, [this]() {
        m_taskThread = nullptr;
        finishTask();
    });
    // QThread::create 对象不挂在 this 下，finished 后必须自行 deleteLater，
    // 否则每次导出/清空都漏一个 QThread（旧 new QThread(this) 靠父子关系回收）。
    QObject::connect(m_taskThread, &QThread::finished, m_taskThread, &QObject::deleteLater);
    m_taskThread->start();
    return true;
}

void AuditLog::finishTask() {
    m_taskBusy = false;
    // ★ 审计修复 B7：后台任务释放锁后立刻补写排队中的审计记录。
    flushPendingWrites();
}

bool AuditLog::purgeAllAsync(const std::function<void(int, const QString&)>& finished) {
    if (!m_ready || m_path.isEmpty() || !finished) return false;
    const QString path = m_path;
    return startTask([path, finished](const worker_lifecycle::WeakContext& weak) {
        int removed = -1;
        QString error;
        // ★ 2026-12-15：**可中断**。旧实现整段没有任何取消检查，requestInterruption
        //   形同虚设 —— 关停时要么干等 VACUUM 跑完，要么等满 3 秒后对象先销毁。
        //   判据只在本线程读：alive() 是原子标志，isInterruptionRequested() 查的是
        //   自己这条线程（析构与主动取消都走它）。
        auto cancelled = [&weak]() {
            return !weak.alive()
                || QThread::currentThread()->isInterruptionRequested();
        };
        {
            const QString conn = QStringLiteral("ddcj_audit_purge");
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
                db.setDatabaseName(path);
                if (!db.open()) {
                    error = db.lastError().text();
                } else {
                    // ★ 2026-12-15：PRAGMA 的 QSqlQuery 也必须先析构 ——
                    //   QSqlQuery 存活期间语句未结束，后面 VACUUM 会被 SQLite 拒绝
                    //   （"cannot VACUUM - SQL statements in progress"）。
                    {
                        QSqlQuery bt(db);
                        if (!bt.exec(QStringLiteral("PRAGMA busy_timeout=15000")))
                            error = bt.lastError().text();
                    }
                    if (error.isEmpty() && cancelled()) {
                        error = QStringLiteral("任务已中止（进程退出/取消），清空未执行");
                    } else if (error.isEmpty()) {
                        // ★ 2026-12-15：DELETE 与 VACUUM 必须**分开两个作用域**。
                        //   同一个 QSqlQuery 还活着时（语句未结束）发 VACUUM，
                        //   SQLite 直接拒绝："cannot VACUUM - SQL statements in progress"
                        //   —— 实测清空 100 条也报这句，等于压实从来没成功过，
                        //   界面只好显示"0 条但占 20 KB"。
                        qint64 affected = -1;
                        {
                            QSqlQuery q(db);
                            if (!q.exec(QStringLiteral("DELETE FROM op_log")))
                                error = q.lastError().text();
                            else
                                affected = q.numRowsAffected();
                        }   // ← q 析构、语句结束，VACUUM 才能执行
                        if (error.isEmpty() && affected >= 0) {
                            removed = int(affected);
                            // VACUUM 是全库重写，是这里唯一不能中途打断的一步：
                            // 被取消就跳过 —— 删除已提交、库仍一致，只是没压实。
                            if (cancelled()) {
                                qInfo() << "[审计] 清空已被取消，跳过 VACUUM"
                                           "（删除已提交，文件未压实）";
                            } else {
                                QSqlQuery v(db);
                                if (!v.exec(QStringLiteral("VACUUM")))
                                    error = v.lastError().text();
                            }
                        }
                    }
                    db.close();
                }
            }
            QSqlDatabase::removeDatabase(conn);
        }
        // 通过 WeakContext 回投到本对象线程；对象已 detach/销毁时整条回调丢弃。
        weak.deliver([removed, error, finished](const worker_lifecycle::WeakContext& w) {
            const QPointer<AuditLog> self = w.guard<AuditLog>();
            if (!self) return;
            self->invalidateStats();
            self->flushPendingWrites();
            finished(removed, error);
        });
    });
}

int AuditLog::purgeOlderThan(int days) {
    if (!m_ready || days <= 0) return 0;
    const qint64 cutoff = QDateTime::currentDateTime().addDays(-days).toSecsSinceEpoch();
    QSqlQuery q(db());
    q.prepare(QStringLiteral("DELETE FROM op_log WHERE epoch < ?"));
    q.addBindValue(cutoff);
    if (!q.exec()) return 0;
    const int n = q.numRowsAffected();
    if (n > 0) { invalidateStats(); qInfo() << "[审计] 清理" << n << "条超过" << days << "天的记录"; }
    return n;
}

// ============================================================
// 保留策略第二道闸：体积上限
//
// 为什么不能只按时间：
//   实测单行 139 B（含两个索引）。730 天 × 50 条/天 = 4.8 MB，没问题；
//   但语音指令密集、或哪天出 bug 慢速循环下发（防连点只挡在途，挡不住每秒一次），
//   730 天 × 10 万条/天 就是 10 GB —— eMMC 填满，屏直接起不来。没人会盯着这个。
//
// 删法：按 id 升序（= 时间顺序，id 是 AUTOINCREMENT）分批删，不依赖 epoch 索引扫描。
// ============================================================
qint64 AuditLog::bytesUncached() const {
    if (!m_ready) {
        // 未打开时退回文件大小（打开失败也要能在界面上看到"它有多大"）
        return QFileInfo(m_path).size();
    }
    qint64 pages = 0, psz = 0;
    QSqlQuery q(db());
    if (q.exec(QStringLiteral("PRAGMA page_count")) && q.next())     pages = q.value(0).toLongLong();
    if (q.exec(QStringLiteral("PRAGMA page_size"))  && q.next())     psz   = q.value(0).toLongLong();
    if (pages > 0 && psz > 0) return pages * psz;
    return QFileInfo(m_path).size();
}

qint64 AuditLog::dbBytes() const { return bytesUncached(); }

int AuditLog::execDelete(const QString& sql, int bindLimit) {
    QSqlQuery q(db());
    q.prepare(sql);
    q.addBindValue(bindLimit);
    if (!q.exec()) {
        qWarning() << "[审计] 删除失败:" << q.lastError().text();
        return 0;
    }
    return q.numRowsAffected();
}

int AuditLog::enforceSizeCap(qint64 maxBytes) {
    if (!m_ready || maxBytes <= 0) return 0;
    int total = 0;
    // ★ 这里有个坑必须先处理掉：
    //   DELETE 模式下 DELETE FROM 只把页标成"空闲"，page_count 不变，
    //   所以"删一批 → 量文件 → 还超就再删"这种写法，文件永远不缩，循环会一路删到空表。
    //   正确做法：按实测均值算出"要删多少行"，删完 VACUUM 才量得准，最多 4 轮收敛。
    for (int round = 0; round < 4; ++round) {
        const qint64 cur = bytesUncached();
        if (cur <= maxBytes) break;
        const int rows = count();
        if (rows < 0) {
            qWarning() << "[审计] 体积闸：条数统计失败，跳过本轮删除（不能按 0 行处理）";
            break;
        }
        if (rows <= 0) break;
        const double avg = double(cur) / double(rows);
        const qint64 excess = cur - maxBytes;
        int n = int(double(excess) / (avg > 1.0 ? avg : 139.0)) + 10;
        // 兜底：永远至少留一条（最新的）—— 体积闸的作用是控制占用，不是抹掉证据
        if (n >= rows) n = rows - 1;
        if (n <= 0) break;
        const int got = execDelete(QStringLiteral(
            "DELETE FROM op_log WHERE id IN ("
            " SELECT id FROM op_log ORDER BY id ASC LIMIT ?)"), n);
        if (got <= 0) break;
        total += got;
        vacuum();                       // 不压实就量不出真实大小
    }
    const qint64 after = bytesUncached();
    if (total > 0)
        qWarning() << "[审计] 体积超限，已删最老的" << total << "条，现"
                   << kbText(after) << "/ 上限" << kbText(maxBytes);
    if (after > maxBytes)
        qWarning() << "[审计] 体积仍超上限（SQLite 空库约 20 KB，上限设得太小或单条记录过大），"
                      "已保留最新记录不再删";
    if (total > 0) invalidateStats();
    return total;
}

bool AuditLog::vacuum() {
    if (!m_ready) return false;
    QSqlQuery q(db());
    // DELETE 模式下 DELETE FROM 只把页标成空闲，文件大小不变。
    // 平时靠空闲页复用自限，但一旦把保留期从 2 年改成 90 天，文件还是原来那么大 ——
    // 所以大幅清理后必须 VACUUM 才会真的缩回去。
    if (!q.exec(QStringLiteral("VACUUM"))) {
        qWarning() << "[审计] VACUUM 失败:" << q.lastError().text();
        return false;
    }
    invalidateStats();   // 压实后 page_count/文件大小变了
    return true;
}

static QString kbText(qint64 bytes) {
    if (bytes >= 1024 * 1024) return QString::number(double(bytes) / 1024.0 / 1024.0, 'f', 1) + " MB";
    return QString::number(double(bytes) / 1024.0, 'f', 1) + " KB";
}

int AuditLog::maintain(int days, qint64 maxBytes) {
    if (!m_ready) return 0;
    const int before = count();
    const qint64 bytesBefore = bytesUncached();

    int removed = purgeOlderThan(days);
    removed += enforceSizeCap(maxBytes);

    // 删得多就压实：否则文件大小会一直停在历史峰值，运维看到"没记录却占 200 MB"会以为坏了
    if (before > 0 && removed * 100 >= before * 15) {
        if (vacuum())
            qInfo() << "[审计] 已 VACUUM:" << kbText(bytesBefore) << "->"
                    << kbText(bytesUncached());
    }
    if (removed > 0) {
        const int after = count();
        qInfo() << "[审计] 保留策略执行完毕：删" << removed << "条，剩"
                << (after >= 0 ? QString::number(after) : QStringLiteral("未知"))
                << "条 /" << kbText(bytesUncached()) << "（上限"
                << days << "天 &" << kbText(maxBytes) << "）";
    }
    return removed;
}

// ★ G-104（2026-12-09）：后台维护（独立连接）。与 maintain() 同口径：时间闸 + 体积闸
//   + 按需 VACUUM，只是全部在后台线程跑，主线程的通信/UI 定时器不受影响。
//   SQLite 连接不能跨线程，所以这里新开一条连接（同库文件、不同连接名），
//   线程结束即 removeDatabase；同一时刻只允许一轮（m_maintThread->isRunning 守卫）。
void AuditLog::maintainAsync(int days, qint64 maxBytes) {
    if (!m_ready || m_path.isEmpty()) return;
    if (m_maintThread && m_maintThread->isRunning()) return;
    const QString path = m_path;
    m_maintThread = QThread::create([path, days, maxBytes]() {
        const QString conn = QStringLiteral("ddcj_audit_maint");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
            db.setDatabaseName(path);
            if (!db.open()) {
                qWarning() << "[审计] 后台维护：打开失败:" << db.lastError().text();
            } else {
                // ★ 第二轮审计 K35（2026-12-12）：维护连接也必须设 busy_timeout。
                //   它与主连接是**两个连接写同一个库文件** —— 不设的话，维护线程
                //   一拿写锁，主线程那条审计写就立刻 SQLITE_BUSY 失败。
                {
                    QSqlQuery bt(db);
                    if (!bt.exec(QStringLiteral("PRAGMA busy_timeout=15000")))
                        qWarning() << "[审计] 后台维护 busy_timeout 设置失败:"
                                   << bt.lastError().text();
                }
                const qint64 cutoff = QDateTime::currentDateTime().addDays(-days).toSecsSinceEpoch();
                int removed = 0;
                {
                    QSqlQuery q(db);
                    q.prepare(QStringLiteral("DELETE FROM op_log WHERE epoch < ?"));
                    q.addBindValue(cutoff);
                    if (q.exec()) removed = q.numRowsAffected();
                }
                // 体积闸：按均值估"要删多少行"，删完 VACUUM 才量得准，最多 4 轮
                for (int round = 0; round < 4; ++round) {
                    if (QThread::currentThread()->isInterruptionRequested()) break;
                    const qint64 cur = QFileInfo(path).size();
                    if (cur <= maxBytes) break;
                    int rows = 0;
                    {
                        QSqlQuery q(db);
                        if (q.exec(QStringLiteral("SELECT COUNT(*) FROM op_log")) && q.next())
                            rows = q.value(0).toInt();
                    }
                    if (rows <= 0) break;
                    const double avg = double(cur) / double(rows);
                    const qint64 excess = cur - maxBytes;
                    int n = int(double(excess) / (avg > 1.0 ? avg : 139.0)) + 10;
                    if (n >= rows) n = rows - 1;   // 永远至少留最新一条
                    if (n <= 0) break;
                    int got = 0;
                    {
                        QSqlQuery q(db);
                        q.prepare(QStringLiteral(
                            "DELETE FROM op_log WHERE id IN ("
                            " SELECT id FROM op_log ORDER BY id ASC LIMIT ?)"));
                        q.addBindValue(n);
                        if (q.exec()) got = q.numRowsAffected();
                    }
                    if (got <= 0) break;
                    removed += got;
                    QSqlQuery q(db);
                    if (!q.exec(QStringLiteral("VACUUM")))
                        qWarning() << "[审计] 后台 VACUUM 失败:" << q.lastError().text();
                }
                {
                    // ★ K35：这条以前是**无条件** VACUUM —— 每 6 小时一次，
                    //   不管这次到底删了几行。VACUUM 会把整个库重写一遍，
                    //   eMMC 写放大量级是"库多大就写多少"，而审计库长期只有几百 KB~几 MB。
                    //   现在按"实际删了多少"决定：删得足够多（或体积确实超闸）
                    //   才压实一次；没删东西就完全不写盘。
                    const qint64 curBytes = QFileInfo(path).size();
                    const bool overQuota = curBytes > maxBytes;
                    if (audit_maint::shouldVacuum(removed, curBytes, maxBytes)) {
                        QSqlQuery q(db);
                        if (!q.exec(QStringLiteral("VACUUM")))
                            qWarning() << "[审计] 后台 VACUUM 失败:" << q.lastError().text()
                                       << "（" << audit_maint::vacuumReason(removed, curBytes, maxBytes) << "）";
                        else
                            qInfo() << "[审计] 后台已 VACUUM:" << kbText(curBytes) << "->"
                                    << kbText(QFileInfo(path).size())
                                    << "（" << audit_maint::vacuumReason(removed, curBytes, maxBytes) << "）";
                    } else if (!overQuota) {
                        qInfo() << "[审计] 本轮未压实：" << audit_maint::vacuumReason(removed, curBytes, maxBytes);
                    }
                }
                db.close();
                qInfo() << "[审计] 后台维护完成：删" << removed << "条，现"
                        << kbText(QFileInfo(path).size()) << "（保留" << days
                        << "天 &" << kbText(maxBytes) << "）";
            }
        }
        QSqlDatabase::removeDatabase(conn);
    });
    QObject::connect(m_maintThread, &QThread::finished, m_maintThread, &QObject::deleteLater);
    // ★ 审计修复 B6：后台清理/压实改动了行数与文件体积，但主线程统计缓存 m_statsCache
    //   原来没人作废 → 统计卡一直显示清理前的条数/占用直到下次写入。线程结束后回到
    //   所属主线程（context=this）清缓存，让下一次 stats() 重新查询。
    QObject::connect(m_maintThread, &QThread::finished, this, [this]() {
        invalidateStats();
        flushPendingWrites();
    });
    m_maintThread->start();
}

QVariantMap AuditLog::stats() const {
    if (m_statsValid) return m_statsCache;   // 8 s 轮询之间没有写入/清理，直接复用
    QVariantMap m;
    m["ready"]   = m_ready;
    // ★ G-012（2026-12-09）：降级状态随统计卡一起暴露，自检/界面不必再猜。
    m["degraded"] = degraded();          // ★ G-141：含启动期安全降级
    m["degradedReason"] = degradedReason();
    m["path"]    = m_path;
    // ★ G-140：rows = -1 表示条数不可知；rowsKnown 让界面能区分"0 条"与"读不到"。
    const int rows = m_ready ? count() : -1;
    m["rows"]    = rows;
    m["rowsKnown"] = (rows >= 0);
    m["bytes"]   = bytesUncached();
    m["days"]    = kRetentionDays;
    m["maxMB"]   = double(kMaxBytes) / 1024.0 / 1024.0;
    if (m_ready) {
        QSqlQuery q(db());
        if (q.exec(QStringLiteral("SELECT MIN(ts),MAX(ts) FROM op_log")) && q.next()) {
            m["oldest"] = q.value(0).toString();
            m["newest"] = q.value(1).toString();
        }
    }
    m_statsCache = m;
    m_statsValid = true;
    return m;
}
