# DDCJ 柜体监控屏 —— 后端核心模块代码解读

> 本文基于 7 份上传源码整理。经比对，附件实际包含 **5 个独立模块**（其中两组内容完全重复）：

|   |   |   |   |   |
| - | - | - | - | - |

> | 序号 | 模块     | 源文件                 | 重复情况                              |
> | -- | ------ | ------------------- | --------------------------------- |
> | 1  | 统一日志出口 | `logsys.cpp`        | 出现 2 次（`EGGekFYnfy`、`IYXy4RdsmV`） |
> | 2  | 温度历史库  | `history_store.cpp` | 出现 2 次（`yXAdLyljMV`、`kEDruEfuA1`） |
> | 3  | 操作审计   | `auditlog.cpp`      | 单份                                |
> | 4  | 操作轨迹   | `optrace.cpp`       | 单份                                |
> | 5  | 人脸库访问层 | `facestore.cpp`     | 单份                                |
>
> 下文按**文件 → 代码段 → 逐段解读**组织，最后给模块职责矩阵、横向设计模式与风险清单。

---

## 目录

- [0. 全局认识：这套代码在做什么](#toc-1)
- [1. logsys.cpp —— 统一日志出口](#toc-2)
- [2. history_store.cpp —— 温度历史库](#toc-3)
- [3. auditlog.cpp —— 操作审计](#toc-4)
- [4. optrace.cpp —— 操作轨迹](#toc-5)
- [5. facestore.cpp —— 人脸库访问层](#toc-6)
- [6. 模块职责矩阵](#toc-7)
- [7. 横向设计模式（可复用到其他 Qt 项目）](#toc-8)
- [8. 风险清单与改进建议](#toc-9)
- [9. 附录](#toc-10)

---

<a id="toc-1"></a>
## 0. 全局认识：这套代码在做什么

从代码中出现的外部符号可以推断出运行场景：

- `Modbus`（`DDCJ_MODBUS`、`DDCJ_RTU_TRACE`）—— 通过 Modbus RTU 采集柜内温度、状态点；
- `point_table.h` 中的 `kPointTags` 与被聚合的 `point` 1..12 —— 12 路温度测点；
- `DDCJ_IPC1_URL` / `DDCJ_IPC2_URL` / `DDCJ_RECORD_URI` / `data/record` —— 两路摄像头视频与本地录像；
- `eMMC`、`journald`、`掉电`、`U 盘拷贝` —— 部署在嵌入式板卡（ARM + eMMC）上的现场设备；
- `QML`、`console.log`、`uiExportDir()` —— 前端是 Qt Quick/QML 触摸屏；
- `人脸`、`认证方式`、`操作人`、`审计`、`语音指令` —— 带权限的现场操作终端。

**一句话定位**：这是一个「工业柜体环境监控终端」的 Qt 后端，核心诉求不是功能多，而是**在无人值守、随时断电、eMMC 容量有限、运维只会用 Excel 和 U 盘**的条件下，把「数据不丢、记录可追、日志可查、故障可复现」四件事做扎实。

模块可以分成两层：

```
┌──────────────────────────────────────────────────────────┐
│  业务层（AppCore / QML，本次未提供）                       │
│  Modbus 采集 · 视频 · 语音 · 权限 · 曲线 · 导出           │
└───────────────┬──────────────────────────┬───────────────┘
                │                          │
   ┌────────────▼────────────┐  ┌──────────▼───────────────┐
   │ 可观测性基础设施          │  │ 持久化层                  │
   │ · LogSys    统一日志出口  │  │ · HistoryStore 温度历史   │
   │ · OpTrace   操作轨迹      │  │ · AuditLog     操作审计   │
   │ · AuditLog  审计（同属）  │  │ · FaceStore    人脸库     │
   └──────────────────────────┘  └──────────────────────────┘
                │                          │
        ┌───────▼──────────────────────────▼───────┐
        │  SQLite（每库一个文件、一个命名连接）      │
        │  run.log ×6 滚动                          │
        └──────────────────────────────────────────┘
```

三个通道的分工非常清楚，这是本套代码最值得学习的地方：

| 通道               | 回答什么问题           | 载体                     | 生命周期          |
| ---------------- | ---------------- | ---------------------- | ------------- |
| **LogSys**       | 「程序当时在干什么、为什么崩」  | `data/log/run.log` ×6  | 2 天左右，滚动覆盖    |
| **OpTrace**      | 「这一次操作卡在哪一步」     | 内存 50 条 + run.log      | 即时，8 秒空闲收尾    |
| **AuditLog**     | 「谁在什么时候改了什么，成没成」 | `data/audit/audit.db`  | 730 天 / 体积上限  |
| **HistoryStore** | 「这个柜子昨天温度多少」     | `data/ddcj_history.db` | 分级 2 天 ~ 60 月 |

---

<a id="toc-2"></a>
## 1. logsys.cpp —— 统一日志出口

### 1.1 设计目标（文件头注释已写明）

```
文件      <程序目录>/data/log/run.log，滚动保留 run.log + run.log.1~5
单文件    2 MB
级别      debug 默认不落盘，DDCJ_LOG_LEVEL=debug 时全量
stderr    永远全量 —— 本机调试看得见，板上由 journald 收
失败降级：一旦建不了文件或写失败，永久只走 stderr，并只提示一次
```

最关键的一句是最后一句：**「不能因为日志写不进去就影响主功能」**。这决定了整个文件的骨架——所有写盘动作都带 `g_fileOk` 闸门，一旦置 false 就再不做任何重试。

### 1.2 段一：常量与全局状态

```cpp
constexpr qint64 kMaxBytes  = 2 * 1024 * 1024;   // 单文件 2 MB
constexpr int    kBackups   = 5;                 // 连当前文件共 6 个
constexpr int    kModuleMax = 20;                // 模块标签最长 20 字
QMutex  g_mtx;  QFile g_file;  QString g_dir, g_path;
qint64  g_size = 0;
bool    g_fileOk = true;   // 写盘可用；失败一次就永久降级
bool    g_installed = false;
bool    g_verbose = false; // debug 也落盘
```

**逻辑分析**

- 用匿名命名空间的**自由函数 + 全局变量**，而不是成员函数。原因：`qInstallMessageHandler` 的回调是 C 函数指针，拿不到 `this`。用全局状态是最省事的做法。
- `g_mtx` 是文件级锁，保护 `g_file` / `g_size`。Qt 的 message handler 可能被任意线程调用（例如 Modbus 线程、视频线程都 `qInfo`），所以必须锁。
- 6 个文件 × 2 MB = 12 MB 上限。这是一个**刻意压低的预算**：eMMC 只有几 GB，日志是"消耗品"，不能让它吃掉业务空间。
- `g_fileOk` 的语义是"**永久降级开关**"：只在 `openLocked` 失败和 `write` 失败两处置 false，没有任何地方重新置 true。宁可丢日志，不能在只读盘上来回重试把主线程拖慢。

### 1.3 段二：级别映射

```cpp
const char* levelTag(QtMsgType t) { DBG / INF / WRN / ERR / FTL ... }
```

固定 3 字符宽度。好处是**日志文本可以按列对齐、可以用 `grep "^.*\[WRN\]"` 精确筛级别**，也方便后续做日志解析脚本。用 `const char*` 而不是 `QString`，避免热路径上构造临时对象。

### 1.4 段三：`splitModule` —— 手写解析而非正则

```cpp
bool splitModule(const QString& msg, QString* module, QString* body)
{
    // 跳过前导空白 → 必须是 '[' → 找到 ']' → 长度 1..20 → 取 tag
    // tag 不能为空、不能含 '\n'
    // body = ']' 之后的第一个非空白字符起到结尾
}
```

**为什么手写**

注释写得很清楚：这个函数**每次 `qInfo` 都会走**，QML 的 `console.log` 也在这条路径上。正则在热路径上开销大且需要构造 `QRegularExpression`。

**逐行逻辑**

|   |   |   |
| - | - | - |

1. `while (i < n && (msg.at(i)==' '||'\t')) ++i;` —— 跳过前导空格。
2. `if (i>=n || msg.at(i)!='[') return false;` —— 不是 `[` 开头，**返回 false 交由调用方走 category 兜底**，而不是报错。这是一个「约定优于强制」的设计：写 `[温度] xxx` 就自动得到模块标签，写普通句子也照样能记日志。
3. `const int close = msg.indexOf(']', i+1); if (close < 0) return false;` —— 找不到闭合括号，当普通正文。  
   |  |  |  |  
   | --- | --- | --- |
4. `len <= 0 || len > kModuleMax` —— **超长标签拒收**。防止有人在正文开头写一个带方括号的长句子（比如 `[这是一个很长很长很长很长很长很长的说明]`）被误判成模块名。
5. `tag.contains('\n')` —— 防止多行消息把首行的 `[...]` 当成模块名，污染所有后续行。
6. `*body = msg.mid(b)` —— 去掉标签后重新取正文起点。

**这个设计带来的收益**：所有模块只要遵守 `qInfo() << "[温度] xxx"` 的书写约定，日志就自动带上模块维度，`grep "[Modbus]"` 就能捞出该模块全部日志。**零成本的结构化**。

**代价**：模块名靠开发者自觉，没有强制注册表，可能出现 `[温度]` 与 `[温度采集]` 两种写法并存。

### 1.5 段四：文件三件套 `openLocked` / `rotateLocked` / `writeLineLocked`

```cpp
bool openLocked() {
    if (g_file.isOpen()) return true;
    if (g_path.isEmpty()) return false;
    QDir().mkpath(g_dir);                       // 首次启动目录可能不存在
    g_file.setFileName(g_path);
    if (!g_file.open(WriteOnly | Append)) { g_fileOk = false; return false; }
    g_size = g_file.size();                     // 从已有文件续上大小
    return true;
}
```

**要点**：`g_size = g_file.size()`。Append 模式下必须**从真实文件大小起步**，否则滚动阈值算错——重启后可能很久才触发旋转，导致单文件远超 2 MB。

```cpp
void rotateLocked() {
    if (g_file.isOpen()) g_file.close();
    QFile::remove(g_path + ".5");               // 最老的直接丢
    for (int i = kBackups-1; i >= 1; --i) {      // 4→5, 3→4, 2→3, 1→2
        QFile::remove(to);                       // ★ Windows 上 rename 不覆盖
        QFile::rename(from, to);
    }
    QFile::rename(g_path, g_path + ".1");        // 当前 → .1
    openLocked();
}
```

**这是标准的"移位式"滚动**（不用时间戳命名，避免文件无限增长）。两个细节值得注意：

- **倒序遍历** `i = 4 → 1`：如果正序（1→2, 2→3…），会把刚移过去的 `.2` 又覆盖掉。这是滚动删除的经典顺序陷阱。
- `QFile::remove(to)` 在 rename 前显式删除：POSIX 的 `rename` 是原子覆盖，Windows 的 `MoveFile` 遇到已存在目标会失败。**跨平台代码必须补这一句**，否则在 Windows 上开发调试时旋转会静默失败（`QFile::rename` 返回值也没检查，失败就丢数据了——见风险清单）。

```cpp
void writeLineLocked(const QString& line) {
    if (!g_fileOk || !openLocked()) return;
    QByteArray b = line.toUtf8();  b += '\n';
    if (g_size + b.size() > kMaxBytes) { rotateLocked(); if (!g_file.isOpen()) return; }
    if (g_file.write(b) != b.size()) {
        g_fileOk = false;                        // 一次失败，永久降级
        std::fputs("[logsys] 日志写盘失败...\n", stderr);
        return;
    }
    g_size += b.size();  g_file.flush();         // ★ 每条都 flush
}
```

**为什么每条都 flush**：注释给出了理由——现场最常见的操作是"出事了直接拔电源"，攒在用户态缓冲的最后几行往往正是要看的几行。`QFile::flush()` 把数据交给 OS，配合断电场景是必要的。代价是每条一次 `write` 系统调用，日志量大时有 I/O 压力（这是**可靠性优先于吞吐**的典型取舍，本项目日志量小，划算）。

用 `line.toUtf8()` 而非 `toLocal8Bit()`：文件统一 UTF-8，避免跨机器/跨语言环境乱码。stderr 那边反而用 `toLocal8Bit()`，因为终端编码跟随系统。

### 1.6 段五：`handler` —— 消息处理器主体

```cpp
void handler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    QString module, body;
    if (!splitModule(msg, &module, &body)) {
        body = msg;
        module = (ctx.category && *ctx.category && qstrcmp(ctx.category,"default") != 0)
                     ? QString::fromLatin1(ctx.category) : "app";
    }
    const QString line = "%1 [%2] [%3] %4"
        .arg(时间 yyyy-MM-dd HH:mm:ss.zzz, levelTag, module, body);

    fputs(stderr);                                 // ① 全量到 stderr
    const bool toFile = g_fileOk && (g_verbose || type != QtDebugMsg);   // ② 落盘过滤
    if (toFile) { QMutexLocker lk(&g_mtx); writeLineLocked(line); }
    if (type == QtFatalMsg) { flush; std::abort(); }  // ③ 自己处理 abort
}
```

三处逻辑要点：

1. **模块名的三级兜底**：`[tag]` → `QLoggingCategory` 的 category → `"app"`。这样无论调用方怎么写，日志里永远有一个 `[模块]` 字段，格式统一。
2. **过滤只作用于文件，不作用于 stderr**。`type != QtDebugMsg` 把 debug 挡在文件外，因为 QML 的 `console.log` 会以 `QtDebugMsg` 涌入，把真实故障记录冲掉；但 stderr 依然保留，方便开发机上直接看。`DDCJ_LOG_LEVEL=debug` 时 `g_verbose=true`，文件也全量。
3. **`QtFatalMsg` 必须自己 `abort()`**。一旦接管了 handler，Qt 默认的 abort 行为就没了；不补这一句，`qFatal` 会变成"打印完继续跑"，栈已经坏了还在跑，比直接崩更难查。

一个细节：`QMutexLocker` 只围住 `writeLineLocked`，不含 `fputs`。因为 stderr 自带 `FILE*` 锁且写 stderr 不涉及共享状态，缩短临界区可减少业务线程在日志上的等待。

### 1.7 段六：`maskSecret` 与 `probeWritable`

```cpp
QString maskSecret(const QString& v) {
    const int scheme = v.indexOf("://");
    if (scheme < 0) return v;
    const int at = v.indexOf('@', scheme + 3);
    if (at < 0) return v;
    return v.left(scheme + 3) + "***@" + v.mid(at + 1);
}
```

把 `rtsp://admin:123456@192.168.1.64/...` 变成 `rtsp://***@192.168.1.64/...`。

**为什么必须有**：日志会被导出给运维、甚至发给设备厂家排障。RTSP 地址里带着摄像头账号密码，一旦外发就是安全事故。这是一个**成本极低、收益极高**的防线——注意它只打码 `user:pass@` 这一段，保留协议和 host，不影响排障（运维仍能看到是哪个摄像头）。

局限：只处理 `xxx://` 形式。如果密码出现在别的位置（如 `--password=xxx` 形式的环境变量），不会被覆盖。

```cpp
bool probeWritable(const QString& dir, QString* why) {
    QDir d(dir);
    if (!d.exists() && !QDir().mkpath(dir)) { *why="目录不存在且无法创建"; return false; }
    QFile f(dir + "/.rw_probe");
    if (!f.open(WriteOnly)) { *why="无法创建文件：..."; return false; }
    f.write("ok"); f.close(); f.remove();
    *why = "可读写"; return true;
}
```

**真写一个探针文件再删掉**，而不是只看 `QFileInfo::isWritable()`。原因：`isWritable()` 只查权限位，**查不出"磁盘满"和"eMMC 写坏进入只读模式"**&#x8FD9;两种现场最常见的故障。只有真写一次才知道。

### 1.8 段七：`install` —— 单例安装

```cpp
void LogSys::install(const QString& logDir) {
    static QMutex instMx;
    QMutexLocker lk(&instMx);
    if (g_installed) return;                        // 幂等
    g_dir  = logDir.isEmpty() ? appDir + "/data/log" : logDir;
    g_path = g_dir + "/run.log";
    const QString lvl = qEnvironmentVariable("DDCJ_LOG_LEVEL").trimmed().toLower();
    g_verbose = (lvl == "debug" || lvl == "all");
    { QMutexLocker flk(&g_mtx); openLocked(); }
    qInstallMessageHandler(handler);
    g_installed = true;
    if (!g_fileOk) qWarning() << "[日志] 无法写入 ... 本次运行只输出到 stderr";
}
```

- `static QMutex` 只保护"安装"这个一次性动作，与 `g_mtx`（保护写）职责分离，避免装日志时和业务线程抢同一把锁。
- **顺序很重要**：先 `openLocked` 再 `qInstallMessageHandler`。如果反过来，`openLocked` 内部产生的告警会走还装着默认 handler 的分支，落不到文件里。
- 幂等：重复调用直接返回，防止二次 `install` 导致 handler 链断掉（Qt 只保留最后一个 handler，重复装会把前面装的那个"顶掉"且不可恢复）。

### 1.9 段八：`logStartupSnapshot` —— 启动快照

这是本文件里**信息价值最高**的一段。它把"出事之后才想起来要问的全部信息"在**启动那一刻**一次性写进日志。

| 区块        | 内容                                                       | 排障价值                     |
| --------- | -------------------------------------------------------- | ------------------------ |
| 进程标识      | 应用名、版本、pid                                               | 区分是哪次运行、有没有崩溃重启          |
| 构建信息      | Qt 版本、`__DATE__ __TIME__`、OS 名、CPU 架构                    | **快速判断现场跑的到底是不是刚发的那版固件** |
| 路径        | 程序目录、日志文件                                                | 确认装在哪、日志到底在哪             |
| **目录可写性** | `data/record`、`data/export`、`data/audit`、`data/log` 逐个探针 | 见下方注释                    |
| 分区容量      | 根路径、可用 MB / 总 MB                                         | eMMC 是否快满                |
| 环境变量      | 10 个 `DDCJ_*`（值经 `maskSecret` 打码）                        | 部署注入点是否生效                |


注释里那句判断非常到位：

> 放启动快照里而不是只放自检页：自检页要人点进去才会跑，而"盘只读"这类问题往往在出事之前几个小时就已经存在了。

也就是说，**可观测性不能依赖"有人去看"**。把关键前置条件在启动时主动记录，故障回放时才有"案发前状态"。

环境变量清单也等于一份**部署接口文档**：

```
DDCJ_MODBUS       Modbus 连接参数
DDCJ_AI_SOURCE    AI 推理数据源（mock / real）
DDCJ_IPC1/2_URL   两路摄像头 RTSP
DDCJ_RECORD_URI   录像输出
DDCJ_RTU_TRACE    RTU 报文追踪开关
DDCJ_TXN_LOCK_MS  事务锁超时
DDCJ_SHOT_DIR     抓拍目录
DDCJ_MEM_PROBE    内存探测
DDCJ_LOG_LEVEL    日志级别
```

---

<a id="toc-3"></a>
## 2. history_store.cpp —— 温度历史库

### 2.1 模块职责

板子的点表（`point_table.h`）里**没有历史寄存器**，所以柜子过去的温度曲线只能屏侧自建。做法是典型的**时序数据降采样金字塔**：

```
1 s 采样 ──→ raw(ts, point, temp)        保留 2 天
   ↓ 每分钟首秒触发聚合
          ──→ minute(m, point, max/min/avg/n)   保留 90 天
   ↓ 跨日触发
          ──→ day(d, point, max/min/avg/n)      保留 400 天
   ↓ 跨月触发
          ──→ month(mo, point, max/min/avg/n)   保留 60 月
```

读取策略：**优先读高粒度表，读不到就往细粒度表回退**（`daily()` 在 `day` 为空时从 `minute` 现算）。这是"新设备还没有历史"时的体验兜底。

### 2.2 段一：`open` + DDL

```cpp
p = path.isEmpty() ? QStandardPaths::writableLocation(AppLocalDataLocation) + "/ddcj_history.db" : path;
QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "ddcj_hist");
db.setDatabaseName(p);
if (!db.open()) { qWarning() << "[历史库] 打开失败:" << ...; return false; }
```

四张表：

| 表        | 主键                  | 字段                                     | 说明                      |
| -------- | ------------------- | -------------------------------------- | ----------------------- |
| `raw`    | 无主键，`idx_raw_ts` 索引 | `ts INTEGER, point INTEGER, temp REAL` | 2 天原始秒级数据；不设主键为了写入最快    |
| `minute` | `(m, point)`        | `tmax/tmin/tavg/n`                     | `m` = 分钟序号（epoch/60）    |
| `day`    | `(d, point)`        | 同上                                     | `d` = `'yyyy-MM-dd'` 文本 |
| `month`  | `(mo, point)`       | 同上                                     | `mo` = `'yyyy-MM'` 文本   |

设计要点：

- **`raw` 故意不建主键**。1 秒 × 12 点 = 每天 104 万行，加主键（或唯一索引）会让插入多一次 B 树维护，收益是"去重"——但秒级采样天然不重复，所以不划算。只建 `ts` 索引供聚合扫描。
- **高粒度表用复合主键 + `INSERT OR REPLACE`**：聚合是**幂等重算**，同一 (分钟, 点) 重复聚合直接覆盖，不会产生脏行。这比"先 DELETE 再 INSERT"简单且安全。
- **`day/month` 用文本主键而不是整数**。文本看似浪费，但换来两个好处：① `LIKE '2026-11%'` 可以按前缀扫一个月；② 人工 `sqlite3` 进库查看时肉眼可读。

### 2.3 段二：`fresh` 判定与 Mock 种子

```cpp
bool fresh = true;
for (const char* s : ddl) if (!q.exec(s)) qWarning() << ...;
q.exec("SELECT COUNT(*) FROM day");
if (q.next()) fresh = (q.value(0).toLongLong() == 0);
```

用 `day` 表是否为空来判断"是不是全新库"，而不是判断文件是否存在。原因：文件可能存在但还没产生任何有效数据（比如上次启动失败）。用业务表判空更准确。

**Mock 种子段的注释是本项目最有价值的一段工程思考**：

```cpp
// ★ 2026-10-28：原来无条件灌。真机接上后新库照样长出 30 天曲线，
//   运维打开"温度历史"会以为柜子真有这些记录 —— 和"录像已存 eMMC"
//   是同一类谎。现在由 AppCore 按数据源决定（见 setSeedDemo）。
```

这是一&#x4E2A;**"演示数据污染生产事实"**&#x7684;经典问题。演示数据在 Mock 模式下是功能，在真机模式下就是**造假**——它会让人相信一台从未运行过的设备已经稳定运行了 30 天。同类问题还有"录像已存 eMMC"：界面显示已存储，实际根本没写盘。

修正方式：`fresh && m_seedDemo` 双条件，由上层调用 `setSeedDemo()` 依据数据源（`DDCJ_AI_SOURCE` / `DDCJ_MODBUS` 是否 mock）决定。**关键原则：模拟数据必须与真实数据在可观测面上有明确边界，且由数据源决定而不是由"库是不是空的"决定。**

种子数据的生成：

```cpp
for (int d = 30; d >= 1; --d) {                        // 30 天
  for (int pt = 1; pt <= 12; ++pt) {                   // 12 个点
    base = 38.0 + pt*0.7 + ((d*7 + pt*3) % 9) * 0.6;
    tmax=base+4.5, tmin=base-3.0, tavg=base+0.4, n=1440;
  }
}
```

`((d*7 + pt*3) % 9)` 是一个**确定性伪随机**：同一个 d、pt 永远算出同一个偏移，曲线看起来有起伏但不随机跳变。用取模而不调 `qrand()`，是为了保证每次灌种子结果一致（便于截图、比对）。

### 2.4 段三：`sample` —— 采样与聚合时序（本文件的核心）

```cpp
void HistoryStore::sample(int pointId, double temp) {
    if (!m_ready) return;
    const qint64 ts = QDateTime::currentSecsSinceEpoch();
    m_buf.append(Sample{ts, pointId, temp});
    ++m_pending;

    const qint64 curMin = ts / 60;
    if (curMin != m_lastMinute) {
        flushPending();                 // ① 先落盘
        rollupMinute();                 // ② 再聚合
        m_lastMinute = curMin;
        // ③ 跨日/跨月：聚合函数带日期/月参数并返回成功状态；失败记入重试集
        if (day != m_lastDay) {
            if (!m_lastDay.isEmpty() && !rollupDay(m_lastDay)) m_retryDays.insert(m_lastDay);
            m_lastDay = day;
            if (!m_lastMonth.isEmpty() && !rollupMonth(m_lastMonth)) m_retryMonths.insert(m_lastMonth);
            m_lastMonth = day.left(7);
        }
        // ④ 每分钟边界重试之前失败的日/月聚合
        if (!m_retryDays.isEmpty() || !m_retryMonths.isEmpty()) retryFailedAggregates();
    }
    // ★ 过期清理不依赖整点采样：首轮或距上次清理满 1 小时即清理
    if (m_lastPruneSec == 0 || ts - m_lastPruneSec >= 3600) { prune(); m_lastPruneSec = ts; }
    if (m_buf.size() >= 4096) flushPending();   // 防御：不无限占内存
}
```

**这个函数把"时间推进"和"聚合触发"绑在一起**，是本设计最巧妙也最需要小心的地方。

**① 为什么必须先 `flushPending` 再 `rollupMinute`**

注释点明：`rollupMinute` 是从 `raw` 表里 `SELECT ... WHERE ts>=m*60 AND ts<(m+1)*60` 聚合的。如果缓冲区里那一分钟的数据还没落盘，聚合就**查不到数据**，这一分钟会永远空着。所以顺序是硬约束：**先持久化，后聚合**。

**② 为什么用"分钟变化"而不是定时器**

没有 QTimer，全部靠数据驱动。好处：

- 不依赖事件循环是否在跑（后台线程/阻塞操作期间定时器会漂移）；
- 采样本身就是时间信号，天然同步；
- 空载时不产生任何空闲唤醒（省电，对电池/低功耗场景重要）。

坏处也很明显——见 §7 风险清单 R1：**如果整整几分钟没有任何采样，`curMin != m_lastMinute` 只触发一次，只会补聚合"上一分钟"，中间跳过的分钟永远不补**。

**③ 跨日/跨月的 `if (!m_lastDay.isEmpty())` 保护**

首次运行时 `m_lastDay` 已被 `open()` 填成当天，所以这个判空主要防"对象未 open 就被 sample"的异常路径，避免拿空字符串去 `QDate::fromString()` 得到无效日期后做无意义聚合。

**④ 过期清理与跨日补算**

- `prune()` 按距上次清理满 1 小时触发（首轮立即执行），不再依赖"整点后恰好有采样"；整点没采样时也会按时间间隔清理。
- 日/月聚合 `rollupDay(day)` / `rollupMonth(mo)` 参数化并返回是否落库成功；跨日/跨月失败记入重试集，下一分钟边界重试。`open()` 末尾调用 `catchUpAggregates()`：对照 minute 表保留窗口内已有数据但 day/month 缺行的日期/月份逐项幂等补算（`INSERT OR REPLACE`），失败入重试集 —— 断电跨天/跨月不再永久缺天。

**⑤ 4096 条防线**

异常情况下（比如上层高频灌数据）缓冲不会无限增长。按 12 点 × 1 s 算，4096 条约等于 3.4 分钟的采样量——正常路径永远到不了，纯粹是防御。

### 2.5 段四：`flushPending` —— 批量事务写

```cpp
if (m_buf.isEmpty()) return;
QSqlDatabase db = QSqlDatabase::database("ddcj_hist");
if (!db.isOpen()) { m_buf.clear(); return; }        // 库已关：丢弃，不刷屏
const bool useTx = db.transaction();
QSqlQuery q(db); q.prepare("INSERT INTO raw(ts,point,temp) VALUES(?,?,?)");
bool ok = true;
for (const Sample& s : m_buf) {
    q.bindValue(0, qlonglong(s.ts));
    q.bindValue(1, s.point);
    q.bindValue(2, s.temp);
    if (!q.exec()) { ok = false; break; }
}
if (useTx) { ok ? db.commit() : db.rollback(); }
if (!ok) qWarning() << "...本批 N 条已丢弃";
m_buf.clear();
```

**这是全文件性能优化的核心**。注释原话：

> 一个事务 = 一次 fsync（原来是每条一次）。

SQLite 默认每条 `INSERT` 自动提交就是一次 `fsync`。12 点 × 1 s = 每秒 12 次 fsync，在 eMMC 上会严重拖慢且加速磨损。改成"一分钟一批 + 一个事务"，fsync 从 720 次/分降到 1 次/分。

**`bindValue(位置)` 而不是 `addBindValue`** 的理由，注释也写了：

> 复用同一条 prepared 语句时，位置绑定最不容易写错（addBindValue 依赖内部计数在 exec 后的行为）。

`addBindValue` 是追加到内部列表，`exec()` 之后内部计数是否重置、Qt 各版本行为并不统一，容易踩"第二批数据绑到了错误位置"的坑。显式 `bindValue(0/1/2)` 是幂等的、安全复用的写法。**这是复用 prepared 语句时的标准做法**。

失败处理是"**整批丢弃**"而不是逐条跳过：`ok=false` 就 `rollback` + `break`。理由是分批语义——既然这一批中有一条写不进去（多半是库/盘层面出问题），后面的也大概率失败，重试反而放大问题。日志里明确报出"本批 N 条已丢弃"，把损失量化出来，不装作成功。

### 2.6 段五~七：三级 rollup

```cpp
void rollupMinute() {
  SELECT point, MAX(temp), MIN(temp), AVG(temp), COUNT(*) FROM raw
    WHERE ts>=m_lastMinute*60 AND ts<(m_lastMinute+1)*60 GROUP BY point
  → INSERT OR REPLACE INTO minute(m,point,tmax,tmin,tavg,n)
}
```

`[m*60, (m+1)*60)` 左闭右开，保证相邻分钟不重叠、不遗漏。`INSERT OR REPLACE` 靠复合主键 `(m,point)` 保证幂等。

```cpp
bool rollupDay(const QString& day) {
  QDate d = QDate::fromString(day, "yyyy-MM-dd"); if (!d.isValid()) return false;
  const qint64 t0 = QDateTime(d, QTime(0,0)).toSecsSinceEpoch();
  const qint64 t1 = t0 + 86400;
  SELECT point, MAX(tmax), MIN(tmin), AVG(tavg), SUM(n) FROM minute
    WHERE m>=t0/60 AND m<t1/60 GROUP BY point
  → 事务内 INSERT OR REPLACE INTO day(d,point,tmax,tmin,tavg,n)；任一条失败回滚并返回 false
}
```

- `MAX(tmax)` / `MIN(tmin)`：**日极值取自各分钟的极值再取极值**，数学上等价于全天极值，正确。
- `AVG(tavg)`：**对各分钟的均值再取平均**，这是**简单平均而非按样本数加权**。每分钟 `n` 都是 1440 时两者相同；但若某分钟只有少量样本（例如开机第一分钟、或采集中断），简单平均会让"样本少的分钟"权重偏高。严格做法是 `SUM(tavg*n)/SUM(n)`。
- `SUM(n)`：累计样本数，字段保真。
- 用 `QDateTime(d, QTime(0,0))` 而不是字符串拼接：**显式走本地时区**，与 `sample()` 里 `fromSecsSinceEpoch(...).date()` 的口径一致。

```cpp
bool rollupMonth(const QString& mo) {
  SELECT point, MAX(tmax), MIN(tmin), AVG(tavg), SUM(n) FROM day
    WHERE d LIKE ? GROUP BY point     // 参数 = mo + "%"
  → 事务内 INSERT OR REPLACE INTO month(mo,point,...)；失败回滚返回 false
}
```

`LIKE 'yyyy-MM%'` 前缀匹配。这里文本主键的好处体现出来：不需要把月份反算成时间戳区间。同样存在 `AVG(tavg)` 未加权的问题（各天的 `n` 差异更大）。

### 2.7 段八：`prune` —— 分级保留

```cpp
DELETE FROM raw    WHERE ts < now - 2*86400           // 2 天
DELETE FROM minute WHERE m  < now/60 - 90*1440        // 90 天
DELETE FROM day    WHERE d  < today-400               // 400 天
DELETE FROM month  WHERE mo < today-60月              // 60 月
```

保留期是**按"精度越高、保留越短"设计的金字塔**，容量估算：

| 表      | 行数（12 点）                 | 单行    | 合计       |
| ------ | ------------------------ | ----- | -------- |
| raw    | 2 天 × 86400 × 12 ≈ 207 万 | ~24 B | ~50 MB   |
| minute | 90 × 1440 × 12 ≈ 155 万   | ~30 B | ~46 MB   |
| day    | 400 × 12 = 4 800         | ~40 B | ~0.2 MB  |
| month  | 60 × 12 = 720            | ~40 B | ~0.03 MB |

即长期占用约 100 MB 量级。对 eMMC 是可接受的——但注意 `raw` 是最大头，如果内存/磁盘紧张，把 `raw` 保留期压到 1 天能立刻省一半。

四个 `DELETE` 都是**直接执行、不 VACUUM**。这里与 `AuditLog` 的处理不同是有道理的：历史库是**持续写入**的库，删掉的空间会被后续 `INSERT` 自动复用（SQLite 的空闲页链表），文件大小会稳定在峰值附近而不会无限增长。而审计库是**低频写**，删完不 VACUUM 就会长期占着不放（详见 §3.9）。

### 2.8 段九：`daily` / `monthly` 读取与兜底

```cpp
QVariantList HistoryStore::daily(int pointId, int days) {
    // ① 先查 day 表（按 label 插入合并结果）
    SELECT d,tmax,tmin,tavg FROM day WHERE point=? ORDER BY d DESC LIMIT ?
    // ② 无论 day 表是否非空，缺失日期从 minute 现场按天聚合补齐（day 已有该 label 时以 day 为准）
    SELECT strftime('%Y-%m-%d', m*60,'unixepoch','localtime'),
           MAX(tmax), MIN(tmin), AVG(tavg) FROM minute
      WHERE point=? GROUP BY 1 ORDER BY 1 DESC LIMIT ?
    // ③ 合并后按 label 升序输出、只保留最近 days 个桶并缓存到下一分钟 rollup
}
```

- 原来只有 day 表**整表为空**才兜底；断电跨天后 day 有旧行但缺新日期时，当天会一直不显示。现在改为按 `label` 合并：day 已有日期优先，缺失日期由 minute 补齐；`monthly` 同构（month 表 + minute 兜底）。

三个设计点：

1. **`ORDER BY d DESC LIMIT n` + `prepend`**：SQL 侧取"最近 n 天"，但用 `prepend` 把结果反成**时间升序**。这样 QML 图表拿到的是从左到右时间递增的数组，不用在 UI 层再 reverse。比 `ORDER BY ASC LIMIT n` 再在内存里取尾部要正确——后者在数据超过 n 天时会拿到**最老的 n 天**。
2. **`label = d.mid(5)`**：`2026-11-17` → `11-17`，X 轴标签只留月日，缩短显示宽度。
3. **兜底查询用 `strftime(..., 'localtime')`**：`minute.m` 是 UTC epoch 分钟数，转成日期必须带 `'localtime'`，否则在 UTC+8 时区下"凌晨 0~8 点的数据"会被算到前一天。这是时序库最典型的时区坑，这里处理对了。

`monthly` 完全同构：`mo.mid(2)` → `26-11`，兜底用 `strftime('%Y-%m', ...)`。

### 2.9 段十：`exportCsv`

```cpp
const QString dir = uiExportDir();                    // 统一导出目录
const QString fn  = "温度历史_%1_近%2天_%3.csv"
                      .arg(kPointTags[pointId-1]).arg(days).arg(yyyymmdd_hhmmss);
QTextStream ts(&f);
ts.setCodec("UTF-8");
ts.setGenerateByteOrderMark(true);                    // ② 带 BOM
ts << QStringLiteral("日期,最高(℃),最低(℃),平均(℃)\n"); // ③ QStringLiteral
```

注释写明了三件缺一不可的事，值得原样记住：

> ① 显式 UTF-8；② 带 BOM，否则 Excel 按 GBK 猜、中文全乱；③ 表头必须 `QStringLiteral` —— 写成 `ts << "日期,..."` 会被当 Latin-1 二次编码，变成 `æ¥æ` 这种乱码。

第 ③ 点的原理：`QTextStream::operator<<(const char*)` 走的是"字节按 Latin-1 解码成 QString"的重载。源文件是 UTF-8，所以 `"日期"` 的 UTF-8 字节（`E6 97 A5`）被当成三个 Latin-1 字符 `æ` `—` `¥`，再按 UTF-8 编码输出 → 乱码。用 `QStringLiteral` 走 `const QString&` 重载，编译期就已是正确的 UTF-16。

**而数据行没问题**，因为数据来自 `QString`（`m["label"].toString()`）。

返回值是**完整路径**而不是文件名，注释解释了原因：上层要拿它写进文件列表、再拷到 U 盘。返回 `QString()`（空）表示失败，上层据此提示。

**落盘纪律（现行）**：写完检查 `ts.status() == QTextStream::Ok`、`f.flush()` 并 `fsync`（Windows `_commit`）；任何一步失败删除半成品并返回空，不再忽略关闭错误。

---

<a id="toc-4"></a>
## 3. auditlog.cpp —— 操作审计

### 3.1 模块职责

记录"**谁、在什么时间、通过什么认证、对什么、做了什么、结果如何**"。这是现场设备追责链条的最后一环，也是本套代码里工程密度最高的模块。

### 3.2 段一：`csvEsc` 与 `kbText`

```cpp
static QString csvEsc(const QString& s) {
    if (!s.contains(',') && !s.contains('"') && !s.contains('\n') && !s.contains('\r'))
        return s;                                     // 快路径：无需转义
    QString t = s; t.replace("\"", "\"\"");
    return "\"" + t + "\"";
}
```


标准的 RFC 4180 转义：**含特殊字符才加引号，内部引号翻倍**。先做"是否含特殊字符"的判断是快路径优化——绝大多数字段（时间、类别、结果）都不含特殊字符，直接返回原件。

没有转义的情况会怎样：`target` 或 `reason` 里只要有一个逗号（例如现场填的备注"东侧柜,2号位"），整行列错位，Excel 里这张表就废了。这类问题在"运维只靠 Excel 看表"的项目里是致命的。

```cpp
static QString kbText(qint64 bytes);   // 前向声明，定义在下方
```

前向声明的原因：`enforceSizeCap` 和 `maintain` 都要用 `kbText`，而它定义在文件末尾。这是 C++ 里处理"函数定义顺序"的常规做法。

### 3.3 段二：析构与命名连接

```cpp
static const char* kConn = "ddcj_audit";

AuditLog::~AuditLog() {
    if (QSqlDatabase::contains(kConn)) {
        {
            QSqlDatabase d = QSqlDatabase::database(kConn, false);
            if (d.isOpen()) d.close();
        }                                    // ← 内层作用域，让 d 先析构
        QSqlDatabase::removeDatabase(kConn);
    }
}
```

**内层花括号是这个析构函数的关键**。Qt 文档明确警告：如果还有 `QSqlDatabase` 副本活着就 `removeDatabase()`，会打印 `connection 'xxx' is still in use, all queries will cease to work`。

所以必须：① 先 `close()`；② 让副本 `d` 出作用域析构；③ 再 `removeDatabase()`。写成：

```cpp
QSqlDatabase d = ...; d.close(); QSqlDatabase::removeDatabase(kConn);   // ✗ 会警告
```

就会踩坑。这段代码写对了，是**教科书式的正确释放顺序**。

`kConn` 用 `static const char*` 而不是 `#define` 或裸字符串：符号化，避免多处硬编码字符串拼错（`"ddcj_audit"` vs `"ddcj-audit"` 这种错很难查）。

### 3.4 段三：`resultKey` / `resultText` —— 六态模型

```cpp
enum Result { Ok, Ack, NoChange, Fail, Reject, Blocked };

resultKey:  ok      ack      nochange  fail     reject   blocked
resultText: 已生效  已下发   未生效    未送达   被拒写   已拦截
```

**这是全项目最有价值的设计之一**：它把"下发一个命令"的结果拆成了 6 种，而不是简单的成功/失败。

| 状态         | 中文  | 语义                  | 现场含义         |
| ---------- | --- | ------------------- | ------------ |
| `Ok`       | 已生效 | 指令执行且**回读确认**       | 真正成功         |
| `Ack`      | 已下发 | 从站应答了，但**未回读**      | 大概率成功，但不确定   |
| `NoChange` | 未生效 | 下发成功、回读值**没变**      | "看起来成功其实没成功" |
| `Fail`     | 未送达 | 通信失败/超时             | 链路问题         |
| `Reject`   | 被拒写 | 从站返回异常码/写保护         | 对方拒绝         |
| `Blocked`  | 已拦截 | **本地权限/互锁阻止**，根本没发出 | 策略拦截         |

为什么必须区分 `Ack` 和 `Ok`：Modbus 写寄存器的"成功"只意味着**帧被应答**，不代表寄存器真的变成了那个值。只有回读比对才能确认。把两者混成一个"成功"，就等于允许界面撒谎——这与 §2.3 讨论的"演示数据造假"是同一类价值观问题。

为什么必须区分 `NoChange` 和 `Ok`：这是**最难发现的失败**。写下去、无报错、但值没动（比如从站把该寄存器设为只读、或写入被内部逻辑覆盖）。如果记成 `Ok`，运维会一直以为设置生效了。

为什么需要 `Blocked`：本地权限系统（人脸认证、操作人）拦下的操作**根本没到 Modbus 层**。它必须单独记录，否则审计里会出现"有记录但设备没反应"的不可解释现象；同时它也是"有人尝试了越权操作"的证据。

`resultText` 单独做一层映射（key ↔ 中文），是为了**存储与展示分离**：库里存英文 key（稳定、可查询、不随语言变），导出的 CSV 里转中文（给人看）。这个分离很重要——如果把中文直接写库，将来改文案就是数据迁移。

```cpp
return QStringLiteral("ack");   // switch 之后的兜底
```

枚举没命中任何分支时返回 `ack`（最保守的"已下发"），而不是 `fail` 或空串。**审计字段永远不能为空**——空值在 SQL 里无法区分"未知"和"没记录"。返回"已下发"是既不夸大也不否定的中立表述。

### 3.5 段四：`open` —— PRAGMA 选择是核心

```cpp
p = path.isEmpty() ? applicationDirPath() + "/data/audit/audit.db" : path;
QDir().mkpath(QFileInfo(p).absolutePath());
m_path = p;
if (QSqlDatabase::contains(kConn)) QSqlDatabase::removeDatabase(kConn);   // ★ 先清理
QSqlDatabase d = QSqlDatabase::addDatabase("QSQLITE", kConn);
d.setDatabaseName(p);
if (!d.open()) { m_err = ...; return false; }

QSqlQuery q(d);
q.exec("PRAGMA journal_mode=DELETE");
q.exec("PRAGMA synchronous=FULL");
```

**`contains` 先 `remove` 这一步，是 `HistoryStore` 没做而 `AuditLog` 做了的差异**——审计库要考虑"重开/换路径"，历史库没有。这体现了"每个模块按自己的生命周期需求做"的思路。

**PRAGMA 选择（注释写得很明白）**：

> 掉电安全优先于写入速度：审计是低频写（一天几十条），FULL 的开销无所谓。DELETE 模式比 WAL 保守——WAL 在掉电后需要 -wal 文件才能恢复，现场断电更怕这个。

|                  | `journal_mode` | `synchronous` | 掉电后果                           |
| ---------------- | -------------- | ------------- | ------------------------------ |
| **AuditLog（本处）** | `DELETE`（回滚日志） | `FULL`        | 崩溃时靠 `-journal` 回滚，恢复逻辑最简单     |
| **FaceStore**    | `WAL`          | 默认（`NORMAL`）  | 读多写少，性能优先；掉电需要 `-wal` 才能恢复最后几笔 |
| **HistoryStore** | 默认（`DELETE`）   | 默认            | 历史数据丢几条可接受                     |

**关键判断**：审计记录是"证据"，**丢一条的代价 > 慢一点**，所以选 `DELETE + FULL`；而且审计一天只有几十条，`FULL` 的 fsync 开销完全可忽略。人脸库是"静态配置"（偶尔录入、频繁比对读取），所以选 `WAL` 让读不阻塞写。历史库是"高频时序数据"，性能优先。

**这就是"同一技术选在不同业务语义下应该有不同参数"的示范**。三个 SQLite 库用了三种不同的持久化策略，不是随手抄的。

DDL：

```sql
CREATE TABLE op_log(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  epoch INTEGER NOT NULL,      -- 秒级时间戳，用于范围查询/清理
  ts TEXT NOT NULL,            -- 'yyyy-MM-dd HH:mm:ss'，用于展示
  category TEXT NOT NULL, action TEXT NOT NULL,
  target TEXT, val TEXT, result TEXT NOT NULL, reason TEXT,
  auth TEXT, user TEXT, src TEXT);
CREATE INDEX idx_op_epoch ON op_log(epoch);
CREATE INDEX idx_op_cat  ON op_log(category, epoch);
```

**双时间字段（`epoch` + `ts`）的设计**：

- `epoch` 整数用于**比较**（`DELETE WHERE epoch < ?`）、排序、建索引，比字符串比较快且不受格式影响；
- `ts` 文本用于**展示和导出**，直接给 EXCEL 和人看。

如果只存 `ts` 文本：SQLite 的时间比较靠字符串字典序，`'yyyy-MM-dd HH:mm:ss'` 格式下字典序 = 时间序，勉强可用，但一旦格式不统一（有人写成 `2026/11/17`）就全乱。如果只存 `epoch`：每次展示都要格式化，导出 CSV 还得转换。**双字段是空间换确定性的划算买卖**（多 19 字节/条）。

索引设计 `idx_op_cat(category, epoch)`：复合索引，**前缀 `category` 用于按类别筛选，后缀 `epoch` 用于该类内按时间排序/范围**，正好匹配"按类别查某个时间段"这个典型查询。

`id` 用 `AUTOINCREMENT`（而不是裸 `INTEGER PRIMARY KEY`）：保证 id **单调递增且不复用**。这对 §3.9 的"按 id 升序删最老的"至关重要——如果 id 会复用（SQLite 在未设 AUTOINCREMENT 时，删掉最后一行后新插入可能复用其 id），"按 id 删最老"就不再等于"按时间删最老"。

### 3.6 段五：`tryRecoverCorrupt` + 递归重开

```cpp
QSqlQuery chk(d);
if (!chk.exec("SELECT COUNT(*) FROM op_log")) {
    // 表建不出来 = 文件损坏（断电写坏是现场真实场景），改名留证后重建
    m_err = chk.lastError().text();
    d.close();
    QSqlDatabase::removeDatabase(kConn);
    tryRecoverCorrupt(p);
    return open(p);                     // 递归重试
}

void tryRecoverCorrupt(const QString& path) {
    const QString bak = path + ".corrupt_" + yyyyMMdd_HHmmss;
    if (QFile::exists(path) && QFile::rename(path, bak)) qWarning() << "已改名留证";
    else qWarning() << "改名失败（可能无权）";
}
```

**"改名留证"而不是"直接删除"** —— 这是取证思维。损坏的审计库本身可能还包含可抢救的记录（用 `sqlite3 .recover` 或直接扫页），删掉就永远没了。加时间戳后缀也保证了多次损坏不会互相覆盖。

**递归 `return open(p)`** 是"先恢复再重开"的写法。但这里有一个**真实风险**（见 R3）：如果 `rename` 失败（例如只读盘、或文件被其他进程占用），`open(p)` 会再次打开同一个损坏文件 → 再次失败 → 再 `tryRecoverCorrupt` → 再递归。**在只读盘上这会变成无限递归直到栈溢出**。修复方式很简单：`tryRecoverCorrupt` 返回 bool，失败则直接 `return false` 并置 `m_ready=false`。

### 3.7 段六：`write`

```cpp
void AuditLog::write(const Rec& r) {
    if (!m_ready) return;                   // ★ 审计失败绝不影响主流程
    // ★ 审计修复 B7：带原始时间戳入待补写队列，再尝试落库
    m_pendingWrites.append(PendingWrite{r, now.toSecsSinceEpoch(), tsText});
    flushPendingWrites();                   // 失败则 1 s 后重试，不丢行
}
```

四个要点：

1. **`if (!m_ready) return;` 在最前面**，且注释强调"审计失败绝不影响主流程"。审计是**旁路**：写不进去要告警，但绝不能抛异常、不能阻塞、不能让一次"设置温度阈值"的操作因为审计库坏了而失败。这是可用性优先的正确取舍。
2. **`epoch` 与 `ts` 取自同一个 `now`**：保证两个字段描述的是同一时刻。如果分别调 `currentSecsSinceEpoch()` 和 `currentDateTime()`，跨秒边界时会出现 `epoch=...59` 但 `ts=...:00` 的不一致，对账时很麻烦；队列补写时保留原始 `epoch/ts`，不按补写时刻改写。
3. **长锁不丢行**：主连接 `busy_timeout=15000`，`write()` 统一先入队；`flushPendingWrites()` 逐条 INSERT，遇锁（如长导出共享锁、大库 `VACUUM`）或写失败即保留剩余队列并安排 1 s 重试，成功后按原时间落库并 `emit appended()`。运行期降级仍会提示，但记录不丢；后台清理/导出/维护结束都会立即补写。
4. **`emit appended()`** 在写入成功后发信号：QML 的"操作记录"页可以据此增量刷新，不必轮询。

### 3.8 段七：`count` / `recent` / `query`

```cpp
QVariantList AuditLog::query(fromIso, toIso, category) const {
    QString from = fromIso.trimmed(), to = toIso.trimmed();
    if (from.length() == 10) from += " 00:00:00";        // 'yyyy-MM-dd' 自动补时刻
    if (to.length()   == 10) to   += " 23:59:59";        // ★ 含当天全部
    QString sql = "... WHERE 1=1";
    if (!from.isEmpty()) sql += " AND ts >= ?";
    if (!to.isEmpty())   sql += " AND ts <= ?";
    if (!category.isEmpty()) sql += " AND category = ?";
    sql += " ORDER BY id DESC";
}
```

**动态拼 SQL 但只拼结构、值全部走绑定**。这是安全的写法（无注入），同时也是**构造可选条件的标准手法**：`WHERE 1=1` 作为锚点，后续每个条件无条件地 `+= " AND ..."`，不用处理"第一个条件不加 AND"的分支。

**日期自动补时刻**这个细节很关键：QML 的日期选择器通常只给 `yyyy-MM-dd`。如果用户选"11 月 17 日"，`ts <= '2026-11-17'` 会**漏掉当天所有记录**（因为字符串比较下 `'2026-11-17 08:00:00' > '2026-11-17'`）。补成 `23:59:59` 才能包含当天。这类"结束日期不含当天"的 bug 在日志查询里极其常见。

`ORDER BY id DESC`（而不是 `ts DESC`）：id 是自增的，天然等于时间倒序，且**同秒内多条记录的顺序也是确定的**（`ts` 相同则排序不稳定）。

### 3.9 段八：`exportCsvEx` —— 撞名、BOM、表头

```cpp
QString AuditLog::exportCsv(from, to) { return exportCsvEx(from, to, nullptr); }  // QML 用这条

QString AuditLog::exportCsvEx(from, to, int* outCount) {
    if (outCount) *outCount = 0;
    if (!m_ready) return QString();
    const QVariantList rows = query(from, to);
    if (rows.isEmpty()) return QString();                    // 无数据：返回空
    const QString dir = QFileInfo(m_path).absolutePath() + "/export";
    QDir().mkpath(dir);
    const QString stem = dir + "/操作记录_" + yyyyMMdd_HHmmss;

    QString fn = stem + ".csv";                               // ★ 撞名处理
    for (int i = 2; QFile::exists(fn); ++i) fn = stem + QString("_%1.csv").arg(i);
    ...
}
```

**撞名处理是本段最精妙的地方**，注释写明了后果：

> 同一秒内点两次"导出"会撞名，早先是直接覆盖 —— 运维拿到的可能是上一次那份，而界面上还显示"已导出 N 条"，属于最难发现的一类错。

这是"**界面显示成功，但交付物是旧的**"这一类 bug 的典型。加 `_2/_3` 后缀是零成本的修复。注意 `stem` 只到秒，所以循环很快收敛（最多几次 `exists` 检查）。

**`exportCsv` 与 `exportCsvEx` 的拆分**：QML 侧只关心"导出了哪个文件"，不需要条数，所以 `exportCsv` 传 `nullptr`。这是"**同一个实现、两种接口宽度**"的重载手法，避免为了多返回一个数字就破坏 QML 调用签名。

写出部分：

```cpp
ts.setCodec("UTF-8");
ts.setGenerateByteOrderMark(true);        // BOM：Excel 靠它认出 UTF-8
ts << QStringLiteral("序号,时间,类别,操作,目标,值,结果,原因,认证方式,操作人,来源\n");
for (...) {
    ts << ++n << ',' << csvEsc(time) << ',' << csvEsc(category) << ...
       << csvEsc(resultText(static_cast<Result>(...字符串→枚举...))) << ...
}
```

**结果字段的双向映射**：库里存 `ok`/`ack`/...，导出时先按字符串反查成枚举，再经 `resultText` 变成中文。这里用了嵌套三元表达式转枚举：

```cpp
m["result"].toString() == "ok" ? Ok :
... == "ack" ? Ack : ... : Blocked
```

**兜底落到 `Blocked`**（三元链最后一个 else）。这与 `resultKey` 的兜底（`ack`）不一致——严格说这里"未知值 → 已拦截"会让脏数据看起来像被安全策略拦下，语义偏了。更稳妥是单独处理未知值（例如输出原始字符串或 `未知`）。这是 R5。

全字段 `csvEsc`：与 `HistoryStore::exportCsv` 不同，这里对**每个字段**都做了转义。历史库的温度 CSV 没有转义，如果 `kPointTags` 里有含逗号的点名就会列错位（R4）。

最后：

```cpp
// 现行：写到 fn + ".tmp"，检查流状态/flush/fsync 成功后 rename 到 fn；
// 中断或失败删除 .tmp，不残留半成品 CSV
ts.flush();
if (ts.status() != QTextStream::Ok || !f.flush() || fsync(fd) != 0) { remove(tmp); return QString(); }
f.close();
if (!QFile::rename(tmp, fn)) { remove(tmp); return QString(); }
if (outCount) *outCount = n;
```

先 `flush` 再 `close`：`QTextStream` 有自己的内部缓冲，`close()` 前必须 `flush`，否则最后一段数据可能丢。现行还检查 `flush/fsync` 并原子重命名；导出按钮由 `AppCore::auditExportAsync()`（`Q_INVOKABLE`）在后台线程触发，完成后回主线程登记台账（文件管理扫描递归包含 `audit/export/`）。

### 3.10 段九：`purgeAll` / `purgeOlderThan`

```cpp
int AuditLog::purgeAll() {
    int before = count();
    DELETE FROM op_log;                      // 全删
    VACUUM;                                  // ★ 必须压实
    qInfo() << "手动清空" << before << "条，库压回" << bytesUncached() << "B";
    return before;
}

int AuditLog::purgeOlderThan(int days) {
    if (!m_ready || days <= 0) return 0;
    const qint64 cutoff = now.addDays(-days).toSecsSinceEpoch();
    DELETE FROM op_log WHERE epoch < ?;
    const int n = q.numRowsAffected();
}
```

`purgeAll` 里 VACUUM 的理由，注释说得非常到位：

> `DELETE` 模式删行不缩文件（`page_count` 不变），要压回最小必须 `VACUUM`。不压的话界面会显示"0 条但占 20 KB"，运维以为没清干净。

这是一个具体的 UX 问题：**界面上的"占用大小"如果和"记录条数"脱钩，用户就会怀疑系统坏了**。20 KB 是空 SQLite 库的固定开销（表结构页 + 索引根页），VACUUM 后能回到这个最小值。


`purgeOlderThan` 用 `epoch < cutoff`：走整数索引，比 `ts` 字符串比较快，且不受格式影响。`numRowsAffected()` 返回实际删除数，用于上层提示"清理了 N 条"。

### 3.11 段十：`bytesUncached` —— 用 page_count 而非文件大小

```cpp
qint64 AuditLog::bytesUncached() const {
    if (!m_ready) return QFileInfo(m_path).size();       // 未打开：退回文件大小
    qint64 pages = 0, psz = 0;
    if (q.exec("PRAGMA page_count") && q.next()) pages = q.value(0).toLongLong();
    if (q.exec("PRAGMA page_size")  && q.next()) psz   = q.value(0).toLongLong();
    if (pages > 0 && psz > 0) return pages * psz;
    return QFileInfo(m_path).size();
}
```

**为什么用 `page_count × page_size` 而不是 `QFileInfo::size()`**

- 名字里的 `Uncached` 是提示：不要缓存这个值，必须现查。
- SQLite 的空闲页统计、以及某些平台上的文件预分配（如 `mmap` 或 `fallocate`），会让文件大小 ≠ 实际已用页数。
- 更重要的是 §3.12 的循环逻辑：`enforceSizeCap` 需要**删除后立刻拿到真实的库大小**。如果读 `QFileInfo`，可能有文件系统缓存/延迟，读数不准。

`PRAGMA page_size` 通常是 4096，`page_count` 是实际分配的页数。两者相乘就是"库真正占用的空间"，是 SQLite 层的权威数字。

未打开时退回文件大小，理由写得很清楚：**打开失败也要能在界面上看到"它有多大"**——一个 200 MB 的损坏库，用户需要知道它占地方，好决定要不要删。

### 3.12 段十一：`enforceSizeCap` —— 体积闸与"VACUUM 陷阱"

```cpp
int AuditLog::enforceSizeCap(qint64 maxBytes) {
    if (!m_ready || maxBytes <= 0) return 0;
    int total = 0;
    for (int round = 0; round < 4; ++round) {
        const qint64 cur = bytesUncached();
        if (cur <= maxBytes) break;
        const int rows = count();
        if (rows <= 0) break;
        const double avg = double(cur) / double(rows);
        const qint64 excess = cur - maxBytes;
        int n = int(double(excess) / (avg > 1.0 ? avg : 139.0)) + 10;
        if (n >= rows) n = rows - 1;              // ★ 至少留一条
        if (n <= 0) break;
        const int got = execDelete(
            "DELETE FROM op_log WHERE id IN (SELECT id FROM op_log ORDER BY id ASC LIMIT ?)", n);
        if (got <= 0) break;
        total += got;
        vacuum();                                 // ★ 不压实就量不出真实大小
    }
    ...
}
```

**为什么"不能只按时间"保留**（注释里的实测数据非常有说服力）：

> 实测单行 139 B（含两个索引）。730 天 × 50 条/天 = 4.8 MB，没问题；  
> 但语音指令密集、或哪天出 bug 慢速循环下发（防连点只挡在途，挡住不每秒一次），  
> 730 天 × 10 万条/天 就是 10 GB —— eMMC 填满，屏直接起不来。没人会盯着这个。

这就&#x662F;**"时间维度做保留策略会失效"**&#x7684;经典论证：时间保留假设"写入速率有界"，但实际速率会被 bug、被异常输入放大几个数量级。所以必须加**第二道闸：体积上限**。

**"VACUUM 陷阱"是全文件最精彩的分析**：

> `DELETE` 模式下 `DELETE FROM` 只把页标成"空闲"，`page_count` 不变，所以"删一批 → 量文件 → 还超就再删"这种写法，文件永远不缩，循环会一路删到空表。正确做法：按实测均值算出"要删多少行"，删完 VACUUM 才量得准，最多 4 轮收敛。

拆开看：

1. **朴素写法为什么错**：`while (size > max) { delete_oldest(1000); }` —— 因为 `page_count` 在 DELETE 后不变，`bytesUncached()` 返回的数字不变，循环条件永远成立 → **一直删到空表**，然后 `size` 才降下来。灾难性后果：把全部审计记录删光。
2. **正确的写法**：先用 `avg = cur / rows` 算出单行实际占用，再 `n = excess / avg + 10` **一次算出要删多少行**，删完 `VACUUM` 让 `page_count` 真正缩小，然后再量。
3. **`+10`** 是经验冗余：平均值和实际分布有偏差（最新记录可能更长），多加一点让一轮就够，避免反复 VACUUM。
4. **`avg > 1.0 ? avg : 139.0`**：`avg` 计算出错（`rows` 为 0 已提前 break，但理论上有极小值）时退回实测均值 139 B。**用实测常量而不是拍脑袋的 512 B**，这体现了"注释里的数据来自真实测量"。
5. **`if (n >= rows) n = rows - 1`** 加注释"永远至少留一条（最新的）—— 体积闸的作用是控制占用，不是抹掉证据"。**这是设计立场**：体积闸是资源保护，不是"清空"手段。哪怕上限设得比单条记录还小，也要保留最新一条，让人能看到"最后发生了什么"。
6. **最多 4 轮**：防止"平均值估算不准"导致死循环。每轮必 VACUUM，VACUUM 在大库上很慢，4 轮是性能上限。
7. `ORDER BY id ASC LIMIT ?` + `id IN (...)`：**按 id 升序删最老的**。注释解释"不依赖 epoch 索引扫描"——用 `id` 自增顺序删，SQLite 只需顺序扫主键，比 `ORDER BY epoch` 走二级索引再回表要快。

`execDelete` 单独抽出来，只做"prepare + bind + exec + 返回影响行数"，职责单一。

### 3.13 段十二：`vacuum` / `maintain` —— 15% 阈值

```cpp
bool AuditLog::vacuum() {
    VACUUM;
}
```

独立函数（而不是内联）的原因是 `purgeAll`、`enforceSizeCap`、`maintain` 三处都要用。

```cpp
int AuditLog::maintain(int days, qint64 maxBytes) {
    const int before = count();
    const qint64 bytesBefore = bytesUncached();
    int removed = purgeOlderThan(days);
    removed += enforceSizeCap(maxBytes);
    if (before > 0 && removed * 100 >= before * 15) {      // ★ 删除 ≥15% 才压实
        if (vacuum()) qInfo() << "已 VACUUM: ... -> ...";
    }
    if (removed > 0) qInfo() << "保留策略执行完毕：删 N 条，剩 M 条 / 大小（上限 ...）";
    return removed;
}
```

**"删除 ≥ 15% 才 VACUUM"是一个性能与体积的折中**：

- VACUUM 的代价是**全库重写**（临时文件 + 全量拷贝），大库上可能几秒到几十秒，期间锁库。
- 每天例行 `maintain` 只删几条过期记录时（占比可能 0.1%），做 VACUUM 是纯浪费，且会磨损 eMMC。
- 但删得多时（例如把保留期从 730 天改成 90 天，一次删 88%），不 VACUUM 文件就永远停在历史峰值——注释原话"运维看到'没记录却占 200 MB'会以为坏了"。

**`removed * 100 >= before * 15` 用乘法而不是除法**：避免整数除法 `removed / before` 恒为 0（除非 removed == before）。这是整数运算比较比例的标准技巧。注意这里有个边界：`before == 0` 时该条件短路为 false（`removed*100 >= 0` 其实是 true，但 `before > 0` 前置条件挡住了）。

`maintain` 是**保留策略的统一入口**，把两道闸串起来：先按时间删（`purgeOlderThan`），再按体积删（`enforceSizeCap`），最后按需压实。**顺序有意义**：先删时间上该删的，再考虑体积——如果时间闸已经删够，体积闸就不必动。反过来先删体积可能会把"仍在保留期内但比较老"的记录提前删掉。`maintainAsync` 的后台线程结束后会回到主线程调用 `invalidateStats()` 并 `flushPendingWrites()`，统计卡片下一次读取立即拿到清理后的条数与占用。

### 3.14 段十三：`stats`

```cpp
QVariantMap AuditLog::stats() const {
    m["ready"] = m_ready;  m["path"] = m_path;
    m["rows"] = count();   m["bytes"] = bytesUncached();
    m["days"] = kRetentionDays;  m["maxMB"] = kMaxBytes / 1024.0 / 1024.0;
    if (m_ready) SELECT MIN(ts), MAX(ts) FROM op_log → m["oldest"], m["newest"];
}
```

面向 QML 的"审计状态卡片"：就绪状态、路径、条数、占用、保留天数、上限、最老/最新记录时间。**`maxMB` 用 MB 单位返回**（而不是字节），直接对应界面显示需求。`MIN(ts)`/`MAX(ts)` 全表扫（无索引走 `epoch` 会更快，但 `ts` 上没索引——这是一个可优化点，见 R6）。

---

<a id="toc-5"></a>
## 4. optrace.cpp —— 操作轨迹

### 4.1 模块职责：与审计互补

审计回答"**做了什么、结果是什么**"（面向追责，持久化）；轨迹回答"**这一次操作卡在哪一步**"（面向排障，瞬时）。

注释开头的定位非常清楚：

> 内存里只留最近 `kKeep` 条已收尾轨迹（够"刚才那次操作"用），完整历史靠 `run.log` 的顺序 —— 轨迹的每一段都实时写了日志，所以即使进程重启，也能从 `run.log` 里按轨迹号把过程拼回来。

**这是"内存存摘要 + 日志存全量"的双写策略**：内存只有 50 条（省 RAM），但每一段都同步落到 `run.log`，所以重启后仍可从日志重建全过程。轨迹号是关联键。

### 4.2 段一：常量与结构

```cpp
constexpr int    kKeep   = 50;      // 内存保留条数
constexpr qint64 kIdleMs = 8000;    // 8 s 空闲算本次操作结束

struct Stage { qint64 atMs; QString phase, detail; bool ok = true; };
struct Trace { QString id, action, auth; qint64 startMs, lastMs;
               bool bad = false, open = true; QString summary;
               QVector<Stage> stages; };

QMutex g_mx;  bool g_open = false;  Trace g_cur;
QVector<Trace> g_done;  int g_seq = 0;
```

**`kIdleMs = 8000` 的依据**（注释）：

> 空闲多久算这次操作结束（回读超时 3.5 s，留足余量）

这是**从实际业务超时反推常量**，而不是拍一个整数。Modbus 回读超时 3.5 s，所以"8 s 内没有任何新阶段"就一定是这次操作结束了（不可能还在等回读）。留 2 倍余量是防御性的。

`g_cur` 是**当前正在进行的轨迹**（单条），`g_done` 是**已收尾的环形数组**。这个"1 + N"结构很贴合业务：现场设备的操作是串行的（一个人在屏上点），不需要支持并发多轨迹。

`Trace::bad` 与 `Trace::open` 分离：`bad` 是"过程中出现过失败阶段"的累积标记，`open` 是"是否仍在进行"。一个操作可能"有失败阶段但已经收尾"。两个维度不能合并。

### 4.3 段二：`openLocked` —— 轨迹号生成

```cpp
void openLocked(const QString& action) {
    if (++g_seq > 999999) g_seq = 1;
    g_cur = Trace();
    g_cur.id = "OP-%1-%2"
        .arg(QDateTime::currentDateTime().toString("MMdd-HHmmss"))
        .arg(g_seq % 100, 2, 10, QChar('0'));
    g_cur.action = action;
    g_cur.startMs = g_cur.lastMs = currentMSecsSinceEpoch();
    g_cur.open = true;  g_open = true;
}
```

轨迹号格式：`OP-1117-143022-07`

| 段             | 含义     | 作用                          |
| ------------- | ------ | --------------------------- |
| `OP`          | 前缀     | 便于 `grep "OP-"` 在日志里捞出所有轨迹行 |
| `1117-143022` | 月日-时分秒 | **人眼可读**，运维看一眼就知道是什么时候      |
| `07`          | 序号后两位  | 同一秒内多笔操作的区分                 |

`g_seq % 100` 只取后两位：意味着同一秒内最多区分 100 笔，超过就循环。这是一个**刻意的取舍**——同一秒内超过 100 次操作在现场不可能发生（人手点屏幕），而固定 2 位让编号长度可预测、日志列对齐。

`g_seq > 999999 → 1` 回绕：防止 int 溢出。同时**也是审计里说的"重启后序号归 1"**——严格的唯一性靠"月日时分秒 + 序号"，重启后如果恰好同一秒再次开始，确实会撞号。实际概率极低（重启要几十秒）。这是 R7。

`g_cur = Trace()` 用**赋值默认构造对象**来重置，而不是逐个字段清零。这样将来给 `Trace` 加字段时，重置逻辑自动覆盖，不会漏。这是"防御未来改动"的写法。

### 4.4 段三：`closeLocked` —— 汇总行

```cpp
QString closeLocked(const QString& summary, bool ok) {
    if (!g_open) return QString();
    if (!ok) g_cur.bad = true;
    g_cur.summary = summary;
    g_cur.open = false;
    const qint64 end = g_cur.lastMs > 0 ? g_cur.lastMs : currentMSecsSinceEpoch();
    QString line = "%1 %2 · %3 · %4 ms · %5 段"
        .arg(id, action, bad ? "失败" : "完成", end - startMs, stages.size());
    if (!summary.isEmpty()) line += " · " + summary;
    g_done.prepend(g_cur);                          // ★ 头插
    while (g_done.size() > kKeep) g_done.removeLast();  // ★ 尾删
    g_open = false;  g_cur = Trace();
    return line;
}
```

- **`prepend` + `removeLast`** 实现环形队列：最新的在 `index 0`，最老的被丢弃。这样 `recent(n)` 直接从头取 n 条，不用排序。用 `QVector` 做头插是 O(n) 拷贝，但 n ≤ 50 且只在每次操作收尾时发生一次，代价可忽略。
- `end = lastMs > 0 ? lastMs : now()`：`lastMs` 是"最后一个阶段的时刻"。若一条轨迹没有任何阶段（`begin` 后直接 `end`），`lastMs` 仍在 `openLocked` 里被设为 `startMs`，所以一般不会是 0。这里兜底到 `now()` 是防脏数据。
- **返回汇总行给调用方在锁外 `qInfo`**，注释明说"避免持锁做 IO"。这是**锁粒度纪律**：临界区内只做内存操作，任何 IO（包括日志）都放到锁外。这个细节体现出作者对锁的理解。

### 4.5 段四：`begin` —— 打断旧轨

```cpp
QString OpTrace::begin(const QString& action, const QString& auth) {
    QString closed, id;
    {
        QMutexLocker lk(&g_mx);
        if (g_open) closed = closeLocked("被新操作打断", true);   // ★ 收尾旧轨
        openLocked(action);
        g_cur.auth = auth;
        id = g_cur.id;
    }                                    // ← 锁在这里释放
    if (!closed.isEmpty()) qInfo().noquote() << "[轨迹]" << closed;
    qInfo().noquote() << "[轨迹]" << id << "开始 · ...";
    return id;
}
```

**"被新操作打断"的处理**是本段的关键设计。如果上一个操作还在进行，用户又点了新的，旧轨迹不能悬空（否则 `g_open` 状态错乱），必须**先收尾再开新的**，并在日志里明确标注"被新操作打断"——这是重要的现场信息：说明有人在前一个操作没完成时就插了新操作，往往是"以为没反应又点了一遍"的典型现象。

收尾时传 `ok=true`（不算失败），因为"被打断"不是执行失败，只是被抢占。

**锁的外层花括号**让 `closed`/`id` 在锁内取好、在锁外打印。这是干净的模式：**锁内取数据，锁外做副作用**。

`qInfo().noquote()`：`noquote()` 关掉 QString 自带引号。如果不用，日志会变成 `"[轨迹]" "OP-1117-143022-07 开始"` 这种带引号的难看格式。

### 4.6 段五：`stage` —— 隐式轨迹

```cpp
void OpTrace::stage(const QString& phase, const QString& detail, bool ok) {
    {
        QMutexLocker lk(&g_mx);
        if (!g_open) openLocked(phase);        // ★ 隐式开启
        Stage s{now, phase, detail, ok};
        if (!ok) g_cur.bad = true;
        g_cur.lastMs = s.atMs;
        g_cur.stages.append(s);
        line = "id · phase · detail（失败）";
    }
    qInfo() << "[轨迹]" << line;
}
```

**`if (!g_open) openLocked(phase)` 是"隐式轨迹"**：对于没有走 `begin()` 的直接下发（注释说"无认证的直接下发"），第一次 `stage` 就自动开一条轨迹，用阶段名当 action。这样**调用方不必严格配对 begin/end**，漏调 `begin` 也不会丢轨迹——轨迹系统具备容错性，这在多线程、多路径的真实代码里非常重要。

`g_cur.lastMs = s.atMs` 每次更新：这是 `idleTick` 判断空闲的基准。

### 4.7 段六：`end` / `idleTick`

```cpp
void OpTrace::end(bool ok, const QString& summary) {
    QString line;
    { QMutexLocker lk(&g_mx); line = closeLocked(summary, ok); }
    if (!line.isEmpty()) qInfo().noquote() << "[轨迹]" << line;
}

void OpTrace::idleTick() {
    {
        QMutexLocker lk(&g_mx);
        if (!g_open) return;
        const qint64 now = currentMSecsSinceEpoch();
        if (now - g_cur.lastMs < kIdleMs) return;      // 还没到 8 s
        line = closeLocked(QString(), true);
    }
    qInfo() << "[轨迹]" << line;
}
```

`idleTick` 是**兜底收尾**：万一调用方漏调 `end()`（异常路径、提前 return），轨迹会永远卡在 open 状态，`recent()` 里永远显示"进行中"。`idleTick` 由外部定时器周期性调用（大概每 1 s），8 秒无新阶段就自动收尾，`summary` 为空。


**这是我推荐的"自愈型状态机"模式**：不用依赖调用方严格配对，用"空闲超时"作为最后的安全网。

### 4.8 段七：`recent` —— 打包与"open 轨排最前"

```cpp
QVariantList OpTrace::recent(int n) {
    QMutexLocker lk(&g_mx);
    auto pack = [](const Trace& t, bool stillOpen) {
        ... 每个 stage → {t:"HH:mm:ss.zzz", phase, detail, ok}
        const qint64 endMs = stillOpen ? currentMSecsSinceEpoch() : t.lastMs;
        return {id, action, auth, start:"HH:mm:ss", durMs: endMs-startMs,
                ok: !t.bad, open: stillOpen, stages};
    };
    int budget = n;
    if (g_open && !g_cur.stages.isEmpty()) {          // ★ 进行中的排最前
        out.append(pack(g_cur, true));  --budget;
    }
    const int cnt = qMin(qMax(budget,0), g_done.size());
    for (int i = 0; i < cnt; ++i) out.append(pack(g_done.at(i), false));
}
```

**"进行中的排最前"的理由（注释）**：

> 否则操作刚按下时界面空着 —— 要等空闲 8 s 收尾才出现，看起来就是"按了没反应"，而这恰恰是要靠轨迹解释的那类现象。

这是一个**纯粹的 UX 洞察**：轨迹页的存在价值是解释"按了为什么没反应"。如果新操作要等 8 秒才出现，用户在这 8 秒里看到的仍是旧列表，恰好错过了最需要解释的时刻。把 open 轨置顶就解决了。

配合处理：`durMs` 对 open 轨**现算**（`now - startMs`），所以界面上能看到一个"还在涨的耗时"——这就是生命体征。

`if (g_open && !g_cur.stages.isEmpty())` 的第二个条件：刚 `begin()` 还没 `stage()` 的轨迹不显示。因为空的"进行中"条目没有信息量（没有阶段可看），反而会让列表闪一下。

`pack` 用 lambda 而非独立函数：需要捕获 `this`（其实不需要，但需要访问 `currentMSecsSinceEpoch`），且只在 `recent` 里用一次。**lambda 让"辅助逻辑"贴着使用点**，避免在文件级暴露一个只服务一个函数的静态函数。

阶段时间格式 `HH:mm:ss.zzz`（带毫秒）：因为一次操作可能只有几十毫秒，秒级精度看不出差异。

---

<a id="toc-6"></a>
## 5. facestore.cpp —— 人脸库访问层

### 5.1 模块职责

提供"**人员 → 多张人脸特征 → 比对**"的存储与匹配能力，作为现场操作认证的一环（审计里的 `auth` 字段）。

文件头定位：供合入 qt-app 时直接使用或按需裁剪；写法与 `auditlog.cpp` 保持一致（命名连接 + 一个库一个文件）。

### 5.2 段一：Blob 序列化与归一化

```cpp
QByteArray toBlob(const QVector<float>& v) {
    return QByteArray(reinterpret_cast<const char*>(v.constData()),
                      int(v.size() * sizeof(float)));
}
QVector<float> fromBlob(const QByteArray& blob) {
    const int n = blob.size() / int(sizeof(float));
    QVector<float> v(n);
    if (n > 0) memcpy(v.data(), blob.constData(), size_t(n) * sizeof(float));
    return v;
}
```

**特征向量的存取**：`QVector<float>` ↔ 裸字节。

- `toBlob` 用 `reinterpret_cast` 直接取内存，**零拷贝**（`QByteArray` 构造函数会拷贝一次，这不可避免）。
- `fromBlob` 用 `blob.size() / sizeof(float)` 反推维度，**不假设固定维度**（128/512 维都能兼容），且 `blob` 长度不是 4 的倍数时自动截断取整，不会越界读。这是防御性写法。
- 用 `memcpy` 而不是 `reinterpret_cast<float*>(blob.data())` 强转：**规避内存对齐问题**。`QByteArray::data()` 只保证 1 字节对齐，直接当 `float*` 解引用在 ARM 上可能触发对齐异常（SIGBUS）。这是嵌入式平台必须注意的点——**x86 上能跑，ARM 上崩**是这类代码最常见的现场事故。

```cpp
QVector<float> normalized(QVector<float> v) {
    float sum = 0.0f;  for (float x : v) sum += x * x;
    const float n = std::sqrt(sum) + 1e-12f;         // ★ 防 0
    for (float& x : v) x /= n;
    return v;
}
```

**L2 归一化**：让向量落到单位球面，于是**余弦相似度 = 点积**（这是 §5.7 里 `cosine` 只算点积的原因）。

`+ 1e-12f` 防除零：全零向量（损坏的特征、或未初始化的 buffer）不会产生 `NaN`/`inf`。虽然除以极小值会得到巨大数值，但比 `NaN` 好——`NaN` 参与比较会让所有比较都是 false，很难排查。这是**数值健壮性**的基本功。

参数按值传递 `QVector<float> v`（而非 const ref）：因为要就地修改并返回。依赖 Qt 的隐式共享（COW），调用方传入临时对象时不产生深拷贝。

### 5.3 段二：构造与析构

```cpp
FaceStore::FaceStore(const QString& dbPath) {
    m_path = dbPath;
    if (m_path.isEmpty())
        m_path = applicationDirPath() + "/data/face/face.db";
}
FaceStore::~FaceStore() {
    if (QSqlDatabase::contains(kConn)) {
        QSqlDatabase d = database(kConn, false);
        if (d.isOpen()) d.close();
        QSqlDatabase::removeDatabase(kConn);
    }
}
```

默认路径 `data/face/face.db` 与审计库 `data/audit/audit.db`、历史库 `data/`、日志 `data/log/` **统一在 `<程序目录>/data/` 下**。这是一个重要的运维约定：**所有持久化数据都在一个目录下**，备份、清理、拷贝 U 盘都只需操作这一个目录。注释 §2.9 也提到过"原来写 AppLocalDataLocation，跟审计导出各在一边，运维得记两个位置"——说明作者是在**逐步收敛目录布局**。

析构顺序与 `AuditLog` 一致（先 close，再 remove）。但注意这里**少了一层内层作用域**：

```cpp
QSqlDatabase d = QSqlDatabase::database(kConn, false);
if (d.isOpen()) d.close();
QSqlDatabase::removeDatabase(kConn);       // d 还活着 → 会有 "still in use" 警告
```

`d` 要到函数结束才析构，所以 `removeDatabase` 时它仍在使用。这会产生 Qt 的警告（虽不影响功能）。`AuditLog` 用内层 `{}` 规避了，这里漏了。这是两个文件写法不一致的地方（R8）。

### 5.4 段三：`open` 与 `ensureSchema`

```cpp
bool FaceStore::open(QString* err) {
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSqlDatabase::addDatabase("QSQLITE", kConn);      // ★ 无 contains 检查
    QSqlDatabase db = database(kConn, false);
    db.setDatabaseName(m_path);
    if (!db.open()) { if (err) *err = db.lastError().text(); return false; }
    q.exec("PRAGMA journal_mode = WAL");
    q.exec("PRAGMA foreign_keys = ON");
    return ensureSchema(err);
}
```

**`allDatabase` 没有先 `contains` 检查**：如果连接名已存在，`addDatabase` 会返回已有连接并打印 `duplicate connection name` 警告，且如果该连接已打开，`setDatabaseName` 不会生效。重复 `open`（例如两次调用）会踩坑。`AuditLog::open` 里做了 `if (contains) removeDatabase`，这里没做（R9）。

**两个 PRAGMA 各有其用意**：

- `journal_mode = WAL`：**读多写少场景的正确选择**。人脸库的典型负载是"每秒比对多次（读）、偶尔录入（写）"。WAL 模式下**读不阻塞写、写不阻塞读**，比对线程不会被录入卡住。代价是掉电恢复需要 `-wal` 文件（注释在 AuditLog 里对比过：审计不怕慢，怕掉电丢证）。
- `foreign_keys = ON`：**SQLite 默认是关闭外键约束的**（历史遗留原因）。必须显式打开，`faces.person_id REFERENCES people(id) ON DELETE CASCADE` 才会生效。不开的话，删掉一个 `people` 行之后，`faces` 里那些孤儿记录会永远留着，`loadAll` 的 JOIN 会漏掉它们，成为**不可见的存储泄漏**。

`QString* err` 出参而非返回值/异常：Qt 风格，避免为错误信息引入新类型。`if (err)` 判空，允许调用方只关心成败（传 `nullptr`）。

```cpp
bool FaceStore::ensureSchema(QString* err) {
    static const char* kDdl[] = {
        "CREATE TABLE IF NOT EXISTS people("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " name TEXT NOT NULL UNIQUE,"
        " role TEXT NOT NULL DEFAULT 'operator',"
        " note TEXT DEFAULT '',"
        " created_at TEXT NOT NULL, updated_at TEXT)",
        "CREATE TABLE IF NOT EXISTS faces("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " person_id INTEGER NOT NULL REFERENCES people(id) ON DELETE CASCADE,"
        " photo_path TEXT NOT NULL UNIQUE,"
        " embedding BLOB NOT NULL,"
        " quality REAL DEFAULT 0, created_at TEXT NOT NULL)",
        "CREATE INDEX IF NOT EXISTS idx_faces_person ON faces(person_id)",
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)",
        "INSERT OR IGNORE INTO meta(key,value) VALUES ('match_threshold','0.363')",
        "INSERT OR IGNORE INTO meta(key,value) VALUES ('schema_version','1')",
    };
    for (const char* s : kDdl) if (!q.exec(s)) { m_ready=false; *err=...; return false; }
    m_ready = true; return true;
}
```

**三表设计**

| 表        | 作用            | 关键约束                                                              |
| -------- | ------------- | ----------------------------------------------------------------- |
| `people` | 人：姓名、角色、备注    | `name UNIQUE` —— **一个人只能有一条记录**，姓名即身份（现场规模小，姓名做主键语义可接受）           |
| `faces`  | 脸：一个人可以有 N 张脸 | `photo_path UNIQUE` —— **同一张照片不会重复入库**（防重复录入）；`ON DELETE CASCADE` |
| `meta`   | 参数            | `key PRIMARY KEY` —— 键值对，存阈值、schema 版本                            |

**"人-脸"一对多**是这个设计的核心：一个操作员可以录入多张照片（正面、侧面、戴安全帽、不同光照），提高现场识别率。`faces` 存 **raw embedding**，不是"人的平均向量"——平均在 §5.6 里现算。

**`photo_path UNIQUE` 而不是 `(person_id, photo_path)` 唯一**：一张照片全局唯一，防止同一文件被录到两个人名下（那会造成"这个人被识别成两个人"的诡异现象）。

**`meta` 表存 `match_threshold = 0.363`**：把**魔法数字从代码里搬到了数据里**。好处：现场可以调阈值（光线差就调低，误识多就调高）而不需要重新编译固件。`INSERT OR IGNORE` 保证**只在首次建库时写入默认值**，已有库的现场调整不被覆盖。

`0.363` 这个值本身：是典型的人脸识别模型（如 MobileFaceNet/ArcFace 系列）在**余弦相似度**度量下的经验阈值。不同模型的最优阈值不同，所以它必须是可配的。

`schema_version = 1`：为将来的迁移留钩子。有了版本号，后续可以在 `ensureSchema` 里按版本号做 `ALTER TABLE`，而不是"删库重建"。

`static const char* kDdl[]` 用 `static`：常量数组只在函数体内一份，且因为这些 SQL 只跑一次，开销无关。

**注意**：这个函数里 `QSqlQuery q(database(...))` 的创建用了单参数 `exec`（无 prepare），每次 errors 检查，都是 `q.exec(s)` 直接执行。这对 DDL 是合适的（DDL 没有参数）。

### 5.5 段四：`enroll` —— 幂等录入

```cpp
bool FaceStore::enroll(name, role, photoPath, embedding, err) {
    const QString now = ...;
    // ① 查人
    SELECT id FROM people WHERE name = ?
    int pid = -1;
    if (q.next()) pid = q.value(0).toInt();
    else {
        INSERT INTO people(name, role, created_at) VALUES(?, ?, ?)
        role 为空则默认 'operator'
        pid = ins.lastInsertId().toInt();
    }
    // ② 插脸
    INSERT OR IGNORE INTO faces(person_id, photo_path, embedding, created_at) VALUES(?,?,?,?)
    embedding 先 normalized()
}
```

**"查-插-回填"模式**：先用 `name` 查是否已存在，存在就复用 id，不存在才创建。这实现了**幂等的录入**：

- 同一人反复录入不同照片 → 只增 `faces` 行，不增 `people` 行；
- 同一张照片反复录 → `INSERT OR IGNORE` + `photo_path UNIQUE` 自动去重，不报错。

`lastInsertId().toInt()` 而不是"再查一次 people 拿 id"：后者有竞态（理论上这期间别人可能插入），而且多一次往返。`lastInsertId` 是 SQLite 连接级的返回值，**在同一个连接上、紧跟 INSERT 之后是可靠的**。

`role.isEmpty() ? "operator" : role`：代码兜底 + 建表时 `DEFAULT 'operator'` 双重保障。为什么两处都要：建表默认只在 `INSERT` 省略该列时生效，而这里 `role` 是**显式绑定**的（空字符串不是省略），所以必须代码兜底。**这是一个很容易漏的细节**——绑定了空字符串，DEFAULT 就不生效了。

`embedding` 存之前 `normalized()`：**入库即归一化**，这样存储层的数据格式统一（全是单位向量），读取时不必再处理。

`INSERT OR IGNORE` 而不是 `INSERT`：`photo_path` 唯一约束冲突时不报错、静默跳过。语义上"这张脸已经录过了"，是幂等而非错误。

### 5.6 段五/六：`removePerson` 与 `loadAll`

```cpp
bool FaceStore::removePerson(const QString& name, QString* err) {
    DELETE FROM people WHERE name = ?;
    return q.numRowsAffected() > 0;
}
```

**只删 people，faces 靠外键级联**。这依赖 `PRAGMA foreign_keys = ON` 生效——如果那个 PRAGMA 漏了，这里会留下孤儿脸记录（R10）。`numRowsAffected() > 0` 返回"是否真删到了人"，让调用方能区分"删成功"和"查无此人"。

```cpp
QVector<Person> FaceStore::loadAll() const {
    SELECT p.name, p.role, f.embedding FROM faces f
      JOIN people p ON p.id = f.person_id ORDER BY p.id
    QHash<QString,int> index;                 // name → out 下标
    while (q.next()) {
        const QVector<float> e = fromBlob(...);
        if (e.isEmpty()) continue;            // ★ 跳过坏 blob
        if (首次出现该 name) { out.append({name, role, e, faceCount=1}); index[name]=out.size()-1; }
        else { 同 name：逐元素相加，++faceCount; }
    }
    for (Person& p : out) p.embedding = normalized(p.embedding);   // ★ 平均后归一化
}
```

这&#x662F;**"多脸 → 单代表向量"的聚合**：

1. 同一人的 N 张脸，embedding **逐元素求和**；
2. 求和后 **L2 归一化** → 得到 N 个向量的**平均向量**（因为求和再归一化 = 平均再归一化）。

用 `QHash<QString,int> index` 做名字→下标映射，避免 O(n²) 的线性查找。`out.append` + `index[name] = out.size()-1` 的组合是"动态数组 + 哈希索引"的标准写法。

`if (e.isEmpty()) continue`：`fromBlob` 返回空说明 blob 长度 < 4 或为空，跳过而不崩溃。**防御性数据校验**。

`ORDER BY p.id`：保证同一个人的人脸记录相邻（虽然用了 hash 也不需要相邻，但顺序稳定有利于调试）。

**这里有一个值得讨论的算法问题（R11）**：多脸取平均向量是常见做法，但**在特征空间里，平均向量可能落到"所有人都不像"的区域**。更稳健的做法是 `match` 时**逐脸比对取最大分**：

```
score = max over all faces of cosine(query, face_i)
```

平均向量会把"正面照"和"戴帽子照"混成一个中间态，导致两种情况都识别不好。这个小规模场景（现场也就几十人、每人几张脸）下，逐脸比对的成本完全可以接受。当前实现是"为了 O(1) 比对"牺牲了召回率。

### 5.7 段七：`match` 与 `cosine`

```cpp
FaceStore::Match FaceStore::match(const QVector<float>& embedding,
                                  const QVector<Person>& candidates, float threshold) {
    Match m;
    for (const Person& p : candidates) {
        const float s = cosine(embedding, p.embedding);
        if (s > m.score) { m.score = s; m.name = p.name; m.role = p.role; }
    }
    m.matched = !m.name.isEmpty() && m.score >= threshold;
    return m;
}

float FaceStore::cosine(a, b) {
    const int n = qMin(a.size(), b.size());
    float dot = 0;  for (i<n) dot += a[i]*b[i];
    return dot;                      // ★ 只算点积，不算模长
}
```


**为什么只算点积就能当余弦**：前提是**两个向量都已 L2 归一化**（模长 = 1）。此时 `cos = dot / (1*1) = dot`。

这个前提在本模块内的**存储侧是成立的**（`enroll` 归一化后写库，`loadAll` 归一化后返回）。但**查询侧（`embedding` 入参）是否归一化，取决于调用方**。如果上层把模型输出的原始特征直接传进来（未归一化），点积会偏大，`score` 可能虚高，阈值 0.363 就会误识（把陌生人放进来）。**这是本模块最需要上层配合的地方**，也是最容易出安全事故的地方（R12）。

`qMin(a.size(), b.size())`：**维度不一致时按短的算**，不越界。代价是维度不同时结果无意义（但不崩）。比 assert 更宽容，适合"模型可能换版本"的场景。

`if (s > m.score)` 取最大：`m.score` 初值是 `Match` 默认构造（float 成员 → 0.0f）。注意：**余弦相似度可以是负数**。如果所有人的分数都是负数（即"全都不像"），`s > 0` 不成立，`m.name` 保持空，`matched=false`。**这其实是对的**（负数说明完全不像），但写法上是"靠默认值 0 兜底"，不是显式设计。如果将来把 cosine 换成别的度量（如欧氏距离），这个初值 0 就会出错——**更稳妥是 `score = -2.0f` 或 `-inf`**（R13）。

`m.matched = !m.name.isEmpty() && m.score >= threshold`：**先判有没有人，再判分数**。如果候选列表为空，`m.name` 为空 → `matched=false`，不会因为 `0 >= 0.363` 的隐式判断出错（其实 0 < 0.363 也不会过，但显式判空更清晰）。

返回 `Match` 结构体（含 `score`、`name`、`role`、`matched`）而非只返回名字：调用方需要 `score` 做日志（"相似度 0.72，通过"），也需要 `role` 做权限判断。**一次返回全部结论，避免调用方二次查询**。

### 5.8 段八：统计与阈值

```cpp
QStringList people() const      // SELECT name ORDER BY id
int personCount() const         // SELECT COUNT(*) FROM people
int faceCount() const           // SELECT COUNT(*) FROM faces
float threshold() const         // meta 查 match_threshold，缺省 0.363f
bool setThreshold(float v)      // INSERT OR REPLACE INTO meta('match_threshold', v.toFixed(3))
```

- `threshold()` 查不到时返回 `0.363f` 硬编码兜底：与建表默认值一致，**双保险**（meta 行被误删也不会失去保护）。
- `setThreshold` 用 `QString::number(value,'f',3)` 格式化后存文本：固定 3 位小数，避免 `0.36299999997` 这种浮点表示问题。**存文本是为了人类可读和精确比较**——但反过来，读的时候用 `toFloat()` 解析，精度足够（3 位小数）。
- `setThreshold` 返回 `q.exec()` 的 bool：调用方据此提示成功/失败。

注意 `setThreshold` **没有范围校验**（0~1）。理论上可以设成 `2.0`（永不匹配）或 `-1`（全匹配）。应该在设置层加 `qBound(0.0f, v, 1.0f)`（R14）。

---

<a id="toc-7"></a>
## 6. 模块职责矩阵

| 模块               | 一句话职责             | 状态载体                  | 失败时的行为           | 关键取舍                |
| ---------------- | ----------------- | --------------------- | ---------------- | ------------------- |
| **LogSys**       | 把程序行为写成可 grep 的文本 | `run.log` ×6，12 MB 上限 | **永久降级到 stderr** | 可靠性 > 吞吐：每行 flush   |
| **HistoryStore** | 保存温度曲线，降采样金字塔     | `ddcj_history.db`，4 表 | 整批丢弃 + 告警        | 性能 > 完整：事务批量写       |
| **AuditLog**     | 追责证据：谁做了什么、结果     | `audit.db`，1 表 2 索引   | 静默跳过主流程          | 安全 > 速度：DELETE+FULL |
| **OpTrace**      | 排障：这次操作卡在哪        | 内存 50 条 + run.log     | 隐式开轨 / 8 s 自动收尾  | 内存省 > 全量：只留 50      |
| **FaceStore**    | 人员与人脸特征，比对认证      | `face.db`，3 表         | 返回错误码            | 读并发 > 写：WAL         |

### 6.1 三通道如何协作（一次"设置温度上限"的完整链路）

```
用户点按 → 人脸认证
    ↓
FaceStore::match()  ──→ 分数 0.72，通过，得到 role
    ↓
OpTrace::begin("设置温度上限", "face:张三")
    ├─ stage("权限校验", "role=admin", ok)
    ├─ stage("写寄存器", "addr=40001 val=45.0", ok)
    ├─ stage("回读校验", "readback=45.0", ok)
    └─ end(ok)  ──→ 汇总行进 run.log，摘要进内存 50 条
    ↓
AuditLog::write({category:"温度", action:"设置上限",
                 target:"point1", val:"45.0", result:Ok,
                 auth:"face", user:"张三", src:"touch"})
    ↓
modbus 采样 → HistoryStore::sample() → 每分钟 rollup → 曲线可见
```

**三层记录各司其职**：

- `OpTrace` 记**过程**（每阶段耗时可到毫秒级）；
- `AuditLog` 记**结论**（六态 + 身份 + 来源）；
- `HistoryStore` 记**效果**（温度值真的变了吗）。

事后三方对账：审计说"11:22:03 设了 45℃，Ok"，轨迹说"回读 45.0 通过，用时 380 ms"，曲线说"11:22 之后该点稳定在 44.8~45.1"。**三条线闭合，才叫"可追溯"**。只有审计没有轨迹，就只能知道"成功了"却不知道"怎么成功的"；只有轨迹没有审计，就没有追责主体。

---

<a id="toc-8"></a>
## 7. 横向设计模式（可复用到其他 Qt 项目）

### 7.1 命名连接 + 一库一文件

三个数据库都用 `QSqlDatabase::addDatabase("QSQLITE", "<唯一名>")`：

| 库  | 连接名          | 文件                     |
| -- | ------------ | ---------------------- |
| 历史 | `ddcj_hist`  | `data/ddcj_history.db` |
| 审计 | `ddcj_audit` | `data/audit/audit.db`  |
| 人脸 | `ddcj_face`  | `data/face/face.db`    |

**为什么必须命名**：Qt 的 `addDatabase` 不给名字时会用默认连接（`qt_sql_default_connection`）。多个模块共用一个默认连接会互相干扰——**改了一个数据库路径会影响其他模块**，而且 `removeDatabase` 一删全删。命名连接是"隔离"的最低成本手段。

**为什么一库一文件**：① 损坏隔离（审计库坏了不影响历史库）；② 备份粒度可控（拷走审计只拷一个文件）；③ 各自的 PRAGMA 互不干扰（审计要 `DELETE+FULL`，人脸要 `WAL`，WAL 是**库级**设置，同一文件不能两种模式）。

**反例**：如果把三套表塞进一个 db 文件，PRAGMA 只能选一套策略——这就是"一库一文件"之外的取舍点。本项目选择隔离，是对的（因为三个库的持久化需求确实相反）。

### 7.2 CSV 导出三要素（现场 Excel 场景的通用铁律）

```
① ts.setCodec("UTF-8")
② ts.setGenerateByteOrderMark(true)        // 否则 Excel 按 GBK 猜
③ 表头用 QStringLiteral(...)                // 否则 const char* 走 Latin-1 二次编码
④ 字段含 , " \n \r 时必须 csvEsc
```

这四条在 `AuditLog::exportCsvEx` 里全部做齐，在 `HistoryStore::exportCsv` 里做了 ①②③ 但**漏了 ④**（R4）。

**为什么会漏 ④**：温度 CSV 的字段是"日期标签 + 三个数字"，看起来不可能含逗号。但 `kPointTags` 是点名，如果点表里出现 `"1号柜,东侧"` 这种名字就会破。**"看起来不会发生"的假设是 bug 的温床**。

### 7.3 "失败不阻断主流程"的分级

| 能力   | 失败后果  | 处理                     |
| ---- | ----- | ---------------------- |
| 日志写盘 | 无日志   | 降级到 stderr，**继续跑**     |
| 审计写库 | 无证据   | 静默 return，**继续跑**      |
| 历史写库 | 丢几条曲线 | 整批丢弃 + 告警，**继续跑**      |
| 轨迹   | 无过程记录 | 隐式开轨兜底，**继续跑**         |
| 人脸库  | 无法认证  | 返回 false，**认证失败**（不放行） |

前四个是**旁路能力**，任何一个坏掉都不能让"设置温度"失败；第五个是**安全闸门**，坏掉必须**失败关闭（fail-closed）**，绝不能"认证不了就放行"。

**这个分级必须事先想清楚**：如果人脸库打不开就默认放行，那整个权限系统形同虚设。反之如果日志写不了就拒绝启动，那设备在最需要工作的时候（盘写坏）反而不工作。**两类能力必须走相反方向的默认值。**

### 7.4 保留策略双闸（时间 + 体积）

单一时间闸的失效证明见 §3.12。通用的做法：

```
maintain(days, maxBytes):
  ① 按时间删老记录     ← 正常路径，每天删一点点
  ② 按体积删最老记录   ← 异常兜底，防写入速率失控
  ③ 删除比例 ≥ 阈值才 VACUUM  ← 避免每日压实磨损闪存
```

这套结构的适用条件&#x662F;**"低频写 + 需要长期保留 + 存储介质有限"**，正是审计日志的画像。

**而 HistoryStore 不用体积闸**，因为它有天然上限（`raw` 2 天 × 固定点位数），写入速率由采集周期决定，不会被用户操作放大。**是否需要体积闸，取决于"写入速率是否可能有界外放大"**——审计会被"语音指令密集"放大，历史不会。

### 7.5 "诚实性"作为设计原则

代码里有两处明确提到：

```cpp
// ★ 2026-10-28：原来无条件灌。真机接上后新库照样长出 30 天曲线，
//   运维打开"温度历史"会以为柜子真有这些记录 —— 和"录像已存 eMMC"
//   是同一类谎。
```

以及六态结果里区分 `Ack`（已下发）与 `Ok`（已生效）。

**共同的内核**：**界面上的每一个"成功"都必须有对应的物理事实支撑**。做不到就老实说"已下发、未确认"，而不是笼统显示"成功"。

这在工业设备里不是道德问题，是**安全与责任问题**：如果屏显示"设置已生效"但实际没生效，运维不会再去看一眼，故障就一直挂着；如果显示"已存 30 天录像"但实际没存，事故调查时就失去了唯一证据。

**可操作的检查清单**（写这类系统时逐条自问）：

- [ ] 每个"成功"状态是否有回读/校验支撑？
- [ ] 演示数据在真机模式下是否**完全不会出现**？
- [ ] 失败是否被明确上报，而不是被 catch 后静默成成功？
- [ ] "已保存"是否在 `fsync` 之后才显示？还是只在写入缓冲区时就显示？

---

<a id="toc-9"></a>
## 8. 风险清单与改进建议

> 按"影响 × 发生概率"排序。前 4 条建议优先处理。

### R1 · HistoryStore 跨分钟聚合可能漏分钟（中高）

```cpp
if (curMin != m_lastMinute) {
    flushPending(); rollupMinute();       // 只聚合 m_lastMinute 这一分钟
    m_lastMinute = curMin;                // 直接跳到当前分钟
}
```

**问题**：`rollupMinute()` 只处理 `m_lastMinute` 对应的**一个**分钟。如果两次 `sample()` 之间跨越了多分钟（采集中断、上位机阻塞、或设备休眠），中间那几分钟永远不会被聚合，`minute` 表出现空洞，`daily()` 的兜底也就查不到那段。

**修复**：

```cpp
while (m_lastMinute < curMin) {
    flushPending();          // 首次之后 buffer 已空，开销可忽略
    rollupMinute();
    ++m_lastMinute;
}
```

或更省事：跨分钟时把 `raw` 里**所有未聚合的区间**一次性聚合（`WHERE ts >= m_lastMinute*60 AND ts < curMin*60`），用 `GROUP BY point, ts/60` 一次出多分钟。

### R2 · HistoryStore 重复 `open` 的连接处理（中）

```cpp
QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "ddcj_hist");   // 无 contains 检查
```

与 `AuditLog::open` 的 `if (contains) removeDatabase` 不一致。重复 `open`（换路径、或上层重试）会打印 `duplicate connection name`，且**已打开的连接上 `setDatabaseName` 无效**，导致"打开成功"但实际还连着旧库。

**修复**：照 `AuditLog` 的写法补上 `contains → close → removeDatabase`。

### R3 · AuditLog 损坏恢复的无限递归（中高，只在只读盘触发）

```cpp
tryRecoverCorrupt(p);      // 内部 rename 失败也只打日志
return open(p);            // 递归：同一损坏文件 → 再次失败 → 再次递归
```

在**只读盘**（eMMC 写坏进保护模式）或文件被占用时，`QFile::rename` 失败，`open(p)` 重新打开损坏文件 → `SELECT COUNT(*)` 失败 → 再 `tryRecoverCorrupt` → 再递归。**无栈深限制，最终栈溢出崩溃**。

**修复**：

```cpp
if (!tryRecoverCorrupt(p)) { m_ready = false; return false; }   // 改名失败直接放弃
return open(p);
```

并给递归加一个 `depth` 参数（只允许一层），彻底防循环。

### R4 · HistoryStore 导出 CSV 未做字段转义（中）

`exportCsv` 里 `kPointTags[pointId-1]` 直接拼进文件名和正文，未 `csvEsc`。另外它还拼进了**文件名**——如果点名含 `/` 或 `:`，会导致 `QFile::open` 失败（返回空路径，上层看到"导出失败"却不知原因）。

**修复**：正文用 `csvEsc`；文件名做一次白名单过滤（只保留中文、字母、数字、`_`、`-`）。

### R5 · `exportCsvEx` 未知 result 值兜底成 `Blocked`（低）

三元链最后落到 `Blocked`（已拦截），语义偏差：库里的脏值会被展示成"被安全策略拦截"。而 `resultKey` 的兜底是 `ack`。

**修复**：未知值输出原始字符串，或单独的 `"未知(<原值>)"` 分支。

### R6 · `stats()` 的 `MIN(ts)/MAX(ts)` 走全表（低）

`ts` 上没有索引（只有 `epoch`、`category+epoch`）。

**修复**：改为 `MIN(epoch)/MAX(epoch)` 走索引，再格式化成 `ts` 展示。

### R7 · OpTrace 编号跨重启可能重复（低）

`g_seq` 是进程内静态，重启归 1。"月日时分秒 + 序号"在同一秒跨重启时会撞。概率极低（重启需数十秒），但若作为日志关联键，理论上存在歧义。

**修复**：编号里加 pid 末两位，或用毫秒（`MMdd-HHmmss-mmm`）。

### R8 · FaceStore 析构缺内层作用域（低，仅告警）

见 §5.3。`QSqlDatabase d` 未在 `removeDatabase` 前析构，会打印 `still in use` 警告。虽不影响功能，但日志里每次析构都有一条噪音，会干扰真故障的排查。

**修复**：照 `AuditLog::~AuditLog` 加 `{}`。

### R9 · FaceStore::open 无重复连接保护（中）

见 §5.4。重复 `open` 会踩 `duplicate connection name`，且路径切换不生效。

**修复**：`if (QSqlDatabase::contains(kConn)) { close; removeDatabase; }` 后再 `addDatabase`。

### R10 · 级联删除依赖 PRAGMA 生效（中）

`removePerson` 只删 `people`，依赖 `PRAGMA foreign_keys = ON`。若该 PRAGMA 因任何原因未生效（SQLite 版本、编译选项、或将来有人误删那行），`faces` 会留下孤儿记录：`loadAll` 的 JOIN 查不到它们，但 `faceCount()` 会数到——**统计与内容不一致，是最难查的一类问题**。

**修复**：`removePerson` 里显式 `DELETE FROM faces WHERE person_id = ?` 再删 `people`（或至少在删除后校验 `faceCount` 变化）。

### R11 · 多脸取平均降低召回率（中，算法层）

见 §5.6。平均向量在特征空间里未必是任何一张脸的好代表。

**修复**：`Person` 改存 `QVector<QVector<float>> faces`，`match` 时逐脸取最大分。现场规模（几十人 × 数张脸）下开销完全可接受，且识别率会明显提升。

### R12 · `cosine` 依赖调用方归一化（高，安全相关）

见 §5.7。`match` 的入参 `embedding` 若未归一化，点积 ≠ 余弦，分数虚高，**阈值失效，可能放行陌生人**。

**修复**：`match()` 内部先 `const QVector<float> q = normalized(embedding);`，成本是一次 O(d) 归一化（d 通常 128/512），换来**不再依赖调用方纪律**。安全相关的计算不应该依赖外部约束。

### R13 · `Match::score` 初值 0 依赖度量性质（低）

余弦相似度可为负，用 0 做初值意味着"全负时无人匹配"。换度量（欧氏/内积）后语义就错。

**修复**：`float score = -2.0f;`（余弦下界），或显式 `bool hasBest = false;`。

### R14 · `setThreshold` 无范围校验（低）

可设成任意浮点。设成 `2.0` 表现为"永远认证失败"（现场以为坏了），设成 `-1` 表现为"人人都能过"（安全事故）。

**修复**：`qBound(0.0f, value, 1.0f)`，或拒绝并返回 false。

### R15 · LogSys `rotateLocked` 未检查 `rename` 返回值（低）

```cpp
QFile::rename(from, to);    // 返回值丢弃
```

若某次 rename 失败（文件被占用、权限、或跨设备），后续移位会断链，最坏情况是 `g_file.setFileName` 不变但内容被截断。至少应在失败时打一条 `qWarning`（注意：这条警告本身会走 handler，要小心递归——它会被 `writeLineLocked` 写回同一个文件，而 `g_mtx` 已持有 → **死锁**）。

正因为有死锁风险，**rotate 内部的失败只能 `fputs` 到 stderr，不能用 `qWarning`**。当前代码选择"不检查"，其实是回避了这个问题——但代价是静默失败。

### R16 · HistoryStore `m_pending` 是死变量（极低，代码卫生）

```cpp
++m_pending;          // sample() 里
m_pending = 0;        // open() 里
```

从未被读取。推测是早期实现"按条数触发 flush"的遗留。建议删除，避免误导后来者以为它是有效的"待写条数"。

### R17 · `rollupDay/Month` 的 `AVG(tavg)` 未按 `n` 加权（低）

见 §2.6。样本分布不均时均值有偏。改法：

```sql
SUM(tavg*n)/NULLIF(SUM(n),0)   -- 按样本数加权
```

---

<a id="toc-10"></a>
## 9. 附录

### 9.1 数据目录布局

```
<程序目录>/data/
├── log/run.log  (+ .1 .. .5)       LogSys        12 MB 上限
├── audit/audit.db                   AuditLog      730 天 / 体积上限
│         └── export/操作记录_*.csv
├── face/face.db                     FaceStore     WAL
├── ddcj_history.db                  HistoryStore  raw 2d / minute 90d / day 400d / month 60m
└── export/                          统一导出目录（uiExportDir）
    └── 温度历史_<点名>_近N天_<时间>.csv
```

### 9.2 环境变量（部署接口）

| 变量                                | 用途                                     |
| --------------------------------- | -------------------------------------- |
| `DDCJ_MODBUS`                     | Modbus 连接参数                            |
| `DDCJ_AI_JOBS` | AI 多任务取帧源（逐任务优先，未设项回退 `DDCJ_AI_SOURCE`） |
| `DDCJ_AI_SOURCE`                  | AI 数据源默认值（mock / real，决定是否 `setSeedDemo`） |
| `DDCJ_IPC1_URL` / `DDCJ_IPC2_URL` | 两路摄像头 RTSP（含账号密码，日志中打码）                |
| `DDCJ_RECORD_URI`                 | 录像输出                                   |
| `DDCJ_RTU_TRACE`                  | RTU 报文追踪开关                             |
| `DDCJ_TXN_LOCK_MS`                | 事务锁超时                                  |
| `DDCJ_SHOT_DIR`                   | 抓拍目录                                   |
| `DDCJ_MEM_PROBE`                  | 内存探测                                   |
| `DDCJ_LOG_LEVEL`                  | 日志级别（`debug`/`all` 让 debug 落盘）         |

### 9.3 关键常量速查

| 常量          | 值     | 位置               | 依据             |
| ----------- | ----- | ---------------- | -------------- |
| 日志单文件       | 2 MB  | `kMaxBytes`      | 现场正常运行 2~3 天   |
| 日志备份数       | 5     | `kBackups`       | 共 6 个文件 12 MB  |
| 模块标签长度      | 20    | `kModuleMax`     | 超长视为正文         |
| 轨迹内存条数      | 50    | `kKeep`          | 够"刚才那次操作"      |
| 轨迹空闲超时      | 8 s   | `kIdleMs`        | 回读超时 3.5 s × 2 |
| 采样缓冲上限      | 4096  | `sample()`       | 约 3.4 分钟采样量    |
| `raw` 保留    | 2 天   | `prune()`        | 约 50 MB        |
| `minute` 保留 | 90 天  | `prune()`        | 约 46 MB        |
| `day` 保留    | 400 天 | `prune()`        | 约 0.2 MB       |
| `month` 保留  | 60 月  | `prune()`        | 约 0.03 MB      |
| 审计单行估算      | 139 B | `enforceSizeCap` | 实测（含两个索引）      |
| 审计体积闸轮次     | 4     | `enforceSizeCap` | 收敛上限           |
| VACUUM 触发比例 | 15%   | `maintain`       | 低于此不压实         |
| 人脸匹配阈值      | 0.363 | `meta`           | 余弦经验值，可现场调     |

### 9.4 术语

| 术语                     | 含义                                       |
| ---------------------- | ---------------------------------------- |
| **点表** `point_table.h` | 设备测点定义表（12 路温度），点表里**没有历史寄存器**，所以历史要屏侧自建 |
| **降采样金字塔**             | raw → minute → day → month 的多级聚合结构       |
| **rollup**             | 把细粒度数据聚合到粗粒度（每分钟/日/月）                    |
| **回读校验**               | 下发后读回寄存器确认真的变了，是 `Ok` 与 `Ack` 的分水岭       |
| **隐式轨迹**               | 未显式 `begin` 时，`stage()` 自动开一条轨迹          |
| **fail-closed**        | 安全能力失效时的默认行为是"拒绝"，而非"放行"                 |
| **WAL**                | SQLite 预写日志模式，读写不互斥，掉电恢复依赖 `-wal` 文件     |
| **VACUUM**             | SQLite 压实操作，全库重写，把空闲页真正归还文件系统            |