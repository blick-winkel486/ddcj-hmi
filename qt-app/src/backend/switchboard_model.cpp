// ============================================================
// 开关柜状态数据模型实现
// ============================================================

#include "switchboard_model.h"
#include "frame_watch.h"   // K39：持续时间统一使用单调毫秒源
#include "modbus_manager.h"
#include "modbusclient.h"
#include "backend_util.h"
#include "info_parse.h"
#include "op_edge.h"       // ★ K12：开入/人体上升沿判据（纯逻辑，可单测）
#include "point_addr.h"    // ★ K44：测点地址配对的合法性判据（纯逻辑，可单测）
#include "pwd_lock.h"      // ★ K39：密码持久锁的墙钟钳位（纯逻辑，可单测）
#include "optrace.h"       // 一次操作的全链留痕（下发/回执/回读/结论挂同一个轨迹号）

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSettings>
#include <QRandomGenerator>
#include <QTime>

// ★ G-046（2026-12-09）：无线测点部位名是运维现场配置（改名要跨重启保留）。
//   点表没有部位名寄存器、主板与它无关 —— 这是屏侧本地配置，单独落一个 JSON，
//   不塞进 settings.ini（避免与主板参数混在一处，现场也便于人工查看/备份）。
static QString tempNamesPath()
{
    return QCoreApplication::applicationDirPath()
         + QStringLiteral("/data/temp_names.json");
}

#include <sys/time.h>      // settimeofday：最终产品无 RTC，开机按主板时钟校时
#include <cerrno>          // errno / EPERM：G-048 校时失败原因
#include <cstring>         // std::strerror

// -------------------- 2) 数据模型(Mock) --------------------
SwitchBoardModel::SwitchBoardModel(QObject* parent) : QObject(parent) {
    // 下发闭环：200ms 扫一次"已发但没等到回读变化"的写
    m_txn.m_pendTimer = new QTimer(this);
    m_txn.m_pendTimer->setInterval(200);
    connect(m_txn.m_pendTimer, &QTimer::timeout, this, &SwitchBoardModel::expirePending);
    m_txn.m_pendTimer->start();

    // ★ G-030（2026-12-09）：密码失败计数 / 锁定截止时间从盘上恢复。
    //   落在 data/settings.ini（与其它屏侧设置同一处，掉电保持），
    //   否则"枚举到锁定 → 重启装置"就能把计数清零，锁定形同虚设。
    {
        QSettings s(QCoreApplication::applicationDirPath()
                        + QStringLiteral("/data/settings.ini"),
                    QSettings::IniFormat);
        m_pwdFail = s.value(QStringLiteral("security/pwdFailCount"), 0).toInt();
        m_pwdLockUntilMs = s.value(QStringLiteral("security/pwdLockUntilMs"),
                                   qint64(0)).toLongLong();

        // ★ 第二轮审计 K39 / R2-A-17 第③点（2026-12-12）：盘上的锁截止时间是**墙钟**，
        //   而本机没有 RTC、开机时间来自主板 DS1302（可能不可信）。
        //   时钟前跳（例如主板错成 2035 年）→ 截止时间被算到很远的未来 →
        //   现场表现是"密码永远锁定、重启也解不开"，只能改 ini 或刷机；
        //   时钟后跳 → 锁提前失效，防爆破被绕过。
        //   修法不是换单调时钟（持久锁必须跨重启，而单调时钟重启归零），
        //   而是给读回来的墙钟值加**合理性上界**（判据在 pwd_lock.h）。
        {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const int    failBefore = m_pwdFail;
            const qint64 lockBefore = m_pwdLockUntilMs;

            m_pwdFail = pwd_lock::clampFailCount(m_pwdFail);
            m_pwdLockUntilMs = pwd_lock::clampStoredLock(m_pwdLockUntilMs, nowMs);
            m_pwdLockMonoMs = pwd_lock::monoDeadlineFromStored(
                m_pwdLockUntilMs, nowMs, frame_watch::monotonicMs());

            if (m_pwdFail != failBefore || m_pwdLockUntilMs != lockBefore) {
                qWarning() << "[认证] 盘上密码锁状态异常，已钳到合理范围（可能是时钟跳变/手改 ini）"
                           << "fail:" << failBefore << "→" << m_pwdFail
                           << "lockMs:" << lockBefore << "→" << m_pwdLockUntilMs
                           << "now:" << nowMs;
                // 钳过就写回盘 —— 否则下次重启又要再钳一次，而且盘上一直是坏值。
                persistPwdSecurity();
            }
        }
    }
    // 温湿度 2 路（0x0107~0x010A，int16 ÷10）
    m_deviceStatus["temp1"] = 26.5; m_deviceStatus["hum1"] = 58;
    m_deviceStatus["temp2"] = 28.1; m_deviceStatus["hum2"] = 61;
    m_deviceStatus["almT1"] = false; m_deviceStatus["almH1"] = false;
    m_deviceStatus["almT2"] = false; m_deviceStatus["almH2"] = false;
    m_deviceStatus["almFault"] = false;
    m_deviceStatus["stateKnown"] = true; // 演示数据不是真机未知态
    // 6 路继电器输出（0x0103 .0~.5）
    m_deviceStatus["heat1"]   = false; m_deviceStatus["heat2"]   = false;
    m_deviceStatus["fan"]     = false; m_deviceStatus["dehumid"] = true;
    m_deviceStatus["light"]   = false; m_deviceStatus["alarm"]   = false;
    m_deviceStatus["lockClosed"] = true;   // 0x0103 .6 带电闭锁状态
    m_deviceStatus["lockAction"] = false;  // 0x0103 .7 闭锁继电器动作
    m_deviceStatus["comm"] = true;
    // ★ G-012（2026-12-09）：审计健康初值"正常"，真实状态由 AppCore 在 open 后注入。
    m_deviceStatus["auditOk"] = true;
    m_deviceStatus["auditNote"] = QString();
    // 7 路开入（0x0100 .0~.6）
    m_deviceStatus["inClose"]  = false; m_deviceStatus["inOpen"]   = true;
    m_deviceStatus["inTest"]   = true;  m_deviceStatus["inWork"]   = false;
    m_deviceStatus["inEarth"]  = false; m_deviceStatus["inStore"]  = true;
    m_deviceStatus["inSpare"]  = false;
    // 外设在线（0x0106）
    m_deviceStatus["pWireless"] = true; m_deviceStatus["pWsd1"] = true; m_deviceStatus["pWsd2"] = true;
    m_deviceStatus["pArc"]      = true; m_deviceStatus["pPd"]   = true; m_deviceStatus["pSmoke"] = true;
    m_deviceStatus["pTouch"]    = true; m_deviceStatus["pVoice"] = true;
    m_deviceStatus["pHuman"]    = false;   // 0x0106 .15 人体感应（已实装）
    m_deviceStatus["boardClock"] = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    // ★ G-106（2026-12-10）：偏差键只在真读到主板时钟（或告警）时才有意义；演示模式恒为 0 / 空。
    m_deviceStatus["clockSkewSec"]  = qlonglong(0);
    m_deviceStatus["clockSkewNote"] = QString();
    // 一次图（0x0100 派生）
    m_primaryDiagram["breaker"]  = true;
    m_primaryDiagram["breakerState"] = 1;      // 0=分闸 1=合闸 2=未知
    m_primaryDiagram["earth"]    = false;
    m_primaryDiagram["store"]    = true;
    m_primaryDiagram["live"]     = true;
    m_primaryDiagram["liveKnown"] = true;      // 演示模式：带电位是"已知"的
    m_primaryDiagram["handcart"] = 0;
    // 控制/设置类（0x0018/0x0019/0x0037/0x0038/0x0039 的屏侧镜像）
    m_control["autoHeat1"] = true;  m_control["autoHeat2"] = true;
    m_control["autoDehum"] = true;  m_control["autoFan"]   = true;   // 0x0018 默认 0x0007 → 排风默认手动
    m_control["sensor2Type"]    = 1;      // 默认弧光
    m_control["listingState"]   = 0;      // 0x0104：0 停电
    m_control["noClose"]        = false;  // 线圈 13（点表无状态位，屏侧镜像最后一次下发）
    m_control["listed"]         = false;  // 线圈 14（由 0x0104=3 反推）
    m_control["controlEnabled"] = true;   // 0x0037 .0
    // ★ 第二轮审计 K05/K13（2026-12-12）：未知态初值。
    //   构造时 m_modbusSource 还没被 setModbusSource 设置（默认 false），
    //   所以不能直接读它 —— 用与 AppCore 同一口径的环境变量判断：
    //   DDCJ_MODBUS 为空或 "none" = 演示模式。
    //   ★ 只对真机置 false：mock 下没有 0x0037 可读，置 false 会让演示台全灰。
    //   真机在 applyConfigBlock 读到 0x0037 之前 controlReady 必须为假 ——
    //   这正是"上电 2~4 秒内不该能点控制"的那条边界。
    {
        const QString mode = qEnvironmentVariable("DDCJ_MODBUS").trimmed().toLower();
        const bool mock = mode.isEmpty() || mode == QLatin1String("none");
        m_control["enabledKnown"] = mock;
    }
    m_control["listingKnown"]   = false;  // 0x0104 未读到时不显示确定挂牌态
    m_control["backlightMin"]   = 5;      // 0x0038 默认 5 min
    m_control["adminCode"]      = 1234;   // 0x0039 默认 1234（点表口径）
    m_control["softVer"]        = "V1.1"; // 0x003A
    m_control["moduleAddr"]     = 1;      // 0x0000
    m_control["baud"]           = 9600;   // 0x0001 对外 RS485
    // 无线测温 12 点（0x010B~0x0116）+ 在线位（0x0125）+ 告警位（0x0102 .0~.11）
    for (int i = 0; i < 12; ++i) {
        QVariantMap p;
        p["id"]    = i + 1;
        p["tag"]   = kPointTags[i];
        p["name"]  = kPointNames[i];
        p["phase"] = kPhases[i];
        p["t"]     = 35.0 + i * 1.6;
        p["level"] = 0;
        p["online"] = true;
        m_tempPoints.append(p);
    }
    // ★ G-046（2026-12-09）：部位名从本地配置回填（文件缺失/损坏一律容错为空，不影响启动）。
    loadTempNames();
}

// ============================================================
// 下发闭环：发帧 → 回执 → 回读确认（2026-10-27）
// ------------------------------------------------------------
// 为什么不能"改本地变量当成功"：
//   0x0103 / 0x0104 / 0x0105 每 500ms 被主板真值覆盖。若控制槽先乐观置位，
//   界面会在下一帧自己弹回去 —— 动作是假的、状态还对不上。
// 本实现的次序：
//   ① 控制槽 → doWrite() 发 0x05/0x06，进 m_txn.m_awaitAck（等回执）
//   ② ModbusManager::writeResult → onWriteResult()
//        失败：直接报"下发失败"，UI 一动不动
//        成功且无回读位：报"已下发"
//        成功且需回读：进 m_txn.m_pending，UI 继续不动
//   ③ 200ms 定时扫 m_txn.m_pending：回读值 == 期望 → 报"已生效"（UI 此时已被回读刷新）
//                              超过 1.5s 还没变 → 报"已应答但状态未变化"
// ============================================================
void SwitchBoardModel::attachModbus(ModbusManager* mgr) { m_mgr = mgr; }
void SwitchBoardModel::attachAudit(AuditLog* audit) { m_audit = audit; }

// ★ G-106（2026-12-10）：已知屏/主板时钟偏差时，把偏差写进审计 reason。
//   审计的价值在"谁在什么时候动了什么"，时间本身可能偏 N 秒必须跟着记录走 ——
//   事后从库外补不回来，也没法区分"记录时间差"和"记录缺失"。
static QString withClockSkewNote(const QString& reason, qint64 skewSec)
{
    if (qAbs(skewSec) <= SwitchBoardModel::kClockSkewWarnSec) return reason;
    const QString note = QStringLiteral("时钟偏差 %1 秒").arg(skewSec);
    return reason.isEmpty() ? note : reason + QStringLiteral("；") + note;
}

QString SwitchBoardModel::targetText(quint16 addr, bool isCoil) {
    if (isCoil) return QString("0x05 coil=%1").arg(addr);
    return QString("0x06 reg=0x%1").arg(addr, 4, 16, QChar('0'));
}

void SwitchBoardModel::auditOp(const QString& category, const QString& action,
                               quint16 addr, bool isCoil, quint16 val,
                               AuditLog::Result result, const QString& reason,
                               const QString& src, const QString& auth, bool secret) {
    if (!m_audit) return;
    AuditLog::Rec r;
    r.category = category;
    r.action   = action;
    r.target   = targetText(addr, isCoil);
    r.val      = secret ? QStringLiteral("***") : QString::number(val);
    r.result   = result;
    r.reason   = withClockSkewNote(reason, m_clockSkewSec);
    r.auth     = auth;
    QString method, user, role;
    splitAuthSnapshot(auth, &method, &user, &role);
    r.auth = method;
    r.user = user;
    if (!role.isEmpty()) r.reason += QStringLiteral("；身份快照：%1（%2）").arg(user, role);
    r.src      = src;
    m_audit->write(r);
}

void SwitchBoardModel::auditRaw(const QString& category, const QString& action,
                                const QString& target, const QString& val,
                                AuditLog::Result result, const QString& reason,
                                const QString& src, const QString& auth) {
    if (!m_audit) return;
    AuditLog::Rec r;
    r.category = category;
    r.action   = action;
    r.target   = target;
    r.val      = val;
    r.result   = result;
    r.reason   = withClockSkewNote(reason, m_clockSkewSec);
    r.auth     = auth;
    QString method, user, role;
    splitAuthSnapshot(auth, &method, &user, &role);
    r.auth = method;
    r.user = user;
    if (!role.isEmpty()) r.reason += QStringLiteral("；身份快照：%1（%2）").arg(user, role);
    r.src      = src;
    m_audit->write(r);
}

// ★ R2-A-24（2026-12-12）：后端最后一道可写点白名单。
//   原 0x0000~0x0039 区间会把未定义 0x001A/0x001B、无写入口的 0x0000/0x0001
//   一并放行；现在寄存器逐点列举（point_table.h），线圈也逐点列举。
//   doWrite/applyParamBatch 即使被错误拼装，也不能写 0x003A/0x003B、信息或记录区。
static bool isWritableTarget(quint16 addr, bool isCoil)
{
    if (isCoil) {
        switch (addr) {
        case PT::COIL_HEAT1:     case PT::COIL_HEAT2:   case PT::COIL_FAN:
        case PT::COIL_DEHUM:     case PT::COIL_LIGHT:   case PT::COIL_RESET:
        case PT::COIL_CLR_EVENT: case PT::COIL_CLR_OP:
        case PT::COIL_SELFCHECK: case PT::COIL_NOCLOSE: case PT::COIL_LISTING:
            return true;
        default:
            return false;
        }
    }
    return PT::isWritableRegister(addr);
}

// ★ G-123（2026-12-09）：高风险写槽的一次性认证令牌校验。
//   令牌 = AppCore::executeAuth 在认证通过后写入的 m_auth（face/password），动作
//   执行完立即清空（见 executeAuth 末尾）。QML 直接调用这些槽（绕过 requestAuth）
//   时令牌为空 → 拒绝并落 Blocked 审计。目的：把门禁从 UI 纪律下沉一层，
//   未来 QML 改动/注入面不能直接触发闭锁类下发。
//   不覆盖 deviceReset：自检页/参数页两个按钮都直接调它，且复归不改变闭锁/带电
//   语义 —— 把正常按钮点成"请先认证"属于误伤（任务要求 QML 正常路径不被影响）。
bool SwitchBoardModel::requireAuthForHighRisk(const QString& action) {
    if (!m_auth.isEmpty()) return true;
    qWarning() << "[安全] 未经认证的高风险写调用:" << action;
    auditRaw(QStringLiteral("控制"), action, QStringLiteral("0"), QStringLiteral("0"),
             AuditLog::Blocked, QStringLiteral("未经认证的本地写调用"),
             QStringLiteral("qml"), m_auth);
    feedback(QStringLiteral("请先完成人脸/密码认证"), false);
    return false;
}

// ------------------------------------------------------------
// 批量下发聚合
//
// 对时 = 6 帧、参数保存 = 十几帧。原先逐帧落审计，按一次按钮在记录里变 6~20 条，
// 运维追溯时会以为按了这么多次。改为：帧级结果先攒在 m_txn.m_batches，
// 全部到终态后汇总一条（结果取最坏帧，失败明细进 reason）。
// ------------------------------------------------------------
QString SwitchBoardModel::beginBatch(const QString& cat, const QString& label,
                                     const QString& target, const QString& val,
                                     int total, const QString& src, bool exclusive) {
    // ★ 独占批次不许抢锁（2026-11-24 修）。
    //   doWrite 那道事务判断只管「发帧」，而这里会直接把 m_txn.m_lock 覆盖成新 id。
    //   后果：先点的「对时」持锁 A，紧接着点「保存参数」开批 B 抢占 →
    //   A 剩下的帧因为 m_txn.m_curBatch("A") != m_txn.m_lock("B") 全被判「另一个操作正在下发」，
    //   两个操作互相打架，A 缺帧、B 乱序，最后两条审计都看不出真相。
    //   现场很容易触发（对时之后顺手点保存），所以必须在开批这一步就挡掉。
    if (exclusive && txnLocked()) {
        const BatchAgg cur = m_txn.m_batches.value(m_txn.m_lock);
        feedback(QStringLiteral("%1：%2 正在下发（共 %3 项），完成后再操作")
                 .arg(label, cur.label).arg(cur.total), false);
        OpTrace::stage(QStringLiteral("拦下"),
                       QString("%1：%2 正在下发（事务锁，共 %3 项）")
                           .arg(label, cur.label).arg(cur.total), false);
        return QString();
    }
    const QString id = QStringLiteral("b%1").arg(frame_watch::monotonicMs());
    BatchAgg b;
    b.cat = cat; b.label = label; b.target = target; b.val = val;
    b.total = total; b.src = src; b.auth = m_auth;
    m_txn.m_batches.insert(id, b);
    m_txn.m_curBatch = id;
    if (exclusive) {
        m_txn.m_lock     = id;
        m_txn.m_lockAt   = frame_watch::monotonicMs();
        m_txn.m_warned   = false;      // 每次新持锁重新计数，否则全进程只提示一次
    }
    OpTrace::stage(QStringLiteral("组批"),
                   QString("%1 · %2 帧%3")
                       .arg(label).arg(total)
                       .arg(exclusive ? QStringLiteral("（独占事务）") : QString()));
    return id;
}

