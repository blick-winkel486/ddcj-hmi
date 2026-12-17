#pragma once
// ============================================================
// 应用核心：聚合各层，注册给 QML
// ------------------------------------------------------------
// ★ 高风险操作统一走"认证 → 执行"：
//   页面 requestAuth(操作名, 动作码) → main.qml 弹人脸弹层 → 通过/密码兜底 → executeAuth(动作码)
// ★ 自检页的阈值判断集中在这里，QML 只负责上色。
// ============================================================

#include <QObject>
#include <QDateTime>
#include <QVariantMap>
#include <QVariantList>
#include <QHash>
#include <QPair>
#include <functional>

// ★ Q_PROPERTY 的指针类型必须是**完整类型**：只前置声明时 moc 生成的元对象
//   会在运行期报 "Unable to handle unregistered datatype 'SwitchBoardModel*'"
//   （2026-11-02 拆文件时实测踩到，界面一片 TypeError）。
#include "switchboard_model.h"
#include "subsystem_model.h"
#include "inference_manager.h"
#include "modbus_manager.h"
#include "history_store.h"
#include "auditlog.h"
#include "param_draft.h"       // G-038：参数页草稿事务（QML 经 AppCore.paramDraft 调用）
#include "auth_session.h"      // K08：认证会话/代次与一次性授权句柄
#include "backlight.h"         // K04：板级背光节点适配

class QTimer;
class QFile;
class ModbusManager;
class HistoryStore;

// ★ R2-A-24：QML 只拿只读窄门面，不拿 ModbusManager/HistoryStore 宽对象。
//   门面不持有对象、不转发任何指针；生命周期仍由 AppCore 私有成员管理。
class ModbusView : public QObject {
    Q_OBJECT
public:
    explicit ModbusView(QObject* parent = nullptr) : QObject(parent) {}
    Q_INVOKABLE QString endpointText() const;
    Q_INVOKABLE QVariantMap diagnose() const;
private:
    ModbusManager* m_manager = nullptr;
    friend class AppCore;
};

class HistoryView : public QObject {
    Q_OBJECT
public:
    explicit HistoryView(QObject* parent = nullptr) : QObject(parent) {}
    // 仅保留现有 TrendPage/TempMonitor 只读查询；sample/open/export 不暴露。
    Q_INVOKABLE QVariantList daily(int pointId, int days) const;
    Q_INVOKABLE QVariantList monthly(int pointId, int months) const;
private:
    HistoryStore* m_store = nullptr;
    friend class AppCore;
};

