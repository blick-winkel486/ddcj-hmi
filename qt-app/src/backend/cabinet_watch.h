#pragma once
// ============================================================
// 柜内异常粗筛（纯逻辑，可单测；依赖 QtGui 只为读图）
// ------------------------------------------------------------
// 为什么先做规则、不做模型：老板要的是「柜内出现不该有的东西」（老鼠、
//   手套、杂物…）—— 这是**开放类别**，训不完；而且现在一张真实柜内异物
//   样本都没有。基线差分能覆盖"没预料到的东西"，零样本成本，先把功能跑起来。
//   Phase 2 再用 YOLOX 补"这是什么"。
//
// 做法：柜内画面基本静止 → 把画面按 ROI 缩成 32×18 的灰度网格，
//   与"标定基线"逐格比较：
//     · 大面积变化（changedRatio 高）→ 光照/机位/大物件
//     · 局部强烈变化（连通块 ≥2 格且差值大）→ 小物件（老鼠/手套/工具）
//   再叠防抖（连续 N 次）、迟滞（回落要更严）、冷却（5 分钟内不重复告警），
//   压住"每 30 秒报一次"的骚扰。
//
// ★ 阈值是**可调参数**，默认值只是起点：真实柜内的门缝漏光、灰尘、反光
//   都要靠现场标定校准。别把默认值当产品结论。
// ============================================================

#include <QImage>
#include <QPair>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QtGlobal>
#include <algorithm>
#include <cmath>

namespace cabinet_watch {

// ------------------------------------------------------------
// 网格：ROI 内 cols×rows 个格子的平均灰度，归一化到 0~1
// ------------------------------------------------------------
struct Grid {
    int cols = 32;
    int rows = 18;
    QVector<float> v;         // size = cols*rows

    bool isValid() const { return cols > 0 && rows > 0 && v.size() == cols * rows; }
    float at(int c, int r) const { return v.at(r * cols + c); }
};

// 按归一化 ROI 裁切 → 转灰度 → 缩放到 cols×rows（面积平均，SmoothTransformation）
inline Grid gridFromImage(const QImage& img, const QRectF& roiNorm,
                          int cols = 32, int rows = 18)
{
    Grid g;
    g.cols = cols;
    g.rows = rows;
    QVector<float> out(cols * rows, 0.0f);
    if (img.isNull() || cols <= 0 || rows <= 0) return g;

    QRect r = img.rect();
    if (roiNorm.isValid() && roiNorm.width() > 0.0 && roiNorm.height() > 0.0) {
        const QRect want(qRound(roiNorm.x() * img.width()),
                         qRound(roiNorm.y() * img.height()),
                         qRound(roiNorm.width() * img.width()),
                         qRound(roiNorm.height() * img.height()));
        const QRect hit = want.intersected(img.rect());
        if (!hit.isEmpty()) r = hit;
    }

    const QImage gray = img.copy(r).convertToFormat(QImage::Format_Grayscale8)
                                  .scaled(cols, rows, Qt::IgnoreAspectRatio,
                                          Qt::SmoothTransformation);
    if (gray.isNull()) return g;
    const QImage g8 = gray.format() == QImage::Format_Grayscale8
                          ? gray : gray.convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < rows && y < g8.height(); ++y) {
        const uchar* line = g8.constScanLine(y);
        for (int x = 0; x < cols && x < g8.width(); ++x)
            out[y * cols + x] = float(line[x]) / 255.0f;
    }
    g.v = out;
    return g;
}

// ------------------------------------------------------------
// 差分结果
// ------------------------------------------------------------
struct DiffResult {
    float changedRatio = 0.0f;      // 变化格子占比
    float globalShift  = 0.0f;      // 全图平均亮度差（判补光切换）
    int   maxRegionCells = 0;       // 最大连通块格子数
    float maxRegionDiff  = 0.0f;    // 最大连通块的平均绝对差
    QVector<QRectF> regions;        // 变化连通块的包围盒（归一化，最多 12 个）
};