// 事务锁是否生效。超时视为已释放 —— 宁可放行也不能永久锁死：
// 一旦有一帧没走到终态（漏了 auditSettle、或从站回了个谁也认不出的东西），
// settled 永远到不了 total，flushBatch 不触发，锁就再也不会放开。
// 现场表现会是"所有按钮按下去只弹一句请稍候"，比写冲突本身严重得多。
// 事务锁窗口。默认 30 秒，DDCJ_TXN_LOCK_MS 可覆盖（自检用：把窗口压到几百毫秒
// 才能在不真等半分钟的前提下走到「超时放行」那条分支）。
// 缓存成 static：这个值每次点击都会被读，环境变量不会中途变。
int SwitchBoardModel::txnLockMs() {
    static const int v = [] {
        bool ok = false;
        const int ms = qEnvironmentVariableIntValue("DDCJ_TXN_LOCK_MS", &ok);
        return (ok && ms > 0) ? ms : 30000;
    }();
    return v;
}

bool SwitchBoardModel::txnLocked() {
    if (m_txn.m_lock.isEmpty()) return false;
    const qint64 age = frame_watch::monotonicMs() - m_txn.m_lockAt;
    // ★ G-101（2026-12-09）：超时判据抽到 write_state::txnExpired（严格 age > limit）。
    if (write_state::txnExpired(age, txnLockMs())) {
        // 超时 = 那个批次很可能有帧漏了终态。这里直接把锁**作废**，而不是留一个
        // 「已超时」的空壳：留着的话之后每次点击都走这条分支，状态永远回不到干净，
        // 而且「谁把锁弄超时了」只剩一行日志。清掉后下一批次加锁不受影响；
        // 那个迟到批次的 flushBatch 也不会误清新锁（id 已对不上）。
        //
        // 2026-12-09（G-003）根因：只作废锁还不够。死批次留在 m_txn.m_batches 且 m_txn.m_curBatch
        // 仍指向它时，超时之后、下一个 beginBatch 覆盖之前的所有单帧写
        // （挂牌/复归/语音/设置类）都会经 doWrite 的 p.batch = m_txn.m_curBatch 归进死批次；
        // 死批次 settled 永远追不上 total → auditSettle 里 flushBatch 永不触发 →
        // 这些操作的终态审计一条也落不了库（审计黑洞，追溯凭据静默丢失）。
        // 修复两件事（顺序不能反）：
        //   ① m_txn.m_curBatch 指向死批次时先清空，超时后的单帧写不再归入死批次；
        //   ② 取出死批次，未到终态帧数（total - settled）计入 nFail 并写明原因，
        //      随即 flushBatch 立即落审计（worst() 因 nFail>0 判 Fail）。flushBatch
        //      内部会 erase 该批次，之后迟到回执在 auditSettle 里 find 不到批次，
        //      退化为单条审计 —— 记录不丢，也不会重复结算。
        qWarning() << "[事务] 锁超过" << txnLockMs() << "ms 未释放，按超时放行（批次"
                   << m_txn.m_lock << "可能有帧没到终态）";
        const QString dead = m_txn.m_lock;
        m_txn.m_lock.clear();
        m_txn.m_lockAt = 0;
        if (m_txn.m_curBatch == dead) m_txn.m_curBatch.clear();
        auto deadIt = m_txn.m_batches.find(dead);
        if (deadIt != m_txn.m_batches.end()) {
            const int open = deadIt->total - deadIt->settled;
            if (open > 0) {
                deadIt->nFail += open;
                deadIt->problems << QStringLiteral("事务锁超时：%1 帧未收到终态").arg(open);
            }
            flushBatch(dead);
        }
        // 留痕给这次下发：结果多半是 ok，但「有人可能在同时写」必须进审计，
        // 否则事后看到一条干净的 ok，根本不知道另一个操作被打断了。
        m_txn.m_note = QString("事务锁超时强制放行：批次 %1 超过 %2 ms 未到终态，"
                            "同时进行的操作可能被打断").arg(dead).arg(txnLockMs());
        // 提示条只给一次（异常路径反复弹会把正常回执挤掉），日志每次都给 ——
        // 日志是事后唯一能解释「这次写为什么没被拦」的证据。
        if (!m_txn.m_warned) {
            m_txn.m_warned = true;
            feedback(QString("上一个操作超时未完成，已强制放行（批次 %1 可能有一项没收到确认）")
                     .arg(dead), false);
        }
        return false;
    }
    return true;
}


void SwitchBoardModel::flushBatch(const QString& id) {
    auto it = m_txn.m_batches.find(id);
    if (it == m_txn.m_batches.end()) return;
    const BatchAgg b = it.value();
    m_txn.m_batches.erase(it);
    // 批次到终态 → 放开事务锁。放在最前面：后面 auditRaw 若抛异常也不该把锁带走。
    if (id == m_txn.m_lock) {
        m_txn.m_lock.clear();
        m_txn.m_lockAt = 0;
        m_txn.m_curBatch.clear();      // 批次已结束，后续写不能再被算进这个批次
    }

    QString reason = b.problems.join(QStringLiteral("；"));
    if (b.problems.size() > 3) reason = b.problems.mid(0, 3).join(QStringLiteral("；"))
                                     + QStringLiteral("；…");
    // 成功后也要把"几次成/几次没成"写清楚，否则事后看不出批量里有没有漏的
    if (b.total >= 1) {
        const QString stat = QString("共%1帧：生效%2 已下发%3 未生效%4 拒写%5 未送达%6")
            .arg(b.total).arg(b.nOk).arg(b.nAck).arg(b.nNoChange)
            .arg(b.nReject).arg(b.nFail);
        reason = reason.isEmpty() ? stat : (stat + QStringLiteral("；") + reason);
        // 批量帧在下发时是静默的（否则 6 帧刷 6 条提示条），最终结果只能在这里给一次
        const AuditLog::Result w = b.worst();
        feedback(QString("%1：%2").arg(b.label, stat),
                 w == AuditLog::Ok || w == AuditLog::Ack);
        OpTrace::stage(QStringLiteral("汇总"),
                       QString("%1：%2").arg(b.label, stat),
                       w == AuditLog::Ok || w == AuditLog::Ack);
    }
    if (!b.note.isEmpty())
        reason = reason.isEmpty() ? b.note : reason + QStringLiteral("；") + b.note;
    auditRaw(b.cat, b.label, b.target, b.val, b.worst(), reason, b.src, b.auth);

    // ★ K06：参数批次到终态 → 通知门面。failed 的判定沿用批次最坏结果：
    //   Fail/Reject/NoChange 都意味着"用户请求值没有生效"，
    //   这时参数页必须被主板真值覆盖，否则假值会一直挂着。
    if (b.cat == QStringLiteral("参数")) {
        const AuditLog::Result w = b.worst();
        const bool failed = (w == AuditLog::Fail || w == AuditLog::Reject
                             || w == AuditLog::NoChange);
        paramBatchSettled(failed);
    }
}

void SwitchBoardModel::auditSettle(const Pending& p, AuditLog::Result r, const QString& reason) {
    // 轨迹：这一帧最终落成什么（Blocked/Ok/Ack/NoChange/Reject/Fail）。
    // 放函数入口而不是末尾 —— 批量帧在这里只是累加，真正写库在 flushBatch，
    // 但"该帧已有终态"这件事此刻就成立。
    // 原因截断到 60 字：轨迹是时间线，不是错误报告，长原因会把它冲得读不下去。
    QString brief = reason;
    if (brief.size() > 60) brief = brief.left(57) + QStringLiteral("...");
    OpTrace::stage(QStringLiteral("结论"),
                   QString("%1 → %2%3")
                       .arg(p.label, AuditLog::resultText(r),
                            brief.isEmpty() ? QString()
                                            : QStringLiteral("（") + brief + QStringLiteral("）")),
                   r == AuditLog::Ok || r == AuditLog::Ack);

    // 「过程异常」和「结果原因」分开记：前者说明操作本身可能有副作用（锁被放行），
    // 后者说明这次为什么没成。合并成一段会让人以为操作失败了。
    QString why = reason;
    if (!p.note.isEmpty())
        why = why.isEmpty() ? p.note : (why + QStringLiteral("；") + p.note);
    if (p.batch.isEmpty()) {
        auditOp(p.cat, p.label, p.addr, p.isCoil, p.expect, r, why,
                QStringLiteral("modbus"), p.auth, p.secret);
        return;
    }
    auto it = m_txn.m_batches.find(p.batch);
    if (it == m_txn.m_batches.end()) {
        // 批次已被 flush（理论上不会发生），退化成单条，绝不丢记录
        auditOp(p.cat, p.label, p.addr, p.isCoil, p.expect, r, why,
                QStringLiteral("modbus"), p.auth, p.secret);
        return;
    }
    it->add(r, why, p.label);
    if (it->settled >= it->total) flushBatch(p.batch);
}

bool SwitchBoardModel::modbusLive() const {
    return m_modbusSource && m_mgr && m_mgr->enabled();
}

// ★ K06：参数批次是否在途。
//   为什么要判"参数类"而不是只看有没有锁：对时/地址配对也会持锁，
//   那些与参数页显示无关；把无关批次算进来会让参数刷新被无谓地推迟。
bool SwitchBoardModel::paramBatchPending() const
{
    for (auto it = m_txn.m_batches.cbegin(); it != m_txn.m_batches.cend(); ++it) {
        if (it.value().cat == QStringLiteral("参数")) return true;
    }
    return false;
}

// ★ 第二轮审计 K07（2026-12-12）：把挂牌/禁止合闸的"到底知道多少"算给界面。
//   判据在 listing_state.h（纯逻辑），这里只负责把后端状态喂进去：
//     · listingKnown   = m_control["listingKnown"]（0x0104 读到过没有）
//     · listingState   = m_control["listingState"]（0/1/2/3/4 原值）
//     · listingUnknown = m_listingUnknown（后端已判定的"来源不明"）
//     · maskListed     = m_ctrlMask 的挂牌位
//     · pendingConfirm = 队列里是否还有挂牌/禁止合闸的帧没到终态
//   pendingConfirm 必须查在途帧：刚点完按钮、回执还没回来的那一小段，
//   界面既不能显示"未挂牌"（等于否认用户刚做的动作），也不能显示"已挂牌"
//   （主板还没确认）。
static bool hasPendingCtrl(const WriteTxnState& tx, const QString& ctrl)
{
    for (const Pending& p : tx.m_awaitAck) if (p.ctrl == ctrl) return true;
    for (const Pending& p : tx.m_pending)   if (p.ctrl == ctrl) return true;
    return false;
}

listing_state::Listed SwitchBoardModel::listedState() const
{
    return listing_state::decideListed(
        m_control.value(QStringLiteral("listingKnown")).toBool(),
        m_control.value(QStringLiteral("listingState")).toInt(),
        m_listingUnknown,
        bool(m_ctrlMask & 0x02),
        hasPendingCtrl(m_txn, QStringLiteral("listing")));
}

listing_state::NoClose SwitchBoardModel::noCloseState() const
{
    return listing_state::decideNoClose(
        m_control.value(QStringLiteral("listingKnown")).toBool(),
        bool(m_ctrlMask & 0x01),
        hasPendingCtrl(m_txn, QStringLiteral("noClose")));
}

quint16 SwitchBoardModel::readbackValue(quint16 addr) const {
    if (addr >= PT::SW1_STATE && addr < PT::SW1_STATE + PT::INFO_WORDS) {
        const int i = addr - PT::SW1_STATE;
        return (i < m_info.size()) ? m_info.at(i) : 0;
    }
    // 配置区 0x0000~0x003B
    return (addr < m_cfg.size()) ? m_cfg.at(int(addr)) : 0;
}

// 信息区是否真的读到了这个地址。readbackValue 在"没读到"时返回 0 ——
// 那是"没有值"，不是"值是 0"。★ G-042 的离开式判定必须先过这一关。
bool SwitchBoardModel::infoCovers(quint16 addr) const {
    return addr >= PT::SW1_STATE
        && addr < PT::SW1_STATE + PT::INFO_WORDS
        && int(addr - PT::SW1_STATE) < m_info.size();
}

// ★ 第二轮审计 K32（2026-12-12）：回读值是否已知。信息区与配置区统一走这里。
//   为什么必须三条路径都过它：readbackValue() 未命中时一律返回 0，
//   于是"期望值为 0"的写（0x0018 全手动、某阈值置 0、任何 expect==0 的帧）
//   在配置区从没读到过的情况下会立刻回读命中 —— 屏上打"已生效"、审计写 Ok，
//   而主板可能根本没收到这一帧。原来只有信息区有 infoCovers() 这一道关，
//   配置区只在 3.5s 超时分支才查一次 m_cfg.size()：那已经太晚，
//   因为回读命中在前面就把 Pending 摘掉并结算了。
bool SwitchBoardModel::readbackKnown(quint16 addr) const {
    // 判据本体在 write_state（纯逻辑、可单测）；这里只把两块缓冲的长度递进去。
    return write_state::readbackKnown(addr, PT::SW1_STATE, PT::INFO_WORDS,
                                      m_info.size(), m_cfg.size());
}

bool SwitchBoardModel::readbackMatches(const Pending& p) const {
    // ★ 第二轮审计 K32：先问"这个地址到底读到过没有"，再比"值对没对"。
    //   未读到一律不命中（不算生效），由调用方按"已应答、未确认"结算，
    //   而不是靠 0==0 蒙一个成功。
    if (!readbackKnown(p.rbAddr)) return false;
    const quint16 v = readbackValue(p.rbAddr);
    // ★ G-042（2026-12-09）："离开某值即生效"口径（摘牌 → 0x0104 离开 3）。
    //   必须先确认信息区确实覆盖该地址：未读到时 readbackValue 返回 0，
    //   而 0 != 3 会立刻判"已生效"—— 那是比误报更坏的假成功。
    if (p.rbNotEqual)
        return infoCovers(p.rbAddr) && v != p.rbLeaveFrom;
    // ★ G-043（2026-12-09）：秒寄存器帧带容差。主板若把 0x0012 实现为"影子时钟"
    //   （读回 DS1302 当前值而非刚写入的设定值），3.5s 回读窗口内秒字必然前进
    //   数秒 → 严格整字比较误报"未生效"。低字节按 ±rbSlack 判（含 60 回绕），
    //   高字节仍必须一致：其它字节的校验没有被放宽。
    //   该行为假设屏侧无法单方验证，联调按 RK-04 核对"写→读"闭环。
    if (p.rbSlack > 0 && p.rbBit < 0) {
        if ((v & 0xFF00) != (p.rbExpect & 0xFF00)) return false;
        const int diff  = qAbs(int(v & 0x00FF) - int(p.rbExpect & 0x00FF));
        const int circ  = qMin(diff, 60 - diff);
        return circ <= p.rbSlack;
    }
    // ★ G-101（2026-12-09）：判定抽到 write_state（可单测）。bit 口径按位掩码、
    //   整字口径取全 16 位，与原实现 ((v>>bit)&1)==expect / v==expect 等价。
    const quint16 mask   = (p.rbBit >= 0) ? quint16(1u << p.rbBit) : quint16(0xFFFF);
    const quint16 expect = (p.rbBit >= 0) ? quint16(p.rbExpect ? mask : 0) : p.rbExpect;
    return write_state::readbackMatches(v, expect, mask);
}

