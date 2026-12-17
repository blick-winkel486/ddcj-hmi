// ============================================================
// 媒体服务实现（视频通道 / 录像 / 文件管理）
// ============================================================

#include "media_store.h"
#include "frame_watch.h"   // K39：停止预算使用单调时钟
#include "ai_device_lease.h" // M22：录像/抓图与 AI 共用设备节点租约
#include "backend_util.h"
#include "media_files.h"
#include "media_logic.h"
#include "media_pipeline.h"   // ★ 2026-12-14：分段 location 含 %02d，只能拼接不能进 arg()
#include "ai_cfg.h"           // ★ 2026-12-14：主→子码流推导（柜内异常取子码流）
#include "rec_validity.h"    // ★ K29：录像/抽帧产物有效性判据（纯逻辑，可单测）
#include "rec_session.h"     // ★ K28：活动会话路径契约（纯逻辑，可单测）
#include "videoview.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>      // ★ G-186 核实：在用（hasFreeSpace / checkDiskWaterMark / storageInfo），不删
#include <QPointer>          // G-021：后台线程回投时守卫"对象是否还活着"
#include <QThread>
#include <QTimer>
#include <QUrl>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>       // ★ K31：fsync 失败要报 errno 的真实含义（ENOSPC/EIO/…）
#include <cstring>      // std::strerror
#include <cstddef>
#endif

#ifdef Q_OS_UNIX
#  include <signal.h>        // 录像收尾要发 SIGINT（见 stopRecorder 注释）
#endif

// 文件列表追加（定义在本文件后部；这里先声明，path/sim 有默认值）
static void addLocalFile(QVariantList& list, const QString& name,
                         const QString& size, const QString& type,
                         const QString& path = QString(), bool sim = false);

void MediaStore::operator delete(void* p) noexcept
{
    if (!p) return;
    if (worker_lifecycle::takePreservedAddress(p)) return;
    ::operator delete(p);
}

void MediaStore::operator delete(void* p, std::size_t) noexcept
{
    MediaStore::operator delete(p);
}

MediaStore::MediaStore(QObject* parent) : QObject(parent)
{
    // 编码器探测提前到后台：它要真跑三条 gst 管线（最坏 3 × 12 秒），
    // 等第一次录像再做就会把主线程连 Modbus 轮询一起按住（表现是"通信中断"）。
    // A-31：保存探测线程，析构统一请求中断/有界等待，不再成为漏网线程。
    QThread* encProbe = QThread::create([] { MediaStore::probeEncoder(); });
    QObject::connect(encProbe, &QThread::finished, encProbe, &QObject::deleteLater);
    m_encProbeThread = encProbe;
    encProbe->start();
    // 视频两路：源由 buildVideoChannels() 统一构造（见下方"视频源热加载"）。
    m_video = buildVideoChannels();
    m_ipcFingerprint = fingerprintOf(m_video);
    // ★ 2026-12-14：热插拔自动显示 —— 相机插上/拔掉/换地址，发现守护只改
    //   /run/ddcj-ipc.env，这里每 2 秒重读一次，变了就重建通道并 emit videoChanged，
    //   全程不重启进程（原来必须重启 HMI 才能换源，画面会闪一下且回首页）。
    //   不用 QFileSystemWatcher：守护用 os.replace 原子替换，inotify 监听会失效；
    //   文件在 tmpfs 上只有几行，2 秒读一次的开销可忽略。
    m_ipcPoll = new QTimer(this);
    m_ipcPoll->setInterval(2000);
    connect(m_ipcPoll, &QTimer::timeout, this, &MediaStore::reloadVideoSources);
    m_ipcPoll->start();

    // 出厂演示条目：只有名字没有文件（path 为空、sim=true），
    // 文件管理页会标"模拟"，避免运维以为盘上真有这三个文件。
    // ★ 判据必须是「显式选了 Mock」（DDCJ_MODBUS=none|mock），不能是「变量未设置」：
    //   2026-11-16 起 DDCJ_MODBUS 缺省 = 真机 RTU，用 isEmpty 判断会把这三条
    //   铺到真机上 —— 正是 2026-10-30「看着像文件丢了」那次的复现条件。
    const QString modbusEp = qEnvironmentVariable("DDCJ_MODBUS").trimmed();
    const bool mockMode = modbusEp.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0
                       || modbusEp.compare(QStringLiteral("mock"), Qt::CaseInsensitive) == 0;
    if (mockMode) {
        m_files = QVariantList{
            QVariantMap{{"name","局放报表_2026Q4.xlsx"},{"size","64 KB"},{"time","10-24 09:15"},{"type","报表"},{"path",""},{"sim",true}},
            QVariantMap{{"name","温度历史_上触臂A_近30天.csv"},{"size","12 KB"},{"time","10-24 00:00"},{"type","报表"},{"path",""},{"sim",true}},
            QVariantMap{{"name","config_backup.json"},{"size","3 KB"},{"time","10-20 14:22"},{"type","配置"},{"path",""},{"sim",true}}
        };
    } else {
        m_files = QVariantList{};
    }

    // ★ G-198（2026-12-10）——**扫盘挪后台的方案已评估、本轮不实施**：
    //   现状：构造在主线程同步扫 data/record + data/export（各一次 entryInfoList
    //   逐条 stat），再做一次 trim（含删除）。文件上千时首屏会被按住几百 ms；
    //   实测当前 12 段录像 + 60 份报表规模无感，所以不抢在本轮改。
    //   方案（改动面大，需保证与 QML 绑定的 m_files 只在主线程改）：
    //     ① 后台线程只做**纯 IO**：遍历目录产出 {path,size,mtime} 列表（不碰成员）；
    //     ② 结果经 QPointer 守卫回投主线程，在主线程做"合并 + 去重 + prepend"；
    //     ③ trim 仍在主线程（它会删文件并改列表），但输入来自后台扫描结果；
    //     ④ 启动到扫描回投之间列表为空 → 文件页显示"正在扫描…"（需 QML 配合）。
    //   ③④ 都触及 QML 契约，且与 G-161（去重/排序）同批做更划算 —— 列入后续。
    //
    // 已用录像容量重启后要能续上：只记账不扫盘的话，每次重启 m_totalRecMB 归 0，
    // 12 段 / 6GB 的保留策略就形同虚设，eMMC 会被慢慢写满。
    // ★ 2026-10-28 起这一步顺带把盘上文件也登记进列表（scanRecordDir）。
    //   原来只算容量不登记，重启后会出现"已用 120 MB"却"0 段"的自相矛盾，
    //   而且盘上有 mp4 却看不了、导不出 —— 与"回看上次操作"的需求直接冲突。
    const int n = scanRecordDir();
    if (n > 0)
        qInfo() << "[录像] 启动扫描：找回" << n << "条，占用" << m_totalRecMB << "MB";
    scanExportDir();
    scanAuxDirs();
    // 启动就淘汰一次：盘上可能已经超配额（上一版没有配额、或者从别处拷进来的文件）。
    // 只在下一次录像/抓图时才淘汰的话，超额文件可能永远清不掉，而 eMMC 空间
    // 是一点一点没的 —— 现场只会看到"存不下"却不知道是谁占的。
    trimStorage();

    // 本地设置最后读：它只影响"下一次录像录多久"，不参与上面的扫描/淘汰
    loadLocalSettings();

    // ★ 2026-12-09 / 审计 G-081：空间水位主动告警。
    //   自检页的"剩余空间"要人点进去才看得到，而 eMMC 写满是现场事故
    //   （录像/审计/导出一起报"写不进去"，现场只以为是设备坏了）。
    //   5 分钟查一次（VeryCoarseTimer 省唤醒）；首查延后 30 秒，避开启动扫描与首帧。
    m_diskTimer = new QTimer(this);
    m_diskTimer->setTimerType(Qt::VeryCoarseTimer);
    connect(m_diskTimer, &QTimer::timeout, this, &MediaStore::checkDiskWaterMark);
    m_diskTimer->start(5 * 60 * 1000);
    QTimer::singleShot(30 * 1000, this, &MediaStore::checkDiskWaterMark);

    // ★ G-157（2026-12-10）：启动快照两个**测试钩子**并告警 —— 它们会改变生产行为
    //   （DDCJ_REC_SECS 覆盖录像时长、DDCJ_FAKE_USB_DIR 把普通目录当 U 盘"导出成功"），
    //   只靠注释提醒"交付前必须 unset"很容易漏。这里把一句话写进 run.log，
    //   交付巡检一眼可见；功能本身不动（自测仍可用）。
    {
        const char* hooks[] = { "DDCJ_REC_SECS", "DDCJ_FAKE_USB_DIR" };
        for (const char* k : hooks) {
            if (qEnvironmentVariableIsSet(k))
                qWarning().noquote() << "[媒体] 测试钩子已启用（仅自测用，生产环境必须 unset）:"
                                     << k << "=" << qEnvironmentVariable(k);
        }
    }
}

int MediaStore::scanRecordDir() {
    const QString recDir = QCoreApplication::applicationDirPath() + QStringLiteral("/data/record");
    QDir d(recDir);
    if (!d.exists()) return 0;

    // ★ 2026-12-10 / 审计 G-080：启动清盘。崩溃/断电/被强杀留下的录像段里，
    //   0 字节的一定是废件（moov 连头都没写），删掉并告警；明显残缺（<1 KB，
    //   连 ftyp+moov 都放不下）的保留（可能是可 salvage 的段），只提示。
    //   非 0 的正常段不动 —— 宁可留一个打不开的文件，也不误删现场证据。
    int cleaned = 0, suspect = 0;
    // ★ K28：启动清盘理论上不该有活动会话，但这个函数将来若被别处调用
    //   （例如"立刻清理"按钮 / 故障恢复路径），无保护地删 0 字节文件就会
    //   把正在写的段删掉。成本极低，加一道门禁。
    const QStringList liveBases = activeSessionBases();
    for (const QFileInfo& fi : d.entryInfoList(QStringList{QStringLiteral("*.mp4")}, QDir::Files)) {
        if (rec_session::isProtectedByActiveSession(fi.absoluteFilePath(), liveBases)) {
            qWarning() << "[录像] 该段属于正在进行的录像，清盘跳过:" << fi.fileName();
            continue;
        }
        const qint64 sz = fi.size();
        if (sz == 0) {
            if (QFile::remove(fi.absoluteFilePath())) {
                ++cleaned;
                qWarning() << "[录像] 启动清理 0 字节录像段:" << fi.fileName();
            } else {
                qWarning() << "[录像] 0 字节录像段删不掉（只读文件系统？）:" << fi.fileName();
            }
        } else if (sz < 1024) {
            ++suspect;
            qWarning() << "[录像] 录像段疑似残缺（" << sz << "字节），已保留，可能需 salvage:"
                       << fi.fileName();
        }
    }
    if (cleaned > 0 || suspect > 0)
        qWarning() << "[录像] 启动清盘：删除" << cleaned << "个 0 字节段，保留" << suspect
                   << "个疑似残缺段";
    // 容量以盘上为准：列表里那些"只有登记没有文件"的出厂演示条目不能算进去。
    qint64 bytes = 0;
    for (const QFileInfo& fi : d.entryInfoList(QStringList{QStringLiteral("*.mp4")}, QDir::Files))
        bytes += fi.size();
    m_totalRecMB = int(bytes / 1048576);

    // ★ G-161（2026-12-10）：排序键从 QDir::Time（只到秒，同秒多文件顺序由文件系统
    //   返回顺序决定，不稳定）改为 (lastModified, fileName)，升序遍历 + prepend，
    //   结果仍是"最新在最上面"，但同秒多文件也有确定顺序（可回归、可对账）。
    // ★ G-040（2026-12-10）：扫描/排序/去重/条目构造收在 media_files（台账模块）。
    const QFileInfoList list = media_files::sortedEntries(
        recDir, QStringList{QStringLiteral("*.mp4"), QStringLiteral("*.jpg")});
    QSet<QString> known = media_files::knownPaths(m_files);
    int added = 0;
    // ★ 第二轮审计 K28（2026-12-12）：**正在写入的段不登记**。
    //   原文第 ④ 点就是这条：`scanRecordDir` 同时服务构造与手动"刷新列表"，
    //   而它不排除 `m_rec` —— splitmuxsink 正在写 `<stem>_00.mp4` 时用户点一下刷新，
    //   这个**未完成的文件**就被登记进台账，随后可以抽帧/导出/被配额删。
    //   原文要求"活动文件只在进程 EOS 完成并校验后进入台账"，这里正是那个门。
    //   跳过登记不影响容量统计（bytes 已按盘上算），只是它暂时不可见/不可操作。
    //   复用本函数开头已算好的 liveBases（同一个函数内不会新增会话）。
    for (const QFileInfo& fi : list) {
        const QString full = fi.absoluteFilePath();
        if (rec_session::isProtectedByActiveSession(full, liveBases)) {
            qInfo() << "[文件] 该文件属于正在进行的录像，暂不登记（完成后再入台账）:"
                    << fi.fileName();
            continue;
        }
        if (known.contains(full)) continue;
        const bool isVid = fi.suffix().compare(QStringLiteral("mp4"), Qt::CaseInsensitive) == 0;
        // sim 说的是"画面是不是测试彩条"。盘上文件没记这个信息，
        // 只能按当前部署判断：一路 IPC 都没配，录下来的必然是 videotestsrc 画面。
        // ★ 2026-10-30 修：旧判据只看 DDCJ_RECORD_URI，而现场配的是
        //   DDCJ_IPC1_URL/DDCJ_IPC2_URL → 真拍的图和录像重启后被标成「测试画面」，
        //   等于把真数据说成假的（和"把假的标成真的"一样是错）。
        // ★ 2026-12-09 / G-020：配了 DDCJ_IPCn_DEV（板载 MIPI）同属真源，
        //   不能因为没有 RTSP 地址就把 MIPI 录下的文件标成「测试画面」。
        const bool sim = qEnvironmentVariable("DDCJ_IPC1_URL").trimmed().isEmpty()
                      && qEnvironmentVariable("DDCJ_IPC2_URL").trimmed().isEmpty()
                      && qEnvironmentVariable("DDCJ_IPC1_DEV").trimmed().isEmpty()
                      && qEnvironmentVariable("DDCJ_IPC2_DEV").trimmed().isEmpty()

                      && qEnvironmentVariable("DDCJ_RECORD_URI").trimmed().isEmpty();
        m_files.prepend(media_files::makeEntry(
            fi, isVid ? QStringLiteral("录像") : QStringLiteral("图片"), sim));
        known.insert(full);
        ++added;
    }
    if (added > 0) {
        emit fileChanged();
        qInfo() << "[文件] 扫盘登记" << added << "条（" << recDir << "）";
    }

    // ★ 以盘为准，摘掉"盘上已经没了"的条目（2026-11-24 修）。
    //   原来这里只做「加」不做「减」：文件被循环覆盖、被外部删掉、或导出后手工清理，
    //   列表里那条还留着原 path —— 文件管理页就会出现点「导出」报"只有登记记录、
    //   没有实际文件"、点「预览」报"文件不存在"的幽灵条目，而且只有重启才消失。
    //   path 为空的演示条目本来就没有实体，不参与这条。
    int pruned = 0;
    for (int i = m_files.size() - 1; i >= 0; --i) {
        const QString p = m_files.at(i).toMap().value(QStringLiteral("path")).toString();
        if (!p.isEmpty() && !QFile::exists(p)) { m_files.removeAt(i); ++pruned; }
    }
    if (pruned > 0) {
        emit fileChanged();
        qInfo() << "[文件] 摘掉盘上已不存在的条目" << pruned << "条";
    }
    return added;
}


MediaStore::~MediaStore() {
    // K26 D-01：先停新任务、失效迟到回投，并把录像会话摘成独立值。
    // 后续 worker 等待和录像 EOS 收尾只操作局部状态，不沿 owner 析构栈访问成员。
    m_lifecycle.detach();
    QThread* workers[4] = { m_encProbeThread.data(), m_previewThread.data(),
                            m_exportThread.data(), m_snapThread.data() };
    for (QThread* t : workers)
        if (t) t->requestInterruption();

    const auto deadline = worker_lifecycle::Clock::now() + std::chrono::seconds(8);
    QHash<int, MediaRecSession*> sessions = takeRecorderSessionsForShutdown();
    // 先给所有录像进程发 SIGINT，让 EOS/moov 与 worker 取消并行推进。
    signalRecordersForShutdown(sessions);
    // 同一 steady_clock 终点同时约束 worker 与录像 EOS，不能分别新建预算。
    const qint64 stopDeadlineMs = frame_watch::monotonicMs()
        + std::chrono::duration_cast<std::chrono::milliseconds>(
              deadline - worker_lifecycle::Clock::now()).count();

    bool timedOut = false;
    for (QThread* t : workers) {
        if (!t || !t->isRunning()) continue;
        const int left = worker_lifecycle::remainingWaitMs(
            deadline, worker_lifecycle::Clock::now(), 8000);
        if (left <= 0 || !t->wait(left)) timedOut = true;
    }
    if (timedOut) {
        // 阻塞调用不能强杀。仅设置独立 shared 状态保留 owner 字节存储，
        // 不再访问任何成员；录像收尾仍由下面的独立会话值完成。
        qWarning() << "[媒体] 后台线程退出超时：保留服务存储并丢弃迟到结果";
        worker_lifecycle::markPreservedAddress(this);
    }
    // 录像收尾不访问 this；只消费同一 deadline 的剩余预算，不能重置成新的 7s。
    stopRecordersBlocking(sessions, stopDeadlineMs);
}

void MediaStore::refreshVideo()   { emit videoChanged(); }

