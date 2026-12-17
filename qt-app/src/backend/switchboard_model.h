#pragma once
// ============================================================
// 开关柜状态数据模型（一次图 + 装置状态 + 控制下发）
// ------------------------------------------------------------
// - Mock 定时器驱动；真机由 ModbusManager 按点表填充，字段不变即可无缝切换
// - 所有控制槽都对应点表里的线圈或寄存器，无点表之外的下发目标
// - 下发闭环：认证 → 组批 → 串行下发 → 回执 → 3.5s 回读 → 审计 → 录像
// ============================================================

#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <QVariantList>
#include <QMap>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QDateTime>

#include "auditlog.h"        // auditOp() 的参数用到 AuditLog::Result
#include "info_parse.h"      // ★ K11：arclight::rawToMw / rawInRange（弧光量纲收口）
#include "listing_state.h"   // ★ K07：挂牌/禁止合闸的三态判据（纯逻辑，可单测）
#include "point_table.h"
#include "write_state.h"     // ★ G-101：闭环状态判定（纯逻辑，可单测）
#include "write_txn.h"       // ★ G-031：下发闭环状态容器（Pending / BatchAgg / WriteTxnState）

class ModbusManager;
struct InfoSnapshot;

// ============================================================
// 2) 开关柜状态数据模型（一次图 + 装置状态 + 控制下发）
//    - 现在由 Mock 定时器驱动；真机由 ModbusManager 按点表填充，字段不变即可无缝切换
//    - 所有控制槽都对应点表里的线圈或寄存器，无点表之外的下发目标
//    ★ 下发闭环（2026-10-27）：
//      真机模式下，控制槽不再"改本地变量当成功"，而是
//        发帧(0x05/0x06) → 等 writeResult 回执 → 有状态位的再等一次回读确认
//      → 成功后由回读值刷新 UI；失败(超时/异常码/断链)则 UI 不动 + controlFeedback 提示。
//      Mock 模式（DDCJ_MODBUS=none）保留原"立即生效"行为，便于无硬件演示。
// ============================================================
class SwitchBoardModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap deviceStatus READ deviceStatus NOTIFY deviceStatusChanged)
    Q_PROPERTY(QVariantList tempPoints  READ tempPoints  NOTIFY tempPointsChanged)
    Q_PROPERTY(QVariantMap primaryDiagram READ primaryDiagram NOTIFY primaryDiagramChanged)
    Q_PROPERTY(QVariantMap control      READ control      NOTIFY controlChanged)
    Q_PROPERTY(int  sensor2Type  READ sensor2Type  NOTIFY controlChanged)
    Q_PROPERTY(int  adminCode    READ adminCode    NOTIFY controlChanged)
    Q_PROPERTY(int  backlightMin READ backlightMin NOTIFY controlChanged)
    Q_PROPERTY(bool controlEnabled READ controlEnabled NOTIFY controlChanged)
    // ★ 第二轮审计 K05（2026-12-12）：所有写控件的**唯一**门控。
    //   原实现各页各判 `controlEnabled`（初值 true、markUnknown 不清它），
    //   断链/配置区未读/0x0037 未读时按钮仍可点、仍能下发。这里把四个条件
    //   （comm && dataFresh && enabledKnown && enabled）收在一个属性里，
    //   QML 只读它，不再各处自己拼。
    Q_PROPERTY(bool controlReady  READ controlReady  NOTIFY controlChanged)
    // ★ 第二轮审计 K13（2026-12-12）：当前状态是"已知"还是"未知"。
    //   未知时 QML 必须显示未知态（灰/--/来源不明），不能把 false 当确定值。
    Q_PROPERTY(bool stateKnown    READ stateKnown    NOTIFY deviceStatusChanged)
    // 0x0104 是**合并态**（点表 V1.1 缺口 Q8）：3 = "禁止合闸有人操作"，但没说清是哪一个。
    // true = 屏上确实读到"有人操作"，但屏侧无法确定是「禁止合闸」还是「挂牌」。
    // 界面此时必须提示"来源不明，请现场确认"，且解除类操作要二次确认——否则会下发
    // 一个取消错目标的指令（把"牌还挂着"误当成"已解除"），这是安全事故级别的歧义。
    Q_PROPERTY(bool listingUnknown READ listingUnknown NOTIFY controlChanged)
    // ★ 第二轮审计 K07（2026-12-12）：安全页要的三态/五态判据，直接由后端算好给 QML。
    //   原文缺陷：安全页只看 `ctl.listed / ctl.noClose` 两个布尔，于是
    //     · 外部机械挂牌（0x0104=3 而本机掩码为空）显示成"未挂牌"，还引导再挂一次；
    //     · 线圈 13 无回读位，上电默认 false 就显示"已解除"（那是没下发过，不是柜内已解除）；
    //     · `listingUnknown` 只有一次图在用、`noCloseVerified` 从来没人读。
    //   判据本体在 listing_state.h（纯逻辑、可单测）；这里只把结论暴露给界面，
    //   避免 QML 里再拼一遍条件 —— 拼一遍就多一处可能与后端不一致的地方。
    //   取值见 listing_state.h 的枚举（0=Unknown 1=NotListed 2=Listed 3=SourceUnknown 4=NotVerified）。
    Q_PROPERTY(int  listedState   READ listedStateInt   NOTIFY controlChanged)
    Q_PROPERTY(QString listedStateText READ listedStateText NOTIFY controlChanged)
    Q_PROPERTY(int  noCloseState  READ noCloseStateInt  NOTIFY controlChanged)
    Q_PROPERTY(QString noCloseStateText READ noCloseStateText NOTIFY controlChanged)
    Q_PROPERTY(bool humanPresent READ humanPresent NOTIFY deviceStatusChanged)
    Q_PROPERTY(int videoSelect READ videoSelect NOTIFY deviceStatusChanged) // 0=双路 1/2=单路
    Q_PROPERTY(QVariantMap displayPageMap READ displayPageMap NOTIFY displayControlChanged)
    Q_PROPERTY(QString boardClock READ boardClock NOTIFY deviceStatusChanged)
    Q_PROPERTY(QString softVer    READ softVer    NOTIFY controlChanged)
