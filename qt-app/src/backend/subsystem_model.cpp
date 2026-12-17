// ============================================================
// 子系统数据/驱动接口实现
// ============================================================

#include "subsystem_model.h"
#include "history_store.h"
#include "backend_util.h"
#include "point_table.h"
#include "videoview.h"
#include "aivision.h"
#include "record_store.h"
#include "face_service.h"
#include "cfg_sync.h"        // ★ K06：配置回填时机判据（纯逻辑，可单测）

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QThreadPool>           // 历史导出后台化（sysroot 没有 libQt5Concurrent）
#include <QRunnable>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QThread>
#include <QUrl>
#include <cstddef>

#ifdef Q_OS_UNIX
#  include <signal.h>        // 录像收尾要发 SIGINT（见 stopRecorder 注释）
#endif

namespace {
// 历史导出的后台任务：跑在 QThreadPool 里。
//   ★ 为什么不用 QtConcurrent：本仓库 sysroot 只有 libQt5Concurrent.so 的符号链接、
//     没有实体库（链接报 No such file），而 QThreadPool/QRunnable 在 Qt5Core 里，板上必有。
//   K26：结果投递到应用对象，任务只持启动前建立的 WeakContext 与库路径值。
//   弱状态在 owner 析构前失效，队列内再验一次；判空与回投不再以裸 o 为中介。
//   任务不访问 HistoryStore，仍保留 dbPath/ids/days 的值拷贝。
class HistoryExportTask : public QRunnable {
public:
    // ★ G-047（2026-12-09）：导出天数由调用方传入（原硬编码 30 在任务里，
    //   接口形状暗示按需导出、实际天数写死）。整批测点共用同一天数。
    HistoryExportTask(const QString& dbPath, const QVector<int>& ids, int days,
                      worker_lifecycle::WeakContext owner)
        : m_dbPath(dbPath), m_ids(ids), m_days(days), m_owner(owner) { setAutoDelete(true); }

    void run() override {
        // ★ 2026-12-09 / 审计 G-011：一个任务串行导出整批测点。
        //   原来 QML 循环调用入口 → 每点一个任务，各自独立 SQLite 连接全量扫 minute，
        //   既放大锁冲突窗口，又让"导出全部"变成 N 个并发导出。
        QStringList paths;
        int failed = 0;
        for (int id : m_ids) {
            // 静态入口：只读入参副本，与 HistoryStore 的生死无关
            const QString full = HistoryStore::exportCsvThreadSafe(m_dbPath, id, m_days);
            if (full.isEmpty()) ++failed;
            else paths << full;
        }
        m_owner.deliver([paths, failed](const worker_lifecycle::WeakContext& w) {
            QPointer<SubsystemModel> o = w.guard<SubsystemModel>();
            if (!o) return;
            o->onExportBatchDone(paths, failed);
        });
    }

private:
    QString       m_dbPath;            // 库文件路径的值拷贝（任务期间不借用对象）
    QVector<int>  m_ids;               // 待导出的测点（去重、1..12 由调用方保证）
    int           m_days = 30;         // 导出最近 N 天（G-047）
    worker_lifecycle::WeakContext m_owner;
};

// 设置键 ↔ 点表寄存器映射（唯一入口）已挪到 point_table.h 的 PT::kSettingRegs：
// applySettings() 按它下发、syncSettingsFromConfig() 按它反解回显，与地址同源维护。
}

// -------------------- 5) 子系统数据/驱动接口 --------------------
void SubsystemModel::operator delete(void* p) noexcept
{
    if (!p) return;
    if (worker_lifecycle::takePreservedAddress(p)) return;
    ::operator delete(p);
}

void SubsystemModel::operator delete(void* p, std::size_t) noexcept
{
    SubsystemModel::operator delete(p);
}

