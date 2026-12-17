// ============================================================
// 人脸库服务实现
// ============================================================

#include "face_service.h"
#include "aivision.h"
#include "path_safety.h"
#include "frame_watch.h"   // K08：识别证据的取帧单调时刻

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QDir>
#include <QFile>        // ★ K18：临时文件清理 / 原子改名
#include <QLineF>
#include <QThread>

#include <atomic>       // ★ K18：同秒录入的单调序号
#include <cstddef>
#include <cmath>

FaceService::FaceService(QObject* parent) : QObject(parent) {}

// K26：只有等待超时的堆对象才保留存储。正常 delete 不受影响。
void FaceService::operator delete(void* p) noexcept
{
    if (!p) return;
    if (worker_lifecycle::takePreservedAddress(p)) return;
    ::operator delete(p);
}

void FaceService::operator delete(void* p, std::size_t) noexcept
{
    FaceService::operator delete(p);
}

// ★ 2026-12-09 G-017：safeDirName 已迁出到 path_safety.h/.cpp（安全相关纯函数，
//   独立后才有单测；原匿名 namespace 定义已删除，行为不变）。

FaceService::~FaceService() {
    // K26：先撤销结果交付，再停止新任务/请求取消/有界等待。
    // 弱上下文是启动 worker 前建立的，worker 不捕获裸 this。
    m_lifecycle.detach();
    if (m_faceThread) m_faceThread->requestInterruption();
    if (QThread* t = m_faceThread.data()) {
        const int left = worker_lifecycle::remainingWaitMs(
            worker_lifecycle::Clock::now() + std::chrono::seconds(8),
            worker_lifecycle::Clock::now(), 8000);
        if (!t->wait(left)) {
            // 阻塞的 QProcess/RKNN 调用不能强制取消。保留字节存储，且不继续
            // QObject/值成员析构；worker 的迟到回投在应用 context 内因 detach 丢弃。
            // 只到进程退出：不释放、不访问，避免 UAF；正常路径不付此代价。
            qWarning() << "[人脸] 后台线程退出超时：保留服务存储并丢弃迟到结果";
            worker_lifecycle::markPreservedAddress(this);
        }
    }
    warmStop();
}

bool FaceService::open()
{
    // FaceStore 用独立的 QSqlDatabase 连接（ddcj_face），与 audit / history 互不干扰。
    // open 失败不致命：只是没有人脸授权，授权流程退回密码兜底（点表 0x0039）。
    QString fe;
    if (!m_faces.open(&fe)) {
        qWarning() << "[人脸] 库不可用，授权退回密码兜底:" << fe;
        return false;
    }
    load();
    qInfo() << "[人脸] 库就绪：" << m_faces.personCount() << " 人 /"
            << m_faces.faceCount() << " 张，阈值" << m_faces.threshold();
    return true;
}

void FaceService::load() {
    m_face.clear();
    if (!m_faces.isReady()) { emit changed(); return; }
    // ★ G-064（2026-12-09）：FaceStore::loadAll() 现在保留同名多张脸的每一条向量，
    //   比对时逐人取 max；这里只转成 QML 能绑的列表（name / faces 字段不变）。
    // 界面不再显示假人：库里没录就是空列表，别用造数兜底。
    const QVector<FaceStore::Person> people = m_faces.loadAll();
    for (int i = 0; i < people.size(); ++i) {
        const FaceStore::Person& p = people.at(i);
        // role 库里存 operator/admin，界面显示中文；未知角色原样透传（宁可露原值不造词）。
        QString roleCn = p.role;
        if (p.role == QStringLiteral("admin"))    roleCn = QStringLiteral("管理员");
        else if (p.role == QStringLiteral("operator")) roleCn = QStringLiteral("运维");
        QVariantMap m{
            {"id",   i + 1},              // 屏侧序号（库里真正的 id 是 people.id，这里不暴露）
            {"name", p.name},
            {"role", roleCn},
            {"faces", p.faceCount},
            {"time", QStringLiteral("—")} // 录入时间库里存了但这里暂不读，避免一次多查
        };
        m_face.append(m);
    }
    emit changed();
}

QVariantMap FaceService::info() const {
    QVariantMap m;
    if (!m_faces.isReady()) {
        m["ready"] = false;
        m["note"] = QStringLiteral("人脸库不可用（data/face/face.db 打不开），授权走密码兜底");
        return m;
    }
    m["ready"]  = true;
    m["people"] = m_faces.personCount();
    m["faces"]  = m_faces.faceCount();
    m["threshold"] = m_faces.threshold();
    // ★ G-149（2026-12-10）：note 不再硬编码"模型层已数值验证" —— 模型文件缺失/
    //   RKNN 未链接时自检仍显示"就绪"，违背"没有的不能显示成有"（和界面造数同一类错）。
    //   现在按真实状态拼：rknnBuilt() 判运行时，ensureModel()/ensureSface() 判模型；
    //   两者都有缓存/退避，不会每次都去 init。
    QString note;
    if (!AiVision::rknnBuilt()) {
        note = QStringLiteral("模型层未启用（本机未链接 RKNN），库层就绪");
    } else {
        const bool yunet = AiVision::ensureModel();
        const bool sface = AiVision::ensureSface();
        if (yunet && sface) {
            note = QStringLiteral("模型层（YuNet/SFace）就绪，库层就绪");
        } else {
            note = QStringLiteral("模型层：YuNet %1、SFace %2（细节见 AI 自检），库层就绪")
                       .arg(yunet ? QStringLiteral("就绪") : QStringLiteral("未就绪"),
                            sface ? QStringLiteral("就绪") : QStringLiteral("未就绪"));
        }
    }
    m["note"] = note;
    return m;
}

