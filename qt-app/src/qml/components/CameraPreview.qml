import QtQuick 2.15
import QtQuick.Controls 2.15
import DDCJ.Ai 1.0

// ============================================================
// 取景预览：把 AiVision 的最新帧显示出来，配取景框 + 状态条
// ------------------------------------------------------------
// 为什么要有这个组件（2026-12-04）：
//   人脸录入弹层原来只有一句"未检测到人脸"，用户既看不到画面、也不知道
//   该往哪站 —— 等于无法自己纠正，只能盲点。行业通行做法是
//   「实时取景 + 取景框 + 分状态提示」，让用户靠画面自己对准。
//   刷脸授权弹层早有一份取景实现，录入这边却没有。与其复制第二份，
//   抽成组件两处共用：改一处两处生效，风格天然一致。
//
// 数据通道：AiCameraView（C++ 侧 QQuickPaintedItem）每 66 ms 取一次最新帧，
//   帧到了直接画 —— 不再走 image://aiface/live?时间戳（每换 URL 都要重新解码）。
//
// 用法：
//   CameraPreview {
//       width: 160; height: 270     // ★ 尺寸必须与视频帧同比例（板载 MIPI 出 384×648 ≈ 0.5926）
//       state: dlg.camState         // wait / ready / ok / noface / fail
//       hint:  dlg.camHint          // 可选，覆盖默认文案
//       showStateBar: false         // 框窄于约 240 px 时状态条会被 elide，
//                                   //   建议关掉、由调用方把 cam.stateText 放到框外显示
//   }
// ============================================================
Rectangle {
    id: cam

    // ---- 入参（调用方只关心这三个）----
    property string state: "wait"      // wait / ready / ok / noface / fail
    property string hint: ""           // 空则用 state 的默认文案
    // ★ 2026-12-11：同一组件服务两个场景，文案必须分开 ——
    //   enroll = 人脸录入（有"采集"按钮）；auth = 刷脸授权（自动识别，没有采集按钮）。
    //   之前 ready 文案一律"点下面按钮采集"，在授权弹层是错的。
    property string scene: "enroll"    // enroll / auth

    // ---- 可调项 ----
    // ★ G-148（2026-12-10）：refreshMs 已无消费方（取景节拍由 AiCameraView 内部管理），
    //   删除以免被误当成"可调刷新率"。
    property bool showGuide: true      // 圆形取景框
    property bool showStateBar: true   // 底部状态条
    property bool showBadge: true      // 结果角标（仅 ok / fail 出现）

    readonly property bool  frameReady: view.live
    // 有效状态：调用方只给"业务结果"（noface/ok/fail），
    //   "有画面但还没采过"这件事组件自己判断 —— 否则每个调用方都要盯 frameReady。
    readonly property string effectiveState:
        (state === "wait" && frameReady) ? "ready" : state
    readonly property color accent: effectiveState === "ok"   ? Theme.ok
                                  : effectiveState === "fail" ? Theme.danger
                                                              : Theme.warn
    readonly property string stateText:
          effectiveState === "ok"     ? (scene === "auth" ? "已识别到授权人员，请确认"
                                                          : "已检测到人脸，可以采集")
        : effectiveState === "fail"   ? "识别失败，请重试"
        : effectiveState === "noface" ? "未检测到人脸 · 靠近一点、正对镜头、别背光"
        : effectiveState === "ready"  ? (scene === "auth" ? "能看到自己即对准，正在自动识别…"
                                                          : "能看到自己就是对准了 · 点下面按钮采集")
        : "等待摄像头画面…"

    color: Theme.mediaBg
    radius: 12
    border.width: 1
    border.color: Theme.line2
    clip: true

    // 画面：真实时取景（QQuickPaintedItem 直接画 AiVision::lastFrame()）
    //   ★ 2026-12-09 换掉原来的 Image + image://aiface/live?时间戳：
    //     每 500ms 换 URL 会让 Qt 每次重新 Loading → "加载中…"闪、画面一顿，
    //     还要 480×480 缩放 + 软件渲染。CameraView 不换 URL、不解码，帧到了就画。
    AiCameraView {
        id: view
        anchors.fill: parent
        anchors.margins: 1
    }

    // 没有画面时别留一块黑 —— 明说"在等画面"，否则用户以为坏了
    Label {
        anchors.centerIn: parent
        visible: !cam.frameReady
        text: "摄像头画面\n加载中…"
        horizontalAlignment: Text.AlignHCenter
        color: Theme.ink3
        font.pixelSize: 13
    }

    // ---------------- 取景框 ----------------
    // ★ 2026-12-11 统一口径：竖矩形，与视频帧同比例（板载 MIPI 384×648 ≈ 0.5926），
    //   框宽占画面 72%、高 = 宽 × 1.6875，圆角 12、2px 描边。
    //   以前画的是正圆（min(w,h)*0.62）：授权 110×186 时直径只有 ~68，只圈住中间一小块，
    //   与"竖框适配竖视频"的注释自相矛盾；圆还会让人往中间挤。两处现在同一形状、同一比例。
    Rectangle {
        anchors.centerIn: parent
        visible: cam.showGuide && cam.frameReady
        width: Math.min(parent.width * 0.72, parent.height * 0.72 / 1.6875)
        height: width * 1.6875
        radius: 12
        color: "transparent"
        border.width: 2
        border.color: cam.accent
        Behavior on border.color { ColorAnimation { duration: 160 } }
    }

    // ---------------- 结果角标 ----------------
    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 6
        width: 30; height: 30; radius: 15
        visible: cam.showBadge && (cam.effectiveState === "ok" || cam.effectiveState === "fail")
        color: cam.effectiveState === "ok" ? Theme.okFill : Theme.dangerFill
        Label {
            anchors.centerIn: parent
            text: cam.effectiveState === "ok" ? "✓" : "✕"
            color: Theme.onSolid
            font.pixelSize: 17
            font.bold: true
        }
    }

    // ---------------- 状态条 ----------------
    // 压在底部：颜色跟着状态走，用户一眼知道"现在能不能采集"
    Rectangle {
        visible: cam.showStateBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 26
        // 与画面底色同源，仅用透明度形成压底效果，不再维护一份独立 RGBA。
        color: Qt.rgba(Theme.mediaBg.r, Theme.mediaBg.g, Theme.mediaBg.b, 0.82)
        Label {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            text: cam.hint !== "" ? cam.hint : cam.stateText
            color: cam.effectiveState === "ok" ? Theme.ok : Theme.ink2
            font.pixelSize: 12
        }
    }

    // 画面由 C++ 的 AiCameraView 自驱动（33 ms tick → paint），这里不再需要定时换 URL。
}
