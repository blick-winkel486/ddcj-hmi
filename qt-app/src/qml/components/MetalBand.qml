import QtQuick 2.15

// ============================================================
// 深色条带（顶栏 / 底栏共用，2026-11-27 扁平科技风）
// ------------------------------------------------------------
// 参考稿的条带是平涂深藏青 + 一条分隔细线，不再是金属渐变。
// 全部键仍走 Theme.band*，调用方只给尺寸和 seam。
// ============================================================
Rectangle {
    id: band
    property string seam: "none"
    property bool dark: false

    // 供调用方取字色：深浅条带现在都是深底，统一近白字
    readonly property color inkColor:  dark ? Theme.bandDarkInk  : Theme.bandInk
    readonly property color ink2Color: dark ? Theme.bandDarkInk2 : Theme.bandInk2

    color: band.dark ? Theme.bandDarkTop : Theme.bandTop

    // 极淡的上下明度差：软件渲染只画一次，不参与滚动重绘
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: "transparent" }
            GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.18) }
        }
    }

    // 中性发丝缝：画在条带外面（above = 上侧 y=-1，below = 下侧 y=height）
    Rectangle {
        visible: band.seam !== "none"
        width: parent.width; height: 1
        color: Theme.bandEdge
        anchors.top: band.seam === "below" ? parent.bottom : parent.top
        anchors.topMargin: band.seam === "above" ? -1 : 0
    }
}