// ------------------------------------------------------------
// ★ 2026-12-14：视频源热加载（热插拔自动显示，不重启进程）
// ------------------------------------------------------------
// 地址来源优先级：
//   1) /run/ddcj-ipc.env —— 自动发现守护（ddcj-ipc-discover.py）维护，运行期会变。
//      **文件存在时它就是唯一权威**：里面没有某个键代表那一路当前没接，
//      不能回退去读进程环境变量里的旧地址，否则拔掉相机后界面还挂着旧流。
//   2) 进程环境变量 —— 文件不在（没装守护 / 手工起进程调试）时沿用老口径。
QString MediaStore::ipcSource(const QString& key)
{
    QFile f(QStringLiteral("/run/ddcj-ipc.env"));
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray name = key.toUtf8() + '=';
        const QList<QByteArray> lines = f.readAll().split('\n');
        for (const QByteArray& raw : lines) {
            const QByteArray line = raw.trimmed();
            if (line.isEmpty() || line.startsWith('#'))
                continue;
            if (!line.startsWith(name))
                continue;
            QByteArray v = line.mid(name.size()).trimmed();
            if (v.size() >= 2 && v.startsWith('"') && v.endsWith('"'))
                v = v.mid(1, v.size() - 2);
            return QString::fromUtf8(v).trimmed();
        }
        return QString();
    }
    return qEnvironmentVariable(key.toUtf8().constData()).trimmed();
}

QVariantList MediaStore::buildVideoChannels() const
{
    const QString ipc1 = ipcSource(QStringLiteral("DDCJ_IPC1_URL"));
    const QString ipc2 = ipcSource(QStringLiteral("DDCJ_IPC2_URL"));
    // ★ 2026-12-14：子码流地址。
    //   来源优先级：DDCJ_IPCn_SUB_URL（/run/ddcj-ipc.env 或进程环境）→ 由主码流推导
    //   （只把 `_stream=0` 换成 1）。推不出就留空 —— 柜内检测会回退主码流并告警，
    //   不会静默降级。
    QString sub1 = ipcSource(QStringLiteral("DDCJ_IPC1_SUB_URL"));
    QString sub2 = ipcSource(QStringLiteral("DDCJ_IPC2_SUB_URL"));
    if (sub1.isEmpty()) sub1 = ai_cfg::substreamUrl(ipc1);
    if (sub2.isEmpty()) sub2 = ai_cfg::substreamUrl(ipc2);

    // ★ 预览用哪一路：默认主码流（与改造前一致）；DDCJ_PREVIEW_SRC=sub 才切子码流。
    //   ⚠ 录像**永远**用主码流（resolveChannelSource 读的是 rtsp 键），
    //   所以这里另开一个 previewRtsp 键，不要动 rtsp。
    const QString previewMode = qEnvironmentVariable("DDCJ_PREVIEW_SRC").trimmed().toLower();
    const bool previewSub = (previewMode == QLatin1String("sub"));
    const QString pv1 = (previewSub && !sub1.isEmpty()) ? sub1 : ipc1;
    const QString pv2 = (previewSub && !sub2.isEmpty()) ? sub2 : ipc2;
    // ★ 2026-12-09 / 审计 G-020：板载 MIPI（v4l2）源，默认不启用 ——
    //   只有显式设 DDCJ_IPCn_DEV=/dev/videoN 才走 v4l2src。不配 = 完全保持原行为。
    //   ⚠ /dev/video0 被 AI（AiVision 预热/取帧）独占：v4l2 一般只允许单会话，
    //     AI 在跑时同时开媒体预览/录像会互相顶掉（后开的那路报设备忙）。
    //     现场要"AI 与预览二选一"，别两个一起配。
    //   DEV / ROTATE 是部署期参数，不在守护的热更新范围内，仍读进程环境。
    const QString ipc1Dev = qEnvironmentVariable("DDCJ_IPC1_DEV").trimmed();
    const QString ipc2Dev = qEnvironmentVariable("DDCJ_IPC2_DEV").trimmed();
    // 画面翻转：吸顶/倒装的摄像头常需要 180°（DDCJ_IPCn_ROTATE=180）。
    const int rot1 = qEnvironmentVariableIntValue("DDCJ_IPC1_ROTATE");
    const int rot2 = qEnvironmentVariableIntValue("DDCJ_IPC2_ROTATE");
    return QVariantList{
        QVariantMap{{"id",1},{"name","断路器室"},{"rtsp",ipc1},{"dev",ipc1Dev},
                    {"subRtsp",sub1},{"previewRtsp",pv1},
                    {"previewSrc", previewSub && !sub1.isEmpty() ? "子码流" : "主码流"},
                    {"online",!ipc1.isEmpty() || !ipc1Dev.isEmpty()},{"rec",false},{"rotate",rot1}},
        QVariantMap{{"id",2},{"name","电缆室"},  {"rtsp",ipc2},{"dev",ipc2Dev},
                    {"subRtsp",sub2},{"previewRtsp",pv2},
                    {"previewSrc", previewSub && !sub2.isEmpty() ? "子码流" : "主码流"},
                    {"online",!ipc2.isEmpty() || !ipc2Dev.isEmpty()},{"rec",false},{"rotate",rot2}}
    };
}

QString MediaStore::fingerprintOf(const QVariantList& list)
{
    QString fp;
    for (const QVariant& v : list) {
        const QVariantMap m = v.toMap();
        fp += QString::number(m.value(QStringLiteral("id")).toInt()) + QLatin1Char(':')
            + m.value(QStringLiteral("rtsp")).toString() + QLatin1Char('|')
            + m.value(QStringLiteral("dev")).toString() + QLatin1Char('|')
            // ★ 2026-12-14：子码流 / 预览源也要进指纹，否则改了配置热加载不生效
            + m.value(QStringLiteral("subRtsp")).toString() + QLatin1Char('|')
            + m.value(QStringLiteral("previewRtsp")).toString() + QLatin1Char('\n');
    }
    return fp;
}

void MediaStore::reloadVideoSources()
{
    QVariantList next = buildVideoChannels();
    const QString fp = fingerprintOf(next);
    if (fp == m_ipcFingerprint)
        return;                     // 配置没变：什么都不做，不打扰正在跑的画面
    m_ipcFingerprint = fp;

    // 只换源，保留"录像中"这类瞬态字段，避免热更新把界面状态清掉
    for (QVariant& v : next) {
        QVariantMap m = v.toMap();
        const int id = m.value(QStringLiteral("id")).toInt();
        for (const QVariant& old : m_video) {
            const QVariantMap o = old.toMap();
            if (o.value(QStringLiteral("id")).toInt() == id) {
                m[QStringLiteral("rec")] = o.value(QStringLiteral("rec"), false);
                break;
            }
        }
        v = m;
    }
    m_video = next;

    for (const QVariant& v : m_video) {
        const QVariantMap m = v.toMap();
        const QString rtsp = m.value(QStringLiteral("rtsp")).toString();
        const QString dev  = m.value(QStringLiteral("dev")).toString();
        QString src;
        if (!rtsp.isEmpty()) {
            // 只打主机端口，绝不打完整 URL（里面带相机口令）
            const QUrl u(rtsp);
            src = u.host().isEmpty()
                      ? QStringLiteral("RTSP")
                      : u.host() + QLatin1Char(':') + QString::number(u.port());
        } else if (!dev.isEmpty()) {
            src = dev;
        } else {
            src = QStringLiteral("无源（未接入）");
        }
        qInfo().noquote() << QStringLiteral("[媒体] 视频源热更新 通道%1 <- %2")
                                 .arg(m.value(QStringLiteral("id")).toInt()).arg(src);
    }
    emit videoChanged();
}

// ★ R2-M-28/M-29：路径与隐私判据只依赖路径本身，不依赖台账/ busy 标志。
//   data 根目录本身不允许（否则 data/settings.ini 等也会变成“可删媒体”）。
//   规范绝对路径必须仍位于 data 内，拒绝 ../ 与“只是前缀相同”的兄弟目录。
bool MediaStore::isManagedDataPath(const QString& path)
{
    return media_store_policy::isManagedDataPath(
        QCoreApplication::applicationDirPath() + QStringLiteral("/data"), path);
}

bool MediaStore::isPrivateFacePath(const QString& path)
{
    return media_store_policy::isPrivateFacePath(
        QCoreApplication::applicationDirPath() + QStringLiteral("/data"), path);
}

QString MediaStore::managedTypeForPath(const QString& path)
{
    return media_store_policy::managedTypeForPath(
        QCoreApplication::applicationDirPath() + QStringLiteral("/data"), path);
}

bool MediaStore::shouldListManagedFile(const QString& path)
{
    return media_store_policy::shouldListManagedFile(
        QCoreApplication::applicationDirPath() + QStringLiteral("/data"), path);
}

bool MediaStore::canExportWithoutAdmin(const QString& path)
{
    return media_store_policy::canExportWithoutAdmin(
        QCoreApplication::applicationDirPath() + QStringLiteral("/data"), path);
}

QStringList MediaStore::leasedPaths() const
{
    return m_fileLeases.values();
}

bool MediaStore::leaseFile(const QString& src)
{
    if (src.isEmpty() || !QFileInfo::exists(src)) return false;
    const QString full = QDir::cleanPath(QFileInfo(src).absoluteFilePath());
    const int before = m_fileLeases.size();
    m_fileLeases.insert(full);
    return m_fileLeases.size() != before;
}

void MediaStore::releaseFile(const QString& src)
{
    if (src.isEmpty()) return;
    m_fileLeases.remove(QDir::cleanPath(QFileInfo(src).absoluteFilePath()));
}

// ★ K28：把所有活动会话的 base 汇总出来（一次录制 = 一个 base）。
//   为什么每次现算而不是维护一个成员列表：录制的起停有十几条路径
//   （startEventRecord / stopRecorder / failRecordStart / onRecorderExited / 析构…），
//   维护第二份状态必然与 m_rec 不同步 —— 而"不同步"的表现就是保护失效。
//   现算是 O(活动路数)，最多 2-3 项，代价可以忽略。
QStringList MediaStore::activeSessionBases() const
{
    QStringList bases;
    for (auto it = m_rec.constBegin(); it != m_rec.constEnd(); ++it) {
        const MediaRecSession* r = it.value();
        if (!r || r->path.isEmpty()) continue;
        bases << rec_session::baseOf(r->path);
    }
    return bases;
}

// ★ G-035（2026-12-09）：把"这一路配了没有 / 在不在预览 / 出没出帧"封在媒体层。
//   原来 AppCore 自检直接 VideoView::instanceFor(...)，装配根因此耦合 QQuickItem 实现类。
//   登记键与预览页/抓图保持一致：IPC 用 RTSP 地址、板载 MIPI 用 /dev/videoN。
QVariantMap MediaStore::channelState(int channel) const
{
    QVariantMap out{
        {QStringLiteral("configured"), false},
        {QStringLiteral("previewing"), false},
        {QStringLiteral("live"), false},
        {QStringLiteral("fps"), 0},
        {QStringLiteral("status"), QStringLiteral("未接入")}
    };
    QVariantMap ch;
    for (const QVariant& v : m_video) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toInt() == channel) { ch = m; break; }
    }
    if (ch.isEmpty()) return out;
    QString uri, dev;
    resolveChannelSource(ch, &uri, &dev);
    if (uri.isEmpty() && dev.isEmpty()) return out;
    out.insert(QStringLiteral("configured"), true);
    const QString srcKey = uri.isEmpty() ? dev : uri;
    if (VideoView* vv = VideoView::instanceFor(srcKey)) {
        out.insert(QStringLiteral("previewing"), true);
        out.insert(QStringLiteral("live"), vv->live());
        out.insert(QStringLiteral("fps"), vv->fps());
        out.insert(QStringLiteral("status"), vv->status());
    } else {
        out.insert(QStringLiteral("status"), QStringLiteral("未在预览"));
    }
    return out;
}

// 操作录像时长 = 屏侧本地参数（主板点表里没有这个寄存器），所以"保存"的落点
// 是本机 data/settings.ini。原来只改内存变量，服务一重启就回 2 分钟，
// 界面又写死 currentIndex: 1，看着像"保存没生效" —— 现在改一次就落盘、启动读回。
int MediaStore::recordLenIndex() const {
    // ★ 2026-12-09 / G-022：分档抽到 media_logic（单测钉死 90/91/210/421/600/9999）
    return media_logic::recordLenIndexFromSec(m_recLenSec);
}

void MediaStore::setRecordLen(const QString& len) {
    bool ok = false;
    int v = len.left(2).trimmed().toInt(&ok);   // leftRef 是 Qt5 专有, Qt6 已移除
    // ★ G-022：v*60 之后统一夹取（60..600 之外回默认 120），与读回口径一致
    const int sec = media_logic::clampRecordLenSec((ok && v > 0) ? v * 60 : 120);
    if (sec == m_recLenSec) {                   // 没变就别写盘
        emit recordLenChanged();
        return;
    }
    m_recLenSec = sec;
    QSettings s(QCoreApplication::applicationDirPath() + QStringLiteral("/data/settings.ini"),
                QSettings::IniFormat);
    s.setValue(QStringLiteral("video/recordLenSec"), m_recLenSec);
    s.sync();
    qInfo() << "[视频] 操作录像时长 ->" << len << "(=" << m_recLenSec << "s，已写入 data/settings.ini)";
    emit recordLenChanged();
}

void MediaStore::loadLocalSettings() {
    QSettings s(QCoreApplication::applicationDirPath() + QStringLiteral("/data/settings.ini"),
                QSettings::IniFormat);
    const int raw = s.value(QStringLiteral("video/recordLenSec"), 120).toInt();
    // 越界值不采信：配置被手改坏了也不能让录像录成 3 天。
    // ★ G-022：夹取规则抽到 media_logic::clampRecordLenSec（单测覆盖 59/60/600/601/9999）
    const int clamped = media_logic::clampRecordLenSec(raw);
    // ★ G-158（2026-12-10）：界面下拉只有 1/2/5/10 分钟四档。手改成 96 秒时，
    //   原实现只做"越界夹取"（96 合法、原样保留）→ 下拉按 recordLenIndexFromSec(96)=1
    //   回显"2 分钟"，实际却录 96 秒 —— 回显与实际时长不一致。现在吸附到最近标称档
    //   并写回 settings.ini，让"界面显示 = 实际时长 = 落盘值"三者一致。
    static const int kNominalSec[] = { 60, 120, 300, 600 };
    const int nominal = kNominalSec[qBound(0, media_logic::recordLenIndexFromSec(clamped), 3)];
    if (nominal != raw) {
        qWarning() << "[视频] settings.ini 的录像时长" << raw << "s 不是标称档，已吸附为"
                   << nominal << "s（写回 data/settings.ini）";
        s.setValue(QStringLiteral("video/recordLenSec"), nominal);
        s.sync();
    }
    m_recLenSec = nominal;
    qInfo() << "[视频] 操作录像时长读回" << m_recLenSec << "s（data/settings.ini）";
}

// ============================================================
// 事件触发录像（需求确认文档 + 容量账）：
//   「操作过程录像」有人操作柜内时录柜内 IPC，一次几分钟一段，只保留最近 12 段；
//   「告警短录」   告警触发后 8s（不含触发前画面）；
//   「存储/导出」  存本板 eMMC，插 U 盘导出（文件管理页第二步）。
//   ★ 2026-12-09 更正（G-019）：原口径「前3s+后5s」与实现不符，触发前画面物理上
//     拿不到（触发时刻才拉 RTSP 建连）；现口径=触发后 8 秒。真预录需常驻环形缓冲，
//     代价是长期占一路解码 + 内存（2026-12-14 实测：会话数不是瓶颈），列入后续。
//   ★ 不是 7x24 常态录像：eMMC 装完系统约 11GB，加总容量上限 6GB 兜底。
//
// ★ 2026-10-28 起真落盘。之前这里从头到尾没生成过 mp4，只往列表塞一条
//   "≈60 MB"的估算记录，日志却写"已存 eMMC"——用户去 eMMC 找不到，
//   拿它算容量账更是错的。现在用外部 GStreamer 真录（板上没有 QtMultimedia，
//   但有 gst-launch-1.0 + mpph264enc 硬编）。
//   没有 IPC 地址时退回 videotestsrc 生成带时间戳的测试画面，并在条目上
//   标 sim=true，界面显示"测试画面"，不会和真监控混淆。
// ============================================================
// 把 pipeline 描述拆成 gst-launch 的 argv。
// ★ 实测（2026-10-28，板上）：这个版本的 gst-launch **不接受"整条 pipeline
//   作为一个 argv"** —— 传单串会报"错误管道: 语法错误"，按空格拆成多个 argv
//   就正常。命令行手测时是 shell 帮它分的词，所以看不出这个坑；
//   用 QProcess 直接 exec 就会踩到，而且报错只有一句"语法错误"，很难猜。
//   代价：参数值里不能有空格（我们的路径都是 data/record 下，不含空格）。
// 测试画面（无 IPC）的录像 pipeline。探测和实际录制**共用这一份**，
// 避免"探测用的管线能过、实际录的管线不过"——那个坑刚踩过。
// ★ timeoverlay 只能配 x264enc：实测 RK3568 上 mpph264enc + timeoverlay
//   会产出 595 字节的空容器（有 ftyp/moov、零个 sample），去掉 timeoverlay
//   立刻正常（5 秒 255 KB）。硬编对 timeoverlay 输出的 caps 处理不了。
//   所以用 mpp 时不叠时间戳，靠文件名里的时间戳（yyyyMMdd_hhmmss）定位。
// ★ 2026-12-10 / G-080：末端 sink 改为外部传入片段（探测=单文件，录像=分段或单文件）。
static QString testRecordPipeline(const QString& enc, const QString& sink) {
    const bool x264 = enc.startsWith(QStringLiteral("x264"));
    return QStringLiteral(
        "videotestsrc is-live=true pattern=smpte ! "
        "video/x-raw,width=640,height=360,framerate=15/1 ! "
        "%1videoconvert ! %2%3 ! h264parse ! %4")
        .arg(x264 ? QStringLiteral("timeoverlay ") : QString(),
             enc,
             x264 ? QStringLiteral(" tune=zerolatency speed-preset=ultrafast") : QString(),
             sink);
}

