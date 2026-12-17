#include "aivision.h"
#include "ai_context.h"
#include "ai_framesource.h"
#include "ai_geom.h"
#include "ai_tensor_layout.h"
#include "videoview.h"
#include "frame_watch.h"   // K39：模型/上下文重试退避使用单调时钟
#include "ai_device_lease.h" // M22：启动配置冲突与设备租约

#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QDebug>
#include <QMutex>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <cstring>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <vector>

#ifdef DDCJ_HAVE_RKNN
#include "rknn_api.h"
#endif

// ★ G-015（2026-12-09）：模型/ctx 探测失败后的重试退避窗口（60 s）。
//   应用是 systemd 常驻服务、交付后无人值守 —— 一次启动期瞬态失败不能等于
//   "本进程周期 AI 永久不可用"。失败后 60 s 再试：给瞬态故障自愈机会，
//   也避免每帧去重读一个不存在/不兼容的模型文件。
static const qint64 kAiRetryMs = 60000;

// ★ G-144（2026-12-10）：AI 诊断日志（帽子分数/框/类别映射）默认关闭，只在
//   DDCJ_AI_DEBUG=1/true 时输出。原来的 `static bool once` / `static int dbgN`
//   是开发期遗留：① 每次启动都刷一轮日志，7×24 常驻下白占 run.log；
//   ② 这些标志跑在多个线程（ai-infer / 人脸录入）上，非原子的读改写是数据竞争
//   （最坏情况重复打印，属未定义行为）。现在统一用 std::atomic + 环境变量开关。
// ★ G-037（2026-12-10，阶段二）：只在 RKNN 推理分支（detectHelmet 诊断）里用，
//   无 RKNN 编译时整体不生成，避免 -Wunused-function。
#ifdef DDCJ_HAVE_RKNN
static bool aiDebugEnabled()
{
    static const bool on = [] {
        const QString v = qEnvironmentVariable("DDCJ_AI_DEBUG").trimmed().toLower();
        return !(v.isEmpty() || v == QLatin1String("0") || v == QLatin1String("false"));
    }();
    return on;
}
#endif

#ifdef DDCJ_HAVE_RKNN
// ------------------------------------------------------------ 每线程常驻 ctx
// RKNN context **不是线程安全的**（两个线程共用一个 ctx 会互相踩输入/输出缓冲），
// 这条纪律不变。但"不共享"不等于"每帧重建"：原来每次推理都 rknn_init +
// rknn_destroy 一遍，等于每帧重读模型文件（sface.rknn 19 MB / helmet 3.4 MB）
// 再重新初始化，上百毫秒白扔 —— 这是 AI 帧率上不去的一个主因。
// 现在改成**每线程一个常驻 ctx**：ai-infer 线程、人脸录入/识别的临时线程各自
// 持有、互不共享；thread_local 的析构在线程退出时跑，负责 rknn_destroy，不漏句柄。
// ★ 每次推理仍必须自己 rknn_outputs_get / rknn_outputs_release —— 输出缓冲是
//   按次分配的，常驻的只有 ctx 本身。
namespace {
struct RknnCtxSlot {
    rknn_context          ctx = 0;
    rknn_input_output_num ion {};
    // ★ G-015（2026-12-09）：从"一次判定"改为时间退避。原来的 bool tried 只允许
    //   本线程成功一次 / 失败就永久放弃；改成 nextTryAt 时间戳后，启动期瞬态故障
    //   （模型被占 / NPU 驱动未就绪）能在 60 s 后退避重试自愈，又不会每帧重读坏模型。
    bool    ok = false;
    qint64  nextTryAt = 0;
    ~RknnCtxSlot() { if (ctx) { rknn_destroy(ctx); ctx = 0; } }
};
}   // namespace


// ★ G-098（2026-12-09）：取本线程常驻 ctx。首次 init + query，成功即常驻复用；
//   失败走 60 s 退避重试（kAiRetryMs）。原来是一个把 20 行逻辑压成单行的宏，
//   断点进不去、IDE 高亮失效；改成普通模板函数，行为/日志与原宏逐字一致。
//   M 只用来区分"每个模型各自一份 thread_local slot" —— 三个模型共用实现但互不共享 ctx；
//   ctx 仍不是线程安全的（纪律见上），调用方照旧持锁。
enum class RknnModel { Yunet, Helmet, Sface };

template <RknnModel M>
static bool rknnCtxFor(QString (*pathGetter)(), rknn_context *outCtx, rknn_input_output_num *outIon)
{
    thread_local RknnCtxSlot s;
    if (!s.ok) {
        const qint64 now = frame_watch::monotonicMs();
        if (now < s.nextTryAt) return false;
        if (rknn_init(&s.ctx, (void *)pathGetter().toUtf8().constData(), 0, 0, nullptr) == 0) {
            if (rknn_query(s.ctx, RKNN_QUERY_IN_OUT_NUM, &s.ion, sizeof(s.ion)) != 0
                || s.ion.n_input == 0 || s.ion.n_output == 0
                || s.ion.n_output > 64) {
                qWarning() << "[AI] rknn_query(IN_OUT_NUM) 失败或数量非法";
                rknn_destroy(s.ctx);
                s.ctx = 0;
                s.nextTryAt = now + kAiRetryMs;
                return false;
            }
            s.ok = true;
        } else {
            s.ctx = 0;
            s.nextTryAt = now + kAiRetryMs;
            qWarning() << "[AI] rknn_init 失败（常驻 ctx），60 s 后重试:" << pathGetter();
        }
    }
    if (!s.ok) return false;
    *outCtx = s.ctx;
    *outIon = s.ion;
    return true;
}
#endif

#ifdef DDCJ_HAVE_RKNN
// ★ G-068（2026-12-09）：同一帧的 BGR888 基础转换只做一次。
//   detectFaces / detectHelmet / embedFace 都在同一线程对同一帧连续调用，
//   原来各自 convertToFormat 一遍（三次 MB 级转换 + 两次平滑缩放）。
//   这里按线程缓存"这一帧的 BGR888 底图"：cacheKey 在图像存活期内稳定，
//   命中就直接复用；换帧（键变化）才重新转换。
namespace {
const QImage &threadBgrBase(const QImage &src)
{
    thread_local QImage cache;
    thread_local qint64  key = 0;
    thread_local QSize   size;
    if (cache.isNull() || key != src.cacheKey() || size != src.size()) {
        cache = src.convertToFormat(QImage::Format_BGR888);
        key   = src.cacheKey();
        size  = src.size();
    }
    return cache;
}

// ★ G-069（2026-12-09）：推理输入/输出的临时缓冲按线程复用。
//   VideoView 早就是"复用同一 QImage、只在尺寸变化时重分配"；AI 侧原来每帧
//   assign 一块 640×640×3（≈1.2MB）+ float（≈4.9MB），7×24 常驻下这种高频
//   "分配-释放"正是堆碎片/RSS 缓慢上涨的来源（DDCJ_MEM_PROBE 观察对象）。
//   尺寸不变时只 memset/覆写内容，容量留着继续用；线程各自一份，互不共享。
struct InferScratch {
    std::vector<unsigned char> bytes;    // letterbox 的 BGR 输入缓冲
    std::vector<float>         floats;   // 送 RKNN 的 float 输入 / SFace 输入
    std::vector<float>         outCopy;  // 安全帽输出拷贝（3549×7 float ≈ 97KB）
    std::vector<unsigned char> aligned;  // SFace 112×112×3 对齐图
    std::vector<rknn_output>   outputs;  // RKNN 输出描述数组（每模型 ≤12 个）
};

InferScratch &threadScratch()
{
    thread_local InferScratch s;
    return s;
}

// 把 byte 缓冲调到 n 字节并清零：尺寸不变时只 fill（不重新分配）。
void resetBytes(std::vector<unsigned char> &v, size_t n)
{
    if (v.size() != n) v.assign(n, 0);
    else std::fill(v.begin(), v.end(), 0);
}

// float 缓冲：只保证长度；内容由调用方逐元素覆写。
void ensureFloats(std::vector<float> &v, size_t n)
{
    if (v.size() != n) v.resize(n);
}
}   // namespace
#endif

