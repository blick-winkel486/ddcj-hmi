#pragma once
// ============================================================
// 媒体服务（视频通道 / 录像 / 文件管理）
// ------------------------------------------------------------
// 从 SubsystemModel 拆出来的最后一块：
//   - 两路 IPC 通道与 RTSP 地址
//   - 操作录像 / 告警短录（QProcess 拉 gst-launch，SIGINT 收尾）
//   - 抓图、文件列表、各类配额裁剪、U 盘导出、录像抽帧预览
// 对外仍由 SubsystemModel 门面转发，QML 无需改动。
//
// ★ 两条纪律：
//   - 抽帧/导出已经改成后台线程 + 信号回传，不要在 QTimer 回调里做阻塞等待；
//   - 录像收尾必须 SIGINT 等 EOS，不能 kill（会丢 moov，得到打不开的 mp4）。
// ============================================================

#include <QObject>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QProcess>
#include <QPointer>
#include <QThread>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QSet>
#include "worker_lifecycle.h"

class QTimer;

// ★ R2-M-28/M-29 纯判据：与 MediaStore/QtQuick/worker 全部解耦。
//   dataRoot 由调用方显式传入，测试可构造 record/export/log/audit/face
//   五个承诺目录；旧实现“只有 path 非空就可删/只有 record 与 export 被扫描/
//   face 无授权旁路”会直接在这些断言上失败。
namespace media_store_policy {

inline QString cleanAbsolute(const QString& dataRoot, const QString& path)
{
    Q_UNUSED(dataRoot);
    if (path.isEmpty()) return QString();
    QString full = QFileInfo(path).absoluteFilePath();
    const QString canonical = QFileInfo(full).canonicalFilePath();
    if (!canonical.isEmpty()) full = canonical;
    return QDir::cleanPath(full);
}

inline bool isManagedDataPath(const QString& dataRoot, const QString& path)
{
    const QString root = QDir::cleanPath(dataRoot);
    const QString full = cleanAbsolute(dataRoot, path);
    return !full.isEmpty() && full.startsWith(root + QLatin1Char('/'));
}

inline bool isPrivateFacePath(const QString& dataRoot, const QString& path)
{
    if (!isManagedDataPath(dataRoot, path)) return false;
    const QString face = QDir::cleanPath(dataRoot + QStringLiteral("/face"));
    return cleanAbsolute(dataRoot, path).startsWith(face + QLatin1Char('/'));
}

inline QString managedTypeForPath(const QString& dataRoot, const QString& path)
{
    if (!isManagedDataPath(dataRoot, path)) return QString();
    const QString full = cleanAbsolute(dataRoot, path);
    const QString data = QDir::cleanPath(dataRoot);
    struct Rule { const char* dir; QString type; };
    static const Rule rules[] = {
        {"/record", QString::fromUtf8("录像")}, {"/export", QString::fromUtf8("报表")},
        {"/audit", QString::fromUtf8("审计")}, {"/log", QString::fromUtf8("日志")},
        {"/face", QString::fromUtf8("人脸附件")}
    };
    for (const Rule& r : rules) {
        if (full.startsWith(data + QString::fromLatin1(r.dir) + QLatin1Char('/')))
            return r.type;
    }
    return QString();
}

// 纯路径判据：这里不能探测文件是否存在（包括 isFile/canonicalFilePath 的磁盘回退），
// 否则不存在于当前开发机的板端路径会被误判为不可列出；实体存在性由扫描/导出侧负责。
inline bool shouldListManagedFile(const QString& dataRoot, const QString& path)
{
    if (!isManagedDataPath(dataRoot, path)) return false;
    const QFileInfo fi(path);
    const QString name = fi.fileName();
    if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) return false;
    // face.db 是人员库/embedding，不是附件；附件仅限图片。
    if (fi.suffix().compare(QStringLiteral("db"), Qt::CaseInsensitive) == 0) return false;
    if (name.contains(QStringLiteral(".tmp")) || name.endsWith(QStringLiteral("~"))
        || name.endsWith(QStringLiteral("-journal")) || name.endsWith(QStringLiteral("-wal"))
        || name.endsWith(QStringLiteral("-shm"))) return false;
    const QString suffix = fi.suffix().toLower();
    if (suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")) {
        const QString record = QDir::cleanPath(dataRoot + QStringLiteral("/record"));
        return isPrivateFacePath(dataRoot, path)
            || cleanAbsolute(dataRoot, path).startsWith(record + QLatin1Char('/'));
    }
    return true;
}

