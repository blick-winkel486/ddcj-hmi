#pragma once
// ============================================================
// 录像/抽帧产物的有效性判据（第二轮审计 K29 / R2-M-25，2026-12-12）
// ------------------------------------------------------------
// 原文缺陷：**只看"有字节/有帧"**，不看进程是怎么退的。
//   · `media_store.cpp` 的 `finished` lambda 把 `exitCode` 与 `ExitStatus`
//     直接丢掉了（写成 `[](int, QProcess::ExitStatus){...}`）；
//   · 登记时有效性仅 `exists && size >= 1024`；
//   · 抽帧 `runPipe` 只看 `NormalExit` 不看 `exitCode`，只要有帧就 `ok=true`。
//
// 现场后果：gst 被强杀 / 断流 / 编码器崩了，只要盘上留下 >1KB 的 MP4 就
// 被当"正常录像"登记并写"落盘"。用户到回放/导出时才发现放不出来 ——
// 而取证场景下，"一段放不出来的录像被标成正常"比"明确标残缺"坏得多。
//
// 但也不能一刀切"非零退出就全丢"：断流常常已经录到了有价值的前半段，
// 直接删掉等于把现场证据也删了。所以判据要分成三类：
//   · 有效      —— 正常退出且文件过关；
//   · 残缺可用  —— 异常退出但有可挽救内容；**登记但明确标注残缺**；
//   · 无效      —— 文件不存在/过小，或退出状态根本不可信。
//
// 抽成纯逻辑：这三种错法全是静默的（界面上一律显示"录像已保存"）。
// ============================================================

#include <QString>
#include <QtGlobal>

namespace rec_validity {

// 产物判定的输入（都来自进程终态与文件本身，不含猜测）
enum class ExitKind {
    Normal,        // NormalExit 且 exitCode == 0
    NonZeroExit,   // NormalExit 但 exitCode != 0（gst 报错退出）
    Crashed,       // CrashExit（被强杀 / 段错误）
    FailedToStart  // 根本没起来
};

// 判定结论
enum class Verdict {
    Valid,        // 正常录像
    Incomplete,   // 残缺可用（有内容，但要标注）
    Invalid       // 不登记（丢弃）
};

// 最小可信字节数：与既有实现一致（1 KB）。
//   但要注意：**它只是"不是空壳"的下界，不能证明可播**。
constexpr qint64 kMinBytes = 1024;

// 退出状态是否可信到"可以当作正常完成"。
inline bool isCleanExit(ExitKind k) { return k == ExitKind::Normal; }

// 综合判定。
//   exitKind  进程终态
//   exists    目标文件是否存在
//   size      文件字节数
//   eosOk     是否观察到 EOS（gst -e 会写 moov；没有 EOS 的 MP4 常常没有 moov → 不可播）
//
// 规则：
//   · 不存在 / 小于下界           → Invalid
//   · FailedToStart              → Invalid（没有产物可信）
//   · Normal + EOS               → Valid
//   · Normal 但 **没有 EOS**      → Incomplete（moov 可能缺失，回放会失败）
//   · NonZeroExit / Crashed      → Incomplete（有内容，但必须标注残缺）
inline Verdict judge(ExitKind exitKind, bool exists, qint64 size, bool eosOk)
{
    if (exitKind == ExitKind::FailedToStart) return Verdict::Invalid;
    if (!exists || size < kMinBytes) return Verdict::Invalid;
    if (isCleanExit(exitKind)) {
        // ★ 关键：正常退出**也可能是残缺的** —— gst -e 没等到 EOS 就退，
        //   写出来的 MP4 常常没有 moov box，播放器打不开。
        return eosOk ? Verdict::Valid : Verdict::Incomplete;
    }
    return Verdict::Incomplete;
}

// 该结论是否要登记进列表（残缺也要登记，否则现场看不到"录到了但坏了"）。
inline bool shouldRegister(Verdict v) { return v != Verdict::Invalid; }

// 该结论在界面/审计里的标注文字。Valid 返回空串（正常项不加噪）。
inline QString label(Verdict v, ExitKind k)
{
    switch (v) {
    case Verdict::Valid:      return QString();
    case Verdict::Incomplete:
        switch (k) {
        case ExitKind::Normal:       return QStringLiteral("残缺（未收到 EOS，容器可能不可播）");
        case ExitKind::NonZeroExit:  return QStringLiteral("残缺（编码器非零退出，可能只有前半段）");
        case ExitKind::Crashed:      return QStringLiteral("残缺（进程被中断，末段可能损坏）");
        case ExitKind::FailedToStart:return QStringLiteral("无效");
        }
        return QStringLiteral("残缺");
    case Verdict::Invalid:    return QStringLiteral("无效（未登记）");
    }
    return QString();
}

// 抽帧的判定：抽帧与录像不同，**非零退出必须给出明确结果**，
// 不能"有任意帧就 ok=true"（原文：部分回看没有不完整提示）。
//   exitKind  命令行进程终态
//   frames    实际拿到的帧数
//   expected  期望帧数（<=0 表示调用方没有期望值，只要求至少 1 帧）
inline Verdict judgeFrames(ExitKind exitKind, int frames, int expected)
{
    if (exitKind == ExitKind::FailedToStart) return Verdict::Invalid;
    if (frames <= 0) return Verdict::Invalid;
    const int want = (expected > 0) ? expected : 1;
    if (isCleanExit(exitKind) && frames >= want) return Verdict::Valid;
    // 有帧但不够 / 退出异常 → 残缺可用，必须标注"仅部分帧"
    return Verdict::Incomplete;
}

// 抽帧残缺时的文案（明确写"仅部分帧"）。
inline QString frameLabel(Verdict v, int frames, int expected)
{
    if (v == Verdict::Valid) return QString();
    if (v == Verdict::Invalid) return QStringLiteral("抽帧失败（没有可用帧）");
    const int want = (expected > 0) ? expected : 1;
    return QStringLiteral("仅取得 %1/%2 帧（不完整）").arg(frames).arg(want);
}

}  // namespace rec_validity
