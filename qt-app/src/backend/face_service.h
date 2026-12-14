#pragma once
// ============================================================
// 人脸库服务（录入 / 1:N 比对 / 摄像头采集）
// ------------------------------------------------------------
// 从 SubsystemModel 拆出来的第二块：只管 FaceStore + 异步采集/识别。
// 对外仍由 SubsystemModel 门面转发，QML 无需改动。
//
// ★ 线程边界（拆动时必须原样保留）：
//   - FaceStore 的 SQLite 连接归属主线程，查库/写库只能在主线程做；
//   - 后台线程只负责「取帧 + 检测 + 出 128 维特征」，算完用 QueuedConnection 回主线程；
//   - RKNN 每次调用自己 rknn_init/destroy、不共享 context —— 这是能线程化的前提，
//     不要为了省初始化时间改成共享 context。
//     更正（2026-12-09，G-115）：实际为每线程 thread_local 常驻 ctx（权威实现 aivision.cpp），
//     进程内不重复 init/destroy；"不共享 ctx" 的纪律不变，只是不再每帧重建。
// ============================================================

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include "facestore.h"
#include "auditlog.h"

#include <QPointer>
#include <QThread>
#include "worker_lifecycle.h"

class FaceService : public QObject {
    Q_OBJECT
public:
    explicit FaceService(QObject* parent = nullptr);
    ~FaceService() override;
    // K26 异常退出：有界等待后保留存储，逻辑销毁而不再调用析构。
    // 正常释放不覆盖；标志存放在独立 shared 状态，由 worker 弱上下文续命。
    static void* operator new(std::size_t n) { return ::operator new(n); }
    static void operator delete(void* p) noexcept;
    static void operator delete(void* p, std::size_t) noexcept;

    bool open();                              // 打开 face.db 并载入列表
    void attachAudit(AuditLog* audit) { m_audit = audit; } // K15：人员库写审计
    bool busy() const { return m_faceBusy; }
    QVariantList faceLib() const { return m_face; }

    QVariantMap info() const;
    // K15：actor 必须是 AppCore 验证管理员一次性句柄后传入的不可变快照。
    QString     enroll(const QString& name, const QString& role,
                       const QString& photoPath, const QVariantList& embedding,
                       const QString& actorName = QString(), const QString& actorRole = QString(),
                       float quality = 0.0f);
    QVariantMap match(const QVariantList& embedding);
    QString     setThreshold(double value);
    void        removeFace(int id);
    bool        setRole(const QString& name, const QString& role,
                        const QString& actorName, const QString& actorRole);
    bool        startEnrollAuthorized(const QString& name, const QString& role,
                                     const QString& actorName, const QString& actorRole);
    bool        removeAuthorized(const QString& name, const QString& actorName,
                                const QString& actorRole, QString* failureReason = nullptr);
    // ★ G-013（2026-12-09）：按姓名删库记录。屏侧序号 id 只是列表顺序号，
    //   列表与库漂移时会错位（点第 N 个人删掉另一个人），姓名才是库内业务键。
    //   （照片目录 data/face/<name>/ 的清理留 G-014，本函数只删记录并重载。）
    void        removeFaceByName(const QString& name);
    // 仅由 AppCore 在消费管理员一次性句柄后调用；actor 为固定快照。
    void        removeFaceByName(const QString& name, const QString& actorName,
                                const QString& actorRole);

    // 只提供异步接口（下面的 recognizeAsync / enrollAsync）。
    // 同步版本已删除，原因：冷抓帧会阻塞调用线程 1~4 秒，连带 Modbus 轮询读超时。

    // K08：返回本次请求号；结果原样携带，关闭/换会话可使旧请求失效。
    quint64 recognizeAsync(quint64 authGeneration = 0);
    void invalidateRecognition();
    // actor 为 AppCore 验证后的管理员快照；后台任务只捕获值，不借用会话状态。
    void enrollAsync(const QString& name, const QString& role,
                     const QString& actorName = QString(), const QString& actorRole = QString());
    void warmStart();
    void warmStop();
public slots:
    void load();                              // 重读库 → m_face + changed()

signals:
    void changed();
    void recognizeDone(const QVariantMap& result);
    void enrollDone(const QVariantMap& result);
    // ★ G-014（2026-12-09）：删除结果回执（库记录 + 照片目录两件事的合并结论）。
    //   删除失败必须能到界面上 —— 只写日志等于静默，用户会以为删干净了。
    void userNotify(const QString& text, bool ok);

private:
    FaceStore     m_faces;        // 值成员：析构自动 close 连接
    AuditLog*     m_audit = nullptr; // AppCore 注入，仅主线程写
    QVariantList  m_face;
    bool          m_faceBusy = false;   // 后台人脸任务在跑（防连点堆任务）
    quint64       m_recognitionSerial = 0; // K08：请求代次，不复用，不因 busy 清错新一代
    quint64       m_recognitionActive = 0; // 当前允许回传的请求；0 = 已作废
    // ★ 第二轮审计 K22（2026-12-12）：预热引用的**句柄**（0 = 未持有）。
    //   原来靠 warmStart(8) / warmStop(15 默认值) 按帧率配对，配不上就永久残留。
    //   现在持有句柄，释放只认它；重复释放幂等。
    quint64       m_warmHandle = 0;
    // K26：只捕获 WeakContext 与值，worker 从不捕获或解引用裸 this。
    worker_lifecycle::LifetimeGate m_lifecycle;
    QPointer<QThread> m_faceThread;
};
