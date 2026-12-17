#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QImage>
#include <QColor>

#include <cmath>
#include <limits>
#include <vector>

#include "ai_geom.h"
#include "ai_cfg.h"
#include "ai_retry.h"
#include "ai_source.h"
#include "ai_tensor_layout.h"
#include "audit_export.h"
#include "audit_maint.h"
#include "backend_util.h"
#include "cabinet_status.h"
#include "cabinet_watch.h"
#include "cfg_sync.h"
#include "eventdecode.h"
#include "facestore.h"
#include "helmet_state.h"
#include "history_store.h"
#include "info_parse.h"
#include "listing_state.h"
#include "logsys_shutdown.h"
#include "op_edge.h"
#include "param_batch.h"
#include "param_unlock.h"
#include "photo_publish.h"
#include "point_addr.h"
#include "pwd_lock.h"
#include "queued_write.h"
#include "rec_validity.h"
#include "rec_session.h"
#include "frame_watch.h"
#include "auth_session.h"
#include "modbusclient.h"
#include "modbus_manager.h"
#include "optrace.h"
#include "media_logic.h"
#include "media_pipeline.h"
#include "media_files.h"
#include "param_draft.h"
#include "path_safety.h"
#include "point_table.h"
#include "record_reader.h"
#include "record_store.h"
#include "switchboard_model.h"   // G-106：clockSkewSeconds / 门限常量（仅静态纯逻辑）
#include "subsystem_model.h"     // F-12：局放在线/新鲜度纯判据
#include "txn_finish.h"
#include "warm_refs.h"
#include "write_state.h"
#include "worker_lifecycle.h"
#include "frame_buffer.h"
#include "ai_device_lease.h"
#include "warm_scheduler.h"
#include "media_store.h"

// ============================================================
// 纯逻辑测试
// ------------------------------------------------------------
// 只测"算错了不会报错、只会静默给出错结果"的地方：
//   1) RTU CRC16 —— CRC 算错的表现是"从站不理我"或"帧被丢"，现场很难区分
//   2) 记录区布局解析 —— 点表没给字段排布（Q7），现在解出来的字段是假设
//   3) 尺寸串解析 sizeMb/sizeText —— m_totalRecMB（录像 6 GB 硬上限的唯一
//      判据）全靠 sizeMb 把尺寸串加出来；2026-10-28 查出旧实现逐位取数字，
//      上限从上线起就没生效过，而界面显示一直"很正常"
//   4) 温度历史分桶 —— daily/monthly 的 minute 兜底聚合用 strftime
//      localtime 分桶，时区一错整条曲线偏一天，界面上看不出来
//
// 数据来源：
//   - CRC 向量取自项目真实抓包（2026-10-30 真主板实测）
//   - 布局用例覆盖 u16/s16/u32/enum/bits/dt6/bcd/bcd_dt/bcd_dt6/hex
//   - 尺寸串取自录像段的真实形态（sizeText 输出，如 "10.1 MB"）
//   - 历史库建在 QTemporaryDir 里，不碰源码树也不碰板上的真库
// ============================================================

class PureLogicTest : public QObject
{
    Q_OBJECT

private:
    static QVector<quint16> wordsFromHex(const QByteArray &hex)
    {
        QVector<quint16> v;
        for (int i = 0; i + 3 < hex.size(); i += 4)
            v.append(quint16(hex.mid(i, 4).toUShort(nullptr, 16)));
        return v;
    }

    // 给一段 RTU 帧体补上 CRC（低字节在前）
    static QByteArray frameWithCrc(QByteArray body)
    {
        const quint16 c = modbusCrc16(body);
        body.append(char(c & 0xFF));
        body.append(char((c >> 8) & 0xFF));
        return body;
    }

    // 在告警区结构（161 字 / 每条 8 字 / 末字条数）上挂一个字段
    static Evt::Layout oneField(const QByteArray &fieldJson)
    {
        return oneFieldChecked(fieldJson, nullptr);
    }

    // 同 oneField，但把 fromJson 的失败原因带出来（bits 越界要断言"人话"）
    static Evt::Layout oneFieldChecked(const QByteArray &fieldJson, QString *err)
    {
        const QByteArray json =
            QByteArray("{\"source\":\"测试\",\"recordWords\":8,\"countIndex\":160,\"fields\":[")
            + fieldJson + "]}";
        return Evt::fromJson(json, Evt::builtinAlarm(), err);
    }

    static QString firstFieldText(const Evt::Layout &lay, const QVector<quint16> &raw)
    {
        const QVariantMap m = Evt::decodeBlock(lay, raw);
        const QVariantList recs = m.value(QStringLiteral("records")).toList();
        if (recs.isEmpty()) return QStringLiteral("<无记录>");
        const QVariantList vals = recs.first().toMap().value(QStringLiteral("values")).toList();
        if (vals.isEmpty()) return QStringLiteral("<无字段>");
        return vals.first().toMap().value(QStringLiteral("text")).toString();
    }

    // ---- 温度历史库夹具 ----
    // 一个进程只开一次库：连接名 "ddcj_hist" 是 HistoryStore 内部写死的，
    // 再开第二个 HistoryStore 会顶掉同名连接，两个实例互相踩。
    // 返回前清空四张表 —— 共享实例，上一个用例留下的脏行会破坏桶计数断言。
    // ★ G-206（2026-12-10）：这里只清了表，HistoryStore 的内存缓存（m_seriesCache）
    //   没有公开清接口 —— daily/monthly 命中缓存时会返回上一用例的结果。故依赖缓存的
    //   用例各自用不同 pointId 规避（见各用例注释）。彻底解法是 HistoryStore 暴露
    //   resetCache()/换独立库文件（属 history_store 改动，不在本轮范围，列后续）。
    static HistoryStore *histStore()
    {
        static QTemporaryDir dir;                 // 库文件进临时目录，不进源码树
        static HistoryStore *store = nullptr;
        if (!store) {
            if (!dir.isValid()) return nullptr;
            store = new HistoryStore;             // 故意泄漏：进程退出即止，不碰数据库关闭顺序
            store->setSeedDemo(false);            // 默认已是 false，仍显式写死：Mock 种子会灌
                                                  // 30 天演示曲线，不清掉下面所有断言全被污染
            if (!store->open(dir.filePath(QStringLiteral("hist_test.db")))) return nullptr;
        }
        QSqlDatabase db = QSqlDatabase::database(QStringLiteral("ddcj_hist"));
        const char *tabs[] = { "raw", "minute", "day", "month" };
        for (const char *t : tabs)
            QSqlQuery(db).exec(QLatin1String("DELETE FROM ") + QLatin1String(t));
        return store;
    }

    // 直接往 minute 表塞样本。dt 用本地墙钟构造，m 取其分钟号 ——
    // 期望的桶标签也从同一个 dt 推出来，断言就不依赖跑测试机器的时区
    // （strftime localtime 与 QDateTime 本地时区在同一台机器上必然一致）。
    static bool insertMinute(int point, const QDateTime &dt,
                             double tmax, double tmin, double tavg, int n)
    {
        QSqlQuery q(QSqlDatabase::database(QStringLiteral("ddcj_hist")));
        q.prepare("INSERT OR REPLACE INTO minute(m,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
        q.addBindValue(qlonglong(dt.toSecsSinceEpoch() / 60));
        q.addBindValue(point);
        q.addBindValue(tmax); q.addBindValue(tmin); q.addBindValue(tavg); q.addBindValue(n);
        return q.exec();
    }

    static bool insertDay(int point, const QString &d,
                          double tmax, double tmin, double tavg, int n)
    {
        QSqlQuery q(QSqlDatabase::database(QStringLiteral("ddcj_hist")));
        q.prepare("INSERT OR REPLACE INTO day(d,point,tmax,tmin,tavg,n) VALUES(?,?,?,?,?,?)");
        q.addBindValue(d); q.addBindValue(point);
        q.addBindValue(tmax); q.addBindValue(tmin); q.addBindValue(tavg); q.addBindValue(n);
        return q.exec();
    }

private slots:

    // ---------------- G-106 屏时钟偏差（主板 NOW_YEAR~ 回读 vs 本机墙钟） ----------------
    // 判据 = clockSkewSeconds = 主板 - 屏（正 = 主板快），门限 120s、可信跨度 7 天。
    // 这两个常量直接决定 checkClockSkew 走"校准 / 告警 / 不动系统时间"哪一支 ——
    // 常量被改错时这里先失败，不用等真机上时间被掰歪才发现。
    void clockSkew()
    {
        const QDateTime local(QDate(2026, 12, 10), QTime(10, 0, 0));

        QCOMPARE(SwitchBoardModel::clockSkewSeconds(local, local), qint64(0));
        QCOMPARE(SwitchBoardModel::clockSkewSeconds(local.addSecs(121), local), qint64(121));
        QCOMPARE(SwitchBoardModel::clockSkewSeconds(local.addSecs(-121), local), qint64(-121));
        // 任一侧无效时返回 0，而不是垃圾差值（否则会被当成"偏差巨大"直接去校时）
        QCOMPARE(SwitchBoardModel::clockSkewSeconds(QDateTime(), local), qint64(0));
        QCOMPARE(SwitchBoardModel::clockSkewSeconds(local, QDateTime()), qint64(0));

        QCOMPARE(SwitchBoardModel::kClockSkewWarnSec, qint64(120));
        QCOMPARE(SwitchBoardModel::kClockSkewTrustSec, qint64(7 * 24 * 3600));

        // 门限边界：120 秒整仍在门内，121 秒才越限（"偏差 >120s 才动手"的口径）
        QVERIFY(qAbs(SwitchBoardModel::clockSkewSeconds(local.addSecs(120), local))
                <= SwitchBoardModel::kClockSkewWarnSec);
        QVERIFY(qAbs(SwitchBoardModel::clockSkewSeconds(local.addSecs(121), local))
                > SwitchBoardModel::kClockSkewWarnSec);
        // 超过可信跨度（天级偏差）判定为主板时钟不可信：只告警，不改系统时间
        QVERIFY(qAbs(SwitchBoardModel::clockSkewSeconds(local.addDays(8), local))
                > SwitchBoardModel::kClockSkewTrustSec);
        QVERIFY(qAbs(SwitchBoardModel::clockSkewSeconds(local.addDays(-8), local))
                > SwitchBoardModel::kClockSkewTrustSec);
        // 7 天整仍在可信范围（边界含等号）
        QVERIFY(qAbs(SwitchBoardModel::clockSkewSeconds(local.addDays(7), local))
                <= SwitchBoardModel::kClockSkewTrustSec);
    }

    // ---------------- CRC16 ----------------
    void crc16_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("crc");

        // 真主板实测帧（去掉末尾 CRC 字节）：请求 01 03 00 3A 00 01 A4 07
        QTest::newRow("读 0x003A 请求") << QByteArray::fromHex("0103003A0001") << 0x07A4;
        // 应答 01 03 02 00 0B F9 83（0x000B = 11 = 点表 V1.1）
        QTest::newRow("读 0x003A 应答") << QByteArray::fromHex("010302000B") << 0x83F9;
        // 写寄存器 01 06 00 01 02 58 D8 90
        QTest::newRow("写 0x0001 请求") << QByteArray::fromHex("010600010258") << 0x90D8;
    }
    void crc16()
    {
        QFETCH(QByteArray, body);
        QFETCH(int, crc);
        QCOMPARE(int(modbusCrc16(body)), crc);
    }

    // ---------------- 内置布局 ----------------
    void builtinLayouts()
    {
        const Evt::Layout a = Evt::builtinAlarm();
        QVERIFY(a.valid);
        QCOMPARE(a.base, 0x0200);
        QCOMPARE(a.totalWords, 161);
        QCOMPARE(a.recordWords, 8);
        QCOMPARE(a.maxRecords, 20);
        QCOMPARE(a.countIndex, 160);
        QVERIFY(a.fields.isEmpty());          // Q7 未答复：不许编字段

        const Evt::Layout o = Evt::builtinOp();
        QVERIFY(o.valid);
        QCOMPARE(o.base, 0x0D00);
        QCOMPARE(o.totalWords, 141);
        QCOMPARE(o.recordWords, 7);
        QCOMPARE(o.maxRecords, 20);
        QCOMPARE(o.countIndex, 140);
        QVERIFY(o.fields.isEmpty());
    }

    // 内置布局 + 全 0 数据：条数为 0，不应凭空造记录
    void builtinDecodeEmpty()
    {
        QVector<quint16> raw(161, 0);
        const QVariantMap m = Evt::decodeBlock(Evt::builtinAlarm(), raw);
        QVERIFY(m.value(QStringLiteral("ok")).toBool());
        QVERIFY(m.value(QStringLiteral("countKnown")).toBool());
        QCOMPARE(m.value(QStringLiteral("count")).toInt(), 0);
        QCOMPARE(m.value(QStringLiteral("records")).toList().size(), 0);
        QVERIFY(!m.value(QStringLiteral("hasFields")).toBool());
    }

