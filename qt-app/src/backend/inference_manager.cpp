// ============================================================
// AI 推理实现（人脸检测 / 安全帽 / SFace 特征）
// ============================================================

#include "inference_manager.h"
#include "aivision.h"
#include "frame_watch.h"   // K39：AI 重试/保持/自检耗时使用单调时钟

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QThread>
#include <QTime>
#include <QTimer>

#include "ai_source.h"   // canonicalAiSource（任务源规范化）
#include <QCoreApplication>

// ★ 2026-12-10：安全帽告警防抖参数。
//   连续 2 次（5 秒周期 → 约 10 秒）检出未戴才升告警，滤掉单帧误检；
//   升告警后 30 秒内没有新的未戴才消 —— 避免"闪一下又没了"。
constexpr int    kHelmetStreakNeed = 2;
constexpr qint64 kHelmetHoldMs     = 30000;

// -------------------- 4) AI 推理（真 RKNN，取帧走 aivision） --------------------
// ★ 第二轮审计 K23（2026-12-12）：按模型维护可用性与退避。
//   退避判据抽到 ai_retry.h（纯逻辑、可单测）；这里只负责"问模型、按结果改状态"。
#include "ai_retry.h"

// 兼容旧调用点的别名（.h 里的 static modelRetryDelayMs 只是转发）
qint64 InferenceManager::modelRetryDelayMs(int failCount)
{
    return ai_retry::delayMs(failCount);
}

InferenceManager::InferenceManager(QObject* parent) : QObject(parent) {
    // ★ 2026-12-14：柜内基线的跨线程投递要用 QVector<float>
    //   （Qt 只给常见容器预注册了一部分类型，float 版没有）。
    qRegisterMetaType<QVector<float>>("QVector<float>");
    m_sourceDesc = AiVision::sourceDescription();
    // ★ K23：构造时只做一次"能不能用"的探测，但**不把它固化成总闸**。
    //   探不通也照样启动定时器，由 probeXxxModel() 在退避窗口后自动重试。
    const bool rknnBuilt = AiVision::rknnBuilt();
    m_faceAvail    = rknnBuilt && AiVision::ensureModel();
    m_helmetAvail  = rknnBuilt && AiVision::ensureHelmet();
    m_available    = m_faceAvail || m_helmetAvail;
    m_sim          = !m_faceAvail;
    if (m_available) {
        m_info = m_faceAvail
            ? QStringLiteral("RKNN 就绪 · 模型 %1").arg(QFileInfo(AiVision::modelPath()).fileName())
            : QStringLiteral("安全帽模型已就绪 · 人脸模型待重试");
    } else {
        // 首次就不通：记一次失败并排上重试时刻，不再直接判死刑
        m_faceFailCnt = 1;
        m_helmetFailCnt = 1;
        m_faceNextTryAt   = frame_watch::monotonicMs() + modelRetryDelayMs(1);
        m_helmetNextTryAt = m_faceNextTryAt;
        m_info = QStringLiteral("未启用真推理：%1").arg(AiVision::lastError());
    }
    qInfo() << "[AI] 取帧来源 =" << m_sourceDesc
            << " RKNN =" << (m_available ? "就绪" : "不可用（将按 30s 起退避重试）")
            << " 人脸 =" << (m_faceAvail ? "可用" : "待重试")
            << " 安全帽 =" << (m_helmetAvail ? "可用" : "待重试")
            << (m_available ? QString() : AiVision::lastError());

    // 推理线程：detectFaces + detectHelmet 加起来约 290 ms，留在主线程就会按住事件循环，
    // 连带把 Modbus 的接收通知和超时定时器一起压住（2026-11-02 实测 100% 超时）。
    m_thread = new QThread(this);
    m_thread->setObjectName(QStringLiteral("ai-infer"));
    m_task = new InferenceTask;
    m_task->moveToThread(m_thread);
    connect(this, &InferenceManager::requestProcess, m_task, &InferenceTask::process);
    connect(m_task, &InferenceTask::done, this, &InferenceManager::onTaskDone);
    // 线程退出时把 worker 删掉（它没有 parent，moveToThread 之后必须这样收尾）
    connect(m_thread, &QThread::finished, m_task, &QObject::deleteLater);

    // ★ 2026-12-14：柜内异常 worker —— 与 InferenceTask 同一条 ai-infer 线程，
    //   但独立对象：它的源/规格/周期都不同，且冷抓要 1~2 秒，不能挤人脸那 5 秒一轮。
    m_cabTask = new CabinetTask;
    m_cabTask->moveToThread(m_thread);
    connect(m_cabTask, &CabinetTask::done, this, &InferenceManager::onCabinetDone);
    connect(m_thread, &QThread::finished, m_cabTask, &QObject::deleteLater);

    m_thread->start();

    buildJobs();          // 解析 DDCJ_AI_JOBS / 子码流 / 取帧规格（缺省=改造前行为）
    loadCabinetBaselines();

    m_timer = new QTimer(this);
    // AI 取帧会占 CPU/NPU，界面上只是"露一眼"，不需要更快。
    // ★ 2026-11-02 从 2000 改成 5000：这个定时器和 Modbus 的配置区轮询（2000 ms）
    //   周期一模一样，两轮锁在一起就每次都撞车（推理改到后台后已不至于阻塞，
    //   但"同一时刻两个任务一起抢 CPU"仍会拉长两边的时间，错开更稳）。
    m_timer->setInterval(5000);
    // runFrame 现在带参数（要不要顺带比对），不能被无参信号直连，用 lambda 转一层
    // ★ 2026-12-14：同一个 5 s tick 也驱动柜内任务（各任务按自己的 nextDueMs 门控），
    //   不再多起一个定时器 —— 定时器越多，与 Modbus 轮询撞车的面越大。
    connect(m_timer, &QTimer::timeout, this, [this] {
        runFrame(false);
        tickCabinet(frame_watch::monotonicMs());
    });
}

InferenceManager::~InferenceManager() {
    // 先停定时器，再让线程退出并把正在算的那一轮等完（3 秒够一整轮）
    if (m_timer) m_timer->stop();
    if (m_thread) {
        m_thread->quit();
        if (!m_thread->wait(3000)) {
            // ★ G-145（2026-12-10）：terminate() 是最后手段，**明确接受它跳过
            //   thread_local 析构带来的 rknn ctx 泄漏**：
            //     · aivision 的每线程常驻 ctx 由 RknnCtxSlot 的析构在线程正常退出时
            //       rknn_destroy；terminate() 不展开线程栈，这次 destroy 不会发生。
            //     · 走到这里意味着进程正在退出（3 s 内连一轮约 300 ms 的推理都没算完），
            //       泄漏的句柄只活到进程结束，由 OS/驱动回收，不会跨进程累积。
            //     · 不加大等待/不无限等：一旦卡在驱动的 rknn_run 里，进程就吃满
            //       systemd 的 10 s 停止预算，录像 EOS 收尾（moov）反而会丢 ——
            //       那比泄漏一个即将随进程消失的 ctx 代价大得多。
            qWarning() << "[AI] 推理线程 3 秒内没退出，强制终止（接受本路径 ctx 句柄泄漏，进程退出即回收）";
            m_thread->terminate();
            m_thread->wait(1000);
        }
    }
}

