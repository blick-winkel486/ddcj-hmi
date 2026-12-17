#pragma once
// ============================================================
// 子系统数据/驱动接口（局放/环境/记录区/视频/录像/文件/人脸库/设置）
// ------------------------------------------------------------
// QML 只绑定这里的属性与调用这里的槽；真机由驱动填充，字段名不变则页面零改动。
// ★ 本类承担的面很宽，拆分计划见重构清单 R4（保留本类作为门面，内部再分
//   媒体 / 记录 / 人脸 / 环境四块），对外 API 不变。
// ============================================================

#include <QObject>
#include <QPointer>         // 历史导出后台任务防悬空
#include <QProcess>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <QMap>
#include <QHash>

#include <functional>       // ★ K06：std::function 注入刷新时机查询

#include "eventdecode.h"     // Evt::Layout 作为成员
#include "auditlog.h"        // K15：人员库写审计注入

// ★ 第二轮审计 K43（2026-12-12）：参数批次结局。
//   放在类**外**是因为 Qt 5 的 moc 解析类内 `enum class` 会报
//   "Parse error at enum"（本轮实测），而 moc 只要求它是已知类型即可。
//   语义与 param_batch.h 的 Outcome 一致，这里是为了不把纯逻辑头拖进 moc。
enum class ApplyResult {
    Dispatched,   // 至少有一项进入下发闭环（后续由批次终态决定成败）
    NothingToDo,  // 没有任何需要下发的项（全部未变）
    Rejected      // 校验失败 / 全被跳过 / 被锁，一帧未发（不正当的"没下发"）
};
#include "record_store.h"    // 记录区（events() 内联取数，需要完整类型）
#include "media_store.h"     // 媒体（视频/录像/文件）与保留策略常量
#include "worker_lifecycle.h" // K26：历史导出共享弱生命周期

class FaceService;
class HistoryStore;
class QTimer;

// R2-F-12 纯判据：在线位与新鲜度同时成立才是在线，零读数不参与此判定。
inline bool pdAvailableFromFrame(bool online, bool fresh) { return online && fresh; }

// ============================================================
// 5) 子系统数据/驱动接口
//    QML 只绑定这里的属性与调用这里的槽；真机由驱动填充，字段名不变则页面零改动。
// ============================================================
class SubsystemModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList pdChannels    READ pdChannels    NOTIFY pdChanged)
    // 局放在线由 0x0106.5 + 新鲜度决定；零读数是正常实测，不再用数值猜存在性。
    Q_PROPERTY(bool         pdPresent     READ pdPresent     NOTIFY pdChanged)
    Q_PROPERTY(int          pdState       READ pdState       NOTIFY pdChanged) // 0未知 1离线 2在线
    Q_PROPERTY(QVariantList events        READ events        NOTIFY eventsChanged)
    Q_PROPERTY(QVariantList videoChannels READ videoChannels NOTIFY videoChanged)
    Q_PROPERTY(QVariantList envSensors    READ envSensors    NOTIFY envChanged)
    Q_PROPERTY(QVariantList mechRecords   READ mechRecords   NOTIFY mechChanged)
    Q_PROPERTY(QVariantList arcData       READ arcData       NOTIFY arcChanged)
    Q_PROPERTY(QVariantList infrared      READ infrared      NOTIFY infraredChanged)
    Q_PROPERTY(QVariantList faceLib       READ faceLib       NOTIFY faceChanged)
    Q_PROPERTY(QVariantList fileList      READ fileList      NOTIFY fileChanged)
    Q_PROPERTY(QVariantMap settings       READ settings      NOTIFY settingsChanged)
    // settingSpec 声明在 public 区，QML 才能调用；放在 Q_PROPERTY 区会被 moc 标为 private。
    Q_PROPERTY(QString      storageInfo   READ storageInfo   NOTIFY fileChanged)
    // 操作录像时长在界面下拉框里的位置（0..3 = 1/2/5/10 分钟）。
    // 页面直接把这个当 currentIndex，改完再回页面也是上次选的那一档。
    Q_PROPERTY(int          recordLenIndex READ recordLenIndex NOTIFY recordLenChanged)
