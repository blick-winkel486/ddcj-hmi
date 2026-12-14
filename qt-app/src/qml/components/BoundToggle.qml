import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 绑定型开关（G-100）
// ------------------------------------------------------------
// 与 BoundSelect 同一口径：初值命令式赋值 + 数据源变更信号回写。
// ★ 不能把 checked 写成声明式绑定 —— 用户手拨一次 QML 就撕掉绑定，
//   此后柜面/远方改了模式，屏上不再回显，显示的是"假状态"
//   （DeviceStatus 那次事故的根因）。
// 对外：source、valueProp / readChecked、notifySignal、commit(checked)。
// ============================================================
Toggle {
    id: root

    // 数据源对象（通常是 C++ model）
    property var source: null
    // 直读属性名：source[valueProp] 就是当前应显示的开关状态
    property string valueProp: ""
    // 可选取值函数（优先级高于 valueProp）：返回 bool，
    // 供 control[键名] 这类"按动态键取状态"的场景使用
    property var readChecked: null
    // 数据源上的变更信号名（如 "controlChanged"）
    property string notifySignal: ""
    // 用户拨动回调：commit(checked)
    property var commit: null

    function checkedFromSource() {
        if (readChecked) return readChecked() === true
        if (source && valueProp !== "") return source[valueProp] === true
        return false
    }
    function syncFromSource() { checked = checkedFromSource() }

    // 保留实际连接的来源/信号，source 或 notifySignal 变化时先解旧连接。
    property var connectedSource: null
    property string connectedSignal: ""

    function reconnectSource() {
        if (connectedSource && connectedSignal !== "") {
            var oldSig = connectedSource[connectedSignal]
            if (oldSig && oldSig.disconnect) oldSig.disconnect(root.syncFromSource)
        }
        connectedSource = source
        connectedSignal = notifySignal
        syncFromSource()
        if (connectedSource && connectedSignal !== "") {
            var sig = connectedSource[connectedSignal]
            if (sig && sig.connect) sig.connect(root.syncFromSource)
        }
    }
    Component.onCompleted: reconnectSource()
    Component.onDestruction: {
        if (connectedSource && connectedSignal !== "") {
            var sig = connectedSource[connectedSignal]
            if (sig && sig.disconnect) sig.disconnect(root.syncFromSource)
        }
    }
    onSourceChanged: if (Component.status === Component.Ready) reconnectSource()
    onNotifySignalChanged: if (Component.status === Component.Ready) reconnectSource()

    onToggled: if (commit) commit(checked)
}
