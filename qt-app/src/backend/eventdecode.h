// ============================================================
// 事件 / 操作记录区解包（骨架）
// ------------------------------------------------------------
// 背景：点表 V1.1 只给了结构，没给字段排布 ——
//   0x0200 起 161 字 = 20 条 × 8 字 + 末字有效条数（告警事件）
//   0x0D00 起 141 字 = 20 条 × 7 字 + 末字有效条数（操作记录）
// 每条的 8/7 个字里哪个是时间、哪个是类型、哪个是数值，**主板方没答复**（缺口 Q7）。
//
// 所以这里不猜格式，只做两件事：
//   ① 真去读这块区域（原来一帧都没读过，界面上全是屏侧自己攒的数据）；
//   ② 按**可配置的布局**解包。布局来自 JSON 文件，字段一个没配时，
//      条目就以原始字（十六进制）显示 —— "不知道就不假装知道"。
//
// 主板方按 Q7 回了格式后，只要填一份 JSON 放进 data/ 目录（或改 env 指路径），
// 不用重新编译就能解出字段。这就是"骨架"的意义：机制先通，格式后补。
// ============================================================
#pragma once

#include <QString>
#include <QVector>
#include <QMap>
#include <QVariantList>
#include <QVariantMap>

namespace Evt {

// 一个字段怎么从字里算出来
struct Field {
    QString name;                     // 界面显示名（"时间"/"类型"/"数值"…）
    QString kind;                     // 见 kinds()；不认识的一律按 hex 显示
    int     word  = 0;                // 起始字（相对记录首字，0 起）
    int     words = 1;                // 占几个字
    double  scale = 1.0;              // 数值缩放（0.1 = 原始值 ÷10）
    QString unit;                     // 单位（℃/%RH/…），空则不显示
    QMap<int, QString> enumMap;       // kind=enum 时的值 → 文字
    QVector<QPair<int, QString>> bits; // kind=bits 时的位 → 文字（按位与）
};

// 一个区的解析布局
struct Layout {
    bool    valid = false;        // 结构可用（recordWords/countIndex 合理）
    QString source = QStringLiteral("内置");  // "内置" 或 JSON 文件路径
    QString note;                 // 备注：文件里写了什么说明就显示什么
    int     base = 0;             // 区首地址（0x0200 / 0x0D00）
    int     totalWords = 0;       // 区总字数（161 / 141）
    int     recordWords = 0;      // 每条占几个字
    int     maxRecords = 0;       // 最多几条
    int     countIndex = -1;      // 有效条数在区内的字偏移；-1 = 点表没给
    QVector<Field> fields;        // 空 = 只显示原始字
};

// 支持的 kind 列表（给日志/界面对照用）
QStringList kinds();

// 两个区的内置布局：只有结构，没有任何字段解释
Layout builtinAlarm();   // 0x0200  161 字 / 20 条 × 8
Layout builtinOp();      // 0x0D00  141 字 / 20 条 × 7

// 在 base 布局上覆盖 JSON 里写的内容。失败时返回 valid=false 并把原因写进 err。
Layout fromJson(const QByteArray& json, const Layout& base, QString* err);

// 解析整块。raw 必须 >= totalWords；不足时按实际长度能解几条解几条。
// 返回：{ ok, total, count, countKnown, truncated, records:[{idx, raw, values:[{name,text}]}] }
QVariantMap decodeBlock(const Layout& lay, const QVector<quint16>& raw);

} // namespace Evt
