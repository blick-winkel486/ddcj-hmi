// ============================================================
// AI 推理实现（人脸检测 / 安全帽 / SFace 特征）
// ============================================================

#include "inference_manager.h"
#include "aivision.h"
#include "frame_watch.h"   // K39：AI 重试/保持/自检耗时使用单调时钟

#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>
#include <QTime>
#include <QTimer>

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
    m_thread->start();

    m_timer = new QTimer(this);
    // AI 取帧会占 CPU/NPU，界面上只是"露一眼"，不需要更快。
    // ★ 2026-11-02 从 2000 改成 5000：这个定时器和 Modbus 的配置区轮询（2000 ms）
    //   周期一模一样，两轮锁在一起就每次都撞车（推理改到后台后已不至于阻塞，
    //   但"同一时刻两个任务一起抢 CPU"仍会拉长两边的时间，错开更稳）。
    m_timer->setInterval(5000);
    // runFrame 现在带参数（要不要顺带比对），不能被无参信号直连，用 lambda 转一层
    connect(m_timer, &QTimer::timeout, this, [this] { runFrame(false); });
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
    if (!AiVision::hasReusableFrame()) {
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
            const QString src = qEnvironmentVariable("DDCJ_AI_SOURCE").trimmed();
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
    const QImage frame = AiVision::grabFrameQuick();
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
    const QString src = qEnvironmentVariable("DDCJ_AI_SOURCE").trimmed();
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
