# 核心模块职责与分工：AppCore 装配层

# AppCore 整体定位

`AppCore` = **整个后端的根聚合层、QML唯一入口、业务调度中心**

- 职责：实例化所有子模块、建立模块之间信号槽、对外暴露给QML调用、统一封装自检、审计、认证、熄屏唤醒、操作轨迹、导出、定时维护等能力
- 设计思想：**QML只负责渲染，所有阈值判断、业务规则、故障判定、底层查询全部放在AppCore/后端**；QML不写散落的if-else判等级，只根据后端返回的`level`上色展示
- 依赖关系：AppCore持有各个Manager/Model，**是单向持有，避免循环依赖**；模块之间通信优先走信号槽，而不是互相持有指针
- 给QML的暴露方式：`Q_PROPERTY`（只读模型指针） + `Q_INVOKABLE`（可调用方法） + signals（通知界面）

> 前置约定回顾：
>
> 1. 高风险操作：**认证分离**：页面调用 `requestAuth` → main.qml弹人脸/密码弹窗 → 认证通过回调 `executeAuth` 执行动作
> 2. 熄屏唤醒：任意触摸/按键触发 `notifyActivity()`，发出`activity()`信号，复位熄屏计时器（就是前面讲的EventFilter最终调用这个接口）
> 3. 自检：现场运维排障第一入口，替代SSH翻日志；分成7大检查组：通信、时间、存储、可写性、服务、视觉AI、视频IPC
> 4. 两套调试钩子，靠环境变量开关，生产环境零开销：`DDCJ_SELFTEST`自动全链路自检、`DDCJ_MEM_PROBE`内存泄漏探针

下面分【头文件声明】、【构造函数初始化&信号槽组网】、【各个核心方法】、【自检核心逻辑】、【startAll启动调度】逐段细致拆解

---

## 一、头文件 app_core.h 逐段解析

```Plain
#pragma once
// ============================================================
// 应用核心：聚合各层，注册给 QML
// ------------------------------------------------------------
// ★ 高风险操作统一走"认证 → 执行"：
//   页面 requestAuth(操作名, 动作码) → main.qml 弹人脸弹层 → 通过/密码兜底 → executeAuth(动作码)
// ★ 自检页的阈值判断集中在这里，QML 只负责上色。
// ============================================================
```

注释定义两大顶层架构约束：**认证解耦、逻辑后移**

```Plain
#include <QObject>
#include <QDateTime>
#include <QVariantMap>
#include <QVariantList>

// ★ Q_PROPERTY 的指针类型必须是**完整类型**：只前置声明时 moc 生成的元对象
//   会在运行期报 "Unable to handle unregistered datatype 'SwitchBoardModel*'"
//   （2026-11-02 拆文件时实测踩到，界面一片 TypeError）。
#include "switchboard_model.h"
#include "subsystem_model.h"
#include "modbus_manager.h"
#include "inference_manager.h"
#include "history_store.h"
#include "auditlog.h"
```

重点坑：Qt MOC 元对象系统限制 如果只是`class SwitchBoardModel;`前置声明，`Q_PROPERTY(SwitchBoardModel* model READ model CONSTANT)`编译能过，**运行时QML访问直接报错**。MOC生成元信息需要看到类完整定义，所以必须直接include头文件。

```Plain
class QTimer;
```

前置声明定时器，减少头文件依赖，只在cpp里include QTimer。

```Plain
class AppCore : public QObject {
    Q_OBJECT
    Q_PROPERTY(SwitchBoardModel*  model     READ model     CONSTANT)
    Q_PROPERTY(ModbusManager*     modbus    READ modbus    CONSTANT)
    Q_PROPERTY(InferenceManager*  inference READ inference CONSTANT)
    Q_PROPERTY(SubsystemModel*    subsys    READ subsys    CONSTANT)
    Q_PROPERTY(HistoryStore*      history   READ history   CONSTANT)
    Q_PROPERTY(AuditLog*          audit     READ audit     CONSTANT)
```

`Q_PROPERTY + CONSTANT`：

- 暴露各个模型指针给QML直接访问，只读，不会变更（AppCore构造时一次性new出来，生命周期跟随AppCore）
- QML写法示例：`appCore.model.xxx`，直接访问模型内部属性、信号
- 好处：不需要把所有模型的API全部再包装一层到AppCore；模型内部自己维护自己的属性变更通知（notify信号）

```Plain
public:
    explicit AppCore(QObject* parent = nullptr);
    SwitchBoardModel*  model()     const { return m_model; }
    ModbusManager*     modbus()    const { return m_modbus; }
    InferenceManager*  inference() const { return m_inference; }
    SubsystemModel*    subsys()    const { return m_subsys; }
    HistoryStore*      history()   const { return m_history; }
    AuditLog*          audit()     const { return m_audit; }
```

getter，简单内联返回成员指针，给Q_PROPERTY用。

```Plain
public slots:
    void startAll();
    // 认证通过后执行（由 main.qml 调用）。authMethod 只用于审计留痕（face / password）
    void executeAuth(const QString& action, const QString& authMethod = QString());
    void notifyActivity();                 // 任意触摸/按键 → 复位熄屏计时
```

`public slots`：可以被QML直接调用的槽函数

