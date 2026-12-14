import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import DDCJ.Keypad 1.0
import "qrc:/src/qml/components"

// 人脸库: 运维/巡检/管理员人脸登记与管理
// 数据: AppCore.subsys.faceLib[{id,name,role,faces,time}]，真读 data/face/face.db（FaceStore）
// ★ 录入不在这里做：embedding 由 AI 采集链路产出后调 enrollFace() 入库；
//   这里只展示/删除。库空或不可用时直接说清楚，不造假人。
//
// ★ 2026-11-20 改版: 统一 Card/Btn/Chip 与 ink 字色。
//   ★ 角色胶囊不再用红/蓝实心 —— "管理员=红色实心"与红=告警冲突;
//     改浅底深字(管理员=主色浅底, 运维=正常绿浅底), 语义不打架。
//   ★ 删除按钮改 dangerOutline(白底红描边): 高风险但不该抢视线。
PageBase {
    title: "人脸库"
    contentSpacing: 14
    id: page
    backVisible: true
    onBackClicked: AppCore.requestOpenSection("系统")
    // ★ G-013（2026-12-09）：faces 不再在创建时一次性求值 —— 原来绑定
    //   `property var faces: AppCore.subsys.faceLib` 只在组件创建时拉一次，
    //   删除后列表不刷新，界面持有的旧列表与新库错位（序号↔姓名漂移 → 删错人）。
    //   改为显式刷新（双保险）：创建完成拉一次 + faceChanged 时再拉。
    property var faces: []
    // K15：读取开放，写入必须先经管理员认证。删除确认保存目标姓名快照，
    // 列表刷新不能改变待确认对象。
    property string pendingRemoveName: ""
    property string removeTip: ""

    // ★ 2026-12-11：比对阈值**不在本页**（已迁到「参数设置 → 人脸识别」）。
    //   它是出厂标定参数，和"录入/删除人员"不是一类操作；摆在库里等于把内部
    //   数字（0.363、余弦相似度）露给值班员，还允许随手改"谁能刷脸下发"。
    Component.onCompleted: { faces = AppCore.subsys.faceLib }
    Connections {
        target: AppCore.subsys
        function onFaceChanged() { page.faces = AppCore.subsys.faceLib }
    }
    function roleTint(r){ return r === "管理员" ? Theme.primarySoft : Theme.okSoft; }
    function roleInk(r) { return r === "管理员" ? Theme.primary : Theme.ok; }
    function requestEnroll() {
        enrollDlg.open()
    }
    function requestRemove(name) {
        page.pendingRemoveName = name
        page.removeTip = ""
        removeConfirm.open()
    }
    Connections {
        target: AppCore
        function onFaceWriteFinished(action, ok, message) {
            if (action === "faceEnroll") {
                enrollDlg.busy = true
                enrollDlg.msg = ok ? "管理员认证通过，正在采集" : (message || "管理员授权未通过，已拒绝录入")
                enrollDlg.writeAuthorized = ok
                if (!ok) enrollDlg.busy = false
            } else if (action === "faceRemove") {
                page.writeAuthorized = ok
                page.removeTip = message
                if (!ok) page.pendingRemoveName = ""
            } else if (action === "faceSetRole") {
                page.removeTip = message
                AppCore.subsys.loadFaceLib()
            }
        }
    }
    // 本页不再改内容列 height：空库时的高度由下方空态块的固定高承担，
    // 有人员时按内容自然高（曾是 contentHeight 绑定环的来源，2026-11-23 拆除）。

    RowLayout { Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20; spacing: 10
        // 2026-10-30：录入接通了。取当前视频画面里最大的一张脸 → YuNet → SFace → 入库。
        // 之前只留一个"刷新"，库永远是空的，刷脸授权就永远认不出人。
        Btn { text: "录入人脸"; variant: "primary"; tone: Theme.primaryFill; fs: 15
              Layout.preferredHeight: 52; Layout.preferredWidth: 140
              onClicked: page.requestEnroll() }
        Btn { text: "刷新"; variant: "outline"; fs: 14
              Layout.preferredHeight: 52; Layout.preferredWidth: 96
              onClicked: AppCore.subsys.loadFaceLib() }
        Item { Layout.fillWidth: true }
        Label { text: "共 " + faces.length + " 人"
                font.pixelSize: 13; color: Theme.ink3 }
    }


    // 空库说明：不显示"0 人"一张空卡片，而是说清"为什么空 + 怎么办"。
    // 固定 420 高撑出居中空态；不再用 fillHeight 改整列高度（绑定环来源）。
    ColumnLayout {
        visible: faces.length === 0
        Layout.fillWidth: true
        // 空库说明块：固定高度即可撑出"居中的空态"，不再靠 max(implicit, page.height)
        // 撑满整页 —— 那条链正是 contentHeight 绑定环的来源。
        Layout.preferredHeight: 520
        Layout.leftMargin: 16; Layout.rightMargin: 16
        spacing: 12
        Item { Layout.fillHeight: true }
        EmptyState {
            icon: "person"
            title: "还没有登记任何人"
            body: "点「录入人脸」并完成管理员认证后，输入姓名和角色再采集。\n空库不允许免认证写入；首次登记须由管理员现场操作。\n采集会自己抓一帧，不需要先打开视频页。"
        }
        Item { Layout.fillHeight: true }
    }

    // ---------- 人员卡片(均分剩余高度) ----------
    Repeater {
        model: faces
        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.bottomMargin: index === faces.length - 1 ? 8 : 0
            // ★ 原来 fillHeight：库里有 1 人时这张卡被拉满整页、头像飘在中央。
            //   人员行是列表，不是仪表盘 —— 固定 96，多了就滚动。
            Layout.preferredHeight: 96
            RowLayout { anchors.fill: parent; anchors.margins: 14; spacing: 14
                Rectangle { width: 56; height: 56; radius: 28; color: Theme.primaryFill; Layout.alignment: Qt.AlignVCenter
                    Label { anchors.centerIn: parent; text: modelData.name.length > 0 ? modelData.name[0] : "?"; color: Theme.onSolid; font.bold: true; font.pixelSize: 22 } }
                ColumnLayout { Layout.alignment: Qt.AlignVCenter; spacing: 6
                    Label { text: modelData.name; font.pixelSize: 18; font.bold: true; color: Theme.ink }
                    RowLayout { spacing: 10
                        Rectangle {
                            width: 58; height: 22; radius: 11; color: page.roleTint(modelData.role)
                            Label { anchors.centerIn: parent; text: modelData.role
                                color: page.roleInk(modelData.role); font.pixelSize: 12; font.bold: true } }
                        Label { text: "登记 " + modelData.faces + " 张"; font.pixelSize: 12; color: Theme.ink3 }
                    }
                }
                Item { Layout.fillWidth: true }
                Btn {
                    text: "删除"; variant: "dangerOutline"; fs: 13
                    Layout.preferredHeight: 52; Layout.preferredWidth: 76
                    Layout.alignment: Qt.AlignVCenter
                    // ★ G-013（2026-12-09）：按姓名删除，不再传屏侧序号 id ——
                    //   旧列表未刷新时 id 会映射到库内另一个人（删错人）。
                    onClicked: page.requestRemove(modelData.name)
                }
                Btn {
                    text: "改角色"; variant: "outline"; fs: 13
                    Layout.preferredHeight: 52; Layout.preferredWidth: 88
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: {
                        const nextRole = modelData.role === "管理员" ? "operator" : "admin"
                        page.removeTip = "将为「" + modelData.name + "」变更为"
                              + (nextRole === "admin" ? "管理员" : "运维") + "，须管理员认证"
                        AppCore.requestFaceWriteAuth("修改人员角色", "faceSetRole",
                            { "name": modelData.name, "role": nextRole })
                    }
                }
            }
        }
    }

    // 页脚说明：这一页只有一行人员，下方会留大片空白 —— 用一句"权限口径"
    // 收住页面，比空着更像"有意的留白"。
    Label {
        visible: faces.length > 0
        Layout.fillWidth: true
        Layout.leftMargin: 20; Layout.rightMargin: 20; Layout.topMargin: 4
        text: page.removeTip !== "" ? page.removeTip
             : "人员列表可公开查看；录入、改角色、删除须管理员认证。管理员可执行控制操作，运维仅可查看与自检；未知角色一律拒绝。"
        font.pixelSize: 12; color: Theme.ink3
        wrapMode: Text.WordWrap
    }

    // K15/U-11：删除必须显示目标姓名并要求逐字确认；确认内容仍由后端再次核对。
    Popup {
        id: removeConfirm
        modal: true; width: 390; height: 330
        anchors.centerIn: Overlay.overlay
        background: Panel {}
        Overlay.modal: Rectangle { color: Theme.scrim }
        onAboutToHide: removeNameInput.text = ""
        Column {
            anchors.centerIn: parent; width: parent.width - 48; spacing: 14
            Label { text: "删除授权人员"; font.pixelSize: 19; font.bold: true; color: Theme.danger
                    horizontalAlignment: Text.AlignHCenter; width: parent.width }
            Label { text: "将删除「" + page.pendingRemoveName + "」及其照片。请输入姓名确认："
                    wrapMode: Text.WordWrap; font.pixelSize: 14; color: Theme.ink; width: parent.width }
            Input { id: removeNameInput; width: parent.width; height: 46
                    placeholderText: "输入待删除人员姓名"; font.pixelSize: 16 }
            Label { visible: page.removeTip !== ""; text: page.removeTip; width: parent.width
                    wrapMode: Text.WordWrap; font.pixelSize: 13; color: Theme.danger }
            Btn { text: "确认删除"; variant: "dangerOutline"; width: parent.width; height: 52
                  enabled: removeNameInput.text.trim() === page.pendingRemoveName
                  onClicked: {
                      const req = { "name": page.pendingRemoveName,
                                    "confirmedName": removeNameInput.text }
                      AppCore.requestFaceWriteAuth("删除人员：" + page.pendingRemoveName, "faceRemove", req)
                      page.removeTip = "请先完成管理员认证，再次确认后执行删除"
                      removeConfirm.close()
                  } }
            Btn { text: "取消"; variant: "ghost"; width: parent.width; height: 52
                  onClicked: removeConfirm.close() }
        }
    }

    // ---------- 录入弹窗：姓名 + 角色 → 采一帧入库 ----------
    // ★ 这里不做"预览再确认"的花活：柜前采集就是一次快门，
    //   失败会明确说卡在哪一步（没画面/没脸/没模型/写库失败），不假装成功。
    Popup {
        id: enrollDlg
        // Popup 没有 anchors.verticalCenterOffset（写了会报 non-existent property），
        //   键盘避让交给 bottomMargin，与 DialogCard 同一套口径
        modal: true
        // ★ 2026-12-04：加取景预览后必须加高。原来 360 只够表单，
        //   用户在"未检测到人脸"时看不到画面，无法自己纠正（对着哪里、离多远）。
        // ★ 2026-12-09：取景框改为与视频同比例的竖框（160×270 ≈ 0.5926）。
        //   板载摄像头是竖图（640×1080），横框铺满会裁掉上下大半张脸；
        //   框适配视频后不裁不留边，取景里能看到完整人脸。
        width: 400; height: 704
        anchors.centerIn: Overlay.overlay
        bottomMargin: KeyPad.active ? KeyPad.panelHeight : 0
        // 弹窗收起顺带收键盘，与 DialogCard 同口径
        onAboutToHide: {
            if (enrollDlg.busy) return // 已授权采集在途，关闭会丢失回执且照片发布无确认
            KeyPad.detach()
        }
        closePolicy: KeyPad.active ? Popup.CloseOnEscape
                                   : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)
        background: Rectangle { color: Theme.surface; radius: Theme.rCard; border.color: Theme.line; border.width: 1 }
        // 与 DialogCard 同一口径遮罩：modal 但不 dim 时弹层像贴纸
        Overlay.modal: Rectangle { color: Theme.scrim }

        property string msg: ""
        property bool   busy: false
        // ★ 2026-12-14：**只表示"管理员认证已通过"这一个事实**，不再拿它当输入框的
        //   使能条件。原因：认证的唯一入口是「采集并保存」按钮，而那个按钮又要求
        //   先填姓名 —— 首次进本页时输入框禁用、填不了字、按钮也就永远不可点，
        //   形成死锁（只有先做过删除/改角色认证、page.writeAuthorized 为真时才"碰巧能用"）。
        //   正确口径：姓名/角色可以随便填，真正的门槛在**写库**那一步（点按钮才发起认证）。
        property bool   writeAuthorized: false
        // 取景预览的状态：wait（等画面）/ ready（有画面，可采）/ noface / ok / fail
        //   ready 由 CameraPreview 自己从"有帧"推出，这里只管业务结果
        property string camState: "wait"
        // ★ G-016（2026-12-09）：预热流健康状态（每秒拉，非空=无画面/正在重试）。
        property string camStatusText: ""
        onOpened: {
            nameInput.text = ""; roleBox.currentIndex = 1
            enrollDlg.msg = ""; enrollDlg.busy = false
            enrollDlg.writeAuthorized = page.writeAuthorized
            enrollDlg.camState = "wait"; enrollDlg.camStatusText = ""
            AppCore.subsys.faceWarmStart()   // 预热，采集只需百毫秒
        }
        onClosed: AppCore.subsys.faceWarmStop()

        // ★ G-016（2026-12-09）：录入弹层期间每秒拉一次预热流健康状态 ——
        //   摄像头被拔/被占时直接说"无新画面"，不要把用户按在"请正对"上干等。
        Timer {
            interval: 1000; repeat: true
            running: enrollDlg.opened && !enrollDlg.busy
            onTriggered: { if (!enrollDlg.busy) enrollDlg.camStatusText = AppCore.subsys.aiCameraStatus() }
        }

        Column {
            anchors.centerIn: parent; spacing: 12; width: parent.width - 48
            Label { text: "录入人脸"; font.pixelSize: 18; font.bold: true; color: Theme.ink
                    horizontalAlignment: Text.AlignHCenter; width: parent.width }
            Label { text: enrollDlg.writeAuthorized ? "管理员认证已通过，请正对摄像头采集新人员"
                      : "填写姓名与角色后点「采集并保存」，会先要求管理员认证"; font.pixelSize: 13; color: Theme.ink3
                    horizontalAlignment: Text.AlignHCenter; width: parent.width }
            // ★ 2026-12-04：取景预览。以前这里只有"未检测到人脸"一句，
            //   用户不知道自己在画面里的位置，只能盲试 —— 这是本次最主要的问题。
            //   组件与刷脸授权弹层共用（components/CameraPreview.qml）。
            //   ★ 2026-12-09：竖框 + 状态条挪到框外 —— 竖框只有 160 宽，
            //     框内 26px 状态条只剩四五个字，用户读不到"该怎么站"。
            Item {
                width: parent.width; height: 270
                CameraPreview {
                    id: enrollCam
                    anchors.centerIn: parent
                    width: 160; height: 270
                    scene: "enroll"
                    state: enrollDlg.camState
                    showStateBar: false
                }
            }
            Label {
                width: parent.width
                text: enrollCam.stateText
                color: enrollCam.effectiveState === "ok" ? Theme.ok
                     : enrollCam.effectiveState === "noface" ? Theme.warn : Theme.ink3
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            // ★ 2026-12-11：与授权弹层统一失败提示（距离/背光），不再只有"未检测到人脸"。
            Label {
                visible: enrollDlg.camState === "fail"
                width: parent.width
                text: "提示：正对镜头 · 距离 0.5~1 米 · 别背光"
                color: Theme.ink3
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            // ★ G-016（2026-12-09）：预热流没画面时如实说原因（每秒刷新）。
            Label {
                width: parent.width
                visible: enrollDlg.camStatusText !== ""
                text: enrollDlg.camStatusText
                color: Theme.danger
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
            }
            Input {
                id: nameInput; width: parent.width; height: 46
                // 允许先填：写库门槛在按钮那一步（requestFaceWriteAuth），不在打字这一步
                enabled: !enrollDlg.busy
                placeholderText: "英文名 / 人员编号"
                maximumLength: 40
                font.pixelSize: 16; horizontalAlignment: Text.AlignHCenter
                // 软键盘只有英文与数字；显式声明 Latin 字符集，
                // 平台输入法即便被唤起也不给中文候选。
                inputMethodHints: Qt.ImhPreferLowercase | Qt.ImhLatinOnly | Qt.ImhNoPredictiveText
            }
            Select {
                id: roleBox; width: parent.width; height: 52
                enabled: !enrollDlg.busy
                model: ["管理员", "运维"]
                // 界面显示中文，入库存 operator/admin（与 FaceStore/审计口径一致）
                property var codes: ["admin", "operator"]
            }
            Label {
                visible: enrollDlg.msg !== ""
                text: enrollDlg.msg; width: parent.width
                font.pixelSize: 13; color: Theme.danger; wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
            Btn {
                text: enrollDlg.busy ? "采集中…" : "采集并保存"
                // 只要有姓名就能点 —— 点下去先弹管理员认证，认证过了才真正采/写
                enabled: !enrollDlg.busy && nameInput.text.trim().length > 0
                width: parent.width; height: 52   // 容器是普通 Column，Layout.* 无效，直接写 height
                variant: "primary"; tone: Theme.primaryFill; fs: 15
                onClicked: {
                    // K15：重新取得与本次姓名/角色绑定的一次性管理员授权；
                    // AppCore 从固定请求取目标参数，QML 不能在采集回调后改对象。
                    page.writeAuthorized = false
                    enrollDlg.writeAuthorized = false
                    AppCore.requestFaceWriteAuth("录入人脸", "faceEnroll", {
                        "name": nameInput.text.trim(), "role": roleBox.codes[roleBox.currentIndex]
                    })
                }
            }
            Btn {
                text: "取消"; width: parent.width; height: 44
                variant: "ghost"; fs: 14
                onClicked: enrollDlg.close()
            }
        }
        // ★ G-189（2026-12-10）：onFaceEnrollDone 原来嵌在 Column 里（8 空格缩进，
        //   与 Column 同级），作用是弹窗级而不是列表级 —— 视觉层级与实际作用域不符，
        //   以后往 Column 里加控件时很容易把它挪进更深一层（信号就收不到了）。
        //   移到弹窗根作用域，缩进与 Timer/onOpened 一致。
        Connections {
            target: AppCore.subsys
            function onFaceEnrollDone(r) {
                enrollDlg.busy = false
                if (r.ok === true) {
                    enrollDlg.camState = "ok"
                    enrollDlg.writeAuthorized = false
                    AppCore.subsys.loadFaceLib(); enrollDlg.close()
                }
                // ★ 2026-12-04：错误分两处说 —— 预览状态条讲"画面怎么了"，
                //   这里只讲"下一步该做什么"，不再重复同一句话。
                //   另外文案不能说死"网线"：真板取帧源是板载 MIPI 摄像头
                //   （DDCJ_AI_SOURCE=/dev/video0），照旧写会误导排查方向。
                else if (r.reason === "no_frame") {
                    enrollDlg.camState = "fail"
                    enrollDlg.msg = "取不到画面：检查摄像头接线与供电"
                }
                else if (r.reason === "no_face") {
                    enrollDlg.camState = "noface"
                    enrollDlg.msg = "没检测到人脸：看上面画面，把脸放进圆圈里再试"
                }
                else if (r.reason === "no_model") {
                    enrollDlg.camState = "fail"
                    enrollDlg.msg = "识别模型未就绪，请联系运维检查模型配置"
                }
                // ★ G-074（2026-12-09）：质量门槛拒绝 —— 必须说清"怎么重录"，
                //   不能只报一句"录入失败"让用户反复试同一姿势。
                else if (r.reason === "low_quality" || r.reason === "far_face"
                         || r.reason === "blurry") {
                    enrollDlg.camState = "noface"
                    enrollDlg.msg = "人脸质量不够：请正对、靠近并保证光线充足后重录"
                }
                else {
                    enrollDlg.camState = "fail"
                    enrollDlg.msg = "录入失败，请重试或联系运维检查人员库"
                }
            }
        }
    }

    
}
