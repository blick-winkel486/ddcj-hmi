import QtQuick 2.15
import QtQuick.Controls 2.15
import DDCJ.Keypad 1.0

// ============================================================
// 统一输入框（2026-11-20 高级感改版）
// ------------------------------------------------------------
// 系统默认 TextField 在 Fusion 下是"灰底 + 内凹边"的经典控件外观，
//   一页 20 个并排时整页像 90 年代的设置面板。这里统一成：
//   卡片底 + 1px 描边 + 与下拉框同一档圆角；聚焦时描边转主色。
// ★ 圆角以前写死 8，而同排的 Select 用 Theme.rBtn=4 —— 功能设置页里
//   输入框和下拉框挨着放，两个弧度并排一眼就能看出不是一套东西。
// ★ 保留 TextField 全部接口（text / validator / echoMode /
//   placeholderText / onEditingFinished …），页面里换类型名即可。
// ============================================================
TextField {
    id: inp
    // ★ 参数页草稿回填用：需要"程序改写 text"的输入框给一个稳定键名。
    //   text 绑 page.st[...] 会被用户编辑撕断，回滚时只能按 key 命令式回填。
    property string fieldKey: ""
    // ★ 第二轮审计 K11（2026-12-12）：显示口径与存储口径可能不同。
    //   弧光告警值 0x0017 在点表里是 **raw 0~1024**（默认 500），但现场与需求
    //   都按 mW/cm² 读数（500 raw = 5.00 mW/cm²）。若输入框直接显示 raw，
    //   就会和弧光页的物理量差 100 倍 —— 这正是 K11 描述的"参数页把 500
    //   标成 500 mW/cm²"。
    //   这里给输入框两级换算，默认 1.0/-1 表示"原样显示"，不影响其它字段：
    //     srcScale   存储值 × srcScale = 显示值
    //     srcDecimals 显示保留几位小数（-1 = 原样不格式化）
    //   refillInputs() 统一走 setFromSource()，因此回填也会自动换算。
    property real srcScale: 1.0
    property int  srcDecimals: -1

    // 从"存储口径"回填显示值。refillInputs 对所有带 fieldKey 的输入框调用它。
    function setFromSource(v) {
        if (srcScale === 1.0 && srcDecimals < 0) { text = (v === undefined ? "" : v); return }
        var n = Number(v)
        if (isNaN(n)) { text = ""; return }
        var d = n * srcScale
        text = (srcDecimals >= 0) ? d.toFixed(srcDecimals) : String(d)
    }
    // 当前显示值 → "存储口径"（提交给 page.commit 用）。
    function valueForSource() {
        var n = Number(text)
        if (isNaN(n)) return NaN
        return (srcScale === 1.0) ? n : n / srcScale
    }
    implicitHeight: 44
    leftPadding: 12
    rightPadding: 12
    font.pixelSize: 14
    // ★ 禁用态不再把字压浅（原来 `enabled ? ink : ink3`）。
    //   板端实测：14px 数字的笔画最暗只到 74% 覆盖率，ink3 落在禁用底上
    //   只剩 3.88:1（标称 7.2:1 是拿"整笔画"算的，小字号达不到）。
    //   而功能设置页默认就是未解锁，满屏阈值数字恰恰是要看的那几个字。
    //   锁定已经由"沉一档的底 + 顶部提示条"承担，两态同色 ——
    //   口径：禁用态不靠字更浅表达。
    color: Theme.ink
    selectionColor: Theme.primary
    selectedTextColor: Theme.onSolid
    placeholderTextColor: Theme.muted

    background: Rectangle {
        radius: Theme.rBtn
        color: inp.enabled ? Theme.surface : Theme.surface2
        border.width: 1
        // 禁用态靠"沉一档的底"表达，边框两态同色 —— 原来这里写的是
        //   `inp.enabled ? Theme.line : Theme.line`，两个分支一模一样，
        //   是深色版"禁用边框更浅"被浅色收口后留下的空判断。
        border.color: inp.activeFocus ? Theme.primary : Theme.line
    }

    // ---- 软键盘挂接（2026-11-24）----
    // 板子没有物理键盘、也没有 QtVirtualKeyboard 模块，所以点哪个框就把它交给键盘。
    // 键盘出哪套盘（数字/字母）由 validator 决定，页面一个字都不用标。
    onActiveFocusChanged: if (activeFocus && KeyPad.target !== inp) KeyPad.attach(inp)
}
