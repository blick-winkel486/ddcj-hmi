import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 装置状态: 参考竞品说明书 §5.3「装置状态」设计
//   - 两路温湿度(断路器室/电缆室)
//   - 继电器输出指示(加热1/2、排风、除湿、照明、告警 + 带电闭锁), 红=闭合 绿=断开
//   - 底部 7 路开关量输入(合/分/试验/工作/接地/储能/备用)
//   - 外设在线状态 / 通信状态
// 数据来自 C++ SwitchBoardModel(deviceStatus), 字段对齐 JCZD7_TPCX 现状基线 + 需求确认文档
//
// ★ 2026-11-20 改版：收敛到统一设计语言（Card/Chip/Btn 组件 + ink 字色体系）。
//   视觉规则：页面标题深墨色；主色蓝只出现在按钮与激活态；字色只取 ink/ink2/ink3 三档。
PageBase {
    title: "系统信息"
    contentSpacing: 12
    bottomPad: 8
    id: page
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("系统")
    property var st: AppCore.model.deviceStatus
    readonly property bool known: AppCore.model.stateKnown



    // ---------- 卡片1: 温湿度监测(2 路) ----------
    // ★ 未在线不显示数值（2026-10-30 真机暴露）：0x0107~0x010A 全 0（没接传感器）
    //   时显示「0.0 ℃」并标「正常」比 "--" 更误导。
    //   规则：在线位(0x0106)为 1 才显示数值，否则一律 "--"，状态标「未接」。
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: c1.implicitHeight + 32

        ColumnLayout {
            id: c1; x: 16; y: 16; width: parent.width - 32; spacing: 12

            RowLayout {
                Layout.fillWidth: true
                Label { text: "温湿度监测"; font.pixelSize: 16; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
                Label {
                    text: "越限: 温 > " + AppCore.subsys.settings["envTempAlarm"]
                          + "℃ / 湿 > " + AppCore.subsys.settings["envHumAlarm"] + "%RH"
                    font.pixelSize: 12; color: Theme.ink3
                }
            }

            RowLayout {
                spacing: 12; Layout.fillWidth: true

                Repeater {
                    model: [
                        { name: "断路器室", on: st.pWsd1, t: st.temp1, h: st.hum1, alm: page.known && (st.almT1 || st.almH1) },
                        { name: "电缆室",   on: st.pWsd2, t: st.temp2, h: st.hum2, alm: page.known && (st.almT2 || st.almH2) }
                    ]
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 128
                        radius: Theme.rBtn
                        color: Theme.surface2
                        border.width: 1
                        border.color: modelData.alm
                                ? Theme.danger
                                : Theme.line

                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 12

                            GaugeRing {
                                size: 84
                                label: "温度"
                                value: modelData.t
                                min: 0; max: 80
                                threshold: AppCore.subsys.settings["envTempAlarm"]
                                unit: "℃"
                                online: page.known && modelData.on
                                alarm: page.known && modelData.alm
                                valuePx: 20
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 8
                                RowLayout {
                                    Layout.fillWidth: true
                                    Label { text: modelData.name; font.pixelSize: 14; color: Theme.ink2 }
                                    Item { Layout.fillWidth: true }
                                    Chip {
                                        dotVisible: false
                                        text: !page.known ? "未知" : (!modelData.on ? "未接" : (modelData.alm ? "越限" : "正常"))
                                        tone: !page.known ? "warn" : (!modelData.on ? "neutral" : (modelData.alm ? "bad" : "ok"))
                                    }
                                }
                                RowLayout {
                                    spacing: 6
                                    Label { text: "湿度"; font.pixelSize: 12; color: Theme.ink3 }
                                    Label {
                                        text: page.known && modelData.on ? ("" + modelData.h + " %RH") : "-- %RH"
                                        font.pixelSize: 18; font.bold: true
                                        color: !modelData.on ? Theme.muted : Theme.ink2
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ---------- 卡片2: 继电器输出 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: c2.implicitHeight + 32

        ColumnLayout {
            id: c2; x: 16; y: 16; width: parent.width - 32; spacing: 10

            Label { text: "继电器输出"; font.pixelSize: 16; font.bold: true; color: Theme.ink }

            // ★ 8 路必须用同一个 GridLayout：之前带电闭锁/闭锁继电器是单独的
            //   RowLayout + pillW 170（其余 150），列边界与上两行错开 16px
            GridLayout {
                columns: 3; rowSpacing: 10; columnSpacing: 12; Layout.fillWidth: true
                StatusPill { label: "加热1";  closed: st.heat1;  known: page.known }
                StatusPill { label: "加热2";  closed: st.heat2;  known: page.known }
                StatusPill { label: "排风";   closed: st.fan;     known: page.known }
                StatusPill { label: "除湿";   closed: st.dehumid; known: page.known }
                StatusPill { label: "照明";   closed: st.light;   known: page.known }
                StatusPill { label: "告警";   closed: st.alarm;   known: page.known }
                StatusPill { label: "带电闭锁触点"; closed: st.lockClosed; known: page.known }
                StatusPill { label: "闭锁继电器";   closed: st.lockAction; known: page.known }
            }
        }
    }

    // ---------- 卡片3: 开关量输入(7 路) ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: c3.implicitHeight + 32

        ColumnLayout {
            id: c3; x: 16; y: 16; width: parent.width - 32; spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Label { text: "开关量输入"; font.pixelSize: 16; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
                Label { text: "7 路"; font.pixelSize: 12; color: Theme.ink3 }
            }
            RowLayout {
                spacing: 8
                StatusBit { label: "合";   on: st.inClose; known: page.known }
                StatusBit { label: "分";   on: st.inOpen;  known: page.known }
                StatusBit { label: "试验"; on: st.inTest;  known: page.known }
                StatusBit { label: "工作"; on: st.inWork;  known: page.known }
                StatusBit { label: "接地"; on: st.inEarth; known: page.known }
                StatusBit { label: "储能"; on: st.inStore; known: page.known }
                StatusBit { label: "备用"; on: st.inSpare; known: page.known }
            }
        }
    }

    // ---------- 卡片4: 外设在线状态 ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: c4.implicitHeight + 32

        ColumnLayout {
            id: c4; x: 16; y: 16; width: parent.width - 32; spacing: 10

            Label { text: "外设在线状态"; font.pixelSize: 16; font.bold: true; color: Theme.ink }
            GridLayout {
                columns: 3; rowSpacing: 8; columnSpacing: 10; Layout.fillWidth: true
                StatusDot { label: "无线测温"; online: st.pWireless; known: page.known }
                StatusDot { label: "温湿度1"; online: st.pWsd1; known: page.known }
                StatusDot { label: "温湿度2"; online: st.pWsd2; known: page.known }
                StatusDot { label: "弧光";   online: st.pArc; known: page.known }
                StatusDot { label: "局放";   online: st.pPd; known: page.known }
                StatusDot { label: "烟感";   online: st.pSmoke; known: page.known }
                StatusDot { label: "触摸屏"; online: st.pTouch; known: page.known }
                StatusDot { label: "语音";   online: st.pVoice; known: page.known }
            }
            // 人体位是"有人/无人"的检出事实，不是外设健康位；无人不能显示成离线。
            RowLayout {
                Layout.fillWidth: true; spacing: 10
                Label { text: "人体感应"; font.pixelSize: 14; color: Theme.ink2 }
                Rectangle { width: 9; height: 9; radius: 4.5
                    color: !page.known ? Theme.warn : (st.pHuman ? Theme.ok : Theme.muted) }
                Text {
                    text: !page.known ? "未知" : (st.pHuman ? "有人" : "无人")
                    font.pixelSize: 14; font.bold: true
                    color: !page.known ? Theme.warn : (st.pHuman ? Theme.ok : Theme.ink2)
                }
                Item { Layout.fillWidth: true }
            }
        }
    }

    // ---------- 卡片5: 辅助功能手动控制(线圈 1~5 + 0x0018 自动/手动) ----------
    // ★ 点表约束: 加热1/加热2/除湿/排风 仅在「手动」模式下线圈才动作; 照明不受限制
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: c5.implicitHeight + 32

        ColumnLayout {
            id: c5; x: 16; y: 16; width: parent.width - 32; spacing: 8

            Label { text: "辅助功能控制"; font.pixelSize: 16; font.bold: true; color: Theme.ink }

            Repeater {
                model: [
                    { idx: 0, name: "加热 1", st: "heat1", auto: "autoHeat1" },
                    { idx: 1, name: "加热 2", st: "heat2", auto: "autoHeat2" },
                    { idx: 2, name: "除湿",   st: "dehumid", auto: "autoDehum" },
                    { idx: 3, name: "排风",   st: "fan",     auto: "autoFan" },
                    { idx: 4, name: "照明",   st: "light",   auto: "" }
                ]
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    // 运行状态点：绿色=有输出，灰色=停止（形状+颜色双线索）
                    Rectangle { width: 10; height: 10; radius: 5
                        color: st[modelData.st] === true ? Theme.ok : Theme.muted
                        Layout.alignment: Qt.AlignVCenter
                        Layout.leftMargin: 4 }
                    Label { text: modelData.name; font.pixelSize: 15; color: Theme.ink
                        Layout.preferredWidth: 62 }
                    // 自动 / 手动 模式(照明无模式位)
                    // ★ G-100：初值命令式 + controlChanged 回写收进 BoundToggle。
                    //   不能写成 checked: control[...]===true —— 用户手拨一次会撕掉绑定，
                    //   柜面/远方改模式后屏上不再回显（"假状态"事故根因）。
                    BoundToggle {
                        id: autoTg
                        visible: modelData.auto !== ""
                        text: checked ? "自动" : "手动"
                        source: AppCore.model
                        notifySignal: "controlChanged"
                        readChecked: function() { return AppCore.model.control[modelData.auto] === true }
                        enabled: AppCore.model.controlReady
                        commit: function(v) { AppCore.model.setAutoMode(modelData.idx, v) }
                        Layout.preferredWidth: 110
                    }
                    Label { visible: modelData.auto === ""; text: "手动直控"
                        font.pixelSize: 13; font.bold: true; color: Theme.ink2
                        Layout.preferredWidth: 110 }
                    Item { Layout.fillWidth: true }
                    Btn {
                        Layout.preferredHeight: 44; Layout.preferredWidth: 88
                        // 运行中→"停止"用中性；停止中→"启动"是主动作，用实心
                        variant: st[modelData.st] === true ? "neutral" : "primary"
                        text: st[modelData.st] === true ? "停止" : "启动"
                        fs: 14
                        enabled: AppCore.model.controlReady
                        onClicked: AppCore.model.setManualOutput(modelData.idx,
                                                                 !(st[modelData.st] === true))
                    }
                }
            }
        }
    }

    // ---------- 卡片6: 系统信息(点表 P10: 0x003A / 0x0000 / 0x0001 / 0x0106) ----------
    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.bottomMargin: 8
        Layout.preferredHeight: c6.implicitHeight + 32

        ColumnLayout {
            id: c6; x: 16; y: 16; width: parent.width - 32; spacing: 8

            Label { text: "系统信息"; font.pixelSize: 16; font.bold: true; color: Theme.ink }

            RowLayout {
                // ★ 列宽必须容得下最长标签「对外 485 波特率」——
                //   原来写 96 时文字溢出压到数值上糊成一片，118 保证两行列对齐
                Label { text: "软件版本"; font.pixelSize: 14; color: Theme.ink3; Layout.preferredWidth: 118 }
                Label { text: AppCore.model.softVer; font.pixelSize: 14; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
                Label { text: "模块地址"; font.pixelSize: 14; color: Theme.ink3 }
                Label { text: AppCore.model.control.moduleAddr; font.pixelSize: 14; font.bold: true; color: Theme.ink }
            }
            RowLayout {
                Label { text: "对外 485 波特率"; font.pixelSize: 14; color: Theme.ink3; Layout.preferredWidth: 118 }
                Label { text: AppCore.subsys.settings["baud"]; font.pixelSize: 14; font.bold: true; color: Theme.ink }
                Item { Layout.fillWidth: true }
                Label { text: "主板时钟"; font.pixelSize: 14; color: Theme.ink3 }
                Label { text: AppCore.model.boardClock; font.pixelSize: 14; font.bold: true; color: Theme.ink }
            }
        }
    }
}