bool InferenceManager::probeFaceModel()
{
    // 已经可用 → 不再探活（模型跑了就跑了，中途失效由推理报错路径处理）
    if (m_faceAvail) return true;
    const qint64 now = frame_watch::monotonicMs();
    if (ai_retry::inBackoff(now, m_faceNextTryAt)) return false;   // 还在退避窗口里
    if (!AiVision::rknnBuilt()) return false;  // 编译时就没了 RKNN，重试没意义

    if (AiVision::ensureModel()) {
        ai_retry::clearOnSuccess(m_faceAvail, &m_faceFailCnt, &m_faceNextTryAt);
        m_faceAvail = true;
        m_available = true;
        m_sim = false;
        m_info = QStringLiteral("RKNN 已恢复 · 模型 %1")
                     .arg(QFileInfo(AiVision::modelPath()).fileName());
        qInfo() << "[AI] 人脸模型已恢复可用（此前失败" << m_faceFailCnt << "次）";
        emit stateChanged();
        return true;
    }
    // 仍失败 → 累计并按指数退避排下一次
    m_available = m_faceAvail || m_helmetAvail;
    m_faceNextTryAt = ai_retry::nextTryAfterFailure(now, &m_faceFailCnt);
    m_info = QStringLiteral("未启用真推理：%1（%2 秒后重试）")
                 .arg(AiVision::lastError())
                 .arg((m_faceNextTryAt - now) / 1000);
    emit resultChanged();
    return false;
}

bool InferenceManager::probeHelmetModel()
{
    if (m_helmetAvail) return true;
    const qint64 now = frame_watch::monotonicMs();
    if (ai_retry::inBackoff(now, m_helmetNextTryAt)) return false;
    if (!AiVision::rknnBuilt()) return false;

    if (AiVision::ensureHelmet()) {
        ai_retry::clearOnSuccess(m_helmetAvail, &m_helmetFailCnt, &m_helmetNextTryAt);
        m_helmetAvail = true;
        m_available = true;
        qInfo() << "[AI] 安全帽模型已恢复可用";
        emit stateChanged();
        return true;
    }
    m_available = m_faceAvail || m_helmetAvail;
    m_helmetNextTryAt = ai_retry::nextTryAfterFailure(now, &m_helmetFailCnt);
    qWarning() << "[AI] 安全帽模型仍不可用，"
               << (m_helmetNextTryAt - now) / 1000 << "秒后重试：" << AiVision::lastError();
    return false;
}

void InferenceManager::runFrame(bool wantCompare) {
    expireHelmetViolation();   // 取不到帧时 onTaskDone 不跑，告警不能因此永远挂着
    // ★ 第二轮审计 K23（2026-12-12）：先按**每个模型各自**探活，不再用一刀切的总闸。
    //   原实现 `if (!m_available) return;`，而 m_available 只在构造时算一次 ——
    //   首次失败就把整条推理链永久关掉，AiVision 的退避重试永远不可达，
    //   连"只有安全帽坏了但不该连累人脸"都做不到。
    probeFaceModel();
    probeHelmetModel();
    // ★ 没有「便宜」的帧源时直接跳过这一轮，绝不在定时器里冷抓一路 RTSP。
    //   冷抓一次实测 1~2 秒，而这轮跑在主线程 —— Modbus 的接收通知（QSocketNotifier）
    //   和超时定时器都在同一条事件循环上，被按住 2 秒的结果就是：
    //   日志里"明明收到了完整的 125 字节应答帧"，主站却判超时、界面显示通信中断。
    //   2026-11-02 实测对照：裸串口读同一个配置区 12 ms 就回，HMI 里 1500 ms 都收不到。
    //   视频页开着（或预热流在跑）时取帧是内存操作，走下面的正常流程。
    // ★ 审计修复 A3：人脸/安全帽这一路的源统一取 Face 任务源（DDCJ_AI_JOBS 优先），
    //   门控与下面实际取帧必须用同一个源，不能再让门控读 DDCJ_AI_SOURCE。
    const QString faceSrc = sourceForJob(ai_cfg::AiJob::Face);
    if (!AiVision::hasReusableFrameFor(faceSrc)) {
        // 没有新帧时不能拼接两次相隔很远的阳性；状态也不得保持“已戴”。
        m_helmetNoStreak = 0;
        if (m_helmetState != helmet_state::State::Unknown) {
            m_helmetState = helmet_state::State::Unknown;
            emit helmetStateChanged();
        }
        if (m_faces != 0 || m_best > 0.0 || m_helmetOk != 0 || m_helmetNo != 0) {
            m_faces = 0; m_best = 0.0; m_helmetOk = 0; m_helmetNo = 0;
            // ★ G-067（2026-12-09）：跳过原因按 source 类型区分。
            //   IPC 的真实约束是"会话数有限，不为 AI 单独再起一路 RTSP"；
            //   MIPI（/dev/video*）无会话限制，跳过只是"还没预热/没启用持续取帧"——
            //   真板上沿用 RTSP 的文案会把运维引向"去打开视频页"，而那条路根本无关。
            const QString src = faceSrc.trimmed();
            m_info = src.startsWith(QLatin1String("/dev/video"))
                ? QStringLiteral("未检测（板载摄像头未预热/未启用持续取帧）")
                : QStringLiteral("未检测（视频页未打开，不为此单独起一路 RTSP）");
            emit resultChanged();
        }
        return;
    }

    // ★ K23：总闸改成"任一路可用就继续"。两个模型都不可用时才早退 ——
    //   此时仍然不要造随机数冒充检测（界面上如实显示"未启用"，比假数字诚实）。
    if (!m_faceAvail && !m_helmetAvail) {
        m_helmetNoStreak = 0;
        if (m_helmetState != helmet_state::State::Fault) {
            m_helmetState = helmet_state::State::Fault;
            emit helmetStateChanged();
        }
        return;
    }

    // 后台还没算完就跳过本轮：排队只会让结果越来越旧（帧是"现在"的，算完可能已是几十秒前）
    if (m_busy)
        return;

    // 取帧留在主线程：VideoView::currentFrame() 是内存拷贝、预热帧是读小文件，都是毫秒级；
    // 而 VideoView 是 QObject，拿到后台线程去碰才是不安全的。
    // ★ G-071（2026-12-09）：主线程只走 quick 入口 —— 即便 hasReusableFrame() 判定后
    //   来源恰好变化，也不会在这里冷抓把事件循环按住。
    // ★ 审计修复 A3：sourceForJob(Face) 的解析结果（与门控同一来源）。
    const QImage frame = AiVision::grabFrameQuickForSource(faceSrc, ai_cfg::CaptureSpec());
    if (frame.isNull()) {
        m_faces = 0; m_best = 0.0;
        m_helmetNoStreak = 0;
        // ★ K24：取帧失败 → 安全帽状态必须是 Unknown（不是"保持上一次"）。
        //   保持上一次会出两种错：上次 Compliant → 现在没帧却仍显示"已戴"；
        //   上次 Violation → 现在没帧却仍说"未戴"。两种都不是事实。
        //   Unknown 在 mustBlock() 里同样拦，安全性不降。
        if (m_helmetState != helmet_state::State::Unknown
            && m_helmetState != helmet_state::State::Fault) {
            m_helmetState = helmet_state::State::Unknown;
            emit helmetStateChanged();
        }
        m_info = QStringLiteral("取帧失败（%1）").arg(m_sourceDesc);
        emit resultChanged();
        return;
    }

    m_busy = true;
    m_curWantCompare = wantCompare;
    emit requestProcess(frame, wantCompare);   // → 后台线程 InferenceTask::process
}