SubsystemModel::SubsystemModel(QObject* parent) : QObject(parent) {
    // 局放三通道（0x0117~0x0122）：AA 超声波 / TEV 地电波 / UHF 特高频
    // ★ 2026-11-24：初值全零 —— 没装三合一局放传感器就是这个样子。
    //   原来这里填的是一组示例读数，结果"根本没接局放"的柜子上也显示图谱，
    //   还顶出一条「特高频 UHF 告警」。读数只由真数据源写入（见 AppCore 的轮询）。
    m_pd = QVariantList{
        QVariantMap{{"id",1},{"tag","AA"},{"name","超声波 AA"},{"count",0},{"amp",0.0},{"mean",0.0},{"unit","dBμV"},{"alarm",false},{"level",0},{"sim",true}},
        QVariantMap{{"id",2},{"tag","TEV"},{"name","地电波 TEV"},{"count",0},{"amp",0.0},{"mean",0.0},{"unit","dBmV"},{"alarm",false},{"level",0},{"sim",true}},
        QVariantMap{{"id",3},{"tag","UHF"},{"name","特高频 UHF"},{"count",0},{"amp",0.0},{"mean",0.0},{"unit","dBm"},{"alarm",false},{"level",0},{"sim",true}}
    };
    // 事件/操作记录：type 0=告警事件(0x0200 区) 1=操作记录(0x0D00 区)
    // ★ sim=true = 出厂示例。主板两个记录区的字段排布点表没给（缺口 Q7），
    //   屏侧还没解包真数据，所以这几条是造的。界面标"示例"，别混进真实记录里。
    m_records = new RecordStore(QVariantList{
        QVariantMap{{"time","10-24 09:12:33"},{"type",0},{"text","温度 2 告警"},{"value","60.3 ℃"},{"level",2},{"sim",true}},
        QVariantMap{{"time","10-24 09:10:02"},{"type",1},{"text","挂牌"},{"value","已挂牌"},{"level",0},{"sim",true}},
        QVariantMap{{"time","10-24 08:40:11"},{"type",1},{"text","禁止合闸 投入"},{"value","禁止合闸"},{"level",0},{"sim",true}},
        QVariantMap{{"time","10-24 07:55:02"},{"type",0},{"text","无线测温告警"},{"value","62.1 ℃"},{"level",2},{"sim",true}},
        QVariantMap{{"time","10-23 22:18:47"},{"type",1},{"text","加热 1 启动"},{"value","加热 1"},{"level",0},{"sim",true}},
        QVariantMap{{"time","10-23 20:02:31"},{"type",1},{"text","参数修改"},{"value","无线测温阈值"},{"level",0},{"sim",true}}
    }, this);
    connect(m_records, &RecordStore::eventsChanged, this, &SubsystemModel::eventsChanged);
    connect(m_records, &RecordStore::blockChanged,  this, &SubsystemModel::recordBlockChanged);

    // 媒体拆到 MediaStore：视频通道 / 录像 / 文件列表都在它内部，
    // 这里只做装配与信号中继（QML 的 API 不变）。
    m_media = worker_lifecycle::allocatePreservable<MediaStore>(this);
    connect(m_media, &MediaStore::videoChanged, this, &SubsystemModel::videoChanged);
    connect(m_media, &MediaStore::fileChanged,  this, &SubsystemModel::fileChanged);
    connect(m_media, &MediaStore::userNotify,   this, &SubsystemModel::userNotify);
    connect(m_media, &MediaStore::previewReady, this, &SubsystemModel::previewReady);
    connect(m_media, &MediaStore::recordLenChanged, this, &SubsystemModel::recordLenChanged);

    // 环境监控（P1 实时数据）：全部取自点表真实寄存器
    //   0x0107~0x010A 两路温湿度；0x0123 弧光（÷100 = mW/cm²）；0x0124 烟感（ppm）
    //   ★ 水浸 / 除湿机 / 过压 无点表数据源，已从界面移除
    m_env = QVariantList{
        QVariantMap{{"name","断路器室温度"},{"value",26.5},{"unit","℃"},{"online",true},{"alarm",false},{"key","temp1"}},
        QVariantMap{{"name","断路器室湿度"},{"value",58.0},{"unit","%RH"},{"online",true},{"alarm",false},{"key","hum1"}},
        QVariantMap{{"name","电缆室温度"},{"value",28.1},{"unit","℃"},{"online",true},{"alarm",false},{"key","temp2"}},
        QVariantMap{{"name","电缆室湿度"},{"value",61.0},{"unit","%RH"},{"online",true},{"alarm",false},{"key","hum2"}},
        QVariantMap{{"name","弧光强度"},{"value",0.35},{"unit","mW/cm²"},{"online",true},{"alarm",false},{"key","arc"},{"opt",1}},
        QVariantMap{{"name","烟雾浓度"},{"value",12.0},{"unit","ppm"},{"online",true},{"alarm",false},{"key","smoke"},{"opt",2}}
    };
    m_mech = QVariantList{
        QVariantMap{{"time","10-24 08:40:11"},{"op","合闸"},{"current",2.3},{"duration",58},{"speed",1.8}},
        QVariantMap{{"time","10-23 16:02:55"},{"op","分闸"},{"current",2.1},{"duration",41},{"speed",2.4}}
    };
    // 弧光保护（P5）：点表只有 0x0123 弧光电压 + 0x0017 告警值 + 0x0101 .12 告警位
    //   ★ 三相电流点表无源，已移除
    m_arc = QVariantList{
        QVariantMap{{"label","弧光强度"},{"value",0.35},{"unit","mW/cm²"},{"alarm",false},{"bar",true},{"ratio",0.35}},
        QVariantMap{{"label","弧光告警值"},{"value",500.0},{"unit",""},{"alarm",false},{"bar",false},{"ratio",0.0}},
        QVariantMap{{"label","保护状态"},{"value",0.0},{"unit","正常监视中"},{"alarm",false},{"bar",false},{"ratio",0.0}}
    };
    m_infrared.clear();
    for (int r = 0; r < 6; ++r) {
        QVariantList row;
        for (int c = 0; c < 8; ++c) row.append(28.0 + (r * 8 + c) % 5 * 3.2);
        m_infrared.append(QVariant::fromValue(row));
    }
    // 人脸库：真读 data/face/face.db（FaceStore）。模型层（YuNet/SFace 的 RKNN）
    // 已在 D:\dws_ai 数值验证过，这里只接"库"这一层。★ 不再造张三/李四的假人 ——
    // 假数据一律要标或关掉：以前这三条混在真库里，会被当成真授权名单。
    // 库没打开（或还没录入）时列表为空，界面据此显示"人脸库未初始化/空"
    // —— 列表与库的读取现在都在 FaceService 里。
    // 功能设置：键名与点表寄存器一一对应（见 applySettings 的 REG_MAP）
    m_settings = QVariantMap{
        {"title",        "电卫士智能操显终端"},   // 屏侧本地显示标题
        {"moduleAddr",   1},        // 0x0000
        {"baud",         "9600"},   // 0x0001 对外 RS485（屏侧链路固定 115200）
        {"wtAlarm",      60.0},     // 0x0002 无线测温告警值 ℃
        {"envTempAlarm", 60.0},     // 0x0003 环境温度告警值 ℃
        {"envHumAlarm",  90.0},     // 0x0004 环境湿度告警值 %RH
        {"heat1TStart",  5.0},      // 0x0005
        {"heat1TStop",   15.0},     // 0x0006
        {"heat1HStart",  80.0},     // 0x0007
        {"heat1HStop",   50.0},     // 0x0008
        {"heat2TStart",  5.0},      // 0x0009
        {"heat2TStop",   15.0},     // 0x000A
        {"heat2HStart",  80.0},     // 0x000B
        {"heat2HStop",   50.0},     // 0x000C
        {"smokeAlarm",   900},      // 0x0013 ppm
        {"aaAlarm",      30},       // 0x0014 dBμV
        {"tevAlarm",     30},       // 0x0015 dBmV
        {"uhfAlarm",     -30},      // 0x0016 dBm
        {"fireAlarm",    500},      // 0x0017
        {"sensor2Type",  1},        // 0x0019
        {"backlight",    5},        // 0x0038
        {"adminCode",    1234}      // 0x0039
    };

    // 记录区布局必须在构造时先装上：不装的话 RecordStore 里的布局 valid=false，
    // 第一次收到块也只能回一句"布局不可用"，等于白读。
    reloadRecordLayout();

    // 人脸库拆到 FaceService：数据库连接仍归主线程，异步任务仍由它自己起线程；
    // 这里只做装配与信号中继（QML 的 API 不变）。
    m_faceSvc = worker_lifecycle::allocatePreservable<FaceService>(this);
    connect(m_faceSvc, &FaceService::changed,       this, &SubsystemModel::faceChanged);
    // ★ G-014（2026-12-09）：删除人脸的结果（含照片目录清理失败）要能上屏。
    connect(m_faceSvc, &FaceService::userNotify,    this, &SubsystemModel::userNotify);
    connect(m_faceSvc, &FaceService::enrollDone,    this, &SubsystemModel::faceEnrollDone);
    connect(m_faceSvc, &FaceService::recognizeDone, this, &SubsystemModel::faceRecognizeDone);
    m_faceSvc->open();
}