1. `startAll()`：启动所有后台轮询、推理、modbus、定时任务
2. `executeAuth`：**认证流程的回调入口**，人脸/密码校验通过之后，QML调用这个函数执行高危动作（挂牌、摘牌、远程分闸等），`authMethod`用来记录是人脸还是密码，写入审计日志
3. `notifyActivity()`：前面`ActivityFilter`事件过滤器抓到触摸/按键后，最终调用这个，发出`activity()`信号，重置熄屏倒计时

```Plain
public:
    // 审计库统计（界面"操作记录"页用）：条数 / 占用 / 保留策略 / 最早最晚
    Q_INVOKABLE QVariantMap auditStats() const;
    // 导出审计 CSV（界面按钮用）。成功会推一条顶部提示带路径，失败也推一条说明原因
    Q_INVOKABLE bool auditExportAsync(const QString& fromIso, const QString& toIso);
    Q_INVOKABLE QString exportAudit(const QString& fromIso = QString(),
                                    const QString& toIso = QString());
    // 手动触发一次保留策略（时间 + 体积双闸）。也由 6 小时定时器自动调
    Q_INVOKABLE int maintainAudit();
    // 清空屏侧审计库（DELETE + VACUUM），返回删掉的条数。
    // 只用于交付前清掉测试/演示数据；日常保留由 maintain 自动管，不需要人动手。
    Q_INVOKABLE int clearAudit();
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
```

`Q_INVOKABLE`：QML可调用的普通函数，无返回限制

- `auditStats`：审计库统计信息，界面展示条数、占用大小、时间范围
- `auditExportAsync`：界面「导出」按钮实际调用的异步导出入口（**必须 `Q_INVOKABLE`**，否则 QML 调不到导致按钮失效），后台线程写 CSV，完成后回主线程提示并登记台账（`audit/export` 递归扫描）
- `exportAudit`：同步版按时间段导出审计CSV，返回文件路径；同时注册文件到文件管理列表
- `maintainAudit`：审计库双闸清理：**时间上限 + 体积上限，哪个先满足就清理旧数据**，6小时自动跑，也支持手动按钮触发
- `clearAudit`：交付前清空测试审计数据，VACUUM收缩sqlite文件，**生产业务不能随便点**
- `selfCheck`：整机自检，返回结构化检查条目，`logIt=true`才输出日志（手动点击重新检测；自动刷新不打日志，避免日志爆炸）
- `opTraces`：操作全链路轨迹，审计只存最终结果，轨迹记录中间过程耗时，用来排查下发超时、卡住、锁冲突问题

```Plain
signals:
    void requestFaceAuth(const QString& operation, const QString& action);
    void requestOpenSection(const QString& section);
    void activity();                       // 任意触摸/按键 → 复位熄屏计时
```

AppCore对外发出信号，给main.qml响应：

1. `requestFaceAuth`：页面发起高危操作，AppCore通知QML弹人脸认证弹窗
2. `requestOpenSection`：通知界面打开某个页面
3. `activity()`：有用户操作，熄屏计时器复位

```Plain
private:
    SwitchBoardModel*  m_model;
    ModbusManager*     m_modbus;
    InferenceManager*  m_inference;
    SubsystemModel*    m_subsys;
    HistoryStore*      m_history;
    AuditLog*          m_audit;
    QTimer*            m_auditTimer = nullptr;
    // 进程"活了多久"。装置可能几个月不重启，运行时长是判断"是不是刚崩过重启了"
    // 的唯一依据 —— 自检页上看到 3 分钟，就说明它崩过。
    QDateTime          m_born;
};
```

私有成员：

- 各个子模块指针，父对象是AppCore，自动回收
- `m_auditTimer`：6小时定时执行审计库自动清理
- `m_born`：进程启动时间戳，自检里用来判断是否刚重启/崩溃自启

---

## 二、AppCore构造函数（cpp）：初始化 + 信号槽组网

```Plain
AppCore::AppCore(QObject* parent) : QObject(parent) {
    m_born = QDateTime::currentDateTime();
    m_model     = new SwitchBoardModel(this);
    m_modbus    = new ModbusManager(this);
    m_inference = new InferenceManager(this);
    m_subsys    = new SubsystemModel(this);
```

记录启动时间，实例化所有核心模块，父对象设为this，Qt对象树自动管理内存，不用手动delete。

```Plain
// AI 检测的 1:N 比对：后台线程只出特征，查库回主线程做（SQLite 连接归属主线程）
    if (m_inference && m_subsys) {
        m_inference->setCompareHook([this](const QVariantList &emb) {
            return m_subsys->matchFace(emb);
        });
    }
```

**线程安全关键点：** RKNN推理在独立子线程，只负责提取人脸特征embedding；**SQLite人脸库只能主线程访问**，所以用回调hook，特征返回主线程，由SubsystemModel做人脸比对，子线程不碰数据库。

```Plain
m_history   = new HistoryStore(this);
    m_audit     = new AuditLog(this);
    // 审计库独立于历史测温库（ddcj_audit.db vs ddcj_history.db）：
    // 审计要能单独导出、单独备份，也不能因为历史库损坏被连累。
    m_audit->open();
    if (m_audit->ready()) {
        // 保留策略：时间 + 体积双闸（哪个先到算哪个）。
        // 实测单行 139 B，正常量级 730 天也只有几 MB；体积闸是给"异常量"兜底的。
        m_audit->maintain(AuditLog::kRetentionDays, AuditLog::kMaxBytes);
        m_model->attachAudit(m_audit);
        // 装置可能几个月不重启，只在启动时清一次等于没清 → 每 6 小时跑一次
        m_auditTimer = new QTimer(this);
        m_auditTimer->setInterval(6 * 3600 * 1000);
        QObject::connect(m_auditTimer, &QTimer::timeout, this, [this]() { maintainAudit(); });
        m_auditTimer->start();
    } else {
        qWarning() << "[审计] 库不可用，操作只上屏不落库:" << m_audit->lastError();
    }
```

