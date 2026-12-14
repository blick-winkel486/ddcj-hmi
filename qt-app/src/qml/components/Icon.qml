import QtQuick 2.15

// ============================================================
// 线性图标（Canvas 画，24x24 网格，1.7 描边）
// ------------------------------------------------------------
// ★ 不用字体图标：板上 fontconfig 只有 Noto/文泉驿，缺字就是豆腐块，
//   而 "☰" 这类符号在多数字体里根本没有字形（原来顶栏就是靠 ☰，
//   在板子上显示成方框的风险一直存在）。
// ★ 不用 QtQuick.Shapes：板子的 Qt 部署里不保证有该模块；
//   Canvas 是 QtQuick 自带，纯 CPU 光栅化。
// ★ 所有图标同一套 24 网格 + 同一描边宽，缩放后粗细一致。
//
// 2026-12-10 / G-094：Canvas 只在图标可见时存在（Loader 门控）。
//   原来 18 个常驻页 + 列表行各自挂一个 Canvas，软件渲染下每个都是一份常驻
//   光栅化缓冲，切 Tab / 滚动都在重画；现在不可见页（含隐藏行）直接销毁 Canvas，
//   切回来重建一次（毫秒级），视觉不变。
//   ★ 未做 (name,color,size) → Image 源缓存：Canvas.toDataURL() 在
//     threaded render / software 后端下可能拿到空图或透明图，缓存成功与否无法
//     可靠判定，宁可先不缓存也不能让图标变空白。后续用 C++ QPainter 预生成
//     QImage 注册 image provider（需动后端，本轮不做）可真正复用纹理。
// ============================================================
Item {
    id: root
    property string name: ""
    property color color: Theme.ink2
    property real weight: 1.7
    implicitWidth: 24
    implicitHeight: 24

    onNameChanged: if (cvLoader.item) cvLoader.item.requestPaint()
    onColorChanged: if (cvLoader.item) cvLoader.item.requestPaint()
    onWeightChanged: if (cvLoader.item) cvLoader.item.requestPaint()

    Loader {
        id: cvLoader
        anchors.fill: parent
        // root.visible 由父级传播：页面/列表行隐藏 → 销毁 Canvas，不占常驻缓冲
        active: root.visible
        sourceComponent: canvasComp
    }

    Component {
        id: canvasComp
        Canvas {
            anchors.fill: parent
            Component.onCompleted: requestPaint()
            onPaint: {
                var ctx = getContext("2d");
                ctx.clearRect(0, 0, width, height);
                var s = Math.min(width, height) / 24;
                ctx.save();
                ctx.scale(s, s);
                ctx.strokeStyle = "" + root.color;
                ctx.fillStyle   = "" + root.color;
                ctx.lineWidth   = root.weight;
                ctx.lineCap     = "round";
                ctx.lineJoin    = "round";

                var n = root.name;

                if (n === "menu") {
                    for (var i = 0; i < 3; ++i) {
                        ctx.beginPath();
                        ctx.moveTo(4, 7 + i * 5);
                        ctx.lineTo(20, 7 + i * 5);
                        ctx.stroke();
                    }
                } else if (n === "singleline") {
                    // 母线 → 断路器 → 接地
                    ctx.beginPath(); ctx.moveTo(3, 4.5);  ctx.lineTo(21, 4.5); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(12, 4.5); ctx.lineTo(12, 8.5); ctx.stroke();
                    ctx.beginPath(); ctx.rect(8.5, 8.5, 7, 6.5);               ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(12, 15);  ctx.lineTo(12, 19.5); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(8.5, 19.5); ctx.lineTo(15.5, 19.5); ctx.stroke();
                } else if (n === "grid") {
                    var p = [[4, 4], [13.5, 4], [4, 13.5], [13.5, 13.5]];
                    for (var k = 0; k < 4; ++k) {
                        ctx.beginPath();
                        ctx.rect(p[k][0], p[k][1], 6.5, 6.5);
                        ctx.stroke();
                    }
                } else if (n === "thermo") {
                    ctx.beginPath(); ctx.moveTo(10.2, 5); ctx.lineTo(10.2, 13.5); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(13.8, 5); ctx.lineTo(13.8, 13.5); ctx.stroke();
                    ctx.beginPath(); ctx.arc(12, 17, 3.6, 0, Math.PI * 2);        ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(15.4, 8);  ctx.lineTo(17.4, 8);   ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(15.4, 11); ctx.lineTo(17.4, 11);  ctx.stroke();
                } else if (n === "env") {
                    // 水滴（湿度）
                    ctx.beginPath();
                    ctx.moveTo(12, 3.5);
                    ctx.quadraticCurveTo(18.5, 10.5, 18.5, 14);
                    ctx.arc(12, 14, 6.5, 0, Math.PI, false);
                    ctx.quadraticCurveTo(5.5, 10.5, 12, 3.5);
                    ctx.stroke();
                } else if (n === "video") {
                    ctx.beginPath(); ctx.rect(3, 7, 13, 10); ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(16, 10.5); ctx.lineTo(21, 7.5);
                    ctx.lineTo(21, 16.5); ctx.lineTo(16, 13.5);
                    ctx.closePath(); ctx.stroke();
                } else if (n === "check") {
                    ctx.beginPath();
                    ctx.moveTo(5, 12.5); ctx.lineTo(10, 17.5); ctx.lineTo(19, 7);
                    ctx.stroke();
                } else if (n === "edit") {
                    // 铅笔：笔身轮廓 + 笔尖分隔线
                    ctx.beginPath();
                    ctx.moveTo(15.5, 4.5); ctx.lineTo(19.5, 8.5);
                    ctx.lineTo(8.5, 19.5); ctx.lineTo(4.5, 19.5);
                    ctx.lineTo(4.5, 15.5); ctx.closePath();
                    ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(13.5, 6.5); ctx.lineTo(17.5, 10.5);
                    ctx.stroke();
                } else if (n === "person") {
                    // 人像：头 + 肩（空态用；比横线更像"这里该有个人"）
                    ctx.beginPath();
                    ctx.arc(12, 8.5, 3.8, 0, Math.PI * 2);
                    ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(4.8, 19.2);
                    ctx.quadraticCurveTo(6.2, 13.4, 12, 13.4);
                    ctx.quadraticCurveTo(17.8, 13.4, 19.2, 19.2);
                    ctx.stroke();
                } else if (n === "folder") {
                    // 文件夹（文件管理空态）
                    ctx.beginPath();
                    ctx.moveTo(3.5, 18.5); ctx.lineTo(3.5, 6); ctx.lineTo(9.2, 6);
                    ctx.lineTo(11.4, 8.6); ctx.lineTo(20.5, 8.6); ctx.lineTo(20.5, 18.5);
                    ctx.closePath();
                    ctx.stroke();
                } else if (n === "home") {
                    ctx.beginPath();
                    ctx.moveTo(3.5, 11); ctx.lineTo(12, 3.8); ctx.lineTo(20.5, 11);
                    ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(5.8, 10); ctx.lineTo(5.8, 20); ctx.lineTo(18.2, 20);
                    ctx.lineTo(18.2, 10); ctx.stroke();
                } else if (n === "chart") {
                    ctx.beginPath(); ctx.moveTo(5, 19.5); ctx.lineTo(5, 13);   ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(10.5, 19.5); ctx.lineTo(10.5, 8); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(16, 19.5); ctx.lineTo(16, 11);  ctx.stroke();
                } else if (n === "doc") {
                    ctx.beginPath();
                    ctx.moveTo(6, 3.5); ctx.lineTo(15, 3.5); ctx.lineTo(18.5, 7);
                    ctx.lineTo(18.5, 20.5); ctx.lineTo(6, 20.5); ctx.closePath(); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(14.8, 3.8); ctx.lineTo(14.8, 7.2);
                    ctx.lineTo(18.2, 7.2); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(9, 12); ctx.lineTo(15.5, 12); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(9, 15.5); ctx.lineTo(15.5, 15.5); ctx.stroke();
                } else if (n === "gear") {
                    ctx.beginPath(); ctx.arc(12, 12, 3.4, 0, Math.PI * 2); ctx.stroke();
                    for (var g = 0; g < 8; ++g) {
                        var a = g * Math.PI / 4;
                        ctx.beginPath();
                        ctx.moveTo(12 + Math.cos(a) * 6.2, 12 + Math.sin(a) * 6.2);
                        ctx.lineTo(12 + Math.cos(a) * 8.2, 12 + Math.sin(a) * 8.2);
                        ctx.stroke();
                    }
                } else if (n === "clock") {
                    ctx.beginPath(); ctx.arc(12, 12, 8.2, 0, Math.PI * 2); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(12, 7.5); ctx.lineTo(12, 12); ctx.lineTo(15.5, 14); ctx.stroke();
                } else if (n === "refresh") {
                    ctx.beginPath(); ctx.arc(12, 12, 7.5, Math.PI * 0.15, Math.PI * 1.55); ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(6.2, 6.5); ctx.lineTo(6.6, 10.2); ctx.lineTo(10.2, 9.6);
                    ctx.stroke();
                } else if (n === "bolt") {
                    ctx.beginPath();
                    ctx.moveTo(13.2, 2.8); ctx.lineTo(6.2, 13.2); ctx.lineTo(11.2, 13.2);
                    ctx.lineTo(10.2, 21.2); ctx.lineTo(17.8, 10.4); ctx.lineTo(12.6, 10.4);
                    ctx.closePath(); ctx.stroke();
                } else if (n === "lamp") {
                    ctx.beginPath(); ctx.arc(12, 9.5, 5.2, 0, Math.PI * 2); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(9.5, 17.5); ctx.lineTo(14.5, 17.5); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(10.2, 20.5); ctx.lineTo(13.8, 20.5); ctx.stroke();
                } else if (n === "sliders") {
                    var sy = [6.5, 12, 17.5];
                    var sx = [15, 9, 13.5];
                    for (var q = 0; q < 3; ++q) {
                        ctx.beginPath(); ctx.moveTo(4, sy[q]); ctx.lineTo(20, sy[q]); ctx.stroke();
                        ctx.beginPath(); ctx.arc(sx[q], sy[q], 1.9, 0, Math.PI * 2); ctx.stroke();
                    }
                } else if (n === "face") {
                    var c4 = [[4.5,9],[4.5,4.5],[9,4.5],[15,4.5],[19.5,4.5],[19.5,9],
                              [4.5,15],[4.5,19.5],[9,19.5],[15,19.5],[19.5,19.5],[19.5,15]];
                    for (var c = 0; c < c4.length; c += 2) {
                        ctx.beginPath();
                        ctx.moveTo(c4[c][0], c4[c][1]); ctx.lineTo(c4[c+1][0], c4[c+1][1]);
                        ctx.stroke();
                    }
                    ctx.beginPath(); ctx.arc(9.5, 11, 0.9, 0, Math.PI * 2); ctx.stroke();
                    ctx.beginPath(); ctx.arc(14.5, 11, 0.9, 0, Math.PI * 2); ctx.stroke();
                    ctx.beginPath(); ctx.arc(12, 14, 2.4, 0.15, Math.PI - 0.15); ctx.stroke();
                } else if (n === "bell") {
                    ctx.beginPath();
                    ctx.moveTo(6, 17); ctx.lineTo(6, 11);
                    ctx.quadraticCurveTo(6, 5.8, 12, 5.8);
                    ctx.quadraticCurveTo(18, 5.8, 18, 11);
                    ctx.lineTo(18, 17); ctx.closePath(); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(10.2, 19.6);
                    ctx.quadraticCurveTo(12, 21.4, 13.8, 19.6); ctx.stroke();
                } else if (n === "chevron") {
                    ctx.beginPath();
                    ctx.moveTo(9.5, 6.5); ctx.lineTo(15, 12); ctx.lineTo(9.5, 17.5);
                    ctx.stroke();
                } else if (n === "play") {
                    ctx.beginPath();
                    ctx.moveTo(8, 5.5); ctx.lineTo(18.5, 12); ctx.lineTo(8, 18.5);
                    ctx.closePath(); ctx.stroke();
                } else if (n === "pause") {
                    ctx.beginPath(); ctx.moveTo(9, 5.5); ctx.lineTo(9, 18.5); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(15, 5.5); ctx.lineTo(15, 18.5); ctx.stroke();
                } else if (n === "trash") {
                    ctx.beginPath(); ctx.moveTo(4.5, 7); ctx.lineTo(19.5, 7); ctx.stroke();
                    ctx.beginPath();
                    ctx.moveTo(6.5, 7); ctx.lineTo(7.6, 20); ctx.lineTo(16.4, 20);
                    ctx.lineTo(17.5, 7); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(9.5, 4.5); ctx.lineTo(14.5, 4.5); ctx.stroke();
                } else if (n === "plus") {
                    ctx.beginPath(); ctx.moveTo(12, 5); ctx.lineTo(12, 19); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(5, 12); ctx.lineTo(19, 12); ctx.stroke();
                } else if (n === "download") {
                    ctx.beginPath(); ctx.moveTo(12, 4); ctx.lineTo(12, 15); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(7.5, 11); ctx.lineTo(12, 15.5); ctx.lineTo(16.5, 11); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(5, 19.5); ctx.lineTo(19, 19.5); ctx.stroke();
                } else if (n === "search") {
                    ctx.beginPath(); ctx.arc(10.5, 10.5, 5.8, 0, Math.PI * 2); ctx.stroke();
                    ctx.beginPath(); ctx.moveTo(15, 15); ctx.lineTo(20.5, 20.5); ctx.stroke();
                }

                ctx.restore();
            }
        }
    }
}