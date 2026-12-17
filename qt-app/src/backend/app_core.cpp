// ============================================================
// 应用核心实现
// ============================================================

#include "app_core.h"
#include "switchboard_model.h"
#include "subsystem_model.h"
#include "modbus_manager.h"
#include "inference_manager.h"
#include "history_store.h"
#include "auditlog.h"
#include "backend_util.h"
#include "logsys.h"
#include "aivision.h"      // hasReusableFrame()：判断"没出结果"是设计如此还是真卡住
#include "optrace.h"       // 操作轨迹：一次操作的全链留痕
#include "debug_hooks.h"   // G-033：自检时间轴/AI 自检/内存探针（独立编译单元）
#include "frame_watch.h"   // K08：认证状态也使用单调时钟
#include "cabinet_status.h" // ★ 2026-12-14：柜内位置信号自洽性（纯逻辑）

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStorageInfo>
#include <QStringList>
#include <QTimer>


QString ModbusView::endpointText() const
{
    return m_manager ? m_manager->endpointText() : QStringLiteral("通信服务不可用");
}

QVariantMap ModbusView::diagnose() const
{
    return m_manager ? m_manager->diagnose() : QVariantMap{};
}

QVariantList HistoryView::daily(int pointId, int days) const
{
    return m_store ? m_store->daily(pointId, days) : QVariantList{};
}

QVariantList HistoryView::monthly(int pointId, int months) const
{
    return m_store ? m_store->monthly(pointId, months) : QVariantList{};
}

// -------------------- 6) 应用核心 --------------------
AppCore::AppCore(QObject* parent) : QObject(parent) {
    m_born = QDateTime::currentDateTime();
    m_bornMonoMs = frame_watch::monotonicMs();
    m_model     = new SwitchBoardModel(this);
    m_modbus    = new ModbusManager(this);
    m_inference = new InferenceManager(this);
    m_subsys    = worker_lifecycle::allocatePreservable<SubsystemModel>(this);
    m_paramDraft = new ParamDraft(this);      // G-038：参数页草稿事务状态机
    m_backlight = new BacklightControl(this); // K04：先探测真实背光节点，再装配 UI
    m_modbusView = new ModbusView(this);
    m_modbusView->m_manager = m_modbus;

    // K08：只有当前认证会话的结果能进入 AppCore，旧代次即使迟回也进不了授权链。
    connect(m_subsys, &SubsystemModel::faceRecognizeDone, this,
            [this](const QVariantMap& r) { onAuthFaceResult(r); });

    // AI 检测的 1:N 比对：后台线程只出特征，查库回主线程做（SQLite 连接归属主线程）
    if (m_inference && m_subsys) {
        m_inference->setCompareHook([this](const QVariantList &emb) {
            return m_subsys->matchFace(emb);
        });
    }
    m_history   = new HistoryStore(this);
    m_historyView = new HistoryView(this);
    m_historyView->m_store = m_history;
    m_audit     = new AuditLog(this);
    // 审计库独立于历史测温库（ddcj_audit.db vs ddcj_history.db）：
    // 审计要能单独导出、单独备份，也不能因为历史库损坏被连累。
    m_audit->open();
    // ★ G-012（2026-12-09）：把"审计降级"升级为与"通信中断"同级的持久状态。
    //   不只在日志里留一句 —— 库不可用/写失败要让顶栏告警与自检页都能看见，
    //   否则"以为有审计、实际全丢"的数月就是追责真空期。
    //   这里不发信号、直接读状态：open() 期间的降级不会漏（信号只覆盖运行期跳变）。
    m_model->setAuditHealth(m_audit->ready() && !m_audit->degraded(),
                            m_audit->ready() ? m_audit->degradedReason()
                                             : m_audit->lastError());
    QObject::connect(m_audit, &AuditLog::healthChanged, this, [this](bool, const QString&) {
        emit auditTaskStateChanged();
    });
    // 运行期写失败/恢复 → 同步顶栏与自检；只在状态跳变时发一条顶部提示，不刷屏。
    QObject::connect(m_audit, &AuditLog::healthChanged, m_model,
                     [this](bool ok, const QString& why) {
        m_model->setAuditHealth(ok, why);
        if (!ok)
            m_model->notify(QString("审计记录不可用：%1").arg(why), false);
    });
    if (m_audit->ready()) {
        m_model->attachAudit(m_audit);
        m_subsys->attachAudit(m_audit); // K15：录入/删除/改角色终态审计
        // ★ G-104（2026-12-09）：维护/VACUUM 全部改后台，启动路径不再同步跑。
        //   VACUUM 是秒级全库重写（200MB 库在 eMMC 上更慢），同步跑既拖慢首屏，
        //   又让通信超时定时器停摆 → 必然误报"通信中断"+界面冻结。
        //   首帧后 5 秒发起第一次（把开机 IO 让给界面与轮询），之后每 6 小时一轮。
        QTimer::singleShot(5000, this, [this]() {
            m_audit->maintainAsync(AuditLog::kRetentionDays, AuditLog::kMaxBytes);
        });
        // 装置可能几个月不重启，只在启动时清一次等于没清 → 每 6 小时跑一次（后台）
        m_auditTimer = new QTimer(this);
        m_auditTimer->setInterval(6 * 3600 * 1000);
        QObject::connect(m_auditTimer, &QTimer::timeout, this, [this]() {
            m_audit->maintainAsync(AuditLog::kRetentionDays, AuditLog::kMaxBytes);
        });
        m_auditTimer->start();
    } else {
        // ★ G-012：启动降级升级 qCritical —— 审计不可用是交付级缺陷，不能埋在 warning 里。
        qCritical() << "[审计] 库不可用，操作只上屏不落库:" << m_audit->lastError();
    }

    // 报表/历史导出要读真数据源，这里注入（同 attachAudit 的路子）。
    // SubsystemModel 不直接持有 SwitchBoardModel：提示走信号转出去，
    // 免得两个 model 互相依赖。
    m_subsys->attachHistory(m_history);
    // ★ 第二轮审计 K06（2026-12-12）：注入"参数页现在能不能被主板真值覆盖"的两个查询。
    //   SubsystemModel 是门面，不该反向持有 ParamDraft / SwitchBoardModel（会成环），
    //   而 AppCore 两个都有 —— 由它答最自然。
    //     dirtyDraft   ：参数页有未提交编辑时必须保护，否则吃掉用户正在输入的值
    //     pendingBatch ：有在途参数批次时必须等终态，否则显示半截状态
    m_subsys->attachRefreshGate(
        [this]() { return m_paramDraft && m_paramDraft->isDirty(); },
        [this]() { return m_model && m_model->paramBatchPending(); });
    // ★ K06：批次到终态时通知门面 —— 失败的批次要强制刷新，
    //   否则"用户请求值"会一直挂在页面上冒充主板真值。
    QObject::connect(m_model, &SwitchBoardModel::paramBatchSettled,
                     m_subsys, &SubsystemModel::noteBatchSettled);
    QObject::connect(m_subsys, &SubsystemModel::userNotify, m_model,
                     [this](const QString& t, bool ok) { m_model->notify(t, ok); });

    // ============================================================
    // ★ 2026-12-14：柜内异常识别（Phase 1 规则版）的落地
    //   推理层只负责"判"，这里负责"让人知道"：
    //     ① 顶部提示条（现场第一时间能看到）
    //     ② 审计落库（category=识别，事后可查"哪台柜子什么时候报过"）
    //     ③ DDCJ_CABINET_REC=1 时顺带起 8 秒短录（默认关：不惊动现场存储）
    // ============================================================
    if (m_inference) {
        QObject::connect(m_inference, &InferenceManager::cabinetAbnormal, m_model,
                         [this](const QString& why) {
            m_model->notify(QStringLiteral("柜内异常：%1").arg(why), false);
            if (m_audit) {
                AuditLog::Rec r;
                r.category = QStringLiteral("识别");
                r.action   = QStringLiteral("柜内异常");
                r.target   = QStringLiteral("IPC");
                r.val      = why;
                r.result   = AuditLog::Ack;      // 识别结论不是"下发"，用 Ack 表示"已记录"
                r.src      = QStringLiteral("ai");
                m_audit->write(r);
            }
            if (qEnvironmentVariableIntValue("DDCJ_CABINET_REC") == 1 && m_subsys) {
                const QVariantList chs = m_subsys->videoChannels();
                for (const QVariant& v : chs)
                    m_subsys->startEventRecord(v.toMap().value(QStringLiteral("id")).toInt(),
                                               QStringLiteral("柜内异常"));
            }
        });
    }
    // 主板快照刷新时检查"位置信号自相矛盾"（合位+分位同时为真这类）
    QObject::connect(m_model, &SwitchBoardModel::deviceStatusChanged, this,
                     [this] { checkCabinetPositions(); });
    // 清记录类命令（线圈 8/9）下发后，屏侧那张列表要跟着清 —— 否则用户
    // 点完"清除事件记录"界面纹丝不动，会以为按钮坏了（2026-10-28 反馈）。
    QObject::connect(m_model, &SwitchBoardModel::logsCleared,
                     m_subsys, &SubsystemModel::clearLocalEvents);

    // ★ G-004（2026-12-09）：断链不是"只关一个通信灯"，要把界面回退到未知态。
    //   markUnknown 内部已置 comm=false，所以这里不再单独 setComm(false) ——
    //   否则只剩"通信中断"一个通道表达异常，一次图/局放/环境卡继续显示断链前死值。
    QObject::connect(m_modbus, &ModbusManager::commLost, m_model, [this]() { m_model->markUnknown(); });
    QObject::connect(m_modbus, &ModbusManager::commOk,   m_model, [this]() { m_model->setComm(true);  });
    // R2-F-29：页面/视频导航只由 AppCore 门面转发，具体映射可配置，未配置不跳默认页。
    QObject::connect(m_model, &SwitchBoardModel::displayNavigation, this, &AppCore::requestOpenSection);
    QObject::connect(m_model, &SwitchBoardModel::displayNotice, m_model,
                     [this](const QString& text) { m_model->notify(text, false); });
    QObject::connect(m_model, &SwitchBoardModel::displayVideoSelected, this, [this](int) {
        emit requestOpenSection(QStringLiteral("视频"));
    });
    // 寄存器块 → UI 字段（字段名与 Mock 一致，QML 不用改）
    QObject::connect(m_modbus, &ModbusManager::infoBlock,   m_model, &SwitchBoardModel::applyInfoBlock);
    QObject::connect(m_modbus, &ModbusManager::configBlock, m_model, &SwitchBoardModel::applyConfigBlock);
    // 配置区首次读全 → 用主板真值回填设置页，避免"显示默认值、点保存把默认值写回主板"
    QObject::connect(m_model, &SwitchBoardModel::configApplied,
                     m_subsys, &SubsystemModel::syncSettingsFromConfig);
    // 记录区（0x0200 / 0x0D00）：读到整块就交给 SubsystemModel 存下来并按布局解。
    // 这里不做"有变化才更新"的比较 —— 10 秒一次的量，比什么都没省。
    QObject::connect(m_modbus, &ModbusManager::recordBlock, m_subsys, &SubsystemModel::applyRecordBlock);
    // 启用真数据源后，tick 必须停止造数（否则真值会被随机数覆盖）
    if (m_modbus->enabled()) {
        m_model->setModbusSource(true);
        // ★ 一帧都还没读到之前，把演示初值全部转成"未知/未接"：
        //   否则断链时屏上仍显示"合闸 · 带电 · 12 点在线 · 通信正常"——
        //   这四项每一项都会让人不去柜前确认，是最不该默认的方向。
        m_model->markUnknown();
        // 真数据源下不造演示内容：机械特性记录 / 红外热像矩阵在点表里都没有数据源，
        // 留着会被现场当成实测（与局放页"没装就不显示"同一口径）。
        m_subsys->setDemoData(false);
    }

    // ---- 下发闭环（2026-10-27）----
    m_model->attachModbus(m_modbus);                       // 控制槽 → 0x05/0x06
    QObject::connect(m_modbus, &ModbusManager::writeResult,
                     m_model, &SwitchBoardModel::onWriteResult);   // 回执 → 待确认
    // 参数设置页"保存"：整批交给下发闭环（逐项 0x06 真下发 + 一条"参数"类审计）。
    // ★ 审计修复 A2：改为同步函数注入，让 applySettings() 拿回实际入队帧数；
    //   零帧入队时不再返回 Dispatched（QML 不 markSaved）。
    m_subsys->attachSettingDispatch([this](const QVariantList& items) {
        return m_model ? m_model->applyParamBatch(items) : 0;
    });

    // 操作过程录像：柜内/本机任一操作 → 两路柜内 IPC 同时起段
    QObject::connect(m_model, &SwitchBoardModel::operationOccurred, m_subsys,
                     [this](const QString& reason) {
        for (const auto& v : m_subsys->videoChannels())
            m_subsys->startEventRecord(v.toMap()["id"].toInt(), reason);
    });

    // 告警短录：告警上升沿 → 两路同录 8 秒（reason 含"告警"即按短录处理）
    QObject::connect(m_model, &SwitchBoardModel::alarmRaised, m_subsys,
                     [this](const QString& what) {
        for (const auto& v : m_subsys->videoChannels())
            m_subsys->startEventRecord(v.toMap()["id"].toInt(), what);
    });

    // 操作记录：控制类操作落到事件页（真机由 0x0D00 区轮询上送）
    QObject::connect(m_model, &SwitchBoardModel::operationLogged, m_subsys,
                     [this](const QString& text) {
        QVariantMap e;
        e["time"]  = QDateTime::currentDateTime().toString("MM-dd hh:mm:ss");
        e["type"]  = 1;                 // 1 = 操作记录（0x0D00 区）
        e["text"]  = text;
        e["value"] = "";
        e["level"] = 0;
        m_subsys->addEvent(e);
    });

    // 只有 Mock 数据源才灌演示曲线：真机上灌 30 天假数据 = 让运维以为柜子
    // 真有这些记录（和"录像已存 eMMC"同一类问题）。
    m_history->setSeedDemo(!m_modbus->enabled());
    m_history->open();

    // 下发闭环自检 / AI 自检 / 内存泄漏探针三个调试钩子。
    // G-033：实现已迁到 debug_hooks.cpp，这里只留安装入口；
    // 只在设了环境变量时生效，生产环境零开销、零日志噪声。
    installDebugHooks(this);

    // ★ G-049（2026-12-09）：硬件看门狗喂狗默认关闭，只有显式设 DDCJ_WATCHDOG=1 才启用。
    startHardwareWatchdog();
    const QString aiConfigIssue = AiVision::configurationIssue();
    if (!aiConfigIssue.isEmpty())
        qWarning().noquote() << "[AI配置] 启动预检：" << aiConfigIssue;
}