public:
    Q_INVOKABLE QVariantMap settingSpec(const QString& key) const;
    explicit SubsystemModel(QObject* parent = nullptr);
    ~SubsystemModel() override;
    // K26 异常退出：有界等待后保留字节存储，绝不继续销毁已逻辑失效的对象。
    static void* operator new(std::size_t n) { return ::operator new(n); }
    static void operator delete(void* p) noexcept;
    static void operator delete(void* p, std::size_t) noexcept;

    QVariantList pdChannels()   const { return m_pd; }
    bool         pdPresent()    const;
    int          pdState()      const; // 0=无新鲜数据/未知 1=已读且离线 2=在线
    QVariantList events()        const { return m_records ? m_records->events() : QVariantList{}; }
    QVariantList videoChannels() const;
    // ★ G-035（2026-12-09）：媒体服务本体（AppCore 自检经它查通道状态）。
    MediaStore*  media() const { return m_media; }
    int          recordLenIndex() const;
    QVariantList envSensors()    const { return m_env; }
    QVariantList mechRecords()   const { return m_mech; }
    QVariantList arcData()       const { return m_arc; }
    QVariantList infrared()      const { return m_infrared; }
    QVariantList faceLib()       const;
    QVariantList fileList()      const;
    QVariantMap  settings()      const { return m_settings; }
    QString      storageInfo()   const;
    // 录像保留策略的两个上限。放 public 是因为自检页也要拿它算"离满还有多少" ——
    // 阈值写两处迟早会不同步（改了一处忘了另一处），那比没有阈值更糟。
    // 保留策略定义在 MediaStore；这里保留同名别名（自检页/QML 仍按旧名引用）。
    static constexpr int kKeepRecords = MediaStore::kKeepRecords;
    static constexpr int kMaxRecordMB = MediaStore::kMaxRecordMB;
    static constexpr int kKeepShots   = MediaStore::kKeepShots;
    static constexpr int kMaxShotMB   = MediaStore::kMaxShotMB;
    static constexpr int kKeepReports = MediaStore::kKeepReports;
    static constexpr int kMaxReportMB = MediaStore::kMaxReportMB;
    static constexpr int kKeepConfigs = MediaStore::kKeepConfigs;
    static constexpr int kMaxConfigMB = MediaStore::kMaxConfigMB;
    // 导出报表/温度历史都要读真数据源，由 AppCore 装配时注入（同 attachAudit 的路子）。
    // 不注入的话只能退回"只登记不生成"的老行为，那等于骗人。
    void attachHistory(HistoryStore* h) { m_hist = h; }
    // K15：人员库写审计由 AppCore 注入，SubsystemModel 不反向依赖审计库。
    void attachAudit(AuditLog* audit); // FaceService 完整类型在 .cpp，头文件只声明
    // ★ K06：注入"现在能不能刷新参数页显示"所需的两个外部状态。
    //   AppCore 装配时传入（它同时持有 ParamDraft 与 SwitchBoardModel，天然能答）。
    //   不注入时保持旧行为（只在首轮回填），不会崩 —— 但参数页仍然会显示假值。
    void attachRefreshGate(std::function<bool()> dirtyDraft,
                           std::function<bool()> pendingBatch)
    {
        m_dirtyDraftFn   = std::move(dirtyDraft);
        m_pendingBatchFn = std::move(pendingBatch);
    }
    // ★ 审计修复 A2：参数批次同步派发并拿回实际入队帧数。
    //   返回值：>0 入队帧数；0 零帧（校验/白名单/控制不可用/被锁）；-1 全部未变。
    //   未注入时退回 emit settingWriteBatch（旧行为）。
    void attachSettingDispatch(std::function<int(const QVariantList&)> fn)
    {
        m_settingDispatchFn = std::move(fn);
    }
    // ★ K06：批次到终态时由 AppCore 通知 —— 失败批次要**强制**刷新，
    //   不能因为 draft 还脏就把主板真实值挡在外面（那正是假值的来源）。
    void noteBatchSettled(bool failed);
    // 把屏侧别处生成的文件登记进"文件管理"列表（审计 CSV 走这条）。
    // 目的：运维在一个页面就能看到全部可导出的文件，不必记两个目录。
    void registerFile(const QString& path, const QString& type);
    // 录像逐帧预览：把 mp4 抽成固定间隔的 JPEG，返回 file:// 列表。
    // 板上装了 GStreamer 的 qmlglsink，但没有 QtGStreamer 库 ——
    // 那个 sink 需要应用自己把 GstBuffer 交给 QQuickItem 渲染，没这层胶水就用不了，
    // 所以视频没法嵌进 QML 连续播放。退一步抽帧，够"回看那次操作发生了什么"。
    // ★ 2026-11-02：抽帧要起 gst 子进程（最多 20 秒 × 2 条管线），原先是 QML 同步调用，
    //   等于把主线程连同 Modbus 轮询一起按住。改为"请求 → 后台抽 → previewReady"。
    Q_INVOKABLE void requestPreview(const QString& name);

    // ===== 事件 / 操作记录区（0x0200 161 字 / 0x0D00 141 字）=====
    // 这两块原来一帧都没读过 —— 界面上看到的"告警事件/操作记录"全是屏侧
    // 自己攒的演示数据。现在真读、真解，但**字段排布点表没给**（缺口 Q7），
    // 所以"每个字是什么意思"由 data 下的 JSON 布局文件决定；
    // 没配就只显示原始字，不假装知道。
    Q_INVOKABLE QVariantMap recordBlockInfo(int which) const;   // 0=告警事件 1=操作记录
    // 重新加载布局文件，返回一句给人看的话（成功/失败原因）。
    Q_INVOKABLE QString reloadRecordLayout();

    // ===== 人脸库（data/face/face.db，FaceStore）=====
    // 模型层（YuNet/SFace 的 RKNN）在 D:\dws_ai 已就绪并数值验证过；
    // 这里只接"库"这一层：AI 线程产出 embedding 后调 enrollFace() 入库，
    // 授权时 loadAll() 做 1:N 比对。识别/推理本身等板子+摄像头，不在此处。
    // faceInfo 供自检页显示：库是否可用、多少人多少张脸、当前阈值。
    Q_INVOKABLE QVariantMap faceInfo() const;
    // 录入一张脸（name 同名不覆盖，会新增一条；embedding 须已 L2 归一化）。
    // photoPath 相对 data/face/。返回空串=成功，否则是原因。
    // 兼容旧入口仅返回拒绝原因；实际写入只走 startFaceEnroll 的授权快照。
    Q_INVOKABLE QString enrollFace(const QString& name, const QString& role,
                                   const QString& photoPath, const QVariantList& embedding);
    // 在已缓存的人脸库里做 1:N 比对，返回 {matched,name,role,score}。
    // 阈值取库里的 match_threshold（可 setFaceThreshold 改）。
    Q_INVOKABLE QVariantMap matchFace(const QVariantList& embedding);
    // 改阈值并写回库。
    Q_INVOKABLE QString setFaceThreshold(double value);

    // ===== 摄像头 → 人脸（2026-10-30 接通 RKNN）=====
    // 把「取帧 → YuNet 检测 → 挑最大的脸 → 对齐 → SFace 128 维」这一段封成一个动作。
    // 只提供异步接口：立刻返回，做完通过信号回传。同步版本已删除，原因：
    // 冷抓帧（视频页没开时要现开一路 RTSP）会阻塞主线程 1~4 秒，
    // 把 Modbus 轮询和触摸一起卡住（2026-10-30 实测：同步调用期间主板读超时）。
    //
    // faceBusy() 为 true 时重复调用会被忽略，避免连点堆一堆后台任务。
    Q_INVOKABLE quint64 recognizeFaceAsync(quint64 authGeneration = 0);
    Q_INVOKABLE void invalidateFaceRecognition();
    // K15：QML 旧入口已封死，不能再自行启动人员录入。
    Q_INVOKABLE void enrollFaceAsync(const QString& name, const QString& role);
    bool faceBusy() const;
    // 预热抓帧：弹层 onOpened 开、onClosed 关。
    // 视频页开着时它不会真启动（会抢会话），自动退回"复用预览帧"。
    Q_INVOKABLE void faceWarmStart();
    Q_INVOKABLE void faceWarmStop();
    // ★ G-016（2026-12-09）：预热流健康状态（空串=正常；未运行/无新画面时给界面一句原因）。
    Q_INVOKABLE QString aiCameraStatus() const;