QString FaceService::enroll(const QString& name, const QString& role,
                                   const QString& photoPath, const QVariantList& embedding,
                                   const QString& actorName, const QString& actorRole,
                                   float quality) {
    if (actorName.trimmed().isEmpty() || actorRole != QStringLiteral("admin"))
        return QStringLiteral("仅管理员可录入或修改人员角色");
    if (!m_faces.isReady())
        return QStringLiteral("人脸库不可用");
    if (name.trimmed().isEmpty())
        return QStringLiteral("姓名不能为空");
    QVector<float> e;
    e.reserve(embedding.size());
    for (const QVariant& v : embedding) e.append(v.toFloat());
    if (e.size() != 128)
        return QStringLiteral("特征维度错误：应为 128 维，得到 %1 维").arg(e.size());

    // ★ 2026-12-11：录入前查重 —— 同一张脸不允许重复入库。
    //   用比识别阈值更严的判据 0.55：SFace 同一人不同帧通常 ≥0.6，不同人 <0.35，
    //   0.55 既不会把"长得像的同事"误拦，也能挡住同一人换名字/反复录入。
    //   命中时直接拒绝并说出是谁，不静默改名入库（否则库里会留两条同一张脸的不同姓名）。
    {
        const FaceStore::Match dup = FaceStore::match(e, m_faces.loadAll(), 0.55f);
        if (dup.matched && !FaceStore::allowsAppend(name.trimmed(), dup))
            return QStringLiteral("该人脸已在库中（%1），不能重复录入").arg(dup.name);
        // M05：同姓名只允许质量合格者追加模板；跨姓名仍按现有 0.55 查重拒绝。
    }

    QString err;
    if (!m_faces.enroll(name.trimmed(), role, photoPath, e, actorName, actorRole, &err, quality))
        return err.isEmpty() ? QStringLiteral("录入失败") : err;
    AuditLog::Rec r;
    r.category = QStringLiteral("系统"); r.action = QStringLiteral("faceEnroll");
    r.target = name.trimmed(); r.val = role;
    r.result = AuditLog::Ok; r.auth = QStringLiteral("admin_handle");
    r.user = actorName; r.src = QStringLiteral("ui");
    if (m_audit) m_audit->write(r);
    load();                       // 刷界面
    return QString();                    // 空 = 成功
}

QVariantMap FaceService::match(const QVariantList& embedding) {
    QVariantMap r;
    if (!m_faces.isReady()) {
        r["matched"] = false;
        r["reason"]  = QStringLiteral("库不可用");
        return r;
    }
    QVector<float> e;
    e.reserve(embedding.size());
    for (const QVariant& v : embedding) e.append(v.toFloat());
    if (e.size() != FaceStore::kDim || !FaceStore::validEmbedding(e)) {
        r["matched"] = false;
        r["reason"]  = QStringLiteral("特征维度错误或含非有限值");
        return r;
    }
    // ★ G-075（2026-12-09）：本接口是 Q_INVOKABLE，QML 从 QVariantList 重建的向量
    //   不保证已归一化。零范数直接拒绝；非单位范数先归一化，避免"点积≠余弦"静默算错。
    const float n = FaceStore::norm(e);
    if (n <= 1e-6f) {
        r["matched"] = false;
        r["reason"]  = QStringLiteral("特征向量非法（零范数）");
        return r;
    }
    if (n < 0.999f || n > 1.001f)
        for (float& x : e) x /= n;
    const FaceStore::Match m = FaceStore::match(e, m_faces.loadAll(), m_faces.threshold());
    r["matched"] = m.matched;
    r["name"]    = m.name;
    r["role"]    = m.role;
    r["score"]   = m.score;
    r["threshold"] = m_faces.threshold();
    return r;
}

QString FaceService::setThreshold(double value) {
    if (!m_faces.isReady())
        return QStringLiteral("人脸库不可用");
    if (!std::isfinite(value) || value <= 0.0 || value > 1.0)
        return QStringLiteral("阈值应在 0~1 之间（余弦相似度）");
    return m_faces.setThreshold(float(value)) ? QString() : QStringLiteral("写库失败");
}

