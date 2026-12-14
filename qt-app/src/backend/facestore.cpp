// 人脸库访问层——参考实现（QtSql），供合入 qt-app 时直接使用或按需裁剪。
// 与 facestore.h 配对；写法与 auditlog.cpp 保持一致（命名连接 + 一个库一个文件）。

#include "facestore.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSqlError>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QVariant>
#include <QtMath>

#include <cmath>

namespace {
const char* kConn = "ddcj_face";

QByteArray toBlob(const QVector<float>& v)
{
    return QByteArray(reinterpret_cast<const char*>(v.constData()),
                      static_cast<int>(v.size() * sizeof(float)));
}

QVector<float> fromBlob(const QByteArray& blob)
{
    const int n = blob.size() / static_cast<int>(sizeof(float));
    QVector<float> v(n);
    if (n > 0) memcpy(v.data(), blob.constData(), static_cast<size_t>(n) * sizeof(float));
    return v;
}

QVector<float> normalized(QVector<float> v)
{
    float sum = 0.0f;
    for (float x : v) sum += x * x;
    const float n = std::sqrt(sum) + 1e-12f;
    for (float& x : v) x /= n;
    return v;
}
}  // namespace

namespace {
// K15：库写最终门禁，未知/缺失角色 fail-closed。密码管理员路径也必须在 AppCore
// 转成 admin 快照后才可写库，库层不接受“密码已输入”这类不可验证的自报文本。
bool authorizedAdminWrite(const QString& actorName, const QString& actorRole)
{
    return !actorName.trimmed().isEmpty() && actorRole == QStringLiteral("admin");
}
bool knownPersonRole(const QString& role)
{
    return role == QStringLiteral("admin") || role == QStringLiteral("operator");
}
}

FaceStore::FaceStore(const QString& dbPath)
{
    m_path = dbPath;
    if (m_path.isEmpty())
        m_path = QCoreApplication::applicationDirPath() + QStringLiteral("/data/face/face.db");
}

FaceStore::~FaceStore()
{
    if (QSqlDatabase::contains(QString::fromLatin1(kConn))) {
        {
            // 副本必须先出作用域：Qt 在 removeDatabase 时若发现还有 QSqlDatabase 活着，
            // 会告警"connection is still in use"并让残留对象后续查询踩已释放连接。
            QSqlDatabase d = QSqlDatabase::database(QString::fromLatin1(kConn), false);
            if (d.isOpen()) d.close();
        }
        QSqlDatabase::removeDatabase(QString::fromLatin1(kConn));
    }
}

bool FaceStore::open(QString* err)
{
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QString::fromLatin1(kConn));
    QSqlDatabase db = QSqlDatabase::database(QString::fromLatin1(kConn), false);
    db.setDatabaseName(m_path);
    if (!db.open()) {
        if (err) *err = db.lastError().text();
        return false;
    }
    QSqlQuery q(db);
    q.exec(QStringLiteral("PRAGMA journal_mode = WAL"));
    q.exec(QStringLiteral("PRAGMA foreign_keys = ON"));
    if (!ensureSchema(err)) return false;
    // ★ G-063（2026-12-09）：存量库一次性清理"无脸 person"（旧实现无事务时留下的孤儿）。
    //   清理后姓名 UNIQUE 释放，同名重新录入不会再命中孤儿行；人数口径也随之唯一。
    QSqlQuery purge(db);
    purge.exec(QStringLiteral(
        "DELETE FROM people WHERE NOT EXISTS"
        " (SELECT 1 FROM faces WHERE faces.person_id = people.id)"));
    return true;
}

bool FaceStore::ensureSchema(QString* err)
{
    static const char* kDdl[] = {
        "CREATE TABLE IF NOT EXISTS people("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL UNIQUE,"
        " role TEXT NOT NULL DEFAULT 'operator',"
        " note TEXT DEFAULT '',"
        " created_at TEXT NOT NULL,"
        " updated_at TEXT)",
        "CREATE TABLE IF NOT EXISTS faces("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " person_id INTEGER NOT NULL REFERENCES people(id) ON DELETE CASCADE,"
        " photo_path TEXT NOT NULL UNIQUE,"
        " embedding BLOB NOT NULL,"
        " quality REAL DEFAULT 0,"
        " created_at TEXT NOT NULL)",
        "CREATE INDEX IF NOT EXISTS idx_faces_person ON faces(person_id)",
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)",
        "INSERT OR IGNORE INTO meta(key, value) VALUES ('match_threshold', '0.363')",
        "INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', '1')",
    };
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    for (const char* s : kDdl) {
        if (!q.exec(QString::fromLatin1(s))) {
            m_ready = false;
            if (err) *err = q.lastError().text();
            return false;
        }
    }
    m_ready = true;
    return true;
}

