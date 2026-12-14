// ============================================================
// 操作轨迹实现
// ------------------------------------------------------------
// 内存里只留最近 kKeep 条已收尾轨迹（够"刚才那次操作"用），
// 完整历史靠 run.log 的顺序 —— 轨迹的每一段都实时写了日志，
// 所以即使进程重启，也能从 run.log 里按轨迹号把过程拼回来。
// ============================================================

#include "optrace.h"
#include "frame_watch.h"   // K39：轨迹耗时使用单调时钟，墙钟只用于 id/展示

#include <QDateTime>
#include <QDebug>
#include <QMutex>
#include <QMutexLocker>
#include <QVariantMap>
#include <QVector>

namespace {

constexpr int    kKeep   = 50;      // 内存里保留最近多少条已收尾轨迹
constexpr qint64 kIdleMs = 8000;    // 空闲多久算这次操作结束（回读超时 3.5s，留足余量）

struct Stage {
    qint64  atMonoMs = 0;
    qint64  atWallMs = 0;
    QString phase;
    QString detail;
    bool    ok = true;
};

struct Trace {
    QString id;
    QString action;
    QString auth;
    qint64  startMonoMs = 0;
    qint64  lastMonoMs  = 0;
    qint64  startWallMs = 0; // 仅用于界面显示开始时间
    bool    bad     = false;      // 出现过失败阶段
    bool    interrupted = false;  // 被新操作打断：没有正常终态，不得标成功
    bool    open    = true;
    QString summary;
    QVector<Stage> stages;
};

QMutex         g_mx;
bool           g_open = false;
Trace          g_cur;
QVector<Trace> g_done;
int            g_seq  = 0;

void openLocked(const QString& action)
{
    if (++g_seq > 999999) g_seq = 1;
    g_cur = Trace();
    g_cur.id      = QStringLiteral("OP-%1-%2")
                        .arg(QDateTime::currentDateTime().toString(QStringLiteral("MMdd-HHmmss")))
                        .arg(g_seq % 100, 2, 10, QChar('0'));
    g_cur.action  = action;
    g_cur.startMonoMs = frame_watch::monotonicMs();
    g_cur.lastMonoMs  = g_cur.startMonoMs;
    g_cur.startWallMs = QDateTime::currentMSecsSinceEpoch();
    g_cur.open    = true;
    g_open        = true;
}

// 收尾并返回汇总行（调用方在锁外 qInfo，避免持锁做 IO）
QString closeLocked(const QString& summary, bool ok)
{
    if (!g_open) return QString();
    if (!ok) g_cur.bad = true;
    if (g_cur.interrupted) g_cur.bad = true;
    g_cur.summary = summary;
    g_cur.open    = false;

    const qint64 end = frame_watch::monotonicMs();
    g_cur.lastMonoMs = end;
    const QString result = g_cur.interrupted ? QStringLiteral("未收尾")
                           : (g_cur.bad ? QStringLiteral("失败") : QStringLiteral("完成"));
    QString line = QStringLiteral("%1 %2 · %3 · %4 ms · %5 段")
                       .arg(g_cur.id, g_cur.action, result)
                       .arg(end - g_cur.startMonoMs)
                       .arg(g_cur.stages.size());
    if (!summary.isEmpty()) line += QStringLiteral(" · ") + summary;

    g_done.prepend(g_cur);
    while (g_done.size() > kKeep) g_done.removeLast();

    g_open = false;
    g_cur  = Trace();
    return line;
}

} // namespace

// ============================================================

QString OpTrace::begin(const QString& action, const QString& auth)
{
    QString closed, id;
    {
        QMutexLocker lk(&g_mx);
        if (g_open) {
            g_cur.interrupted = true;
            closed = closeLocked(QStringLiteral("被新操作打断"), false);
        }
        openLocked(action);
        g_cur.auth = auth;
        id = g_cur.id;
    }
    if (!closed.isEmpty()) qInfo().noquote() << "[轨迹]" << closed;
    qInfo().noquote() << "[轨迹]"
                      << QStringLiteral("%1 开始 · %2%3")
                             .arg(id, action,
                                  auth.isEmpty() ? QString()
                                                 : QStringLiteral(" · 认证=") + auth);
    return id;
}

