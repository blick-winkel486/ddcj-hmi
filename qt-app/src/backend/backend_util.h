#pragma once
// ============================================================
// 跨类公用的小工具（纯函数，与业务无关）
// ------------------------------------------------------------
// 只放"两个以上模块都要用"的东西。一个模块自己用的工具留在它自己的 .cpp 里，
// 不要往这里堆 —— 这个头文件一旦变成杂物间，拆文件就白拆了。
// ============================================================

#include <QCoreApplication>
#include <QDir>
#include <QString>
#include <QStringList>

// 屏侧生成的文件：统一落盘位置。
// 与审计 CSV 分开：审计跟库待在一起（<app>/data/audit/export/），
// 报表是业务产物，统一放 <app>/data/export/，运维只需记一个位置。
inline QString uiExportDir()
{
    const QString d = QCoreApplication::applicationDirPath()
                    + QStringLiteral("/data/export");
    QDir().mkpath(d);
    return d;
}

// CSV 单元格转义：描述里真出现逗号会把列错开，整张表在 Excel 里就串行了。
//
// ★ G-211（2026-12-10）：**公式注入防护**。以 = + - @（以及制表符/回车）开头的
//   单元格在 Excel/WPS 里会被当公式执行（=HYPERLINK(…)、=cmd|… 之类）。
//   当前导出数据源是内部硬编码文案与设备读数，风险很低，但防御成本只是一次前缀，
//   所以按通行做法在前面补一个单引号 —— 表格软件会把整格当文本、不执行。
//   取舍：负数（"-3.5"）也会被显示成文本 '-3.5。这是有意的 —— 审计 CSV 里
//   宁可少一次数值计算，也不让一个单元格变成可执行公式。
inline QString csvCell(QString s)
{
    if (!s.isEmpty()) {
        const QChar c = s.at(0);
        if (c == QLatin1Char('=') || c == QLatin1Char('+') || c == QLatin1Char('-')
            || c == QLatin1Char('@') || c == QLatin1Char('\t') || c == QLatin1Char('\r'))
            s.prepend(QLatin1Char('\''));
    }
    s.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    if (s.contains(QLatin1Char(',')) || s.contains(QLatin1Char('"'))
        || s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('\r')))
        s = QStringLiteral("\"") + s + QStringLiteral("\"");
    return s;
}

// "1.5 MB" / "340 KB" / "512 B" / "≈2.0 MB" → MB（double）
// ★ 不能逐位取数字当 MB：那个写法会把 "1.5 MB" 读成 15、"340 KB" 读成 340。
//   2026-10-28 查到的后果是累计容量只减不涨 → 6 GB 硬上限从上线起就没生效过，
//   而界面上"已用 x / 6.0 GB"一直显示得很正常，没人会发现。
//   ★ G-178（2026-12-10）：**"解析失败"与"0 MB"是两种事实**，原实现把两者都折成
//   0.0 —— 容量账读到坏串就当"不占空间"，与上面 2026-10-28 那次的语义混淆同源。
//   新代码一律用 sizeMbChecked() 并显式处理 false；sizeMb() 只作为旧调用的容错
//   入口保留（失败仍返回 0，单测钉住了这个旧行为），不要在新逻辑里用它做判据。
inline bool sizeMbChecked(const QString& s, double* outMb)
{
    if (!outMb) return false;
    int i = 0;
    while (i < s.size() && !(s.at(i).isDigit() || s.at(i) == QLatin1Char('.'))) ++i;
    int j = i;
    while (j < s.size() && (s.at(j).isDigit() || s.at(j) == QLatin1Char('.'))) ++j;
    bool ok = false;
    const double num = s.mid(i, j - i).toDouble(&ok);
    if (!ok) return false;
    const QString unit = s.mid(j).trimmed().toUpper();
    if (unit.startsWith(QLatin1String("G")))      *outMb = num * 1024.0;
    else if (unit.startsWith(QLatin1String("K"))) *outMb = num / 1024.0;
    else if (unit.startsWith(QLatin1String("B"))) *outMb = num / 1048576.0;
    else                                          *outMb = num;   // 默认按 MB（"1.5 MB"）
    return true;
}

inline double sizeMb(const QString& s)
{
    double mb = 0.0;
    return sizeMbChecked(s, &mb) ? mb : 0.0;
}

inline QString sizeText(qint64 bytes)
{
    if (bytes < 1024)        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / 1048576.0, 0, 'f', 1);
}

// 加热器启停交叉校验。返回空串 = 通过，否则是给人看的原因。
// ★ 温度与湿度的物理方向相反，不能共用"启 < 停"：
//   温度——5℃ 启加热、15℃ 停（start < stop）；
//   湿度——80%RH 启除湿、50%RH 停（start > stop，越湿越该除湿）。
//   2026-12-09 之前四组统一按"启 < 停"校验，点表默认 800/500 被当成倒挂，
//   用户不改任何参数点"保存"也必失败（G-001）。
inline QString startStopCrossCheck(double start, double stop, bool startHigher)
{
    if (startHigher) {
        if (start > stop) return QString();
        return QStringLiteral("启控值必须高于停控值（湿度：高湿启除湿、低湿停）");
    }
    if (start < stop) return QString();
    return QStringLiteral("启控值必须低于停控值（温度：低温启加热、高温停）");
}

// 温度历史 raw 降采样节流：同一点 10 秒最多落一条。
// ★ 2026-12-09 G-024：原实现 12 点 × 1Hz 全落 raw，日约 106 万行，eMMC 写放大
//   10~30 倍。raw 只留降采样供事故回溯；minute 聚合仍走 1Hz 内存样本，精度不降。
inline bool rawSampleDue(qint64 nowSec, qint64 lastSec)
{
    return nowSec - lastSec >= 10;
}

// 事件等级：0 提示 / 1 注意 / 2 严重（与界面"注意及以上"的口径一致）
inline QString levelName(int lv)
{
    switch (lv) {
    case 2:  return QStringLiteral("严重");
    case 1:  return QStringLiteral("注意");
    default: return QStringLiteral("提示");
    }
}

// gst-launch 管线字符串 → 参数列表。只按空格切，不带 shell 解析。
inline QStringList splitPipeline(const QString& pipe)
{
    return pipe.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

// 敏感设置项（值不得进日志/轨迹/审计 val）：目前只有 0x0039 操作密码。
// ★ 第二轮审计 K34（2026-12-12）：原来脱敏口径分散在三个地方各写一遍
//   （auditOp 的 secret 标志、doWrite 的 label.startsWith、setSetting 的裸打印），
//   任何一处漏掉就是一条明文密码落盘。抽成一个纯函数，三个出口都只认它，
//   以后新增敏感项也只改这一处。
//   ⚠ 注意这里是"设置项 key 名"，与 Pending::label（"操作密码修改"）不是同一套
//   字符串：前者是 kSettingRegs 里的 key，后者的前缀判定在 doWrite 里另做。
inline bool isSecretSetting(const QString& key)
{
    return key == QLatin1String("adminCode");
}

// 敏感值统一占位。所有日志/轨迹/审计出口都应当先过它。
inline QString secretMasked(bool secret, const QString& val)
{
    return secret ? QStringLiteral("***") : val;
}
