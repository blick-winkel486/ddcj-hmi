#pragma once
// K25：RKNN 输出布局的纯判据。不包含 RKNN/Qt，测试可在无 NPU 环境执行。
// 所有字节数均由调用方按**实际 RKNN 输出缓冲**验证，缺失/畸形输出不得解码。
#include <cstddef>
#include <cstdint>
#include <limits>

namespace ai_tensor {

inline bool checkedMul(std::size_t a, std::size_t b, std::size_t &out)
{
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) return false;
    out = a * b;
    return true;
}

inline std::size_t gridCount(int grid)
{
    if (grid <= 0 || grid > 65536) return 0;
    const std::size_t n = std::size_t(grid);
    if (n > std::numeric_limits<std::size_t>::max() / n) return 0;
    return n * n;
}

struct Dims {
    std::uint32_t count = 0;
    std::uint32_t value[8] = {};
};

// RKNN 不同版本/导出器可能带 batch 维，也可能只有网格三维。只接受无 batch、
// 或 batch=1 的两种等价形式；其它布局明确拒绝，不能猜。
// YuNet 导出接口：cls/obj=[1,grid,grid,1]，bbox=[1,grid,grid,4]，
// kps=[1,grid,grid,10]；也接受无 batch 的 [grid,grid,fields]。
inline bool yunetFieldDims(const Dims &dims, int expectedGrid, int fields)
{
    if (fields <= 0) return false;
    if (dims.count == 3)
        return dims.value[0] == std::uint32_t(expectedGrid)
            && dims.value[1] == std::uint32_t(expectedGrid)
            && dims.value[2] == std::uint32_t(fields);
    if (dims.count == 4)
        return dims.value[0] == 1
            && dims.value[1] == std::uint32_t(expectedGrid)
            && dims.value[2] == std::uint32_t(expectedGrid)
            && dims.value[3] == std::uint32_t(fields);
    return false;
}

// queryOk 必须来自实际 rknn_query 返回值。旧码忽略返回值后直接读 a.name，
// 因而必须参与放行判据，不能仅靠 names/bytes 推断。
inline bool validLayout(bool queryOk, bool dimsOk, bool bytesOk)
{
    return queryOk && dimsOk && bytesOk;
}

// YuNet 每个必需输出：cls/obj=grid² 个 float，bbox=grid²×4，kps=grid²×10。
// kps 是必需项：缺它不能以全零关键点进入 SFace。
inline bool yunetBytes(std::size_t actualBytes, std::size_t elements,
                       std::size_t floatBytes = sizeof(float))
{
    if (floatBytes == 0 || elements == 0) return false;
    return elements <= actualBytes / floatBytes;
}

// YOLOX-nano 实际接口：[1, 3549, 7]，允许多余尾部字节，但绝不按 size 推导锚点数。
inline bool yoloxDims(const Dims &dims)
{
    return dims.count == 3 && dims.value[0] == 1 && dims.value[1] == 3549
        && dims.value[2] == 7;
}

inline bool yoloxBytes(std::size_t actualBytes, std::size_t floatBytes = sizeof(float))
{
    constexpr std::size_t kAnchors = 3549;
    constexpr std::size_t kFields = 7;
    if (floatBytes == 0) return false;
    std::size_t required = 0;
    return checkedMul(kAnchors, kFields, required)
        && checkedMul(required, floatBytes, required)
        && actualBytes >= required;
}

// SFace 实际接口必须是 1×128 的 float32 向量；只按声明布局验证，字节数另行验证。
inline bool sfaceDims(const Dims &dims)
{
    return dims.count == 1
        ? dims.value[0] == 128
        : (dims.count == 2 && dims.value[0] == 1 && dims.value[1] == 128);
}

inline bool sfaceBytes(std::size_t actualBytes, std::size_t floatBytes = sizeof(float))
{
    return floatBytes != 0 && actualBytes / floatBytes == 128;
}

} // namespace ai_tensor