signals:
    // 异步识别/录入结果回传。{ok, reason, ...}；ok=false 时 reason 说明卡在哪一步：
    //   no_frame（视频页没开/没预览帧）· no_face（画面里没脸）· no_model（RKNN/模型缺失）
    //   · no_embed · db_unavailable · empty_db · unknown · bad_name · save_failed · enroll_failed
    void faceRecognizeDone(const QVariantMap& result);
    void faceEnrollDone(const QVariantMap& result);

public slots:
    // ★ 2026-12-09：历史导出改 QThreadPool 后台，完成后经 QueuedConnection 回主线程。
    void onExportBatchDone(const QStringList& paths, int failed);
    void addEvent(const QVariantMap& e);
    // 清掉屏侧那份列表（不碰主板，主板由线圈 8/9 自己清）。
    // type: 0 = 告警事件，1 = 操作记录，-1 = 全部
    void clearLocalEvents(int type);
    // count = 主板回读的放电次数（0x0107 区）；屏侧不再自增（G-179 删掉旧分支）
    void setPd(int id, double amp, double mean, int level, int count = 0);
    void setPdOnline(bool online);       // R2-F-12：0x0106.5 + 新鲜度，零读数仍在线
    // ★ G-004（2026-12-09）：断链/数据超龄时把局放三通道退回"无读数"（全零、sim=false）。
    //   取舍：入口/图谱宁可不显示，也不能把断链前的 amp/mean 当"在线读数"——
    //   后者会被现场误读成"局放正常"；异常由顶栏"通信中断"表达。
    void clearPdLive();
    void pushMech(const QVariantMap& r);
    void setEnvValues(const QVariantList& v);              // 由 0x0107~0x010A/0x0123/0x0124 刷新环境卡
    // 弧光页（0x0123 强度 + 0x0017 告警值 + 0x0101 .12 告警位 / 0x0106 .4 在位）；
    // 由 2 s 轮询喂。online=false 时页面显示"未接入"而不是 0.00 —— 0 读起来像"没放电"。
    // ★ 第二轮审计 K11（2026-12-12）：threshold 改成 double，单位固定 mW/cm²。
    //   原来是 int 且调用方传的是点表 raw —— 与 intensity 的物理量口径不一致，
    //   比例算出来差 100 倍。现在两者同量纲，比例直接 intensity/threshold。
    void setArcValues(double intensity, double threshold, bool alarm, bool online);
    // 真数据源 = false：清掉机械特性/红外的演示内容（点表没有这两路数据源，
    // 演示记录混在真机上会被当成现场实测）
    void setDemoData(bool on);
    void setSetting(const QString& k, const QVariant& v);
    // 逐项 0x06（0x10 禁用）
    // ★ 第二轮审计 K43 / R2-F-21（2026-12-12）：返回值从 void 改为明确状态。
    //   原文缺陷：QML 调 `applySettings()` 后**无条件** `draft.commit()`，
    //   即使函数因为交叉校验失败提前 return 也照样标"已保存"，离开页面不回滚。
    //   于是"校验失败"与"真的下发成功"在界面上长得一模一样 —— 用户以为改好了，
    //   实际一帧没发。
    //   现在由返回值告诉 QML：这一批到底进入下发闭环了没有；
    //   saved 状态必须由"批次真的有帧要发"驱动，不能由"点了按钮"驱动。
    //   ⚠ 枚举定义提到类外（见文件顶部 ApplyResult）：Qt 5 的 moc 在解析类内
    //   `enum class` 时会报 "Parse error at enum"，这是本轮实测踩到的限制。
    ApplyResult applySettings();
    // ★ K43：给 QML 的**显式**整型入口。
    //   为什么不直接让 QML 用 applySettings() 的枚举返回值：`enum class` 返回值
    //   经 moc 转 QMetaType 后，QML 侧拿到的是不是稳定整数取决于 moc 是否把它
    //   登记成可比较类型 —— 与其赌，不如给一个明确返回 int 的 Q_INVOKABLE。
    //   约定（与 ApplyResult 一一对应）：0=Dispatched 1=NothingToDo 2=Rejected
    Q_INVOKABLE int applySettingsForUi();
    // 主板配置区(0x0000 起 60 字)首次读全 → 用真值回填 settings。
    // ★ 只在首次回填：配置区 2s 轮询，若每次都灌会冲掉用户正在编辑的草稿。
    void syncSettingsFromConfig(const QVector<quint16>& cfg);
    void refreshVideo();
    void startEventRecord(int channel, const QString& reason);
    void stopEventRecord(int channel);
    void saveSnapshot(int channel);
    void setRecordLen(const QString& len);
    void refreshFiles();
    // 记录区整块到达（由 ModbusManager::recordBlock 接过来）。
    // which: 0 = 告警事件 0x0200，1 = 操作记录 0x0D00
    void applyRecordBlock(int which, const QVector<quint16>& raw);
    void exportFile(const QString& name);
    void exportFileAuthorized(const QString& name, const QString& actorName,
                              const QString& actorRole);
    void deleteFile(const QString& name);      // 门面转发到 MediaStore
    void loadFaceLib();
    void removeFace(int id);
    // K15：人员库写接口只接受 AppCore 消费管理员一次性句柄后提供的身份快照。
    // 快照无法由 QML 自报；旧无凭证入口保留但一律拒绝并提示中文原因。
    Q_INVOKABLE void removeFaceByName(const QString& name);
    bool startFaceEnroll(const QString& name, const QString& role,
                         const QString& actorName, const QString& actorRole);
    bool removeFaceAuthorized(const QString& name, const QString& actorName,
                              const QString& actorRole, QString* failureReason = nullptr);
    bool setFaceRoleAuthorized(const QString& name, const QString& role,
                               const QString& actorName, const QString& actorRole);
    QString exportEvents(const QString& filter);
    QString exportTempHistory(int id);
    // ★ 2026-12-09 / 审计 G-011：温度历史导出带在途门禁 —— 连点/循环导出不再并发起任务
    //   （两个任务各自独立 SQLite 连接全量扫 minute + 同秒同名截断）。
    //   批量入口一次任务串行导出，避免"先导出的那几个被 busy 拒绝"。
    Q_INVOKABLE void exportTempHistoryBatch(const QVariantList& ids);
    Q_INVOKABLE void exportAllTempHistory();
    // ★ G-047（2026-12-09）：导出天数参数化（默认 30）。三个入口共用 m_tempExportDays；
    //   界面档位先调 setTempExportDays() 再导出。带 Days 后缀的是内部显式天数版本，
    //   不注册给 QML（避免与 Q_INVOKABLE 单参签名重载冲突）。
    Q_INVOKABLE void setTempExportDays(int days);
    QString exportTempHistoryDays(int id, int days);
    void    exportAllTempHistoryDays(int days);
    void    exportTempHistoryBatchDays(const QVariantList& ids, int days);
