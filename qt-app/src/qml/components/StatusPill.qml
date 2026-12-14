import QtQuick 2.15
import QtQuick.Controls 2.15

// ============================================================
// 继电器输出指示（设计系统 A）
//   闭合 = 浅红底 + 1px 红线 + 红点 + 红字；断开 = 灰底 + 灰点 + 墨字。
//   ★ 不再用 150×54 的饱和红实心：8 块里有两块闭合时，整页最亮的面积
//     被两个"状态"吃掉，反而看不出重点。状态用「点 + 字 + 底」三线索。
// 对外接口：label / closed / known / pillW / pillH；known=false 显示未知
// ============================================================
Item {
    id: root
    property string label: "继电器"
    property bool closed: false
    property bool known: true
    property int pillW: 150
    property int pillH: 48

    width: pillW
    height: pillH + 20

    Column {
        spacing: 4
        Label {
            text: root.label
            font.pixelSize: 12
            color: Theme.ink3
        }
        Rectangle {
            width: root.pillW; height: root.pillH; radius: Theme.rBtn
            color: Theme.surface2
            border.width: 1
            border.color: !root.known ? Theme.warn
                                      : (root.closed ? Theme.danger : Theme.line)

            Row {
                anchors.centerIn: parent
                spacing: 8
                Rectangle {
                    width: 8; height: 8; radius: 4
                    anchors.verticalCenter: parent.verticalCenter
                    color: !root.known ? Theme.warn : (root.closed ? Theme.danger : Theme.muted)
                }
                Label {
                    text: !root.known ? "未知" : (root.closed ? "闭合" : "断开")
                    font.pixelSize: 16
                    font.bold: true
                    font.letterSpacing: 0.6
                    color: !root.known ? Theme.warn : (root.closed ? Theme.danger : Theme.ink2)
                }
            }
        }
    }
}
