#pragma once
// ============================================================
// 录像管线串的拼接 + MP4 真实时长解析（2026-12-14 真板 P0 修复）
// ------------------------------------------------------------
// 缺陷：分段录像的文件名要用 splitmuxsink 的段号占位符 `%02d`，
//   而原实现把这串 location 塞进另一个 QString 模板后再 `.arg()`：
//
//       "splitmuxsink location=%1 max-size-time=%2 muxer=mp4mux"
//           .arg("<stem>_%02d.mp4").arg(60000000000LL)
//
//   Qt 的 arg() 认可 `%1`~`%99`，`%02d` 里的 `%02` 就被当成"第 2 个占位符"，
//   替换成 max-size-time 的值 60000000000 → 文件名变成 `<stem>_60000000000d.mp4`，
//   段号占位符消失。
//
// 真板后果（2026-12-14 实测）：splitmuxsink 拿不到段号，每段都写同一个文件，
//   后段覆盖前段；120 s 的操作录像最后只剩末尾 3.5 s，而应用按墙钟仍报
//   "实测时长 120.0 s / exitCode=0"，界面上完全看不出异常。
//   板上对照（同一路 IPC，6 s 一段、录 14 s）：
//     · 带 `%02d`  → 3 段 5.96 / 4.00 / 3.80 s
//     · 不带 `%02d` → 1 个 3.736 s 的文件
//
// 结论：**任何带段号占位符的串都不能进 .arg() 模板，只能直接拼接。**
// 抽成纯函数放这里，让单测把这条钉死（tests/tst_pure.cpp）。
//
// mp4DurationMs()：从 MP4 的 mvhd 读**真实**时长。registerRecording 原来把墙钟
//   当"实测时长"打印，正是它掩盖了上面的缺陷（文件 3.5 s，日志说 120 s）。
// ============================================================

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QtGlobal>