signals:
    void pdChanged(); void eventsChanged(); void videoChanged();
    void envChanged(); void mechChanged(); void arcChanged();
    void infraredChanged(); void faceChanged(); void fileChanged(); void settingsChanged();
    // ★ 2026-12-15：本次 settingsChanged 属于**强制刷新**（参数批次失败后按主板真值纠偏）。
    //   参数页必须据此重填输入框并重置草稿基线 —— 只发 settingsChanged 不够：
    //   输入框的 text 绑定在页面 onCompleted 的 refillInputs() 赋初值时就被撕断，
    //   程序改 m_settings 不会回显到框里（见 ParamSettings.qml 的 refillInputs 注释）。
    void settingsForcedRefresh();
    void recordBlockChanged();          // 记录区读到新内容（界面据此刷新）
    // ★ 2026-12-10 / 审计 G-045：原名 settingApplied 在**入队时逐项发出**，而批次
    //   后续仍可能 Fail/Reject/Blocked —— 它只能表示"已提交、等待主板确认"，不是
    //   "已生效"。真正生效以批次审计终态（settingWriteBatch 回执）或回读配置区为准。
    void settingQueued(const QString& k, const QVariant& v);
    // 参数设置页"保存"：一次性把要下发的项交给屏侧下发闭环（0x06 逐项，0x10 禁用）。
    // 用"整批"而不是逐项信号：整批才能凑成一条审计记录、一条汇总回执。
    // 每项：{addr:int, val:int, label:QString, skip:QString(可选，非空=故意不下发)}
    void settingWriteBatch(const QVariantList& items);
    // 屏侧自己的提示（导出成功/失败、未插 U 盘这类）。由 AppCore 接到顶部提示条；
    // 本类不直接持有 SwitchBoardModel，避免两个 model 互相依赖。
    void userNotify(const QString& text, bool ok);
    // 抽帧完成。name 原样带回：界面可能已经换了一段录像，旧结果要丢掉。
    // data 结构与原 previewFrames 返回值一致（ok/frames/count/stepSec/error）。
    void previewReady(const QString& name, const QVariantMap& data);
    void recordLenChanged();            // 操作录像时长改了（下拉框回显）