// ============================================================
// 6) 应用核心：聚合各层，注册给 QML
//    ★ 高风险操作统一走"认证 → 执行"：
//      页面 requestAuth(操作名, 动作码) → main.qml 弹人脸弹层 → 通过/密码兜底 → executeAuth(动作码)
// ============================================================
class AppCore : public QObject {
    Q_OBJECT
    Q_PROPERTY(SwitchBoardModel*  model     READ model     CONSTANT)
    Q_PROPERTY(ModbusView*         modbus    READ modbus    CONSTANT)
    Q_PROPERTY(InferenceManager*  inference READ inference CONSTANT)
    Q_PROPERTY(SubsystemModel*    subsys    READ subsys    CONSTANT)
    Q_PROPERTY(HistoryView*       history   READ history   CONSTANT)
    Q_PROPERTY(AuditLog*          audit     READ audit     CONSTANT)
    // ★ G-038：参数草稿事务状态机（QObject* 暴露，QML 直接调 Q_INVOKABLE 方法）。
    Q_PROPERTY(QObject*           paramDraft READ paramDraft CONSTANT)
    Q_PROPERTY(BacklightControl*  backlight READ backlight CONSTANT)
public:
    explicit AppCore(QObject* parent = nullptr);
    SwitchBoardModel*  model()     const { return m_model; }
    ModbusView*        modbus()    const { return m_modbusView; }
    InferenceManager*  inference() const { return m_inference; }
    SubsystemModel*    subsys()    const { return m_subsys; }
    HistoryView*       history()   const { return m_historyView; }
    AuditLog*          audit()     const { return m_audit; }
    QObject*           paramDraft() const { return m_paramDraft; }
    BacklightControl*  backlight() const { return m_backlight; }
public slots:
    void startAll();
    // K08：打开认证会话；每次请求动作都产生新代次。
    quint64 beginAuth(const QString& action);
    void invalidateAuth(const QString& reason);
    // 人脸通过：后端确认当前代次识别结果后签发一次性句柄。
    QString completeFaceAuth(quint64 generation);
    // 密码通过：后端实际校验密码（含失败计数/锁定）后签发一次性句柄。
    QVariantMap completePasswordAuth(quint64 generation, const QString& password,
                                     bool overrideConfirmed);
    // 只接受上述后端签发的数字句柄，字符串方法名不再能授权。
    void executeAuth(const QString& action, const QString& credential);
    // K15：一次性管理员句柄可执行人员库写动作；控制动作与库写动作互不串用。
    Q_INVOKABLE void requestFaceWriteAuth(const QString& operation, const QString& action,
                                          const QVariantMap& request);
    void executeFaceWrite(const QString& action, const QString& credential,
                          const QVariantMap& writeRequest);
    // M29：人脸附件导出复用管理员一次性句柄，目标在服务端固定。
    void requestFaceExportAuth(const QString& name);
    // F27：证据帧龄超时由弹层计时器报告，后端统一落审计。
    void reportAuthTimeout(const QString& action, quint64 generation,
                           const QString& name = QString(), double score = 0.0);
    void notifyActivity();                     // 任意触摸/按键 → 复位熄屏计时
    // ★ 第二轮审计 K14 / R2-F-22（2026-12-12）：参数页"已解锁"状态的统一作废入口。
    //   原文缺陷：ParamSettings.qml 的 `unlocked` 只在构造时 false，除手动点"锁定"
    //   之外**从不复位** —— 页面是常驻 Loader，用户解锁后离开页面/熄屏，下一个人
    //   直接返回该页即可改参数，绕过"进入参数设置需操作密码"这条明确边界。
    //
    //   为什么放在 AppCore 而不是各页面自己管：作废条件有多个来源
    //   （离页、熄屏、管理员密码变更），散在 QML 里必然漏掉某个 —— 这跟
    //   K05 的 controlReady 是同一个思路：判据收一处，各处只订阅结果。
    //   熄屏由 main.qml 的 onBlankedChanged 调本槽（它才有 blanked 这个属性）。
    void invalidateParamUnlock(const QString& reason);
private:
    void onAuthFaceResult(const QVariantMap& result);
    qint64 authNowMs() const;

public:
    // 审计库统计（界面"操作记录"页用）：条数 / 占用 / 保留策略 / 最早最晚
    Q_INVOKABLE QVariantMap auditStats() const;
    // 导出审计 CSV（后台独立连接）。成功回执在主线程登记文件台账。
    Q_INVOKABLE QString exportAudit(const QString& fromIso = QString(),
                                    const QString& toIso = QString());
    Q_INVOKABLE bool auditExportAsync(const QString& fromIso, const QString& toIso);
    // 保留策略（时间 + 体积双闸）：由 6 小时定时器与自检钩子调用。
    // 不带 Q_INVOKABLE —— 界面没有手动触发入口，QML 够不着它。
    int maintainAudit();
    // 清空屏侧审计库（后台独立连接 DELETE + VACUUM）。只用于交付前清测试数据。
    // busy/终态由 auditTaskStateChanged 统一交付；重复点击由后端拒绝，不排队。
    Q_INVOKABLE bool clearAudit();
    Q_PROPERTY(bool auditTaskBusy READ auditTaskBusy NOTIFY auditTaskStateChanged)
    Q_PROPERTY(QString auditTaskKind READ auditTaskKind NOTIFY auditTaskStateChanged)
    Q_PROPERTY(QString auditTaskMessage READ auditTaskMessage NOTIFY auditTaskStateChanged)
    Q_PROPERTY(bool auditTaskOk READ auditTaskOk NOTIFY auditTaskStateChanged)
    bool auditTaskBusy() const { return m_audit && m_audit->taskBusy(); }
    QString auditTaskKind() const { return m_auditTaskKind; }
    QString auditTaskMessage() const { return m_auditTaskMessage; }
    bool auditTaskOk() const { return m_auditTaskOk; }
    // 整机自检（自检页用）：把"这台屏现在能不能用"拆成 通信/时间/存储/可写性/服务 五块。
    // 设计要点：后端直接产出 (等级, 值, 一句话) 的条目列表，QML 只管照着画 ——
    // 阈值判断（多少算红、多少算黄）集中在这一处，不在 QML 里散落 if-else。
    // 等级：0 正常 / 1 注意（还能用，但要处理）/ 2 故障（已经影响功能）。
    // logIt：只有人主动点"重新检测"时才写日志。页面自动刷新是每几秒一次，
    //   每次都打日志会把 run.log 冲成一片噪声，真正的事件反而被埋掉。
    Q_INVOKABLE QVariantMap selfCheck(bool logIt = false) const;
    // 最近的操作轨迹（新的在前，正在执行的那条排最前且 open=true）。
    // 给"刚才那次操作到底怎么了"用：审计库记的是终态结果，轨迹记的是过程与每段耗时
    // （认证/动作/下发/回执/回读/审计）。
    Q_INVOKABLE QVariantList opTraces(int n = 10) const;
signals:
    void authGenerationChanged(quint64 generation);
    void authFaceAccepted(quint64 generation, const QString& name, const QString& role,
                          double score, qint64 expiresInMs);
    void authFaceRejected(quint64 generation, const QString& reason);
    // 执行前给出中文拒绝原因；reason 为空才可签发/执行。
    void authAuthorizationRejected(quint64 generation, const QString& reason);
    void requestFaceAuth(const QString& operation, const QString& action);
    void faceWriteFinished(const QString& action, bool ok, const QString& message);
    void requestOpenSection(const QString& section);
    void activity();                       // 任意触摸/按键 → 复位熄屏计时
    // K36：审计导出/清空的后台忙碌、终态和失败原因（主线程通知）。
    void auditTaskStateChanged();
    // ★ K14：参数页"已解锁"必须作废（离页/熄屏/管理员密码变更）。
    //   reason 只用于日志与界面提示，不参与判定。
    void paramUnlockInvalidated(const QString& reason);
private:

    // ★ G-049（2026-12-09）：可选硬件看门狗喂狗（DDCJ_WATCHDOG=1 且 /dev/watchdog 可写）。
    //   默认关闭；与 systemd WatchdogSec/sd_notify 方案二选一，避免双喂。
    void startHardwareWatchdog();
    // ★ 2026-12-14：柜内位置信号自洽性检查（合位/分位矛盾这类）。
    //   5 分钟节流：同一条矛盾只提示一次，别把提示条刷满。
    void checkCabinetPositions();
    SwitchBoardModel*  m_model;
    ModbusManager*     m_modbus = nullptr;
    InferenceManager*  m_inference;
    SubsystemModel*    m_subsys;
    HistoryStore*      m_history = nullptr;
    ModbusView*        m_modbusView = nullptr;
    HistoryView*       m_historyView = nullptr;
    AuditLog*          m_audit;
    ParamDraft*        m_paramDraft = nullptr;   // G-038：参数页草稿事务
    BacklightControl*  m_backlight = nullptr;    // K04：真实背光出口，host 无节点时降级
    QTimer*            m_auditTimer = nullptr;
    // ★ G-049：硬件看门狗（可选直喂 /dev/watchdog）。m_wdFile 保持打开；
    //   喂狗失败时只停定时器、不 close —— close 可能触发 magic-close 停表，
    //   反而让"超时复位"兜底失效。
    QFile*             m_wdFile = nullptr;
    QTimer*            m_wdTimer = nullptr;
    // ★ 审计修复 C5：按矛盾类型（柜位 code）分别节流，避免一种矛盾压住其它矛盾 5 分钟。
    QHash<QString, qint64> m_cabPosWarnAtMs;
    // 进程"活了多久"。装置可能几个月不重启，运行时长是判断"是不是刚崩过重启了"
    // 的唯一依据 —— 自检页上看到 3 分钟，就说明它崩过。
    QDateTime          m_born;             // 墙钟，仅用于展示
    qint64             m_bornMonoMs = 0;   // K39：运行时长
    // ★ G-096（2026-12-09）：自检「可写性」探测缓存（60 秒内复用上次结果）。
    //   只在主线程读写（QML 自检调用）；mutable 是因为 selfCheck() 是 const 而探测要写回。
    //   放成员而不是函数级 static：线程归属随对象走，未来自检移入后台线程时能一眼看到。
    mutable QHash<QString, QPair<bool, QString>> m_rwCache;
    mutable qint64             m_rwStampMonoMs = 0; // K39：可写性缓存 60 秒窗口
    // ★ G-097（2026-12-09）：startAll 是否已执行（幂等保护，重复调用直接返回）。
    bool                       m_started = false;
    // K08：主线程认证状态；QML 只持代次，不能自行声明 face 已通过。
    auth_session::Authority  m_authSession;
    QVariantMap               m_pendingFaceWrite; // 动作码已绑定；确认时由后端再校验对象
    QString                   m_pendingFaceExport; // M29：待导出附件名，授权目标不可由 QML 改
    qint64                    m_authClockMs = 0; // 测试可注入；正常运行取 steady_clock
    QString m_auditTaskKind;
    QString m_auditTaskMessage;
    bool m_auditTaskOk = true;
};
