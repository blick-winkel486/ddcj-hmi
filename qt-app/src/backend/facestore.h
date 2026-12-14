// 人脸库访问层（QtSql 风格）——板端待合入 qt-app/src/backend/。
//
// 设计要点：
//  1. 与 auditlog.cpp 同一套写法：QSqlDatabase + 命名连接（"ddcj_face"），不引入 sqlite3 C API；
//  2. 一个进程只开一个连接、只写一个库文件，避免 database is locked；
//  3. QtSql 的连接属于创建它的线程——**所有 FaceStore 调用必须在同一个线程**
//     （建议主线程；AI 线程只负责产出 embedding，通过信号交给主线程入库）。
//  4. 照片不入库：faces.photo_path 是相对 data/face/ 的路径，人可直接在文件管理器里看/删。
//
// 与 op_log 的对接：本类只负责"认人"，授权结果由调用方写 op_log
// （auth='face'、user=姓名）。详见 INTEGRATION.md。

#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

class FaceStore {
public:
    // 一个已入库、可参与比对的人
    // ★ G-064（2026-12-09）：同名多张脸不再求"折中均值模板"——多姿态/光照的
    //   embedding 取均值后，与本人任一张实际照的相似度反而低于两张单照各自最高值，
    //   等于同时抬高 FAR/FRR。改为保留全部向量，match 时逐人取 max。
    struct Person {
        QString          name;
        QString          role;        // operator / admin
        QVector<float>   embedding;   // 兼容字段：第一张脸的向量（已 L2 归一化）
        QVector<QVector<float>> embeddings;  // 该人全部向量；match 用这个
        int              faceCount = 0;
    };

    struct Match {
        bool    matched = false;
        QString name;                 // 最相似的人
        QString role;
        float   score = 0.0f;         // 余弦相似度
    };

    explicit FaceStore(const QString& dbPath = QString());   // 默认 <app>/data/face/face.db
    ~FaceStore();

    // 建库/建表（幂等）。失败时 err 里带原因。
    bool open(QString* err = nullptr);
    bool isReady() const { return m_ready; }
    QString dbPath() const { return m_path; }

    // 录入一张脸：photoPath 相对 data/face/，embedding 必须已归一化。
    // 同名重复录入不会覆盖，而是新增一条（loadAll() 会保留多向量）。
    // ★ G-063（2026-12-09）：people + faces 两条写入在同一事务里，任一步失败整体回滚，
    //   不会再留下"有 people 无 faces"的孤儿记录（照片路径冲突也算失败）。
    // ★ G-074（2026-12-09）：quality 是检测阶段的 YuNet 置信度（0~1），写入 faces.quality，
    //   供后续筛选"该重录谁"；默认 0 = 调用方未提供（兼容旧调用）。
    // K15：库层最终门禁。actor 缺失/非 admin、角色非 admin/operator 均拒绝。
    bool enroll(const QString& name, const QString& role,
                const QString& photoPath, const QVector<float>& embedding,
                const QString& actorName = QString(), const QString& actorRole = QString(),
                QString* err = nullptr, float quality = 0.0f);

    // ★ G-074（2026-12-09）：录入质量门槛的纯判据（阈值是保守初值，真机按现场光照标定）。
    //   放在库层是为了可单测：一张糊图 / 侧 45° / 背光入库后会永久拉低该人识别率。
    struct Quality {
        bool        ok = false;
        const char* code = "ok";   // ok / low_quality / far_face / blurry
    };
    static constexpr float kMinDetScore  = 0.60f;   // YuNet 置信度下限
    static constexpr float kMinFaceFrac  = 0.08f;   // 脸最短边 < 帧宽 8% → 太远
    static constexpr float kMinEyeFrac   = 0.06f;   // 双眼距 < 帧宽 6% → 太远/侧脸
    static constexpr float kMinSharpness = 10.0f;   // 脸区水平梯度能量下限（概率模糊）
    // eyeDistPx/sharpness 传 0 表示"未取到"，该项不参与判定。
    static Quality assessQuality(float detScore, float faceW, float faceH,
                                 float eyeDistPx, float frameW, double sharpness,
                                 bool sharpnessValid = true, bool boxValid = true);
    // K15/M05：同姓名追加姿态模板放行；跨姓名达到 0.55 才拒绝。
    static bool allowsAppend(const QString& newName, const FaceStore::Match& duplicate);