// ★ 2026-12-10 / 审计 G-080：录像分段时长（秒）。
//   默认 60 秒；DDCJ_REC_SEG_SEC=0 关闭分段、回退单 mp4 文件 ——
//   某些编码器（历史上 mpph264enc 的不产数据版本）与 splitmuxsink 组合可能协商失败，
//   现场可用这个开关一键回退，不至于"改成分段之后完全录不出来"。
static int recordSegmentSec()
{
    bool ok = false;
    const int v = qEnvironmentVariableIntValue("DDCJ_REC_SEG_SEC", &ok);
    if (ok) return qBound(0, v, 600);
    return 60;
}

// ★ 2026-12-14：segmentLocation() / recordSink() 已抽到 media_pipeline.h
//   （纯函数，带 %02d 的分段 location 绝不能进 .arg() 模板 —— 真板上把 120 s
//    录像写成了 3.5 s，见该头文件开头的缺陷说明）。这里只留薄封装，按原名用。
static QString segmentLocation(const QString& path)
{
    return media_pipeline::segmentLocation(path);
}

static QString recordSink(const QString& location, int segSec)
{
    return media_pipeline::recordSink(location, segSec);
}

// 编码器探测结果：后台线程写、主线程读，一把锁护住这三个量。
static QMutex  g_encMx;
static bool    g_encProbed = false;
static QString g_encCached;

QString MediaStore::gstEncoder(bool* probing) {
    // ★ 只读缓存，绝不探测；且**绝不阻塞主线程**：
    //   探测最坏 3×12 秒，若这里普通加锁，探测期间主线程（Modbus 超时判定/重绘）
    //   会被按住几十秒，现场就是"通信中断"。用 tryLock：拿不到锁 = 正在探测，
    //   如实返回 probing=true，让调用方说"探测中，请稍后"，而不是干等。
    if (!g_encMx.tryLock()) {
        if (probing) *probing = true;
        return QString();
    }
    const bool    done = g_encProbed;
    const QString enc  = g_encCached;
    g_encMx.unlock();
    if (probing) *probing = !done;
    return enc;
}

void MediaStore::probeEncoder() {
    // A-31：先检查再进锁；12 秒等待拆成 200ms 分片，退出不必硬等满。
    if (QThread::currentThread()->isInterruptionRequested()) return;
    QMutexLocker lk(&g_encMx);
    if (g_encProbed) return;
    g_encProbed = true;
    const QString gst = QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0"));
    if (gst.isEmpty()) return;

    // ★ 必须"真产出一个能用的 mp4"才算数。判据演进过两版，两版都踩了坑：
    //   ① 只看 gst-inspect 是否列出 → mpph264enc 列着、caps 也能协商，
    //      但一个 buffer 都不产出；
    //   ② 用 fakesink 试编 5 帧 → mpph264enc 也能跑完退出码 0，
    //      因为它不要求 EOS 时真的有数据落地。
    //   ③ 现在：跑真实的 "… ! h264parse ! mp4mux ! filesink"，再看文件大小。
    //      【2026-12-09/G-208 更正】上述"只出 595 字节空容器"是**历史版本**的现象：
    //      当时该 SDK 上 mpph264enc 不产数据。当前结论改为——板端实测 mpph264enc
    //      **会被选中且可用**（结论对应：板端实测，SDK 版本待记录）。下面仍保留
    //      真实探测 + 降级到 x264enc/openh264enc 的路径，以防换 SDK/镜像时再次退化。
    const QStringList prefer{
        QStringLiteral("mpph264enc"),      // RK3568 VPU 硬编（省 CPU；历史版本曾不产数据，当前板端实测可用）
        QStringLiteral("x264enc"),         // 通用软编（实测板上可用，640x360@15 ≈ 2 Mbps）
        QStringLiteral("openh264enc"),
    };
    const QString probe = QDir::tempPath() + QStringLiteral("/ddcj_enc_probe.mp4");
    for (const QString& e : prefer) {
        QFile::remove(probe);
        // 跑**真实会用的那条 pipeline**，只是把时长限制成 20 帧
        QString str = testRecordPipeline(e, QStringLiteral("mp4mux ! filesink location=%1").arg(probe));
        str.replace(QStringLiteral("videotestsrc is-live=true"),
                    QStringLiteral("videotestsrc is-live=true num-buffers=20"));
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(gst, QStringList{QStringLiteral("-e")} + splitPipeline(str));
        bool done = false;
        QElapsedTimer probeClock;
        probeClock.start();
        while (probeClock.elapsed() < 12000) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                if (p.state() != QProcess::NotRunning) {
                    p.kill();
                    p.waitForFinished(1000);
                }
                QFile::remove(probe);
                return;
            }
            if (p.waitForFinished(200)) {
                done = p.exitCode() == 0;
                break;
            }
        }
        if (!done && p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(1000);
            done = false;
        }
        const qint64 sz = QFileInfo(probe).size();
        QFile::remove(probe);
        if (done && sz > 4096) {
            g_encCached = e;
            break;
        }
        qWarning() << "[录像] 编码器" << e << "不可用（20 帧只产出" << sz << "字节）:"
                   << QString::fromUtf8(p.readAll()).trimmed().right(100);
    }
    if (g_encCached.isEmpty())
        qWarning() << "[录像] 没有能用的 H.264 编码器（mpph264enc/x264enc/openh264enc 全试过）";
    else
        qInfo() << "[录像] 选用编码器:" << g_encCached;
}

void MediaStore::resolveChannelSource(const QVariantMap& ch, QString* rtsp, QString* dev)
{
    // ★ 2026-12-10 / 审计 G-076：录像与抓图原来各抄一份"rtsp→DDCJ_RECORD_URI 兜底/dev"，
    //   两处改一处漏一处（2026-10-30 抓图抓到另一路就是这么来的）。现在统一在这里判：
    //   优先该通道显式配的 rtsp；没配才回退老变量 DDCJ_RECORD_URI；dev 只认按通道配置。
    //   预览管线（videoview.cpp）用 decodebin 自动协商、不需要这段兜底，故未合并。
    QString r = ch.value(QStringLiteral("rtsp")).toString().trimmed();
    const QString d = ch.value(QStringLiteral("dev")).toString().trimmed();
    if (r.isEmpty())
        r = qEnvironmentVariable("DDCJ_RECORD_URI").trimmed();
    if (rtsp) *rtsp = r;
    if (dev)  *dev  = d;

    // 统一来源日志：现场排查"录的是哪一路"时先看这一行。
    qDebug().noquote() << QStringLiteral("[媒体] 通道%1 解析源: %2")
                              .arg(ch.value(QStringLiteral("id")).toInt())
                              .arg(!r.isEmpty() ? QStringLiteral("RTSP ") + r
                                   : (!d.isEmpty() ? QStringLiteral("板载MIPI ") + d
                                                   : QStringLiteral("无源（测试画面）")));
}

// ★ 2026-12-10 / 审计 G-078：双路 IPC 编码可能不一致（一路 H.264、一路 H.265），
    //   原实现两路共用 DDCJ_IPC_CODEC，混编码现场必然一路录不出。现在按通道读：
    //   DDCJ_IPC{idx}_CODEC → 回退 DDCJ_IPC_CODEC → 默认 h264（不改既有行为）。
    //   返回小写，接受 h265/hevc 两种写法（spawnRecorder 里判）。
    // ★ G-163（2026-12-10）：预览走 decodebin 自动协商、录像靠本函数按通道选 depay ——
//   两者不一致时表现为"能看不能录"（G-076/G-078）。起流失败文案已指向编码配置；
//   "预览探测编码 vs 配置值"的自动比对需 videoview 把 caps 编码暴露给自检页，
//   依赖 videoview/自检链路，列后续（G-163）。
QString MediaStore::channelCodec(int idx)
{
    QString c = qEnvironmentVariable(QStringLiteral("DDCJ_IPC%1_CODEC").arg(idx)
                                         .toUtf8().constData()).trimmed();
    if (c.isEmpty())
        c = qEnvironmentVariable("DDCJ_IPC_CODEC").trimmed();
    return c.toLower();
}

QProcess* MediaStore::spawnRecorder(int channel, const QString& path, bool seg,
                                    bool* simOut, QString* err) {
    const QString gst = QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0"));
    if (gst.isEmpty()) {
        *err = QStringLiteral("板上没有 gst-launch-1.0，无法录像");
        return nullptr;
    }
    bool probing = false;
    const QString enc = gstEncoder(&probing);
    if (enc.isEmpty()) {
        // 探测还没跑完 ≠ 没有编码器：前者等一会就好，后者要报修。
        // 混成一句话会让运维白跑一趟现场。
        *err = probing ? QStringLiteral("编码器能力探测还没跑完（开机后最坏 36 秒），请稍后再试")
                       : QStringLiteral("没有可用的 H.264 编码器，无法录像");
        return nullptr;
    }

    // 真 IPC 地址按**通道**取（双 IPC 时两路各自录各自的流）。
    // ★ 2026-10-30 修：原来只读 DDCJ_RECORD_URI，导致两个后果——
    //   ① 现场只配了 DDCJ_IPC1_URL/DDCJ_IPC2_URL、没配 DDCJ_RECORD_URI 时，
    //      录出来的全是彩条（还标了 sim，运维会以为"录像坏了"）；
    //   ② 就算配了，两个通道录的也是同一路，"两路柜内同录"名不副实。
    // ★ 2026-12-10 / 审计 G-076：解析逻辑抽到 resolveChannelSource()，与抓图共用。
    QVariantMap chMap;
    for (const QVariant& v : m_video) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toInt() == channel) { chMap = m; break; }
    }
    QString uri, dev;
    resolveChannelSource(chMap, &uri, &dev);
    // ★ 2026-12-09 / 审计 G-020：有 URL 走 RTSP；没有 URL 但有 DEV 走 v4l2（板载 MIPI）；
    //   两者都没有才是彩条。改 MIPI 不改既有 IPC 行为（DEV 默认空）。
    const bool sim = uri.isEmpty() && dev.isEmpty();
    quint64 lease = 0;
    const QString device = aiframe::canonicalDeviceNode(dev);
    if (!device.isEmpty()
        && !ai_device::deviceLeaseRegistry().acquire(device, QStringLiteral("media-record"),
                                                      &lease)) {
        const QString owner = ai_device::deviceLeaseRegistry().ownerOf(device);
        *err = QStringLiteral("摄像头被%1占用，录像未启动")
            .arg(owner.startsWith(QStringLiteral("ai-")) ? QStringLiteral("智能识别")
                                                       : QStringLiteral("其它媒体任务"));
        qWarning() << "[录像] 设备租约冲突:" << device << owner;
        return nullptr;
    }

    // ★ 2026-12-10 / 审计 G-080：分段写盘。splitmuxsink 每满 max-size-time 就切一个
    //   独立 mp4（各自带 moov），崩溃/断电最多坏最后一段，不会整场录像打不开
    //   （2026-11-02 实测 12 段里 7 段无 moov）。
    //   seg=false（调用方按 DDCJ_REC_SEG_SEC=0 决定）时回退原来的单文件管线。
    const int segSec = seg ? recordSegmentSec() : 0;
    const QString location = segSec > 0 ? segmentLocation(path) : path;

    QString pipe;
    if (!uri.isEmpty()) {
        // ★ 编码不一定是 H.264：2026-10-30 接的第一颗真 IPC 推的就是 H.265，
        //   而这里原来写死 rtph264depay ! h264parse，会一直"录不出文件"。
        //   这条路径**不解码不重编码**，只做 depay + 封装（CPU 几乎为零），
        //   所以必须按实际编码选 depay。现场用 DDCJ_IPC_CODEC=h265 指定；
        //   默认 h264，保持既有行为不变。
        //   ★ 2026-12-10 / 审计 G-078：改为按通道读（DDCJ_IPC{channel}_CODEC 优先）。
        const QString codec = channelCodec(channel);
        const bool h265 = (codec == QStringLiteral("h265") || codec == QStringLiteral("hevc"));
        pipe = QStringLiteral(
            "rtspsrc location=%1 latency=200 ! %2 ! %3 ! %4")
            .arg(uri,
                 h265 ? QStringLiteral("rtph265depay") : QStringLiteral("rtph264depay"),
                 h265 ? QStringLiteral("h265parse") : QStringLiteral("h264parse"),
                 recordSink(location, segSec));
    } else if (!dev.isEmpty()) {
        // ★ 2026-12-09 / 审计 G-020：板载 MIPI（v4l2）编码录像。
        //   io-mode=4 = dmabuf 导入，掉帧最少；不加 timeoverlay ——
        //   mpph264enc + timeoverlay 会产出空容器（见 testRecordPipeline 注释），
        //   时间靠文件名里的 yyyyMMdd_hhmmss。
        //   ⚠ /dev/video0 被 AI 独占时这里会报设备忙（v4l2 单会话）。
        const bool x264 = enc.startsWith(QStringLiteral("x264"));
        pipe = QStringLiteral(
            "v4l2src device=%1 io-mode=4 ! videoconvert ! videoscale ! "
            "video/x-raw,width=640,height=360,framerate=15/1 ! "
            "%2%3 ! h264parse ! %4")
            .arg(dev,
                 enc,
                 x264 ? QStringLiteral(" tune=zerolatency speed-preset=ultrafast") : QString(),
                 recordSink(location, segSec));
    } else {
        // 测试画面：SMPTE 彩条（编码器差异见 testRecordPipeline 的注释）
        pipe = testRecordPipeline(enc, recordSink(location, segSec));
    }

    QProcess* p = new QProcess(this);
    p->setProperty("ddcjDeviceLease", qulonglong(lease));
    p->setProcessChannelMode(QProcess::MergedChannels);
    // ★ G-159（2026-12-10）：录像期间没人读 stdout/stderr —— gst 在弱网重连时打印的
    //   日志会全部积压在 QProcess 的内部缓冲里，直到 onRecorderExited 才 readAll。
    //   录制越久积得越多（弱网长录可到几 MB）。这里改成边到边取、只留尾部 4 KB，
    //   失败诊断文案只需要最后几行；缓冲区不再随时长线性增长。
    p->setProperty("ddcjLogTail", QByteArray());
    QObject::connect(p, &QProcess::readyRead, p, [p]() {
        QByteArray tail = p->property("ddcjLogTail").toByteArray();
        tail.append(p->readAll());
        if (tail.size() > 4096) tail = tail.right(4096);
        p->setProperty("ddcjLogTail", tail);
    });
    // ★ "-e" 不能省：它让 gst-launch 收到 SIGINT 时给 pipeline 发 EOS，
    //   mp4 的 moov 才会写进文件尾。省了的话出来的 mp4 有大小、播放器打不开 ——
    //   "看着成功了其实是坏文件"比没有文件更坑。
    p->start(gst, QStringList{QStringLiteral("-e")} + splitPipeline(pipe));
    // ★ 不再 waitForStarted(3000) + waitForFinished(400)：那是在主线程死等 3.4 秒，
    //   而告警短录恰恰是在柜子出事那一刻触发的 —— 卡住界面还连带 Modbus 轮询超时，
    //   最坏变成"真出故障的那一刻屏上写着通信中断"。改成两路异步上报：
    //   ① 根本没起来（找不到 gst / 没执行权限）→ errorOccurred(FailedToStart)；
    //   ② 起来了又立刻退（pipeline 语法错 / 编码器名错 / sink 路径不可写）→ finished，
    //      由 onRecorderExited() 判文件，报错文案带上 gst 的输出。
    //   信号都经事件循环投递，等它们触发时会话已登记进 m_rec，不会丢。
    QObject::connect(p, &QProcess::errorOccurred, this,
                     [this, channel](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            failRecordStart(channel, QStringLiteral("GStreamer 启动失败（没能拉起 gst-launch-1.0）"));
    });
    // QProcess::finished 在 Qt5 里是重载的（旧的 finished(int) 还在），必须显式取签名
    // ★ 第二轮审计 K29（2026-12-12）：**不再丢弃这两个参数**。
    //   原写法 `[](int, QProcess::ExitStatus){ onRecorderExited(channel); }` 把
    //   exitCode 与 ExitStatus 一起扔了，于是后面只能靠"文件 >1KB"判断成败 ——
    //   gst 被强杀、断流、编码器报错，只要留下 >1KB 的 MP4 就被当正常录像登记。
    QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                     [this, channel](int code, QProcess::ExitStatus st) {
        onRecorderExited(channel, code, st == QProcess::CrashExit);
    });

    if (simOut) *simOut = sim;
    qInfo() << "[录像] GStreamer 已起: 编码器" << enc
            << (sim ? "（测试画面）" : (uri.isEmpty() ? "（板载 MIPI）" : "（真实 IPC）"))
            << (segSec > 0 ? QStringLiteral("分段 %1s").arg(segSec) : QStringLiteral("单文件"))
            << "通道" << channel << "->" << location;
    return p;
}

void MediaStore::stopRecorder(int channel) {
    MediaRecSession* s = m_rec.value(channel);
    if (!s || s->stopping) return;
    s->stopping = true;
    if (!s->proc) { onRecorderExited(channel); return; }
#ifdef Q_OS_UNIX
    // ★ 2026-12-09 / 审计 G-085：发 SIGINT 前先看进程状态。进程已退出时 pid 语义失效
    //   （finished 信号可能还在队列里/已被回收），向复用 pid 发信号会误伤无关进程。
    //   已退出就走正常登记/收尾路径（与 finished 到达时的处理一致）。
    if (s->proc->state() == QProcess::NotRunning) {
        onRecorderExited(channel);
        return;
    }
    // ★ 必须是 SIGINT，不能 terminate()/kill()：
    //   gst-launch 的 -e 只对 SIGINT 生效，收到才发 EOS、写 moov。
    //   SIGTERM 直接把进程打死 → 文件尾部残缺 → 播放器打不开。
    ::kill(static_cast<pid_t>(s->proc->processId()), SIGINT);
#endif
    // 兜底：6 秒还没退干净就强杀（文件可能不完整）。定时器挂在 proc 上，
    // proc 一销毁它自动失效，不会回到已经释放的会话上。
    // ★ 这里绝不 waitForFinished —— 那是在主线程死等最长 7 秒，
    //   而 Modbus 超时判定跟它共用一个事件循环，表现就是"点停止录像时误报通信中断"。
    QProcess* p = s->proc;
    const QString path = s->path;
    QTimer::singleShot(6000, p, [p, path]() {
        if (p->state() != QProcess::NotRunning) {
            qWarning() << "[录像] 6 s 内没退干净，强杀（文件可能不完整）:" << path;
            p->kill();
        }
    });
    // 进程真退出后由 QProcess::finished → onRecorderExited() 登记文件。
}