bool SwitchBoardModel::doWrite(quint16 addr, quint16 val, bool isCoil, const QString& label,
                               bool hasRb, quint16 rbAddr, int rbBit, quint16 rbExpect,
                               bool quiet, const QString& ctrl, const QString& key,
                               const QString& cat, bool rbNotEqual, quint16 rbLeaveFrom,
                               int rbSlack, bool rbIdempotent) {
    if (!modbusLive()) return false;

    // ★ 第二轮审计 K05（2026-12-12）：控制状态不成立时，后端也要 fail-closed。
    //   原来只靠 QML 的 enabled 门控 —— 而 QML 可以绕过（调试、截图模式、
    //   将来新增页面漏写），且 doWrite 是离主板最近的一层，这才是纵深防御的位置。
    //   四个条件（comm && dataFresh && enabledKnown && enabled）与 QML 读的
    //   controlReady 是同一个判据（write_state::controlReady），不是两套语义。
    //   例外：参数类（cat=="参数"）同样受控 —— 参数写也会改柜内行为；
    //   但"清记录/复归"这类不依赖 0x0037 的动作不能因为 0x0037 未读就永久禁止，
    //   它们靠 modbusDataFresh() 拦（comm/dataFresh 已在 controlReady 里）。
    if (!controlReady()) {
        const QString why = !m_deviceStatus.value(QStringLiteral("comm")).toBool()
                                ? QStringLiteral("链路断开")
                            : !modbusDataFresh()
                                ? QStringLiteral("数据已超龄（链路可能中断）")
                            : !m_control.value(QStringLiteral("enabledKnown")).toBool()
                                ? QStringLiteral("控制状态（0x0037）尚未读到，状态未知")
                                : QStringLiteral("主站已置控制禁止（0x0037 .0=0）");
        qWarning() << "[控制] 拒绝下发：" << label << "——" << why;
        // ★ 审计修复 A2：这里和事务锁/防连点分支同口径 —— 构造 Pending 并走
        //   auditSettle(Blocked)。原来只写一条 auditRaw、不计批次，批量帧在
        //   controlReady 不成立时永远凑不满 total → 批次不结算、事务锁挂到 30s 超时。
        Pending bp;
        bp.cat = cat; bp.label = label; bp.addr = addr; bp.isCoil = isCoil;
        bp.expect = val; bp.auth = m_auth; bp.batch = m_txn.m_curBatch;
        bp.quiet = quiet;
        bp.secret = label.startsWith(QStringLiteral("操作密码"));
        auditSettle(bp, AuditLog::Blocked,
                    QStringLiteral("控制不可用，未发送任何帧：") + why);
        OpTrace::stage(QStringLiteral("拦下"),
                       QString("%1：控制不可用（%2），未发送").arg(label, why), false);
        if (!quiet)
            feedback(QString("%1：控制不可用（%2），未下发").arg(label, why), false);
        return false;
    }

    // ★ G-028（2026-12-09）：白名单兜底 —— 白名单外的地址一帧不发。
    //   applyParamBatch 是 Q_INVOKABLE，QML 的任何拼装错误都能走到这里；
    //   在离主板最近的这一层拦才叫纵深防御。0x003B 单独点名：误写一次即触发
    //   主板 FRAM 参数初始化，现场参数全丢（点表已标"禁止写入"，但注释不是保证）。
    if (!isWritableTarget(addr, isCoil)) {
        qWarning() << "[控制] 拒绝下发：地址不在可写白名单 addr=0x"
                   << QString::number(addr, 16) << "isCoil=" << isCoil
                   << "label=" << label;
        // ★ 审计修复 A2：同 controlReady 分支 —— 批量帧被白名单拦下也要计入批次，
        //   否则批次凑不满 total、事务锁只能等 30s 超时释放。
        Pending bp;
        bp.cat = cat; bp.label = label; bp.addr = addr; bp.isCoil = isCoil;
        bp.expect = val; bp.auth = m_auth; bp.batch = m_txn.m_curBatch;
        bp.quiet = quiet;
        bp.secret = label.startsWith(QStringLiteral("操作密码"));
        auditSettle(bp, AuditLog::Blocked,
                    QStringLiteral("地址不在点表可写白名单（0x003B 禁写）"));
        if (!quiet)
            feedback(QString("下发被拒：地址 0x%1 不在可写白名单（点表禁止写入）")
                         .arg(addr, 4, 16, QChar('0')), false);
        return false;
    }

    // ---- 多帧事务隔离：另一个独占批次正在下发时，不接受新的写 ----
    // 放在防连点之前：连点是"同一目标重复点"，事务是"另一个操作插进来"，
    // 后者更严重 —— 它会把对时 6 帧 / 参数十几帧这种成组操作从中间劈开，
    // 主板可能停在上半帧新、下半帧旧的状态（对时最典型：年份写进去了、月日还是旧的）。
    // 提示语要给出"还要等多久"的感觉（哪个操作、共几项），只说"请稍候"没法判断要不要重按。
    if (txnLocked() && m_txn.m_curBatch != m_txn.m_lock) {
        const BatchAgg lb = m_txn.m_batches.value(m_txn.m_lock);
        Pending bp;
        bp.cat = cat; bp.label = label; bp.addr = addr; bp.isCoil = isCoil;
        bp.expect = val; bp.auth = m_auth; bp.batch = m_txn.m_curBatch;
        auditSettle(bp, AuditLog::Blocked,
                    QStringLiteral("事务锁：%1 正在下发").arg(lb.label));
        OpTrace::stage(QStringLiteral("拦下"),
                       QString("%1：%2 正在下发（事务锁，共 %3 项）")
                           .arg(label, lb.label).arg(lb.total), false);
        feedback(QStringLiteral("%1：%2 正在下发（共 %3 项），完成后再操作")
                 .arg(label, lb.label).arg(lb.total), false);
        return false;
    }

    // ---- 防连点 / 防并发：同一目标还有在途请求时拒绝 ----
    // 不拦的后果：连点三次「挂牌」= 线圈 14 被连发三次，现场看到三次动作记录，
    // 且若第一次失败、后两次成功，追溯时分不清到底哪个生效了。
    const QString k = key.isEmpty() ? targetText(addr, isCoil) : key;
    auto inFlight = [&](const QList<Pending>& l) {
        for (const Pending& q : l) {
            const QString qk = q.key.isEmpty() ? targetText(q.addr, q.isCoil) : q.key;
            if (qk == k) return true;
        }
        return false;
    };
    if (inFlight(m_txn.m_awaitAck) || inFlight(m_txn.m_pending)) {
        feedback(QString("%1 正在下发中，请稍候").arg(label), false);
        // 被拦的帧也要计入批次，否则批次永远凑不满 total → 整批记录丢失
        Pending bp;
        bp.cat = cat; bp.label = label; bp.addr = addr; bp.isCoil = isCoil;
        bp.expect = val; bp.auth = m_auth; bp.batch = m_txn.m_curBatch;
        auditSettle(bp, AuditLog::Blocked, QStringLiteral("防连点：同一目标已有在途请求"));
        OpTrace::stage(QStringLiteral("拦下"),
                       QString("%1：同一目标已有在途请求（防连点）").arg(label), false);
        return false;
    }

    Pending p;
    p.label = label; p.addr = addr; p.expect = val; p.isCoil = isCoil;
    p.sentAt = frame_watch::monotonicMs();
    p.hasRb = hasRb; p.rbAddr = rbAddr; p.rbBit = rbBit; p.rbExpect = rbExpect;
    p.rbNotEqual = rbNotEqual; p.rbLeaveFrom = rbLeaveFrom; p.rbSlack = rbSlack;
    p.rbIdempotent = rbIdempotent;
    // ★ G-006（2026-12-09）：下发前取回读基线，供 1.5s 超时回读复核用。
    //   只有"现在读得到"才算基线有效（配置区可能还没读全，readbackValue 会返回 0，
    //   那是"没有值"不是"值是 0"，必须用 Valid 区分，否则会把正常下发误判成"没变"）。
    if (hasRb) {
        // ★ 第二轮审计 K32（2026-12-12）：与 readbackMatches 共用同一道判据，
        //   不再在三个地方各写一遍"信息区还是配置区、读到没有"。
        if (readbackKnown(rbAddr)) {
            p.rbBaseline = readbackValue(rbAddr);
            p.rbBaselineValid = true;
        }
    }
    p.quiet = quiet;
    p.ctrl = ctrl;
    p.key  = k;
    p.cat  = cat;
    p.auth = m_auth;
    p.batch = m_txn.m_curBatch;
    // 过程异常（如事务锁超时放行）必须跟着这一帧进审计，否则结果看着是 ok，
    // 事后没人知道当时有另一个操作被打断。取走即清，免得污染后续帧。
    p.note = m_txn.takeNote();
    // 密码类不下发值：审计库要整表导给运维，明文密码等于泄露
    p.secret = label.startsWith(QStringLiteral("操作密码"));
    // ★ K03：先取主站分配的请求 ID，再登记 Pending —— 顺序不能反：
    //   若先登记再下发，中间这一瞬 Pending 已在表里而 id 还是 0，
    //   万一此刻超时扫描跑到，就会拿 id=0 去取消（取消不掉，等于漏了）。
    //   现在 id 在登记前就固定，超时路径拿到的一定是有效 id。
    p.reqId = isCoil ? m_mgr->writeCoil(addr, val != 0)
                     : m_mgr->writeRegister(addr, val);
    m_txn.m_awaitAck.append(p);
    // ★ 第二轮审计 K34（2026-12-12）：密码类下发的值只能进"要不要记"的判定，
    //   **不能进任何输出通道**。原来 p.secret 只让 auditOp 把 val 打成 ***，
    //   转手 OpTrace 和 qInfo 又把真实数字展开 —— 主板 0x0039 操作密码因此
    //   明文落在 run.log / journald / 界面轨迹里，运维一导日志就泄露，
    //   防爆破那套也就白做了。这里统一算一次 shownVal，下面所有出口都只能用它。
    //   仍然保留目标地址（coil 号 / reg 号）与动作名：那是排障必需的，
    //   泄露的是"值"，不是"改了什么"。
    const QString shownVal = p.secret ? QStringLiteral("***") : QString::number(val);
    // 轨迹：记"发了什么"而不是"要做什么"—— label 是给人看的，
    // 目标地址是给事后核对用的，两者都在，才追得回去。
    OpTrace::stage(QStringLiteral("下发"),
                   QString("%1 · %2 = %3")
                       .arg(label,
                            isCoil ? QString("0x05 coil=%1").arg(addr)
                                   : QString("0x06 reg=0x%1").arg(addr, 4, 16, QChar('0')))
                       .arg(shownVal));
    qInfo() << "[下发]" << (isCoil ? "0x05 线圈" : "0x06 寄存器") << addr
            << "=" << shownVal << label;
    return true;
}

void SwitchBoardModel::feedback(const QString& text, bool ok) {
    if (ok) qInfo() << "[回执]" << text;
    else    qWarning() << "[回执]" << text;
    emit controlFeedback(text, ok);
}

// 把失败原因翻成人话：异常码 = 功能码|0x80 的那半个字节，别在界面上只写"失败了"
static QString writeFailText(int code, const QString& why) {
    if (code == -2) return QStringLiteral("数据源未启用");
    if (code >= 0) {
        switch (code) {
        case 0x01: return QStringLiteral("主板拒写：非法功能码");
        case 0x02: return QStringLiteral("主板拒写：非法寄存器地址");
        case 0x03: return QStringLiteral("主板拒写：非法数据值");
        case 0x04: return QStringLiteral("主板拒写：从站设备故障");
        default:   return QString("主板拒写：异常码 0x%1")
                          .arg(code, 2, 16, QChar('0'));
        }
    }
    if (why.contains(QStringLiteral("链路")))
        return why;      // 已经是人话："链路未连接" / "链路断开，指令可能未送达"
    if (why.contains(QStringLiteral("超时")))
        // ★ G-006（2026-12-09）：超时只能证明"应答没收到"，不能证明"指令没送达"
        //   （RTU 半双工上写帧可能仍在队列、或回执迟到）。说死成"未送达"会让事后
        //   追责得出"操作没执行"的错误结论，用户也可能据此重按造成重复下发。
        return QStringLiteral("主板超时未应答（执行状态未知）");
    if (why.contains(QStringLiteral("队列")))
        return QStringLiteral("下发队列堵塞，请稍后重试");
    return why.isEmpty() ? QStringLiteral("主板未应答") : why;
}

// ★ G-165（2026-12-10）：迟到/无匹配回执的兜底标签别只甩裸地址 —— 运维分不清
//   0x000D 是"对时年"还是别的。先按设置表/线圈表翻中文，最后才写裸地址。
static QString describeTarget(quint16 addr, bool isCoil)
{
    if (isCoil) {
        switch (addr) {
        case PT::COIL_HEAT1:     return QStringLiteral("加热1（线圈1）");
        case PT::COIL_HEAT2:     return QStringLiteral("加热2（线圈2）");
        case PT::COIL_FAN:       return QStringLiteral("风机（线圈3）");
        case PT::COIL_DEHUM:     return QStringLiteral("除湿（线圈4）");
        case PT::COIL_LIGHT:     return QStringLiteral("照明（线圈5）");
        case PT::COIL_RESET:     return QStringLiteral("装置复归（线圈7）");
        case PT::COIL_CLR_EVENT: return QStringLiteral("清除事件（线圈8）");
        case PT::COIL_CLR_OP:    return QStringLiteral("清除操作（线圈9）");
        case PT::COIL_SELFCHECK: return QStringLiteral("带电自检（线圈11）");
        case PT::COIL_NOCLOSE:   return QStringLiteral("禁止合闸（线圈13）");
        case PT::COIL_LISTING:   return QStringLiteral("挂牌（线圈14）");
        default:                 return QStringLiteral("线圈 %1").arg(addr);
        }
    }
    for (const auto& r : PT::kSettingRegs)
        if (r.reg == int(addr))
            return QStringLiteral("%1（寄存器 0x%2）")
                .arg(QString::fromUtf8(r.label ? r.label : r.key),
                     QString::number(addr, 16).rightJustified(4, QLatin1Char('0')));
    return QStringLiteral("寄存器 0x%1").arg(addr, 4, 16, QLatin1Char('0'));
}

void SwitchBoardModel::onWriteResult(bool ok, quint16 addr, quint16 val, bool isCoil,
                                     int exceptionCode, const QString& why) {
    int idx = -1;
    for (int i = 0; i < m_txn.m_awaitAck.size(); ++i) {
        const Pending& q = m_txn.m_awaitAck.at(i);
        if (q.addr == addr && q.isCoil == isCoil) { idx = i; break; }
    }
    const QString label = (idx >= 0) ? m_txn.m_awaitAck.at(idx).label
                                     : describeTarget(addr, isCoil);
    if (!ok) {
        const QString whyText = writeFailText(exceptionCode, why);
        if (idx >= 0) {
            const Pending p = m_txn.m_awaitAck.takeAt(idx);
            // 审计：拒写（主板回异常码）与未送达（超时/断链）必须分开记，
            // 这两类在事后追溯时责任方完全不同。
            auditSettle(p, exceptionCode >= 0 ? AuditLog::Reject : AuditLog::Fail, whyText);
            OpTrace::stage(QStringLiteral("回执"),
                           QString("%1 失败：%2").arg(p.label, whyText), false);
        } else {
            // ★ G-006（2026-12-09）：迟到/无对应 Pending 的失败回执不能静默吞掉。
            //   上层很可能已按超时摘除并落 Fail，这条回执是"事后才到的真相"，
            //   没有日志就永远不知道屏与柜到底谁对。
            qWarning() << "[回执] 迟到/无对应 Pending 的失败回执 addr=0x"
                       << QString::number(addr, 16).rightJustified(4, '0')
                       << "isCoil=" << isCoil << "val=" << val
                       << "code=" << exceptionCode << "why=" << why;
        }
        feedback(QString("%1 下发失败：%2").arg(label, whyText), false);
        return;
    }
    if (idx < 0) {
        // ★ G-006（2026-12-09）：成功回执迟到 = "屏记失败、主板已执行"的状态分裂现场。
        //   多半是 1.5s 判超时摘除之后回执才到；审计已按超时落 Fail 无法追改，
        //   这里必须留痕并明确指向柜内实际状态，否则事故调查会得出反的结论。
        qWarning() << "[回执] 迟到/无对应 Pending 的成功回执 addr=0x"
                   << QString::number(addr, 16).rightJustified(4, '0')
                   << "isCoil=" << isCoil << "val=" << val
                   << "主板可能已执行，审计此前已按超时落 Fail，请以柜内实际状态为准";
        return;                              // 不是经 doWrite 发出的，不回执给 UI
    }
    const Pending p = m_txn.m_awaitAck.takeAt(idx);
    // ★ 第二轮审计 K02（2026-12-12）：回显与请求不一致不得按成功处理。
    //   原实现只在 ModbusClient 里 qWarning 一句，模型层完全不用回显值判终态：
    //   - 无回读位的线圈 13/11 / 复归 / 清操作 / 语音 → 直接记 Ack 甚至按 p.expect
    //     更新 m_ctrlMask，主板明确回显"未投入"了，屏上仍显示"已投入"；
    //   - 0x06 参数 → 直接"已下发，等待主板状态确认"，可主板已经夹紧成别的值，
    //     回读窗口内看到的是夹紧值，而屏上"请求 500"一直挂着。
    //   现在：回显不一致 = 独立终态（Reject，语义是"主板接受了但不是你要的"），
    //   不更新掩码、不报"已下发"，审计写明请求值与回显值两个数字。
    //   线圈按语义归一（非零=ON），避免主板回 0x0001 这类非标准编码被误判成失败。
    const bool echoMismatch = p.isCoil
        ? !write_state::coilEchoMatches(p.expect != 0, val)
        : !write_state::registerEchoMatches(p.expect, val);
    if (echoMismatch) {
        const QString wantWire = QString("0x%1").arg(
            write_state::expectedEcho(p.isCoil, p.expect), 4, 16, QChar('0'));
        const QString gotWire  = QString("0x%1").arg(val, 4, 16, QChar('0'));
        const QString what = p.isCoil
            ? (p.expect != 0 ? QStringLiteral("投入") : QStringLiteral("解除"))
            : QStringLiteral("写入");
        // 掩码**不动**：主板没确认这个值生效时，屏侧认知位必须停在原状。
        feedback(QString("%1 主板回显与请求不一致（请求 %2，回显 %3）——未生效，请核对柜内状态")
                 .arg(p.label, wantWire, gotWire), false);
        // 审计：用 Reject 而不是 Fail —— 帧走到了、主板回了，只是没按请求存。
        // Fail 会被理解成"没送达/断链"，排查方向完全不同。
        auditSettle(p, AuditLog::Reject,
                    QString("回显与请求不一致：请求 %1（%2），回显 %3 —— 主板接受了不同值，屏侧不按生效处理")
                        .arg(wantWire, what, gotWire));
        OpTrace::stage(QStringLiteral("回执"),
                       QString("%1 回显不一致：请求 %2 → 回显 %3，不按生效处理")
                           .arg(p.label, wantWire, gotWire), false);
        return;
    }
    if (p.hasRb) {
        Pending q = p;
        q.sentAt = frame_watch::monotonicMs();
        m_txn.m_pending.append(q);
        OpTrace::stage(QStringLiteral("回执"),
                       QString("%1 已应答，等回读确认").arg(p.label));
        if (!p.quiet)
            feedback(QString("%1 已下发，等待主板状态确认").arg(p.label), true);
    } else {
        // 无回读位（复位/清记录/语音等）：主板应答即终态，只能记"已下发"。
        // ★ 这里刻意不写"已生效"——点表没有对应状态位，说"已生效"就是编。
        auditSettle(p, AuditLog::Ack, QString());
        // ★ 2026-12-09 H2：禁止合闸(线圈13) 主板无回读位，回执即终态。
        //   原实现只审计、不更新 m_ctrlMask，而 applyListingState() 的 noClose
        //   完全靠这个掩码位生成 → 下发成功后按钮仍弹回"未投入"，解除也清不掉。
        //   这里按本次下发的期望值(expect=1 投入 / 0 解除)维护屏侧认知位。
        //   （挂牌走 hasRb=true 的回读确认分支，不经过这里。）
        if (!p.ctrl.isEmpty()) {
            const quint8 bit = (p.ctrl == QStringLiteral("noClose")) ? 0x01 : 0x02;
            if (p.expect != 0) m_ctrlMask |=  bit;
            else               m_ctrlMask &=  quint8(~bit);
            m_control["noClose"] = bool(m_ctrlMask & 0x01);
            m_control["listed"]  = bool(m_ctrlMask & 0x02);
            emitStateIfDirty();
            qInfo() << "[闭锁] 无回读位回执即终态 → 掩码 =" << m_ctrlMask
                    << "(" << p.label << ")";
        }
        OpTrace::stage(QStringLiteral("回执"),
                       QString("%1 已应答（无回读位，只能确认收到）").arg(p.label));
        if (p.isCoil && p.addr == PT::COIL_CLR_OP) {
            // 点表没有"操作记录条数"寄存器（0x0D00 区末字不在信息区），主板清没清
            // 回读不出来。屏侧列表先清，提示里把"只能确认已下发"说清楚，不装成已生效。
            emit logsCleared(1);
            if (!p.quiet)
                feedback(QStringLiteral("清除操作记录 已下发，屏侧列表已清（主板无回读位）"), true);
        } else {
            if (!p.quiet)
                feedback(QString("%1 已下发").arg(p.label), true);
        }
    }
}

