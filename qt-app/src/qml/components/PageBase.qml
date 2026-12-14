import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

// ============================================================
// 统一页面骨架（2026-11-23）
// ------------------------------------------------------------
// 14 个页面原来各自抄了一遍 background + Flickable + ScrollBar + ColumnLayout。
// 收在这里之后，滚动口径只维护一处：contentWidth = 视口宽、contentHeight =
// 内容列 implicitHeight、StopAtBounds、滚动条 AsNeeded。
//
// 用法：
//   PageBase {
//       title: "事件 / 操作记录"   // 空串 = 不出系统页头（页内自己画）
//       contentSpacing: 14        // 各页原本的节奏，不一刀切
//       bottomPad: 8              // 只剩少数页需要
//       fillHeight: true          // 内容不足一屏时撑满视口（Layout.fillHeight 才有余量可吸）
//       ...页面内容（直接写，自动进内容列）
//       readonly property var shotDialogList: [...]   // 弹窗照旧挂在 PageBase 下
//   }
//
// ★ fillHeight 默认关掉：EventLog / FaceLibrary 曾因
//   height = Math.max(implicitHeight, page.height) + contentHeight 绑 implicitHeight
//   触发 "Binding loop detected for property contentHeight"（2026-11-20 还出过段错误）。
//   只有原本就稳定使用它的页面才开。
// ============================================================
Page {
    id: base
    // title 直接复用 Page 自带的 final 属性（不能在这里重复声明）
    property int contentSpacing: 14
    property int bottomPad: 0
    property bool fillHeight: false
    // 子页通用：左上返回 / 右上动作（参考稿的 ‹ 返回 + 趋势曲线）
    property bool backVisible: false
    property string actionText: ""
    signal backClicked()
    signal actionClicked()

    default property alias pageContent: col.data

    // 深藏青页底 + 40px 细网格（网格用平铺小图，软件渲染下零开销）
    // ★ G-167（2026-12-10）：贴图路径收进 Theme.gridTex —— 原来 PageBase 与
    //   PrimaryDiagram 各写一份字符串，换贴图/换铺法要两处同步，漏一处就是
    //   两页纹理不一致（深底上很显眼）。路径只此一处。
    background: Rectangle {
        color: Theme.pageBg
        Image {
            anchors.fill: parent
            source: Theme.gridTex
            fillMode: Image.Tile
        }
    }

    // 视口高度变化（窗口缩放/旋转）时同步撑满，避免只依赖内容高度变化。
    Connections {
        target: base
        function onHeightChanged() { col.applyFill() }
        function onFillHeightChanged() { col.applyFill() }
    }

    Flickable {
        id: sv
        anchors.fill: parent
        clip: true
        contentWidth: width
        // contentHeight 也走命令式：绑定 implicitHeight 时，撑满页改布局高度会让
        // 绑定在求值过程中读到 dirty 的 implicitHeight，报 contentHeight 绑定环。
        contentHeight: 0
        function refreshContentHeight() {
            contentHeight = col.implicitHeight + base.bottomPad
        }
        Component.onCompleted: refreshContentHeight()
        Connections {
            target: col
            function onImplicitHeightChanged() { sv.refreshContentHeight() }
        }
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: col
            width: sv.width
            spacing: base.contentSpacing
            // 撑满 = 命令式赋值，不建 height 绑定。
            // 绑定式 max(implicitHeight, height) 会让 implicitHeight ↔ height 互相触发，
            // 实测报 "QML Binding: Binding loop detected for property value" +
            // Flickable contentHeight 环。命令式写一次，同样的视觉，没有环。
            function applyFill() {
                if (base.fillHeight)
                    height = Math.max(implicitHeight, base.height)
            }
            onImplicitHeightChanged: applyFill()
            Component.onCompleted: applyFill()

            PageHeader {
                visible: base.title !== ""
                title: base.title
                backVisible: base.backVisible
                actionText: base.actionText
                onBackClicked: base.backClicked()
                onActionClicked: base.actionClicked()
            }
        }
    }
}