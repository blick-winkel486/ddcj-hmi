import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import DDCJ.Keypad 1.0

// ============================================================
// 弹窗外框：把原生 Dialog 的"白盒子"收进页面同一套中性灰。
//
// 尺寸是这套弹窗唯一的设计缺口：原来只有 header 的 implicitWidth 240 撑着，
// 标题栏有多宽、弹窗就多宽 —— 长文案在 240 里折成 4 行还出现孤字
// （"不可恢 / 复。"），脚注按钮的 preferredWidth 104/112 也被 RowLayout 压成 60。
// 现在宽度、内边距、三段间距全部由本组件给定。
//
// 用法：
//   DialogCard {
//       title: "二次确认"
//       mode: "danger"          // 破坏性操作（清除/删除）→ 确定键走实心危险底
//       w: 480                  // 只在不想要默认 480 时才写
//       contentItem: ColumnLayout {
//           spacing: 6
//           Label { ... 15px Theme.ink ... }        // 主句
//           Label { ... 12px Theme.ink3 ... }       // 后果/说明
//       }
//   }
//
// ★ 按钮为什么不走 standardButtons：Qt 只在 footer 未指定时才用默认 footer
//   去渲染 standardButtons；这里指定了 footer，就得自己排。
// ============================================================
Dialog {
    id: dlg

    // "okcancel" 确认/取消 · "close" 只有一个关闭 · "none" 内容自己带关闭键
    property string buttons: "okcancel"
    // "normal" 常规确定 · "danger" 破坏性确认（确定键实心红）
    property string mode: "normal"
    // 设计宽度。600 宽的屏上默认 480（80%），窄于 520 时按视口 84% 收
    property int w: 480
    property string okText: "确定"
    property string cancelText: "取消"
    property string closeText: "关闭"
    // 只给截图驱动当文件名用（自带标题栏的弹窗不必写 title）
    property string shotName: ""

    // ★ modal 必须留着。非 modal 实测弹窗连自己的输入框都点不进去（点击直接
    //   穿透到页面，按钮/文本框全失效）。modal 唯一的问题是 QQuickOverlay 的
    //   阻断层会盖住软键盘 —— 那个由键盘自己抬 z 解决，不该在这里抬弹窗。
    // ★ 这里绝不能给 Dialog 设 z：手动改 popup 的 z 会打乱 Overlay 维护的
    //   "阻断层/popup"堆叠顺序，实测结果是弹窗看得见、里面一个控件都点不动。
    modal: true
    // 内边距 20：原来 16 在 240 窄框里等于没有留白
    padding: 20

    // 键盘弹着的时候别用 CloseOnPressOutside —— 键盘在弹窗框外面，
    //   按第一个数字键就会被判成 press-outside，把弹窗整个关掉。
    closePolicy: KeyPad.active ? Popup.CloseOnEscape
                               : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)

    readonly property Item _ov: Overlay.overlay
    // ★ Popup 的 padding 只作用于 contentItem：header/footer 铺满整框宽度，
    //   实测标题与按钮条距白框左右边只有 3px（正文却有 20）。所以这两段各自缩进。
    readonly property int inset: 22
    // ★ 定位/尺寸（2026-11-24 实测）：这两条是"弹窗里按钮点不动"的真正根因。
    //   ① 定位只用 anchors.centerIn：手写 `x: (ov.width-width)/2` 时画面看着居中，
    //      但 Popup 内部记的几何和画面不同步。Popup 也只认 anchors.centerIn 这一个
    //      附加项（anchors.verticalCenterOffset 不存在，写了整只组件不可用），
    //      所以"避开键盘"交给 bottomMargin —— 它参与可用区域计算，键盘吃掉多少，
    //      居中就往上让多少。
    //   ② 高度必须自己算：contentItem 是页面传进来的 ColumnLayout，Dialog 没把它的
    //      隐式高度并进 implicitHeight（实测 h=114，画面却是 230）—— 逻辑框比画面
    //      小一圈，点在按钮上会被判成"点在弹窗外面"，press 一到弹窗就自己关掉。
    anchors.centerIn: Overlay.overlay
    bottomMargin: KeyPad.active ? KeyPad.panelHeight : 0
    height: (header ? header.implicitHeight : 0) + (contentItem ? contentItem.implicitHeight : 0)
          + (footer ? footer.implicitHeight : 0) + topPadding + bottomPadding
    width: Math.min(dlg.w, Overlay.overlay ? Overlay.overlay.width * 0.84 : dlg.w)

    // 弹窗关掉（验证通过、点取消）就把键盘收走，否则框没了键盘还赖在屏底
    onAboutToHide: KeyPad.detach()

    // 新调用方直接登记输入框，避免依赖对象树层级；未登记时保留旧版递归回退。
    property var focusTarget: null
    // 弹窗一打开就把焦点交给第一个输入框 —— Input 获焦会触发 KeyPad.attach，
    // 键盘随弹窗一起出来。否则用户点了「输入密码」还要再点一下框才弹键盘。
    // ★ G-192（2026-12-10，层级敏感，短期保留）：同样是"运行时递归遍历对象树找控件"。
    //   判据是 c.echoMode !== undefined（TextInput/TextEdit 家族独有），所以：
    //   ① 传普通 Label 进来不会命中（正确）；② 但若哪天把输入框包进自定义组件且
    //     该组件没把 echoMode 透出去，这里就静默找不到 —— 现象是"打开弹窗键盘不弹"，
    //      看起来像键盘坏了。改控件层级/换输入组件后，先手动验一次键盘是否自动弹出。
    function focusFirstInput(item) {
        if (!item || item.children === undefined) return false
        for (var i = 0; i < item.children.length; ++i) {
            var c = item.children[i]
            if (!c) continue
            if (c.echoMode !== undefined && c.visible && c.enabled) {
                c.forceActiveFocus()
                KeyPad.attach(c)   // 直接绑定，绕开 activeFocusChanged 可能不触发（密码框实测）
                return true
            }
            if (focusFirstInput(c)) return true
        }
        return false
    }
    // 用 onOpenedChanged 而不是 onOpened：外部实例常写 onOpened（如重置提示文字），
    // 同名声明式 handler 会互相覆盖；属性变化信号不会冲突。
    onOpenedChanged: {
        if (!opened) return
        // ★ G-191（2026-12-10）：本组件的高度是"header + contentItem.implicitHeight +
        //   footer + padding"算出来的。页面若把普通 Item 当 contentItem 传进来
        //   （Item 没有 implicitHeight），算出 h≈0，弹窗塌成一条线，且没有任何提示 ——
        //   现象是"点了没反应"，排查方向全错。打开时直接把这个条件喊出来。
        if (dlg.contentItem && dlg.contentItem.implicitHeight <= 0)
            console.warn("[DialogCard] contentItem.implicitHeight = 0，弹窗高度会塌陷（标题:"
                         + dlg.title + "）—— 请传 ColumnLayout 这类有 implicitHeight 的容器")
        Qt.callLater(function() {
            if (dlg.focusTarget && dlg.focusTarget.visible && dlg.focusTarget.enabled) {
                dlg.focusTarget.forceActiveFocus()
                KeyPad.attach(dlg.focusTarget)
            } else {
                dlg.focusFirstInput(dlg.contentItem)
            }
        })
    }

    background: Panel {}

    // 遮罩 45%：30% 时背后的表格文字还清清楚楚，弹窗像贴纸而不是浮层
    Overlay.modal: Rectangle { color: Theme.scrim }

    header: Item {
        id: head
        readonly property bool hasTitle: dlg.title !== ""
        visible: hasTitle
        implicitWidth: 240
        // 标题 18px + 上下 26：标题区与正文区之间要能看出分层
        implicitHeight: hasTitle ? headLabel.implicitHeight + 26 : 0

        Label {
            id: headLabel
            anchors {
                left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                leftMargin: dlg.inset; rightMargin: dlg.inset
            }
            text: dlg.title
            font.pixelSize: 18
            font.bold: true
            color: Theme.ink
            elide: Text.ElideRight
        }
        // 标题下的发丝线：把"框"和"内容"分层，不靠底色差
        Rectangle {
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            visible: head.hasTitle
            height: 1
            color: Theme.line2
        }
    }

    footer: Item {
        id: foot
        readonly property bool hasButtons: dlg.buttons !== "none"
        visible: hasButtons
        implicitWidth: footRow.implicitWidth
        // 高度里带 20 的上留白：按钮条不与正文末行贴在一起
        implicitHeight: hasButtons ? footRow.implicitHeight + 20 : 0

        RowLayout {
            id: footRow
            anchors { right: parent.right; rightMargin: dlg.inset
                      bottom: parent.bottom; bottomMargin: dlg.inset }
            spacing: 12

            Btn {
                visible: dlg.buttons === "okcancel"
                text: dlg.cancelText
                variant: "outline"
                fs: 15
                // 等宽 + 不可压：窄框里 preferredWidth 会被 RowLayout 吃掉
                Layout.preferredWidth: 112
                Layout.minimumWidth: 112
                onClicked: dlg.reject()
            }
            Btn {
                visible: dlg.buttons === "okcancel"
                text: dlg.okText
                variant: dlg.mode === "danger" ? "danger" : "primary"
                tone: Theme.primaryFill
                fs: 15
                Layout.preferredWidth: 120
                Layout.minimumWidth: 120
                onClicked: dlg.accept()
            }
            Btn {
                visible: dlg.buttons === "close"
                text: dlg.closeText
                variant: "outline"
                fs: 15
                Layout.preferredWidth: 152
                Layout.minimumWidth: 152
                onClicked: dlg.reject()
            }
        }
    }
}