static const int   kInSize   = 640;      // YuNet 固定输入
static const float kScoreTh  = 0.6f;     // 与 D:\dws_ai\scripts\yunet_decode.py 一致
static const float kNmsTh    = 0.3f;

#ifdef DDCJ_HAVE_RKNN
// K25：一旦 rknn_outputs_get 成功，任何提前 return 都必须先 release。
// 正常路径由调用方在拷贝/解码完成后显式 release，并把 done 置为 true。
namespace {
struct OutputReleaseGuard {
    rknn_context ctx = 0;
    uint32_t count = 0;
    rknn_output *outputs = nullptr;
    bool done = false;
    ~OutputReleaseGuard()
    {
        if (!done && ctx && outputs && count) rknn_outputs_release(ctx, count, outputs);
    }
};

// rknn_query 失败时 attr 可能只写了一部分；本函数只在返回 0 后发布 name/dims。
bool queryOutputDims(rknn_context ctx, uint32_t index, ai_tensor::Dims &dims, QString *name)
{
    rknn_tensor_attr a;
    memset(&a, 0, sizeof(a));
    a.index = index;
    if (rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &a, sizeof(a)) != 0) return false;
    if (a.n_dims > uint32_t(sizeof(a.dims) / sizeof(a.dims[0]))
        || a.n_dims > uint32_t(sizeof(dims.value) / sizeof(dims.value[0]))) return false;
    dims.count = a.n_dims;
    for (uint32_t d = 0; d < dims.count; ++d) dims.value[d] = a.dims[d];
    if (name) {
        a.name[sizeof(a.name) - 1] = '\0';
        *name = QString::fromLatin1(a.name);
    }
    return true;
}

bool tensorByteSize(const rknn_output &output, const ai_tensor::Dims &dims,
                    size_t &required, size_t floatBytes = sizeof(float))
{
    if (!output.buf || output.size == 0 || floatBytes == 0) return false;
    required = 1;
    for (uint32_t i = 0; i < dims.count; ++i) {
        if (!ai_tensor::checkedMul(required, dims.value[i], required)) return false;
    }
    if (!ai_tensor::checkedMul(required, floatBytes, required)) return false;
    // 当前板端 SDK 的 rknn_output 只有 size，没有 size_with_stride。
    // 这里按实际声明布局验证 size 下限；stride 是否存在无法从该结构判断，
    // 不能把“未检查 stride”写成“已证明紧凑布局”。
    return output.size >= required;
}
} // namespace
#endif

// ---------------------------------------------------------------- 跨线程状态
// ★ G-037（2026-12-10，阶段一）：原来这里的几组全局可变状态（状态锁与错误串、
//   预热进程及其状态、最近一帧缓存）已统一收进 ai_context.h 的 AiContext，
//   由 aiCtx() 持有进程内静态实例；锁与字段的对应关系见该文件。
// 线程归属不变（2026-11-02 明确）：
//   grabFrame()   —— 主线程（InferenceManager 定时器）与后台线程（人脸录入/识别）都会调；
//   startWarm/stopWarm —— 只在主线程（视频页打开/关闭、授权弹层）；
//   ensure* / lastError —— 两边都会碰。
// 命名约定：后缀 Locked 的内部函数，调用时 aiCtx().m_stateMx 已持有。

static void setAiErrLocked(const QString &e) { aiCtx().m_aiErr = e; }
static void setInferErrLocked(const QString &e)
{
    aiCtx().m_aiErr = e;
    aiCtx().m_lastInferErr = e;
}

QString AiVision::lastInferError()
{
    QMutexLocker lk(&aiCtx().m_stateMx);
    return aiCtx().m_lastInferErr;
}

// ---------------------------------------------------------------- 来源解析

QString AiVision::configurationIssue()
{
    return ai_device::configurationConflict(qEnvironmentVariable("DDCJ_AI_SOURCE"),
                                            qEnvironmentVariable("DDCJ_IPC1_DEV"),
                                            qEnvironmentVariable("DDCJ_IPC2_DEV"),
                                            qEnvironmentVariable("DDCJ_IPC1_URL"),
                                            qEnvironmentVariable("DDCJ_IPC2_URL"));
}

QString AiVision::sourceDescriptionFor(const QString& source)
{
    const QString src = aiframe::canonicalAiSource(source);
    if (src.startsWith(QLatin1String("/dev/video")))
        return QStringLiteral("板载摄像头");
    if (aiframe::isLocalImagePath(src))
        return QStringLiteral("本地图片");
    if (aiframe::isRtspSource(src)) {
        // 解析后的实际源是 RTSP URL：能对上配置的主码流地址时仍给出通道名，
        // 否则叫"网络摄像头"，不能一律误标成通道1。
        const QString u1 = qEnvironmentVariable("DDCJ_IPC1_URL").trimmed();
        const QString u2 = qEnvironmentVariable("DDCJ_IPC2_URL").trimmed();
        if (!u1.isEmpty() && src == u1) return QStringLiteral("通道1 摄像头");
        if (!u2.isEmpty() && src == u2) return QStringLiteral("通道2 摄像头");
        return QStringLiteral("网络摄像头");
    }
    const QString url = aiframe::ipcUrlForSource(src);
    if (!url.isEmpty()) {
        const QString ch = (src.toLower() == QLatin1String("ipc2")) ? QStringLiteral("通道2")
                                                                    : QStringLiteral("通道1");
        return QStringLiteral("%1 摄像头").arg(ch);
    }
    return QString();
}

QString AiVision::sourceDescription()
{
    // ★ 审计修复 A3：以人脸任务的解析源为准（标题/日志不再固定读 DDCJ_AI_SOURCE）。
    return sourceDescriptionFor(AiVision::sourceForJob(ai_cfg::AiJob::Face));
}

bool AiVision::rknnBuilt()
{
#ifdef DDCJ_HAVE_RKNN
    return true;
#else
    return false;
#endif
}

QString AiVision::modelPath()
{
    const QString env = qEnvironmentVariable("DDCJ_AI_MODEL").trimmed();
    if (!env.isEmpty()) return env;
    return QStringLiteral("/root/models/yunet.rknn");
}

// ---------------------------------------------------------------- 帧源（已分层）
// ★ G-037（2026-12-10，阶段二）：冷抓 / 预热流 / 取帧入口与“最近一帧”缓存已迁到
//   ai_framesource.cpp；AiVision 的静态方法签名不变。来源解析辅助（本地图片 / IPC
//   RTSP 判定）由 aiframe:: 暴露，供 sourceDescription() 使用。

// ---------------------------------------------------------------- 推理

bool AiVision::ensureModel()
{
    QMutexLocker lk(&aiCtx().m_stateMx);   // 探测缓存 + aiCtx().m_aiErr 都是跨线程的
#ifdef DDCJ_HAVE_RKNN
    // ★ G-015（2026-12-09）：时间退避代替 static tried 一次性判定（见 kAiRetryMs）。
    static bool ok = false;
    static qint64 nextTryAt = 0;
    if (ok) return true;
    const qint64 now = frame_watch::monotonicMs();
    if (now < nextTryAt) return false;

    const QString path = modelPath();
    if (!QFile::exists(path)) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("模型不存在：%1（先 scp D:\\dws_ai\\models\\opencv_zoo\\yunet_2023mar_fp16.rknn 上去；60 秒后自动重试）").arg(path));
        return false;
    }
    rknn_context ctx = 0;
    const int ret = rknn_init(&ctx, (void *)path.toUtf8().constData(), 0, 0, nullptr);
    if (ret < 0) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("rknn_init 失败 %1（模型与运行时版本不匹配？板上运行时 2.3.0；60 秒后自动重试）").arg(ret));
        return false;
    }
    rknn_destroy(ctx);   // 只探测；真正推理用的 ctx 在 detectFaces 里按线程常驻
    ok = true;
    return true;
#else
    setAiErrLocked(QStringLiteral("本机编译未链接 RKNN（板上才有）"));
    return false;
#endif
}

