// ============================================================
// 统一日志出口实现
// ------------------------------------------------------------
// 落盘策略：
//   文件      <程序目录>/data/log/run.log，滚动保留 run.log + run.log.1~5
//   单文件    2 MB（够现场正常运行两三天；故障暴涨时前面几轮也还在）
//             ★ G-025：JOURNAL_STREAM 模式下跳过本机文件（临时取证用 DDCJ_LOG_FILE=1 强制写）
//   级别      debug 默认不落盘（QML 的 console.log 会把它冲成噪声），
//             DDCJ_LOG_LEVEL=debug 时全量落盘
//   stderr    永远全量 —— 本机调试照旧看得见；板上 systemd 用 StandardOutput=journal
//             接进 journald。★ 2026-12-09 / G-025：JOURNAL_STREAM 已设时程序**不再**重复
//             写 data/log/run.log（journald 单份 + journald.conf 封口），否则就是双份落盘。
// 失败降级：一旦建不了文件或写失败，永久只走 stderr，并只提示一次。
//   ★ 不能因为日志写不进去就影响主功能 —— 那才是本末倒置。
//
// ★ 2026-12-09 / 审计 G-105：写盘改**异步有界队列**。
//   旧实现每条日志在全局锁内 write+flush 两次 syscall：eMMC 忙时单条几十 ms，
//   持锁期间其它线程（含通信层诊断）的 qInfo 全排队，故障风暴时日志 IO 反噬通信，
//   形成"IO 慢 → 主线程卡 → 更多超时 → 更多警告"的自激励环。
//   现在：qInfo/qWarning 只做"拼行 + 入队"立即返回；专用写线程每 ~200ms 批量
//   write + flush 一次；队列上限 4096 条，满了丢弃并计数（退出时落一条汇总）；
//   Fatal / QtFatalMsg 与显式 flush() 强制同步落盘（有上限等待，不被日志拖死）。
//   g_file/g_size/g_fileOk 与队列收敛到同一把 g_mtx：处理器侧只在锁内读写状态标志，
//   文件对象本身只由写线程独占（无其它线程并发访问 = 无数据竞争）。
// ============================================================

#include "logsys.h"
#include "logsys_shutdown.h"   // ★ K40：退出等待预算（纯判据，可单测）

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QStorageInfo>
#include <QStringList>
#include <QSysInfo>
#include <QWaitCondition>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

constexpr qint64 kMaxBytes  = 2 * 1024 * 1024;   // 单文件 2 MB
constexpr int    kBackups   = 5;                 // 连当前文件共 6 个
constexpr int    kModuleMax = 20;                // 模块标签最长 20 字，超了当正文

// ★ G-105：异步写队列参数
constexpr int    kQueueMax    = 4096;   // 有界队列上限，超出丢弃并计数
constexpr int    kFlushMs     = 200;    // 写线程空转时的批量刷新周期
constexpr int    kFlushWaitMs = 3000;   // 同步 flush 的最长等待（防止写线程异常拖死退出）

// ★ G-105：一把锁统管"待写队列 + 文件状态标志"。
//   约定：g_file/g_size 只由写线程独占（install 里打开文件也发生在写线程启动之前）；
//   g_fileOk 由写线程在锁内置 false，处理器在当前锁内读；队列与计数器均在锁内。
QMutex           g_mtx;
QWaitCondition   g_cv;           // 有新行 / 停止请求时唤醒写线程
QWaitCondition   g_flushedCv;    // 写线程把 flushReq 追平后唤醒等待方

// ★ 第二轮审计 K40（2026-12-12）：stderr 用**独立**的一把锁。
//   原来 handler 在 g_mtx 内做 fputs+fputc+fflush 整行写（G-182 为避免多线程
//   插行而加的），而 g_mtx 同时也是写线程持有去写盘的锁。于是：
//     journald / 串口 console 一旦背压，stderr 写变慢
//       → handler 长时间持有 g_mtx
//       → 写线程拿不到锁（连"出队"都做不到）
//       → 所有其它线程的 qInfo 也全部阻塞在这把锁上
//   这和首轮"日志只入队不阻塞"的初衷正相反，而且退出时 shutdown() 的
//   join() 还会无限等一个永远抢不到锁的写线程。
//   现在：g_stderrMx 只负责"整行原子"，持有时长 = 一次 stderr 写；
//   g_mtx 只保护队列与文件状态，两者互不嵌套（**任何路径都不得同时持有两把**，
//   否则又是新的死锁面）。整行原子性没有丢，跨锁的串行点没有了。
QMutex           g_stderrMx;

