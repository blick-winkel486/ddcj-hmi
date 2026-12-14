import QtQuick 2.15
import QtQuick.Controls 2.15
import "qrc:/src/qml/components"

// 高风险操作认证弹层
//   ★ 认证对象已按点表收敛为真实存在的闭锁/挂牌类操作(2026-10-24):
//       禁止合闸 投入/解除(线圈13) · 挂牌/摘牌(线圈14) · 带电检测自检(线圈11)
//       遥控分闸 —— 点表暂无下发目标, 保留待与主板侧确认能否扩展分合闸出口
//   人脸认证失败 → 操作密码兜底: 密码取主板 0x0039 ADMIN_CODE(1~9999, 默认 1234),
//   与"功能设置"页门禁同一口径, 不再有硬编码 6 位密码。
//
//   ★ 2026-10-30：人脸这条路**从假的变成真的**。
//     原来那个"模拟识别通过"按钮点了就过 —— 等于任何人不刷脸也能授权高危操作。
//     现在改成：弹层打开就每 600ms 采一帧做 1:N 比对（RKNN YuNet + SFace），
//     认出来的人自动通过并显示姓名+相似度；认不出来就停在"重新识别 / 用密码"。
//   ★ 2026-12-09 / 审计 G-088：认出后**不再 0.8 秒自动执行**。柜前常有多人，
//     1:N 误命中的若是围观者，高危指令会被无声下发。现在停在"已通过 + 姓名 +
//     相似度"，同一位置的按钮变「确认执行」——认出即展示的快反馈保留，最后一步由人拍板。
Popup {
    id: dlg
    modal: true
    width: 440; height: 552
    background: Panel {}
    // 与 DialogCard 同一口径的遮罩：原来 modal 但没 dim，弹层像贴纸压在页面上
    Overlay.modal: Rectangle { color: Theme.scrim }
    property string operation: "关键操作"     // 由 requestFaceAuth 传入
    property bool   usePassword: false        // true = 切到密码兜底页
    // 切到密码页即把焦点给密码框 → Input 自动 KeyPad.attach、键盘跟着弹出，
    // 用户不必再点一下输入框
    onUsePasswordChanged: {
        if (usePassword) Qt.callLater(function() { pwdInput.forceActiveFocus() })
    }
    property string authMethod: "face"        // face / password —— 交给审计留痕
    // ★ K41（2026-12-12）：安全帽是持续状态，不是打开弹层时的快照。
    //   直接绑定防抖后的实时属性；新告警立即使人脸确认失效并恢复识别。
    //   最终执行端仍独立读取实时状态，本属性只负责提示和密码例外语义。
    property bool   helmetViolation: AppCore.inference.helmetViolation

    onHelmetViolationChanged: {
        if (!helmetViolation) return
        if (usePassword) return
        // 已通过/已签发但未消费的确认在新告警出现后全部失效，避免旧通过态继续显示。
        authToken = ""
        resultFresh = false
        evidenceTimer.stop()
        whoName = ""; whoScore = 0
        scanState = "idle"; scanText = "检测到未戴安全帽，请先戴好；戴好后需重新识别"
        tries = 0
        AppCore.invalidateAuth("安全帽告警新增")
        if (opened) {
            authGeneration = AppCore.beginAuth(action)
            scanTimer.start()
        }
    }

    // 识别状态：idle 未开始 / ok 已认出 / fail 没认出
    property string scanState: "idle"
    property string scanText: "请正对柜前摄像头"
    // ★ G-016（2026-12-09）：预热流健康状态（后端每秒拉，非空=无画面/正在重试）。
    property string camStatus: ""
    property string whoName: ""
    property string whoRole: ""
    property real   whoScore: 0
    property int    tries: 0
    property string shotName: "人脸认证"      // 只给截图驱动当归档名（自带标题栏，无 title）
    property string action: ""
    property var authGeneration: 0
    property string authToken: ""
    property bool resultFresh: false

    function reset() {
        dlg.usePassword = false; dlg.authMethod = "face"
        dlg.authToken = ""; dlg.resultFresh = false
        evidenceTimer.stop()
        pwdInput.text = ""; pwdTip.text = ""
        dlg.scanState = "idle"; dlg.scanText = "请正对柜前摄像头"; dlg.camStatus = ""
        dlg.whoName = ""; dlg.whoRole = ""; dlg.whoScore = 0; dlg.tries = 0
        scanTimer.stop()
    }
    onOpened: {
        dlg.reset()
        dlg.authGeneration = AppCore.beginAuth(dlg.action)

        // 预热一路低频 RTSP：否则每次尝试都要重连（实测一次授权花 24 秒）
        AppCore.subsys.faceWarmStart()
        scanTimer.start()
    }
    onClosed: {
        scanTimer.stop()
        evidenceTimer.stop()
        AppCore.subsys.faceWarmStop()
        // 确认执行时先签发句柄再关闭：此时只作废旧识别结果，保留句柄给
        // main.qml 的 accepted 同步消费；取消/失败关闭则整个会话作废。
        if (dlg.authToken === "") AppCore.invalidateAuth("认证弹层关闭")
        dlg.resultFresh = false
    }

    // 每 600ms 采一帧比对一次。失败不刷屏报错，只更新提示文字。
    Timer {
        id: scanTimer
        interval: 600; repeat: true; running: false
        onTriggered: {
            if (dlg.usePassword) return
            if (dlg.scanState === "ok") return
            // 异步：后台线程取帧+推理，结果走 faceRecognizeDone 信号回来（见 applyResult）
            AppCore.subsys.recognizeFaceAsync(dlg.authGeneration)
        }
    }

    Connections {
        target: AppCore
        function onAuthAuthorizationRejected(generation, reason) {
            if (!dlg.opened || dlg.usePassword) return
            if (String(generation) !== String(dlg.authGeneration)) return
            dlg.scanState = "fail"
            dlg.scanText = reason
            evidenceTimer.stop()
            scanTimer.stop()
        }
    }

    Connections {
        target: AppCore
        function onAuthFaceAccepted(generation, name, role, score, expiresInMs) {
            if (!dlg.opened || dlg.usePassword) return
            if (String(generation) !== String(dlg.authGeneration)) return
            if (dlg.helmetViolation) {
                dlg.scanState = "fail"
                dlg.scanText = "检测到未戴安全帽，请先戴好再重新识别；也可用操作密码授权"
                return
            }
            dlg.scanState = "ok"
            dlg.whoName = name
            dlg.whoRole = role
            dlg.whoScore = score
            dlg.scanText = "认证通过：" + name + "（" + (role === "admin" ? "管理员" : "运维") + "）"
            dlg.resultFresh = true
            evidenceTimer.interval = Math.max(1, Number(expiresInMs))
            evidenceTimer.restart()
            scanTimer.stop()
        }
    }

    Connections {
        target: AppCore
        function onAuthFaceRejected(generation, reason) {
            if (!dlg.opened || dlg.usePassword) return
            if (String(generation) !== String(dlg.authGeneration)) return
            if (dlg.scanState === "ok") return
            dlg.scanState = "fail"
            dlg.scanText = reason
        }
    }

    // 识别证据按真实帧龄的剩余寿命倒计时，不从“收到结果”重新给 3 秒。
    Timer {
        id: evidenceTimer
        interval: 3000; running: false
        onTriggered: {
            AppCore.reportAuthTimeout(dlg.action, dlg.authGeneration, dlg.whoName, dlg.whoScore)
            dlg.resultFresh = false
            dlg.scanState = "idle"; dlg.scanText = "认证已过期，请重新正对摄像头"
            dlg.whoName = ""; dlg.whoRole = ""; dlg.whoScore = 0
            if (dlg.opened && !dlg.usePassword) scanTimer.start()
        }
    }

    // ★ G-016（2026-12-09）：预热流健康每秒拉一次（仅人脸模式且弹层打开）。
    //   画面断了要立刻报"无新画面/正在重试"，不能让用户对着死掉的摄像头一直站。
    Timer {
        interval: 1000; repeat: true
        running: dlg.opened && !dlg.usePassword
        onTriggered: dlg.camStatus = AppCore.subsys.aiCameraStatus()
    }

    // 已打开的弹层再次收到动作请求时不会重发 opened，用后端代次信号同步。
    Connections {
        target: AppCore
        function onAuthGenerationChanged(generation) {
            if (dlg.opened) dlg.authGeneration = generation
        }
    }

    // 收到后台识别结果
    function applyResult(r) {
        if (!dlg.opened || dlg.usePassword) return
        if (String(r.authGeneration) !== String(dlg.authGeneration)) return
        if (dlg.scanState === "ok") return
        // 原始 r.ok 不是授权：后端校验真实帧龄/会话后才发 authFaceAccepted。
        if (r.ok === true) return
        // ★ 2026-12-11：no_face 单独成态（取景框按 noface 显示橙色提示），
        //   不再与"识别失败"混在一起 —— 人没站进画面 ≠ 不是授权人员。
        dlg.scanState = (r.reason === "no_face") ? "noface" : "fail"
        dlg.tries += 1
        if (r.reason === "no_frame")       dlg.scanText = "取不到画面：摄像头未连通或预览刚启动，稍等再试"
        else if (r.reason === "no_face")   dlg.scanText = "没检测到人脸，请正对摄像头"
        else if (r.reason === "empty_db")  dlg.scanText = "人脸库是空的，先到「人脸库」页录入"
        else if (r.reason === "unknown") {
            // ★ 2026-11-02：原来直接把后端 detail 塞进括号，画面里没人时显示
            //   "不是授权人员（最像 —（0.000），低于阈值 0.950）"——两层括号加破折号，读不懂。
            //   这里用后端给的数值自己拼一句人话。
            var nm = (r.name && r.name !== "") ? r.name : "";
            var s  = Number(r.score || 0).toFixed(3);
            var th = Number(r.threshold || 0).toFixed(3);
            dlg.scanText = nm
                ? "不像 " + nm + "（相似度 " + s + " < " + th + "）"
                : "画面里的人不在人脸库（相似度 " + s + " < " + th + "）";
        }
        else if (r.reason === "no_model")  dlg.scanText = "识别模型未就绪，请用操作密码授权"
        else                               dlg.scanText = "识别失败，请重试或使用操作密码授权"
        if (dlg.tries >= 20) {
            scanTimer.stop()
            dlg.scanText += "（已尝试 12 秒，可重试或用密码）"
        }
    }
    Connections {
        target: AppCore.subsys
        function onFaceRecognizeDone(r) { dlg.applyResult(r) }
    }

    Column {
        anchors.centerIn: parent; spacing: 12; width: parent.width - 48
        Label {
            text: "高风险操作：" + dlg.operation
            font.pixelSize: 18; font.bold: true; color: Theme.danger
            horizontalAlignment: Text.AlignHCenter; width: parent.width
        }
        // ★ G-016（2026-12-09）：预热流没画面时先报"为什么取不到"，而不是让用户
        //   对着一个已经死掉的摄像头一直"请正对"。状态每秒从后端拉一次。
        Label {
            visible: !dlg.usePassword && dlg.camStatus !== ""
            text: dlg.camStatus
            font.pixelSize: 13; color: Theme.danger
            horizontalAlignment: Text.AlignHCenter; width: parent.width
            wrapMode: Text.Wrap
        }
        Label {
            visible: true
            // ★ 2026-12-11：不再与 camStatus 互斥 —— 摄像头异常时要同时看到
            //   "为什么没画面"和"识别结果/该怎么站"，少一条用户就不知道下一步。
            text: dlg.usePassword ? "请输入操作密码" : dlg.scanText
            font.pixelSize: 14
            color: dlg.scanState === "ok" ? Theme.ok
                 : dlg.scanState === "fail" ? Theme.danger
                 : dlg.scanState === "noface" ? Theme.warn : Theme.ink3
            horizontalAlignment: Text.AlignHCenter; width: parent.width
            wrapMode: Text.Wrap
        }
        // ★ 2026-12-10：未戴安全帽告警。人脸过了也会被后端拦 —— 说清楚，别让人白刷脸。
        Label {
            visible: dlg.helmetViolation
            text: "检测到未戴安全帽，请先戴好再操作。\n若确认是误报，请点“知晓告警并继续”，用操作密码授权（会留痕）。"
            font.pixelSize: 13; color: Theme.warn
            horizontalAlignment: Text.AlignHCenter; width: parent.width
            wrapMode: Text.Wrap
        }

        // ---------- 状态 A: 人脸认证 ----------
        // ★ 2026-11-02 改：原来这里是个 130×130 的深色方块，里面只有一个符号
        //   （● / … / ✓）。用户根本看不出"摄像头对着哪、我在不在框里"，
        //   而且用"…"表示失败，几乎所有人都理解成"加载中"，会一直站着等。
        //   现在直接显示摄像头看到的那一帧（C++ 侧 AiFrameProvider），
        //   失败再给明确的红叉 + 角标，并补一句怎么站才对。
        Item {
            id: camBox
            visible: !dlg.usePassword
            // ★ 2026-12-09：170×170 方框改为竖框 110×186（≈ 0.591，与 384×648 帧同比例）。
            //   板载摄像头出竖图，方框/横框铺满必然裁掉上下半张脸；框适配视频后
            //   不裁不留边，取景里看到的就是摄像头真实画面。
            width: 110; height: 186
            anchors.horizontalCenter: parent.horizontalCenter

            // ★ 2026-12-04：这里原来自己写了一份"取景框 + 加载占位 + 状态角标 + 刷新定时器"，
            //   与人脸录入弹层需要的是同一件东西。已抽成 components/CameraPreview.qml，
            //   两处共用 —— 改一次两处生效，不再各自漂移。
            //   状态映射：idle → wait（组件内部有帧后自动转 ready）。
            CameraPreview {
                id: camPreview
                anchors.fill: parent
                scene: "auth"
                state: dlg.scanState === "ok"     ? "ok"
                     : dlg.scanState === "noface" ? "noface"
                     : dlg.scanState === "fail"   ? "fail"
                                                  : "wait"
                showStateBar: false      // 提示统一放在框外（下面这一行）
                showBadge: false         // 下方已显示"认证通过/失败 + 相似度"，不再重复角标
            }
        }
        // ★ 2026-12-11 统一取景引导：接 CameraPreview.stateText（与录入同一套文案），
        //   只在这一行显示 —— 初始 idle 仍用"请正对…"，ready/noface/fail 用组件口径。
        Label {
            visible: !dlg.usePassword
                     && (camPreview.effectiveState === "ready"
                         || dlg.scanState === "noface"
                         || dlg.scanState === "fail")
            text: dlg.scanState === "noface" ? camPreview.stateText
                : camPreview.effectiveState === "ready" ? camPreview.stateText
                : "提示：正对镜头 · 距离 0.5~1 米 · 别背光"
            font.pixelSize: 12
            color: dlg.scanState === "noface" ? Theme.warn
                 : camPreview.effectiveState === "ready" ? Theme.ok : Theme.ink3
            horizontalAlignment: Text.AlignHCenter; width: parent.width
            wrapMode: Text.WordWrap
        }
        // 认出来的是谁、像到什么程度 —— 这两个数必须显示，否则"刷脸通过"没有可追溯性
        Label {
            visible: !dlg.usePassword && dlg.scanState === "ok"
            text: dlg.whoName + "　相似度 " + dlg.whoScore.toFixed(3)
            font.pixelSize: 15; font.bold: true; color: Theme.ok
            horizontalAlignment: Text.AlignHCenter; width: parent.width
        }
        Btn {
            visible: !dlg.usePassword
            // ★ 2026-12-09 / G-088：认出人后同一位置从禁用的"已通过"改为可点的「确认执行」。
            //   位置不动，语义从"通知"变成"人工确认"；只有点它才 close + accepted。
            text: dlg.scanState === "ok" ? "确认执行" : "重新识别"
            variant: "primary"
            tone: dlg.scanState === "ok" ? Theme.okFill : Theme.primaryFill
            fs: 16
            width: parent.width; height: 52
            onClicked: {
                if (dlg.scanState === "ok") {
                    if (dlg.helmetViolation) {
                        dlg.scanState = "idle"
                        dlg.scanText = "安全帽状态已变化，请戴好后重新识别"
                        scanTimer.start()
                        return
                    }
                    dlg.authMethod = "face"
                    dlg.authToken = String(AppCore.completeFaceAuth(dlg.authGeneration))
                    if (dlg.authToken === "" || dlg.authToken === "0") {
                        dlg.authToken = ""
                        dlg.scanState = "fail"
                        dlg.scanText = "当前身份无权执行该操作，或认证已失效，请重新认证"
                        dlg.resultFresh = false
                        return
                    }
                    dlg.close()
                    dlg.accepted()
                    return
                }
                dlg.tries = 0; dlg.scanState = "idle"; scanTimer.start()
            }
        }
        Btn {
            visible: !dlg.usePassword
            text: dlg.helmetViolation ? "知晓告警并继续" : "用操作密码授权"
            variant: "outline"; fs: 15
            width: parent.width; height: 52
            onClicked: {
                scanTimer.stop()
                dlg.resultFresh = false
                dlg.authToken = ""
                AppCore.invalidateAuth("切换密码认证")
                // 同一动作重新开会话：旧人脸结果不能带到密码路径。
                dlg.authGeneration = AppCore.beginAuth(dlg.action)
                dlg.usePassword = true
            }
        }
        Btn {
            visible: !dlg.usePassword
            text: "取消"
            variant: "ghost"; fs: 14
            width: parent.width; height: 52
            onClicked: { dlg.close(); dlg.rejected() }
        }

        // ---------- 状态 B: 操作密码(0x0039 ADMIN_CODE) ----------
        Input {
            id: pwdInput
            visible: dlg.usePassword
            width: parent.width; height: 46
            echoMode: TextInput.Password
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: 20
            placeholderText: "1~9999"
            validator: IntValidator { bottom: 1; top: 9999 }
        }
        Label {
            id: pwdTip
            visible: dlg.usePassword && text !== ""
            text: ""
            font.pixelSize: 13; color: Theme.danger
            horizontalAlignment: Text.AlignHCenter; width: parent.width
        }
        Btn {
            visible: dlg.usePassword
            text: "确认授权"
            variant: "primary"; tone: Theme.primaryFill; fs: 16
            width: parent.width; height: 52
            onClicked: {
                // ★ 2026-12-10：有安全帽告警时，密码是"override"语义（确认误报/已知晓），
                //   后端据此放行并留痕；平时仍是普通密码兜底。
                // 点击这一刻重新取实时状态：按钮显示后状态可能再次翻转。
                dlg.authMethod = AppCore.inference.helmetViolation ? "password_override" : "password"
                // ★ G-030（2026-12-09）：走 detailed 版本 —— 失败计数/剩余次数/锁定秒数
                //   都由后端给出（状态在 C++，QML 只负责显示；不要先 verify 再 detailed，
                //   否则一次失败会被记两次）。
                var result = AppCore.completePasswordAuth(dlg.authGeneration, pwdInput.text,
                                                          AppCore.inference.helmetViolation)
                if (result.token !== "") {
                    dlg.authToken = String(result.token)
                    dlg.close(); dlg.accepted()
                } else {
                    // 后端只校验一次，失败原因原样返回，不重复累计失败次数。
                    pwdTip.text = result.error
                    pwdInput.text = ""
                }
            }
        }
        Btn {
            visible: dlg.usePassword
            text: "返回刷脸"
            variant: "ghost"; fs: 14
            width: parent.width; height: 52
            onClicked: {
                AppCore.invalidateAuth("返回刷脸")
                dlg.authGeneration = AppCore.beginAuth(dlg.action)
                dlg.usePassword = false; dlg.tries = 0; dlg.scanState = "idle"
                dlg.authToken = ""; dlg.resultFresh = false
                scanTimer.start()
            }
        }
        Btn {
            visible: dlg.usePassword
            text: "取消"
            variant: "ghost"; fs: 14
            width: parent.width; height: 52
            onClicked: { dlg.close(); dlg.rejected() }
        }
    }
    signal accepted()
    signal rejected()
}