void SwitchBoardModel::expirePending() {
    const qint64 now = frame_watch::monotonicMs();
    // ① 1.5s 无回执：区分"还在主站排队/在途"与"已发出未应答"
    // ★ G-006（2026-12-09）根因：原实现到点就判死并摘除 Pending ——
    //   RTU 半双工上写帧要让路给 500ms 信息区轮询，真正上线可能晚于 1.5s；
    //   主板随后成功执行，回执到达时 Pending 已摘 → 静默丢弃 → 屏上"下发失败"、
    //   审计落 Fail，柜内却已动作。安全操作上这是最致命的"记录与事实相反"。
    //   现在按三条因果判据处理（顺序即优先级）：
    //     a) 超时期间回读已变为期望值，且基线不匹配（排除"本来就等于期望"的重复下发）
    //        → 判定已生效（Ok）；
    //     b) 本帧仍在主站队列/在途（isWritePending）→ 不是"未送达"而是"还没轮到"，
    //        给一次延长（grace，只一次），起点重置；
    //     c) 其余 = 已发出未应答（或延长后仍超时）→ 只能说"未确认"，不说"未送达"。
    for (int i = m_txn.m_awaitAck.size() - 1; i >= 0; --i) {
        if (now - m_txn.m_awaitAck.at(i).sentAt <= 1500) continue;
        const Pending& cur = m_txn.m_awaitAck.at(i);
        // a. 超时回读复核：有回读位 + 数据新鲜 + 当前值==期望 + 基线证明真的变了。
        //    ★ 2026-12-15：基线判据抽到 write_state::readbackShowsChange，
        //    与 ack→回读路径共用一份（含 G-042 离开式豁免、基线无效放行）。
        const bool rbMoved = write_state::readbackShowsChange(
            cur.rbBaselineValid, cur.rbBaseline,
            cur.hasRb ? readbackValue(cur.rbAddr) : 0, cur.rbNotEqual,
            /*slackMode=*/cur.rbSlack > 0, /*idempotentMode=*/cur.rbIdempotent);
        if (cur.hasRb && modbusDataFresh() && readbackMatches(cur) && rbMoved) {
            const Pending p = m_txn.m_awaitAck.takeAt(i);
            feedback(QString("%1 已生效（超时未回执，回读已变为期望值）").arg(p.label), true);
            auditSettle(p, AuditLog::Ok,
                        QStringLiteral("超时未回执，但回读已变为期望值（判定已生效）"));
            OpTrace::stage(QStringLiteral("回读"),
                           QString("%1 超时未回执，回读已变为期望值（判定已生效）").arg(p.label));
            continue;
        }
        // b. 仍在主站队列/在途 → 给一次延长（不判失败）
        // ★ G-101（2026-12-09）：判据抽到 write_state::graceEligible（只给一次且仍在途）。
        const bool stillQueued = m_mgr
            && m_mgr->isWritePending(m_txn.m_awaitAck.at(i).addr, m_txn.m_awaitAck.at(i).isCoil);
        if (write_state::graceEligible(m_txn.m_awaitAck.at(i).grace, stillQueued)) {
            m_txn.m_awaitAck[i].grace  = true;
            m_txn.m_awaitAck[i].sentAt = now;      // 起点重置，从"轮到发送"重新计 1.5s
            qInfo() << "[回执]" << m_txn.m_awaitAck.at(i).label
                    << "仍在主站队列/在途，超时延长一次";
            OpTrace::stage(QStringLiteral("回执"),
                           QString("%1 仍在主站队列/在途，超时延长一次").arg(m_txn.m_awaitAck.at(i).label));
            continue;
        }
        // c. 已发出未应答 / 延长后仍超时 → 未确认（执行状态未知）
        const Pending p = m_txn.m_awaitAck.takeAt(i);
        // ★ 第二轮审计 K03 / R2-F-03（2026-12-12）：**同时取消主站队列里那一帧**。
        //   原来只摘屏侧 Pending，队列里还没发出的请求稍后仍会被 pump() 发出并执行：
        //   屏上已经落了 Fail，柜内却动了 —— 用户按"失败"重试就变成动两次。
        //   取消只针对"尚未发出"的帧；已在途的（m_cur）不取消 ——
        //   那一帧可能已被从站执行，只能保持"执行状态未知"（原文要求）。
        bool canceled = false;
        if (p.reqId != 0 && m_mgr) canceled = m_mgr->cancelQueuedWrite(p.reqId);
        if (canceled) {
            // 真的撤掉了 → 可以确定这一帧没发出去，措辞不必再"未知"，
            // 但仍按 Fail 落审计（用户视角这一笔确实没成），只是原因更准确。
            feedback(QString("%1 未发送：排队超时已从队列撤销（柜内未执行）").arg(p.label), false);
            auditSettle(p, AuditLog::Fail,
                        QStringLiteral("排队超时，已从主站队列撤销（未发出，柜内未执行）"));
            OpTrace::stage(QStringLiteral("回执"),
                           QString("%1 排队超时已撤销（未发出）").arg(p.label), false);
        } else {
            feedback(QString("%1 下发超时：未确认（执行状态未知）").arg(p.label), false);
            auditSettle(p, AuditLog::Fail,
                        QStringLiteral("超时未确认（1.5s 无回执，执行状态未知）"));
            OpTrace::stage(QStringLiteral("回执"),
                           QString("%1 超时未确认（1.5s 无回执，执行状态未知）").arg(p.label), false);
        }
    }
    // ② 已应答、等回读变化
    for (int i = m_txn.m_pending.size() - 1; i >= 0; --i) {
        // 常态是"既没回读命中、也没到 3.5s"，这一趟什么都不做 —— 用 const 引用判，
        // 只在真要摘除时才拷一份（removeAt 之后引用就失效了）。这条每 200ms 跑一次。
        const Pending& pend = m_txn.m_pending.at(i);
        // ★ 2026-12-15：ack→回读路径原来只判"值==期望"，没有基线判据。
        //   0x0104 合并态下外部机械挂牌已置 3，再点一次"挂牌"（expect=3）
        //   会立刻命中并把 m_ctrlMask bit1 写成"本屏下的" —— 认领外部挂牌，
        //   正是 Q8 歧义要防的事故级误判。与超时复核路径共用 change 判据：
        //   必须通过基线证明状态在本次下发期间真的变了（Q8 根治前屏侧只能"不认领"）。
        const bool changed = write_state::readbackShowsChange(
            pend.rbBaselineValid, pend.rbBaseline,
            pend.hasRb ? readbackValue(pend.rbAddr) : 0, pend.rbNotEqual,
            /*slackMode=*/pend.rbSlack > 0, /*idempotentMode=*/pend.rbIdempotent);
        if (changed && readbackMatches(pend)) {
            const Pending p = m_txn.m_pending.at(i);
            m_txn.m_pending.removeAt(i);
            // 回读确认成功 = 唯一能证明"闭锁类操作到底是谁做的"的时刻（点表缺口 Q8）
            if (!p.ctrl.isEmpty()) {
                const quint8 bit = (p.ctrl == QStringLiteral("noClose")) ? 0x01 : 0x02;
                if (p.expect != 0) m_ctrlMask |=  bit;
                else               m_ctrlMask &= quint8(~bit);
                qInfo() << "[闭锁] 来源掩码 =" << m_ctrlMask
                        << "(bit0 禁止合闸 / bit1 挂牌)";
            }
            if (!p.quiet)
                feedback(QString("%1 已生效（状态已回读确认）").arg(p.label), true);
            else
                qInfo() << "[回执]" << p.label << "已生效（状态已回读确认，批量静默）";
            auditSettle(p, AuditLog::Ok, QString());
            OpTrace::stage(QStringLiteral("回读"),
                           QString("%1 已生效（状态已回读确认）").arg(p.label));
            // 清除事件记录走这条：0x0105 条数回读变 0 = 主板真清了 → 屏侧列表同步清。
            if (p.isCoil && p.addr == PT::COIL_CLR_EVENT) emit logsCleared(0);
        } else if (now - m_txn.m_pending.at(i).sentAt > 3500) {
            const Pending p = m_txn.m_pending.at(i);
            // 回读超时取 3.5s：信息区 500ms 轮询、配置区 2s 轮询，
            // 取 1.5s 会让配置类下发（对时/参数）误报"未生效"。
            const quint16 rb = readbackValue(p.rbAddr);
            m_txn.m_pending.removeAt(i);
            // ★ 第二轮审计 K32（2026-12-12）：原来这里分了两段 —— 先查"配置区未读到"
            //   （cfgUnread），再查"信息区未读到"（rbNotEqual && !infoCovers）。
            //   两段都是同一个事实："这个地址从来没读到过，所以回读 0x0000 是
            //   没有值、不是值是 0"。合并成一道 readbackKnown() 判据，
            //   顺带补上原来漏掉的一种：非离开式（整字/单 bit）回读在信息区
            //   没读到时也会报"状态未变化（回读 0x0000）"，同样是假事实。
            if (!readbackKnown(p.rbAddr)) {
                const bool isCfg = !(p.rbAddr >= PT::SW1_STATE
                                     && p.rbAddr < PT::SW1_STATE + PT::INFO_WORDS);
                feedback(QString("%1 主板已应答，但%2还没读到，无法确认是否生效（不是未生效）")
                         .arg(p.label, isCfg ? QStringLiteral("配置区") : QStringLiteral("信息区")),
                         false);
                auditSettle(p, AuditLog::Ack,
                            isCfg ? QStringLiteral("配置区未读到，无法回读确认（0x06 已回显）")
                                  : QStringLiteral("信息区未读到，无法回读确认（0x06 已回显）"));
                OpTrace::stage(QStringLiteral("回读"),
                               QString("%1 %2未读到，无法确认（不是未生效）")
                                   .arg(p.label, isCfg ? QStringLiteral("配置区")
                                                       : QStringLiteral("信息区")));
                continue;
            }
            // 审计/轨迹里的"期望"：离开式口径写成"离开 0x0003"，避免读成"期望变为 3"。
            const QString want = p.rbNotEqual
                ? QString("离开 0x%1").arg(p.rbLeaveFrom, 4, 16, QChar('0'))
                : QString("期望 0x%1").arg(p.rbExpect, 4, 16, QChar('0'));
            feedback(QString("%1 主板已应答，但状态未变化（回读 0x%2，可能被闭锁条件挡住）")
                     .arg(p.label)
                     .arg(rb, 4, 16, QChar('0')), false);
            auditSettle(p, AuditLog::NoChange,
                        QString("回读 0x%1，%2（3.5s 未变）")
                            .arg(rb, 4, 16, QChar('0'))
                            .arg(want));
            OpTrace::stage(QStringLiteral("回读"),
                           QString("%1 回读 0x%2，%3（3.5s 未变）")
                               .arg(p.label)
                               .arg(rb, 4, 16, QChar('0'))
                               .arg(want), false);
        }
    }
}

void SwitchBoardModel::tick() {
    // ★ Modbus 模式下数据完全由 applyInfoBlock() 驱动，
    //   这里绝不能再随机造一遍 —— 否则真数据会被假数据覆盖。
    if (m_modbusSource) return;

    auto& rnd = *QRandomGenerator::global();

    // —— 温湿度 2 路（越限判据来自 0x0003/0x0004：默认 60.0℃ / 90.0%RH）——
    double t1 = 20.0 + rnd.bounded(420) / 10.0;
    double t2 = 20.0 + rnd.bounded(440) / 10.0;
    int h1 = 40 + rnd.bounded(50);
    int h2 = 40 + rnd.bounded(50);
    m_deviceStatus["temp1"] = t1; m_deviceStatus["temp2"] = t2;
    m_deviceStatus["hum1"]  = h1; m_deviceStatus["hum2"]  = h2;
    m_deviceStatus["almT1"] = t1 > 60; m_deviceStatus["almH1"] = h1 > 90;
    m_deviceStatus["almT2"] = t2 > 60; m_deviceStatus["almH2"] = h2 > 90;

    // —— 一次图：手车位置随机游走 ——
    int hc = m_primaryDiagram["handcart"].toInt();
    if (m_primaryDiagram["breaker"].toBool()) hc = (rnd.bounded(100) > 30) ? 0 : 1;
    else                                     hc = (rnd.bounded(100) > 70) ? 1 : 2;
    m_primaryDiagram["handcart"] = hc;

    // —— 6 路继电器（自动模式下的模拟逻辑）——
    m_deviceStatus["heat1"]   = t1 < 15;
    m_deviceStatus["heat2"]   = t2 < 15;
    m_deviceStatus["fan"]     = (t1 > 40 || t2 > 40);
    m_deviceStatus["dehumid"] = (h1 > 75 || h2 > 75);
    m_deviceStatus["alarm"]   = m_deviceStatus["almT1"].toBool() || m_deviceStatus["almH1"].toBool()
                              || m_deviceStatus["almT2"].toBool() || m_deviceStatus["almH2"].toBool();
    m_deviceStatus["lockClosed"] = (rnd.bounded(100) > 25);
    m_deviceStatus["lockAction"] = false;

    // —— 7 路开入（Mock 随机抖动，不构成真实操作边沿）——
    m_deviceStatus["inOpen"]  = (rnd.bounded(100) > 50);
    m_deviceStatus["inClose"] = !m_deviceStatus["inOpen"].toBool();
    m_deviceStatus["inTest"]  = (rnd.bounded(100) > 50);
    m_deviceStatus["inWork"]  = !m_deviceStatus["inTest"].toBool();
    m_deviceStatus["inEarth"] = (rnd.bounded(100) > 70);
    m_deviceStatus["inStore"] = (rnd.bounded(100) > 40);
    m_deviceStatus["inSpare"] = false;

    // —— 外设在线 ——
    m_deviceStatus["pWireless"] = (rnd.bounded(100) > 5);
    m_deviceStatus["pWsd1"]     = (rnd.bounded(100) > 2);
    m_deviceStatus["pWsd2"]     = (rnd.bounded(100) > 2);
    m_deviceStatus["pArc"]      = (rnd.bounded(100) > 5);
    m_deviceStatus["pPd"]       = (rnd.bounded(100) > 5);
    m_deviceStatus["pSmoke"]    = (rnd.bounded(100) > 5);
    m_deviceStatus["pTouch"]    = (rnd.bounded(100) > 1);
    m_deviceStatus["pVoice"]    = (rnd.bounded(100) > 3);

    // —— 人体感应（0x0106 .15，已实装）：周期性有人在柜前 ——
    //    Mock 节拍：每 80 个 tick（约 2 分钟）里前 7 个 tick 为"有人"，
    //    与操作录像分段时长同量级，方便演示"有人操作→起段录像"。
    ++m_humanPhase;
    const int phase = m_humanPhase % 80;
    m_deviceStatus["pHuman"] = (phase < 7);

    m_deviceStatus["boardClock"] = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    refreshTempPointsFromMock();

    emitStateIfDirty();
}

// 无线测温 12 点：温度 + 在线位（0x0125）+ 告警位（0x0102 .0~.11）
// ★ 色标等级不再用本地拍脑袋的 45/50℃，而按点表告警位与 0x0002 门限判定
void SwitchBoardModel::refreshTempPointsFromMock() {
    auto& rnd = *QRandomGenerator::global();
    const double alm = 60.0;    // 0x0002 无线测温告警值（真机读寄存器）
    for (int i = 0; i < m_tempPoints.size(); ++i) {
        QVariantMap m = m_tempPoints.at(i).toMap();
        double t = m["t"].toDouble() + (rnd.bounded(100) / 100.0 - 0.5) * 1.6;
        t = qBound(20.0, t, 110.0);
        if (i == 2) t = qMax(t, alm + 2.0);          // Mock：C1 长期超门限（演示告警色标）
        const bool online = (i == 7) ? false : true;  // Mock：B3 失联（演示离线置灰）
        m["t"] = t;
        m["online"] = online;
        m["level"] = !online ? -1 : (t >= alm ? 2 : (t >= alm * 0.9 ? 1 : 0));
        m_tempPoints[i] = m;
    }
}

void SwitchBoardModel::setComm(bool ok) {
    m_deviceStatus["comm"] = ok;
    emitStateIfDirty();
}

// ★ G-012（2026-12-09）：审计库健康状态独立进 deviceStatus（与 comm 同级）。
//   降级 = 操作记录落不了库；审计是事后追责的唯一凭据，必须在顶栏/自检持续可见。
//   注意：刻意不放进 markUnknown() —— 断链只说明通信未知，不代表审计也坏了。
void SwitchBoardModel::setAuditHealth(bool ok, const QString& why) {
    m_deviceStatus["auditOk"] = ok;
    QString note = why;
    if (note.size() > 60) note = note.left(57) + QStringLiteral("...");
    m_deviceStatus["auditNote"] = ok ? QString() : note;
    emitStateIfDirty();
}