QHash<int, MediaRecSession*> MediaStore::takeRecorderSessionsForShutdown()
{
    // 仅在析构主线程调用：真正摘出，后续收尾不再读 m_rec 或其他成员。
    QHash<int, MediaRecSession*> sessions;
    sessions.swap(m_rec);
    return sessions;
}

void MediaStore::signalRecordersForShutdown(QHash<int, MediaRecSession*>& sessions)
{
#ifdef Q_OS_UNIX
    // 所有通道同时发 SIGINT：EOS/moov 并行写，且这一步发生在任何等待之前。
    for (MediaRecSession* s : sessions) {
        if (!s || !s->proc || s->stopping) continue;
        s->stopping = true;
        // 已退出的进程不再发信号，避免 pid 复用误伤。
        if (s->proc->state() == QProcess::NotRunning) continue;
        ::kill(static_cast<pid_t>(s->proc->processId()), SIGINT);
    }
#else
    for (MediaRecSession* s : sessions)
        if (s) s->stopping = true;
#endif
}

void MediaStore::stopRecordersBlocking(QHash<int, MediaRecSession*> sessions,
                                       qint64 deadlineMonoMs)
{
    // K26 D-01：静态函数只操作传入的会话值与独立 deadline，绝不访问 owner。
    // worker 等待与录像 EOS 共用析构入口的 8s 预算；过期后不再等、只强杀收尾。
    for (MediaRecSession* s : sessions) {
        if (!s) continue;
        if (s->proc) {
            s->proc->disconnect(); // 不让 finished/error 回到正在销毁的 owner
            if (s->proc->state() != QProcess::NotRunning) {
                const qint64 left = deadlineMonoMs - frame_watch::monotonicMs();
                const int waitMs = int(qBound<qint64>(0, left, 8000));
                if (!s->proc->waitForFinished(waitMs)) {
                    qWarning() << "[录像] 退出收尾：" << waitMs
                               << "ms 共享预算内没退干净，强杀（文件可能不完整）:" << s->path;
                    s->proc->kill();
                    // 强杀后的 1s 是进程 reap，不是新的 EOS 预算；不访问 owner。
                    s->proc->waitForFinished(1000);
                }
            }
            delete s->proc;
            s->proc = nullptr;
        }
        if (s->deviceLease) ai_device::deviceLeaseRegistry().release(s->deviceLease);
        delete s;
    }
}

void MediaStore::failRecordStart(int channel, const QString& why) {
    // 如实失败：不留"假装录了"的记录，也不让界面上一直挂着"录制中"
    if (MediaRecSession* s = m_rec.take(channel)) {
        if (s->deviceLease) ai_device::deviceLeaseRegistry().release(s->deviceLease);
        if (s->proc) { s->proc->disconnect(this); s->proc->deleteLater(); }
        delete s;
    }
    if (QTimer* t = m_recTimers.take(channel)) delete t;
    for (int i = 0; i < m_video.size(); ++i) {
        QVariantMap m = m_video.at(i).toMap();
        if (m["id"].toInt() == channel) { m["rec"] = false; m_video[i] = m; break; }
    }
    emit videoChanged();
    emit userNotify(QStringLiteral("录像启动失败：%1").arg(why), false);
    qWarning() << "[录像] 启动失败:" << why;
}

void MediaStore::onRecorderExited(int channel, int exitCode, bool crashed) {
    MediaRecSession* s = m_rec.take(channel);
    if (!s) return;                    // 已被 failRecordStart / 析构收走
    if (QTimer* t = m_recTimers.take(channel)) delete t;
    // ★ K29：若本槽是被 stopRecorder 的"已退出"路径调进来的，连接处没传退出码，
    //   这里从 proc 再读一次真值 —— 不能因为走了另一条调用路径就把终态丢成 0（=成功）。
    if (s->proc && !crashed && exitCode == 0) {
        const QProcess::ExitStatus st = s->proc->exitStatus();
        if (st == QProcess::CrashExit) {
            crashed = true;
        } else if (s->proc->exitCode() != 0) {
            exitCode = s->proc->exitCode();
        }
    }
    for (auto& v : m_video) {
        QVariantMap m = v.toMap();
        if (m["id"].toInt() == channel) { m["rec"] = false; v = m; break; }
    }
    emit videoChanged();

    QString procLog;
    if (s->proc) {
        // ★ G-159（2026-12-10）：尾部环形缓冲（readyRead 里维护，最多 4 KB）+
        //   退出瞬间还没被 readyRead 收走的一点残余。原来整场 readAll 才展开。
        QByteArray raw = s->proc->property("ddcjLogTail").toByteArray();
        raw += s->proc->readAll();
        procLog = QString::fromUtf8(raw).trimmed();
        s->proc->disconnect(this);     // 别再回到这个即将释放的会话
        s->proc->deleteLater();
    }
    const QString path   = s->path;
    const bool    sim    = s->sim;
    const bool    seg    = s->segmented;
    const QString reason = s->reason;
    const qint64  ms     = s->startMonoMs > 0
        ? qMax<qint64>(0, frame_watch::monotonicMs() - s->startMonoMs) : 0;
    if (s->deviceLease) ai_device::deviceLeaseRegistry().release(s->deviceLease);
    delete s;

    // ★ 2026-12-10 / 审计 G-080：分段录像要收齐本次所有段（<stem>_%02d.mp4）。
    //   同一前缀保证"同一次录制"可识别；段号按文件名升序 = 时间顺序。
    //   若 splitmuxsink 一段都没切出来（起流失败），parts 为空，由 registerRecording 报错。
    QStringList parts;
    if (seg) {
        const QFileInfo base(path);
        const QDir d(base.absolutePath());
        const QStringList glob{base.completeBaseName() + QStringLiteral("_*.mp4")};
        for (const QFileInfo& fi : d.entryInfoList(glob, QDir::Files, QDir::Name))
            parts << fi.absoluteFilePath();
    } else {
        parts << path;
    }
    registerRecording(channel, parts, sim, ms, reason, procLog, exitCode, crashed);
}

// ★ 2026-12-09 / 审计 G-077：reason 会被拼进录像文件名，而 gst-launch 的 argv 按空格切分
//   （backend_util.h:splitPipeline）——reason 一旦含空格/引号，filesink location 就断链、
//   管线语法错、录像必失败。这里对 reason 做白名单清洗：只留中文/字母/数字，其余换 '_'，
//   并截到 24 字。这样文件名永远不含空格，新增触发源不会静默炸管线。
//   ⚠ 残余风险：isAlarm 仍用 reason.contains("告警") 判型（switchboard_model 里"禁止合闸投入"
//   等两套写法并存）。新增触发源文案若不含"告警"会被当成操作录像；彻底根治需显式枚举参数。
static QString cleanReasonForFile(const QString& reason)
{
    QString out;
    for (const QChar c : reason)
        out.append(c.isLetterOrNumber() ? c : QLatin1Char('_'));
    out = out.trimmed();
    if (out.isEmpty()) out = QStringLiteral("录像");
    return out.left(24);
}

// ★ 2026-12-09 / 审计 G-079：录像/导出前置空间检查（阈值 200 MB）。
//   盘满时 gst filesink 只会失败，最终报"没有生成有效文件"，不指向真因；这里提前一句话拒绝。
//   说明：导出检查的是程序所在盘（源与临时目录）；目标 U 盘空间仍由 writeFileToUsb 的
//   写失败 + 大小校验兜底（U 盘挂载路径只有 worker 扫描后才知道）。
static bool hasFreeSpace(QString* why)
{
    const QStorageInfo si(QCoreApplication::applicationDirPath());
    if (!si.isValid()) return true;                 // 判不出来就别挡（本机开发）
    const qint64 avail = si.bytesAvailable();
    if (avail >= 200LL * 1024 * 1024) return true;
    if (why)
        *why = QStringLiteral("存储空间不足（剩余 %1 MB，需 ≥ 200 MB）")
                   .arg(avail / 1024 / 1024);
    return false;
}