inline bool canExportWithoutAdmin(const QString& dataRoot, const QString& path)
{
    return !isPrivateFacePath(dataRoot, path) && isManagedDataPath(dataRoot, path);
}

inline bool mayExportManagedFile(const QString& dataRoot, const QString& path,
                                  bool adminAuthorized)
{
    if (!isManagedDataPath(dataRoot, path) || !shouldListManagedFile(dataRoot, path))
        return false;
    return !isPrivateFacePath(dataRoot, path) || adminAuthorized;
}

// 具体 src 的租约，不用全局 busy 猜占用。路径规范化后再比较。
inline bool leasePathsContains(const QSet<QString>& leases, const QString& src)
{
    if (src.isEmpty()) return false;
    return leases.contains(QDir::cleanPath(QFileInfo(src).absoluteFilePath()));
}

inline bool pruneMissingEntries(QVariantList& files, const QSet<QString>& disk,
                                 const QSet<QString>& leased)
{
    int removed = 0;
    for (int i = files.size() - 1; i >= 0; --i) {
        const QString raw = files.at(i).toMap().value(QStringLiteral("path")).toString();
        if (raw.isEmpty()) continue; // mock 演示项不参与实体对账
        const QString path = QDir::cleanPath(raw);
        if (disk.contains(path) || leasePathsContains(leased, path)) continue;
        files.removeAt(i);
        ++removed;
    }
    return removed > 0;
}

} // namespace media_store_policy

struct MediaRecSession {
    QProcess* proc = nullptr;
    QString   path;
    QString   reason;
    bool      sim = false;
    bool      segmented = false;
    bool      stopping = false;
    QDateTime start;
    qint64   startMonoMs = 0;
    quint64  deviceLease = 0;
};

class MediaStore : public QObject {
    Q_OBJECT
public:
    explicit MediaStore(QObject* parent = nullptr);
    // 析构时把还在录的那几路收掉（SIGINT → EOS → 写 moov）。
    // 不收尾就会留下"有画面数据、缺 moov"的 mp4，播放器一律打不开。
    ~MediaStore() override;
    // K26 异常退出：等待超时后保留字节存储，绝不继续销毁已逻辑失效的对象。
    // 正常 delete 释放；标志在独立 shared 状态，由 worker 弱上下文续命。
    static void* operator new(std::size_t n) { return ::operator new(n); }
    static void operator delete(void* p) noexcept;
    static void operator delete(void* p, std::size_t) noexcept;

    QVariantList videoChannels() const { return m_video; }
    // ★ G-035（2026-12-09）：通道状态查询提升到媒体服务接口 —— 自检等装配层
    //   不再直接依赖 VideoView（QQuickItem 具体实现类）。
    //   channel 用界面口径 1/2；返回 configured/previewing/live/fps/status。
    QVariantMap  channelState(int channel) const;
    QVariantList fileList()      const { return m_files; }
    QString      storageInfo()   const;
    // 操作录像分段时长：界面直接读这个值（下拉框回显），改一下立刻生效并落盘。
    // 4 档（1/2/5/10 分钟）在界面里的下标，供下拉框定位
    int          recordLenIndex() const;
    int          recordLenSec() const { return m_recLenSec; }