// ★ G-049（2026-12-09）：整机级兜底 —— systemd Restart=always 只能兜"进程崩了"，
//   兜不住 systemd 自身卡死 / 内核 panic / 显示驱动挂死。电力现场装置预期数月不重启，
//   需要硬件看门狗在应用彻底失去响应时复位整机。
//
//   三种方案二选一，禁止同时启用（双喂节奏不一致反而更容易误复位）：
//     ① 【推荐·二期】systemd WatchdogSec=30 + Type=notify，应用周期发 sd_notify(WATCHDOG=1)。
//        当前应用未实现 sd_notify，所以 README 里这两行保持注释 —— 直接启用会因
//        等不到 READY=1 导致服务启动失败。
//     ② 【本函数】应用直喂 /dev/watchdog（DDCJ_WATCHDOG=1）。
//     ③ 都不启用（当前量产默认）：只有进程级自恢复。
//   注意：喂狗只证明"事件循环还活着"，主线程被长时间阻塞同样会触发超时，这是预期行为。
void AppCore::startHardwareWatchdog() {
    if (qEnvironmentVariableIntValue("DDCJ_WATCHDOG") != 1) return;
    QFile* f = new QFile(QStringLiteral("/dev/watchdog"), this);
    // Unbuffered：每次 write 直接落系统调用，不依赖 QFile 的缓冲刷新时机。
    if (!f->open(QIODevice::WriteOnly | QIODevice::Unbuffered)) {
        qWarning() << "[看门狗] DDCJ_WATCHDOG=1 但 /dev/watchdog 打不开:" << f->errorString()
                   << "— 需 root/CAP_SYS_ADMIN 且内核 CONFIG_WATCHDOG 已启用；本次不启用";
        f->deleteLater();
        return;
    }
    m_wdFile = f;
    m_wdTimer = new QTimer(this);
    m_wdTimer->setInterval(10000);
    QObject::connect(m_wdTimer, &QTimer::timeout, this, [this]() {
        if (!m_wdFile) return;
        if (m_wdFile->write("1", 1) == 1) return;
        // 喂狗失败（设备被拔/驱动异常）：停止喂狗让硬件超时复位，而不是继续假装保活。
        // 刻意不 close：部分驱动 close 即 magic-close 停表，反而失去复位兜底。
        qCritical() << "[看门狗] 喂狗失败:" << m_wdFile->errorString()
                    << "— 已停止喂狗，等待硬件超时复位";
        m_wdTimer->stop();
        // 保留 QFile 与其 fd 到进程退出：deleteLater 会 close，部分驱动把 close
        // 当作 magic-close 停止看门狗，正好取消我们需要的故障复位兜底。
        // m_wdFile 只作为后续喂狗入口，置空后不再访问；父对象仍负责对象树生命周期。
        m_wdFile = nullptr;
    });
    m_wdTimer->start();
    qInfo() << "[看门狗] 已启用 /dev/watchdog，每 10s 喂狗（超时值由驱动/内核决定）";
}


qint64 AppCore::authNowMs() const
{
    return m_authClockMs > 0 ? m_authClockMs : frame_watch::monotonicMs();
}

quint64 AppCore::beginAuth(const QString& action)
{
    const quint64 generation = m_authSession.open(action.toStdString(), authNowMs());
    // 待写/隐私导出目标属于 requestFaceWriteAuth；同动作的人脸→密码切换保留。
    // 只有非人员库动作才清空，且导出目标与普通写目标一起失效。
    const bool isPersonAction = action == QLatin1String("faceEnroll")
        || action == QLatin1String("faceRemove") || action == QLatin1String("faceSetRole")
        || action == QLatin1String("faceExport");
    if (!isPersonAction) {
        m_pendingFaceWrite.clear();
        m_pendingFaceExport.clear();
    }
    if (m_subsys) m_subsys->invalidateFaceRecognition();
    emit authGenerationChanged(generation);
    return generation;
}

namespace {
void writeAuthAudit(AuditLog* audit, const QString& action, const QString& result,
                    const QString& reason, const QString& method, const QString& name,
                    const QString& role, quint64 generation, double score = 0.0)
{
    if (!audit) return;
    AuditLog::Rec r;
    r.category = QStringLiteral("认证"); r.action = action;
    r.result = result == QLatin1String("ok") ? AuditLog::Ack : AuditLog::Blocked;
    r.reason = QStringLiteral("结果=%1；会话=%2；角色=%3；相似度=%4%5")
        .arg(result).arg(generation).arg(role.isEmpty() ? QStringLiteral("未知") : role)
        .arg(score, 0, 'f', 3).arg(reason.isEmpty() ? QString() : QStringLiteral("；") + reason);
    r.auth = method; r.user = name; r.src = QStringLiteral("ui");
    r.val = QString::number(generation);
    audit->write(r);
}
}

void AppCore::requestFaceWriteAuth(const QString& operation, const QString& action,
                                   const QVariantMap& request)
{
    if (action != QLatin1String("faceEnroll") && action != QLatin1String("faceRemove")
        && action != QLatin1String("faceSetRole") && action != QLatin1String("faceExport")) return;
    // 列表可浏览；写入/隐私导出必须先经过管理员认证。安全帽不改变人员库动作。
    m_pendingFaceWrite = request;
    m_pendingFaceExport = action == QLatin1String("faceExport")
        ? request.value(QStringLiteral("name")).toString() : QString();
    emit requestFaceAuth(operation, action);
}

void AppCore::requestFaceExportAuth(const QString& name)
{
    if (name.trimmed().isEmpty()) {
        m_model->notify(QStringLiteral("导出失败：未指定人脸附件"), false);
        return;
    }
    requestFaceWriteAuth(QStringLiteral("导出人脸附件"), QStringLiteral("faceExport"),
                         {{QStringLiteral("name"), name}});
}

void AppCore::reportAuthTimeout(const QString& action, quint64 generation,
                                const QString& name, double score)
{
    writeAuthAudit(m_audit, action, QStringLiteral("timeout"),
                   QStringLiteral("人脸证据超过 3 秒帧龄"), QStringLiteral("face"),
                   name, QString(), generation, score);
}

void AppCore::invalidateAuth(const QString& reason)
{
    if (m_authSession.opened()) {
        AuditLog::Rec r;
        r.category = QStringLiteral("认证"); r.action = QStringLiteral("cancel");
        r.result = AuditLog::Blocked; r.reason = reason.isEmpty()
            ? QStringLiteral("用户取消认证") : reason;
        r.auth = QStringLiteral("session"); r.src = QStringLiteral("ui");
        r.val = QString::number(m_authSession.generation());
        if (m_audit) m_audit->write(r);
    }
    // 只有同一人员写动作的人脸→密码切换保留目标；取消/关闭/新动作都清空，
    // 防止下一次录入借用上一次的姓名与角色。
    const bool keepWriteTarget = (reason == QLatin1String("切换密码认证")
                                  || reason == QLatin1String("返回刷脸"))
        && (m_authSession.action() == "faceEnroll" || m_authSession.action() == "faceRemove"
            || m_authSession.action() == "faceSetRole" || m_authSession.action() == "faceExport");
    if (!keepWriteTarget) m_pendingFaceWrite.clear();
    if (reason != QLatin1String("切换密码认证") && reason != QLatin1String("返回刷脸"))
        m_pendingFaceExport.clear();
    if (!reason.isEmpty()) qInfo() << "[认证] 会话作废：" << reason;
    m_authSession.cancel();
    // ★ 审计修复 B2：会话作废时同步清掉模型层身份快照，不留可绕过一次性令牌的残影。
    if (m_model) m_model->setAuthContext(QString());
    if (m_subsys) m_subsys->invalidateFaceRecognition();
    emit authGenerationChanged(0);
}