public:
    explicit SwitchBoardModel(QObject* parent = nullptr);
    QVariantMap deviceStatus()  const { return m_deviceStatus; }
    QVariantList tempPoints()   const { return m_tempPoints; }
    QVariantMap primaryDiagram() const { return m_primaryDiagram; }
    QVariantMap control()       const { return m_control; }
    int  sensor2Type()    const { return m_control["sensor2Type"].toInt(); }
    int  adminCode()      const { return m_control["adminCode"].toInt(); }
    int  backlightMin()   const { return m_control["backlightMin"].toInt(); }
    bool controlEnabled() const { return m_control["controlEnabled"].toBool(); }
    // ★ K05：四个条件缺一不可（见 write_state::controlReady 的说明）。
    //   dataFresh 用 modbusDataFresh()（看数据年龄），不再只看"配置了数据源"。
    //   ★ 演示模式（DDCJ_MODBUS=none）没有链路，四个条件天然不成立 ——
    //   但演示模式的写是"改本地状态"，与真实下发无关，不能一起锁死。
    //   所以 mock 下返回 true（与改动前行为一致），只有真机才 fail-closed。
    bool controlReady() const {
        if (!m_modbusSource) return true;
        return write_state::controlReady(
            m_deviceStatus.value(QStringLiteral("comm")).toBool(),
            modbusDataFresh(),
            m_control.value(QStringLiteral("enabledKnown")).toBool(),
            m_control.value(QStringLiteral("controlEnabled")).toBool());
    }
    // ★ K13：未知态判据（链路 + 数据年龄）。
    bool stateKnown() const { return m_deviceStatus.value(QStringLiteral("stateKnown")).toBool(); }
    bool listingUnknown() const { return m_listingUnknown; }
    // ★ K07：安全页的三态/五态。pendingConfirm 由"在途的挂牌/禁止合闸请求"决定
    //   （m_txn.m_awaitAck / m_pending 里是否有对应 ctrl 的帧）。
    listing_state::Listed  listedState() const;
    listing_state::NoClose noCloseState() const;
    int     listedStateInt()  const { return int(listedState()); }
    int     noCloseStateInt() const { return int(noCloseState()); }
    QString listedStateText() const {
        return listing_state::listedChipText(listedState());
    }
    QString noCloseStateText() const {
        return listing_state::noCloseChipText(noCloseState());
    }
    bool humanPresent()   const { return m_deviceStatus["pHuman"].toBool(); }
    int videoSelect() const { return m_videoSelect; }
    QVariantMap displayPageMap() const { return m_displayPageMap; }
    Q_INVOKABLE bool setDisplayPageMap(const QVariantMap& map);
    // ★ G-004（2026-12-09）：数据年龄判据 —— 只有 m_modbusSource 且最近一次 infoBlock
    //   距今 ≤ kCommFreshMs 才算"现在有真数据"。取代原 st.contains("pdAA_amp")
    //   （键一旦写入就恒存在，断链后照样判真，是审计定位的根因）。
    bool modbusDataFresh() const;
    QString boardClock()  const { return m_deviceStatus["boardClock"].toString(); }
    QString softVer()     const { return m_control["softVer"].toString(); }
    // ★ G-106（2026-12-10）：屏时钟校准 —— 用主板 NOW_YEAR~（0x012D）回读周期性比对屏本地墙钟。
    //   屏侧没有 RTC、也没有 NTP，审计里"谁在什么时候动了什么"的时间维度全靠这条链路。
    //   纯逻辑函数（board - local 的秒差，正 = 主板快 / 屏慢），单测直接调用。
    //   放在头里 inline：测试工程不链接 switchboard_model.cpp（依赖 Modbus/Audit 实现）。
    static qint64 clockSkewSeconds(const QDateTime& board, const QDateTime& local)
    {
        if (!board.isValid() || !local.isValid()) return 0;
        return local.secsTo(board);
    }
    // 偏差告警门限：超过即尝试校准，校不了就 qWarning + deviceStatus 上屏。
    static constexpr qint64 kClockSkewWarnSec = 120;
    // 主板时间与本机相差超过这个跨度即视为"主板时钟本身不可信"
    // （RK-04：主板 DS1302 读区曾停在 2023）——此时只告警，绝不拿它改系统时间。
    static constexpr qint64 kClockSkewTrustSec = 7 * 24 * 3600;
    // 弧光告警值 0x0017（配置区还没读到时给点表默认 500 —— 只用于画满刻度，不作为下发值）
    // 弧光告警阈值（0x0017 默认 500）。
    // ★ 第二轮审计 K11（2026-12-12）：点表口径是 **raw 0~1024**，而界面与
    //   ArcProtect 页的趋势/柱条都按物理量 mW/cm² 展示。原来的调用点
    //   （app_core 的 setArcValues）直接把 raw 500 当成 500 mW/cm² 传下去，
    //   于是"强度 1.20 / 阈值 500" —— 趋势线永远贴地、参数页单位也对不上。
    //   这里保留 raw 口径（写点表要用），另给一个只读的物理量给界面用。
    int     fireAlarmValue() const {
        const int raw = int(m_cfg.size()) > PT::FIRE_ALM ? int(m_cfg.at(PT::FIRE_ALM)) : 500;
        return arclight::rawInRange(raw) ? raw : 500;
    }
    double  fireAlarmMw() const { return arclight::rawToMw(fireAlarmValue()); }

    Q_INVOKABLE bool verifyPassword(const QString& pwd);   // 与 0x0039 ADMIN_CODE 比对
    // ★ G-030（2026-12-09）：带失败计数/锁定的密码认证；返回空串 = 通过，否则是给用户看的原因。
    //   QML 应直接用这个（verifyPassword 只是它的 bool 兼容壳）。
    Q_INVOKABLE QString passwordCheckDetailed(const QString& pwd);

    void attachModbus(ModbusManager* mgr);                 // 下发通道（AppCore 装配时注入）
    void attachAudit(AuditLog* audit);                     // 操作审计落盘（AppCore 装配时注入）
    void clearAuthSnapshot() { m_auth.clear(); }
    // K16：m_auth 仍是随 Pending 异步带走的快照；格式 method|name|role。
    // 审计落盘时拆开，user 保留姓名，auth 仍为稳定方法名，角色写入 reason。
    void setAuthContext(const QString& auth) { m_auth = auth; }
    void setAuthContext(const QString& method, const QString& name, const QString& role) {
        m_auth = role.isEmpty() ? method : method + QLatin1Char('|') + name + QLatin1Char('|') + role;
    }
    static void splitAuthSnapshot(const QString& snapshot, QString* method, QString* user, QString* role) {
        const QStringList parts = snapshot.split(QLatin1Char('|'));
        if (method) *method = parts.value(0);
        if (user) *user = parts.value(1);
        if (role) *role = parts.value(2);
    }
    // 让 AppCore 也能推一条顶部提示（导出审计文件这类不在本类职责内的动作要用）
    void notify(const QString& text, bool ok) { feedback(text, ok); }
    // 参数设置页"保存"：批量写配置区寄存器（0x06 逐项），记一条"参数"类审计
    // 返回值（审计修复 A2）：>0 = 真正入队的帧数；0 = 一帧未入队（校验/白名单/控制不可用/被锁）；
    // -1 = 零帧但全部项与主板当前值一致（无需变更，非失败）。调用方据此决定是否报成功。
    Q_INVOKABLE int applyParamBatch(const QVariantList& items);