// ---------------------------------------------------------------- 安全帽（YOLOX-nano）

#ifdef DDCJ_HAVE_RKNN   // 仅推理分支用；无 RKNN 编译时不必存在（消 -Wunused-function 告警）
static QString helmetModelPath()
{
    const QString env = qEnvironmentVariable("DDCJ_HELMET_MODEL").trimmed();
    if (!env.isEmpty()) return env;
    return QStringLiteral("/root/models/helmet.rknn");
}
#endif


// ★ G-143（2026-12-10）：安全帽"戴/未戴"语义唯一映射。
//   训练时的类别顺序（见 D:\dws_ai\scripts\voc2coco.py）是 **0=helmet(戴) 1=head(未戴)**，
//   但那是导出脚本的隐含约定，源码里原来在三个调用点各写一次 `cls == 0`：
//   换一个类别顺序不同的模型，安全告警会**静默反转**（"没戴"显示成"戴了"）。
//   加固：
//     ① 顺序只在本函数与 detectHelmet 的输出布局自检里出现，调用点统一用 helmetIsWearing()；
//     ② 允许现场用 DDCJ_HELMET_CLASSES=helmet,head|head,helmet 显式声明，
//        换模型来不及改源码/重编时不必冒反转风险；
//     ③ ⚠ 与已知样张的一致性自检需要一张"戴/未戴"真值图，板端没有稳定样张来源，
//        本轮只做输出布局自检（类别数必须 = kHelmetClassCount），
//        样张自检列入真机待验（见审计报告 G-143）。
namespace {
bool helmetClassesReversed()
{
    // 静态初始化是线程安全的（C++11 magic static），不需要额外加锁。
    static const bool reversed = [] {
        const QString v = qEnvironmentVariable("DDCJ_HELMET_CLASSES").trimmed().toLower();
        if (v.isEmpty() || v == QLatin1String("helmet,head") || v == QLatin1String("0,1"))
            return false;
        if (v == QLatin1String("head,helmet") || v == QLatin1String("1,0"))
            return true;
        qWarning().noquote() << "[AI] DDCJ_HELMET_CLASSES 取值无效：" << v
                             << "（只接受 helmet,head / head,helmet），按默认 helmet,head 处理";
        return false;
    }();
    return reversed;
}
}   // namespace

bool AiVision::helmetIsWearing(int cls)
{
    // 只有 0/1 两类；未知类别一律按"未戴"处理（安全侧宁可多报未戴，不把未知当戴）。
    if (cls < 0 || cls >= kHelmetClassCount) return false;
    return helmetClassesReversed() ? (cls == 1) : (cls == 0);
}

QString AiVision::helmetClassName(int cls)
{
    return helmetIsWearing(cls) ? QStringLiteral("戴安全帽") : QStringLiteral("未戴安全帽");
}

bool AiVision::ensureHelmet()
{
    QMutexLocker lk(&aiCtx().m_stateMx);
#ifdef DDCJ_HAVE_RKNN
    // ★ G-015（2026-12-09）：时间退避代替 static tried（见 kAiRetryMs）。
    static bool ok = false;
    static qint64 nextTryAt = 0;
    if (ok) return true;
    const qint64 now = frame_watch::monotonicMs();
    if (now < nextTryAt) return false;
    if (!QFile::exists(helmetModelPath())) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("安全帽模型不存在：%1（60 秒后自动重试）").arg(helmetModelPath()));
        return false;
    }
    rknn_context ctx = 0;
    if (rknn_init(&ctx, (void *)helmetModelPath().toUtf8().constData(), 0, 0, nullptr) < 0) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("安全帽 rknn_init 失败（60 秒后自动重试）"));
        return false;
    }
    rknn_destroy(ctx);
    ok = true;
    return true;
#else
    return false;
#endif
}

QList<AiVision::HelmetBox> AiVision::detectHelmet(const QImage &img)
{
    QList<HelmetBox> out;
    auto fail = [&out](const QString &reason) {
        QMutexLocker lk(&aiCtx().m_stateMx);
        setInferErrLocked(reason.isEmpty() ? QStringLiteral("安全帽推理失败") : reason);
        return out;
    };
    // 每一轮先清除上一轮错误；空结果只有在本轮无错误时才表示“未检出”。
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        setInferErrLocked(QString());
    }
    if (img.isNull()) return fail(QStringLiteral("取帧为空"));
    if (!ensureHelmet())
        return fail(AiVision::lastError().isEmpty() ? QStringLiteral("安全帽模型不可用")
                                                   : AiVision::lastError());

