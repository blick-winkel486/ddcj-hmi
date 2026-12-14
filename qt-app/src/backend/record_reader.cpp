// ============================================================
// 记录区两帧拼接实现（G-036）
// ============================================================

#include "record_reader.h"
#include "point_table.h"

RecordReader::RecordReader()
    : m_regions{
          Region{0, quint16(PT::EVENT_BASE), PT::EVENT_TOTAL},
          Region{1, quint16(PT::OP_BASE),    PT::OP_TOTAL}
      }
{
}

RecordReader::RecordReader(const QVector<Region>& regions) : m_regions(regions) {}

const RecordReader::Region* RecordReader::find(const QVector<Region>& regs, int which) {
    for (const Region& r : regs) {
        if (r.which == which) return &r;
    }
    return nullptr;
}

RecordReader::Action RecordReader::start(int which) {
    if (!find(m_regions, which)) {
        onFail();
        return Action{};
    }
    m_pending = true;
    m_which   = which;
    m_buf.clear();
    return readNext();
}

RecordReader::Action RecordReader::readNext() {
    const Region* r = find(m_regions, m_which);
    if (!r || m_buf.size() >= r->totalWords) {
        onFail();
        return Action{};
    }
    const int remain = r->totalWords - m_buf.size();
    const int count  = qMin(remain, kFrameWords);
    if (count <= 0) {
        onFail();
        return Action{};
    }
    Action a;
    a.kind  = Action::ReadMore;
    a.which = m_which;
    a.addr  = quint16(r->base + m_buf.size());
    a.count = quint16(count);
    return a;
}

quint16 RecordReader::expectedAddr() const {
    if (!m_pending) return 0;
    const Region* r = find(m_regions, m_which);
    if (!r) return 0;
    return quint16(r->base + m_buf.size());
}

RecordReader::Action RecordReader::onRead(quint16 addr, const QVector<quint16>& vals) {
    // 没有在途请求，或地址不是这一帧该来的位置（乱序 / 别区的首帧 / 无关读）
    // → 原样丢弃，既不拼进缓冲，也不复位在途状态。
    if (!m_pending || addr != expectedAddr()) return Action{};

    const Region* r = find(m_regions, m_which);
    if (!r) { onFail(); return Action{}; }

    // 字数不符（从站在途帧被截断）→ 复位；拼出短块等于把错数据当整块上报。
    const int remain = r->totalWords - m_buf.size();
    const int expect = qMin(remain, kFrameWords);
    if (vals.size() != expect) {
        onFail();
        return Action{};
    }

    m_buf += vals;
    if (m_buf.size() < r->totalWords) return readNext();

    Action done;
    done.kind  = Action::BlockReady;
    done.which = m_which;
    done.data  = m_buf;
    onFail();          // 复位（清 pending + 缓冲），块已拷出
    return done;
}

void RecordReader::onFail() {
    m_pending = false;
    m_which   = -1;
    m_buf.clear();
}