// ★ K40：退出时写线程的有界等待预算 —— 已抽到 logsys_shutdown.h（纯判据，可单测）。

QFile            g_file;
QString          g_dir;
QString          g_path;
qint64           g_size      = 0;
bool             g_fileOk    = true;    // 写盘可用；失败一次就永久降级，不反复重试
bool             g_installed = false;
bool             g_journalOnly = false;  // G-025：journald 接管时按策略不写文件
bool             g_verbose   = false;   // DDCJ_LOG_LEVEL=debug → debug 也落盘

QList<QByteArray> g_queue;              // 待写整行（已拼好时间戳/级别，UTF-8）
qint64           g_dropped   = 0;       // 因队列满被丢弃的条数（退出时汇总）
qint64           g_flushReq  = 0;       // 同步 flush 请求序号
qint64           g_flushDone = 0;       // 写线程已追平的序号
bool             g_writerRunning = false;
// ★ K40：写线程已退出（写线程自己在退出前锁内置位）。
//   shutdown() 用它做"有界等待"，与 g_writerRunning（shutdown 自己收尾时清）分开。
bool             g_writerExited  = false;
bool             g_writerStop    = false;
// ★ 审计修复 C9：写线程对象放在堆上管理 —— 退出超时时 detach 并故意泄漏该对象，
//   避免静态 std::thread 析构时因仍 joinable 触发 std::terminate。
std::thread*     g_writer = nullptr;

// ---------------------------------------------------------------- 级别

const char* levelTag(QtMsgType t)
{
    switch (t) {
    case QtDebugMsg:    return "DBG";
    case QtInfoMsg:     return "INF";
    case QtWarningMsg:  return "WRN";
    case QtCriticalMsg: return "ERR";
    case QtFatalMsg:    return "FTL";
    }
    return "???";
}

// 消息开头的 "[xxx]" → 模块名。
// ★ 手写解析而不是正则：这个函数每次 qInfo 都会走，QML 的 console.log 也在其中；
//   正则在热路径上没必要。
bool splitModule(const QString& msg, QString* module, QString* body)
{
    int i = 0;
    const int n = msg.size();
    while (i < n && (msg.at(i) == QLatin1Char(' ') || msg.at(i) == QLatin1Char('\t'))) ++i;
    if (i >= n || msg.at(i) != QLatin1Char('[')) return false;
    const int close = msg.indexOf(QLatin1Char(']'), i + 1);
    if (close < 0) return false;
    const int len = close - i - 1;
    if (len <= 0 || len > kModuleMax) return false;

    const QString tag = msg.mid(i + 1, len).trimmed();
    if (tag.isEmpty() || tag.contains(QLatin1Char('\n'))) return false;

    int b = close + 1;
    while (b < n && (msg.at(b) == QLatin1Char(' ') || msg.at(b) == QLatin1Char('\t'))) ++b;

    *module = tag;
    *body   = msg.mid(b);
    return true;
}

// ---------------------------------------------------------------- 文件
// 以下三个函数只允许"文件所有者"调用（install 打开阶段 / 写线程），不得并发。

bool openFileNoLock()
{
    if (g_file.isOpen()) return true;
    if (g_path.isEmpty()) return false;

    QDir().mkpath(g_dir);          // 目录可能第一次启动还不存在
    g_file.setFileName(g_path);
    if (!g_file.open(QIODevice::WriteOnly | QIODevice::Append)) return false;
    g_size = g_file.size();
    return true;
}

