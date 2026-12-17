#pragma once
// ============================================================
// AI 配置解析（纯逻辑，可单测；只依赖 QtCore）
// ------------------------------------------------------------
// 背景（2026-12-14）：柜内异常识别要落到网口 IPC 上，而现有 AI 是
//   「一个环境变量 DDCJ_AI_SOURCE → 一个取帧源 → 一个定时器」的单源结构，
//   没法同时满足：
//     · 人脸 / 安全帽走板载 MIPI（/dev/video0）
//     · 柜内异常走 IPC（且粗筛用预览帧、确认帧用主码流 ROI）
//   所以把「哪个任务用哪个源、采样多快、取帧多大」抽到这里，做成可测的纯函数。
//
// ★ 缺省行为必须**与改造前完全一致**：不设任何新变量时，
//   face/helmet = DDCJ_AI_SOURCE（空 → ipc1），cabinet 关闭，取帧规格保持 640 宽。
//   这样现场老配置不用改，也保证回归面最小。
// ============================================================

#include <QHash>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

#include "ai_source.h"   // canonicalAiSource（任务源规范化）

namespace ai_cfg {

enum class AiJob { Face = 0, Helmet = 1, CabinetCh1 = 2, CabinetCh2 = 3 };

inline QString jobKey(AiJob j)
{
    switch (j) {
    case AiJob::Face:       return QStringLiteral("face");
    case AiJob::Helmet:     return QStringLiteral("helmet");
    case AiJob::CabinetCh1: return QStringLiteral("cabinet1");
    case AiJob::CabinetCh2: return QStringLiteral("cabinet2");
    }
    return QString();
}

inline QString jobText(AiJob j)
{
    switch (j) {
    case AiJob::Face:       return QStringLiteral("人脸");
    case AiJob::Helmet:     return QStringLiteral("安全帽");
    case AiJob::CabinetCh1: return QStringLiteral("柜内异常·通道1");
    case AiJob::CabinetCh2: return QStringLiteral("柜内异常·通道2");
    }
    return QString();
}

inline bool isCabinet(AiJob j)
{
    return j == AiJob::CabinetCh1 || j == AiJob::CabinetCh2;
}

// 通道号：人脸/安全帽无通道（0），柜内任务 1/2
inline int channelOf(AiJob j)
{
    if (j == AiJob::CabinetCh1) return 1;
    if (j == AiJob::CabinetCh2) return 2;
    return 0;
}

// ------------------------------------------------------------
// 主码流 → 子码流：只把 `_stream=0` 换成 `_stream=1`
//   返回空串表示"推不出子码流"（不含 _stream=、本来就是 1、格式不认识），
//   调用方据此回退主码流并**打警告**，绝不静默降级。
//   为什么要推导：现场 /run/ddcj-ipc.env 只有主码流地址，
//   没有子码流地址时也要能跑（柜内检测吃子码流更省解码）。
// ------------------------------------------------------------
inline QString substreamUrl(const QString& mainUrl)
{
    const QString url = mainUrl.trimmed();
    if (url.isEmpty()) return QString();
    const int at = url.indexOf(QStringLiteral("_stream="));
    if (at < 0) return QString();

    int p = at + 8;                       // 跳过 "_stream="
    QString digits;
    while (p < url.size() && url.at(p).isDigit()) {
        digits.append(url.at(p));
        ++p;
    }
    if (digits.isEmpty()) return QString();
    if (digits != QLatin1String("0")) return QString();   // 已经是子码流或其它档

    return url.left(at + 8) + QLatin1String("1") + url.mid(p);
}

// ------------------------------------------------------------
// 取帧规格：到模型前的"有效像素"由它决定
//   size = (0,0) → 保持既有行为（captureViaGst 里写死的 640 宽）
//   roi  = 归一化矩形（相对原图）；空矩形 = 全幅
//   ★ crop 必须发生在 scale 之前（先裁 ROI 再缩放），否则细节已被抹掉。
// ------------------------------------------------------------
struct CaptureSpec {
    QSize  size{0, 0};
    QRectF roi;
};

inline QRectF clampRoi(QRectF r)
{
    if (!r.isValid() || r.width() <= 0.0 || r.height() <= 0.0) return QRectF();
    if (r.left() < 0.0) { r.setWidth(r.width() + r.left()); r.setLeft(0.0); }
    if (r.top() < 0.0)  { r.setHeight(r.height() + r.top()); r.setTop(0.0); }
    if (r.right() > 1.0)  r.setRight(1.0);
    if (r.bottom() > 1.0) r.setBottom(1.0);
    if (r.width() <= 0.0 || r.height() <= 0.0) return QRectF();
    return r;
}

// 解析 "x,y,w,h"（归一化）；非法返回空矩形
inline QRectF parseRoi(const QString& text)
{
    const QStringList parts = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (parts.size() != 4) return QRectF();
    bool ok[4] = {false, false, false, false};
    const double v[4] = {parts.at(0).trimmed().toDouble(&ok[0]),
                         parts.at(1).trimmed().toDouble(&ok[1]),
                         parts.at(2).trimmed().toDouble(&ok[2]),
                         parts.at(3).trimmed().toDouble(&ok[3])};
    for (int i = 0; i < 4; ++i)
        if (!ok[i]) return QRectF();
    return clampRoi(QRectF(v[0], v[1], v[2], v[3]));
}

inline CaptureSpec parseCaptureSpec(const QHash<QString, QString>& env, int channel)
{
    CaptureSpec spec;
    bool okW = false, okH = false;
    const int w = env.value(QStringLiteral("DDCJ_AI_CAPTURE_W")).trimmed().toInt(&okW);
    const int h = env.value(QStringLiteral("DDCJ_AI_CAPTURE_H")).trimmed().toInt(&okH);
    if (okW && okH && w > 0 && h > 0)
        spec.size = QSize(w, h);
    const QString roiKey = QStringLiteral("DDCJ_AI_ROI_CH%1").arg(channel);
    spec.roi = parseRoi(env.value(roiKey));
    return spec;
}

// ------------------------------------------------------------
// 任务表
//   DDCJ_AI_JOBS="face=/dev/video0,helmet=/dev/video0,cabinet1=ipc1:sub,cabinet2=ipc2:sub"
//   · 不设该变量 → 缺省：face/helmet 取 DDCJ_AI_SOURCE，cabinet 全关（等改造前行为）
//   · 值后缀 `:sub` = 该通道走子码流（由主码流地址推导；推不出则回退主码流并告警）
//   · 非法条目：整条忽略并进 problems，不抛错、不影响其它条目
// ------------------------------------------------------------
struct JobSpec {
    AiJob   job    = AiJob::Face;
    QString source;                 // canonical 源（别名 ipc1/ipc2 / rtsp:// / /dev/videoN）
    bool    sub    = false;         // 是否走子码流
    int     periodMs = 5000;        // 采样周期
    bool    enabled  = false;
};

// "ipc1:sub" → (*base="ipc1", return true)
inline bool stripSubSuffix(QString* text)
{
    QString s = text->trimmed();
    if (!s.endsWith(QLatin1String(":sub"), Qt::CaseInsensitive)) return false;
    s.chop(4);
    *text = s.trimmed();
    return true;
}

// 缺省任务表：与改造前一致
inline QVector<JobSpec> defaultJobs(const QHash<QString, QString>& env)
{
    // 注意：空来源的规范化交给调用方（aiframe::canonicalAiSource），这里只搬字符串
    const QString src = env.value(QStringLiteral("DDCJ_AI_SOURCE"));
    QVector<JobSpec> out;
    out.append(JobSpec{AiJob::Face,   src, false, 5000, true});
    out.append(JobSpec{AiJob::Helmet, src, false, 5000, true});
    out.append(JobSpec{AiJob::CabinetCh1, QString(), false, 30000, false});
    out.append(JobSpec{AiJob::CabinetCh2, QString(), false, 30000, false});
    return out;
}

inline QVector<JobSpec> parseJobs(const QHash<QString, QString>& env, QStringList* problems = nullptr)
{
    auto note = [problems](const QString& s) {
        if (problems) problems->append(s);
    };

    const QString raw = env.value(QStringLiteral("DDCJ_AI_JOBS")).trimmed();
    if (raw.isEmpty()) return defaultJobs(env);

    // 柜内采样周期（全局，缺省 30 s；<5 s 夹到 5 s）
    int cabinetSec = env.value(QStringLiteral("DDCJ_CABINET_SEC")).trimmed().toInt();
    if (cabinetSec <= 0) cabinetSec = 30;
    if (cabinetSec < 5)  cabinetSec = 5;

    QVector<JobSpec> out = defaultJobs(env);
    for (JobSpec& j : out) {
        if (isCabinet(j.job)) j.periodMs = cabinetSec * 1000;
        j.enabled = false;                 // 显式配置时，先全关再按配置打开
    }

    const QStringList items = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& item : items) {
        const int eq = item.indexOf(QLatin1Char('='));
        if (eq <= 0) { note(QStringLiteral("条目缺少 '='：%1").arg(item.trimmed())); continue; }
        const QString key = item.left(eq).trimmed().toLower();
        QString val = item.mid(eq + 1).trimmed();

        AiJob job;
        if (key == QLatin1String("face"))          job = AiJob::Face;
        else if (key == QLatin1String("helmet"))   job = AiJob::Helmet;
        else if (key == QLatin1String("cabinet1")) job = AiJob::CabinetCh1;
        else if (key == QLatin1String("cabinet2")) job = AiJob::CabinetCh2;
        else { note(QStringLiteral("未知任务：%1").arg(key)); continue; }

        const bool sub = stripSubSuffix(&val);
        if (sub && !isCabinet(job)) {
            note(QStringLiteral("%1 不支持 :sub 后缀（只有柜内任务会走子码流）").arg(key));
            continue;
        }
        if (isCabinet(job) && val.isEmpty()) {
            note(QStringLiteral("%1 缺源（例：cabinet1=ipc1:sub）").arg(key));
            continue;
        }

        for (JobSpec& j : out) {
            if (j.job != job) continue;
            j.source  = val;
            j.sub     = sub;
            j.enabled = true;
            if (isCabinet(job)) j.periodMs = cabinetSec * 1000;
            break;
        }
    }
    return out;
}