void AppCore::onAuthFaceResult(const QVariantMap& r)
{
    const quint64 generation = r.value(QStringLiteral("authGeneration")).toULongLong();
    const bool ok = r.value(QStringLiteral("ok")).toBool();
    if (!m_authSession.opened() || generation != m_authSession.generation()) return;
    auth_session::Identity identity;
    identity.name = r.value(QStringLiteral("name")).toString().toStdString();
    identity.role = r.value(QStringLiteral("role")).toString().toStdString();
    identity.score = r.value(QStringLiteral("score")).toDouble();
    identity.frameAtMs = r.value(QStringLiteral("frameAtMs")).toLongLong();
    identity.valid = ok && !identity.name.empty();
    auth_session::Result result;
    result.generation = generation;
    result.ok = ok;
    result.identity = identity;
    if (m_authSession.accept(generation, result, authNowMs())) {
        if ((m_authSession.action() == "faceEnroll" || m_authSession.action() == "faceExport")
            && m_pendingFaceWrite.isEmpty()) {
            emit authFaceRejected(generation, QStringLiteral("录入请求已失效，请重新打开"));
            return;
        }
        const QString denied = QString::fromStdString(auth_session::Authority::canIssue(
            m_authSession.action(), identity, "face"));
        if (!denied.isEmpty()) {
            writeAuthAudit(m_audit, QString::fromStdString(m_authSession.action()), QStringLiteral("fail"),
                           denied, QStringLiteral("face"), QString::fromStdString(identity.name),
                           QString::fromStdString(identity.role), generation, identity.score);
            emit authFaceRejected(generation, denied);
            emit authAuthorizationRejected(generation, denied);
            m_model->notify(denied, false);
            return;
        }
        writeAuthAudit(m_audit, QString::fromStdString(m_authSession.action()), QStringLiteral("ok"),
                       QString(), QStringLiteral("face"), QString::fromStdString(identity.name),
                       QString::fromStdString(identity.role), generation, identity.score);
        emit authFaceAccepted(generation, QString::fromStdString(identity.name),
                              QString::fromStdString(identity.role), identity.score,
                              m_authSession.identityRemainingMs(authNowMs()));
    } else if (ok) {
        writeAuthAudit(m_audit, QString::fromStdString(m_authSession.action()), QStringLiteral("fail"),
                       QStringLiteral("识别证据过期或无效"), QStringLiteral("face"),
                       QString::fromStdString(identity.name), QString::fromStdString(identity.role),
                       generation, identity.score);
        emit authFaceRejected(generation, QStringLiteral("识别证据已过期，请重新正对摄像头"));
    }
}

QString AppCore::completeFaceAuth(quint64 generation)
{
    if (!m_authSession.opened() || generation != m_authSession.generation()) return QString();
    return QString::number(m_authSession.issue("face", authNowMs()));
}

QVariantMap AppCore::completePasswordAuth(quint64 generation, const QString& password,
                                          bool overrideConfirmed)
{
    QVariantMap out{{QStringLiteral("token"), QString()}, {QStringLiteral("error"), QString()}};
    if (!m_authSession.opened() || generation != m_authSession.generation()) {
        out[QStringLiteral("error")] = QStringLiteral("认证会话已失效，请重新打开");
        return out;
    }
    const QString why = m_model ? m_model->passwordCheckDetailed(password)
                                : QStringLiteral("密码服务不可用");
    if (!why.isEmpty()) {
        out[QStringLiteral("error")] = why;
        writeAuthAudit(m_audit, QString::fromStdString(m_authSession.action()), QStringLiteral("fail"),
                       why, QStringLiteral("password"), QStringLiteral("密码操作员"),
                       QStringLiteral("admin"), generation);
        return out;
    }
    // 只有“密码校验成功 + 用户明确确认 override + 当前确有安全帽阻塞”才签发 override。
    const bool helmetBlock = m_inference && m_inference->helmetMustBlock();
    const bool override = overrideConfirmed && helmetBlock;
    const auto token = m_authSession.issue(
        override ? "password_override" : "password", authNowMs());
    out[QStringLiteral("token")] = token ? QString::number(token) : QString();
    writeAuthAudit(m_audit, QString::fromStdString(m_authSession.action()),
                   token ? QStringLiteral("ok") : QStringLiteral("fail"),
                   token ? QString() : QStringLiteral("授权签发失败"),
                   override ? QStringLiteral("password_override") : QStringLiteral("password"),
                   QStringLiteral("密码操作员"), QStringLiteral("admin"), generation);
    return out;
}

// 认证通过后执行（动作码由页面 requestAuth 传入，main.qml 在人脸/密码通过后回调）
void AppCore::executeAuth(const QString& action, const QString& credential) {
    // ★ 审计修复 B2：身份快照 m_auth 必须在本函数所有出口清空。
    //   原来只在走到函数末尾清；安全帽拦截、consume 失败等早退会留下上一次的
    //   method/name/role，后续任何直接调高风险槽的路径可凭非空快照绕过一次性句柄语义。
    //   进入先清旧值，再用 RAII 守卫保证任何返回路径都清空（含将来新增的早退）。
    struct AuthSnapshotGuard {
        SwitchBoardModel* model = nullptr;
        ~AuthSnapshotGuard() { if (model) model->setAuthContext(QString()); }
    } authGuard{m_model};
    if (m_model) m_model->setAuthContext(QString());
    // K08：句柄必须由当前会话签发，且动作/有效期/一次性都必须在后端复核。
    if (credential == QLatin1String("face") || credential == QLatin1String("password")
        || credential == QLatin1String("password_override")) {
        qWarning() << "[认证] 拒绝字符串自报授权，请使用一次性句柄：" << action;
        m_model->notify(QStringLiteral("认证会话无效，请重新认证"), false);
        return;
    }
    std::string verifiedMethod;
    std::string denial;
    auth_session::Identity identity;
    const bool ok = m_authSession.consume(action.toStdString(), credential.toULongLong(),
                                          authNowMs(), &verifiedMethod, &identity, &denial);
    if (!ok) {
        const QString why = QString::fromStdString(denial);
        qWarning() << "[认证] 拒绝无效/过期/跨动作/重复/越权授权句柄：" << action;
        const QString message = why.isEmpty()
            ? QStringLiteral("认证已失效、已过期或不属于当前操作，请重新认证") : why;
        m_model->notify(message, false);
        AuditLog::Rec denied;
        denied.category = QStringLiteral("控制"); denied.action = action;
        denied.result = AuditLog::Blocked; denied.reason = message;
        denied.auth = QStringLiteral("handle"); denied.src = QStringLiteral("ui");
        if (m_audit) m_audit->write(denied);
        return;
    }
    const QString method = QString::fromStdString(verifiedMethod);
    // 不可变身份快照：动作异步回执/审计不得再从当前会话或人脸库补读姓名/角色。
    m_model->setAuthContext(method, QString::fromStdString(identity.name),
                            QString::fromStdString(identity.role));
    // ★ 2026-12-10：未戴安全帽 → 软禁高风险操作（屏上拦 + 留痕，**不下发主板闭锁**）。
    //   只有弹层里的"操作密码 override"（authMethod=password_override）能放行，语义是
    //   "我确认这是误报/已知晓" —— 约束力靠审计留痕追责，不靠技术阻断（主板固件不改，
    //   加不了独立的管理员密码寄存器，override 只能复用 0x0039）。
    //   六个动作全部在拦截范围：selfcheck 也会下发线圈 11（异常时置 0x0101.15 故障位
    //   并保持闭锁），不是只读探测。
    //
    // ★ 第二轮审计 K24（2026-12-12）：判据从 `helmetViolation()` 换成
    //   `helmetMustBlock()`（四态）。原来的布尔只有"检出未戴"这一个 True 来源，
    //   "模型没加载 / 取不到帧 / 推理失败" 全是 false → **fail-open**：
    //   人可以不戴帽、甚至摄像头根本没画面，高风险动作照样下发。
    //   现在 Violation / Unknown / Fault 都拦，只有明确的 Compliant 放行 ——
    //   取舍是安全侧的：多拦几次有 password_override 兜底，
    //   少拦一次可能让人不戴帽进柜。
    const bool helmet = m_inference && m_inference->helmetMustBlock();
    if (helmet && method != QLatin1String("password_override")) {
        // 原因要分清"确实未戴"与"状态未知/故障" —— 两种排查方向完全不同。
        const QString stateText = m_inference ? m_inference->helmetStateText()
                                              : QStringLiteral("状态未知");
        const QString why = (m_inference && m_inference->helmetState() == helmet_state::State::Violation)
            ? QStringLiteral("未戴安全帽，已拦截")
            : QStringLiteral("安全帽状态不可确认（%1），已拦截高风险操作").arg(stateText);
        qWarning() << "[安全帽] 拦截高风险操作:" << action << "方式" << method
                   << "状态" << stateText;
        OpTrace::begin(QStringLiteral("安全帽拦截"), method);
        OpTrace::stage(QStringLiteral("动作"), action, false);
        OpTrace::end(false, why);
        if (m_audit) {
            AuditLog::Rec r;
            r.category = QStringLiteral("控制");
            r.action   = action;
            r.target   = action;
            r.result   = AuditLog::Reject;
            r.reason   = why;
            r.auth     = method;
            r.user     = QString::fromStdString(identity.name);
            r.src      = QStringLiteral("ui");
            m_audit->write(r);
        }
        m_model->notify(why, false);
        // 早退由 AuthSnapshotGuard 统一清空快照（审计修复 B2）。
        return;
    }

    // ★ 开一条操作轨迹：认证 → 动作 → 下发 → 回执 → 回读 → 审计 全部挂在这一个号上。
    //   收尾**不在这里做** —— 下发是异步的（回执 1.5s、回读 3.5s），
    //   由 startAll() 里那条 1 秒定时器的 idleTick() 在空闲后收。
    // ★ G-126（2026-12-10，保留/转交，未在本轮实施）：OpTrace 只有"当前一条轨迹"
    //   （optrace.cpp 的 begin/stage 直接覆盖全局当前号），自检流程与用户操作交叠时
    //   会互相打断，阶段被记到别人的轨迹上。根治要给轨迹带发起来源键（同源打断、
    //   跨源并行小容量），并在打断汇总行里带上旧轨迹未收完的阶段数 —— 那是
    //   optrace.cpp/.h 的数据模型改造，不在前端/装配范围内，单独按 G-126 实施。
    OpTrace::begin(QStringLiteral("认证操作"), method);
    OpTrace::stage(QStringLiteral("认证"), QStringLiteral("方式 %1").arg(method));
    OpTrace::stage(QStringLiteral("动作"), action);
    if (helmet) {
        // override 放行也要留痕：事后要能查到"没戴安全帽时是谁放行的"
        qWarning() << "[安全帽] 未戴安全帽，密码 override 放行:" << action;
        OpTrace::stage(QStringLiteral("安全帽"),
                       QStringLiteral("未戴安全帽，密码 override 放行"), false);
    }

    // ★ G-180（2026-12-10）：动作码 → 槽函数收进一张表，做单一事实源。
    //   原来是一条 if-else 链，码字符串同时硬编码在 QML（requestFaceAuth 的第二参）
    //   和这里两处；新增一个操作要改三处，漏改只在运行时静默（点了没反应）。
    //   现在加操作 = 表里加一行。未命中的码同时给三处反馈：操作轨迹、run.log、
    //   以及顶部提示条 —— 现场没有 SSH，只写 qWarning 等于没提示。
    struct AuthAction {
        const char* code;
        void (*run)(SwitchBoardModel*);
    };
    static const AuthAction kAuthActions[] = {
        { "noClose_on",  [](SwitchBoardModel* m) { m->setNoClose(true); } },
        { "noClose_off", [](SwitchBoardModel* m) { m->setNoClose(false); } },
        { "listing_on",  [](SwitchBoardModel* m) { m->setListing(true); } },
        { "listing_off", [](SwitchBoardModel* m) { m->setListing(false); } },
        { "selfcheck",   [](SwitchBoardModel* m) { m->runSelfCheck(); } },
        { "remoteTrip",  [](SwitchBoardModel* m) { m->remoteTrip(); } },
    };
    bool handled = false;
    for (const AuthAction& a : kAuthActions) {
        if (action == QLatin1String(a.code)) { a.run(m_model); handled = true; break; }
    }
    if (!handled) {
        OpTrace::stage(QStringLiteral("动作"), QStringLiteral("未知动作码 %1").arg(action), false);
        qWarning() << "[认证] 未知动作码:" << action;
        m_model->notify(QStringLiteral("未知动作码 %1，本次操作没有下发").arg(action), false);
    }
    // ★ G-123/K16：令牌用完即清，包括已固定到异步 Pending 的身份快照。
    m_model->setAuthContext(QString());
}