void rotateFileNoLock()
{
    if (g_file.isOpen()) g_file.close();
    if (g_path.isEmpty()) return;

    // run.log.5 丢掉，其余依次后移，run.log → run.log.1
    // ★ G-183（2026-12-10，取舍已记录）：这一串 remove+rename 不是原子的 ——
    //   若进程恰好在两次 rename 之间被拔电，run.log.1~.5 的序可能缺一格，
    //   极端情况下正在写的 run.log 已经 rename 走、新文件还没建（日志断一代）。
    //   为什么接受现状不改 copy-truncate：① 窗口只有几毫秒，且只在日志跨 5 MB
    //   那一刻出现（正常一天一次量级）；② copy-truncate 要先复制整文件，滚动期间
    //   多一次 5 MB 读 + 写，在 eMMC 上反而放大写放大；③ 板上是 systemd 服务，
    //   断电重启有 journald 的 stdout 兜底（stderr 全量那条就是它）。
    //   真要根治，走"每次启动新建 run-<时间戳>.log、旧文件只读不滚"的目录方案，
    //   那是格式变更，不在本轮修。
    QFile::remove(g_path + QStringLiteral(".%1").arg(kBackups));
    for (int i = kBackups - 1; i >= 1; --i) {
        const QString from = g_path + QStringLiteral(".%1").arg(i);
        const QString to   = g_path + QStringLiteral(".%1").arg(i + 1);
        QFile::remove(to);         // Windows 上 rename 不覆盖已有文件
        QFile::rename(from, to);
    }
    QFile::rename(g_path, g_path + QStringLiteral(".1"));
    openFileNoLock();
}

// 写一批整行（每行补 '\n'）。返回 false = 永久降级，调用方需在锁内置 g_fileOk=false。
// ★ G-105：批量 ends with 一次 flush —— 不再每条一次 flush。
bool writeBatchNoLock(const QList<QByteArray>& batch)
{
    if (!openFileNoLock()) return false;

    for (const QByteArray& raw : batch) {
        QByteArray b = raw;
        b += '\n';

        if (g_size + b.size() > kMaxBytes) {
            rotateFileNoLock();
            if (!g_file.isOpen()) return false;
        }
        if (g_file.write(b) != b.size()) return false;
        g_size += b.size();
    }
    // 每批落盘一次：现场最常见的操作就是"出事了直接拔电源"，
    // 攒在用户态缓冲里的最后一批往往正是要看的几行；批内（≤200ms）合并已足够。
    // ★ 第二轮审计 K40-③ / R2-A-18 / G-40（2026-12-12）：flush 的返回值必须判。
    //   QFile::flush() 返回 false 表示用户态缓冲没写进内核（ENOSPC / EIO / 只读）。
    //   原来这里直接 `return true`，于是 write() 全部"成功"、flush 失败被吞掉，
    //   界面上照样有日志、盘上却是空的 —— 这正是"日志看着在，取证时拿不到"的那类问题。
    //   现在把 flush 也纳入"永久降级"判据：写线程收到 false 会把 g_fileOk 置 false
    //   并留一条 stderr 警示（与 write 失败同一条路径）。
    if (!g_file.flush()) return false;
    return true;
}

// ---------------------------------------------------------------- 写线程

void writerLoop()
{
    QMutexLocker lk(&g_mtx);
    while (true) {
        if (g_queue.isEmpty()) {
            // 队列已空：先把此前登记的同步 flush 请求结清，再决定退出还是等新行
            if (g_flushReq > g_flushDone) {
                g_flushDone = g_flushReq;
                g_flushedCv.wakeAll();
            }
            if (g_writerStop) break;
            g_cv.wait(&g_mtx, kFlushMs);
            continue;
        }

        QList<QByteArray> batch;
        batch.swap(g_queue);        // 出队后立刻放锁：写盘慢不阻塞任何 qInfo
        const bool usable = g_fileOk;
        lk.unlock();
        const bool ok = usable && writeBatchNoLock(batch);
        lk.relock();

        if (!ok && g_fileOk) {
            g_fileOk = false;
            std::fputs("[logsys] 日志写盘失败，本次运行仅输出到 stderr\n", stderr);
        }
    }
    // ★ 第二轮审计 K40（2026-12-12）：写线程真正退出时置位并唤醒。
    //   shutdown() 的有界等待必须看这个标志 —— 不能看 g_writerRunning
    //   （那个是 shutdown 自己收尾时清的，写线程从不改它，等它必然等到超时）。
    //
    //   ⚠ 这里**绝对不能**再套一个 QMutexLocker(g_mtx)：lk 在本函数作用域内
    //   一直持有 g_mtx（QMutex 默认非递归），再套一层就是自己等自己的自死锁。
    //   本注释写下之前的版本正是这么写的，实测让 smoke 脚本永久挂住
    //   （日志停在"进程结束 rc=0"之后不再返回）—— 教训记在这里。
    g_writerExited = true;         // 已持 lk，直接写
    g_flushedCv.wakeAll();
    // ★ K40-③：退出路径的 flush 失败无法再"降级"（线程马上没了），
    //   但必须留痕 —— 否则现场只看到"最后几行日志没了"却不知是落盘失败。
    if (g_file.isOpen() && !g_file.flush()) {
        std::fputs("[logsys] 退出时 flush 失败，最后一批日志可能未落盘\n", stderr);
        std::fflush(stderr);
    }
}

