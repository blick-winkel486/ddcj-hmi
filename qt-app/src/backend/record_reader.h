#pragma once
// ============================================================
// 记录区两帧拼接（0x0200 事件 161 字 / 0x0D00 操作 141 字）
// ------------------------------------------------------------
// 协议约束：0x03 单帧最多 125 字，两个区都必须拆两帧读；顺序错了或中间夹了
// 别的读请求，拼出来的就是错位的事件列表（界面不报错、只是内容不对）。
// ★ G-036（2026-12-10）：这段时序状态机原先写在 ModbusManager 构造函数的
//   holdingRead lambda 里（4 个 else if 链），无法单测、任何落在同一地址上的
//   其他读请求都会被误拼。现在抽成独立小类：
//     start(which)      声明"开始读哪个区"，返回第一帧读取请求
//     onRead(addr,vals) 收到一帧；只有在途地址 + 字数都不符才复位，绝不误拼
//     onFail()          该帧失败 → 丢弃在途状态（下次 start 重新来）
//   地址集合在构造时声明（默认取点表 EVENT_BASE/OP_BASE），不在这里写死。
// ============================================================

#include <QVector>
#include <QtGlobal>

class RecordReader {
public:
    // 0x03 单帧字数上限（与 ModbusClient / 点表说明一致）
    static constexpr int kFrameWords = 125;

    struct Region {
        int which;      // 0 = 告警事件（recordBlock which 语义），1 = 操作记录
        quint16 base;   // 起始地址
        int totalWords; // 总字数（>kFrameWords 自动拆帧）
    };

    // 一次交互的结果：ModbusManager 按 kind 直接照做，不做任何判断。
    struct Action {
        enum Kind { None, ReadMore, BlockReady };
        Kind kind = None;
        int which = -1;
        quint16 addr = 0;      // ReadMore：下一帧起始地址
        quint16 count = 0;     // ReadMore：下一帧字数
        QVector<quint16> data; // BlockReady：拼好的整块
    };

    // 默认地址集合 = 点表 EVENT_BASE/161 与 OP_BASE/141
    RecordReader();
    explicit RecordReader(const QVector<Region>& regions);

    Action start(int which);
    Action onRead(quint16 addr, const QVector<quint16>& vals);
    void onFail();

    bool pending() const { return m_pending; }
    int pendingWhich() const { return m_pending ? m_which : -1; }
    // 在途期望的下一帧地址；无在途返回 0（0x0000 是配置区，不会是记录区）。
    quint16 expectedAddr() const;

private:
    static const Region* find(const QVector<Region>& regs, int which);
    Action readNext();

    QVector<Region>  m_regions;
    QVector<quint16> m_buf;      // 已收到的字（按顺序）
    bool m_pending = false;      // 有一个区正在拼接
    int  m_which = -1;
};