审计库独立设计：和测温历史库分开，一个坏了不影响另一个；启动先执行一次清理，然后6小时定时自动清理。审计库挂了，界面还能操作，只是操作记录不落地，日志告警。 `attachAudit`：把审计实例注入SwitchBoardModel，下发操作时自动写审计日志。

```Plain
// 报表/历史导出要读真数据源，这里注入（同 attachAudit 的路子）。
    // SubsystemModel 不直接持有 SwitchBoardModel：提示走信号转出去，
    // 免得两个 model 互相依赖。
    m_subsys->attachHistory(m_history);
    QObject::connect(m_subsys, &SubsystemModel::userNotify, m_model,
                     [this](const QString& t, bool ok) { m_model->notify(t, ok); });
    // 清记录类命令（线圈 8/9）下发后，屏侧那张列表要跟着清 —— 否则用户
    // 点完"清除事件记录"界面纹丝不动，会以为按钮坏了（2026-10-28 反馈）。
    QObject::connect(m_model, &SwitchBoardModel::logsCleared,
                     m_subsys, &SubsystemModel::clearLocalEvents);
```

注入历史库给SubsystemModel； 通知转发：子系统的提示消息转发给model，弹出UI提示； 同步清除事件：主板清除事件记录的命令下发成功，屏侧本地事件列表同步清空，解决用户反馈“点清除没反应”的体验bug。

```Plain
QObject::connect(m_modbus, &ModbusManager::commLost, m_model, [this]() { m_model->setComm(false); });
    QObject::connect(m_modbus, &ModbusManager::commOk,   m_model, [this]() { m_model->setComm(true);  });
    // 寄存器块 → UI 字段（字段名与 Mock 一致，QML 不用改）
    QObject::connect(m_modbus, &ModbusManager::infoBlock,   m_model, &SwitchBoardModel::applyInfoBlock);
    QObject::connect(m_modbus, &ModbusManager::configBlock, m_model, &SwitchBoardModel::applyConfigBlock);
    // 记录区（0x0200 / 0x0D00）：读到整块就交给 SubsystemModel 存下来并按布局解。
    // 这里不做"有变化才更新"的比较 —— 10 秒一次的量，比什么都没省。
    QObject::connect(m_modbus, &ModbusManager::recordBlock, m_subsys, &SubsystemModel::applyRecordBlock);
    // 启用真数据源后，tick 必须停止造数（否则真值会被随机数覆盖）
    if (m_modbus->enabled()) m_model->setModbusSource(true);
```

Modbus链路状态同步给model； Modbus读到信息块、配置块，交给SwitchBoardModel解析刷新UI； 告警/操作记录区（0x0200、0x0D00）整块交给SubsystemModel解析存储； 真机模式关闭Mock随机造数，防止覆盖真实寄存器数据。

```Plain
// ---- 下发闭环（2026-10-27）----
    m_model->attachModbus(m_modbus);                     // 控制槽 → 0x05/0x06
    QObject::connect(m_modbus, &ModbusManager::writeResult,
                     m_model, &SwitchBoardModel::onWriteResult);   // 回执 → 待确认
    // 参数设置页"保存"：整批交给下发闭环（逐项 0x06 真下发 + 一条"参数"类审计）
    QObject::connect(m_subsys, &SubsystemModel::settingWriteBatch, m_model,
                     &SwitchBoardModel::applyParamBatch);
```

下发闭环：model持有modbus指针用来下发线圈/寄存器；modbus返回写回执，交给model处理状态（待确认、成功、失败）；批量参数保存，批量下发0x06，统一审计。

> 现行（2026-12-17 审计修复 A2）：`SubsystemModel` 通过 `attachSettingDispatch` 注入的同步回调把参数批次交给 `SwitchBoardModel::applyParamBatch` 并取回实际入队帧数（`settingWriteBatch` 信号仅保留兼容兜底）。只有入队帧数 > 0 才提示“N 项已下发/保存成功”；控制未就绪或白名单/只读校验提前拒绝时也构造 `Pending` 并 `auditSettle(Blocked)`，零帧入队不报成功；模块地址统一按只读跳过，不再组帧下发。

```Plain
// 操作过程录像：柜内/本机任一操作 → 两路柜内 IPC 同时起段
    QObject::connect(m_model, &SwitchBoardModel::operationOccurred, m_subsys,
                     [&](const QString& reason) {
        for (const auto& v : m_subsys->videoChannels())
            m_subsys->startEventRecord(v.toMap()["id"].toInt(), reason);
    });

    // 告警短录：告警上升沿 → 两路同录 8 秒（reason 含"告警"即按短录处理）
    QObject::connect(m_model, &SwitchBoardModel::alarmRaised, m_subsys,
                     [&](const QString& what) {
        for (const auto& v : m_subsys->videoChannels())
            m_subsys->startEventRecord(v.toMap()["id"].toInt(), what);
    });
```


````

事件录像触发：**操作发生、告警上升沿，自动启动两路IPC事件录像**，就是前面讲的gstreamer\+mp4mux录像，必须正常收尾才能写入moov。