// 后台算完了：这里只做"应用结果 + 通知界面"，很轻
void InferenceManager::onTaskDone(int faceCount, double best, const QVariantList &boxes,
                                  int helmetOk, int helmetNo, qint64 ms,
                                  const QVariantList &embedding)
{
    m_busy = false;

    // ★ 第二轮审计 K24（2026-12-12）：四个显式状态取代"计数 > 0 / false"。
    //   本轮确实拿到帧、模型也起来了才可能是 Compliant/Violation；
    //   否则是 Unknown 或 Fault —— 两者都按风险侧处理（拦住高风险动作）。
    {
        const QString inferError = AiVision::lastInferError();
        const bool frameOk = !inferError.contains(QStringLiteral("帧"));
        const bool inferenceOk = inferError.isEmpty();
        const bool modelOk = m_helmetAvail;
        m_helmetState = helmet_state::nextFromInference(frameOk, modelOk, inferenceOk, helmetNo);
        if (!inferenceOk) m_helmetNoStreak = 0;
        if (helmetNo > 0) m_helmetViolationNo = helmetNo;
        else if (m_helmetState == helmet_state::State::Compliant) m_helmetViolationNo = 0;
        emit helmetStateChanged();
        // 告警位与四态保持一致：只有 Violation 才算"未戴告警"，
        // Unknown/Fault **不**冒充合规（原来它们让 helmetViolation 保持 false）。
        const bool want = (m_helmetState == helmet_state::State::Violation);
        if (want != m_helmetViolation) {
            m_helmetViolation = want;
            m_helmetViolationAt = frame_watch::monotonicMs();
            emit helmetViolationChanged();
        }
    }

    // ★ 比对必须在这里（主线程）做：FaceStore 走 SQLite，连接归属主线程。
    //   后台线程只负责出 128 维特征，不碰库 —— 这是既有纪律，别为了省一次信号往返破例。
    if (!embedding.isEmpty() && m_compareHook) {
        const QVariantMap m = m_compareHook(embedding);
        if (m.value(QStringLiteral("matched")).toBool()) {
            m_compareInfo = QStringLiteral("命中 %1（%2）")
                                .arg(m.value(QStringLiteral("name")).toString())
                                .arg(m.value(QStringLiteral("score")).toDouble(), 0, 'f', 3);
        } else {
            const QString why = m.value(QStringLiteral("reason")).toString();
            if (!why.isEmpty()) {
                m_compareInfo = QStringLiteral("未比对：%1").arg(why);
            } else {
                m_compareInfo = QStringLiteral("未命中（最高 %1 < 阈值 %2）")
                                    .arg(m.value(QStringLiteral("score")).toDouble(), 0, 'f', 3)
                                    .arg(m.value(QStringLiteral("threshold")).toDouble(), 0, 'f', 3);
            }
        }
    } else if (m_curWantCompare) {
        m_compareInfo = faceCount > 0 ? QStringLiteral("未比对：特征提取失败")
                                      : QStringLiteral("未比对：画面里没人脸");
    } else if (m_compareInfo.isEmpty()) {
        // 例行检测不覆盖已有的比对结果：之前是每次例行帧都写回"例行检测不比对"，
        // 结果点「立即检测」算出来的"命中 张三 0.62"最多显示 5 秒就没了，
        // 看着就像"点了没反应"。现在只在从来没有比对过时才给提示文案。
        // 要清掉旧结果，用户再点一次「立即检测」即可（会用新一帧覆盖）。
        m_compareInfo = QStringLiteral("例行检测不比对（点「立即检测」）");
    }

    m_faces    = faceCount;
    m_best     = best;
    m_sim      = false;
    m_helmetOk = helmetOk;
    m_helmetNo = helmetNo;
    // ★ 第二轮审计 K24（2026-12-12）：**删除**原来那段"未戴计数 + 30 秒墙钟自解除"。
    //   两个问题都在安全侧：
    //     ① 墙钟解除：30 秒内没再检出未戴就自己解拦截。画面静止、人还站着时
    //        （模型漏检一帧或帧龄超限）等于**假解除**，人可以不戴帽进柜操作；
    //     ② 防抖与状态混在一起：helmetNo==0 既可能是"都戴着"也可能是"没帧/没模型"，
    //        两者被同一句 `else` 处理 → fail-open。
    //   现在解除的唯一条件是"本轮明确检出合规"（helmet_state::mayClearViolation），
    //   状态机在上面那段算完就定下来了，这里只同步计数供界面显示。
    m_helmetNoStreak = (helmetNo > 0) ? (m_helmetNoStreak + 1) : 0;

    // 只有本轮推理无错误才刷新“最近成功结果”；失败不能制造健康假象。
    if (AiVision::lastInferError().isEmpty())
        m_lastRunMs = frame_watch::monotonicMs();

    m_info = QStringLiteral("%1 · %2 ms · %3 张脸%4")
                 .arg(QTime::currentTime().toString(QStringLiteral("hh:mm:ss")))
                 .arg(ms)
                 .arg(m_faces)
                 .arg(m_faces > 0 ? QStringLiteral("（最高 %1）").arg(best, 0, 'f', 2) : QString());
    // ★ G-065（2026-12-09）：推理阶段真出过错时覆盖上面那行 —— "0 张脸"不能
    //   同时代表"画面里没人"和"NPU 没跑成"，这两者排查方向完全相反。
    const QString inferErr = AiVision::lastInferError();
    if (!inferErr.isEmpty())
        m_info = QStringLiteral("%1 · 推理报错：%2")
                     .arg(QTime::currentTime().toString(QStringLiteral("hh:mm:ss")), inferErr);
    emit resultChanged();

    QVariantMap r;
    r["face"]   = faceCount > 0;
    r["faces"]  = boxes;
    r["count"]  = m_faces;
    r["score"]  = m_best;
    r["sim"]    = false;
    r["source"] = m_sourceDesc;
    r["ms"]     = ms;
    r["helmetOk"] = helmetOk;
    r["helmetNo"] = helmetNo;
    emit resultReady(r);
}