void AppCore::executeFaceWrite(const QString& action, const QString& credential,
                               const QVariantMap& request)
{
    // pending 由 requestFaceWriteAuth 在弹层 onOpened→beginAuth 前放入；
    // main.qml 透传的 request 不能替换或扩张固定目标。
    if (action != QLatin1String("faceEnroll") && action != QLatin1String("faceRemove")
        && action != QLatin1String("faceSetRole") && action != QLatin1String("faceExport")) {
        m_model->notify(QStringLiteral("未知人员库操作，已拒绝"), false);
        emit faceWriteFinished(action, false, QStringLiteral("未知人员库操作，已拒绝"));
        return;
    }
    const QVariantMap writeRequest = m_pendingFaceWrite;
    (void)request; // QML 透传值不作为授权目标；唯一事实源是后端固定请求。
    m_pendingFaceWrite.clear();
    if (writeRequest.isEmpty()) {
        const QString why = QStringLiteral("人员库操作请求已失效，请重新发起");
        m_model->notify(why, false);
        emit faceWriteFinished(action, false, why);
        return;
    }
    std::string method;
    std::string denial;
    auth_session::Identity identity;
    if (!m_authSession.consume(action.toStdString(), credential.toULongLong(), authNowMs(),
                               &method, &identity, &denial)) {
        const QString why = QString::fromStdString(denial);
        const QString message = why.isEmpty()
            ? QStringLiteral("管理员授权已失效、已过期或不属于当前操作，请重新认证") : why;
        m_model->notify(message, false);
        emit faceWriteFinished(action, false, message);
        AuditLog::Rec denied;
        denied.category = QStringLiteral("系统"); denied.action = action;
        denied.result = AuditLog::Blocked; denied.reason = message;
        denied.auth = QStringLiteral("handle"); denied.src = QStringLiteral("ui");
        if (m_audit) m_audit->write(denied);
        return;
    }

    AuditLog::Rec done;
    done.category = QStringLiteral("系统"); done.action = action;
    done.auth = QString::fromStdString(method);
    done.user = QString::fromStdString(identity.name);
    done.src = QStringLiteral("ui");
    QString target;
    QString okText;
    if (action == QLatin1String("faceEnroll")) {
        const QString role = writeRequest.value(QStringLiteral("role")).toString();
        // K15：目标角色和写入参数在异步开始前固定，避免回调时误录为别的人员/角色。
        if (!m_subsys || !m_subsys->startFaceEnroll(
                writeRequest.value(QStringLiteral("name")).toString(), role,
                QString::fromStdString(identity.name), QString::fromStdString(identity.role))) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("人员录入请求被拒绝，请检查服务状态或稍后重试");
        } else {
            target = writeRequest.value(QStringLiteral("name")).toString();
            done.target = target;
            done.reason = QStringLiteral("已接受管理员录入请求，结果以采集回执为准");
            done.result = AuditLog::Ack;
            okText = QStringLiteral("管理员授权通过，开始采集「%1」").arg(target);
        }
    } else if (action == QLatin1String("faceRemove")) {
        target = writeRequest.value(QStringLiteral("name")).toString();
        if (target.trimmed().isEmpty() || target != writeRequest.value(QStringLiteral("confirmedName")).toString()) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("删除对象未确认或与确认内容不一致，已拒绝");
        } else if (!m_subsys) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("人脸服务未初始化，未删除");
        } else {
            QString failureReason;
            const bool removed = m_subsys->removeFaceAuthorized(
                target, QString::fromStdString(identity.name), QString::fromStdString(identity.role),
                &failureReason);
            if (!removed) {
                // 删除记录成功但照片目录失败也走这里，终态如实区分，不冒充成功。
                done.result = failureReason.startsWith(QStringLiteral("人员记录已删除"))
                    ? AuditLog::Fail : AuditLog::Blocked;
                done.reason = failureReason.isEmpty()
                    ? QStringLiteral("删除请求被拒绝，请检查服务状态或稍后重试") : failureReason;
                done.target = target;
            } else {
                done.target = target;
                done.reason = QStringLiteral("管理员已确认删除对象");
                done.result = AuditLog::Ok; // FaceService 同步返回真实删库终态
                okText = QStringLiteral("已删除「%1」").arg(target);
            }
        }
    } else if (action == QLatin1String("faceExport")) {
        target = m_pendingFaceExport;
        m_pendingFaceExport.clear();
        if (target.trimmed().isEmpty() || target != writeRequest.value(QStringLiteral("name")).toString()) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("导出目标已失效或与授权对象不一致，已拒绝");
        } else if (!m_subsys) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("文件服务未初始化，未导出");
        } else {
            m_subsys->exportFileAuthorized(target, QString::fromStdString(identity.name),
                                           QString::fromStdString(identity.role));
            done.target = target;
            done.reason = QStringLiteral("管理员已授权导出人脸附件，结果以文件回执为准");
            done.result = AuditLog::Ack;
            okText = QStringLiteral("管理员授权通过，开始导出「%1」").arg(target);
        }
    } else {
        target = writeRequest.value(QStringLiteral("name")).toString();
        const QString role = writeRequest.value(QStringLiteral("role")).toString();
        if (target.trimmed().isEmpty() || (role != QLatin1String("admin") && role != QLatin1String("operator"))) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("人员姓名或目标角色无效，已拒绝");
        } else if (!m_subsys || !m_subsys->setFaceRoleAuthorized(
                       target, role, QString::fromStdString(identity.name), QString::fromStdString(identity.role))) {
            done.result = AuditLog::Blocked;
            done.reason = QStringLiteral("改角色请求被拒绝，请检查服务状态或稍后重试");
        } else {
            done.target = target;
            done.val = role;
            done.reason = QStringLiteral("管理员已确认角色变更");
            done.result = AuditLog::Ack;
            okText = QStringLiteral("已将「%1」角色改为%2").arg(target, role == QLatin1String("admin")
                ? QStringLiteral("管理员") : QStringLiteral("运维"));
        }
    }
    if (m_audit) m_audit->write(done);
    if (!okText.isEmpty()) m_model->notify(okText, true);
    else m_model->notify(done.reason, false);
    emit faceWriteFinished(action, !okText.isEmpty(),
                           okText.isEmpty() ? done.reason : QStringLiteral("授权已通过，正在执行"));
}

// ============================================================
// 整机自检（自检页）
// ------------------------------------------------------------
// 定位：**现场排障的第一入口**。以前要回答"为什么不通"，只能 SSH 上去翻 run.log，
// 而现场站着的人没有 SSH、也不会翻日志。这里把"能不能用"拆成五块，每块给
// (等级, 当前值, 一句话说明)，等级在后端算好，QML 只负责上色。
//
// 等级口径（后端统一决定，别在 QML 里散落阈值）：
//   0 正常        —— 不用管
//   1 注意        —— 还能用，但已经在退化，需要处理
//   2 故障        —— 已经影响功能
// ============================================================
namespace {

// 在目录里真写一个文件再删掉。
// ★ 不用 QFileInfo::isWritable()：它只看权限位，而现场最常见的三种"不可写"
//   —— 盘满、只读挂载、inode 用尽 —— 权限位全都是正常的。
//   反过来也必须能删：循环覆盖录像、导出后清场都要删，只读介质上"能写不能删"照样出事。
bool probeWritable(const QString& dir, QString* why) {
    if (!QDir().mkpath(dir)) {
        if (why) *why = QStringLiteral("目录建不出来");
        return false;
    }
    const QString probe = QDir(dir).filePath(QStringLiteral(".rw_probe"));
    QFile f(probe);
    if (!f.open(QIODevice::WriteOnly)) {
        if (why) *why = f.errorString();
        return false;
    }
    const qint64 n = f.write("ok", 2);
    f.close();
    if (n != 2) {
        if (why) *why = QStringLiteral("只写进 %1 字节").arg(n);
        QFile::remove(probe);
        return false;
    }
    if (!QFile::remove(probe)) {
        if (why) *why = QStringLiteral("能写但删不掉");
        return false;
    }
    if (why) why->clear();
    return true;
}

// 磁盘容量专用（要显示到 GB，负数表示"读不到"）。backend_util.h 的 sizeText()
// 是给文件列表用的，只到 MB —— 两者格式不同、用途不同，不是重复实现，别互相替换。
QString humanSize(qint64 b) {
    if (b < 0)            return QStringLiteral("—");
    if (b < 1024)         return QString("%1 B").arg(b);
    if (b < 1024LL * 1024)         return QString("%1 KB").arg(b / 1024.0, 0, 'f', 0);
    if (b < 1024LL * 1024 * 1024)  return QString("%1 MB").arg(b / 1048576.0, 0, 'f', 1);
    return QString("%1 GB").arg(b / 1073741824.0, 0, 'f', 2);
}

}   // namespace

