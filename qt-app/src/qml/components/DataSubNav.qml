import QtQuick 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 数据专题子导航（渲染交给 SegChips）
// ------------------------------------------------------------
// 未安装的专题不显示：局放看有无读数；弧光/烟感/机械特性由 0x0019 三选一。
// 温湿度 / 无线测温常显。
// ============================================================
SegChips {
    id: nav
    property string active: ""          // 当前专题名（用于高亮）

    function sectionOf(label) {
        if (label === "局放") return "局放监测"
        if (label === "弧光") return "弧光保护"
        if (label === "烟感") return "烟感监测"
        return label
    }

    titlePx: 13
    spacing: 6
    items: {
        var out = ["温湿度", "无线测温"]
        if (AppCore.subsys.pdPresent) out.push("局放")
        var t = AppCore.model.sensor2Type      // 0不用 / 1弧光 / 2烟感 / 3机械特性
        if (t === 1) out.push("弧光")
        else if (t === 2) out.push("烟感")
        else if (t === 3) out.push("机械特性")
        return out
    }
    index: {
        for (var i = 0; i < items.length; ++i)
            if (sectionOf(items[i]) === active) return i
        return -1
    }
    onSelect: function(i) { AppCore.requestOpenSection(sectionOf(items[i])) }
}