namespace media_pipeline {

// <stem>.mp4 → <stem>_%02d.mp4（splitmuxsink 的段号从 00 起）
//   ★ 2026-12-14：以点开头的文件名（.hidden）不能把"点"当扩展名切掉 ——
//   判据是"点在文件名里，且不是文件名的第一个字符"（旧的 dot > 0 会把
//   /data/record/.hidden 切成 /data/record/ + _%02d.mp4，单测已覆盖）。
inline QString segmentLocation(const QString& path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    const int dot   = path.lastIndexOf(QLatin1Char('.'));
    const QString base = (dot > slash + 1) ? path.left(dot) : path;
    return base + QStringLiteral("_%02d.mp4");
}

// 管线末端：单文件 mp4mux+filesink，或 splitmuxsink 限时分段。
// ⚠ location 可能含 `%02d`，只能拼接、不能走 .arg()（见文件头说明）。
inline QString recordSink(const QString& location, int segSec)
{
    if (segSec <= 0)
        return QStringLiteral("mp4mux ! filesink location=") + location;
    return QStringLiteral("splitmuxsink location=") + location
           + QStringLiteral(" max-size-time=")
           + QString::number(qint64(segSec) * 1000000000LL)
           + QStringLiteral(" muxer=mp4mux");
}

namespace detail {

inline quint32 be32(const QByteArray& buf, qint64 off)
{
    return (quint32(quint8(buf.at(int(off)))) << 24)
         | (quint32(quint8(buf.at(int(off) + 1))) << 16)
         | (quint32(quint8(buf.at(int(off) + 2))) << 8)
         |  quint32(quint8(buf.at(int(off) + 3)));
}

inline quint64 be64(const QByteArray& buf, qint64 off)
{
    quint64 v = 0;
    for (int i = 0; i < 8; ++i)
        v = (v << 8) | quint8(buf.at(int(off) + i));
    return v;
}

// 在 [off, end) 里按顺序找 type 盒子，返回内容起始偏移；找不到返回 -1
inline qint64 findBox(const QByteArray& buf, qint64 off, qint64 end, const char* type)
{
    while (off + 8 <= end) {
        const quint32 size32 = be32(buf, off);
        const QByteArray t = buf.mid(int(off) + 4, 4);
        qint64 size = size32;
        qint64 header = 8;
        if (size32 == 1) {                       // 64 位 largesize
            if (off + 16 > end) return -1;
            size = qint64(be64(buf, off + 8));
            header = 16;
        } else if (size32 == 0) {                // 一直到结尾
            size = end - off;
        }
        if (size < header) return -1;
        if (t == type) return off + header;
        off += size;
    }
    return -1;
}

// 在 moov 内容区 [moovContent, end) 里找 mvhd 并换算成毫秒；失败 -1
inline qint64 mvhdInMoov(const QByteArray& buf, qint64 moovContent, qint64 end)
{
    const qint64 mvhd = findBox(buf, moovContent, end, "mvhd");
    if (mvhd < 0 || mvhd + 4 > buf.size()) return -1;

    const int version = quint8(buf.at(int(mvhd)));
    qint64 p = mvhd + 4;                         // 跳过 version(1) + flags(3)
    if (version == 1) {
        if (p + 24 > buf.size()) return -1;       // creation(8)+mod(8)+timescale(4)
        p += 16;
        const quint32 timescale = be32(buf, p);
        if (timescale == 0) return -1;
        if (p + 12 > buf.size()) return -1;       // timescale(4)+duration(8)
        const quint64 duration = be64(buf, p + 4);
        return qint64(duration) * 1000 / qint64(timescale);
    }
    if (p + 16 > buf.size()) return -1;           // creation(4)+mod(4)+timescale(4)+dur(4)
    p += 8;
    const quint32 timescale = be32(buf, p);
    if (timescale == 0) return -1;
    const quint32 duration = be32(buf, p + 4);
    return qint64(duration) * 1000 / qint64(timescale);
}

} // namespace detail

// 从 MP4 读真实时长（毫秒）。失败返回 -1。
//   只认 moov 内的 mvhd；分段 mp4 每段都是完整容器，可逐段读。
//   ★ 两段式读取：gst 的 mp4mux 默认把 moov 写在**文件尾**（非 faststart），
//   而单个 60 s 段就有几十 MB —— 只读开头 8 MB 永远找不到 moov。
//   所以先读头 1 MB，找不到 moov 再读尾 8 MB 里扫 moov。
inline qint64 mp4DurationMs(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    const qint64 fileSize = f.size();
    if (fileSize < 32) return -1;
    constexpr qint64 kHeadCap = 1LL * 1024 * 1024;
    constexpr qint64 kTailCap = 8LL * 1024 * 1024;

    // ① 头段（faststart 布局 / 小文件）
    const QByteArray head = f.read(qMin(fileSize, kHeadCap));
    qint64 r = detail::mvhdInMoov(head, detail::findBox(head, 0, head.size(), "moov"),
                                  head.size());
    if (r >= 0) { f.close(); return r; }

    // ② 尾段：moov 在文件尾（gst mp4mux 的默认布局）
    if (fileSize > kHeadCap) {
        f.seek(qMax<qint64>(0, fileSize - kTailCap));
        const QByteArray tail = f.readAll();
        for (int p = tail.indexOf("moov"); p >= 4; p = tail.indexOf("moov", p + 1)) {
            const qint64 boxStart = p - 4;                 // 4cc 前面是 size 字段
            const quint32 sz = detail::be32(tail, boxStart);
            if (sz < 8) continue;                          // 不是盒子头，跳过
            const qint64 r2 = detail::mvhdInMoov(tail, p + 4, qMin<qint64>(tail.size(),
                                                                          boxStart + sz));
            if (r2 >= 0) { f.close(); return r2; }
        }
    }
    f.close();
    return -1;
}

} // namespace media_pipeline