void MediaStore::startEventRecord(int channel, const QString& reason) {
    // ★ 2026-12-09 / G-079：空间不够就不起 gst（否则失败原因说不清）
    QString spaceWhy;
    if (!hasFreeSpace(&spaceWhy)) {
        emit userNotify(QStringLiteral("录像启动失败：%1").arg(spaceWhy), false);
        qWarning() << "[录像] 拒绝启动（空间不足）:" << spaceWhy;
        return;
    }
    for (int i = 0; i < m_video.size(); ++i) {
        QVariantMap m = m_video.at(i).toMap();
        if (m["id"].toInt() != channel) continue;
        if (m["rec"].toBool()) return;
        m["rec"] = true;
        m_video[i] = m;
        break;
    }
    emit videoChanged();

    // ★ 2026-12-09 更正（G-019）：告警段时长=触发后 8 秒，不含触发前画面。
    //   原口径「前3s+后5s」未实现——触发时刻才 spawnRecorder 冷建连，前 3 秒拿不到。
    //   真预录需常驻环形缓冲，代价是长期占一路解码 + 内存（2026-12-14 实测：会话数不是瓶颈）。
    const bool isAlarm = reason.contains("告警");
    int secs = isAlarm ? 8 : m_recLenSec;
    // 测试用：DDCJ_REC_SECS 覆盖时长（操作录像默认 2 分钟，验证时等不起）
    const int ov = qEnvironmentVariableIntValue("DDCJ_REC_SECS");
    if (ov > 0) secs = ov;

    // 目录：<app>/data/record/（和 export/、audit/ 同级，运维只记一个 data 目录）
    const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/data/record");
    QDir().mkpath(dir);
    const QString prefix = isAlarm ? QStringLiteral("告警短录") : QStringLiteral("操作录像");
    const QString stem = QStringLiteral("%1_%2_通道%3_%4")
        // ★ G-077：reason 进文件名前必须清洗（空格会让 gst 管线断链）
        .arg(prefix, cleanReasonForFile(reason), QString::number(channel),
             QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss")));
    // 同秒撞名要避开（导出 CSV 那边踩过：同秒两次会覆盖前一份）
    // ★ 2026-12-10 / 审计 G-080：分段文件名是 <stem>_%02d.mp4，撞名判断必须看段文件，
    //   否则同秒第二场会以相同 location 覆盖第一场的段。
    const bool segmented = recordSegmentSec() > 0;
    QString path = dir + QLatin1Char('/') + stem + QStringLiteral(".mp4");
    if (segmented) {
        // ★ 2026-12-14：原实现无条件从 k=2 起试，于是每场录像都白带一个 `_2`，
        //   文件名长成 `操作录像_x_通道1_20261214_131635_2_00.mp4`，看着像"第 2 场"。
        //   改成先试无后缀，只有真撞名才加 `_2/_3…`。
        const bool taken = !QDir(dir)
                                .entryList(QStringList{stem + QStringLiteral("_*.mp4")},
                                           QDir::Files)
                                .isEmpty();
        if (taken) {
            for (int k = 2; k < 10; ++k) {
                const QString s = stem + QStringLiteral("_%1").arg(k);
                if (QDir(dir).entryList(QStringList{s + QStringLiteral("_*.mp4")},
                                        QDir::Files).isEmpty()) {
                    path = dir + QLatin1Char('/') + s + QStringLiteral(".mp4");
                    break;
                }
            }
        }
    } else {
        for (int k = 2; QFile::exists(path) && k < 10; ++k)
            path = dir + QLatin1Char('/') + stem + QStringLiteral("_%1.mp4").arg(k);
    }

    bool sim = false;
    QString err;
    // ★ 2026-12-10 / 审计 G-080：DDCJ_REC_SEG_SEC=0 时回退单文件（现场兼容开关）。
    QProcess* proc = spawnRecorder(channel, path, segmented, &sim, &err);
    if (!proc) {
        // 如实失败：不留"假装录了"的记录，也不白等那 8 秒 / 2 分钟
        for (int i = 0; i < m_video.size(); ++i) {
            QVariantMap m = m_video.at(i).toMap();
            if (m["id"].toInt() == channel) { m["rec"] = false; m_video[i] = m; break; }
        }
        emit videoChanged();
        emit userNotify(QStringLiteral("录像启动失败：%1").arg(err), false);
        qWarning() << "[录像] 启动失败:" << err;
        return;
    }

    MediaRecSession* s = new MediaRecSession;
    s->proc = proc;
    s->deviceLease = proc->property("ddcjDeviceLease").toULongLong();
    s->path = path;
    s->reason = reason;
    s->sim = sim;
    s->segmented = segmented;
    s->start = QDateTime::currentDateTime();
    s->startMonoMs = frame_watch::monotonicMs();
    m_rec[channel] = s;

    if (QTimer* old = m_recTimers.take(channel)) delete old;
    QTimer* t = new QTimer(this);
    t->setSingleShot(true);
    connect(t, &QTimer::timeout, this, [this, channel, reason]() { finishRecord(channel, reason); });
    m_recTimers[channel] = t;
    t->start(secs * 1000);
    // ★ 2026-12-14：分段时长原来写死 "分段 60s"，DDCJ_REC_SEG_SEC 改了日志也不变
    //   （真板用 10 s 分段验证时，同一场录像里 GStreamer 行印 10 s、这行印 60 s）。
    qInfo() << "[录像] 开始:" << reason << "通道" << channel << "时长" << secs << "s"
            << (segmented ? QStringLiteral("分段 %1s").arg(recordSegmentSec())
                          : QStringLiteral("单文件"))
            << (sim ? "（测试画面，未接 IPC）" : "（真 IPC）");

    if (sim && !m_recWarned) {
        m_recWarned = true;
        // ★ G-076/G-020：现在的真源不只 DDCJ_RECORD_URI，提示写全三种配置，免得误导。
        emit userNotify(QStringLiteral("未配置视频源（DDCJ_IPCn_URL / DDCJ_IPCn_DEV / "
                                       "DDCJ_RECORD_URI）：录的是测试画面，不是监控"), false);
    }
}

void MediaStore::stopEventRecord(int channel) {
    if (QTimer* t = m_recTimers.take(channel)) delete t;
    for (auto& v : m_video) {
        QVariantMap m = v.toMap();
        if (m["id"].toInt() == channel && m["rec"].toBool()) {
            m["rec"] = false; v = m;
            emit videoChanged();
            qInfo() << "[录像] 手动停止: 通道" << channel;
            break;
        }
    }
    // ★ 手动停止也必须真正收尾，不能只把界面上的"录制中"关掉 ——
    //   否则进程还在后台写，文件没人登记，成了"盘上有、列表里没有"的孤儿。
    stopRecorder(channel);
}

void MediaStore::finishRecord(int channel, const QString& reason) {
    Q_UNUSED(reason)   // 会话里存着同一份；登记时用那份，手动停止时才不会丢
    if (QTimer* t = m_recTimers.take(channel)) delete t;
    // 界面上的"录制中"立刻收掉，不等进程退（最坏 6 秒）。
    // 但**文件登记必须等**：moov 还没写完就报"已落盘"，等于把半截 mp4 说成好的。
    for (auto& v : m_video) {
        QVariantMap m = v.toMap();
        if (m["id"].toInt() == channel) { m["rec"] = false; v = m; break; }
    }
    emit videoChanged();
    stopRecorder(channel);
}

// 录像进程退出之后的登记：有效性判定 → 进文件列表 → 回算容量 → 保留策略。
// procLog 是 gst 的输出，失败时带给运维 —— 原来这段诊断靠 spawnRecorder 里
// 那 400 ms 的 waitForFinished，现在改异步了，改在进程真退出后一次拿全。
// ★ 2026-12-10 / 审计 G-080：一次录制可能是多段（splitmuxsink），逐段判定、逐段登记。
void MediaStore::registerRecording(int channel, const QStringList& parts, bool sim, qint64 ms,
                                   const QString& reason, const QString& procLog,
                                   int exitCode, bool crashed) {
    QStringList valid;
    QString bad;                       // 第一条坏段的说明，失败时给运维看
    qint64 totalBytes = 0;
    for (const QString& p : parts) {
        const QFileInfo fi(p);
        if (!fi.exists() || fi.size() < 1024) {
            // 录完了却没有文件 / 文件小到不可能是视频 → 不登记。
            // ★ 空壳/残段要删掉：595 字节的 mp4 是"有 ftyp/moov、零个 sample"的
            //   空容器；分段末段也可能只剩十几字节，留在盘上只会让下一个人以为录到了东西。
            if (bad.isEmpty()) {
                bad = fi.exists() ? QStringLiteral("%1 只有 %2 字节").arg(fi.fileName()).arg(fi.size())
                                  : QStringLiteral("段文件不存在");
            }
            if (fi.exists() && !QFile::remove(p))
                qWarning() << "[录像] 删不掉残缺段（只读文件系统？）:" << p;
            continue;
        }
        valid << p;
        totalBytes += fi.size();
    }

    if (valid.isEmpty()) {
        const QStringList ls = procLog.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        // ★ 2026-12-10 / 审计 G-078：录不出文件最常见的真因是"depay 配置与实际编码不符"
        //   （H.265 IPC 没配 DDCJ_IPCn_CODEC 时，H.264 depay 协商失败、管线立刻退）。
        //   原来只说"没有生成有效文件"，运维会去查摄像头/网络；文案必须直接指向编码配置。
        emit userNotify(QStringLiteral("录像失败（通道 %1）：没有生成有效文件（%2）；"
                                       "请检查编码配置（DDCJ_IPC%1_CODEC / DDCJ_IPC_CODEC）"
                                       "与 IPC 实际编码是否一致")
                            .arg(channel)
                            .arg(!bad.isEmpty() ? bad
                                                : (ls.isEmpty() ? QStringLiteral("文件不存在")
                                                                : ls.last().trimmed())), false);
        qWarning() << "[录像] 失败，无有效文件: 通道" << channel << "候选段" << parts << procLog.right(200);
        return;
    }

    // 不再手工 += ：见 recalcRecMB() 的注释。下面 addLocalFile 之后统一回算。
    // 真实大小 + 真实时长（不是"计划时长"：中途掉线会短很多）
    // ★ 第二轮审计 K29 / R2-M-25（2026-12-12）：按**进程终态 + EOS**判定，而不是只看字节数。
    //   原来 `exists && size>=1024` 就登记为正常录像 —— gst 被强杀/断流/编码器报错，
    //   只要留下 >1KB 的 MP4 就被当"已落盘"，用户到回放/导出才发现放不出来。
    //   现在：Valid 正常登记；Incomplete 也登记但**明确标注残缺**（断流常已录到有价值的前半段，
    //   直接删掉等于把现场证据也删了）；Invalid 才丢。
    const rec_validity::ExitKind ek =
        crashed ? rec_validity::ExitKind::Crashed
                : (exitCode != 0 ? rec_validity::ExitKind::NonZeroExit
                                 : rec_validity::ExitKind::Normal);
    // EOS 的判据：gst -e 收到 SIGINT 时才发 EOS 并写 moov。
    // 我们没有解析 MP4 box，退一步用"正常退出"近似 EOS 已达成 —— 这是**已知的近似**，
    // 真正的容器校验（ftyp+moov 是否存在）见本条目"未关闭"说明。
    const bool eosSeen = (ek == rec_validity::ExitKind::Normal);

    int  incompleteCnt = 0;
    QString firstIncompleteLabel;
    for (const QString& p : valid) {
        const QFileInfo fi(p);
        const double mbReal = fi.size() / 1048576.0;
        const QString sizeStr = mbReal >= 1.0 ? QStringLiteral("%1 MB").arg(mbReal, 0, 'f', 1)
                                              : QStringLiteral("%1 KB").arg(fi.size() / 1024);
        const rec_validity::Verdict v =
            rec_validity::judge(ek, fi.exists(), fi.size(), eosSeen);
        addLocalFile(m_files, fi.fileName(), sizeStr, QStringLiteral("录像"), p, sim);
        // 给这一条打标注：残缺/测试画面都要能看出来（note 是文件管理页显示的字段）
        QVariantMap m = m_files.first().toMap();
        QString note;
        if (sim) note = QStringLiteral("测试画面");
        const QString rv = rec_validity::label(v, ek);
        if (!rv.isEmpty()) {
            note = note.isEmpty() ? rv : (note + QStringLiteral(" · ") + rv);
            ++incompleteCnt;
            if (firstIncompleteLabel.isEmpty()) firstIncompleteLabel = rv;
        }
        if (!note.isEmpty()) m["note"] = note;
        m_files[0] = m;
    }
    recalcRecMB();
    trimStorage();
    emit fileChanged();
    // ★ K29：残缺必须让用户当场知道，不能只在列表里挂个 note（很容易被忽略）。
    if (incompleteCnt > 0) {
        emit userNotify(QStringLiteral("录像（通道 %1）已保存但**不完整**：%2（共 %3 段）")
                            .arg(channel).arg(firstIncompleteLabel).arg(incompleteCnt), false);
        qWarning() << "[录像] 残缺产物: 通道" << channel
                   << "exitCode=" << exitCode << "crashed=" << crashed
                   << "残缺段数" << incompleteCnt << "原因" << firstIncompleteLabel;
    }
    // ★ 2026-12-14：时长按**段文件**算，不再拿墙钟冒充"实测"。
    //   原实现打印的是墙钟（ms）：于是"分段文件名被污染→每段覆盖→只剩 3.5 s"
    //   在日志里显示成"实测时长 120.0 s、exitCode=0"，缺陷完全被掩盖。
    qint64 durMs = 0;
    int unparsedCnt = 0;
    for (const QString& p : valid) {
        const qint64 d = media_pipeline::mp4DurationMs(p);
        if (d < 0) ++unparsedCnt; else durMs += d;
    }
    const bool durKnown = (unparsedCnt == 0);

    qInfo() << "[录像] 落盘:" << valid.size() << "段 共"
            << (totalBytes >= 1048576 ? QStringLiteral("%1 MB").arg(totalBytes / 1048576.0, 0, 'f', 1)
                                      : QStringLiteral("%1 KB").arg(totalBytes / 1024))
            << "(" << reason << ")"
            << "段文件时长" << QString::number(durMs / 1000.0, 'f', 1) << "s"
            << (durKnown ? QString()
                         : QStringLiteral("（%1 段读不出时长，墙钟 %2 s）")
                               .arg(unparsedCnt).arg(ms / 1000.0, 0, 'f', 1))
            << "累计" << m_totalRecMB << "MB"
            << "首段" << QFileInfo(valid.first()).fileName()
            << QStringLiteral(" exitCode=%1 crashed=%2").arg(exitCode).arg(crashed);

    // ★ 2026-12-14：段文件时长不足墙钟一半 → 内容确实丢了，必须当场说出来。
    //   这条护栏本可以提前发现"分段覆盖只剩 3.5 s"那类缺陷（当时只有绿灯日志）。
    if (durKnown && ms > 0 && durMs * 2 < ms) {
        emit userNotify(QStringLiteral("录像（通道 %1）时长异常：段文件只有 %2 s，"
                                       "计划 %3 s；请检查分段配置与存储")
                            .arg(channel)
                            .arg(durMs / 1000.0, 0, 'f', 1)
                            .arg(ms / 1000.0, 0, 'f', 1), false);
        qWarning() << "[录像] 时长异常: 通道" << channel
                   << "段文件" << durMs << "ms" << "墙钟" << ms << "ms"
                   << "段数" << valid.size();
    }
}

// 保留策略：① 段数 ≤12；② 总容量 ≤ kMaxRecordMB；超出则从最旧录像开始循环覆盖
// 把某一类文件的累计容量从列表里算出来。
// 列表是新→旧（prepend），所以"最旧"永远是该类最后一个匹配项。
void MediaStore::recalcRecMB() {
    // ★ 2026-12-09 / G-022：累加抽到 media_logic::sumTypeMB（单测钉死：只算录像、空列表 0）
    // ★ G-040：台账入口统一走 media_files::totalMBofType（内部即 sumTypeMB + 四舍五入）。
    m_totalRecMB = media_files::totalMBofType(m_files, QStringLiteral("录像"));
}

// 按类型淘汰：段数或容量任一超限就删最旧的一条，直到都不超。
// ★ 必须真删盘上文件 —— 循环覆盖的意义是省 eMMC；只删列表条目的话，
//   界面显示"已清掉最旧一段"，eMMC 里其实一份没少。
// ★ G-040（2026-12-10）：计划与执行整体收在 media_files::applyQuota ——
//   本函数只做转发，配额数值仍来自 MediaStore 的公开常量（SubsystemModel 也引用）。
void MediaStore::trimType(const QString& type, int maxCount, int maxMB) {
    // ★ 第二轮审计 K30（2026-12-12）：删除失败的条目现在会留在列表里并报回
    //   failed/failedNames。这里的取舍是：**不因为删不掉就吞掉**——
    //   既不假减容量（media_files 已保证），也不静默。
    //   配额下一轮还会再判超、再试删一次；真正的处置（只读盘/权限）要靠人去查。
    //
    // ★ 第二轮审计 K28 / R2-M-24（2026-12-12）：还要把**正在录的段**排除在淘汰之外。
    //   原来 applyQuota 只拿到 m_exporting（导出中的文件），完全不知道 m_rec ——
    //   于是磁盘满了的时候，正在写的那一段可能被当成"最旧的一条"直接删掉：
    //   unlink 后空间不释放（进程还占着 fd），录像收尾拿不到 moov，
    //   表现就是"清完还是满 + 最新那段放不出来"。
    //   这里把活动会话的 base 展开成实际路径一起传进 skipPaths。
    // ★ M28：只跳过租约中的**具体 src**。全局 busy 与“同名/同目录”
    //   都不能证明某个文件正在被读；另一段未租约录像仍须正常淘汰。
    QStringList skip = leasedPaths();
    {
        const QStringList bases = activeSessionBases();
        if (!bases.isEmpty()) {
            // 台账里的每一项都要过一遍判据 —— 不能只跳过"登记路径完全相同"的那条，
            // 分段会话的实际文件名是 <base>_NN.mp4。
            for (const QVariant& v : m_files) {
                const QString p = v.toMap().value(QStringLiteral("path")).toString();
                if (p.isEmpty()) continue;
                if (rec_session::isProtectedByActiveSession(p, bases)) skip << p;
            }
        }
    }
    const media_files::TrimReport rep =
        media_files::applyQuota(m_files, type, maxCount, maxMB, skip);
    if (rep.failed > 0) {
        qWarning() << "[文件] 超配额清理有" << rep.failed << "条删不掉，条目已保留"
                   << "（容量未扣减，下一轮会重试）：" << rep.failedNames;
    }
}

void MediaStore::trimStorage() {
    trimType(QStringLiteral("录像"), kKeepRecords, kMaxRecordMB);
    trimType(QStringLiteral("图片"), kKeepShots,   kMaxShotMB);
    trimType(QStringLiteral("报表"), kKeepReports, kMaxReportMB);
    trimType(QStringLiteral("配置"), kKeepConfigs, kMaxConfigMB);
    // 淘汰完再回算一次：容量显示与实际列表必须同一个来源，
    // 否则"已用 x GB"会和真正能删的段数对不上。
    recalcRecMB();
}

// ============================================================
// 录像逐帧预览
// ------------------------------------------------------------
// 板上 `gst-inspect-1.0 | grep qmlgl` 能列出 qmlglsink，但**用不了**：
// 那是给已经链接了 QtGStreamer 的应用用的，需要应用自己把 GstBuffer 交给
// QQuickItem 渲染。板上没有 libQt5GStreamer*，也没有对应的 QML 插件目录，
// 所以视频没法嵌进 QML 里连续播放（不是"懒得做"）。
//
// 退一步：把 mp4 抽成固定间隔的 JPEG，屏上按时序排成缩略图。
// 目的不是"看流畅视频"，是"回看那次操作到底发生了什么" ——
// 5 秒一帧、2 分钟录像 24 帧，足够判断有没有人动过柜子、动的是哪一路。
// ★ 界面上必须写明这是帧预览，不能让人以为能播。
// ============================================================
// 抽帧主体：只碰文件与 gst 子进程，不读任何成员 —— 所以能整段放工作线程。
static QVariantMap buildPreviewFrames(const QString& src) {
    // 抽帧步长（秒）。★ 必须放在最前面统一 insert —— 界面的说明条读的是
    // data.stepSec，任何提前 return 的分支若没给，屏幕上就会显示"每 undefined 秒取一帧"
    // （2026-10-28 实测踩到）。
    const int kStepSec = 5;

    QVariantMap out;
    out.insert(QStringLiteral("ok"), false);
    out.insert(QStringLiteral("stepSec"), kStepSec);

    // ★ M28：worker 接收主线程已经核定的具体 src，不再从 name 猜目录。
    //   路径判据仍在启动前执行（见 requestPreview），worker 也 fail-closed。
    const QString dataRoot = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
    if (!media_store_policy::isManagedDataPath(dataRoot, src)
        || !media_store_policy::shouldListManagedFile(dataRoot, src)
        || media_store_policy::managedTypeForPath(dataRoot, src) != QStringLiteral("录像")) {
        out.insert(QStringLiteral("error"), QStringLiteral("文件路径非法"));
        return out;
    }
    if (!QFileInfo::exists(src)) {
        out.insert(QStringLiteral("error"), QStringLiteral("文件不存在（可能已被循环覆盖）"));
        return out;
    }
    // 只有 mp4 能抽帧。.jpg 混进"录像"分类（早先抓图被错标成录像）时，
    // 让它明确说一句，而不是抛一句看不懂的 gst 报错。
    if (QFileInfo(src).suffix().compare(QStringLiteral("mp4"), Qt::CaseInsensitive) != 0) {
        out.insert(QStringLiteral("error"),
                   QStringLiteral("这不是 mp4，抽帧没有意义。图片请点「导出」直接看。"));
        return out;
    }

    const QString outDir = QCoreApplication::applicationDirPath()
                         + QStringLiteral("/data/preview/") + QFileInfo(src).completeBaseName();
    // 只保留当前这一份预览：看过的录像不然会一直占着 eMMC（12 段 × 24 帧 × 12 KB）。
    // 同一时刻只可能在看一段，所以直接清掉其它目录，不做 LRU。
    const QString pvRoot = QCoreApplication::applicationDirPath() + QStringLiteral("/data/preview");
    for (const QFileInfo& d : QDir(pvRoot).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (d.absoluteFilePath() != outDir) QDir(d.absoluteFilePath()).removeRecursively();
    // 先清掉上次的：不清会和新帧混在一起，帧数越看越多、时间轴还对不上
    QDir(outDir).removeRecursively();
    if (!QDir().mkpath(outDir)) {
        out.insert(QStringLiteral("error"), QStringLiteral("预览目录建不出来（空间满？）"));
        return out;
    }

    // 5 秒一帧。取 1 秒一帧的话 2 分钟录像 = 120 帧，每帧解码后占 300×170×4 ≈ 200 KB，
    // 光 Image 缓存就 24 MB —— 屏上会明显卡，而信息量并没有多到值得。
    //
    // 两条管线依次试：
    //   ① 板载硬解 mppvideodec（RK3568 上最快，功耗也低）
    //   ② decodebin 让 gst 自己选解码器（板上有 mpp 时不走这条；
    //      开发机上装了 gstreamer 但没 mpp 插件时靠它，否则同一份代码在开发机上
    //      永远只能看错误提示，改动无从验证）
    auto runPipe = [&](const QString& tail, QString* logOut) -> bool {
        // ★ 2026-12-09 / 审计 G-021：管线启动前先看中断标志（析构 requestInterruption 后
        //   不要再起新进程）；20 秒等待拆成 200ms 分片，退出时能及时 kill 收尾。
        if (QThread::currentThread()->isInterruptionRequested()) {
            *logOut = QStringLiteral("抽帧已取消"); return false;
        }
        const QString pipe = QStringLiteral("filesrc location=%1 ! %2").arg(src, tail);
        QProcess gst;
        gst.setProcessChannelMode(QProcess::MergedChannels);
        gst.start(QStringLiteral("gst-launch-1.0"), splitPipeline(pipe));
        if (!gst.waitForStarted(3000)) { *logOut = QStringLiteral("起不来 gst-launch-1.0"); return false; }
        QElapsedTimer et;
        et.start();
        while (et.elapsed() < 20000) {
            if (gst.waitForFinished(200)) break;        // 进程已结束
            if (QThread::currentThread()->isInterruptionRequested()) {
                gst.kill(); gst.waitForFinished(1000);
                *logOut = QStringLiteral("抽帧已取消");
                return false;
            }
        }
        if (gst.state() != QProcess::NotRunning) {
            gst.kill();
            gst.waitForFinished(1000);
            *logOut = QStringLiteral("20 秒没跑完"); return false;
        }
        *logOut = QString::fromUtf8(gst.readAll()).trimmed();
        // ★ 第二轮审计 K29（2026-12-12）：原来只返回 `NormalExit`，**不看 exitCode**。
        //   于是"非零退出但已写出部分 JPEG"会被当成成功（下游只看 n>0）。
        //   现在把 exitCode 也纳入：非零退出 = 这一条管线没正常跑完。
        //   注意不能直接 return false 就把帧丢掉 —— 已写出的帧仍有价值，
        //   由下游按理据判成"仅部分帧"。所以这里如实反映"是否干净退出"。
        return gst.exitStatus() == QProcess::NormalExit && gst.exitCode() == 0;
    };
    // ★ 这里用字符串拼接而不是 arg() 一次性套两个参数：multifilesink 要的是
    //   C 风格的 f%03d，和 QString::arg 的 %1/%2 是两套语法，混在一起极易写出
    //   f%%03d 这种"文件名带百分号"的 bug（跑起来一帧都抽不出，报错还看不出来）。
    const QString sink = QStringLiteral(
        "videorate ! video/x-raw,framerate=1/%1 ! videoscale ! video/x-raw,width=300 ! "
        "jpegenc ! multifilesink location=").arg(kStepSec)
        + outDir + QStringLiteral("/f%03d.jpg");

    auto countFrames = [&]() {
        return QDir(outDir).entryInfoList(QStringList{QStringLiteral("*.jpg")},
                                          QDir::Files, QDir::Name).size();
    };
    auto clearFrames = [&]() {
        for (const QFileInfo& fi : QDir(outDir).entryInfoList(QStringList{QStringLiteral("*.jpg")},
                                                              QDir::Files))
            QFile::remove(fi.absoluteFilePath());
    };

    QString log1, log2;
    int n = 0;
    // ★ K29：记录每条管线是否"干净退出"（NormalExit 且 exitCode==0）。
    bool clean1 = false, clean2 = false;
    if (runPipe(QStringLiteral("qtdemux ! h264parse ! mppvideodec ! ") + sink, &log1)) {
        clean1 = true;
        n = countFrames();
    }
    if (n == 0 && !QThread::currentThread()->isInterruptionRequested()) {
        clearFrames();      // 第一条可能出过半截，别混进第二条的帧里
        clean2 = runPipe(QStringLiteral("decodebin ! videoconvert ! ") + sink, &log2);
        n = countFrames();
    }
    if (QThread::currentThread()->isInterruptionRequested()) {
        // ★ 2026-12-09 / 审计 G-021：明确区分"取消"与"抽不出画面"，别让退出被当成故障
        out.insert(QStringLiteral("error"), QStringLiteral("抽帧已取消"));
        return out;
    }
    // ★ K29：退出状态要参与判定 —— 非零退出/崩溃时即使有帧也只能算"仅部分帧"。
    const rec_validity::ExitKind fk =
        (clean1 || clean2) ? rec_validity::ExitKind::Normal
                           : rec_validity::ExitKind::NonZeroExit;
    const rec_validity::Verdict fv = rec_validity::judgeFrames(fk, n, 0);
    if (!rec_validity::shouldRegister(fv)) {
        out.insert(QStringLiteral("error"),
                   QStringLiteral("抽不出画面。文件可能是坏的，或这台机器没装 GStreamer 解码插件。"));
        const QString tail = (log2.isEmpty() ? log1 : log2).right(300);
        if (!tail.isEmpty()) out.insert(QStringLiteral("log"), tail);
        return out;
    }

    QStringList frames;
    for (const QFileInfo& fi : QDir(outDir).entryInfoList(QStringList{QStringLiteral("*.jpg")},
                                                          QDir::Files, QDir::Name))
        frames << QUrl::fromLocalFile(fi.absoluteFilePath()).toString();

    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("frames"), frames);
    out.insert(QStringLiteral("count"), frames.size());
    out.insert(QStringLiteral("name"), QFileInfo(src).fileName());
    // ★ K29：残缺必须显式带出去 —— 原来"有任意帧就 ok=true"，
    //   部分回看没有任何不完整提示，用户以为看到的是全部。
    const QString fnote = rec_validity::frameLabel(fv, n, 0);
    if (!fnote.isEmpty()) {
        out.insert(QStringLiteral("note"), fnote);
        out.insert(QStringLiteral("partial"), true);
        qWarning() << "[预览]" << QFileInfo(src).fileName() << "抽帧不完整:" << fnote
                   << "clean1=" << clean1 << "clean2=" << clean2;
    }
    qInfo() << "[预览]" << QFileInfo(src).fileName() << "抽出" << frames.size() << "帧"
            << "（" << (log2.isEmpty() ? "mppvideodec" : "decodebin") << "）→" << outDir;
    return out;
}

// ★ 2026-11-02：抽帧原来在 QML 里同步调，最长 2 条管线 × 20 秒 —— 主线程被按住，
//   Modbus 轮询（同一条事件循环）跟着超时，界面会误报"通信中断"。
//   现在改成后台跑，完成后发 previewReady；同时只允许一份，避免两次预览互删输出目录。
void MediaStore::requestPreview(const QString& name)
{
    if (m_lifecycle.detached()) return;
    QString src;
    for (const QVariant& v : m_files) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("name")).toString() == name) {
            src = m.value(QStringLiteral("path")).toString();
            break;
        }
    }
    const bool valid = !src.isEmpty() && isManagedDataPath(src)
        && shouldListManagedFile(src)
        && managedTypeForPath(src) == QStringLiteral("录像")
        && QFileInfo(src).suffix().compare(QStringLiteral("mp4"), Qt::CaseInsensitive) == 0;
    // 只有真正启动抽帧才取得租约；被全局 busy 拒绝的请求不能留下孤儿租约。
    if (m_previewBusy || !valid) {
        QVariantMap busy;
        busy.insert(QStringLiteral("ok"), false);
        busy.insert(QStringLiteral("stepSec"), 5);
        busy.insert(QStringLiteral("error"), m_previewBusy
            ? QStringLiteral("上一段还在抽帧，请稍候") : QStringLiteral("文件不存在或不可预览"));
        emit previewReady(name, busy);
        return;
    }
    if (!leaseFile(src)) {
        emit previewReady(name, {{QStringLiteral("ok"), false},
                                {QStringLiteral("error"), QStringLiteral("源文件已不存在，无法预览")}});
        return;
    }
    m_previewBusy = true;
    const QString leasedSrc = QDir::cleanPath(QFileInfo(src).absoluteFilePath());
    // K26：主线程启动前创建；worker 不再从裸 this 构造守卫。
    const worker_lifecycle::WeakContext weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    QThread* t = QThread::create([weak, leasedSrc]() {
        const QVariantMap data = buildPreviewFrames(leasedSrc);
        weak.deliver([leasedSrc, data](const worker_lifecycle::WeakContext& w) {
            // 队列内再次验证弱状态，通过后才在主线程建立 owner 守卫。
            QPointer<MediaStore> self = w.guard<MediaStore>();
            if (!self) return;
            self->m_previewBusy = false;
            self->releaseFile(leasedSrc); // 完成、失败、取消都走同一释放出口
            emit self->previewReady(QFileInfo(leasedSrc).fileName(), data);
        });
    });
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
    m_previewThread = t;
    t->start();
}