// ---------------------------------------------------------------- QML 加载期错误
// ★ 2026-12-10：Qt 把"组件不可用 / 类型赋值失败 / 重复属性"只当 qWarning 打进日志，
//   没有任何人会被叫来看 —— 但它们意味着某个页面或组件整体没加载出来
//   （TrendStrip 重复属性那次，局放/弧光/烟感三页趋势卡全是空的）。
//   这里单独计数 + 留样本，启动自检与「运行自检」页把它升格成显式故障。
// ★ 第二轮审计 K40（2026-12-12）：计数从普通 int 改 std::atomic<int>。
//   原来它只在 g_mtx 内读写（handler 侧）；stderr 锁挪走后，计数不再处在那把锁里，
//   而 handler 是可能被多线程同时调用的 —— 必须自己保证原子性。
std::atomic<int> g_qmlErrCountAtomic{0};
QMutex       g_qmlSampleMx;                  // 只保护样本列表（极低频路径）
QStringList  g_qmlErrSample;
std::atomic<bool> g_qmlErrMute{false};

bool isQmlLoadError(QtMsgType type, const QString& msg)
{
    if (g_qmlErrMute.load()) return false;   // 回放样本原文时不再计数（否则自激）
    if (type != QtWarningMsg && type != QtCriticalMsg) return false;
    return msg.contains(QLatin1String(" unavailable"))       // "Type X unavailable"
        || msg.contains(QLatin1String("Unable to assign"))
        || msg.contains(QLatin1String("Duplicate property name"))
        || msg.contains(QLatin1String("is not a type"))
        || msg.contains(QLatin1String("Cannot assign"));
}

// ---------------------------------------------------------------- 处理器