private:
    // K26：历史导出只捕获启动前建立的弱上下文与数据库路径值。
    worker_lifecycle::LifetimeGate m_lifecycle;
    HistoryStore* m_hist = nullptr;      // 温度历史库（AppCore 注入），报表导出用

    FaceService*  m_faceSvc = nullptr;   // 人脸库（录入/比对/采集）
    bool          m_faceSvcAuditAttached = false; // K15：避免重连覆盖其它审计装配
    RecordStore*  m_records = nullptr;   // 记录区（事件/操作 + 布局解析）
    MediaStore*   m_media = nullptr;   // 视频/录像/文件
    QVariantList m_pd, m_env, m_mech, m_arc, m_infrared;
    bool m_pdOnline = false;             // 仅在收到新鲜真数据后更新
    bool m_pdStateKnown = false;
    QVariantMap  m_settings;
    // ★ 第二轮审计 K06（2026-12-12）：这是一次性 guard —— 只允许首次全量回填。
    //   现在保留它仅用于"是否已建立过基线"（首轮必须无条件灌，否则首屏空白），
    //   之后是否还能刷新由 cfg_sync::mayRefreshDisplay() 判定。
    bool m_settingsSynced = false;
    // ★ K06：上一次推出的配置区快照 —— 用来判断"主板值到底变没变"，
    //   避免每 2s 无谓刷新 + 无谓 notify。
    QVector<quint16> m_lastCfgHint;
    // ★ K06：刷新时机所需的两个外部状态，由 AppCore 注入查询函数。
    //   为什么不直接持有 ParamDraft / SwitchBoardModel：SubsystemModel 是门面，
    //   再加反向依赖会造成循环。注入 std::function 既解耦又能单测。
    //   返回 true 表示"有编辑中的草稿" / "有在途参数批次"。
    std::function<bool()> m_dirtyDraftFn;
    std::function<bool()> m_pendingBatchFn;
    std::function<int(const QVariantList&)> m_settingDispatchFn;
    // ★ K06：批次失败后的强制刷新位（用掉即清）。
    bool m_forceSettingsRefresh = false;
    // ★ 2026-12-09 / 审计 G-103：环境卡是否已发过首轮。
    //   逐卡脏检查靠 m_env 缓存的上一轮值；首轮必须无条件发（否则 QML 首屏拿不到真数据）。
    bool m_envSynced = false;
    // ★ 2026-12-09 / 审计 G-011：温度历史导出在途标志（同 faceBusy 的门禁），
    //   任务完成后由 onExportBatchDone 复位。失败/模型析构时也不残留在途状态。
    bool m_histBusy = false;
    // ★ G-047（2026-12-09）：温度历史导出天数（原硬编码 30 在后台任务里）。
    //   界面将来提供"近 7 天 / 近 30 天 / 近 90 天"档位时调 setTempExportDays 对齐；
    //   QML 当前不传天数，默认 30，现有调用行为不变。
    int  m_tempExportDays = 30;
};
