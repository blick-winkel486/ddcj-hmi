#include "record_store.h"

#include <QRegularExpression>
#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QFileInfo>

#include <algorithm>

// ------------------------------------------------------------
// 布局文件定位/加载（只被记录区用）
// ------------------------------------------------------------
static QString layoutFilePath(const QString& env, const QString& fname)
{
    const QByteArray e = qgetenv(env.toLatin1().constData());
    const QString v = QString::fromLocal8Bit(e).trimmed();
    if (!v.isEmpty()) return v;
    return QCoreApplication::applicationDirPath() + QStringLiteral("/data/") + fname;
}

static Evt::Layout loadLayoutFile(const QString& env, const QString& fname,
                                  const Evt::Layout& base, QString* msg)
{
    const QString path = layoutFilePath(env, fname);
    QFile f(path);
    if (!f.exists()) {
        *msg = QStringLiteral("未找到 %1 —— 用内置结构（每条只显示原始字）").arg(path);
        return base;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        *msg = QStringLiteral("打不开 %1（%2）—— 用内置结构").arg(path, f.errorString());
        return base;
    }
    QString err;
    const Evt::Layout l = Evt::fromJson(f.readAll(), base, &err);
    if (!l.valid) {
        // 写错的布局比没有布局更危险：它会把 A 字段的字当成 B 字段显示，
        // 而且界面看起来"有解析"，没人会怀疑。所以直接退回内置并说明原因。
        *msg = QStringLiteral("%1 不能用（%2）—— 已退回内置结构").arg(QFileInfo(path).fileName(), err);
        return base;
    }
    *msg = QStringLiteral("已加载 %1（%2 个字段）").arg(QFileInfo(path).fileName())
               .arg(l.fields.size());
    return l;
}

RecordStore::RecordStore(const QVariantList& seedEvents, QObject* parent)
    : QObject(parent), m_events(seedEvents) {}

// ------------------------------------------------------------
// G-034：双源合并去重（纯逻辑，未读块时 events() 直接返回本地缓冲）
// ------------------------------------------------------------
namespace {
QString normalizedTime(const QString& raw)
{
    // 主板 BCD 时间与屏侧 "MM-dd hh:mm:ss" 的年份宽度可能不同；
    // 去年前缀只保留月日时分秒，才能把同一条记录对上。
    static const QRegularExpression re(
        QStringLiteral("(\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2})"));
    const QRegularExpressionMatch m = re.match(raw);
    return m.hasMatch() ? m.captured(1) : raw.trimmed();
}

QString stableId(const QVariantMap& e)
{
    // requestId 是屏侧动作身份；boardId/idx 是主板记录身份。类型/文本/值不是身份，
    // 任一时间缺失时绝不能用它们把两次真实操作合并成一条。
    return e.value(QStringLiteral("requestId")).toString().trimmed();
}

QString stableBoardId(const QVariantMap& e)
{
    return e.value(QStringLiteral("boardId")).toString().trimmed();
}
} // namespace

QString RecordMerge::eventKey(const QVariantMap& e)
{
    return QStringLiteral("%1|%2|%3|%4")
        .arg(e.value(QStringLiteral("type")).toInt())
        .arg(normalizedTime(e.value(QStringLiteral("time")).toString()),
             e.value(QStringLiteral("text")).toString(),
             e.value(QStringLiteral("value")).toString());
}

bool RecordMerge::sameEvent(const QVariantMap& a, const QVariantMap& b)
{
    if (eventKey(a) == eventKey(b)) {
        // 两边都没有时间、又没有任何稳定关联键时，空键相同不代表同一条记录。
        const QString ta = normalizedTime(a.value(QStringLiteral("time")).toString());
        const QString tb = normalizedTime(b.value(QStringLiteral("time")).toString());
        if (!ta.isEmpty() || !tb.isEmpty()) return true;
        const QString ra = stableId(a), rb = stableId(b);
        const QString ba = stableBoardId(a), bb = stableBoardId(b);
        return (!ra.isEmpty() && ra == rb) || (!ba.isEmpty() && ba == bb);
    }
    // R2-F-28 / R2-A-27：类型、文本、值相同只是内容相同，不能证明动作相同。
    // 缺时间时只有非空稳定 requestId/主板记录 ID 相等才允许关联；否则保留两条。
    const QString ra = stableId(a), rb = stableId(b);
    if (!ra.isEmpty() && ra == rb) return true;
    const QString ba = stableBoardId(a), bb = stableBoardId(b);
    return !ba.isEmpty() && ba == bb;
}