// ============================================================
// ============================================================

// 目录占用（MB，含子目录）。★ G-081：log/audit/face 三类不做自动清理，
// 只在这里上报占用。三类文件数都很少（log 滚动 6 份、audit 一库 + 导出 CSV、
// face 一库 + 每人几张小图），递归统计的 IO 成本可忽略；改成维护计数器
// 反而要跟着每一处写入/删除改，容易漂。
// ★ G-040：实现移至 media_files::dirSizeMb（台账模块）。
QString MediaStore::storageInfo() const {
    int n = 0;
    for (const QVariant& v : m_files) if (v.toMap()["type"].toString() == "录像") ++n;
    // 2026-10-28：录像真落盘了，这里就是盘上实际占用（重启后扫目录续上），
    // 不再是"码率×时长"的推算值 —— 那个数字曾经误导过容量判断。
    // ★ 2026-12-09 / 审计 G-081：再补 log/audit/face 三类占用 —— 原来界面只看得到录像，
    //   而这三类同样吃 eMMC，且都是"不点进自检页就不知道"的隐性占用。
    const QString app = QCoreApplication::applicationDirPath();
    const int logMb   = qRound(media_files::dirSizeMb(app + QStringLiteral("/data/log")));
    const int auditMb = qRound(media_files::dirSizeMb(app + QStringLiteral("/data/audit")));
    const int faceMb  = qRound(media_files::dirSizeMb(app + QStringLiteral("/data/face")));
    return QString("录像 %1 段 · %2 GB / %3 GB · 日志 %4 MB · 审计 %5 MB · 人脸 %6 MB")
        .arg(n).arg(m_totalRecMB / 1024.0, 0, 'f', 1).arg(kMaxRecordMB / 1024.0, 0, 'f', 1)
        .arg(logMb).arg(auditMb).arg(faceMb);
}

// ★ 2026-12-09 / 审计 G-081：空间水位检查。
// 判据取应用所在分区的剩余空间（data/ 与程序同盘）；< kDiskWarnMB 即告警。
// 去重：同一告警 1 小时最多一条 —— 5 分钟一次检查若每次都弹，顶部提示条会被刷屏，
// 用户学会无视之后，真正的"存储满了"就再也提示不动。
// 这里不删任何东西：log/audit/face 的清理取舍见 media_store.h 的配额表注释
// （审计是证据、人脸照片是隐私，只能由用户明确删除）。
void MediaStore::checkDiskWaterMark() {
    const QStorageInfo si(QCoreApplication::applicationDirPath());
    if (!si.isValid() || !si.isReady()) return;
    const qint64 freeMb = si.bytesAvailable() / (1024 * 1024);
    if (freeMb >= kDiskWarnMB) {
        m_diskWarnAt = QDateTime();      // 恢复后清零，下次再降下去可立即再报
        return;
    }
    const QDateTime now = QDateTime::currentDateTime();
    if (m_diskWarnAt.isValid() && m_diskWarnAt.secsTo(now) < 3600) return;
    m_diskWarnAt = now;
    qWarning() << "[存储] 剩余空间低于水位:" << freeMb << "MB / 水位" << kDiskWarnMB << "MB";
    emit userNotify(QStringLiteral("存储空间不足：仅剩 %1 MB，请清理/导出后重试").arg(freeMb),
                    false);
}

// ============================================================
// 「导出到 U 盘」必须验真盘（2026-10-28 第二次修）
// ------------------------------------------------------------
// 上一版判据是「扫 /media、/run/media 下任意**可写目录**就当 U 盘」——太松了。
// RK3568 的 Debian 镜像里自带一个 /media/ztl（普通目录，烘焙在 rootfs 里，
// root:root 750），于是**没插盘也会"导出成功"**：文件其实落在 eMMC 上，
// 界面却报"已导出到 U 盘：/media/ztl/…"。这是最坏的一类错 ——
// 用户以为盘里有备份，真到现场拉不出来。
//
// 现在三条同时成立才算真盘（只看"能不能写"永远会误判）：
//   ① 该路径**本身**是 /proc/mounts 里的挂载点（不是挂在它下面的子目录）
//   ② 挂载源是 /dev 下的真块设备（排除 tmpfs / overlay / 网络盘 / loop）
//   ③ 内核认为这块设备可移动：/sys/class/block/<基设备>/removable == 1
//      （U 盘、SD 卡为 1；eMMC、SATA 系统盘为 0）
// ============================================================

// 分区 → 基设备名：/dev/sda1 → sda，/dev/mmcblk1p1 → mmcblk1，/dev/nvme0n1p1 → nvme0n1。
// 不靠字符串裁（mmcblk0 里有 p、nvme 里也有 p 的坑），走 /sys/class/block 的符号链接：
// 分区的链接目标是 .../block/<基设备>/<分区名>，取上一级目录名即可。
static QString baseBlockName(const QString& dev)
{
    const QString n = QFileInfo(dev).fileName();
    const QString tgt = QFileInfo(QStringLiteral("/sys/class/block/%1").arg(n)).canonicalFilePath();
    if (!tgt.isEmpty()) {
        const QString base = QFileInfo(tgt).dir().dirName();   // QDir 是 dirName()，不是 fileName()
        if (!base.isEmpty() && base != QLatin1String("block"))
            return base;
    }
    return media_logic::baseDeviceName(dev);   // 兜底：sys 不可用时的纯字符串口径（G-022，有单测）
}

// ③ 这块设备算不算"可移动介质"。两条任一成立即可：
//    a) 内核 removable 标志为 1（SD 卡、多数 U 盘）
//    b) 设备挂在 **USB 总线**上（真 U 盘 / 移动硬盘盒）—— 这条必须有：
//       不少 USB 盘（单 LUN 的 U 盘、USB-SATA 硬盘盒）removable 实测是 0，
//       只认 a 会出现"插了盘也说没插盘"。udisks 判 ID_BUS=usb 也是这个道理。
static bool isRemovableDevice(const QString& base, QString* why)
{
    QFile rf(QStringLiteral("/sys/class/block/%1/removable").arg(base));
    if (rf.open(QIODevice::ReadOnly)) {
        if (QString::fromLatin1(rf.readAll()).trimmed() == QLatin1String("1"))
            return true;
    }
    // 设备在 sysfs 里的真实路径带 /usb 就是 USB 总线上的设备
    const QString sysPath =
        QFileInfo(QStringLiteral("/sys/class/block/%1").arg(base)).canonicalFilePath();
    if (sysPath.contains(QLatin1String("/usb"))) return true;

    if (why) *why = QStringLiteral("不可移动设备（%1，非 USB 总线且 removable≠1）").arg(base);
    return false;
}

// dir 是否「真·可移动存储的挂载点」。why 非空时为拒绝原因（写日志用）。
static bool isRemovableMount(const QString& dir, QString* why)
{
    const QString want = QDir(dir).canonicalPath();
    QFile f(QStringLiteral("/proc/mounts"));
    // ★ 不能用 QTextStream + atEnd() 读 /proc/mounts —— 它是 procfs 文件，stat size=0，
    //   QTextStream 靠 size 判 EOF，于是 atEnd() 恒为 true，一行都读不到（2026-10-28 板上
    //   插真 U 盘才暴露：之前一直走 fake_usb 分支，这条路径根本没跑过）。
    //   必须 readAll() 一次性读进来再按行切。
    if (!f.open(QIODevice::ReadOnly)) {
        if (why) *why = QStringLiteral("读不到 /proc/mounts");
        return false;
    }
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (const QByteArray& raw : lines) {
        const QList<QByteArray> cols = raw.split(' ');
        if (cols.size() < 2) continue;
        QString mp = QString::fromLatin1(cols.at(1));
        mp.replace(QLatin1String("\\040"), QLatin1String(" "));   // /proc/mounts 里空格是转义的
        if (QDir(mp).canonicalPath() != want) continue;            // ① 必须本身是挂载点

        QString dev = QString::fromLatin1(cols.at(0));
        if (!dev.startsWith(QLatin1String("/dev/"))) {             // ② 真块设备
            if (why) *why = QStringLiteral("不是块设备（%1）").arg(dev);
            return false;
        }
        const QString real = QFileInfo(dev).canonicalFilePath();    // 解 by-id/by-label 符号链接
        if (!real.isEmpty()) dev = real;
        const QString base = baseBlockName(dev);
        if (isRemovableDevice(base, why)) return true;              // ③ 可移动
        return false;
    }
    if (why) *why = QStringLiteral("不是挂载点（普通目录）");
    return false;
}

void MediaStore::refreshFiles() {
    // ★ M29：刷新 = 五个承诺目录重新扫描 + 增删对账。
    //   只补不摘会让外部删除/轮转后的旧 path 永久留成幽灵条目；只摘不扫
    //   又会丢掉后台刚落盘的报表/日志。五个目录缺一不可。
    scanRecordDir();
    scanExportDir();
    scanAuxDirs();
    recalcRecMB();
    reconcileManagedFiles();
    emit fileChanged();
    qInfo() << "[文件] 手动刷新，列表" << m_files.size() << "条";
}
// ------------------------------------------------------------
// 把 src 直接写成 dst（不经临时文件、不改名），写完 fsync 文件 **和目录项**。
// ★ 2026-11-02 为什么不用 QFile::copy：
//   现场现象——导出日志说"已导出到 U 盘：操作录像_xxx.mp4"，板子上 ls 也确实能看到
//   中文名、md5 也对得上，但**插到 Windows 上只有一个 `qt_temp.yqbcnD`（6,351 KB，
//   内容就是那段录像）**，中文名那条不见了；再插回板子，目录里也只剩 qt_temp。
//   查下来 `qt_temp.XXXXXX` 这个串在源码和二进制里都**不存在** —— 它来自 Qt 自己：
//   QFile::copy 先在目标目录建 qt_temp.XXXXXX 写数据，再 rename 成最终名。
//   这颗 U 盘是 vfat（codepage=936, iocharset=utf8, shortname=mixed），
//   在这个文件系统上那条 rename 的目录项没落稳（拔盘早于 FAT 表刷盘），
//   于是留下临时名，最终名丢失。
//   所以这里改成：open(dst) 直接写 + fsync(fd) + fsync(父目录)，全程没有改名这一步。
//   直接失败也更容易说清原因（返回具体错误码含义），不会"日志成功、盘上不对"。
// ------------------------------------------------------------
static bool writeFileToUsb(const QString& src, const QString& dst, QString* err)
{
    QFile in(src);
    if (!in.open(QIODevice::ReadOnly)) {
        *err = QStringLiteral("读不到源文件（%1）").arg(in.errorString());
        return false;
    }
    QFile out(dst);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        // 中文名在个别 U 盘/文件系统上写不进去时，错误信息要能定位到"名字"，不能只说"写失败"
        *err = QStringLiteral("U 盘上建不了文件（%1）—— 可能是文件名过长或该盘不支持中文名")
                   .arg(out.errorString());
        return false;
    }

    qint64 total = 0;
    QByteArray buf(1 << 20, Qt::Uninitialized);   // 1 MB：不放栈上，导出逻辑将来若挪进小栈线程会溢出
    while (true) {
        // ★ 2026-12-09 / 审计 G-021：每 1 MB 检查一次中断（requestInterruption 只是置标志，
        //   循环不检查就等于永远打断不了）。退出时在这里收尾，线程能在 8s wait 内退出。
        if (QThread::currentThread()->isInterruptionRequested()) {
            *err = QStringLiteral("导出被中止（应用正在退出）");
            out.close(); out.remove();
            return false;
        }
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0) {
            *err = QStringLiteral("读源文件中途出错（%1）").arg(in.errorString());
            out.close(); out.remove(); return false;
        }
        if (n == 0) break;                       // 读完
        if (out.write(buf.constData(), n) != n) {
            *err = QStringLiteral("写 U 盘中途出错（%1，已写 %2 B）")
                       .arg(out.errorString()).arg(total + n);
            out.close(); out.remove(); return false;
        }
        total += n;
    }
    // ★ 第二轮审计 K31（2026-12-12）：flush / fsync 的返回值必须逐项检查。
    //   原实现 `out.flush()` 与 `::fsync()` 的返回值全丢：ENOSPC / EIO /
    //   拔盘这类错误只有在"下一步"才可能暴露，而下一步是 close（Qt5 返回 void）
    //   和大小比较 —— 大小相同就一路走到"已导出到 U 盘"。
    //   现场后果：用户看到"已导出"，回 PC 读才发现文件被截断 / 内容陈旧。
    //   flush 失败 = 用户态缓冲没下去；fsync 失败 = 内核没把它交给盘。
    //   两者都只在"拔盘前是否真的持久"这件事上有意义，所以必须当场判。
    if (!out.flush()) {
        *err = QStringLiteral("%1（%2，已写 %3 B）")
                   .arg(media_logic::persistStepReason(media_logic::PersistStep::Flush),
                        out.errorString()).arg(total);
        out.close();
        // 半截文件留在盘上比"没有"更危险 —— 用户会以为导出过。尽力清掉。
        out.remove();
        return false;
    }