SubsystemModel::~SubsystemModel()
{
    // K26：先停新任务、失效迟到回投，再给线程池任务一个有界等待窗口。
    // 线程池不保证能取消阻塞 SQLite 查询；超时后保留字节存储，结果只丢弃。
    m_lifecycle.detach();
    if (m_histBusy && !QThreadPool::globalInstance()->waitForDone(8000)) {
        qWarning() << "[测温] 历史导出退出超时：保留模型存储并丢弃迟到结果";
        worker_lifecycle::markPreservedAddress(this);
    }
}

// 扫 data/record，把盘上已有的 mp4/jpg 补进文件列表，并按盘上实际占用重算容量。
// 返回新登记的条数。
void SubsystemModel::addEvent(const QVariantMap& e) {
    if (m_records) m_records->addEvent(e);
}

void SubsystemModel::clearLocalEvents(int type) {
    // 只清屏侧这份列表。主板那两个区由线圈 8/9 自己清，这里不重复下发。
    // type<0 表示两块都清（给"清理演示数据"这类入口用）。
    const int n = m_records ? m_records->clearLocal(type) : 0;
    qInfo() << "[记录] 屏侧列表已清" << n << "条（type" << type << "）";
}

void SubsystemModel::attachAudit(AuditLog* audit)
{
    if (m_faceSvc && !m_faceSvcAuditAttached) {
        m_faceSvc->attachAudit(audit);
        m_faceSvcAuditAttached = true;
    }
}

QVariantMap SubsystemModel::settingSpec(const QString& key) const {
    for (const auto& r : PT::kSettingRegs) {
        if (key != QLatin1String(r.key)) continue;
        QVariantMap s;
        s.insert(QStringLiteral("label"), QString::fromUtf8(r.label));
        s.insert(QStringLiteral("isInt"), r.isInt);
        s.insert(QStringLiteral("min"), r.minV);
        s.insert(QStringLiteral("max"), r.maxV);
        s.insert(QStringLiteral("rangeText"), QString::fromUtf8(r.rangeText));
        s.insert(QStringLiteral("originText"), QString::fromUtf8(PT::settingRangeOriginText(r.origin)));
        s.insert(QStringLiteral("screenLimit"),
                 r.origin == PT::SettingRangeOrigin::ScreenEngineering);
        // 弧光在界面按 mW/cm² 录入，元数据同步到同一显示口径。
        if (key == QLatin1String("fireAlarm")) {
            s.insert(QStringLiteral("min"), 0.0);
            s.insert(QStringLiteral("max"), 10.24);
            s.insert(QStringLiteral("decimals"), 2);
            s.insert(QStringLiteral("displayScale"), 0.01);
        } else {
            s.insert(QStringLiteral("decimals"), r.isInt ? 0 : 1);
            s.insert(QStringLiteral("displayScale"), 1.0);
        }
        return s;
    }
    return {};
}

// R2-F-12：局放存在性只由 0x0106.5 在线位 + 数据新鲜度决定。
// 正常零读数不是"未安装"，离线旧值也不能冒充在线；未知与离线分开。
bool SubsystemModel::pdPresent() const { return pdAvailableFromFrame(m_pdOnline, m_pdStateKnown); }
int SubsystemModel::pdState() const {
    if (!m_pdStateKnown) return 0;
    return m_pdOnline ? 2 : 1;
}
void SubsystemModel::setPdOnline(bool online) {
    const bool known = true;
    if (m_pdStateKnown == known && m_pdOnline == online) return;
    m_pdStateKnown = known;
    m_pdOnline = online;
    if (!online) {
        for (auto& v : m_pd) {
            QVariantMap m = v.toMap();
            m["sim"] = false; m["alarm"] = false; m["level"] = 0;
            m["online"] = false;
            v = m;
        }
    } else {
        for (auto& v : m_pd) {
            QVariantMap m = v.toMap();
            m["sim"] = false; m["online"] = true;
            v = m;
        }
    }
    emit pdChanged();
}

void SubsystemModel::setPd(int id, double amp, double mean, int level, int count) {
    for (auto& v : m_pd) {
        QVariantMap m = v.toMap();
        if (m["id"].toInt() == id) {
            m["amp"] = amp; m["mean"] = mean; m["level"] = level;
            m["alarm"] = (level >= 2);
            // ★ G-179（2026-12-10）：原实现 count<0 时走"屏侧自增"，全仓没有调用方 ——
            //   唯一的调用点（app_core 喂真值）每次都给主板 0x0107 区的真实计数。
            //   自增分支已删除：计数只由主板给，屏侧不自造（自造的数会被现场当通道计数读）。
            m["count"] = qMax(0, count);
            m["sim"]   = false;          // 真实读数到了 → 这一页才算"装了传感器"
            v = m; break;
        }
    }
    emit pdChanged();
}
// ★ G-004（2026-12-09）：断链/数据超龄 → 局放三通道退回"无读数"。
//   取舍：入口/图谱宁可"不显示"，也不能把断链前的值继续当在线读数——后者会被现场
//   当成"局放正常"（更危险的方向）。这里不另造 0 dB 的假图谱（0 读起来像"没放电"），
//   改用 sim=false 让页面按"未接入"隐去；异常由顶栏"通信中断"承担表达。
void SubsystemModel::clearPdLive() {
    m_pdStateKnown = false;
    m_pdOnline = false;
    for (auto& v : m_pd) {
        QVariantMap m = v.toMap();
        m["amp"] = 0.0; m["mean"] = 0.0; m["level"] = 0;
        m["alarm"] = false; m["count"] = 0; m["sim"] = false;
        m["online"] = false;
        v = m;
    }
    emit pdChanged();
}
// 弧光页：强度 / 告警值 / 告警位都要跟 2 s 轮询刷新。
// ★ 2026-11-24 修：这三个数原来只在构造里赋一次初值（0.35 / 500 / 未告警），
//   没有任何代码再改它 —— 于是「弧光保护」页在真机上永远显示 0.35 mW/cm²，
//   看着像在工作、其实是块照片。环境卡里的弧光走的是另一条路（setEnvValues），
//   两处数据源同一个寄存器却各写一遍，也是这个 bug 藏得住的另一个原因。
void SubsystemModel::setArcValues(double intensity, double threshold, bool alarm, bool online) {
    if (m_arc.size() < 2) return;
    QVariantMap r0 = m_arc.at(0).toMap();
    r0["value"] = online ? intensity : 0.0;
    r0["online"] = online;
    r0["alarm"] = online && alarm;
    // 比例 = 强度 / 阈值，两者必须同量纲。
    // ★ 第二轮审计 K11（2026-12-12）：调用方改成传物理量阈值（mW/cm²），
    //   这里就不再需要任何缩放。阈值 <= 0 视为不可比，比例给 0 而不是除爆。
    r0["ratio"] = (online && threshold > 0) ? qBound(0.0, intensity / threshold, 1.0) : 0.0;
    QVariantMap r1 = m_arc.at(1).toMap();
    r1["value"] = double(threshold);
    // 阈值那一行原来 unit 是空串 —— 现场只看到一个 500，不知道是 raw 还是物理量。
    r1["unit"] = QStringLiteral("mW/cm²");
    m_arc[0] = r0;
    m_arc[1] = r1;
    emit arcChanged();
}