public slots:
    void tick();                       // Mock: 定时刷新模拟数据（Modbus 模式下不造数）
    void setComm(bool ok);
    // ★ G-012（2026-12-09）：审计库健康状态（独立于通信）。
    //   审计降级 = 操作记录落不了库，必须在顶栏与自检页持续可见；
    //   刻意不放进 markUnknown() —— 断链只说明通信未知，不代表审计也坏了。
    void setAuditHealth(bool ok, const QString& why);
    void setModbusSource(bool on) { m_modbusSource = on; }
    bool modbusSource() const { return m_modbusSource; }   // 真机寄存器驱动（false = 演示模式）
    // 真机模式启动时调用一次：一帧都还没读到 → 把演示初值全部转成"未知/未接"。
    // 断链时界面若继续显示"合闸 · 带电 · 在线"，那是往最危险的方向默认（人看了就不查了）。
    void markUnknown();
    // ★ G-004（2026-12-09）：运行期断链回退"未知态"的周期检查。由 AppCore 2 s 轮询
    //   开头调用：数据年龄超过 kCommFreshMs 即 markUnknown（已是未知态则不重复刷）。
    void checkCommFreshness();
    // 寄存器块 → UI 字段（字段名与 Mock 完全一致，QML 一行不用改）
    void applyInfoBlock(const QVector<quint16>& regs);    // 0x0100 起 48 字
    // ★ G-102（2026-12-09）：四个大属性的唯一发射入口 —— 旧值浅比较，仅变化时发
    //   NOTIFY。温度稳定时 500 ms 一轮不再全量刷新所有 QML 绑定（NOTIFY 语义本就允许
    //   "只在变化时发"）。首次（m_sigPrimed=false）仍无条件发，与旧行为一致。
    //   所有改这四个属性并需要通知的路径（applyInfoBlock / markUnknown / setComm /
    //   setAuditHealth / Mock tick / 各操作槽）统一走这里，缓存天然与已发通知同步。
    void emitStateIfDirty();
    // applyInfoBlock 的分段（2026-11-02 拆分；执行顺序与副作用保持原样）
    void applyInputsAndDiagram(const InfoSnapshot& snap);
    void applyAlarmsAndRelays(const InfoSnapshot& snap);
    void applyListingState(const InfoSnapshot& snap);
    void applyPeripherals(const InfoSnapshot& snap);
    void applyMeasurements(const InfoSnapshot& snap);
    void applyTempPoints(const InfoSnapshot& snap);
    void applyBoardClock(const InfoSnapshot& snap);
    void applyDisplayControls(const InfoSnapshot& snap);
    void applyConfigBlock(const QVector<quint16>& regs);  // 0x0000 起 60 字
    void setTempName(int id, const QString& name); // 部位名（屏侧本地，点表无寄存器）

    // ===== 操作类（风险等级不同：前三个为高风险，需人脸/密码认证后执行） =====
    void remoteTrip();                 // 遥控分闸（★点表暂无下发目标，待主板侧确认扩展，先保留）
    void deviceReset();                // 装置复归（线圈 7）
    void setNoClose(bool on);          // 禁止合闸 投入/解除（线圈 13）★高风险
    void setListing(bool on);          // 挂牌 / 摘牌（线圈 14）★高风险
    void runSelfCheck();               // 带电检测自检（线圈 11）★高风险

    // ===== 手动控制（线圈 1~5；加热1/2 排风 除湿 仅手动模式下生效） =====
    void setManualOutput(int idx, bool on);
    void setAutoMode(int idx, bool autoOn);   // 0x0018：0加热1 1加热2 2除湿 3排风
    void setControlInterface(bool on);        // 0x0037 控制界面开关
    void clearEventLog();                     // 线圈 8
    void clearOperationLog();                 // 线圈 9

    // ===== 设置类（下发到配置区寄存器） =====
    void syncTimeToBoard();                   // 写 0x000D~0x0012（本板无 RTC 电池，开机对时）
    void voiceCommand(int cmd);               // 0x0036：0静音1开音2音量-3音量+4唤醒5退出6允许7禁止
    void setBacklightMin(int minutes);        // 0x0038
    void setSensor2Type(int type);            // 0x0019（决定弧光/烟感/机械特性页显隐）
    void setAdminCode(int code);              // 0x0039
    void pairWirelessPoint(int idx, int addrHi, int addrLo); // 0x001E~0x0035

    // 写回执（由 AppCore 从 ModbusManager::writeResult 转发进来）
    //   exceptionCode: -=未定义 / >=0 Modbus 异常码(0x02 非法地址 0x03 非法数据值) /
    //                  -1 链路类失败(看 why) / -2 数据源未启用
    void onWriteResult(bool ok, quint16 addr, quint16 val, bool isCoil,
                       int exceptionCode = -1, const QString& why = QString());