bool FaceStore::enroll(const QString& name, const QString& role,
                       const QString& photoPath, const QVector<float>& embedding,
                       const QString& actorName, const QString& actorRole,
                       QString* err, float quality)
{
    if (!m_ready) { if (err) *err = QStringLiteral("数据库未打开"); return false; }
    if (!authorizedAdminWrite(actorName, actorRole)) {
        if (err) *err = QStringLiteral("仅管理员可录入或修改人员角色");
        return false;
    }
    if (!knownPersonRole(role)) {
        if (err) *err = QStringLiteral("目标角色缺失或未知，已拒绝");
        return false;
    }
    // ★ 第二轮审计 K20（2026-12-12）：入库先验向量合法性。
    //   坏向量一旦进库就被 loadAll 当候选，match 只算"共同前缀"余弦 → 1 维坏模板
    //   可拿满分。入库是唯一能彻底挡住它的地方，读库/match 再各挡一道纵深。
    if (!validEmbedding(embedding)) {
        if (err) *err = QStringLiteral("特征向量非法：必须恰为 %1 维且各元素有限，"
                                       "实际 %2 维").arg(kDim).arg(embedding.size());
        return false;
    }
    QSqlDatabase db = QSqlDatabase::database(QString::fromLatin1(kConn), false);
    const QString now = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));

    // ★ G-063（2026-12-09）：people/faces 两条 INSERT 包进同一事务。
    //   原来"先插 people 再插 faces、中间失败直接 return"，会在库里留下无脸的
    //   person：loadAll() 的 JOIN 看不到它（界面与比对候选都没有），personCount()
    //   却算它 —— 自检 3 人、界面 2 人；且姓名被 UNIQUE 占住，下次录入同名会命中孤儿行。
    //   事务是原子的：任何一步失败整体回滚，"人数"只有一种真相。
    if (!db.transaction()) {
        if (err) *err = db.lastError().text();
        return false;
    }
    auto fail = [&](const QString& why) {
        db.rollback();
        if (err) *err = why;
        return false;
    };

    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT id FROM people WHERE name = ?"));
    q.addBindValue(name);
    if (!q.exec()) return fail(q.lastError().text());
    int pid = -1;
    bool newPerson = false;
    if (q.next()) {
        pid = q.value(0).toInt();
        // ★ G-154（2026-12-10）：同名重录时 role 原来**不更新** —— 界面把某人从
        //   "运维"改成"管理员"后再录一张，库里角色永远是第一次录入时的值，
        //   而界面显示的是从库里读回来的旧角色，看起来像"改了没用"。
        //   role 是人员属性（不是每张脸各自的数据），重录应视为 upsert：
        //   调用方给了非空角色且与库内不同才 UPDATE（updated_at 一并刷新）。
        if (!role.isEmpty()) {
            QSqlQuery up(db);
            up.prepare(QStringLiteral(
                "UPDATE people SET role = ?, updated_at = ? WHERE id = ? AND role <> ?"));
            up.addBindValue(role);
            up.addBindValue(now);
            up.addBindValue(pid);
            up.addBindValue(role);
            if (!up.exec()) return fail(up.lastError().text());
        }
    } else {
        QSqlQuery ins(db);
        ins.prepare(QStringLiteral(
            "INSERT INTO people(name, role, created_at) VALUES(?, ?, ?)"));
        ins.addBindValue(name);
        ins.addBindValue(role.isEmpty() ? QStringLiteral("operator") : role);
        ins.addBindValue(now);
        if (!ins.exec()) return fail(ins.lastError().text());
        pid = ins.lastInsertId().toInt();
        newPerson = true;
    }

    QSqlQuery f(db);
    f.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO faces(person_id, photo_path, embedding, quality, created_at)"
        " VALUES(?, ?, ?, ?, ?)"));
    f.addBindValue(pid);
    f.addBindValue(photoPath);
    f.addBindValue(toBlob(normalized(embedding)));
    // ★ G-074（2026-12-09）：faces.quality 原来建了列却恒 0，坏样本无法筛选。
    f.addBindValue(double(quality));
    f.addBindValue(now);
    if (!f.exec()) return fail(f.lastError().text());
    if (f.numRowsAffected() <= 0) {
        // INSERT OR IGNORE 被忽略 = photo_path 已被另一条记录占用。
        // 照片路径是 UNIQUE 业务键，同名重录应换新文件名；这里必须视为失败，
        // 且若 person 是本次新建的，回滚掉，否则又是"无脸 person"。
        // ★ G-154（2026-12-10）：录入文件名精确到秒（enroll_yyyyMMdd_hhmmss.jpg），
        //   同一秒内连点两次「录入」会撞同一个路径。原本文案只说"路径已被占用"，
        //   用户看到的是"录入失败"却不知道重试一次就行 —— 现在把真实原因写清。
        return fail(newPerson
                        ? QStringLiteral("照片已存在（同一秒内重复录入），本次新建的人员已回滚，请稍后重试：%1").arg(photoPath)
                        : QStringLiteral("该照片已存在（同一秒内重复录入），未新增人脸，请稍后重试：%1").arg(photoPath));
    }
    if (!db.commit()) return fail(db.lastError().text());
    return true;
}

