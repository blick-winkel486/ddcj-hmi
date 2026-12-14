import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 绑定型下拉选择器（G-100）
// ------------------------------------------------------------
// 把"初值命令式 + 变更信号回写"这套样板收进组件内部：
//   1) 初值命令式赋值 —— currentIndex 写成声明式绑定会被用户选择撕掉，
//      重进页/程序改值都不再回显（全站五处重复的根因）；
//   2) 监听 source 的变更信号，触发后把 currentIndex 拉回 source 的值。
// 对外只暴露：model（继承自 Select）、数据源 source、属性名/valueProp、
//   可选取值函数 readIndex、变更信号名 notifySignal、选择回调 commit。
// ★ 回写连接按信号名动态建立（等价于每处手写 Connections），
//   组件销毁时断开，避免页面重建后叠连。
// ============================================================
Select {
    id: root

    // 数据源对象（通常是 C++ model 或页面状态对象）
    property var source: null
    // 直读属性名：source[valueProp] 就是当前应显示的下标
    property string valueProp: ""
    // 可选取值函数（优先级高于 valueProp）：返回应显示的 currentIndex，
    // 供 model.indexOf(...) / 映射表这类不是"直读下标"的场景使用
    property var readIndex: null
    // 数据源上的变更信号名（如 "recordLenChanged" / "settingsChanged"）
    property string notifySignal: ""
    // 用户选择回调：commit(index, text)
    property var commit: null

    function indexFromSource() {
        if (readIndex) return readIndex()
        if (source && valueProp !== "") return source[valueProp]
        return -1
    }
    function syncFromSource() { currentIndex = indexFromSource() }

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

    onActivated: if (commit) commit(currentIndex, currentText)
}