// ★ G-013（2026-12-09）：按姓名删除。屏侧序号 id 只是 load() 生成的列表顺序号 ——
//   列表与库漂移（并发录入/删除、界面持有旧列表未刷新）后，id→姓名 的映射会错位，
//   表现为"点第 N 个人，删掉的是另一个人"。姓名是库内业务键，直接传姓名免掉这层映射。
//   （目录 data/face/<name>/ 的清理见 G-014；这里删库后由下方统一收尾。）
// ★ G-014（2026-12-09）：删库成功后同步删照片目录；删除失败必须有回执，不静默。
//   顺序固定：先删库记录、再删目录 —— 库记录是"这个人还在不在"的唯一真相，
//   目录只是附件；反过来会让"删目录成功、删库失败"留下一条 photo_path 死链。
//   目录不存在（没录过照片 / 已被手工清理）视为已清理成功。
void FaceService::removeFaceByName(const QString& name) {
    emit userNotify(QStringLiteral("请先完成管理员认证，并二次确认删除对象"), false);
    AuditLog::Rec denied;
    denied.category = QStringLiteral("系统"); denied.action = QStringLiteral("faceRemove");
    denied.target = name; denied.result = AuditLog::Blocked;
    denied.reason = QStringLiteral("未提供管理员一次性授权，已拒绝删除");
    denied.src = QStringLiteral("qml");
    if (m_audit) m_audit->write(denied);
}

bool FaceService::removeAuthorized(const QString& name, const QString& actorName,
                                   const QString& actorRole, QString* failureReason)
{
    if (failureReason) failureReason->clear();
    if (actorName.trimmed().isEmpty() || actorRole != QStringLiteral("admin")) {
        const QString why = QStringLiteral("仅管理员可删除人员");
        if (failureReason) *failureReason = why;
        emit userNotify(why, false);
        return false;
    }
    if (m_faceBusy) {
        const QString why = QStringLiteral("人脸采集或识别正在进行，请稍后删除");
        if (failureReason) *failureReason = why;
        emit userNotify(why, false);
        return false;
    }
    const QString trimmed = name.trimmed();
    const QVector<FaceStore::Person> people = m_faces.loadAll();
    bool found = false;
    for (const FaceStore::Person& person : people) {
        if (person.name == trimmed) { found = true; break; }
    }
    if (!found) {
        const QString why = QStringLiteral("删除失败：库里没有「%1」").arg(trimmed);
        if (failureReason) *failureReason = why;
        emit userNotify(why, false);
        return false;
    }
    removeFaceByName(name, actorName, actorRole);
    const QVector<FaceStore::Person> after = m_faces.loadAll();
    for (const FaceStore::Person& person : after) {
        if (person.name == trimmed) {
            if (failureReason) *failureReason = QStringLiteral("人员记录删除失败");
            return false;
        }
    }
    const QString dir = QCoreApplication::applicationDirPath()
        + QStringLiteral("/data/face/") + safeDirName(trimmed);
    if (QDir(dir).exists()) {
        const QString why = QStringLiteral("人员记录已删除，但照片目录未清理：%1").arg(dir);
        if (failureReason) *failureReason = why;
        emit userNotify(why, false);
        return false;
    }
    return true;
}

void FaceService::removeFaceByName(const QString& name, const QString& actorName,
                                    const QString& actorRole) {
    if (!m_faces.isReady()) {
        emit userNotify(QStringLiteral("删除失败：人脸库不可用"), false);
        emit changed();
        return;
    }
    const QString safe = safeDirName(name);
    if (safe.isEmpty()) {
        emit userNotify(QStringLiteral("删除失败：姓名非法"), false);
        return;
    }
    const QString dir = QCoreApplication::applicationDirPath()
        + QStringLiteral("/data/face/") + safe;
    QString err;
    // ★ 第二轮审计 K19（2026-12-12）：先判**库的结果**，再决定要不要碰目录。
    //   原来的顺序是"先算 dbOk，再无条件 `QDir(dir).removeRecursively()`" ——
    //   于是 SQL 失败（库只读/锁冲突/磁盘满）时目录照样被删，
    //   而分支 `else if (dirExisted && dirOk)` 还会报"库里没有此人，已清理残留目录"
    //   → **库记录还在、照片没了**，且用户看到"已清理"，不会去查库。
    //   现在只有 Deleted / NotFound 才允许碰目录；SqlError 直接如实报错。
    const FaceStore::RemoveResult r = m_faces.removePerson(name, actorName, actorRole, &err);

    if (r == FaceStore::RemoveResult::SqlError) {
        qWarning() << "[人脸] 删库失败（未碰照片目录，库图保持一致）:" << name << err;
        emit userNotify(QString("删除失败：人脸库写入出错（%1）——照片未动，请稍后重试")
                            .arg(err.isEmpty() ? QStringLiteral("未知原因") : err), false);
        emit changed();
        return;
    }

    // 到这里库这边已经确定：要么删掉了，要么本来就没有。两种都该清目录。
    const bool dirExisted = QDir(dir).exists();
    const bool dirOk = (!dirExisted) ? true : QDir(dir).removeRecursively();

    if (r == FaceStore::RemoveResult::Deleted && dirOk) {
        qInfo() << "[人脸] 已删除" << name << "及其照片:" << dir;
        emit userNotify(QString("已删除「%1」及其照片").arg(name), true);
    } else if (r == FaceStore::RemoveResult::Deleted) {
        qWarning() << "[人脸] 库记录已删，照片目录删不掉:" << dir;
        emit userNotify(QString("已删库记录，但照片目录删不掉（只读/占用？）：%1").arg(dir), false);
    } else if (dirExisted && dirOk) {
        // NotFound + 有残留目录：库与目录本来就不一致（手工删过库 / 早期版本残留），
        // 这时清目录是安全的 —— 前提是已经确认"库里确实没有这个人"。
        qWarning() << "[人脸] 库中无此人，已清理残留照片目录:" << name << dir;
        emit userNotify(QString("库里没有「%1」，已清理残留照片目录").arg(name), true);
    } else {
        qWarning() << "[人脸] 删除失败：库中无此人且无照片目录:" << name;
        emit userNotify(QString("删除失败：库里没有「%1」").arg(name), false);
    }
    AuditLog::Rec ar;
    ar.category = QStringLiteral("系统"); ar.action = QStringLiteral("faceRemove");
    ar.target = name; ar.result = (r == FaceStore::RemoveResult::SqlError || (r == FaceStore::RemoveResult::NotFound && !dirOk))
        ? AuditLog::Blocked : AuditLog::Ok;
    ar.reason = (r == FaceStore::RemoveResult::SqlError)
        ? QStringLiteral("删库失败：%1").arg(err) : QStringLiteral("管理员删除人员");
    ar.auth = QStringLiteral("admin_handle"); ar.user = actorName; ar.src = QStringLiteral("ui");
    if (m_audit) m_audit->write(ar);
    load();                                  // emit changed → 界面列表显式刷新
}