```Plain Text
// 操作记录：控制类操作落到事件页（真机由 0x0D00 区轮询上送）
    QObject::connect(m_model, &SwitchBoardModel::operationLogged, m_subsys,
                     [&](const QString& text) {
        QVariantMap e;
        e["time"]  = QDateTime::currentDateTime().toString("MM-dd hh:mm:ss");
        e["type"]  = 1;    // 1 = 操作记录（0x0D00 区）
        e["text"]  = text;
        e["value"] = "";
        e["level"] = 0;
        m_subsys->addEvent(e);
    });
````

下发操作，本地生成一条操作事件，加到事件列表；真机是0x0D00主板记录区上送，这个是屏侧本地补充。

```Plain
// 只有 Mock 数据源才灌演示曲线：真机上灌 30 天假数据 = 让运维以为柜子
    // 真有这些记录（和"录像已存 eMMC"同一类问题）。
    m_history->setSeedDemo(!m_modbus->enabled());
    m_history->open();
```

Mock模式才生成历史曲线假数据；真机关闭，避免运维误判。

---


### DDCJ_SELFTEST 自动全链路自检块（环境变量开关）

```Plain
if (qEnvironmentVariableIsSet("DDCJ_SELFTEST")) {
        qInfo() << "[自检] DDCJ_SELFTEST 已启用：线圈(复位/挂牌/摘牌) + 对时 + 语音";
        struct Step { int ms; const char* what; };
        auto addTimer = [this](int ms, const char* what, std::function<void()> fn) {
            auto* t = new QTimer(this);
            QObject::connect(t, &QTimer::timeout, m_model, [this, what, fn]() {
                qInfo() << "[自检]" << what;
                fn();
            });
            t->setSingleShot(true); t->start(ms);
        };
        addTimer(6000,  "① 装置复归（线圈7）",   [this]{ m_model->deviceReset(); });
        addTimer(8000,  "⑥ 防连点：同栈连发两次装置复归（第二次应被拦）", [this]{
            // 两次调用之间没有事件循环，主站回执不可能已到达 →
            // 第二次必然在 m_awaitAck 里查到同目标在途，命中 Blocked 分支。
            // （用界面连点测不出来：Qt 把 400ms 内的第二次按下当双击吞掉，
            //   而主站超时只有 500ms，可用窗口太窄。）
            m_model->deviceReset();
            m_model->deviceReset();
        });
        addTimer(10000, "② 挂牌（线圈14）",     [this]{ m_model->setListing(true); });
        addTimer(16000, "③ 摘牌（线圈14=0）",   [this]{ m_model->setListing(false); });
        addTimer(22000, "④ 对时（0x000D~0x0012 六帧 0x06）", [this]{ m_model->syncTimeToBoard(); });
        addTimer(26000, "⑤ 语音：音量+（0x0036）", [this]{ m_model->voiceCommand(3); });
        // 参数保存：验证「批量配置写 + 一条汇总审计 + 未变更项跳过」
        addTimer(30000, "⑦ 参数保存（配置区批量 0x06）", [this]{ m_subsys->applySettings(); });
        // 导出：验证界面按钮背后那条路（返回路径要能拿到，且文件真的落地）
        addTimer(36000, "⑧ 导出审计 CSV", [this]{
            const QString p = exportAudit();
            qInfo() << "[自检] 导出结果:" << (p.isEmpty() ? QStringLiteral("失败") : p);
            // 按时间段导出（界面那个「近 7 天」下拉走的就是这条路）：
            // from 只给 yyyy-MM-dd，AuditLog 会自己补 00:00:00
            const QString from = QDate::currentDate().addDays(-7).toString("yyyy-MM-dd");
            const QString p2 = exportAudit(from, QString());
            qInfo() << "[自检] 近7天导出 from=" << from << "->"
                    << (p2.isEmpty() ? QStringLiteral("失败") : p2);
        });
        // 导出报表：这个按钮原来只往文件列表塞一条"18 KB"的假记录、
        // 点了什么都不发生。这一步验它现在真落盘、大小是真值。
        addTimer(37500, "⑧b 导出事件报表 CSV", [this]{
            const QString p = m_subsys->exportEvents(QStringLiteral("全部"));
            qInfo() << "[自检] 报表导出:" << (p.isEmpty() ? QStringLiteral("失败") : p)
                    << " 存在 =" << (!p.isEmpty() && QFile::exists(p))
                    << " 字节 =" << (p.isEmpty() ? 0 : QFileInfo(p).size());
        });
        // 保留策略（时间 + 体积双闸）手动跑一次，确认幂等不误删
        addTimer(39000, "⑨ 保留策略 maintain", [this]{
            qInfo() << "[自检] maintain 删除条数 =" << maintainAudit()
                    << " 现存 =" << (m_audit ? m_audit->count() : 0);
        });
        // 体积闸专项：把上限压到 24 KB（当前库会明显超过），
        // 必须只删最老记录 + VACUUM 缩文件，且不能把表删空
        addTimer(42000, "⑩ 体积硬闸（上限压到 24KB）", [this]{
            if (!m_audit) return;
            const qint64 b0 = m_audit->dbBytes();
            const int   n0 = m_audit->count();
            const int   del = m_audit->maintain(730, 24 * 1024);
            const QVariantMap st = m_audit->stats();
            qInfo() << "[自检] 体积闸: 前" << (b0 / 1024) << "KB/" << n0 << "条 → 删"
                    << del << "条 → 后" << (m_audit->dbBytes() / 1024) << "KB/"
                    << m_audit->count() << m_audit->count();
            qInfo() << "[自检] 剩余区间:" << st.value("oldest").toString()
                    << "~" << st.value("newest").toString();
        });
        // 清记录：这两步验的是 2026-10-28 用户反馈的"按了没清除"。
        // 判据两条：① 事件回读 0x0105 归 0（主板真清了）；
        //          ② 屏侧列表条数跟着变 0（界面看得见）。
        addTimer(44000, "⑪ 清除事件记录（线圈8，回读 0x0105 应变 0）", [this]{
            m_model->clearEventLog();
        });
        addTimer(47000, "⑫ 清除操作记录（线圈9，无回读位）", [this]{
            m_model->clearOperationLog();
        });
        addTimer(50000, "⑬ 屏侧记录列表剩余条数（应全为 0）", [this]{
            const QVariantList ev = m_subsys->events();
            int a = 0, o = 0;
            for (const QVariant& v : ev) {
                if (v.toMap().value("type").toInt() == 0) ++a; else ++o;
            }
            qInfo() << "[自检] 屏侧列表: 告警" << a << "条 / 操作" << o << "条";
        });

        // ---- 写冲突（多帧事务锁）：三条分支都得走到 ----
        // 之前只有代码没有场景验证，而这条路径的正常触发点恰恰是运维真会做的动作：
        // 「正在对时/存参数」时又去点挂牌。判据：
        //   ⑭ 必须被拦 —— 提示要说出是哪个操作在占、共几项，且审计落 blocked；
        //   ⑮ 必须放行 —— 批次到终态后锁要真放开，否则成了"一次对时之后按钮全哑"；
        //   ⑯ 窗口内拦、窗口外放行 —— 用 DDCJ_TXN_LOCK_MS=800 跑时这一步应放行并打
        //      「超时放行」警告；不设变量（30 秒窗口）时应被拦。两遍对照才完整。
        addTimer(54000, "⑭ 写冲突：对时（持锁 6 帧）+ 同栈挂牌（应被事务锁拦）", [this]{
            m_model->syncTimeToBoard();
            m_model->setListing(true);   // 同栈调用，回执不可能已到 → 锁必然还在
        });
        addTimer(57000, "⑮ 锁是否已放开：摘牌（应正常下发）", [this]{
            m_model->setListing(false);
        });
        addTimer(60000, "⑯ 超时放行：对时后 1.2 秒再挂牌", [this]{
            m_model->syncTimeToBoard();
            QTimer::singleShot(1200, m_model, [this]{
                qInfo() << "[自检] ⑯b 挂牌（对时已过 1.2 秒，窗口内应拦 / 窗口外应放行）";
                m_model->setListing(true);
            });
        });
        // ⑰ 锁作废之后不应再走超时分支：再摘一次牌，日志里应当**只有一条** [事务] 警告。
        //   若锁只被"跨过"没被清掉，每点一次都会再打一条 —— 那说明状态没回到干净。
        addTimer(65000, "⑰ 锁作废后摘牌（[事务] 警告应仍只有一条）", [this]{
            m_model->setListing(false);
        });
    }
