pragma Singleton
import QtQuick 2.15

// ============================================================
// 软键盘状态（纯逻辑，不画任何东西）
// ------------------------------------------------------------
// 为什么做成单例：Input 分散在 14 个页面和 7 个弹窗里，
//   键盘只能有一个，状态也就只能有一份。视图在 main.qml 的 SoftKeyboard 层。
//
// 背景：这块板子 /dev/input 只有按键类设备（pwrkey / adc-keys / hdmi_cec_key），
//   没有任何键盘；板端 Qt 也没编 QtQuick.VirtualKeyboard。
//   所以"改密码、改阈值、输姓名"在真机上原本一个字都打不进去。
//
// 键盘选择跟着输入框的 validator 走，不是写死在页面上：
//   IntValidator / DoubleValidator / 其他正则 → 数字盘
//   /^[0-9A-Fa-f]{1,4}$/（测温地址高低字）   → 字母盘（要 A-F）
//   无 validator（状态标题 / 姓名 / 点改名） → 字母盘
// 两套盘都能用左下角那颗键切过去：密码虽然点表口径是 1~9999 整数，
//   但输入不该被键盘锁死，切过去照样能打字。
// ============================================================
QtObject {
    id: pad

    property Item target: null          // 当前绑定的输入框
    property string mode: "num"         // "num" | "alpha"
    property bool shift: false
    property int maxLen: 0              // 0 = 不限

    readonly property bool active: target !== null
    readonly property string kind: target ? validatorKind(target) : "none"

    // 键盘占屏高（视图和弹窗避让共用这一处，别在两边各算一遍）：
    //   4 行 + 3 个行距 6 + 上下留白 10×2
    readonly property int panelHeight: mode === "num" ? (4 * 70 + 3 * 6 + 20)
                                                     : (4 * 62 + 3 * 6 + 20)

    // ---------- 判断这个框该出哪套盘 ----------
    function validatorKind(tf) {
        if (!tf) return "none"
        var v = tf.validator
        if (!v) return "none"
        // 正则校验器：带 A-F 的（地址高低字）要字母盘，其余（纯数字）数字盘
        if (v.regularExpression !== undefined)
            return /[A-Fa-f]/.test(String(v.regularExpression)) ? "hex" : "re"
        if (v.decimals !== undefined) return "double"
        if (v.top !== undefined || v.bottom !== undefined) return "int"
        return "none"
    }

    // ---------- 长度上限：从 validator 反推，省得每个输入框手写 --------------
    function lenLimit(tf) {
        var v = tf ? tf.validator : null
        if (!v) return 0
        if (v.regularExpression !== undefined) {
            var m = String(v.regularExpression).match(/\{\d+,(\d+)\}/)
            return m ? Number(m[1]) : 0
        }
        if (v.decimals !== undefined && Number(v.decimals) > 0) return 0   // 小数位另算，不限总长
        if (v.top !== undefined) {
            var n = String(Math.floor(Math.abs(Number(v.top)))).length
            if (Number(v.bottom) < 0) n += 1                             // 负号占一位（UHF -70）
            return n
        }
        return 0
    }

    function modeFor(tf) {
        var k = validatorKind(tf)
        if (k === "hex") return "alpha"
        if (k === "int" || k === "double" || k === "re") return "num"
        if (tf && (tf.inputMethodHints & Qt.ImhDigitsOnly)) return "num"
        return "alpha"
    }

    // ---------- 绑定 ----------
    function attach(tf) {
        if (!tf) return
        if (tf === target) { tf.forceActiveFocus(); return }
        target = tf
        mode = modeFor(tf)
        maxLen = lenLimit(tf)
        shift = false
        tf.forceActiveFocus()
    }

    function detach() {
        target = null
        shift = false
    }

    // 绑定目标被销毁（弹窗关闭、页面重建）时必须自动松手：
    //   否则 target 指向一个已经没了的输入框，下一次按键就是野指针。
    property Connections _guard: Connections {
        target: pad.target
        ignoreUnknownSignals: true
        function onDestroyed() { pad.detach() }
    }

    // ---------- 按键 ----------
    function press(ch) {
        if (!target) return
        var k = validatorKind(target)
        if (k === "int" && !/[0-9\-]/.test(ch)) return
        if (k === "double" && !/[0-9.\-]/.test(ch)) return
        if (k === "hex" && !/[0-9A-Fa-f]/.test(ch)) return
        if (maxLen > 0 && target.text.length >= maxLen) return
        var pos = target.cursorPosition < 0 ? target.text.length : target.cursorPosition
        var next = target.text.substring(0, pos) + ch + target.text.substring(pos)
        // ★★ 根因（v12 实测仍输不进）：QML 的 IntValidator / DoubleValidator **不暴露
        //   validate() 方法**，`validator.validate(...)` 在 QML 里是 undefined，调用当场抛
        //   TypeError → 整个 press() 中止，表现就是"按数字键毫无反应"（把 ===2 改 ===0 也没用，
        //   因为异常发生在比较之前）。这里只用可读的 top/bottom 属性做范围预判。
        var v = target.validator
        if (v) {
            var n = Number(next)
            if (!isNaN(n)) {                            // "-" "1." 等中间态放行
                if (v.bottom !== undefined && n < Number(v.bottom)) return
                if (v.top    !== undefined && n > Number(v.top))    return
            }
        }
        // 用 text 赋值而不是 insert()：带 validator / echoMode=Password 的 TextField 上
        // insert() 会被编辑策略拒绝。
        target.text = next
        target.cursorPosition = pos + 1
    }

    function backspace() {
        if (!target) return
        var pos = target.cursorPosition
        if (pos > 0) {
            target.remove(pos - 1, pos)
            target.cursorPosition = pos - 1
        }
    }

    function clearAll() {
        if (!target) return
        target.text = ""
        target.cursorPosition = 0
    }

    function toggleShift() { shift = !shift }
    function switchMode(m) { mode = m; shift = false }

    // 完成：先摘绑定再清焦点 ——
    //   页面全部靠 onEditingFinished 下发（功能设置页 30 多个框都是这一句），
    //   所以这里必须让输入框真的失焦，否则"看着改了、主板没收到"。
    function done() {
        if (!target) return
        var t = target
        target = null
        shift = false
        t.focus = false
    }
}