namespace detail {

inline QVector<QVector<int>> components(const QVector<char>& mask, int cols, int rows)
{
    QVector<QVector<int>> out;
    QVector<char> seen(mask.size(), 0);
    for (int i = 0; i < mask.size(); ++i) {
        if (!mask.at(i) || seen.at(i)) continue;
        QVector<int> comp;
        QVector<int> stack{i};
        seen[i] = 1;
        while (!stack.isEmpty()) {
            const int cur = stack.takeLast();
            comp.append(cur);
            const int c = cur % cols, r = cur / cols;
            const int nb[4][2] = {{c - 1, r}, {c + 1, r}, {c, r - 1}, {c, r + 1}};
            for (const auto& n : nb) {
                if (n[0] < 0 || n[0] >= cols || n[1] < 0 || n[1] >= rows) continue;
                const int idx = n[1] * cols + n[0];
                if (mask.at(idx) && !seen.at(idx)) { seen[idx] = 1; stack.append(idx); }
            }
        }
        out.append(comp);
    }
    return out;
}

} // namespace detail

// 逐格比较；cellThresh 之下算"没变"
inline DiffResult compare(const Grid& cur, const Grid& base,
                          float cellThresh = 0.12f)
{
    DiffResult d;
    if (!cur.isValid() || !base.isValid() || cur.cols != base.cols || cur.rows != base.rows)
        return d;

    const int total = cur.cols * cur.rows;
    QVector<char> mask(total, 0);
    QVector<float> cellDiff(total, 0.0f);
    double sumCur = 0.0, sumBase = 0.0;
    int changed = 0;

    for (int i = 0; i < total; ++i) {
        const float a = cur.v.at(i);
        const float b = base.v.at(i);
        sumCur += a;
        sumBase += b;
        const float diff = std::fabs(a - b);
        cellDiff[i] = diff;
        if (diff > cellThresh) { mask[i] = 1; ++changed; }
    }
    d.changedRatio = float(changed) / float(total);
    d.globalShift = float(std::fabs(sumCur - sumBase) / double(total));

    QVector<QPair<int, QRectF>> boxes;   // (面积, 包围盒)
    for (const QVector<int>& comp : detail::components(mask, cur.cols, cur.rows)) {
        if (comp.isEmpty()) continue;
        int minC = cur.cols, maxC = -1, minR = cur.rows, maxR = -1;
        double sum = 0.0;
        for (int idx : comp) {
            const int c = idx % cur.cols, r = idx / cur.cols;
            minC = qMin(minC, c); maxC = qMax(maxC, c);
            minR = qMin(minR, r); maxR = qMax(maxR, r);
            sum += cellDiff.at(idx);
        }
        const int cells = comp.size();
        const float meanDiff = float(sum / double(cells));
        if (cells > d.maxRegionCells
            || (cells == d.maxRegionCells && meanDiff > d.maxRegionDiff)) {
            d.maxRegionCells = cells;
            d.maxRegionDiff  = meanDiff;
        }
        const QRectF box(double(minC) / cur.cols, double(minR) / cur.rows,
                         1.0 / cur.cols, 1.0 / cur.rows);
        const QRectF wide(double(minC) / cur.cols, double(minR) / cur.rows,
                          double(maxC - minC + 1) / cur.cols,
                          double(maxR - minR + 1) / cur.rows);
        Q_UNUSED(box);
        boxes.append({cells, wide});
    }

    // 面积大的排前面（给界面画框用），最多 12 个
    std::sort(boxes.begin(), boxes.end(),
              [](const QPair<int, QRectF>& a, const QPair<int, QRectF>& b) {
                  return a.first > b.first;
              });
    for (int i = 0; i < boxes.size() && i < 12; ++i)
        d.regions.append(boxes.at(i).second);
    return d;
}

// ------------------------------------------------------------
// 判定：Unknown（不知道）/ Ok（与基线一致）/ Abnormal（有变化）
// ------------------------------------------------------------
enum class Verdict { Unknown = 0, Ok = 1, Abnormal = 2 };