```

这个是**生产自动化测试钩子，非业务功能**： 延时单步定时器，自动跑完整下发链路：复归、挂牌摘牌、对时、音量、批量参数保存、导出审计、报表导出、审计清理、清除事件、事务锁冲突场景。 专门用来验证：**下发闭环、事务锁防并发、审计导出、保留策略**。 为什么自动测而不是界面点击：VNC注入滚轮拖拽驱动不了Flickable滚动，界面按钮在下面，自动化抓不到；这个脚本可以直接验证底层Modbus下发链路。 重点验证事务锁：连续下发同类型操作，防止并发写冲突（比如对时还没回执，又点挂牌，锁住，避免寄存器错乱）

```Plain
// ---- 内存泄漏定位探针（仅当 DDCJ_MEM_PROBE=1 时启用）----
    // 目的：v3 压测定性 HMI 有 +82MB/24h 的堆泄漏，但没定位到具体分配点。
    // 本机没有 valgrind/heaptrack（且无免密 sudo 装不了），所以退而求其次：
    // 用 glibc 的 mallinfo2() 每 30 秒打一次堆水位（arena/hblkhd/uordblks），
    // 配合 DDCJ_NO_FAST / DDCJ_NO_SLOW / DDCJ_NO_REC 三个开关逐个关掉轮询路径，
    // 看关掉哪个后 uordblks 增长停止 → 精确锁定是哪条轮询在漏。
    // ★ 只在设了 DDCJ_MEM_PROBE 时才 new 定时器，生产环境零开销、零日志噪声。
    if (qEnvironmentVariableIsSet("DDCJ_MEM_PROBE")) {
        // ★ 不能只用 Q_OS_UNIX 判断：mallinfo2() 是 glibc **2.33** 才有的，
        //   板子的 Debian 比这老，只有 malloc.h 里的旧 mallinfo()。
        //   只用 Q_OS_UNIX 会在板上直接 "incomplete type 'struct mallinfo2'" 编不过
        //   （2026-10-30 板上重编时踩到）。这里用 __GLIBC_PREREQ 精确卡版本。
#if defined(Q_OS_UNIX) && defined(__GLIBC__) && __GLIBC_PREREQ(2, 33)
        auto* mt = new QTimer(this);
        mt->setInterval(30000);
        QObject::connect(mt, &QTimer::timeout, this, [this]() {
            const struct mallinfo2 mi = mallinfo2();
            qInfo().noquote() << QString("[内存探针] arena=%1KB hblkhd=%2KB uordblks=%3KB "
                                         "fordblks=%4KB keepcost=%5KB")
                    .arg(mi.arena / 1024).arg(mi.hblkhd / 1024).arg(mi.uordblks / 1024)
                    .arg(mi.fordblks / 1024).arg(mi.keepcost / 1024);
        });
        mt->start();
        qInfo() << "[内存探针] 已启用，每 30 秒打一次 mallinfo2";
#else
        qWarning() << "[内存探针] 需要 glibc>=2.33 的 mallinfo2，本机跳过";
#endif
    }
}
```

内存泄漏排查探针，嵌入式板子没有专业内存检测工具，靠定期打印堆统计，配合环境变量关闭各个轮询模块，二分定位泄漏源；版本判断，防止老glibc编译报错；默认关闭，生产无开销。

---

## 三、executeAuth 认证执行函数

```Plain
void AppCore::executeAuth(const QString& action, const QString& authMethod) {
    // 认证方式随操作一起交给审计（回执是异步的，那时再读成员已经张冠李戴）
    const QString method = authMethod.isEmpty() ? QStringLiteral("unknown") : authMethod;
    // ★ 审计修复 B2：入口先清旧快照，并用 RAII 守卫保证安全帽拦截等所有 return 出口清空 m_auth
    struct AuthSnapshotGuard { SwitchBoardModel* model; ~AuthSnapshotGuard() { if (model) model->setAuthContext(QString()); } } guard{m_model};
    m_model->setAuthContext(QString());
    m_model->setAuthContext(method);

    // ★ 开一条操作轨迹：认证 → 动作 → 下发 → 回执 → 回读 → 审计 全部挂在这一个号上。
    //   收尾**不在这里做** —— 下发是异步的（回执 1.5s、回读 3.5s），
    //   由 startAll() 里那条 1 秒定时器的 idleTick() 在空闲后收。
    OpTrace::begin(QStringLiteral("认证操作"), method);
    OpTrace::stage(QStringLiteral("认证"), QStringLiteral("方式 %1").arg(method));
    OpTrace::stage(QStringLiteral("动作"), action);

    if (action == "noClose_on")       m_model->setNoClose(true);
    else if (action == "noClose_off") m_model->setNoClose(false);
    else if (action == "listing_on")  m_model->setListing(true);
    else if (action == "listing_off") m_model->setListing(false);
    else if (action == "selfcheck")   m_model->runSelfCheck();
    else if (action == "remoteTrip")   m_model->remoteTrip();
    else {
        OpTrace::stage(QStringLiteral("动作"), QStringLiteral("未知动作码 %1").arg(action), false);
        qWarning() << "[认证] 未知动作码:" << action;
    }
    // 离开函数时 guard 清空身份快照；invalidateAuth() 作废会话时也同步清空。
}
```

关键点：

1. 认证方式（人脸/密码）立刻保存，因为后面异步回执回来的时候，上下文已经变了，晚了就分不清是人脸还是密码操作
2. 操作轨迹：开始一条链路，记录认证阶段、动作阶段；**不能在这里end()**，因为modbus下发是异步，回执要很久之后才回来；靠全局idleTick定时器检测空闲，自动收尾一条轨迹
3. 动作码分发：字符串action匹配，执行对应的高危操作；安全帽拦截等早退路径也由 RAII 守卫清空身份快照
4. 入口与所有出口统一清空 `m_auth`，`invalidateAuth()` 同步清空，防止残留快照绕过一次性句柄语义

---

## 四、selfCheck 自检（这是最庞大的一块，架构价值很高）

```Plain
QVariantMap AppCore::selfCheck(bool logIt) const {
    Checks c;
    checkComm(c, m_modbus, m_subsys);
    checkTime(c, m_model);
    checkStorage(c, m_audit);
    checkWritable(c, logIt);
    checkService(c, m_model, m_born);
    checkVision(c, m_inference);
    checkVideo(c);
```

分成7个独立检查函数，统一输出到`Checks`结构体： `Checks`结构体作用：统一收集所有检查条目、自动计算全局最坏等级worst，避免每个检查函数自己维护列表、等级，代码复用。

- checkComm：Modbus通信链路、断链统计、超时/异常码、CRC、RS485方向、记录区、人脸库
- checkTime：屏侧系统时间 vs 主板DS1302时钟，**通信断连时不判时钟偏差**（重要防误报逻辑：断连时主板时钟是旧快照，系统时间继续走，会误报时钟偏差）
- checkStorage：根分区剩余空间、录像目录占用、审计库大小，阈值按业务可录像时长判断，不是百分比
- checkWritable：**真实读写探测**，不是简单权限位判断！ 坑点：`QFileInfo::isWritable()`只看权限，盘满、只读挂载、inode耗尽的时候权限位正常，但是写失败；这里逻辑：创建临时probe文件、写入、删除，真实验证读写删；缓存60秒，避免页面频繁刷新反复擦写eMMC；手动点击重新检测时强制刷新探测
- checkService：程序运行时长（判断是否崩溃重启）、软件版本
- checkVision：AI推理引擎状态、取帧来源、最近一次推理时间、模拟/真实推理标记、人脸安全帽检出；区分【待机不采帧（正常）】和【卡死不出结果（故障）】
- checkVideo：两路IPC通道状态：未配置/未预览/有帧/无帧；录像来源判定，区分是真实IPC还是测试彩条

```Plain
// ---------- 能力边界 ----------
    // 放这一块的用意：现场排障时，知道"这个功能本来就没接"比"以为是故障去查线"
    // 省几小时。这些是**已确认的缺口**，不是 bug，所以不参与等级判定。
    QStringList limits;
    limits << QStringLiteral("遥控分闸：点表 V1.1 无下发目标，按钮只回提示不下发（缺口 Q9）")
           << QStringLiteral("0x0104 是合并态：「禁止合闸」与「挂牌」共用一个状态位（缺口 Q8）")
           << QStringLiteral("清除操作记录：只能确认帧被收到，无法回读条数（缺口 Q11）")
           << QStringLiteral("主板异常应答方式未定（Q1~Q6）：拒写时是回异常码还是静默丢弃仍未知");
```

能力边界清单：**已知的点表缺口，不是bug，不参与故障等级**，给运维看，避免运维去查不存在的功能。

```Plain
QVariantMap out;
    out.insert(QStringLiteral("items"),  c.items);
    out.insert(QStringLiteral("limits"), limits);
    out.insert(QStringLiteral("level"),  c.worst);
    out.insert(QStringLiteral("levelText"),
              c.worst >= 2 ? QStringLiteral("故障") :
              c.worst >= 1 ? QStringLiteral("有注意项") : QStringLiteral("全部正常"));
    out.insert(QStringLiteral("stamp"), QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")));
```

组装返回给QML的数据：所有检查条目、缺口列表、全局最坏等级、文字描述、时间戳。

```Plain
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
        for (const QVariant& v : c.items) {
            const QVariantMap m = v.toMap();
            if (m.value(QStringLiteral("level")).toInt() <= 0) continue;
            qWarning() << "[运行自检]" << m.value(QStringLiteral("group")).toString()
                       << "·" << m.value(QStringLiteral("name")).toString()
                       << "=" << m.value(QStringLiteral("value")).toString()
                       << "—" << m.value(QStringLiteral("note")).toString();
        }
    }
    return out;
}
```

日志策略：只有手动点击【重新检测】才输出日志；自动轮询刷新自检，不打日志，并且日志只输出异常条目，正常条目不打印，防止日志爆炸。

> 自检的核心设计思想：**后端统一判定故障等级，QML只做渲染**，阈值全部收敛在后端，避免QML各个页面散落if判断，改阈值要改很多qml文件。

---

## 五、其余审计、导出辅助函数

```Plain
QVariantList AppCore::opTraces(int n) const { return OpTrace::recent(n); }
QVariantMap AppCore::auditStats() const { return m_audit ? m_audit->stats() : QVariantMap{}; }
int AppCore::maintainAudit() {
    if (!m_audit || !m_audit->ready()) return 0;
    return m_audit->maintain(AuditLog::kRetentionDays, AuditLog::kMaxBytes);
}
int AppCore::clearAudit() {
    if (!m_audit || !m_audit->ready()) {
        m_model->notify(QStringLiteral("清空失败：审计库未打开"), false);
        return 0;
    }
    const int n = m_audit->purgeAll();
    m_model->notify(n > 0 ? QString("已清空审计库 %1 条（不可恢复）").arg(n)
                          : QStringLiteral("审计库本来就是空的"), n > 0);
    return n;
}
QString AppCore::exportAudit(const QString& fromIso, const QString& toIso) {
    if (!m_audit || !m_audit->ready()) {
        m_model->notify(QStringLiteral("导出失败：审计库未打开"), false);
        return QString();
    }
    int written = 0;
    const QString path = m_audit->exportCsvEx(fromIso, toIso, &written);
    if (path.isEmpty()) {
        // 空表也要说清楚是"没有记录"而不是"导出失败" —— 现场最常见的就是这种困惑
        m_model->notify(m_audit->count() == 0
                        ? QStringLiteral("导出失败：审计库还没有任何记录")
                        : QStringLiteral("导出失败：所选区间没有记录"), false);
        return QString();
    }
    const QFileInfo fi(path);
    // 条数用 written 而不是 count()：选了"近 7 天"却上报全表条数，运维会以为导出不全。
    m_model->notify(QString("已导出 %1 条 → %2")
                    .arg(written).arg(fi.fileName()), true);
    // 同时登记进"文件管理"：屏侧生成的文件应该只有一个出口列表，
    // 否则运维得记两个目录（审计在 data/audit/export，报表在 data/export）。
    m_subsys->registerFile(path, QStringLiteral("审计"));
    return path;
}
void AppCore::notifyActivity() { emit activity(); }
```

- `opTraces`：读取最近N条操作轨迹
- `auditStats`：审计统计
- `maintainAudit`：审计双闸清理
- `clearAudit`：清空审计库，交付测试用
- `exportAudit`：时间段导出CSV，**返回的written是本次导出条数，不是全库条数**，防止运维误解；导出文件注册到文件管理列表，统一管理导出产物
- `notifyActivity`：熄屏唤醒入口，转发`activity()`信号

---

## 六、startAll()：启动所有后台定时轮询、服务

```Plain
void AppCore::startAll() {
    m_model->tick();
    auto* t = new QTimer(this);
    connect(t, &QTimer::timeout, m_model, &SwitchBoardModel::tick);
    t->start(1500);
    m_modbus->start();
    m_inference->start();

    // ★ 1s 轮询落库：温度历史（点表无历史寄存器，必须屏侧自建）
    auto* th = new QTimer(this);
    connect(th, &QTimer::timeout, this, [&]() {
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
    connect(ts, &QTimer::timeout, m_subsys, [&]() {
        // 环境卡 / 局放：真数据源时全部读寄存器快照；Mock 时才晃随机数
        const QVariantMap st = m_model->deviceStatus();
        const bool real = st.contains("pdAA_amp");

        auto list = m_subsys->pdChannels();
        for (auto& v : list) {
            QVariantMap m = v.toMap();
            const QString tag = m["tag"].toString();        // AA / TEV / UHF
            double amp, mean;
            bool alm;
            if (real) {
                amp  = st.value("pd" + tag + "_amp").toDouble();
                mean = st.value("pd" + tag + "_mean").toDouble();
                alm  = st.value("pd" + tag + "_alm").toBool();
                const int num = st.value("pd" + tag + "_num").toInt();
                if (num > 0) m["count"] = num;
            } else {
                amp  = m["amp"].toDouble() + (QRandomGenerator::global()->bounded(100) / 100.0 - 0.5) * 1.2;
                mean = m["mean"].toDouble();
                alm  = m["alarm"].toBool();
            }
            m["amp"]   = qBound(-70.0, amp, 70.0);
            m["mean"]  = qBound(-70.0, mean, 70.0);
            m["alarm"] = alm;
            m["level"] = alm ? 2 : 0;
            m_subsys->setPd(m["id"].toInt(), m["amp"].toDouble(),
                            m["mean"].toDouble(), m["level"].toInt());
        }

        QVariantList env;
        auto card = [&](const QString& name, double value, const QString& unit,
                        bool online, bool alarm, const QString& key, int opt) {
            QVariantMap c;
            c["name"] = name; c["value"] = value; c["unit"] = unit;
            c["online"] = online; c["alarm"] = alarm; c["key"] = key; c["opt"] = opt;
            return c;
        };
        const double arcV   = real ? st["arc"].toDouble()
                                   : 12.0 + QRandomGenerator::global()->bounded(60) / 100.0;
        const double smokeV = real ? st["smoke"].toDouble()
                                   : QRandomGenerator::global()->bounded(80) * 1.0;
        env << card("断路器室温度", st["temp1"].toDouble(), "℃",   st["pWsd1"].toBool(), st["almT1"].toBool(), "temp1", 0)
            << card("断路器室湿度", st["hum1"].toDouble(),  "%RH", st["pWsd1"].toBool(), st["almH1"].toBool(), "hum1",  0)
            << card("电缆室温度",   st["temp2"].toDouble(), "℃",   st["pWsd2"].toBool(), st["almH2"].toBool(), "temp2", 0)
            << card("电缆室湿度",   st["hum2"].toDouble(),  "%RH", st["pWsd2"].toBool(), st["almH2"].toBool(), "hum2",  0)
            << card("弧光强度", arcV,   "mW/cm²", st["pArc"].toBool(),   st["almArc"].toBool(),   "arc",   1)
            << card("烟雾浓度", smokeV, "ppm",    st["pSmoke"].toBool(), st["almSmoke"].toBool(), "smoke", 2);
        m_subsys->setEnvValues(env);
    });
    ts->start(2000);
    Q_UNUSED(t); Q_UNUSED(ts); Q_UNUSED(th);
}
```

启动所有后台定时任务：

1. model tick 1.5s：界面状态刷新
2. modbus、inference 启动
3. 1s温度采样落历史库：主板没有历史寄存器，屏侧定时自建历史曲线
4. 1s `OpTrace::idleTick()`：**操作轨迹自动收尾**，等待下发回执、回读完成，空闲超时关闭一条轨迹（这就是为什么executeAuth里面不能直接end轨迹）
5. 2s局放、温湿度、弧光、烟雾环境数据刷新：真机读寄存器快照；Mock模式生成随机演示数据，数值范围qBound限制，不会溢出

---

# 架构总结

1. **AppCore是单一后端根入口，QML只做视图渲染，业务规则、阈值、故障判定全部后端收敛**
2. **高危操作认证分离**：页面发起认证请求 → QML弹窗人脸/密码 → 回调executeAuth执行动作，审计记录认证方式
3. **异步下发闭环+事务锁**：防止并发写寄存器冲突，同栈连续下发会被拦截，避免主板寄存器错乱
4. **自检是运维第一排障入口**，7大检查维度，真实探测读写，规避单纯权限位判断的坑；通信断连时时钟不做偏差判定，规避误报；区分【功能缺口】和【故障】
5. **操作轨迹和审计分离**：审计存最终结果，轨迹记录全链路耗时、中间状态，专门排查下发卡顿、超时
6. **两套调试环境变量开关**：DDCJ_SELFTEST全链路自动化测试、DDCJ_MEM_PROBE内存泄漏探针，生产环境零开销
7. **事件录像触发机制**：操作、告警上升沿自动启动两路IPC事件录像，依赖gstreamer mp4mux正常收尾写入moov
8. **审计库双闸策略：时间+体积上限，6小时自动维护，独立于测温历史库，互不影响**
9. **Mock/真机两套分支隔离**：真机关闭随机造数，Mock用于开发调试，避免运维把假数据当成真实设备状态
10. 定时任务分工清晰：温度采样、环境量刷新、轨迹空闲检测、审计清理、模型状态tick互相独立

>