// 真机模式启动：一帧都没读到之前，界面不许显示演示初值。
// 这个方向上的错误代价不对称 —— 显示"合闸/带电/在线"而实际是未知，人会直接
// 按屏上的状态操作；显示"未知/未接"，人至少会去柜前确认。
void SwitchBoardModel::markUnknown()
{
    m_deviceStatus["comm"] = false;
    const char* onlineKeys[] = {"pWireless","pWsd1","pWsd2","pArc","pPd","pSmoke",
                                "pTouch","pVoice","pHuman"};
    for (const char* k : onlineKeys) m_deviceStatus[k] = false;
    m_deviceStatus["boardClock"] = QString();
    // ★ G-106：断链后"上次测到的偏差"不再代表当前时钟状态，必须撤掉，
    //   否则审计会一直带着一条过时的"时钟偏差 N 秒"，追责时反而误导。
    m_deviceStatus["clockSkewSec"]  = qlonglong(0);
    m_deviceStatus["clockSkewNote"] = QString();
    m_clockSkewSec = 0;
    m_lastSkewCheckMs = 0;
    m_skewWarned = false;

    const char* inputKeys[] = {"inClose","inOpen","inTest","inWork","inEarth","inStore","inSpare"};
    for (const char* k : inputKeys) m_deviceStatus[k] = false;

    // ★ 第二轮审计 K13（2026-12-12）：断链时旧环境告警必须一起失效。
    //   原来只清继电器/开入，almT/H/Pd/Arc/Smoke 原样留着 → 断链后顶栏还在
    //   报"温度告警"，操作员会去查温度而不是查链路（方向完全相反）。
    //   这里和其他未知态一样置 false，同时用下面的 known=false 让界面知道
    //   这不是"告警已解除"，而是"不知道有没有告警"。
    const char* alarmKeys[] = {"almT1","almH1","almT2","almH2",
                               "almPd","almArc","almSmoke","almFault","alarm"};
    for (const char* k : alarmKeys) m_deviceStatus[k] = false;

    // ★ K13：显式的"未知"标志。界面必须先判 known，不能读 false 当成确定值。
    //   单独给一个键而不是让每个布尔都变三态，是为了不改动 58 个 QML 的既有
    //   绑定契约（它们全都按 bool 读），只在需要分辨的地方多判一层。
    m_deviceStatus["stateKnown"] = false;

    // ★ 第二轮审计 K12（2026-12-12）：断链时**作废开入基线**。
    //   这是"断链恢复不得把 未知→1 当作真实操作"的实现点：
    //   markUnknown() 之后 m_prevInputsValid=false，恢复后第一帧只重建基线、
    //   不触发录像。若不清，上一次的旧值会与恢复后的真值比较，
    //   断链期间柜内被操作过的情况就会漏掉，而"恢复瞬间恰好为 1"则会白录一段。
    m_prevInputsValid = false;
    m_prevInputs.clear();
    for (int i = 0; i < m_edgeStreak.size(); ++i) m_edgeStreak[i] = 0;

    // 0x0103 继电器状态：初值里"除湿运行 / 闭锁"是演示用的，真机没读到就是不知道
    const char* relayKeys[] = {"heat1","heat2","fan","dehumid","light","alarm",
                               "lockClosed","lockAction"};
    for (const char* k : relayKeys) m_deviceStatus[k] = false;

    // 一次图：三态的第二态 = 未知（灰），不能塌成"分闸"也不能塌成"合闸"
    m_primaryDiagram["breakerState"] = 2;
    m_primaryDiagram["breaker"]      = false;
    m_primaryDiagram["handcart"]     = 2;
    m_primaryDiagram["earth"]        = false;
    m_primaryDiagram["store"]        = false;
    m_primaryDiagram["live"]         = false;
    m_primaryDiagram["liveKnown"]    = false;   // 带电位读不到 ≠ "失电"

    // 0x0104 读不到 → 枚举里的 4 = 状态未知（0 是"停电"，不能沿用）
    m_control["listingState"] = 4;
    // ★ K13：闭锁两路都变成"未确认"。原来 listed/noClose 保留上一次的布尔，
    //   断链后界面仍显示"已挂牌" —— 那是把"不知道"渲染成"知道"。
    m_control["listed"]        = false;
    m_control["noClose"]       = false;
    m_control["listingKnown"]  = false;
    m_control["noCloseVerified"] = false;
    m_listingUnknown = false;      // 来源不明在"整体未知"下没有意义，别抢话
    m_unkSince = 0;
    // 0x0019 读不到 → 不知道接口2装的是什么，弧光/机械特性页都不该出现
    m_control["sensor2Type"]  = 0;
    m_control["softVer"]      = QString();
    // ★ 第二轮审计 K05（2026-12-12）：控制必须 fail-closed。
    //   原来是 `m_control["controlEnabled"] = true` 初值、markUnknown 完全不清它，
    //   于是断链后所有写按钮照样可点、可下发，现场"屏上能按、柜里没动"。
    //   现在连同 enabledKnown 一起置位：没读到 0x0037 = 不知道 = 不允许。
    m_control["controlEnabled"] = false;
    m_control["enabledKnown"]   = false;
    // ★ G-027（2026-12-09）：上电窗口必须清掉"出厂默认密码"。真机链路刚连上、
    //   配置区（0x0000~0x003A）还没首次读全的 2~4 秒里，m_control["adminCode"] 仍是
    //   构造默认 1234 —— 此时输 1234 能通过认证并真实下发（doWrite 看 modbusLive()
    //   已为真）。方向敏感：上电头几秒不该有"默认密码"这条后门。
    //   ★ 只清真机（m_modbusSource）：演示模式没有主板密码可比，清 0 会让 1234 失效；
    //   Mock 保留 1234。真机配置区读全后 applyConfigBlock 会覆盖成主板真值。
    if (m_modbusSource) m_control["adminCode"] = 0;

    for (int i = 0; i < m_tempPoints.size(); ++i) {
        QVariantMap m = m_tempPoints.at(i).toMap();
        m["online"] = false;
        m["level"]  = -1;
        m_tempPoints[i] = m;
    }

    emitStateIfDirty();
}

// ★ G-004（2026-12-09）：运行期断链回退"未知态"。
//   背景：markUnknown 原来只在启动时调一次；运行中链路断开（RS485 干扰 / 主板重启）
//   后，一次图继续显示"合闸 · 带电"、局放与环境卡继续喂断链前的死值 —— 等于把
//   "不知道"渲染成"知道"，而且方向恰恰是"看起来一切正常"（最危险的方向）。
//   判据从"收没收到过帧"改成"数据年龄"：只有最近一次 infoBlock 在窗口内才算新鲜。
void SwitchBoardModel::checkCommFreshness() {
    if (!m_modbusSource) return;                 // 演示模式没有真链路，不涉及
    const qint64 age = frame_watch::monotonicMs() - m_lastInfoAt;
    if (age <= kCommFreshMs) return;             // 数据新鲜，不动
    // 已是未知态就不再重复刷：markUnknown 会连发 4 个信号，每 2 s 重来一次会让
    // 界面周期性闪动，日志也被刷满。comm=false 且一次图三态=2 即"已回退过"。
    if (m_deviceStatus.value(QStringLiteral("comm")).toBool() == false
        && m_primaryDiagram.value(QStringLiteral("breakerState")).toInt() == 2)
        return;
    markUnknown();
}

// ★ G-004（2026-12-09）：数据年龄判据（取代"pdAA_amp 键存在"）。
//   键一旦被写入就恒存在，"存在"只能说明历史上收到过帧，不能说明现在还在收。
bool SwitchBoardModel::modbusDataFresh() const {
    if (!m_modbusSource || m_lastInfoAt <= 0) return false;
    return frame_watch::monotonicMs() - m_lastInfoAt <= kCommFreshMs;
}

// ============================================================
// 寄存器块 → UI 字段（Modbus 真数据路径）
//   字段名与 Mock 路径完全一致 → 13 个 QML 页面一行不用改。
//   地址口径：0x0100 起 51 字（到 0x0132，含主板时钟），见 开发资料/modbus/02_寄存器映射/寄存器映射表.md
// ============================================================
void SwitchBoardModel::applyInputsAndDiagram(const InfoSnapshot& s)
{
    // ---- 0x0100 开入 ----
    m_deviceStatus["inClose"] = s.inClose;
    m_deviceStatus["inOpen"]  = s.inOpen;
    m_deviceStatus["inTest"]  = s.inTest;
    m_deviceStatus["inWork"]  = s.inWork;
    m_deviceStatus["inEarth"] = s.inEarth;
    m_deviceStatus["inStore"] = s.inStore;
    m_deviceStatus["inSpare"] = s.inSpare;

    // ---- 一次图（断路器三态 / 手车位置的派生规则在 info_parse.cpp）----
    m_primaryDiagram["breakerState"] = s.breakerState;
    m_primaryDiagram["breaker"]      = (s.breakerState == 1);
    m_primaryDiagram["earth"]        = s.inEarth;
    m_primaryDiagram["store"]        = s.inStore;
    m_primaryDiagram["live"]         = s.live;
    m_primaryDiagram["liveKnown"]    = true;   // 读到 0x0100 了，带电位就是已知
    m_primaryDiagram["handcart"]     = s.handcart;
}

void SwitchBoardModel::applyAlarmsAndRelays(const InfoSnapshot& s)
{
    // ---- 0x0101 / 0x0102 告警 ----
    m_deviceStatus["almPd"]    = s.almPd;
    m_deviceStatus["almArc"]   = s.almArc;
    m_deviceStatus["almSmoke"] = s.almSmoke;
    m_deviceStatus["almH2"]    = s.almH2;
    m_deviceStatus["almT2"]    = s.almT2;
    m_deviceStatus["almH1"]    = s.almH1;
    m_deviceStatus["almT1"]    = s.almT1;
    m_deviceStatus["almFault"] = s.almFault;

    // ---- 0x0103 继电器 ----
    m_deviceStatus["heat1"]      = s.heat1;
    m_deviceStatus["heat2"]      = s.heat2;
    m_deviceStatus["fan"]        = s.fan;
    m_deviceStatus["dehumid"]    = s.dehumid;
    m_deviceStatus["light"]      = s.light;
    m_deviceStatus["alarm"]      = s.alarm;
    m_deviceStatus["lockClosed"] = s.lockClosed;
    m_deviceStatus["lockAction"] = s.lockAction;

    // 告警上升沿 → 触发「告警短录」（需求：告警前 3s + 后 5s，固定 8s）。
    // ★ 只报"哪一类"，不报具体数值：0x0101/0x0102 的位定义还有 Q1~Q11 待主板方确认。
    {
        const bool alarmNow = s.alarm;
        if (alarmNow && !m_alarmPrev) {
            QString what = QStringLiteral("告警");
            if (s.almT1 || s.almH1)          what = QStringLiteral("告警:温湿度1");
            else if (s.almT2 || s.almH2)     what = QStringLiteral("告警:温湿度2");
            else if (s.almSmoke)             what = QStringLiteral("告警:烟感");
            else if (s.almArc)               what = QStringLiteral("告警:弧光");
            else if (s.almPd)                what = QStringLiteral("告警:局放");
            else if (s.almFault)             what = QStringLiteral("告警:自检故障");
            emit alarmRaised(what);
        }
        m_alarmPrev = alarmNow;
    }
}

void SwitchBoardModel::applyListingState(const InfoSnapshot& s)
{
    const int listing = s.listingState;
    m_control["listingState"] = listing;
    // ★ 0x0104 只能确认「挂牌」，**不能**确认「禁止合闸」（2026-10-30 真主板实测）：
    //   写线圈 14（挂牌）      → 0x0104 变 3；
    //   写线圈 13（禁止合闸）  → 0x0104 纹丝不动（仍是 0）。
    //   原逻辑"listing != 3 就把整个掩码清零"会出事：禁止合闸下发成功 → 掩码置 bit0
    //   → 下一轮轮询判定"外部已解除"把掩码清掉 → 按钮弹回，现场反复点、反复下发。
    //   现改为：0x0104 只用来清「挂牌」那一位(bit1)；「禁止合闸」(bit0) 无回读，
    //   只能由用户手动解除（或重启）。
    if (listing != 3) {
        if (m_ctrlMask & 0x02)
            qInfo() << "[闭锁] 0x0104 已回非 3，清「挂牌」位（外部解除）";
        m_ctrlMask = quint8(m_ctrlMask & quint8(~0x02));
    }
    m_control["noClose"] = bool(m_ctrlMask & 0x01);
    m_control["listed"]  = bool(m_ctrlMask & 0x02);
    // 「禁止合闸」主板无回读位 ⇒ 界面只能表达为"已下发、未确认"
    m_control["noCloseVerified"] = false;

    // 来源判定加宽限：刚下发完、主板还没更新 0x0104 的那一瞬间，
    // 掩码为空而值仍是 3 → 会误报"来源不明"并闪红字。持续 1.2s 才置位。
    const bool rawUnknown = (listing == 3) && (m_ctrlMask == 0);
    if (!rawUnknown) {
        m_unkSince = 0;
        if (m_listingUnknown) {
            m_listingUnknown = false;
            qInfo() << "[闭锁] 来源已明确（掩码 =" << m_ctrlMask << "）";
        }
    } else {
        const qint64 nowMs = frame_watch::monotonicMs();
        if (m_unkSince == 0) m_unkSince = nowMs;
        if (!m_listingUnknown
            && write_state::clickCooldownOk(m_unkSince, nowMs, 1200)) {
            m_listingUnknown = true;
            qWarning() << "[闭锁] 0x0104=3 但屏侧无下发记录 → 来源不明，界面需提示现场确认";
        }
    }
}

void SwitchBoardModel::applyPeripherals(const InfoSnapshot& s)
{
    m_deviceStatus["pWireless"] = s.pWireless;
    m_deviceStatus["pWsd1"]     = s.pWsd1;
    m_deviceStatus["pWsd2"]     = s.pWsd2;
    m_deviceStatus["pArc"]      = s.pArc;
    m_deviceStatus["pPd"]       = s.pPd;
    m_deviceStatus["pSmoke"]    = s.pSmoke;
    m_deviceStatus["pTouch"]    = s.pTouch;
    m_deviceStatus["pVoice"]    = s.pVoice;
    m_deviceStatus["pHuman"]    = s.pHuman;   // 人体感应 → 亮屏/录像触发
}

void SwitchBoardModel::applyMeasurements(const InfoSnapshot& s)
{
    // ---- 0x0107~0x010A 温湿度（÷10 已在解析器里做）----
    m_deviceStatus["temp1"] = s.temp1;
    m_deviceStatus["hum1"]  = s.hum1;
    m_deviceStatus["temp2"] = s.temp2;
    m_deviceStatus["hum2"]  = s.hum2;

    // ---- 0x0117~0x0122 局放 ----
    m_deviceStatus["pdAA_amp"]   = s.pdAA_amp;
    m_deviceStatus["pdAA_mean"]  = s.pdAA_mean;
    m_deviceStatus["pdAA_num"]   = s.pdAA_num;
    m_deviceStatus["pdTEV_amp"]  = s.pdTEV_amp;
    m_deviceStatus["pdTEV_mean"] = s.pdTEV_mean;
    m_deviceStatus["pdTEV_num"]  = s.pdTEV_num;
    m_deviceStatus["pdUHF_amp"]  = s.pdUHF_amp;
    m_deviceStatus["pdUHF_mean"] = s.pdUHF_mean;
    m_deviceStatus["pdUHF_num"]  = s.pdUHF_num;
    m_deviceStatus["pdAA_alm"]   = s.pdAA_alm;
    m_deviceStatus["pdTEV_alm"]  = s.pdTEV_alm;
    m_deviceStatus["pdUHF_alm"]  = s.pdUHF_alm;

    // ---- 0x0123 弧光 / 0x0124 烟感 ----
    m_deviceStatus["arc"]   = s.arc;
    m_deviceStatus["smoke"] = s.smoke;
}

void SwitchBoardModel::applyTempPoints(const InfoSnapshot& s)
{
    for (int i = 0; i < m_tempPoints.size() && i < 12; ++i) {
        QVariantMap m = m_tempPoints.at(i).toMap();
        const double t      = (i < s.temps.size())   ? s.temps.at(i)   : 0.0;
        const bool   online = (i < s.online.size())  && s.online.at(i);
        const bool   almBit = (i < s.almBits.size()) && s.almBits.at(i);
        m["t"] = t;
        m["online"] = online;
        m["level"] = !online ? -1 : (almBit ? 2 : (t >= m_wirelessAlm * 0.9 ? 1 : 0));
        m_tempPoints[i] = m;
    }
}

bool SwitchBoardModel::setDisplayPageMap(const QVariantMap& map) {
    QVariantMap clean;
    for (auto it = map.begin(); it != map.end(); ++it) {
        bool ok = false;
        const int code = it.key().toInt(&ok);
        const QString section = it.value().toString();
        if (ok && code > 0 && code <= 0xFFFF && !section.isEmpty()) {
            const QString key = QString::number(code);
            clean.insert(key, section);
        }
    }
    if (clean == m_displayPageMap) return true;
    m_displayPageMap = clean;
    emit displayControlChanged();
    return true;
}

void SwitchBoardModel::applyDisplayControls(const InfoSnapshot& s) {
    const qint64 now = frame_watch::monotonicMs();
    // 页面：报告没有权威 0~11 编码表，未配置时明确提示，绝不跳默认页。
    if (display_control::shouldEmit(display_control::validPage(s.displayPage),
                                   m_prevDisplayPage, s.displayPage, now, m_lastDisplayPageMs)) {
        m_lastDisplayPageMs = now;
        const QString section = m_displayPageMap.value(QString::number(s.displayPage)).toString();
        if (section.isEmpty()) {
            const QString msg = QStringLiteral("收到页面跳转码 %1，但点表未定义映射；未执行跳转")
                                    .arg(s.displayPage);
            emit displayNotice(msg);
        } else {
            emit displayNavigation(section);
        }
    }
    m_prevDisplayPage = s.displayPage;

    if (display_control::shouldEmit(display_control::validVideo(s.displayVideo),
                                   m_prevDisplayVideo, s.displayVideo, now, m_lastDisplayVideoMs)) {
        m_lastDisplayVideoMs = now;
        m_videoSelect = int(s.displayVideo);
        emit deviceStatusChanged();
        emit displayVideoSelected(m_videoSelect);
    } else if (!display_control::validVideo(s.displayVideo) && m_videoSelect != 0) {
        // 0/无效控制字清除选择，恢复默认双路；这不是跳转动作，不做 3 秒节流。
        m_videoSelect = 0;
        emit deviceStatusChanged();
    }
    m_prevDisplayVideo = s.displayVideo;
}