    // ---------------- JSON 结构自检 ----------------
    void jsonRejects_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::newRow("不是 JSON")      << QByteArray("not-json");
        QTest::newRow("数组不是对象")   << QByteArray("[1,2,3]");
        QTest::newRow("recordWords=0")  << QByteArray("{\"recordWords\":0}");
        QTest::newRow("recordWords=33") << QByteArray("{\"recordWords\":33}");
        QTest::newRow("countIndex 越界") << QByteArray("{\"countIndex\":161}");
        QTest::newRow("countIndex=-2") << QByteArray("{\"countIndex\":-2}");
        QTest::newRow("字段 words=0")
            << QByteArray("{\"fields\":[{\"name\":\"x\",\"word\":0,\"words\":0}]}");
        QTest::newRow("字段 words=-1")
            << QByteArray("{\"fields\":[{\"name\":\"x\",\"word\":0,\"words\":-1}]}");
        QTest::newRow("dt6 字数不足")
            << QByteArray("{\"fields\":[{\"name\":\"t\",\"type\":\"dt6\",\"word\":0,\"words\":5}]}");
        QTest::newRow("u32 字数不足")
            << QByteArray("{\"fields\":[{\"name\":\"n\",\"type\":\"u32\",\"word\":0,\"words\":1}]}");
        QTest::newRow("bcd_dt 字数不足")
            << QByteArray("{\"fields\":[{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":2}]}");
        QTest::newRow("bcd_dt6 字数不足")
            << QByteArray("{\"fields\":[{\"name\":\"t\",\"type\":\"bcd_dt6\",\"word\":0,\"words\":5}]}");
        QTest::newRow("字段越界")
            << QByteArray("{\"recordWords\":8,\"fields\":[{\"name\":\"x\",\"word\":7,\"words\":2}]}");
    }
    void jsonRejects()
    {
        QFETCH(QByteArray, json);
        QString err;
        const Evt::Layout l = Evt::fromJson(json, Evt::builtinAlarm(), &err);
        QVERIFY2(!l.valid, "写坏的布局必须判为不可用，不能半套硬解");
        QVERIFY2(!err.isEmpty(), "不可用时要给出原因");
    }

    void jsonOverlay()
    {
        const Evt::Layout l = oneField(
            "{\"name\":\"温度\",\"type\":\"u16\",\"word\":7,\"scale\":0.1,\"unit\":\"℃\"}");
        QVERIFY(l.valid);
        QCOMPARE(l.recordWords, 8);
        QCOMPARE(l.countIndex, 160);
        QCOMPARE(l.maxRecords, 20);
        QCOMPARE(l.fields.size(), 1);
        QCOMPARE(l.fields.first().name, QStringLiteral("温度"));
        QCOMPARE(l.fields.first().scale, 0.1);
        QVERIFY(l.source.startsWith(QStringLiteral("自定义")));
        // 区结构不允许被 JSON 改掉
        QCOMPARE(l.base, 0x0200);
        QCOMPARE(l.totalWords, 161);
    }

    // ★ 审计修复 B1：countIndex=-1（未提供条数字段）按结构上限全解，不能除成 0 条
    void jsonCountIndexMinusOne()
    {
        const QByteArray json = QByteArray(
            "{\"source\":\"测试\",\"recordWords\":8,\"countIndex\":-1,"
            "\"fields\":[{\"name\":\"温度\",\"type\":\"u16\",\"word\":0}]}");
        QString err;
        const Evt::Layout l = Evt::fromJson(json, Evt::builtinAlarm(), &err);
        QVERIFY2(l.valid, qPrintable(err));
        QCOMPARE(l.countIndex, -1);
        QCOMPARE(l.maxRecords, 20);              // min(20, 161/8)

        QVector<quint16> raw(161, 0);
        raw[0] = 250;                            // 第一条温度 = 25.0? 仅用来证明解出非零条
        const QVariantMap m = Evt::decodeBlock(l, raw);
        QVERIFY(m.value(QStringLiteral("ok")).toBool());
        QVERIFY(!m.value(QStringLiteral("countKnown")).toBool());
        QCOMPARE(m.value(QStringLiteral("count")).toInt(), 20);
        QCOMPARE(m.value(QStringLiteral("records")).toList().size(), 20);
    }

    // ---------------- 字段类型 ----------------
    void fieldKinds_data()
    {
        QTest::addColumn<QByteArray>("field");
        QTest::addColumn<QByteArray>("rawHex");
        QTest::addColumn<QString>("expect");

        QTest::newRow("dt6 十进制时间")
            << QByteArray("{\"name\":\"t\",\"type\":\"dt6\",\"word\":0,\"words\":6}")
            << QByteArray("07EA000A001E000C00000000")
            << QStringLiteral("2026-10-30 12:00:00");

        QTest::newRow("dt6 空槽显示破折号")
            << QByteArray("{\"name\":\"t\",\"type\":\"dt6\",\"word\":0,\"words\":6}")
            << QByteArray("000000000000000000000000")
            << QStringLiteral("—");

        QTest::newRow("bcd_dt6 BCD 时间")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt6\",\"word\":0,\"words\":6}")
            << QByteArray("202600100030001200300000")
            << QStringLiteral("2026-10-30 12:30:00");

        QTest::newRow("bcd_dt YYMM/DDHH/MMSS")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":3}")
            << QByteArray("251030123059")
            << QStringLiteral("2025-10-30 12:30:59");

        QTest::newRow("dt6 2月30日拒绝")
            << QByteArray("{\"name\":\"t\",\"type\":\"dt6\",\"word\":0,\"words\":6}")
            << QByteArray("07EA0002001E000C00000000")
            << QStringLiteral("—");
        QTest::newRow("dt6 闰日合法")
            << QByteArray("{\"name\":\"t\",\"type\":\"dt6\",\"word\":0,\"words\":6}")
            << QByteArray("07E80002001D000C00000000")
            << QStringLiteral("2024-02-29 12:00:00");
        QTest::newRow("bcd_dt6 2月30日拒绝")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt6\",\"word\":0,\"words\":6}")
            << QByteArray("202600200030001200300000")
            << QStringLiteral("—");
        QTest::newRow("bcd_dt 非法BCD半字节")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":3}")
            << QByteArray("25A030123059")
            << QStringLiteral("—");
        QTest::newRow("bcd_dt 24点拒绝")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":3}")
            << QByteArray("251030241059")
            << QStringLiteral("—");
        QTest::newRow("bcd_dt 2月30日拒绝")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":3}")
            << QByteArray("250230123059")
            << QStringLiteral("—");
        QTest::newRow("bcd_dt 闰日合法")
            << QByteArray("{\"name\":\"t\",\"type\":\"bcd_dt\",\"word\":0,\"words\":3}")
            << QByteArray("240229123059")
            << QStringLiteral("2024-02-29 12:30:59");

        QTest::newRow("bcd 单字四位")
            << QByteArray("{\"name\":\"y\",\"type\":\"bcd\",\"word\":0}")
            << QByteArray("2026")
            << QStringLiteral("2026");

        QTest::newRow("u32 大端")
            << QByteArray("{\"name\":\"n\",\"type\":\"u32\",\"word\":0,\"words\":2}")
            << QByteArray("00010002")
            << QStringLiteral("65538");

        QTest::newRow("s16 负数 + 缩放")
            << QByteArray("{\"name\":\"t\",\"type\":\"s16\",\"word\":0,\"scale\":0.1,\"unit\":\"℃\"}")
            << QByteArray("FFF4")
            << QStringLiteral("-1.2 ℃");

        QTest::newRow("u16 两位小数")
            << QByteArray("{\"name\":\"t\",\"type\":\"u16\",\"word\":0,\"scale\":0.01}")
            << QByteArray("0410")
            << QStringLiteral("10.40");

        QTest::newRow("enum 未定义值要标出来")
            << QByteArray("{\"name\":\"k\",\"type\":\"enum\",\"word\":0,\"map\":{\"1\":\"告警\"}}")
            << QByteArray("0005")
            << QStringLiteral("5（未定义）");

        QTest::newRow("bits 位展开")
            << QByteArray("{\"name\":\"b\",\"type\":\"bits\",\"word\":0,"
                          "\"bits\":{\"0\":\"合位\",\"1\":\"分位\"}}")
            << QByteArray("0003")
            << QStringLiteral("合位、分位");

        QTest::newRow("bits 全 0")
            << QByteArray("{\"name\":\"b\",\"type\":\"bits\",\"word\":0,"
                          "\"bits\":{\"0\":\"合位\"}}")
            << QByteArray("0000")
            << QStringLiteral("无");

        QTest::newRow("hex 多字")
            << QByteArray("{\"name\":\"h\",\"type\":\"hex\",\"word\":0,\"words\":2}")
            << QByteArray("0001ABCD")
            << QStringLiteral("0001 ABCD");

        QTest::newRow("未知 kind 按 u16 显示")
            << QByteArray("{\"name\":\"x\",\"type\":\"foo\",\"word\":0}")
            << QByteArray("002A")
            << QStringLiteral("42");
    }
    void fieldKinds()
    {
        QFETCH(QByteArray, field);
        QFETCH(QByteArray, rawHex);
        QFETCH(QString, expect);

        const Evt::Layout l = oneField(field);
        QVERIFY2(l.valid, "测试用的布局本身应可用");
        // decodeBlock 按"每条 recordWords 字"算条数：只给字段那 1~6 个字时
        // raw.size()/8 == 0，会一条都不解。补零到完整一条才是真实调用形态。
        QVector<quint16> raw = wordsFromHex(rawHex);
        while (raw.size() < l.recordWords) raw.append(0);
        QCOMPARE(firstFieldText(l, raw), expect);
    }

    // ---------------- bits 位键范围（G-054） ----------------
    // 寄存器 16 位：位键只能是 0~15。手写 JSON 写 16/-1/33 时，旧实现会走到
    // 1u << key（负数/≥32 未定义行为，实测可崩进程）。现在整份布局判无效。
    void eventBitsKeyRange()
    {
        // 15 = 寄存器最高位，合法
        QString err;
        const Evt::Layout good = oneFieldChecked(
            "{\"name\":\"b\",\"type\":\"bits\",\"word\":0,\"bits\":{\"15\":\"过流\"}}", &err);
        QVERIFY2(good.valid, qPrintable(err));
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVector<quint16> raw(8, 0);
        raw[0] = 0x8000;
        QCOMPARE(firstFieldText(good, raw), QStringLiteral("过流"));

        // 越界键（含非数字键）：invalid + 错误里带出原键
        const char *badKeys[] = { "16", "-1", "33", "abc" };
        for (const char *k : badKeys) {
            QString e;
            const QByteArray field =
                QByteArray("{\"name\":\"b\",\"type\":\"bits\",\"word\":0,\"bits\":{\"")
                + k + "\":\"越界位\"}}";
            const Evt::Layout l = oneFieldChecked(field, &e);
            QVERIFY2(!l.valid, k);
            QVERIFY2(e.contains(QString::fromLatin1(k)), qPrintable(e));
            QVERIFY2(e.contains(QStringLiteral("0~15")), qPrintable(e));
        }

        // 兜底：布局不经 fromJson（手工构造）时，fieldText 也必须跳过而不是移位 UB
        Evt::Layout manual = Evt::builtinAlarm();
        Evt::Field f;
        f.name = QStringLiteral("b");
        f.kind = QStringLiteral("bits");
        f.word = 0;
        f.bits.append(qMakePair(-1, QStringLiteral("负位")));
        f.bits.append(qMakePair(33, QStringLiteral("超位")));
        f.bits.append(qMakePair(0, QStringLiteral("合位")));
        manual.fields.append(f);
        QVector<quint16> raw2(161, 0);
        raw2[0] = 0x0001;
        raw2[160] = 1;                 // 末字 = 有效条数，否则一条都不解
        QCOMPARE(firstFieldText(manual, raw2), QStringLiteral("合位"));
    }

    // ---------------- 条数与截断 ----------------
    void decodeBlockCounts()
    {
        QVector<quint16> raw(161, 0);
        raw[0]  = 0x1111;
        raw[8]  = 0x2222;
        raw[160] = 2;                      // 末字 = 有效条数

        const QVariantMap m = Evt::decodeBlock(Evt::builtinAlarm(), raw);
        QVERIFY(m.value(QStringLiteral("ok")).toBool());
        QVERIFY(!m.value(QStringLiteral("truncated")).toBool());
        QVERIFY(m.value(QStringLiteral("countKnown")).toBool());
        QCOMPARE(m.value(QStringLiteral("count")).toInt(), 2);

        const QVariantList recs = m.value(QStringLiteral("records")).toList();
        QCOMPARE(recs.size(), 2);
        QCOMPARE(recs.at(0).toMap().value(QStringLiteral("raw")).toString(),
                 QStringLiteral("1111 0000 0000 0000 0000 0000 0000 0000"));
        QCOMPARE(recs.at(1).toMap().value(QStringLiteral("raw")).toString(),
                 QStringLiteral("2222 0000 0000 0000 0000 0000 0000 0000"));
        // 内置布局没有字段解释，不能伪造 values
        QVERIFY(!recs.at(0).toMap().contains(QStringLiteral("values")));
    }

    // 条数字段离谱时（> 结构上限）按上限走，不能越界读
    void decodeBlockCountOverflow()
    {
        QVector<quint16> raw(161, 0);
        raw[160] = 99;
        const QVariantMap m = Evt::decodeBlock(Evt::builtinAlarm(), raw);
        QCOMPARE(m.value(QStringLiteral("countRaw")).toInt(), 99);
        QCOMPARE(m.value(QStringLiteral("count")).toInt(), 20);
        QCOMPARE(m.value(QStringLiteral("records")).toList().size(), 20);
    }

    // 一帧没读全：要标 truncated，且不能把"少读的"当成"没有"
    void decodeBlockTruncated()
    {
        QVector<quint16> raw(8, 0);        // 只到第一条
        const QVariantMap m = Evt::decodeBlock(Evt::builtinAlarm(), raw);
        QVERIFY(m.value(QStringLiteral("truncated")).toBool());
        QVERIFY(!m.value(QStringLiteral("countKnown")).toBool());
        QCOMPARE(m.value(QStringLiteral("count")).toInt(), 1);
        QCOMPARE(m.value(QStringLiteral("records")).toList().size(), 1);
    }

    // 布局无效时 decode 必须明确失败
    void decodeBlockInvalidLayout()
    {
        Evt::Layout bad;
        bad.valid = false;
        const QVariantMap m = Evt::decodeBlock(bad, QVector<quint16>(161, 0));
        QVERIFY(!m.value(QStringLiteral("ok")).toBool());
        QVERIFY(!m.value(QStringLiteral("error")).toString().isEmpty());
    }

    // ---------------- 信息区解析（0x0100 起） ----------------
    void infoZero()
    {
        const InfoSnapshot s = parseInfoBlock(QVector<quint16>(161, 0));
        QVERIFY(!s.inClose);
        QCOMPARE(s.breakerState, 2);          // 两位都断 = 未知，绝不默认合闸
        QCOMPARE(s.handcart, 2);
        QVERIFY(!s.live);
        QVERIFY(!s.alarm);
        QCOMPARE(s.listingState, 0);
        QCOMPARE(s.temps.size(), 12);
        QCOMPARE(s.online.count(true), 0);
    }

    void infoInputsAndDiagram()
    {
        QVector<quint16> r(161, 0);
        // 合位 bit0 / 工作位 bit3 / 储能 bit5 / 带电 bit7
        r[0] = quint16((1 << 0) | (1 << 3) | (1 << 5) | (1 << 7));
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.inClose); QVERIFY(s.inWork); QVERIFY(s.inStore); QVERIFY(s.live);
        QCOMPARE(s.breakerState, 1);
        QCOMPARE(s.handcart, 0);
    }

    void infoBreakerUnknown()
    {
        QVector<quint16> r(161, 0);
        r[0] = quint16((1 << 0) | (1 << 1));  // 合位、分位同时为 1 = 接线异常
        QCOMPARE(parseInfoBlock(r).breakerState, 2);
    }

    // R2-F-18：手车工作/试验仅 XOR 才确定，11 必须未知。
    void infoHandcartXor_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("expected");
        QTest::newRow("00-neither") << 0 << 2;
        QTest::newRow("01-test") << (1 << 2) << 1;
        QTest::newRow("10-work") << (1 << 3) << 0;
        QTest::newRow("11-both-conflict") << ((1 << 2) | (1 << 3)) << 2;
    }
    void infoHandcartXor()
    {
        QFETCH(int, bits); QFETCH(int, expected);
        QVector<quint16> r(161, 0);
        r[0] = quint16(bits);
        QCOMPARE(parseInfoBlock(r).handcart, expected);
    }

    // R2-F-16：仅 .15 也必须成为故障，不能依赖 .14 总告警。
    void infoSelfCheckFaultBit()
    {
        QVector<quint16> r(161, 0);
        r[PT::ALARM1 - 0x0100] = quint16(1 << 15);
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.almFault);
        QVERIFY(s.alarm);
        QVERIFY(!s.almPd); QVERIFY(!s.almArc); QVERIFY(!s.almSmoke);
    }

    // R2-F-17/F-29：储能开入与显示控制原值必须保留到快照。
    void infoStoreAndDisplayControls()
    {
        QVector<quint16> r(161, 0);
        r[0] = quint16(1 << 5);
        r[PT::DISP_CTRL1 - 0x0100] = 7;
        r[PT::DISP_CTRL2 - 0x0100] = 2;
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.inStore);
        QCOMPARE(s.displayPage, quint16(7));
        QCOMPARE(s.displayVideo, quint16(2));
    }

    void displayControlDedup()
    {
        using namespace display_control;
        QVERIFY(validPage(1)); QVERIFY(validPage(7)); QVERIFY(!validPage(0));
        QVERIFY(validVideo(1)); QVERIFY(validVideo(2));
        QVERIFY(!validVideo(0)); QVERIFY(!validVideo(3));
        QVERIFY(shouldEmit(true, 0, 7, 1000, 0));
        QVERIFY(!shouldEmit(true, 7, 7, 1000, 0)); // 保持：只执行一次
        QVERIFY(!shouldEmit(true, 7, 8, 3999, 1000)); // 3 秒内不重发
        QVERIFY(shouldEmit(true, 7, 8, 4000, 1000));
        QVERIFY(!shouldEmit(false, 0, 0, 5000, 1000));
    }

    void pdOnlineFreshness()
    {
        QVERIFY(pdAvailableFromFrame(true, true));  // 在线零读数：必须显示
        QVERIFY(!pdAvailableFromFrame(false, true)); // 离线非零旧值：不得冒充在线
        QVERIFY(!pdAvailableFromFrame(true, false)); // 超龄：未知
        QVERIFY(!pdAvailableFromFrame(false, false));
    }

    // R2-F-13/F-30：人体位只描述有人/无人，不能由零读数或其它外设状态推导。
    void infoHumanBit()
    {
        QVector<quint16> r(161, 0);
        QVERIFY(!parseInfoBlock(r).pHuman);
        r[PT::PERIPH_STAT - 0x0100] = quint16(1 << 15);
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.pHuman);
        QVERIFY(!s.pPd); QVERIFY(!s.pWsd1); QVERIFY(!s.pArc);
    }

    void settingRangeMetadata()
    {
        const PT::SettingReg* smoke = nullptr;
        const PT::SettingReg* aa = nullptr;
        const PT::SettingReg* fire = nullptr;
        for (const auto& r : PT::kSettingRegs) {
            if (QLatin1String(r.key) == QLatin1String("smokeAlarm")) smoke = &r;
            if (QLatin1String(r.key) == QLatin1String("aaAlarm")) aa = &r;
            if (QLatin1String(r.key) == QLatin1String("fireAlarm")) fire = &r;
        }
        QVERIFY(smoke && aa && fire);
        QCOMPARE(smoke->minV, 1.0); QCOMPARE(smoke->maxV, 2000.0);
        QCOMPARE(smoke->origin, PT::SettingRangeOrigin::ScreenEngineering);
        QVERIFY(smoke->maxV < 2001.0); // 原 UI 的 2001..5000 必须不再是合法域
        QCOMPARE(aa->maxV, 120.0); QCOMPARE(aa->origin, PT::SettingRangeOrigin::ScreenEngineering);
        QCOMPARE(fire->maxV, 1024.0); QCOMPARE(fire->origin, PT::SettingRangeOrigin::Board);
    }

    void infoAlarmsAndRelays()
    {
        QVector<quint16> r(161, 0);
        r[PT::ALARM1 - 0x0100] = quint16((1 << 13) | (1 << 12) | (1 << 10) | (1 << 14));
        r[PT::ALARM2 - 0x0100] = quint16((1 << 15) | (1 << 14) | (1 << 13) | (1 << 12));
        r[PT::RELAY_STATE - 0x0100] = quint16((1 << 0) | (1 << 3) | (1 << 7));
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.almPd); QVERIFY(s.almArc); QVERIFY(s.almSmoke); QVERIFY(s.alarm);
        QVERIFY(s.almH2); QVERIFY(s.almT2); QVERIFY(s.almH1); QVERIFY(s.almT1);
        QVERIFY(s.heat1); QVERIFY(s.dehumid); QVERIFY(s.lockAction);
        QVERIFY(!s.heat2); QVERIFY(!s.fan); QVERIFY(!s.light);
    }

    void infoMeasurements()
    {
        QVector<quint16> r(161, 0);
        r[PT::TEMP1 - 0x0100]     = 265;             // 26.5 ℃
        r[PT::HUM1 - 0x0100]      = 600;             // 60.0 %RH（点表 ÷10）
        r[PT::TEMP2 - 0x0100]     = quint16(-55);    // -5.5 ℃（s16）
        r[PT::HUM2 - 0x0100]      = 700;             // 70.0 %RH（点表 ÷10）
        r[PT::AA_AMP - 0x0100]    = 33;
        r[PT::UHF_AMP - 0x0100]   = quint16(-18);
        r[PT::FIRE_U - 0x0100]    = 120;             // ÷100 = 1.2 mW/cm²
        r[PT::SMOKE_NUM - 0x0100] = 80;
        const InfoSnapshot s = parseInfoBlock(r);
        QCOMPARE(s.temp1, 26.5);
        QCOMPARE(s.hum1, 60.0);
        QCOMPARE(s.temp2, -5.5);
        QCOMPARE(s.hum2, 70.0);
        QCOMPARE(s.pdAA_amp, 33);
        QCOMPARE(s.pdUHF_amp, -18);
        QCOMPARE(s.arc, 1.2);
        QCOMPARE(s.smoke, 80);
    }

    void infoTwelvePoints()
    {
        QVector<quint16> r(161, 0);
        r[PT::T_A1 - 0x0100]      = 315;             // 31.5 ℃
        r[PT::T_A1 - 0x0100 + 11] = quint16(-20);    // -2.0 ℃
        r[PT::WT_STATE - 0x0100]  = quint16((1 << 0) | (1 << 11));
        r[PT::ALARM2 - 0x0100]    = quint16(1 << 11);
        const InfoSnapshot s = parseInfoBlock(r);
        QCOMPARE(s.temps.size(), 12);
        QCOMPARE(s.temps.at(0), 31.5);
        QCOMPARE(s.temps.at(11), -2.0);
        QVERIFY(s.online.at(0)); QVERIFY(s.online.at(11)); QVERIFY(!s.online.at(5));
        QVERIFY(!s.almBits.at(0)); QVERIFY(s.almBits.at(11));
    }

    void infoClock()
    {
        QVector<quint16> r(161, 0);
        r[PT::NOW_YEAR - 0x0100]     = 2026;
        r[PT::NOW_YEAR - 0x0100 + 1] = 11;
        r[PT::NOW_YEAR - 0x0100 + 2] = 2;
        r[PT::NOW_YEAR - 0x0100 + 3] = 11;
        r[PT::NOW_YEAR - 0x0100 + 4] = 5;
        r[PT::NOW_YEAR - 0x0100 + 5] = 9;
        const InfoSnapshot s = parseInfoBlock(r);
        QVERIFY(s.clockValid);
        QCOMPARE(s.boardClock, QStringLiteral("2026-11-02 11:05:09"));
        QVERIFY(!s.shortBlock);
    }

    void infoClockRejectsInvalid()
    {
        QVector<quint16> r(161, 0);
        const auto setClock = [&r](int y, int mo, int d, int h, int mi, int se) {
            const int i = PT::NOW_YEAR - 0x0100;
            r[i] = quint16(y); r[i + 1] = quint16(mo); r[i + 2] = quint16(d);
            r[i + 3] = quint16(h); r[i + 4] = quint16(mi); r[i + 5] = quint16(se);
        };
        setClock(2026, 2, 30, 12, 30, 59);
        InfoSnapshot bad = parseInfoBlock(r);
        QVERIFY(!bad.clockValid);
        QVERIFY(bad.boardClock.isEmpty());
        setClock(2026, 12, 10, 24, 0, 0);
        bad = parseInfoBlock(r);
        QVERIFY(!bad.clockValid);
        QVERIFY(bad.boardClock.isEmpty());
        setClock(2026, 12, 10, 12, 60, 0);
        bad = parseInfoBlock(r);
        QVERIFY(!bad.clockValid);
        QVERIFY(bad.boardClock.isEmpty());
        setClock(2026, 12, 10, 12, 30, 60);
        bad = parseInfoBlock(r);
        QVERIFY(!bad.clockValid);
        QVERIFY(bad.boardClock.isEmpty());
        setClock(2024, 2, 29, 23, 59, 59);
        const InfoSnapshot good = parseInfoBlock(r);
        QVERIFY(good.clockValid);
        QCOMPARE(good.boardClock, QStringLiteral("2024-02-29 23:59:59"));
    }

    void infoShortBlock()
    {
        const InfoSnapshot s = parseInfoBlock(QVector<quint16>(48, 0));
        QVERIFY(s.shortBlock);
        QVERIFY(!s.clockValid);
        QVERIFY(s.boardClock.isEmpty());
        QCOMPARE(s.rawWords, 48);
    }

    // ---------------- RTU 切帧 ----------------
    void rtuSplitValid()
    {
        const QByteArray buf = frameWithCrc(QByteArray::fromHex("010302000B"));
        const RtuSplitResult r = rtuSplitFrames(buf, 1);
        QCOMPARE(r.badCrc, 0);
        QCOMPARE(r.frames.size(), 1);
        QCOMPARE(r.frames.at(0).len, 7);
        QCOMPARE(int(r.frames.at(0).addr), 1);
        QCOMPARE(r.frames.at(0).pdu, QByteArray::fromHex("0302000B"));
        QCOMPARE(r.frames.at(0).rest, 0);
        QVERIFY(r.warnings.isEmpty());
    }

    // 从站连回两帧（总线静默不够 3.5 字符）→ 必须两帧都切出来
    void rtuSplitSticky()
    {
        const QByteArray a = frameWithCrc(QByteArray::fromHex("010302000B"));
        const QByteArray b = frameWithCrc(QByteArray::fromHex("01030400100020"));
        const RtuSplitResult r = rtuSplitFrames(a + b, 1);
        QCOMPARE(r.frames.size(), 2);
        QCOMPARE(r.frames.at(0).pdu, QByteArray::fromHex("0302000B"));
        QCOMPARE(r.frames.at(1).pdu, QByteArray::fromHex("030400100020"));
        QCOMPARE(r.frames.at(0).rest, b.size());
    }

    void rtuSplitException()
    {
        const QByteArray buf = frameWithCrc(QByteArray::fromHex("018302"));
        const RtuSplitResult r = rtuSplitFrames(buf, 1);
        QCOMPARE(r.frames.size(), 1);
        QCOMPARE(r.frames.at(0).len, 5);
        QCOMPARE(r.frames.at(0).pdu, QByteArray::fromHex("8302"));
    }

    void rtuSplitWrite()
    {
        const QByteArray buf = frameWithCrc(QByteArray::fromHex("010600010258"));
        const RtuSplitResult r = rtuSplitFrames(buf, 1);
        QCOMPARE(r.frames.size(), 1);
        QCOMPARE(r.frames.at(0).pdu, QByteArray::fromHex("0600010258"));
    }

    // 别的从站在说话：丢弃并记警告，但不能把后面的正确帧一起丢掉
    void rtuSplitWrongAddr()
    {
        const QByteArray bad = frameWithCrc(QByteArray::fromHex("020302000B"));
        const QByteArray ok  = frameWithCrc(QByteArray::fromHex("010302000B"));
        const RtuSplitResult r = rtuSplitFrames(bad + ok, 1);
        QCOMPARE(r.frames.size(), 1);
        QCOMPARE(int(r.frames.at(0).addr), 1);
        QCOMPARE(r.badCrc, 0);
        QCOMPARE(r.warnings.size(), 1);
    }

    void rtuSplitHalfFrame()
    {
        const RtuSplitResult r = rtuSplitFrames(QByteArray::fromHex("01030200"), 1);
        QVERIFY(r.frames.isEmpty());
        QCOMPARE(r.badCrc, 1);
        QCOMPARE(r.warnings.size(), 1);
    }

    // 旧行为：坏帧就丢弃其后全部字节（不从噪声里猜）。这里把它锁住。
    void rtuSplitGarbageDropsRest()
    {
        const QByteArray buf = QByteArray::fromHex("FFFF")
                             + frameWithCrc(QByteArray::fromHex("010302000B"));
        const RtuSplitResult r = rtuSplitFrames(buf, 1);
        QVERIFY(r.frames.isEmpty());
        QCOMPARE(r.badCrc, 1);
    }

    // 未知功能码（点表禁用 0x10）→ 靠"全长度 CRC 扫描"兜底
    void rtuSplitUnknownFc()
    {
        const QByteArray buf = frameWithCrc(QByteArray::fromHex("0110000100020400010002"));
        const RtuSplitResult r = rtuSplitFrames(buf, 1);
        QCOMPARE(r.frames.size(), 1);
        QCOMPARE(r.frames.at(0).pdu, QByteArray::fromHex("10000100020400010002"));
    }

    // unit=0 = 不校验地址（探针/扫址用）
    void rtuSplitUnitZero()
    {
        const QByteArray buf = frameWithCrc(QByteArray::fromHex("090302000B"));
        QCOMPARE(rtuSplitFrames(buf, 0).frames.size(), 1);
        QVERIFY(rtuSplitFrames(buf, 1).frames.isEmpty());
    }

    // ---------------- 尺寸串解析（backend_util.h） ----------------
    // ★ 为什么单独立测：m_totalRecMB（录像 6 GB 硬上限的唯一判据）全靠
    //   sizeMb 把文件尺寸串加出来。2026-10-28 查出旧实现逐位取数字，
    //   "1.5 MB" 读成 15、"340 KB" 读成 340，累计容量必然跑偏 →
    //   上限从上线起就没生效过，而界面"已用 x / 6.0 GB"一直显示正常。
    //   这类错不抛异常、不花屏，只有单测能钉死。
    void sizeTextUnits_data()
    {
        QTest::addColumn<qint64>("bytes");
        QTest::addColumn<QString>("text");

        QTest::newRow("0")            << qint64(0)      << QStringLiteral("0 B");
        QTest::newRow("1023 B 上界")  << qint64(1023)   << QStringLiteral("1023 B");
        QTest::newRow("1 KB 下界")    << qint64(1024)   << QStringLiteral("1.0 KB");
        QTest::newRow("1.5 KB")       << qint64(1536)   << QStringLiteral("1.5 KB");
        QTest::newRow("1 MB 差 1 字节") << qint64(1048575) << QStringLiteral("1024.0 KB");
        QTest::newRow("1 MB 下界")    << qint64(1048576) << QStringLiteral("1.0 MB");
        // sizeText 永远不输出 GB：6 GB 也显示成 "6144.0 MB"。
        // 所以 sizeMb 的 G 分支服务的是外部来源的串（如 df 读数），不是 sizeText 的回环。
        QTest::newRow("6 GB 仍显示 MB")
            << (qint64(6) * 1024 * 1024 * 1024) << QStringLiteral("6144.0 MB");
    }
    void sizeTextUnits()
    {
        QFETCH(qint64, bytes);
        QFETCH(QString, text);
        QCOMPARE(sizeText(bytes), text);
    }

    void sizeMbUnits_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<double>("mb");

        QTest::newRow("MB 显式")        << QStringLiteral("1.5 MB")  << 1.5;
        QTest::newRow("无单位默认 MB")  << QStringLiteral("7")       << 7.0;
        QTest::newRow("KB")             << QStringLiteral("340 KB")  << 340.0 / 1024.0;
        QTest::newRow("K 单字母")       << QStringLiteral("3 K")     << 3.0 / 1024.0;
        QTest::newRow("B 字节")         << QStringLiteral("512 B")   << 512.0 / 1048576.0;
        QTest::newRow("GB")             << QStringLiteral("1.5 GB")  << 1536.0;
        QTest::newRow("G 单字母")       << QStringLiteral("2 G")     << 2048.0;
        QTest::newRow("数字单位无空格") << QStringLiteral("10.1MB")  << 10.1;
        QTest::newRow("约等号前缀")     << QStringLiteral("≈2.0 MB") << 2.0;
        QTest::newRow("前后空格")       << QStringLiteral("  12.5 MB  ") << 12.5;
        QTest::newRow("空串")           << QString()                 << 0.0;
        QTest::newRow("纯文本")         << QStringLiteral("abc")     << 0.0;
        QTest::newRow("只有单位")       << QStringLiteral("MB")      << 0.0;
        QTest::newRow("0 B")            << QStringLiteral("0 B")     << 0.0;
        // 负号会被丢弃（数字扫描只认数字和小数点）。文件尺寸不会为负，
        // 这里只是把行为钉住 —— 若哪天想用 "-1 表示未知"，先改实现再来改这条。
        QTest::newRow("负号被丢弃")     << QStringLiteral("-3.5 MB") << 3.5;
    }
    void sizeMbUnits()
    {
        QFETCH(QString, text);
        QFETCH(double, mb);
        // 不用 QCOMPARE(double,double)：它走 qFuzzyCompare，对 0 值恒判不等
        QVERIFY2(qFuzzyIsNull(sizeMb(text) - mb),
                 qPrintable(QStringLiteral("%1 应解析为 %2 MB，实际 %3")
                            .arg(text).arg(mb).arg(sizeMb(text))));
    }

    void sizeRoundTrip_data()
    {
        QTest::addColumn<qint64>("bytes");
        QTest::newRow("0")                 << qint64(0);
        QTest::newRow("512 B")             << qint64(512);
        QTest::newRow("1.5 KB")            << qint64(1536);
        QTest::newRow("100 KB")            << qint64(100 * 1024);
        QTest::newRow("1 MB")              << qint64(1048576);
        QTest::newRow("典型录像段 10.1 MB") << qint64(10590617);   // ≈10.1 MB
        QTest::newRow("6 GB 上限")         << (qint64(6) * 1024 * 1024 * 1024);
    }
    void sizeRoundTrip()
    {
        QFETCH(qint64, bytes);
        const QString text = sizeText(bytes);
        const double back = sizeMb(text);
        // sizeText 的 KB/MB 都只留 1 位小数 → 往返必然有舍入。
        // 最大舍入误差 0.05 MB（MB 档半个末位），容差取 0.06 MB；
        // 用 qFuzzyCompare 断精确相等就是一条必因舍入而失败的断言，不要写。
        QVERIFY2(qAbs(back - bytes / 1048576.0) <= 0.06,
                 qPrintable(QStringLiteral("%1 回读 %2 MB，偏差 %3 MB")
                            .arg(text).arg(back).arg(back - bytes / 1048576.0)));
    }

    // 2026-10-28 真 bug 的形态固化：录像容量判据算错 → 6 GB 硬上限失效。
    void recCapacitySumRegression()
    {
        // 12 段录像、每段 "10.1 MB"：真值合计 121.2 MB。
        // 旧的逐位取数字实现会把这批算成 12×101=1212 MB —— 差 10 倍，
        // 谁改回那种写法，这条断言先炸。
        QStringList segs;                                       // 12 段典型录像
        for (int i = 0; i < 12; ++i) segs << QStringLiteral("10.1 MB");
        double sum = 0.0;
        for (const QString &s : segs) sum += sizeMb(s);
        QVERIFY(qAbs(sum - 121.2) < 0.01);

        // 上限判据的边界必须钉死：6 GB = 6144 MB。608 段不触发清理、
        // 第 609 段必须触发。判据偏一点，边界就整体平移 ——
        // 提前触发会删还能用的录像，滞后触发会把 eMMC 写满。
        double total = 0.0;
        for (int i = 0; i < 608; ++i) total += sizeMb(QStringLiteral("10.1 MB"));
        QVERIFY(total < 6144.0);                        // 608×10.1 = 6140.8
        total += sizeMb(QStringLiteral("10.1 MB"));
        QVERIFY(total > 6144.0);                        // 609×10.1 = 6150.9

        // 混合单位累计：录像目录里还有抓图(KB)、旧段(GB)、裸字节数，都要能折回 MB
        const double mixed = sizeMb(QStringLiteral("512 KB"))
                           + sizeMb(QStringLiteral("1.5 GB"))
                           + sizeMb(QStringLiteral("1048576 B"));
        QVERIFY(qAbs(mixed - (0.5 + 1536.0 + 1.0)) < 0.01);
    }

    // ★ 2026-12-09 G-001：加热启停交叉校验必须按量纲分方向。
    //   旧实现四组统一要求"启 < 停"，而湿度语义相反（80%RH 启除湿、50%RH 停，
    //   点表默认 800/500）→ 默认参数不改也点不了保存，参数设置整体不可用。
    //   用例直接取点表默认值，改实现先把这几条撞出来。
    void heatCrossDirection()
    {
        // 点表默认四组：温度 5/15、湿度 80/50（0x0005~0x000C）
        struct { double start; double stop; bool startHigher; } defaults[] = {
            { 5.0, 15.0, false }, { 80.0, 50.0, true },
            { 5.0, 15.0, false }, { 80.0, 50.0, true },
        };
        for (const auto &d : defaults) {
            QVERIFY2(startStopCrossCheck(d.start, d.stop, d.startHigher).isEmpty(),
                     qPrintable(QStringLiteral("默认值 %1/%2（%3）不应被判为倒挂")
                                .arg(d.start).arg(d.stop)
                                .arg(d.startHigher ? QStringLiteral("湿度")
                                                   : QStringLiteral("温度"))));
        }

        // 真倒挂两边都要拒绝；温度 15/5、湿度 50/80 是典型手误
        QVERIFY(!startStopCrossCheck(15.0, 5.0, false).isEmpty());
        QVERIFY(!startStopCrossCheck(50.0, 80.0, true).isEmpty());

        // 相等也不成立：启/停同值会让加热器反复启停（旧实现同样拒绝这一点）
        QVERIFY(!startStopCrossCheck(10.0, 10.0, false).isEmpty());
        QVERIFY(!startStopCrossCheck(10.0, 10.0, true).isEmpty());
    }

    // ★ 2026-12-09 G-024：12 点 × 1Hz 全落 raw，日约 106 万行，eMMC 写放大
    //   10~30 倍。raw 改为 10 秒降采样；minute 聚合仍走 1Hz 内存样本。
    void rawSampleThrottle()
    {
        const qint64 t0 = 1700000000;
        // 10 秒内不重复写（同一点）
        QVERIFY(!rawSampleDue(t0 + 0, t0));
        QVERIFY(!rawSampleDue(t0 + 9, t0));
        // 到 10 秒必须写
        QVERIFY(rawSampleDue(t0 + 10, t0));
        QVERIFY(rawSampleDue(t0 + 11, t0));
        // 跨过一分钟仍按 10 秒节流（不能攒到分钟边界才写）
        QVERIFY(rawSampleDue(t0 + 60, t0 + 50));
        QVERIFY(!rawSampleDue(t0 + 59, t0 + 50));

        // 估算写放大：12 点 × 1Hz = 1,036,800 行/天；10 秒降采样后 103,680 行/天
        const int points = 12;
        const qint64 perDay = 86400;
        QCOMPARE(points * (perDay / 1), 1036800);
        QCOMPARE(points * (perDay / 10), 103680);
    }

    // ---------------- 温度历史分桶（history_store） ----------------
    // day 表为空 → daily() 走 minute 兜底分桶。
    // ★ 兜底 SQL 用 strftime(...,'localtime')：若被改成 UTC，23:59 与次日
    //   00:01 的样本会落进同一天（东八区下差 8 小时），整条曲线偏一天 ——
    //   界面照常画图，没人看得出来。所以专门用跨日边界时刻钉死分桶。
    void histDailyBucketsAcrossMidnight()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        // ★ 12-09 修时间炸弹：daily() 的 minute 兜底只扫"最近 N 天"（sinceMin），
        //   样本日期写死 2026-10-28 时，过了 7 天窗口就查回 0 行。
        //   改成相对今天：昨天 23:58/23:59 + 今天 00:01，跨日边界不变。
        const QDate today = QDate::currentDate();
        const QDate yday = today.addDays(-1);
        const QDateTime late(yday, QTime(23, 58));
        const QDateTime edge(yday, QTime(23, 59));
        const QDateTime next(today, QTime(0, 1));
        QVERIFY(insertMinute(1, late, 40.0, 38.0, 39.0, 60));
        QVERIFY(insertMinute(1, edge, 44.0, 36.0, 41.0, 60));
        QVERIFY(insertMinute(1, next, 30.0, 28.0, 29.0, 60));
        QVERIFY(insertMinute(2, edge, 99.0, 99.0, 99.0, 60));   // 别的点不能串进来

        const QVariantList rows = h->daily(1, 7);
        QCOMPARE(rows.size(), 2);                               // 23:59 与次日 00:01 必须分成两天
        const QVariantMap d28 = rows.at(0).toMap();
        const QVariantMap d29 = rows.at(1).toMap();
        // label 是 "yyyy-MM-dd" 掐头成 "MM-dd"；期望值从构造样本的同一本地墙钟推出来
        QCOMPARE(d28.value(QStringLiteral("label")).toString(),
                 edge.date().toString(QStringLiteral("MM-dd")));
        QCOMPARE(d29.value(QStringLiteral("label")).toString(),
                 next.date().toString(QStringLiteral("MM-dd")));
        QCOMPARE(d28.value(QStringLiteral("max")).toDouble(), 44.0);
        QCOMPARE(d28.value(QStringLiteral("min")).toDouble(), 36.0);
        QCOMPARE(d28.value(QStringLiteral("avg")).toDouble(), 40.0);   // AVG(39,41)：分钟均值的均值
        QCOMPARE(d29.value(QStringLiteral("avg")).toDouble(), 29.0);
    }

    // day 表已有日期以 day 为准；缺失日期由 minute 兜底补齐（★ 审计修复 B3：
    // 原来整表非空就不兜底，断电跨天缺天；两表同日期时仍以 day 为准不跳数）。
    void histDailyPrefersDayTable()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        const QDate today = QDate::currentDate();
        const QDate dDay = today.addDays(-2);
        const QDate dMin = today.addDays(-1);
        // 独立 pointId=4 规避 histStore() 不清 m_seriesCache 的已知夹具限制
        QVERIFY(insertDay(4, dDay.toString(QStringLiteral("yyyy-MM-dd")), 50.0, 30.0, 40.0, 1440));
        QVERIFY(insertMinute(4, QDateTime(dMin, QTime(12, 0)),
                             44.0, 36.0, 40.0, 60));
        // 同一天 minute 也有一条：day 表已有该日期时以 day 为准
        QVERIFY(insertMinute(4, QDateTime(dDay, QTime(12, 0)),
                             99.0, 99.0, 99.0, 60));
        const QVariantList rows = h->daily(4, 7);
        QCOMPARE(rows.size(), 2);                               // day 行 + minute 补齐的缺失日
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("label")).toString(),
                 dDay.toString(QStringLiteral("MM-dd")));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("max")).toDouble(), 50.0);   // day 优先
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("label")).toString(),
                 dMin.toString(QStringLiteral("MM-dd")));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("max")).toDouble(), 44.0);
    }

    // 跨月边界：09-30 23:59 与 10-01 00:01 必须分成两个月（同跨日问题的月版）
    void histMonthlyBucketsAcrossMonth()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        const QDateTime sep(QDate(2026, 9, 30), QTime(23, 59));
        const QDateTime oct(QDate(2026, 10, 1), QTime(0, 1));
        QVERIFY(insertMinute(1, sep, 42.0, 40.0, 41.0, 60));
        QVERIFY(insertMinute(1, oct, 38.0, 36.0, 37.0, 60));

        const QVariantList rows = h->monthly(1, 3);
        QCOMPARE(rows.size(), 2);
        // month 兜底的 label 是 "yyyy-MM" 掐成 "yy-MM"
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("label")).toString(),
                 sep.date().toString(QStringLiteral("yy-MM")));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("label")).toString(),
                 oct.date().toString(QStringLiteral("yy-MM")));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("avg")).toDouble(), 41.0);
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("min")).toDouble(), 36.0);
    }

    // ★ 审计修复 B3：断电跨日后启动补算 —— minute 有两天数据但 day/month 缺行，
    //   catchUpAggregates() 必须把缺失的日聚合与月聚合一并补齐。
    void histBackfillsMissingDayAndMonth()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        const QDate today = QDate::currentDate();
        const QDate yday = today.addDays(-1);
        const QDate dby = today.addDays(-2);
        QVERIFY(insertMinute(5, QDateTime(dby, QTime(10, 0)), 30.0, 20.0, 25.0, 60));
        QVERIFY(insertMinute(5, QDateTime(yday, QTime(10, 0)), 44.0, 36.0, 40.0, 60));

        h->catchUpAggregates();

        QSqlQuery q(QSqlDatabase::database(QStringLiteral("ddcj_hist")));
        QVERIFY(q.exec("SELECT COUNT(*) FROM day WHERE point=5"));
        QVERIFY(q.next());
        QCOMPARE(q.value(0).toInt(), 2);
        QVERIFY(q.exec("SELECT COUNT(*) FROM month WHERE point=5"));
        QVERIFY(q.next());
        QVERIFY(q.value(0).toInt() >= 1);   // 跨月时是 2，同月时为 1

        const QVariantList rows = h->daily(5, 7);
        QCOMPARE(rows.size(), 2);
        // daily 结果直接来自刚补算出的 day 表（而不是 minute 兜底）
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("max")).toDouble(), 44.0);
    }

    // ★ 审计修复 B3：day 表已有旧日期但缺当天时，daily 必须用 minute 补齐缺失日期，
    //   不能因为整表非空就只显示旧行。
    void histDailyMergesMissingDayWhenTableNonEmpty()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        const QDate today = QDate::currentDate();
        const QDate yday = today.addDays(-1);
        QVERIFY(insertDay(6, yday.toString(QStringLiteral("yyyy-MM-dd")), 50.0, 30.0, 40.0, 1440));
        QVERIFY(insertMinute(6, QDateTime(today, QTime(0, 1)), 30.0, 28.0, 29.0, 60));

        const QVariantList rows = h->daily(6, 7);
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("label")).toString(),
                 yday.toString(QStringLiteral("MM-dd")));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("max")).toDouble(), 50.0);
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("label")).toString(),
                 today.toString(QStringLiteral("MM-dd")));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("avg")).toDouble(), 29.0);
    }

    // 全新空库：不能凭空长出曲线（Mock 种子被 setSeedDemo(false) 关死的直接验证）
    void histEmptyStore()
    {
        HistoryStore *h = histStore();
        QVERIFY(h && h->ready());
        QVERIFY(h->daily(1, 30).isEmpty());
        // ★ 12-09：monthly 的兜底聚合结果有 m_seriesCache（同一分钟内复用）。
        //   夹具只清四张表、清不到缓存，而上一个用例刚算过 monthly(1,3) 并缓存了，
        //   这里直接查会命中旧结果。换一个没被任何用例查过的测点重新验。
        QVERIFY(h->monthly(3, 3).isEmpty());
    }

    // ★ 2026-12-09 G-024：写放大回归。1Hz 采样 5 轮 × 12 点 = 60 次调用，
    //   旧实现会落 60 条 raw；10 秒降采样下每点最多 1 条（≤12）。
    void histRawDownsample()
    {
        HistoryStore *h = histStore();          // 夹具已清空 raw/minute/day/month
        QVERIFY(h && h->ready());
        QSqlQuery q(QSqlDatabase::database(QStringLiteral("ddcj_hist")));

        for (int round = 0; round < 5; ++round)
            for (int pt = 1; pt <= 12; ++pt)
                h->sample(pt, 30.0 + pt);

        QVERIFY(q.exec(QStringLiteral("SELECT COUNT(*) FROM raw")));
        QVERIFY(q.next());
        const int rows = q.value(0).toInt();
        QVERIFY2(rows <= 12,
                 qPrintable(QStringLiteral("5 轮 ×12 点只该留 ≤12 条 raw，实际 %1 条")
                            .arg(rows)));
    }

    // ============================================================
    // ★ G-017（2026-12-09）：AI/人脸层纯函数
    //   这一层原来 0 覆盖，而 safeDirName 是安全相关、align 数学改错不报错。
    // ============================================================

    void pathSafeDirName()
    {
        // 正常姓名：仅去首尾空白，其余原样
        QCOMPARE(safeDirName(QStringLiteral(" 张三 ")), QStringLiteral("张三"));
        // 退化：空 / 纯空白 / "." 一律空串（调用方据此拒绝）
        QCOMPARE(safeDirName(QString()), QString());
        QCOMPARE(safeDirName(QStringLiteral("   ")), QString());
        QCOMPARE(safeDirName(QStringLiteral(".")), QString());
        // 分隔符与盘符冒号被移除
        QCOMPARE(safeDirName(QStringLiteral("a/b\\c:d")), QStringLiteral("abcd"));
        // ".." 折叠为 "."，结果里不得再出现穿越形态
        QCOMPARE(safeDirName(QStringLiteral("a..b")), QStringLiteral("a.b"));
        const QString trav = safeDirName(QStringLiteral("../../etc/passwd"));
        QVERIFY(!trav.contains(QStringLiteral("..")));
        QVERIFY(!trav.contains(QChar('/')));
        QVERIFY(!trav.startsWith(QStringLiteral("/")));
        // 纯 ".." 折叠成 "."，再按退化契约 → 空串
        QCOMPARE(safeDirName(QStringLiteral("..")), QString());
    }

    void aiEstimateAffine2D()
    {
        const double PI = 3.14159265358979323846;
        const double ang = PI / 6.0, sc = 1.5;        // 旋转 30° + 缩放 1.5
        const double a =  sc * std::cos(ang), b = -sc * std::sin(ang);
        const double c =  sc * std::sin(ang), d =  sc * std::cos(ang);
        const double tx = 10.0, ty = -7.0;

        std::vector<QPointF> src = {{0,0},{10,0},{0,10},{10,10},{5,5}};
        std::vector<QPointF> dst;
        for (const QPointF &p : src)
            dst.push_back(QPointF(a*p.x() + b*p.y() + tx, c*p.x() + d*p.y() + ty));

        float M[6];
        // ★ G-062（2026-12-09）：默认已是**相似变换**（4 自由度），同一点集必须精确还原，
        //   且结构上满足 M[3] = -M[1]、M[4] = M[0]（不再是 6 参全仿射）。
        QVERIFY(aigeom::estimateAffine2D(src, dst, M));
        QVERIFY(qAbs(M[0] - a) < 1e-3);
        QVERIFY(qAbs(M[1] - b) < 1e-3);
        QVERIFY(qAbs(M[2] - tx) < 1e-3);
        QVERIFY(qAbs(M[3] - c) < 1e-3);
        QVERIFY(qAbs(M[4] - d) < 1e-3);
        QVERIFY(qAbs(M[5] - ty) < 1e-3);

        // 共线点集在相似变换下**可解**（2× 缩放 + 平移 3）——
        // 与 6 参全仿射不同，"5 点共线"不再是退化条件。
        std::vector<QPointF> col = {{0,0},{1,1},{2,2},{3,3},{4,4}};
        std::vector<QPointF> colDst;
        for (const QPointF &p : col)
            colDst.push_back(QPointF(p.x()*2 + 3, p.y()*2 + 3));
        float M2[6];
        QVERIFY(aigeom::estimateAffine2D(col, colDst, M2));
        QVERIFY(qAbs(M2[0] - 2.0) < 1e-3);
        QVERIFY(qAbs(M2[1]) < 1e-3);
        QVERIFY(qAbs(M2[2] - 3.0) < 1e-3);
        QVERIFY(qAbs(M2[3]) < 1e-3);
        QVERIFY(qAbs(M2[4] - 2.0) < 1e-3);
        QVERIFY(qAbs(M2[5] - 3.0) < 1e-3);

        // 4 自由度约束：剪切目标（x + 0.5y）不能被相似变换吃掉——
        // 结果必须保持相似结构、行列式为正（禁止反射）；全仿射对照能精确解出剪切。
        std::vector<QPointF> shear;
        for (const QPointF &p : src)
            shear.push_back(QPointF(p.x() + 0.5*p.y(), p.y()));
        float Ms[6];
        QVERIFY(aigeom::estimateAffine2D(src, shear, Ms));
        QVERIFY(qAbs(Ms[3] + Ms[1]) < 1e-4);
        QVERIFY(qAbs(Ms[4] - Ms[0]) < 1e-4);
        QVERIFY(Ms[0]*Ms[4] - Ms[1]*Ms[3] > 0.0f);
        // 最小二乘相似解对这组对称点集是 a=1、b=-0.25（把一部分剪切折成旋转），
        // 但绝不会解出全仿射那个真正的剪切系数 0.5 —— 4 自由度约束生效。
        QVERIFY(qAbs(Ms[0] - 1.0) < 1e-4);
        QVERIFY(qAbs(Ms[1] - 0.25) < 1e-4);
        float Mf[6];
        QVERIFY(aigeom::estimateAffine2DFull(src, shear, Mf));
        QVERIFY(qAbs(Mf[0] - 1.0) < 1e-4);
        QVERIFY(qAbs(Mf[1] - 0.5) < 1e-4);

        // 退化：源点全部重合（尺度不可估）→ false；点数不足 → false
        std::vector<QPointF> same = {{2,3},{2,3},{2,3},{2,3}};
        std::vector<QPointF> sameDst = {{5,5},{6,6},{7,7},{8,8}};
        QVERIFY(!aigeom::estimateAffine2D(same, sameDst, M2));
        QVERIFY(!aigeom::estimateAffine2D({{0,0}}, sameDst, M2));
    }

    void aiWarpAffineBgr()
    {
        QImage img(4, 4, QImage::Format_RGB888);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                img.setPixelColor(x, y, QColor(x*40, y*40, (x+y)*20));

        // 恒等：逐像素一致（输出 BGR：+0=B +1=G +2=R）
        const float I[6] = {1,0,0, 0,1,0};
        std::vector<unsigned char> out;
        aigeom::warpAffineBgr(img, I, out, 4, 4);
        QCOMPARE(int(out.size()), 4*4*3);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const QColor c = img.pixelColor(x, y);
                QCOMPARE(int(out[(y*4+x)*3 + 0]), c.blue());
                QCOMPARE(int(out[(y*4+x)*3 + 1]), c.green());
                QCOMPARE(int(out[(y*4+x)*3 + 2]), c.red());
            }

        // 平移 (+1,0)：第 0 列越界填 0，其余取源 x-1
        const float T[6] = {1,0,1, 0,1,0};
        aigeom::warpAffineBgr(img, T, out, 4, 4);
        for (int y = 0; y < 4; ++y) {
            QCOMPARE(int(out[(y*4+0)*3 + 0]), 0);
            QCOMPARE(int(out[(y*4+0)*3 + 1]), 0);
            QCOMPARE(int(out[(y*4+0)*3 + 2]), 0);
            for (int x = 1; x < 4; ++x) {
                const QColor c = img.pixelColor(x-1, y);
                QCOMPARE(int(out[(y*4+x)*3 + 0]), c.blue());
                QCOMPARE(int(out[(y*4+x)*3 + 1]), c.green());
                QCOMPARE(int(out[(y*4+x)*3 + 2]), c.red());
            }
        }
    }

    void faceStoreBasics()
    {
        QTemporaryDir dir;                    // 库进临时目录，不碰源码树
        QVERIFY(dir.isValid());
        // FaceStore 用固定连接名（ddcj_face）：同进程只开一个，作用域结束析构即释放。
        {
            FaceStore fs(dir.filePath(QStringLiteral("face.db")));
            QString err;
            QVERIFY2(fs.open(&err), qPrintable(err));

            // 两个正交方向：v1 前半、v2 后半（enroll 内部会各自 L2 归一化）
            QVector<float> v1(128, 0.0f), v2(128, 0.0f);
            for (int i = 0;  i < 64;  ++i) v1[i] = 1.0f;
            for (int i = 64; i < 128; ++i) v2[i] = 2.0f;

            QVERIFY2(fs.enroll(QStringLiteral("张三"), QStringLiteral("admin"),
                               QStringLiteral("a.jpg"), v1, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QVERIFY2(fs.enroll(QStringLiteral("张三"), QStringLiteral("admin"),
                               QStringLiteral("b.jpg"), v2, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QCOMPARE(fs.personCount(), 1);
            QCOMPARE(fs.faceCount(), 2);

            const QVector<FaceStore::Person> ps = fs.loadAll();
            QCOMPARE(ps.size(), 1);
            QCOMPARE(ps[0].name, QStringLiteral("张三"));
            QCOMPARE(ps[0].faceCount, 2);
            // ★ G-064（2026-12-09）：多张脸各存一条向量，不再求均值。
            //   兼容字段 embedding = 第一张（前半 64 维各 1/8），L2 == 1。
            QCOMPARE(ps[0].embeddings.size(), 2);
            QVERIFY(qAbs(ps[0].embedding[0]  - 0.125f) < 1e-5);
            QVERIFY(qAbs(ps[0].embedding[64]) < 1e-6f);
            double n2 = 0.0;
            for (float f : ps[0].embedding) n2 += double(f) * f;
            QVERIFY(qAbs(n2 - 1.0) < 1e-5);
            // 与自身余弦 ≈ 1
            QVERIFY(qAbs(FaceStore::cosine(ps[0].embedding, ps[0].embedding) - 1.0f) < 1e-4);

            // 阈值命中（自身） / 不命中（全负单位向量，与两张模板的余弦均 < 0）
            QVERIFY(FaceStore::match(ps[0].embedding, ps, 0.9f).matched);
            QVector<float> u2(128, float(-1.0 / std::sqrt(128.0)));
            QVERIFY(!FaceStore::match(u2, ps, 0.9f).matched);

            // 删：存在返回 Deleted，再删不存在返回 NotFound（★ K19 拆成三态）
            QCOMPARE(int(fs.removePerson(QStringLiteral("张三"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::Deleted));
            QCOMPARE(int(fs.removePerson(QStringLiteral("张三"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::NotFound));
            QCOMPARE(fs.personCount(), 0);
        }
    }

    // G-063：enroll 事务 —— 照片路径冲突时必须整体回滚，不留无脸 person
    void faceStoreEnrollRollback()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            FaceStore fs(dir.filePath(QStringLiteral("face.db")));
            QString err;
            QVERIFY2(fs.open(&err), qPrintable(err));

            QVector<float> v(128, 0.0f);
            v[0] = 1.0f;
            QVERIFY2(fs.enroll(QStringLiteral("甲"), QStringLiteral("operator"),
                               QStringLiteral("same.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QCOMPARE(fs.personCount(), 1);

            // 同名新增第二张（不同照片路径）：允许，人数不变
            QVERIFY2(fs.enroll(QStringLiteral("甲"), QStringLiteral("operator"),
                               QStringLiteral("second.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QCOMPARE(fs.personCount(), 1);
            QCOMPARE(fs.faceCount(), 2);

            // 另一人复用同一照片路径 → UNIQUE 冲突，必须失败且不留孤儿 person
            QVERIFY(!fs.enroll(QStringLiteral("乙"), QStringLiteral("operator"),
                               QStringLiteral("same.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err));
            QVERIFY(!err.isEmpty());
            QCOMPARE(fs.personCount(), 1);
            QCOMPARE(fs.faceCount(), 2);
            QVERIFY(!fs.people().contains(QStringLiteral("乙")));
            QCOMPARE(fs.loadAll().size(), 1);
        }
    }

    // G-064：同名多模板取 max —— 两向量正交时，查询与其中一张完全一致必须命中；
    // "均值模板"口径下余弦只有 0.707，会被阈值 0.9 误拒（本用例是该差异的回归锁）
    void faceStoreMultiTemplateMax()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            FaceStore fs(dir.filePath(QStringLiteral("face.db")));
            QString err;
            QVERIFY2(fs.open(&err), qPrintable(err));

            QVector<float> e1(128, 0.0f), e2(128, 0.0f);
            for (int i = 0;  i < 64;  ++i) e1[i] = 1.0f;   // 前半
            for (int i = 64; i < 128; ++i) e2[i] = 1.0f;   // 后半（与 e1 正交）
            QVERIFY2(fs.enroll(QStringLiteral("李四"), QStringLiteral("operator"),
                               QStringLiteral("p1.jpg"), e1, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QVERIFY2(fs.enroll(QStringLiteral("李四"), QStringLiteral("operator"),
                               QStringLiteral("p2.jpg"), e2, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));

            const QVector<FaceStore::Person> ps = fs.loadAll();
            QCOMPARE(ps.size(), 1);
            QCOMPARE(ps[0].embeddings.size(), 2);
            QCOMPARE(ps[0].faceCount, 2);

            // 查询 = 第一张（L2 归一化后各维 1/8）；max 模板 → 1.0
            QVector<float> q(128, 0.0f);
            for (int i = 0; i < 64; ++i) q[i] = 1.0f / 8.0f;
            const FaceStore::Match m = FaceStore::match(q, ps, 0.9f);
            QVERIFY(m.matched);
            QCOMPARE(m.name, QStringLiteral("李四"));
            QVERIFY(qAbs(m.score - 1.0f) < 1e-4);
        }
    }

    // G-074：录入质量门槛 —— 低分/太远/侧脸/模糊必须拒绝，正常正脸放行
    void faceStoreQualityGate()
    {
        // 正常：帧宽 640，脸 300×380，双眼距 90，清晰度 30
        FaceStore::Quality ok = FaceStore::assessQuality(0.92f, 300.f, 380.f, 90.f, 640.f, 30.0);
        QVERIFY(ok.ok);
        QCOMPARE(QString::fromLatin1(ok.code), QStringLiteral("ok"));

        // YuNet 置信度不足
        FaceStore::Quality low = FaceStore::assessQuality(0.41f, 300.f, 380.f, 90.f, 640.f, 30.0);
        QVERIFY(!low.ok);
        QCOMPARE(QString::fromLatin1(low.code), QStringLiteral("low_quality"));

        // 太远：脸最短边 40 < 640*0.08 = 51.2
        FaceStore::Quality far = FaceStore::assessQuality(0.92f, 40.f, 60.f, 0.f, 640.f, 30.0);
        QVERIFY(!far.ok);
        QCOMPARE(QString::fromLatin1(far.code), QStringLiteral("far_face"));

        // 侧脸：框够大但双眼距 20 < 640*0.06 = 38.4
        FaceStore::Quality side = FaceStore::assessQuality(0.92f, 300.f, 380.f, 20.f, 640.f, 30.0);
        QVERIFY(!side.ok);
        QCOMPARE(QString::fromLatin1(side.code), QStringLiteral("far_face"));

        // 模糊：梯度能量 3 < 10
        FaceStore::Quality blur = FaceStore::assessQuality(0.92f, 300.f, 380.f, 90.f, 640.f, 3.0);
        QVERIFY(!blur.ok);
        QCOMPARE(QString::fromLatin1(blur.code), QStringLiteral("blurry"));

        // M06：未测量（valid=false）按其它门槛降级；实测零必须拒绝。
        FaceStore::Quality noAux = FaceStore::assessQuality(0.92f, 300.f, 380.f, 0.f, 640.f, 0.0, false);
        QVERIFY(noAux.ok);
        FaceStore::Quality zero = FaceStore::assessQuality(0.92f, 300.f, 380.f, 90.f, 640.f, 0.0, true);
        QVERIFY(!zero.ok);
        QCOMPARE(QString::fromLatin1(zero.code), QStringLiteral("blurry"));
        FaceStore::Quality tiny = FaceStore::assessQuality(0.92f, 4.f, 4.f, 0.f, 640.f, 30.0, true, false);
        QVERIFY(!tiny.ok);
        QCOMPARE(QString::fromLatin1(tiny.code), QStringLiteral("far_face"));
        FaceStore::Match same; same.matched = true; same.name = QStringLiteral("张三");
        QVERIFY(FaceStore::allowsAppend(QStringLiteral(" 张三 "), same));
        QVERIFY(!FaceStore::allowsAppend(QStringLiteral("李四"), same));
    }

    void faceStoreThresholdFiniteGate()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        FaceStore fs(dir.filePath(QStringLiteral("face.db")));
        QString err;
        QVERIFY2(fs.open(&err), qPrintable(err));
        QVERIFY(!fs.setThreshold(std::numeric_limits<float>::quiet_NaN()));
        QVERIFY(!fs.setThreshold(std::numeric_limits<float>::infinity()));
        QVERIFY(fs.setThreshold(0.5f));
        QVERIFY(qAbs(fs.threshold() - 0.5f) < 1e-4);
    }

    // G-075：cosine/match 的范数防护 —— 未归一化输入也必须算出真实余弦
    void faceStoreCosineNormGuard()
    {
        QVector<float> a(128, 0.0f);
        for (int i = 0; i < 64; ++i) a[i] = 2.0f;      // 范数 = 2*sqrt(64) = 16，非单位
        QVERIFY(qAbs(FaceStore::norm(a) - 16.0f) < 1e-4);
        // 自身余弦恒 1（旧点积口径会返回 64）
        QVERIFY(qAbs(FaceStore::cosine(a, a) - 1.0f) < 1e-5);

        // 同方向、不同模长的两向量 → 余弦 1
        QVector<float> b(128, 0.0f);
        for (int i = 0; i < 64; ++i) b[i] = 0.5f;
        QVERIFY(qAbs(FaceStore::cosine(a, b) - 1.0f) < 1e-5);

        // 反方向 → -1；零向量 → 0（不是 NaN）
        QVector<float> neg(128, 0.0f), zero(128, 0.0f);
        for (int i = 0; i < 64; ++i) neg[i] = -1.0f;
        QVERIFY(qAbs(FaceStore::cosine(a, neg) + 1.0f) < 1e-5);
        QCOMPARE(FaceStore::cosine(a, zero), 0.0f);

        // match 入口：未归一化的 query 与归一化模板同向，仍然命中且分数≈1
        FaceStore::Person p;
        p.name = QStringLiteral("王五");
        p.role = QStringLiteral("operator");
        p.embeddings.append(b);          // b 未归一化（范数 4）
        p.embedding = b;
        p.faceCount = 1;
        const FaceStore::Match m = FaceStore::match(a, {p}, 0.9f);
        QVERIFY(m.matched);
        QCOMPARE(m.name, QStringLiteral("王五"));
        QVERIFY(qAbs(m.score - 1.0f) < 1e-4);

        // 零范数 query → 不匹配（避免把"没有方向"当成高相似）
        QVERIFY(!FaceStore::match(zero, {p}, 0.0f).matched);
    }

    // ---------------- 第二轮审计 K20 embedding 维度/有限值 ----------------
    // 原来的 cosine 取 qMin(a.size,b.size) 只算共同前缀：一条 1 维、首维为正的
    // 坏模板与任何首维为正的查询余弦都是 1 → 直接越过认证阈值认错人。
    // 这个用例先在旧实现上必然失败（1 维同号得 1），修好后三层全部拒绝。
    void faceStoreEmbeddingBounds()
    {
        // ① 判据本身
        QVector<float> good(128, 0.0f);
        good[0] = 1.0f;
        QVERIFY(FaceStore::validEmbedding(good));
        // 维度不对：1 维 / 127 维 / 129 维都不合法
        QVector<float> one(1, 1.0f);
        QVERIFY(!FaceStore::validEmbedding(one));
        QVERIFY(!FaceStore::validEmbedding(QVector<float>(127, 0.5f)));
        QVERIFY(!FaceStore::validEmbedding(QVector<float>(129, 0.5f)));
        QVERIFY(!FaceStore::validEmbedding(QVector<float>()));
        // 非有限值：NaN / +Inf / -Inf
        QVector<float> nan(128, 0.5f);  nan[7]  = std::numeric_limits<float>::quiet_NaN();
        QVector<float> pinf(128, 0.5f); pinf[7] = std::numeric_limits<float>::infinity();
        QVector<float> ninf(128, 0.5f); ninf[7] = -std::numeric_limits<float>::infinity();
        QVERIFY(!FaceStore::validEmbedding(nan));
        QVERIFY(!FaceStore::validEmbedding(pinf));
        QVERIFY(!FaceStore::validEmbedding(ninf));
        QCOMPARE(FaceStore::cosine(nan, good), 0.0f);
        QCOMPARE(FaceStore::cosine(good, pinf), 0.0f);
        // 全零向量（零范数）没有方向，不能当模板
        QVERIFY(!FaceStore::validEmbedding(QVector<float>(128, 0.0f)));

        // ② cosine 不再按共同前缀算：维度不等一律 0
        QVector<float> query(128, 0.0f);
        for (int i = 0; i < 128; ++i) query[i] = 0.25f;
        // 旧口径下 cosine(1 维 [1], query) == 1（本行是回归锁）
        QCOMPARE(FaceStore::cosine(one, query), 0.0f);
        QCOMPARE(FaceStore::cosine(query, one), 0.0f);
        QCOMPARE(FaceStore::cosine(QVector<float>(127, 1.0f), query), 0.0f);

        // ③ match 层：手工构造的坏候选（绕过 loadAll）不得命中
        FaceStore::Person bad;
        bad.name = QStringLiteral("坏模板");
        bad.role = QStringLiteral("admin");
        bad.embeddings.append(one);          // 1 维同号 → 旧实现 cosine=1
        bad.embedding = one;
        bad.faceCount = 1;
        QVERIFY(!FaceStore::match(query, {bad}, 0.5f).matched);
        // NaN 候选同样不命中
        FaceStore::Person badNan = bad;
        badNan.embeddings = QVector<QVector<float>>{nan};
        QVERIFY(!FaceStore::match(good, {badNan}, 0.0f).matched);
        // 合法候选照常命中，坏候选混在一起也不影响好人
        FaceStore::Person ok;
        ok.name = QStringLiteral("好人");
        ok.role = QStringLiteral("operator");
        ok.embeddings.append(good);
        ok.embedding = good;
        ok.faceCount = 1;
        const FaceStore::Match m = FaceStore::match(good, {bad, ok}, 0.9f);
        QVERIFY(m.matched);
        QCOMPARE(m.name, QStringLiteral("好人"));
        // 一个人同时挂了合法模板和坏模板：坏模板不得抬高他的分数
        FaceStore::Person mixed = ok;
        mixed.embeddings = QVector<QVector<float>>{one, good};
        QCOMPARE(FaceStore::match(good, {mixed}, 0.9f).name, QStringLiteral("好人"));
        QVector<float> other(128, 0.0f);
        other[64] = 1.0f;                      // 与 good 正交
        QVERIFY(!FaceStore::match(other, {mixed}, 0.5f).matched);   // 旧实现 1 维会命中

        // ④ 入库层：直接调 enroll 传坏向量必须拒绝，且库里不留记录
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            FaceStore fs(dir.filePath(QStringLiteral("face.db")));
            QString err;
            QVERIFY2(fs.open(&err), qPrintable(err));
            QVERIFY(!fs.enroll(QStringLiteral("甲"), QStringLiteral("admin"),
                               QStringLiteral("x.jpg"), one, QStringLiteral("管理员"), QStringLiteral("admin"), &err));
            QVERIFY(!err.isEmpty());
            QVERIFY(!fs.enroll(QStringLiteral("甲"), QStringLiteral("admin"),
                               QStringLiteral("y.jpg"), nan, QStringLiteral("管理员"), QStringLiteral("admin"), &err));
            QVERIFY(!fs.enroll(QStringLiteral("甲"), QStringLiteral("admin"),
                               QStringLiteral("z.jpg"), QVector<float>(128, 0.0f), QStringLiteral("管理员"), QStringLiteral("admin"), &err));
            QCOMPARE(fs.personCount(), 0);
            QCOMPARE(fs.faceCount(), 0);
            QVERIFY(fs.loadAll().isEmpty());
            // 合法向量仍能正常入库（不因新增校验过度收紧）
            QVERIFY2(fs.enroll(QStringLiteral("甲"), QStringLiteral("admin"),
                               QStringLiteral("ok.jpg"), good, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));
            QCOMPARE(fs.personCount(), 1);

            // ⑤ 阈值本身也必须是合法有限值（否则 score >= threshold 要么恒 false
            //    要么恒 true，整条授权链静默失效）
            const float def = fs.threshold();
            QVERIFY(std::isfinite(def) && def > 0.0f && def <= 1.0f);
            QVERIFY(!fs.setThreshold(std::numeric_limits<float>::quiet_NaN()));
            QCOMPARE(fs.threshold(), def);                 // 写失败不得改值
            QVERIFY(!fs.setThreshold(0.0f));
            QVERIFY(!fs.setThreshold(2.0f));
            QVERIFY(!fs.setThreshold(-0.5f));
            QCOMPARE(fs.threshold(), def);
            QVERIFY(fs.setThreshold(0.5f));                 // 正常值照常写
            QVERIFY(qAbs(fs.threshold() - 0.5f) < 1e-4);
        }
    }

    // ---------------- 第二轮审计 K34 密码脱敏 ----------------
    // 原来 Pending::secret 只让审计 val 打成 ***，转手 OpTrace 和 qInfo 又把
    // 真实数字展开 → 主板 0x0039 操作密码明文落在 run.log / journald / 界面轨迹。
    // 这里锁住"哪些 key 算敏感"，防止新增出口时忘了走脱敏。
    void secretMaskingKeys()
    {
        QVERIFY(isSecretSetting(QStringLiteral("adminCode")));
        // 普通参数项一个都不能被误判成敏感（否则排障信息全丢）
        QVERIFY(!isSecretSetting(QStringLiteral("baud")));
        QVERIFY(!isSecretSetting(QStringLiteral("backlight")));
        QVERIFY(!isSecretSetting(QStringLiteral("smokeAlm")));
        QVERIFY(!isSecretSetting(QString()));
        QVERIFY(!isSecretSetting(QStringLiteral("AdminCode")));   // 大小写敏感，不猜
        // 占位
        QCOMPARE(secretMasked(true, QStringLiteral("1234")), QStringLiteral("***"));
        QCOMPARE(secretMasked(false, QStringLiteral("1234")), QStringLiteral("1234"));
        QCOMPARE(secretMasked(false, QString()), QString());
        // 密码位数不能通过掩码长度反推（一律三字符）
        QCOMPARE(secretMasked(true, QStringLiteral("1")), QStringLiteral("***"));
        QVERIFY(secretMasked(true, QStringLiteral("9999")).size() == 3);
    }

    // ---------------- 第二轮审计 K32 空配置回读假成功 ----------------
    // readbackValue() 未命中时返回 0，而"期望值为 0"的写（0x0018 全手动、
    // 阈值置 0、任何 expect==0 的帧）会因此立刻回读命中 → 屏上"已生效"、审计 Ok，
    // 主板却可能一帧都没收到。判据必须把"值是 0"与"没有值"分开。
    void readbackKnownGate()
    {
        using write_state::readbackKnown;
        const int base = PT::SW1_STATE;        // 0x0100
        const int words = PT::INFO_WORDS;      // 51
        const int cfgFull = 0x003C;            // 配置区读全（0x0000~0x003B）

        // ① 配置区从没读到（cfgSize=0）：任何配置地址都不"已知"
        //    这是原缺陷的核心 —— 空配置 + expect 0 会假成功。
        for (int a = 0; a <= 0x003B; ++a)
            QVERIFY2(!readbackKnown(quint16(a), base, words, 0, 0),
                     qPrintable(QString("addr 0x%1 在空配置下不该判已知")
                                    .arg(a, 4, 16, QChar('0'))));
        // ② 配置区读全：区内地址全部已知
        for (int a = 0; a <= 0x003B; ++a)
            QVERIFY(readbackKnown(quint16(a), base, words, words, cfgFull));
        // ③ 配置区部分读到（只读了前 0x20 字）：区内/区外要分清
        QVERIFY(readbackKnown(quint16(0x001F), base, words, words, 0x0020));
        QVERIFY(!readbackKnown(quint16(0x0020), base, words, words, 0x0020));
        QVERIFY(!readbackKnown(quint16(0x0038), base, words, words, 0x0020));

        // ④ 信息区：以块长度为准，不能拿 cfgSize 混过去
        QVERIFY(readbackKnown(quint16(base), base, words, 51, 0x003C));
        QVERIFY(readbackKnown(quint16(base + 50), base, words, 51, 0x003C));
        QVERIFY(!readbackKnown(quint16(base + 51), base, words, 51, 0x003C));
        // 信息区一个字都没读到
        QVERIFY(!readbackKnown(quint16(base), base, words, 0, 0x003C));
        // 信息区前半读到了，后半没到
        QVERIFY(readbackKnown(quint16(base + 9), base, words, 10, 0x003C));
        QVERIFY(!readbackKnown(quint16(base + 10), base, words, 10, 0x003C));
        // 信息区边界不能因为 cfgSize 大就被判已知（0x0100 远超配置区）
        QVERIFY(!readbackKnown(quint16(base + 3), base, words, 0, 0xFFFF));

        // ⑤ 回读命中链：空的配置区 + expect 0 必须不命中
        //    （readbackMatches 现在的第一道就是 readbackKnown，没读到直接 false）
        //    这里用 write_state 的同口径复现：known 为假时不得进入比较。
        auto matches = [&](quint16 addr, int infoSize, int cfgSize,
                           quint16 expect, quint16 mask) {
            if (!readbackKnown(addr, base, words, infoSize, cfgSize)) return false;
            return write_state::readbackMatches(0 /* 未读到时的占位值 */, expect, mask);
        };
        // 空配置 + 期望 0：旧实现会通过（0==0），现在必须 false
        QVERIFY(!matches(quint16(PT::MODE_SET), 0, 0, 0x0000, 0xFFFF));
        // 配置读全 + 期望 0：值确实是 0 时才算真命中
        QVERIFY(matches(quint16(PT::MODE_SET), 0, cfgFull, 0x0000, 0xFFFF));
        // 迟到配置：先空、后读全 —— 前一帧不得结算，后一帧才可以
        QVERIFY(!matches(quint16(PT::MODE_SET), 0, 0, 0x0000, 0xFFFF));
        QVERIFY(matches(quint16(PT::MODE_SET), 0, cfgFull, 0x0000, 0xFFFF));

        // ⑥ 模型侧封装与纯函数同一口径（配置区 60 字 = 0x003C）
        QCOMPARE(PT::SW1_STATE, 0x0100);
        QCOMPARE(PT::INFO_WORDS, 51);
    }

    // ---------------- 第二轮审计 K02 写回显不一致 ----------------
    // 原实现只在 ModbusClient 里 qWarning 一句就 writeOk：无回读位的线圈 13/11、
    // 复归、清操作、语音都直接记 Ack 甚至按 p.expect 更新掩码，主板明确回显
    // "未投入"了屏上仍显示"已投入"。判据必须把"回显 == 请求"作为成功的必要条件。
    void writeEchoMatches()
    {
        using write_state::coilEchoMatches;
        using write_state::registerEchoMatches;
        using write_state::expectedEcho;

        // ① 线圈：按语义归一 —— 非零 = ON，零 = OFF
        QVERIFY(coilEchoMatches(/*wantOn*/true,  0xFF00));   // 标准 ON
        QVERIFY(coilEchoMatches(/*wantOn*/false, 0x0000));   // 标准 OFF
        // 非标准但语义明确的编码不能被误判成失败（主板实现差异）
        QVERIFY(coilEchoMatches(true,  0x0001));
        QVERIFY(coilEchoMatches(true,  0x00FF));
        // 真正的不一致：请求 ON 回 OFF / 请求 OFF 回 ON
        QVERIFY(!coilEchoMatches(true,  0x0000));
        QVERIFY(!coilEchoMatches(false, 0xFF00));
        QVERIFY(!coilEchoMatches(false, 0x0001));

        // ② 寄存器：回显是写入后的值，不等就是不等（夹紧也必须报出来）
        QVERIFY(registerEchoMatches(500, 500));
        QVERIFY(registerEchoMatches(0, 0));
        QVERIFY(!registerEchoMatches(500, 200));      // 夹紧
        QVERIFY(!registerEchoMatches(0, 1));
        QVERIFY(!registerEchoMatches(65535, 0));

        // ③ 期望线上回显：线圈按 0xFF00/0x0000 归一，寄存器原样
        QCOMPARE(expectedEcho(true, 1), quint16(0xFF00));
        QCOMPARE(expectedEcho(true, 0), quint16(0x0000));
        QCOMPARE(expectedEcho(true, 255), quint16(0xFF00));   // 非 1 也归一成 ON
        QCOMPARE(expectedEcho(false, 0x0038), quint16(0x0038));
        QCOMPARE(expectedEcho(false, 0), quint16(0));

        // ④ 组合回归：模拟本报告点名的四种情况
        //   coil13 请求投入、主板回 OFF → 不一致（不得更新掩码、不得报已投入）
        QVERIFY(!coilEchoMatches(true, 0x0000));
        //   coil11 自检请求 ON、主板回 OFF → 同上
        QVERIFY(!coilEchoMatches(true, 0x0000));
        //   0x0038 背光请求 5、主板回 0 → 不一致
        QVERIFY(!registerEchoMatches(5, 0));
        //   0x0036 语音请求 1<<2、主板回 0 → 不一致
        QVERIFY(!registerEchoMatches(quint16(1 << 2), 0));
        //   正常路径不得回归
        QVERIFY(coilEchoMatches(true, 0xFF00));
        QVERIFY(registerEchoMatches(quint16(1 << 2), quint16(1 << 2)));
    }

    // ---------------- 第二轮审计 K30 配额删除失败不得假减容量 ----------------
    // 原实现 QFile::remove 失败只 qWarning，紧接着照样 removeAt + 扣容量 +
    // ++removed：盘上文件还在、账上已经消失。界面"已用 x MB"凭空变小，
    // 下一轮配额又按同一列表判超、再删同一个文件 —— 永远清不完。
    void mediaQuotaDeleteFailure()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 先造两个真文件（本轮不依赖"只读文件系统"，用 skipPaths 模拟删不掉
        // 的另一条路径，再用"路径不存在"模拟 sim —— 两者都不该改账）
        const QString p1 = dir.filePath(QStringLiteral("a.mp4"));
        const QString p2 = dir.filePath(QStringLiteral("b.mp4"));
        {
            QFile f1(p1); QVERIFY(f1.open(QIODevice::WriteOnly));
            f1.write(QByteArray(600 * 1024, 'x'));   // 600 KB
            QFile f2(p2); QVERIFY(f2.open(QIODevice::WriteOnly));
            f2.write(QByteArray(600 * 1024, 'x'));
        }
        QVERIFY(QFile::exists(p1));
        QVERIFY(QFile::exists(p2));

        auto entry = [](const QString& path, const QString& size) {
            return QVariantMap{{"name", QFileInfo(path).fileName()},
                               {"size", size}, {"type", QStringLiteral("录像")},
                               {"path", path}, {"sim", false}};
        };

        // ① maxCount=1 → 计划删 1 条。把**计划里那一条**列入 skipPaths 模拟"删不掉"
        //    （不能假定哪条最旧：排序键是 lastModified + 文件名，同秒时按名字）
        {
            QVariantList files{entry(p1, QStringLiteral("0.6 MB")),
                               entry(p2, QStringLiteral("0.6 MB"))};
            const QVector<int> plan = media_files::quotaPlan(
                files, QStringLiteral("录像"), 1, 1000);
            QVERIFY(!plan.isEmpty());
            const QString victim =
                files.at(plan.first()).toMap().value(QStringLiteral("path")).toString();
            QVERIFY(!victim.isEmpty());
            const media_files::TrimReport rep = media_files::applyQuota(
                files, QStringLiteral("录像"), 1, 1000, QStringList{victim});
            // 条目必须保留 —— 这是本条修复的核心
            QCOMPARE(files.size(), 2);
            QCOMPARE(rep.removed, 0);
            QVERIFY(QFile::exists(victim));               // 盘上那条还在
            QCOMPARE(media_files::totalMBofType(files, QStringLiteral("录像")), 1);

            // ② 正常情形（不跳过）：真删 + 摘条目 + 扣容量
            const QStringList namesBefore = {p1, p2};
            const media_files::TrimReport rep2 = media_files::applyQuota(
                files, QStringLiteral("录像"), 1, 1000, QStringList{});
            QCOMPARE(files.size(), 1);
            QCOMPARE(rep2.removed, 1);
            QVERIFY(rep2.failed == 0);
            QVERIFY(!QFile::exists(victim));               // 盘上真的没了
            QCOMPARE(media_files::totalMBofType(files, QStringLiteral("录像")), 1);
            // 另一个文件（没被计划选中的）必须还在
            const QString survivor =
                files.first().toMap().value(QStringLiteral("path")).toString();
            QVERIFY(namesBefore.contains(survivor));
            QVERIFY(survivor != victim);
            QVERIFY(QFile::exists(survivor));
        }

        // ③ "盘上已不存在"的条目：没有实体可删，摘掉不算失败（不假报故障）
        {
            QVariantList files{entry(dir.filePath(QStringLiteral("gone.mp4")),
                                    QStringLiteral("0.6 MB")),
                               entry(p2, QStringLiteral("0.6 MB"))};
            const media_files::TrimReport rep = media_files::applyQuota(
                files, QStringLiteral("录像"), 1, 1000, QStringList{});
            QCOMPARE(files.size(), 1);
            QCOMPARE(rep.removed, 1);
            QCOMPARE(rep.failed, 0);
        }

        // ④ sim 条目（path 为空）：本来就没占盘，摘掉不算删除也不报失败
        {
            QVariantList files{QVariantMap{{"name", QStringLiteral("demo.mp4")},
                                           {"size", QStringLiteral("0.6 MB")},
                                           {"type", QStringLiteral("录像")},
                                           {"path", QString()}, {"sim", true}},
                               entry(p2, QStringLiteral("0.6 MB"))};
            const media_files::TrimReport rep = media_files::applyQuota(
                files, QStringLiteral("录像"), 1, 1000, QStringList{});
            QCOMPARE(files.size(), 1);
            QCOMPARE(rep.removed, 1);
            QCOMPARE(rep.failed, 0);
        }

        // ⑤ 只删掉全部条目里"该类型"的部分，其它类型原样保留
        {
            QVariantList files{entry(dir.filePath(QStringLiteral("r1.mp4")),
                                     QStringLiteral("0.6 MB")),
                               QVariantMap{{"name", QStringLiteral("s1.jpg")},
                                           {"size", QStringLiteral("0.1 MB")},
                                           {"type", QStringLiteral("图片")},
                                           {"path", QString()}, {"sim", true}}};
            const media_files::TrimReport rep = media_files::applyQuota(
                files, QStringLiteral("录像"), 0, 1000, QStringList{});
            QCOMPARE(rep.removed, 1);
            QCOMPARE(files.size(), 1);
            QCOMPARE(files.first().toMap().value("type").toString(),
                     QStringLiteral("图片"));
        }

        // ⑥ 真正的删除失败（只读目录）：必须报 failed 且条目保留、容量不扣。
        //    Skip this on platforms/filesystems where chmod has no effect
        //    (e.g. running as root, or Windows host) —— 判据是"删不掉"而不是"只读"。
        {
            const QString roDir = dir.filePath(QStringLiteral("ro"));
            QVERIFY(QDir().mkpath(roDir));
            const QString roFile = roDir + QStringLiteral("/locked.mp4");
            {
                QFile f(roFile);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write(QByteArray(600 * 1024, 'y'));
            }
            QVERIFY(QFile::exists(roFile));
            // 目录去掉写权限 → 目录内 unlink 失败（文件本身的权限不影响 unlink）
            const QFile::Permissions origPerm = QFile::permissions(roDir);
            QVERIFY(QFile::setPermissions(roDir, QFile::ReadOwner | QFile::ExeOwner
                                                | QFile::ReadGroup | QFile::ExeGroup
                                                | QFile::ReadOther | QFile::ExeOther));
            {
                QVariantList files{entry(roFile, QStringLiteral("0.6 MB"))};
                const media_files::TrimReport rep = media_files::applyQuota(
                    files, QStringLiteral("录像"), 0, 1000, QStringList{});
                const bool reallyUnremovable = QFile::exists(roFile);
                if (reallyUnremovable) {
                    // 删不掉 → 条目保留、removed=0、failed=1、容量不变
                    QCOMPARE(files.size(), 1);
                    QCOMPARE(rep.removed, 0);
                    QCOMPARE(rep.failed, 1);
                    QCOMPARE(rep.failedNames.size(), 1);
                    QCOMPARE(media_files::totalMBofType(files, QStringLiteral("录像")), 1);
                } else {
                    // 环境允许删（root / Windows）→ 走正常路径，同样要自洽
                    QCOMPARE(files.size(), 0);
                    QCOMPARE(rep.removed, 1);
                    QCOMPARE(rep.failed, 0);
                }
            }
            QFile::setPermissions(roDir, origPerm);      // 还原，便于临时目录清理
        }
    }

    // ---------------- 第二轮审计 K31 U 盘导出持久化 ----------------
    // 原实现 flush/fsync/fsync(目录) 的返回值全丢，最后只比大小 ——
    // 而大小一致完全可能是 page cache 里的数字。这里钉住"每一步失败都必须
    // 让整次导出算失败"，以及每步的中文原因不含糊。
    void usbPersistStepSemantics()
    {
        using media_logic::PersistStep;
        using media_logic::persistStepFatal;
        using media_logic::persistStepReason;

        // ① 六步全部必须让导出失败（没有"可以忽略的一步"）
        for (PersistStep s : {PersistStep::Flush, PersistStep::FileSync,
                              PersistStep::Close, PersistStep::DirSync,
                              PersistStep::DirOpen, PersistStep::SizeMatch}) {
            QVERIFY2(persistStepFatal(s),
                     qPrintable(QString("step %1 必须算失败").arg(int(s))));
            const QString why = persistStepReason(s);
            QVERIFY(!why.isEmpty());
            // 原因必须是中文可行动文案，不能是空串或英文枚举名
            QVERIFY2(!why.contains(QStringLiteral("PersistStep")),
                     qPrintable(why));
            QVERIFY2(why.contains(QStringLiteral("U 盘")),
                     qPrintable(QString("原因要指向 U 盘：") + why));
        }

        // ② 各步原因互不相同 —— 否则现场分不清是"没写完"还是"文件名没落盘"
        QStringList all;
        for (PersistStep s : {PersistStep::Flush, PersistStep::FileSync,
                              PersistStep::Close, PersistStep::DirSync,
                              PersistStep::DirOpen, PersistStep::SizeMatch})
            all << persistStepReason(s);
        for (int i = 0; i < all.size(); ++i)
            for (int j = i + 1; j < all.size(); ++j)
                QVERIFY2(all[i] != all[j],
                         qPrintable(QString("步骤原因重复：") + all[i]));

        // ③ 目录相关两步必须点明"文件名/目录项"这个真实后果 ——
        //    这是 vfat 上最难查的现象（文件在、名字没了）
        QVERIFY(persistStepReason(PersistStep::DirSync)
                    .contains(QStringLiteral("目录项")));
        QVERIFY(persistStepReason(PersistStep::DirSync)
                    .contains(QStringLiteral("文件名")));
        QVERIFY(persistStepReason(PersistStep::DirOpen)
                    .contains(QStringLiteral("目录")));
        // ④ 数据类失败要能区分"缓冲没下去"与"内核没交给盘"
        QVERIFY(persistStepReason(PersistStep::Flush).contains(QStringLiteral("缓冲")));
        QVERIFY(persistStepReason(PersistStep::FileSync).contains(QStringLiteral("fsync")));
    }

    // ---------------- 第二轮审计 K11 弧光量纲统一 ----------------
    // 点表：0x0123 raw 0~1024，解析后 ÷100 = mW/cm²（0~10.24）；
    //       0x0017 告警值 raw 口径，默认 500 = 5.00 mW/cm²。
    // 原实现把两个口径混用：强度是物理值 1.20，阈值却是 raw 500 ——
    // 趋势线贴地、页面标 0~1024 显示 toFixed(0) 的 1、参数页写 500 mW/cm²。
    void arclightUnits()
    {
        using namespace arclight;
        // ① raw → 物理量：点表比例 ÷100
        QVERIFY(qAbs(rawToMw(0)     - 0.00) < 1e-9);
        QVERIFY(qAbs(rawToMw(120)   - 1.20) < 1e-9);
        QVERIFY(qAbs(rawToMw(500)   - 5.00) < 1e-9);
        QVERIFY(qAbs(rawToMw(1024)  - 10.24) < 1e-9);
        // 量程常量自洽
        QVERIFY(qAbs(rawToMw(kRawMax) - kMwMax) < 1e-9);

        // ② 物理量 → raw（写回主板），四舍五入 + 钳位
        QCOMPARE(mwToRaw(0.0),   0);
        QCOMPARE(mwToRaw(1.20),  120);
        QCOMPARE(mwToRaw(5.00),  500);
        QCOMPARE(mwToRaw(10.24), 1024);
        QCOMPARE(mwToRaw(10.23), 1023);
        QCOMPARE(mwToRaw(-1.0),  0);        // 负值钳到 0
        QCOMPARE(mwToRaw(99.0),  kRawMax);  // 超上限钳到 1024
        QCOMPARE(mwToRaw(5.004), 500);      // 舍入
        QCOMPARE(mwToRaw(5.006), 501);

        // ③ 往返：raw → mw → raw 必须回到原值（在线性区间内）
        for (int raw : {0, 1, 120, 500, 777, 1023, 1024})
            QCOMPARE(mwToRaw(rawToMw(raw)), raw);

        // ④ 阈值合法性：点表 0~1024 之外不可信
        QVERIFY(rawInRange(0));
        QVERIFY(rawInRange(500));
        QVERIFY(rawInRange(1024));
        QVERIFY(!rawInRange(-1));
        QVERIFY(!rawInRange(1025));

        // ⑤ 本条缺陷的直接复现：raw120 的正确物理值是 1.20，
        //    而默认阈值 raw500 对应 5.00 —— 两者之比 0.24，不会被压成 0.0024，
        //    也不会让阈值看起来是"500 mW/cm²"这种不可能的量级。
        const double intensityMw = rawToMw(120);
        const double thresholdMw = rawToMw(500);
        QVERIFY(qAbs(intensityMw - 1.20) < 1e-9);
        QVERIFY(qAbs(thresholdMw - 5.00) < 1e-9);
        const double ratio = intensityMw / thresholdMw;
        QVERIFY(qAbs(ratio - 0.24) < 1e-9);
        // 旧口径（物理值比 raw 阈值）会得到 0.0024，肉眼就是贴地
        QVERIFY(qAbs((intensityMw / 500.0) - 0.0024) < 1e-9);
        QVERIFY(ratio > 0.2);            // 新口径下比例能占据曲线可读区间

        // ⑥ 参数页换算：显示 5.00 mW/cm² ↔ 存 500 raw（Input.srcScale=0.01）
        QVERIFY(qAbs(rawToMw(500) - 5.00) < 1e-9);
        QCOMPARE(mwToRaw(rawToMw(500)), 500);
        // 越界输入（10.24 以上）由 mwToRaw 钳住，不会写出 1024 之外的点表值
        QVERIFY(mwToRaw(10.24) <= kRawMax);
        QVERIFY(mwToRaw(20.0) == kRawMax);
    }

    // ---------------- 第二轮审计 K05 控制门禁 fail-closed ----------------
    // 原实现 controlEnabled 初值 true、markUnknown 不清它；QML 各写入口只查
    // 这一个布尔 → 断链/配置区未读/0x0037 未读时按钮仍可点、仍能下发。
    void controlReadyGate()
    {
        using write_state::controlReady;
        // 四个条件全真才放行
        QVERIFY(controlReady(true, true, true, true));
        // 任一条件不成立 → 全部拦下（fail-closed）
        QVERIFY(!controlReady(false, true,  true,  true));   // 断链
        QVERIFY(!controlReady(true,  false, true,  true));   // 数据超龄
        QVERIFY(!controlReady(true,  true,  false, true));   // 0x0037 没读到
        QVERIFY(!controlReady(true,  true,  true,  false));  // 0x0037=0 主站禁止
        QVERIFY(!controlReady(false, false, false, false));
        // 关键反例：0x0037 **未读** 与 读到 0 都是 false，
        // 但"未读"绝不能被当成"允许"（K05 原文的正是这条）
        QVERIFY(!controlReady(true, true, false, true));
        QVERIFY(!controlReady(true, true, false, false));

        // 只有"读到且为 1"才为真
        QVERIFY(controlReady(true, true, true, true));
        QVERIFY(!controlReady(true, true, true, false));
    }

    // ---------------- 第二轮审计 K13 未知态 ----------------
    // 未知不是 false：断链/从未收到/超龄都必须判"未知"，不能塌成确定值。
    void stateKnownGate()
    {
        using write_state::stateKnown;
        const qint64 fresh = 400;        // kCommFreshMs 同量级

        QVERIFY(stateKnown(true, 0,      fresh));   // 刚收到
        QVERIFY(stateKnown(true, fresh,  fresh));   // 边界：等于窗口仍算新鲜
        QVERIFY(!stateKnown(true, fresh + 1, fresh)); // 超龄 → 未知
        QVERIFY(!stateKnown(true, -1,    fresh));   // 从未收到 → 未知
        QVERIFY(!stateKnown(false, 0,    fresh));   // 断链 → 未知
        QVERIFY(!stateKnown(false, -1,   fresh));
        // 断链即便"时间戳很新"也不能算已知（comm 是硬条件）
        QVERIFY(!stateKnown(false, 1,    fresh));
    }

    // ---------------- 第二轮审计 K23 模型退避重试 ----------------
    // 原实现 m_available 只在构造时算一次，runFrame 里 `if (!m_available) return;`
    // 早退 → 模型首次加载失败就把整条推理链永久关掉，底层退避重试永远不可达。
    // 这里锁住退避曲线与两个模型独立的两条不变量。
    void aiModelRetryBackoff()
    {
        using namespace ai_retry;
        // ① 退避曲线：30s → 60s → 120s → 240s → 封顶 300s
        QCOMPARE(delayMs(0),  qint64(30000));
        QCOMPARE(delayMs(1),  qint64(30000));
        QCOMPARE(delayMs(2),  qint64(60000));
        QCOMPARE(delayMs(3),  qint64(120000));
        QCOMPARE(delayMs(4),  qint64(240000));
        QCOMPARE(delayMs(5),  qint64(300000));   // 480s 被封顶
        QCOMPARE(delayMs(6),  qint64(300000));
        QCOMPARE(delayMs(50), qint64(300000));
        // 单调不减，且永不超过封顶（否则等于"永久放弃"）
        for (int n = 0; n < 40; ++n) {
            QVERIFY(delayMs(n) <= kMaxMs);
            QVERIFY(delayMs(n) >= kBaseMs);
            if (n > 0) QVERIFY(delayMs(n) >= delayMs(n - 1));
        }

        // ② 退避窗口判据
        QVERIFY(!inBackoff(1000, 0));           // 没排重试 → 立即允许
        QVERIFY(!inBackoff(1000, -5));
        QVERIFY(inBackoff(1000, 2000));         // 还在窗口内
        QVERIFY(!inBackoff(2000, 2000));        // 到点即允许（不是严格小于等于）
        QVERIFY(!inBackoff(3000, 2000));

        // ③ 失败累计：次数递增 + 下一次可试时刻按曲线推后
        int fails = 0;
        const qint64 t0 = 100000;
        qint64 next = nextTryAfterFailure(t0, &fails);
        QCOMPARE(fails, 1);
        QCOMPARE(next, t0 + 30000);
        next = nextTryAfterFailure(t0, &fails);
        QCOMPARE(fails, 2);
        // nextTryAfterFailure 先 ++ 再算：failCount=2 → delayMs(2)=60s
        QCOMPARE(next, t0 + delayMs(2));
        QCOMPARE(next, t0 + 60000);

        // ④ 成功清零：返回"是否从不可用变可用"（用于发 stateChanged）
        fails = 7; next = 999;
        QVERIFY(clearOnSuccess(/*wasAvailable=*/false, &fails, &next) == true);
        QCOMPARE(fails, 0);
        QCOMPARE(next, qint64(0));
        // 本来就可用 → 不说"变成可用"（避免重复发信号）
        fails = 0; next = 0;
        QVERIFY(clearOnSuccess(/*wasAvailable=*/true, &fails, &next) == false);
        // 空指针容错
        QVERIFY(clearOnSuccess(false, nullptr, nullptr) == true);

        // ⑤ 两个模型独立：人脸的失败计数不该影响安全帽的退避时刻。
        //    这里用两组独立变量模拟管理器里的两套字段。
        int faceFails = 0, helmetFails = 0;
        qint64 faceNext = 0, helmetNext = 0;
        const qint64 now = 500000;
        faceNext   = nextTryAfterFailure(now, &faceFails);
        faceNext   = nextTryAfterFailure(now, &faceFails);
        // 安全帽没失败过：它的 nextTryAt 仍是 0 → 立刻可试
        QCOMPARE(helmetNext, qint64(0));
        QVERIFY(!inBackoff(now, helmetNext));
        // 人脸已排退避 → 该窗口内不再试
        QVERIFY(inBackoff(now, faceNext));
        QCOMPARE(faceFails, 2);
        QCOMPARE(helmetFails, 0);
    }

    // ---------------- 第二轮审计 K37 事务提交假成功 ----------------
    // 原实现多处裸 `db.commit();`，返回 false（EIO / 磁盘满 / 写保护 /
    // SQLITE_BUSY）时调用方毫无察觉，随后照样 clear 内存缓冲 ——
    // 已"确认落库"的样本其实没落库，而且不会重写。
    void txnFinishGuard()
    {
        using namespace txn_finish;
        // ① exec 阶段就已经失败：无论事务成不成功都不能算提交成功
        QVERIFY(!mayClearAfterCommit(false, true,  true));
        QVERIFY(!mayClearAfterCommit(false, false, true));
        QVERIFY(!mayClearAfterCommit(false, true,  false));

        // ② exec 全成功 + commit 成功 → 可以清（这是唯一允许清的组合）
        QVERIFY(mayClearAfterCommit(true, true, true));

        // ③ exec 全成功 + commit 失败 → **不能清**（本条缺陷的核心）
        QVERIFY(!mayClearAfterCommit(true, false, true));

        // ④ 没有事务（useTx=false）：commit 这一步不存在，视为成功 ——
        //    但调用方必须已按"逐条 autocommit"处理掉已写部分。
        QVERIFY(mayClearAfterCommit(true, false, false));
        QVERIFY(commitOk(false, false));
        QVERIFY(commitOk(true,  false) == false);
        QVERIFY(commitOk(true,  true));

        // ⑤ execPhaseOk 的语义：不看 useTx，只看逐条结果
        QVERIFY(execPhaseOk(true,  true));
        QVERIFY(execPhaseOk(false, true));
        QVERIFY(!execPhaseOk(true,  false));
        QVERIFY(!execPhaseOk(false, false));

        // ⑥ 失败原因必须是非空、可行动中文文案
        const QString why = QString::fromUtf8(commitFailReason());
        QVERIFY(!why.isEmpty());
        QVERIFY(why.contains(QStringLiteral("保留")));   // 明确"数据还在，会重试"
        QVERIFY(why.contains(QStringLiteral("提交")));
    }

    // ---------------- 第二轮审计 K33 链路致命故障与重连 ----------------
    // 原实现收到 linkFailed 只发信号、不 close 传输层；RTU 的 open() 是
    // `if (m_fd >= 0) return true`、TCP 在 MBAP 非法时 socket 仍 Connected →
    // isOpen() 恒真 → 重连判据 `!isOpen() && !isConnecting()` 永假 →
    // 链路永久空转（现场表现：断了就再也回不来，只能重启进程）。
    void linkFailureAndReconnect()
    {
        using write_state::classifyLinkFailure;
        using write_state::linkFailureIsFatal;
        using write_state::shouldReconnect;
        using write_state::LinkFailureKind;

        // ① 帧结构类 → 必须重连
        QCOMPARE(int(classifyLinkFailure(QStringLiteral("MBAP 长度非法"))),
                 int(LinkFailureKind::FrameStructure));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(QStringLiteral("MBAP 长度非法"))));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(QStringLiteral("帧结构损坏"))));

        // ② 设备 IO 类 → 必须重连（拔线/写失败都是瞬态的）
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("串口写失败：Input/output error"))));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("串口发送缓冲持续不可写，判链路异常"))));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("打开 /dev/ttyS1 失败：No such file or directory"))));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("TCP 连接超时（1.2.3.4:502，3000 ms 内未完成三次握手）"))));
        QVERIFY(linkFailureIsFatal(classifyLinkFailure(QStringLiteral("链路断开"))));

        // ③ 配置类 → **不**重连（重开必然同样失败，只会刷日志）
        QVERIFY(!linkFailureIsFatal(classifyLinkFailure(QStringLiteral("未配置从站地址"))));
        QVERIFY(!linkFailureIsFatal(classifyLinkFailure(QStringLiteral("未配置串口设备"))));
        QVERIFY(!linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("不支持的波特率 12345"))));
        QVERIFY(!linkFailureIsFatal(classifyLinkFailure(
            QStringLiteral("RTU 通道仅支持 Linux"))));

        // ④ 未知原因保守不关（宁可少关也别连锁 abort 掉正在进行的连接）
        QVERIFY(!linkFailureIsFatal(classifyLinkFailure(QString())));

        // ⑤ 重连判据：这是"永久空转"的正面反例
        //    isOpen=true（fd 还在）但 linkDead=true → 必须允许重连
        QVERIFY(shouldReconnect(true, /*isOpen*/true,  /*isConnecting*/false,
                                /*linkDead*/true, -1, 0));
        //    健康链路（isOpen 且没死）→ 不重连（正常态）
        QVERIFY(!shouldReconnect(true, true,  false, false, -1, 0));
        //    已断开 → 重连
        QVERIFY(shouldReconnect(true, false, false, false, -1, 0));
        //    握手中 → 不重复 open（会 abort 正在进行的连接）
        QVERIFY(!shouldReconnect(true, false, true,  true,  -1, 0));
        //    linkDead 但正在握手 → 仍不重复
        QVERIFY(!shouldReconnect(true, true,  true,  true,  -1, 0));
        //    未启用 → 一律不重连
        QVERIFY(!shouldReconnect(false, false, false, true, -1, 0));
        //    退避窗口内不重连，出窗口才重连
        QVERIFY(!shouldReconnect(true, false, false, false, 500,  2000));
        QVERIFY(shouldReconnect(true, false, false, false, 2000, 2000));
        QVERIFY(shouldReconnect(true, false, false, false, 2500, 2000));

        // ★ 2026-12-15 接线回归：判据写对了没接到生产链 = 死代码。
        //   connectLinkSignals() 装着 commLost/记录区启动/指数退避，但历史上
        //   从未被调用。这里做源码级断言，确保 start() 真的接了它。
        const QString mgrPath = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                                + QStringLiteral("/../src/backend/modbus_manager.cpp");
        QFile mgr(mgrPath);
        QVERIFY2(mgr.open(QIODevice::ReadOnly), "无法读取 modbus_manager.cpp");
        const QByteArray src = mgr.readAll();
        const int startFn = src.indexOf("void ModbusManager::start()");
        QVERIFY(startFn >= 0);
        const int nextFn = src.indexOf("\nvoid ModbusManager::", startFn + 10);
        const QByteArray startBody = src.mid(startFn, nextFn > startFn ? nextFn - startFn : -1);
        QVERIFY2(startBody.contains("connectLinkSignals()"),
                 "ModbusManager::start() 未调用 connectLinkSignals（断链状态机回归）");
    }

    // ---------------- 第二轮审计 K22 预热引用（句柄而非帧率） ----------------
    // 原实现按帧率数值当身份：startWarm(src,8) 之后 stopWarm()（默认 15）
    // → indexOf(15) 找不到 8 → 那份引用永久残留。弹层反复开关会无限累积，
    // 安全帽的 2 fps 永远降不下来，设备/CPU 一直被占。
    void warmRefHandles()
    {
        using namespace warm_refs;
        QVector<Ref> refs;
        quint64 next = 1;

        // ① 句柄唯一、永不为 0
        const quint64 h2 = acquire(refs, &next, 2);    // 安全帽常驻 2 fps
        const quint64 h8 = acquire(refs, &next, 8);    // 人脸弹层 8 fps
        QCOMPARE(refs.size(), 2);
        QVERIFY(h2 != 0);
        QVERIFY(h8 != 0);
        QVERIFY(h2 != h8);
        // 需要帧率取最大值
        QCOMPARE(needFps(refs), 8);

        // ② 本条缺陷的直接反例：按 8 获取、按 15 释放（旧调用方行为）
        //    —— 按句柄释放必须成功，且只删那一条
        QVERIFY(release(refs, h8));
        QCOMPARE(refs.size(), 1);
        QCOMPARE(needFps(refs), 2);           // 降回安全帽的 2 fps
        QCOMPARE(refs.first().handle, h2);
        // 重复释放同句柄 = 幂等（不误删别人的引用）
        QVERIFY(!release(refs, h8));
        QCOMPARE(refs.size(), 1);

        // ③ 另一个方向：按 15 获取、按 8 释放（错误帧率不影响句柄语义）
        const quint64 h15 = acquire(refs, &next, 15);
        QVERIFY(release(refs, h15));
        QCOMPARE(refs.size(), 1);

        // ④ handle==0 的释放是明确无操作（不猜）
        QVERIFY(!release(refs, 0));
        QCOMPARE(refs.size(), 1);

        // ⑤ 同一帧率可以有**多条独立引用**（两个持有者用同一档很正常）
        QVector<Ref> same;
        quint64 n2 = 1;
        const quint64 a = acquire(same, &n2, 8);
        const quint64 b = acquire(same, &n2, 8);
        QCOMPARE(same.size(), 2);
        QVERIFY(a != b);
        QCOMPARE(needFps(same), 8);
        QVERIFY(release(same, a));
        QCOMPARE(same.size(), 1);              // 只删一条，另一条还在
        QVERIFY(release(same, b));
        QVERIFY(same.isEmpty());
        QCOMPARE(needFps(same), 0);            // 空 = 该停管道

        // ⑥ 兼容接口 releaseByFps：找得到才删，找不到返回 false 且不动任何东西
        QVector<Ref> byFps;
        quint64 n3 = 1;
        acquire(byFps, &n3, 2);
        acquire(byFps, &n3, 8);
        QVERIFY(releaseByFps(byFps, 8));       // 找得到
        QCOMPARE(byFps.size(), 1);
        QVERIFY(!releaseByFps(byFps, 15));     // 找不到 → false 且不删
        QCOMPARE(byFps.size(), 1);

        // ⑦ 反复 acquire/release 100 次后必须回到空（本条的核心：不累积）
        QVector<Ref> loop;
        quint64 n4 = 1;
        for (int i = 0; i < 100; ++i) {
            const quint64 hh = acquire(loop, &n4, 8);
            QVERIFY(hh != 0);
            QVERIFY(release(loop, hh));
        }
        QVERIFY2(loop.isEmpty(), "100 次开关后引用必须归零，否则设备停不掉");

        // ⑧ 安全帽 2 fps 与弹层交替：安全帽那份始终不被动到
        QVector<Ref> mix;
        quint64 n5 = 1;
        const quint64 stay = acquire(mix, &n5, 2);      // 安全帽常驻，全程持有
        for (int i = 0; i < 50; ++i) {
            const quint64 t = acquire(mix, &n5, 8);
            QVERIFY(release(mix, t));
            QCOMPARE(mix.size(), 1);
            QCOMPARE(mix.first().handle, stay);
            QCOMPARE(needFps(mix), 2);
        }
        QVERIFY(release(mix, stay));
        QVERIFY(mix.isEmpty());
    }

    // ---------------- 第二轮审计 K21 来源规范化 ----------------
    // 旧码的预热/健康把空串改 ipc1，取帧却仍用空串；这里先把三个消费者
    // 共用的 canonical key 固定下来。显式 RTSP 的大小写/凭证必须逐字保留。
    void aiSourceCanonical()
    {
        using namespace aiframe;
        QCOMPARE(canonicalAiSource(QString()), QStringLiteral("ipc1"));
        QCOMPARE(canonicalAiSource(QStringLiteral(" \t")), QStringLiteral("ipc1"));
        QCOMPARE(canonicalAiSource(QStringLiteral(" ipc1 ")), QStringLiteral("ipc1"));
        QCOMPARE(canonicalAiSource(QStringLiteral("IPC")), QStringLiteral("ipc1"));
        QCOMPARE(canonicalAiSource(QStringLiteral("IpC2")), QStringLiteral("ipc2"));
        const QString url = QStringLiteral("rtsp://User:PaSS@host/AaX?Token=Z9");
        QCOMPARE(canonicalAiSource(url), url);
        QCOMPARE(canonicalAiSource(QStringLiteral("  ") + url + QLatin1Char(' ')), url);
        const QString device = QStringLiteral("/dev/video0");
        QCOMPARE(canonicalAiSource(device), device);
        const QString image = QStringLiteral("/tmp/Face.JPG");
        QCOMPARE(canonicalAiSource(image), image);
        QVERIFY(isVideoDeviceSource(device));
        QVERIFY(!isVideoDeviceSource(url));
        QVERIFY(isRtspSource(url));
        QVERIFY(!isRtspSource(device));
    }

    // ---------------- 第二轮审计 K25 RKNN 输出边界 ----------------
    // 旧码只检查指针非空，按 80²/40²/20² 直接索引 cls/bbox/kps。
    // 下列短 buffer、错 grid、缺 kps 在旧实现会越界或静默进 SFace。
    // query 失败属于生产调用点检查：旧码忽略 rknn_query 返回值；纯层用
    // validLayout 三元组显式要求 queryOk，不能只凭名字/指针放行。
    void aiTensorOutputBounds()
    {
        using namespace ai_tensor;
        Dims cls80; cls80.count = 4;
        cls80.value[0] = 1; cls80.value[1] = 80; cls80.value[2] = 80; cls80.value[3] = 1;
        QVERIFY(yunetFieldDims(cls80, 80, 1));
        Dims cls10 = cls80; cls10.value[3] = 10;
        QVERIFY(yunetFieldDims(cls10, 80, 10));
        QVERIFY(!yunetFieldDims(cls80, 80, 10)); // fields=1 不能冒充 10
        QVERIFY(!yunetFieldDims(cls80, 40, 1));
        Dims noBatch = cls80; noBatch.count = 3;
        noBatch.value[0] = 80; noBatch.value[1] = 80; noBatch.value[2] = 1;
        QVERIFY(yunetFieldDims(noBatch, 80, 1));
        Dims wrongCount = cls80; wrongCount.count = 2;
        QVERIFY(!yunetFieldDims(wrongCount, 80, 1));
        Dims wrongBatch = cls80; wrongBatch.value[0] = 2;
        QVERIFY(!yunetFieldDims(wrongBatch, 80, 1));
        QVERIFY(validLayout(true, true, true));
        QVERIFY(!validLayout(false, true, true)); // rknn_query 失败不得按未初始化 attr 解码
        QVERIFY(!validLayout(true, false, true)); // 错 grid
        QVERIFY(!validLayout(true, true, false)); // 短 buffer

        const std::size_t n80 = gridCount(80), n40 = gridCount(40), n20 = gridCount(20);
        QCOMPARE(n80, std::size_t(6400));
        QCOMPARE(n40, std::size_t(1600));
        QCOMPARE(n20, std::size_t(400));
        QVERIFY(yunetBytes(n80 * sizeof(float), n80));
        QVERIFY(!yunetBytes(n80 * sizeof(float) - 1, n80));
        QVERIFY(!yunetBytes(0, n80));                    // buf 缺失
        QVERIFY(!yunetBytes(n80 * sizeof(float), 0));   // 必需输出缺失
        QVERIFY(yunetBytes(n80 * 4 * sizeof(float), n80 * 4));
        QVERIFY(!yunetBytes(n80 * 10 * sizeof(float) - 1, n80 * 10)); // kps 短 buffer
        QCOMPARE(gridCount(0), std::size_t(0));
        QCOMPARE(gridCount(-1), std::size_t(0));
        QVERIFY(!yunetBytes(1024, 1, 0));

        Dims yolo; yolo.count = 3; yolo.value[0] = 1; yolo.value[1] = 3549; yolo.value[2] = 7;
        QVERIFY(yoloxDims(yolo));
        QVERIFY(!yoloxDims(cls80));
        QVERIFY(yoloxBytes(3549 * 7 * sizeof(float)));
        QVERIFY(!yoloxBytes(3549 * 7 * sizeof(float) - 1));
        QVERIFY(yoloxBytes(3549 * 7 * sizeof(float) + 16)); // 允许合法 stride/padding
        QVERIFY(!yoloxBytes(3549 * 6 * sizeof(float) + 1024)); // 多字节也不能补缺字段
        QVERIFY(!yoloxBytes(3549 * 7 * sizeof(float), 0));

        Dims sface; sface.count = 2; sface.value[0] = 1; sface.value[1] = 128;
        QVERIFY(sfaceDims(sface));
        Dims badSface = sface; badSface.value[1] = 127;
        QVERIFY(!sfaceDims(badSface));
        QVERIFY(sfaceBytes(128 * sizeof(float)));
        QVERIFY(!sfaceBytes(127 * sizeof(float)));
        QVERIFY(!sfaceBytes(129 * sizeof(float)));

        std::size_t overflow = 0;
        QVERIFY(!checkedMul(std::numeric_limits<std::size_t>::max(), 2, overflow));
        QVERIFY(checkedMul(3549, 7, overflow));
        QCOMPARE(overflow, std::size_t(24843));
    }

    // ---------------- 第二轮审计 K35 审计库压实判据 ----------------
    // 原实现后台线程每 6 小时**无条件** VACUUM：VACUUM 全库重写，
    // eMMC 写放大量级 = "库多大就写多少"。审计库长期几百 KB~几 MB、
    // 一天几十条记录，绝大多数轮次一行都没删却照样全库重写。
    void auditVacuumPolicy()
    {
        using namespace audit_maint;

        // ① 没删东西、没超闸 → 不压实（这是本条最核心的反例：
        //    旧实现无条件 VACUUM，即 shouldVacuum(0, ...) 恒真）
        QVERIFY(!shouldVacuum(0, 200 * 1024, 4 * 1024 * 1024));
        QVERIFY(!shouldVacuum(1, 500 * 1024, 4 * 1024 * 1024));
        QVERIFY(!shouldVacuum(kMinRowsToVacuum - 1, 1024 * 1024, 4 * 1024 * 1024));

        // ② 删得够多 → 压实（文件里确实有一大块空闲页）
        QVERIFY(shouldVacuum(kMinRowsToVacuum, 1024 * 1024, 4 * 1024 * 1024));
        QVERIFY(shouldVacuum(kMinRowsToVacuum * 10, 1024 * 1024, 4 * 1024 * 1024));

        // ③ 体积**确实**超过上限 → 必须压实（不压实体积闸永远收敛不了）
        QVERIFY(shouldVacuum(0, 5 * 1024 * 1024, 4 * 1024 * 1024));
        //    恰好等于上限不算超（边界不能把"刚好"判成超闸）
        QVERIFY(!shouldVacuum(0, 4 * 1024 * 1024, 4 * 1024 * 1024));
        //    超一字节就算超
        QVERIFY(shouldVacuum(0, 4 * 1024 * 1024 + 1, 4 * 1024 * 1024));

        // ④ maxBytes<=0 = 不设上限：只有删除量能触发压实
        QVERIFY(!shouldVacuum(0, 100LL * 1024 * 1024, 0));
        QVERIFY(!shouldVacuum(0, 100LL * 1024 * 1024, -1));
        QVERIFY(shouldVacuum(kMinRowsToVacuum, 100LL * 1024 * 1024, 0));

        // ⑤ 原因分类必须与判据自洽（日志里不能出现"跳过压实"却说"必须压实"）
        struct Case { int rows; qint64 cur; qint64 max; };
        for (const Case& c : {Case{0, 200 * 1024, 4 * 1024 * 1024},
                              Case{kMinRowsToVacuum, 1024 * 1024, 4 * 1024 * 1024},
                              Case{0, 5 * 1024 * 1024, 4 * 1024 * 1024},
                              Case{kMinRowsToVacuum - 1, 1024 * 1024, 4 * 1024 * 1024}}) {
            const QString why = QString::fromUtf8(vacuumReason(c.rows, c.cur, c.max));
            QVERIFY(!why.isEmpty());
            // 判据为真 → 原因不能说"跳过"；判据为假 → 原因必须说"跳过"
            const bool doIt = shouldVacuum(c.rows, c.cur, c.max);
            const bool saysSkip = why.contains(QStringLiteral("跳过"));
            QCOMPARE(doIt, !saysSkip);
        }
    }

    // ---------------- 第二轮审计 K10 清记录必须同步失效块缓存 ----------------
    // 原实现 clearLocal() 只删 m_events，m_rawEvt/m_rawOp 与 m_evtSeen/m_opSeen
    // 原样留着 → events() 里 boardEvents() 立刻把清除前缓存的旧记录合并回来。
    // 现场表现："清完记录，旧记录又自己回来了"。
    void recordClearInvalidatesCache()
    {
        // ① 本地缓冲：清 type=1 时只删操作类，告警类保留
        {
            RecordStore rs(QVariantList{
                QVariantMap{{"time", "12-10 09:10:00"}, {"type", 0},
                            {"text", "温度告警"}, {"value", "60.3 ℃"}, {"level", 2}},
                QVariantMap{{"time", "12-10 09:15:00"}, {"type", 1},
                            {"text", "摘牌"}, {"value", "已摘牌"}, {"level", 0}},
                QVariantMap{{"time", "12-10 09:20:00"}, {"type", 1},
                            {"text", "挂牌"}, {"value", "已挂牌"}, {"level", 0}}});
            QCOMPARE(rs.events().size(), 3);
            QCOMPARE(rs.clearLocal(1), 2);              // 只清操作类
            QCOMPARE(rs.events().size(), 1);            // 告警类保留
            QCOMPARE(rs.operations().size(), 0);
            QCOMPARE(rs.events().first().toMap().value("type").toInt(), 0);
        }
        // ② type<0 = 两块都清
        {
            RecordStore rs(QVariantList{
                QVariantMap{{"time", "12-10 09:10:00"}, {"type", 0},
                            {"text", "温度告警"}, {"value", "60 ℃"}},
                QVariantMap{{"time", "12-10 09:15:00"}, {"type", 1},
                            {"text", "摘牌"}, {"value", "已摘牌"}}});
            QCOMPARE(rs.clearLocal(-1), 2);
            QVERIFY(rs.events().isEmpty());
        }
        // ③ 空库清理不报错、返回 0（幂等）
        {
            RecordStore rs(QVariantList{});
            QCOMPARE(rs.clearLocal(0), 0);
            QCOMPARE(rs.clearLocal(1), 0);
            QCOMPARE(rs.clearLocal(-1), 0);
            QVERIFY(rs.events().isEmpty());
        }
    }

    // ---------------- 第二轮审计 K24 安全帽四态（fail-closed） ----------------
    // 原实现只有"未戴计数 > 0"与 false：模型没加载 / 取不到帧 / 推理失败
    // 全是 helmetNo=0 → 看起来"没人未戴" → 高风险动作照常放行。
    // 现场代价方向是反的：把"不知道"当"没违规"会让人不戴帽进柜。
    void helmetStateMachine()
    {
        using namespace helmet_state;

        // ① 状态推算
        QCOMPARE(int(next(/*frameOk*/true,  /*modelOk*/true,  0)),
                 int(State::Compliant));
        QCOMPARE(int(next(true,  true,  2)), int(State::Violation));
        // 模型不可用 → Fault（要人修，不是"再等等"）
        QCOMPARE(int(next(true,  false, 0)), int(State::Fault));
        QCOMPARE(int(next(true,  false, 3)), int(State::Fault));
        // 有模型没帧 → Unknown（可能是摄像头还没起来）
        QCOMPARE(int(next(false, true,  0)), int(State::Unknown));
        QCOMPARE(int(next(false, true,  3)), int(State::Unknown));

        // 推理失败与“未检出”必须分开：模型在但 rknn_run/outputs_get 失败不能落 Compliant。
        QCOMPARE(int(nextFromInference(true, true, false, 0)), int(State::Fault));
        QCOMPARE(int(nextFromInference(false, true, false, 0)), int(State::Unknown));
        QCOMPARE(int(nextFromInference(true, true, true, 0)), int(State::Compliant));
        QCOMPARE(int(nextFromInference(true, true, true, 2)), int(State::Violation));
        QCOMPARE(visibleViolationCount(true, 2, 0), 2);
        QCOMPARE(visibleViolationCount(false, 2, 0), 0);

        // ② fail-closed：只有 Compliant 放行
        QVERIFY(!mustBlock(State::Compliant));
        QVERIFY(mustBlock(State::Violation));
        // ★ 本条核心：Unknown / Fault **也必须拦**（旧实现在这两种情况下放行）
        QVERIFY(mustBlock(State::Unknown));
        QVERIFY(mustBlock(State::Fault));

        // ③ 只有 Compliant 配显示"已戴安全帽"这个确定的好消息
        QVERIFY(canClaimCompliant(State::Compliant));
        QVERIFY(!canClaimCompliant(State::Unknown));
        QVERIFY(!canClaimCompliant(State::Fault));
        QVERIFY(!canClaimCompliant(State::Violation));

        // ④ Fault 需要人工介入；Unknown 只是"还在等"
        QVERIFY(needsAttention(State::Fault));
        QVERIFY(!needsAttention(State::Unknown));
        QVERIFY(!needsAttention(State::Compliant));

        // ⑤ 解除拦截的唯一条件：明确合规（旧实现的 30 秒墙钟解除不再成立）
        QVERIFY(mayClearViolation(State::Compliant));
        QVERIFY(!mayClearViolation(State::Unknown));   // 没帧 ≠ 解除
        QVERIFY(!mayClearViolation(State::Fault));     // 模型坏 ≠ 解除
        QVERIFY(!mayClearViolation(State::Violation));

        // ⑥ 四态文案互不相同、都是非空中文（界面/审计共用一个词表）
        QStringList texts;
        for (State s : {State::Unknown, State::Compliant, State::Violation, State::Fault}) {
            const QString t = QString::fromUtf8(text(s));
            QVERIFY(!t.isEmpty());
            QVERIFY2(!texts.contains(t), qPrintable(QStringLiteral("文案重复：") + t));
            texts << t;
        }
        // Unknown 与 Fault 的文案要能区分"等"与"修"
        QVERIFY(QString::fromUtf8(text(State::Unknown)).contains(QStringLiteral("未知")));
        QVERIFY(QString::fromUtf8(text(State::Fault)).contains(QStringLiteral("故障")));
    }

    // ---------------- 第二轮审计 K19 删除结果三态 ----------------
    // 原 removePerson 返回 bool，把"SQL 执行失败"与"0 行受影响 = 没有这个人"
    // 混成一种 false。调用方 FaceService::removeFaceByName 据此在目录可删时报
    // "无此人，已清理" → SQL 失败时**目录被删、库里人还在**，库图一致性破坏，
    // 而且用户看到"已清理"不会去查库。
    void faceRemoveResultKinds()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            FaceStore fs(dir.filePath(QStringLiteral("face.db")));
            QString err;
            QVERIFY2(fs.open(&err), qPrintable(err));

            QVector<float> v(FaceStore::kDim, 0.0f);
            v[0] = 1.0f;
            QVERIFY2(fs.enroll(QStringLiteral("甲"), QStringLiteral("operator"),
                               QStringLiteral("a.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err), qPrintable(err));

            // ① 真的删掉 → Deleted（这是允许碰照片目录的唯一两种之一）
            QCOMPARE(int(fs.removePerson(QStringLiteral("甲"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::Deleted));
            QCOMPARE(fs.personCount(), 0);

            // ② 再删同一个人 → NotFound（"库里确实没有" → 可以安全清目录）
            QCOMPARE(int(fs.removePerson(QStringLiteral("甲"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::NotFound));

            // ③ 删从不存在的人 → NotFound（不是错误）
            QCOMPARE(int(fs.removePerson(QStringLiteral("查无此人"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::NotFound));

            // ④ SqlError 与 NotFound **必须是不同的值** —— 这是本条修复的核心。
            //    用真实 SQL 失败不好造，这里断言枚举三态互异（调用方据此分支）。
            QVERIFY(int(FaceStore::RemoveResult::Deleted)
                    != int(FaceStore::RemoveResult::NotFound));
            QVERIFY(int(FaceStore::RemoveResult::NotFound)
                    != int(FaceStore::RemoveResult::SqlError));
            QVERIFY(int(FaceStore::RemoveResult::Deleted)
                    != int(FaceStore::RemoveResult::SqlError));
        }
        // ⑤ 库没打开时删 → SqlError（不是 NotFound）：
        //    调用方绝不能因为"没打开"就去删照片目录。
        {
            FaceStore fs(dir.filePath(QStringLiteral("nope/face.db")));
            QString err;
            // 不调用 open()：m_ready=false
            QCOMPARE(int(fs.removePerson(QStringLiteral("甲"), QStringLiteral("管理员"), QStringLiteral("admin"), &err)),
                     int(FaceStore::RemoveResult::SqlError));
            QVERIFY(!err.isEmpty());
        }
    }

    // ---------------- 第二轮审计 K36 审计导出内存与表头 ----------------
    // 原实现先 query() 把整个结果集物化成 QVariantList 再写 CSV：
    // RSS 与行数成正比，200MB 库在 2GB 板子上足以卡死 GUI。
    // 现在逐行读逐行写；这里锁住"何时该提示/该后台化"与表头不变式。
    void auditExportPolicy()
    {
        using namespace audit_export;

        // ① 规模阈值
        QVERIFY(!shouldWarnLong(0));
        QVERIFY(!shouldWarnLong(kWarnRows - 1));
        QVERIFY(shouldWarnLong(kWarnRows));            // 达到即提示
        QVERIFY(shouldWarnLong(kWarnRows * 10));
        QVERIFY(!mustBackground(kWarnRows));           // 提示 ≠ 必须后台
        QVERIFY(!mustBackground(kMustBackgroundRows - 1));
        QVERIFY(mustBackground(kMustBackgroundRows));
        // 阈值必须自洽：必须后台的量级一定也满足"要提示"
        QVERIFY(kMustBackgroundRows >= kWarnRows);
        QVERIFY(shouldWarnLong(kMustBackgroundRows));

        // ② 表头：11 列，且必须与 columns() 一一对应
        const QString h = headerLine();
        QVERIFY(!h.isEmpty());
        QVERIFY(h.endsWith(QLatin1Char('\n')));
        const QStringList heads = h.trimmed().split(QLatin1Char(','));
        QCOMPARE(heads.size(), 11);
        QCOMPARE(heads, columns());

        // ③ 表头必须是 QString（不是 const char*）—— 这是 2026-10-28 踩过的坑：
        //    `ts << "序号,..."` 走 const char* 重载，字节被当 Latin-1 再按 UTF-8 编
        //    一遍 → Excel 打开表头乱码而数据行正常。
        //    这里用"含非 ASCII 且能被 UTF-8 正确往返"来钉住它。
        QVERIFY(h.contains(QStringLiteral("序号")));
        const QByteArray utf8 = h.toUtf8();
        QCOMPARE(QString::fromUtf8(utf8), h);          // 往返一致
        QVERIFY(utf8.size() > h.size());               // 中文 3 字节 > 1 字符

        // ④ 列名顺序是契约：前三列必须是 序号/时间/类别（改顺序会让历史 CSV 错位）
        QCOMPARE(heads.at(0), QStringLiteral("序号"));
        QCOMPARE(heads.at(1), QStringLiteral("时间"));
        QCOMPARE(heads.at(2), QStringLiteral("类别"));
        QCOMPARE(heads.at(10), QStringLiteral("来源"));
    }

    // ---------------- 第二轮审计 K36 区间端点解析（query 与 export 共用） ----------------
    // 原本 query() 有一份 isoToEpoch，我改写 exportCsvEx 时又手写了一份
    // QDateTime::fromString(Qt::ISODate) + `epoch <= hi` —— 两套判据立刻漂移：
    // 纯日期上界 query 走"次日 0 点半开"、export 走"当日 0 点闭区间"，
    // 导出会比界面少一整天数据，而且不报错。
    // 现在只留 audit_export::isoToEpoch 一份，这里把语义逐条钉住。
    void auditExportIsoToEpoch()
    {
        using audit_export::isoToEpoch;
        qint64 sec = 0;

        // ① 纯日期：下界 = 当天 00:00，上界 = 次日 00:00（半开，+86400）
        QVERIFY(isoToEpoch(QStringLiteral("2026-12-10"), false, &sec));
        const qint64 dayStart = QDate(2026, 12, 10).startOfDay().toSecsSinceEpoch();
        QCOMPARE(sec, dayStart);
        QVERIFY(isoToEpoch(QStringLiteral("2026-12-10"), true, &sec));
        QCOMPARE(sec, dayStart + 86400);          // ★ 半开上界 = 次日零点
        // 半开语义的直接反证：当天最后一秒必须被包含
        QVERIFY(dayStart + 86399 < dayStart + 86400);

        // ② 完整时刻：下界 = 该秒，上界 = 该秒 +1（半开，含该秒）
        QVERIFY(isoToEpoch(QStringLiteral("2026-12-10 09:15:00"), false, &sec));
        const qint64 t0915 = QDateTime(QDate(2026, 12, 10), QTime(9, 15, 0)).toSecsSinceEpoch();
        QCOMPARE(sec, t0915);
        QVERIFY(isoToEpoch(QStringLiteral("2026-12-10 09:15:00"), true, &sec));
        QCOMPARE(sec, t0915 + 1);                 // ★ 该秒本身必须落在区间内
        QVERIFY(t0915 >= t0915 && t0915 < t0915 + 1);

        // ③ ISO 带 T 的写法也认（旧 query 支持，导出必须一致）
        QVERIFY(isoToEpoch(QStringLiteral("2026-12-10T09:15:00"), false, &sec));
        QCOMPARE(sec, t0915);

        // ④ 非法输入一律 false —— 调用方据此**拒绝**而不是忽略边界
        //    （R2-A-14 第 ③ 点：忽略等于把区间导出静默扩大成全量）
        QVERIFY(!isoToEpoch(QString(), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("   "), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("不是日期"), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("2026-13-45"), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("2026-02-30"), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("2026/12/10"), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("2026-12-10 25:00:00"), false, &sec));
        QVERIFY(!isoToEpoch(QStringLiteral("2026-12-10"), false, nullptr));  // 空指针容错
        // 非法输入在**上界**方向也必须 false（不能靠 +86400 蒙过去）
        QVERIFY(!isoToEpoch(QStringLiteral("2026-02-30"), true, &sec));

        // ⑤ 首尾空格应被容忍（trim），不能因为多一个空格就判非法
        QVERIFY(isoToEpoch(QStringLiteral("  2026-12-10  "), false, &sec));
        QCOMPARE(sec, dayStart);

        // ★ 2026-12-15 接线回归：startTask 旧实现把 worker 当参数在调用线程
        //   同步跑完（导出/清空卡 GUI），QThread 只是空转。纯函数测不到接线，
        //   这里做源码级断言：startTask 必须用 QThread::create，且不得再
        //   出现旧的 connectWorker(...) 同步调用模式。
        const QString auditPath = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                                  + QStringLiteral("/../src/backend/auditlog.cpp");
        QFile audit(auditPath);
        QVERIFY2(audit.open(QIODevice::ReadOnly), "无法读取 auditlog.cpp");
        const QByteArray a = audit.readAll();
        const int sf = a.indexOf("bool AuditLog::startTask(");
        QVERIFY(sf >= 0);
        const int se = a.indexOf("\nvoid AuditLog::finishTask", sf);
        const QByteArray startBody = a.mid(sf, se > sf ? se - sf : -1);
        QByteArray startCode;
        bool bl = false, ln = false;
        for (int i = 0; i < startBody.size(); ++i) {
            const char c = startBody.at(i);
            const char n = (i + 1 < startBody.size()) ? startBody.at(i + 1) : '\0';
            if (bl) { if (c == '*' && n == '/') { bl = false; ++i; } continue; }
            if (ln) { if (c == '\n') { ln = false; startCode += c; } continue; }
            if (c == '/' && n == '*') { bl = true; ++i; continue; }
            if (c == '/' && n == '/') { ln = true; ++i; continue; }
            startCode += c;
        }
        QVERIFY2(startCode.contains("QThread::create"),
                 "startTask 未用 QThread::create（假异步回归）");
        QVERIFY2(!startCode.contains("connectWorker("),
                 "startTask 又回到同步 connectWorker 模式");
    }

    // ---------------- 第二轮审计 K18 日志退出有界等待 ----------------
    // 原来 `g_writer.join()` 没有超时：写线程卡在慢盘/journald 上时进程只能等
    // systemd 10s StopTimeout 后 SIGKILL，录像 EOS 收尾（moov）也被撕掉。
    // 这里锁住"等待必须有上限"与"超时只能放弃、不能 detach"两条不变量。
    void logsysShutdownBudget()
    {
        using namespace logsys_shutdown;

        // ① 有上限：绝不允许无限等
        QVERIFY(kJoinBudgetMs > 0);
        QVERIFY(kJoinBudgetMs < 10000);      // 必须小于 systemd 默认 StopTimeout
        QVERIFY(kPollStepMs > 0);
        QVERIFY(kPollStepMs < kJoinBudgetMs);

        // ② 等待判据：未退出且未超预算才继续
        QVERIFY(shouldKeepWaiting(false, 0));
        QVERIFY(shouldKeepWaiting(false, kJoinBudgetMs - kPollStepMs));
        QVERIFY(!shouldKeepWaiting(false, kJoinBudgetMs));      // 恰好到预算 → 停
        QVERIFY(!shouldKeepWaiting(false, kJoinBudgetMs + 1));  // 超了 → 停
        // 已退出 → 无论等了多久都不再等（正常路径，join 立即返回）
        QVERIFY(!shouldKeepWaiting(true, 0));
        QVERIFY(!shouldKeepWaiting(true, kJoinBudgetMs));

        // ③ 只有"确认已退出"才允许 join —— 超时必须放弃
        QVERIFY(mayJoin(true));
        QVERIFY(!mayJoin(false));

        // ④ 超时一定要留警示（否则现场只看到"日志少了最后几行"不知原因）
        QVERIFY(shouldWarnTimeout(false));
        QVERIFY(!shouldWarnTimeout(true));

        // ⑤ 预算内必须能有多次轮询机会（否则粒度太粗，写线程早退也等满）
        QVERIFY(kJoinBudgetMs / kPollStepMs >= 10);

        // ⑥ 判据自洽：shouldKeepWaiting 为假且未退出 → 恰好是"该警示"的时机
        QCOMPARE(shouldKeepWaiting(false, kJoinBudgetMs), !shouldWarnTimeout(false));
        QCOMPARE(mayJoin(true), !shouldWarnTimeout(true));
    }

    // ---------------- 第二轮审计 K18-③ 日志 flush 失败处置 ----------------
    // QFile::flush() 失败 = 用户态缓冲没写进内核（ENOSPC/EIO/只读）。
    // 原实现四处调用全忽略返回值，其中 writeBatchNoLock() 那处最要命：
    // 它把 flush 结果当"这批写成功了"，于是 write() 全通过、flush 失败被吞，
    // 界面上照样有日志、盘上却是空的。
    void logsysFlushFailure()
    {
        using namespace logsys_shutdown;

        // ① 写批成功的唯一判据：write 全成功 **且** flush 成功
        QVERIFY(batchSucceeded(true,  true));
        QVERIFY(!batchSucceeded(true,  false));   // ★ 本条核心：flush 失败不算成功
        QVERIFY(!batchSucceeded(false, true));
        QVERIFY(!batchSucceeded(false, false));

        // ② 运行期失败 → 允许降级（改走 stderr，后续日志还能从 journald 拿）
        QVERIFY(shouldDegradeOnFlushFail(FlushContext::Runtime));
        // ③ 退出期失败 → 不能降级（线程马上没了，降级没有意义）
        QVERIFY(!shouldDegradeOnFlushFail(FlushContext::Shutdown));

        // ④ 无论哪个上下文，失败都必须留痕 —— 这条没有例外
        QVERIFY(mustWarnOnFlushFail(FlushContext::Runtime));
        QVERIFY(mustWarnOnFlushFail(FlushContext::Shutdown));

        // ⑤ 两种上下文必须真的不同（否则这个枚举是多余的，说明判据没起作用）
        QVERIFY(shouldDegradeOnFlushFail(FlushContext::Runtime)
                != shouldDegradeOnFlushFail(FlushContext::Shutdown));
    }

    // ---------------- 第二轮审计 K12 开入/人体上升沿 ----------------
    // 原实现 checkOperationEdges() 的唯一调用点在 mock tick 里、还被恒 true 的
    // 开关挡着 —— 从来没跑过，现场机械操作与靠近柜体都不起录像。
    // 这条判据的错法全是静默的：断链恢复被当真实操作（白录）、一帧多位算多次
    // （吃掉 ≤12 段配额）、抖动不去抖（弹跳一次起好几段）。
    void opEdgeDetect()
    {
        using namespace op_edge;

        // ① 单 bit 边沿
        QCOMPARE(int(bitEdge(true,  false, true)),  int(Transition::Rising));
        QCOMPARE(int(bitEdge(true,  true,  false)), int(Transition::Falling));
        QCOMPARE(int(bitEdge(true,  false, false)), int(Transition::None));
        QCOMPARE(int(bitEdge(true,  true,  true)),  int(Transition::None));
        // ★ 本条核心：基线未建立时 0→1 **不得**算上升沿
        QCOMPARE(int(bitEdge(false, false, true)),  int(Transition::None));
        QCOMPARE(int(bitEdge(false, true,  false)), int(Transition::None));

        // ② 整块判定：只有已建立基线才触发
        const QVector<int> none{0,0,0,0,0,0,0,0};
        const QVector<int> inClose{1,0,0,0,0,0,0,0};
        // 首帧（基线无效）→ 不触发
        QVERIFY(risingIndices(false, none, inClose).isEmpty());
        // 基线有效 + 合闸由 0→1 → 触发下标 0
        const QVector<int> r1 = risingIndices(true, none, inClose);
        QCOMPARE(r1.size(), 1);
        QCOMPARE(r1.first(), 0);

        // ③ 一帧多位同时上升 → 全部返回（调用方合并成一段录像）
        const QVector<int> multi{1,0,0,1,0,0,0,0};   // 合闸 + 工作位
        const QVector<int> r2 = risingIndices(true, none, multi);
        QCOMPARE(r2.size(), 2);
        QCOMPARE(r2.at(0), 0);
        QCOMPARE(r2.at(1), 3);

        // ④ 下降沿不算上升沿
        QVERIFY(risingIndices(true, inClose, none).isEmpty());

        // ⑤ 人体位（下标 7）单独可识别
        const QVector<int> human{0,0,0,0,0,0,0,1};
        const QVector<int> r3 = risingIndices(true, none, human);
        QCOMPARE(r3.size(), 1);
        QCOMPARE(r3.first(), 7);
        QCOMPARE(reasonText(7, true), QStringLiteral("人体感应"));

        // ⑥ 去抖：连续 need 帧才成立
        QVERIFY(!debouncedRising(0, 2));
        QVERIFY(!debouncedRising(1, 2));
        QVERIFY(debouncedRising(2, 2));
        QVERIFY(debouncedRising(5, 2));
        QVERIFY(debouncedRising(1, 1));
        // need<=0 归一成 need=1：streak=0 仍不成立，streak=1 才成立
        // （单独钉住，避免误以为"need<=0 恒真"）
        QVERIFY(!debouncedRising(0, 0));
        QVERIFY(debouncedRising(1, 0));

        // ⑦ 混合：上升 + 保持同帧，只报真正上升的那一位
        //    prev = {1,0,...}（合闸已为 1）；cur = {1,1,...}（合闸保持、分闸 0→1）
        //    → bit0 无变化、bit1 上升，结果应只含下标 1。
        const QVector<int> mixed{1,1,0,0,0,0,0,0};
        const QVector<int> r4 = risingIndices(true, inClose, mixed);
        QCOMPARE(r4.size(), 1);
        QCOMPARE(r4.first(), 1);

        // ⑧ 长度不等时按较短者处理（半截块不能越界）
        const QVector<int> shortCur{1,0,0};
        const QVector<int> r5 = risingIndices(true, none, shortCur);
        QCOMPARE(r5.size(), 1);
        QCOMPARE(r5.first(), 0);
    }

    // ---------------- 第二轮审计 K14 参数解锁生命周期 ----------------
    // 原缺陷：ParamSettings.qml 的 unlocked 只在构造时 false，除手动锁定外
    // 从不复位；页面是常驻 Loader → 解锁→离页→别人切回来仍可改参数。
    // 这三条的错法都是"少做一条"，且少做不会报错（界面看着完全正常）。
    void paramUnlockLifecycle()
    {
        using namespace param_unlock;

        // ① 三个安全来源 + 手动，全部必须作废（少一个就等于门禁有洞）
        QVERIFY(mustInvalidate(InvalidateReason::PageLeft));
        QVERIFY(mustInvalidate(InvalidateReason::Blanked));
        QVERIFY(mustInvalidate(InvalidateReason::AdminCodeChanged));
        QVERIFY(mustInvalidate(InvalidateReason::Manual));

        // ② 每个原因都有可上屏的中文说明，且互不相同
        QStringList texts;
        for (InvalidateReason r : {InvalidateReason::PageLeft, InvalidateReason::Blanked,
                                  InvalidateReason::AdminCodeChanged, InvalidateReason::Manual}) {
            const QString t = reasonText(r);
            QVERIFY(!t.isEmpty());
            QVERIFY2(!texts.contains(t), qPrintable(QStringLiteral("原因文案重复：") + t));
            texts << t;
        }
        // 关键两条文案要能区分"离页"与"熄屏"（排查时意义不同）
        QVERIFY(reasonText(InvalidateReason::Blanked).contains(QStringLiteral("熄屏")));
        QVERIFY(reasonText(InvalidateReason::AdminCodeChanged).contains(QStringLiteral("密码")));

        // ③ remainsUnlocked：只有"之前解锁 且 没触发作废"才保持解锁
        QVERIFY(remainsUnlocked(true,  false));    // 解锁中、无事发生 → 保持
        QVERIFY(!remainsUnlocked(true, true));     // ★ 本条核心：解锁中但触发了作废 → 必须锁上
        QVERIFY(!remainsUnlocked(false, false));   // 本来没解锁 → 不可能"保持解锁"
        QVERIFY(!remainsUnlocked(false, true));
        // 四种作废原因逐一走一遍，结论必须一致（不留后门）
        for (InvalidateReason r : {InvalidateReason::PageLeft, InvalidateReason::Blanked,
                                   InvalidateReason::AdminCodeChanged, InvalidateReason::Manual}) {
            QVERIFY(!remainsUnlocked(true, mustInvalidate(r)));
        }
    }

    // ---------------- 第二轮审计 K43 参数批次终态 ----------------
    // 原缺陷：QML 无条件 draft.commit()；后端 todo.isEmpty() 时即使 skipped
    // 非空也写 Ack + 绿色"无需变更" → 正常 UI 就能产生假成功。
    // 关键区分："无需变更"和"没下发"不是一回事。
    void paramBatchOutcome()
    {
        using namespace param_batch;

        // ① 真有帧要发 → Dispatched，允许标 saved
        QCOMPARE(int(decide(/*send*/3, /*skip*/1, /*unchanged*/2, /*rejected*/0)),
                 int(Outcome::Dispatched));
        QVERIFY(mayMarkSaved(Outcome::Dispatched));

        // ② 全部未变、无跳过 → NothingToDo（正当），但**不标 saved**
        QCOMPARE(int(decide(0, 0, 5, 0)), int(Outcome::NothingToDo));
        QVERIFY(!mayMarkSaved(Outcome::NothingToDo));
        // 算用户视角的成功（确实没什么可做）
        QVERIFY(isSuccessForUser(Outcome::NothingToDo));

        // ③ ★ 本条核心：一帧没发但有 skip → Rejected（假成功），不能报成功
        QCOMPARE(int(decide(0, 1, 0, 0)), int(Outcome::Rejected));
        QCOMPARE(int(decide(0, 2, 3, 0)), int(Outcome::Rejected));
        QVERIFY(!mayMarkSaved(Outcome::Rejected));
        QVERIFY(!isSuccessForUser(Outcome::Rejected));
        // 审计不能记成 Ack（原来就是记 Ack 才让假成功进了审计）
        QCOMPARE(QString::fromLatin1(auditResult(Outcome::Rejected)),
                 QStringLiteral("NoChange"));
        QCOMPARE(QString::fromLatin1(auditResult(Outcome::Dispatched)),
                 QStringLiteral("Ack"));

        // ④ 校验失败优先于一切（即使同时有可发项，整批也已拒绝）
        QCOMPARE(int(decide(5, 0, 0, 1)), int(Outcome::Rejected));
        QCOMPARE(int(decide(5, 3, 2, 1)), int(Outcome::Rejected));

        // ⑤ 全零：没改也没跳过 → NothingToDo，不是失败
        QCOMPARE(int(decide(0, 0, 0, 0)), int(Outcome::NothingToDo));

        // ⑥ tried 但只有越界被拦（rejected=0、skipped>0）→ Rejected
        QCOMPARE(int(decide(0, 4, 0, 0)), int(Outcome::Rejected));

        // ⑦ mayMarkSaved 只在 Dispatched 为真（逐结局穷举，不留后门）
        for (Outcome o : {Outcome::Dispatched, Outcome::NothingToDo, Outcome::Rejected}) {
            QCOMPARE(mayMarkSaved(o), o == Outcome::Dispatched);
        }
    }

    // ---------------- 第二轮审计 R2-A-24 逐点白名单与批量边界 ----------------
    // 静态/纯函数验证；按用户要求本轮不运行测试或构建。
    void writablePointWhitelistAndParamBatch()
    {
        using namespace PT;
        // ① 区间兜底已消失：未定义、只读、禁写、信息/记录区全部拒绝。
        for (int addr : {0x0000, 0x0001, 0x001A, 0x001B, 0x003A, 0x003B,
                         0x0100, 0x0200, 0x0D00, 0xFFFF}) {
            QVERIFY2(!isWritableRegister(addr), qPrintable(QString("意外可写地址 0x%1").arg(addr, 4, 16, QChar('0'))));
        }
        // ② 当前真实写入口逐点放行；设置映射不遗漏，配对 24 字不被扩大。
        for (const auto& r : kSettingRegs) {
            // moduleAddr 只读展示：参数元数据不等于存在安全写入口。
            if (r.reg != MODULE_ADDR) QVERIFY(isWritableRegister(r.reg));
        }
        for (int addr : {SET_YEAR, SET_MONTH, SET_DAY, SET_HOUR, SET_MINUTE, SET_SECOND,
                         MODE_SET, VOICE_CTRL, CTRL_IF_SW}) QVERIFY(isWritableRegister(addr));
        for (int addr = WIRELESS_A1_H; addr <= WIRELESS_A1_H + 23; ++addr)
            QVERIFY(isWritableRegister(addr));
        QVERIFY(!isWritableRegister(WIRELESS_A1_H + 28)); // +24/25/27 是语音/控制界面/背光，+28=0x003A 只读

        const QVariantList valid{
            QVariantMap{{"addr", WIRELESS_ALM}, {"val", 600}, {"label", "无线测温告警值"}},
            QVariantMap{{"addr", BACKLIGHT_SET}, {"val", 5}, {"label", "背光时间"}}
        };
        QCOMPARE(int(validateParamBatch(valid)), int(ParamItemError::None));
        // ③ 32 项上限、重复地址、非 map、类型截断与 raw 域越界全部整批拒绝。
        QVariantList tooMany;
        for (int i = 0; i <= kMaxParamBatchItems; ++i)
            tooMany.append(QVariantMap{{"addr", BACKLIGHT_SET}, {"val", i}});
        QCOMPARE(int(validateParamBatch(tooMany)), int(ParamItemError::BadCount));
        QCOMPARE(int(validateParamBatch({valid.first(), valid.first()})), int(ParamItemError::Duplicate));
        QCOMPARE(int(validateParamBatch({QVariant(42)})), int(ParamItemError::NotMap));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", BACKLIGHT_SET}, {"val", 65536}}})),
                 int(ParamItemError::BadValue));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", BACKLIGHT_SET}, {"val", -1}}})),
                 int(ParamItemError::BadValue));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", BACKLIGHT_SET}, {"val", 61}}})),
                 int(ParamItemError::BadValue));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", ENV_TEMP_ALM}, {"val", 1501}}})),
                 int(ParamItemError::BadValue));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", FLASH_INIT}, {"val", 0x10}}})),
                 int(ParamItemError::BadAddress));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", SET_YEAR}, {"val", 2026}}})),
                 int(ParamItemError::BadAddress)); // 专用对时项不能由参数 QML 槽伪造
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", BACKLIGHT_SET}, {"val", 5}, {"skip", "未确认"}}})),
                  int(ParamItemError::Skipped));
        // ★ 2026-12-15：skip 契约两端口径统一——校验端 allowSkip=true 放行，
        //   下发端（applyParamBatch）循环真正跳过。参数保存恒带 baud skip 项，
        //   默认口径下曾 100% 整批拒绝、一帧不发。
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", BACKLIGHT_SET}, {"val", 5}, {"skip", "未确认"}}},
                                        /*allowSkip=*/true)), int(ParamItemError::None));
        // 有符号还原：UHF=-30 dBm 编码成补码 0xFFE2(65506)，合法域 -100~30 应通过；
        // 历史实现把 65506 当正数 → BadValue → 整批合法参数被拒。
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", UHF_ALM}, {"val", 65506}}})),
                 int(ParamItemError::None));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", UHF_ALM}, {"val", 65436}}})),
                 int(ParamItemError::None)); // -100 dBm 下边界
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", UHF_ALM}, {"val", 31}}})),
                 int(ParamItemError::BadValue)); // +31 才是真越界
        // aaAlarm/tevAlarm 的负下限同属有符号根因，不是 uhfAlarm 特例。
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", AA_ALM}, {"val", quint16(qint16(-20))}}})),
                 int(ParamItemError::None));

        // ★ 审计修复 A2：模块地址只读 —— 可展示，但不得通过参数批量校验/组帧。
        QCOMPARE(int(validateParamItem(QVariantMap{{"addr", MODULE_ADDR}, {"val", 2}})),
                 int(ParamItemError::BadAddress));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", MODULE_ADDR}, {"val", 2}}})),
                 int(ParamItemError::BadAddress));
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", MODULE_ADDR}, {"val", 2}},
                                         valid.first()})),
                 int(ParamItemError::BadAddress));
        // skip 项不下发，仍按原约定放行
        QCOMPARE(int(validateParamBatch({QVariantMap{{"addr", MODULE_ADDR}, {"val", 2},
                                                     {"skip", "只读"}}}, /*allowSkip=*/true)),
                 int(ParamItemError::None));
    }

    // ---------------- 第二轮审计 K07 挂牌/禁止合闸三态 ----------------
    // 原缺陷：安全页只看 ctl.listed / ctl.noClose 两个布尔 →
    // 外部机械挂牌（0x0104=3 但掩码为空）显示"未挂牌"还引导再挂一次；
    // 线圈 13 无回读位，上电默认 false 就显示"已解除"（那是没下发过）。
    // 这是误操作代价最大的页面，错法却全是静默的。
    void listingStateMachines()
    {
        using namespace listing_state;

        // ① 上电/断链：listingKnown=false → Unknown（不许显示成"未挂牌"）
        QCOMPARE(int(decideListed(false, 0, false, false, false)), int(Listed::Unknown));
        QCOMPARE(int(decideListed(false, 3, false, true,  false)), int(Listed::Unknown));
        QVERIFY(!listedIsDefinite(Listed::Unknown));

        // ② ★ 本条核心：0x0104=3 但本机掩码为空 → SourceUnknown（不是"未挂牌"）
        QCOMPARE(int(decideListed(true, 3, true,  false, false)),
                 int(Listed::SourceUnknown));
        //    即使后端 listingUnknown 没置位，只要 state=3 且掩码空，也必须判来源不明
        QCOMPARE(int(decideListed(true, 3, false, false, false)),
                 int(Listed::SourceUnknown));
        QVERIFY(!listedIsDefinite(Listed::SourceUnknown));
        QVERIFY(listedNeedsCabinetCheck(Listed::SourceUnknown));

        // ③ 读到且明确：3 + 掩码位 → Listed；非 3 且无掩码 → NotListed
        QCOMPARE(int(decideListed(true, 3, false, true,  false)), int(Listed::Listed));
        QCOMPARE(int(decideListed(true, 1, false, false, false)), int(Listed::NotListed));
        QVERIFY(listedIsDefinite(Listed::Listed));
        QVERIFY(listedIsDefinite(Listed::NotListed));

        // ④ 在途优先：刚下发还没回读 → NotVerified（既不能说没挂，也不能说挂上了）
        QCOMPARE(int(decideListed(true, 3, false, true, true)), int(Listed::NotVerified));
        QVERIFY(!listedIsDefinite(Listed::NotVerified));

        // ⑤ 禁止合闸：**永远不可能是确定态**（主板无回读位）
        QCOMPARE(int(decideNoClose(false, false, false)), int(NoClose::Unknown));
        QCOMPARE(int(decideNoClose(true, true, false)),  int(NoClose::Applied));
        QCOMPARE(int(decideNoClose(true, false, false)), int(NoClose::Released));
        QCOMPARE(int(decideNoClose(true, false, true)),  int(NoClose::NotVerified));
        // ★ 逐态穷举：noCloseIsDefinite 必须恒为 false
        for (NoClose s : {NoClose::Unknown, NoClose::Applied,
                          NoClose::Released, NoClose::NotVerified}) {
            QVERIFY(!noCloseIsDefinite(s));
        }

        // ⑥ 文案：五态/四态文字互不相同，且关键语义要在文字里体现
        QStringList ltext;
        for (Listed s : {Listed::Unknown, Listed::NotListed, Listed::Listed,
                         Listed::SourceUnknown, Listed::NotVerified}) {
            const QString t = listedChipText(s);
            QVERIFY(!t.isEmpty());
            QVERIFY2(!ltext.contains(t), qPrintable(QStringLiteral("挂牌文案重复：") + t));
            ltext << t;
        }
        QVERIFY(listedChipText(Listed::SourceUnknown).contains(QStringLiteral("来源不明")));
        QVERIFY(listedChipText(Listed::Unknown).contains(QStringLiteral("未知")));

        QStringList ntext;
        for (NoClose s : {NoClose::Unknown, NoClose::Applied,
                          NoClose::Released, NoClose::NotVerified}) {
            const QString t = noCloseChipText(s);
            QVERIFY(!ntext.contains(t));
            ntext << t;
        }
        // ★ 关键：Released 的文案必须带"未确认"——不能让人读成"柜内已解除"
        QVERIFY(noCloseChipText(NoClose::Released).contains(QStringLiteral("未确认")));
    }

    // ---------------- 第二轮审计 K06 配置回填时机 ----------------
    // 原缺陷：m_cfgAnnounced / m_settingsSynced 都是**一次性 guard**，
    // 之后 2s 回读只更新 m_cfg、不更新页面显示的 m_settings →
    // 用户改参数被主板拒写/夹值后，页面长期显示那个没生效的请求值。
    // 但"每次都覆盖"也不行，会冲掉正在编辑的草稿。判据要同时防这两种错。
    void cfgRefreshGate()
    {
        using namespace cfg_sync;

        // ① 快照比较：整块逐字比，不能只看几个字段（点表会扩）
        const QVector<quint16> a{1,2,3};
        QVector<quint16> same{1,2,3};
        QVector<quint16> diff{1,2,4};
        QVector<quint16> longer{1,2,3,4};
        QVERIFY(!snapshotChanged(a, same));
        QVERIFY(snapshotChanged(a, diff));      // 末字变化也要发现
        QVERIFY(snapshotChanged(a, longer));    // 长度变化算变化
        QVERIFY(snapshotChanged(QVector<quint16>{}, a));

        // ② 正常可刷新：无草稿、无在途、内容变了
        QVERIFY(mayRefreshDisplay(false, false, true));
        // ③ 内容没变就不刷（避免每 2s 无谓 notify）
        QVERIFY(!mayRefreshDisplay(false, false, false));

        // ④ ★ 本条核心之一：有编辑草稿绝不覆盖（否则吃掉用户输入）
        QVERIFY(!mayRefreshDisplay(true, false, true));
        // ⑤ 有在途批次也要等（否则显示半截状态）
        QVERIFY(!mayRefreshDisplay(false, true, true));
        // 两者同时成立同样不刷
        QVERIFY(!mayRefreshDisplay(true, true, true));

        // ⑥ 批次失败必须走例外通道强制刷新 —— 即使草稿还脏
        //    （这是原文"批次失败后强制回读并回滚未确认项"的落点）
        QVERIFY(mustForceRefreshAfterFailure(true));
        QVERIFY(!mustForceRefreshAfterFailure(false));
        // 语义自洽：正常判据此时会挡掉，所以必须靠强制位突破
        QVERIFY(!mayRefreshDisplay(/*dirty*/true, false, true));
        QVERIFY(mustForceRefreshAfterFailure(true));

        // ⑦ 刷新后草稿基线要跟着换，否则"改回原值=不脏"会对比过期快照
        QVERIFY(shouldRebaseDraft(true));
        QVERIFY(!shouldRebaseDraft(false));

        // ⑧ ★ 2026-12-15 接线回归：接收端判据再对，发送端一次性 guard
        //   也会让整条链在首轮之后死掉。纯函数测不到接线，这里做源码级断言：
        //   applyConfigBlock 必须无条件 emit configApplied（不能再包
        //   `if (!m_cfgAnnounced)`），接收端门控才有用武之地。
        // tst_pure.cpp 位于 qt-app/tests/，源文件在 qt-app/src/backend/。
        const QString srcPath = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                                + QStringLiteral("/../src/backend/switchboard_model.cpp");
        QFile src(srcPath);
        QVERIFY2(src.open(QIODevice::ReadOnly), "无法读取 switchboard_model.cpp");
        const QByteArray body = src.readAll();
        const int fn = body.indexOf("void SwitchBoardModel::applyConfigBlock");
        QVERIFY(fn >= 0);
        const int nextFn = body.indexOf("\nvoid SwitchBoardModel::", fn + 10);
        const QByteArray func = body.mid(fn, nextFn > fn ? nextFn - fn : -1);
        // 去掉块注释/行注释再判，避免改动说明里的历史名词触发误报。
        QByteArray code;
        bool inBlock = false, inLine = false;
        for (int i = 0; i < func.size(); ++i) {
            const char c = func.at(i);
            const char n = (i + 1 < func.size()) ? func.at(i + 1) : '\0';
            if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
            if (inLine)  { if (c == '\n') { inLine = false; code += c; } continue; }
            if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
            if (c == '/' && n == '/') { inLine = true; ++i; continue; }
            code += c;
        }
        QVERIFY2(code.contains("emit configApplied("), "applyConfigBlock 未发 configApplied");
        QVERIFY2(!code.contains("m_cfgAnnounced"),
                 "configApplied 又被一次性 guard 包住（K06 接线回归）");

        // ⑨ ★ 2026-12-15 接线回归：即使 m_settings 每次都被纠正，参数页的
        //   Input.text 绑定在 onCompleted 的 refillInputs() 赋初值时已断 ——
        //   必须有"强制刷新"信号 + 前端 resetDraft() 才能把真值真正显示出来。
        //   缺任一端，K06 就只修好数据、修不好屏幕（用户仍看到旧请求值）。
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        QFile subsys(srcDir + QStringLiteral("/backend/subsystem_model.cpp"));
        QVERIFY2(subsys.open(QIODevice::ReadOnly), "无法读取 subsystem_model.cpp");
        QVERIFY2(subsys.readAll().contains("emit settingsForcedRefresh()"),
                 "syncSettingsFromConfig 未在强制刷新时发 settingsForcedRefresh");
        QFile page(srcDir + QStringLiteral("/qml/pages/ParamSettings.qml"));
        QVERIFY2(page.open(QIODevice::ReadOnly), "无法读取 ParamSettings.qml");
        const QByteArray qml = page.readAll();
        QVERIFY2(qml.contains("onSettingsForcedRefresh"),
                 "参数页没有接 settingsForcedRefresh（强制刷新到不了屏幕）");
        QVERIFY2(qml.contains("onSettingsChanged"),
                 "参数页没有接 settingsChanged（回填到不了屏幕）");
    }

    // ---------------- 第二轮审计 K18 照片发布顺序 ----------------
    // 原缺陷：照片先写到最终路径、后查重/写库 → 查重或 SQL 失败时留孤儿；
    // 文件名只到秒 → 同秒两次录入，第二次覆盖第一次的图，而库因 UNIQUE
    // 回滚、仍留着第一次的 embedding → 库图内容不一致。
    void photoPublishOrder()
    {
        using namespace photo_publish;

        // ① 只有走完 Renamed 才算发布完成
        QVERIFY(isPublished(Step::Renamed));
        QVERIFY(!isPublished(Step::TmpSaved));
        QVERIFY(!isPublished(Step::DbCommitted));
        QVERIFY(!isPublished(Step::DbFailed));
        QVERIFY(!isPublished(Step::TmpFailed));
        QVERIFY(!isPublished(Step::RenameFailed));

        // ② ★ 库写失败必须清临时文件（否则就是本条说的孤儿照片）
        QVERIFY(mustCleanupTmp(Step::DbFailed));
        // 临时文件压根没写成功 → 没有文件可清
        QVERIFY(!mustCleanupTmp(Step::TmpFailed));
        // ★ 改名失败时**不能**盲删：库已提交指向正式名，
        //   删掉临时名等于把唯一一份图像也弄没（这是刻意的不对称）
        QVERIFY(!mustCleanupTmp(Step::RenameFailed));
        // 已发布 → 临时名已随改名消失
        QVERIFY(!mustCleanupTmp(Step::Renamed));

        // ③ 三种失败都必须报错（不许静默）
        QVERIFY(mustReportError(Step::TmpFailed));
        QVERIFY(mustReportError(Step::DbFailed));
        // ★ 改名失败尤其要报：库记录已写入且指向不存在的正式名，
        //   用户若以为失败而重试，会堆出多条悬空记录
        QVERIFY(mustReportError(Step::RenameFailed));
        QVERIFY(!mustReportError(Step::Renamed));

        // ④ 可直接重试的只有"库还没改"的那两种
        QVERIFY(mayRetryDirectly(Step::TmpFailed));
        QVERIFY(mayRetryDirectly(Step::DbFailed));
        QVERIFY(!mayRetryDirectly(Step::RenameFailed));   // 库已改，不能盲目重试
        QVERIFY(!mayRetryDirectly(Step::Renamed));        // 已成功，无需重试

        // ⑤ 文件名唯一性：必须毫秒 + 序号，缺一个就可能撞名
        QVERIFY(fileNameIsUniqueByConstruction(true, true));
        QVERIFY(!fileNameIsUniqueByConstruction(true,  false));  // 只有毫秒仍可能撞（时钟精度）
        QVERIFY(!fileNameIsUniqueByConstruction(false, true));   // 只有序号跨进程会撞
        QVERIFY(!fileNameIsUniqueByConstruction(false, false));  // 原来的"只有秒"就是这种

        // ⑥ 判据自洽：能重试的必然报错；报错的不一定能重试
        for (Step s : {Step::TmpFailed, Step::DbFailed, Step::RenameFailed, Step::Renamed}) {
            if (mayRetryDirectly(s)) QVERIFY(mustReportError(s));
        }
    }

    // ---------------- 第二轮审计 K44 测点地址配对校验 ----------------
    // 原缺陷：pairWirelessPoint(index, hi.text || "0", lo.text || "0")
    // —— 空框被当成 0 成对下发；无权限、无确认、无在途态。
    // 空值绝不兜底成 0，是本条最核心的一条。
    void pointAddrValidation()
    {
        using namespace point_addr;

        // ① ★ 本条核心：空必须判 Empty，不能当 0
        QCOMPARE(int(checkPart(QString())),          int(Verdict::Empty));
        QCOMPARE(int(checkPart(QStringLiteral(""))), int(Verdict::Empty));
        QCOMPARE(int(checkPart(QStringLiteral("  "))), int(Verdict::Empty));
        quint16 addr = 0xFFFF;
        QCOMPARE(int(checkPair(QString(), QString(), &addr)), int(Verdict::Empty));
        QCOMPARE(int(checkPair(QStringLiteral("1"), QString(), &addr)), int(Verdict::Empty));
        QCOMPARE(int(checkPair(QString(), QStringLiteral("1"), &addr)), int(Verdict::Empty));
        QVERIFY(!mayEnableWrite(QString(), QStringLiteral("1")));
        QVERIFY(!mayEnableWrite(QStringLiteral("1"), QString()));

        // ② 格式：只认 1~4 位十六进制
        QCOMPARE(int(checkPart(QStringLiteral("A"))),   int(Verdict::Ok));
        QCOMPARE(int(checkPart(QStringLiteral("00ff"))), int(Verdict::Ok));
        QCOMPARE(int(checkPart(QStringLiteral("FFFF"))), int(Verdict::Ok));
        QCOMPARE(int(checkPart(QStringLiteral("G"))),    int(Verdict::BadFormat));
        QCOMPARE(int(checkPart(QStringLiteral("12G"))),  int(Verdict::BadFormat));
        QCOMPARE(int(checkPart(QStringLiteral("12345"))), int(Verdict::BadFormat)); // 5 位
        QCOMPARE(int(checkPart(QStringLiteral("-1"))),   int(Verdict::BadFormat));
        QCOMPARE(int(checkPart(QStringLiteral("1.0"))),  int(Verdict::BadFormat));

        // ③ 合成与保留地址
        QCOMPARE(int(checkPair(QStringLiteral("00"), QStringLiteral("07"), &addr)), int(Verdict::Ok));
        QCOMPARE(addr, quint16(0x0007));
        QCOMPARE(int(checkPair(QStringLiteral("1"), QStringLiteral("2"), &addr)), int(Verdict::Ok));
        QCOMPARE(addr, quint16(0x0102));
        // 0x0000 = 从站广播/保留 → 不许配对
        QCOMPARE(int(checkPair(QStringLiteral("0"), QStringLiteral("0"), &addr)),
                 int(Verdict::Reserved));
        QCOMPARE(int(checkPair(QStringLiteral("00"), QStringLiteral("0000"), &addr)),
                 int(Verdict::Reserved));
        QVERIFY(!mayEnableWrite(QStringLiteral("0"), QStringLiteral("0")));
        QCOMPARE(kReservedAddr, quint16(0x0000));

        // ④ 单侧为 0 是合法的（0x0007 的高字就是 0） —— 不要把"高字 0"当非法
        QVERIFY(mayEnableWrite(QStringLiteral("0"), QStringLiteral("7")));
        QVERIFY(mayEnableWrite(QStringLiteral("00"), QStringLiteral("07")));

        // ⑤ 中文原因必须可上屏、非空、且互不相同（只有 Ok 返回空串）
        QStringList texts;
        for (Verdict v : {Verdict::Empty, Verdict::BadFormat, Verdict::Reserved,
                          Verdict::Duplicate}) {
            const QString t = verdictText(v);
            QVERIFY(!t.isEmpty());
            QVERIFY2(!texts.contains(t), qPrintable(QStringLiteral("原因重复：") + t));
            texts << t;
        }
        QVERIFY(verdictText(Verdict::Ok).isEmpty());
        // Empty 的文案必须点明"不会被当成 0"（这正是原文的误导点）
        QVERIFY(verdictText(Verdict::Empty).contains(QStringLiteral("0")));
        QVERIFY(verdictText(Verdict::Reserved).contains(QStringLiteral("保留")));

        // ⑥ 解析工具本身：空串不得被当成"解析成功且值为 0"
        quint16 v = 0xABCD;
        QVERIFY(!parseHex16(QString(), &v));
        QCOMPARE(v, quint16(0xABCD));       // 失败时不得改动输出
        QVERIFY(!parseHex16(QString(), nullptr));
        QVERIFY(parseHex16(QStringLiteral("0"), &v));
        QCOMPARE(v, quint16(0));
    }

    // ---------------- 第二轮审计 K39 密码锁的墙钟钳位 ----------------
    // 密码锁截止时间落在 settings.ini 里（防"重启清锁"），但它存的是**墙钟**，
    // 而本机无 RTC、开机时间来自主板 DS1302。时钟前跳 → 锁到很远的未来
    // → "密码永远锁定、重启也解不开"；时钟后跳 → 锁提前失效绕过防爆破。
    void pwdLockClockGuard()
    {
        using namespace pwd_lock;
        const qint64 now = 1'700'000'000'000LL;      // 任意基准

        // ① 没锁：0 原样返回
        QCOMPARE(clampStoredLock(0, now), qint64(0));
        QVERIFY(!storedLockIsInsane(0, now));

        // ② 已过期：保持原值（后续判定自然放行，不必改写盘）
        const qint64 past = now - 5000;
        QCOMPARE(clampStoredLock(past, now), past);
        QVERIFY(!storedLockIsInsane(past, now));

        // ③ 合理范围内的锁：保持原值
        const qint64 soon = now + kLockMs;
        QCOMPARE(clampStoredLock(soon, now), soon);
        QVERIFY(!storedLockIsInsane(soon, now));

        // ④ ★ 本条核心：时钟前跳造成的"未来得离谱"必须钳住。
        //    模拟主板时钟错成 2035 年 → 盘上截止时间也在 2035 年。
        const qint64 year2035 = now + qint64(10) * 365 * 24 * 3600 * 1000;
        QVERIFY(storedLockIsInsane(year2035, now));
        const qint64 clamped = clampStoredLock(year2035, now);
        QCOMPARE(clamped, now + kLockMs);            // 钳成"再锁一个周期"
        // 钳后必须不再离谱
        QVERIFY(!storedLockIsInsane(clamped, now));
        // 且必须**仍处于锁定态**，不是直接放行 —— "刚失败 5 次"这件事确实发生过
        QVERIFY(clamped > now);

        // ⑤ 边界：恰好等于 kMaxFutureMs 不算离谱，多 1ms 就算
        QVERIFY(!storedLockIsInsane(now + kMaxFutureMs, now));
        QVERIFY(storedLockIsInsane(now + kMaxFutureMs + 1, now));

        // ⑥ 剩余秒数向上取整，且过期返回 0
        QCOMPARE(remainingSec(now + 60000, now), qint64(60));
        QCOMPARE(remainingSec(now + 1, now),     qint64(1));    // 不足 1 秒算 1 秒
        QCOMPARE(remainingSec(now, now),         qint64(0));
        QCOMPARE(remainingSec(now - 1, now),     qint64(0));
        QCOMPARE(remainingSec(0, now),           qint64(0));
        // 钳过的值算出来必须是有限秒数（不能溢出成天文数字）
        QVERIFY(remainingSec(clamped, now) <= kLockMs / 1000 + 1);

        // ⑦ 失败计数钳位：负数归 0，超阈值归 5
        QCOMPARE(clampFailCount(-3), 0);
        QCOMPARE(clampFailCount(0),  0);
        QCOMPARE(clampFailCount(3),  3);
        QCOMPARE(clampFailCount(5),  5);
        QCOMPARE(clampFailCount(999), kMaxFailCount);   // ini 被手改成天文数字
        // 常量自洽
        QVERIFY(kLockMs > 0);
        QVERIFY(kMaxFutureMs > kLockMs);   // 上界必须比单次锁时长宽松得多

        // ⑧ 启动恢复：墙钟剩余时长换算成单调截止时间，之后墙钟怎么跳都不影响它。
        const qint64 mono = 500000;
        const qint64 deadline = monoDeadlineFromStored(now + 30000, now, mono);
        QCOMPARE(deadline, mono + 30000);
        QCOMPARE(monoDeadlineFromStored(now, now, mono), qint64(0));
        QCOMPARE(monoDeadlineFromStored(now - 1, now, mono), qint64(0));
        QCOMPARE(remainingSec(deadline, mono + 1000), qint64(29));
        // 墙钟前跳/后跳 10 年：若把同一绝对截止时间改写到新墙钟，
        // 恢复出的单调 deadline 必须完全不变（剩余真实时长不因校时改变）。
        const qint64 jump = qint64(10) * 365 * 24 * 3600 * 1000;
        const qint64 forward = monoDeadlineFromStored(now + 30000 + jump, now + jump, mono);
        const qint64 back = monoDeadlineFromStored(now + 30000 - jump, now - jump, mono);
        QCOMPARE(forward, deadline);
        QCOMPARE(back, deadline);
        QCOMPARE(remainingSec(forward, mono + 1000), qint64(29));
        QCOMPARE(remainingSec(deadline, mono + 2000), qint64(28));
    }

    // ---------------- 第二轮审计 K03 排队写取消 ----------------
    // 原缺陷：屏侧超时只摘 Pending、落 Fail，而主站队列里那帧稍后仍会被
    // pump() 发出并执行 → 屏说失败、柜内动了；用户按"失败"重试就动两次。
    // 关键：已在途（已写进总线）不可撤销 —— 只能保持"执行状态未知"。
    void queuedWriteCancel()
    {
        using namespace queued_write;

        // ① 只有"在队列里、还没发出"才能撤销
        QVERIFY(canCancel(Stage::Queued));
        QVERIFY(!canCancel(Stage::InFlight));      // ★ 本条核心：在途不可撤
        QVERIFY(!canCancel(Stage::NotEnqueued));   // 本来就不在队列里
        QVERIFY(!canCancel(Stage::Settled));       // 已终态无需撤

        // ② 能否断言"柜内未执行"
        //    没进队列 → 当然没执行
        QVERIFY(canAssertNotExecuted(Stage::NotEnqueued, /*cancelOk*/false));
        //    队列里且撤销成功 → 没执行
        QVERIFY(canAssertNotExecuted(Stage::Queued, true));
        //    队列里但撤销失败（可能刚好被 pump 发出去了）→ 不能断言
        QVERIFY(!canAssertNotExecuted(Stage::Queued, false));
        // ★ 在途永远不能断言未执行（哪怕"cancelOk"传 true 也不行）
        QVERIFY(!canAssertNotExecuted(Stage::InFlight, true));
        QVERIFY(!canAssertNotExecuted(Stage::InFlight, false));

        // ③ 措辞与断言必须一致（两句在审计里对应完全不同的追责路径）
        QVERIFY(mayClaimNotSent(Stage::Queued, true));
        QVERIFY(!mayClaimNotSent(Stage::InFlight, true));
        const QString notSent = timeoutText(true,  QStringLiteral("X"));
        const QString unknown = timeoutText(false, QStringLiteral("X"));
        QVERIFY(notSent.contains(QStringLiteral("未发送")));
        QVERIFY(notSent.contains(QStringLiteral("柜内未执行")));
        QVERIFY(unknown.contains(QStringLiteral("执行状态未知")));
        QVERIFY(notSent != unknown);
        // 两句都不许把"未发送"和"未知"混在一句里（那正是原来的模糊）
        QVERIFY(!notSent.contains(QStringLiteral("未知")));

        // ④ 撤销成功仍要记 Fail（否则"按了没反应、审计也查不到"）
        QVERIFY(shouldStillAuditFail());

        // ⑤ 哪些阶段该被超时路径摘掉
        QVERIFY(shouldExpire(Stage::NotEnqueued));
        QVERIFY(shouldExpire(Stage::Queued));
        QVERIFY(shouldExpire(Stage::InFlight));
        QVERIFY(!shouldExpire(Stage::Settled));

        // ⑥ 判据自洽：能撤销的阶段必然能 expire
        for (Stage s : {Stage::NotEnqueued, Stage::Queued,
                         Stage::InFlight, Stage::Settled}) {
            if (canCancel(s)) QVERIFY(shouldExpire(s));
        }
    }

    // ---------------- 第二轮审计 K29 录像/抽帧产物有效性 ----------------
    // 原缺陷：只看"有字节/有帧"。finished 的 exitCode/ExitStatus 被直接丢弃，
    // 登记仅 exists && size>=1024；抽帧只看 NormalExit 不看 exitCode。
    // 于是 gst 被强杀/断流但留下 >1KB MP4 就被当正常录像。
    void recordingValidity()
    {
        using namespace rec_validity;

        // ① 正常退出 + 有 EOS → Valid
        QCOMPARE(int(judge(ExitKind::Normal, true, 500*1024, true)), int(Verdict::Valid));
        QVERIFY(shouldRegister(Verdict::Valid));
        QVERIFY(label(Verdict::Valid, ExitKind::Normal).isEmpty());   // 正常项不加噪

        // ② ★ 核心：正常退出但**没有 EOS** → 残缺（MP4 常常没 moov，放不出来）
        QCOMPARE(int(judge(ExitKind::Normal, true, 500*1024, false)), int(Verdict::Incomplete));
        QVERIFY(shouldRegister(Verdict::Incomplete));   // 残缺也要登记，否则现场看不到
        QVERIFY(label(Verdict::Incomplete, ExitKind::Normal).contains(QStringLiteral("EOS")));

        // ③ ★ 核心：非零退出/崩溃但有内容 → 残缺，**不是正常**
        QCOMPARE(int(judge(ExitKind::NonZeroExit, true, 500*1024, true)),
                 int(Verdict::Incomplete));
        QCOMPARE(int(judge(ExitKind::Crashed, true, 500*1024, true)),
                 int(Verdict::Incomplete));
        // 旧实现会把这两种都当 Valid（只看字节数）
        QVERIFY(label(Verdict::Incomplete, ExitKind::Crashed).contains(QStringLiteral("中断")));
        QVERIFY(label(Verdict::Incomplete, ExitKind::NonZeroExit).contains(QStringLiteral("非零")));

        // ④ 文件不存在 / 过小 / 起不来 → Invalid，不登记
        QCOMPARE(int(judge(ExitKind::Normal, false, 0, true)), int(Verdict::Invalid));
        QCOMPARE(int(judge(ExitKind::Normal, true, 1023, true)), int(Verdict::Invalid));
        QCOMPARE(int(judge(ExitKind::FailedToStart, true, 999999, true)),
                 int(Verdict::Invalid));
        QVERIFY(!shouldRegister(Verdict::Invalid));

        // ⑤ 边界：恰好 kMinBytes 算有效（与既有 1KB 口径一致）
        QCOMPARE(int(judge(ExitKind::Normal, true, kMinBytes, true)), int(Verdict::Valid));

        // ⑥ 抽帧：非零退出即使有帧也只能算"仅部分帧"
        QCOMPARE(int(judgeFrames(ExitKind::Normal, 5, 5)), int(Verdict::Valid));
        QCOMPARE(int(judgeFrames(ExitKind::Normal, 3, 5)), int(Verdict::Incomplete));
        // ★ 核心反例：旧实现只要 n>0 就 ok=true
        QCOMPARE(int(judgeFrames(ExitKind::NonZeroExit, 3, 5)), int(Verdict::Incomplete));
        QCOMPARE(int(judgeFrames(ExitKind::Crashed, 1, 0)), int(Verdict::Incomplete));
        QCOMPARE(int(judgeFrames(ExitKind::Normal, 0, 0)), int(Verdict::Invalid));
        QCOMPARE(int(judgeFrames(ExitKind::FailedToStart, 5, 5)), int(Verdict::Invalid));

        // ⑦ 抽帧文案必须点明"仅部分帧"，不能只说 ok
        QVERIFY(frameLabel(Verdict::Incomplete, 3, 5).contains(QStringLiteral("仅取得")));
        QVERIFY(frameLabel(Verdict::Invalid, 0, 0).contains(QStringLiteral("失败")));
        QVERIFY(frameLabel(Verdict::Valid, 5, 5).isEmpty());

        // ⑧ 判据自洽：Valid 必然 shouldRegister，且文案为空
        for (ExitKind k : {ExitKind::Normal, ExitKind::NonZeroExit,
                           ExitKind::Crashed, ExitKind::FailedToStart}) {
            const Verdict v = judge(k, true, 500*1024, true);
            if (v == Verdict::Valid) {
                QVERIFY(shouldRegister(v));
                QVERIFY(label(v, k).isEmpty());
            }
        }
    }

    // ---------------- 2026-12-14 分段录像文件名/时长（真板 P0） ----------------
    // 原缺陷：分段 location 里带 splitmuxsink 的段号占位符 `%02d`，却先塞进
    //   "... location=%1 max-size-time=%2 ..." 模板再 .arg()。Qt 的 arg() 认
    //   `%02` 为"第 2 个占位符"，把它替换成 max-size-time=60000000000，
    //   文件名变成 `<stem>_60000000000d.mp4`；段号占位符消失 → 每段写同一文件、
    //   后段覆盖前段，120 s 操作录像只剩末尾 3.5 s（应用还按墙钟报 120.0 s）。
    // 板上对照（同一路 IPC，6 s 一段、录 14 s）：
    //   带 %02d → 3 段 5.96/4.00/3.80 s；不带 → 1 个 3.736 s 的文件。
    void recordPipelineNaming()
    {
        using namespace media_pipeline;

        // ① 段号占位符必须原样保留
        QCOMPARE(segmentLocation(QStringLiteral("/data/record/操作录像_x_2.mp4")),
                 QStringLiteral("/data/record/操作录像_x_2_%02d.mp4"));
        // 没有扩展名 / 以点开头的隐藏名也不该把目录名当扩展名切掉
        QCOMPARE(segmentLocation(QStringLiteral("/data/record/noext")),
                 QStringLiteral("/data/record/noext_%02d.mp4"));
        QCOMPARE(segmentLocation(QStringLiteral("/data/record/.hidden")),
                 QStringLiteral("/data/record/.hidden_%02d.mp4"));

        // ② ★ 核心回归：分段 sink 里 %02d 必须活着，且 max-size-time 不能顶进文件名
        const QString sink = recordSink(QStringLiteral("/data/record/a_2_%02d.mp4"), 60);
        QVERIFY2(sink.contains(QStringLiteral("%02d")),
                 qPrintable(QStringLiteral("段号占位符被吃掉: ") + sink));
        QVERIFY2(!sink.contains(QStringLiteral("60000000000d")),
                 qPrintable(QStringLiteral("max-size-time 顶进了文件名: ") + sink));
        QCOMPARE(sink, QStringLiteral("splitmuxsink location=/data/record/a_2_%02d.mp4"
                                      " max-size-time=60000000000 muxer=mp4mux"));

        // ③ 关掉分段（DDCJ_REC_SEG_SEC=0）走单文件，路径里的 % 也不该被解析
        QCOMPARE(recordSink(QStringLiteral("/d/v.mp4"), 0),
                 QStringLiteral("mp4mux ! filesink location=/d/v.mp4"));
        QCOMPARE(recordSink(QStringLiteral("/d/%1.mp4"), 0),
                 QStringLiteral("mp4mux ! filesink location=/d/%1.mp4"));

        // ④ 段长换算：秒 → 纳秒
        QVERIFY(recordSink(QStringLiteral("/d/v_%02d.mp4"), 6)
                    .contains(QStringLiteral("max-size-time=6000000000")));
        QVERIFY(recordSink(QStringLiteral("/d/v_%02d.mp4"), 600)
                    .contains(QStringLiteral("max-size-time=600000000000")));

        // ⑤ mp4DurationMs：合成一个 moov/mvhd，读回真实时长
        auto be32 = [](quint32 v) {
            QByteArray b(4, '\0');
            for (int i = 0; i < 4; ++i) b[i] = char((v >> (24 - 8 * i)) & 0xFF);
            return b;
        };
        // ftyp（16 B）+ moov{ mvhd(version0, timescale=1000, duration=3500) }
        QByteArray mvhd;
        mvhd += be32(28);                      // box size = 8 + 20 内容
        mvhd += QByteArrayLiteral("mvhd");
        mvhd += QByteArrayLiteral("\0\0\0\0"); // version + flags
        mvhd += be32(0) + be32(0);             // creation + modification
        mvhd += be32(1000);                    // timescale
        mvhd += be32(3500);                    // duration = 3.5 s

        QByteArray mp4;
        mp4 += be32(16);                       // ftyp
        mp4 += QByteArrayLiteral("ftyp") + QByteArrayLiteral("isom") + be32(0);
        const qint32 moovSize = 8 + mvhd.size();
        mp4 += be32(quint32(moovSize)) + QByteArrayLiteral("moov") + mvhd;

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString p = dir.filePath(QStringLiteral("seg.mp4"));
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(mp4);
        }
        QCOMPARE(mp4DurationMs(p), qint64(3500));

        // ⑥ 认不出来时必须是 -1（调用方据此退回墙钟），不能返回 0 冒充"零长度录像"
        QCOMPARE(mp4DurationMs(dir.filePath(QStringLiteral("nope.mp4"))), qint64(-1));
        {
            QFile f(dir.filePath(QStringLiteral("garbage.mp4")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(64, 'x'));
        }
        QCOMPARE(mp4DurationMs(dir.filePath(QStringLiteral("garbage.mp4"))), qint64(-1));
        // 有 ftyp 但无 moov（正是"没写 moov 的坏 mp4"）
        {
            QFile f(dir.filePath(QStringLiteral("nomoov.mp4")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(be32(16) + QByteArrayLiteral("ftyp") + QByteArrayLiteral("isom") + be32(0));
        }
        QCOMPARE(mp4DurationMs(dir.filePath(QStringLiteral("nomoov.mp4"))), qint64(-1));

        // ⑦ 真实布局：gst mp4mux 把 moov 写在**文件尾**，前面是几十 MB 的 mdat。
        //   单段 60 s≈几十 MB，只读开头必然找不到 moov —— 必须能走尾段扫。
        QByteArray bigMp4;
        bigMp4 += be32(16) + QByteArrayLiteral("ftyp") + QByteArrayLiteral("isom") + be32(0);
        const qint64 fillerLen = 1200 * 1024;            // 1.2 MB，超过头段 1 MB 上限
        bigMp4 += be32(quint32(8 + fillerLen)) + QByteArrayLiteral("mdat");
        bigMp4 += QByteArray(int(fillerLen), '\0');
        QByteArray mvhd2;
        mvhd2 += be32(28) + QByteArrayLiteral("mvhd");
        mvhd2 += QByteArrayLiteral("\0\0\0\0");
        mvhd2 += be32(0) + be32(0);
        mvhd2 += be32(1000) + be32(60000);               // 60 s
        bigMp4 += be32(quint32(8 + mvhd2.size())) + QByteArrayLiteral("moov") + mvhd2;

        const QString big = dir.filePath(QStringLiteral("tail_moov.mp4"));
        {
            QFile f(big);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bigMp4);
        }
        QCOMPARE(mp4DurationMs(big), qint64(60000));
    }

    // ---------------- 2026-12-14 柜内异常：AI 任务表 / 子码流 / 取帧规格 ----------------
    void aiCfgJobsAndCapture()
    {
        using namespace ai_cfg;

        // ① 主码流 → 子码流：只认 `_stream=0`
        const QString main =
            QStringLiteral("rtsp://192.168.1.20:554/user=admin_password=tlJwpbo6"
                           "_channel=0_stream=0&onvif=0.sdp?real_stream");
        QCOMPARE(substreamUrl(main),
                 QStringLiteral("rtsp://192.168.1.20:554/user=admin_password=tlJwpbo6"
                                "_channel=0_stream=1&onvif=0.sdp?real_stream"));
        QVERIFY(substreamUrl(QStringLiteral("rtsp://h/live")).isEmpty());          // 无 _stream=
        QVERIFY(substreamUrl(QStringLiteral("rtsp://h/x_stream=1")).isEmpty());    // 已是子码流
        QVERIFY(substreamUrl(QStringLiteral("rtsp://h/x_stream=")).isEmpty());     // 空档位
        QVERIFY(substreamUrl(QString()).isEmpty());

        // ② 缺省任务表 = 改造前行为（face/helmet 同源、柜内全关）
        QHash<QString, QString> env;
        env.insert(QStringLiteral("DDCJ_AI_SOURCE"), QStringLiteral("/dev/video0"));
        const QVector<JobSpec> def = parseJobs(env);
        QCOMPARE(def.size(), 4);
        QVERIFY(def.at(0).enabled && def.at(1).enabled);
        QCOMPARE(def.at(0).source, QStringLiteral("/dev/video0"));
        QCOMPARE(def.at(1).source, QStringLiteral("/dev/video0"));
        QVERIFY(!def.at(2).enabled && !def.at(3).enabled);
        QVERIFY(!def.at(2).sub);            // 缺省不走子码流，行为不变

        // ③ 显式配置：柜内两路走子码流，周期由 DDCJ_CABINET_SEC 决定
        QHash<QString, QString> env3;
        env3.insert(QStringLiteral("DDCJ_AI_JOBS"),
                    QStringLiteral("face=/dev/video0,helmet=/dev/video0,"
                                   "cabinet1=ipc1:sub,cabinet2=ipc2:sub"));
        env3.insert(QStringLiteral("DDCJ_CABINET_SEC"), QStringLiteral("10"));
        QStringList problems;
        const QVector<JobSpec> j3 = parseJobs(env3, &problems);
        QVERIFY(problems.isEmpty());
        bool faceOn = false, cab1On = false, cab1Sub = false, cab2On = false;
        int cab1Period = 0;
        for (const JobSpec& j : j3) {
            if (j.job == AiJob::Face)   faceOn = j.enabled;
            if (j.job == AiJob::CabinetCh1) { cab1On = j.enabled; cab1Sub = j.sub;
                                              cab1Period = j.periodMs; }
            if (j.job == AiJob::CabinetCh2) cab2On = j.enabled;
        }
        QVERIFY(faceOn);
        QVERIFY(cab1On && cab2On);
        QVERIFY(cab1Sub);                    // `:sub` 后缀被识别
        QCOMPARE(cab1Period, 10000);         // 10 s → 10000 ms

        // ④ 周期下限保护：<5 s 夹到 5 s
        QHash<QString, QString> envP;
        envP.insert(QStringLiteral("DDCJ_AI_JOBS"), QStringLiteral("cabinet1=ipc1:sub"));
        envP.insert(QStringLiteral("DDCJ_CABINET_SEC"), QStringLiteral("1"));
        for (const JobSpec& j : parseJobs(envP))
            if (j.job == AiJob::CabinetCh1) QCOMPARE(j.periodMs, 5000);

        // ⑤ 非法条目：进 problems、不拖累其它条目、不抛错
        QHash<QString, QString> env4;
        env4.insert(QStringLiteral("DDCJ_AI_JOBS"),
                    QStringLiteral("nope=x,face,cabinet1="));
        QStringList p4;
        const QVector<JobSpec> j4 = parseJobs(env4, &p4);
        QCOMPARE(p4.size(), 3);
        for (const JobSpec& j : j4) QVERIFY(!j.enabled);   // 显式配置里没写成功的都不启用

        // ⑥ 取帧规格：不设 = 保持既有 640 宽行为
        QHash<QString, QString> e;
        const CaptureSpec s0 = parseCaptureSpec(e, 1);
        QCOMPARE(s0.size, QSize(0, 0));
        QVERIFY(s0.roi.isNull());

        e.insert(QStringLiteral("DDCJ_AI_CAPTURE_W"), QStringLiteral("1280"));
        e.insert(QStringLiteral("DDCJ_AI_CAPTURE_H"), QStringLiteral("720"));
        QCOMPARE(parseCaptureSpec(e, 1).size, QSize(1280, 720));

        e.insert(QStringLiteral("DDCJ_AI_ROI_CH1"), QStringLiteral("0.1,0.2,0.5,0.5"));
        const QRectF roi = parseCaptureSpec(e, 1).roi;
        QVERIFY(qAbs(roi.x() - 0.1) < 1e-6 && qAbs(roi.width() - 0.5) < 1e-6);
        QVERIFY(parseCaptureSpec(e, 2).roi.isNull());      // 只对配置的通道生效

        e.insert(QStringLiteral("DDCJ_AI_ROI_CH1"), QStringLiteral("0.8,0.9,0.5,0.5"));
        const QRectF clamped = parseCaptureSpec(e, 1).roi;  // 越界要夹到 1.0
        QVERIFY(qAbs(clamped.width() - 0.2) < 1e-6);
        QVERIFY(qAbs(clamped.height() - 0.1) < 1e-6);

        e.insert(QStringLiteral("DDCJ_AI_ROI_CH1"), QStringLiteral("bad"));
        QVERIFY(parseCaptureSpec(e, 1).roi.isNull());

        // ⑦ ★ 审计修复 A3：任务实际源解析（人脸/安全帽/legacy 统一入口）
        {
            // 显式 DDCJ_AI_JOBS 下 face=/dev/video0 必须生效，即使 DDCJ_AI_SOURCE=ipc1
            QHash<QString, QString> je;
            je.insert(QStringLiteral("DDCJ_AI_SOURCE"), QStringLiteral("ipc1"));
            je.insert(QStringLiteral("DDCJ_AI_JOBS"),
                      QStringLiteral("face=/dev/video0,helmet=/dev/video0,"
                                     "cabinet1=ipc1:sub,cabinet2=ipc2:sub"));
            je.insert(QStringLiteral("DDCJ_IPC1_URL"),
                      QStringLiteral("rtsp://h/live_stream=0"));
            je.insert(QStringLiteral("DDCJ_IPC2_URL"),
                      QStringLiteral("rtsp://h2/live_stream=0"));
            QCOMPARE(resolvedJobSource(je, AiJob::Face), QStringLiteral("/dev/video0"));
            QCOMPARE(resolvedJobSource(je, AiJob::Helmet), QStringLiteral("/dev/video0"));
            QCOMPARE(resolvedJobSource(je, AiJob::CabinetCh1),
                     QStringLiteral("rtsp://h/live_stream=1"));
            QCOMPARE(resolvedJobSource(je, AiJob::CabinetCh2),
                     QStringLiteral("rtsp://h2/live_stream=1"));

            // 未设置 DDCJ_AI_JOBS（缺省行为）：face/helmet 取 DDCJ_AI_SOURCE；
            // ipc 别名展开成对应 RTSP 地址。
            QHash<QString, QString> je2;
            je2.insert(QStringLiteral("DDCJ_AI_SOURCE"), QStringLiteral("ipc2"));
            je2.insert(QStringLiteral("DDCJ_IPC2_URL"), QStringLiteral("rtsp://h2/main"));
            QCOMPARE(resolvedJobSource(je2, AiJob::Face), QStringLiteral("rtsp://h2/main"));
            QCOMPARE(resolvedJobSource(je2, AiJob::Helmet), QStringLiteral("rtsp://h2/main"));

            // 空源规范化 → ipc1 → 取 DDCJ_IPC1_URL
            QHash<QString, QString> je3;
            je3.insert(QStringLiteral("DDCJ_IPC1_URL"), QStringLiteral("rtsp://h1/main"));
            QCOMPARE(resolvedJobSource(je3, AiJob::Face), QStringLiteral("rtsp://h1/main"));
        }
    }

    // ---------------- 审计修复 A3：人脸/安全帽源统一按 Face 任务源 ----------------
    void aiFaceJobSourceUnified()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        auto readCode = [&srcDir](const QString& rel) {
            QFile f(srcDir + rel);
            if (!f.open(QIODevice::ReadOnly)) return QByteArray();
            return f.readAll();
        };
        auto strip = [](const QByteArray& func) {
            QByteArray code;
            bool inBlock = false, inLine = false;
            for (int i = 0; i < func.size(); ++i) {
                const char c = func.at(i);
                const char n = (i + 1 < func.size()) ? func.at(i + 1) : '\0';
                if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
                if (inLine)  { if (c == '\n') { inLine = false; code += c; } continue; }
                if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
                if (c == '/' && n == '/') { inLine = true; ++i; continue; }
                code += c;
            }
            return code;
        };

        const QByteArray inf = strip(readCode(QStringLiteral("/backend/inference_manager.cpp")));
        const QByteArray face = strip(readCode(QStringLiteral("/backend/face_service.cpp")));
        const QByteArray fs = strip(readCode(QStringLiteral("/backend/ai_framesource.cpp")));
        QVERIFY(!inf.isEmpty() && !face.isEmpty() && !fs.isEmpty());

        // ① 门控与实际取帧同用 faceSrc；不再用无参 hasReusableFrame() 或裸环境变量
        QVERIFY2(inf.contains("hasReusableFrameFor(faceSrc)"), "推理门控未按 Face 任务源判定");
        QVERIFY2(!inf.contains("AiVision::hasReusableFrame()"), "推理门控仍读无参 hasReusableFrame()");
        QVERIFY2(!inf.contains("qEnvironmentVariable(\"DDCJ_AI_SOURCE\")"),
                 "inference_manager 仍直读 DDCJ_AI_SOURCE");

        // ② 人脸授权取帧与预热改用 Face 任务源 API
        QVERIFY2(face.contains("sourceForJob(ai_cfg::AiJob::Face)"), "人脸取帧未按 Face 任务源");
        QVERIFY2(!face.contains("qEnvironmentVariable(\"DDCJ_AI_SOURCE\")"),
                 "face_service 仍直读 DDCJ_AI_SOURCE");
        QVERIFY2(!face.contains("AiVision::hasReusableFrame()"),
                 "face_service 仍用无参 hasReusableFrame()");

        // ③ legacy 入口的源也改走 Face 任务源
        QVERIFY2(fs.contains("AiVision::sourceForJob(ai_cfg::AiJob::Face)"),
                 "ai_framesource legacy 入口未使用 Face 任务源");
    }

    // ---------------- 2026-12-14 柜内异常粗筛（网格差分 + 防抖） ----------------
    void cabinetWatchDiffAndJudge()
    {
        using namespace cabinet_watch;

        auto makeGrid = [](float v) {
            Grid g;
            g.v = QVector<float>(g.cols * g.rows, v);
            return g;
        };

        // ① 同图差分 = 0
        Grid base = makeGrid(0.5f);
        DiffResult same = compare(base, base);
        QVERIFY(qAbs(same.changedRatio) < 1e-6);
        QVERIFY(qAbs(same.globalShift) < 1e-6);
        QCOMPARE(same.maxRegionCells, 0);
        QVERIFY(same.regions.isEmpty());

        // ② 局部强变化：相邻 2 格 +0.5 → 连通块 2 格、差值 0.5
        Grid spot = base;
        spot.v[0 * spot.cols + 0] = 1.0f;
        spot.v[0 * spot.cols + 1] = 1.0f;
        DiffResult d = compare(spot, base);
        QCOMPARE(d.maxRegionCells, 2);
        QVERIFY(d.maxRegionDiff > 0.4f);
        QCOMPARE(d.regions.size(), 1);
        QVERIFY(qAbs(d.regions.at(0).x()) < 1e-6);
        QVERIFY(qAbs(d.regions.at(0).width() - 2.0 / base.cols) < 1e-6);

        // ③ 判定：连续 streakNeed 次才报异常；上升沿要给出 alarmNow
        JudgeState st;
        JudgeCfg cfg;
        bool alarm = false;
        QCOMPARE(int(judge(st, d, cfg, 1000, &alarm)), int(Verdict::Unknown));  // 第 1 次攒计数
        QVERIFY(!alarm);
        // 攒计数期间要有可读原因（否则界面只显示"未知"，运维不知道在等什么）
        QVERIFY(st.why.contains(QStringLiteral("累计确认")));
        QCOMPARE(int(judge(st, d, cfg, 2000, &alarm)), int(Verdict::Abnormal));
        QVERIFY(alarm);
        // 冷却期内继续异常：不重复上报
        QCOMPARE(int(judge(st, d, cfg, 3000, &alarm)), int(Verdict::Abnormal));
        QVERIFY(!alarm);
        // 冷却到期后仍在异常：再报一次（提醒值班，但不刷屏）
        QCOMPARE(int(judge(st, d, cfg, 2000 + cfg.cooldownMs + 1, &alarm)),
                 int(Verdict::Abnormal));
        QVERIFY(alarm);

        // ④ 恢复要连续 clearNeed 次平静
        JudgeState st2;
        st2.v = Verdict::Abnormal;
        DiffResult quiet = compare(base, base);
        QCOMPARE(int(judge(st2, quiet, cfg, 10)), int(Verdict::Abnormal));
        QCOMPARE(int(judge(st2, quiet, cfg, 20)), int(Verdict::Abnormal));
        QCOMPARE(int(judge(st2, quiet, cfg, 30)), int(Verdict::Ok));

        // ⑤ 整体亮度平移（补光/曝光）→ 必须是"未知"，不能误报异常
        Grid bright = makeGrid(0.5f + 0.3f);
        DiffResult shift = compare(bright, base);
        QVERIFY(shift.globalShift > cfg.shiftMax);
        JudgeState st3;
        QCOMPARE(int(judge(st3, shift, cfg, 100)), int(Verdict::Unknown));
        QVERIFY(st3.why.contains(QStringLiteral("亮度")));

        // ⑥ 非法网格（尺寸不一致）不产生假结论
        Grid bad;
        bad.cols = 8; bad.rows = 8; bad.v = QVector<float>(64, 0.0f);
        DiffResult none = compare(bad, base);
        QVERIFY(qAbs(none.changedRatio) < 1e-6);
        QVERIFY(none.regions.isEmpty());
    }

    // ---------------- 2026-12-14 柜内位置信号自洽性 ----------------
    void cabinetPositionAnomalies()
    {
        using namespace cabinet_status;

        // ① 合位 + 分位 同时为真 → 必须报出来（辅助触点接错/粘连）
        const QVector<Anomaly> a1 = anomalies(fromBits(true, true, false, false, false, false));
        QCOMPARE(a1.size(), 1);
        QCOMPARE(a1.at(0).code, QStringLiteral("pos_closed_and_open"));

        // ② 接地 + 工作位 同时为真 → 手车/刀闸矛盾
        const QVector<Anomaly> a2 = anomalies(fromBits(false, true, false, true, true, false));
        QCOMPARE(a2.size(), 1);
        QCOMPARE(a2.at(0).code, QStringLiteral("pos_earth_and_work"));

        // ③ 正常单一位置不误报
        QVERIFY(anomalies(fromBits(true, false, false, false, false, false)).isEmpty());
        QVERIFY(anomalies(fromBits(false, true, false, false, false, true)).isEmpty());

        // ④ 全 0 = "没读到"，不能当成"全都分位"，也不能报警
        const Positions none = fromBits(false, false, false, false, false, false);
        QVERIFY(!hasAnyKnown(none));
        QVERIFY(anomalies(none).isEmpty());
        QVERIFY(describe(none).contains(QStringLiteral("未知")));

        // ⑤ 描述文案
        QVERIFY(describe(fromBits(true, false, false, false, false, true))
                    .contains(QStringLiteral("合位")));
    }

    // ---------------- 第二轮审计 K28 活动会话路径契约 ----------------
    // 原缺陷：删盘/配额/扫描都不知道 m_rec；而手动删除用 <stem>.mp4 去和
    // 实际 <stem>_00.mp4 比对 —— 分段保护**必然失配**，正在录的段能被删掉。
    void recSessionPathContract()
    {
        using namespace rec_session;

        // ① baseOf 归一
        QCOMPARE(baseOf(QStringLiteral("/data/record/rec_通道1.mp4")),
                 QStringLiteral("/data/record/rec_通道1"));
        QCOMPARE(baseOf(QStringLiteral("/data/record/rec_通道1")),
                 QStringLiteral("/data/record/rec_通道1"));   // 无扩展名原样
        // 目录名里的点不能被当扩展名
        QCOMPARE(baseOf(QStringLiteral("/data/rec.v2/rec_通道1")),
                 QStringLiteral("/data/rec.v2/rec_通道1"));

        const QString base = QStringLiteral("/data/record/rec_通道1");

        // ② 单文件会话：完全相同才算
        QVERIFY(fileBelongsToSession(QStringLiteral("/data/record/rec_通道1.mp4"), base));
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/rec_通道2.mp4"), base));

        // ③ ★ 本条核心：分段会话必须命中（旧实现精确比对会漏掉这些）
        QVERIFY(fileBelongsToSession(QStringLiteral("/data/record/rec_通道1_00.mp4"), base));
        QVERIFY(fileBelongsToSession(QStringLiteral("/data/record/rec_通道1_01.mp4"), base));
        QVERIFY(fileBelongsToSession(QStringLiteral("/data/record/rec_通道1_12.mp4"), base));

        // ④ ★ 关键边界：不能只做前缀匹配，否则 rec_通道12 会被当成 rec_通道1
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/rec_通道12_00.mp4"), base));
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/rec_通道12.mp4"), base));
        // 下划线后必须全是数字
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/rec_通道1_aa.mp4"), base));
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/rec_通道1_.mp4"), base));
        // 空 base 不保护任何东西（防止调用方传空导致"全都保护"或"全都不保护"）
        QVERIFY(!fileBelongsToSession(QStringLiteral("/data/record/x.mp4"), QString()));

        // ⑤ 多会话汇总判定
        const QStringList live{base, QStringLiteral("/data/record/rec_通道2")};
        QVERIFY(isProtectedByActiveSession(QStringLiteral("/data/record/rec_通道2_00.mp4"), live));
        QVERIFY(!isProtectedByActiveSession(QStringLiteral("/data/record/old_00.mp4"), live));
        // 空列表 → 一个都不保护（未在录制时删旧文件是正常的）
        QVERIFY(!isProtectedByActiveSession(QStringLiteral("/data/record/rec_通道1_00.mp4"),
                                           QStringList()));

        // ⑥ mayTouch 门禁 + 人话原因
        QString why;
        QVERIFY(!mayTouch(QStringLiteral("/data/record/rec_通道1_00.mp4"), live, &why));
        QVERIFY(!why.isEmpty());
        QVERIFY(why.contains(QStringLiteral("正在进行的录像")));
        QVERIFY(mayTouch(QStringLiteral("/data/record/old_00.mp4"), live, &why));
        QVERIFY(why.isEmpty());

        // ⑦ 判据自洽：isProtected 为真的文件，mayTouch 必然拒绝
        for (const QString& f : {QStringLiteral("/data/record/rec_通道1.mp4"),
                                 QStringLiteral("/data/record/rec_通道2_05.mp4"),
                                 QStringLiteral("/data/record/old.mp4")}) {
            const bool prot = isProtectedByActiveSession(f, live);
            QCOMPARE(mayTouch(f, live, nullptr), !prot);
        }
    }

    // ---------------- 第二轮审计 K27 静默无帧 ----------------
    // 原缺陷：收到首帧就把 m_waitSince 归 0，而"15 秒无画面→重建"依赖
    // m_waitSince>0 → 首帧之后 IPC 静默不推帧时**永不重建、永显示旧图**，
    // 且画面上看不出是旧图（这是最误导人的一点）。
    void frameWatchSilence()
    {
        using namespace frame_watch;

        // 判据只接收单调帧龄，不接收 live/墙钟：旧实现用 live 判断静默，
        // 但无帧 1 秒 live 就变 false，导致 20 秒重建永远不触发。
        QVERIFY(shouldReportFirstFrameTimeout(false, 16000));
        QVERIFY(!shouldReportFirstFrameTimeout(false, 14000));
        QVERIFY(!shouldReportFirstFrameTimeout(true, 99000));
        QVERIFY(!shouldReportFirstFrameTimeout(false, -1));

        QVERIFY(shouldReportSilentGap(true, 21000));
        QVERIFY(!shouldReportSilentGap(true, 19000));
        QVERIFY(!shouldReportSilentGap(false, 60000));
        QVERIFY(!shouldReportSilentGap(true, -1));
        QVERIFY(!(shouldReportFirstFrameTimeout(true, 99000)
                  && shouldReportSilentGap(true, 99000)));

        // AI/抓图/预览共用：超过 20 秒一律不得复用，边界 20 秒仍可用。
        QVERIFY(mayReuseFrame(true, 0));
        QVERIFY(mayReuseFrame(true, kMaxFrameAgeMs));
        QVERIFY(!mayReuseFrame(true, kMaxFrameAgeMs + 1));
        QVERIFY(!mayReuseFrame(false, 0));
        QVERIFY(!mayReuseFrame(true, -1));
        QCOMPARE(checkedFrameAge(false, 0), qint64(-1));
        QCOMPARE(checkedFrameAge(true, -1), qint64(-1));
        QCOMPARE(checkedFrameAge(true, 3000), qint64(3000));

        QVERIFY(kSilentTimeoutSec > kFirstFrameTimeoutSec);
        QVERIFY(kStaleHintSec < kSilentTimeoutSec);
        QVERIFY(shouldShowStaleHint(true, 9000));
        QVERIFY(!shouldShowStaleHint(true, 7000));
        QVERIFY(!shouldShowStaleHint(false, 9000));

        // 全时序自洽：无帧不能复用；超龄不能复用且必须报告静默。
        for (qint64 age : {qint64(-1), qint64(0), qint64(5000), qint64(16000),
                           qint64(20000), qint64(20001), qint64(99000)}) {
            const bool has = age >= 0;
            QCOMPARE(mayReuseFrame(has, age), has && age <= kMaxFrameAgeMs);
            if (shouldReportSilentGap(has, age))
                QVERIFY(!mayReuseFrame(has, age));
        }
    }

    static auth_session::Result authResult(auth_session::Generation generation,
                                           const char* name, const char* role, qint64 frameAtMs)
    {
        auth_session::Result r;
        r.generation = generation; r.ok = true;
        r.identity.valid = true; r.identity.name = name; r.identity.role = role;
        r.identity.frameAtMs = frameAtMs;
        return r;
    }

    void faceStoreWriteGate()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        FaceStore fs(dir.filePath(QStringLiteral("face-gate.db")));
        QString err;
        QVERIFY2(fs.open(&err), qPrintable(err));
        QVector<float> v(FaceStore::kDim, 0.0f); v[0] = 1.0f;
        QVERIFY(!fs.enroll(QStringLiteral("未授权"), QStringLiteral("admin"),
                           QStringLiteral("a.jpg"), v, QString(), QString(), &err));
        QVERIFY(!fs.enroll(QStringLiteral("运维"), QStringLiteral("admin"),
                           QStringLiteral("b.jpg"), v, QStringLiteral("小李"), QStringLiteral("operator"), &err));
        QVERIFY(!fs.enroll(QStringLiteral("未知角色"), QStringLiteral("root"),
                           QStringLiteral("c.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err));
        QCOMPARE(fs.personCount(), 0);
        QVERIFY2(fs.enroll(QStringLiteral("管理员"), QStringLiteral("admin"),
                           QStringLiteral("ok.jpg"), v, QStringLiteral("管理员"), QStringLiteral("admin"), &err),
                 qPrintable(err));
        QCOMPARE(fs.personCount(), 1);
        QCOMPARE(int(fs.removePerson(QStringLiteral("管理员"), QString(), QString(), &err)),
                 int(FaceStore::RemoveResult::SqlError));
        QCOMPARE(fs.personCount(), 1); // 拒绝删除不能改变库
        QVERIFY(fs.setRole(QStringLiteral("管理员"), QStringLiteral("operator"),
                           QStringLiteral("管理员"), QStringLiteral("admin"), &err));
        QCOMPARE(fs.loadAll().first().role, QStringLiteral("operator"));
        QVERIFY(!fs.setRole(QStringLiteral("管理员"), QStringLiteral("root"),
                            QStringLiteral("管理员"), QStringLiteral("admin"), &err));
    }

    // K08/K15/K16：逐动作角色矩阵与一次性身份快照。
    void authRoleMatrixAndSnapshot()
    {
        using auth_session::Authority;
        const char* actions[] = {"noClose_on", "noClose_off", "listing_on", "listing_off",
                                 "remoteTrip", "selfcheck", "faceEnroll", "faceRemove",
                                 "faceSetRole", "unknown_action"};
        for (const char* action : actions) {
            for (const char* role : {"admin", "operator", "", "root"}) {
                Authority a;
                const qint64 t = 100000;
                const auto g = a.open(action, t);
                const auto r = authResult(g, "测试人员", role, t);
                QVERIFY(a.accept(g, r, t));
                const bool selfcheck = QByteArray(action) == "selfcheck";
                const bool adminOnly = QByteArray(action) != "selfcheck"
                    && QByteArray(action) != "unknown_action";
                const bool allowed = QByteArray(action) != "unknown_action"
                    && (QByteArray(role) == "admin"
                        || (QByteArray(role) == "operator" && selfcheck));
                const auto token = a.issue("face", t);
                QCOMPARE(token != 0, allowed);
                if (!allowed) continue;
                auth_session::Identity snapshot;
                std::string denial;
                QVERIFY(a.consume(action, token, t + 1, nullptr, &snapshot, &denial));
                QVERIFY(denial.empty());
                QCOMPARE(snapshot.name, std::string("测试人员"));
                QCOMPARE(snapshot.role, std::string(role));
                QVERIFY(!a.consume(action, token, t + 1)); // 一次性
            }
        }
        Authority password;
        const auto gp = password.open("remoteTrip", 200000);
        QVERIFY(password.issue("password", 200000) != 0); // 无需人脸结果
        auth_session::Identity admin;
        std::string method;
        QVERIFY(password.consume("remoteTrip", 1, 200001, &method, &admin));
        QCOMPARE(method, std::string("password"));
        QCOMPARE(admin.role, std::string("admin"));
        QVERIFY(!admin.name.empty());
    }

    void authWriteGateAndLifetime()
    {
        using auth_session::Authority;
        Authority a;
        qint64 t = 300000;
        const auto g = a.open("faceEnroll", t);
        QVERIFY(a.accept(g, authResult(g, "管理员", "admin", t), t));
        const auto token = a.issue("face", t);
        QVERIFY(token != 0);
        std::string denial;
        QVERIFY(!a.consume("listing_on", token, t + 1, nullptr, nullptr, &denial));
        QVERIFY(!denial.empty()); // 跨动作拒绝必须有明确原因
        // 跨动作不清句柄，原动作仍可在有效期内消费。
        auth_session::Identity identity;
        QVERIFY(a.consume("faceEnroll", token, t + 2, nullptr, &identity));
        QCOMPARE(identity.name, std::string("管理员"));
        QVERIFY(!a.consume("faceEnroll", token, t + 2)); // 重复

        const auto go = a.open("remoteTrip", t + 10);
        QVERIFY(a.accept(go, authResult(go, "运维", "operator", t + 10), t + 10));
        QCOMPARE(a.issue("face", t + 10), auth_session::Token{0}); // 写门禁
        const auto gs = a.open("selfcheck", t + 20);
        QVERIFY(a.accept(gs, authResult(gs, "运维", "operator", t + 20), t + 20));
        const auto ts = a.issue("face", t + 20);
        QVERIFY(ts != 0);
        QVERIFY(!a.consume("selfcheck", ts, t + 20 + Authority::kTokenTtlMs + 1));
    }

    // K08：A 打开→关闭→B 打开→A 迟回，B 绝不能被旧结果授权。
    void authSessionGeneration()
    {
        using auth_session::Authority;
        Authority a;
        const qint64 t = 100000;
        const auto ga = a.open("listing_on", t);
        auth_session::Result ra;
        ra.generation = ga; ra.ok = true;
        ra.identity.valid = true; ra.identity.name = "张三"; ra.identity.role = "admin";
        ra.identity.frameAtMs = t;
        QVERIFY(a.accept(ga, ra, t));
        const auto token = a.issue("face", t);
        QVERIFY(token != 0);

        const auto gb = a.open("noClose_on", t + 10); // 新动作使 A 的句柄也失效
        QVERIFY(gb != ga);
        QVERIFY(!a.accept(ga, ra, t + 10));
        QVERIFY(!a.consume("listing_on", token, t + 10));
        std::string method;
        QVERIFY(!a.consume("noClose_on", token, t + 10, &method));

        auth_session::Result rb;
        rb.generation = gb; rb.ok = true;
        rb.identity.valid = true; rb.identity.name = "李四"; rb.identity.role = "admin";
        rb.identity.frameAtMs = t + 10;
        QVERIFY(a.accept(gb, rb, t + 20));
        const auto tb = a.issue("face", t + 20);
        QVERIFY(tb != 0);
        QVERIFY(a.consume("noClose_on", tb, t + 30, &method));
        QVERIFY(method == "face");
        QVERIFY(!a.consume("noClose_on", tb, t + 30, &method)); // 一次性

        // 关闭只作废识别结果；成功签发的句柄仍可由 accepted 同步消费。
        const auto gc = a.open("selfcheck", t + 100);
        auth_session::Result rc;
        rc.generation = gc; rc.ok = true; rc.identity.valid = true;
        rc.identity.name = "王五"; rc.identity.role = "admin"; rc.identity.frameAtMs = t + 100;
        QVERIFY(a.accept(gc, rc, t + 100));
        const auto tc = a.issue("face", t + 100);
        a.invalidate();
        QVERIFY(!a.hasFreshIdentity(t + 100));
        QVERIFY(a.consume("selfcheck", tc, t + 100, &method));

        // 过期/旧帧/跨动作/重复/伪造 token 全部拒绝。
        // 重试不受固定 10 秒会话期限影响，但真实帧龄仍必须新鲜。
        const auto gl = a.open("selfcheck", t + 150);
        auth_session::Result rl;
        rl.generation = gl; rl.ok = true; rl.identity.valid = true;
        rl.identity.name = "长期重试"; rl.identity.role = "admin"; rl.identity.frameAtMs = t + 20000;
        QVERIFY(a.accept(gl, rl, t + 20000));
        QCOMPARE(a.identityRemainingMs(t + 20000), Authority::kMaxFrameAgeMs);
        QVERIFY(a.issue("face", t + 20000) != 0);
        a.invalidate();
        QVERIFY(a.generation() == 0);
        QVERIFY(!a.opened());

        const auto gd = a.open("remoteTrip", t + 200);
        auth_session::Result rd;
        rd.generation = gd; rd.ok = true; rd.identity.valid = true;
        rd.identity.name = "赵六"; rd.identity.role = "admin"; rd.identity.frameAtMs = t - 5000;
        QVERIFY(!a.accept(gd, rd, t + 200));
        rd.identity.frameAtMs = t + 200;
        QVERIFY(a.accept(gd, rd, t + 200));
        const auto td = a.issue("face", t + 200);
        QVERIFY(td != 0);
        QVERIFY(!a.consume("other", td, t + 201));
        Authority fresh;
        QVERIFY(!fresh.consume("remoteTrip", td, t + 201));
        fresh.open("remoteTrip", t + 201);
        QVERIFY(!fresh.consume("remoteTrip", td, t + 201));
        QVERIFY(!a.consume("remoteTrip", td + 1, t + 201));
        a.open("remoteTrip", t + 202);
        QVERIFY(!a.consume("remoteTrip", td, t + 202));
        const auto ge = a.open("selfcheck", t + 300);
        auth_session::Result re;
        re.generation = ge; re.ok = true; re.identity.valid = true;
        re.identity.name = "孙七"; re.identity.role = "admin"; re.identity.frameAtMs = t + 300;
        QVERIFY(a.accept(ge, re, t + 300));
        const auto te = a.issue("face", t + 300);
        QVERIFY(!a.consume("selfcheck", te, t + 300 + Authority::kTokenTtlMs + 1));
    }

    // ============================================================
    // G-022：媒体层纯逻辑（trim 恒删最新曾是 2026-11-02 的真 bug）
    // ============================================================

    void recordLenBuckets()
    {
        // 分档：<=90→0（1 分钟）、<=210→1（2 分钟）、<=420→2（5 分钟）、其余→3
        QCOMPARE(media_logic::recordLenIndexFromSec(60),   0);
        QCOMPARE(media_logic::recordLenIndexFromSec(90),   0);
        QCOMPARE(media_logic::recordLenIndexFromSec(91),   1);
        QCOMPARE(media_logic::recordLenIndexFromSec(120),  1);
        QCOMPARE(media_logic::recordLenIndexFromSec(210),  1);
        QCOMPARE(media_logic::recordLenIndexFromSec(211),  2);
        QCOMPARE(media_logic::recordLenIndexFromSec(420),  2);
        QCOMPARE(media_logic::recordLenIndexFromSec(421),  3);
        QCOMPARE(media_logic::recordLenIndexFromSec(600),  3);
        QCOMPARE(media_logic::recordLenIndexFromSec(10),   0);
        QCOMPARE(media_logic::recordLenIndexFromSec(9999), 3);

        // 夹取：60..600 之外一律回默认 120（settings.ini 被手改坏也不采信）
        QCOMPARE(media_logic::clampRecordLenSec(60),   60);
        QCOMPARE(media_logic::clampRecordLenSec(600),  600);
        QCOMPARE(media_logic::clampRecordLenSec(59),   120);
        QCOMPARE(media_logic::clampRecordLenSec(601),  120);
        QCOMPARE(media_logic::clampRecordLenSec(10),   120);
        QCOMPARE(media_logic::clampRecordLenSec(9999), 120);
    }

    void mediaSumTypeMb()
    {
        const QVariantList files{
            QVariantMap{{"name","a.mp4"},{"size","1.5 MB"},{"type","录像"}},
            QVariantMap{{"name","b.jpg"},{"size","340 KB"},{"type","图片"}},
            QVariantMap{{"name","c.mp4"},{"size","2 GB"}, {"type","录像"}},
            QVariantMap{{"name","d.mp4"},{"size","512 B"}, {"type","录像"}}
        };
        // 只算录像：1.5 MB + 2 GB(2048 MB) + 512 B(512/1048576 MB)
        const double want = 1.5 + 2048.0 + 512.0 / 1048576.0;
        QVERIFY(qAbs(media_logic::sumTypeMB(files, QStringLiteral("录像")) - want) < 1e-9);
        QVERIFY(qAbs(media_logic::sumTypeMB(files, QStringLiteral("图片")) - 340.0 / 1024.0) < 1e-9);
        QCOMPARE(media_logic::sumTypeMB(files, QStringLiteral("报表")), 0.0);
        QCOMPARE(media_logic::sumTypeMB(QVariantList{}, QStringLiteral("录像")), 0.0);
        // ★ 审计修复 C4：坏尺寸串与 applyQuota 同口径按 0 计，不污染容量账
        const QVariantList bad{
            QVariantMap{{"name","bad.mp4"},{"size","坏尺寸"},{"type","录像"}},
            QVariantMap{{"name","ok.mp4"},{"size","1 MB"},{"type","录像"}}
        };
        QCOMPARE(media_logic::sumTypeMB(bad, QStringLiteral("录像")), 1.0);
    }

    void mediaPlanTrim()
    {
        auto rec = [](int i, const QString& size, const QString& path) {
            return QVariantMap{{"name", QStringLiteral("r%1.mp4").arg(i)},
                               {"size", size}, {"type", "录像"}, {"path", path}};
        };
        // ① 13 段 × 1 MB、上限 12 段 → 恰恰删最旧 1 个（列表新→旧，最旧下标 12）
        QVariantList thirteen;
        for (int i = 0; i < 13; ++i)
            thirteen.append(rec(i, QStringLiteral("1.0 MB"), QStringLiteral("/tmp/r%1.mp4").arg(i)));
        QVector<int> plan = media_logic::planTrimIndices(thirteen, QStringLiteral("录像"), 12, 6144.0);
        QCOMPARE(plan.size(), 1);
        QCOMPARE(plan.first(), 12);          // 不是 0 —— "恒删最新"的回归钉子

        // ② 容量超限：4 × 100 MB、上限 250 MB → 从最旧删到 ≤250（删下标 3、2，降序）
        QVariantList four;
        for (int i = 0; i < 4; ++i)
            four.append(rec(i, QStringLiteral("100 MB"), QStringLiteral("/tmp/r%1.mp4").arg(i)));
        plan = media_logic::planTrimIndices(four, QStringLiteral("录像"), 12, 250.0);
        QCOMPARE(plan.size(), 2);
        QCOMPARE(plan.at(0), 3);
        QCOMPARE(plan.at(1), 2);

        // ③ 不超限 → 空计划
        plan = media_logic::planTrimIndices(four, QStringLiteral("录像"), 12, 400.0);
        QCOMPARE(plan.size(), 0);

        // ④ path 为空的 sim 演示条目也在删除计划内（不占盘，但要从列表摘掉）
        QVariantList sims{ rec(0, QStringLiteral("1.0 MB"), QString()),
                           rec(1, QStringLiteral("1.0 MB"), QString()) };
        plan = media_logic::planTrimIndices(sims, QStringLiteral("录像"), 0, 6144.0);
        QCOMPARE(plan.size(), 2);
        QCOMPARE(plan.at(0), 1);             // 降序：最旧先
        QCOMPARE(plan.at(1), 0);

        // 类型不匹配的一条不算配额
        QVariantList mix{ rec(0, QStringLiteral("1.0 MB"), QString()),
                          QVariantMap{{"name","x.jpg"},{"size","9 MB"},{"type","图片"},{"path",QString()}} };
        plan = media_logic::planTrimIndices(mix, QStringLiteral("录像"), 1, 6144.0);
        QCOMPARE(plan.size(), 0);
    }

    void mediaBaseDeviceName()
    {
        QCOMPARE(media_logic::baseDeviceName(QStringLiteral("/dev/sda1")),
                 QStringLiteral("sda"));
        QCOMPARE(media_logic::baseDeviceName(QStringLiteral("/dev/mmcblk1p1")),
                 QStringLiteral("mmcblk1"));
        QCOMPARE(media_logic::baseDeviceName(QStringLiteral("/dev/nvme0n1p1")),
                 QStringLiteral("nvme0n1"));
        // 无法识别 → 空串（调用方不要把空串当设备名）
        QCOMPARE(media_logic::baseDeviceName(QStringLiteral("/media/usb")), QString());
        QCOMPARE(media_logic::baseDeviceName(QString()), QString());
    }

    void mediaSafePathComponent()
    {
        QVERIFY(media_logic::isSafePathComponent(QStringLiteral("抓图_通道1_20261209.jpg")));
        QVERIFY(!media_logic::isSafePathComponent(QStringLiteral("../a")));
        QVERIFY(!media_logic::isSafePathComponent(QStringLiteral("a/b")));
        QVERIFY(!media_logic::isSafePathComponent(QStringLiteral("a\\b")));
        QVERIFY(!media_logic::isSafePathComponent(QString()));
    }

    // ---------------- 下发闭环状态判定（G-101，2026-12-09） ----------------
    // 这些判定原来只有 DDCJ_SELFTEST 在板上人工跑；抽成纯函数后用断言钉死。
    void writeWorstOf()
    {
        using write_state::WriteOutcome;
        using write_state::worstOf;
        // 单终态
        QVERIFY(worstOf(3, 0, 0, 0, 0) == WriteOutcome::Ok);
        QVERIFY(worstOf(0, 2, 0, 0, 0) == WriteOutcome::Ack);
        QVERIFY(worstOf(0, 0, 1, 0, 0) == WriteOutcome::NoChange);
        QVERIFY(worstOf(0, 0, 0, 1, 0) == WriteOutcome::Reject);
        QVERIFY(worstOf(0, 0, 0, 0, 1) == WriteOutcome::Fail);
        // ok + ack → Ack（只要还有"已下发但无法回读确认"的帧，就不能报"全部生效"）
        QVERIFY(worstOf(3, 1, 0, 0, 0) == WriteOutcome::Ack);
        // 含 fail → Fail，且 Fail 压过 Reject / NoChange
        QVERIFY(worstOf(2, 0, 0, 0, 1) == WriteOutcome::Fail);
        QVERIFY(worstOf(2, 0, 1, 1, 1) == WriteOutcome::Fail);
        // 无 fail 时 Reject 压过 NoChange
        QVERIFY(worstOf(2, 0, 1, 1, 0) == WriteOutcome::Reject);
        // NoChange 压过 Ok/Ack
        QVERIFY(worstOf(2, 1, 1, 0, 0) == WriteOutcome::NoChange);
        // 六终态各一帧 → 最坏的 Fail
        QVERIFY(worstOf(1, 1, 1, 1, 1) == WriteOutcome::Fail);
        // 一帧都没有：退 Ack（与既有实现一致，不能凭空报 Ok）
        QVERIFY(worstOf(0, 0, 0, 0, 0) == WriteOutcome::Ack);
    }

    void writeTxnExpired()
    {
        // 30 s 超时严格大于：29999/30000 不超时，30001 超时（与 txnLocked 原 `age > limit` 一致）
        QVERIFY(!write_state::txnExpired(29999, 30000));
        QVERIFY(!write_state::txnExpired(30000, 30000));
        QVERIFY( write_state::txnExpired(30001, 30000));
        QVERIFY(!write_state::txnExpired(0, 0));
        QVERIFY( write_state::txnExpired(1, 0));
        // 自检用的短窗口覆盖
        QVERIFY(!write_state::txnExpired(799, 800));
        QVERIFY( write_state::txnExpired(801, 800));
    }

    void writeReadbackMatches()
    {
        // 整字口径（mask=0xFFFF）
        QVERIFY( write_state::readbackMatches(5, 5, 0xFFFF));
        QVERIFY(!write_state::readbackMatches(5, 6, 0xFFFF));
        QVERIFY( write_state::readbackMatches(0, 0, 0xFFFF));
        // 单 bit 口径：mask=(1<<3)，expect 已按位对齐
        const quint16 m = quint16(1u << 3);
        QVERIFY( write_state::readbackMatches(0x000B, m, m));   // bit3 = 1
        QVERIFY(!write_state::readbackMatches(0x0003, m, m));
        QVERIFY( write_state::readbackMatches(0x00F7, 0, m));   // bit3 = 0
        QVERIFY(!write_state::readbackMatches(0x000B, 0, m));   // bit3 = 1，期望 0 → 不匹配
        // 低 8 位掩码：只看关心的位，高位噪声不影响
        QVERIFY( write_state::readbackMatches(0xFF05, 0x0005, 0x00FF));
        QVERIFY(!write_state::readbackMatches(0xFF06, 0x0005, 0x00FF));

        // ★ 2026-12-15：写前基线判据 —— 防止 SourceUnknown 下冗余"挂牌"
        //   认领外部机械挂牌（0x0104 合并态，Q8 根治前屏侧只能"不认领"）。
        //   基线==当前（都是 3）→ 本次没有真的变化 → 不接受为生效证据。
        QVERIFY(!write_state::readbackShowsChange(true, 3, 3, false));
        QVERIFY( write_state::readbackShowsChange(true, 1, 3, false));  // 基线 1→3 真变了
        QVERIFY( write_state::readbackShowsChange(true, 0, 3, false));
        // 基线没读到 → 无法反证，维持历史放行（不新增误拦）
        QVERIFY( write_state::readbackShowsChange(false, 0, 3, false));
        // "离开式"口径（摘牌）：基线可能本就等于离开值，豁免基线（G-042）
        QVERIFY( write_state::readbackShowsChange(true, 3, 0, true));
        QVERIFY( write_state::readbackShowsChange(true, 3, 3, true));
        // ★ 2026-12-15：带容差的秒寄存器（对时）自己会走，"变了"不构成本次写入
        //   生效的证据；要求它会把"写入秒值恰好等于基线"的正常成功判成未确认。
        //   slackMode 豁免后即使基线==当前也放行。
        QVERIFY( write_state::readbackShowsChange(true, 42, 42, false, /*slackMode=*/true));
        QVERIFY( write_state::readbackShowsChange(true, 42, 43, false, /*slackMode=*/true));
        // 无容差时同样输入必须要求变化 —— 证明豁免只对对时生效，没有把护栏整体放开。
        QVERIFY(!write_state::readbackShowsChange(true, 42, 42, false, /*slackMode=*/false));
        // ★ 2026-12-16：幂等写豁免（对时年/月/日/时/分、位域读改写、继电器已一致、
        //   清空已是 0 的计数、单值设置）：值不变是正常成功，不能要求"必须变"。
        QVERIFY( write_state::readbackShowsChange(true, 2026, 2026, false,
                                                  /*slackMode=*/false, /*idempotentMode=*/true));
        QVERIFY( write_state::readbackShowsChange(true, 3, 3, false,
                                                  /*slackMode=*/false, /*idempotentMode=*/true));
        // 不豁免时同样输入仍被挡 —— 0x0104 挂牌的基线护栏没有被放开。
        QVERIFY(!write_state::readbackShowsChange(true, 3, 3, false,
                                                  /*slackMode=*/false, /*idempotentMode=*/false));
    }

    void writeGraceEligible()
    {
        // 仅一次，且必须仍在队列/在途
        QVERIFY( write_state::graceEligible(false, true));
        QVERIFY(!write_state::graceEligible(true,  true));   // 已用过 → 不再延长
        QVERIFY(!write_state::graceEligible(false, false)); // 已不在途 → 判失败
        QVERIFY(!write_state::graceEligible(true,  false));
    }

    void writeClickCooldown()
    {
        // 1.2 s 防连点/去抖：严格超过冷却窗才放行（边界 1200 仍拦，与既有 > 1200 一致）
        QVERIFY(!write_state::clickCooldownOk(1000, 2199, 1200));  // 1199 ms
        QVERIFY(!write_state::clickCooldownOk(1000, 2200, 1200));  // 1200 ms
        QVERIFY( write_state::clickCooldownOk(1000, 2201, 1200));  // 1201 ms
        // 从未发生 → 直接放行
        QVERIFY( write_state::clickCooldownOk(0, 999, 1200));
        // 时钟回退/早于起点 → 不能放行（防连点不能被时间倒退绕过）
        QVERIFY(!write_state::clickCooldownOk(1000, 500, 1200));
    }

    // ---------------- 记录区两帧拼接（G-036） ----------------
    // 点表：事件 161 字（0x0200）、操作 141 字（0x0D00），单帧上限 125 → 必然拆两帧。
    // 这里锁死"顺序拼对 / 乱序不误拼 / 失败复位"三条：拼错的表现是事件页显示错数据，
    // 界面不报错，属高危静默错误。
    void recordReaderTwoFrames()
    {
        RecordReader r;                       // 默认地址集合 = 点表
        QVector<quint16> first(125), second(36);
        for (int i = 0; i < first.size(); ++i)  first[i]  = quint16(i + 1);
        for (int i = 0; i < second.size(); ++i) second[i] = quint16(1000 + i);

        RecordReader::Action a = r.start(0);
        QCOMPARE(int(a.kind), int(RecordReader::Action::ReadMore));
        QCOMPARE(a.which, 0);
        QCOMPARE(int(a.addr), int(PT::EVENT_BASE));
        QCOMPARE(int(a.count), 125);

        a = r.onRead(quint16(PT::EVENT_BASE), first);
        QCOMPARE(int(a.kind), int(RecordReader::Action::ReadMore));
        QCOMPARE(int(a.addr), int(PT::EVENT_BASE) + 125);
        QCOMPARE(int(a.count), PT::EVENT_TOTAL - 125);

        a = r.onRead(quint16(PT::EVENT_BASE + 125), second);
        QCOMPARE(int(a.kind), int(RecordReader::Action::BlockReady));
        QCOMPARE(a.which, 0);
        QCOMPARE(a.data.size(), PT::EVENT_TOTAL);
        QCOMPARE(a.data.at(0), quint16(1));
        QCOMPARE(a.data.at(124), quint16(125));
        QCOMPARE(a.data.at(125), quint16(1000));   // 第二帧必须接在第一帧之后
        QCOMPARE(a.data.at(160), quint16(1035));
        QVERIFY(!r.pending());

        // 操作区 141 = 125 + 16
        a = r.start(1);
        QCOMPARE(int(a.kind), int(RecordReader::Action::ReadMore));
        QCOMPARE(int(a.addr), int(PT::OP_BASE));
        a = r.onRead(quint16(PT::OP_BASE), first);
        QCOMPARE(int(a.addr), int(PT::OP_BASE) + 125);
        QCOMPARE(int(a.count), PT::OP_TOTAL - 125);
        a = r.onRead(quint16(PT::OP_BASE + 125), QVector<quint16>(PT::OP_TOTAL - 125, 7));
        QCOMPARE(int(a.kind), int(RecordReader::Action::BlockReady));
        QCOMPARE(a.which, 1);
        QCOMPARE(a.data.size(), PT::OP_TOTAL);
        QCOMPARE(a.data.at(PT::OP_TOTAL - 1), quint16(7));
    }

    void recordReaderRejectsMismatch()
    {
        RecordReader r;
        const QVector<quint16> f125(125, 1);
        const QVector<quint16> f36(36, 2);

        // 没 start：任意地址都不接受（原实现的裸 else-if 会在这里开始拼）
        QCOMPARE(int(r.onRead(quint16(PT::EVENT_BASE), f125).kind),
                 int(RecordReader::Action::None));

        // 乱序：先来第二帧 → 丢弃，在途状态不受影响
        r.start(0);
        QCOMPARE(int(r.onRead(quint16(PT::EVENT_BASE + 125), f36).kind),
                 int(RecordReader::Action::None));
        QVERIFY(r.pending());
        QCOMPARE(int(r.expectedAddr()), int(PT::EVENT_BASE));

        // 另一区的首帧 / 无关地址（信息区）也不许拼进在途缓冲
        QCOMPARE(int(r.onRead(quint16(PT::OP_BASE), f125).kind),
                 int(RecordReader::Action::None));
        QCOMPARE(int(r.onRead(0x0100, f125).kind), int(RecordReader::Action::None));
        QVERIFY(r.pending());

        // 字数不符（少 1 字）→ 复位，绝不拼出短块
        QCOMPARE(int(r.onRead(quint16(PT::EVENT_BASE), QVector<quint16>(124, 1)).kind),
                 int(RecordReader::Action::None));
        QVERIFY(!r.pending());

        // 复位后按序仍能成功；完成后的残留帧不得二次出块
        RecordReader::Action a = r.start(0);
        QCOMPARE(int(a.addr), int(PT::EVENT_BASE));
        a = r.onRead(quint16(PT::EVENT_BASE), f125);
        a = r.onRead(quint16(PT::EVENT_BASE + 125), f36);
        QCOMPARE(int(a.kind), int(RecordReader::Action::BlockReady));
        QCOMPARE(a.data.size(), PT::EVENT_TOTAL);
        QCOMPARE(int(r.onRead(quint16(PT::EVENT_BASE + 125), f36).kind),
                 int(RecordReader::Action::None));
    }

    void recordReaderFailResets()
    {
        RecordReader r;
        const QVector<quint16> f125(125, 1);

        // 未知区号：不进入拼接态
        QCOMPARE(int(r.start(9).kind), int(RecordReader::Action::None));
        QVERIFY(!r.pending());

        r.start(1);
        QVERIFY(r.pending());
        QCOMPARE(int(r.expectedAddr()), int(PT::OP_BASE));
        r.onFail();                                   // 第一帧失败
        QVERIFY(!r.pending());
        QCOMPARE(int(r.onRead(quint16(PT::OP_BASE + 125),
                              QVector<quint16>(PT::OP_TOTAL - 125, 2)).kind),
                 int(RecordReader::Action::None));

        // 失败后重新开始必须从第一帧读，不能把新旧数据接在一起
        RecordReader::Action a = r.start(1);
        QCOMPARE(int(a.kind), int(RecordReader::Action::ReadMore));
        QCOMPARE(int(a.addr), int(PT::OP_BASE));
        QCOMPARE(int(a.count), 125);
        a = r.onRead(quint16(PT::OP_BASE), f125);
        QCOMPARE(int(a.addr), int(PT::OP_BASE) + 125);
    }

    // ---------------- G-034 事件双源合并去重 ----------------
    // 主板 0x0200/0x0D00 回读与屏侧 addEvent 是同一条记录的两种来源；
    // 时间戳宽度可能不同（主板带年 / 屏侧 MM-dd），不能因此双计。
    void eventMergeDedup()
    {
        const QVariantMap board0{
            {"time", "2026-12-10 09:12:33"}, {"type", 1},
            {"text", "挂牌"}, {"value", "已挂牌"}, {"level", 0}};
        const QVariantMap local0{
            {"time", "12-10 09:12:33"}, {"type", 1},
            {"text", "挂牌"}, {"value", "已挂牌"}, {"level", 0}};

        const QVariantList merged =
            RecordMerge::merge(QVariantList{board0}, QVariantList{local0});
        QCOMPARE(merged.size(), 1);
        // 保留主板那份（含完整时间戳），不是屏侧缓冲
        QCOMPARE(merged.first().toMap().value("time").toString(),
                 QStringLiteral("2026-12-10 09:12:33"));

        // 主板还没回读的屏侧操作要保留，不能被去重误删
        const QVariantMap local1{
            {"time", "12-10 09:15:00"}, {"type", 1},
            {"text", "摘牌"}, {"value", "已摘牌"}, {"level", 0}};
        QCOMPARE(RecordMerge::merge(QVariantList{board0},
                                    QVariantList{local0, local1}).size(), 2);

        // R2-F-28 / R2-A-27：主板布局没配时时间/描述解不出，也不能按同名文案去重。
        // 两条内容相同的"挂牌"缺时间且没有稳定关联键 → 都保留，宁可不能去重也不能丢历史。
        const QVariantMap boardNoTime{
            {"time", ""}, {"type", 1}, {"text", "挂牌"}, {"value", "已挂牌"}};
        QCOMPARE(RecordMerge::merge(QVariantList{boardNoTime},
                                    QVariantList{local0}).size(), 2);

        // 同一在途动作回读：非空稳定 requestId 相等才允许缺时间时合并。
        QVariantMap linkedBoard = boardNoTime, linkedLocal = local0;
        linkedBoard.insert("requestId", "req-42");
        linkedLocal.insert("requestId", "req-42");
        QCOMPARE(RecordMerge::merge(QVariantList{linkedBoard},
                                    QVariantList{linkedLocal}).size(), 1);
        linkedLocal.insert("requestId", "req-43");
        QCOMPARE(RecordMerge::merge(QVariantList{linkedBoard},
                                    QVariantList{linkedLocal}).size(), 2);

        // 主板序号/原始字等稳定 ID 同样可关联，但不能拿文本/值冒充 ID。
        QVariantMap idBoard = boardNoTime, idLocal = local0;
        idBoard.insert("boardId", "op:0001 0002");
        idLocal.insert("boardId", "op:0001 0002");
        QCOMPARE(RecordMerge::merge(QVariantList{idBoard}, QVariantList{idLocal}).size(), 1);

        // 两次真实挂牌（时间明确不同）不能被合并成一条
        const QVariantMap boardMorning{
            {"time", "2026-12-10 08:00:00"}, {"type", 1},
            {"text", "挂牌"}, {"value", "已挂牌"}};
        QCOMPARE(RecordMerge::merge(QVariantList{boardMorning},
                                    QVariantList{local0}).size(), 2);
    }

    void modbusRecordFailurePolicy()
    {
        using namespace ModbusRecordPolicy;
        // 异常码证明链路通，但记录区仍必须累计失败并在第 3 次停读。
        auto d = classify(quint16(PT::EVENT_BASE), 2, 0);
        QCOMPARE(d.failures, 1);
        QVERIFY(!d.stopReading);
        QVERIFY(!d.linkFailure);
        d = classify(quint16(PT::EVENT_BASE), 2, 1);
        QVERIFY(!d.stopReading);
        d = classify(quint16(PT::EVENT_BASE), 2, 2);
        QVERIFY(d.stopReading);
        QVERIFY(!d.linkFailure);
        d = classify(quint16(PT::OP_BASE + 125), 4, 2);
        QVERIFY(d.stopReading);
        QVERIFY(!d.linkFailure);
        d = classify(quint16(0x0100), 2, 0);
        QVERIFY(d.linkFailure);       // 普通信息区异常码：链路通
        QVERIFY(!d.stopReading);
        d = classify(quint16(0x0100), -1, 0);
        QVERIFY(d.linkFailure);       // 普通信息区无响应：主链路失败
    }

    void modbusLongFrameTimeoutBoundary()
    {
        // R2-F-24：60 字配置区旧代码用基础 500 ms；59/51 字才维持原行为。
        QCOMPARE(ModbusClient::timeoutForRequest(0x03, 51, 500), 500);
        QCOMPARE(ModbusClient::timeoutForRequest(0x03, 59, 500), 500);
        QCOMPARE(ModbusClient::timeoutForRequest(0x03, 60, 500), 1000);
        QCOMPARE(ModbusClient::timeoutForRequest(0x03, 125, 500), 1000);
        QCOMPARE(ModbusClient::timeoutForRequest(0x06, 1, 500), 500);
        QCOMPARE(ModbusClient::timeoutForRequest(0x03, 60, 800), 1600);
    }

    void recordPruneKeepsUnknownTime()
    {
        RecordStore rs(QVariantList{});
        rs.addEvent(QVariantMap{{"time", "12-10 09:10:00"}, {"type", 0},
                                {"text", "温度告警"}, {"value", "60.3 ℃"}, {"level", 2}});
        rs.addEvent(QVariantMap{{"time", "12-10 09:15:00"}, {"type", 0},
                                {"text", "温度告警"}, {"value", "60.3 ℃"}, {"level", 2},
                                {"requestId", "req-local"}});
        // 合法布局：两条不同时间，主板布局时间字段缺失时必须显示为未知。
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("event.json"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"source\":\"测试\",\"fields\":[{\"name\":\"描述\",\"word\":0,\"words\":1}]}");
        f.close();
        qputenv("DDCJ_EVENT_LAYOUT", path.toUtf8());
        rs.reloadLayout();
        QVector<quint16> raw(161, 0);
        raw[0] = 1; raw[8] = 2; raw[160] = 2;
        rs.applyBlock(0, raw);
        qunsetenv("DDCJ_EVENT_LAYOUT");
        QVERIFY(rs.events().size() >= 2);
        QCOMPARE(rs.events().at(0).toMap().value("board").toBool(), true);
        QVERIFY(rs.events().at(0).toMap().value("time").toString().isEmpty());
    }

    void opTraceInterruptedIsNotSuccess()
    {
        OpTrace::clear();
        OpTrace::begin("旧操作");
        OpTrace::stage("下发", "已发送");
        QVERIFY(OpTrace::active());
        OpTrace::begin("新操作");
        OpTrace::stage("认证", "等待回执"); // 空阶段轨迹按现有契约不展示
        const QVariantList traces = OpTrace::recent(10);
        QCOMPARE(traces.size(), 2);
        const QVariantMap old = traces.at(1).toMap();
        QCOMPARE(old.value("action").toString(), QStringLiteral("旧操作"));
        QCOMPARE(old.value("ok").toBool(), false);
        QCOMPARE(old.value("interrupted").toBool(), true);
        QCOMPARE(old.value("result").toString(), QStringLiteral("未收尾"));
        QVERIFY(!old.value("open").toBool());
        // 新操作仍在进行，旧轨迹被收尾后不能把阶段串到新操作。
        const QVariantMap current = traces.first().toMap();
        QCOMPARE(current.value("action").toString(), QStringLiteral("新操作"));
        QCOMPARE(current.value("open").toBool(), true);
        QCOMPARE(current.value("stages").toList().size(), 1);
        OpTrace::clear();
    }

    void recordStoreUnifiedView()
    {
        RecordStore rs(QVariantList{});
        rs.addEvent(QVariantMap{{"time", "12-10 09:10:00"}, {"type", 0},
                                {"text", "温度告警"}, {"value", "60.3 ℃"}, {"level", 2}});
        rs.addEvent(QVariantMap{{"time", "12-10 09:15:00"}, {"type", 1},
                                {"text", "摘牌"}, {"value", "已摘牌"}, {"level", 0}});
        QCOMPARE(rs.events().size(), 2);
        QCOMPARE(rs.operations().size(), 1);
        QCOMPARE(rs.operations().first().toMap().value("text").toString(),
                 QStringLiteral("摘牌"));
    }

    // ---------------- G-038 参数草稿事务 ----------------
    void paramDraftDirtyCommit()
    {
        ParamDraft d;
        d.begin({{"a", 1}, {"b", "9600"}});
        QVERIFY(!d.isDirty());
        QVERIFY(d.dirtyKeys().isEmpty());

        d.setValue("a", 2);
        QCOMPARE(d.dirtyKeys(), QStringList{"a"});
        // 改回快照值 = 没改，不再 dirty（QML 原来无论是否改回都记 dirty）
        d.setValue("a", 1);
        QVERIFY(!d.isDirty());

        d.setValue("a", 3);
        d.setValue("b", "4800");
        const QVariantMap c = d.commit();
        QCOMPARE(c.size(), 2);
        QCOMPARE(c.value("a").toInt(), 3);
        QCOMPARE(c.value("b").toString(), QStringLiteral("4800"));
        QVERIFY(d.isSaved());
        QVERIFY(!d.isDirty());

        // 已保存后离开：不回滚、不产生恢复项，只清 saved 标记
        QVERIFY(d.rollback().isEmpty());
        QVERIFY(!d.isSaved());
    }

    void paramDraftRollback()
    {
        ParamDraft d;
        d.begin({{"a", 1}, {"b", 2}});
        d.setValue("a", 9);
        const QVariantMap restore = d.rollback();
        QCOMPARE(restore.size(), 1);
        QCOMPARE(restore.value("a").toInt(), 1);
        QVERIFY(!restore.contains("b"));      // 没改过的键不进恢复集
        QVERIFY(!d.isDirty());
        QVERIFY(!d.isSaved());
    }

    void paramDraftReset()
    {
        ParamDraft d;
        d.begin({{"a", 1}});
        d.setValue("a", 2);
        d.reset({{"a", 7}, {"b", 8}});
        QVERIFY(!d.isDirty());
        QVERIFY(!d.isSaved());
        QCOMPARE(d.orig().value("a").toInt(), 7);
        // reset 后按新快照判定 dirty
        d.setValue("b", 9);
        QCOMPARE(d.dirtyKeys(), QStringList{"b"});
    }

    // ---------------- 第二轮审计 K01 除湿/排风回读位 ----------------
    // 线圈号与 0x0103 位号不是一回事：
    //   线圈 1..5   = 加热1 / 加热2 / 排风 / 除湿 / 照明
    //   0x0103 位序 = bit0加热1 / bit1加热2 / bit2排风 / bit3除湿 / bit4照明
    // 原实现直接拿 idx 当回读位号 → 除湿(idx2) 等 bit2(排风)、排风(idx3) 等
    // bit3(除湿)。本用例断言映射必须是 {0,1,3,2,4}，并覆盖"另一路本来就开着"
    // 那个最容易误报"已生效"的组合。
    void relayReadbackBitMapping()
    {
        // 映射表本身：除湿/排风在两侧是交换的
        QCOMPARE(PT::kRelayRbBit[0], 0);      // 加热1 → bit0
        QCOMPARE(PT::kRelayRbBit[1], 1);      // 加热2 → bit1
        QCOMPARE(PT::kRelayRbBit[2], 3);      // 除湿  → bit3
        QCOMPARE(PT::kRelayRbBit[3], 2);      // 排风  → bit2
        QCOMPARE(PT::kRelayRbBit[4], 4);      // 照明  → bit4
        // 线圈号顺序也必须与位号不同，否则说明点表被"顺手统一"了
        QVERIFY(PT::COIL_DEHUM != PT::COIL_FAN);

        // 回读判定：用 write_state 的同一套 bit 口径验证四个组合。
        // bit 口径下 expect 需已按位对齐（与 SwitchBoardModel::readbackMatches 一致）。
        auto rb = [](quint16 relayWord, int rbBit, bool wantOn) {
            const quint16 mask   = quint16(1u << rbBit);
            const quint16 expect = wantOn ? mask : quint16(0);
            return write_state::readbackMatches(relayWord, expect, mask);
        };
        // 场景一：除湿启动（线圈4），从站只翻 bit3 → 必须判成功
        //         若还按 idx=2 去比 bit2，这里会失败（正是原缺陷）
        QVERIFY(rb(/*bit3*/ 0x0008, PT::kRelayRbBit[2], true));
        QVERIFY(!rb(/*bit3*/ 0x0008, /*idx*/ 2, true));   // 旧口径的反例
        // 场景二：除湿启动，但排风(bit2)本来就开着、除湿没起来 → 不得误报成功
        QVERIFY(!rb(/*bit2 only*/ 0x0004, PT::kRelayRbBit[2], true));
        // 场景三：排风启动，从站只翻 bit2（idx3 的旧口径会去比 bit3）
        QVERIFY(rb(/*bit2*/ 0x0004, PT::kRelayRbBit[3], true));
        QVERIFY(!rb(/*bit2*/ 0x0004, /*idx*/ 3, true));    // 旧口径的反例
        // 场景四：排风启动，但除湿(bit3)本来就开着 → 不得误报成功
        QVERIFY(!rb(/*bit3 only*/ 0x0008, PT::kRelayRbBit[3], true));
        // 停止方向同样成立：本路仍在位 → 未生效；另一路在位 → 不干扰
        QVERIFY(!rb(0x0008, PT::kRelayRbBit[2], false));   // 除湿还开着
        QVERIFY(rb(0x0004, PT::kRelayRbBit[2], false));    // 只剩排风 → 除湿已停
        QVERIFY(!rb(0x0004, PT::kRelayRbBit[3], false));   // 排风还开着
        QVERIFY(rb(0x0008, PT::kRelayRbBit[3], false));    // 只剩除湿 → 排风已停
    }

    // ---------------- 第二轮审计 K26 后台退出生命周期 ----------------
    // 旧实现不是“忘了判空”，而是 worker 事后从裸 this 建守卫、超时继续析构。
    // 这里锁定共享预算与交付资格；不启动线程、不构建/运行。
    void frameBufferCopyPlan()
    {
        using namespace frame_buffer;
        QVERIFY(planCopy(4, 2, 16, 16, 0, 32).valid);
        QVERIFY(!planCopy(4, 2, 16, 16, 0, 31).valid);
        QVERIFY(!planCopy(4, 2, 32, 16, 0, 47).valid); // 末行 32+16=48，少一字节即拒绝
        QVERIFY(planCopy(4, 2, 32, 16, 0, 48).valid);
        QVERIFY(!planCopy(4, 2, 16, 16, 32, 32).valid);
        QVERIFY(!planCopy(0, 2, 16, 16, 0, 32).valid);
        QVERIFY(!planCopy(4, 2, 16, 16, -1, 32).valid);
        const auto p = planCopy(4, 2, 20, 16, 4, 44);
        QVERIFY(p.valid);
        QCOMPARE(p.rowBytes, 16);
        QCOMPARE(p.stride, 20);
        QCOMPARE(p.offset, qint64(4));
    }

    void mediaFileLeaseAndPrivacyPolicy()
    {
        using namespace media_store_policy;
        const QString root = QStringLiteral("/data");
        QSet<QString> leases{QStringLiteral("/data/record/a.mp4")};
        QVERIFY(leasePathsContains(leases, QStringLiteral("/data/record/a.mp4")));
        QVERIFY(!leasePathsContains(leases, QStringLiteral("/data/record/b.mp4")));
        QVERIFY(shouldListManagedFile(root, QStringLiteral("/data/log/run.log")));
        QVERIFY(shouldListManagedFile(root, QStringLiteral("/data/face/张三/a.jpg")));
        QVERIFY(!shouldListManagedFile(root, QStringLiteral("/data/face/face.db")));
        QVERIFY(!shouldListManagedFile(root, QStringLiteral("/data/face/.tmp.jpg")));
        QVERIFY(isPrivateFacePath(root, QStringLiteral("/data/face/张三/a.jpg")));
        QVERIFY(!mayExportManagedFile(root, QStringLiteral("/data/face/张三/a.jpg"), false));
        QVERIFY(mayExportManagedFile(root, QStringLiteral("/data/face/张三/a.jpg"), true));
        QVERIFY(canExportWithoutAdmin(root, QStringLiteral("/data/record/a.mp4")));
        QCOMPARE(managedTypeForPath(root, QStringLiteral("/data/log/run.log")), QStringLiteral("日志"));
        QCOMPARE(managedTypeForPath(root, QStringLiteral("/data/face/张三/a.jpg")), QStringLiteral("人脸附件"));
        QVERIFY(!isManagedDataPath(root, QStringLiteral("/data2/record/a.mp4")));
    }

    void warmScheduleAndDeviceLease()
    {
        using namespace warm_schedule;
        QVERIFY(!stillWanted(0));
        QVERIFY(stillWanted(1));
        QVERIFY(!canStartNow(true, false));
        QVERIFY(!canStartNow(false, true));
        QVERIFY(canStartNow(false, false));
        QVERIFY(shouldRetry(true, false, false));
        QVERIFY(!shouldRetry(false, false, false));
        QCOMPARE(nextDelay(2000), 4000);
        QVERIFY(nextDelay(30000) == 30000);
        QByteArray tail = warm_schedule::appendLogTail(QByteArray("abc"), QByteArray("def"), 4);
        QCOMPARE(tail, QByteArray("cdef"));
        QCOMPARE(warm_schedule::appendLogTail(tail, QByteArray("123456789"), 4), QByteArray("6789"));

        auto& registry = ai_device::deviceLeaseRegistry();
        const QString node = QStringLiteral("/dev/video-test-lease");
        quint64 a = 0, b = 0;
        QVERIFY(registry.acquire(node, QStringLiteral("ai-warm"), &a));
        QVERIFY(!registry.acquire(node, QStringLiteral("media-preview"), &b));
        QCOMPARE(registry.ownerOf(node), QStringLiteral("ai-warm"));
        QVERIFY(registry.acquire(node, QStringLiteral("ai-warm"), &a));
        QVERIFY(registry.release(a));
        QVERIFY(registry.acquire(node, QStringLiteral("media-preview"), &b));
        QVERIFY(registry.release(b));

        // M22：启动配置预检与运行时租约使用同一 canonical 节点口径。
        const QString issue1 = ai_device::configurationConflict(
            QStringLiteral("/dev/video-test-A"), QStringLiteral("/dev/../dev/video-test-A"), QString());
        QVERIFY(issue1.contains(QStringLiteral("通道1")));
        const QString issue2 = ai_device::configurationConflict(
            QStringLiteral("/dev/video-test-A"), QString(), QStringLiteral("/dev/video-test-A"));
        QVERIFY(issue2.contains(QStringLiteral("通道2")));
        QVERIFY(ai_device::configurationConflict(QStringLiteral("rtsp://host/live"),
                                                  QStringLiteral("/dev/video-test-A"), QString()).isEmpty());
        QVERIFY(ai_device::configurationConflict(QStringLiteral("/dev/video-test-A"),
                                                  QStringLiteral("/dev/video-test-B"), QString()).isEmpty());
        QVERIFY(ai_device::configurationConflict(QStringLiteral("/dev/video-test-A"),
                                                  QStringLiteral("/dev/video-test-A"), QString(),
                                                  QStringLiteral("rtsp://host/live"), QString()).isEmpty());
    }

    void workerExitLifecycle()
    {
        using namespace worker_lifecycle;
        const auto now = Clock::now();

        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(8), now, 8000), 8000);
        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(8),
                                 now + std::chrono::seconds(3), 8000), 5000);
        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(8),
                                 now + std::chrono::seconds(8), 8000), 0);
        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(8),
                                 now + std::chrono::seconds(9), 8000), 0);
        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(8), now, 0), 0);
        QCOMPARE(remainingWaitMs(now + std::chrono::seconds(2), now, 8000), 2000);

        QVERIFY(mayDeliver(false, true));
        QVERIFY(!mayDeliver(true, true));       // detach 后存储保留也不交付
        QVERIFY(!mayDeliver(false, false));
        QVERIFY(!mayDeliver(true, false));

        LifetimeGate gate;
        WeakContext weak = makeWeakContext(nullptr, gate);
        QVERIFY(weak.alive());
        gate.detach();
        QVERIFY(!weak.alive());
        QVERIFY(gate.detached());
        gate.detach();                          // 幂等
        QVERIFY(!weak.alive());
        QVERIFY(!gate.state()->preserveStorage.load()); // 普通取消不泄漏
        gate.preserveStorageOnDelete();                // 仅异常退出路径
        QVERIFY(gate.state()->preserveStorage.load());
        QVERIFY(!weak.alive());

        LifetimeGate sharedGate;
        WeakContext recognition = makeWeakContext(nullptr, sharedGate);
        WeakContext enrollment = makeWeakContext(nullptr, sharedGate);
        QVERIFY(recognition.alive() && enrollment.alive());
        sharedGate.detach();
        QVERIFY(!recognition.alive() && !enrollment.alive());

        // ⑧ ★ 2026-12-15 接线回归：审计的导出/清空必须走同一套弱生命周期。
        //   worker 一旦重新捕获裸 this，析构里那 3 秒等不到时就会悬空
        //   —— 这正是本轮要修的缺陷形态，纯函数测不到，只能扫源码。
        const QString auditSrc = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                                 + QStringLiteral("/../src/backend/auditlog.cpp");
        QFile audit(auditSrc);
        QVERIFY2(audit.open(QIODevice::ReadOnly), "无法读取 auditlog.cpp");
        const QByteArray body = audit.readAll();
        QVERIFY2(body.contains("m_lifecycle.detach()"),
                 "AuditLog 析构没有先 detach（等待超时后 worker 会解引用已销毁对象）");
        // 两个 startTask 调用点的 worker 捕获列表都不能以 this 开头。
        int at = 0, checked = 0;
        while ((at = body.indexOf("return startTask(", at)) >= 0) {
            const int cap = body.indexOf("[", at);
            const int end = body.indexOf("]", cap);
            QVERIFY2(cap > at && end > cap, "startTask 调用点结构异常");
            const QByteArray capture = body.mid(cap, end - cap + 1);
            QVERIFY2(!capture.startsWith("[this"),
                     "审计 worker 又捕获了裸 this（K26 弱生命周期回归）");
            // 捕获列表之后必须紧跟 WeakContext 形参 —— 没有它 worker 无法自行作废。
            const QByteArray sig = body.mid(end, 90);
            QVERIFY2(sig.contains("worker_lifecycle::WeakContext"),
                     "审计 worker 没有接 WeakContext 参数");
            ++checked;
            at = end;
        }
        QCOMPARE(checked, 2);    // 导出 + 清空，各一处
    }

    // ---------------- 审计修复 A1：审计导出异步接口对 QML 可见 ----------------
    // EventAuditCard.qml 直接调 AppCore.auditExportAsync；漏 Q_INVOKABLE 时
    // QML 引擎直接抛 TypeError，按钮点了没有任何反应。
    void auditExportAsyncInvokable()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        QFile hdr(srcDir + QStringLiteral("/backend/app_core.h"));
        QVERIFY2(hdr.open(QIODevice::ReadOnly), "无法读取 app_core.h");
        const QByteArray h = hdr.readAll();
        const int at = h.indexOf("auditExportAsync(");
        QVERIFY(at > 0);
        const int lineStart = h.lastIndexOf('\n', at) + 1;
        const QByteArray decl = h.mid(lineStart, at - lineStart);
        QVERIFY2(decl.contains("Q_INVOKABLE"),
                 "app_core.h 的 auditExportAsync 缺少 Q_INVOKABLE（QML 导出按钮不可用）");

        QFile page(srcDir + QStringLiteral("/qml/pages/EventAuditCard.qml"));
        QVERIFY2(page.open(QIODevice::ReadOnly), "无法读取 EventAuditCard.qml");
        QVERIFY2(page.readAll().contains("AppCore.auditExportAsync("),
                 "EventAuditCard.qml 未调用 auditExportAsync");
    }

    // ---------------- 审计修复 A2：参数批次早期拒绝也结算；零帧不报成功；模块地址只读 ----------------
    void paramBatchEarlyRejectSettledAndModuleAddrReadonly()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");

        // 去掉注释再判，避免说明文字里的旧词触发误报。
        auto stripComments = [](const QByteArray& func) {
            QByteArray code;
            bool inBlock = false, inLine = false;
            for (int i = 0; i < func.size(); ++i) {
                const char c = func.at(i);
                const char n = (i + 1 < func.size()) ? func.at(i + 1) : '\0';
                if (inBlock) { if (c == '*' && n == '/') { inBlock = false; ++i; } continue; }
                if (inLine)  { if (c == '\n') { inLine = false; code += c; } continue; }
                if (c == '/' && n == '*') { inBlock = true; ++i; continue; }
                if (c == '/' && n == '/') { inLine = true; ++i; continue; }
                code += c;
            }
            return code;
        };

        QFile swb(srcDir + QStringLiteral("/backend/switchboard_model.cpp"));
        QVERIFY2(swb.open(QIODevice::ReadOnly), "无法读取 switchboard_model.cpp");
        const QByteArray swbAll = swb.readAll();

        // ① doWrite 的 !controlReady 与白名单两个提前拒绝分支都必须走 auditSettle(Blocked)
        //    并带当前批次号 —— 与事务锁/防连点分支同口径，否则批次不结算、锁挂 30s。
        const int fn = swbAll.indexOf("bool SwitchBoardModel::doWrite");
        QVERIFY(fn >= 0);
        const int nextFn = swbAll.indexOf("\nvoid SwitchBoardModel::", fn + 10);
        const QByteArray doWrite = stripComments(swbAll.mid(fn, nextFn > fn ? nextFn - fn : -1));
        const int rc = doWrite.indexOf("if (!controlReady())");
        const int rw = doWrite.indexOf("if (!isWritableTarget(");
        const int rl = doWrite.indexOf("if (txnLocked()");
        QVERIFY(rc >= 0 && rw > rc && rl > rw);
        const QByteArray ctrlBranch = doWrite.mid(rc, rw - rc);
        const QByteArray whiteBranch = doWrite.mid(rw, rl - rw);
        QVERIFY2(ctrlBranch.contains("auditSettle(") && ctrlBranch.contains("bp.batch = m_txn.m_curBatch"),
                 "controlReady 拒绝分支未构造 Pending 走 auditSettle");
        QVERIFY2(whiteBranch.contains("auditSettle(") && whiteBranch.contains("bp.batch = m_txn.m_curBatch"),
                 "白名单拒绝分支未构造 Pending 走 auditSettle");

        // ② applyParamBatch 统计实际入队帧数，零帧不得报成功，且返回入队数给上层。
        const int pf = swbAll.indexOf("int SwitchBoardModel::applyParamBatch");
        QVERIFY(pf >= 0);
        const int pNext = swbAll.indexOf("\n// 语音控制", pf + 10);
        const QByteArray batch = stripComments(swbAll.mid(pf, pNext > pf ? pNext - pf : -1));
        QVERIFY2(batch.contains("++enqueued"), "applyParamBatch 未统计实际入队帧数");
        QVERIFY2(batch.contains("if (enqueued == todo.size())"),
                 "applyParamBatch 未按入队帧数决定是否报成功");
        QVERIFY2(batch.contains("return enqueued;"), "applyParamBatch 未返回入队帧数");

        // ③ 模块地址按只读处理：组帧排除 + QML 不再提供编辑入口。
        QFile subsys(srcDir + QStringLiteral("/backend/subsystem_model.cpp"));
        QVERIFY2(subsys.open(QIODevice::ReadOnly), "无法读取 subsystem_model.cpp");
        const QByteArray sub = stripComments(subsys.readAll());
        const int af = sub.indexOf("ApplyResult SubsystemModel::applySettings()");
        const int aNext = sub.indexOf("int SubsystemModel::applySettingsForUi()", af + 10);
        QVERIFY(af >= 0 && aNext > af);
        const QByteArray apply = sub.mid(af, aNext - af);
        QVERIFY2(apply.contains("e.reg == PT::MODULE_ADDR"), "applySettings 未排除只读模块地址");
        QVERIFY2(apply.contains("m_settingDispatchFn"), "applySettings 未按实际入队结果返回");

        QFile core(srcDir + QStringLiteral("/backend/app_core.cpp"));
        QVERIFY2(core.open(QIODevice::ReadOnly), "无法读取 app_core.cpp");
        QVERIFY2(core.readAll().contains("attachSettingDispatch("),
                 "AppCore 未注入同步派发回调（零帧入队无法反馈到 QML）");

        QFile page(srcDir + QStringLiteral("/qml/pages/ParamSettings.qml"));
        QVERIFY2(page.open(QIODevice::ReadOnly), "无法读取 ParamSettings.qml");
        const QByteArray qml = page.readAll();
        QVERIFY2(!qml.contains("commitRange(\"moduleAddr\""),
                 "ParamSettings.qml 仍允许编辑模块地址");
        QVERIFY2(qml.contains("只读"), "ParamSettings.qml 未标注模块地址只读");
    }

    // ---------------- 审计修复 B2：认证身份快照在所有出口清空 ----------------
    void authSnapshotClearedOnAllExits()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        QFile core(srcDir + QStringLiteral("/backend/app_core.cpp"));
        QVERIFY2(core.open(QIODevice::ReadOnly), "无法读取 app_core.cpp");
        const QByteArray all = core.readAll();

        const int fn = all.indexOf("void AppCore::executeAuth(");
        QVERIFY(fn >= 0);
        const int next = all.indexOf("\nvoid AppCore::", fn + 10);
        const QByteArray exec = all.mid(fn, next > fn ? next - fn : -1);
        // 进入即清旧快照 + RAII 守卫兜住所有 return 出口
        QVERIFY2(exec.contains("AuthSnapshotGuard"), "executeAuth 缺少统一清理守卫");
        QVERIFY2(exec.contains("setAuthContext(QString())"),
                 "executeAuth 未在入口/出口清空身份快照");

        const int inv = all.indexOf("void AppCore::invalidateAuth(");
        QVERIFY(inv >= 0);
        const int invNext = all.indexOf("\nvoid AppCore::", inv + 10);
        const QByteArray invBody = all.mid(inv, invNext > inv ? invNext - inv : -1);
        QVERIFY2(invBody.contains("setAuthContext(QString())"),
                 "invalidateAuth 未清空身份快照");
    }

    // ---------------- 审计修复 B5：柜内冷抓 ROI 不二次裁切 ----------------
    void cabinetColdGrabNoDoubleRoiCrop()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        QFile src(srcDir + QStringLiteral("/backend/inference_manager.cpp"));
        QVERIFY2(src.open(QIODevice::ReadOnly), "无法读取 inference_manager.cpp");
        const QByteArray all = src.readAll();
        const int fn = all.indexOf("void CabinetTask::process(");
        QVERIFY(fn >= 0);
        const int next = all.indexOf("\nvoid CabinetTask::", fn + 10);
        const QByteArray body = all.mid(fn, next > fn ? next - fn : -1);
        QVERIFY2(!body.contains("spec.roi ="),
                 "冷抓仍向 CaptureSpec 传 ROI（videocrop 一次 + gridFromImage 再一次）");
        QVERIFY2(body.contains("gridFromImage(img, roi)"),
                 "冷抓网格化未使用与基线一致的归一化 ROI");
    }

    // ---------------- 审计修复 B6：后台维护完成后失效统计缓存 ----------------
    void auditMaintAsyncInvalidatesStatsCache()
    {
        const QString path = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                             + QStringLiteral("/../src/backend/auditlog.cpp");
        QFile f(path);
        QVERIFY2(f.open(QIODevice::ReadOnly), "无法读取 auditlog.cpp");
        const QByteArray body = f.readAll();
        const int fn = body.indexOf("void AuditLog::maintainAsync(");
        QVERIFY(fn >= 0);
        const int next = body.indexOf("\nQVariantMap AuditLog::stats", fn + 10);
        QVERIFY(next > fn);
        const QByteArray seg = body.mid(fn, next - fn);
        QVERIFY2(seg.contains("invalidateStats()"),
                 "maintainAsync 线程结束后未失效统计缓存");
    }

    // ---------------- 审计修复 B7：审计写入遇锁超时不丢行 ----------------
    void auditWriteRetriesOnBusyInsteadOfDropping()
    {
        const QString srcDir = QFileInfo(QString::fromLatin1(__FILE__)).absolutePath()
                               + QStringLiteral("/../src");
        QFile f(srcDir + QStringLiteral("/backend/auditlog.cpp"));
        QVERIFY2(f.open(QIODevice::ReadOnly), "无法读取 auditlog.cpp");
        const QByteArray body = f.readAll();
        QVERIFY2(body.contains("PRAGMA busy_timeout=15000"),
                 "审计连接 busy_timeout 未提高到 15000ms");
        QVERIFY2(body.contains("m_pendingWrites.append("),
                 "write() 未把记录放入待补写队列");
        QVERIFY2(body.contains("scheduleWriteRetry()"),
                 "写入失败后未安排定时重试");
        QVERIFY2(body.contains("void AuditLog::flushPendingWrites()"),
                 "缺少待补写队列 flush 实现");
        const int fl = body.indexOf("void AuditLog::flushPendingWrites()");
        const int fn = body.indexOf("void AuditLog::write(", fl);
        QVERIFY(fl >= 0 && fn > fl);
        const QByteArray flush = body.mid(fl, fn - fl);
        QVERIFY2(flush.contains("m_pendingWrites.remove(0, done)"),
                 "补写成功后未移除已写队列项");
        QVERIFY2(flush.contains("scheduleWriteRetry()"),
                 "补写失败后未继续安排重试");
    }
};

QTEST_GUILESS_MAIN(PureLogicTest)
#include "tst_pure.moc"