void SubsystemModel::setDemoData(bool on) {
    if (on) return;
    // 真机未收到首帧前局放也必须未知，不能沿用构造时的 sim=true。
    m_pdStateKnown = false;
    m_pdOnline = false;
    for (auto& v : m_pd) {
        QVariantMap m = v.toMap();
        m["sim"] = false; m["online"] = false;
        v = m;
    }
    emit pdChanged();
    const bool hadMech = !m_mech.isEmpty();
    const bool hadIr   = !m_infrared.isEmpty();
    m_mech.clear();
    m_infrared.clear();
    if (hadMech) emit mechChanged();
    if (hadIr)   emit infraredChanged();

    // ★ G-041（2026-12-09）：真机模式下事件/操作列表里的 6 条 sim 种子也要清。
    //   否则它们与主板 0x0200/0x0D00 真记录混在同一张列表，导出 CSV 时一并入表，
    //   现场无法区分真假（种子日期还是硬编码的"10-24"）。
    //   RecordStore 只提供"清某一类/全部本地条目"，没有按 sim 过滤删除的接口；
    //   本函数由 AppCore 在启用真数据源时调用一次，此刻列表里只有种子（还没收到真记录），
    //   所以"全清"与"只清 sim"等价。若调用顺序异常、列表里已混入真实记录，则一律不动 ——
    //   宁可留着种子，也不能误删真记录。Mock 模式（on=true 直接返回）保留种子。
    if (m_records) {
        const QVariantList evs = m_records->events();
        bool anySim = false, anyReal = false;
        for (const QVariant& v : evs) {
            if (v.toMap().value(QStringLiteral("sim")).toBool()) anySim = true;
            else                                                 anyReal = true;
        }
        if (anySim && anyReal) {
            qWarning() << "[记录] 真机模式下发现 sim 种子与真实记录混排，未自动清理（避免误删真实记录）";
        } else if (anySim) {
            // clearLocal 内部 emit eventsChanged（SubsystemModel::eventsChanged 已转发）
            const int n = m_records->clearLocal(-1);
            qInfo() << "[记录] 真机模式已清除" << n << "条 sim 示例记录（此后列表只含真实数据）";
        }
    }
}

void SubsystemModel::pushMech(const QVariantMap& r) {
    m_mech.prepend(r);
    if (m_mech.size() > 100) m_mech.removeLast();
    emit mechChanged();
}

// 由主板寄存器刷新环境卡（真机：驱动把 0x0107~0x010A/0x0123/0x0124 解析后调本槽）
void SubsystemModel::setEnvValues(const QVariantList& v) {
    // ★ 2026-12-09 / 审计 G-103：2s 轮询原来无条件整表替换 + emit —— 数值稳定时
    //   6 张卡的绑定每轮全量重求值，eglfs 软件渲染栈上白烧 CPU。
    //   现在逐卡浅比较上一轮（m_env 即缓存），未变不发信号；首轮必发。
    //   ★ 数据来源与节奏不动：仍是 AppCore 2s 定时器喂同一份寄存器快照。
    bool changed = !m_envSynced || m_env.size() != v.size();
    if (!changed) {
        for (int i = 0; i < v.size(); ++i) {
            if (m_env.at(i) != v.at(i)) { changed = true; break; }
        }
    }
    if (!changed) return;
    m_env = v;
    m_envSynced = true;
    emit envChanged();
}

void SubsystemModel::setSetting(const QString& k, const QVariant& v) {
    m_settings[k] = v;
    emit settingsChanged();
    // 若干设置需要立即同步到控制模型（真机由驱动回读寄存器后触发）
    // ★ 第二轮审计 K34（2026-12-12）：0x0039 操作密码不能进日志。
    //   setSetting("adminCode", v) 是参数页每次输入都会走的路径，原来直接
    //   v.toString() 打在 [设置] 行里；run.log / journald 会被导出给运维和厂家，
    //   明文密码一落盘，防爆破那套形同虚设。只打动作名，不打值。
    const QString shown = isSecretSetting(k) ? QStringLiteral("***") : v.toString();
    qInfo() << "[设置] 本地变更:" << k << "=" << shown;
}