#ifdef DDCJ_HAVE_RKNN
    const int IN = 416;
    // letterbox 到 416×416（BGR、0~1：转换时 mean 0 / std 255）
    // ★ G-068：格式转换用 threadBgrBase（与人脸检测共享同一帧的 BGR888 底图），
    //   缩放降到快插值 —— 只服务于"找框"，精度由 NMS/分数阈值兜住。
    // ★ G-069：输入/输出缓冲取自本线程 scratch（尺寸不变不重新分配）。
    InferScratch &scratch = threadScratch();
    std::vector<unsigned char> &bgr = scratch.bytes;
    float scale = 1.f; int padX = 0, padY = 0;
    {
        const QImage &base = threadBgrBase(img);
        resetBytes(bgr, size_t(IN) * IN * 3);
        const float s = std::min(float(IN) / base.width(), float(IN) / base.height());
        const int nw = std::max(1, int(std::round(base.width() * s)));
        const int nh = std::max(1, int(std::round(base.height() * s)));
        padX = (IN - nw) / 2; padY = (IN - nh) / 2; scale = s;
        const QImage sc = base.scaled(nw, nh, Qt::IgnoreAspectRatio, Qt::FastTransformation);
        for (int y = 0; y < nh; ++y)
            memcpy(bgr.data() + (size_t(padY + y) * IN + padX) * 3, sc.constScanLine(y), size_t(nw) * 3);
    }
    // ★ 2026-11-02 修正：YOLOX 官方预处理是 mean=[0,0,0] / std=[1,1,1]，**输入保持 0~255**。
    //   之前这里除了 255，等于把输入压到 1/255，模型置信度被整体打塌
    //   （实测最高 score 只有 0.0363，而真值应该是 0.4~0.9），结果就是"戴0 未戴0"。
    //   旁证：同一份代码里的 YuNet 人脸检测就是不除 255 的（下面 detectFaces 里 fin[i] = float(bgr[i])）。
    std::vector<float> &fin = scratch.floats;
    ensureFloats(fin, bgr.size());
    for (size_t i = 0; i < bgr.size(); ++i) fin[i] = float(bgr[i]);

    rknn_context ctx = 0;
    rknn_input_output_num ion; memset(&ion, 0, sizeof(ion));
    if (!rknnCtxFor<RknnModel::Helmet>(helmetModelPath, &ctx, &ion))
        return fail(QStringLiteral("安全帽模型上下文初始化失败"));   // 本线程常驻 ctx，见 rknnCtxFor

    rknn_input in; memset(&in, 0, sizeof(in));
    in.index = 0; in.buf = fin.data(); in.size = uint32_t(fin.size() * sizeof(float));
    in.pass_through = 0; in.type = RKNN_TENSOR_FLOAT32; in.fmt = RKNN_TENSOR_NHWC;
    if (rknn_inputs_set(ctx, 1, &in) < 0) return fail(QStringLiteral("安全帽 rknn_inputs_set 失败"));
    if (rknn_run(ctx, nullptr) < 0) return fail(QStringLiteral("安全帽 rknn_run 失败"));

    std::vector<rknn_output> &o = scratch.outputs;
    o.resize(ion.n_output);
    memset(o.data(), 0, sizeof(rknn_output) * ion.n_output);
    for (uint32_t i = 0; i < ion.n_output; ++i) { o[i].index = i; o[i].want_float = 1; }
    if (rknn_outputs_get(ctx, ion.n_output, o.data(), nullptr) < 0)
        return fail(QStringLiteral("安全帽 rknn_outputs_get 失败"));
    OutputReleaseGuard releaseGuard{ctx, ion.n_output, o.data(), false};
    // K25：layout 与字节数都必须匹配实际输出；旧码只用 o[0].size 反推锚点数，
    // 输出变大/多通道时会把后续字节错当 cls，甚至按旧步长越界。
    ai_tensor::Dims yoloDims;
    size_t yoloRequired = 0;
    if (ion.n_output != 1 || o.empty()
            || !queryOutputDims(ctx, 0, yoloDims, nullptr)
            || !ai_tensor::yoloxDims(yoloDims)
            || !tensorByteSize(o[0], yoloDims, yoloRequired)
            || yoloRequired != size_t(3549) * 7 * sizeof(float)
            || o[0].size < yoloRequired) {
        qWarning() << "[AI] 安全帽输出张量异常 n_output=" << ion.n_output
                   << "bytes=" << (o.empty() ? quint64(0) : quint64(o[0].size));
        return fail(QStringLiteral("安全帽输出布局或字节数不符")); // RAII release，不进入 YOLOX 解码
    }

    // 输出 [1, 3549, 7]：3549 = 52²+26²+13²（stride 8/16/32），每锚点
    //   cx, cy, w, h, obj, cls0, cls1  —— obj/cls 导出时已 sigmoid，score = obj × cls
    // ★ 2026-11-02 修 BUG（use-after-free）：原代码先 rknn_outputs_release() 再遍历
    //   o[0].buf，读的是**已释放内存**。内存被复用后就读出 inf / 1e36 的分数和坐标，
    //   表现为「同一画面时而判戴、时而判未戴」，日志里 `[帽子诊断] 最高score=inf` 就是它。
    //   必须先拷出来，再释放。
    const size_t o0n = size_t(3549) * (5 + kHelmetClassCount); // 只由已验布局确定

    // ★ G-143（2026-12-10）：类别顺序自检 —— 每锚点字段数必须 = 5 + 类别数。
    //   IN=416 固定 3549 个锚点，SHWD 是 2 类 → 每锚点 7 float。字段数变了就是
    //   换了模型（类别数不同 / 多一个字段），继续按 7 步进会把 cls0/cls1 错位读到
    //   别的字段上，安全告警语义会静默反转。宁可本轮不出结果（界面如实报"布局不符"），
    //   也不给出一个可能是反的结论。
    if (5 + kHelmetClassCount != 7) {
        qWarning().noquote()
            << "[AI] 安全帽类别契约变化：每锚点期望" << 5 + kHelmetClassCount
            << "个字段，实际接口固定 7 个，本轮不出结果";
        return fail(QStringLiteral("安全帽类别契约变化"));
    }
    std::vector<float> &outData = scratch.outCopy;   // ★ G-069：复用本线程输出拷贝缓冲
    if (outData.size() != o0n) outData.resize(o0n);
    // 只拷已校验的 24843 float；size_with_stride/尾部 padding 不得进入解码。
    memcpy(outData.data(), o[0].buf, o0n * sizeof(float));
    releaseGuard.done = true;
    rknn_outputs_release(ctx, ion.n_output, o.data());
    const float *p = outData.data();

    struct Raw { float x, y, w, h, score; int cls; };
    std::vector<Raw> raw;
    int base = 0;
    for (int si = 0; si < 3; ++si) {
        const int stride = (si == 0) ? 8 : (si == 1) ? 16 : 32;
        const int grid = IN / stride;     // 仅用于算本尺度的锚点数（3549 = 52²+26²+13²）
        const int count = grid * grid;
        for (int i = 0; i < count; ++i) {
            const float *a = p + size_t(base + i) * 7;
            const float obj = a[4];
            const float c0 = a[5], c1 = a[6];
            const float sc = obj * std::max(c0, c1);
            if (sc <= 0.35f) continue;
            // ★ 2026-11-02 修正：这个 rknn 导出时 decode_in_inference=True，输出**已经是绝对坐标**
            //   （实测 top1 的 a0..a3 = 105.1 / 106.1 / 209.5 / 211.5，都在 416 输入范围内）。
            //   原代码又做了一次 (t+grid)*stride / exp(t)*stride —— 二次解码，框位置和尺寸全错。
            //   判断依据：若输出是原始 t，a0/a1 会在 0~1 附近、a2/a3 在 -3~3 附近，而不是百级像素值。
            const float cx = a[0];
            const float cy = a[1];
            const float w  = a[2];
            const float h  = a[3];
            raw.push_back({cx - w / 2, cy - h / 2, w, h, sc, c0 >= c1 ? 0 : 1});
        }
        base += count;
    }

    // ★ 诊断（2026-11-02 临时）：判断模型输出到底是"原始 tx/ty/tw/th"还是"已 decode 的绝对坐标"。
    //   YOLOX 导出时 decode_in_inference 默认 True，输出就已经是 (cx,cy,w,h) 像素值；
    //   若这里再 +grid、*stride，框会全错位 —— 表现为"人检得出、安全帽一个都检不出"。
    {
        static std::atomic<int> seq{0};
        if (aiDebugEnabled() && seq.fetch_add(1, std::memory_order_relaxed) < 1) {
            float mx = 0.f; int mxi = -1;
            const int total = int(o0n / 7);   // ★ 锚点数（3549），不是 float 总数 24843
            for (int i = 0; i < total; ++i) {
                const float *a = p + size_t(i) * 7;
                const float sc = a[4] * std::max(a[5], a[6]);
                if (sc > mx) { mx = sc; mxi = i; }
            }
            QString head = QStringLiteral("n=%1 最高score=%2").arg(total).arg(double(mx), 0, 'f', 4);
            if (mxi >= 0) {
                const float *a = p + size_t(mxi) * 7;
                head += QStringLiteral("  top1[a0..a3]=%1,%2,%3,%4")
                            .arg(double(a[0]), 0, 'f', 3).arg(double(a[1]), 0, 'f', 3)
                            .arg(double(a[2]), 0, 'f', 3).arg(double(a[3]), 0, 'f', 3);
            }
            QString extra;
            {
                const float *q = p;
                for (int k = 0; k < 8; ++k)
                    extra += QString::number(double(q[k]), 'f', 3) + " ";
            }
            qInfo().noquote() << "[帽子诊断]" << head
                              << " n_output=" << int(ion.n_output)
                              << " o0=" << double(o0n) << "float"
                              << " 前8个=" << extra
                              << " 阈值后候选数=" << raw.size();
            // ★ G-143/G-144：首次推理把实际采用的类别映射打出来（换模型时一眼可查）。
            qInfo().noquote() << "[帽子类别]" << "class0=" << AiVision::helmetClassName(0)
                              << " class1=" << AiVision::helmetClassName(1)
                              << "（DDCJ_HELMET_CLASSES 可覆盖）";
        }
    }

    std::sort(raw.begin(), raw.end(), [](const Raw &a, const Raw &b) { return a.score > b.score; });
    std::vector<Raw> keep;
    for (const Raw &r : raw) {
        bool drop = false;
        for (const Raw &k : keep) {
            const float x1 = std::max(k.x, r.x), y1 = std::max(k.y, r.y);
            const float x2 = std::min(k.x + k.w, r.x + r.w), y2 = std::min(k.y + k.h, r.y + r.h);
            const float inter = std::max(0.f, x2 - x1) * std::max(0.f, y2 - y1);
            const float uni = k.w * k.h + r.w * r.h - inter;
            if (uni > 0 && inter / uni > 0.45f) { drop = true; break; }
        }
        if (!drop) keep.push_back(r);
        if (keep.size() >= 32) break;
    }
    // ★ G-152（2026-12-10）：安全帽框上限同样不再静默截断（每进程最多 8 条）。
    if (keep.size() >= 32 && raw.size() > keep.size()) {
        static std::atomic<int> warnLeft{8};
        if (warnLeft.fetch_sub(1, std::memory_order_relaxed) > 0)
            qWarning() << "[AI] 安全帽候选超过上限 32（NMS 前" << raw.size() << "），已截断";
    }

    // ★ 诊断（2026-11-02 加，保留）：把 NMS 后的框列出来（类别/分数/位置/尺寸）。
    //   起因是"明明没戴却判成戴"——现场没有这类日志就没法判断是模型问题还是过滤问题。
    //   每次启动只打前 8 条，平时不刷屏。
    {
        static std::atomic<int> dbgN{0};
        if (aiDebugEnabled() && dbgN.fetch_add(1, std::memory_order_relaxed) < 8) {
            QString s;
            for (const Raw &r : keep)
                s += QStringLiteral("[cls=%1 sc=%2 @%3,%4 %5x%6] ")
                         .arg(r.cls).arg(double(r.score), 0, 'f', 2)
                         .arg(int(r.x)).arg(int(r.y)).arg(int(r.w)).arg(int(r.h));
            qInfo().noquote() << "[帽子框]" << "keep=" << keep.size() << s;
        }
    }

    for (const Raw &r : keep) {
        // ★ 2026-11-02：按实测数据加两条过滤，压掉"明明没戴却判成戴"的误报。
        //   对照样本（板上跑同一颗模型）：
        //     真戴安全帽  cls=0 score=0.95 框 243×315（宽高比 0.77）
        //     真没戴      cls=1 score=0.88 框  71× 89（宽高比 0.80）
        //     现场误报    cls=0 score=0.43 框 164× 62（宽高比 2.6）← 明显不是帽子，
        //                 是额头发际线一带被当成"帽子"，还只有 0.43 分
        //   所以：① 分数门槛 0.55（真样本最低 0.88，误报 0.43，取中间）；
        //        ② 宽高比 0.45~1.9 —— 安全帽/人头都接近方形，扁的横条一律不认。
        if (r.score < 0.55f) continue;
        const float aspect = (r.h > 1.f) ? (r.w / r.h) : 99.f;
        if (aspect < 0.45f || aspect > 1.9f) continue;

        // ③ 落在 letterbox 补边里的框一律不认。
        //    预处理是把整帧等比缩进 416×416、四周补灰边；物体贴着画面边缘时，
        //    模型会把"物体 + 灰边"整个当成一个目标。实测（15:11 现场）：
        //    人头顶刚好在画面顶边，模型给出 score=0.81 的"戴安全帽"框，
        //    而这个框有 1/3 落在上方灰边里（框 y=34，内容从 y=91 才开始）。
        //    要求：框与"真正内容区"的交集 ≥ 85%，否则丢掉。
        {
            const int nw = int(img.width() * scale);
            const int nh = int(img.height() * scale);
            const float ix1 = std::max(r.x,            float(padX));
            const float iy1 = std::max(r.y,            float(padY));
            const float ix2 = std::min(r.x + r.w,      float(padX + nw));
            const float iy2 = std::min(r.y + r.h,      float(padY + nh));
            const float inter = std::max(0.f, ix2 - ix1) * std::max(0.f, iy2 - iy1);
            const float area  = r.w * r.h;
            if (area > 0.f && inter / area < 0.85f) continue;
        }

        HelmetBox b;
        b.box = QRectF((r.x - padX) / scale, (r.y - padY) / scale,
                       r.w / scale, r.h / scale);
        b.cls = r.cls;
        b.score = r.score;
        out.append(b);
    }

    // ★ 诊断：打印"过滤后"真正参与计数的框（和上面的 keep 对照看，能一眼看出是哪条过滤干掉的）
    {
        static std::atomic<int> dbgN2{0};
        if (aiDebugEnabled() && dbgN2.fetch_add(1, std::memory_order_relaxed) < 8) {
            int okN = 0, noN = 0;
            QString s;
            for (const HelmetBox &b : out) {
                if (b.cls == 0) ++okN; else ++noN;
                s += QStringLiteral("[cls=%1 sc=%2 %3x%4] ")
                         .arg(b.cls).arg(double(b.score), 0, 'f', 2)
                         .arg(int(b.box.width())).arg(int(b.box.height()));
            }
            qInfo().noquote() << "[帽子框] 过滤后 戴" << okN << "未戴" << noN << s;
        }
    }
