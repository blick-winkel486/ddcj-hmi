import QtQuick 2.15

// ============================================================
// 可整卡点击的面板（G-176，2026-12-10）
// ------------------------------------------------------------
// 全站最高频的导航动作是"点卡片进专题页"（数据页 5 处 + 系统页 8 处），
// 原来这 13 处都是裸 Card + 铺满的 MouseArea：按下去除了页面切换没有任何反馈，
// "点到了没有"只能靠"页面跳没跳"倒推。柜面屏是人仰角伸手点的位置，
// 这种"无反馈的整卡按钮"最容易被重复点击、被误判成"屏没反应"。
//
// 用法：
//   TappableCard {
//       Layout.fillWidth: true; Layout.preferredHeight: 136
//       enabled: page.ctlReady                       // 需要门控时直接写
//       onClicked: AppCore.requestOpenSection("参数设置")
//       Column { ... 原内容不动 ... }
//   }
//
// 实现取舍：
//   ① 按压反馈用"叠 10% 白的浮层"，不改根 opacity（整卡变淡在深底上会被读成
//      "禁用"），也不改 color（页面用 color 表达语义，如琥珀色的「装置复归」）。
//   ② 浮层声明在 MouseArea 之后、使用方内容之前：绘制在卡片底之上、文字之下，
//      按压时底色变亮而文字保持清晰。
//   ③ enabled 直接继承 Item.enabled，MouseArea 跟着它失效 —— 断链时这些卡不进用。
// ============================================================
Card {
    id: tc
    signal clicked()
    property bool pressFeedback: true
    readonly property bool pressed: hit.pressed

    MouseArea {
        id: hit
        anchors.fill: parent
        enabled: tc.enabled
        onClicked: tc.clicked()
    }
    Rectangle {
        anchors.fill: parent
        radius: tc.radius
        color: Theme.onSolid
        opacity: (tc.pressFeedback && hit.pressed) ? 0.10 : 0
        visible: opacity > 0
    }
}