ApplyResult SubsystemModel::applySettings() {
    // ★ 协议硬约束：点表不启用 0x10/0x0F，必须逐项 0x06 写单寄存器

    QVariantList items;
    // ★ 2026-12-09：加热启停交叉校验。单值范围校验拦不住"启 88 / 停 5"这种倒挂；
    //   整批拒绝并提示，避免"只下发一半参数"的半截状态。
    //   ★ G-001：温度与湿度的物理方向相反 —— 温度 start<stop，湿度 start>stop
    //   （80%RH 启除湿、50%RH 停，点表默认值即 800/500）。四组原先统一按 start<stop
    //   校验，默认参数不修改点保存也必失败；方向由 startHigher 显式给出。
    static const struct { const char* s; const char* e; const char* label; bool startHigher; } CROSS[] = {
        {"heat1TStart", "heat1TStop", "加热1 启/停温度", false},
        {"heat1HStart", "heat1HStop", "加热1 启/停湿度", true},
        {"heat2TStart", "heat2TStop", "加热2 启/停温度", false},
        {"heat2HStart", "heat2HStop", "加热2 启/停湿度", true},
    };
    // ★ 2026-12-09 / 审计 G-044：先逐项范围校验，越界项**不下发**（不再 & 0xFFFF 截断），
    //   合法项照常组批。单值槽（setBacklightMin 等）与组批路径从此同一个合法域。
    //   越界项收进 rejected，最后一次性 userNotify —— 只提示"超时/失败"而不说哪项越界，
    //   现场只会反复重试同一个非法值。
    QStringList rejected;
    QHash<QString, QVariant> accepted;
    for (const auto& e : PT::kSettingRegs) {
        if (!m_settings.contains(e.key)) continue;
        // ★ 审计修复 A2：模块地址只读（点表白名单明确排除 0x0000）。
        //   不校验、不组帧、不下发，避免被 doWrite 白名单拦下后把批次卡住。
        if (e.reg == PT::MODULE_ADDR) continue;
        const QVariant v = m_settings[e.key];
        const double num = e.isInt ? double(v.toInt()) : v.toDouble();
        if (!qIsFinite(num) || num < e.minV || num > e.maxV) {
            const QString shown = e.isInt ? QString::number(v.toInt())
                                          : QString::number(v.toDouble(), 'f', 1);
            // ★ 第二轮审计 K34（2026-12-12）：越界提示本身也会把值拼进去。
            //   密码类（0x0039）越界时同样不能把用户输入原样写进通知与日志 ——
            //   用户输的是 10234，那也是他真实密码的前四位，不能落盘。
            const bool secret = isSecretSetting(QString::fromLatin1(e.key));
            const QString masked = secretMasked(secret, shown);
            rejected << QStringLiteral("%1 %2（合法 %3）")
                            .arg(QString::fromUtf8(e.label), masked,
                                 QString::fromUtf8(e.rangeText));
            qInfo() << "[设置] 拒绝越界项（未下发）:" << e.key << "=" << masked
                    << "合法域:" << e.rangeText;
            continue;
        }
        accepted.insert(QString::fromLatin1(e.key), v);
    }

    // 交叉校验只对**通过范围校验**的两端做：某一端已越界时再报"倒挂"会误导排查。
    for (const auto& c : CROSS) {
        const QString sk = QString::fromLatin1(c.s);
        const QString ek = QString::fromLatin1(c.e);
        if (!accepted.contains(sk) || !accepted.contains(ek)) continue;
        const QString err = startStopCrossCheck(accepted[sk].toDouble(),
                                                accepted[ek].toDouble(),
                                                c.startHigher);
        if (!err.isEmpty()) {
            emit userNotify(QStringLiteral("参数保存失败：%1 %2")
                            .arg(QString::fromUtf8(c.label), err), false);
            // ★ K43：交叉校验失败 = 整批拒绝、一帧未发。必须把这件事告诉调用方，
            //   否则 QML 会在"什么都没发生"之后照样标"已保存"。
            qWarning().noquote() << "[参数] 交叉校验失败，整批拒绝（未下发任何帧）:"
                                 << QString::fromUtf8(c.label) << err;
            return ApplyResult::Rejected;
        }
    }

    for (const auto& e : PT::kSettingRegs) {
        const QString key = QString::fromLatin1(e.key);
        if (!accepted.contains(key)) continue;
        const QVariant v = accepted[key];
        const int raw = e.isInt ? v.toInt() : qRound(v.toDouble() * 10);
        // ★ 2026-12-15：配置区是 16 位有符号（温度/UHF 告警可为负），
        //   按 qint16 显式编码成补码位型；与 syncSettingsFromConfig() 的
        //   `qint16(cfg.at(reg))` 读数路径严格对称。原来 `raw & 0xFFFF`
        //   数值上等价（65506 就是 -30 的补码），但语义不明、下游校验
        //   曾按无符号解而整批拒绝；这里把"有符号补码"写清楚。
        const quint16 wire = quint16(qint16(raw));
        items.append(QVariantMap{
            {"addr",  int(e.reg)},
            {"val",   int(wire)},
            {"label", QString::fromUtf8(e.label)}
        });
        // ★ G-045：这里只是"入队"，批次尚未下发、更未收到主板回执。
        emit settingQueued(e.key, v);
    }

    // 越界项明确告知（最多列 3 条，避免一屏塞满），合法项已在上面照常组批。
    if (!rejected.isEmpty()) {
        const QString head = QStringLiteral("参数保存：%1 项越界未下发（其余项已下发）—— %2")
                                 .arg(rejected.size())
                                 .arg(QStringList(rejected.mid(0, 3)).join(QStringLiteral("；")));
        emit userNotify(rejected.size() > 3
                            ? head + QStringLiteral(" 等 %1 项").arg(rejected.size())
                            : head, false);
    }

    // 波特率是枚举码，但点表只写了"默认 9600"，没给 0/1/2…对应哪一档。
    // 猜一个值写进去可能直接把对外 485 配错（现场要拆机才能改回来）→
    // 明确不下发，并把这条"故意没做"写进审计，别让操作凭空消失。
    if (m_settings.contains("baud")) {
        items.append(QVariantMap{
            {"addr",  int(PT::BAUD_RATE)},
            {"val",   0},
            {"label", QStringLiteral("对外RS485波特率")},
            {"skip",  QStringLiteral("点表只给了默认值 9600，未给枚举编码，屏侧不下发（需主板方确认）")}
        });
        emit settingQueued("baud", m_settings["baud"]);
    }

    // ★ 第二轮审计 K43（2026-12-12）：区分"真有帧要发"与"全都是 skip/未变"。
    //   原来这两者都走到 `emit settingWriteBatch(items)`，而下游 applyParamBatch
    //   在 todo.isEmpty() 时会写 Ack + feedback(...,true) —— 于是"只把波特率
    //   改了一下"（唯一一项被 skip）也能看到绿色"参数保存：无需变更"，
    //   用户以为存进去了，实际一帧没发。
    //   现在：只要所有项都带 skip，就明确视为 NothingToDo 且**不算成功**。
    int willSend = 0, willSkip = 0;
    for (const QVariant& v : items) {
        if (v.toMap().value(QStringLiteral("skip")).toString().isEmpty()) ++willSend;
        else ++willSkip;
    }
    if (willSend == 0) {
        QStringList why;
        for (const QVariant& v : items)
            why << v.toMap().value(QStringLiteral("label")).toString()
                   + "：" + v.toMap().value(QStringLiteral("skip")).toString();
        const QString msg = QStringLiteral("参数未下发：%1 项全部不适用（%2）")
                                .arg(willSkip)
                                .arg(why.join(QStringLiteral("；")));
        // ★ 用 warn 语气：这不是"成功"，是"什么也没做"。
        emit userNotify(msg, false);
        qWarning().noquote() << "[参数]" << msg;
        return ApplyResult::NothingToDo;
    }

    qInfo() << "[下发] 参数保存：共" << items.size() << "项交给下发闭环"
            << QStringLiteral("（其中 %1 项下发、%2 项跳过）").arg(willSend).arg(willSkip)
            << "（0x003B DEVICE_FLASH_INIT 禁止写入，清单不含该地址）";
    // ★ 审计修复 A2：同步派发并看实际入队帧数。
    //   一帧都没入队（controlReady 不成立 / 被锁 / 被拒）不得返回 Dispatched ——
    //   否则 QML 会 markSaved() 并显示"已下发"，实际一帧未发。
    if (m_settingDispatchFn) {
        const int dispatched = m_settingDispatchFn(items);
        if (dispatched > 0) return ApplyResult::Dispatched;
        if (dispatched < 0) return ApplyResult::NothingToDo;
        return ApplyResult::Rejected;
    }
    emit settingWriteBatch(items);
    return ApplyResult::Dispatched;
}