signals:
    void deviceStatusChanged();
    void tempPointsChanged();
    void primaryDiagramChanged();
    void controlChanged();
    void displayControlChanged();
    void displayNavigation(const QString& section); // 仅已配置的有效页面码
    void displayNotice(const QString& text);        // 未配置/无效指令，不跳默认页
    void displayVideoSelected(int channel);        // 1/2，3 秒去重后
    // 配置区(0x0000 起 60 字)每次读全 → 交给 SubsystemModel 按判据回填设置页真值
    // （门控在接收端 SubsystemModel::syncSettingsFromConfig，发送端不拦）
    void configApplied(const QVector<quint16>& cfg);
    // 下发回执 → QML 顶部提示条（ok=true 成功/已下发，false 失败）
    void controlFeedback(const QString& text, bool ok);
    // 柜内/本机操作事件（需求「操作过程录像」触发源）：
    //   遥控分闸/装置复归/开入跳变/人体感应检出 → 联动 IPC 录像
    void operationOccurred(const QString& reason);
    // 告警上升沿（需求「告警短录」触发源）：
    //   2026-10-30 之前这条链**根本没接**，startEventRecord 只有"操作"一个入口，
    //   所以"告警 → 前3s+后5s 短录"一直没实现。这里只报"哪一类"，不编具体数值。
    void alarmRaised(const QString& what);
    // 主板→屏 页面跳转指令（0x0127 DISPLAY_CONTROL1）
    void operationLogged(const QString& text);
    // 清记录类命令（线圈 8/9）已下发 → 通知屏侧把对应列表清掉。
    // ★ 必须有这一步：线圈 8/9 是瞬时命令，主板那边清了，但屏上那份列表是
    //   屏侧自己攒的，不跟着清 → 用户点完"清除"什么变化都看不到，
    //   这就是 2026-10-28 反馈"按了好像没清除"的直接原因。
    //   type: 0 = 告警事件（0x0200 区），1 = 操作记录（0x0D00 区）
    void logsCleared(int type);
    // ★ K06：参数批次到终态。failed=true 表示这一批没成（拒写/超时/部分失败）——
    //   门面据此**强制**用主板真值刷新参数页，否则用户请求值会一直冒充真值。
    void paramBatchSettled(bool failed);
