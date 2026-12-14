#include "ai_geom.h"

#include <algorithm>
#include <cmath>

namespace aigeom {

// ★ 2026-12-09 / 审计 G-062：相似变换（4 自由度）最小二乘**闭式解**。
//   等价 Umeyama 对齐在 2D、等权重、禁止反射的特例 —— 不需要 SVD：
//   把 dst = s·R·src + t 展开成 M = [[a,-b,tx],[b,a,ty]]（a=s·cosθ, b=s·sinθ），
//   先中心化，再对 [a b] 解二维正规方程：
//     a = Σ(dx·du + dy·dv) / Σ(dx²+dy²)
//     b = Σ(dx·dv - dy·du) / Σ(dx²+dy²)
//   det(M) = a²+b² ≥ 0 恒成立，所以结构上不可能产生反射（镜像姿态不会被
//   强行"翻回来"用来拟合，只能靠 180° 旋转近似 —— 与 OpenCV Partial2D 一致）。
//   注意：共线点集在相似变换下**可解**（不同于 6 参全仿射），只有源点全部
//   重合（方差 0，尺度不可估）才返回 false。
bool estimateAffine2D(const std::vector<QPointF> &src,
                      const std::vector<QPointF> &dst, float M[6])
{
    const int n = int(src.size());
    if (n < 2 || dst.size() < size_t(n)) return false;
    double mx = 0, my = 0, mu = 0, mv = 0;
    for (int i = 0; i < n; ++i) {
        mx += src[i].x(); my += src[i].y();
        mu += dst[i].x(); mv += dst[i].y();
    }
    mx /= n; my /= n; mu /= n; mv /= n;
    double denom = 0, numA = 0, numB = 0;
    for (int i = 0; i < n; ++i) {
        const double dx = src[i].x() - mx, dy = src[i].y() - my;
        const double du = dst[i].x() - mu, dv = dst[i].y() - mv;
        denom += dx * dx + dy * dy;
        numA  += dx * du + dy * dv;
        numB  += dx * dv - dy * du;
    }
    if (denom < 1e-12) return false;      // 源点全部重合：无尺度可估
    const double a = numA / denom, b = numB / denom;
    M[0] = float(a);
    M[1] = float(-b);
    M[2] = float(mu - (a * mx - b * my));
    M[3] = float(b);
    M[4] = float(a);
    M[5] = float(mv - (b * mx + a * my));
    return true;
}

// 6 参全仿射最小二乘（G-062 之前的默认实现，现仅保留作 A/B 对照，见头文件注释）。
bool estimateAffine2DFull(const std::vector<QPointF> &src,
                          const std::vector<QPointF> &dst, float M[6])
{
    const int n = int(src.size());
    if (n < 3 || dst.size() < size_t(n)) return false;
    // 构造正规方程 A^T A x = A^T b，x = [a,b,tx, c,d,ty]
    // 仿射：dst.x = a*src.x + b*src.y + tx ; dst.y = c*src.x + d*src.y + ty
    double ATA[6][6] = {{0}}; double ATb[6] = {0};
    for (int i = 0; i < n; ++i) {
        const double x = src[i].x(), y = src[i].y();
        const double u = dst[i].x(), v = dst[i].y();
        const double row[6] = {x, y, 1, 0, 0, 0};
        const double row2[6] = {0, 0, 0, x, y, 1};
        for (int p = 0; p < 6; ++p) {
            ATb[p] += row[p] * u + row2[p] * v;
            for (int q = 0; q < 6; ++q)
                ATA[p][q] += row[p] * row[q] + row2[p] * row2[q];
        }
    }
    // 高斯消元解 6×6
    double A[6][7];
    for (int i = 0; i < 6; ++i) { for (int j = 0; j < 6; ++j) A[i][j] = ATA[i][j]; A[i][6] = ATb[i]; }
    for (int c = 0; c < 6; ++c) {
        int piv = c;
        for (int r = c + 1; r < 6; ++r) if (fabs(A[r][c]) > fabs(A[piv][c])) piv = r;
        if (fabs(A[piv][c]) < 1e-9) return false;
        if (piv != c) for (int j = 0; j < 7; ++j) std::swap(A[c][j], A[piv][j]);
        const double d = A[c][c];
        for (int j = c; j < 7; ++j) A[c][j] /= d;
        for (int r = 0; r < 6; ++r) if (r != c) {
            const double f = A[r][c];
            for (int j = c; j < 7; ++j) A[r][j] -= f * A[c][j];
        }
    }
    for (int i = 0; i < 6; ++i) M[i] = float(A[i][6]);
    return true;
}

// 用逆矩阵做最近邻采样：把 W×H 的目标图从原图 BGR 里取像素（无 cv::warpAffine）。
// ★ G-068（2026-12-09）：src 若已是 BGR888 就**不重复转换** —— 调用方（embedFace）
//   复用检测阶段产出的同帧底图，一次 convertToFormat 都不做。
//
// ★ G-151（2026-12-10）——**采样方式暂不改，只记录待定结论**：
//   这里是"取最近点"（floor(x+0.5)），而 PC 验证管线的 cv2.warpAffine 默认是
//   双线性（INTER_LINEAR）。两者在 112×112 对齐图上的差异是"半个像素级的灰度过渡"，
//   SFace 余弦相似度的差异通常在千分位——属精度余量问题，不是错误。
//   为什么不盲改：① 3 次/帧的 112×112×3 双线性会让录入/比对路径多一截 CPU；
//   ② 改采样等于同时改"阈值标定所依据的特征分布"，128 维特征与 0.363 阈值是在现有
//      管线（最近邻）上标定的，未经 A/B 就换等于悄悄漂移阈值。
//   决定流程：用同一批样张各跑一遍（最近邻 vs 双线性），看同人/异人相似度分布是否
//   分离度提升 ≥ 统计显著，再决定升级；数据见真机待验项（审计报告 G-151）。
void warpAffineBgr(const QImage &src, const float M[6],
                   std::vector<unsigned char> &out, int W, int H)
{
    // ★ G-069（2026-12-09）：输出缓冲按容量复用 —— 尺寸不变时只清零，不重新分配
//   （调用方传入线程级缓冲；越界填 0 的语义保持不变）。
    const size_t need = size_t(W) * H * 3;
    if (out.size() != need) out.assign(need, 0);
    else std::fill(out.begin(), out.end(), 0);
    const QImage bgr = (src.format() == QImage::Format_BGR888)
                           ? src
                           : src.convertToFormat(QImage::Format_BGR888);
    // 逆矩阵：dst → src
    const double a = M[0], b = M[1], tx = M[2];
    const double c = M[3], d = M[4], ty = M[5];
    const double det = a * d - b * c;
    if (fabs(det) < 1e-9) return;
    const double ia =  d / det, ib = -b / det, itx = (b * ty - d * tx) / det;
    const double ic = -c / det, id =  a / det, ity = (c * tx - a * ty) / det;
    const int sw = bgr.width(), sh = bgr.height();
    for (int y = 0; y < H; ++y) {
        uchar *o = out.data() + size_t(y) * W * 3;
        for (int x = 0; x < W; ++x) {
            const double sx = ia * x + ib * y + itx;
            const double sy = ic * x + id * y + ity;
            const int xi = int(std::floor(sx + 0.5));
            const int yi = int(std::floor(sy + 0.5));
            if (xi >= 0 && xi < sw && yi >= 0 && yi < sh) {
                const uchar *srow = bgr.constScanLine(yi);
                o[x * 3 + 0] = srow[xi * 3 + 0];
                o[x * 3 + 1] = srow[xi * 3 + 1];
                o[x * 3 + 2] = srow[xi * 3 + 2];
            }
        }
    }
}

}   // namespace aigeom