.pragma library

// ============================================================
// 页面公用小工具（G-187，2026-12-10）
// ------------------------------------------------------------
// 数据页 / 环境页 / 烟感页原来各自抄了一份同构实现：
//   sensor(key)  线性查找 envSensors 里某个 key 的读数
//   val/fmt(s)   把读数格式化成文本（离线/未接 → "--"）
//   okOf(s)      在线且未告警
// 三份之间的差别只有"函数名叫 val 还是 fmt"，属于复制，不是特例。
// 收在这里（.pragma library：单份实例、无 QML 作用域耦合），三页 import as Utils。
//
// 约定：入参 list 由调用方传（不读 AppCore，保持工具函数无副作用、可单测）。
// ============================================================

function sensor(list, key) {
    for (var i = 0; i < list.length; ++i)
        if (list[i].key === key) return list[i]
    return undefined
}

// 读数 → 文本。离线/未接/非有限数值一律 "--"（不要用 0 或 NaN 冒充读数）。
function val(s, digits) {
    if (!s || s.online === false) return "--"
    var n = Number(s.value)
    if (!isFinite(n)) return "--"
    return n.toFixed(digits === undefined ? 1 : digits)
}

// 在线且未告警
function okOf(s) {
    return s && s.online !== false && s.alarm !== true
}

// 测温聚合：零在线必须给 null，不能构造 0℃ 假读数。
function tempStats(points, known) {
    var max = null, min = null, online = 0, off = 0
    for (var i = 0; i < points.length; ++i) {
        if (!known || points[i].online !== true) { off++; continue }
        var t = Number(points[i].t)
        if (!isFinite(t)) continue
        if (max === null || t > max) max = t
        if (min === null || t < min) min = t
        online++
    }
    return { max: max, min: min, online: online, off: off }
}