bool FaceService::setRole(const QString& name, const QString& role,
                          const QString& actorName, const QString& actorRole)
{
    if (actorName.trimmed().isEmpty() || actorRole != QStringLiteral("admin")) {
        emit userNotify(QStringLiteral("仅管理员可修改人员角色"), false);
        return false;
    }
    if (role != QLatin1String("admin") && role != QLatin1String("operator")) {
        emit userNotify(QStringLiteral("目标角色缺失或未知，已拒绝"), false);
        return false;
    }
    QString err;
    if (!m_faces.setRole(name, role, actorName, actorRole, &err)) {
        emit userNotify(QStringLiteral("角色修改失败：%1").arg(err.isEmpty()
            ? QStringLiteral("人员不存在") : err), false);
        return false;
    }
    AuditLog::Rec ar;
    ar.category = QStringLiteral("系统"); ar.action = QStringLiteral("faceSetRole");
    ar.target = name; ar.val = role; ar.result = AuditLog::Ok;
    ar.auth = QStringLiteral("admin_handle"); ar.user = actorName; ar.src = QStringLiteral("ui");
    if (m_audit) m_audit->write(ar);
    load();
    emit userNotify(QStringLiteral("已修改「%1」的角色").arg(name), true);
    return true;
}

// 兼容旧调用：无凭证时一律拒绝，解析屏侧序号也不能绕过门禁。
void FaceService::removeFace(int id) {
    // ★ G-153（2026-12-10）：三条早退都不再静默 —— 删除结果必须回执给界面。
    //   序号是 load() 生成的列表顺序号，界面持有旧列表时 id 会失效；原来直接
    //   return 让用户以为"点了没反应"（或以为删掉了），必须说清是"列表过期"。
    if (!m_faces.isReady()) {
        emit userNotify(QStringLiteral("删除失败：人脸库不可用"), false);
        emit changed();
        return;
    }
    if (id < 1 || id > m_face.size()) {
        emit userNotify(QStringLiteral("删除失败：列表已刷新，请重新选择要删除的人"), false);
        return;
    }
    removeFaceByName(m_face[id - 1].toMap()["name"].toString());
}

// ============================================================
// 摄像头 → 人脸（2026-10-30 接通 RKNN）
//   三段拼图原来断在这里：
//     · FaceStore 的 enroll/match 早就写好了
//     · AiVision 能检测人脸了
//     · 但"检测到的人脸怎么变成 128 维特征"没人做 —— 就是这一段
// ============================================================

// ★ G-072（2026-12-09）：requestInterruption() 只置标志，必须有检查点才生效。
    //   两个工作 lambda（识别 / 录入）都在自然边界调用这里，析构的 wait(8000) 才不是纯硬等。
static bool threadInterrupted()
{
    QThread* t = QThread::currentThread();
    return t && t->isInterruptionRequested();
}