// ★ K43：给 QML 的整型包装。映射与 ApplyResult 一一对应，**改动要同步两处**：
//   0 = Dispatched / 1 = NothingToDo / 2 = Rejected
int SubsystemModel::applySettingsForUi()
{
    switch (applySettings()) {
    case ApplyResult::Dispatched:  return 0;
    case ApplyResult::NothingToDo: return 1;
    case ApplyResult::Rejected:    return 2;
    }
    return 2;    // 不认识的结局按"被拒绝"处理（fail-closed，不冒充成功）
}

// 配置区(0x0000 起 60 字)回读 → 用主板真值回填 settings。
//
// ★ 第二轮审计 K06（2026-12-12）：原来这里 `if (m_settingsSynced) return;`，
//   只在**第一次**回填，之后 2s 轮询只更新 m_cfg、不更新页面要显示的 m_settings。
//   于是：用户改参数 → 本地立刻变请求值 → 主板**拒写/夹值** → 后续回读被 guard
//   丢掉 → 页面长期显示那个没生效的请求值；下次保存还以这个假值为基准。
//
//   现在改为"按条件刷新"（判据在 cfg_sync.h）：
//     · 首轮无条件灌（否则首屏空白）；
//     · 之后仅当 无编辑草稿 + 无在途批次 + 内容确实变了 才刷新；
//     · 批次失败时**强制**刷新（noteBatchSettled 置位），
//       宁可打断草稿也要把主板真值显示出来 —— 否则假值会一直挂着。
//   原文要求"必须避免简单每次覆盖用户正在编辑的值"，这三条正是那个边界。
void SubsystemModel::syncSettingsFromConfig(const QVector<quint16>& cfg) {
    if (cfg.isEmpty()) return;

    const bool first    = !m_settingsSynced;
    const bool changed  = cfg_sync::snapshotChanged(m_lastCfgHint, cfg);
    const bool dirty    = m_dirtyDraftFn   ? m_dirtyDraftFn()   : false;
    const bool pending  = m_pendingBatchFn ? m_pendingBatchFn() : false;

    // 首轮无条件；之后走判据。
    const bool refresh =
        first || m_forceSettingsRefresh
        || cfg_sync::mayRefreshDisplay(dirty, pending, changed);

    // 无论这次刷不刷新，都要记住"上一次看到的主板值" —— 否则 changed 永远为真，
    // 每 2s 都判定"变了"，反而把 dirty/pending 的保护绕过去（判据就废了）。
    m_lastCfgHint = cfg;

    if (!refresh) {
        // 被 dirty/pending 挡下时留一句，便于现场核对"为什么界面没跟着变"。
        if (changed && (dirty || pending)) {
            qInfo() << "[设置] 主板配置区已变化，但用户在编辑/批次在途 → 暂不覆盖显示"
                    << QStringLiteral("(dirty=%1 pending=%2)").arg(dirty).arg(pending);
        }
        return;
    }

    const bool forced = m_forceSettingsRefresh;
    m_forceSettingsRefresh = false;

    for (const auto& e : PT::kSettingRegs) {
        if (e.reg >= cfg.size()) continue;
        // 配置区按 16 位有符号语义还原（温度/UHF 告警可为负）；
        // 非整型字段点表口径是 ÷10（如 600 → 60.0℃）。
        const qint16 raw = qint16(cfg.at(e.reg));
        m_settings[e.key] = e.isInt ? QVariant(int(raw)) : QVariant(double(raw) / 10.0);
    }
    m_settingsSynced = true;
    emit settingsChanged();
    // ★ 2026-12-15：强制刷新要额外告诉参数页"这次是真的纠偏"——
    //   settingsChanged 只保证 m_settings 变了，而页面上每个 Input 的 text
    //   绑定在 onCompleted 的 refillInputs() 赋初值时已被撕断，程序改值不会回显。
    //   页面收到本信号后做一次 resetDraft()：重填输入框 + 把草稿基线换成主板真值
    //   （正是 cfg_sync::shouldRebaseDraft 的语义，此前该判据一直没人调用）。
    if (forced) emit settingsForcedRefresh();
    if (first)
        qInfo() << "[设置] 已用主板配置区真值回填设置页（首次）";
    else if (forced)
        qInfo() << "[设置] 批次失败后强制按主板真值刷新设置页（覆盖未生效的请求值）";
    else
        qInfo() << "[设置] 主板配置区变化 → 按真值刷新设置页";
}

// ★ K06：批次到终态。失败过就置"强制刷新"位，等下一次配置回读把它用掉。
//   为什么不等回读自己判断：回读是 2s 周期，失败后 draft 往往还是脏的
//   （用户还盯着自己改的值），仅靠 mayRefreshDisplay 会把这次刷新挡掉，
//   假值就继续挂着 —— 而"批次已失败"恰恰是最需要覆盖显示的情况。
void SubsystemModel::noteBatchSettled(bool failed)
{
    if (!cfg_sync::mustForceRefreshAfterFailure(failed)) return;
    m_forceSettingsRefresh = true;
    qWarning() << "[设置] 参数批次未成功 → 下一次配置回读将强制按主板真值刷新显示";
}

// 事件 / 操作记录区（0x0200 161 字 / 0x0D00 141 字）
// ------------------------------------------------------------
// 点表 V1.1 只给了结构，没给每条字段排布（缺口 Q7）。存储与解析已拆到
// RecordStore（record_store.h）；这里只做门面转发，QML 不需要改。
// ============================================================
void SubsystemModel::applyRecordBlock(int which, const QVector<quint16>& raw)
{
    if (m_records) m_records->applyBlock(which, raw);
}

QVariantMap SubsystemModel::recordBlockInfo(int which) const
{
    return m_records ? m_records->blockInfo(which) : QVariantMap{};
}

QString SubsystemModel::reloadRecordLayout()
{
    return m_records ? m_records->reloadLayout() : QString();
}

