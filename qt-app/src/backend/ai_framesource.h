#ifndef AI_FRAMESOURCE_H
#define AI_FRAMESOURCE_H

// ============================================================
// G-037（2026-12-10，阶段二）：aivision 的「帧源 / 预热流」编译单元
//
// 从 aivision.cpp 迁出的职责：
//   · 来源解析（本地图片 / IPC RTSP / V4L2 设备节点、旋转口径）
//   · 冷抓一帧（gst-launch-1.0 + QProcess）
//   · 预热流（startWarm / stopWarm / 健康状态；multifilesink 最近 8 张 jpg）
//   · 取帧入口与「最近一帧」缓存（grabFrame* / lastFrame / hasReusableFrame）
//
// 对外公共入口仍由 aivision.h 的 AiVision 静态方法暴露，签名不变；
// 跨线程状态经 ai_context.h 的 aiCtx() 共享。
// 本头只声明 aivision.cpp 仍需复用的来源解析辅助（sourceDescription 用）。
// ============================================================

#include <QImage>
#include <QString>

#include "ai_source.h"

namespace aiframe {

// ★ G-146：本地图片源判定（大小写不敏感；.jpg/.jpeg/.png）
bool isLocalImagePath(const QString &src);
// 返回 RTSP 地址（ipc1/ipc2/rtsp://…）；不是 IPC 来源则返回空
QString ipcUrlForSource(const QString &src);
} // namespace aiframe

#endif // AI_FRAMESOURCE_H