import QtQuick 2.15

// 状态胶囊：圆点 + 文字，深色底 + 语义色描边/字。
// light: 顶栏里用（深条带上的胶囊），配色与页内一致。
Rectangle {
    id: chip
    property string text: ""
    property string tone: "neutral"      // ok | bad | warn | neutral
    property bool dotVisible: true
    property bool light: false

    // ★ G-172（2026-12-10）：tone 是字符串约定，拼错（"OK"/"danger"/"warning"）时
    //   原来一路静默落 neutral 灰 —— 界面上看着"没配错"，只是颜色不对，没人会发现。
    //   QML 没有枚举类型可依赖，这里对未知值打一条 console.warn；每个实例对同一个
    //   未知值只警告一次（tone 常被绑定，重复刷屏会把 run.log 冲成噪声）。
    readonly property bool _toneKnown: tone === "ok" || tone === "bad"
                                    || tone === "warn" || tone === "neutral"
    property string _toneWarned: ""
    onToneChanged: {
        if (!_toneKnown && _toneWarned !== tone) {
            _toneWarned = tone
            console.warn("[Chip] 未知 tone:" + tone
                         + "（只认 ok/bad/warn/neutral），已按 neutral 渲染")
        }
    }

    implicitHeight: 26
    implicitWidth: row.width + 22
    radius: 13
    border.width: 1
    // RGB 一律从 Theme 语义色派生（ok/danger/warn），只手写 alpha，避免换主题时漂移
    border.color: tone === "ok"   ? Qt.rgba(Theme.ok.r, Theme.ok.g, Theme.ok.b, 0.45)
                : tone === "bad"  ? Qt.rgba(Theme.danger.r, Theme.danger.g, Theme.danger.b, 0.55)
                : tone === "warn" ? Qt.rgba(Theme.warn.r, Theme.warn.g, Theme.warn.b, 0.5)
                : Theme.line
    color: tone === "ok"   ? Qt.rgba(Theme.ok.r, Theme.ok.g, Theme.ok.b, 0.10)
         : tone === "bad"  ? Qt.rgba(Theme.danger.r, Theme.danger.g, Theme.danger.b, 0.12)
         : tone === "warn" ? Qt.rgba(Theme.warn.r, Theme.warn.g, Theme.warn.b, 0.12)
         : Theme.surface2

    readonly property color _ink: tone === "ok"   ? Theme.ok
                                : tone === "bad"  ? Theme.danger
                                : tone === "warn" ? Theme.warn
                                : Theme.ink2

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 6
        Rectangle {
            width: 7; height: 7; radius: 3.5
            color: chip._ink
            visible: chip.dotVisible
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            text: chip.text
            color: chip._ink
            font.pixelSize: 12
            font.bold: true
            anchors.verticalCenter: parent.verticalCenter
        }
    }
}