// 取一帧。优先复用预览/预热帧（廉价）；有预热流时按 200ms 分片轮询，
// 每片检查中断（原来直接冷抓会阻塞 2~4s，期间 requestInterruption 无法响应）。
// 没有预热流时退回一次性冷抓 —— 这是最后手段，阻塞时长由 AiVision 决定。
static QImage acquireFrame(bool* interrupted, qint64* capturedAtMs)
{
    *interrupted = false;
    if (capturedAtMs) *capturedAtMs = 0;
    // ★ 审计修复 A3：源取 Face 任务源（DDCJ_AI_JOBS 优先），与推理门控/预热一致。
    const QString faceSrc = AiVision::sourceForJob(ai_cfg::AiJob::Face);
    // ★ 审计修复 C7：hasReusableFrameFor 在预热 active 时即为 true（哪怕首帧还没落盘），
    //   原来直接 grab 后返回空帧，不进入下面的等待分支 → 预热刚起时人脸取帧立刻失败。
    //   现在只要拿到空帧就按预热状态等待重试，直到首帧可用或超时。
    if (AiVision::hasReusableFrameFor(faceSrc)) {
        QImage f = AiVision::grabFrameForSource(faceSrc, ai_cfg::CaptureSpec(), false, capturedAtMs);
        if (!f.isNull()) return f;
    }
    if (AiVision::warmRunning()) {
        for (int waited = 0; waited < 8000; waited += 200) {
            if (threadInterrupted()) { *interrupted = true; return QImage(); }
            QThread::msleep(200);
            QImage f = AiVision::grabFrameForSource(faceSrc, ai_cfg::CaptureSpec(), false, capturedAtMs);
            if (!f.isNull()) return f;
        }
    }
    if (threadInterrupted()) { *interrupted = true; return QImage(); }
    // allowCold=true 只允许非主线程（本函数在后台人脸线程执行）。
    return AiVision::grabFrameForSource(faceSrc, ai_cfg::CaptureSpec(), true, capturedAtMs);
}

// ★ G-074（2026-12-09）：脸框内水平梯度能量（灰度相邻像素差平方均值）——概率模糊。
//   清晰人脸的边缘差分通常在几十量级，高斯模糊后掉到很低。只用于录入快门（单帧一次），
//   开销可忽略；阈值是保守初值，真机需按现场光照/对焦标定。
static double faceSharpness(const QImage& frame, const QRectF& box)
{
    const QRect r = box.toRect().intersected(frame.rect());
    if (r.width() < 8 || r.height() < 8) return 0.0;
    const QImage g = frame.convertToFormat(QImage::Format_Grayscale8).copy(r);
    double acc = 0.0;
    int n = 0;
    for (int y = 0; y < g.height(); ++y) {
        const uchar* line = g.constScanLine(y);
        for (int x = 1; x < g.width(); ++x) {
            const int d = int(line[x]) - int(line[x - 1]);
            acc += double(d * d);
            ++n;
        }
    }
    return n > 0 ? acc / n : 0.0;
}

// 采集一张脸：取帧 → 检测 → 挑面积最大的 → 对齐出 embedding。
// 失败时 r["reason"] 写清卡在哪一步，绝不返回"看起来成功"的空结果。
static QVector<float> grabBestFace(QVariantMap& r, QImage& outFrame)
{
    r["ok"] = false;
    outFrame = QImage();

    if (threadInterrupted()) {
        r["reason"] = QStringLiteral("interrupted");
        r["detail"] = QStringLiteral("已请求退出，未开始取帧");
        return {};
    }
    if (!AiVision::rknnBuilt() || !AiVision::ensureModel()) {
        r["reason"] = QStringLiteral("no_model");
        r["detail"] = AiVision::lastError();
        return {};
    }

    bool interrupted = false;
    qint64 capturedAtMs = 0;
    const QImage frame = acquireFrame(&interrupted, &capturedAtMs);
    if (interrupted) {
        r["reason"] = QStringLiteral("interrupted");
        r["detail"] = QStringLiteral("已请求退出，取帧等待被中断");
        return {};
    }
    if (frame.isNull()) {
        // IPC 场景下这里最常见的原因是"视频页没打开"（AI 只复用预览帧，不自己开 RTSP）
        r["reason"] = QStringLiteral("no_frame");
        r["detail"] = QStringLiteral("取不到画面：IPC 场景需先打开视频页（AI 复用预览帧，不另开 RTSP）");
        return {};
    }
    outFrame = frame;
    r["frameW"] = frame.width();
    r["frameH"] = frame.height();
    // K08：必须是上游真实采集时刻；缺失/旧预览帧都不能被“刚读到”冒充新证据。
    r["frameAtMs"] = capturedAtMs;

    if (threadInterrupted()) {
        r["reason"] = QStringLiteral("interrupted");
        r["detail"] = QStringLiteral("已请求退出，未开始推理");
        return {};
    }
    const QList<AiVision::Face> faces = AiVision::detectFaces(frame);
    r["faces"] = faces.size();
    if (faces.isEmpty()) {
        r["reason"] = QStringLiteral("no_face");
        r["detail"] = QStringLiteral("画面里没有检测到人脸");
        return {};
    }

    // 挑最大的那张（柜前通常只有一个人；多张时以离镜头最近为准）
    int best = 0;
    double bestArea = -1;
    for (int i = 0; i < faces.size(); ++i) {
        const double a = faces[i].box.width() * faces[i].box.height();
        if (a > bestArea) { bestArea = a; best = i; }
    }
    r["score"] = faces[best].score;

    // ★ G-074（2026-12-09）：入库前质量门槛。坏样本（糊、侧脸、背光、太远）
    //   一旦入库会永久拉低该人识别率；这里拒绝并说清怎么重录，绝不"看起来成功"。
    const AiVision::Face& bestFace = faces[best];
    const bool hasEyes = bestFace.landmarks.size() >= 2;
    const float eyeDist = hasEyes
        ? float(QLineF(bestFace.landmarks[0], bestFace.landmarks[1]).length()) : 0.0f;
    const QRect faceBox = bestFace.box.toRect().intersected(frame.rect());
    const bool boxValid = faceBox.width() >= 8 && faceBox.height() >= 8;
    const FaceStore::Quality q = FaceStore::assessQuality(
        bestFace.score, float(bestFace.box.width()), float(bestFace.box.height()),
        eyeDist, float(frame.width()), faceSharpness(frame, bestFace.box), boxValid, boxValid);
    if (!q.ok) {
        r["reason"] = QString::fromLatin1(q.code);
        if (q.code == QLatin1String("low_quality"))
            r["detail"] = QStringLiteral("人脸不清晰或没正对（置信度 %1）：请正对摄像头、光线充足后重录")
                              .arg(double(bestFace.score), 0, 'f', 2);
        else if (q.code == QLatin1String("blurry"))
            r["detail"] = QStringLiteral("画面模糊：改善光照、保持正对后重录");
        else
            r["detail"] = QStringLiteral("离摄像头太远：请靠近，让脸占画面约一半高度后重录");
        return {};
    }
    r["quality"] = double(bestFace.score);   // 落库用（faces.quality）

    if (threadInterrupted()) {
        r["reason"] = QStringLiteral("interrupted");
        r["detail"] = QStringLiteral("已请求退出，未开始特征提取");
        return {};
    }
    // ★ G-072（2026-12-09）：推理前检查点已覆盖 detectFaces；这里再守一次，
    //   避免析构等待期间又白跑一轮 SFace。
    const QVector<float> emb = AiVision::embedFace(frame, bestFace);
    if (emb.size() != 128) {
        r["reason"] = QStringLiteral("no_embed");
        r["detail"] = QStringLiteral("SFace 特征提取失败（模型缺失或对齐失败）");
        return {};
    }
    r["ok"] = true;
    r["reason"] = QString();
    return emb;
}