FaceStore::Quality FaceStore::assessQuality(float detScore, float faceW, float faceH,
                                           float eyeDistPx, float frameW, double sharpness,
                                           bool sharpnessValid, bool boxValid)
{
    Quality q;
    if (detScore < kMinDetScore) { q.code = "low_quality"; return q; }
    const float minSide = qMin(faceW, faceH);
    // M06：boxValid=false 表示框不可用，不能把 0 边长当成“很远但通过”。
    if (!boxValid || frameW <= 0.0f || minSide < frameW * kMinFaceFrac) { q.code = "far_face"; return q; }
    // 明确降级：缺少关键点时保留其它检测/尺寸门槛；实测有效眼距过小仍拒绝。
    if (eyeDistPx > 0.0f && eyeDistPx < frameW * kMinEyeFrac) { q.code = "far_face"; return q; }
    // M06：实测零清晰度必须拒绝；false 才代表未测量并按上述门槛降级。
    if (sharpnessValid && (!std::isfinite(sharpness) || sharpness < double(kMinSharpness))) {
        q.code = "blurry"; return q;
    }
    q.ok = true;
    return q;
}

bool FaceStore::allowsAppend(const QString& newName, const FaceStore::Match& duplicate)
{
    return duplicate.matched && !newName.trimmed().isEmpty()
        && duplicate.name.trimmed() == newName.trimmed();
}

FaceStore::RemoveResult FaceStore::removePerson(const QString& name,
                                                const QString& actorName,
                                                const QString& actorRole, QString* err)
{
    if (!m_ready) { if (err) *err = QStringLiteral("数据库未打开"); return RemoveResult::SqlError; }
    if (!authorizedAdminWrite(actorName, actorRole)) {
        if (err) *err = QStringLiteral("仅管理员可删除人员");
        return RemoveResult::SqlError;
    }
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    q.prepare(QStringLiteral("DELETE FROM people WHERE name = ?"));
    q.addBindValue(name);
    if (!q.exec()) {
        // ★ K19：SQL 执行失败是**故障**，不是"没这个人"。调用方据此决定
        //   要不要碰照片目录 —— SQL 失败时碰了就是"库还在、目录没了"。
        if (err) *err = q.lastError().text();
        return RemoveResult::SqlError;
    }
    // 0 行受影响才是"库里确实没有这个人"（此时删目录是安全的收尾）。
    return q.numRowsAffected() > 0 ? RemoveResult::Deleted : RemoveResult::NotFound;
}

