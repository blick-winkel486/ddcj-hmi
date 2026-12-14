import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// ============================================================
// 总览 · 一次系统图（参考稿 slide 1）
// ------------------------------------------------------------
// 深色页底上放一张白色"图纸卡"，线稿用浅蓝（#7EB6DE），状态色只给
// 合/分/未知三态。画法沿用 GB 单线图：母线 → 手车刀闸 → 断路器 →
// CT → 接地刀 → 电缆出线。
// ★ 挂牌/禁止合闸等操作按钮已移到「系统 → 安全操作」；
//   总览只回答"现在是什么状态"。
//
// ★ 本页是 PageBase 的有意例外（全项目唯一裸 Page 的页面），不要"顺手统一"：
//   ① 一次图是固定画布，不滚动 —— PageBase 的 Flickable + 命令式 contentHeight
//      那套滚动机制在这里是纯负担；
//   ② 页面要自己控制"白卡图纸底"的铺法（深色页底 + 居中白图纸卡），
//      与 PageBase 的通用页头/内容列节奏不同。
//   ★ G-167（2026-12-10）：网格贴图路径已收进 Theme.gridTex（与 PageBase 同源），
//     这两处只剩"铺法"这一个变量，改贴图不必再两处找字符串。
// ============================================================
Page {
    id: page
    property var pd: AppCore.model.primaryDiagram
    property var ctl: AppCore.model.control

    property int bstate: !AppCore.model.stateKnown ? -1
                         : ((pd && pd.breakerState !== undefined)
                            ? pd.breakerState : ((pd && pd.breaker) ? 1 : 0))

    readonly property int handcart: !AppCore.model.stateKnown ? -1
                                   : ((pd && pd.handcart !== undefined) ? pd.handcart : -1)
    readonly property bool earthOn:  (pd && pd.earth !== undefined) ? pd.earth === true : false
    readonly property bool stored:   (pd && pd.store !== undefined) ? pd.store === true : false
    readonly property string storedText: !AppCore.model.stateKnown ? "未知" : (stored ? "已储能" : "未储能")
    readonly property color storedColor: !AppCore.model.stateKnown ? sigUnk : (stored ? sigOn : sigOff)
    readonly property bool live:     (pd && pd.live  !== undefined) ? pd.live  === true : false
    readonly property bool liveKnown: (pd && pd.liveKnown !== undefined) ? pd.liveKnown !== false : true
    readonly property bool handWork: handcart === 0
    readonly property bool dataKnown: AppCore.model.stateKnown && liveKnown

    // 图纸配色：白纸 + 浅蓝线稿；状态色沿用配电惯例（红=合/带电，绿=分/接地）
    // ★ G-173（2026-12-10）：色值登记进 Theme.diagram*，页面不再留裸色值。
    //   注意这是**独立于状态色**的一套（Theme.diagramOn 的"红=合闸"与
    //   Theme.danger 的"红=告警"语义相反），不要互相合并或引用。
    readonly property color inkWire: Theme.diagramWire
    readonly property color inkWireDim: Theme.diagramWireDim
    readonly property color sigOn: Theme.diagramOn
    readonly property color sigOff: Theme.diagramOff
    readonly property color sigUnk: Theme.diagramUnknown
    readonly property color inkLabel: Theme.diagramLabel
    readonly property color inkValue: Theme.diagramValue

    readonly property int symLeft: 96
    readonly property int labelGap: 48
    readonly property int labelW: 92
    readonly property int cx: Math.max(150,
        Math.round((pad.width - (symLeft + labelGap + labelW)) / 2) + symLeft)
    readonly property int busY: Math.round(pad.height * 0.085)
    readonly property int handTop: Math.round(pad.height * 0.165)
    readonly property int handBot: Math.round(pad.height * 0.265)
    readonly property int brkTop: Math.round(pad.height * 0.335)
    readonly property int brkBot: Math.round(pad.height * 0.545)
    readonly property int ctY: Math.round(pad.height * 0.625)
    readonly property int ctR: 26
    readonly property int branchY: Math.round(pad.height * 0.715)
    readonly property int earthX: cx - 78
    readonly property int earthY: Math.round(pad.height * 0.855)
    readonly property int cableY: Math.round(pad.height * 0.935)

    readonly property color brkColor: bstate === 1 ? sigOn : bstate === 0 ? sigOff : sigUnk
    readonly property color handColor: handWork ? sigOn : (handcart === 1 ? sigOff : sigUnk)
    readonly property color earthColor: !dataKnown ? sigUnk : (earthOn ? sigOn : sigOff)

    readonly property bool listingWarn: AppCore.model.listingUnknown
                                        || (ctl && ctl.listingState === 3)
    function listingText() {
        switch (ctl ? ctl.listingState : 0) {
        case 1: return "送电";
        case 2: return "已接地";
        case 3: return "禁止合闸·有人操作";
        case 4: return "状态未知";
        default: return "停电";
        }
    }
    function breakerText() { return bstate === 1 ? "合闸" : bstate === 0 ? "分闸" : "未知"; }
    function handText()    { return handWork ? "工作位" : (handcart === 1 ? "试验位" : "未知"); }

    background: Rectangle {
        color: Theme.pageBg
        Image {
            anchors.fill: parent
            source: Theme.gridTex          // G-167：与 PageBase 共用同一个路径来源
            fillMode: Image.Tile
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 10

        // ---------- 白色图纸卡 ----------
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.rCard
            color: Theme.diagramPaper
            border.width: 1
            border.color: Theme.diagramPaperEdge
            clip: true

            Item {
                id: pad
                width: parent.width
                height: parent.height
                anchors.centerIn: parent

                Canvas {
                    id: dia
                    anchors.fill: parent
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    Connections {
                        target: AppCore.model
                        function onPrimaryDiagramChanged() { dia.requestPaint() }
                    }
                    Component.onCompleted: requestPaint()

                    onPaint: {
                        var ctx = getContext("2d");
                        var W = width, H = height;
                        ctx.clearRect(0, 0, W, H);

                        ctx.fillStyle = "#FFFFFF";
                        ctx.fillRect(0, 0, W, H);
                        // ★ G-202（2026-12-10，保留/后续）：网格与器件数据无关，但每次
                        //   requestPaint（一次图刷新不低）都跟着整张重画 —— 32px 网格在
                        //   软件渲染下是 ~100 条线段。收益要靠"网格与器件拆两层 Canvas"
                        //   或"网格预渲染成小图平铺"：两种都要改绘制结构（器件层坐标相对
                        //   网格层、或 Canvas 改 Image 背景），属视觉重构，本轮不动。
                        //   现阶段只在数据变化时重绘（下面的 Connections），并记录此处。
                        ctx.strokeStyle = "rgba(30,90,140,0.10)";
                        ctx.lineWidth = 1;
                        for (var gx = 32; gx < W; gx += 32) {
                            ctx.beginPath(); ctx.moveTo(gx, 0); ctx.lineTo(gx, H); ctx.stroke();
                        }
                        for (var gy = 32; gy < H; gy += 32) {
                            ctx.beginPath(); ctx.moveTo(0, gy); ctx.lineTo(W, gy); ctx.stroke();
                        }

                        var cx = page.cx;
                        var wire = page.inkWire;
                        var dim  = page.inkWireDim;

                        function seg(x1, y1, x2, y2, w, c) {
                            ctx.strokeStyle = c; ctx.lineWidth = w; ctx.lineCap = "round";
                            ctx.beginPath(); ctx.moveTo(x1, y1); ctx.lineTo(x2, y2); ctx.stroke();
                        }

                        var busC = !page.liveKnown ? wire : (page.live ? page.sigOn : dim);
                        seg(18, page.busY, W - 18, page.busY, 7, busC);
                        seg(18, page.busY - 12, 18, page.busY + 12, 4, busC);
                        seg(W - 18, page.busY - 12, W - 18, page.busY + 12, 4, busC);

                        seg(cx, page.busY, cx, page.handTop, 3, wire);

                        var hcC = page.handColor;
                        ctx.strokeStyle = hcC; ctx.fillStyle = hcC;
                        ctx.lineWidth = 3.4; ctx.lineCap = "round"; ctx.lineJoin = "round";
                        ctx.beginPath(); ctx.arc(cx, page.handTop, 4.4, 0, Math.PI * 2); ctx.fill();
                        ctx.beginPath(); ctx.arc(cx, page.handBot, 4.4, 0, Math.PI * 2); ctx.fill();
                        ctx.setLineDash((page.handcart === 0 || page.handcart === 1) ? [] : [8, 6]);
                        ctx.beginPath();
                        ctx.moveTo(cx, page.handTop);
                        if (page.handWork) {
                            ctx.lineTo(cx - 40, page.handBot - 20);
                            ctx.lineTo(cx, page.handBot);
                        } else {
                            ctx.lineTo(cx - 40, page.handBot - 36);
                        }
                        ctx.stroke();
                        ctx.setLineDash([]);

                        seg(cx, page.handBot, cx, page.brkTop, 3, wire);

                        var bC = page.brkColor;
                        if (page.bstate === 1) {
                            ctx.fillStyle = Qt.rgba(page.sigOn.r, page.sigOn.g, page.sigOn.b, 0.10);
                            ctx.fillRect(cx - 40, page.brkTop, 80, page.brkBot - page.brkTop);
                        }
                        var bUnk = page.bstate !== 0 && page.bstate !== 1;
                        ctx.setLineDash(bUnk ? [9, 6] : []);
                        ctx.strokeStyle = bC; ctx.lineWidth = 3.4;
                        ctx.strokeRect(cx - 40, page.brkTop, 80, page.brkBot - page.brkTop);
                        ctx.setLineDash([]);
                        ctx.beginPath();
                        ctx.moveTo(cx - 22, page.brkTop + 16); ctx.lineTo(cx + 22, page.brkBot - 16);
                        ctx.moveTo(cx + 22, page.brkTop + 16); ctx.lineTo(cx - 22, page.brkBot - 16);
                        ctx.stroke();

                        seg(cx, page.brkBot, cx, page.cableY, 3, wire);

                        ctx.strokeStyle = wire; ctx.lineWidth = 3;
                        ctx.beginPath();
                        ctx.arc(cx, page.ctY, page.ctR, 0, Math.PI * 2);
                        ctx.stroke();

                        var eC = page.earthColor;
                        var eDark = page.inkWire;
                        ctx.lineWidth = 3.4; ctx.lineCap = "round";
                        ctx.fillStyle = eDark;
                        ctx.beginPath(); ctx.arc(cx, page.branchY, 4.4, 0, Math.PI * 2); ctx.fill();
                        ctx.strokeStyle = eC;
                        ctx.setLineDash(page.dataKnown ? [] : [8, 6]);
                        ctx.beginPath();
                        ctx.moveTo(cx, page.branchY);
                        if (page.dataKnown && page.earthOn) {
                            ctx.lineTo(page.earthX + 2, page.earthY - 10);
                        } else {
                            ctx.lineTo(cx + (page.earthX + 2 - cx) * 0.72,
                                       page.branchY + (page.earthY - 10 - page.branchY) * 0.72);
                        }
                        ctx.stroke();
                        ctx.setLineDash([]);
                        seg(page.earthX - 24, page.earthY, page.earthX + 24, page.earthY, 3.8, eC);
                        seg(page.earthX - 15, page.earthY + 11, page.earthX + 15, page.earthY + 11, 3.8, eC);
                        seg(page.earthX - 6, page.earthY + 24, page.earthX + 6, page.earthY + 24, 3.8, eC);

                        ctx.fillStyle = wire;
                        ctx.beginPath();
                        ctx.moveTo(cx - 12, page.cableY - 17);
                        ctx.lineTo(cx + 12, page.cableY - 17);
                        ctx.lineTo(cx, page.cableY);
                        ctx.closePath(); ctx.fill();
                        seg(cx - 16, page.cableY + 12, cx + 16, page.cableY + 12, 3, wire);
                    }
                }

                Text {
                    x: 20; y: page.busY - 30
                    // 当前没有装置电压等级配置源，不猜 10/35 kV。
                    text: "Ⅰ段母线"
                    color: page.live ? page.sigOn : page.inkLabel
                    font.pixelSize: 14; font.bold: true
                }
                Row {
                    x: pad.width - 20 - width
                    y: page.busY - 34
                    spacing: 6
                    Rectangle {
                        width: 9; height: 9; radius: 4.5
                        anchors.verticalCenter: parent.verticalCenter
                        color: page.live ? page.sigOn : page.sigUnk
                    }
                    Text {
                        text: !page.liveKnown ? "状态未知" : (page.live ? "带电" : "失电")
                        color: (!page.liveKnown || !page.live) ? page.inkLabel : page.sigOn
                        font.pixelSize: 14; font.bold: true
                    }
                }

                Row {
                    x: pad.width - 20 - width
                    y: page.brkTop - 10
                    spacing: 6
                    Rectangle { width: 9; height: 9; radius: 4.5; anchors.verticalCenter: parent.verticalCenter
                        color: page.storedColor }
                    Text { text: "储能 " + page.storedText; color: page.storedColor
                        font.pixelSize: 14; font.bold: true }
                }

                Text {
                    x: page.cx + page.labelGap; y: page.handTop - 6
                    text: "手车"; color: page.inkLabel; font.pixelSize: 14
                }
                Text {
                    x: page.cx + page.labelGap; y: page.handTop + 14
                    text: page.handText(); color: page.handColor
                    font.pixelSize: 28; font.bold: true
                }

                Text {
                    x: page.cx + page.labelGap; y: page.brkTop + 8
                    text: "断路器"; color: page.inkLabel; font.pixelSize: 14
                }
                Text {
                    x: page.cx + page.labelGap; y: page.brkTop + 28
                    text: page.breakerText(); color: page.brkColor
                    font.pixelSize: 28; font.bold: true
                }

                Text {
                    x: page.cx + page.labelGap - 4; y: page.ctY - 28
                    text: "电流互感器"; color: page.inkLabel; font.pixelSize: 14; font.bold: true
                }

                Text {
                    x: page.cx + page.labelGap; y: page.branchY - 22
                    text: "接地刀"; color: page.inkLabel; font.pixelSize: 14
                }
                Text {
                    x: page.cx + page.labelGap; y: page.branchY - 2
                    text: !page.dataKnown ? "未知" : (page.earthOn ? "合闸" : "分闸")
                    color: page.earthColor
                    font.pixelSize: 28; font.bold: true
                }

                Text {
                    x: page.cx + page.labelGap; y: page.cableY - 28
                    text: "至电缆室"; color: page.inkValue; font.pixelSize: 15; font.bold: true
                }
                Text {
                    x: page.cx + page.labelGap; y: page.cableY - 6
                    text: "出线电缆"; color: page.inkWireDim; font.pixelSize: 12
                }
            }
        }

        // 挂牌/闭锁异常时保留一条醒目的提示（安全信息，优先级高于版式）
        Rectangle {
            visible: page.listingWarn
            Layout.fillWidth: true
            Layout.preferredHeight: 38
            radius: Theme.rBtn
            color: Theme.warnSoft
            border.width: 1
            border.color: Theme.warn
            Rectangle {
                width: 6; height: 6; radius: 3
                anchors.left: parent.left; anchors.leftMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.warn
            }
            Text {
                anchors.left: parent.left; anchors.leftMargin: 26
                anchors.right: parent.right; anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideRight
                text: "挂牌状态：" + page.listingText()
                      + (AppCore.model.listingUnknown ? "　·　来源不明，解除前请到柜前确认" : "")
                font.pixelSize: 12
                color: Theme.warn
            }
        }
    }
}