#endif
    return out;
}

QString AiVision::lastError()
{
    QMutexLocker lk(&aiCtx().m_stateMx);
    return aiCtx().m_aiErr;
}

#ifdef DDCJ_HAVE_RKNN

namespace {

struct Box { float x, y, w, h, score; float lm[10] = {0}; int stride = 0; };

float iou(const Box &a, const Box &b)
{
    const float x1 = std::max(a.x, b.x), y1 = std::max(a.y, b.y);
    const float x2 = std::min(a.x + a.w, b.x + b.w), y2 = std::min(a.y + a.h, b.y + b.h);
    const float inter = std::max(0.f, x2 - x1) * std::max(0.f, y2 - y1);
    const float uni = a.w * a.h + b.w * b.h - inter;
    return uni > 0 ? inter / uni : 0.f;
}

// letterbox：等比缩放到 640×640 内并居中，四周填 0
// 输出 BGR888 的连续缓冲（与 yunet_decode.py 一致：BGR、0~255、不归一化）
// ★ G-068：src 必须是 threadBgrBase() 产出的 BGR888 底图（不再自己做格式转换）。
void letterboxBgr(const QImage &src, std::vector<unsigned char> &out,
                  float &scale, int &padX, int &padY)
{
    out.assign(size_t(kInSize) * kInSize * 3, 0);
    const float s = std::min(float(kInSize) / src.width(), float(kInSize) / src.height());
    const int nw = std::max(1, int(std::round(src.width() * s)));
    const int nh = std::max(1, int(std::round(src.height() * s)));
    padX = (kInSize - nw) / 2;
    padY = (kInSize - nh) / 2;
    scale = s;

    // ★ G-068：检测路径降到快插值。640×640 的 letterbox 只是给检测模型
    //   "找框找点"，双线性/最近的差异在框坐标上远小于 NMS 的 0.3 IoU 容差；
    //   省下的平滑插值时间直接加到帧率/CPU 余量上（识别精度由 SFace 对齐保证）。
    const QImage scaled = src.scaled(nw, nh, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    for (int y = 0; y < nh; ++y) {
        const uchar *row = scaled.constScanLine(y);
        memcpy(out.data() + (size_t(padY + y) * kInSize + padX) * 3, row, size_t(nw) * 3);
    }
}

} // namespace

#endif // DDCJ_HAVE_RKNN

QList<AiVision::Face> AiVision::detectFaces(const QImage &img)
{
    QList<Face> out;
    if (img.isNull()) return out;
    if (!ensureModel()) {
        qWarning() << "[AI]" << lastError();
        return out;
    }

#ifdef DDCJ_HAVE_RKNN
    // ★ G-065（2026-12-09）：本轮一开始清掉"上次推理错误"。成功走到函数末尾时
    //   它保持为空 —— 于是"0 张脸"必然意味着"推理跑通了、只是没检出"。
    {
        QMutexLocker lk(&aiCtx().m_stateMx);
        aiCtx().m_lastInferErr.clear();
    }
    // ★ G-069：letterbox/float 输入缓冲按线程复用（尺寸不变只覆写内容）。
    InferScratch &scratch = threadScratch();
    std::vector<unsigned char> &bgr = scratch.bytes;
    float scale = 1.f;
    int padX = 0, padY = 0;
    letterboxBgr(threadBgrBase(img), bgr, scale, padX, padY);

    // u8 → float32（0~255，不归一化）
    std::vector<float> &fin = scratch.floats;
    ensureFloats(fin, bgr.size());
    for (size_t i = 0; i < bgr.size(); ++i) fin[i] = float(bgr[i]);

    rknn_context ctx = 0;
    rknn_input_output_num ion;
    memset(&ion, 0, sizeof(ion));
    if (!rknnCtxFor<RknnModel::Yunet>(AiVision::modelPath, &ctx, &ion)) {   // 本线程常驻 ctx，见 rknnCtxFor
        const QString e = QStringLiteral("Yunet 上下文初始化失败（rknn_init，细节见上一条日志）");
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(e);
        }
        qWarning().noquote() << "[AI] detectFaces 推理失败｜阶段=rknn_init｜" << e;
        return out;
    }