QVariantList RecordMerge::merge(const QVariantList& board, const QVariantList& local)
{
    QVariantList out = board;                 // 主板记录是权威来源，顺序即块的顺序
    for (const QVariant& lv : local) {
        const QVariantMap le = lv.toMap();
        bool dup = false;
        for (const QVariant& bv : board) {
            if (sameEvent(bv.toMap(), le)) { dup = true; break; }
        }
        if (!dup) out.append(le);
    }
    // 全部条目都有时间时才按时间倒序；只要有解不出时间的，保持"主板在前、本地在后"的
    // 稳定顺序 —— 拿空串参与排序会把它顶到最前，反而打乱真实的时序。
    bool allTimed = true;
    for (const QVariant& v : out) {
        if (normalizedTime(v.toMap().value(QStringLiteral("time")).toString()).isEmpty()) {
            allTimed = false; break;
        }
    }
    if (allTimed) {
        std::stable_sort(out.begin(), out.end(),
                         [](const QVariant& a, const QVariant& b) {
            return normalizedTime(a.toMap().value(QStringLiteral("time")).toString())
                 > normalizedTime(b.toMap().value(QStringLiteral("time")).toString());
        });
    }
    return out;
}

void RecordStore::addEvent(const QVariantMap& e)
{
    m_events.prepend(e);
    if (m_events.size() > 200) m_events.removeLast();
    emit eventsChanged();
}

int RecordStore::clearLocal(int type)
{
    // 只清屏侧这份列表。主板那两个区由线圈 8/9 自己清，这里不重复下发。
    //
    // ★ 第二轮审计 K10（2026-12-12）：光清 m_events 是**不够的**。
    //   原实现只清 m_events，而 m_rawEvt/m_rawOp 与 m_evtSeen/m_opSeen 原样留着，
    //   于是 events() 里 boardEvents() 立刻把**清除前缓存的那些主板记录**
    //   重新合并回来 —— "屏侧列表已清"与实际显示不符，而且用户会以为
    //   清记录根本没生效（或者以为主板没清）。旧记录要等下一次记录区
    //   成功刷新（最长 10 秒）才真正消失，中间这段时间显示的是错的。
    //
    //   现在按 type 失效**对应的那一块**：
    //     type 0（告警/事件）→ 清 m_rawEvt、m_evtSeen、m_evtSig、m_layEvt 保留布局
    //     type 1（操作）      → 清 m_rawOp、m_opSeen、m_opSig
    //     type < 0（两块都清）→ 两套都失效
    //   把 m_xxxSeen 置 false 是关键：events() 的第一句判据是
    //   `if (!m_evtSeen && !m_opSeen) return m_events;` —— 两块都没"看到"过时
    //   本地缓冲就是唯一事实源，旧主板缓存不会再被合并进来。
    int n = 0;
    for (int i = m_events.size() - 1; i >= 0; --i) {
        const int t = m_events.at(i).toMap()["type"].toInt();
        if (type < 0 || t == type) { m_events.removeAt(i); ++n; }
    }
    // ★ K10：块缓存同步失效。只清对应的那一块，别把另一块也误标"没读到"——
    //   那会让另一个区的真实记录也一并消失，属于"清 A 把 B 也清了"。
    //   校验和复位到 -1（与成员初值一致）：下一块到达时 sig != -1 必定为真，
    //   那条"条数/首条"的日志会正常打出一次 —— 这正是清完记录后最需要看到的。
    if (type < 0 || type == 0) {
        m_rawEvt.clear();
        m_evtSeen = false;
        m_evtSig  = -1;
    }
    if (type < 0 || type == 1) {
        m_rawOp.clear();
        m_opSeen = false;
        m_opSig  = -1;
    }
    emit eventsChanged();
    emit blockChanged();
    return n;
}

QVariantList RecordStore::events() const
{
    // 链路未通（两块都没读到）：本地缓冲就是当前唯一事实源。
    if (!m_evtSeen && !m_opSeen) return m_events;
    QVariantList board = boardEvents(0);
    board += boardEvents(1);
    return RecordMerge::merge(board, m_events);
}