QString SubsystemModel::exportEvents(const QString& filter) {
    // 2026-10-28 修：原来只往文件列表塞一条"18 KB 的 .xlsx"——不生成文件、
    // 界面不给提示，点了就是"没反应"；而且 CSV 内容挂 .xlsx 后缀，Excel 打开
    // 会报"格式与扩展名不符"，等于给现场挖坑。现在真写 CSV、真反馈。
    //
    // 数据源 = 主板 0x0200（告警）/ 0x0D00（操作）两区。点表没给每条的字段排布
    // （缺口 Q7），所以导出的就是屏上正在显示的那份，不假装比它更新。
    // ★ G-122（2026-12-09）：filter 只认白名单；文件名用内部枚举拼装，不再直接把
    //   调用方字符串塞进文件名/路径。Q_INVOKABLE 的入参对后端不可信：带 "../" 或
    //   路径分隔符就能把导出文件写到预期目录之外（本地单机风险有限，但属防御缺失）。
    const QString FLT_ALL   = QStringLiteral("全部");
    const QString FLT_ALARM = QStringLiteral("告警");
    const QString FLT_OP    = QStringLiteral("操作");
    QString tag;                                   // 文件名专用内部枚举
    if (filter == FLT_ALL || filter.isEmpty())    tag = QStringLiteral("all");
    else if (filter == FLT_ALARM)                 tag = QStringLiteral("alarm");
    else if (filter == FLT_OP)                    tag = QStringLiteral("op");
    else {
        emit userNotify(QStringLiteral("导出失败：不支持的筛选条件"), false);
        return QString();
    }
    const bool wantAlarm = (filter != FLT_OP);
    const bool wantOp    = (filter != FLT_ALARM);

    QStringList lines;
    lines << QStringLiteral("序号,时间,类型,描述,数值,级别");
    int n = 0;
    for (const QVariant& v : (m_records ? m_records->events() : QVariantList{})) {
        const QVariantMap m = v.toMap();
        const int type = m["type"].toInt();
        if (type == 0 && !wantAlarm) continue;
        if (type != 0 && !wantOp)    continue;
        ++n;
        lines << QString("%1,%2,%3,%4,%5,%6")
                 .arg(n)
                 .arg(csvCell(m["time"].toString()))
                 .arg(type == 0 ? QStringLiteral("告警事件") : QStringLiteral("操作记录"))
                 .arg(csvCell(m["text"].toString()))
                 .arg(csvCell(m["value"].toString()))
                 .arg(levelName(m["level"].toInt()));
    }
    if (n == 0) {
        emit userNotify(QStringLiteral("导出失败：当前筛选下没有记录"), false);
        return QString();
    }
    // ★ G-122：文件名只用白名单映射出的 tag，不含任何调用方可控字符。
    const QString fn = QString("事件记录_%1_%2.csv").arg(tag)
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));
    const QString full = uiExportDir() + "/" + fn;
    QFile f(full);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        emit userNotify(QStringLiteral("导出失败：写不了 %1").arg(full), false);
        return QString();
    }
    QTextStream ts(&f);
    ts.setCodec("UTF-8");
    ts.setGenerateByteOrderMark(true);   // 不带 BOM，Excel 会按 GBK 猜、中文全乱
    for (const QString& l : lines) ts << l << "\n";
    f.close();

    if (m_media) m_media->registerFile(full, QStringLiteral("报表"));
    emit userNotify(QString("已导出 %1 条 → %2（文件管理页可见）").arg(n).arg(fn), true);
    qInfo() << "[事件] 报表导出" << n << "条 →" << full;
    return full;
}
QString SubsystemModel::exportTempHistory(int id) {
    return exportTempHistoryDays(id, m_tempExportDays);
}

QString SubsystemModel::exportTempHistoryDays(int id, int days) {
    // 单点入口保留：内部走批量任务（ids={id}），门禁与回调只有一套
    QVariantList ids;
    ids << id;
    exportTempHistoryBatchDays(ids, days);
    return QString();   // 异步：结果由 onExportBatchDone 回执
}

void SubsystemModel::exportAllTempHistory() {
    exportAllTempHistoryDays(m_tempExportDays);
}

void SubsystemModel::exportAllTempHistoryDays(int days) {
    QVariantList ids;
    for (int i = 1; i <= 12; ++i) ids << i;
    exportTempHistoryBatchDays(ids, days);
}

// ★ G-047（2026-12-09）：导出天数可配。1~3650 兜住明显手误（0 会导出空表、
//   超大值等于全量扫库）；QML 档位选择走 setTempExportDays，默认 30 保持原行为。
void SubsystemModel::setTempExportDays(int days) {
    m_tempExportDays = qBound(1, days, 3650);
}

void SubsystemModel::exportTempHistoryBatch(const QVariantList& ids) {
    exportTempHistoryBatchDays(ids, m_tempExportDays);
}

void SubsystemModel::exportTempHistoryBatchDays(const QVariantList& ids, int days) {
    if (m_lifecycle.detached()) return;
    // ★ 2026-12-09 / 审计 G-011：并发门禁（同 faceBusy 教训）——
    //   在途时再点只提示，不再起第二个任务（两个任务各自独立 SQLite 连接全量扫 minute，
    //   还会在同一秒写同名 CSV 互相截断）。
    if (m_histBusy) {
        emit userNotify(QStringLiteral("上一份温度历史还在导出，请稍候"), false);
        return;
    }
    if (!m_hist) {
        emit userNotify(QStringLiteral("导出失败：历史库没接上"), false);
        return;
    }
    // 去重 + 过滤 1..12（QML 传数组时类型是 QVariantList，脏值一律忽略）
    QVector<int> clean;
    for (const QVariant& v : ids) {
        bool ok = false;
        const int id = v.toInt(&ok);
        if (!ok || id < 1 || id > 12 || clean.contains(id)) continue;
        clean.append(id);
    }
    if (clean.isEmpty()) {
        emit userNotify(QStringLiteral("导出失败：没有有效的测点"), false);
        return;
    }
    // ★ 2026-12-09 / 审计 G-010：路径在**构造任务前**于主线程取好再传值拷贝；
    //   此后任务不再触碰 HistoryStore，AppCore 析构先后顺序不再影响它。
    const QString dbPath = m_hist->dbPath();
    if (dbPath.isEmpty()) {
        emit userNotify(QStringLiteral("导出失败：历史库路径为空"), false);
        return;
    }
    m_histBusy = true;
    const auto weak = worker_lifecycle::makeWeakContext(this, m_lifecycle);
    QThreadPool::globalInstance()->start(
        new HistoryExportTask(dbPath, clean, qBound(1, days, 3650), weak));
    emit userNotify(QString("正在导出 %1 个测点的温度历史（近 %2 天）…")
                        .arg(clean.size()).arg(qBound(1, days, 3650)), true);
}