// ---- 异步包装：后台线程只跑「取帧 + 检测 + 特征」，查库/写库留在主线程 ----
// 两条硬约束（都踩过或差点踩）：
//  ① 冷抓帧（视频页没开时要现开一路 RTSP）1~4 秒，同步跑会堵住 GUI，
//     连带 Modbus 轮询读超时 —— 2026-10-30 实测「通道无响应（1.5s 内无回执）」。
//  ② FaceStore 的 QSqlDatabase 连接属于创建它的线程，**绝不能在后台线程里用**，
//     否则就是随机的 "database is locked" / 连接失效。所以后台只产 embedding。
//
// ★ G-150（2026-12-10）——**保留未实施**：识别/比对每次都 m_faces.loadAll() 全量
//   读库 + 每条任务新建/销毁一个 QThread，是可避免的每轮固定开销（当前人脸库只有
//   几个人，实测无感）。两项优化都需要改 face_service.h 的成员布局：
//     · 人员向量内存缓存（QVector<FaceStore::Person> m_personCache），
//       enroll/remove/setThreshold 后失效重建；loadAll() 的 SQLite 查询变成一次性；
//     · 复用一条常驻 worker（QThread + 任务队列），而不是每个任务 QThread::create。
//   face_service.h 不在本轮允许修改的文件内，且改线程模型会影响析构时
//   requestInterruption/wait 的既有契约 —— 列入后续（见审计报告 G-150）。
quint64 FaceService::recognizeAsync(quint64 authGeneration)
{
    // busy 时不递增请求、不排队：本次调用无结果，下一帧计时自然重试。
    // 若递增代次却不启动新任务，旧任务回来会被丢弃，识别将停到下一次计时。
    if (m_lifecycle.detached() || m_faceBusy) return 0;
    quint64 request = ++m_recognitionSerial;
    if (request == 0) request = ++m_recognitionSerial;
    m_recognitionActive = request;
    m_faceBusy = true;

    // K26：主线程启动前建立；worker 只捕获弱上下文与任务值。
    const worker_lifecycle::WeakContext weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    QThread* t = QThread::create([weak, request, authGeneration]() {
        QVariantMap r;
        QImage frame;
        const QVector<float> emb = grabBestFace(r, frame);      // 后台：不碰库
        // ★ G-072（2026-12-09）：被中断 = 服务正在析构，不要再往主线程投递回调
        //   （this 即将销毁，投递出去也没人接，还会把 wait() 拖长）。
        if (r.value(QStringLiteral("reason")).toString() == QLatin1String("interrupted"))
            return;
        weak.deliver([r, emb, request, authGeneration](const worker_lifecycle::WeakContext& w) mutable {
            // K26：队列内再验弱上下文；通过后才在主线程构造 QPointer。
            QPointer<FaceService> self = w.guard<FaceService>();
            if (!self) return;
            self->m_faceBusy = false;
            QVariantMap out = r;
            out[QStringLiteral("requestId")] = request;
            out[QStringLiteral("authGeneration")] = authGeneration;
            // K08：关闭/换动作/切密码后，旧代次仍然释放 busy，但不得回传结果。
            if (self->m_recognitionActive != request) return;
            self->m_recognitionActive = 0;
            if (emb.size() == 128) {
                if (!self->m_faces.isReady()) {
                    out["ok"] = false; out["reason"] = QStringLiteral("db_unavailable");
                    out["detail"] = QStringLiteral("人脸库打不开");
                } else {
                    const QVector<FaceStore::Person> people = self->m_faces.loadAll();
                    if (people.isEmpty()) {
                        out["ok"] = false; out["reason"] = QStringLiteral("empty_db");
                        out["detail"] = QStringLiteral("人脸库是空的：先到「人脸库」页录一张");
                    } else {
                        const float th = self->m_faces.threshold();
                        const FaceStore::Match m = FaceStore::match(emb, people, th);
                        out["threshold"] = th;
                        out["score"]     = m.score;
                        out["matched"]   = m.matched;
                        out["name"]      = m.name;
                        out["role"]      = m.role;
                        if (!m.matched) {
                            out["ok"] = false; out["reason"] = QStringLiteral("unknown");
                            out["detail"] = QStringLiteral("最像 %1（%2），低于阈值 %3")
                                .arg(m.name.isEmpty() ? QStringLiteral("—") : m.name)
                                .arg(double(m.score), 0, 'f', 3)
                                .arg(double(th), 0, 'f', 3);
                        }
                    }
                }
            }
            emit self->recognizeDone(out);
        });
    });
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
    m_faceThread = t;
    t->start();
    return request;
}