void SwitchBoardModel::applyBoardClock(const InfoSnapshot& s)
{
    // ★ 若信息区不足 51 字（0x0100~0x0132），时分秒必然取到 0 —— 那说明
    //   主板回的区比点表短（固件版本旧），不是"没对时"。两种情况在屏上长得一样
    //   （都是 00:00:00），所以必须留一条一次性日志区分。
    if (s.shortBlock) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            qWarning() << "[Modbus] 信息区只回了" << s.rawWords << "字，不足 51 字"
                       << "（0x0100~0x0132）→ 主板时钟字段缺失，疑似点表版本不一致";
        }
    }
    if (s.clockValid) {
        m_deviceStatus["boardClock"] = s.boardClock;

        // ★ 2026-11-03（产品口径变更）：最终产品 = 核心板 + 自画底板，**板上不做 RTC**，
        //   只做软件时钟；时间从主板取（主板 RTC 由主电源维持）。
        //   无 RTC 时上电本机时间会退回内核默认值（1970 / 编译时间）→ 这里补一次校时。
        //
        //   触发条件写成"本机年份 < 2025"而不是"无条件同步"，是为了：
        //     · 开发板（本机 RTC 有电池、时间正常）**永远不会触发**，不干扰调试；
        //     · 只有真的丢了时间的机器才会去问主板。
        //   每进程只校一次，避免主板数据抖动把系统时间来回拽。
        static bool synced = false;
        if (!synced && QDateTime::currentDateTime().date().year() < 2025) {
            // ★ G-048（2026-12-09）：失败退避。applyBoardClock 每 500ms 被调用一次，
            //   非 root（无 CAP_SYS_TIME）等持续失败场景下原实现每帧重试一次系统调用、
            //   且失败静默 —— 既浪费也没法观测。现在退避期内直接跳过：
            //   500ms → 5s → 30s → 300s 封顶；成功立即清零。
            const qint64 nowMs = frame_watch::monotonicMs();
            if (nowMs < m_timeSyncRetryAtMs) {
                // 只退避 settimeofday，不让退避窗口吞掉周期漂移检查。
                checkClockSkew(s);
                return;
            }
            const QDateTime brd(QDate(s.year, s.month, s.day),
                                QTime(s.hour, s.minute, s.second));
            if (brd.isValid() && brd.date().year() >= 2025 && brd.date().year() <= 2100) {
                struct timeval tv;
                tv.tv_sec  = brd.toSecsSinceEpoch();
                tv.tv_usec = 0;
                errno = 0;
                if (::settimeofday(&tv, nullptr) == 0) {
                    synced = true;
                    if (m_timeSyncFails > 0)
                        qInfo().noquote() << "[校时] 失败" << m_timeSyncFails
                                          << "次后恢复，已按主板时钟校准到" << s.boardClock;
                    else
                        qInfo().noquote() << "[校时] 本机无 RTC（软件时钟），已按主板时钟校准到"
                                          << s.boardClock;
                    m_timeSyncFails = 0;
                    m_timeSyncRetryAtMs = 0;
                    m_timeSyncLastErr.clear();
                    m_deviceStatus["timeSyncError"] = QString();
                } else {
                    const int e = errno;
                    const QString err = QString("%1: %2").arg(e)
                        .arg(QString::fromLocal8Bit(std::strerror(e)));
                    ++m_timeSyncFails;
                    static const qint64 kBackoffMs[] = {500, 5000, 30000, 300000};
                    const qint64 delay = kBackoffMs[qMin(m_timeSyncFails - 1, 3)];
                    m_timeSyncRetryAtMs = nowMs + delay;
                    m_deviceStatus["timeSyncError"] = err;
                    // 首次与原因变化才告警：持续同一原因（缺权限）每帧打一条只会淹没日志。
                    if (m_timeSyncFails == 1 || err != m_timeSyncLastErr) {
                        qWarning().noquote() << "[校时] settimeofday 失败（第" << m_timeSyncFails
                                             << "次，" << err << "），"
                                             << delay << "ms 后重试；非 root 部署需 CAP_SYS_TIME"
                                             << "（或由 systemd 以 root 启动）";
                    }
                    m_timeSyncLastErr = err;
                }
            } else {
                static bool warned = false;
                if (!warned) {
                    warned = true;
                    qWarning().noquote() << "[校时] 主板时钟不合理（" << s.boardClock
                                         << "），本机时间保持不动 —— 需要人工对时";
                }
            }
        }
        // ★ G-106：长期运行的漂移兜底 —— 上面的 synced 只在"本机年份 < 2025"时跑一次，
        //   量产运行数月后软件时钟照样会漂。这里 30s 比对一次，超阈值才动手。
        checkClockSkew(s);
    }
}

void SwitchBoardModel::checkClockSkew(const InfoSnapshot& s)
{
    const qint64 nowMs = frame_watch::monotonicMs();
    if (m_lastSkewCheckMs != 0 && nowMs - m_lastSkewCheckMs < kClockSkewCheckMs) return;
    m_lastSkewCheckMs = nowMs;

    const QDateTime brd(QDate(s.year, s.month, s.day), QTime(s.hour, s.minute, s.second));
    if (!brd.isValid()) return;
    const qint64 skew = clockSkewSeconds(brd, QDateTime::currentDateTime());

    if (qAbs(skew) <= kClockSkewWarnSec) {
        // 回到门内（含刚校准成功）：清告警，界面不再挂红字。
        if (m_clockSkewSec != skew || !m_deviceStatus.contains(QStringLiteral("clockSkewSec"))) {
            m_clockSkewSec = skew;
            m_deviceStatus["clockSkewSec"] = qlonglong(skew);
        }
        if (!m_deviceStatus.value(QStringLiteral("clockSkewNote")).toString().isEmpty())
            m_deviceStatus["clockSkewNote"] = QString();
        if (m_skewWarned) {
            m_skewWarned = false;
            qInfo().noquote() << "[校时] 时钟偏差已回到门内：" << skew << "秒";
        }
        return;
    }

    // 主板时间可信（年份合理 + 偏差没到"天数级"）才允许拿它改系统时间。
    // RK-04 的教训：主板 DS1302 读区曾停在 2023 —— 那种情况下校准等于把证据时间掰错。
    const bool brdSane = brd.date().year() >= 2025 && brd.date().year() <= 2100
                      && qAbs(skew) <= kClockSkewTrustSec;
    if (brdSane) {
        struct timeval tv;
        tv.tv_sec  = brd.toSecsSinceEpoch();
        tv.tv_usec = 0;
        errno = 0;
        if (::settimeofday(&tv, nullptr) == 0) {
            // K39：所有持续时长已是单调时钟，settimeofday 不再需要平移任何计时器。
            //   只重置校时检查节流；数据新鲜度仍由下一次真实 infoBlock 更新。
            m_lastSkewCheckMs = frame_watch::monotonicMs();
            m_unkSince = 0;
            m_timeSyncRetryAtMs = 0;
            m_clockSkewSec = 0;
            m_deviceStatus["clockSkewSec"] = qlonglong(0);
            m_deviceStatus["clockSkewNote"] = QString();
            m_skewWarned = false;
            qInfo().noquote() << "[校时] 屏时钟与主板偏差" << skew << "秒（超"
                              << kClockSkewWarnSec << "秒门限），已按主板校准";
            return;
        }
    }

    // 校不了（无 CAP_SYS_TIME / 主板时间不可信）：告警 + 上屏，审计同步带偏差。
    m_clockSkewSec = skew;
    m_deviceStatus["clockSkewSec"] = qlonglong(skew);
    m_deviceStatus["clockSkewNote"] = brdSane
        ? QStringLiteral("时钟偏差 %1 秒，且无权限校准（需 root / CAP_SYS_TIME）").arg(skew)
        : QStringLiteral("时钟偏差 %1 秒，但主板时间（%2）不可信，请人工校时")
              .arg(skew).arg(s.boardClock);
    if (!m_skewWarned) {
        m_skewWarned = true;
        qWarning().noquote() << "[校时]" << m_deviceStatus["clockSkewNote"].toString()
                             << "—— 审计记录将标注该偏差";
    }
}

void SwitchBoardModel::applyInfoBlock(const QVector<quint16>& r) {
    if (r.size() < 0x30) return;                  // 至少要到 0x012F
    m_info = r;                                   // 回读快照（下发确认的唯一依据）
    // ★ G-004（2026-12-09）：记录数据年龄。只有块有效（长度够）才更新 ——
    //   半截帧不算"收到真数据"，否则会遮蔽断链。
    m_lastInfoAt = frame_watch::monotonicMs();

    // ★ 第二轮审计 K13（2026-12-12）：收到有效信息块 = 这一路的布尔值重新"已知"。
    //   markUnknown() 把它们压成 false 并置 stateKnown=false；这里必须把
    //   stateKnown 拉回来，否则断链恢复后界面永远停在"未知"，再也不显示真实状态。
    //   注意只恢复"已知"标记，具体值由下面的 applyXxx 按真数据覆盖 ——
    //   绝不能在恢复瞬间把 false 当成真实值直接亮出来。
    m_deviceStatus["comm"]       = true;
    m_deviceStatus["stateKnown"] = true;

    const InfoSnapshot s = parseInfoBlock(r);

    // 顺序与原实现一致：后面几段依赖前面写进 m_deviceStatus / m_control 的值
    applyInputsAndDiagram(s);
    applyAlarmsAndRelays(s);
    applyListingState(s);
    applyPeripherals(s);
    applyMeasurements(s);
    applyTempPoints(s);
    applyBoardClock(s);
    applyDisplayControls(s);

    // ★ 第二轮审计 K12 / R2-F-14（2026-12-12）：开入/人体 上升沿 → 触发柜内操作录像。
    //   原文指出"checkOperationEdges() 唯一的调用点在 mock tick 里、还被恒 true 的
    //   开关挡着，从来没跑过"——这里把它用真数据接上。
    //
    //   关键不变量（原文明确要求）：**断链恢复不得把 未知→1 当作真实操作**。
    //   做法：只有 m_prevInputsValid 为真时才算上升沿；首次/断链后第一帧只建立基线。
    //   判据本体在 op_edge.h（纯逻辑，可单测）。
    {
        // 位顺序与 applyInputsAndDiagram 一致；人体位单独一项放在末尾。
        QVector<int> cur;
        cur.reserve(8);
        cur << (s.inClose ? 1 : 0) << (s.inOpen ? 1 : 0) << (s.inTest ? 1 : 0)
            << (s.inWork  ? 1 : 0) << (s.inEarth ? 1 : 0) << (s.inStore ? 1 : 0)
            << (s.inSpare ? 1 : 0) << (s.pHuman ? 1 : 0);

        const QVector<int> rising = op_edge::risingIndices(m_prevInputsValid,
                                                           m_prevInputs, cur);
        if (!rising.isEmpty()) {
            // ★ 一帧里多个位同时上升只算**一次**操作（合并成一段录像）——
            //   否则一次操作会把段数配额（≤12 段）吃掉好几份。
            QStringList reasons;
            for (int idx : rising) {
                const bool human = (idx == 7);   // 人体位是第 8 项
                // 去抖计数按位维护（信息区 500ms 一轮，2 帧 ≈ 1 秒稳定）
                ++m_edgeStreak[idx];
                if (op_edge::debouncedRising(m_edgeStreak[idx], kEdgeDebounceFrames))
                    reasons << op_edge::reasonText(idx, human);
            }
            if (!reasons.isEmpty()) {
                const QString reason = reasons.join(QStringLiteral("+"));
                qInfo().noquote() << "[录像触发] 开入/人体上升沿：" << reason
                                  << "（本轮合并为一段）";
                emit operationOccurred(reason);
            }
        } else {
            // 没有上升沿：把去抖计数清零，避免"很久以前的一次抖动"和被后来的帧拼起来
            for (int i = 0; i < m_edgeStreak.size(); ++i) m_edgeStreak[i] = 0;
        }
        m_prevInputs      = cur;
        m_prevInputsValid = true;
    }

    // ★ G-102（2026-12-09）：四个大属性做旧值浅比较后再发 NOTIFY。
    //   500 ms 一轮，温度稳定时每个 QML 绑定都被全量重求值；NOTIFY 语义本就允许
    //   "只在变化时发"。首次（m_sigPrimed=false）仍全部发，与旧行为一致。
    emitStateIfDirty();
}

void SwitchBoardModel::emitStateIfDirty() {
    const bool first = !m_sigPrimed;
    m_sigPrimed = true;
    // ★ 第二轮审计 K05（2026-12-12）：controlReady 同时依赖 deviceStatus（comm）与
    //   control（enabledKnown / controlEnabled）两套成员。Q_PROPERTY 只能挂一个
    //   NOTIFY，所以这里把"comm 变了"也当成 controlChanged 的触发条件 ——
    //   否则断链时 deviceStatusChanged 发了，QML 的 `enabled: controlReady`
    //   绑定不会重求值，按钮看起来仍可点。
    const bool devDirty  = first || m_lastDeviceStatus != m_deviceStatus;
    const bool ctlDirty  = first || m_lastControl != m_control;
    if (devDirty) {
        m_lastDeviceStatus = m_deviceStatus;
        emit deviceStatusChanged();
    }
    if (first || m_lastTempPoints != m_tempPoints) {
        m_lastTempPoints = m_tempPoints;
        emit tempPointsChanged();
    }
    if (first || m_lastPrimaryDiagram != m_primaryDiagram) {
        m_lastPrimaryDiagram = m_primaryDiagram;
        emit primaryDiagramChanged();
    }
    if (ctlDirty) {
        m_lastControl = m_control;
        emit controlChanged();
    } else if (devDirty) {
        // comm 变了但不重发 controlChanged 会让 controlReady 的绑定停摆
        emit controlChanged();
    }
}


// 0x0000 起 60 字 → 设置类镜像（让设置页显示的是主板里的真值）
void SwitchBoardModel::applyConfigBlock(const QVector<quint16>& r) {
    if (r.size() < 0x3B) return;
    m_cfg = r;                                    // 回读快照（参数类下发确认用）
    auto W = [&](int addr) -> quint16 {
        return (addr >= 0 && addr < r.size()) ? r.at(addr) : 0;
    };
    const quint16 mode = W(PT::MODE_SET);
    m_control["autoHeat1"] = bool(mode & (1 << 0));
    m_control["autoHeat2"] = bool(mode & (1 << 1));
    m_control["autoDehum"] = bool(mode & (1 << 2));
    m_control["autoFan"]   = bool(mode & (1 << 3));
    m_control["sensor2Type"]    = W(PT::SENSOR2_TYPE);
    // ★ 第二轮审计 K05（2026-12-12）：读到 0x0037 才叫"知道控制状态"。
    //   原来只写 controlEnabled，不写 enabledKnown —— 于是 markUnknown 清的
    //   那个 false 与"主板明确禁止"的 false 分不开，界面无法给出不同文案，
    //   后端也无法 fail-closed。
    m_control["controlEnabled"] = bool(W(PT::CTRL_IF_SW) & 0x0001);
    m_control["enabledKnown"]   = true;
    // ★ K13：配置区读到 → 闭锁两路至少能表达"已确认"这一层（具体值仍由
    //   applyListingState 按 0x0104 + 掩码决定）。0x0019 读到了，专题页才敢显示。
    m_control["listingKnown"]   = true;
    m_control["backlightMin"]   = W(PT::BACKLIGHT_SET);
    m_control["adminCode"]      = W(PT::ADMIN_CODE);
    m_control["moduleAddr"]     = W(PT::MODULE_ADDR);
    m_control["baud"]           = W(PT::BAUD_RATE);
    const int ver = W(PT::SOFT_VER);
    if (ver > 0) m_control["softVer"] = QString("V%1.%2").arg(ver / 10).arg(ver % 10);
    m_wirelessAlm = W(PT::WIRELESS_ALM) / 10.0;
    emitStateIfDirty();
    // ★ 2026-12-09 H1：设置页显示的一直是构造默认值（含密码 1234），
    //   真值从未回填 → 用户不改直接点"应用并下发"会把默认值写回主板。
    // ★ 2026-12-15：原来这里的 `if (!m_cfgAnnounced)` 让 configApplied
    //   一辈子只发一次，而 SubsystemModel::syncSettingsFromConfig() 是它
    //   唯一的接收端 —— 于是 K06 那套 dirty/pending/forceRefresh 判据
    //   在首轮之后全部变成死代码：批次失败置起的 m_forceSettingsRefresh
    //   永远等不到下一次回读，用户请求值一直挂在界面上冒充主板真值。
    //   门控本来就写在接收端（cfg_sync.h::mayRefreshDisplay +
    //   SubsystemModel 自己的快照比较），发送端只需每次读到配置区都发。
    emit configApplied(m_cfg);
}

// 无线测点部位名：点表无部位名寄存器，只能存屏侧本地
void SwitchBoardModel::setTempName(int id, const QString& name) {
    bool hit = false;
    for (auto& v : m_tempPoints) {
        QVariantMap m = v.toMap();
        if (m["id"].toInt() == id) { m["name"] = name; v = m; hit = true; break; }
    }
    if (!hit) return;      // 未知测点号：不改、不落盘
    emitStateIfDirty();
    // ★ G-046（2026-12-09）：改名后立即落盘。原实现只改内存，重启即丢，
    //   现场会认为"改名功能坏了"。写盘失败只告警（界面已改，不因此回滚）。
    saveTempNames();
}

// ★ G-046（2026-12-09）：读 <app>/data/temp_names.json（"id → 名称"）。
//   文件不存在 = 首次启动，保持点表默认名；解析失败也只告警并忽略，绝不让
//   一个可选的本地配置文件阻断装置启动。
void SwitchBoardModel::loadTempNames() {
    const QString path = tempNamesPath();
    QFile f(path);
    if (!f.exists()) return;
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning() << "[测点] 部位名文件打不开，使用点表默认名：" << path << f.errorString();
        return;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning() << "[测点] 部位名文件格式错误，已忽略：" << path << err.errorString();
        return;
    }
    const QJsonObject obj = doc.object();
    int n = 0;
    for (auto& v : m_tempPoints) {
        QVariantMap m = v.toMap();
        const QJsonValue nv = obj.value(QString::number(m.value(QStringLiteral("id")).toInt()));
        if (nv.isString() && !nv.toString().trimmed().isEmpty()) {
            m["name"] = nv.toString();
            v = m;
            ++n;
        }
    }
    qInfo() << "[测点] 已从本地配置恢复" << n << "个无线测点部位名：" << path;
}

// ★ G-046：把当前 12 个测点的 "id → 名称" 全量写回 JSON（原子性不做，配置小、
//   坏了也容错为空；目录用 mkpath 保证首次存在）。
void SwitchBoardModel::saveTempNames() const {
    QJsonObject obj;
    for (const QVariant& v : m_tempPoints) {
        const QVariantMap m = v.toMap();
        const QString name = m.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) continue;
        obj.insert(QString::number(m.value(QStringLiteral("id")).toInt()), name);
    }
    const QString path = tempNamesPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning() << "[测点] 部位名写盘失败（本次修改仅内存有效）：" << path << f.errorString();
        return;
    }
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

// ★ G-030（2026-12-09）：密码防爆破状态落盘。5 次失败锁 60s 的计数/截止时间
//   必须写回 data/settings.ini —— 否则"枚举到锁定 → 重启装置"就能清零，锁定形同虚设。
void SwitchBoardModel::persistPwdSecurity() const {
    QSettings s(QCoreApplication::applicationDirPath()
                    + QStringLiteral("/data/settings.ini"),
                QSettings::IniFormat);
    // K39：落盘墙钟截止时间由“单调剩余时长 + 当前墙钟”重建。
    // 这样运行期校时不会把旧 deadline 误写成很远未来，也不会把旧值重新续锁。
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 monoNow = frame_watch::monotonicMs();
    const qint64 remainingMs = m_pwdLockMonoMs > monoNow ? m_pwdLockMonoMs - monoNow : 0;
    const qint64 persistedDeadline = remainingMs > 0
        ? pwd_lock::clampStoredLock(nowMs + remainingMs, nowMs) : 0;
    s.setValue(QStringLiteral("security/pwdFailCount"),
               pwd_lock::clampFailCount(m_pwdFail));
    s.setValue(QStringLiteral("security/pwdLockUntilMs"), persistedDeadline);
}