void SubsystemModel::onExportBatchDone(const QStringList& paths, int failed) {
    m_histBusy = false;
    for (const QString& full : paths)
        if (m_media) m_media->registerFile(full, QStringLiteral("报表"));
    if (paths.isEmpty()) {
        emit userNotify(QStringLiteral("导出失败：历史库写不进去"), false);
        return;
    }
    if (failed > 0)
        emit userNotify(QString("已导出 %1 份温度历史（失败 %2 份）→ 文件管理页可见")
                            .arg(paths.size()).arg(failed), true);
    else
        emit userNotify(QString("已导出 %1 份温度历史 → 文件管理页可见").arg(paths.size()), true);
    qInfo() << "[测温] 历史导出完成:" << paths.size() << "份，失败" << failed << "份";
    for (const QString& p : paths) qInfo() << "    " << p;
}
// ===== 人脸：门面转发到 FaceService（QML API 不变）=====
void SubsystemModel::loadFaceLib() { if (m_faceSvc) m_faceSvc->load(); }

QString SubsystemModel::enrollFace(const QString& name, const QString& role,
                                   const QString& photoPath, const QVariantList& embedding)
{
    Q_UNUSED(name); Q_UNUSED(role); Q_UNUSED(photoPath); Q_UNUSED(embedding);
    // K15：旧同步入口不再能绕过 AppCore 的一次性管理员授权。
    emit userNotify(QStringLiteral("仅管理员认证通过后可录入或修改人员角色"), false);
    return QStringLiteral("缺少管理员一次性授权，已拒绝");
}

bool SubsystemModel::startFaceEnroll(const QString& name, const QString& role,
                                     const QString& actorName, const QString& actorRole)
{
    if (!m_faceSvc) return false;
    return m_faceSvc->startEnrollAuthorized(name, role, actorName, actorRole);
}

QVariantList SubsystemModel::faceLib() const { return m_faceSvc ? m_faceSvc->faceLib() : QVariantList{}; }
bool SubsystemModel::faceBusy() const { return m_faceSvc && m_faceSvc->busy(); }

QVariantMap SubsystemModel::faceInfo() const
{
    return m_faceSvc ? m_faceSvc->info() : QVariantMap{};
}

QVariantMap SubsystemModel::matchFace(const QVariantList& embedding)
{
    return m_faceSvc ? m_faceSvc->match(embedding) : QVariantMap{};
}

QString SubsystemModel::setFaceThreshold(double value)
{
    return m_faceSvc ? m_faceSvc->setThreshold(value) : QStringLiteral("人脸服务未初始化");
}

void SubsystemModel::removeFace(int id) { if (m_faceSvc) m_faceSvc->removeFace(id); }
// ★ G-013（2026-12-09）：按姓名删除。QML 传 modelData.name，不再经过屏侧序号 ——
//   旧列表未刷新时序号会指向库里另一个人（删错人，人脸库关系高危操作授权）。
void SubsystemModel::removeFaceByName(const QString& name) { if (m_faceSvc) m_faceSvc->removeFaceByName(name); }

bool SubsystemModel::removeFaceAuthorized(const QString& name, const QString& actorName,
                                          const QString& actorRole, QString* failureReason)
{
    if (!m_faceSvc) {
        if (failureReason) *failureReason = QStringLiteral("人脸服务未初始化");
        return false;
    }
    return m_faceSvc->removeAuthorized(name, actorName, actorRole, failureReason);
}

bool SubsystemModel::setFaceRoleAuthorized(const QString& name, const QString& role,
                                           const QString& actorName, const QString& actorRole)
{
    if (!m_faceSvc) return false;
    return m_faceSvc->setRole(name, role, actorName, actorRole);
}

quint64 SubsystemModel::recognizeFaceAsync(quint64 authGeneration)
{
    return m_faceSvc ? m_faceSvc->recognizeAsync(authGeneration) : 0;
}
void SubsystemModel::invalidateFaceRecognition() { if (m_faceSvc) m_faceSvc->invalidateRecognition(); }
void SubsystemModel::enrollFaceAsync(const QString& name, const QString& role)
{
    Q_UNUSED(name); Q_UNUSED(role);
    // K15：QML 旧入口只给出拒绝原因，不能自报管理员或绕过一次性句柄。
    emit userNotify(QStringLiteral("请先完成管理员认证后再录入人员"), false);
}
void SubsystemModel::faceWarmStart() { if (m_faceSvc) m_faceSvc->warmStart(); }
void SubsystemModel::faceWarmStop()  { if (m_faceSvc) m_faceSvc->warmStop(); }
// ★ G-016（2026-12-09）：预热流健康状态透给弹层（每秒拉一次，空串=正常）。
QString SubsystemModel::aiCameraStatus() const { return AiVision::warmStatus(); }

// ===== 媒体：门面转发到 MediaStore（QML API 不变）=====
QVariantList SubsystemModel::videoChannels() const { return m_media ? m_media->videoChannels() : QVariantList{}; }
int SubsystemModel::recordLenIndex() const { return m_media ? m_media->recordLenIndex() : 1; }
QVariantList SubsystemModel::fileList() const { return m_media ? m_media->fileList() : QVariantList{}; }
QString SubsystemModel::storageInfo() const { return m_media ? m_media->storageInfo() : QString(); }
void SubsystemModel::refreshVideo() { if (m_media) m_media->refreshVideo(); }
void SubsystemModel::setRecordLen(const QString& len) { if (m_media) m_media->setRecordLen(len); }
void SubsystemModel::startEventRecord(int ch, const QString& reason) { if (m_media) m_media->startEventRecord(ch, reason); }
void SubsystemModel::stopEventRecord(int ch) { if (m_media) m_media->stopEventRecord(ch); }
void SubsystemModel::saveSnapshot(int ch) { if (m_media) m_media->saveSnapshot(ch); }
void SubsystemModel::refreshFiles() { if (m_media) m_media->refreshFiles(); }
void SubsystemModel::exportFile(const QString& name) { if (m_media) m_media->exportFile(name); }
void SubsystemModel::exportFileAuthorized(const QString& name, const QString& actorName,
                                          const QString& actorRole)
{
    if (m_media) m_media->exportFileAuthorized(name, actorName, actorRole);
}
void SubsystemModel::deleteFile(const QString& name)  { if (m_media) m_media->deleteFile(name); }
void SubsystemModel::registerFile(const QString& path, const QString& type) { if (m_media) m_media->registerFile(path, type); }
void SubsystemModel::requestPreview(const QString& name) { if (m_media) m_media->requestPreview(name); }
