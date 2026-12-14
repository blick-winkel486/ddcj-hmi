// ============================================================
// 调试钩子实现（G-033：从 app_core.cpp 整体迁出，逻辑一行未改）
// ------------------------------------------------------------
// 只通过 AppCore 的公开接口（model()/subsys()/audit()/exportAudit()/maintainAudit()）
// 与各模型的公开槽操作，不需要访问私有成员。
// ============================================================

#include "debug_hooks.h"

#include "app_core.h"
#include "aivision.h"      // AiVision::selfTest()

#include <QCoreApplication>
#include <QDate>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QTimer>

#include <functional>

#ifdef Q_OS_UNIX
#  include <malloc.h>        // mallinfo2()：内存探针（DDCJ_MEM_PROBE=1 时启用）
#endif

void installDebugHooks(AppCore* core)
{
    if (!core) return;
    SwitchBoardModel* model  = core->model();
    SubsystemModel*   subsys = core->subsys();
    AuditLog*         audit  = core->audit();

    // ---- 下发闭环自检（仅当 DDCJ_SELFTEST=1 时启用）----
    // 用途：不依赖界面点击，直接走"控制槽 → 发帧 → 回执 → 回读确认"整条链路，
    //       配合模拟从站即可验证 0x05/0x06 真的发出去了。生产环境不设此变量即完全不生效。
    // ★ 为什么要它：功能设置页的「对时 / 语音 / 参数保存」都在首屏以下，
    //   而 VNC 抓屏工具注入的滚轮/拖拽事件驱动不了 Qt Quick 的 Flickable
    //   （已量测 contentHeight=1755 > 视口 868，页面本身可滚，是工具注入的问题），
    //   所以寄存器类下发只能靠这个钩子验，不能靠点按钮。
    if (qEnvironmentVariableIsSet("DDCJ_SELFTEST")) {
        qInfo() << "[自检] DDCJ_SELFTEST 已启用：线圈(复位/挂牌/摘牌) + 对时 + 语音";
        auto addTimer = [core, model](int ms, const char* what, std::function<void()> fn) {
            auto* t = new QTimer(core);
            QObject::connect(t, &QTimer::timeout, core, [model, what, fn]() {
                qInfo() << "[自检]" << what;
                // ★ G-123（2026-12-09）：自检路径同样要带认证令牌 —— 槽内门禁不认
                //   "因为是自检"的旁路；这只是把令牌显式交进去，语义与界面认证一致。
                model->setAuthContext(QStringLiteral("selftest"));
                fn();
                model->setAuthContext(QString());
            });
            t->setSingleShot(true); t->start(ms);
        };
        addTimer(6000,  "① 装置复归（线圈7）",   [model]{ model->deviceReset(); });
        addTimer(8000,  "⑥ 防连点：同栈连发两次装置复归（第二次应被拦）", [model]{
            // 两次调用之间没有事件循环，主站回执不可能已到达 →
            // 第二次必然在 m_awaitAck 里查到同目标在途，命中 Blocked 分支。
            // （用界面连点测不出来：Qt 把 400ms 内的第二次按下当双击吞掉，
            //   而主站超时只有 500ms，可用窗口太窄。）
            model->deviceReset();
            model->deviceReset();
        });
        addTimer(10000, "② 挂牌（线圈14）",      [model]{ model->setListing(true); });
        addTimer(16000, "③ 摘牌（线圈14=0）",    [model]{ model->setListing(false); });
        addTimer(22000, "④ 对时（0x000D~0x0012 六帧 0x06）", [model]{ model->syncTimeToBoard(); });
        addTimer(26000, "⑤ 语音：音量+（0x0036）", [model]{ model->voiceCommand(3); });
        // 参数保存：验证「批量配置写 + 一条汇总审计 + 未变更项跳过」
        addTimer(30000, "⑦ 参数保存（配置区批量 0x06）", [subsys]{ subsys->applySettings(); });
        // 导出：验证界面按钮背后那条路（返回路径要能拿到，且文件真的落地）
        addTimer(36000, "⑧ 导出审计 CSV", [core]{
            const QString p = core->exportAudit();
            qInfo() << "[自检] 导出结果:" << (p.isEmpty() ? QStringLiteral("失败") : p);
            // 按时间段导出（界面那个「近 7 天」下拉走的就是这条路）：
            // from 只给 yyyy-MM-dd，AuditLog 会自己补 00:00:00
            const QString from = QDate::currentDate().addDays(-7).toString("yyyy-MM-dd");
            const QString p2 = core->exportAudit(from, QString());
            qInfo() << "[自检] 近7天导出 from=" << from << "->"
                    << (p2.isEmpty() ? QStringLiteral("失败") : p2);
        });
        // 导出报表：这个按钮原来只往文件列表塞一条"18 KB"的假记录、
        // 点了什么都不发生。这一步验它现在真落盘、大小是真值。
        addTimer(37500, "⑧b 导出事件报表 CSV", [subsys]{
            const QString p = subsys->exportEvents(QStringLiteral("全部"));
            qInfo() << "[自检] 报表导出:" << (p.isEmpty() ? QStringLiteral("失败") : p)
                    << " 存在 =" << (!p.isEmpty() && QFile::exists(p))
                    << " 字节 =" << (p.isEmpty() ? 0 : QFileInfo(p).size());
        });
        // 保留策略（时间 + 体积双闸）手动跑一次，确认幂等不误删
        addTimer(39000, "⑨ 保留策略 maintain", [core, audit]{
            qInfo() << "[自检] maintain 删除条数 =" << core->maintainAudit()
                    << " 现存 =" << (audit ? audit->count() : 0);
        });
        // 体积闸专项：把上限压到 24 KB（当前库会明显超过），
        // 必须只删最老记录 + VACUUM 缩文件，且不能把表删空
        addTimer(42000, "⑩ 体积硬闸（上限压到 24KB）", [audit]{
            if (!audit) return;
            const qint64 b0 = audit->dbBytes();
            const int    n0 = audit->count();
            const int    del = audit->maintain(730, 24 * 1024);
            const QVariantMap st = audit->stats();
            qInfo() << "[自检] 体积闸: 前" << (b0 / 1024) << "KB/" << n0 << "条 → 删"
                    << del << "条 → 后" << (audit->dbBytes() / 1024) << "KB/"
                    << audit->count() << "条";
            qInfo() << "[自检] 剩余区间:" << st.value("oldest").toString()
                    << "~" << st.value("newest").toString();
        });
        // 清记录：这两步验的是 2026-10-28 用户反馈的"按了没清除"。
        // 判据两条：① 事件回读 0x0105 归 0（主板真清了）；
        //          ② 屏侧列表条数跟着变 0（界面看得见）。
        addTimer(44000, "⑪ 清除事件记录（线圈8，回读 0x0105 应变 0）", [model]{
            model->clearEventLog();
        });
        addTimer(47000, "⑫ 清除操作记录（线圈9，无回读位）", [model]{
            model->clearOperationLog();
        });
        addTimer(50000, "⑬ 屏侧记录列表剩余条数（应全为 0）", [subsys]{
            const QVariantList ev = subsys->events();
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
        addTimer(54000, "⑭ 写冲突：对时（持锁 6 帧）+ 同栈挂牌（应被事务锁拦）", [model]{
            model->syncTimeToBoard();
            model->setListing(true);   // 同栈调用，回执不可能已到 → 锁必然还在
        });
        addTimer(57000, "⑮ 锁是否已放开：摘牌（应正常下发）", [model]{
            model->setListing(false);
        });
        addTimer(60000, "⑯ 超时放行：对时后 1.2 秒再挂牌", [model]{
            model->syncTimeToBoard();
            QTimer::singleShot(1200, model, [model]{
                qInfo() << "[自检] ⑯b 挂牌（对时已过 1.2 秒，窗口内应拦 / 窗口外应放行）";
                // ★ G-123：延迟回调不在上面的 wrapper 里，令牌要单独交。
                model->setAuthContext(QStringLiteral("selftest"));
                model->setListing(true);
                model->setAuthContext(QString());
            });
        });
        // ⑰ 锁作废之后不应再走超时分支：再摘一次牌，日志里应当**只有一条** [事务] 警告。
        //    若锁只被"跨过"没被清掉，每点一次都会再打一条 —— 那说明状态没回到干净。
        addTimer(65000, "⑰ 锁作废后摘牌（[事务] 警告应仍只有一条）", [model]{
            model->setListing(false);
        });
    }

    // ---- AI 推理自检（仅当 DDCJ_AI_SELFTEST=1 时启用）----
    // 不依赖摄像头：合成图跑两轮三模型。判据是「第二轮显著快于第一轮 + 两轮
    // 结果一致」—— ctx 改成每线程常驻之后，若哪一轮把 ctx 误销毁了，第二轮
    // 要么崩、要么重新 init（耗时和第一轮持平）。没有摄像头也能跑，
    // 所以这是该路径唯一可在现场自证的验证手段。
    if (qEnvironmentVariableIsSet("DDCJ_AI_SELFTEST")) {
        QTimer::singleShot(1500, core, []() {
            qInfo().noquote() << "[AI自检]" << AiVision::selfTest();
        });
    }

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
        auto* mt = new QTimer(core);
        mt->setInterval(30000);
        QObject::connect(mt, &QTimer::timeout, core, []() {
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