QVariantList RecordStore::operations() const
{
    QVariantList out;
    for (const QVariant& v : events()) {
        const QVariantMap e = v.toMap();
        if (e.value(QStringLiteral("type")).toInt() == 1) out.append(e);
    }
    return out;
}

QVariantList RecordStore::boardEvents(int which) const
{
    QVariantList out;
    const QVariantMap d = blockInfo(which);
    if (!d.value(QStringLiteral("seen")).toBool()) return out;
    const QVariantList recs = d.value(QStringLiteral("records")).toList();
    for (const QVariant& rv : recs) {
        const QVariantMap r = rv.toMap();
        const QVariantList vals = r.value(QStringLiteral("values")).toList();
        // 布局字段名是配置出来的（Q7 未定），按语义找；找不到就退回原始字。
        auto field = [&vals](const QStringList& names) {
            for (const QString& n : names) {
                for (const QVariant& v : vals) {
                    const QVariantMap f = v.toMap();
                    if (f.value(QStringLiteral("name")).toString().contains(n))
                        return f.value(QStringLiteral("text")).toString();
                }
            }
            return QString();
        };
        QVariantMap e;
        e.insert(QStringLiteral("time"),  field({QStringLiteral("时间")}));
        e.insert(QStringLiteral("type"),  which);
        QString text  = field({QStringLiteral("描述"), QStringLiteral("操作"),
                               QStringLiteral("事件"), QStringLiteral("内容"),
                               QStringLiteral("类型")});
        QString value = field({QStringLiteral("数值"), QStringLiteral("数据"),
                               QStringLiteral("值")});
        if (text.isEmpty() && value.isEmpty()) {
            QStringList parts;
            for (const QVariant& v : vals) {
                const QVariantMap f = v.toMap();
                parts << QStringLiteral("%1=%2")
                             .arg(f.value(QStringLiteral("name")).toString(),
                                  f.value(QStringLiteral("text")).toString());
            }
            text = parts.isEmpty() ? r.value(QStringLiteral("raw")).toString()
                                   : parts.join(QLatin1Char(' '));
        }
        e.insert(QStringLiteral("text"),  text);
        e.insert(QStringLiteral("value"), value);
        // 级别只在告警区有语义；布局没给就不能编一个严重度。
        e.insert(QStringLiteral("level"),
                 which == 0 ? field({QStringLiteral("级别"), QStringLiteral("等级")}).toInt()
                            : 0);
        e.insert(QStringLiteral("sim"),   false);
        e.insert(QStringLiteral("board"), true);
        e.insert(QStringLiteral("idx"),   r.value(QStringLiteral("idx")));
        // 主板稳定 ID 必须与布局无关：优先原始字（同一槽位回读内容相同），
        // 槽位 idx 仅在没有原始字时兜底。绝不能拿可读字段文本冒充身份。
        const QString raw = r.value(QStringLiteral("raw")).toString().trimmed();
        e.insert(QStringLiteral("boardId"),
                 which == 1 && !raw.isEmpty() ? QStringLiteral("op:%1").arg(raw) : QString());
        e.insert(QStringLiteral("requestId"), r.value(QStringLiteral("requestId")));
        out.append(e);
    }
    return out;
}

int RecordStore::pruneLocalAgainstBoard(int which)
{
    if (!(which == 0 ? m_evtSeen : m_opSeen)) return 0;
    const QVariantList board = boardEvents(which);
    if (board.isEmpty()) return 0;
    int n = 0;
    for (int i = m_events.size() - 1; i >= 0; --i) {
        const QVariantMap le = m_events.at(i).toMap();
        if (le.value(QStringLiteral("type")).toInt() != which) continue;
        for (const QVariant& bv : board) {
            if (RecordMerge::sameEvent(bv.toMap(), le)) {
                m_events.removeAt(i);
                ++n;
                break;                 // 主板已回读 → 屏侧这条缓冲不再需要
            }
        }
    }
    if (n) emit eventsChanged();
    return n;
}