// -------------------- 后台推理（运行在 ai-infer 线程） --------------------
void InferenceTask::process(const QImage &frame, bool wantCompare)
{
    QElapsedTimer et;
    et.start();

    int faceCount = 0;
    double best = 0.0;
    QVariantList boxes;
    QList<AiVision::Face> faces;
    if (!frame.isNull()) {
        faces = AiVision::detectFaces(frame);
        for (const AiVision::Face& f : faces) {
            best = qMax(best, double(f.score));
            boxes.append(QVariantMap{{"x", f.box.x()}, {"y", f.box.y()},
                                     {"w", f.box.width()}, {"h", f.box.height()},
                                     {"score", f.score}});
        }
        faceCount = faces.size();
    }

    // 安全帽（独立模型，与人脸互不影响；没装模型就是 0，不冒充"都戴了"）
    // ★ 第二轮审计 K23（2026-12-12）：这里原来无条件调 ensureHelmet()，
    //   "人脸失败会阻断 YOLOX"的根因其实在管理器那层总闸，本层要保证的是
    //   **两个模型各自独立**：ensureHelmet 失败只影响 hOk/hNo，不影响人脸结果。
    int hOk = 0, hNo = 0;
    const bool hatReady = AiVision::ensureHelmet();
    if (!hatReady) {
        // ★ 2026-11-02：模型文件在、但 rknn_init 过不去时，这里以前静默返回，
        //   界面上只显示"戴0 未戴0"，看起来像"模型什么都没检出"，
        //   实际是模型压根没加载 —— 两者排查方向完全不同，必须说清楚。
        static bool once = false;
        if (!once) {
            once = true;
            qWarning().noquote() << "[AI] 安全帽模型不可用：" << AiVision::lastError();
        }
    } else if (!frame.isNull()) {
        // ★ G-143（2026-12-10）：类别语义统一走 AiVision::helmetIsWearing ——
        //   这里原来写 `h.cls == 0`，与 aivision 内的类别映射各写一份，换模型时
        //   两处可能不同步、安全告警静默反转。
        for (const AiVision::HelmetBox& h : AiVision::detectHelmet(frame)) {
            if (AiVision::helmetIsWearing(h.cls)) ++hOk; else ++hNo;
        }
    }

    // 1:N 比对用的特征：只对**面积最大的那张脸**出（离得最近的那个才是要认的人）。
    // 一张脸上的 SFace 约几百毫秒，所以只在 wantCompare（点了「立即检测」）时才跑。
    QVariantList embedding;
    if (wantCompare && !frame.isNull() && !faces.isEmpty()) {
        // ★ G-152（2026-12-10）：面积用 double。框是 QRectF（qreal），原实现
        //   `int a = w * h` 先做浮点乘再隐式截断成 int，和 face_service 的 double
        //   口径不一致；两张大脸面积差不到 1 px² 时会因截断判成"一样大"。
        AiVision::Face big = faces.first();
        double bigArea = big.box.width() * big.box.height();
        for (const AiVision::Face& f : faces) {
            const double a = f.box.width() * f.box.height();
            if (a > bigArea) { bigArea = a; big = f; }
        }
        const QVector<float> e = AiVision::embedFace(frame, big);
        for (float v : e) embedding.append(double(v));
    }

    emit done(faceCount, best, boxes, hOk, hNo, et.elapsed(), embedding);
}

// 界面「立即检测」：和例行检测的区别只有一条 —— **顺带做 1:N 比对**。
// 为什么只在按钮里比对：SFace 出 128 维比 YuNet 检测重得多，
// 每 5 秒跑一次会把 AI 线程占满，而调试时人只需要"点一下看结果"。
void InferenceManager::detectNow()
{
    // 界面「立即检测」：除了例行的人脸+安全帽，还额外跑一次 SFace 1:N 比对。
    // 打一条日志是为了区分两种"点了没反应"：按钮没点到 vs 点到了但算不出来。
    qInfo().noquote() << "[AI] 立即检测（含比对）请求";
    runFrame(true);
}
void InferenceManager::start()
{
    m_timer->start();
    // ★ 2026-12-10：安全帽要"时不时检测"，必须有一路常驻取帧 —— 否则 hasReusableFrame()
    //   恒假、5 秒定时器永远空转，弹层一关就彻底没数据。2 fps 够 5 秒一检（比 15 fps 省
    //   得多）；人脸弹层打开时按引用计数升到 15 fps（见 aivision.h startWarm/stopWarm）。
    // ★ 审计修复 A3：常驻预热的源也按 Face 任务源判定（DDCJ_AI_JOBS 配置的
    //   face=/dev/video0 才生效）；仍只对板载摄像头常驻，IPC 不常驻。
    const QString src = aiframe::canonicalAiSource(sourceForJob(ai_cfg::AiJob::Face));
    // ★ 只对板载摄像头常驻：IPC 源不常驻 —— 常驻等于长期多占一路解码 + 带宽/内存，
    //   视频页并发预览与录像时没有余量可用（2026-12-14 实测：相机允许多路并发，
    //   旧结论"这颗 IPC 只给两路"已否）。IPC 场景保持原行为：有帧才检测。
    if (!src.startsWith(QLatin1String("/dev/video"))) {
        qInfo() << "[安全帽] 取帧源不是板载摄像头（" << (src.isEmpty() ? QStringLiteral("默认 ipc1") : src)
                << "），不常驻取帧 —— 检测只在人脸弹层/视频页有帧时进行";
        return;
    }
    if (!AiVision::startWarm(src, 2)) {
        qInfo() << "[安全帽] 常驻取帧未启动（设备不可用）——检测只在有可复用帧时进行";
    }
}
void InferenceManager::stop()
{
    m_timer->stop();
    AiVision::stopWarm(2);   // 与 start() 的常驻 acquire 配对
}