inline QString verdictText(Verdict v)
{
    switch (v) {
    case Verdict::Ok:       return QStringLiteral("正常");
    case Verdict::Abnormal: return QStringLiteral("异常");
    case Verdict::Unknown:  break;
    }
    return QStringLiteral("未知");
}

struct JudgeCfg {
    float enterRatio     = 0.06f;   // 大面积变化阈值（光照/大物件）
    float exitRatio      = 0.03f;   // 回落到此值以下才算恢复
    float shiftMax       = 0.15f;   // 全图亮度差超此值 → 判"光照变化"
    int   streakNeed     = 2;       // 连续 N 次才报异常（防抖）
    int   clearNeed      = 3;       // 连续 N 次平静才恢复
    float strongCell     = 0.22f;   // 单格强变化阈值（小目标）
    int   minRegionCells = 2;       // 连通块至少几格才认（压住孤立噪声）
    qint64 cooldownMs    = 300000;  // 同一异常 5 分钟内不重复上报告警
};

struct JudgeState {
    int     streak      = 0;
    int     clearStreak = 0;
    qint64  lastAlarmMs = 0;        // 上次"需要上报"的时刻（单调毫秒）
    Verdict v           = Verdict::Unknown;
    QString why;                    // 给界面/日志的原因（未知态尤其重要）
};

// 返回本轮判定；alarmNow 非空时写出"这一刻是否该上报告警"（上升沿或冷却到期）
inline Verdict judge(JudgeState& s, const DiffResult& d, const JudgeCfg& c,
                     qint64 nowMs, bool* alarmNow = nullptr)
{
    if (alarmNow) *alarmNow = false;

    // ① 补光/曝光整体变化：不能当成异常（否则每天开灯都报一次）
    if (d.globalShift > c.shiftMax) {
        s.streak = 0;
        s.clearStreak = 0;
        s.v = Verdict::Unknown;
        s.why = QStringLiteral("画面整体亮度变化（补光/曝光）");
        return s.v;
    }

    const bool bigArea = d.changedRatio > c.enterRatio;
    const bool strongSpot = d.maxRegionCells >= c.minRegionCells
                            && d.maxRegionDiff > c.strongCell;

    if (bigArea || strongSpot) {
        ++s.streak;
        s.clearStreak = 0;
        if (s.streak >= c.streakNeed) {
            const bool wasBad = (s.v == Verdict::Abnormal);
            s.v = Verdict::Abnormal;
            s.why = bigArea
                        ? QStringLiteral("大面积变化（占比 %1%）")
                              .arg(d.changedRatio * 100.0f, 0, 'f', 1)
                        : QStringLiteral("局部异物（%1 格，差值 %2）")
                              .arg(d.maxRegionCells)
                              .arg(d.maxRegionDiff, 0, 'f', 2);
            const bool cooldownOver = (s.lastAlarmMs == 0)
                                      || (nowMs - s.lastAlarmMs >= c.cooldownMs);
            if (!wasBad || cooldownOver) {
                s.lastAlarmMs = nowMs;
                if (alarmNow) *alarmNow = true;
            }
        } else {
            // 攒连续次数期间也要说清"正在确认"，否则界面只显示"未知"，运维不知道在等什么
            s.why = QStringLiteral("检测到变化，累计确认（%1/%2）")
                        .arg(s.streak).arg(c.streakNeed);
        }
        return s.v;
    }

    if (d.changedRatio < c.exitRatio) {
        // 恢复要"连续平静"达到 clearNeed 次：异常态更严，避免抖一下就报"已恢复"，
        // 正常态也一样——刚开机画面还没稳定时不该立刻判"正常"。
        ++s.clearStreak;
        s.streak = 0;
        if (s.clearStreak >= c.clearNeed) {
            s.v = Verdict::Ok;
            s.why.clear();
        } else {
            s.why = QStringLiteral("画面平静，累计确认（%1/%2）")
                        .arg(s.clearStreak).arg(c.clearNeed);
        }
        return s.v;
    }

    // 中间带：保持原判，两个计数都清零（要重新攒连续次数）
    s.streak = 0;
    s.clearStreak = 0;
    return s.v;
}

} // namespace cabinet_watch