    rknn_input in;
    memset(&in, 0, sizeof(in));
    in.index = 0;
    in.buf = fin.data();
    in.size = uint32_t(fin.size() * sizeof(float));
    in.pass_through = 0;
    in.type = RKNN_TENSOR_FLOAT32;
    in.fmt  = RKNN_TENSOR_NHWC;          // 模型输入 dims=[1,640,640,3]，即 NHWC

    // ★ G-065：下面三步失败原先静默 return 空列表 —— 界面"0 张脸"与"NPU 运行期故障"
    //   无法区分。现在统一置 lastInferError + 一条带阶段名的告警（每个失败分支一次）。
    if (rknn_inputs_set(ctx, 1, &in) < 0) {
        const QString e = QStringLiteral("输入设置失败（rknn_inputs_set）");
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(e);
        }
        qWarning().noquote() << "[AI] detectFaces 推理失败｜阶段=inputs_set｜" << e;
        return out;
    }
    if (rknn_run(ctx, nullptr) < 0) {
        const QString e = QStringLiteral("NPU 执行失败（rknn_run）");
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(e);
        }
        qWarning().noquote() << "[AI] detectFaces 推理失败｜阶段=run｜" << e;
        return out;
    }

    std::vector<rknn_output> &o = scratch.outputs;   // ★ G-069：复用本线程输出描述数组
    o.resize(ion.n_output);
    memset(o.data(), 0, sizeof(rknn_output) * ion.n_output);
    for (uint32_t i = 0; i < ion.n_output; ++i) { o[i].index = i; o[i].want_float = 1; }
    if (rknn_outputs_get(ctx, ion.n_output, o.data(), nullptr) < 0) {
        const QString e = QStringLiteral("输出读取失败（rknn_outputs_get）");
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(e);
        }
        qWarning().noquote() << "[AI] detectFaces 推理失败｜阶段=outputs_get｜" << e;
        return out;
    }

    OutputReleaseGuard releaseGuard{ctx, ion.n_output, o.data(), false};
    // K25：12 个输出按名字匹配，但名字只是绑定手段，不能替代 query/shape/size 验证。
    struct PerStride {
        int stride; int grid;
        const float *cls = nullptr, *obj = nullptr, *bbox = nullptr, *kps = nullptr;
        bool clsSeen = false, objSeen = false, bboxSeen = false, kpsSeen = false;
    };
    PerStride ps[3] = {{8, kInSize / 8, nullptr, nullptr, nullptr, nullptr},
                       {16, kInSize / 16, nullptr, nullptr, nullptr, nullptr},
                       {32, kInSize / 32, nullptr, nullptr, nullptr, nullptr}};

    auto failYunetLayout = [&](const QString &reason) {
        const QString e = QStringLiteral("Yunet 输出契约不符：%1").arg(reason);
        {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(e);
        }
        qWarning().noquote() << "[AI] detectFaces 推理失败｜阶段=output_layout｜" << e;
    };

    for (uint32_t i = 0; i < ion.n_output; ++i) {
        ai_tensor::Dims dims;
        QString name;
        if (!queryOutputDims(ctx, i, dims, &name)) {
            failYunetLayout(QStringLiteral("rknn_query(output_attr) 失败，index=%1").arg(i));
            return out; // RAII release，绝不读取未初始化名字/维度
        }
        int si = -1;
        for (int n = 0; n < 3; ++n) {
            if (name.endsWith(QStringLiteral("_%1").arg(ps[n].stride))) { si = n; break; }
        }
        if (si < 0) continue; // 未知辅助输出不参与解码，但所有已取输出仍由 RAII 释放

        PerStride &s = ps[si];
        int fields = 0;
        bool *seen = nullptr;
        const float **target = nullptr;
        if (name.startsWith(QLatin1String("bbox")))      { fields = 4;  seen = &s.bboxSeen; target = &s.bbox; }
        else if (name.startsWith(QLatin1String("kps")))  { fields = 10; seen = &s.kpsSeen;  target = &s.kps; }
        else if (name.startsWith(QLatin1String("cls")))  { fields = 1;  seen = &s.clsSeen;  target = &s.cls; }
        else if (name.startsWith(QLatin1String("obj")))  { fields = 1;  seen = &s.objSeen;  target = &s.obj; }
        else continue;
        if (*seen) {
            failYunetLayout(QStringLiteral("输出重名 %1").arg(name));
            return out;
        }
        const std::size_t anchors = ai_tensor::gridCount(s.grid);
        std::size_t required = 0;
        const bool dimsOk = anchors && ai_tensor::yunetFieldDims(dims, s.grid, fields);
        const bool bytesOk = dimsOk
            && ai_tensor::checkedMul(anchors, std::size_t(fields), required)
            && ai_tensor::yunetBytes(o[i].size, required);
        // 当前 SDK 无 size_with_stride，只能验证 size 下限与 dims；不能证明 stride=0。
        if (!ai_tensor::validLayout(true, dimsOk, bytesOk) || !o[i].buf) {
            failYunetLayout(QStringLiteral("%1 的维度/字节数不符（grid=%2 fields=%3 bytes=%4）")
                                .arg(name).arg(s.grid).arg(fields).arg(o[i].size));
            return out;
        }
        *seen = true;
        *target = reinterpret_cast<const float *>(o[i].buf);
    }

    // 必须三个尺度全部齐备；缺任何 cls/obj/bbox/kps 都整轮失败，不以零 landmark 进 SFace。
    for (int si = 0; si < 3; ++si) {
        const PerStride &s = ps[si];
        if (!s.clsSeen || !s.objSeen || !s.bboxSeen || !s.kpsSeen
            || !s.cls || !s.obj || !s.bbox || !s.kps) {
            failYunetLayout(QStringLiteral("stride=%1 缺少 cls/obj/bbox/kps 必需输出").arg(s.stride));
            return out;
        }
    }

    std::vector<Box> cand;
    for (int si = 0; si < 3; ++si) {
        PerStride &s = ps[si];
        const int N = s.grid * s.grid;
        for (int idx = 0; idx < N; ++idx) {
            const float c  = std::min(std::max(s.cls[idx], 0.f), 1.f);
            const float ob = std::min(std::max(s.obj[idx], 0.f), 1.f);
            const float sc = sqrtf(c * ob);
            if (sc <= kScoreTh) continue;
            const float gx = float(idx % s.grid), gy = float(idx / s.grid);
            const float cx = (gx + s.bbox[idx * 4 + 0]) * s.stride;
            const float cy = (gy + s.bbox[idx * 4 + 1]) * s.stride;
            const float w  = expf(s.bbox[idx * 4 + 2]) * s.stride;
            const float h  = expf(s.bbox[idx * 4 + 3]) * s.stride;
            Box b;
            b.x = cx - w / 2; b.y = cy - h / 2; b.w = w; b.h = h;
            b.score = sc; b.stride = s.stride;
            // K25：kps 已在上方成为必需输出；缺它时本轮早已失败返回。
            for (int j = 0; j < 5; ++j) {
                // 与 yunet_decode.py 一致：kps[j] = (gx + kps[2j]) * stride
                // gx 是网格索引（这一格左上角），kps 是相对该格的偏移
                b.lm[j * 2 + 0] = (gx + s.kps[idx * 10 + j * 2 + 0]) * s.stride;
                b.lm[j * 2 + 1] = (gy + s.kps[idx * 10 + j * 2 + 1]) * s.stride;
            }
            cand.push_back(b);
        }
    }
    releaseGuard.done = true;
    rknn_outputs_release(ctx, ion.n_output, o.data());

    // NMS
    std::sort(cand.begin(), cand.end(), [](const Box &a, const Box &b) { return a.score > b.score; });
    // ★ G-152（2026-12-10）：上限从魔数 16 提成命名常量，并在真被截断时打一句话。
    //   原来直接 break，人多时界面只显示 16 个框、而没人知道是被截的 ——
    //   1:N 比对只取面积最大的那张，截断会让本该参与比对的人根本没进候选。
    constexpr size_t kMaxFaces = 16;
    std::vector<Box> keep;
    for (const Box &b : cand) {
        bool drop = false;
        for (const Box &k : keep) if (iou(k, b) > kNmsTh) { drop = true; break; }
        if (!drop) keep.push_back(b);
        if (keep.size() >= kMaxFaces) break;
    }
    if (keep.size() >= kMaxFaces && cand.size() > kMaxFaces) {
        // 每进程最多 8 条：这是个"不该天天出现"的告警，别让它自己刷屏。
        static std::atomic<int> warnLeft{8};
        if (warnLeft.fetch_sub(1, std::memory_order_relaxed) > 0)
            qWarning() << "[AI] 人脸候选超过上限" << int(kMaxFaces)
                       << "（NMS 前" << cand.size() << "），已截断，超出部分不参与比对";
    }

    // 640×640 letterbox 坐标 → 原图坐标
    // ★ G-142（2026-12-10）：人脸检测原来缺两步（安全帽检测早就有，人脸没有）：
    //   ① 落在 letterbox 补边里的框不认 —— 预处理把整帧等比缩进 640×640、四周补 0，
    //      目标贴边时模型会把"脸 + 黑边"整个当成一张脸。实测（安全帽侧）这种框
    //      有 1/3 落在补边里；还原到原图后坐标可为负，画面上就是"框跑到画面外"。
    //      口径与 detectHelmet 一致：框与真正内容区的交集 ≥ 85%，否则丢弃。
    //   ② 还原后的框 / 关键点必须夹到原图边界内 —— 负宽高、越界关键点会让
    //      人脸库录入拿越界框算清晰度（面部统计为空 → 误判"模糊"），也会让
    //      QML 画出起点在画面外的框。
    const int nw = int(img.width() * scale);
    const int nh = int(img.height() * scale);
    for (const Box &b : keep) {
        {
            const float ix1 = std::max(b.x,           float(padX));
            const float iy1 = std::max(b.y,           float(padY));
            const float ix2 = std::min(b.x + b.w,     float(padX + nw));
            const float iy2 = std::min(b.y + b.h,     float(padY + nh));
            const float inter = std::max(0.f, ix2 - ix1) * std::max(0.f, iy2 - iy1);
            const float area  = b.w * b.h;
            if (area > 0.f && inter / area < 0.85f) continue;
        }
        // 用 double 算还原坐标：float 在 640→原图 的乘除上多加两次舍入，
        // 与 face_service 的面积/清晰度统计口径不一致（G-152 同批统一）。
        const double x0 = (double(b.x) - padX) / scale;
        const double y0 = (double(b.y) - padY) / scale;
        const double x1 = (double(b.x + b.w) - padX) / scale;
        const double y1 = (double(b.y + b.h) - padY) / scale;
        const double cx0 = std::clamp(x0, 0.0, double(img.width()));
        const double cy0 = std::clamp(y0, 0.0, double(img.height()));
        const double cx1 = std::clamp(x1, 0.0, double(img.width()));
        const double cy1 = std::clamp(y1, 0.0, double(img.height()));
        if (cx1 <= cx0 || cy1 <= cy0) continue;   // 整框落在边界外

        Face f;
        f.box   = QRectF(cx0, cy0, cx1 - cx0, cy1 - cy0);
        f.score = b.score;
        // 关键点：先扣掉 letterbox 的 pad，再除以 scale 还原到原图坐标
        // YuNet 关键点是"相对网格左上角的偏移"，所以还要加回网格原点：
        //   kps[j] = (gx + kps[2j]) * stride —— 但上面已经乘了 stride 得到绝对 640 坐标，
        //   这里扣 pad 再除 scale 即可（gx 部分已在 b.lm 里）。
        for (int j = 0; j < 5; ++j) {
            const double lx = (double(b.lm[j * 2 + 0]) - padX) / scale;
            const double ly = (double(b.lm[j * 2 + 1]) - padY) / scale;
            f.landmarks.append(QPointF(std::clamp(lx, 0.0, double(img.width())),
                                       std::clamp(ly, 0.0, double(img.height()))));
        }
        out.append(f);
    }