    // 保留策略（SystemCheck/app_core 也会用，放 public）
    // ★ 2026-12-09 / 审计 G-081：统一配额口径 —— 这里只有"媒体四类"能自动裁剪；
    //   log / audit / face 三类**不进 trimType**，原因见下方条目（隐私与证据取舍）。
    static constexpr int kKeepRecords = 12;   // 只保留最近 12 段
    static constexpr int kMaxRecordMB = 6144; // 录像总容量上限 6GB（eMMC 装完系统约 11GB）
    static constexpr int kKeepShots   = 200;
    static constexpr int kMaxShotMB   = 512;
    static constexpr int kKeepReports = 60;
    static constexpr int kMaxReportMB = 256;
    static constexpr int kKeepConfigs = 30;
    static constexpr int kMaxConfigMB = 64;
    // --- 只统计、不自动清理的三类（storageInfo 上报占用，水位告警负责提醒）---
    //   data/log  ：logsys 写入侧已有滚动（run.log + run.log.1~5），媒体层再删会与写线程抢文件；
    //   data/audit：AuditLog 已有时间闸 + 体积闸（含 VACUUM），且审计是追责证据，
    //               "自动删最旧"可能抹掉事故当次的记录；
    //   data/face ：人脸照片是个人生物信息（隐私），只能由用户明确删除（G-014 的删除路径），
    //               屏侧静默清理可能删掉现场唯一一份授权底片。
    //   取舍：宁可盘满时反复告警（checkDiskWaterMark，500MB 水位），也不动这三类文件。
    static constexpr int kDiskWarnMB = 500;   // 剩余空间告警水位（MB）

public slots:
    void refreshVideo();
    // ★ 2026-12-14：视频源运行期热加载（热插拔自动显示，不重启进程）。
    //   每 2 秒重读一次 /run/ddcj-ipc.env（发现守护写的），内容变了才重建通道。
    void reloadVideoSources();
    void setRecordLen(const QString& len);
    void startEventRecord(int channel, const QString& reason);
    void stopEventRecord(int channel);
    void saveSnapshot(int channel);
    void refreshFiles();
    void exportFile(const QString& name);
    // ★ R2-M-29：人脸附件只可经已消费的管理员授权句柄导出。
    //   本函数不接受 QML 自报角色，也不接受密码/凭证字符串；调用方必须先在
    //   AppCore 的一次性授权会话中 consume，再把固定 actorName/actorRole 传入。
    void exportFileAuthorized(const QString& name, const QString& actorName,
                              const QString& actorRole);
    // ★ 2026-11-02 新增：删除单条文件（文件管理页的「删除」）。
    //   只删本机承诺目录下的实际文件；录制中、导出/抽帧租约中、无实体均拒绝。
    //   人脸附件只读展示/受控导出，删除仍走 FaceService 的按人员删除。
    void deleteFile(const QString& name);
    void registerFile(const QString& path, const QString& type);
    // 抽帧：请求 → 后台抽 → previewReady（QML 不再同步等）
    void requestPreview(const QString& name);

signals:
    void videoChanged();
    void fileChanged();
    // 录像时长被改（下拉框要跟着回显，页面重进也得是上次的值）
    void recordLenChanged();
    void userNotify(const QString& text, bool ok);
    void previewReady(const QString& name, const QVariantMap& data);

private:
    void loadLocalSettings();                 // 启动读回本地设置（data/settings.ini）
    void finishRecord(int channel, const QString& reason);
    // 录像进程真的退出之后才登记文件：SIGINT → gst 写 EOS/moov → 文件才完整。
    // 原来 stopRecorder() 在主线程 waitForFinished(6000)+kill+waitForFinished(1000)，
    // 最坏卡 7 秒；而 Modbus 超时判定和界面重绘都在同一个事件循环里，
    // 表现就是"点停止录像的瞬间误报通信中断"。现在改成信号驱动，不等。
    // ★ 第二轮审计 K29 / R2-M-25（2026-12-12）：带上进程终态。
    //   原来这个槽没有参数，`finished(int, ExitStatus)` 两个值在连接处被直接丢弃
    //   （写成 `[](int, QProcess::ExitStatus){ onRecorderExited(channel); }`），
    //   于是登记时只能看"文件 >1KB 就算成功" —— gst 被强杀/断流/编码器崩了，
    //   只要盘上留了 >1KB 的 MP4 就被当正常录像登记，用户到回放才发现放不出来。
    //   exitCode / crash 现在一路传到 registerRecording()，由 rec_validity.h 判定。
    void onRecorderExited(int channel, int exitCode = 0, bool crashed = false);
    // ★ 第二轮审计 K28 / R2-M-24（2026-12-12）：活动会话的**路径契约**收一处。
    //   原文缺陷：删盘/配额/扫描都不知道 `m_rec`；而手动删除用 `<stem>.mp4`
    //   去和实际 `<stem>_00.mp4` 比对 —— 分段保护必然失配，正在录的段能被删掉。
    //   现在四条路径（手动删除 / 配额淘汰 / 扫描清盘 / 单文件判定）统一查这一个函数，
    //   判据本体在 rec_session.h（纯逻辑，可单测）。
    //   返回所有活动会话的 base（不含扩展名），供 rec_session::isProtectedByActiveSession 用。
    QStringList activeSessionBases() const;
    // ★ R2-M-28：统一源文件租约。只登记具体 src 的规范绝对路径，不拿全局
    //   previewBusy/exportBusy 冒充“哪些文件被占用”；路径去重，同一 src 只有
    //   一个租约位。当前导出/抽帧各自单 worker，启动前都先查 busy，因此不会
    //   重复取得同一租约；若将来允许同 src 并发，必须先改成引用计数。
    //   主线程增删；delete/trim/扫描对账读取同一份集合。
    QStringList leasedPaths() const;
    bool leaseFile(const QString& src);
    void startFileExport(const QString& name, bool adminAuthorized,
                         const QString& actorName, const QString& actorRole);
    void releaseFile(const QString& src);
    // 文件是否在系统根 data 的承诺目录内；同时拒绝 data 根本身与路径穿越。
    static bool isManagedDataPath(const QString& path);
    static bool isPrivateFacePath(const QString& path);
    // M29 类型/隐私边界与目录判据。只扫描承诺目录，不递归 data 全树；
    // face.db 与临时/隐藏文件不进入文件台账；record 抓图沿用图片类型，
    // export/audit 沿用报表/审计，log 为日志，face 图片为人脸附件。
    static QString managedTypeForPath(const QString& path);
    static bool shouldListManagedFile(const QString& path);
    static bool canExportWithoutAdmin(const QString& path);
    // ★ 2026-12-10 / 审计 G-080：一次录制可能产出多段（splitmuxsink），
    //   逐段校验后登记；坏段（0 字节 / <1 KB）删除且不登记。
    void registerRecording(int channel, const QStringList& parts, bool sim, qint64 ms,
                           const QString& reason, const QString& procLog,
                           int exitCode = 0, bool crashed = false);
    void failRecordStart(int channel, const QString& why);
    void trimStorage();
    void trimType(const QString& type, int maxCount, int maxMB);
    // 录像累计容量**从文件列表推导**，不手工累加。
    // 手工 += / -= 那套在 2026-10-28 查出必然跑偏（尺寸串解析错），
    // 而 m_totalRecMB 是"6 GB 硬上限"唯一的判据 —— 判据一错，上限等于没有。
    void recalcRecMB();
    int  scanRecordDir();
    int  scanExportDir();
    int  scanAuxDirs();
    void reconcileManagedFiles();
    // ★ 2026-12-10 / 审计 G-076：按通道解析媒体源（spawnRecorder / saveSnapshot 共用）。
    //   优先级：该通道 rtsp → DDCJ_RECORD_URI（兼容老配置）→ 空（=测试画面/彩条）。
    //   dev 不做兜底（板载 MIPI 只按通道显式配）。
    static void resolveChannelSource(const QVariantMap& ch, QString* rtsp, QString* dev);
    // ★ 2026-12-10 / 审计 G-078：按通道取 depay 编码，DDCJ_IPC{idx}_CODEC 优先，
    //   回退全局 DDCJ_IPC_CODEC（都未设置 = h264，保持既有行为）。
    static QString channelCodec(int idx);
    // ★ 2026-12-10 / 审计 G-080：seg=true 时管线末端用 splitmuxsink 限时分段，
    //   location 写成 <stem>_%02d.mp4（每段独立 mp4 容器，坏一段不坏全程）。
    //   DDCJ_REC_SEG_SEC=0 可回退单文件（splitmuxsink 与个别编码器不兼容时用）。
    QProcess* spawnRecorder(int channel, const QString& path, bool seg,
                            bool* simOut, QString* err);
    void stopRecorder(int channel);          // 异步：SIGINT + 6s 兜底强杀，不阻塞
    // gstEncoder 只读缓存、绝不探测；探测在构造时的后台线程里跑（probeEncoder）。
    // 探测最坏 3 × 12 秒，放在主线程等于把界面和 Modbus 轮询一起按住。
    static QString gstEncoder(bool* probing = nullptr);
    static void    probeEncoder();
    // ★ 2026-12-09 / 审计 G-081：空间水位检查（5 分钟一次，首查延后 30s）。
    //   QStorageInfo 剩余 < kDiskWarnMB 时 userNotify；同一告警 1 小时只报一次。
    void checkDiskWaterMark();