bool FaceStore::setRole(const QString& name, const QString& role,
                        const QString& actorName, const QString& actorRole, QString* err)
{
    if (!m_ready) { if (err) *err = QStringLiteral("数据库未打开"); return false; }
    if (!authorizedAdminWrite(actorName, actorRole)) {
        if (err) *err = QStringLiteral("仅管理员可修改人员角色");
        return false;
    }
    if (!knownPersonRole(role) || role.isEmpty()) {
        if (err) *err = QStringLiteral("目标角色缺失或未知，已拒绝");
        return false;
    }
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    q.prepare(QStringLiteral("UPDATE people SET role = ?, updated_at = ? WHERE name = ?"));
    q.addBindValue(role);
    q.addBindValue(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    q.addBindValue(name);
    if (!q.exec()) { if (err) *err = q.lastError().text(); return false; }
    return q.numRowsAffected() > 0;
}

QVector<FaceStore::Person> FaceStore::loadAll() const
{
    QVector<Person> out;
    if (!m_ready) return out;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    if (!q.exec(QStringLiteral(
            "SELECT p.name, p.role, f.embedding FROM faces f"
            " JOIN people p ON p.id = f.person_id ORDER BY p.id")))
        return out;

    QHash<QString, int> index;
    int badRows = 0;
    while (q.next()) {
        const QString name = q.value(0).toString();
        const QString role = q.value(1).toString();
        const QVector<float> e = fromBlob(q.value(2).toByteArray());
        // ★ 第二轮审计 K20（2026-12-12）：读库时逐行验合法性，坏行不进候选集。
        //   原实现只排除空向量；损坏库/错误迁移留下的 1 维或含 NaN 的 embedding
        //   会被当成合法模板参与 1:N 比对（见 validEmbedding 的说明）。
        //   这里刻意只跳过、不删除也不改库：损坏行的处置要留证据给人看，
        //   静默清洗会让"为什么这人认不出来"无从追查。
        if (!validEmbedding(e)) {
            if (!e.isEmpty()) ++badRows;
            continue;
        }
        auto it = index.find(name);
        if (it == index.end()) {
            Person p;
            p.name = name;
            p.role = role;
            // ★ G-064（2026-12-09）：保留每条向量，不再求和平均。embedding 只是兼容字段。
            p.embeddings.append(e);
            p.embedding = e;
            p.faceCount = 1;
            index.insert(name, out.size());
            out.append(p);
        } else {
            Person& p = out[it.value()];
            p.embeddings.append(e);
            ++p.faceCount;
        }
    }
    if (badRows > 0) {
        qWarning() << "[人脸库] 跳过" << badRows
                   << "条非法 embedding（维度 != 128 或含 NaN/Inf），未进入比对候选；"
                   << "库可能损坏或被外部写入，请在人脸自检/文件管理中核查";
    }
    return out;
}

FaceStore::Match FaceStore::match(const QVector<float>& embedding,
                                  const QVector<Person>& candidates, float threshold)
{
    Match m;
    // ★ G-075（2026-12-09）：入口做范数校验。match 是 Q_INVOKABLE 暴露给 QML 的，
    //   从 QVariantList 重建的向量不保证已归一化；零范数直接判"不相似"，
    //   非 1 范数先归一化，避免"点积 ≠ 余弦"把授权分数静默算错。
    // ★ 第二轮审计 K20（2026-12-12）：维度和有限值也要在这里挡。
    //   调用方（QML / 其它模块手工构造的 Person）不一定经过 loadAll()，
    //   而 match 才是真正决定"能不能通过认证"的那一步。
    if (!validEmbedding(embedding)) return m;
    const float nq = norm(embedding);
    if (nq <= 1e-6f) return m;
    QVector<float> q = embedding;
    if (nq < 0.999f || nq > 1.001f) {
        for (float& x : q) x /= nq;
    }

    for (const Person& p : candidates) {
        // ★ G-064（2026-12-09）：逐人取所有模板的最大相似度。多张照只有在"任一张像"
        //   时才该提升命中率；均值模板会把两张不相似的向量稀释成谁都不像的折中值。
        // ★ K20：非法模板直接跳过 —— 一条 1 维同号向量与任何首维为正的查询
        //   余弦都是 1，会把这人的分数顶到阈值以上。宁可不命中，也不能认错人。
        float best = -1.0f;
        if (!p.embeddings.isEmpty()) {
            for (const QVector<float>& v : p.embeddings) {
                if (!validEmbedding(v)) continue;
                best = qMax(best, cosine(q, v));
            }
        } else if (!p.embedding.isEmpty()) {
            if (validEmbedding(p.embedding))
                best = cosine(q, p.embedding);   // 兼容外部手工构造的 Person
        }
        if (best > m.score) { m.score = best; m.name = p.name; m.role = p.role; }
    }
    m.matched = !m.name.isEmpty() && m.score >= threshold;
    return m;
}

bool FaceStore::validEmbedding(const QVector<float>& v)
{
    // 维度必须恰为 kDim：短向量会让共同前缀余弦失去意义（见 K20 说明），
    // 长向量同样不该出现 —— 两个不同模型拼出来的向量不能互相比较。
    if (v.size() != kDim) return false;
    for (float x : v) {
        // std::isfinite 同时排除 NaN 与 ±Inf：NaN 参与比较恒为 false，
        // 会让 m.score 的比较逻辑静默错向（比"算错"更难发现）。
        if (!std::isfinite(x)) return false;
    }
    // 范数必须可归一化：全 0 向量没有方向，不能当模板。
    return norm(v) > 1e-6f;
}

float FaceStore::norm(const QVector<float>& v)
{
    double sum = 0.0;
    for (float x : v) sum += double(x) * x;
    return float(std::sqrt(sum));
}

float FaceStore::cosine(const QVector<float>& a, const QVector<float>& b)
{
    // ★ G-075（2026-12-09）：原实现只算点积，隐含"a、b 已 L2 归一化"契约，
    //   契约一破分数就静默错。这里改算真实余弦：分母带两范数，零范数返回 0。
    // ★ 第二轮审计 K20（2026-12-12）：两边维度不等时一律返回 0，不再按
    //   "共同前缀"计算。原来取 qMin(a.size,b.size)：一条 1 维正数模板与任何
    //   首维为正的查询余弦都是 1，足以越过认证阈值 —— 这是把缺陷从"算错分"
    //   升级成"认错人"的那一步。维度不等只能说明两条向量不可比，不该有分数。
    if (a.size() != b.size() || a.isEmpty()) return 0.0f;
    const int n = a.size();
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return 0.0f;
        dot += double(a[i]) * b[i];
        na  += double(a[i]) * a[i];
        nb  += double(b[i]) * b[i];
    }
    if (na <= 1e-12 || nb <= 1e-12) return 0.0f;
    const double s = dot / (std::sqrt(na) * std::sqrt(nb));
    if (!std::isfinite(s)) return 0.0f;
    return float(qBound(-1.0, s, 1.0));
}