void FaceService::invalidateRecognition()
{
    ++m_recognitionSerial;
    m_recognitionActive = 0;
}

void FaceService::warmStart()
{
    // ★ 审计修复 A3：预热源取 Face 任务源（DDCJ_AI_JOBS 优先），不再直读 DDCJ_AI_SOURCE。
    const QString src = AiVision::sourceForJob(ai_cfg::AiJob::Face);
    // ★ 2026-12-11：弹层取景帧率 15 → 8。
    //   MIPI 上「15 fps」等于把曝光时间压到 1/15 s：环境稍暗就得拉增益补，
    //   噪点再被 ISP 降噪抹平 —— 现场表现就是"刚点进来很清晰，一两秒后越来越糊"
    //   （点进来的那一下看的还是 2 fps 常驻档的长曝光帧，切换后 AE 收敛到短曝光）。
    //   8 fps 的曝光时间是 15 fps 的 1.875 倍，取景是静态人脸场景，8 fps 足够顺；
    //   常驻检测仍是 2 fps（inference_manager 自己传 2）。
    // ★ 第二轮审计 K22（2026-12-12）：按**句柄**持有，不再按帧率数值持有。
    //   原来这里是 startWarm(src, 8)，而 warmStop() 调 stopWarm()（默认 15）——
    //   indexOf(15) 找不到 8，这份 8 fps 引用永久残留：弹层反复开关会无限累积，
    //   安全帽的 2 fps 再也降不下来，设备与 CPU 一直被占。
    m_warmHandle = AiVision::startWarmHandle(src, 8);
    if (m_warmHandle == 0)
        qInfo() << "[AI] 预热抓帧未启动（视频页在预览，直接复用它的帧）";
}

void FaceService::warmStop()
{
    // ★ K22：只按句柄释放，且幂等 —— 重复调用不会误删别人的引用。
    AiVision::stopWarmHandle(m_warmHandle);
    m_warmHandle = 0;
}

bool FaceService::startEnrollAuthorized(const QString& name, const QString& role,
                                        const QString& actorName, const QString& actorRole)
{
    if (actorName.trimmed().isEmpty() || actorRole != QStringLiteral("admin")) {
        emit userNotify(QStringLiteral("仅管理员可录入或修改人员角色"), false);
        return false;
    }
    if (role != QLatin1String("admin") && role != QLatin1String("operator")) {
        emit userNotify(QStringLiteral("目标角色缺失或未知，已拒绝"), false);
        return false;
    }
    if (m_lifecycle.detached() || m_faceBusy) {
        emit userNotify(QStringLiteral("人脸服务正在忙，请稍后重试"), false);
        return false;
    }
    enrollAsync(name, role, actorName, actorRole);
    return true;
}