void InferenceManager::expireHelmetViolation()
{
    // ★ 第二轮审计 K24（2026-12-12）：这里原来是"30 秒没有新检出就解除拦截"。
    //   那是**假解除**：画面里人还站着没戴帽，只要模型漏检一帧或帧龄超限
    //   （readLatestJpg 超 3 秒就返回空），30 秒后拦截自己就没了。
    //
    //   新语义：**超时不清拦截**，改为把状态降级到 Unknown。
    //     · Unknown 仍然 mustBlock（fail-closed），所以拦截不会消失；
    //     · 但界面/审计的措辞从"未戴安全帽"变成"状态未知（取不到帧）"，
    //       运维能看出"是没有新帧"，而不是"警报解除了"。
    //   唯一能清拦截的路径是 helmet_state::mayClearViolation：
    //   本轮真的检出"都戴着"。
    if (m_helmetState != helmet_state::State::Violation) return;
    const qint64 now = frame_watch::monotonicMs();
    if (now - m_helmetViolationAt <= kHelmetHoldMs) return;
    m_helmetState = helmet_state::State::Unknown;
    m_helmetNoStreak = 0;
    qWarning() << "[安全帽] 超过保持窗口仍无新检出 → 状态降为「未知」"
               << "（拦截保持，不放行；需重新检出合规才解除）";
    emit helmetStateChanged();
    emit helmetViolationChanged();
}

int InferenceManager::lastRunAgeSec() const
{
    if (m_lastRunMs <= 0) return -1;          // 一次都没跑成过
    const qint64 d = frame_watch::monotonicMs() - m_lastRunMs;
    return int(qMax<qint64>(0, d) / 1000);
}

// ============================================================
// 柜内异常（2026-12-14，Phase 1 规则版）
// ------------------------------------------------------------
// 两级检测：
//   粗筛 —— 吃"预览帧"（视频页开着时是内存拷贝，0 会话 0 额外解码），
//           形态是 32×18 网格差分，不需要高分辨率；
//   确认 —— 粗筛报异常时，后台线程冷抓一帧 **主码流 + ROI** 存成证据图。
//           主码流是"到模型前降采样次数最少"的源：小目标（老鼠/手套）的
//           细节只有它保得住；Phase 2 的模型就跑在这张确认帧上。
// 为什么不在 worker 里判"是不是老鼠"：现在没有样本、也没有模型，
//   规则版先解决"柜内多/少了东西"的发现问题，分类留给 Phase 2。
// ============================================================

namespace {

// 基线文件：data/cabinet/baseline_ch<N>.grid（文本，人可读，坏了也只是重标定）
QString cabDir()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/data/cabinet");
}

bool saveGrid(const QString& path, const QVector<float>& v, int cols, int rows,
              const QString& src)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QTextStream ts(&f);
    ts << "# cols=" << cols << " rows=" << rows << "\n";
    ts << "# src=" << src << "\n";
    ts << "# ts=" << QDateTime::currentDateTime().toString(Qt::ISODate) << "\n";
    for (int i = 0; i < v.size(); ++i) {
        ts << QString::number(double(v.at(i)), 'f', 4);
        ts << ((i % cols == cols - 1) ? QStringLiteral("\n") : QStringLiteral(" "));
    }
    return true;
}

bool loadGrid(const QString& path, QVector<float>* v, int* cols, int* rows, QString* src)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QTextStream ts(&f);
    int c = 32, r = 18;
    QString s;
    QVector<float> out;
    QString line;
    while (ts.readLineInto(&line)) {
        const QString t = line.trimmed();
        if (t.isEmpty()) continue;
        if (t.startsWith(QLatin1Char('#'))) {
            if (t.startsWith(QLatin1String("# cols="))) {
                const QStringList parts = t.mid(7).split(QLatin1Char(' '), Qt::SkipEmptyParts);
                c = parts.value(0).toInt();
                r = parts.value(1).remove(QLatin1String("rows=")).toInt();
            } else if (t.startsWith(QLatin1String("# src="))) {
                s = t.mid(6).trimmed();
            }
            continue;
        }
        for (const QString& tok : t.split(QLatin1Char(' '), Qt::SkipEmptyParts))
            out.append(tok.toFloat());
    }
    if (c <= 0 || r <= 0 || out.size() != c * r) return false;
    if (v) *v = out;
    if (cols) *cols = c;
    if (rows) *rows = r;
    if (src) *src = s;
    return true;
}

}   // namespace

CabinetTask::CabinetTask(QObject* parent) : QObject(parent)
{
    // 阈值先用默认；现场按真实柜内画面校准（Phase 1 的调参入口见 setTuning）。
    m_cfg = cabinet_watch::JudgeCfg();
}

void CabinetTask::setBaseline(int channel, const QVector<float>& values, const QString& src)
{
    QMutexLocker lk(&m_mx);
    m_base[channel] = values;
    m_baseSrc[channel] = src;
    // 新基线 = 重新开始攒连续次数（旧 streak 是相对旧基线的）
    if (m_state.contains(channel)) m_state[channel] = cabinet_watch::JudgeState();
}

void CabinetTask::clearBaseline(int channel)
{
    QMutexLocker lk(&m_mx);
    m_base.remove(channel);
    m_baseSrc.remove(channel);
    if (m_state.contains(channel)) m_state[channel] = cabinet_watch::JudgeState();
}

void CabinetTask::setCurrentSource(int channel, const QString& src)
{
    QMutexLocker lk(&m_mx);
    m_curSrc[channel] = src;
}

void CabinetTask::setAutoCalibrate(bool on)
{
    QMutexLocker lk(&m_mx);
    m_autoCal = on;
}

void CabinetTask::requestConfirm(int channel)
{
    QMutexLocker lk(&m_mx);
    m_forceConfirm[channel] = true;
}