    // 删除某人及其全部照片记录。库记录由本函数删；本函数不碰文件系统。
    // ★ G-014（2026-12-09）：照片目录 data/face/<name>/ 已由 FaceService::removeFaceByName
    //   在删库成功之后同步清理（旧注释写"调用方负责删"，但没有任何调用方实现，
    //   契约悬空导致照片永久残留）。
    // ★ 第二轮审计 K19（2026-12-12）：返回 bool 把**两种完全不同的失败**混成了一种：
    //   "SQL 执行失败"（库只读/锁冲突/磁盘满）与"0 行受影响 = 没有这个人"。
    //   调用方 FaceService::removeFaceByName 据此在目录可删时报"无此人，已清理"，
    //   于是 SQL 失败时**目录被删、库里人还在** —— 库图一致性彻底破坏，
    //   而且用户看到的是"已清理"，不会去查库。
    //   现在拆成三态：Deleted / NotFound / SqlError，只有前两种允许碰目录。
    enum class RemoveResult { Deleted, NotFound, SqlError };
    RemoveResult removePerson(const QString& name, const QString& actorName = QString(),
                              const QString& actorRole = QString(), QString* err = nullptr);
    bool setRole(const QString& name, const QString& role,
                 const QString& actorName = QString(), const QString& actorRole = QString(),
                 QString* err = nullptr);

    // 读取全部人员（同名多张脸取平均后归一化）。供缓存到内存，勿每帧调用。
    QVector<Person> loadAll() const;

    // 在给定候选集上做 1:N 比对；threshold 常取自 threshold()。
    // ★ G-075（2026-12-09）：入口自带范数防护 —— query 未归一化时先归一化；
    //   零范数/空向量直接判为不匹配，不再让"点积 ≠ 余弦"静默算错分数。
    static Match match(const QVector<float>& embedding,
                       const QVector<Person>& candidates, float threshold);

    // 在人脸库访问层里，这四项是入库/读库/比对三层的统一合法性判据。
    static constexpr int kDim = 128;   // SFace 输出维度（点表固定，不可配）

    QStringList people() const;
    int personCount() const;
    int faceCount() const;

    // ★ 第二轮审计 K20（2026-12-12）：embedding 合法性判据，抽出成纯函数以便单测。
    //   为什么必须三层都校验：`cosine` 原来对两向量取 `qMin(a.size,b.size)` 只算
    //   共同前缀 —— 一条 1 维、首维为正的坏模板，与任何首维为正的查询余弦都是 1，
    //   直接越过认证阈值把人认出来。损坏库 / 错误迁移 / 外部写入都能造出这种行，
    //   所以"库里的向量"不能默认可信。要求：恰好 kDim 维、逐元素有限（非 NaN/Inf）、
    //   且 L2 范数可归一化。
    static bool validEmbedding(const QVector<float>& v);

    float threshold() const;                 // meta.match_threshold，默认 0.363
    bool  setThreshold(float value);         // 标定后写回库

    // 余弦相似度。★ G-075（2026-12-09）：不再要求输入先 L2 归一化 —— 内部按
    //   真实余弦（点积 / 两范数）计算；空/零范数向量返回 0。
    static float cosine(const QVector<float>& a, const QVector<float>& b);
    static float norm(const QVector<float>& v);

private:
    bool ensureSchema(QString* err);
    QString m_path;
    bool    m_ready = false;
};
