import QtQuick 2.15

// ============================================================
// 统一"面板"材质（2026-11-27 扁平科技风）
// ------------------------------------------------------------
// 深藏青卡片面 + 1px 青边 + 顶缘一丝高光。平涂，不做渐变/投影：
//   ① 参考稿就是平色卡片，明度差已经足够分层；
//   ② RK3568 软件渲染下渐变每帧重绘，滚动容易掉帧。
// 使用方：Card / DialogCard / FaceAuthDialog / 各页卡片。
// ============================================================
Rectangle {
    id: panel
    property int radiusPx: Theme.rCard
    property color borderColor: Theme.line
    property bool bordered: true
    property bool topHighlight: true

    radius: radiusPx
    color: Theme.surface
    border.width: bordered ? 1 : 0
    border.color: borderColor

    Rectangle {
        visible: panel.topHighlight
        anchors.left: parent.left; anchors.right: parent.right
        anchors.top: parent.top; anchors.topMargin: 1
        anchors.leftMargin: 2; anchors.rightMargin: 2
        height: 1
        color: Theme.primaryGlow      // G-092：16% 顶光，原 Qt.rgba(0.208,0.784,0.961,0.16)
    }
}