#pragma once
// ============================================================
// K26：后台任务与 owner 之间的弱生命周期上下文
// ------------------------------------------------------------
// 两条不变量：
//  1. owner 必须在主线程、启动 worker 之前建立本上下文；worker 只能捕获
//     WeakContext，绝不能从裸 this 重新构造 QPointer。
//  2. 阻塞调用无法立即取消时，owner 先失效弱上下文，再有界等待；仍超时则
//     detach 并保留 owner 的存储。worker 的结果在队列内再次检查弱上下文，
//     即使内存物理上仍在，也绝不访问已逻辑销毁的 owner。
// ============================================================

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QMutex>
#include <QSet>

#include <chrono>
#include <functional>
#include <atomic>
#include <memory>
#include <type_traits>
#include <new>

namespace worker_lifecycle {

using Clock = std::chrono::steady_clock;

// 纯判据：同一退出预算不能被每个 worker 重置。
inline int remainingWaitMs(Clock::time_point deadline, Clock::time_point now,
                           int perWorkerCapMs)
{
    if (deadline <= now || perWorkerCapMs <= 0) return 0;
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - now).count();
    return int(qBound<qint64>(1, left, perWorkerCapMs));
}

// 纯判据：尚未 detach 且 QPointer 仍非空才允许把结果交给 owner。
inline bool mayDeliver(bool detached, bool guardedOwnerAlive)
{
    return !detached && guardedOwnerAlive;
}

struct State {
    // detach 与 worker 的读取跨线程，必须原子；不能靠同一主线程的假设。
    std::atomic<bool> detached{false};
    std::atomic<bool> preserveStorage{false}; // 仅 owner 析构主线程写
};

class LifetimeGate {
public:
    LifetimeGate() : m_state(std::make_shared<State>()) {}

    // 只在 owner 析构主线程调用。调用后所有迟到结果永久失效。
    void detach() { m_state->detached.store(true, std::memory_order_release); }
    bool detached() const { return m_state->detached.load(std::memory_order_acquire); }

    // 超时保留存储时也必须撤销逻辑所有权；不允许 detach 被撤销。
    std::shared_ptr<State> state() const { return m_state; }

    // 仅异常退出路径使用：先撤销逻辑所有权，再把保留意图写入独立 shared 状态。
    // 不能读 this 上可能已开始析构的字段；weak 上下文与 worker 共同续命状态。
    void preserveStorageOnDelete()
    {
        m_state->detached.store(true, std::memory_order_release);
        m_state->preserveStorage.store(true, std::memory_order_release);
    }

private:
    std::shared_ptr<State> m_state;
};

// operator delete 触发时对象已经析构，绝不能读取其成员。登记表只以地址为键，
// 且只在异常退出路径登记；正常 delete 不查表、不留下保留记录。
inline QSet<void*>& preservedAddresses()
{
    static QSet<void*> addresses;
    return addresses;
}
inline QMutex& preservedMutex()
{
    static QMutex mx;
    return mx;
}
inline void markPreservedAddress(void* p)
{
    QMutexLocker lk(&preservedMutex());
    preservedAddresses().insert(p);
}
inline bool takePreservedAddress(void* p)
{
    QMutexLocker lk(&preservedMutex());
    return preservedAddresses().remove(p) > 0;
}

// 显式分配 + placement new：类级 delete 的保留存储策略仍生效，
// 同时避免编译器把类级 new/delete 判为 mismatched allocation。
template <typename T, typename... Args>
T* allocatePreservable(Args&&... args)
{
    void* memory = ::operator new(sizeof(T));
    try {
        return ::new (memory) T(std::forward<Args>(args)...);
    } catch (...) {
        ::operator delete(memory);
        throw;
    }
}

// 不持有 owner 的强引用，也不在 worker 内解引用裸 this。
class WeakContext {
public:
    template <typename T>
    WeakContext(T* owner, std::shared_ptr<State> state)
        : m_owner(owner), m_state(std::move(state))
    {
        static_assert(std::is_base_of<QObject, T>::value,
                      "K26 owner must be a QObject");
    }

    // 注意：detach 后绝不能读取 m_owner.isNull()。QPointer 的判空会触碰
    // QObject 内部数据，而 owner 的 QObject 基类此时可能正在析构。
    bool alive() const { return !m_state->detached.load(std::memory_order_acquire); }
    // 仅 alive() 为真后可在主线程调用；守卫构造也绝不接触裸 this。
    template <typename T>
    QPointer<T> guard() const { return qobject_cast<T*>(m_owner.data()); }

    // 回投 context 是应用对象（长寿命且不随单个服务销毁），lambda 内再验弱状态。
    // 通过时 fn 由调用方在主线程用 QPointer 再验一次后访问 owner。
    template <typename F>
    void deliver(F&& fn) const
    {
        QMetaObject::invokeMethod(QCoreApplication::instance(),
            [weak = *this, fn = std::forward<F>(fn)]() mutable {
                if (!weak.alive()) return;
                fn(weak);
                // fn 可能触发事件处理/owner deleteLater；交付结束前再验一次，
                // 避免销毁与本次回投并发时留下有效假象。
                (void)weak.alive();
            }, Qt::QueuedConnection);
    }

private:
    QPointer<QObject> m_owner;
    std::shared_ptr<State> m_state;
};

inline WeakContext makeWeakContext(QObject* owner, const LifetimeGate& gate)
{
    return WeakContext(owner, gate.state());
}

} // namespace worker_lifecycle
