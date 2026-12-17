#include "eventdecode.h"

#include <QtMath>

#include <cmath>

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTime>

namespace Evt {

QStringList kinds()
{
    return {QStringLiteral("u16"), QStringLiteral("s16"), QStringLiteral("u32"),
            QStringLiteral("enum"), QStringLiteral("bits"),
            QStringLiteral("dt6"), QStringLiteral("bcd"), QStringLiteral("bcd_dt"),
            QStringLiteral("bcd_dt6"),
            QStringLiteral("op_code"),
            QStringLiteral("hex")};
}

// ---------------- 内置布局 ----------------
// 只写死点表明确给了的东西：区首、总字数、每条字数、末字是有效条数。
// fields 故意留空 —— 每个字段的含义主板方没给（Q7），这里不能编。
Layout builtinAlarm()
{
    Layout l;
    l.valid       = true;
    l.source      = QStringLiteral("内置（结构来自点表 V1.1）");
    l.note        = QStringLiteral("每条的字段排布点表未给（缺口 Q7），当前只显示原始字");
    l.base        = 0x0200;
    l.totalWords  = 161;
    l.recordWords = 8;
    l.maxRecords  = 20;
    l.countIndex  = 160;      // 末字 = 有效条数
    return l;
}

Layout builtinOp()
{
    Layout l;
    l.valid       = true;
    l.source      = QStringLiteral("内置（结构来自点表 V1.1）");
    l.note        = QStringLiteral("每条的字段排布点表未给（缺口 Q7），当前只显示原始字");
    l.base        = 0x0D00;
    l.totalWords  = 141;
    l.recordWords = 7;
    l.maxRecords  = 20;
    l.countIndex  = 140;      // 末字 0x0D8C = 有效条数（未实测确认）
    return l;
}

// ---------------- JSON 覆盖 ----------------
// 只允许改"怎么解释"，不允许改区结构（base/totalWords 由点表定）。
// 这样即使 JSON 写错，也只会解错字段，不会去读别的区。
Layout fromJson(const QByteArray& json, const Layout& base, QString* err)
{
    Layout l = base;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (doc.isNull() || !doc.isObject()) {
        if (err) *err = QStringLiteral("JSON 解析失败：%1").arg(pe.errorString());
        l.valid = false;
        return l;
    }
    const QJsonObject o = doc.object();

    l.source = QStringLiteral("自定义（%1）").arg(o.value(QStringLiteral("source")).toString(
                   QStringLiteral("data 下的布局文件")));
    if (o.contains(QStringLiteral("note")))
        l.note = o.value(QStringLiteral("note")).toString();

    const int rw = o.value(QStringLiteral("recordWords")).toInt(l.recordWords);
    const int ci = o.value(QStringLiteral("countIndex")).toInt(l.countIndex);
    // 结构自检：越界会让后面切片切到别的区去，宁可整份不用。
    if (rw <= 0 || rw > 32) {
        if (err) *err = QStringLiteral("recordWords=%1 不合理（1~32）").arg(rw);
        l.valid = false; return l;
    }
    if (ci < -1 || ci >= l.totalWords) {
        if (err) *err = QStringLiteral("countIndex=%1 超出区长度 %2（允许 -1 表示未提供）").arg(ci).arg(l.totalWords);
        l.valid = false; return l;
    }
    l.recordWords = rw;
    l.countIndex  = ci;
    // ★ 审计修复 B1：countIndex=-1 表示"未提供条数字段"，不能拿它算上限 ——
    //   整数除法 -1/rw == 0 会把 maxRecords 变成 0，记录区静默解出 0 条。
    //   此时保留 base 的结构上限（并按区长度/每条字数额度收敛）。
    if (ci >= 0) l.maxRecords = qMin(l.maxRecords, ci / rw);
    else         l.maxRecords = qMin(l.maxRecords, l.totalWords / rw);

    l.fields.clear();
    const QJsonArray fs = o.value(QStringLiteral("fields")).toArray();
    for (const QJsonValue& v : fs) {
        const QJsonObject fo = v.toObject();
        Field f;
        f.name  = fo.value(QStringLiteral("name")).toString();
        f.kind  = fo.value(QStringLiteral("type")).toString(QStringLiteral("u16"));
        f.word  = fo.value(QStringLiteral("word")).toInt();
        f.words = fo.value(QStringLiteral("words")).toInt(1);
        f.scale = fo.value(QStringLiteral("scale")).toDouble(1.0);
        f.unit  = fo.value(QStringLiteral("unit")).toString();
        if (f.name.isEmpty()) continue;
        if (f.words < 1) {
            if (err) *err = QStringLiteral("字段「%1」words=%2 不合理（必须 >=1）")
                                .arg(f.name).arg(f.words);
            l.valid = false; return l;
        }
        // 每个 kind 有固定的最少字数；少配会把后续时间字段静默读成 0。
        static const QMap<QString, int> kMinWords = {
            {QStringLiteral("u32"), 2}, {QStringLiteral("dt6"), 6},
            {QStringLiteral("bcd_dt"), 3}, {QStringLiteral("bcd_dt6"), 6}
        };
        const auto minIt = kMinWords.constFind(f.kind);
        const int minWords = minIt == kMinWords.constEnd() ? 1 : minIt.value();
        if (f.words < minWords) {
            if (err) *err = QStringLiteral("字段「%1」类型 %2 至少需要 %3 字，实际 %4 字")
                                .arg(f.name, f.kind).arg(minWords).arg(f.words);
            l.valid = false; return l;
        }
        if (f.word < 0 || f.word > l.recordWords - f.words) {
            if (err) *err = QStringLiteral("字段「%1」越界（word=%2 words=%3，每条只有 %4 字）")
                                .arg(f.name).arg(f.word).arg(f.words).arg(l.recordWords);
            l.valid = false; return l;
        }
        const QJsonObject em = fo.value(QStringLiteral("map")).toObject();
        for (auto it = em.constBegin(); it != em.constEnd(); ++it)
            f.enumMap.insert(it.key().toInt(), it.value().toString());
        const QJsonObject bm = fo.value(QStringLiteral("bits")).toObject();
        for (auto it = bm.constBegin(); it != bm.constEnd(); ++it) {
            // ★ 2026-12-10 / 审计 G-054：bits 的键是"寄存器第几位"，寄存器只有 16 位。
            //   现场手写 JSON 写成 "16"/"-1"/"33" 时，1u << key 是未定义行为（可崩进程）。
            //   这里整份布局拒绝，并把人话原因（含越界键）带出去。
            bool ok = false;
            const int bit = it.key().toInt(&ok);
            if (!ok || bit < 0 || bit > 15) {
                if (err) *err = QStringLiteral("字段「%1」的 bits 位键「%2」越界（只能是 0~15，寄存器 16 位）")
                                    .arg(f.name, it.key());
                l.valid = false; return l;
            }
            f.bits.append(qMakePair(bit, it.value().toString()));
        }
        l.fields.append(f);
    }
    l.valid = true;
    return l;
}

// ---------------- 单字段取值 ----------------
static quint16 w(const QVector<quint16>& raw, int idx)
{
    return (idx >= 0 && idx < raw.size()) ? raw.at(idx) : quint16(0);
}

static QString fmtNum(double v, double scale)
{
    // ★ G-135（2026-12-10）：小数位按 scale 自身的小数位数推导（×2.5 → 1 位、
    //   ×0.001 → 3 位、×10 → 0 位），上限 4 位。
    //   旧实现只处理"小于 1 的 10 的整数幂"，×2.5 这类非 10 幂 scale 会被算成
    //   0 位：乘出来 26.5 显示成 "27"，是静默失真（现场会以为主板值就是整数）。
    int dec = 0;
    if (scale > 0) {
        double s = scale;
        while (dec < 4 && std::fabs(s - std::round(s)) > 1e-6) {
            s *= 10.0;
            ++dec;
        }
    }
    return QString::number(v, 'f', dec);
}

// 一个字节的 BCD → 十进制。★ 不能直接按十进制打印：0x25 打出来是 "37"。
// 现场最容易出现的错误就是时间显示成 20**37**-13-45 这种明显不可能的日期，
// 而人往往先怀疑主板时钟，其实是解包没转。
static int bcdByte(quint16 v) { return ((v >> 4) & 0x0F) * 10 + (v & 0x0F); }
static QString bcd2(quint16 v) { return QStringLiteral("%1").arg(bcdByte(v), 2, 10, QLatin1Char('0')); }
// 一个字里装 4 位 BCD（0x2026 → 2026）。年份是这么存的，用 bcd2 会被截成 26。
static int bcd4(quint16 v)
{
    return ((v >> 12) & 0x0F) * 1000 + ((v >> 8) & 0x0F) * 100
         + ((v >> 4) & 0x0F) * 10 + (v & 0x0F);
}

// ★ 2026-12-11：操作记录「操作类型」字的拆解。
//   点表 V1.1「记录区结构」写明：**低字节 = 操作序号、高字节 = 对象编号**
//   （对象编号直接等于控制线圈编号；操作序号见 §6.2 操作序号表）。
//   以前整字当枚举查（map 里只有 0~3 的占位），于是 0x050A 被显示成"1290（未定义）"，
//   实际是「照明熄灭」（对象 5 = 照明、操作 10 = 照明熄灭）。
//   这里按点表拆开拼成"对象 动作"；任一未知都把原码一并说出来，方便现场抄给主板方。
static QString opTypeText(quint16 v)
{
    static const QMap<int, QString> kObj = {
        {1,  QStringLiteral("加热1")},    {2,  QStringLiteral("加热2")},
        {3,  QStringLiteral("排风")},     {4,  QStringLiteral("除湿")},
        {5,  QStringLiteral("照明")},     {7,  QStringLiteral("装置")},
        {8,  QStringLiteral("事件记录")},  {9,  QStringLiteral("操作记录")},
        {11, QStringLiteral("带电检测")},  {13, QStringLiteral("合闸闭锁")},
        {14, QStringLiteral("挂牌")},     {15, QStringLiteral("参数设置")},
    };
    static const QMap<int, QString> kAct = {
        {1,  QStringLiteral("加热1启动")},    {2,  QStringLiteral("加热1停止")},
        {3,  QStringLiteral("加热2启动")},    {4,  QStringLiteral("加热2停止")},
        {5,  QStringLiteral("排风启动")},     {6,  QStringLiteral("排风停止")},
        {7,  QStringLiteral("除湿启动")},     {8,  QStringLiteral("除湿停止")},
        {9,  QStringLiteral("照明点亮")},     {10, QStringLiteral("照明熄灭")},
        {11, QStringLiteral("禁止合闸投入")},  {12, QStringLiteral("禁止合闸解除")},
        {13, QStringLiteral("挂牌")},         {14, QStringLiteral("摘牌")},
        {15, QStringLiteral("装置复归")},     {16, QStringLiteral("清除事件记录")},
        {17, QStringLiteral("清除操作记录")},  {18, QStringLiteral("带电检测自检")},
        {19, QStringLiteral("参数修改")},     {20, QStringLiteral("恢复出厂设置")},
    };
    const int obj = (v >> 8) & 0xFF;
    const int act = v & 0xFF;
    if (obj == 0 && act == 0) return QStringLiteral("—");
    const QString o = kObj.value(obj, QStringLiteral("对象%1").arg(obj));
    const QString a = kAct.value(act, QStringLiteral("操作%1").arg(act));
    // 动作文案本身已带对象名（"照明熄灭"/"加热1启动"）时不要重复拼
    if (a.startsWith(o)) return a;
    return QStringLiteral("%1 %2").arg(o, a);
}

static QString fieldText(const Field& f, const QVector<quint16>& raw, int base)
{
    const int i = base + f.word;
    if (f.kind == QLatin1String("hex")) {
        QStringList parts;
        for (int k = 0; k < f.words; ++k)
            parts << QStringLiteral("%1").arg(w(raw, i + k), 4, 16, QLatin1Char('0')).toUpper();
        return parts.join(QLatin1Char(' '));
    }
    if (f.kind == QLatin1String("enum")) {
        const int v = w(raw, i);
        return f.enumMap.contains(v) ? f.enumMap.value(v)
                                     : QStringLiteral("%1（未定义）").arg(v);
    }
    if (f.kind == QLatin1String("op_code")) {
        return opTypeText(w(raw, i));
    }
    if (f.kind == QLatin1String("bits")) {
        QStringList on;
        for (const auto& b : f.bits) {
            // ★ G-054：fromJson 已拦越界键，这里再兜一层 —— 任何来源的布局都不能走到
            //   "1u << 负数/≥32"（未定义行为）。跳过并留日志，不静默吞掉。
            if (b.first < 0 || b.first > 31) {
                qWarning("[事件解析] bits 位键越界：%d（只接受 0~15），已跳过", b.first);
                continue;
            }
            if (w(raw, i) & (1u << b.first)) on << b.second;
        }
        return on.isEmpty() ? QStringLiteral("无") : on.join(QStringLiteral("、"));
    }
    if (f.kind == QLatin1String("dt6")) {
        // 6 个字分别是 年/月/日/时/分/秒，每个字是**十进制**数（2026 存成 0x07EA）。
        // 和 bcd_dt6 的区别就在这里：BCD 存法是 0x2026。两种都有主板这么干，
        // 到底哪种必须主板方确认 —— 解错不会报错，只会显示一个看着合理但其实错的日期，
        // 这也是为什么界面上必须标"布局来源"。
        const int y0 = w(raw, i), mo = w(raw, i + 1), d  = w(raw, i + 2);
        // ★ 2026-12-11：年可能是**两位**。点表 V1.1「记录区结构」只写"年/月/日/时/分/秒"，
        //   没写位数；实测主板 0x0D00 首条 W0=0x0017（十进制 23），与 DS1302 的
        //   2023-03-31 吻合，说明主板存的就是 23（=2023）。以前按四位年校验
        //   （y<1990 判无效），整列时间都成了"—"。
        //   规则：0~99 一律视为 20xx；更大的值仍按四位原样，交给下面的范围校验。
        const int y = (y0 >= 0 && y0 < 100) ? 2000 + y0 : y0;
        const int h = w(raw, i + 3), mi = w(raw, i + 4), se = w(raw, i + 5);
        if (y == 0 && mo == 0 && d == 0 && h == 0 && mi == 0 && se == 0)
            return QStringLiteral("—");
        // ★ 2026-11-03：加范围校验。字段布局本身是【假设】（op_layout.json 写明"未确认"），
        //   位置一旦不对，这 6 个字就不是时间 —— 实测出现过「0023-11-02 14:56:21」，
        //   旁边还跟着"操作类型=2834（未定义）"，说明整条记录都错位了。
        //   这种"看着像真日期"的假值比显示 — 更危险（现场会当证据），超范围一律当没解出来。
        if (y < 1990 || y > 2100 || !QDate(y, mo, d).isValid()
            || !QTime(h, mi, se).isValid())
            return QStringLiteral("—");
        return QStringLiteral("%1-%2-%3 %4:%5:%6")
            .arg(y, 4, 10, QLatin1Char('0')).arg(mo, 2, 10, QLatin1Char('0'))
            .arg(d, 2, 10, QLatin1Char('0')).arg(h, 2, 10, QLatin1Char('0'))
            .arg(mi, 2, 10, QLatin1Char('0')).arg(se, 2, 10, QLatin1Char('0'));
    }
    if (f.kind == QLatin1String("bcd_dt6")) {
        // 6 个字分别是 年/月/日/时/分/秒，每个字本身是 BCD。
        // 点表没逐字给过这个排布（只有"时间→类型→内容"的粗顺序），
        // 所以这个 kind 只用在**示例布局文件**里，且文件里写明了"未经确认"。
        const int y = bcd4(w(raw, i)), mo = bcd4(w(raw, i + 1)), d  = bcd4(w(raw, i + 2));
        const int h  = bcd4(w(raw, i + 3)), mi = bcd4(w(raw, i + 4)), se = bcd4(w(raw, i + 5));
        // 全 0 的字组不解成"0000-00-00 00:00:00"—— 那看着像条真记录，
        // 实际是空槽。空槽就该显示"—"。
        if (y == 0 && mo == 0 && d == 0 && h == 0 && mi == 0 && se == 0)
            return QStringLiteral("—");
        // 同 dt6：布局是假设，解出超范围的值说明位置不对，不当时间显示。
        if (y < 1990 || y > 2100 || !QDate(y, mo, d).isValid()
            || !QTime(h, mi, se).isValid())
            return QStringLiteral("—");
        return QStringLiteral("%1-%2-%3 %4:%5:%6")
            .arg(y, 4, 10, QLatin1Char('0')).arg(mo, 2, 10, QLatin1Char('0'))
            .arg(d, 2, 10, QLatin1Char('0')).arg(h, 2, 10, QLatin1Char('0'))
            .arg(mi, 2, 10, QLatin1Char('0')).arg(se, 2, 10, QLatin1Char('0'));
    }
    if (f.kind == QLatin1String("bcd")) {
        return QString::number(bcd4(w(raw, i)));
    }
    if (f.kind == QLatin1String("bcd_dt")) {
        // 默认按 YYMM / DDHH / MMSS 三段 BCD 解 —— 这只是**常见排法**，
        // 不是点表给的。主板方的格式必须填进 JSON 覆盖它，否则等于编。
        const quint16 a = w(raw, i), b = w(raw, i + 1), c = w(raw, i + 2);
        const int yy = bcd2(a >> 8).toInt(), mo = bcd2(a).toInt();
        const int d = bcd2(b >> 8).toInt(), h = bcd2(b).toInt();
        const int mi = bcd2(c >> 8).toInt(), se = bcd2(c).toInt();
        // 非 BCD 的 0x0A~0x0F 半字节会被上面的换算当成十进制的 10~15；
        // 先逐位拒绝，再做完整日历校验，不能拼出 "20xx-99-99"。
        const auto validBcdByte = [](quint16 v) {
            const int hi = (v >> 4) & 0x0F, lo = v & 0x0F;
            return hi <= 9 && lo <= 9;
        };
        if (!validBcdByte(a >> 8) || !validBcdByte(a & 0xFF)
            || !validBcdByte(b >> 8) || !validBcdByte(b & 0xFF)
            || !validBcdByte(c >> 8) || !validBcdByte(c & 0xFF)
            || !QDate(2000 + yy, mo, d).isValid() || !QTime(h, mi, se).isValid())
            return QStringLiteral("—");
        return QStringLiteral("20%1-%2-%3 %4:%5:%6")
            .arg(bcd2(a >> 8), bcd2(a), bcd2(b >> 8), bcd2(b), bcd2(c >> 8), bcd2(c));
    }
    if (f.kind == QLatin1String("u32")) {
        const quint32 v = (quint32(w(raw, i)) << 16) | w(raw, i + 1);
        return fmtNum(v * f.scale, f.scale) + (f.unit.isEmpty() ? QString() : QLatin1Char(' ') + f.unit);
    }
    if (f.kind == QLatin1String("s16")) {
        const double v = double(qint16(w(raw, i))) * f.scale;
        return fmtNum(v, f.scale) + (f.unit.isEmpty() ? QString() : QLatin1Char(' ') + f.unit);
    }
    // u16 及未知 kind（按无符号显示，至少不丢信息）
    const double v = double(w(raw, i)) * f.scale;
    return fmtNum(v, f.scale) + (f.unit.isEmpty() ? QString() : QLatin1Char(' ') + f.unit);
}

QVariantMap decodeBlock(const Layout& lay, const QVector<quint16>& raw)
{
    QVariantMap out;
    out.insert(QStringLiteral("ok"), false);
    out.insert(QStringLiteral("source"), lay.source);
    out.insert(QStringLiteral("note"), lay.note);
    out.insert(QStringLiteral("base"), lay.base);
    out.insert(QStringLiteral("totalWords"), lay.totalWords);
    out.insert(QStringLiteral("recordWords"), lay.recordWords);
    out.insert(QStringLiteral("maxRecords"), lay.maxRecords);
    out.insert(QStringLiteral("hasFields"), !lay.fields.isEmpty());
    out.insert(QStringLiteral("rawWords"), raw.size());

    if (!lay.valid || lay.recordWords < 1 || lay.countIndex < -1
        || lay.countIndex >= lay.totalWords || lay.maxRecords < 0) {
        out.insert(QStringLiteral("error"), QStringLiteral("布局不可用"));
        return out;
    }
    // 收到的字比点表说的少 —— 说明最后一帧没读全。能解几条先解几条，
    // 但必须把"截断"这件事说出去，否则少了几条会被当成主板只有这几条。
    const bool truncated = raw.size() < lay.totalWords;
    out.insert(QStringLiteral("truncated"), truncated);

    int count = -1;
    if (lay.countIndex >= 0 && lay.countIndex < raw.size())
        count = w(raw, lay.countIndex);
    const int cap = qMin(lay.maxRecords, raw.size() / lay.recordWords);
    // 条数字段本身可能不靠谱（未验），双重兜底：
    //   有值就按它，但不超过结构上限；没值就当全满（宁可多显示空条目也不漏真事件）。
    int n = (count >= 0 && count <= cap) ? count : cap;
    out.insert(QStringLiteral("countKnown"), count >= 0);
    out.insert(QStringLiteral("countRaw"), count);
    // ★ G-136（2026-12-10）：条数字段大于结构上限（主板回 0xFFFF 或点表版本不一致）
    //   时，以前静默按上限渲染成"满 20 条"，看起来像真有 20 条记录（多半全是 0）。
    //   这里给显式标志，界面据此标注"条数字段异常，按结构上限截断显示"，
    //   不把"读不懂"伪装成"数据正常"。count<0（未读到）不算 suspect。
    out.insert(QStringLiteral("countSuspect"), count >= 0 && count > cap);
    out.insert(QStringLiteral("count"), n);

    QVariantList recs;
    for (int r = 0; r < n; ++r) {
        const int base = r * lay.recordWords;
        QVariantMap rm;
        rm.insert(QStringLiteral("idx"), r + 1);
        QStringList hex;
        for (int k = 0; k < lay.recordWords; ++k)
            hex << QStringLiteral("%1").arg(w(raw, base + k), 4, 16, QLatin1Char('0')).toUpper();
        rm.insert(QStringLiteral("raw"), hex.join(QLatin1Char(' ')));
        if (!lay.fields.isEmpty()) {
            QVariantList vals;
            for (const Field& f : lay.fields) {
                QVariantMap fv;
                fv.insert(QStringLiteral("name"), f.name);
                fv.insert(QStringLiteral("text"), fieldText(f, raw, base));
                vals.append(fv);
            }
            rm.insert(QStringLiteral("values"), vals);
        }
        recs.append(rm);
    }
    out.insert(QStringLiteral("records"), recs);
    out.insert(QStringLiteral("ok"), true);
    return out;
}

} // namespace Evt
