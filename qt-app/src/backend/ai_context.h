#ifndef AI_CONTEXT_H
#define AI_CONTEXT_H

// ============================================================
// G-037（2026-12-10，阶段一）：aivision 的跨线程可变状态上下文
//
// 原来散在 aivision.cpp 顶部的几组全局可变状态统一收进 AiContext：
//   · g_stateMx / g_aiErr / g_lastInferErr  → m_stateMx / m_aiErr / m_lastInferErr
//   · g_warm / g_warmDir / g_warmSrc /
//     g_warmActive / g_warmWant /
//     g_warmRestartDelayMs                  → m_warm* 
//   · g_frameMx / g_lastFrame               → m_frameMx / m_lastFrame
//
// aiCtx() 返回进程内唯一实例（函数内静态，C++11 起构造线程安全）。
// 线程归属与锁纪律**完全不变**（2026-11-02 定、G-002 加固）：
//   · m_stateMx 保护 m_aiErr / m_lastInferErr 与全部 m_warm* ——
//     grabFrame 后台线程、startWarm/stopWarm 主线程、ensure*/lastError 两边都碰；
//   · m_frameMx 只保护 m_lastFrame（认证弹层"最近一帧"）。
// 命名约定：后缀 Locked 的内部函数调用时假定 m_stateMx 已持有。
//
// ★ 析构不 delete m_warm：QProcess 一直由事件循环 deleteLater 回收；
//   进程退出时与旧的 static 指针一样不主动清理（行为不变）。
// ============================================================

#include <QImage>
#include <QMutex>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include "warm_refs.h"   // ★ K22：WarmRef 与引用判据

class QProcess;

struct AiContext {
    QMutex  m_stateMx;
    QString m_aiErr;           // 最近一次失败原因（ensure* / detectFaces 写，界面读）
    QString m_lastInferErr;    // 上次 detectFaces 推理阶段失败原因（空 = 上次推理正常）

    // 预热抓帧：一路低频 gst 进程（写 jpg 到 m_warmDir），后台线程只看 m_warmActive，
    // 不跨线程碰 QProcess（非线程安全）。
    QProcess *m_warm = nullptr;
    QString   m_warmDir;
    QString   m_warmSrc;
    bool      m_warmActive = false;
    int       m_warmRestartDelayMs = 2000;   // 异常退出后的退避（2s→4s→…最大 30s）
    bool      m_warmWant = false;            // "仍然想开预热"的意图位
    // ★ 2026-12-10：引用计数 + 帧率档位。安全帽要常驻取帧（2 fps 够它 5 秒一检），
    //   人脸弹层要流畅预览（15 fps）；同一颗摄像头只能开一路 v4l2src，所以按持有者
    //   计数、帧率取所有持有者的最大值，计数归零才真正停管道。
    //
    // ★ 第二轮审计 K22（2026-12-12）：引用**不能**按帧率数值当身份。
    //   原实现 `m_warmFpsRefs.append(fps)` + `indexOf(fps)`：人脸弹层按 8 fps 获取、
    //   关闭时按默认参数 stopWarm(15) 释放 → indexOf(15) 找不到 8 → 那份引用永久残留，
    //   弹层反复开关会无限累积，安全帽的 2 fps 也就永远降不下来（设备/CPU 一直被占）。
    //   现在每条引用是一个**带句柄的记录**：持有者拿到 handle，释放只认 handle；
    //   帧率只用来算"当前该跑多少 fps"，不再承担身份。
    //   判据本体在 warm_refs.h（纯逻辑、可单测），这里只存状态。
    using WarmRef = warm_refs::Ref;
    QVector<WarmRef> m_warmRefs;
    quint64          m_warmNextHandle = 1;
    int              m_warmFps = 0;              // 当前管道实际帧率（0 = 未启动）

    // ★ 2026-12-14：MIPI 预热流改为**进程内 appsink**（不再落 JPEG、不再读回）。
    //   原路径把帧写成 jpg 再由 GUI 线程读回解码，代价有两笔：
    //     · multifilesink **每写一帧漏一个 fd**（板上实测 8 fps ≈ 8 个/秒，27 秒涨 241 个），
    //       进程默认上限 1024 → 约 2 分钟就 EMFILE 崩溃重启，取景周期性卡死；
    //     · 多一次 JPEG 编码 + 一次解码。
    //   进程内以后两者一起消失。这里只存"最新一帧 + 它的单调时刻"，
    //   读写都持 m_stateMx（沿用既有锁纪律，streaming 线程写、GUI/AI 线程读）。
    QImage   m_warmFrame;
    qint64   m_warmFrameAt = 0;                  // 该帧的单调毫秒；0 = 还没有帧

    QMutex m_frameMx;
    QImage m_lastFrame;        // 最近一次真正取到的画面（认证弹层显示）
};

AiContext &aiCtx();

#endif // AI_CONTEXT_H
