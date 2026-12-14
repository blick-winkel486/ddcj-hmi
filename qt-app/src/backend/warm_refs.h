#pragma once
// ============================================================
// 预热引用计数（纯逻辑 · 只依赖 QtCore）
// ------------------------------------------------------------
// ★ 第二轮审计 K22（2026-12-12）：从 aiframe/AiVision 抽出来，便于单测。
//
// 要解决的问题：原来引用**按帧率数值当身份**
//     m_warmFpsRefs.append(fps) / indexOf(fps) / remove(i)
// 而调用方获取与释放传的帧率不一致：
//     FaceService::warmStart() → startWarm(src, 8)
//     FaceService::warmStop()  → stopWarm()          // 默认 15
// → indexOf(15) 找不到 8，那份引用永久残留。
// 弹层反复开关 → 列表无限增长 → 帧率永远停在 8（安全帽的 2 降不下来），
// 设备与 CPU 一直被占。现场表现是"关掉人脸页后摄像头还在跑"。
//
// 设计：引用是"带句柄的记录"。帧率只参与"当前该跑多少"，不承担身份。
//    · acquire() 返回唯一句柄（永不 0；0 保留给"未持有"）
//    · release(handle) 只删自己那条；找不到 = 幂等无操作（不猜、不误删）
//    · 重复 acquire 同一帧率是**两条独立引用**（两个持有者用同一档很正常）
// ============================================================

#include <QVector>
#include <QtGlobal>

namespace warm_refs {

struct Ref {
    quint64 handle = 0;
    int     fps    = 0;
};

// 加入一条引用，返回新句柄（从 1 开始，跳过 0）。
inline quint64 acquire(QVector<Ref>& refs, quint64* nextHandle, int fps)
{
    if (nextHandle) {
        quint64 h = *nextHandle;
        if (h == 0) h = 1;
        *nextHandle = h + 1;
        if (*nextHandle == 0) *nextHandle = 1;   // 回绕时跳过 0
        refs.append(Ref{h, fps});
        return h;
    }
    // 没有计数器也照常工作（退化路径，正常调用方都会传）
    refs.append(Ref{1, fps});
    return 1;
}

// 删除指定句柄那条。返回是否真的删掉了（false = 句柄不存在，幂等）。
inline bool release(QVector<Ref>& refs, quint64 handle)
{
    if (handle == 0) return false;
    for (int i = refs.size() - 1; i >= 0; --i) {
        if (refs.at(i).handle == handle) { refs.removeAt(i); return true; }
    }
    return false;
}

// 兼容旧接口的"按帧率删一条"：找不到返回 false 且**不删任何东西**。
// 调用方应据此打警告 —— 静默正是原缺陷的成因。
inline bool releaseByFps(QVector<Ref>& refs, int fps)
{
    for (int i = 0; i < refs.size(); ++i) {
        if (refs.at(i).fps == fps) { refs.removeAt(i); return true; }
    }
    return false;
}

// 当前所有持有者需要的最大帧率（空列表 → 0，表示"该停了"）。
inline int needFps(const QVector<Ref>& refs)
{
    int need = 0;
    for (const Ref& r : refs) if (r.fps > need) need = r.fps;
    return need;
}

}  // namespace warm_refs