#endif
    return out;
}

// ---------------------------------------------------------------- SFace

// SFace 的参考关键点（OpenCV FaceRecognizerSF 标准值，用于把任意姿态的人脸
// 仿射对齐到 112×112 的正脸）。顺序与 YuNet 一致：右眼/左眼/鼻尖/右嘴角/左嘴角。
static const float kSfaceRefPts[5][2] = {
    {30.2946f, 51.6963f},
    {65.5318f, 51.5014f},
    {48.0252f, 71.7366f},
    {33.5493f, 92.3655f},
    {62.7299f, 92.2041f},
};

// 最小二乘**相似变换**（4 自由度：旋转 + 等比缩放 + 平移，禁止反射）。
// 实现见 ai_geom.h/.cpp（aigeom::estimateAffine2D）：输入 5 对点（src → dst），
// 输出 2×3 矩阵 M，使 M*src ≈ dst；返回 false 表示源点退化（全部重合）无法对齐。
// ★ G-062（2026-12-09）：原先这里是 6 参全仿射（现已改名为 estimateAffine2DFull
//   仅作对照），与 cv2.estimateAffinePartial2D、PC 端阈值标定的 4 自由度口径不一致。

// ★ G-017（2026-12-09）：estimateAffine2D / warpAffineBgr 已迁到 ai_geom.h/.cpp
//   （namespace aigeom；纯函数、无 RKNN 依赖，独立后能进单测）。行为与注释原样保留。
#ifdef DDCJ_HAVE_RKNN   // 仅推理分支用；无 RKNN 编译时不必存在（消 -Wunused-function 告警）
static QString sfaceModelPath()
{
    const QString env = qEnvironmentVariable("DDCJ_SFACE_MODEL").trimmed();
    if (!env.isEmpty()) return env;
    return QStringLiteral("/root/models/sface.rknn");
}
#endif


bool AiVision::ensureSface()
{
    QMutexLocker lk(&aiCtx().m_stateMx);
#ifdef DDCJ_HAVE_RKNN
    // ★ G-015（2026-12-09）：时间退避代替 static tried（见 kAiRetryMs）。
    static bool ok = false;
    static qint64 nextTryAt = 0;
    if (ok) return true;
    const qint64 now = frame_watch::monotonicMs();
    if (now < nextTryAt) return false;
    if (!QFile::exists(sfaceModelPath())) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("SFace 模型不存在：%1（60 秒后自动重试）").arg(sfaceModelPath()));
        return false;
    }
    rknn_context ctx = 0;
    if (rknn_init(&ctx, (void *)sfaceModelPath().toUtf8().constData(), 0, 0, nullptr) < 0) {
        nextTryAt = now + kAiRetryMs;
        setAiErrLocked(QStringLiteral("SFace rknn_init 失败（60 秒后自动重试）"));
        return false;
    }
    rknn_destroy(ctx);
    ok = true;
    return true;
#else
    setAiErrLocked(QStringLiteral("本机编译未链接 RKNN"));
    return false;
#endif
}