private:
    // ---- 下发闭环内部 ----
    bool modbusLive() const;          // 真数据源 + 通道可用
public:
    // ★ K06：是否还有在途的参数批次（给 SubsystemModel 的刷新时机判据用）。
    //   口径：当前批次属于"参数"类且尚未 flushBatch，或事务锁被参数批次持有。
    bool paramBatchPending() const;
private:
    void feedback(const QString& text, bool ok);   // 回执统一出口：落日志 + 发信号
    void expirePending();             // 超时未回读 → 判"已应答但未生效"

    // ---- 操作审计 ----

    // 只有"终态"才落一条：一次点击如果先 ack 再 ok，写两条会让追溯时误判成操作了两次。
    void auditOp(const QString& category, const QString& action,
                 quint16 addr, bool isCoil, quint16 val,
                 AuditLog::Result result, const QString& reason = QString(),
                 const QString& src = QStringLiteral("ui"),
                 const QString& auth = QString(), bool secret = false);
    // 不按地址、直接给 target 文本（批量汇总时用）
    void auditRaw(const QString& category, const QString& action,
                  const QString& target, const QString& val,
                  AuditLog::Result result, const QString& reason,
                  const QString& src, const QString& auth);
    static QString targetText(quint16 addr, bool isCoil);

    // ---- 批量下发聚合 ----
    // 对时是 6 帧、参数保存是十几帧。逐帧落审计会让"按一次按钮"在记录里变成十几条，
    // 追溯时看着像按了十几次 —— 违反"一条操作只落一条"。所以帧级结果先攒着，
    // 全部到终态后再汇总成一条（结果取最坏的那一帧，失败明细进 reason）。
    // ★ G-031（2026-12-10）：BatchAgg / Pending / 批次 / 事务锁这些**状态容器**
    //   已抽到 write_txn.h（WriteTxnState）。下发、回读、审计方法仍在本类 ——
    //   它们要读 ModbusManager / AuditLog 并 emit QML 信号，本阶段不搬。
    WriteTxnState m_txn;
    // 超时兜底同时要清 m_curBatch 并 flush 死批次（2026-12-09 G-003 修复）。
    // 超时兜底窗口，默认 30 秒。
    // ★ 允许被 DDCJ_TXN_LOCK_MS 覆盖，只为自检能验「超时放行」这条分支：
    //   它是最难自然触发的一条（要求批次里有帧漏了终态），真等 30 秒既慢又难凑。
    static int txnLockMs();
    bool txnLocked();                          // 非 const：超时路径要把锁作废
    QString beginBatch(const QString& cat, const QString& label, const QString& target,
                       const QString& val, int total, const QString& src,
                       bool exclusive = false);
    void endBatch() { m_txn.m_curBatch.clear(); }
    void flushBatch(const QString& id);
    // 某一帧到达终态 → 落审计（无批次）或并入批次（有批次）
    void auditSettle(const Pending& p, AuditLog::Result r, const QString& reason);
    void refreshTempPointsFromMock();
    bool         m_modbusSource = false;   // true = 数据来自寄存器块，tick 不造数
    // ★ G-004（2026-12-09）：最后一次收到有效 infoBlock 的时刻（ms）。
    //   "数据年龄"是断链/超龄的唯一判据（键存在 ≠ 数据新鲜）。
    qint64       m_lastInfoAt = 0;
    // ★ 第二轮审计 K12（2026-12-12）：开入/人体上升沿检测的基线状态。
    //   m_prevInputsValid=false 时（首帧 / 断链后第一帧）只建立基线、不触发 ——
    //   这是原文"断链恢复不得把未知→1 当作真实操作"的落点。
    QVector<int> m_prevInputs;        // 7 路开入 + 人体位 = 8 项
    bool         m_prevInputsValid = false;
    // 去抖：连续几帧为 1 才算稳定上升沿（信息区 500ms 轮询 → 2 帧 ≈ 1 秒）
    static constexpr int kEdgeDebounceFrames = 2;
    QVector<int> m_edgeStreak = QVector<int>(8, 0);
    static constexpr int kCommFreshMs = 3000;   // 数据新鲜窗口；超过即视为断链/超龄
    // ★ G-048（2026-12-09）：开机校时（settimeofday）失败退避状态。
    //   无 RTC 时每次 infoBlock（500ms 一轮）都会走到校时分支；非 root 等持续失败
    //   场景下原实现每 500ms 打一次系统调用且失败静默。现在按 500ms→5s→30s→300s
    //   指数退避，失败原因（errno/strerror）首次与变化时告警，成功清零。
    //   timeSyncError 暴露给 deviceStatus（自检页可读："校不了"与"时间有偏差"是两回事）。
    int          m_timeSyncFails = 0;
    qint64       m_timeSyncRetryAtMs = 0;
    QString      m_timeSyncLastErr;
    // ★ G-106（2026-12-10）：屏时钟偏差（board - local，秒；超门限时上屏 + 进审计 reason）。
    //   周期比对（30s 一次，避免 500ms 轮询里反复做系统调用/写表）；
    //   从未比对过时 clockSkewSec=0 且 clockSkewNote 为空 —— "不知道"不能伪装成"已对齐"，
    //   所以只有真正读到过主板时钟才会写这两个键。
    void         checkClockSkew(const InfoSnapshot& s);
    static constexpr qint64 kClockSkewCheckMs = 30 * 1000;
    qint64       m_clockSkewSec = 0;
    qint64       m_lastSkewCheckMs = 0;
    bool         m_skewWarned = false;     // 同一偏差只告警一次，避免日志刷屏
    bool         m_alarmPrev    = false;   // 上一轮的告警合成位（做上升沿检测）
    ModbusManager* m_mgr = nullptr;        // 下发通道（Mock 模式下为空/未启用）
    AuditLog*      m_audit = nullptr;      // 审计落盘（为空则只上屏不落库）
    QString        m_auth;                 // 当前认证方式（随 Pending 带走）
    // 屏侧对「有人操作」的认知位掩码：bit0=禁止合闸(线圈13)、bit1=挂牌(线圈14)。
    // ★ 这是 Q8 的过渡方案：0x0104 只告诉我们"有人操作"，是谁必须屏侧自己记。
    //   上电时掩码为 0 而 0x0104 已是 3 → 说明是外部造成的，屏侧不知道是谁 → m_listingUnknown。
    quint8  m_ctrlMask = 0;
    bool    m_listingUnknown = false;
    // "来源不明"的宽限起点：挂牌/禁止合闸刚下发、主板还没更新 0x0104 的那一瞬间，
    // 掩码为空而值仍是 3，会误判来源不明 → 界面闪一下红字。
    // 要求持续 1.2s 才置位（轮询 500ms，至少连读 2 次），避开下发与轮询的竞态。
    qint64  m_unkSince = 0;
    // ★ G-031（2026-12-10）：Pending 定义已搬到 write_txn.h（与 WriteTxnState 一起）。
    //   这里不再保留 m_pending / m_awaitAck / m_pendTimer 三个成员，统一走 m_txn.*。
    // 最近一次回读的寄存器块（0x0100 起 48 字 / 0x0000 起 60 字）——回读确认的唯一依据
    QVector<quint16> m_info, m_cfg;
    // ★ G-030（2026-12-09）：密码防爆破状态（5 次失败锁 60s；落盘防重启绕过）。
    int    m_pwdFail = 0;
    qint64 m_pwdLockUntilMs = 0;   // ms epoch，仅用于落盘；0 = 未锁定
    qint64 m_pwdLockMonoMs = 0;    // K39：运行期单调截止时间，校时不影响倒计时
    void persistPwdSecurity() const;   // 把上面两项写回 data/settings.ini
    // ★ G-123（2026-12-09）：高风险写槽的一次性认证令牌校验；false = 未经认证，已拒绝。
    bool requireAuthForHighRisk(const QString& action);
    quint16 readbackValue(quint16 addr) const;
    // ★ G-046（2026-12-09）：无线测点部位名（屏侧本地配置，<app>/data/temp_names.json）。
    //   与主板无关；文件缺失/损坏容错为空。
    void    loadTempNames();
    void    saveTempNames() const;
    // 信息区是否读到了该地址（区分"值是 0"与"没读到"）。
    bool    infoCovers(quint16 addr) const;
    // ★ 第二轮审计 K32（2026-12-12）：统一的"回读值已知"判据 —— 信息区与配置区
    //   共用。readbackValue() 在没读到时返回 0，那是"没有值"不是"值是 0"；
    //   原实现只有信息区有 infoCovers() 这道关，配置区只剩超时分支才查一次
    //   m_cfg.size()，于是"空配置 + expect 0"会立刻回读命中 → 假成功。
    bool    readbackKnown(quint16 addr) const;
    bool    readbackMatches(const Pending& p) const;
    // 返回 false = **一帧都没发**（事务锁拦 / 防连点 / 数据源未启用）。
    // ★ 控制槽必须看这个返回值再决定要不要记「操作记录 / 起录像」：
    //   原先无论发没发都 emit operationLogged + operationOccurred，
    //   于是被事务锁拦下的点击在事件页里显示"装置复归"、还触发了一段录像，
    //   而审计里同一次点击记的是「拦下」—— 屏上的记录和实际情况相反。
    bool    doWrite(quint16 addr, quint16 val, bool isCoil, const QString& label,
                    bool hasRb = false, quint16 rbAddr = 0, int rbBit = -1, quint16 rbExpect = 0,
                    bool quiet = false, const QString& ctrl = QString(),
                    const QString& key = QString(),
                    const QString& cat = QStringLiteral("控制"),
                    bool rbNotEqual = false, quint16 rbLeaveFrom = 0,
                    int rbSlack = 0, bool rbIdempotent = false);
    // 配置区单寄存器下发（有回读位、记「参数」类审计）——参数设置页与设置类槽都用它
    bool    doWriteParam(quint16 addr, quint16 val, const QString& label) {
        // 单值设置写入相同值是合法幂等写（值没变不代表未生效）→ 豁免基线门
        return doWrite(addr, val, false, label, /*hasRb=*/true, addr, -1, val,
                       /*quiet=*/false, QString(), QString(), QStringLiteral("参数"),
                       false, 0, 0, /*rbIdempotent=*/true);
    }
    double       m_wirelessAlm = 60.0;     // 0x0002 ÷10，配置区读回
    QVariantMap  m_deviceStatus;
    QVariantList m_tempPoints;
    QVariantMap  m_primaryDiagram;
    QVariantMap  m_control;      // 控制/设置类状态（0x0018/0x0019/0x0037/0x0038/0x0039 等镜像）
    // ★ G-102（2026-12-09）：四个大属性的旧值缓存（脏检查用），m_sigPrimed 为首次放行标志
    QVariantMap  m_lastDeviceStatus;
    QVariantList m_lastTempPoints;
    QVariantMap  m_lastPrimaryDiagram;
    QVariantMap  m_lastControl;
    bool         m_sigPrimed = false;
    // R2-F-29：显式页面映射 + 视频选择；命令边沿与 3 秒窗口双重去重。
    QVariantMap m_displayPageMap;
    quint16 m_prevDisplayPage = 0, m_prevDisplayVideo = 0;
    qint64 m_lastDisplayPageMs = 0, m_lastDisplayVideoMs = 0;
    int m_videoSelect = 0;
    int  m_humanPhase = 0;       // Mock 人体感应节拍（实装：周期性有人在柜前）
};
