import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 红外测温(§5.8, 选配): 红外热成像温度数据界面
// ★★ 当前不可达（2026-12-10 / G-039 定案：保留作选配预留，不删文件、不摘 qrc）：
//   ① 导航无入口 —— main.qml 的 sectionUrl 未登记「红外」，全仓无任何引用，本页永不实例化；
//   ② 点表无红外寄存器 —— 数据源 AppCore.subsys.infrared 只由 Mock/驱动写入，真机没有对应地址。
//   接入步骤：在 main.qml 的 sectionUrl 登记本页 + 点表补红外寄存器并接上驱动，两者缺一不可。
//   （否则勿在菜单里挂入口：本页自带独立伪色映射与 1 秒重绘 Timer，误接入即成隐患。）
// ★ 2026-12-10 / G-091：本页仍手写卡片（radius 10），随 G-039 一并处置（点表无红外寄存器，
//   本页暂从菜单移除）；本轮只登记不改结构，避免单独改一次又随 G-039 再改一次。
// 数据: AppCore.subsys.infrared = 二维温度矩阵(QVariantList<QVariantList<double>>)
// ★ 驱动接口: 真机由热成像传感器(IR 模块)写入该矩阵
// 排版(2026-10-24 重构): 原版热图卡写死 360 高, 底部空白 ~320。现: 热图卡 fillHeight
//   拉伸(伪色格随高度变大), 底部补色标图例条。
PageBase {
    title: "红外热成像"
    contentSpacing: 14
    fillHeight: true
    id: page
    property var grid: AppCore.subsys.infrared
    function maxT(){ var m=0; for(var r=0;r<grid.length;++r) for(var c=0;c<grid[r].length;++c) m=Math.max(m,grid[r][c]); return m; }
    function avgT(){ var s=0,n=0; for(var r=0;r<grid.length;++r) for(var c=0;c<grid[r].length;++c){ s+=grid[r][c]; n++; } return n? s/n:0; }
    // 与 Canvas 内一致的 25~55℃ 伪色映射(图例条复用)
    function heatColor(k){
        var R = Math.round(255*Math.min(1, Math.max(0, 2*k-0.6)));
        var G = Math.round(255*Math.min(1, Math.max(0, 2*(0.5-Math.abs(k-0.5))+0.4)));
        var B = Math.round(255*Math.min(1, Math.max(0, 1.2-2*k)));
        return "rgb("+R+","+G+","+B+")";
    }

    // ---------- 热成像图(伪色矩阵, 填满剩余高度) ----------
    Rectangle {
        Layout.fillWidth: true; Layout.fillHeight: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        radius: 10; color: Theme.surface; border.color: Theme.line; border.width: 1
        Layout.preferredHeight: 360
        Canvas {
            anchors.fill: parent; anchors.margins: 10
            onPaint: {
                var ctx = getContext("2d");
                ctx.clearRect(0,0,width,height);
                if (!grid.length) return;
                var rows = grid.length, cols = grid[0].length;
                var cw = width/cols, ch = height/rows;
                for (var r=0;r<rows;++r) for (var c=0;c<cols;++c) {
                    var t = grid[r][c];
                    var k = Math.min(1, Math.max(0,(t-25)/(55-25)));  // 25~55℃ 映射
                    ctx.fillStyle = page.heatColor(k);
                    ctx.fillRect(c*cw, r*ch, cw+1, ch+1);
                }
            }
            Timer { interval: 1000; running: page.visible; repeat: true; onTriggered: parent.requestPaint() }   // 页面常驻复用 → 不可见时别重绘
        }
    }

    // ---------- 极值 ----------
    RowLayout { Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16; spacing: 16
        Rectangle { Layout.fillWidth: true; height: 72; radius: 10; color: Theme.surface; border.color: Theme.line; border.width: 1
            RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 12
                Rectangle { width: 10; height: 40; radius: 3; color: Theme.danger; Layout.alignment: Qt.AlignVCenter }
                ColumnLayout { spacing: 3
                    Label { text: "最高温"; font.pixelSize: 12; color: Theme.muted }
                    Label { text: maxT().toFixed(1) + " ℃"; font.pixelSize: 21; font.bold: true; color: Theme.danger } }
            } }
        Rectangle { Layout.fillWidth: true; height: 72; radius: 10; color: Theme.surface; border.color: Theme.line; border.width: 1
            RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 12
                Rectangle { width: 10; height: 40; radius: 3; color: Theme.ok; Layout.alignment: Qt.AlignVCenter }
                ColumnLayout { spacing: 3
                    Label { text: "平均温"; font.pixelSize: 12; color: Theme.muted }
                    Label { text: avgT().toFixed(1) + " ℃"; font.pixelSize: 21; font.bold: true; color: Theme.ok } }
            } }
    }

    // ---------- 色标图例(25℃ -> 55℃) ----------
    Rectangle {
        Layout.fillWidth: true; Layout.leftMargin: 16; Layout.rightMargin: 16
        radius: 10; color: Theme.surface; border.color: Theme.line; border.width: 1
        Layout.preferredHeight: 64
        RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 10
            Label { text: "25℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted }
            // Canvas 画 32 段伪色渐变(Repeater 的 delegate parent 是 Repeater 而非 Row,
            // parent.width/32 宽度计算失败会整条变黑 — 2026-10-24 实测)
            Canvas {
                Layout.fillWidth: true; height: 14
                onPaint: {
                    var ctx = getContext("2d");
                    var n = 32, gw = width / n;
                    for (var i = 0; i < n; i++) {
                        ctx.fillStyle = page.heatColor(i / (n - 1));
                        ctx.fillRect(i * gw, 0, gw + 1, height);
                    }
                }
            }
            Label { text: "55℃"; font.pixelSize: 12; font.bold: true; color: Theme.muted }
        }
    }
}