#ifdef Q_OS_UNIX
    // ① 数据落盘：不 fsync 的话，用户"看到 100%"就拔盘，尾部可能还在 page cache 里
    if (out.handle() >= 0) {
        if (::fsync(static_cast<int>(out.handle())) != 0) {
            const int e = errno;
            *err = QStringLiteral("%1（%2，已写 %3 B）")
                       .arg(media_logic::persistStepReason(media_logic::PersistStep::FileSync),
                            QString::fromLocal8Bit(std::strerror(e))).arg(total);
            out.close();
            out.remove();
            return false;
        }
    }
#endif
    out.close();                                  // Qt5 的 close() 返回 void，不能判返回值
    if (out.error() != QFileDevice::NoError) {
        *err = QStringLiteral("%1（%2）")
                   .arg(media_logic::persistStepReason(media_logic::PersistStep::Close),
                        out.errorString());
        return false;
    }
#ifdef Q_OS_UNIX
    // ② 目录项落盘：这条最关键。vfat 上只 fsync 文件不够，
    //    目录项（文件名）还在内存里时拔盘 → 文件在、名字没了 / 变回临时名。
    // ★ K31：目录 fsync 的结果同样不能吞 —— 它失败的现场表现就是
    //   "文件在、名字没了"，而屏上已经报了导出成功。
    {
        const QString dir = QFileInfo(dst).absolutePath();
        const QByteArray dirEnc = QFile::encodeName(dir);
        const int dfd = ::open(dirEnc.constData(), O_RDONLY);
        if (dfd >= 0) {
            const int frc = ::fsync(dfd);
            const int e2  = errno;
            ::close(dfd);
            if (frc != 0) {
                *err = QStringLiteral("%1（%2）")
                           .arg(media_logic::persistStepReason(media_logic::PersistStep::DirSync),
                                QString::fromLocal8Bit(std::strerror(e2)));
                return false;
            }
        } else {
            // 打不开目录 = 无法确认目录项已落盘。vfat 上这不是小事，明确报出来。
            const int e3 = errno;
            *err = QStringLiteral("%1（%2）—— 请重试或换一个 U 盘")
                       .arg(media_logic::persistStepReason(media_logic::PersistStep::DirOpen),
                            QString::fromLocal8Bit(std::strerror(e3)));
            return false;
        }
    }
#endif
    if (QFileInfo(dst).size() != QFileInfo(src).size()) {
        *err = QStringLiteral("写完大小不一致（源 %1 B，盘上 %2 B）")
                   .arg(QFileInfo(src).size()).arg(QFileInfo(dst).size());
        return false;
    }
    return true;
}

// 导出到 U 盘的后台部分：只做「扫描 + 拷贝」，不碰 m_files、不发信号 ——
// 所以能放工作线程跑。结果按顺序带回，由主线程逐条发提示（与原来的提示顺序一致）。
// ★ 2026-11-02：拷一个几百 MB 的录像在 eMMC→U 盘上要好几秒，原来同步做，
//   会把主线程（连同 Modbus 轮询）按住，表现成"导出时通信中断"。
static QVector<QPair<QString, bool>> exportToUsbBlocking(const QString& name, const QString& src)
{
    QVector<QPair<QString, bool>> notes;
    // 找真 U 盘：只认「本身是挂载点 + 块设备 + 可移动」（判据见上方 isRemovableMount）。
    // 不扫 /mnt：那里常挂别的东西（开发机的 D 盘等），误判会把文件写到系统目录。
    QString usb, firstRejected, rejectedAll;
    bool simUsb = false;
    for (const QString& root : {QStringLiteral("/media"), QStringLiteral("/run/media")}) {
        for (const QFileInfo& fi : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            // 两种布局都试：<root>/<label>（udev 直接挂）与 <root>/<user>/<label>（udisks2）
            QStringList tries{fi.absoluteFilePath()};
            for (const QFileInfo& g : QDir(fi.absoluteFilePath())
                     .entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                tries << g.absoluteFilePath();
            for (const QString& t : tries) {
                if (usb.isEmpty()) {
                    QString why;
                    if (!isRemovableMount(t, &why)) {
                        // 普通目录 / 系统盘也在这儿，逐个记下原因，日志里说清楚为什么不用它
                        if (why.isEmpty()) why = QStringLiteral("未通过校验");
                        rejectedAll += QStringLiteral("%1(%2) ").arg(t, why);
                        // ★ 只有"确实是个挂载点、但被判成不可移动"才值得点名告诉用户
                        //   （那是"插了盘却认不出"的真问题）。
                        //   普通目录（/media/ztl 这种烘焙在 rootfs 里的）压根不是盘，
                        //   2026-10-30 实测：拔盘后提示变成「未检测到 U 盘：ztl 不是可移动盘」，
                        //   现场看到只会一头雾水 —— 这种就别拿它的名字去当提示。
                        if (firstRejected.isEmpty()
                            && !why.startsWith(QStringLiteral("不是挂载点")))
                            firstRejected = QFileInfo(t).fileName();
                        continue;
                    }
                    if (!QFileInfo(t).isWritable()) {
                        rejectedAll += QStringLiteral("%1(挂载了但不可写) ").arg(t);
                        if (firstRejected.isEmpty()) firstRejected = QFileInfo(t).fileName();
                        continue;
                    }
                }
                usb = t;
                break;
            }
            if (!usb.isEmpty()) break;
        }
        if (!usb.isEmpty()) break;
    }
    if (usb.isEmpty()) {
        // ★ 测试兜底：DDCJ_FAKE_USB_DIR 指的目录当"模拟 U 盘"用。
        //   板上没有 U 盘硬件时，用它验「导出」这条接口到底通不通（拷贝 / 重名 / 提示 / 记账）。
        //   真盘永远优先（上面的扫描先跑）；一旦走到这里，界面和日志都必须写明"模拟"，
        //   绝不允许看起来像真盘 —— 假数据不标，比没有这个功能还坏。
        const QString fake = qEnvironmentVariable("DDCJ_FAKE_USB_DIR");
        if (!fake.isEmpty() && QFileInfo(fake).isDir() && QFileInfo(fake).isWritable()) {
            usb = fake;
            simUsb = true;
            qInfo() << "[文件] 模拟 U 盘已启用（DDCJ_FAKE_USB_DIR）:" << fake
                    << "—— 仅用于接口自测，交付前必须 unset";
        }
    }
    if (usb.isEmpty()) {
        // ★ 2026-12-09：UI 只给"没插盘"这一句，不把 sda1 / /media/ztl 这类内部判据名抛给用户
        //   （现场看到"sda1 不是可移动盘"只会困惑）。排除明细只进日志。
        notes.append({QStringLiteral("未检测到 U 盘，请插入 U 盘后重试"), false});
        qInfo() << "[文件] 导出取消：没有可移动的挂载盘；首个排除项 =" << firstRejected
                << "，全部排除项 =" << rejectedAll;
        return notes;
    }
    const QString dst = usb + "/" + name;
    // ★ 第二轮审计 K31（2026-12-12）：同名文件不能"先删再写"。
    //   原实现 `QFile::exists(dst) && !QFile::remove(dst)` 先删旧文件，然后再拷 ——
    //   一旦拷贝失败（盘满 / EIO / 拔盘），**旧文件也一起没了**：用户重导一遍
    //   U 盘上却是空的，以为文件被自己弄丢了。
    //   现在改成"改名避让 → 写新 → 成功才删备份 → 失败则还原"：
    //     ① 旧文件先改名成 .old（同目录内 rename，vfat 上可行；
    //        rename 失败就中止，一个字节都不动）；
    //     ② 写新文件；
    //     ③ 成功才删 .old；失败先删半截新文件，再把 .old 改回原名。
    //   ⚠ 这里用的 rename 只是"同目录改名"，与 QFile::copy 内部那种
    //     "临时名 → 最终名"是两回事：最终名始终指向一份完整文件，
    //     不存在"最终名缺失、只剩临时名"的中间态。
    QString backup;
    if (QFile::exists(dst)) {
        backup = dst + QStringLiteral(".old");
        if (QFile::exists(backup) && !QFile::remove(backup)) {
            notes.append({QStringLiteral("导出失败：U 盘上次留下的备份文件删不掉（只读？）：%1")
                              .arg(QFileInfo(backup).fileName()), false});
            qWarning() << "[文件] 导出取消：备份文件删不掉" << backup;
            return notes;
        }
        if (!QFile::rename(dst, backup)) {
            notes.append({QStringLiteral("导出失败：U 盘上的同名文件无法避让（只读？）"), false});
            qWarning() << "[文件] 导出取消：同名文件改名失败" << dst;
            return notes;
        }
    }
    // 还原备份：写失败时用。返回是否还原成功（供提示措辞用）。
    auto restoreBackup = [&]() {
        if (backup.isEmpty()) return;
        QFile::remove(dst);                  // 半截新文件先清掉，别让它顶替旧文件
        if (!QFile::rename(backup, dst))
            qWarning() << "[文件] 严重：新文件写失败且旧文件还原失败，U 盘上仅剩备份名"
                       << backup;
        else
            qInfo() << "[文件] 新文件写失败，已把 U 盘上的旧同名文件还原:" << dst;
    };
    // ★ 2026-11-02：不再用 QFile::copy（它内部走 qt_temp.XXXXXX + rename，
    //   在这颗 vfat U 盘上 rename 的目录项落不稳，会留下临时名、丢掉中文名）。
    //   改成直接写目标路径 + fsync，全程不改名。详见 writeFileToUsb 上方注释。
    {
        QString copyErr;
        if (!writeFileToUsb(src, dst, &copyErr)) {
            restoreBackup();
            notes.append({QStringLiteral("导出失败：%1").arg(copyErr), false});
            qWarning() << "[文件] 导出失败:" << dst << copyErr;
            return notes;
        }
    }
    // 复制完再核一次「存在 + 大小一致」。
    // 起因：现场出现过"日志说已导出、盘上却是另一个名字 / 0 字节"的情况。
    {
        const qint64 want = QFileInfo(src).size();
        const qint64 got  = QFileInfo(dst).size();
        if (!QFile::exists(dst) || got != want) {
            restoreBackup();
            notes.append({QStringLiteral("导出异常：写完校验不一致（应 %1 B，实际 %2 B）").arg(want).arg(got), false});
            qWarning() << "[文件] 导出校验失败:" << dst << "期望" << want << "实际" << got;
            return notes;
        }
    }
    // 新文件确实完整了，才把备份删掉。删不掉不影响本次导出的正确性，
    // 但要在日志里留痕（下一轮会因为它"删不掉"而取消导出，不能让这件事无从解释）。
    if (!backup.isEmpty() && !QFile::remove(backup))
        qWarning() << "[文件] 新文件已导出，但备份删不掉（下一轮同名导出会被拒）:" << backup;
    if (simUsb) {
        notes.append({QString("已导出到【模拟U盘】（测试模式）：%1").arg(dst), true});
        qInfo() << "[文件] 已导出到模拟 U 盘（测试模式，不是真盘）:" << dst;
        return notes;
    }
    notes.append({QString("已导出到 U 盘：%1").arg(dst), true});
    qInfo() << "[文件] 已导出到 U 盘:" << dst;
    return notes;
}

void MediaStore::exportFile(const QString& name) {
    startFileExport(name, false, QString(), QString());
}

void MediaStore::exportFileAuthorized(const QString& name, const QString& actorName,
                                      const QString& actorRole)
{
    // ★ M29：这里只接收授权层已固定并 consume 过的身份，不接收密码或
    //   QML 自报字符串。actorRole 必须精确为 admin，空身份同样拒绝。
    const bool adminAuthorized = !actorName.trimmed().isEmpty()
        && actorRole == QStringLiteral("admin");
    startFileExport(name, adminAuthorized, actorName, actorRole);
}

void MediaStore::startFileExport(const QString& name, bool adminAuthorized,
                                 const QString& actorName, const QString& actorRole)
{
    if (m_lifecycle.detached()) return;
    Q_UNUSED(actorName)
    Q_UNUSED(actorRole)
    // 2026-10-28 修：只打日志会让用户以为文件已经到 U 盘，必须真的拷。
    // 2026-11-02：查列表留主线程（m_files 是主线程数据），扫描+拷贝放后台。
    QString src;
    for (const QVariant& v : m_files) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("name")).toString() == name) {
            src = m.value(QStringLiteral("path")).toString();
            break;
        }
    }
    if (src.isEmpty() || !QFile::exists(src)) {
        emit userNotify(QStringLiteral("导出失败：%1 只有登记记录、没有实际文件").arg(name), false);
        return;
    }
    // 台账类型不是授权依据，但也不能自报成“日志”绕过目录边界：
    // 实际 src 必须仍在承诺目录内，且通过 shouldListManagedFile。
    if (!isManagedDataPath(src) || !shouldListManagedFile(src)) {
        emit userNotify(QStringLiteral("导出失败：文件不在允许导出的目录内"), false);
        return;
    }
    // ★ M29：人脸附件受控导出只走管理员授权 API。普通 exportFile 即使
    //   伪造 name/type 也不能绕过；未知路径与非承诺目录一并 fail-closed。
    if (isPrivateFacePath(src)) {
        if (!adminAuthorized) {
            emit userNotify(QStringLiteral("导出失败：人脸附件属于隐私文件，仅管理员认证后可导出"), false);
            return;
        }
    } else if (!media_store_policy::mayExportManagedFile(
                   QCoreApplication::applicationDirPath() + QStringLiteral("/data"),
                   src, adminAuthorized)
               ) {
        emit userNotify(QStringLiteral("导出失败：文件不在允许导出的目录内"), false);
        return;
    }
    if (m_exportBusy) {
        emit userNotify(QStringLiteral("正在导出，请稍候"), false);
        return;
    }
    QString spaceWhy;
    if (!hasFreeSpace(&spaceWhy)) {
        emit userNotify(QStringLiteral("导出失败：%1").arg(spaceWhy), false);
        return;
    }
    // ★ M28：先取得具体 src 租约，再置 busy/启动 worker。任一步异常都不会
    //   留下“忙但没租约”或“租约但没释放”的窗口。
    if (!leaseFile(src)) {
        emit userNotify(QStringLiteral("导出失败：源文件已不存在，无法取得文件租约"), false);
        return;
    }
    m_exportBusy = true;
    const QString leasedSrc = QDir::cleanPath(QFileInfo(src).absoluteFilePath());
    const worker_lifecycle::WeakContext weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    QThread* t = QThread::create([weak, name, leasedSrc]() {
        const auto notes = exportToUsbBlocking(name, leasedSrc);
        weak.deliver([notes, leasedSrc](const worker_lifecycle::WeakContext& w) {
            QPointer<MediaStore> self = w.guard<MediaStore>();
            if (!self) return;
            self->m_exportBusy = false;
            self->releaseFile(leasedSrc); // 完成、失败、取消统一释放
            for (const auto& n : notes) emit self->userNotify(n.first, n.second);
        });
    });
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
    m_exportThread = t;
    t->start();
}

// ------------------------------------------------------------
// 删除单条文件（文件管理页的「删除」）
// ------------------------------------------------------------
// 设计原则：**每一条拒绝都要说清原因**。现场最烦的是"点了没反应"，
// 而删除这件事有三种完全不同的失败：没这条、只有登记没实体、正在录制。
void MediaStore::deleteFile(const QString& name) {
    int idx = -1;
    QString path, type;
    for (int i = 0; i < m_files.size(); ++i) {
        const QVariantMap m = m_files.at(i).toMap();
        if (m.value("name").toString() == name) {
            idx  = i;
            path = m.value("path").toString();
            type = m.value("type").toString();
            break;
        }
    }
    if (idx < 0) {
        emit userNotify(QStringLiteral("删除失败：列表里没有「%1」").arg(name), false);
        return;
    }
    if (path.isEmpty() || !QFile::exists(path)) {
        emit userNotify(QStringLiteral("删除失败：「%1」只有登记记录、没有实际文件").arg(name), false);
        return;
    }
    // ★ K28 不退化：正在录制的单段/分段仍先过活动会话路径契约。
    {
        QString why;
        if (!rec_session::mayTouch(path, activeSessionBases(), &why)) {
            emit userNotify(QStringLiteral("删除失败：「%1」%2").arg(name, why), false);
            return;
        }
    }
    // ★ M28：导出/抽帧租约命中时直接拒绝并说清占用，不排队、不假删除。
    //   trim 同样跳过这些 src（见 trimType），因此不会出现“删除成功但
    //   worker 读到半截文件”或“源 size 消失导致导出结果依赖 OS”。
    if (media_store_policy::leasePathsContains(m_fileLeases, path)) {
        emit userNotify(QStringLiteral("删除失败：「%1」正在导出或抽帧，请完成后再删").arg(name), false);
        return;
    }
    // 只允许删本机 data/ 承诺目录下的实际文件：防止点表/布局/配置被顺手删掉。
    // 人脸附件属于个人生物信息，只展示与受控导出，删除仍走 FaceService 人员删除。
    if (!isManagedDataPath(path) || !shouldListManagedFile(path) || isPrivateFacePath(path)) {
        emit userNotify(isPrivateFacePath(path)
            ? QStringLiteral("删除失败：人脸附件只能从人脸库按人员删除，不能在文件管理直接删除")
            : QStringLiteral("删除失败：不在本机允许管理的文件目录内"), false);
        return;
    }
    if (!QFile::remove(path)) {
        emit userNotify(QStringLiteral("删除失败：文件被占用或没有权限"), false);
        return;
    }
    m_files.removeAt(idx);
    if (type == QStringLiteral("录像")) recalcRecMB();   // 容量统计跟着变
    qInfo().noquote() << "[文件] 删除" << name << path;
    emit fileChanged();
    emit userNotify(QStringLiteral("已删除「%1」").arg(name), true);
}