QVector<float> AiVision::embedFace(const QImage &img, const Face &face)
{
    QVector<float> empty;
    if (img.isNull() || face.landmarks.size() < 5) return empty;
    if (!ensureSface()) { qWarning() << "[AI]" << lastError(); return empty; }

#ifdef DDCJ_HAVE_RKNN
    // 1) 对齐到 112×112
    std::vector<QPointF> src = {face.landmarks[0], face.landmarks[1], face.landmarks[2],
                                face.landmarks[3], face.landmarks[4]};
    std::vector<QPointF> dst;
    for (int i = 0; i < 5; ++i) dst.push_back(QPointF(kSfaceRefPts[i][0], kSfaceRefPts[i][1]));
    // ★ G-018（2026-12-09）：镜像关键点交换修正（原代码 swap(src[2], src[4]) 是错的）。
    //   YuNet 五点序：[0]右眼 [1]左眼 [2]鼻尖 [3]右嘴角 [4]左嘴角。
    //   水平镜像的语义是"左右互换"：眼睛成对 [0]↔[1]、嘴角成对 [3]↔[4]；
    //   鼻尖是中线点，镜像后位置不变，不参与交换。
    //   条件 src[0].x() > src[1].x() = "右眼跑到左眼的右边" = 图像发生了水平镜像
    //   （未镜像时右眼在左眼左侧、x 更小）。
    //   ★ 待核：PC 端 D:\dws_ai\scripts\yunet_decode.py 的 align() 若同样写成
    //     [2]↔[4]，则"与 PC 数值一致"本身也带着这个错；本修复以五点语义为准。
    //   为什么板测没暴露：当前走 180° 旋转预修正路径，该分支不触发（0.62 掩盖了它）；
    //   MIPI sensor 驱动配水平翻转（GC2053 有镜像寄存器）时会触发，不修即全员识别失败。
    if (src[0].x() > src[1].x()) {
        std::swap(src[0], src[1]);
        std::swap(src[3], src[4]);
    }
    float M[6];
    if (!aigeom::estimateAffine2D(src, dst, M)) return empty;
    // ★ G-069：对齐图/输入 float/输出描述复用本线程 scratch。
    InferScratch &scratch = threadScratch();
    std::vector<unsigned char> &aligned = scratch.aligned;
    // ★ G-068：复用本帧的 BGR888 底图（detectFaces 已转过一次），
    //   warpAffineBgr 对 BGR888 输入不再做 convertToFormat。
    aigeom::warpAffineBgr(threadBgrBase(img), M, aligned, 112, 112);

    // 2) 输入 float32 NHWC，0~255（转 RKNN 时 mean 0 / std 1）
    std::vector<float> &fin = scratch.floats;
    ensureFloats(fin, aligned.size());
    for (size_t i = 0; i < aligned.size(); ++i) fin[i] = float(aligned[i]);

    rknn_context ctx = 0;
    rknn_input_output_num ion;
    memset(&ion, 0, sizeof(ion));
    if (!rknnCtxFor<RknnModel::Sface>(sfaceModelPath, &ctx, &ion)) return empty;   // 本线程常驻 ctx，见 rknnCtxFor

    rknn_input in;
    memset(&in, 0, sizeof(in));
    in.index = 0; in.buf = fin.data(); in.size = uint32_t(fin.size() * sizeof(float));
    in.pass_through = 0; in.type = RKNN_TENSOR_FLOAT32; in.fmt = RKNN_TENSOR_NHWC;
    if (rknn_inputs_set(ctx, 1, &in) < 0) { return empty; }
    if (rknn_run(ctx, nullptr) < 0) { return empty; }

    std::vector<rknn_output> o(ion.n_output);
    memset(o.data(), 0, sizeof(rknn_output) * ion.n_output);
    for (uint32_t i = 0; i < ion.n_output; ++i) { o[i].index = i; o[i].want_float = 1; }
    if (rknn_outputs_get(ctx, ion.n_output, o.data(), nullptr) < 0) {
        return empty;
    }

    OutputReleaseGuard releaseGuard{ctx, ion.n_output, o.data(), false};
    // K25：SFace 实际接口只接受 1×128 float；旧码的“≥128”会把错模型前 128 个
    // 数当特征，输出缺失时也可能用空/短缓冲越界。维度与紧凑字节数必须同时成立。
    ai_tensor::Dims sfaceDims;
    size_t sfaceRequired = 0;
    if (ion.n_output != 1 || o.empty()
            || !queryOutputDims(ctx, 0, sfaceDims, nullptr)
            || !ai_tensor::sfaceDims(sfaceDims)
            || !tensorByteSize(o[0], sfaceDims, sfaceRequired)
            || !ai_tensor::sfaceBytes(o[0].size)) {
        qWarning() << "[AI] SFace 输出张量异常 n_output=" << ion.n_output
                   << "bytes=" << (o.empty() ? quint64(0) : quint64(o[0].size));
        return empty;
    }
    const float *v = reinterpret_cast<const float *>(o[0].buf);

    QVector<float> emb(128);
    double norm = 0.0;
    for (int i = 0; i < 128; ++i) {
        if (!std::isfinite(v[i])) {
            QMutexLocker lk(&aiCtx().m_stateMx);
            setInferErrLocked(QStringLiteral("SFace 输出含 NaN/Inf，已丢弃本轮特征"));
            return empty; // RAII 释放输出，绝不把异常向量送入比对
        }
        emb[i] = v[i];
        norm += double(v[i]) * v[i];
    }
    releaseGuard.done = true;
    rknn_outputs_release(ctx, ion.n_output, o.data());

    // L2 归一化（与 verify_face_rknn.py 的 embed() 一致）
    norm = sqrt(norm) + 1e-12;
    for (int i = 0; i < 128; ++i) emb[i] = float(emb[i] / norm);
    return emb;
#else
    return empty;
#endif
}

// ---------------------------------------------------------------- 调试钩子
// 不依赖摄像头：用一张合成图把三个模型的推理链路各跑两轮。
// ★ 为什么要它：ctx 改成"每线程常驻"之后，最危险的错误是某一轮把 ctx 销毁了 ——
//   那会让第二轮 use-after-free（崩）或重新 init（慢）。两种都能从这份报告里
//   直接看出来：第二轮耗时应显著低于第一轮（省掉模型重读 + init），且结果数一致。
//   没有摄像头时也能跑，所以它是这条路径唯一可在现场自证的验证手段。
QString AiVision::selfTest()
{
    if (!rknnBuilt()) return QStringLiteral("本机未链接 RKNN，跳过（板上才有）");
    QImage img(640, 640, QImage::Format_RGB888);
    img.fill(QColor(96, 112, 128));
    // 画个粗略的人形轮廓。不指望真检出目标（合成图不是人脸），
    // 只要求推理链路跑完、两轮结果一致 —— 这里验的是 ctx 生命周期，不是模型精度。
    for (int y = 180; y < 460; ++y)
        for (int x = 240; x < 400; ++x)
            img.setPixel(x, y, qRgb(200, 180, 165));

    Face f;
    f.box = QRectF(240, 180, 160, 200);
    f.landmarks = { QPointF(280, 240), QPointF(360, 240), QPointF(320, 300),
                    QPointF(292, 350), QPointF(350, 350) };

    QStringList rep;
    int prevFaces = -1, prevHats = -1, prevEmb = -1;
    QString lastFaceErr;                 // ★ G-065：最后一次 detectFaces 的推理阶段错误
    for (int round = 1; round <= 2; ++round) {
        QElapsedTimer et;
        et.start();
        const QList<Face> fs = detectFaces(img);
        const qint64 msFace = et.elapsed();
        lastFaceErr = lastInferError();

        et.restart();
        const QList<HelmetBox> hs = detectHelmet(img);
        const qint64 msHat = et.elapsed();

        et.restart();
        const QVector<float> emb = embedFace(img, f);
        const qint64 msEmb = et.elapsed();

        rep << QStringLiteral("第%1轮 人脸%2个/%3ms 安全帽%4个/%5ms 特征%6维/%7ms")
                   .arg(round).arg(fs.size()).arg(msFace)
                   .arg(hs.size()).arg(msHat)
                   .arg(emb.size()).arg(msEmb);
        if (round == 2) {
            // 两轮结果必须一致：不一致说明 ctx 状态被上一轮污染了
            if (fs.size() != prevFaces || hs.size() != prevHats || emb.size() != prevEmb)
                rep << QStringLiteral("⚠ 两轮结果不一致（ctx 状态被污染？）");
        } else {
            prevFaces = fs.size(); prevHats = hs.size(); prevEmb = emb.size();
        }
    }
    // ★ G-065（2026-12-09）：自检必须能区分"推理报错"与"没检出"——
    //   前者是链路故障（NPU/输入/输出），后者只是合成图上没有脸。
    rep << (lastFaceErr.isEmpty()
                ? QStringLiteral("人脸推理：正常（0 张脸 = 没检出，不是报错）")
                : QStringLiteral("⚠ 上次人脸推理报错：%1").arg(lastFaceErr));
    return rep.join(QStringLiteral(" | "));
}