void CabinetTask::process(int channel, const QImage& frame, const QRectF& roi,
                          const QString& coldSource, int coldW, int coldH,
                          const QRectF& coldRoi, bool allowCold, qint64 nowMs,
                          const QString& confirmPath)
{
    QElapsedTimer et;
    et.start();
    QImage img = frame;
    int cw = 0, chh = 0;
    QString confirm;

    if (img.isNull() && allowCold && !coldSource.isEmpty()) {
        // ★ 审计修复 B5：冷抓不再把 ROI 填进 CaptureSpec（videocrop 先把图裁成 ROI），
        //   否则下面 gridFromImage(img, roi) 会在 ROI 图上二次裁切，网格坐标空间
        //   与基线（预览全幅图 + quick.roi）不一致。改为冷抓全幅，再和实时路径
        //   一样只对全幅图按 roi 网格化一次。
        Q_UNUSED(coldRoi);
        ai_cfg::CaptureSpec spec;
        spec.size = QSize(coldW, coldH);
        img = AiVision::grabFrameForSource(coldSource, spec, true, nullptr);
        if (!img.isNull()) {
            cw = img.width();
            chh = img.height();
        }
    }

    if (img.isNull()) {
        emit done(channel, 0.f, 0.f, 0, 0.f, int(cabinet_watch::Verdict::Unknown),
                  false, QString(), confirm, cw, chh, et.elapsed(),
                  QStringLiteral("取帧失败（既无预览帧，冷抓也失败）"));
        return;
    }

    const cabinet_watch::Grid g = cabinet_watch::gridFromImage(img, roi);
    if (!g.isValid()) {
        emit done(channel, 0.f, 0.f, 0, 0.f, int(cabinet_watch::Verdict::Unknown),
                  false, QString(), confirm, cw, chh, et.elapsed(),
                  QStringLiteral("画面网格化失败"));
        return;
    }

    QVector<float> base;
    QString baseSrc;
    QString curSrc;
    bool autoCal = false;
    {
        QMutexLocker lk(&m_mx);
        base = m_base.value(channel);
        baseSrc = m_baseSrc.value(channel);
        curSrc = m_curSrc.value(channel);
        autoCal = m_autoCal;
    }
    if (base.size() != g.v.size()) {
        // ★ 2026-12-14：首次自动标定（默认关）。没有预览帧、只能冷抓时也能起基线，
        //   否则"柜内无人值守部署"第一次永远停在"未知"。
        if (autoCal) {
            QString path;
            if (!confirmPath.isEmpty())
                path = QFileInfo(confirmPath).absolutePath()
                       + QStringLiteral("/baseline_ch%1.grid").arg(channel);
            QString src;
            {
                QMutexLocker lk(&m_mx);
                src = m_curSrc.value(channel);
                m_base[channel] = g.v;
                m_baseSrc[channel] = src;
                m_state[channel] = cabinet_watch::JudgeState();
            }
            const bool saved = path.isEmpty()
                                   ? false
                                   : saveGrid(path, g.v, g.cols, g.rows, src);
            emit done(channel, 0.f, 0.f, 0, 0.f, int(cabinet_watch::Verdict::Ok),
                      false, QStringLiteral("已用开机首帧自动标定基线"), confirm,
                      cw, chh, et.elapsed(),
                      saved ? QString() : QStringLiteral("基线写盘失败（重启后会重新标定）"));
            return;
        }
        emit done(channel, 0.f, 0.f, 0, 0.f, int(cabinet_watch::Verdict::Unknown),
                  false, QStringLiteral("基线未标定（界面点「以当前画面为基线」）"),
                  confirm, cw, chh, et.elapsed(), QString());
        return;
    }
    if (!curSrc.isEmpty() && !baseSrc.isEmpty() && baseSrc != curSrc) {
        emit done(channel, 0.f, 0.f, 0, 0.f, int(cabinet_watch::Verdict::Unknown),
                  false, QStringLiteral("基线来自另一路源（改过码流/地址），请重新标定"),
                  confirm, cw, chh, et.elapsed(), QString());
        return;
    }

    cabinet_watch::Grid bg;
    bg.cols = g.cols;
    bg.rows = g.rows;
    bg.v = base;
    const cabinet_watch::DiffResult diff = cabinet_watch::compare(g, bg);
    cabinet_watch::JudgeState& st = m_state[channel];
    bool alarm = false;
    const cabinet_watch::Verdict v = cabinet_watch::judge(st, diff, m_cfg, nowMs, &alarm);

    // ★ 2026-12-14：确认帧只在「有基线且判定异常」或「人工点抓」时落盘。
    //   原实现在冷抓成功后就写盘 → 没标定时每 30 s 两张 ≈ 5 GB/天（板上实测踩到）。
    bool force = false;
    {
        QMutexLocker lk(&m_mx);
        force = m_forceConfirm.take(channel);
    }
    // 注意：没有基线时 v 必然是 Unknown —— 不能据此落盘，否则又回到"每 30 s 两张"
    const bool haveBaseline = (base.size() == g.v.size());
    if (!img.isNull() && !confirmPath.isEmpty()
        && (force || (haveBaseline && v != cabinet_watch::Verdict::Ok))) {
        QDir().mkpath(QFileInfo(confirmPath).absolutePath());
        if (img.save(confirmPath, "JPG", 90)) confirm = confirmPath;
    }

    emit done(channel, diff.changedRatio, diff.globalShift, diff.maxRegionCells,
              diff.maxRegionDiff, int(v), alarm, st.why, confirm, cw, chh,
              et.elapsed(), QString());
}

// ------------------------------------------------------------
// InferenceManager：任务表 / 调度 / 结果落地
// ------------------------------------------------------------
QString InferenceManager::sourceForJob(ai_cfg::AiJob job) const
{
    for (const JobRt& rt : m_jobs)
        if (rt.spec.job == job) return rt.source;
    return QString();
}

QString InferenceManager::cabBaselinePath(int channel) const
{
    return cabDir() + QStringLiteral("/baseline_ch%1.grid").arg(channel);
}

QString InferenceManager::cabConfirmPath(int channel) const
{
    return cabDir() + QStringLiteral("/last_confirm_ch%1.jpg").arg(channel);
}

