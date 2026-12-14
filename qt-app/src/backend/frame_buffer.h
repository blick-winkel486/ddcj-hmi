#pragma once
// R2-A-25：GStreamer 帧拷贝范围判据。只做整数范围检查，不接触 GstBuffer。
#include <QtGlobal>

namespace frame_buffer {
struct CopyPlan {
    bool valid = false;
    int rowBytes = 0;
    int stride = 0;
    qint64 offset = 0;
};

// map.size/offset 使用 64 位，stride/行宽使用 int；所有乘法提升为 64 位防溢出。
inline CopyPlan planCopy(int width, int height, int sourceStride, int destinationStride,
                         qint64 offset, qint64 mapSize)
{
    CopyPlan plan;
    if (width <= 0 || height <= 0 || sourceStride <= 0 || destinationStride <= 0
        || offset < 0 || offset > mapSize || mapSize < 0) return plan;
    const qint64 rowBytes = qMin<qint64>(sourceStride, destinationStride);
    if (rowBytes <= 0) return plan;
    const qint64 lastRowOffset = qint64(height - 1) * sourceStride;
    if (lastRowOffset > mapSize - offset) return plan;
    if (rowBytes > mapSize - offset - lastRowOffset) return plan;
    plan.valid = true;
    plan.rowBytes = int(rowBytes);
    plan.stride = sourceStride;
    plan.offset = offset;
    return plan;
}
} // namespace frame_buffer