void handler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    QString module, body;
    if (!splitModule(msg, &module, &body)) {
        body = msg;
        module = (ctx.category && *ctx.category && qstrcmp(ctx.category, "default") != 0)
                     ? QString::fromLatin1(ctx.category)
                     : QStringLiteral("app");
    }

    // ★ 2026-12-09 / 审计 G-029：运行期统一脱敏出口 —— 拼完整行之后、写 stderr/文件之前。
    //   放在 handler 而不是各调用点：以后新增任何一行 qInfo/qWarning 打印 URL 都自动打码，
    //   不依赖调用人记得先脱敏（videoview 漏守就是这样发生的）。
    //   只抹 userinfo、保留 scheme+host：日志仍能看出连的是哪台 IPC / 哪个端口。
    const QString line = LogSys::sanitizeUrl(
        QStringLiteral("%1 [%2] [%3] %4")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                 QString::fromLatin1(levelTag(type)),
                 module,
                 body));

    // stderr 全量：本机开发照旧，板上交给 journald
    // ★ G-182（2026-12-10）：这一行原来在 g_mtx 外写 —— fputs + fputc + fflush 是三次
    //   独立调用，多线程下别的线程可以插进中间，stderr 与 run.log 两份日志的行序和
    //   内容就对不上了（现场最怕"两份日志互相打脸"）。放进锁里整行写。
    // ★ 第二轮审计 K40（2026-12-12）：改用**独立的** g_stderrMx，不再用 g_mtx。
    //   G-182 要的是"整行原子"，不是"和写线程共用一把锁"：共用之后，
    //   journald/串口背压 → stderr 写变慢 → 长时间持有 g_mtx → 写线程出不了队
    //   → 所有线程的 qInfo 一起卡死。现在只串行化 stderr 本身。
    //   ⚠ 这里**绝不**再去拿 g_mtx（嵌套就是新的死锁面）。QML 错误计数改用
    //   std::atomic<int>（原来靠 g_mtx 保护，锁挪走后必须自保），
    //   样本列表用独立的 g_qmlSampleMx —— 三把锁各自成块，互不嵌套。
    bool firstQmlErr = false;
    {
        QMutexLocker lk(&g_stderrMx);
        const QByteArray err = line.toLocal8Bit();
        std::fputs(err.constData(), stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
    if (isQmlLoadError(type, msg)) {
        // ★ K40：计数/样本原先在 g_mtx 内维护。移出锁后必须自己保证线程安全 ——
        //   用原子计数 + 只在"首个错误"时取一次样本（样本本身用 mutex 保护，
        //   但只在极少数情况下进入，不会成为热路径）。
        const int n = ++g_qmlErrCountAtomic;
        firstQmlErr = (n == 1);
        if (n <= 8) {
            QMutexLocker slk(&g_qmlSampleMx);
            if (g_qmlErrSample.size() < 8) g_qmlErrSample << body;
        }
    }

    // ★ 2026-12-10：QML 加载期错误即时升格。页面是 Loader 懒加载的，启动后固定时刻去数
    //   会漏（实测同一份错误两次运行分别数到 2 条和 0 条），所以第一次命中就打。
    //   两个约束：① 必须在锁外 —— handler 里再 qCritical 会重入同一把 g_mtx 死锁；
    //   ② 不能带原文 —— 原文已在上面那行 qWarning 里，带上会再被 isQmlLoadError 命中自激。
    if (firstQmlErr) {
        qCritical() << "[启动自检] QML 加载期错误：页面/组件整体没加载出来"
                       "（同类只升格这一次，明细见上方 qWarning 原文）";
    }

    // ★ G-105：只入队，不做任何文件 IO；队列满则丢弃并计数（Fatal 行不受上限约束，
    //   否则崩溃现场那一条可能恰好被丢）。
    const bool fatal = (type == QtFatalMsg);
    {
        QMutexLocker lk(&g_mtx);
        if (g_fileOk && g_writerRunning && (g_verbose || type != QtDebugMsg)) {
            if (g_queue.size() >= kQueueMax && !fatal) {
                ++g_dropped;
            } else {
                const bool wasEmpty = g_queue.isEmpty();
                g_queue.append(line.toUtf8());
                if (wasEmpty) g_cv.wakeOne();
            }
        }
    }

    if (fatal) {
        LogSys::flush();               // Fatal：强制同步落盘后再 abort
        std::abort();                  // 我们接管了处理器，abort 也要自己来
    }
}

// RTSP 地址里可能带账号密码，落盘前打码 —— 日志会被导出给运维/厂家。
// ★ G-029：实现统一到 LogSys::sanitizeUrl（handler 也对整行跑它）；保留本函数只为
//   启动快照的调用点不变。
QString maskSecret(const QString& v)
{
    return LogSys::sanitizeUrl(v);
}

bool probeWritable(const QString& dir, QString* why)
{
    QDir d(dir);
    if (!d.exists() && !QDir().mkpath(dir)) {
        *why = QStringLiteral("目录不存在且无法创建");
        return false;
    }
    QFile f(dir + QStringLiteral("/.rw_probe"));
    if (!f.open(QIODevice::WriteOnly)) {
        *why = QStringLiteral("无法创建文件：%1").arg(f.errorString());
        return false;
    }
    f.write("ok");
    f.close();
    f.remove();
    *why = QStringLiteral("可读写");
    return true;
}

} // namespace

// ★ 2026-12-09 / 审计 G-029：统一脱敏工具。为什么是纯函数（无锁、无静态状态）：
//   全局消息处理器可能被渲染线程 / 网络线程 / 主线程同时调用，脱敏不能成为新的
//   串行点（也不该为每条日志加一把锁）。
QString LogSys::sanitizeUrl(const QString& text)
{
    QString out = text;
    int pos = 0;
    while (true) {
        const int scheme = out.indexOf(QStringLiteral("://"), pos);
        if (scheme < 0) return out;                  // 没有 URL → 原样
        const int at = out.indexOf(QLatin1Char('@'), scheme + 3);
        if (at < 0) return out;                      // 没有 userinfo 分隔 → 原样
        const QString userinfo = out.mid(scheme + 3, at - scheme - 3);
        // 只接受"像 userinfo"的片段：不能含路径/空白/引号 —— 否则那是路径里的 @
        // （如 rtsp://1.2.3.4/a@b 或一句话里的 "x://y z@w"），不能误伤。
        if (userinfo.isEmpty() || userinfo.contains(QLatin1Char('/'))
            || userinfo.contains(QLatin1Char(' ')) || userinfo.contains(QLatin1Char('\\'))
            || userinfo.contains(QLatin1Char('"')) || userinfo.contains(QLatin1Char('\''))
            || userinfo.contains(QLatin1Char('\t')) || userinfo.contains(QLatin1Char('\n'))) {
            pos = scheme + 3;
            continue;
        }
        out.replace(scheme + 3, userinfo.size(), QStringLiteral("***"));
        pos = scheme + 3 + 3;                        // 跳过 "***"（其后紧跟 '@'）
    }
}