void FaceService::enrollAsync(const QString& name, const QString& role,
                              const QString& actorName, const QString& actorRole)
{
    if (actorName.trimmed().isEmpty() || actorRole != QStringLiteral("admin")) {
        emit userNotify(QStringLiteral("仅管理员可录入或修改人员角色"), false);
        return;
    }
    if (m_lifecycle.detached() || m_faceBusy) return;
    const QString safe = safeDirName(name);
    if (safe.isEmpty()) {
        QVariantMap r{{"ok", false}, {"reason", "bad_name"},
                      {"detail", QStringLiteral("姓名不能为空")}};
        emit enrollDone(r);
        return;
    }
    m_faceBusy = true;

    const worker_lifecycle::WeakContext weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    QThread* t = QThread::create([weak, safe, role, actorName, actorRole]() {
        QVariantMap r;
        QImage frame;
        const QVector<float> emb = grabBestFace(r, frame);      // 后台：不碰库
        // ★ G-072（2026-12-09）：服务析构中不再落盘、不再投递回调。
        if (r.value(QStringLiteral("reason")).toString() == QLatin1String("interrupted"))
            return;
        QString photoFull, rel;
        // ★ 第二轮审计 K18 / R2-M-07（2026-12-12）：**先写临时文件，入库成功后再原子改名**。
        //   原实现直接把照片写到最终路径 `enroll_yyyyMMdd_hhmmss.jpg`，然后才去查重/写库；
        //   查重命中或 SQL 失败时**不删**那张照片 → 目录里留下与 face.db 无对应关系的孤儿，
        //   长期堆积。更糟的是文件名只到秒：同一秒内连点两次"录入"，
        //   第二次 `frame.save` 会**覆盖**第一次的照片，随后 `INSERT OR IGNORE` 因
        //   photo_path 的 UNIQUE 回滚 —— 数据库里留着第一次的 embedding，
        //   指向的却是第二次拍的图，库图内容不一致。
        //
        //   现在：
        //     · 文件名带毫秒 + 一个单调序号（同秒也不撞）；
        //     · 先写 `<name>.part`（临时），入库成功才 `QFile::rename` 成正式名；
        //     · 入库失败 → 删临时文件，目录里不会留孤儿。
        //   为什么用 rename 而不是"先入库再写照片"：先入库会在写照片失败时留下
        //   "有记录没图片"的死链（库是这张脸存在与否的唯一真相，更该最后确认）。
        //   所以顺序取"照片先落临时区 → 库提交 → 改名发布"，任一步失败都能回到干净状态。
        QString tmpFull;
        if (emb.size() == 128) {                                // 照片也在这里落盘（IO 慢）
            const QString dir = QCoreApplication::applicationDirPath()
                                + QStringLiteral("/data/face/") + safe;
            QDir().mkpath(dir);
            // 毫秒 + 序号：同秒多次录入不再撞名（原来只有秒，见 K18 说明）
            static std::atomic<int> seq{0};
            const int n = ++seq;
            const QString fn = QStringLiteral("enroll_%1_%2.jpg")
                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss_zzz")))
                .arg(n % 1000, 3, 10, QLatin1Char('0'));
            photoFull = dir + QLatin1Char('/') + fn;
            rel = safe + QLatin1Char('/') + fn;
            tmpFull = photoFull + QStringLiteral(".part");
            if (!frame.save(tmpFull, "JPG", 92)) {
                r["ok"] = false; r["reason"] = QStringLiteral("save_failed");
                r["detail"] = QStringLiteral("照片写不进 %1").arg(dir);
                tmpFull.clear();       // 没写成功就没有临时文件要清理
            }
        }
        weak.deliver([r, emb, safe, role, actorName, actorRole, photoFull, rel, tmpFull](const worker_lifecycle::WeakContext& w) mutable {
            QPointer<FaceService> self = w.guard<FaceService>();
            if (!self) return;
            self->m_faceBusy = false;
            QVariantMap out = r;
            if (emb.size() == 128 && out.value("reason").toString() != QLatin1String("save_failed")) {
                QVariantList ve;
                ve.reserve(128);
                for (int i = 0; i < emb.size(); ++i) ve.append(emb[i]);
                const QString err = self->enroll(safe,
                    role.isEmpty() ? QStringLiteral("operator") : role, rel, ve,
                    actorName, actorRole, r.value(QStringLiteral("quality")).toFloat());
                if (!err.isEmpty()) {
                    out["ok"] = false; out["reason"] = QStringLiteral("enroll_failed");
                    out["detail"] = err;
                    // ★ K18：入库失败必须清掉临时文件，否则就是"孤儿照片"。
                    if (!tmpFull.isEmpty())
                        QFile::remove(tmpFull);
                } else {
                    // ★ K18：入库成功 → 原子发布。改名失败说明目录异常，
                    //   此时库记录已写入（指向 rel），必须报错而不是假装成功。
                    bool published = false;
                    if (!tmpFull.isEmpty()) {
                        published = QFile::rename(tmpFull, photoFull);
                        if (!published)
                            qWarning() << "[人脸] 照片发布改名失败，库记录已写入:"
                                       << tmpFull << "→" << photoFull;
                    }
                    if (!tmpFull.isEmpty() && !published) {
                        out["ok"] = false; out["reason"] = QStringLiteral("publish_failed");
                        out["detail"] = QStringLiteral("照片已保存但无法发布为正式名（目录只读？）：%1")
                                            .arg(photoFull);
                        // 库记录指向 rel，但文件没就位 → 明确报错，不装成功。
                        // 库记录本身不回滚：enroll() 已提交，回滚需要另一次写；
                        // 这里如实上报，由运维在文件管理里处理。
                    } else {
                        out["ok"] = true; out["reason"] = QString();
                        out["name"] = safe; out["photo"] = photoFull;
                        out["actorName"] = actorName; out["actorRole"] = actorRole;
                        qInfo() << "[人脸] 管理员" << actorName << "已录入" << safe << "→" << photoFull;
                    }
                }
            } else if (!tmpFull.isEmpty()) {
                // 走了 save_failed 分支：临时文件可能残留半截
                QFile::remove(tmpFull);
            }
            emit self->enrollDone(out);
        });
    });
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
    m_faceThread = t;
    t->start();
}