void InferenceManager::buildJobs()
{
    // 只把关心的键装进 QHash（parseJobs 是纯函数，不读全局环境，方便单测）
    static const char* kKeys[] = {
        "DDCJ_AI_SOURCE", "DDCJ_AI_JOBS", "DDCJ_CABINET_SEC", "DDCJ_CABINET_MODE",
        "DDCJ_AI_CAPTURE_W", "DDCJ_AI_CAPTURE_H", "DDCJ_AI_ROI_CH1", "DDCJ_AI_ROI_CH2",
        "DDCJ_IPC1_URL", "DDCJ_IPC2_URL", "DDCJ_IPC1_SUB_URL", "DDCJ_IPC2_SUB_URL"
    };
    QHash<QString, QString> env;
    for (const char* k : kKeys) {
        const QString key = QString::fromLatin1(k);
        env.insert(key, qEnvironmentVariable(k));
    }

    QStringList problems;
    const QVector<ai_cfg::JobSpec> specs = ai_cfg::parseJobs(env, &problems);
    for (const QString& p : problems)
        qWarning().noquote() << "[AI] 任务配置有问题:" << p;

    m_jobs.clear();
    m_cabEnabled = false;
    // 首次自动标定（默认关）：柜内无人值守部署时，没有预览帧也能起基线
    const bool autoCal = qEnvironmentVariableIntValue("DDCJ_CABINET_CALIBRATE") == 1;
    if (m_cabTask) {
        QMetaObject::invokeMethod(m_cabTask, "setAutoCalibrate", Qt::QueuedConnection,
                                  Q_ARG(bool, autoCal));
    }
    if (autoCal)
        qInfo().noquote() << "[柜内] 首次自动标定已开启（DDCJ_CABINET_CALIBRATE=1）："
                             "没有基线时会用开机首帧建基线";
    for (const ai_cfg::JobSpec& s : specs) {
        JobRt rt;
        rt.spec = s;
        const QString canon = aiframe::canonicalAiSource(s.source);
        QString src = canon;

        // ipc1/ipc2 别名 → 实际 RTSP；显式 rtsp:// 或 /dev/videoN 原样用
        if (canon == QLatin1String("ipc1") || canon == QLatin1String("ipc2")) {
            const QString idx = canon.right(1);
            const QByteArray kMain = QStringLiteral("DDCJ_IPC%1_URL").arg(idx).toUtf8();
            const QByteArray kSub  = QStringLiteral("DDCJ_IPC%1_SUB_URL").arg(idx).toUtf8();
            const QString mainUrl = qEnvironmentVariable(kMain.constData()).trimmed();
            QString subUrl = qEnvironmentVariable(kSub.constData()).trimmed();
            if (subUrl.isEmpty()) subUrl = ai_cfg::substreamUrl(mainUrl);
            if (s.sub) {
                if (!subUrl.isEmpty()) {
                    src = subUrl;
                } else {
                    qWarning().noquote()
                        << QStringLiteral("[AI] 柜内任务要子码流，但推不出子码流地址（%1）"
                                          "→ 回退主码流，解码开销上升").arg(canon);
                    src = mainUrl;
                }
            } else {
                src = mainUrl;
            }
        }

        rt.source = src;
        rt.expectSrc = src;
        rt.quick = ai_cfg::parseCaptureSpec(env, ai_cfg::channelOf(s.job));
        rt.confirm = rt.quick;
        if (ai_cfg::isCabinet(s.job) && rt.confirm.size.width() <= 0) {
            // 柜内确认帧的默认规格：1280×720（有 ROI 时按 ROI 再裁）。
            // 不直接上 1920×1080 是为了先给一个"够用且稳"的默认，现场可调。
            rt.confirm.size = QSize(1280, 720);
        }
        rt.nextDueMs = 0;               // 首轮立即跑一次
        rt.busy = false;
        if (ai_cfg::isCabinet(s.job) && s.enabled) m_cabEnabled = true;
        if (ai_cfg::isCabinet(s.job) && s.enabled && m_cabTask) {
            // 让 worker 知道"当前这一路用的是哪个源"，与基线来源比对用
            QMetaObject::invokeMethod(m_cabTask, "setCurrentSource", Qt::QueuedConnection,
                                      Q_ARG(int, ai_cfg::channelOf(s.job)),
                                      Q_ARG(QString, src));
        }
        m_jobs.append(rt);
    }

    if (m_cabEnabled) {
        const QString desc = sourceForJob(ai_cfg::AiJob::CabinetCh1);
        qInfo().noquote() << "[AI] 柜内异常已启用（规则版）· 通道1源 ="
                          << (desc.isEmpty() ? QStringLiteral("(未配置)") : desc);
    } else {
        qInfo().noquote() << "[AI] 柜内异常未启用（DDCJ_AI_JOBS 里没有 cabinetN 条目）";
    }
}

void InferenceManager::loadCabinetBaselines()
{
    if (!m_cabEnabled || !m_cabTask) return;
    for (const JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        const int ch = ai_cfg::channelOf(rt.spec.job);
        QVector<float> v;
        QString src;
        if (loadGrid(cabBaselinePath(ch), &v, nullptr, nullptr, &src)) {
            QMetaObject::invokeMethod(m_cabTask, "setBaseline", Qt::QueuedConnection,
                                      Q_ARG(int, ch), Q_ARG(QVector<float>, v),
                                      Q_ARG(QString, src));
            qInfo().noquote() << "[柜内] 基线已读回: 通道" << ch << "源" << src;
        } else {
            qInfo().noquote() << "[柜内] 通道" << ch
                              << "还没有基线 —— 界面点「以当前画面为基线」";
        }
    }
}

void InferenceManager::tickCabinet(qint64 nowMs)
{
    if (!m_cabEnabled || !m_cabTask) return;
    for (JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        if (rt.busy) continue;
        if (nowMs < rt.nextDueMs) continue;

        const int ch = ai_cfg::channelOf(rt.spec.job);
        // 粗筛：优先"便宜"来源（视频页开着就是内存帧，0 会话）
        const QImage frame = AiVision::grabFrameQuickForSource(rt.source, rt.quick);
        const bool needCold = frame.isNull();

        rt.busy = true;
        rt.nextDueMs = nowMs + rt.spec.periodMs;
        QMetaObject::invokeMethod(m_cabTask, "process", Qt::QueuedConnection,
                                  Q_ARG(int, ch), Q_ARG(QImage, frame),
                                  Q_ARG(QRectF, rt.quick.roi),
                                  Q_ARG(QString, rt.source),
                                  Q_ARG(int, rt.confirm.size.width()),
                                  Q_ARG(int, rt.confirm.size.height()),
                                  Q_ARG(QRectF, rt.confirm.roi),
                                  Q_ARG(bool, needCold), Q_ARG(qint64, nowMs),
                                  Q_ARG(QString, cabConfirmPath(ch)));
    }
}

void InferenceManager::onCabinetDone(int channel, float ratio, float shift, int maxCells,
                                     float maxDiff, int verdict, bool alarmNow,
                                     const QString& why, const QString& confirmPath,
                                     int confirmW, int confirmH, qint64 costMs,
                                     const QString& err)
{
    for (JobRt& rt : m_jobs) {
        if (ai_cfg::isCabinet(rt.spec.job) && ai_cfg::channelOf(rt.spec.job) == channel)
            rt.busy = false;
    }

    CabShare& s = m_cab[channel];
    const int  prevState = s.state;
    const QString prevWhy = s.why;
    s.state = verdict;
    s.why = err.isEmpty() ? why : err;
    s.lastAtMs = frame_watch::monotonicMs();
    if (!confirmPath.isEmpty()) s.lastConfirm = confirmPath;
    ++m_cabSamples;

    m_cabState = worstCabinetState();
    QStringList bits;
    for (const JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        const int ch = ai_cfg::channelOf(rt.spec.job);
        const CabShare st = m_cab.value(ch);
        bits << QStringLiteral("通道%1 %2%3")
                    .arg(ch)
                    .arg(cabinet_watch::verdictText(cabinet_watch::Verdict(st.state)))
                    .arg(st.why.isEmpty() ? QString() : QStringLiteral("（%1）").arg(st.why));
    }
    m_cabInfo = bits.join(QStringLiteral(" · "));

    // ★ 2026-12-14：日志节流。结论没变就每 10 次采样打一条心跳，
    //   避免"没标定"这种长期状态每 30 秒刷两条、把 journal 淹掉。
    const QString sig = QStringLiteral("%1|%2").arg(verdict).arg(s.why);
    const bool changed = (prevState != s.state) || (prevWhy != s.why);
    const bool heartbeat = (m_cabSamples % 10 == 0);
    if (changed || heartbeat) {
        if (changed) m_cabLastLogged[channel] = sig;
        qInfo().noquote() << "[柜内] 通道" << channel
                          << cabinet_watch::verdictText(cabinet_watch::Verdict(verdict))
                          << QStringLiteral("占比=%1% 最大块=%2格 差值=%3 耗时=%4ms")
                                 .arg(ratio * 100.0f, 0, 'f', 2)
                                 .arg(maxCells)
                                 .arg(maxDiff, 0, 'f', 2)
                                 .arg(costMs)
                          // 只有真落盘了才报"确认帧"，否则只是冷抓尺寸（避免误以为写了盘）
                          << (!confirmPath.isEmpty()
                                  ? QStringLiteral("确认帧=%1x%2 已落盘").arg(confirmW).arg(confirmH)
                                  : (confirmW > 0
                                         ? QStringLiteral("抓帧=%1x%2（未落盘）").arg(confirmW).arg(confirmH)
                                         : QString()))
                          << (s.why.isEmpty() ? QString() : QStringLiteral("· %1").arg(s.why));
    }

    emit cabinetChanged();
    if (alarmNow) {
        const QString reason = QStringLiteral("柜内通道%1：%2")
                                   .arg(channel)
                                   .arg(s.why.isEmpty() ? QStringLiteral("检测到变化") : s.why);
        emit cabinetAbnormal(reason);
    }
}

