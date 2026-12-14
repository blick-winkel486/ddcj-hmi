import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"
import DDCJ.Video 1.0

// 视频监控(§5.9 + 需求确认文档「操作过程录像/告警短录」):
//   双路柜内 IPC(断路器室/电缆室)上屏; 不做 7x24 录像(eMMC 仅 16G),
//   而是事件触发短段: 有人操作柜内/遥控分闸/装置复归/挂牌·禁止合闸/人体感应 -> 两路同录一段
//   (时长="操作录像时长", 默认 2 分钟); 告警 -> 触发后 8s 短录(不含触发前画面, 板上无预录缓冲);
//   保留最近 12 段且总容量 ≤6GB(双上限, 超出循环覆盖最旧);
//   文件进文件管理页, U 盘导出是第二步(全界面唯一写 U 处)。
// 数据: AppCore.subsys.videoChannels[{id,name,online,rec,rtsp,dev,rotate}]
// ★ 驱动接口: 真机经 RTSP/GB28181 拉流, MPP 硬解上屏; 抓帧 saveSnapshot(ch)
// ★ 2026-12-09 / 审计 G-020：通道也可配板载 MIPI 源（dev=/dev/videoN，v4l2src 上屏）。
//   默认不配（DDCJ_IPCn_DEV 未设）= 行为与原来一致；rtsp 与 dev 同时配时 rtsp 优先。
//   ⚠ /dev/video0 被 AI 独占（v4l2 单会话），AI 在跑时开这一路会报设备忙。
PageBase {
    title: "视频监控"
    contentSpacing: 14
    id: page
    property var ch: AppCore.subsys.videoChannels
    readonly property int videoSelect: AppCore.model.videoSelect
    // R2-U-25：抓图没有 Q_PROPERTY busy，借既有回执在页面内维护本次请求。
    // 完成/拒绝都会走 SubsystemModel::userNotify；5 秒无回执时解除在途，允许重试。
    property bool shotBusy: false
    property string shotFeedback: ""
    property bool shotFeedbackOk: false
    property double shotFeedbackAt: 0
    property double shotRequestedAt: 0
    property int activeShotChannel: -1
    property double uiNow: Date.now()
    readonly property bool busyAiState: page.aiDetectBusy || page.aiFrameFailed ||
        AppCore.inference.helmetState === 3 || AppCore.inference.helmetViolation
    function beginShot(channel) {
        if (page.shotBusy) return
        page.shotBusy = true
        page.shotFeedback = ""
        page.activeShotChannel = channel
        page.shotRequestedAt = Date.now()
        AppCore.subsys.saveSnapshot(channel)
    }
    function finishShot(text, ok) {
        if (!page.shotBusy) return
        page.shotBusy = false
        page.shotRequestedAt = 0
        page.shotFeedback = "通道 " + page.activeShotChannel + "：" + text
        page.activeShotChannel = -1
        page.shotFeedbackOk = (ok === true)
        page.shotFeedbackAt = Date.now()
    }
    readonly property bool aiUnavailable: !AppCore.inference.available &&
                                          !AppCore.inference.faceAvailable &&
                                          !AppCore.inference.helmetAvailable
    readonly property bool aiFrameFailed: !AppCore.inference.sim &&
        AppCore.inference.lastInfo.indexOf("取帧失败") >= 0
    readonly property bool aiHasResult: !AppCore.inference.sim &&
        AppCore.inference.lastInfo.indexOf("张脸") >= 0
    readonly property bool aiHealthy: !AppCore.inference.sim && aiHasResult &&
        AppCore.inference.lastRunAgeSec >= 0 && AppCore.inference.lastRunAgeSec <= 30 &&
        !aiFrameFailed && AppCore.inference.helmetState !== 3 &&
        AppCore.inference.helmetState !== 0
    readonly property bool aiDetectBusy: page.aiRequestedAt > 0 &&
        page.uiNow - page.aiRequestedAt < 10000
    readonly property string aiStateText: {
        if (AppCore.inference.sim || page.aiUnavailable) return "未启用"
        if (page.aiDetectBusy) return "检测中…"
        if (page.aiFrameFailed || AppCore.inference.helmetState === 3) return "取帧/检测故障"
        if (AppCore.inference.helmetViolation) return "安全帽告警"
        if (!page.aiHasResult) return "等待画面/首次结果"
        return "最近结果：" + AppCore.inference.faceCount + " 张脸"
    }
    property double aiRequestedAt: 0
    function beginDetect() {
        if (page.aiUnavailable || page.aiDetectBusy) return
        page.aiRequestedAt = Date.now()
        AppCore.inference.detectNow()
    }
    function finishDetect() {
        if (page.aiRequestedAt <= 0) return
        page.aiRequestedAt = 0
    }
    Timer {
        interval: 250
        repeat: true
        running: page.visible
        onTriggered: {
            var now = Date.now()
            page.uiNow = now
            if (page.aiRequestedAt > 0 && now - page.aiRequestedAt >= 10000)
                page.aiRequestedAt = 0
            if (page.shotRequestedAt > 0 && now - page.shotRequestedAt >= 5000) {
                page.shotBusy = false
                page.activeShotChannel = -1
                page.shotFeedback = "抓图回执超时，请稍后重试"
                page.shotFeedbackOk = false
                page.shotFeedbackAt = now
            }
            if (page.shotFeedbackAt > 0 && now - page.shotFeedbackAt >= 2800)
                page.shotFeedback = ""
        }
    }
    Connections {
        target: AppCore.subsys
        function onUserNotify(text, ok) { page.finishShot(text, ok) }
    }
    Connections {
        target: AppCore.inference
        function onResultChanged() { page.finishDetect() }
        function onStateChanged() { page.finishDetect() }
        function onHelmetStateChanged() { page.finishDetect() }
    }
    // ★ 2026-11-02 由 ScrollView 改成 Flickable：
    //   Controls 2 的 ScrollView 包了一层自己的 Flickable，实测**鼠标按住拖动不滚动**
    //   （滚轮也不动），而同一页放一个裸 Flickable 却能正常拖（contentY 0→15.8→31.6…）。
    //   产品最终用触摸屏，但开发/演示全走 VNC 鼠标，这层包装必须去掉。
    //   滚动条用 ScrollBar 附加属性挂上去，视觉affordance 不丢。

    // ---------- AI 检测块已移到两路画面之后（默认收起）----------
    // ★ 这一页的主语是"画面"：原来把 138px 的调试卡摆在最上面，
    //   首次进页面看不到任何视频，先看到"DDCJ_AI_SOURCE / yunet.rknn"。
    //   现在画面优先，AI 摘要收在页尾一行，需要时展开看细节。



    // 录像时长设置（默认 2 分钟：eMMC 装完系统约 11GB，容量账容不下 12 段 ×5 分钟双路）
    // ★ 2026-11-24：去掉「保存设置」按钮，改成选完即时生效 + 落本机配置。
    //   原来那个按钮是唯一写入点，但值只存内存、页面又把 currentIndex 写死成 1，
    //   于是"按了没用（重启就回 2 分钟）、不按也看不出没生效"。
    //   这条是屏侧本地参数（主板点表无此寄存器），落盘位置 data/settings.ini。
    Card {
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: 64
        RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 10
            Label { text: "操作录像时长"; font.pixelSize: 15; color: Theme.ink }
            // ★ G-100：初值 + 回写样板收进 BoundSelect（video 时长是本机参数，非点表寄存器）
            BoundSelect {
                id: recLen
                model: ["1 分钟","2 分钟","5 分钟","10 分钟"]
                source: AppCore.subsys
                valueProp: "recordLenIndex"
                notifySignal: "recordLenChanged"
                commit: function(idx, text) { AppCore.subsys.setRecordLen(text) }
            }
            Item { Layout.fillWidth: true }
            Label {
                text: "选完立即生效（存本机）"
                font.pixelSize: 12; color: Theme.ink3
            }
        }
    }
    Label {
        Layout.leftMargin: 20; Layout.rightMargin: 20
        text: "告警短录：告警触发后录 8 秒，不含触发前画面（板上无预录缓冲）"
        font.pixelSize: 12; color: Theme.ink3
    }
    Label {
        Layout.leftMargin: 20; Layout.rightMargin: 20
        text: "本机存储：" + AppCore.subsys.storageInfo
        font.pixelSize: 12; color: Theme.ink3
    }

    Repeater {
        model: ch
        Card {
            // 这一路有没有配源（RTSP 或板载 MIPI）—— 状态灯/文案共用
            // ★ 2026-12-14：预览源单独一个键（previewRtsp）。默认=主码流，
            //   DDCJ_PREVIEW_SRC=sub 时=子码流；录像仍用主码流（rtsp）。
            readonly property bool hasSource: modelData.previewRtsp || modelData.rtsp || modelData.dev
            // 排版(2026-10-24): 两路画面卡 fillHeight 均分剩余高度, 预览区更大、
            // 页面无留白; preferredHeight 仅作内容不足时的兜底
            visible: page.videoSelect === 0 || modelData.id === page.videoSelect
            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.preferredHeight: page.videoSelect === 0 ? 300 : 540
            ColumnLayout { anchors.fill: parent; anchors.margins: 12; spacing: 8
                RowLayout { spacing: 8
                    Label { text: modelData.name; font.pixelSize: 16; font.bold: true; color: Theme.ink }
                    // ★ 2026-12-09 / G-020：标出这一路的源类型，别让"板载 MIPI"和 IPC 混在一起
                    Label {
                        visible: text.length > 0
                        text: modelData.dev ? "板载摄像头"
                              : (modelData.rtsp ? ("网络摄像头 · " + (modelData.previewSrc || "主码流")) : "")
                        font.pixelSize: 12; color: Theme.ink3
                    }
                    // 在线灯跟着**实际画面**(vv.live)走，不是"配了地址就算在线"。
                    // 双 IPC 时两路各自判断：出了帧=在线(绿) / 配了地址没出帧=无信号(黄) /
                    // 没配地址=未接入(灰)。2026-10-30 之前只按 modelData.online（=地址非空），
                    // 摄像头没上电也会亮绿灯，属于"没有的东西显示成有"。
                    // 没有接摄像头时跑的是测试画面，不能算"在线"：
                    // 亮绿灯配彩条，就是"没有的东西显示成有"。
                    Rectangle { width: 14; height: 14; radius: 7
                        color: vv.testPattern ? Theme.muted
                             : (vv.live ? Theme.ok : (hasSource ? Theme.warn : Theme.muted)) }
                    Label { text: vv.testPattern ? "未接入"
                                 : (vv.live ? "在线" : (hasSource ? "无信号" : "未接入"))
                            font.pixelSize: 12
                            color: vv.testPattern ? Theme.ink3
                                 : (vv.live ? Theme.ok : (hasSource ? Theme.warn : Theme.ink3)) }
                    Item { Layout.fillWidth: true }
                    Label { text: "● 录像中"; color: Theme.danger; font.pixelSize: 12; font.bold: true; visible: modelData.rec === true }
                }
                // 实时画面: 自己画(appsink → QSG 纹理), 不用 qmlglsink
                // ★ 没配 IPC 时走 videotestsrc 彩条, 画面上必须标"测试画面"
                //   —— 彩条冒充监控比黑屏更糟: 黑屏没人会误判, 彩条会。
                Rectangle {
                    Layout.fillWidth: true; Layout.fillHeight: true
                    color: Theme.mediaBg; radius: 6; clip: true

                    VideoView {
                        id: vv
                        anchors.fill: parent
                        source: modelData.previewRtsp ? modelData.previewRtsp
                                : (modelData.dev ? modelData.dev : "")
                        // 180° 翻转（吸顶/倒装）：由 DDCJ_IPCn_ROTATE=180 配，
                        // 摄像头摆正后改回 0 即可，不用重新编译
                        rotate: modelData.rotate === 180 ? 180 : 0
                        // ★ 2026-11-02：页面改成常驻复用后，必须按可见性启停管线。
                        //   否则离开视频页，RTSP 会话还挂在那里：
                        //   ① 这颗 IPC 每路码流只给一个会话，会顶掉录像；
                        //   ② 白占 CPU/带宽。start() 本身是幂等的（已有管线就跳过）。
                        Component.onCompleted: if (visible) start()
                        onVisibleChanged: visible ? start() : stop()
                    }

                    // 没有帧时才盖这层: 有画面时盖上去会挡住画面
                    Rectangle {
                        anchors.fill: parent; color: Theme.mediaBg; radius: 6
                        visible: !vv.live
                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 40
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: vv.status
                            color: vv.status.indexOf("无信号") >= 0 ? Theme.warn : Theme.ink3
                            font.pixelSize: 13
                        }
                    }

                    // 角标: 实时 / 测试画面 + 实测帧率(不是标称, 掉帧时能看见)
                    Rectangle {
                        visible: vv.live
                        anchors.left: parent.left; anchors.top: parent.top
                        anchors.margins: 8
                        height: 22; radius: 4
                        width: tagRow.implicitWidth + 16
                        color: vv.testPattern ? Theme.warnFill : Theme.okFill
                        Row {
                            id: tagRow; anchors.centerIn: parent; spacing: 6
                            Label {
                                text: vv.testPattern ? "测试画面" : "实时"
                                color: Theme.onSolid; font.pixelSize: 12; font.bold: true
                            }
                            Label {
                                // fps 还没结算出来时不显示 —— 开局那 1 秒
                                // 写个 "0 fps" 会让人以为画面是死的
                                visible: vv.fps > 0
                                text: vv.fps + " 帧/秒"
                                color: Theme.onSolid; font.pixelSize: 12
                            }
                        }
                    }
                }
                Btn {
                    text: page.shotBusy ? "抓图中…" : "保存监控图片"
                    variant: "outline"; fs: 14
                    enabled: !page.shotBusy
                    Layout.preferredHeight: 52
                    Layout.alignment: Qt.AlignRight
                    onClicked: page.beginShot(modelData.id)
                }
                Label {
                    Layout.fillWidth: true
                    visible: page.shotFeedback.length > 0
                    text: page.shotFeedback
                    wrapMode: Text.WordWrap
                    horizontalAlignment: Text.AlignRight
                    color: page.shotFeedbackOk ? Theme.ok : Theme.danger
                    font.pixelSize: 12
                }
            }
        }
    }

    // ---------- AI 检测（页尾一行摘要，细节默认收起）----------
    // 现场只需要一眼知道：模型有没有在跑、这次检出几张脸；
    // 取帧来源 / RKNN / 比对分数 这些是联调信息，展开才看。
    // ---------- 柜内异常（2026-12-14，Phase 1 规则版）----------
    // 状态口径：0=未知（未标定/光照变化/取帧失败）/1=正常/2=异常。
    // "未知"显示成中性告警色，不能画成绿灯 —— 那会把"没在检测"说成"柜内正常"。
    Card {
        visible: AppCore.inference.cabinetEnabled
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.preferredHeight: cabCol.implicitHeight + 24

        ColumnLayout {
            id: cabCol
            x: 12; y: 12
            width: parent.width - 24
            spacing: 6

            RowLayout {
                Layout.fillWidth: true; spacing: 8
                Rectangle {
                    width: 10; height: 10; radius: 5
                    color: AppCore.inference.cabinetState === 2 ? Theme.danger
                         : (AppCore.inference.cabinetState === 1 ? Theme.ok : Theme.warn)
                    Layout.alignment: Qt.AlignVCenter
                }
                Label { text: "柜内异常"; font.pixelSize: 14; font.bold: true; color: Theme.ink }
                Label {
                    Layout.fillWidth: true
                    text: AppCore.inference.cabinetStateText
                    wrapMode: Text.WordWrap
                    font.pixelSize: 12
                    color: AppCore.inference.cabinetState === 2 ? Theme.danger : Theme.ink3
                }
            }

            Repeater {
                model: AppCore.inference.cabinetFindings
                RowLayout {
                    Layout.fillWidth: true; spacing: 8
                    Label {
                        text: "通道 " + modelData.ch
                        font.pixelSize: 12; color: Theme.ink
                        Layout.preferredWidth: 60
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: modelData.text + (modelData.why ? "（" + modelData.why + "）" : "")
                        font.pixelSize: 12
                        color: modelData.state === 2 ? Theme.danger
                             : (modelData.state === 1 ? Theme.ok : Theme.ink3)
                    }
                    Btn {
                        text: "标定基线"; variant: "outline"; fs: 12
                        Layout.preferredHeight: 52; Layout.preferredWidth: 92
                        onClicked: AppCore.inference.setCabinetBaseline(modelData.ch)
                    }
                    Btn {
                        text: "抓确认帧"; variant: "neutral"; fs: 12
                        Layout.preferredHeight: 52; Layout.preferredWidth: 92
                        onClicked: AppCore.inference.grabConfirmNow(modelData.ch)
                    }
                }
            }

            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                text: "粗筛吃预览帧（不额外占流），异常时抓一帧主码流存证；"
                      + "DDCJ_AI_JOBS 启用/改源，DDCJ_CABINET_SEC 改采样周期"
                font.pixelSize: 12; color: Theme.ink3
            }
        }
    }

    Card {
        id: aiCard
        property bool expanded: false
        Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20
        Layout.bottomMargin: 8
        Layout.preferredHeight: aiCol.implicitHeight + 24

        ColumnLayout {
            id: aiCol
            x: 12; y: 12
            width: parent.width - 24
            spacing: 6

            RowLayout {
                Layout.fillWidth: true; spacing: 8
                Rectangle {
                    width: 10; height: 10; radius: 5
                    // 绿点只给持续出结果的健康态；等待/故障/告警均不冒充健康。
                    color: page.aiHealthy && !AppCore.inference.helmetViolation ? Theme.ok
                         : (AppCore.inference.sim ? Theme.muted
                         : Theme.warn)
                    Layout.alignment: Qt.AlignVCenter
                }
                Label { text: "智能检测"; font.pixelSize: 14; font.bold: true; color: Theme.ink }
                Label {
                    Layout.fillWidth: true
                    text: page.aiStateText
                    wrapMode: Text.WordWrap
                    font.pixelSize: 12
                    color: AppCore.inference.helmetViolation ? Theme.danger
                         : (page.aiHealthy ? Theme.ok : Theme.ink3)
                }
                Btn { text: aiCard.expanded ? "收起" : "详情"; variant: "neutral"; fs: 12
                    Layout.preferredHeight: 52; Layout.preferredWidth: 60
                    onClicked: aiCard.expanded = !aiCard.expanded }
                Btn {
                    text: page.aiDetectBusy ? "检测中…" : "立即检测"
                    variant: "outline"; fs: 12
                    enabled: !page.aiUnavailable && !page.aiDetectBusy
                    Layout.preferredHeight: 52; Layout.preferredWidth: 92
                    onClicked: page.beginDetect()
                }
            }

            // 安全帽告警保持一行常驻摘要，不依赖“详情”展开。
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                visible: !AppCore.inference.sim && AppCore.inference.helmetViolation
                text: "安全帽告警：未戴 " + AppCore.inference.helmetNo +
                      " 人；请确认现场人员状态"
                font.pixelSize: 12; font.bold: true
                color: Theme.danger
            }
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                visible: aiCard.expanded && (AppCore.inference.sim || page.aiUnavailable)
                text: "识别未启用，人脸授权改用密码"
                font.pixelSize: 12; color: Theme.ink3
            }
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                visible: aiCard.expanded && !AppCore.inference.sim && !page.aiUnavailable
                text: AppCore.inference.helmetStateText +
                      " · 戴 " + AppCore.inference.helmetOk +
                      " · 未戴 " + AppCore.inference.helmetNo
                font.pixelSize: 12
                color: AppCore.inference.helmetViolation ? Theme.danger : Theme.ink3
            }
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                visible: aiCard.expanded && !AppCore.inference.sim && !page.aiUnavailable
                text: "最近检测：" + (page.aiHasResult ? AppCore.inference.lastInfo : "尚无有效结果")
                font.pixelSize: 12; color: Theme.ink3
            }
            Label {
                Layout.fillWidth: true; wrapMode: Text.WordWrap
                visible: aiCard.expanded && !AppCore.inference.sim && !page.aiUnavailable
                text: "取帧来源：" + AppCore.inference.sourceDesc
                font.pixelSize: 12; color: Theme.ink3
            }
        }
    }

}