namespace {

// ------------------------------------------------------------
// 自检条目收集器与五个检查组
// ------------------------------------------------------------
// 所有条目走这一个出口，保证"最坏等级"不会漏算；五个检查组各自只负责
// 「查什么、怎么判」，不再各自维护 items/worst。
struct Checks {
    QVariantList items;
    int worst = 0;
    // 通信段的统计量：最终日志要用，跨组传递
    bool modbusOn = false;
    bool commOk   = false;
    int  okN = 0, toN = 0, exN = 0, late = 0;

    void add(const QString& group, const QString& name, const QString& value,
             int level, const QString& note) {
        items.append(QVariantMap{ {QStringLiteral("group"),  group},
                                  {QStringLiteral("name"),   name},
                                  {QStringLiteral("value"),  value},
                                  {QStringLiteral("level"),  level},
                                  {QStringLiteral("note"),   note} });
        if (level > worst) worst = level;
    }
};

// 1) 通信：通道 / 链路 / 断链 / 收发 / 拒帧 / RS485 方向 / 轮询 / 记录区 / 人脸库
void checkComm(Checks& c, const ModbusManager* mb, const SubsystemModel* sub)
{
    // ---------- 1 通信 ----------
    const QVariantMap d = mb->diagnose();
    const bool modbusOn = d.value(QStringLiteral("enabled")).toBool();
    const bool commOk   = d.value(QStringLiteral("comm")).toBool();

    c.add(QStringLiteral("通信"), QStringLiteral("通道"),
        d.value(QStringLiteral("channel")).toString(),
        modbusOn ? 0 : 1,
        modbusOn ? d.value(QStringLiteral("endpoint")).toString()
                 : QStringLiteral("演示模式，数据不代表真实装置"));

    c.add(QStringLiteral("通信"), QStringLiteral("链路"),
        commOk ? QStringLiteral("已连接") : QStringLiteral("未连接"),
        commOk ? 0 : 2,
        commOk ? QString() : QStringLiteral("检查接线与主板供电"));

    // 断链次数：界面只显示"正常/中断"两个瞬时态，而一条每 5 分钟掉一次、
    // 立刻又连上的链路，在任何一次驻足观看时都是"正常"的 —— 只有累计次数能暴露它。
    const int downs = d.value(QStringLiteral("linkDowns")).toInt();
    c.add(QStringLiteral("通信"), QStringLiteral("累计断链"),
        QString("%1 次 · 本次已连 %2")
            .arg(downs).arg(d.value(QStringLiteral("upSince")).toString()),
        downs > 20 ? 1 : 0,
        downs > 20 ? QStringLiteral("反复掉线：查接线与终端电阻")
                   : QString());

    const int okN = d.value(QStringLiteral("ok")).toInt();
    const int toN = d.value(QStringLiteral("timeout")).toInt();
    const int exN = d.value(QStringLiteral("exc")).toInt();
    // 超时和异常码必须分开看，它们指向完全不同的故障：
    //   超时多 = 帧没走到或没回来 → 线、地址、波特率
    //   异常码多 = 帧走到了、主板明确拒绝 → 参数越界、地址不存在
    c.add(QStringLiteral("通信"), QStringLiteral("收发"),
        QStringLiteral("成功 %1 · 失败 %2").arg(okN).arg(toN + exN),
        (toN + exN > 0) ? 1 : 0,
        (toN + exN == 0) ? QString()
        : toN > exN      ? QStringLiteral("超时为主：先查接线与地址")
                         : QStringLiteral("主板拒绝了请求：查参数是否越界"));

    const int late = d.value(QStringLiteral("late")).toInt();
    const int badCrc = d.value(QStringLiteral("badCrc")).toInt();
    if (late + badCrc > 0) {
        // 坏帧是"收发"的补充说明，没有坏帧就不占一行
        c.add(QStringLiteral("通信"), QStringLiteral("应答错配"),
            QString("%1 帧").arg(late + badCrc), 1,
            QStringLiteral("应答与请求对不上：有别的设备在总线上，或从站回得太慢"));
    }

    const bool pollFast = d.value(QStringLiteral("pollFast")).toBool();
    c.add(QStringLiteral("通信"), QStringLiteral("数据刷新"),
        pollFast ? QStringLiteral("运行中") : QStringLiteral("已停止"),
        pollFast ? 0 : 1,
        pollFast ? QString()
                 : QStringLiteral("数据不再更新，界面停在最后一帧"));

    // 记录区：能不能读到，直接决定"事件页里那些是屏侧攒的、哪些是主板记的"。
    // 读不到不算故障（点表都没给字段，主板完全可能没实现），但必须说清楚，
    // 否则运维会把屏侧自己攒的演示事件当成主板里的真记录。
    {
        const bool recOff  = d.value(QStringLiteral("recOff")).toBool();
        const QVariantMap ea = sub->recordBlockInfo(0);
        const QVariantMap oa = sub->recordBlockInfo(1);
        const bool seen = ea.value(QStringLiteral("seen")).toBool()
                       || oa.value(QStringLiteral("seen")).toBool();
        QString val, note;
        int lv = 0;
        if (!modbusOn) {
            val  = QStringLiteral("未启用");
            note = QStringLiteral("演示模式不读主板记录");
            lv   = 1;
        } else if (recOff) {
            val  = QStringLiteral("未接入");
            note = QStringLiteral("主板暂无这两块记录，不影响其他功能");
            lv   = 1;
        } else if (!seen) {
            val  = QStringLiteral("读取中");
            note = QStringLiteral("链路接通后开始读");
            lv   = 1;
        } else {
            val = QString("%1 条 / %2 条")
                      .arg(ea.value(QStringLiteral("count")).toInt())
                      .arg(oa.value(QStringLiteral("count")).toInt());
            note = QString();
        }
        c.add(QStringLiteral("通信"), QStringLiteral("事件记录"), val, lv, note);
    }

    // 人脸库：能开库才有"人脸授权"这条路，开不了就退回密码兜底。单独一条，
    // 让现场一眼看到"为什么这台柜子要输密码而不是刷脸"。
    {
        const QVariantMap fi = sub->faceInfo();
        if (fi.value(QStringLiteral("ready")).toBool()) {
            const int people = fi.value(QStringLiteral("people")).toInt();
            c.add(QStringLiteral("通信"), QStringLiteral("人脸库"),
                QStringLiteral("%1 人 / %2 张")
                    .arg(people)
                    .arg(fi.value(QStringLiteral("faces")).toInt()),
                people > 0 ? 0 : 1,
                people > 0 ? QString()
                           : QStringLiteral("未录入授权人员，人脸授权不可用"));
        } else {
            c.add(QStringLiteral("通信"), QStringLiteral("人脸库"),
                QStringLiteral("不可用"),
                1,
                QStringLiteral("人脸库打不开，授权改用密码"));
        }
    }

    // 供最终日志使用（超时/异常码/拒帧分开计数，含义完全不同）
    c.modbusOn = modbusOn;
    c.commOk   = commOk;
    c.okN = okN; c.toN = toN; c.exN = exN; c.late = late;
}

// 2) 时间：屏侧 vs 主板 DS1302（断链时不判偏差，否则会把"网线掉了"报成"时钟不准"）
void checkTime(Checks& c, const SwitchBoardModel* model)
{
    // ---------- 2 时间 ----------
    // ★ 通信断了就不能判偏差：断连时 boardClock 停在最后一帧（tick() 在真数据源下不造数），
    //   而系统时间继续走 —— 断得越久"偏差"越大，会误报"建议对时"，
    //   把"网线掉了"错报成"时钟不准"，排查方向又反了。
    const QString sysT = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const QString brdT = model->boardClock();
    const QDateTime bdt = QDateTime::fromString(brdT, QStringLiteral("yyyy-MM-dd hh:mm:ss"));
    const bool driftKnown = bdt.isValid();
    const int driftSec = driftKnown ? int(qAbs(bdt.secsTo(QDateTime::currentDateTime()))) : 0;
    if (c.modbusOn && !c.commOk) {
        c.add(QStringLiteral("时间"), QStringLiteral("屏 / 主板"),
            QString("%1  /  %2").arg(sysT.mid(11), brdT.mid(11)),
            1, QStringLiteral("通信中断，主板时间停在断连那一刻"));
    } else {
        const int lv = !driftKnown ? 1 : (driftSec > 60 ? 2 : (driftSec > 5 ? 1 : 0));
        QString note;
        if (!driftKnown)      note = QStringLiteral("读不到主板时间");
        else if (!c.modbusOn) note = QString();
        else if (driftSec > 60) note = QStringLiteral("偏差 %1 秒，需对时").arg(driftSec);
        else if (driftSec > 5)  note = QStringLiteral("偏差 %1 秒，建议对时").arg(driftSec);
        c.add(QStringLiteral("时间"), QStringLiteral("屏 / 主板"),
            QString("%1  /  %2").arg(sysT.mid(11), brdT.mid(11)),
            lv, note);
    }

}

// 3) 存储：根分区 / 录像 / 审计库
void checkStorage(Checks& c, const AuditLog* audit)
{
    // ---------- 3 存储 ----------
    const QString appDir = QCoreApplication::applicationDirPath();
    QStorageInfo si(appDir);
    const qint64 avail = si.isValid() ? si.bytesAvailable() : -1;
    const qint64 total = si.isValid() ? si.bytesTotal() : -1;
    // 阈值按"还能录多久"想，不按百分比：剩 1GB 在这台机器上大约还能录 2 段双路录像
    const int availLv = avail < 0 ? 1 : (avail < 500LL * 1024 * 1024 ? 2
                                       : (avail < 1024LL * 1024 * 1024 ? 1 : 0));
    c.add(QStringLiteral("存储"), QStringLiteral("本机空间"),
        QString("可用 %1 / 共 %2").arg(humanSize(avail), humanSize(total)),
        availLv,
        availLv >= 2 ? QStringLiteral("不足 500 MB，录像与导出会失败，先清历史文件")
        : availLv == 1 ? QStringLiteral("不足 1 GB，只够再录两段双路录像")
                       : QString());

    // 录制目录按盘上实际占用算（不是码率×时长的推算值 —— 那个数字曾经误导容量判断）
    const QString recDir = appDir + QStringLiteral("/data/record");
    int recN = 0; qint64 recB = 0;
    for (const QFileInfo& fi : QDir(recDir).entryInfoList(QDir::Files | QDir::NoDotAndDotDot)) {
        ++recN; recB += fi.size();
    }
    const qint64 recCap = qint64(SubsystemModel::kMaxRecordMB) * 1024 * 1024;
    c.add(QStringLiteral("存储"), QStringLiteral("录像"),
        QString("%1 段 · %2 / %3").arg(recN).arg(humanSize(recB), humanSize(recCap)),
        (recB > recCap * 9 / 10) ? 1 : 0,
        (recB > recCap * 9 / 10) ? QStringLiteral("接近上限，最旧录像将被覆盖")
                                 : QStringLiteral("满后自动覆盖最旧一段"));

    // ★ G-012（2026-12-09）：审计可用性独立成红项 —— 降级=操作不落库，自检首屏必查。
    //   体积超限只是"快满了"（黄），降级/不可用才是"已经在丢记录"（红），两者不同档。
    const bool auditOk = audit && audit->ready() && !audit->degraded();
    const QVariantMap as = audit ? audit->stats() : QVariantMap();
    const qint64 auditB = as.value(QStringLiteral("bytes")).toLongLong();
    const int auditN = as.value(QStringLiteral("rows")).toInt();
    const int auditLv = !auditOk ? 2 : ((auditB > AuditLog::kMaxBytes * 9 / 10) ? 1 : 0);
    c.add(QStringLiteral("存储"), QStringLiteral("操作记录"),
        QString("%1 条 · %2 / %3")
            .arg(auditN).arg(humanSize(auditB), humanSize(AuditLog::kMaxBytes)),
        auditLv,
        !auditOk
            ? QStringLiteral("审计库不可用/已降级，操作不落库：%1")
                  .arg(audit ? (audit->ready() ? audit->degradedReason()
                                               : audit->lastError())
                             : QStringLiteral("未装配"))
            : QStringLiteral("保留 %1 天，超出自动清理").arg(AuditLog::kRetentionDays));

}

// 4) 可写性：真写一个文件再删（60 秒内复用上次结果，force 时强制重测）
// ★ G-096（2026-12-09）：缓存由 AppCore 的 mutable 成员持有（m_rwCache/m_rwStamp），
//   不再用匿名 namespace 的函数级 static —— 线程归属（主线程）由成员归属自文档化。
void checkWritable(Checks& c, bool force,
                   QHash<QString, QPair<bool, QString>>& rwCache, qint64& rwStampMonoMs)
{
    // ---------- 4 可写性 ----------
    const QString appDir = QCoreApplication::applicationDirPath();
    // ★ 探测要真写盘再删，不能每次刷新都做：页面每几秒刷一次，一天就是几万次写 eMMC，
    //   既伤寿命又会污染正在跑的压测采样。60 秒内复用上次结果 ——
    //   "盘突然变只读"这种变化不需要秒级发现，一分钟足够。
    //   人主动点"重新检测"(logIt=true) 时强制重测，免得看到的是一分钟前的缓存。
    const bool rwFresh = rwStampMonoMs > 0 && !force
                         && frame_watch::monotonicMs() - rwStampMonoMs < 60000;
    const QVector<QPair<QString, QString>> dirs = {
        { QStringLiteral("录像目录"), appDir + QStringLiteral("/data/record") },
        { QStringLiteral("导出目录"), appDir + QStringLiteral("/data/export") },
        { QStringLiteral("审计目录"), appDir + QStringLiteral("/data/audit") },
    };
    if (!rwFresh) {
        rwCache.clear();
        for (const auto& pair : dirs) {
            QString why;
            const bool ok = probeWritable(pair.second, &why);
            rwCache.insert(pair.first, qMakePair(ok, why));
        }
        rwStampMonoMs = frame_watch::monotonicMs();
    }
    // 三个目录合并成一条：现场不需要知道"哪几个子目录各自可写"，
    // 只关心"能不能存东西"。任何一个写不进去就报异常，并指出是哪个。
    QString badDir;
    for (const auto& pair : dirs) {
        const QPair<bool, QString> r = rwCache.value(pair.first, qMakePair(false, QStringLiteral("未探测")));
        if (!r.first && badDir.isEmpty()) badDir = pair.first;
    }
    c.add(QStringLiteral("存储"), QStringLiteral("读写"),
        badDir.isEmpty() ? QStringLiteral("正常") : QStringLiteral("异常"),
        badDir.isEmpty() ? 0 : 2,
        badDir.isEmpty() ? QString() : (badDir + QStringLiteral("写不进去，磁盘只读或已满")));

}

// 5) 服务：运行时长 / 软件版本
void checkService(Checks& c, const SwitchBoardModel* model, qint64 bornMonoMs)
{
    // ---------- 5 服务 ----------
    const qint64 ageSec = bornMonoMs > 0
        ? (frame_watch::monotonicMs() - bornMonoMs) / 1000 : -1;
    // 不足一分钟就报秒数：刚崩过重启时显示"0 分钟"等于什么都没说，
    // 而"23 秒"一眼就能对上"我刚才是不是按了重启"。
    const QString ageTxt = ageSec < 0 ? QStringLiteral("—")
        : ageSec < 60     ? QString("%1 秒").arg(ageSec)
        : ageSec < 3600   ? QString("%1 分钟").arg(ageSec / 60)
        : ageSec < 86400  ? QString("%1 小时 %2 分").arg(ageSec / 3600).arg((ageSec % 3600) / 60)
                          : QString("%1 天 %2 小时").arg(ageSec / 86400).arg((ageSec % 86400) / 3600);
    // 运行时长是判断"是不是刚崩过重启了"的唯一依据：看到"3 分钟"就说明它崩过
    c.add(QStringLiteral("服务"), QStringLiteral("已运行"),
        ageTxt, (ageSec >= 0 && ageSec < 300) ? 1 : 0,
        (ageSec >= 0 && ageSec < 300) ? QStringLiteral("刚启动，如非手动重启说明中途中断过")
                                      : QString());

    c.add(QStringLiteral("服务"), QStringLiteral("软件版本"),
        model->softVer().isEmpty() ? QStringLiteral("—") : model->softVer(),
        0, QString());

}

// 6) 视觉（AI）：引擎 / 取帧来源 / 最近一次出结果 / 结果真伪 / 本帧检出
//
// 为什么必须单列一组：AI 的故障形态是"界面照旧、其实是旧数据或根本没跑"。
// 视频页那张调试卡只在视频页可见 —— 人在装置状态页操作时，AI 停了完全看不出来。
// 这一组要回答的就是"它现在还在出结果吗、出的结果能不能信"。
void checkVision(Checks& c, const InferenceManager* inf)
{
    // ---------- 6 视觉（AI）----------
    const bool ready = inf->available();
    c.add(QStringLiteral("视觉"), QStringLiteral("识别引擎"),
        ready ? QStringLiteral("就绪") : QStringLiteral("未启用"),
        ready ? 0 : 1,
        ready ? QStringLiteral("人脸识别 · 安全帽检测")
              : QStringLiteral("人脸授权改用密码"));

    const QString src = inf->sourceDesc();
    c.add(QStringLiteral("视觉"), QStringLiteral("取帧来源"),
        src.isEmpty() ? QStringLiteral("未接入") : src,
        src.isEmpty() ? 1 : 0,
        QString());

    const QString configIssue = AiVision::configurationIssue();
    c.add(QStringLiteral("视觉"), QStringLiteral("设备配置"),
        configIssue.isEmpty() ? QStringLiteral("无已知冲突") : QStringLiteral("冲突"),
        configIssue.isEmpty() ? 0 : 2,
        configIssue);

    // 最近一次出结果：这一条是整个视觉组最关键的判据。
    // ★ "没出结果"并不等于故障 —— 视频页没打开时按设计就不取帧
    //   （不为了 AI 单独拉一路 RTSP，否则会顶掉录像会话、白占带宽）。
    //   所以先看有没有可复用帧，再判超时，否则会把正常待机误报成故障。
    const int age = inf->lastRunAgeSec();
    QString ageVal, ageNote;
    int ageLv = 0;
    if (!ready) {
        ageVal  = QStringLiteral("未运行");
        ageNote = QString();
    } else if (!AiVision::hasReusableFrame()) {
        ageVal  = age < 0 ? QStringLiteral("未取帧")
                          : QStringLiteral("未取帧 · 上次 %1 秒前").arg(age);
        ageNote = QStringLiteral("视频页未打开时不取帧");
    } else if (age < 0) {
        ageVal  = QStringLiteral("尚无结果");
        ageNote = QStringLiteral("画面已在预览但识别未产出，可稍候或重启");
        ageLv   = 1;
    } else if (age <= 30) {
        ageVal  = QString("%1 秒前").arg(age);
        ageNote = QString();
    } else if (age <= 180) {
        ageVal  = QString("%1 秒前").arg(age);
        ageNote = QStringLiteral("响应偏慢");
        ageLv   = 1;
    } else {
        ageVal  = QString("%1 秒前").arg(age);
        ageNote = QStringLiteral("识别已停止，建议重启装置");
        ageLv   = 2;
    }
    c.add(QStringLiteral("视觉"), QStringLiteral("最近一次出结果"), ageVal, ageLv, ageNote);

    // 结果真伪：sim=true 是"随机数占位"，一定要能一眼看出来
    const bool sim = inf->sim();
    if (sim) {
        c.add(QStringLiteral("视觉"), QStringLiteral("结果来源"),
            QStringLiteral("模拟数据"), 2,
            QStringLiteral("不能作为判断依据"));
    }

    // 本帧检出：注意这不是设备健康判据（"有人没戴安全帽"是现场事实，不是屏坏了）
    c.add(QStringLiteral("视觉"), QStringLiteral("本帧检出"),
        QString("%1 张脸 · 安全帽 戴 %2 / 未戴 %3")
            .arg(inf->faceCount()).arg(inf->helmetOk()).arg(inf->helmetNo()),
        0, QString());
}

// 7) 视频：两路 IPC 各自"配了没有 / 在不在预览 / 出没出帧" + 录像来源
//
// 为什么按"通道"而不按"模块"：视频黑屏是最容易被当成"屏坏了"的故障，
// 而它其实分三种完全不同的原因 —— 没配地址（彩条）、配了没打开（未预览）、
// 打开了没帧（IPC/网络/解码）。三种的处置动作完全不同，必须在自检里分开显示。
void checkVideo(Checks& c, const MediaStore* media)
{
    // ---------- 7 视频 ----------
    // ★ G-035（2026-12-09）：通道状态由 MediaStore::channelState() 查，
    //   本层不再直接依赖 VideoView 具体实现类（装配根依赖面收敛）。
    bool anyIpc = false;
    for (int i = 1; i <= 2; ++i) {
        const QString name = QStringLiteral("通道%1").arg(i);
        const QVariantMap st = media ? media->channelState(i) : QVariantMap();
        if (!st.value(QStringLiteral("configured")).toBool()) {
            c.add(QStringLiteral("视频"), name, QStringLiteral("未接入"), 0, QString());
            continue;
        }
        anyIpc = true;
        if (!st.value(QStringLiteral("previewing")).toBool()) {
            c.add(QStringLiteral("视频"), name, QStringLiteral("未在预览"), 0,
                  QStringLiteral("视频页未打开"));
            continue;
        }
        const bool live = st.value(QStringLiteral("live")).toBool();
        c.add(QStringLiteral("视频"), name,
            live ? QString("实时 · %1 fps").arg(st.value(QStringLiteral("fps")).toInt())
                 : st.value(QStringLiteral("status")).toString(),
            live ? 0 : 2,
            live ? QString()
                 : QStringLiteral("检查摄像头电源与网络"));
    }

    // 录像来源：判"录下来的到底是不是监控"的唯一依据。
    // 与存储组那条不同 —— 存储组看的是"盘还剩多少"，这条看的是"录的是不是真事"。
    const QString recUri = qEnvironmentVariable("DDCJ_RECORD_URI").trimmed();
    const bool fake = recUri.isEmpty() && !anyIpc;
    c.add(QStringLiteral("视频"), QStringLiteral("录像来源"),
        recUri.isEmpty() ? (anyIpc ? QStringLiteral("跟随通道画面")
                                   : QStringLiteral("测试画面"))
                         : QStringLiteral("另设来源"),
        fake ? 1 : 0,
        fake ? QStringLiteral("未接入摄像头，录到的是测试画面") : QString());
}

// 8) 界面：QML 加载期错误。Qt 只当 qWarning 打，页面照常显示 —— 但坏掉的那块是空的。
void checkUi(Checks& c)
{
    const int n = LogSys::qmlLoadErrorCount();
    const QStringList samples = LogSys::qmlLoadErrorSamples();
    c.add(QStringLiteral("界面"), QStringLiteral("QML 加载"),
          n == 0 ? QStringLiteral("正常") : QStringLiteral("%1 条错误").arg(n),
          n == 0 ? 0 : 2,
          n == 0 ? QString() : samples.value(0));
}

} // namespace