// ★ 审计修复 A3：任务源解析的唯一纯逻辑入口（人脸/安全帽/柜内都用它）。
//   输入与 parseJobs 相同的环境表；返回：
//     · /dev/videoX、本地图片、显式 rtsp:// → 原样（canonical）
//     · ipc1/ipc2 → 对应 DDCJ_IPCn_URL（柜内任务带 :sub 时优先 DDCJ_IPCn_SUB_URL，
//       缺省按 substreamUrl 推导，推不出回退主码流）
//     · 未配置任务且 DDCJ_AI_SOURCE 为空 → 规范化成 ipc1（再取 DDCJ_IPC1_URL）
//   以前人脸门控/预热/授权取帧各自直接读 DDCJ_AI_SOURCE，按目标拓扑配置
//   DDCJ_AI_JOBS 后就会被架空（face=/dev/video0 也不生效）。
inline QString resolvedJobSource(const QHash<QString, QString>& env, AiJob job)
{
    QStringList problems;
    const QVector<JobSpec> jobs = parseJobs(env, &problems);
    for (const JobSpec& j : jobs) {
        if (j.job != job) continue;
        const QString canon = aiframe::canonicalAiSource(j.source);
        if (canon == QLatin1String("ipc1") || canon == QLatin1String("ipc2")) {
            const QString idx = canon.right(1);
            const QString mainUrl =
                env.value(QStringLiteral("DDCJ_IPC%1_URL").arg(idx)).trimmed();
            if (j.sub) {
                QString subUrl =
                    env.value(QStringLiteral("DDCJ_IPC%1_SUB_URL").arg(idx)).trimmed();
                if (subUrl.isEmpty()) subUrl = substreamUrl(mainUrl);
                if (!subUrl.isEmpty()) return subUrl;
            }
            return mainUrl;
        }
        return canon;
    }
    return QString();
}

// 柜内任务的通道别名（"ipc1"/"ipc2"）；显式 rtsp:// 时返回空
inline QString channelAliasFor(AiJob job)
{
    if (job == AiJob::CabinetCh1) return QStringLiteral("ipc1");
    if (job == AiJob::CabinetCh2) return QStringLiteral("ipc2");
    return QString();
}

} // namespace ai_cfg
