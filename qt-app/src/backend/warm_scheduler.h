#pragma once
// M12：预热进程调度的纯判据。引用仍在但进程退出/设备晚到时必须重试；
// 只有引用归零才真正停止。切换帧率必须等旧进程结束后再起新进程。
#include <algorithm>
#include <QByteArray>

namespace warm_schedule {

inline bool stillWanted(int refCount) { return refCount > 0; }

inline bool canStartNow(bool processExists, bool retiringExists)
{
    return !processExists && !retiringExists;
}

inline int nextDelay(int current)
{
    return std::min(std::max(current, 2000) * 2, 30000);
}

inline bool shouldRetry(bool wanted, bool active, bool retiring)
{
    return wanted && !active && !retiring;
}

// 预热进程长开时持续消费 stdout/stderr，只保留末尾诊断，避免输出缓冲随运行时长增长。
inline QByteArray appendLogTail(QByteArray tail, const QByteArray& chunk, int cap = 4096)
{
    tail.append(chunk);
    if (cap < 0) cap = 0;
    return tail.size() > cap ? tail.right(cap) : tail;
}

} // namespace warm_schedule