// ============================================================
// 导出类操作的文件流转（2026-10-24 定案，两步走）：
//   ① 页面点"导出" → 生成到本机存储并进文件列表（文件管理页立即可见）；
//   ② 文件管理页对该文件点"导出" → 才写 U 盘（全界面唯一写 U 处）。
// ============================================================
static void addLocalFile(QVariantList& list, const QString& name,
                         const QString& size, const QString& type,
                         const QString& path, bool sim) {
    list.prepend(QVariantMap{
        {"name", name},
        {"size", size},
        {"time", QDateTime::currentDateTime().toString("MM-dd hh:mm")},
        {"type", type},
        {"path", path},          // 真路径：文件管理页"导出到 U 盘"要靠它
        // sim 的语义（2026-10-28 改）：文件是**真的**（盘上有、大小是实测），
        // 但内容是**模拟的**（videotestsrc 测试画面，不是柜内监控）。
        // 判"有没有文件"要看 path 是否为空，不是看 sim —— 两者别再混用。
        {"sim",  sim}});
}
namespace {
// gst 单帧抓图。★ 阻塞最长约 15 秒（waitForStarted 3s + 12s 轮询 + kill 1s），
//   只允许在后台线程里调 —— 主线程上跑一次就等于把界面和 Modbus 轮询按住。
bool gstGrabOneFrame(const QString& gst, const QString& pipe, const QString& path,
                     QString* logOut)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(gst, QStringList{QStringLiteral("-e")} + splitPipeline(pipe));
    // 轮询：文件大小连续两次不变即认为写完（JPEG 末尾有 EOI，光看"文件存在"会抓到半张）
    const bool started = p.waitForStarted(3000);
    qint64 last = -1;
    int stable = 0;
    QElapsedTimer et;
    et.start();
    while (started && et.elapsed() < 12000) {
        // ★ 2026-12-09 / 审计 G-021：每轮（约 200ms）检查中断，退出时不必等满 12 秒
        if (QThread::currentThread()->isInterruptionRequested()) {
            if (p.state() != QProcess::NotRunning) { p.kill(); p.waitForFinished(1000); }
            if (logOut) *logOut = QStringLiteral("抓图已取消（应用正在退出）");
            return false;
        }
        p.waitForFinished(200);
        const qint64 sz = QFileInfo(path).size();
        if (sz > 512 && sz == last) {
            if (++stable >= 2) break;       // 稳定两轮 → 写完
        } else {
            stable = 0;
        }
        last = sz;
        if (p.state() == QProcess::NotRunning) break;
    }
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished(1000);
    }
    if (logOut) *logOut = QString::fromUtf8(p.readAll()).trimmed();
    const QFileInfo fi(path);
    return started && fi.exists() && fi.size() >= 512;
}
}   // namespace

void MediaStore::saveSnapshot(int channel) {
    if (m_lifecycle.detached()) return;
    // 2026-10-28：原来是"只登记、不生成"（列表里有张 420 KB 的 jpg，盘上没有）。
    // 2026-10-30：接真 IPC 后发现另一层问题 —— 见下面「优先预览帧」那段注释。
    // ★ G-199（2026-12-10）：整个抓图（含"取当前预览帧 + 存 JPEG"）都搬到后台。
    //   原来首选路径在主线程直接 img.save()：jpeg 编码 + eMMC 落盘在慢盘/大图时
    //   能卡几十 ms 到上百毫秒，点击"保存监控图片"当下可感卡顿，而同一事件循环上
    //   还挂着 Modbus 超时判定。现在统一由 m_snapThread 跑 IO，主线程只做登记。
    const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/data/record");
    QDir().mkpath(dir);
    const QString stem = QStringLiteral("抓图_通道%1_%2")
        .arg(channel)
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss")));
    QString path = dir + QLatin1Char('/') + stem + QStringLiteral(".jpg");
    for (int k = 2; QFile::exists(path) && k < 10; ++k)
        path = dir + QLatin1Char('/') + stem + QStringLiteral("_%1.jpg").arg(k);

    // ★ 地址必须按"该通道"取（两块屏各一路 IPC 时，两路地址不一样）：
    //   以前只读 DDCJ_RECORD_URI，第二个通道点「保存监控图片」抓到的其实是第一路。
    // ★ 2026-12-10 / 审计 G-076：与录像共用 resolveChannelSource()，兜底顺序不再各写一份。
    QVariantMap chMap;
    for (const QVariant& v : m_video) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toInt() == channel) { chMap = m; break; }
    }
    QString uri, dev;
    resolveChannelSource(chMap, &uri, &dev);
    // ★ 2026-12-09 / 审计 G-020：抓图源同录像 —— URL 优先，其次板载 MIPI 设备，都没有才是彩条。
    const bool sim = uri.isEmpty() && dev.isEmpty();

    // ★ 先抢占用位：原来只给 gst 兜底路径限流，首选路径（预览帧）不判，连点两下会
    //   同时写两个文件。现在所有路径共用同一时刻只抓一张的约束。
    if (m_snapBusy) {
        emit userNotify(QStringLiteral("上一张还在抓，请稍候"), false);
        return;
    }

    // ★ 2026-12-09 / 审计 G-020：MIPI 设备不存在就直接失败 —— 进 gst 只会干等十几秒再报超时，
    //   把"摄像头没接"说成"抓图超时"，排查方向就偏了。
    if (uri.isEmpty() && !dev.isEmpty() && !QFileInfo::exists(dev)) {
        emit userNotify(QStringLiteral("抓图失败：没有设备 %1（板载摄像头未接入）").arg(dev), false);
        return;
    }
    const QString gst = QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0"));
    const QString srcKey = uri.isEmpty() ? dev : uri;
    const QString device = aiframe::canonicalDeviceNode(dev);
    quint64 deviceLease = 0;
    if (!device.isEmpty()
        && !ai_device::deviceLeaseRegistry().acquire(device, QStringLiteral("media-snapshot"),
                                                      &deviceLease)) {
        const QString owner = ai_device::deviceLeaseRegistry().ownerOf(device);
        emit userNotify(QStringLiteral("抓图失败：摄像头被%1占用")
                        .arg(owner.startsWith(QStringLiteral("ai-")) ? QStringLiteral("智能识别")
                                                                   : QStringLiteral("其它媒体任务")), false);
        return;
    }

    m_snapBusy = true;
    // K26：主线程启动前建立弱上下文，channel/path/uri/dev 等全部值拷贝。
    const worker_lifecycle::WeakContext weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    // 后台：① 优先取"正在预览的那一路"的当前帧（VideoView::frameForSource 自带
    //   登记表锁 + 帧锁，后台线程可用；返回深拷贝，写盘不会和 streaming 线程抢缓冲）；
    //   ② 没有 / 还没出帧时再走 gst 单帧。
    QThread* t = QThread::create([weak, channel, sim, uri, dev, srcKey, gst, path, deviceLease]() {
        QString log;
        bool ok = false;
        bool fromPreview = false;
        int w = 0, h = 0;
        QImage img;
        bool registered = false;
        // ★ 审计修复 C1：写盘统一先落同目录 .tmp 临时文件，成功后原子重命名到最终 .jpg；
        //   失败/中断删除临时文件，避免残留半截 JPG 被台账当有效抓拍登记。
        const QString tmpPath = path + QStringLiteral(".tmp");
        QFile::remove(tmpPath);
        if (!sim && !srcKey.isEmpty()) {
            registered = VideoView::isRegistered(srcKey);
            img = VideoView::frameForSource(srcKey);
            // K27：超龄预览帧已被 frameForSource 拒绝。这里必须区分"没有预览"
            // 与"预览存在但无新鲜帧"：后者另开 RTSP 既会挤掉预览，又可能把旧证据当抓图。
            if (registered && img.isNull())
                log = QStringLiteral("预览无新鲜帧（未出帧或已超龄），拒绝用旧图抓拍");
        }
        if (!img.isNull()) {
            ok = img.save(tmpPath, "JPG", 92);
            if (ok) {
                QFile::remove(path);
                ok = QFile::rename(tmpPath, path);
            }
            if (!ok) QFile::remove(tmpPath);
            fromPreview = ok;
            w = img.width();
            h = img.height();
            if (!ok) log = QStringLiteral("写盘失败（只读文件系统？）");
        } else if (registered && !uri.isEmpty()) {
            // K27：有预览登记却没有新鲜帧时直接失败，不能退回第三路 RTSP。
            log = QStringLiteral("预览无新鲜帧（未出帧或已超龄），拒绝用旧图抓拍");
        } else if (gst.isEmpty()) {
            log = QStringLiteral("板上没有 gst-launch-1.0");
        } else {
            // 测试画面用 videotestsrc（它有 num-buffers，一帧就退，最干净）；
            // 真流没有 num-buffers 可用，改成"文件写完就收工"（见 gstGrabOneFrame 的轮询）。
            // ★ G-020：板载 MIPI 用 v4l2src num-buffers=1 抓一帧；
            //   ⚠ /dev/video0 若正被 AI 预热流占用，这里会报设备忙（v4l2 单会话）。
            const QString pipe = !uri.isEmpty()
                ? QStringLiteral("rtspsrc location=%1 latency=200 ! decodebin ! "
                                 "videoconvert ! jpegenc ! filesink location=%2").arg(uri, tmpPath)
                : (!dev.isEmpty()
                   ? QStringLiteral("v4l2src device=%1 num-buffers=1 ! videoconvert ! "
                                    "jpegenc ! filesink location=%2").arg(dev, tmpPath)
                   : QStringLiteral("videotestsrc num-buffers=1 ! timeoverlay ! videoconvert ! "
                                    "jpegenc ! filesink location=%1").arg(tmpPath));
            ok = gstGrabOneFrame(gst, pipe, tmpPath, &log);
            if (ok) {
                QFile::remove(path);
                ok = QFile::rename(tmpPath, path);
                if (!ok) log = QStringLiteral("临时抓拍文件重命名失败");
            }
            if (!ok) QFile::remove(tmpPath);
            if (!ok && !srcKey.isEmpty() && VideoView::isPreviewing(srcKey))
                log = QStringLiteral("该通道还没出帧（预览刚起？），请稍后再试");
        }
        // 设备租约只覆盖抓图 worker，完成后无论成功失败都释放。
        if (deviceLease) ai_device::deviceLeaseRegistry().release(deviceLease);
        // K26：worker 完成只投递值；owner 守卫在队列内再建，不触碰裸 this。
        weak.deliver([ok, log, path, sim, fromPreview, w, h, channel](const worker_lifecycle::WeakContext& weakCtx) {
            QPointer<MediaStore> self = weakCtx.guard<MediaStore>();
            if (!self) return;
            self->m_snapBusy = false;
            const QFileInfo fi(path);
            if (!ok) {
                emit self->userNotify(QStringLiteral("抓图失败：没有生成有效图片（%1）")
                                          .arg(log.split(QLatin1Char('\n'), Qt::SkipEmptyParts).value(-1)), false);
                qWarning() << "[视频] 抓图失败:" << path << log.right(200);
                return;
            }
            // ★ 2026-10-28 修：这里原来登记成 "录像"。看着只是"分类标签写错"，
            //   实际会连带两个真问题：
            //   ① trimStorage() 只按 type=="录像" 数段数/累计容量，截图混进来会占掉
            //      12 段配额；超限时它删的是"最旧的那条录像"的**盘上文件** ——
            //      连拍 12 张监控图片就能把真 mp4 顶掉，而且界面上看不出来为什么。
            //   ② 文件管理页只给 "录像" 显示「预览」，点了会拿 .jpg 去抽帧，必然失败。
            //   截图不是录像，单独一类。
            addLocalFile(self->m_files, fi.fileName(), sizeText(fi.size()),
                         QStringLiteral("图片"), path, sim);
            if (sim && !self->m_files.isEmpty()) {
                QVariantMap m = self->m_files.first().toMap();
                m["note"] = QStringLiteral("测试画面");
                self->m_files[0] = m;
            }
            emit self->fileChanged();
            if (fromPreview) {
                emit self->userNotify(QStringLiteral("已保存监控图片（通道 %1，%2×%3）")
                                          .arg(channel).arg(w).arg(h), true);
                qInfo() << "[视频] 抓图(当前帧)" << fi.fileName() << sizeText(fi.size());
            } else {
                qInfo() << "[视频] 抓图落盘:" << fi.fileName() << sizeText(fi.size());
            }
        });
    });
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
    m_snapThread = t;
    t->start();
}

int MediaStore::scanExportDir() {
    const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/data/export");
    QDir d(dir);
    if (!d.exists()) return 0;

    // ★ G-161（2026-12-10）：与 scanRecordDir 同一口径 —— (mtime, fileName) 稳定排序 +
    //   QSet 去重（原 O(n²) 线性查找）。
    // ★ G-040：排序/去重/条目构造由 media_files 统一提供。
    const QFileInfoList list = media_files::sortedEntries(
        dir, QStringList{QStringLiteral("*.csv"), QStringLiteral("*.xlsx"),
                         QStringLiteral("*.txt")});
    QSet<QString> known = media_files::knownPaths(m_files);
    int added = 0;
    for (const QFileInfo& fi : list) {
        const QString full = fi.absoluteFilePath();
        if (known.contains(full) || !shouldListManagedFile(full)) continue;
        m_files.prepend(media_files::makeEntry(fi, QStringLiteral("报表"), false));
        known.insert(full);
        ++added;
    }
    if (added > 0) {
        emit fileChanged();
        qInfo() << "[文件] 扫盘登记报表" << added << "条（" << dir << "）";
    }
    return added;
}

// ★ M29：日志/审计/人脸附件三个目录与已有 record/export 一样纳入台账。
//   仅列文件、不递归；人脸目录可有一层人员子目录，数据库与临时文件排除。
//   目录之间不重叠，因此同一实体不会被重复登记。
int MediaStore::scanAuxDirs()
{
    const QString data = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
    int added = 0;
    QSet<QString> known = media_files::knownPaths(m_files);
    struct Aux { const char* dir; const char* type; bool nested; };
    // ★ 审计修复 B4：审计导出 CSV 落在 audit/export/ 子目录，原来 audit 只列一层，
//   重启扫盘不递归 → 文件管理台账丢失这些导出文件。audit 按 nested=true 递归一层。
    static const Aux aux[] = {
        {"/log", "日志", false}, {"/audit", "审计", true}, {"/face", "人脸附件", true}
    };
    for (const Aux& a : aux) {
        const QString dirPath = data + QString::fromLatin1(a.dir);
        QDir dir(dirPath);
        if (!dir.exists()) continue;
        QStringList paths;
        for (const QFileInfo& fi : dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name))
            paths << fi.absoluteFilePath();
        if (a.nested) {
            for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                QDir personDir(sub.absoluteFilePath());
                for (const QFileInfo& fi : personDir.entryInfoList(
                         QDir::Files | QDir::NoDotAndDotDot, QDir::Name))
                    paths << fi.absoluteFilePath();
            }
        }
        for (const QString& path : paths) {
            const QString full = QDir::cleanPath(path);
            if (known.contains(full) || !shouldListManagedFile(full)) continue;
            const QFileInfo fi(full);
            const bool sim = false;
            m_files.prepend(media_files::makeEntry(fi, QString::fromLatin1(a.type), sim));
            known.insert(full);
            ++added;
        }
    }
    if (added > 0) {
        emit fileChanged();
        qInfo() << "[文件] 扫盘登记日志/审计/人脸附件" << added << "条";
    }
    return added;
}

void MediaStore::reconcileManagedFiles()
{
    // ★ M29：增删对账以盘上五个承诺目录为准。path 为空的 mock 演示项保留；
    //   未登记但盘上已有的文件由 scan* 补入，盘上消失的实体条目在这里摘掉。
    //   正在抽帧/导出的 src 即使暂时 stat 不到也不摘台账，避免删除/刷新
    //   与 worker 竞争时把“占用证据”抹掉。
    QSet<QString> disk;
    const QString data = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
    struct Root { const char* dir; bool nested; };
    // ★ 审计修复 B4：/audit 需包含 audit/export 子目录，对账时同样递归一层。
    static const Root roots[] = {{"/record", false}, {"/export", false},
                                 {"/audit", true}, {"/log", false}, {"/face", true}};
    for (const Root& r : roots) {
        QDir dir(data + QString::fromLatin1(r.dir));
        if (!dir.exists()) continue;
        for (const QFileInfo& fi : dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name))
            disk.insert(QDir::cleanPath(fi.absoluteFilePath()));
        if (r.nested) {
            for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                QDir personDir(sub.absoluteFilePath());
                for (const QFileInfo& fi : personDir.entryInfoList(
                         QDir::Files | QDir::NoDotAndDotDot, QDir::Name))
                    disk.insert(QDir::cleanPath(fi.absoluteFilePath()));
            }
        }
    }
    const int removed = media_store_policy::pruneMissingEntries(m_files, disk, m_fileLeases);
    if (removed > 0) {
        emit fileChanged();
        qInfo() << "[文件] 全目录对账摘除" << removed << "条（盘上不存在或已不属承诺目录）";
    }
}

void MediaStore::registerFile(const QString& path, const QString& type) {
    // ★ M29：主动登记也不能越过目录/隐私边界。审计导出仍走同一出口，
    //   但非承诺目录、数据库、临时文件不会被登记成可导出媒体。
    const QFileInfo fi(path);
    if (!shouldListManagedFile(path)) return;
    const QString actual = managedTypeForPath(path);
    if (actual.isEmpty()) return;
    const QString full = QDir::cleanPath(fi.absoluteFilePath());
    for (const QVariant& v : m_files)
        if (QDir::cleanPath(v.toMap().value(QStringLiteral("path")).toString()) == full) return;
    Q_UNUSED(type)
    addLocalFile(m_files, fi.fileName(), sizeText(fi.size()), actual, full);
    emit fileChanged();
}
