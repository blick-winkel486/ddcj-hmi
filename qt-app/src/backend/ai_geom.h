#pragma once

#include <QImage>
#include <QPointF>

#include <vector>

// AI 人脸对齐几何（纯函数，与 RKNN / Qt Quick 无关，可单测）。
// ★ 2026-12-09 G-017：从 aivision.cpp 的 static 实现原样迁出。
//   原来这两段只能靠 PC 脚本"数值看一眼"，改错不会报错；独立后每次构建回归。
namespace aigeom {

// 最小二乘解**相似变换**（4 自由度：旋转 + 等比缩放 + 平移，禁止反射）：
//   dst.x = M[0]*x + M[1]*y + M[2]
//   dst.y = M[3]*x + M[4]*y + M[5]，且 M[3]=-M[1]、M[4]=M[0]
// ★ 2026-12-09 / 审计 G-062：这里原来是 6 参数全仿射，注释却称"等价
//   cv2.estimateAffinePartial2D"（相似变换），侧脸/大表情时全仿射会把五官
//   剪切扭曲到模板位置、SFace 特征失真。现改为闭式解（Umeyama 无反射特例），
//   与 PC 端 verify 脚本/阈值标定的 4 自由度口径一致；需要 6 参全仿射的
//   对照实验请显式调 estimateAffine2DFull()。
// 返回 false：点数 < 2，或源点方差为 0（全部重合 → 无尺度可估）。
bool estimateAffine2D(const std::vector<QPointF>& src,
                      const std::vector<QPointF>& dst, float M[6]);

// 旧的 6 参数全仿射最小二乘解（高斯消元正规方程），默认对齐**不再使用**。
// 保留只为 A/B 对照（G-062 要求的"两种变换下相似度分布"实验）。
bool estimateAffine2DFull(const std::vector<QPointF>& src,
                          const std::vector<QPointF>& dst, float M[6]);

// 用 M 的逆做最近邻采样，把 src 变换到 W×H 的 BGR 输出（无 cv::warpAffine）。
// 越界像素填 0；行列式退化（|det| < 1e-9）时输出全 0。
void warpAffineBgr(const QImage& src, const float M[6],
                   std::vector<unsigned char>& out, int W, int H);

}   // namespace aigeom