int InferenceManager::worstCabinetState() const
{
    int worst = -1;
    for (const JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        const int ch = ai_cfg::channelOf(rt.spec.job);
        const int st = m_cab.contains(ch) ? m_cab.value(ch).state : 0;
        worst = qMax(worst, st);
    }
    if (worst < 0) return 0;
    return worst;
}

QString InferenceManager::cabinetStateText() const
{
    if (!m_cabEnabled) return QStringLiteral("未启用");
    switch (m_cabState) {
    case 2: return QStringLiteral("异常");
    case 1: return QStringLiteral("正常");
    default: break;
    }
    return QStringLiteral("未知");
}

QVariantList InferenceManager::cabinetFindings() const
{
    QVariantList out;
    for (const JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        const int ch = ai_cfg::channelOf(rt.spec.job);
        const CabShare st = m_cab.value(ch);
        QVariantMap m;
        m.insert(QStringLiteral("ch"), ch);
        m.insert(QStringLiteral("state"), st.state);
        m.insert(QStringLiteral("text"),
                 cabinet_watch::verdictText(cabinet_watch::Verdict(st.state)));
        m.insert(QStringLiteral("why"), st.why);
        m.insert(QStringLiteral("confirm"), st.lastConfirm);
        m.insert(QStringLiteral("ageSec"),
                 st.lastAtMs > 0 ? (frame_watch::monotonicMs() - st.lastAtMs) / 1000 : -1);
        out.append(m);
    }
    return out;
}

void InferenceManager::setCabinetBaseline(int channel)
{
    if (!m_cabEnabled || !m_cabTask) {
        m_cabInfo = QStringLiteral("柜内异常未启用（DDCJ_AI_JOBS 未配置 cabinet%1）")
                        .arg(channel);
        emit cabinetChanged();
        return;
    }
    // 取"柜内任务"的源；标定用预览帧（便宜）；没有预览帧就直接说清楚，不猜
    ai_cfg::JobSpec spec;
    QString src;
    ai_cfg::CaptureSpec quick;
    bool found = false;
    for (const JobRt& rt : m_jobs) {
        if (ai_cfg::isCabinet(rt.spec.job) && ai_cfg::channelOf(rt.spec.job) == channel
            && rt.spec.enabled) {
            spec = rt.spec;
            src = rt.source;
            quick = rt.quick;
            found = true;
            break;
        }
    }
    if (!found) {
        m_cabInfo = QStringLiteral("通道%1 没有启用柜内任务").arg(channel);
        emit cabinetChanged();
        return;
    }

    const QImage img = AiVision::grabFrameQuickForSource(src, quick);
    if (img.isNull()) {
        m_cabInfo = QStringLiteral("标定失败：通道%1 没有可用画面（打开视频页或等相机出帧）")
                        .arg(channel);
        emit cabinetChanged();
        return;
    }
    const cabinet_watch::Grid g = cabinet_watch::gridFromImage(img, quick.roi);
    if (!g.isValid()) {
        m_cabInfo = QStringLiteral("标定失败：通道%1 画面网格化失败").arg(channel);
        emit cabinetChanged();
        return;
    }
    if (!saveGrid(cabBaselinePath(channel), g.v, g.cols, g.rows, src)) {
        m_cabInfo = QStringLiteral("标定失败：基线写盘失败（盘只读/空间不足？）");
        emit cabinetChanged();
        return;
    }
    QMetaObject::invokeMethod(m_cabTask, "setBaseline", Qt::QueuedConnection,
                              Q_ARG(int, channel), Q_ARG(QVector<float>, g.v),
                              Q_ARG(QString, src));
    CabShare& s = m_cab[channel];
    s.state = 1;                     // 刚标定完 = 与基线一致
    s.why.clear();
    m_cabState = worstCabinetState();
    m_cabInfo = QStringLiteral("通道%1 基线已标定（%2×%3 画面）")
                    .arg(channel).arg(img.width()).arg(img.height());
    qInfo().noquote() << "[柜内] 基线已标定: 通道" << channel << "源" << src
                      << "画面" << img.width() << "x" << img.height();
    emit cabinetChanged();
}

void InferenceManager::grabConfirmNow(int channel)
{
    if (!m_cabEnabled || !m_cabTask) return;
    for (JobRt& rt : m_jobs) {
        if (!ai_cfg::isCabinet(rt.spec.job) || !rt.spec.enabled) continue;
        if (ai_cfg::channelOf(rt.spec.job) != channel) continue;
        rt.busy = true;
        rt.nextDueMs = frame_watch::monotonicMs() + rt.spec.periodMs;
        // 让 worker 知道"这次是人工点抓"，必须落盘
        QMetaObject::invokeMethod(m_cabTask, "requestConfirm", Qt::QueuedConnection,
                                  Q_ARG(int, channel));
        // 强制走冷抓（allowCold=true）→ 后台线程抓 1080p ROI 并落盘证据图
        QMetaObject::invokeMethod(m_cabTask, "process", Qt::QueuedConnection,
                                  Q_ARG(int, channel), Q_ARG(QImage, QImage()),
                                  Q_ARG(QRectF, rt.quick.roi), Q_ARG(QString, rt.source),
                                  Q_ARG(int, rt.confirm.size.width()),
                                  Q_ARG(int, rt.confirm.size.height()),
                                  Q_ARG(QRectF, rt.confirm.roi), Q_ARG(bool, true),
                                  Q_ARG(qint64, frame_watch::monotonicMs()),
                                  Q_ARG(QString, cabConfirmPath(channel)));
        return;
    }
}

void InferenceManager::reloadCabinetConfig()
{
    buildJobs();
    loadCabinetBaselines();
    m_cabState = worstCabinetState();
    emit cabinetChanged();
}
