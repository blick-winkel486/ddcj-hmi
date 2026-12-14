import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 统一按钮：5 种层级，靠"底色/描边/文字色"区分，不靠阴影和渐变
//   primary      实心（只给本页唯一的主操作）
//   dangerOutline 白底红描边（高风险但不主动点的操作）
//   outline      白底灰描边
//   neutral      浅灰底（次级操作）
//   ghost        纯文字（最轻）
// ★ 最小高度 52：屏幕装在柜面上方，人是仰角向上伸手点的（肩部以上前伸），
//   触控精度比平视下垂手差得多 —— 44 的"通用下限"在这个安装位置不够，取 52。
//   底部导航（手最自然的区域）是全宽整块，不受此限。
// ============================================================
Button {
    id: b
    property string variant: "neutral"
    property string iconName: ""
    // ★ 2026-11-23 银框深屏：tone 只给 primary 当填充色（默认主色）。
    //   危险类变体（dangerText/dangerOutline）忽略 tone、恒用 Theme.danger ——
    //   原来 tone 默认是 danger，导致"启动"这种主操作不写 tone 就变成红按钮：
    //   亮红填充 + 白字只有 2:1，语义也错（启动不是危险动作）。
    property color tone: Theme.primaryFill
    property int fs: 15
    // dangerText：只写字、不要底和框 —— 一整列"删除"全给红框会把页面染成告警色

    // 52px 是热区下限，内容增高时只能继续增大，不能被文字或图标压小。
    implicitHeight: Math.max(52, contentItem.implicitHeight + topPadding + bottomPadding)
    padding: 0
    font.pixelSize: fs
    font.letterSpacing: 0.6
    font.bold: variant === "primary" || variant === "danger"

    // ★ 2026-11-24 禁用态改"退色"而不是"降透明"：
    //   原来整颗按钮 opacity 0.45，实心底降到半透明后叠在浅灰页上就是一大块淡粉/淡蓝，
    //   "遥控分闸"在断链时看着像一条告警带 —— 比真告警还显眼，语义完全反过来。
    //   ISA-101 的做法是让不可操作的控件"退回背景"，不是让它变成一个更淡的彩色块。
    readonly property color _fg: !b.enabled              ? Theme.ink3
                               : variant === "primary"        ? Theme.onSolid
                               : variant === "danger"         ? Theme.onSolid
                               : variant === "dangerText"     ? Theme.danger
                               : variant === "dangerOutline"  ? Theme.danger
                               : variant === "warnOutline"    ? Theme.warn
                               : variant === "cyanOutline"    ? Theme.primary
                               : variant === "outline"        ? Theme.ink2
                               : variant === "ghost"          ? Theme.ink2
                               : Theme.ink

    background: Rectangle {
        radius: Theme.rBtn
        // ★ 按压反馈：原来按下没有任何视觉响应，触屏上"我点到了吗"全靠猜。
        //   实心款压暗 12%，浅底款压一层灰 —— 不用阴影/渐变，只是换一层平色。
        // outline = 白底 + 发丝边；neutral = 内嵌浅灰底、无边（次级操作）。
        // danger = 实心危险底，只给"清除/删除"这类不可逆确认的确定键。
        color: !b.enabled ? ((b.variant === "ghost" || b.variant === "dangerText")
                             ? "transparent" : Theme.surface2)
             : b.variant === "primary"        ? (b.pressed ? Qt.darker(b.tone, 1.12) : b.tone)
             : b.variant === "danger"         ? (b.pressed ? Qt.darker(Theme.dangerFill, 1.12)
                                                          : Theme.dangerFill)
             : b.variant === "dangerOutline"  ? (b.pressed ? Theme.dangerSoft : Theme.surface)
             : b.variant === "warnOutline"    ? (b.pressed ? Theme.warnSoft : Theme.surface)
             : b.variant === "cyanOutline"    ? (b.pressed ? Theme.cyanBg : Theme.surface2)
             : (b.variant === "ghost" || b.variant === "dangerText") ? (b.pressed ? Theme.dangerSoft : "transparent")
             : b.variant === "outline"        ? (b.pressed ? Theme.surface2 : Theme.surface)
             :                                  (b.pressed ? Theme.surface : Theme.surface2)
        // ★ 中性/描边款一律给 1px 描边：浅灰页面上纯浅灰底按钮
        //   压上去几乎看不见（实测"带电检测自检"看着像一行文字）。
        border.width: !b.enabled ? ((b.variant === "ghost" || b.variant === "dangerText") ? 0 : 1)
                     : (b.variant === "dangerOutline" || b.variant === "warnOutline"
                       || b.variant === "cyanOutline" || b.variant === "outline") ? 1 : 0
        border.color: !b.enabled ? ((b.variant === "ghost" || b.variant === "dangerText")
                                    ? "transparent" : Theme.line)
                    : b.variant === "dangerOutline" ? Theme.danger
                    : b.variant === "warnOutline"   ? Theme.warn
                    : b.variant === "cyanOutline"   ? Theme.primaryEdge
                    : (b.variant === "ghost" || b.variant === "dangerText") ? "transparent"
                    : Theme.line
        // 按压反馈 120ms 平色过渡：软件渲染下只做颜色插值，不碰阴影/渐变。
        Behavior on color { ColorAnimation { duration: 120 } }
    }

    // ★ contentItem 必须再包一层 Item：Control 会用自己的几何 fill contentItem，
    //   直接把 Row 当 contentItem 时它的 anchors.centerIn 会被覆盖，Row 从按钮
    //   左上角开始排 → 文字整体偏左（文件管理的「导出/删除」、空态的「刷新列表」
    //   都中过这个招，截图里文字贴着左边框）。
    //   包一层后 Item 被 fill，Row 在 Item 里 centerIn，才是真居中。
    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight

        Row {
            id: row
            anchors.centerIn: parent
            spacing: b.iconName !== "" ? 7 : 0
            Icon {
                name: b.iconName
                color: b._fg
                width: 17; height: 17
                visible: b.iconName !== ""
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                text: b.text
                color: b._fg
                font.pixelSize: b.fs
                font.bold: b.font.bold
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
}