int LogSys::qmlLoadErrorCount()
{
    // ★ K40：计数已是原子量，不必再拿 g_mtx（拿了反而可能被 stderr 背压拖住）。
    return g_qmlErrCountAtomic.load();
}

QStringList LogSys::qmlLoadErrorSamples()
{
    QMutexLocker lk(&g_qmlSampleMx);
    return g_qmlErrSample;
}

void LogSys::setQmlErrorMute(bool on)
{
    g_qmlErrMute.store(on);
}

void LogSys::install(const QString& logDir)
{
    static QMutex instMx;
    QMutexLocker lk(&instMx);
    if (g_installed) return;

    const QString dir = logDir.isEmpty()
                            ? QCoreApplication::applicationDirPath() + QStringLiteral("/data/log")
                            : logDir;

    const QString lvl = qEnvironmentVariable("DDCJ_LOG_LEVEL").trimmed().toLower();

    // ★ 2026-12-09 / 审计 G-025：日志双份落盘 → 单份。
    //   systemd 把 stdout/stderr 接进 journald 时会设 JOURNAL_STREAM。此时 stderr 已被
    //   journald 收（有 SystemMaxUse/MaxRetentionSec 封口），程序再写 data/log/run.log
    //   就是双份：写量翻倍 + append 版 run.log 无轮转无上限（7×24 写满 eMMC 会变砖）。
    //   所以 JOURNAL_STREAM 已设 → 不打开本机文件；本机开发（无该变量）保持原行为；
    //   板上要临时拿文件版取证，设 DDCJ_LOG_FILE=1 强制写。
    const bool journalStream = qEnvironmentVariableIsSet("JOURNAL_STREAM");
    const bool forceFile = qEnvironmentVariableIntValue("DDCJ_LOG_FILE") == 1;
    const bool journalOnly = journalStream && !forceFile;

    {
        QMutexLocker flk(&g_mtx);
        g_dir  = dir;
        g_path = g_dir + QStringLiteral("/run.log");
        g_verbose = (lvl == QLatin1String("debug") || lvl == QLatin1String("all"));
        g_journalOnly = journalOnly;
        if (g_journalOnly)
            g_fileOk = false;          // 不打开、不尝试：只走 stderr → journald
        else
            g_fileOk = openFileNoLock();

        // ★ G-105：先在锁内置 running，再启动写线程 —— 二者之间不会有日志丢在队列外。
        g_writerStop = false;
        g_writerRunning = true;
        g_writerExited  = false;      // ★ K40：新一轮 install 重置退出标志
    }
    g_writer = new std::thread(writerLoop);
    // 退出兜底：正常退出走 std::exit → atexit；abort（Fatal）已在处理器里先同步 flush。
    std::atexit([]() { LogSys::shutdown(); });

    qInstallMessageHandler(handler);
    g_installed = true;

    if (journalOnly) {
        qInfo() << "[日志] JOURNAL_STREAM 已设置（journald 接管 stdout/stderr）："
                   "本进程不再重复写" << g_path << "；临时要文件版设 DDCJ_LOG_FILE=1";
    } else if (!g_fileOk) {
        qWarning() << "[日志] 无法写入" << g_path << "→ 本次运行只输出到 stderr（journald）";
    }
}

