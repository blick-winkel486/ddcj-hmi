#pragma once
// ============================================================
// 参数页草稿事务状态机（G-038）
// ------------------------------------------------------------
// 从 ParamSettings.qml 下沉到 C++：orig 快照 / dirty 键集合 / 保存与回滚语义。
// QML 只负责"编辑 → setValue"、"保存 → commit"、"离开 → rollback"，
// 值回填仍由页面按控件键命令式刷新（Input 的 text 绑定会被用户编辑撕断）。
//
// 语义：
//   begin(orig)       进页拍快照，清 dirty/saved
//   setValue(k, v)    值等于快照值时不算 dirty（改回去 = 没改）
//   commit()          返回本批 dirty 键值并清空；标记 saved（离开时不再回滚）
//   rollback()        返回 dirty 键的原值供 QML 写回；已 saved 时只清状态不回滚
//   reset(orig)       重新拍快照（页面再次进入时调用）
// ============================================================

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>

class ParamDraft : public QObject {
    Q_OBJECT
public:
    explicit ParamDraft(QObject* parent = nullptr);

    Q_INVOKABLE void begin(const QVariantMap& orig);
    Q_INVOKABLE void setValue(const QString& key, const QVariant& value);
    Q_INVOKABLE QStringList dirtyKeys() const;
    Q_INVOKABLE bool isDirty() const;
    Q_INVOKABLE bool isSaved() const;
    Q_INVOKABLE QVariantMap commit();
    Q_INVOKABLE QVariantMap rollback();
    Q_INVOKABLE void reset(const QVariantMap& orig);
    Q_INVOKABLE QVariantMap orig() const { return m_orig; }

private:
    QVariantMap m_orig;
    QVariantMap m_current;
    QVariantMap m_dirty;
    bool        m_saved = false;
};