#pragma once
// ============================================================
// 记录区存储（0x0200 告警事件 / 0x0D00 操作记录）
// ------------------------------------------------------------
// 从 SubsystemModel 里拆出来的第一块：只管「屏侧列表 + 原始块 + 布局解析」，
// 不碰视频/录像/文件/人脸。对外仍由 SubsystemModel 门面转发，QML 无需改动。
//
// ★ 点表只给了区结构，没给每条字段排布（缺口 Q7），所以字段解释走 JSON 布局；
//   没配布局时只显示原始字，不假装知道。
//
// ★ G-034：事件双源合并。主板记录块可达时以块解析结果为准，屏侧 addEvent 只作为
//   链路未通期间的本地缓冲；events()/operations() 返回合并去重后的统一视图
//   （同一条记录只保留主板那份，避免"屏侧先上屏 + 10 秒后主板回读"双计）。
// ============================================================

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include "eventdecode.h"

// 合并去重的纯逻辑部分（不依赖 QObject，tst_pure 可直接喂数据测）。
namespace RecordMerge {
// 归一化时间戳（去掉年份，只留 MM-dd hh:mm:ss）后拼成 (时间戳/类型/对象/描述)。
QString eventKey(const QVariantMap& e);
// 是否同一条记录：完整键相同；任一时间缺失时只允许非空稳定 requestId/boardId 关联。
// 类型/文本/值相同绝不单独构成去重证据（R2-F-28 / R2-A-27）。
bool sameEvent(const QVariantMap& a, const QVariantMap& b);
// 主板记录在前（权威），同键的本地条目丢弃；全部条目都有时间戳时按时间倒序。
QVariantList merge(const QVariantList& board, const QVariantList& local);
}

class RecordStore : public QObject {
    Q_OBJECT
public:
    explicit RecordStore(const QVariantList& seedEvents, QObject* parent = nullptr);

    // 统一视图：主板记录（已读到的区）+ 屏侧本地缓冲，按 (时间戳/类型/对象/描述) 去重。
    QVariantList events() const;
    // 统一视图里的操作记录（type=1）。
    QVariantList operations() const;
    void addEvent(const QVariantMap& e);
    int  clearLocal(int type);              // type<0 = 两块都清；返回清掉条数

    void applyBlock(int which, const QVector<quint16>& raw);  // 0=告警 1=操作
    QVariantMap blockInfo(int which) const;
    QString reloadLayout();                 // 重新加载 JSON 布局，返回一句人话

signals:
    void eventsChanged();
    void blockChanged();

private:
    QVariantList boardEvents(int which) const;   // 把块解析结果转成事件条目
    int  pruneLocalAgainstBoard(int which);      // 删掉已被主板回读覆盖的本地条目

    QVariantList m_events;                       // 屏侧本地缓冲（种子 + addEvent）
    Evt::Layout m_layEvt, m_layOp;
    QVector<quint16> m_rawEvt, m_rawOp;
    bool  m_evtSeen = false, m_opSeen = false;
    quint64 m_evtSig = 0, m_opSig = 0;       // R2-A-37：无符号校验和（日志去重）
    bool m_evtSigValid = false, m_opSigValid = false;
};