void OpTrace::stage(const QString& phase, const QString& detail, bool ok)
{
    QString line;
    {
        QMutexLocker lk(&g_mx);
        if (!g_open) openLocked(phase);         // 隐式轨迹（无认证的直接下发）

        Stage s;
        s.atMonoMs = frame_watch::monotonicMs();
        s.atWallMs = QDateTime::currentMSecsSinceEpoch();
        s.phase  = phase;
        s.detail = detail;
        s.ok     = ok;
        if (!ok) g_cur.bad = true;
        g_cur.lastMonoMs = s.atMonoMs;
        g_cur.stages.append(s);

        line = QStringLiteral("%1 · %2 · %3%4")
                   .arg(g_cur.id, phase, detail,
                        ok ? QString() : QStringLiteral("（失败）"));
    }
    qInfo().noquote() << "[轨迹]" << line;
}

void OpTrace::end(bool ok, const QString& summary)
{
    QString line;
    {
        QMutexLocker lk(&g_mx);
        line = closeLocked(summary, ok);
    }
    if (!line.isEmpty()) qInfo().noquote() << "[轨迹]" << line;
}

void OpTrace::idleTick()
{
    QString line;
    {
        QMutexLocker lk(&g_mx);
        if (!g_open) return;
        const qint64 now = frame_watch::monotonicMs();
        if (now - g_cur.lastMonoMs < kIdleMs) return;
        line = closeLocked(QString(), true);
    }
    if (!line.isEmpty()) qInfo().noquote() << "[轨迹]" << line;
}

void OpTrace::clear()
{
    QMutexLocker lk(&g_mx);
    g_done.clear();
    g_open = false;
    g_cur  = Trace();
}

bool    OpTrace::active()    { QMutexLocker lk(&g_mx); return g_open; }
QString OpTrace::currentId() { QMutexLocker lk(&g_mx); return g_open ? g_cur.id : QString(); }

QVariantList OpTrace::recent(int n)
{
    // ★ G-197（2026-12-10）：锁内只拷贝 QVector（QString 隐式共享，拷贝代价低），
    //   QDateTime/字符串格式化全部放到锁外。原实现持锁做全部打包，UI 拉轨迹时
    //   会和通信线程的 stage()/begin() 争锁，界面卡顿还会拖慢同一线程上的超时定时器。
    QVector<Trace> snap;
    Trace cur;
    bool curOpen = false;
    {
        QMutexLocker lk(&g_mx);
        curOpen = g_open && !g_cur.stages.isEmpty();
        if (curOpen) cur = g_cur;
        const int budget = n - (curOpen ? 1 : 0);
        const int cnt = qMin(qMax(budget, 0), g_done.size());
        snap.reserve(cnt);
        for (int i = 0; i < cnt; ++i) snap.append(g_done.at(i));
    }

    auto pack = [](const Trace& t, bool stillOpen) {
        QVariantList stages;
        for (const Stage& s : t.stages) {
            stages.append(QVariantMap{
                { QStringLiteral("t"),
                  QDateTime::fromMSecsSinceEpoch(s.atWallMs).toString(QStringLiteral("HH:mm:ss.zzz")) },
                { QStringLiteral("phase"),  s.phase  },
                { QStringLiteral("detail"), s.detail },
                { QStringLiteral("ok"),     s.ok     },
            });
        }
        // 未收尾的那条耗时要现算：它还没有 lastMs 意义上的"结尾"
        const qint64 endMs = stillOpen ? frame_watch::monotonicMs() : t.lastMonoMs;
        return QVariantMap{
            { QStringLiteral("id"),     t.id },
            { QStringLiteral("action"), t.action },
            { QStringLiteral("auth"),   t.auth },
            { QStringLiteral("start"),
              QDateTime::fromMSecsSinceEpoch(t.startWallMs).toString(QStringLiteral("HH:mm:ss")) },
            { QStringLiteral("durMs"),  int(qMax<qint64>(0, endMs - t.startMonoMs)) },
            { QStringLiteral("ok"),     !t.bad && !t.interrupted },
            { QStringLiteral("interrupted"), t.interrupted },
            { QStringLiteral("result"), t.interrupted ? QStringLiteral("未收尾")
                                  : (t.bad ? QStringLiteral("失败") : QStringLiteral("完成")) },
            { QStringLiteral("open"),   stillOpen },
            { QStringLiteral("stages"), stages },
        };
    };

    QVariantList out;
    // 正在进行的那条排最前。否则操作刚按下时界面空着 —— 要等空闲 8 s 收尾
    // 才出现，看起来就是"按了没反应"，而这恰恰是要靠轨迹解释的那类现象。
    if (curOpen) out.append(pack(cur, true));
    for (const Trace& t : snap) out.append(pack(t, false));
    return out;
}
