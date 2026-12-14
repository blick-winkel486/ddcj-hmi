import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 统一开关（2026-11-23）
// ------------------------------------------------------------
// Qt Basic 的 Switch 在这套浅灰底上有两个硬问题（滚动帧实测，见归档 08_功能设置_滚1）：
//   1) 关态轨道是深灰近黑 —— 全屏最重的墨块给了一个"没有开启"的状态，层级反了；
//   2) 文字被 elide 成"…"：装置状态页 5 行"自动/手动"从来没显示出来过，
//      只剩一个点，等于把状态词丢了。
// 这里把轨道/滑块几何写死，文字不再参与挤压。
// ★ 状态靠"轨道色 + 滑块左右"双线索，不靠单一颜色（色盲与柜前反光都能读）。
// ★ 保留 Switch 全部接口（checked / text / onToggled / enabled），换根名即可。
// ============================================================
Switch {
    id: sw
    spacing: 8
    font.pixelSize: 13

    // 禁用态统一走退灰（字/滑块退 ink3、轨道退 surface2、描边退 line），不用 opacity（口径见 84d7e44，与 Btn 一致）
    indicator: Rectangle {
        id: track
        // 轨道放左边、文字跟其后 —— 和页面里"开关 + 状态词"的读序一致
        x: 0
        y: (sw.height - height) / 2
        width: 40; height: 22; radius: 11
        color: !sw.enabled ? Theme.surface2
             : sw.checked ? Theme.primaryFill : Theme.canvas
        border.width: 1
        border.color: sw.checked && sw.enabled ? Theme.primaryFill : Theme.line

        Rectangle {
            width: 16; height: 16; radius: 8; y: 3
            x: sw.checked ? track.width - width - 3 : 3
            // 开：主色底 + 实白滑块；关：浅底 + 墨色滑块 —— 两态都够对比；禁用一律退灰
            color: sw.checked && sw.enabled ? Theme.onSolid : Theme.ink3
            border.width: 1
            border.color: !sw.enabled ? Theme.surface2
                        : sw.checked ? Theme.primaryFill : Theme.canvas
        }
    }

    contentItem: Text {
        leftPadding: sw.indicator.width + sw.spacing
        text: sw.text
        // ★ 不能写 `font: sw.font` 再补 `font.bold` —— 值类型属性先整组赋值、
        //   之后又改子属性，QML 报 "Property has already been assigned a value"，
        //   整个 Toggle 类型不可用，连带页面 Loader.item 为 null（实测踩过）。
        font.pixelSize: 13
        font.bold: true
        color: sw.enabled ? Theme.ink2 : Theme.ink3
        verticalAlignment: Text.AlignVCenter
        // ★ 不写 ElideRight：宁可溢出也不把"自动/手动"缩成一个点
        elide: Text.ElideNone
    }
}