// ★ G-030（2026-12-09）：带失败计数的密码认证（返回空串 = 通过）。
//   为什么放 C++ 而不是 QML：QML 的校验只是界面手感，任何页面（或以后的脚本入口）
//   都能绕过；门禁必须落在模型层 —— 这里是唯一能真正下发高危指令的地方。
//   5 次失败锁 60s，与人脸路径"20 次/12 秒"的上限意图对齐；锁定状态已落盘。
QString SwitchBoardModel::passwordCheckDetailed(const QString& pwd) {
    const qint64 now = frame_watch::monotonicMs();
    if (now < m_pwdLockMonoMs) {
        // K39：运行期锁定只看单调截止时间；校时不会提前放行也不会凭空续锁。
        return QStringLiteral("密码已锁定，请 %1 秒后再试")
            .arg(pwd_lock::remainingSec(m_pwdLockMonoMs, now));
    }
    if (m_pwdLockMonoMs > 0 || m_pwdLockUntilMs > 0) {
        m_pwdLockMonoMs = 0;
        m_pwdLockUntilMs = 0;
        persistPwdSecurity(); // 过期锁不能留到下次校时/重启被重新解释成新锁
    }
    // G-027 上电窗口（真机且配置区 0x0039 未读全）：拒绝但不计失败 ——
    // 这不是用户输错，是把"装置还没准备好"算进失败次数会误锁。
    if (m_modbusSource && int(m_cfg.size()) <= PT::ADMIN_CODE) {
        qWarning() << "[认证] 参数区未读全，拒绝密码验证（上电窗口）";
        return QStringLiteral("参数未同步，请稍候再试");
    }
    bool ok = false;
    const int v = pwd.trimmed().toInt(&ok);
    // v != 0 兜底：markUnknown 把真机 adminCode 清 0 时，输入 "0" 不能通过。
    if (!ok || v == 0 || v != m_control["adminCode"].toInt()) {
        ++m_pwdFail;
        if (m_pwdFail >= pwd_lock::kMaxFailCount) {
            // ★ K39：锁定时长走常量，不再各处写 60000 / 60 这种裸数字。
            m_pwdLockUntilMs = QDateTime::currentMSecsSinceEpoch() + pwd_lock::kLockMs;
            m_pwdLockMonoMs = now + pwd_lock::kLockMs;
            m_pwdFail = 0;
            persistPwdSecurity();
            auditRaw(QStringLiteral("认证"), QStringLiteral("密码验证"),
                     QStringLiteral("0"), QStringLiteral("0"), AuditLog::Blocked,
                     QStringLiteral("连续 5 次失败，已锁定 60 秒"),
                     QStringLiteral("ui"), m_auth);
            return QStringLiteral("连续 5 次失败，已锁定 60 秒");
        }
        persistPwdSecurity();
        return QStringLiteral("密码错误，还可尝试 %1 次")
            .arg(pwd_lock::kMaxFailCount - m_pwdFail);
    }
    m_pwdFail = 0;
    m_pwdLockUntilMs = 0;
    m_pwdLockMonoMs = 0;
    persistPwdSecurity();
    return QString();
}

// 兼容旧 Q_INVOKABLE：内部转 passwordCheckDetailed。
// ★ QML 应直接用 passwordCheckDetailed（"先 verify 再 detailed"会把一次失败记两次）。
bool SwitchBoardModel::verifyPassword(const QString& pwd) {
    return passwordCheckDetailed(pwd).isEmpty();
}

// ===== 高风险操作 =====
void SwitchBoardModel::remoteTrip() {
    // ★ G-123（2026-12-09）：高风险槽必须带一次性认证令牌（QML 绕过 requestAuth 直接
    //   调用时令牌为空 → 拒绝；正常路径由 AppCore::executeAuth 写入后再调进来）。
    if (!requireAuthForHighRisk(QStringLiteral("遥控分闸"))) return;
    if (modbusLive()) {
        // ★点表里没有"遥控分闸"对应的线圈/寄存器 → 无法下发。
        //   这里必须明确拒绝，不能像以前那样假装成功改了本地状态。
        qWarning() << "[控制] 遥控分闸：点表无下发目标，拒绝执行";
        feedback("遥控分闸：点表未定义下发目标，需主板侧确认扩展", false);
        // 屏侧拦截也要落审计：现场追问"我按了分闸为什么没动作"时，
        // 这条记录能直接证明"根本没发帧"，而不是链路问题。
        auditOp(QStringLiteral("控制"), QStringLiteral("遥控分闸"), 0, false, 0,
                AuditLog::Blocked, QStringLiteral("点表 V1.1 无分闸下发目标（缺口 Q9）"));
        return;
    }
    m_primaryDiagram["breaker"] = false;
    m_primaryDiagram["breakerState"] = 0;      // 0=分闸
    m_primaryDiagram["live"]    = false;
    m_primaryDiagram["handcart"] = 1;
    emitStateIfDirty();
    emit operationOccurred("遥控分闸");
}

void SwitchBoardModel::deviceReset() {
    if (modbusLive()) {
        // 线圈 7；点表无"复归完成"状态位 → 回执即成功，UI 由后续回读自然刷新
        // ★ 被事务锁/防连点拦下时 doWrite 返回 false：这一帧根本没发，
        //   不能再记一条「装置复归」操作、也不能起一段录像 —— 否则事件页
        //   和审计（那条记的是 Blocked）说的是两件事。
        if (!doWrite(PT::COIL_RESET, 1, true, "装置复归")) return;
        emit operationLogged("装置复归");
        emit operationOccurred("装置复归");
        return;
    }
    // ★ G-127（2026-12-10）：Mock/演示语义差异。真机复归（线圈7）只清告警，不改一次图；
    //   演示态为了让界面"看起来有反应"直接把一次图摆成合闸+带电，容易被误当成真语义。
    //   保持演示行为不变，仅在此标注意图：真实口径见 modbusLive() 分支（清告警、由回读刷新）。
    m_primaryDiagram["breaker"]  = true;
    m_primaryDiagram["breakerState"] = 1;      // 0=分闸 1=合闸 2=未知
    m_primaryDiagram["earth"]    = false;
    m_primaryDiagram["store"]    = true;
    m_primaryDiagram["live"]     = true;
    m_primaryDiagram["handcart"] = 0;
    m_deviceStatus["alarm"] = false;
    emitStateIfDirty();
    emit operationOccurred("装置复归");
}

// 禁止合闸 投入/解除（线圈 13）—— ★点表中真实存在的闭锁类高风险操作
// ★★ 主板对线圈13 **没有回读位**（2026-10-30 真主板实测）：
//    写线圈14(挂牌) → 0x0104 变 3；写线圈13(禁止合闸) → 0x0104 纹丝不动。
//    原实现拿 `expect = (next!=0) ? 3 : 1` 去等 0x0104 匹配，永远等不到
//    → 必然判「未生效」，而主板其实已经接受。这里改成「回执即成功」，
//    界面另行标注"已下发·未确认"，不谎报已生效。
void SwitchBoardModel::setNoClose(bool on) {
    // ★ G-123：闭锁类高风险 —— 未经认证的本地写调用直接拒绝（见 requireAuthForHighRisk）。
    if (!requireAuthForHighRisk(on ? QStringLiteral("禁止合闸投入")
                                   : QStringLiteral("禁止合闸解除"))) return;
    if (modbusLive()) {
        if (!doWrite(PT::COIL_NOCLOSE, on ? 1 : 0, true,
                     on ? "禁止合闸 投入" : "禁止合闸 解除",
                     /*hasRb=*/false, /*rbAddr=*/0, /*rbBit=*/-1, /*rbExpect=*/0,
                     /*quiet=*/false, QStringLiteral("noClose"))) return;
        emit operationLogged(on ? "禁止合闸 投入" : "禁止合闸 解除");
        emit operationOccurred(on ? "禁止合闸投入" : "禁止合闸解除");
        return;
    }
    m_control["noClose"] = on;
    if (on) { m_control["listingState"] = 3; m_deviceStatus["lockAction"] = true; }
    else    { m_control["listingState"] = 0; m_deviceStatus["lockAction"] = false; }
    emitStateIfDirty();
    emit operationLogged(on ? "禁止合闸 投入" : "禁止合闸 解除");
    emit operationOccurred(on ? "禁止合闸投入" : "禁止合闸解除");
    qInfo() << "[控制] 线圈13 禁止合闸 ->" << (on ? "投入" : "解除");
}

// 挂牌 / 摘牌（线圈 14，状态回读 0x0104）
void SwitchBoardModel::setListing(bool on) {
    // ★ G-123：挂牌/摘牌属闭锁类高风险 —— 未经认证直接拒绝。
    if (!requireAuthForHighRisk(on ? QStringLiteral("挂牌")
                                   : QStringLiteral("摘牌"))) return;
    if (modbusLive()) {
        // 同 setNoClose：期望值要按"两路合并后的状态"算，不能固定 3/1
        const quint8  next   = on ? (m_ctrlMask | 0x02) : quint8(m_ctrlMask & quint8(~0x02));
        const quint16 expect = (next != 0) ? 3 : 1;
        // ★ G-042（2026-12-09）：摘牌的回读口径改为"0x0104 离开 3 即生效"。
        //   原实现摘牌时等 expect（无其它闭锁时算出来是 1），而 0x0104 是多值枚举：
        //   外部底态本来就是 0（停电）或 2（已接地）时整字比较必然失败，3.5s 后
        //   报"可能被闭锁条件挡住"——把正常外部底态说成闭锁，排查方向被带偏。
        //   挂牌仍是"值变 3"，口径不变。
        if (!doWrite(PT::COIL_LISTING, on ? 1 : 0, true,
                     on ? "挂牌" : "摘牌",
                     true, PT::LISTING_STATE, -1, on ? expect : quint16(3),
                     false, QStringLiteral("listing"), QString(),
                     QStringLiteral("控制"), /*rbNotEqual=*/!on, /*rbLeaveFrom=*/3)) return;
        emit operationLogged(on ? "挂牌" : "摘牌");
        emit operationOccurred(on ? "挂牌" : "摘牌");
        return;
    }
    m_control["listed"] = on;
    m_control["listingState"] = on ? 3 : 0;
    if (on) m_deviceStatus["lockAction"] = true;
    emitStateIfDirty();
    emit operationLogged(on ? "挂牌" : "摘牌");
    emit operationOccurred(on ? "挂牌" : "摘牌");
    qInfo() << "[控制] 线圈14 挂牌 ->" << (on ? "挂牌" : "摘牌") << " listing_state(0x0104)=" << m_control["listingState"].toInt();
}

// 带电检测自检（线圈 11）
void SwitchBoardModel::runSelfCheck() {
    // ★ G-123：带电检测自检会改变闭锁语义 —— 必须经认证后执行。
    if (!requireAuthForHighRisk(QStringLiteral("带电检测自检"))) return;
    if (modbusLive()) {
        // 点表无"自检结果"寄存器；异常时主板自行置 0x0101 .15 故障位并保持闭锁。
        // 线圈写 Ack 只表示已下发，真实故障由后续信息区 almFault 进入告警/安全页/自检。
        if (!doWrite(PT::COIL_SELFCHECK, 1, true, "带电检测自检")) return;
        emit operationLogged("带电检测自检");
        emit operationOccurred("带电检测自检");
        return;
    }
    emit operationLogged("带电检测自检");
    emit operationOccurred("带电检测自检");
    qInfo() << "[控制] 线圈11 带电检测自检（异常时置 0x0101 .15 故障位并保持闭锁）";
}

// 手动控制：idx 0加热1 1加热2 2除湿 3排风 4照明（线圈 1/2/4/3/5）
// ★ 第二轮审计 K01（2026-12-12）：这里原来写着"2排风 3除湿"，与下面的
//   names/label 数组（2=除湿、3=排风）正好相反 —— 注释本身也是位号错乱的
//   来源之一，一并改正。线圈号与 0x0103 位号均见 PT::kRelayRbBit 的说明。
// ★ 点表约束：加热1/2、排风、除湿仅在「手动」模式下生效；照明不受限制
void SwitchBoardModel::setManualOutput(int idx, bool on) {
    // idx 统一命名空间: 0加热1 1加热2 2除湿 3排风 4照明（与 setAutoMode 一致）
    static const char* names[5] = {"heat1","heat2","dehumid","fan","light"};
    static const int coils[5]   = {PT::COIL_HEAT1, PT::COIL_HEAT2, PT::COIL_DEHUM,
                                   PT::COIL_FAN, PT::COIL_LIGHT};
    static const char* label[5] = {"加热1","加热2","除湿","排风","照明"};
    if (idx < 0 || idx > 4) return;
    const bool isAuto = m_control[idx == 0 ? "autoHeat1" :
                                  idx == 1 ? "autoHeat2" :
                                  idx == 2 ? "autoDehum" : "autoFan"].toBool();
    if (idx != 4 && isAuto) {
        qInfo() << "[控制]" << label[idx] << "处于自动模式, 线圈写入不动作（点表规定）";
        emit operationLogged(QString("%1 手动操作无效(自动模式)").arg(label[idx]));
        feedback(QString("%1 处于自动模式，手动无效（点表规定）").arg(label[idx]), false);
        return;
    }
    if (modbusLive()) {
        // 线圈 1~5 → 回读 0x0103 对应位
        // ★ 第二轮审计 K01（2026-12-12）：回读位号必须走 PT::kRelayRbBit，
        //   不能再用 idx —— 除湿(idx2)/排风(idx3) 与 bit2/bit3 是交换的，
        //   直接传 idx 会让本路成功报"未生效"、另一路的旧状态冒充本路成功。
        // ★ 2026-12-16：继电器回路状态可能已与目标一致（自动模式刚退回/值本来对），
        //   同值是合法幂等写 → 豁免基线门（否则误报"未生效"）。
        if (!doWrite(quint16(coils[idx]), on ? 1 : 0, true,
                     QString("%1 %2").arg(label[idx]).arg(on ? "启动" : "停止"),
                     true, PT::RELAY_STATE, PT::kRelayRbBit[idx], on ? 1 : 0,
                     false, QString(), QString(), QStringLiteral("控制"),
                     false, 0, 0, /*rbIdempotent=*/true)) return;
        emit operationLogged(QString("%1 %2").arg(label[idx]).arg(on ? "启动" : "停止"));
        return;
    }
    m_deviceStatus[names[idx]] = on;
    emitStateIfDirty();
    emit operationLogged(QString("%1 %2").arg(label[idx]).arg(on ? "启动" : "停止"));
    qInfo() << "[控制] 线圈" << coils[idx] << label[idx] << "->" << (on ? "ON" : "OFF");
}

// 自动/手动模式切换（0x0018）
void SwitchBoardModel::setAutoMode(int idx, bool autoOn) {
    static const char* keys[4]  = {"autoHeat1","autoHeat2","autoDehum","autoFan"};
    static const char* label[4] = {"加热1","加热2","除湿","排风"};
    if (idx < 0 || idx > 3) return;
    if (modbusLive()) {
        // ★ 0x0018 是位域，只能「读-改-写」。两个坑（2026-11-24 修）：
        //   ① 配置区 2s 轮询，刚上电还没读到时 readbackValue 返回 0 —— 那是"不知道"，
        //      不是"当前值是 0"。照它算下去会把其余三路的自动位一起清零：
        //      用户只切了排风，加热1/2、除湿被静默改成手动，界面还显示成功。
        //   ② 原来还有一句 `val = nv ? nv : (cur << idx)` 兜底：nv 为 0 时（全手动）
        //      它会把"关"写成"开" —— 点一次"手动"反而打开自动。
        //   现在：没读到配置区就拒绝；读到了就照位域算，0 也照写 0。
        if (int(m_cfg.size()) <= PT::MODE_SET) {
            feedback(QStringLiteral("%1：主板参数还没读到，请稍后再试").arg(label[idx]), false);
            return;
        }
        const quint16 cur = readbackValue(PT::MODE_SET);
        const quint16 val = quint16((cur & ~(1 << idx)) | (autoOn ? (1 << idx) : 0));
        // ★ 2026-12-16：位域读改写是幂等写（该位本来就等于目标值时会写入同值），
        //   豁免基线门，否则值不变会被误判成 3.5s 超时"未生效"。
        if (!doWrite(PT::MODE_SET, val, false,
                     QString("%1 切至%2模式").arg(label[idx]).arg(autoOn ? "自动" : "手动"),
                     true, PT::MODE_SET, idx, autoOn ? 1 : 0,
                     false, QString(), QString(), QStringLiteral("控制"),
                     false, 0, 0, /*rbIdempotent=*/true)) return;
        emit operationLogged(QString("%1 切至%2模式").arg(label[idx]).arg(autoOn ? "自动" : "手动"));
        return;
    }
    m_control[keys[idx]] = autoOn;
    emitStateIfDirty();
    emit operationLogged(QString("%1 切至%2模式").arg(label[idx]).arg(autoOn ? "自动" : "手动"));
    qInfo() << "[设置] 0x0018 ." << idx << label[idx] << "->" << (autoOn ? "自动" : "手动");
}

void SwitchBoardModel::setControlInterface(bool on) {
    if (modbusLive()) {
        const quint16 v = on ? 0x0001 : 0x0002;   // .0 进入 / .1 退出（点表口径）
        doWrite(PT::CTRL_IF_SW, v, false, on ? "进入控制界面" : "退出控制界面");
        return;
    }
    m_control["controlEnabled"] = on;
    emitStateIfDirty();
    qInfo() << "[设置] 0x0037 控制界面 ->" << (on ? "进入" : "退出");
}

void SwitchBoardModel::clearEventLog() {
    if (modbusLive()) {
        // ★ 2026-12-16：事件条数本来就是 0 时写前基线==回读==期望，清空空记录
        //   是成功的幂等写 → 豁免基线门（否则误判未生效）。
        if (!doWrite(PT::COIL_CLR_EVENT, 1, true, "清除事件记录",
                     true, PT::EVENT_NUM, -1, 0,
                     false, QString(), QString(), QStringLiteral("控制"),
                     false, 0, 0, /*rbIdempotent=*/true)) return;
        emit operationLogged("清除事件记录");
        return;
    }
    qInfo() << "[控制] 线圈8 清除事件记录（清空 0x0200~0x02A0）";
    emit operationLogged("清除事件记录");
    emit logsCleared(0);       // 无主板可清，至少让界面上看得见
}

void SwitchBoardModel::clearOperationLog() {
    if (modbusLive()) {
        // 点表没有"操作记录条数"寄存器（0x0D00 区末字不在信息区）→ 无回读位
        if (!doWrite(PT::COIL_CLR_OP, 1, true, "清除操作记录")) return;
        emit operationLogged("清除操作记录");
        return;
    }
    qInfo() << "[控制] 线圈9 清除操作记录（清空 0x0D00~0x0D8C）";
    emit operationLogged("清除操作记录");
    emit logsCleared(1);
}