void LogSys::flush()
{
    QMutexLocker lk(&g_mtx);
    if (!g_writerRunning) {
        // ★ K40-③：无写线程时的直接 flush 也要判返回值并留痕。
        if (g_file.isOpen() && !g_file.flush()) {
            std::fputs("[logsys] flush 失败（无写线程），磁盘日志可能不完整\n", stderr);
            std::fflush(stderr);
        }
        return;
    }
    const qint64 target = ++g_flushReq;
    g_cv.wakeAll();                        // 通知写线程：队列清空后登记 flushDone

    int waited = 0;
    while (g_flushDone < target && waited < kFlushWaitMs) {
        g_flushedCv.wait(&g_mtx, 50);
        waited += 50;
    }
    if (g_flushDone < target) {
        // 写线程异常（如 eMMC 卡死）：提示但不再无限等 —— 退出路径不能被日志拖死。
        std::fputs("[logsys] flush 等待超时，仍有日志未落盘\n", stderr);
        std::fflush(stderr);
    }
}

void LogSys::shutdown()
{
    bool needJoin = false;
    {
        QMutexLocker lk(&g_mtx);
        if (!g_installed) return;
        if (!g_writerRunning) return;

        // ★ G-105：退出前把丢弃计数落一条汇总（先入队，交给写线程写盘）。
        //   ★ K40：stderr 那一份挪到锁外打印 —— 规则是"先放 g_mtx 再拿 g_stderrMx"，
        //   两把锁绝不同时持有，否则就是新的死锁面。
        if (g_dropped > 0) {
            const QByteArray sum =
                QStringLiteral("%1 [WRN] [日志] 本次运行队列积压丢弃 %2 条（上限 %3 条）")
                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
                    .arg(g_dropped)
                    .arg(kQueueMax)
                    .toUtf8();
            g_queue.append(sum);
        }

        g_writerStop = true;
        g_cv.wakeAll();
        needJoin = true;
    }

    // ★ 第二轮审计 K40（2026-12-12）：join 必须有界。
    //   原来 `if (g_writer.joinable()) g_writer.join();` 没有超时 —— 写线程若卡在
    //   慢盘 / journald 背压上，进程只能等 systemd 的 10s StopTimeout 后 SIGKILL，
    //   录像 EOS 收尾（moov）也会被撕掉，比丢最后几行日志代价大得多。
    //   现在最多等 kShutdownJoinMs：等不到就明确放弃（日志是"尽力保全"，
    //   不能反过来拖死关机），并留一条 stderr 警示。
    if (needJoin && g_writer && g_writer->joinable()) {
        // 等 g_writerExited 而不是 g_writerRunning —— 后者写线程从不改动。
        // 预算与步长走 logsys_shutdown.h（纯判据，可单测）。
        bool exited = false;
        {
            QMutexLocker lk(&g_mtx);
            int waited = 0;
            while (logsys_shutdown::shouldKeepWaiting(g_writerExited, waited)) {
                g_flushedCv.wait(&g_mtx, logsys_shutdown::kPollStepMs);
                waited += logsys_shutdown::kPollStepMs;
            }
            exited = g_writerExited;
        }
        if (!logsys_shutdown::mayJoin(exited)) {
            // ★ 审计修复 C9：超时后必须先 detach 并放弃堆上的线程对象 ——
            //   若保留 joinable 的静态 std::thread，进程退出析构时会 std::terminate。
            //   线程与进程同时退出，资源由 OS 回收；对象故意不 delete（指针置空）。
            if (g_writer->joinable()) g_writer->detach();
            g_writer = nullptr;
            QMutexLocker slk(&g_stderrMx);
            std::fputs("[logsys] 写线程未在预算内退出，已 detach 放弃等待（可能丢失最后若干行）\n", stderr);
            std::fflush(stderr);
            return;
        }
        g_writer->join();       // 已确认退出，join 立即返回
        delete g_writer;
        g_writer = nullptr;
    } else if (g_writer && !g_writer->joinable()) {
        delete g_writer;
        g_writer = nullptr;
    }

    // 丢弃计数汇总的 stderr 输出。
    // ★ K40：严格按"先取 g_mtx 拿完数据就放，再单独拿 g_stderrMx 打印"做 ——
    //   两把锁**绝不同时持有**。上一版这里写成在一个块里先 g_mtx 再 g_stderrMx，
    //   注释还写着"避免嵌套"，实际却嵌套了：正是自己立规则自己破的那种死锁隐患。
    //   现在把"取值"和"打印"拆成两个块。
    qint64 droppedForMsg = 0;
    {
        QMutexLocker lk(&g_mtx);
        droppedForMsg = g_dropped;
    }
    if (droppedForMsg > 0) {
        const QByteArray sum =
            QStringLiteral("%1 [WRN] [日志] 本次运行队列积压丢弃 %2 条（上限 %3 条）")
                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
                .arg(droppedForMsg)
                .arg(kQueueMax)
                .toUtf8();
        QMutexLocker slk(&g_stderrMx);
        std::fputs(sum.constData(), stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }

    QMutexLocker lk(&g_mtx);
    g_writerRunning = false;
    // ★ K40-③：收尾 flush 失败必须留痕（同上，退出路径只能告警不能降级）。
    if (g_file.isOpen() && !g_file.flush()) {
        std::fputs("[logsys] 收尾 flush 失败，磁盘日志可能不完整\n", stderr);
        std::fflush(stderr);
    }
}

QString LogSys::currentFile()
{
    QMutexLocker lk(&g_mtx);
    return g_fileOk ? g_path : QString();
}

QString LogSys::currentDir()
{
    QMutexLocker lk(&g_mtx);
    return g_dir;
}

void LogSys::logStartupSnapshot()
{
    const QString appDir = QCoreApplication::applicationDirPath();

    QString logDesc;
    {
        QMutexLocker lk(&g_mtx);
        logDesc = g_fileOk ? g_path
                           : (g_journalOnly ? QStringLiteral("(journald 单份，不重复落盘)")
                                            : QStringLiteral("(不可写，仅 stderr)"));
    }

    // ---- 版本与构建 ----
    qInfo() << "[启动] ================ 新进程 ================";
    qInfo() << "[启动] 程序" << QCoreApplication::applicationName()
            << "版本" << (QCoreApplication::applicationVersion().isEmpty()
                              ? QStringLiteral("(未设置)") : QCoreApplication::applicationVersion())
            << "pid" << QCoreApplication::applicationPid();
    qInfo() << "[启动] 构建 Qt" << QString::fromLatin1(qVersion())
            << "· 编译于" << QStringLiteral(__DATE__ " " __TIME__)
            << "·" << QSysInfo::prettyProductName()
            << QSysInfo::currentCpuArchitecture();
    qInfo() << "[启动] 程序目录" << appDir;
    qInfo() << "[启动] 日志文件" << logDesc;

    // ---- 关键目录可写性 ----
    // 放启动快照里而不是只放自检页：自检页要人点进去才会跑，
    // 而"盘只读"这类问题往往在出事之前几个小时就已经存在了。
    QStringList dirState;
    for (const QString& sub : { QStringLiteral("data/record"), QStringLiteral("data/export"),
                                QStringLiteral("data/audit"),  QStringLiteral("data/log") }) {
        QString why;
        const bool ok = probeWritable(appDir + QLatin1Char('/') + sub, &why);
        dirState << QStringLiteral("%1=%2").arg(sub, ok ? QStringLiteral("ok") : why);
    }
    qInfo() << "[启动] 目录" << dirState.join(QStringLiteral(" · "));

    QStorageInfo si(appDir);
    if (si.isValid()) {
        qInfo() << "[启动] 分区" << si.rootPath()
                << "可用" << (si.bytesAvailable() / 1024 / 1024) << "MB /"
                << (si.bytesTotal() / 1024 / 1024) << "MB";
    }

    // ---- 环境变量（部署期注入点；RTSP 密码打码）----
    const char* keys[] = {
        "DDCJ_MODBUS", "DDCJ_AI_SOURCE", "DDCJ_IPC1_URL", "DDCJ_IPC2_URL",
        "DDCJ_RECORD_URI", "DDCJ_RTU_TRACE", "DDCJ_TXN_LOCK_MS",
        "DDCJ_SHOT_DIR", "DDCJ_MEM_PROBE", "DDCJ_LOG_LEVEL", "DDCJ_UI_ROTATE",
    };
    QStringList envs;
    for (const char* k : keys) {
        const QString name = QString::fromLatin1(k);
        const QString v    = qEnvironmentVariable(k).trimmed();
        envs << QStringLiteral("%1=%2").arg(name, v.isEmpty() ? QStringLiteral("(未设置)")
                                                              : maskSecret(v));
    }
    qInfo() << "[启动] 环境" << envs.join(QStringLiteral(" · "));

}