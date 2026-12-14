import QtQuick 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 安全操作（参考稿 slide 15）
//   挂牌 / 摘牌、禁止合闸、验电自检、柜内照明。
// 全部高风险动作仍走 AppCore.requestFaceAuth（人脸/密码二次确认）。
// ★ 遥控分闸（remoteTrip）已按参考稿从界面移除：点表没有下发目标，
//   保留按钮只会让操作员白跑一趟认证 —— 需要恢复时在台账 Q9 补点表后再加。
// ============================================================
PageBase {
    id: page
    title: "安全操作"
    contentSpacing: 12
    bottomPad: 12
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("系统")

    // ★ 第二轮审计 K05（2026-12-12）：安全页的三个按钮原来只读 controlEnabled
    //   （初值 true、markUnknown 不清它），断链后仍可点「挂牌/禁止合闸/自检」。
    //   现在统一走 controlReady（comm && dataFresh && enabledKnown && enabled）。
    readonly property bool ctlReady: AppCore.model.controlReady
                                     && AppCore.model.deviceStatus.comm === true
    readonly property var ctl: AppCore.model.control
    readonly property bool noCloseOn: ctl && ctl.noClose === true
    readonly property bool listedOn:  ctl && ctl.listed === true
    readonly property bool known: AppCore.model.stateKnown
    readonly property bool lightOn: known && AppCore.model.deviceStatus.light === true

    // ★ 第二轮审计 K07（2026-12-12）：**不再只读两个布尔**。
    //   原文缺陷：本页只看 ctl.listed / ctl.noClose，于是
    //     · 外部机械挂牌（0x0104=3 而本机掩码为空）显示成"未挂牌"，还引导再挂一次；
    //     · 线圈 13 无回读位，上电默认 false 就显示"已解除"（那是没下发过）；
    //     · listingUnknown 只有一次图在用、noCloseVerified 从来没人读。
    //   现在状态文字全部由后端算好（listing_state.h 纯判据 + 两个 Q_PROPERTY），
    //   页面只负责显示，不再自己拼条件 —— 拼一遍就多一处会与后端不一致的地方。
    readonly property int  listedSt:  AppCore.model.listedState
    readonly property int  noCloseSt: AppCore.model.noCloseState
    // 取值见 listing_state.h：挂牌 0=Unknown 1=NotListed 2=Listed 3=SourceUnknown 4=NotVerified
    //                        禁止合闸 0=Unknown 1=Applied 2=Released 3=NotVerified
    readonly property bool listedDefinite:  (listedSt === 1 || listedSt === 2)
    readonly property bool listedUnknown:   (listedSt === 0)
    readonly property bool listedSourceBad: (listedSt === 3)
    readonly property bool listedPending:   (listedSt === 4)
    readonly property bool noClosePending:  (noCloseSt === 3)
    readonly property bool noCloseUnknown:  (noCloseSt === 0)

    // 挂牌动作方向：只有"明确已挂牌"才给摘牌入口；其余一律给挂牌入口。
    readonly property bool wantUnlist: (listedSt === 2)

    Text {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        text: "危险操作需二次确认并校验管理员权限"
        color: Theme.ink3
        font.pixelSize: 12
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 158
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 10
            RowLayout {
                Layout.fillWidth: true
                Text { text: "挂牌 / 摘牌"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Chip {
                    // ★ K07：五种状态各有自己的文字与色调，不再二选一。
                    //   灰 = 不知道；琥珀 = 来源不明；青 = 已下发未确认；warn = 确已挂牌。
                    text: AppCore.model.listedStateText
                    tone: page.listedSourceBad ? "warn"
                        : (page.listedDefinite ? (page.listedSt === 2 ? "warn" : "neutral")
                                               : "neutral")
                }
            }
            Text {
                Layout.fillWidth: true
                // ★ K07：来源不明时必须点明"外部机械挂牌"这个真实原因，
                //   否则操作员会以为是屏坏了。Q8 未决，屏侧只能提示柜前确认。
                text: page.listedSourceBad
                      ? "0x0104 显示有人操作，但本机没有下发记录 —— 可能是柜内机械挂牌（Q8）。请到柜前确认后再动作。"
                      : (page.listedPending
                         ? "挂牌指令已下发，等待主板回读确认…"
                         : (page.listedUnknown
                            ? "尚未读到挂牌状态（上电窗口或链路中断），当前值未知。"
                            : "禁止合闸有人操作 · 线圈 14"))
                color: page.listedSourceBad ? Theme.warn : Theme.ink3
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }
            Btn {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                variant: "warnOutline"
                fs: 14
                // ★ K07：动作方向跟着**状态**走，不跟"布尔取反"走。
                //   来源不明时不能给"摘牌"（会下发一个取消错目标的指令）。
                text: page.wantUnlist ? "摘牌" : "挂牌"
                enabled: page.ctlReady && !page.listedPending
                onClicked: AppCore.requestFaceAuth(
                    page.wantUnlist ? "摘牌" : "挂牌",
                    page.wantUnlist ? "listing_off" : "listing_on")
            }
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 158
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 10
            RowLayout {
                Layout.fillWidth: true
                Text { text: "禁止合闸"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Chip {
                    // ★ K07：线圈 13 **没有回读位**，所以永远不可能显示"确定的已解除"。
                    //   文案里刻意带"未确认"三字 —— 这是原文"线圈 13 上电和断链恢复后
                    //   不得显示确定已解除"的落点。
                    text: AppCore.model.noCloseStateText
                    tone: page.noClosePending ? "neutral"
                        : (page.noCloseSt === 1 ? "bad" : "neutral")
                }
            }
            Text {
                Layout.fillWidth: true
                text: page.noClosePending
                      ? "禁止合闸指令已下发，等待主板回执…"
                      : (page.noCloseUnknown
                         ? "尚未读到控制状态（上电窗口或链路中断），当前值未知。"
                         : "投入 / 解除闭锁 · 线圈 13（主板无回读位，解除后仍显示「未确认」——须柜前核对）")
                color: page.noCloseUnknown ? Theme.warn : Theme.ink3
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }
            Btn {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                variant: "dangerOutline"
                fs: 14
                // ★ K07：只有"屏侧确实下发过投入"才给"解除"入口；
                //   Unknown（不知道）时给"投入"入口 —— 因为投一次闭锁永远是安全方向，
                //   而"解除一个来源不明的闭锁"是危险方向。
                text: (page.noCloseSt === 1) ? "解除闭锁" : "投入闭锁"
                enabled: page.ctlReady && !page.noClosePending
                onClicked: AppCore.requestFaceAuth(
                    (page.noCloseSt === 1) ? "禁止合闸 解除" : "禁止合闸 投入",
                    (page.noCloseSt === 1) ? "noClose_off" : "noClose_on")
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 52
        visible: page.known && AppCore.model.deviceStatus.almFault === true
        radius: Theme.rBtn; color: Theme.dangerSoft; border.width: 1; border.color: Theme.danger
        Text {
            anchors.centerIn: parent; width: parent.width - 20
            text: "主板自检故障（0x0101.15）：请保持闭锁并检查装置"
            horizontalAlignment: Text.AlignHCenter
            color: Theme.danger; font.pixelSize: 13; font.bold: true
            wrapMode: Text.WordWrap
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 158
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 10
            Text { text: "验电自检"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
            Text {
                Layout.fillWidth: true
                text: !page.known ? "故障状态未知" : (AppCore.model.deviceStatus.almFault === true
                      ? "主板已置故障位并保持闭锁；排除故障前不要解除闭锁"
                      : "启动带电检测回路 · 线圈 11（异常时置故障位并保持闭锁）")
                color: page.known && AppCore.model.deviceStatus.almFault === true ? Theme.danger : Theme.ink3
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }
            Btn {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                variant: "cyanOutline"
                fs: 14
                text: "启动带电检测自检"
                enabled: page.ctlReady
                onClicked: AppCore.requestFaceAuth("带电检测自检", "selfcheck")
            }
        }
    }

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 158
        ColumnLayout {
            anchors.fill: parent; anchors.margins: 16; spacing: 10
            RowLayout {
                Layout.fillWidth: true
                Text { text: "柜内照明"; color: Theme.ink; font.pixelSize: 17; font.bold: true }
                Item { Layout.fillWidth: true }
                Chip {
                    text: !page.known ? "未知" : (page.lightOn ? "已点亮" : "已熄灭")
                    tone: !page.known ? "warn" : (page.lightOn ? "ok" : "neutral")
                }
            }
            Text {
                Layout.fillWidth: true
                text: "线圈 5 · 照明不受自动模式限制"
                color: Theme.ink3; font.pixelSize: 12
            }
            Btn {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                variant: "cyanOutline"
                fs: 14
                text: !page.known ? "状态未知" : (page.lightOn ? "熄灭" : "点亮")
                enabled: page.ctlReady
                onClicked: AppCore.model.setManualOutput(4, !page.lightOn)
            }
        }
    }
}