// 开机对时：写 0x000D~0x0012 同步 DS1302（本板无 RTC 电池）
void SwitchBoardModel::syncTimeToBoard() {
    const QDateTime now = QDateTime::currentDateTime();
    qInfo() << "[设置] 对时 ->" << now.toString("yyyy-MM-dd hh:mm:ss");
    if (modbusLive()) {
        // 点表只用 0x06 写单寄存器（0x10 禁用）→ 6 帧逐字写
        const QDate d = now.date(); const QTime t = now.time();
        const struct { quint16 addr; quint16 val; } seq[6] = {
            { PT::SET_YEAR,   quint16(d.year()) },
            { PT::SET_MONTH,  quint16(d.month()) },
            { PT::SET_DAY,    quint16(d.day()) },
            { PT::SET_HOUR,   quint16(t.hour()) },
            { PT::SET_MINUTE, quint16(t.minute()) },
            { PT::SET_SECOND, quint16(t.second()) },
        };
        // ★ G-043（2026-12-09）：秒帧回读容差。主板若把 0x000D~0x0012 存成
        //   "影子时钟"（读回 DS1302 当前值），3.5s 回读窗口内秒字必然前进数秒，
        //   严格整字比较会整批报"未生效"。这个假设屏侧无法单方验证 ——
        //   批次 note 显式标注，联调按 RK-04 核对；秒帧按 ±5s（含回绕）判定，
        //   年/月/日/时/分帧仍逐字严格比较。
        const int secSlack = 5;
        const QString bid = beginBatch(
            QStringLiteral("控制"), QStringLiteral("对时"),
            QStringLiteral("0x06 reg=0x000D~0x0012（6帧）"),
            now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), 6,
            QStringLiteral("modbus"), /*exclusive=*/true);
        // beginBatch 返回空 = 另一个独占操作正在下发（已提示），一帧都不发。
        if (bid.isEmpty()) return;
        m_txn.m_batches[bid].note = QStringLiteral(
            "回读假设：主板把 0x000D~0x0012 存为设定值；若实现为影子时钟"
            "（读回 DS1302 当前值）则秒字会自然前进，秒帧按 ±%1s 容差判定、"
            "其余帧严格比较写入值。对时属幂等写（年/月/日/时/分可能本来就与主机一致），"
            "回读不变不判失败。该假设屏侧无法单方验证，联调按 RK-04 核对写→读闭环。")
            .arg(secSlack);
        // ★ 2026-12-16：6 帧全部豁免基线门。基线门（readbackShowsChange）要求
        //   "写前基线≠当前回读"来证明状态真的变了；对时写的是当前时间，年/月/日/
        //   时/分极易等于主板当前值（尤其应用重启、主板时钟没停的情况）→ changed=false
        //   → 3.5s 超时误报"未生效"，整批汇总显示对时未生效。秒帧另带 ±5s 容差。
        for (const auto& s : seq)
            doWrite(s.addr, s.val, false, QString("对时 0x%1").arg(s.addr, 4, 16, QChar('0')),
                    true, s.addr, -1, s.val, /*quiet=*/true,
                    QString(), QString(), QStringLiteral("控制"),
                    /*rbNotEqual=*/false, /*rbLeaveFrom=*/0,
                    /*rbSlack=*/(s.addr == PT::SET_SECOND) ? secSlack : 0,
                    /*rbIdempotent=*/true);
        endBatch();
        // 6 帧逐条上屏会在 4 秒内刷满提示条 → 汇总成一条；每帧的成败仍在 run.log 里
        feedback(QString("对时：%1 项已下发（年/月/日/时/分/秒），等待主板确认").arg(6), true);
        emit operationLogged("时间设置(对时)");
        return;
    }
    m_deviceStatus["boardClock"] = now.toString("yyyy-MM-dd hh:mm:ss");
    emitStateIfDirty();
    emit operationLogged("时间设置(对时)");
}

// ============================================================
// 参数设置页「保存」→ 批量写配置区寄存器
//
// 与对时的区别：这里每项都有独立的回读位（配置区 0x0000 起 60 字、2s 轮询），
// 所以能逐项确认"真存进去了"；汇总结果取最坏的那一项。
//
// 两个刻意的取舍：
//   ① 未变更的项不下发。原先 20 项无脑全写，白占 20 帧链路时间，
//      审计里也全是"值没变却记了一笔"的噪声。
//   ② 只有"读到过配置区"才有资格判"未变"（m_cfg.size() > addr），
//      否则上电还没读回来时会把所有项当"未变"全跳过，等于保存没生效。
// ============================================================
int SwitchBoardModel::applyParamBatch(const QVariantList& items) {
    struct Item { quint16 addr; quint16 val; QString label; };
    QVector<Item> todo;
    QStringList skipped;
    int unchanged = 0;

    // ★ R2-A-24：先校验整批，再开始任何状态变更或下发。
    //   旧入口对每项 toUInt 后直接截成 quint16（65536→0、-1→65535），
    //   且非法项只是 continue，合法项仍会写；现在数量/类型/重复地址/逐点白名单/
    //   raw 合法域任一失败都整批拒绝，杜绝半批写入与静默截断。
    // ★ 2026-12-15：参数批次允许带 skip 项（波特率枚举未定，屏侧故意不下发）。
    //   历史上这里用默认 allowSkip=false → validateParamItem 对 skip 项返回
    //   Skipped → 整批一帧不发；而 SubsystemModel::applySettings() 恒塞入
    //   baud skip 项，等于参数保存 100% 失败。门控下沉到本函数：校验放行
    //   skip 项，下方循环真正跳过它、记进 skipped 供 K43 的"部分未下发"口径使用。
    const PT::ParamItemError batchError = PT::validateParamBatch(items, /*allowSkip=*/true);
    if (batchError != PT::ParamItemError::None) {
        const QString why = QString::fromUtf8(PT::paramItemErrorText(batchError));
        auditRaw(QStringLiteral("参数"), QStringLiteral("参数保存"),
                 QStringLiteral("cfg batch"), QStringLiteral("0"),
                 AuditLog::Blocked, why + QStringLiteral("；未发送任何帧"),
                 QStringLiteral("ui"), m_auth);
        feedback(QStringLiteral("参数保存被拒：%1，未发送任何帧").arg(why), false);
        return 0;
    }

    for (const QVariant& v : items) {
        const QVariantMap m = v.toMap();
        const quint16 addr = quint16(m.value("addr").toInt());
        const quint16 val  = quint16(m.value("val").toInt());
        const QString label0 = m.value("label").toString();
        const QString label = label0.isEmpty()
            ? QString("参数 0x%1").arg(addr, 4, 16, QChar('0')) : label0;
        // skip 项只记录原因、不组帧（如 baud=0x0001 的 val=0 只是占位，
        // 绝不能写进主板；否则就是把"故意不下发"变成"写了个未知枚举")。
        const QString skip = m.value(QStringLiteral("skip")).toString();
        if (!skip.isEmpty()) {
            skipped << (label0.isEmpty() ? label : label + QStringLiteral("：") + skip);
            continue;
        }
        if (addr < m_cfg.size() && m_cfg.at(int(addr)) == val) { ++unchanged; continue; }
        todo.append(Item{addr, val, label});
    }

    if (!modbusLive()) {
        auditRaw(QStringLiteral("参数"), QStringLiteral("参数保存"),
                 QStringLiteral("cfg batch"), QString::number(todo.size()),
                 AuditLog::Blocked, QStringLiteral("数据源未启用，未下发任何帧"),
                 QStringLiteral("ui"), m_auth);
        feedback(QStringLiteral("参数保存失败：数据源未启用"), false);
        return 0;
    }
    if (todo.isEmpty()) {
        // ★ 第二轮审计 K43 / R2-F-21（2026-12-12）：这里原来无条件
        //   `AuditLog::Ack` + `feedback(..., true)`，于是"全部项都没下发"
        //   也显示成绿色的"参数保存：N 项无需变更"。
        //   三种情况必须分开说，不能都按"成功"处理：
        //     · 全部**未变**（与主板当前值一致）→ 确实无需变更，可以算成功；
        //     · 有项被 **skip**（如波特率枚举未定）→ 那些项根本没下发，不能报成功；
        //     · 有项被**白名单拦下** → 那是被拒绝，更不是成功。
        //   原文要求："校验失败/全跳过/被锁必须失败或明确部分成功，不能 ok=true"。
        const bool onlyUnchanged = skipped.isEmpty();
        QString why = QString("全部 %1 项与主板当前值一致，未下发任何帧").arg(unchanged);
        if (!skipped.isEmpty()) why += QStringLiteral("；") + skipped.join(QStringLiteral("；"));
        auditRaw(QStringLiteral("参数"), QStringLiteral("参数保存"),
                 QStringLiteral("cfg batch"), QStringLiteral("0"),
                 onlyUnchanged ? AuditLog::Ack : AuditLog::NoChange, why,
                 QStringLiteral("ui"), m_auth);
        if (onlyUnchanged) {
            feedback(QString("参数保存：%1 项无需变更").arg(unchanged), true);
        } else {
            // 有跳过项 → 明确"部分项没有下发"，语气用 warn，状态用 false。
            // 绿色成功提示会把"波特率没下发"这件事彻底盖住。
            feedback(QString("参数保存：%1 项无需变更，%2 项未下发（见说明）")
                         .arg(unchanged).arg(skipped.size()), false);
            qWarning().noquote() << "[参数] 有" << skipped.size()
                                 << "项未下发（其余与主板一致）:" << skipped.join(QStringLiteral("；"));
        }
        return onlyUnchanged ? -1 : 0;
    }

    const QString bid = beginBatch(QStringLiteral("参数"), QStringLiteral("参数保存"),
                                   QString("0x06 reg×%1（配置区）").arg(todo.size()),
                                   QString::number(todo.size()), todo.size(),
                                   QStringLiteral("modbus"), /*exclusive=*/true);
    // 另一个独占操作正在下发 → 一帧不发，但这次"保存"也要在审计里留痕，
    // 否则用户看到的只是顶部一句提示，事后查不到"那次保存被谁挡住了"。
    if (bid.isEmpty()) {
        auditRaw(QStringLiteral("参数"), QStringLiteral("参数保存"),
                 QStringLiteral("cfg batch"), QString::number(todo.size()),
                 AuditLog::Blocked, QStringLiteral("另一个批量操作正在下发，未发送任何帧"),
                 QStringLiteral("ui"), m_auth);
        return 0;
    }
    m_txn.m_batches[bid].note = skipped.join(QStringLiteral("；"));
    // ★ 审计修复 A2：统计真正入队的帧数。被 controlReady / 白名单拦下的帧会
    //   经 doWrite→auditSettle(Blocked) 计入批次，但 doWrite 返回 false；
    //   零帧入队绝不能报成功（同步失败汇总已由 flushBatch 给出）。
    int enqueued = 0;
    for (const Item& it : todo) {
        if (doWrite(it.addr, it.val, false, it.label,
                    /*hasRb=*/true, it.addr, -1, it.val, /*quiet=*/true,
                    QString(), QString(), QStringLiteral("参数")))
            ++enqueued;
    }
    endBatch();
    if (enqueued == todo.size()) {
        feedback(QString("参数保存：%1 项已下发%2，等待主板确认")
                 .arg(enqueued)
                 .arg(unchanged ? QString("（%1 项未变，已跳过）").arg(unchanged) : QString()),
                 true);
    } else if (enqueued > 0) {
        feedback(QString("参数保存：%1 项已下发，%2 项未入队（见上方原因）")
                 .arg(enqueued).arg(todo.size() - enqueued), false);
    }
    return enqueued;
}

// 语音控制（0x0036 位域；MCU 执行后自动清 0）
void SwitchBoardModel::voiceCommand(int cmd) {
    static const char* cmds[8] = {"静音","开音","音量-","音量+","唤醒","退出语音","语音允许","语音禁止"};
    if (cmd < 0 || cmd > 7) return;
    qInfo() << "[控制] 0x0036 语音 ->" << cmds[cmd] << "(写 1 <<" << cmd << ")";
    if (modbusLive()) {
        // MCU 执行后自动清 0 → 不能拿回读做确认，回执即成功
        // 被拦时（事务锁/防连点）不下发，也不记"发过语音指令"。
        if (!doWrite(PT::VOICE_CTRL, quint16(1 << cmd), false,
                     QString("语音%1").arg(cmds[cmd]),
                     /*hasRb=*/false, 0, -1, 0, /*quiet=*/false,
                     QString(), QString(), QStringLiteral("语音"))) return;
    }
    emit operationLogged(QString("语音%1").arg(cmds[cmd]));
}

void SwitchBoardModel::setBacklightMin(int minutes) {
    const int v = qBound(0, minutes, 60);
    if (modbusLive()) {
        doWriteParam(PT::BACKLIGHT_SET, quint16(v), QString("背光延时 %1 分钟").arg(v));
        return;
    }
    m_control["backlightMin"] = v;
    emitStateIfDirty();
    qInfo() << "[设置] 0x0038 背光延时 ->" << v << "min (0=常亮)";
}

// 传感器接口 2 类型（0x0019）：决定弧光 / 烟感 / 机械特性页的显隐
void SwitchBoardModel::setSensor2Type(int type) {
    const int v = qBound(0, type, 3);
    if (modbusLive()) {
        doWriteParam(PT::SENSOR2_TYPE, quint16(v), QString("接口2 类型=%1").arg(v));
        return;
    }
    m_control["sensor2Type"] = v;
    emitStateIfDirty();
    qInfo() << "[设置] 0x0019 传感器接口2类型 ->" << v << "(0不用 1弧光 2烟感 3机械特性)";
}

void SwitchBoardModel::setAdminCode(int code) {
    const int v = qBound(1, code, 9999);
    if (modbusLive()) {
        // 密码不进审计的 val 字段（审计库比日志更容易被翻出来看）
        doWriteParam(PT::ADMIN_CODE, quint16(v), QStringLiteral("操作密码修改"));
        return;
    }
    m_control["adminCode"] = v;
    emitStateIfDirty();
    qInfo() << "[设置] 0x0039 管理员密码已更新";
}

// 无线测温 12 点地址配对（0x001E~0x0035，高字在前低字在后）
void SwitchBoardModel::pairWirelessPoint(int idx, int addrHi, int addrLo) {
    if (idx < 0 || idx >= 12) return;
    const quint16 a = quint16(PT::WIRELESS_A1_H + idx * 2);

    // ★ 第二轮审计 K44 / R2-U-10（2026-12-12）：后端兜底一次。
    //   这层**不是**重复校验，而是纵深防御：QML 已经保证非空 + 合法十六进制 + 二次确认，
    //   但 pairWirelessPoint 是 Q_INVOKABLE，任何 QML 拼装错误/将来新增页面
    //   都能直接递进来。界面那层挡不住的（例如空框被 `|| "0"` 兜底），这里必须挡住。
    //   判据在 point_addr.h（纯逻辑，可单测）。
    //   注意：这里拿到的是已经过 QML 的整数（空框在 QML 侧已被拦下），
    //   所以只能挡"数值层面"的错误（保留地址）。"空 vs 0" 的区分必须在 QML 做，
    //   int 参数本身无法表达"空"。
    const quint16 addr = quint16(((addrHi & 0xFF) << 8) | (addrLo & 0xFF));
    if (addr == point_addr::kReservedAddr) {
        // 0x0000 = 从站广播/保留地址。配对到它等于让该测点永远读不到，
        // 而现场看到的是"这个点温度不对"，不会想到是地址被写成了 0。
        qWarning() << "[设置] 地址配对被拒：0x0000 是保留地址"
                   << kPointTags[idx] << "hi=" << addrHi << "lo=" << addrLo;
        auditRaw(QStringLiteral("参数"), QString("测点%1 地址配对").arg(kPointTags[idx]),
                 QString("0x06 reg=0x%1~0x%2").arg(a, 4, 16, QChar('0')).arg(a + 1, 4, 16, QChar('0')),
                 QString("hi=0x%1 lo=0x%2").arg(addrHi & 0xFFFF, 4, 16, QChar('0'))
                                           .arg(addrLo & 0xFFFF, 4, 16, QChar('0')),
                 AuditLog::Blocked,
                 QStringLiteral("0x0000 为保留/广播地址，拒绝配对（空值不得当 0 下发）"),
                 QStringLiteral("ui"), m_auth);
        feedback(QStringLiteral("地址配对被拒：高字/低字不能全为 0（0x0000 是保留地址）"), false);
        return;
    }

    qInfo() << "[设置] 无线测温地址配对" << kPointTags[idx]
            << QString("0x%1 高=0x%2 低=0x%3")
               .arg(a, 4, 16, QChar('0'))
               .arg(addrHi & 0xFFFF, 4, 16, QChar('0'))
               .arg(addrLo & 0xFFFF, 4, 16, QChar('0'));
    if (modbusLive()) {
        // 高字 + 低字 = 一次操作 → 汇总成一条审计。
        // 高低字必须成对下发，被事务锁挡住时宁可整组不发（半对地址会配错点）。
        const QString bid = beginBatch(QStringLiteral("参数"), QString("测点%1 地址配对").arg(kPointTags[idx]),
                                       QString("0x06 reg=0x%1~0x%2")
                                           .arg(a, 4, 16, QChar('0')).arg(a + 1, 4, 16, QChar('0')),
                                       QString("hi=0x%1 lo=0x%2")
                                           .arg(addrHi & 0xFFFF, 4, 16, QChar('0'))
                                           .arg(addrLo & 0xFFFF, 4, 16, QChar('0')), 2,
                                       QStringLiteral("modbus"), /*exclusive=*/true);
        if (bid.isEmpty()) return;
        doWriteParam(a,     quint16(addrHi & 0xFFFF), QString("%1 地址高").arg(kPointTags[idx]));
        doWriteParam(a + 1, quint16(addrLo & 0xFFFF), QString("%1 地址低").arg(kPointTags[idx]));
        endBatch();
    }
    emit operationLogged(QString("测点%1 地址配对").arg(kPointTags[idx]));
}

// 开入边沿检测（柜内操作 / 人体感应上升沿）
// ★ 第二轮审计 K12 / R2-F-14（2026-12-12）：**已实现**，见 applyInfoBlock() 末尾那段。
//   原文记录的历史：这里原来有一个 checkOperationEdges()，但唯一调用点在 mock tick 里、
//   还被一个恒为 true 的开关挡着，从来没跑过一次 —— 所以是"写了等于没写"。
//   现在按真数据在 applyInfoBlock() 里检测：保存上一有效块的 8 个位（7 路开入 + 人体），
//   只有 m_prevInputsValid 为真时 0→1 才算真实上升沿；断链（markUnknown）会作废基线，
//   恢复后第一帧只重建基线不触发。一帧内多个位同时上升合并成**一次**操作（一段录像）。