QVariantMap AppCore::selfCheck(bool logIt) const {
    Checks c;
    checkComm(c, m_modbus, m_subsys);
    // R2-F-16：自检故障位 .15 独立于总告警 .14；线圈 11 的 Ack 不能代替结果事实。
    const bool faultKnown = m_model->stateKnown();
    const bool fault = m_model->deviceStatus().value(QStringLiteral("almFault")).toBool();
    c.add(QStringLiteral("控制"), QStringLiteral("自检故障位"),
          !faultKnown ? QStringLiteral("未知") : (fault ? QStringLiteral("故障") : QStringLiteral("无故障")),
          !faultKnown ? 1 : (fault ? 2 : 0),
          fault && faultKnown ? QStringLiteral("0x0101.15 已置位并保持闭锁；请检查装置，不要解除闭锁") : QString());
    checkTime(c, m_model);
    checkStorage(c, m_audit);
    checkWritable(c, logIt, m_rwCache, m_rwStampMonoMs);
    checkService(c, m_model, m_bornMonoMs);
    // ★ 视觉与视频原先不在自检里 —— 而这两块恰恰是最容易坏的
    //   （GStreamer 管线、RKNN 模型加载、硬解），且坏了不报错，只是"没画面/数字不动"。
    //   补进来之后，"自检"页才是唯一的故障入口：运维只用记一个地方。
    checkVision(c, m_inference);
    checkVideo(c, m_subsys ? m_subsys->media() : nullptr);
    c.add(QStringLiteral("显示"), QStringLiteral("背光节点"),
         m_backlight ? m_backlight->status() : QStringLiteral("未装配"),
         m_backlight && m_backlight->available() ? 0 : 1,
         m_backlight && m_backlight->available()
             ? QStringLiteral("可执行真实熄屏/唤醒；电流与亮灭仍需真板测量")
             : QStringLiteral("仅有视觉遮罩，不能宣称真实熄屏"));
    checkUi(c);

    // ---------- 能力边界 ----------
    // 现场不需要看到这一节：缺陷编号、点表缺口是内部台账，写在屏幕上是
    // "把草稿贴到墙上"。字段仍保留空 list，QML 侧据此整块不显示。
    QStringList limits;

    QVariantMap out;
    out.insert(QStringLiteral("items"),  c.items);
    out.insert(QStringLiteral("limits"), limits);
    out.insert(QStringLiteral("level"),  c.worst);
    out.insert(QStringLiteral("levelText"),
               c.worst >= 2 ? QStringLiteral("故障") :
               c.worst >= 1 ? QStringLiteral("有注意项") : QStringLiteral("全部正常"));
    out.insert(QStringLiteral("stamp"), QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")));
    if (logIt) {
        // 只在人主动"重新检测"时记日志。页面自动刷新是每几秒一次，
        // 每次都打会把 run.log 冲成噪声，真正的事件反而被埋掉。
        qInfo() << "[运行自检]" << c.worst << out.value(QStringLiteral("levelText")).toString()
                << "条目" << c.items.size()
                << "通信" << (c.commOk ? "通" : "断")
                << "超时" << c.toN << "异常码" << c.exN << "拒帧" << c.late
                << "视觉" << (m_inference->available() ? "就绪" : "未启用")
                << "视觉最后出结果(秒)" << m_inference->lastRunAgeSec();
        // 只记"有问题的条目"。全量 25 条每次都写会把 run.log 冲成噪声，
        // 而"哪一项是黄的/红的、它的原话是什么"恰恰是事后唯一需要的东西 ——
        // 光记一个总数和"故障"两个字，等于什么都没记。
        // 「界面 · QML 加载」的 note 是错误原文（含特征串），回放时不能再被 handler 计数。
        LogSys::setQmlErrorMute(true);
        for (const QVariant& v : c.items) {
            const QVariantMap m = v.toMap();
            if (m.value(QStringLiteral("level")).toInt() <= 0) continue;
            qWarning() << "[运行自检]" << m.value(QStringLiteral("group")).toString()
                       << "·" << m.value(QStringLiteral("name")).toString()
                       << "=" << m.value(QStringLiteral("value")).toString()
                       << "—" << m.value(QStringLiteral("note")).toString();
        }
        LogSys::setQmlErrorMute(false);
    }
    return out;
}

QVariantList AppCore::opTraces(int n) const {
    return OpTrace::recent(n);
}

QVariantMap AppCore::auditStats() const {
    return m_audit ? m_audit->stats() : QVariantMap{};
}

int AppCore::maintainAudit() {
    if (!m_audit || !m_audit->ready()) return 0;
    return m_audit->maintain(AuditLog::kRetentionDays, AuditLog::kMaxBytes);
}

bool AppCore::clearAudit() {
    if (!m_audit || !m_audit->ready()) {
        m_auditTaskKind = QStringLiteral("clear");
        m_auditTaskMessage = QStringLiteral("清空失败：审计库未打开");
        m_auditTaskOk = false;
        emit auditTaskStateChanged();
        m_model->notify(m_auditTaskMessage, false);
        return false;
    }
    if (m_audit->taskBusy()) {
        m_model->notify(QStringLiteral("审计任务正在后台执行，请稍候"), false);
        return false;
    }
    m_auditTaskKind = QStringLiteral("clear");
    m_auditTaskMessage = QStringLiteral("正在后台清空审计库…");
    m_auditTaskOk = true;
    emit auditTaskStateChanged();
    const bool started = m_audit->purgeAllAsync([this](int removed, const QString& error) {
        m_auditTaskMessage = error.isEmpty()
            ? (removed > 0 ? QString("已清空审计库 %1 条（不可恢复）").arg(removed)
                           : QStringLiteral("审计库已清空（原库无记录）"))
            : (removed >= 0 ? QString("已删除 %1 条，但压缩失败：%2").arg(removed).arg(error)
                            : QString("清空失败：%1").arg(error));
        m_auditTaskOk = error.isEmpty() && removed >= 0;
        // 只有 DELETE 成功才清本次开机的过程轨迹；失败/VACUUM 失败不假装全清干净。
        if (m_auditTaskOk) OpTrace::clear();
        emit auditTaskStateChanged();
        m_model->notify(m_auditTaskMessage, m_auditTaskOk);
    });
    if (!started) {
        m_auditTaskMessage = QStringLiteral("清空失败：无法启动后台任务");
        m_auditTaskOk = false;
        emit auditTaskStateChanged();
        m_model->notify(m_auditTaskMessage, false);
    }
    return started;
}

QString AppCore::exportAudit(const QString& fromIso, const QString& toIso) {
    if (!m_audit || !m_audit->ready()) {
        m_model->notify(QStringLiteral("导出失败：审计库未打开"), false);
        return QString();
    }
    int written = 0;
    const QString path = m_audit->exportCsvEx(fromIso, toIso, &written);
    if (path.isEmpty()) {
        m_model->notify(QStringLiteral("导出失败：请检查日期或审计库"), false);
        return QString();
    }
    const QFileInfo fi(path);
    m_model->notify(QString("已导出 %1 条 → %2")
                    .arg(written).arg(fi.fileName()), true);
    m_subsys->registerFile(path, QStringLiteral("审计"));
    return path;
}

bool AppCore::auditExportAsync(const QString& fromIso, const QString& toIso) {
    if (!m_audit || !m_audit->ready()) {
        m_auditTaskKind = QStringLiteral("export");
        m_auditTaskMessage = QStringLiteral("导出失败：审计库未打开");
        m_auditTaskOk = false;
        emit auditTaskStateChanged();
        m_model->notify(m_auditTaskMessage, false);
        return false;
    }
    if (m_audit->taskBusy()) {
        m_model->notify(QStringLiteral("审计任务正在后台执行，请稍候"), false);
        return false;
    }
    m_auditTaskKind = QStringLiteral("export");
    m_auditTaskMessage = QStringLiteral("正在后台导出审计 CSV…");
    m_auditTaskOk = true;
    emit auditTaskStateChanged();
    const bool started = m_audit->exportCsvAsync(fromIso, toIso,
        [this](const QString& path, int written, const QString& error) {
            if (!path.isEmpty()) {
                m_auditTaskMessage = QString("已导出 %1 条 → %2")
                    .arg(written).arg(QFileInfo(path).fileName());
                m_auditTaskOk = true;
                // 文件台账是 QObject/QML 数据，只能在对象线程登记。
                // worker 仅返回路径与行数，绝不调用 registerFile。
                m_subsys->registerFile(path, QStringLiteral("审计"));
            } else {
                m_auditTaskMessage = error.isEmpty()
                    ? QStringLiteral("导出失败：请检查日期或审计库")
                    : QString("导出失败：%1").arg(error);
                m_auditTaskOk = false;
            }
            emit auditTaskStateChanged();
            m_model->notify(m_auditTaskMessage, m_auditTaskOk);
        });
    if (!started) {
        m_auditTaskMessage = QStringLiteral("导出失败：无法启动后台任务");
        m_auditTaskOk = false;
        emit auditTaskStateChanged();
        m_model->notify(m_auditTaskMessage, false);
    }
    return started;
}

void AppCore::notifyActivity() { emit activity(); }

// ★ 第二轮审计 K14 / R2-F-22（2026-12-12）：参数页解锁作废。
//   为什么需要这条：`ParamSettings.qml` 是常驻 Loader，`unlocked` 是页面自己的
//   property，除手动点"锁定"外没有任何地方复位它 —— 用户解锁后离开页面或熄屏，
//   下一个人直接返回该页即可改参数，绕过"进入参数设置需操作密码"的明确边界
//   （现场是同一个柜前的物理终端，不存在"换个人就不算"的前提）。
//
//   放在 AppCore 而不是让页面自己拼条件：作废来源有三处（熄屏 / 离页 / 改密码），
//   散着写必然漏一个。与 K05 的 controlReady 同一思路 —— 判据收一处，各处只订阅。
void AppCore::invalidateParamUnlock(const QString& reason)
{
    if (reason.isEmpty()) {
        qInfo() << "[参数] 解锁已作废";
    } else {
        qInfo().noquote() << "[参数] 解锁已作废：" << reason;
    }
    emit paramUnlockInvalidated(reason);
}

void AppCore::startAll() {
    // ★ G-097（2026-12-09）：幂等保护。重复调用会再建一套 tick/温度/轨迹/轮询定时器，
    //   症状（聚合计数翻倍、写放大）离根因很远 —— 这里直接拒绝第二次。
    if (m_started) {
        qWarning() << "[启动] startAll 已被调用过，忽略重复调用";
        return;
    }
    m_started = true;

    m_model->tick();
    // ★ G-195（2026-12-10）：tick() 在 Modbus 模式下开头就 return（真值不能被造数覆盖），
    //   于是这个 1.5s 定时器每拍只是"醒一下再睡"，全程空转。启用真数据源后干脆不建它。
    //   首拍 tick() 保留在上方：演示态要靠它把首屏数值填出来，真值态它本身就是空操作。
    if (!m_model->modbusSource()) {
        auto* t = new QTimer(this);
        connect(t, &QTimer::timeout, m_model, &SwitchBoardModel::tick);
        t->start(1500);
    } else {
        qInfo() << "[启动] Modbus 数据源已启用：不启动 1.5s 造数 tick 定时器";
    }
    m_modbus->start();
    m_inference->start();

    // ★ 1s 轮询落库：温度历史（点表无历史寄存器，必须屏侧自建）
    auto* th = new QTimer(this);
    connect(th, &QTimer::timeout, this, [this]() {
        for (const auto& v : m_model->tempPoints()) {
            const QVariantMap m = v.toMap();
            if (m["online"].toBool()) m_history->sample(m["id"].toInt(), m["t"].toDouble());
        }
    });
    th->start(1000);

    // ★ 操作轨迹收尾：空闲 8 秒算一次操作结束。
    //   放定时器里而不是"发起处收"—— 下发是异步的（回执 1.5s、回读 3.5s），
    //   在 executeAuth 末尾 end() 会把结果段直接切掉，轨迹就只剩"按了一下"。
    auto* ot = new QTimer(this);
    connect(ot, &QTimer::timeout, this, []() { OpTrace::idleTick(); });
    ot->start(1000);

    auto* ts = new QTimer(this);
    connect(ts, &QTimer::timeout, m_subsys, [this]() {
        // ★ G-004（2026-12-09）：先按数据年龄检查链路新鲜度 —— 超龄即回退未知态。
        //   放最前面：后面 real 判据与本轮喂数都依赖这次结果。
        m_model->checkCommFreshness();
        // 环境卡 / 局放：真数据源时全部读寄存器快照；只有演示模式才晃随机数
        const QVariantMap st = m_model->deviceStatus();
        // ★ 2026-11-24 改判据：原来是 real = st.contains("pdAA_amp")（"收没收到过帧"）。
        //   链路一断这个值就变 false → 环境卡回落到随机数：自检页明明写着"通信中断"，
        //   环境卡上的弧光/烟雾仍在跳变，看上去像真有读数。现场第一反应就是"屏在瞎报"。
        //   现在分三档：配了 Modbus 且数据新鲜 → 真值；配了 Modbus 但超龄 → 0 + 离线；
        //   完全没配 Modbus（演示模式）→ 才造数。
        // ★ G-004（2026-12-09）：判据由"pdAA_amp 键存在"改为"数据年龄新鲜"——
        //   键一旦写入就恒存在，断链后仍判真，正是审计定位的根因。
        const bool demo = !m_model->modbusSource();
        const bool real = !demo && m_model->modbusDataFresh();
        // R2-F-12：超龄/断链 → 局放三通道状态转未知，不把旧 amp/mean 当在线值；
        //   新鲜数据 → 存在性只认 pPd，在线零读数仍显示，离线非零只显示"离线"。
        if (!real && !demo) m_subsys->clearPdLive();
        else if (real) m_subsys->setPdOnline(st.value("pPd").toBool());

        auto list = m_subsys->pdChannels();
        for (const QVariant& v : list) {
            const QVariantMap m = v.toMap();
            const QString tag = m["tag"].toString();          // AA / TEV / UHF
            // ★ 没有真读数就不造数。原来 Mock 时在这里晃随机数，
            //   于是"根本没接局放传感器"的柜子上也有 0 dB 的图谱和一条假告警。
            //   不喂时页面由 pPd 在线位决定显隐；正常零读数仍是在线读数。
            if (!real || !m_subsys->pdPresent()) continue;
            const double amp  = st.value("pd" + tag + "_amp").toDouble();
            const double mean = st.value("pd" + tag + "_mean").toDouble();
            const bool   alm  = st.value("pd" + tag + "_alm").toBool();
            const int    num  = st.value("pd" + tag + "_num").toInt();
            // 三通道量程不同（dBμV / dBmV / dBm），统一夹到 ±70 只防脏数据，
            // 真正的判据是主板给的告警位，不在屏侧再拍阈值。
            m_subsys->setPd(m["id"].toInt(), qBound(-70.0, amp, 70.0),
                            qBound(-70.0, mean, 70.0), alm ? 2 : 0, num);
        }

        QVariantList env;
        auto card = [&](const QString& name, double value, const QString& unit,
                        bool online, bool alarm, const QString& key, int opt) {
            QVariantMap c;
            c["name"] = name; c["value"] = value; c["unit"] = unit;
            c["online"] = online; c["alarm"] = alarm; c["key"] = key; c["opt"] = opt;
            return c;
        };
        // 弧光强度量程 0~72 mW/cm²（告警阈值 5.00）。原演示表达式写成 bounded(60)/100.0，
        // 算出来只有 12.00~12.59 —— 那个数几乎不动，看着像"卡住了"。
        const double arcV   = real ? st["arc"].toDouble()
                                   : (demo ? 12.0 + QRandomGenerator::global()->bounded(6000) / 100.0
                                           : 0.0);
        const double smokeV = real ? st["smoke"].toDouble()
                                   : (demo ? QRandomGenerator::global()->bounded(80) * 1.0
                                           : 0.0);
        env << card("断路器室温度", st["temp1"].toDouble(), "℃",   st["pWsd1"].toBool(), st["almT1"].toBool(), "temp1", 0)
            << card("断路器室湿度", st["hum1"].toDouble(),  "%RH", st["pWsd1"].toBool(), st["almH1"].toBool(), "hum1",  0)
            << card("电缆室温度",   st["temp2"].toDouble(), "℃",   st["pWsd2"].toBool(), st["almT2"].toBool(), "temp2", 0)
            << card("电缆室湿度",   st["hum2"].toDouble(),  "%RH", st["pWsd2"].toBool(), st["almH2"].toBool(), "hum2",  0)
            << card("弧光强度", arcV,   "mW/cm²", st["pArc"].toBool(),   st["almArc"].toBool(),   "arc",   1)
            << card("烟雾浓度", smokeV, "ppm",    st["pSmoke"].toBool(), st["almSmoke"].toBool(), "smoke", 2);
        m_subsys->setEnvValues(env);
        // 弧光保护页自己的那份数据（与上面环境卡的弧光是同一个 0x0123，但两条路径各自渲染：
        // 环境卡要"在线/告警"两列，弧光页要"强度/告警值/柱条比例"）。这里把强度、告警阈值
        // （0x0017）和告警位一起喂过去，否则那一页永远是构造时的 0.35 / 500。
        // ★ 第二轮审计 K11（2026-12-12）：阈值必须转成物理量再传。
        //   fireAlarmValue() 是点表 raw（默认 500 → 5.00 mW/cm²），原来直接把 raw
        //   当 mW/cm² 传，弧光页就成了"强度 1.20 / 阈值 500"——趋势线贴地、
        //   页面标 0~1024 却在显示 toFixed(0) 的 1、参数页还把 500 写成 500 mW/cm²。
        //   现在统一走 arclight：界面只认 mW/cm²，raw 只在读写点表那一层出现。
        m_subsys->setArcValues(arcV, m_model->fireAlarmMw(), st["almArc"].toBool(),
                               st["pArc"].toBool());
    });
    ts->start(2000);
    Q_UNUSED(ts); Q_UNUSED(th);
}

// ============================================================
// ★ 2026-12-14：柜内位置信号自洽性（0x0100 开入位）
// ------------------------------------------------------------
// 老板问的"触点有没有合上"，在你们系统里已经有开关量（inClose/inOpen/
// inTest/inWork/inEarth/inStore），所以这里**不猜画面**，只查信号自相矛盾：
//   · 合位 + 分位 同时为真 → 辅助触点接错/粘连/点表语义不符
//   · 接地 + 工作位、试验 + 工作位 → 手车/刀闸位置矛盾
// 这类矛盾以前只是"两个灯都亮"，没人当故障看 —— 现在提示 + 落审计。
// 判据文案里带"语义待确认"，因为 0x0100 各位的语义仍有 Q8 未回。
// 5 分钟节流：同一条矛盾只提示一次，避免刷屏让人关掉提示条。
// ============================================================
void AppCore::checkCabinetPositions()
{
    if (!m_model) return;
    const QVariantMap ds = m_model->deviceStatus();
    const cabinet_status::Positions p = cabinet_status::fromBits(
        ds.value(QStringLiteral("inClose")).toBool(),
        ds.value(QStringLiteral("inOpen")).toBool(),
        ds.value(QStringLiteral("inTest")).toBool(),
        ds.value(QStringLiteral("inWork")).toBool(),
        ds.value(QStringLiteral("inEarth")).toBool(),
        ds.value(QStringLiteral("inStore")).toBool());

    const QVector<cabinet_status::Anomaly> bad = cabinet_status::anomalies(p);
    if (bad.isEmpty()) return;

    const qint64 now = frame_watch::monotonicMs();
    const QString desc = cabinet_status::describe(p);
    for (const cabinet_status::Anomaly& a : bad) {
        // ★ 审计修复 C5：每个矛盾类型各记各的 5 分钟节流窗口；原来全局共用一个时间戳，
        //   先出现的矛盾会把后续其它柜位矛盾一起压住，运维只会看到其中一条。
        qint64& lastAt = m_cabPosWarnAtMs[a.code];
        if (lastAt > 0 && now - lastAt < 5 * 60 * 1000) continue;
        lastAt = now;

        m_model->notify(QStringLiteral("柜内位置信号异常：%1").arg(a.text), false);
        if (m_audit) {
            AuditLog::Rec r;
            r.category = QStringLiteral("识别");
            r.action   = QStringLiteral("位置信号矛盾");
            r.target   = a.code;
            r.val      = desc;
            r.result   = AuditLog::Ack;      // 只是"记录了这个矛盾"，不是下发结果
            r.src      = QStringLiteral("modbus");
            m_audit->write(r);
        }
        qWarning().noquote() << "[柜内] 位置信号矛盾:" << a.code << a.text
                             << "当前=" << desc;
    }
}