void RecordStore::applyBlock(int which, const QVector<quint16>& raw)
{
    if (which == 0) { m_rawEvt = raw; m_evtSeen = true; }
    else            { m_rawOp  = raw; m_opSeen  = true; }

    // 只在内容真变了的时候打一条。每 10 秒无条件打会把 run.log 灌满，
    // 而这个日志正是"主板到底给没给记录、解出来对不对"的唯一证据，不能被淹掉。
    // ★ G-059（2026-12-09）：校验和覆盖**整块**（原实现 i < 40 截断）。有效条数末字
    //   与新增记录大多在块尾，只算前 40 字会出现"条数 19→20 却不打日志"——
    //   这条日志是联调期"主板到底给没给记录"的唯一证据，覆盖不全就会误判
    //   "记录区从未变化"。
    // R2-A-37：无符号回绕有确定语义，避免长块连乘触发 signed overflow UB。
    quint64 sig = quint64(raw.size());
    for (int i = 0; i < raw.size(); ++i) sig = sig * quint64(131) + quint64(raw.at(i));
    quint64& lastSig = (which == 0) ? m_evtSig : m_opSig;
    bool& sigValid = (which == 0) ? m_evtSigValid : m_opSigValid;
    const bool changed = !sigValid || sig != lastSig;
    if (changed) {
        lastSig = sig;
        sigValid = true;
        const QVariantMap d = blockInfo(which);
        QString first;
        const QVariantList recs = d.value(QStringLiteral("records")).toList();
        if (!recs.isEmpty()) {
            const QVariantMap r0 = recs.first().toMap();
            const QVariantList vals = r0.value(QStringLiteral("values")).toList();
            if (vals.isEmpty()) first = r0.value(QStringLiteral("raw")).toString();
            else for (const QVariant& v : vals) {
                const QVariantMap fv = v.toMap();
                if (!first.isEmpty()) first += QStringLiteral(" ");
                first += fv.value(QStringLiteral("name")).toString()
                       + QLatin1Char('=') + fv.value(QStringLiteral("text")).toString();
            }
        }
        qInfo().noquote() << "[记录]" << (which == 0 ? "告警区" : "操作区")
                          << "条数" << d.value(QStringLiteral("count")).toInt()
                          << "首条:" << (first.isEmpty() ? QStringLiteral("（空）") : first);
    }
    // G-034：主板回读覆盖的本地缓冲条目就地删除；块变了要让事件页重取统一视图
    // （原来只发 blockChanged，events 主绑定不会刷新）。
    pruneLocalAgainstBoard(which);
    if (changed) emit eventsChanged();
    emit blockChanged();
}

QVariantMap RecordStore::blockInfo(int which) const
{
    const bool alarm = (which == 0);
    const Evt::Layout& lay = alarm ? m_layEvt : m_layOp;
    const QVector<quint16>& raw = alarm ? m_rawEvt : m_rawOp;
    const bool seen = alarm ? m_evtSeen : m_opSeen;

    QVariantMap m;
    m.insert(QStringLiteral("which"), which);
    m.insert(QStringLiteral("title"), alarm ? QStringLiteral("告警事件区 0x0200")
                                            : QStringLiteral("操作记录区 0x0D00"));
    m.insert(QStringLiteral("seen"), seen);
    if (!seen) {
        m.insert(QStringLiteral("ok"), false);
        m.insert(QStringLiteral("error"),
                 QStringLiteral("还没读到这块。可能是通信没通，或主板未实现该区（已自动停读）。"));
        m.insert(QStringLiteral("source"), lay.source);
        return m;
    }
    QVariantMap d = Evt::decodeBlock(lay, raw);
    d.insert(QStringLiteral("seen"), true);
    d.insert(QStringLiteral("title"), m.value(QStringLiteral("title")));
    d.insert(QStringLiteral("which"), which);
    return d;
}

QString RecordStore::reloadLayout()
{
    QString m1, m2;
    m_layEvt = loadLayoutFile(QStringLiteral("DDCJ_EVENT_LAYOUT"),
                              QStringLiteral("event_layout.json"), Evt::builtinAlarm(), &m1);
    m_layOp  = loadLayoutFile(QStringLiteral("DDCJ_OP_LAYOUT"),
                              QStringLiteral("op_layout.json"), Evt::builtinOp(), &m2);
    qInfo() << "[记录] 告警区布局:" << m1;
    qInfo() << "[记录] 操作区布局:" << m2;
    // 已经读到的原始块立刻按新布局重解，否则改完 JSON 要等下一轮轮询才看到效果
    emit blockChanged();
    emit eventsChanged();               // 统一视图的 text/value 随布局重解而变
    return QStringLiteral("%1；%2").arg(m1, m2);
}
