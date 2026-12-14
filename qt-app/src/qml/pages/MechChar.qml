import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 机械特性(§5.7): 监测断路器分合闸次数、电流大小、时长、速度; 据以判断使用寿命
// 数据: AppCore.subsys.mechRecords[{time,op,current,duration,speed}]  (index 0 = 最近一条)
// ★ 驱动接口: 真机由断路器状态采集写 pushMech({...})
// 排版(2026-10-24 重构): 原版内容仅 380/868, 底部大半空白。现: 汇总卡扩为 4 指标,
//   新增"特性趋势"图(真实记录绘制的电流/时长/速度), 记录卡 fillHeight 均分剩余高度。
PageBase {
    title: "机械特性"
    contentSpacing: 14
    fillHeight: true
    id: page
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("数据")
    property var mech: AppCore.subsys.mechRecords

    DataSubNav { active: "机械特性" }

    // ---------- 汇总: 4 指标 ----------
    // 2026-12-10 / G-091：手写卡片改统一 Card（圆角/描边/顶光跟全站一致）
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 104
        RowLayout { anchors.fill: parent; anchors.margins: 16; spacing: 8
            ColumnLayout { spacing: 4; Layout.fillWidth: true
                Label { text: "本机保留记录"; font.pixelSize: 12; color: Theme.muted }
                Label { text: mech.length + " 次"; font.pixelSize: 22; font.bold: true; color: Theme.primary } }
            Item { Layout.fillWidth: true }
            ColumnLayout { spacing: 4
                Label { text: "最近电流"; font.pixelSize: 12; color: Theme.muted }
                Label { text: (mech.length ? mech[0].current.toFixed(1) : "--") + " A"
                    font.pixelSize: 22; font.bold: true; color: Theme.primary } }
            Item { Layout.fillWidth: true }
            ColumnLayout { spacing: 4
                Label { text: "最近时长"; font.pixelSize: 12; color: Theme.muted }
                Label { text: (mech.length ? mech[0].duration : "--") + " ms"
                    font.pixelSize: 22; font.bold: true; color: Theme.primary } }
            Item { Layout.fillWidth: true }
            ColumnLayout { spacing: 4
                Label { text: "最近速度"; font.pixelSize: 12; color: Theme.muted }
                Label { text: (mech.length ? mech[0].speed.toFixed(1) : "--") + " m/s"
                    font.pixelSize: 22; font.bold: true; color: Theme.ok } }
        }
    }

    // ---------- 特性趋势(电流/时长/速度, 真实记录) ----------
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 210
        ColumnLayout { anchors.fill: parent; anchors.margins: 14; spacing: 6
            RowLayout { spacing: 16
                Label { text: "分合闸特性趋势"; font.pixelSize: 16; font.bold: true; color: Theme.primary }
                Item { Layout.fillWidth: true }
                Rectangle { width: 12; height: 4; radius: 2; color: Theme.primary }
                Label { text: "电流"; font.pixelSize: 12; color: Theme.muted }
                Rectangle { width: 12; height: 4; radius: 2; color: Theme.warn }
                Label { text: "时长"; font.pixelSize: 12; color: Theme.muted }
                Rectangle { width: 12; height: 4; radius: 2; color: Theme.ok }
                Label { text: "速度"; font.pixelSize: 12; color: Theme.muted }
            }
            Canvas {
                id: trendCv
                Layout.fillWidth: true; Layout.fillHeight: true
                // 页面常驻复用，onPaint 只在被显式请求时才跑：
                // 不挂这个 Connections，新分合闸记录推上来后曲线会冻在进页面那一刻，
                // 现场刚做完分合闸试验看到图不动，会误判成"主板没上报"。
                Connections {
                    target: AppCore.subsys
                    function onMechChanged() { trendCv.requestPaint() }
                }
                onPaint: {
                    var ctx = getContext("2d");
                    ctx.clearRect(0, 0, width, height);
                    var n = mech.length;
                    if (n < 2) {
                        ctx.fillStyle = Theme.muted; ctx.font = "13px sans-serif";
                        ctx.fillText("记录不足, 暂无趋势", 12, height / 2);
                        return;
                    }
                    var iMax = 0, tMax = 0, vMax = 0, i, j;
                    for (i = 0; i < n; ++i) {
                        iMax = Math.max(iMax, mech[i].current);
                        tMax = Math.max(tMax, mech[i].duration);
                        vMax = Math.max(vMax, mech[i].speed);
                    }
                    var series = [
                        // 曲线色只能用数据色：原来借 Theme.surface2（深底时近乎黑所以看得见），
                        // 换浅底后它是"比卡片沉一档的灰"，电流曲线直接消失。
                        { key: "current",  max: iMax || 1, color: Theme.primary },
                        { key: "duration", max: tMax || 1, color: Theme.warn },
                        { key: "speed",    max: vMax || 1, color: Theme.ok }
                    ];
                    // 网格
                    ctx.strokeStyle = Theme.line2; ctx.lineWidth = 1;
                    for (var g = 1; g <= 3; ++g) {
                        var gy = height * g / 4;
                        ctx.beginPath(); ctx.moveTo(0, gy); ctx.lineTo(width, gy); ctx.stroke();
                    }
                    // 三条折线(从左到右: 旧 -> 新)
                    for (var s = 0; s < series.length; ++s) {
                        var se = series[s];
                        ctx.strokeStyle = se.color; ctx.lineWidth = 2; ctx.beginPath();
                        for (var k = 0; k < n; ++k) {
                            var rec = mech[n - 1 - k];           // 倒序: 最旧在左
                            var px = (n === 1 ? width / 2 : (k / (n - 1)) * width);
                            var py = height - 8 - (rec[se.key] / se.max) * (height - 20);
                            if (k === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
                        }
                        ctx.stroke();
                        for (var k2 = 0; k2 < n; ++k2) {
                            var rec2 = mech[n - 1 - k2];
                            var px2 = (n === 1 ? width / 2 : (k2 / (n - 1)) * width);
                            var py2 = height - 8 - (rec2[se.key] / se.max) * (height - 20);
                            ctx.fillStyle = se.color;
                            ctx.beginPath(); ctx.arc(px2, py2, 3, 0, 6.28); ctx.fill();
                        }
                    }
                }
                Component.onCompleted: requestPaint()
            }
        }
    }

    // ---------- 分合闸记录(均分剩余高度) ----------
    Card {
        Layout.fillWidth: true; Layout.fillHeight: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        Layout.preferredHeight: 120
        ColumnLayout { anchors.fill: parent; anchors.margins: 14; spacing: 10
            Label { text: "分合闸记录"; font.pixelSize: 16; font.bold: true; color: Theme.primary }
            EmptyState {
                visible: mech.length === 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                icon: "grid"; iconSize: 64
                title: "暂无分合闸记录"
                body: "接上机械特性传感器并发生一次分合闸后，这里会出现记录。"
            }
            Repeater {
                model: mech
                Rectangle {
                    Layout.fillWidth: true; Layout.fillHeight: true
                    Layout.preferredHeight: 108
                    radius: 8; color: Theme.surface2; border.color: Theme.line2; border.width: 1
                    RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 12
                        ColumnLayout { spacing: 6
                            Label { text: modelData.time; font.pixelSize: 12; color: Theme.muted }
                            Rectangle { width: 62; height: 30; radius: 15
                                color: modelData.op === "合闸" ? Theme.dangerSoft : Theme.okSoft
                                Label { anchors.centerIn: parent; text: modelData.op
                                    font.pixelSize: 14; font.bold: true
                                    color: modelData.op === "合闸" ? Theme.danger : Theme.ok } } }
                        Item { Layout.fillWidth: true }
                        RowLayout { spacing: 22
                            ColumnLayout { spacing: 4
                                Label { text: "电流"; font.pixelSize: 12; color: Theme.muted }
                                Label { text: modelData.current.toFixed(1) + " A"; font.pixelSize: 19; font.bold: true; color: Theme.primary } }
                            ColumnLayout { spacing: 4
                                Label { text: "时长"; font.pixelSize: 12; color: Theme.muted }
                                Label { text: modelData.duration + " ms"; font.pixelSize: 19; font.bold: true; color: Theme.primary } }
                            ColumnLayout { spacing: 4
                                Label { text: "速度"; font.pixelSize: 12; color: Theme.muted }
                                Label { text: modelData.speed.toFixed(1) + " m/s"; font.pixelSize: 19; font.bold: true; color: Theme.ok } }
                        }
                    }
                }
            }
        }
    }
}