QStringList FaceStore::people() const
{
    QStringList names;
    if (!m_ready) return names;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    // ★ G-063（2026-12-09）：与 loadAll() 同一 JOIN 口径 —— 只列"真的有脸"的人，
    //   避免界面/人数出现库里实际不可用于比对的名字。
    if (q.exec(QStringLiteral(
            "SELECT DISTINCT p.name FROM faces f"
            " JOIN people p ON p.id = f.person_id ORDER BY p.id")))
        while (q.next()) names << q.value(0).toString();
    return names;
}

int FaceStore::personCount() const
{
    if (!m_ready) return 0;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    // ★ G-063（2026-12-09）：人数按 JOIN 计（有脸才算一个人），与 loadAll() 完全一致。
    //   旧实现数 people 全表，无脸孤儿会让"自检人数"大于界面人数。
    return (q.exec(QStringLiteral(
                "SELECT COUNT(DISTINCT f.person_id) FROM faces f"
                " JOIN people p ON p.id = f.person_id"))
            && q.next()) ? q.value(0).toInt() : 0;
}

int FaceStore::faceCount() const
{
    if (!m_ready) return 0;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    return (q.exec(QStringLiteral("SELECT COUNT(*) FROM faces")) && q.next())
               ? q.value(0).toInt() : 0;
}

float FaceStore::threshold() const
{
    if (!m_ready) return 0.363f;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    if (q.exec(QStringLiteral("SELECT value FROM meta WHERE key = 'match_threshold'")) && q.next()) {
        const float v = q.value(0).toFloat();
        // ★ 第二轮审计 K20 补充（2026-12-12）：读也要兜底。库被外部改坏成 NaN/0/2
        //   时，`score >= threshold` 要么恒 false（谁都认不出）要么恒 true（谁都能过），
        //   两种都必须落回默认阈值，而不是带病运行。
        if (std::isfinite(v) && v > 0.0f && v <= 1.0f) return v;
        qWarning() << "[人脸库] match_threshold 非法（读到" << v
                   << "，合法范围 0~1），回退默认 0.363；请在自检中核查该库";
    }
    return 0.363f;
}

bool FaceStore::setThreshold(float value)
{
    if (!m_ready) return false;
    // ★ 第二轮审计 K20 补充（2026-12-12）：拒绝非有限值与越界值。
    //   调用方 FaceService::setThreshold 的 `value <= 0.0 || value > 1.0` 对 NaN
    //   恒为 false（NaN 参与任何比较都是 false）→ NaN 会原样传到这里写库。
    //   阈值一旦变成 NaN，match 里的 `score >= threshold` 恒 false，整个人脸
    //   授权链静默全拒 —— 现场表现是"谁都认不出来"，而日志里没有任何线索。
    if (!std::isfinite(value) || value <= 0.0f || value > 1.0f) return false;
    QSqlQuery q(QSqlDatabase::database(QString::fromLatin1(kConn), false));
    q.prepare(QStringLiteral("INSERT OR REPLACE INTO meta(key, value) VALUES('match_threshold', ?)"));
    q.addBindValue(QString::number(value, 'f', 3));
    return q.exec();
}