    // ★ G-160（2026-12-10）——**保留未实施**：m_video / m_files 现在是
    //   QVariantList<QVariantMap>，每次改一个字段都要 toMap() 拆箱、改、整项回写
    //   （startEventRecord / onRecorderExited / trimType / addLocalFile 十余处）。
    //   目标形态：内部用显式结构体（struct VideoChannel { int id; QString name,
    //   rtsp, dev; bool online, rec; int rotate; } / struct MediaFile { QString name,
    //   size, time, type, path; bool sim; }），只在 QML 边界（videoChannels() /
    //   fileList() 返回处）做一次 QVariant 转换。
    //   为什么本轮不做：这是数据结构级重构，会同时触及 trim/配额/导出/登记全部路径，
    //   且需要为 QML 侧保持字段名与顺序完全不变（否则界面静默空白）。
    //   收益是"改字段不再整项回写 + 编译期字段拼写检查"，属于补测/重构批次
    //   （与 G-022 已抽的 media_logic 单测配合），列入后续。
    QVariantList m_video;
    QVariantList m_files;
    // ★ 2026-12-14：视频源热加载（热插拔自动显示）
    //   ipcSource：优先读 /run/ddcj-ipc.env（发现守护维护），文件不在才回退进程环境。
    //   buildVideoChannels：按当前配置重建两路通道描述。
    //   fingerprintOf：只比"源"（rtsp/dev），避免 rec 之类的瞬态字段触发无意义重建。
    static QString ipcSource(const QString& key);
    QVariantList   buildVideoChannels() const;
    static QString fingerprintOf(const QVariantList& list);
    QTimer* m_ipcPoll = nullptr;      // 2 秒轮询；不用 QFileSystemWatcher（原子 replace 会让监听失效）
    QString m_ipcFingerprint;         // 已应用配置的指纹
    QMap<int, QTimer*> m_recTimers;
    // 进行中的录制：通道 → 会话。用指针是因为 QProcess 不能拷贝，且要跨信号持有。
    QHash<int, MediaRecSession*> m_rec;
    // K26 D-01：析构在等待 worker 前先摘出录像会话；此后收尾不再依赖 owner。
    // 普通运行保持 QHash 所有权不变，只有退出路径调用 takeRecorderSessionsForShutdown。
    QHash<int, MediaRecSession*> takeRecorderSessionsForShutdown();
    // K26 D-01：录像收尾只依赖从 owner 摘出的会话值，不访问 MediaStore 成员。
    // 与 worker 等待共享同一个单调退出 deadline。
    void signalRecordersForShutdown(QHash<int, MediaRecSession*>& sessions);
    static void stopRecordersBlocking(QHash<int, MediaRecSession*> sessions,
                                      qint64 deadlineMonoMs);
    int  m_recLenSec = 120;          // 操作录像分段时长（默认 2 分钟）
    int  m_totalRecMB = 0;           // 已用录像容量
    bool m_recWarned = false;        // 无 IPC 时"录的是测试画面"只提示一次
    bool m_previewBusy = false;      // 后台抽帧在跑
    bool m_exportBusy  = false;      // 后台导出在跑
    // ★ R2-M-28：导出与抽帧共用的具体 src 路径租约（主线程增删）。
    //   m_exportBusy/m_previewBusy 仍只负责各自 worker 的并发限流，不再承担
    //   文件占用语义。多持有者时最后释放者才移除；规范化后再比较，避免
    //   record/./a.mp4 与 record/a.mp4 绕过同一把锁。
    QSet<QString> m_fileLeases;
    // K26：启动 worker 前建立弱上下文；线程结束/对象销毁均不留下悬空守卫。
    worker_lifecycle::LifetimeGate m_lifecycle;
    // A-31：构造期编码器探测也必须纳管，退出与其它 worker 共享同一预算。
    QPointer<QThread> m_encProbeThread;
    QPointer<QThread> m_previewThread;
    QPointer<QThread> m_exportThread;
    // gst 兜底抓图也在后台跑（阻塞最长约 15 秒），同一时刻只允许一张
    QPointer<QThread> m_snapThread;
    bool m_snapBusy = false;
    // ★ G-186（2026-12-10）：已删除死成员 kMbps（单路 1080p 码率估算 4 Mbps）。
    //   自 2026-10-28 起录像容量改以"盘上文件实际字节 / 列表尺寸串"为准，
    //   码率×时长只是历史估算口径，没有任何代码再读它 —— 留着会误导后人
    //   以为容量账还走码率。若需要留档：4 Mbps ≈ 0.5 MB/s，2 路 ≈ 3.6 GB/h。
    // ★ 2026-12-09 / 审计 G-081：水位定时器与"上次告警时间"（1 小时去重）。
    //   水位恢复后清空时间戳 —— 下次再降下去要能立刻再报，而不是等下个整点。
    QTimer*   m_diskTimer = nullptr;
    QDateTime m_diskWarnAt;
};
