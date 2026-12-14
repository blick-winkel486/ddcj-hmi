#include "param_draft.h"

ParamDraft::ParamDraft(QObject* parent) : QObject(parent) {}

void ParamDraft::begin(const QVariantMap& orig)
{
    m_orig    = orig;
    m_current = orig;
    m_dirty.clear();
    m_saved = false;
}

void ParamDraft::setValue(const QString& key, const QVariant& value)
{
    m_current.insert(key, value);
    if (value == m_orig.value(key)) m_dirty.remove(key);
    else                            m_dirty.insert(key, value);
}

QStringList ParamDraft::dirtyKeys() const
{
    return m_dirty.keys();
}

bool ParamDraft::isDirty() const
{
    return !m_dirty.isEmpty();
}

bool ParamDraft::isSaved() const
{
    return m_saved;
}

QVariantMap ParamDraft::commit()
{
    const QVariantMap dirty = m_dirty;
    m_dirty.clear();
    m_saved = true;
    return dirty;
}

QVariantMap ParamDraft::rollback()
{
    // 已经点过"应用并下发"：本次离开不回滚，只把标记清干净（下次进页 reset 重拍快照）。
    if (m_saved) {
        m_saved = false;
        m_dirty.clear();
        return QVariantMap();
    }
    QVariantMap restore;
    for (auto it = m_dirty.cbegin(); it != m_dirty.cend(); ++it)
        restore.insert(it.key(), m_orig.value(it.key()));
    m_dirty.clear();
    m_current = m_orig;
    return restore;
}

void ParamDraft::reset(const QVariantMap& orig)
{
    begin(orig);
}