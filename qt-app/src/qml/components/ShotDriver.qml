import QtQuick 2.15

// ============================================================
// 截图驱动的 QML 侧辅助（G-125，2026-12-10 自 main.qml 抽出）
// ------------------------------------------------------------
// 只由 main.cpp 的 DDCJ_SHOT_DIR 模式使用：C++ 驱动负责"翻页 → 等标题 settle →
// 截图 → 存盘"，这里提供它需要的三条 QML 侧能力：
//   shotDialog(i)      打开当前页第 i 个登记过的弹窗，返回标题（空串=截完了）
//   shotScroll()       把当前页里所有还能滚的 Flickable 一起往下推一屏
//   shotScrollReset()  回到页顶（弹窗帧要和上一轮归档可比）
//
// 为什么抽出来：main.qml 原文件 718 行里混进了约 70 行截图专用逻辑，与
// 导航/告警/息屏等产品职责无关；而这条通道只在开发模式下跑，现场永远不执行。
//
// 条件工作：active = uiShotMode（main.cpp 按 DDCJ_SHOT_DIR 是否设置传入）。
// 不用 Loader 条件实例化，是因为 C++ 侧调的是 root 上的同名函数 ——
// QtObject 本身零渲染开销，函数在非截图模式下第一行就返回，代价可忽略。
//
// ★ 访问当前页只能走 pageHost.loaderCount()/loaderAt()：Repeater 的 id 不跨文件，
//   pageHost 是普通 Item（页面靠 visible 切换，不是 StackView），它没有 .item。
// ============================================================
QtObject {
    id: drv

    property bool active: false
    property Item pageHost: null
    // FaceAuthDialog 是 Popup（不是 Item），声明成 Item 会在赋值时报
    // "Unable to assign ... to QQuickItem"；这里只用它的 visible / title。
    property var  faceAuth: null
    // 当前展示中的那个弹窗（关掉后再开下一个，避免叠两层）
    property var shotDlg: null

    // 把当前页里所有能滚的 Flickable 交给 fn。flickableDirection 只有 Flickable
    // （含 ListView/GridView）有；在别的类型上取不存在的属性只会得 undefined，
    // 正好拿来当类型判别。
    function eachFlickable(fn) {
        if (!active || !pageHost) return

        function collect(n) {
            for (var i = 0; i < n.children.length; ++i) {
                var c = n.children[i]
                if (c.flickableDirection !== undefined) fn(c)
                collect(c)
            }
        }
        for (var k = 0; k < pageHost.loaderCount(); ++k) {
            var ld = pageHost.loaderAt(k)
            if (!ld || ld.pageUrl !== pageHost.currentUrl || !ld.item) continue
            collect(ld.item)
        }
    }

    // 页面向下滚不进去的那一段，以前没有任何一张图证明过它长什么样
    // （功能设置「加热温控」整块就在折线以下）。返回 true = 真的动了。
    function shotScroll() {
        if (!active) return false
        var moved = false
        eachFlickable(function (f) {
            if (!f.visible || f.height <= 0) return
            var max = f.contentHeight - f.height
            if (max <= 1 || max - f.contentY < 1) return
            f.contentY = Math.min(max, f.contentY + f.height * 0.9)
            moved = true
        })
        return moved
    }

    // 弹窗要在页面顶部截：滚动帧已经单独成组，弹窗背景若停在页底，
    // 就和上一轮归档对不上（一次对比只该有一个变量）。
    function shotScrollReset() {
        eachFlickable(function (f) { f.contentY = 0 })
    }

    function shotDialog(idx) {
        if (!active) return ""
        if (shotDlg) shotDlg.visible = false     // 上一页的弹窗不能跟到这一页
        shotDlg = null
        if (idx === 0) shotScrollReset()
        for (var i = 0; i < pageHost.loaderCount(); ++i) {
            var ld = pageHost.loaderAt(i)
            if (!ld || ld.pageUrl !== pageHost.currentUrl || !ld.item) continue
            var list = ld.item.shotDialogList
            var n = list ? list.length : 0
            var d = (list && idx < n) ? list[idx] : null
            // 窗口级弹层（挂在 root 上、不属于任何一页）也要能截到：人脸认证弹层
            // 由一次图的禁止合闸/挂牌触发，所以挂在一次图下截一次，每页都截没意义。
            if (!d && idx === n && ld.pageUrl.indexOf("PrimaryDiagram") >= 0) d = faceAuth
            if (!d) break
            shotDlg = d
            // ★ 开合用 visible，不要用 open()/close()：TempMonitor 的 rename 自己
            //   定义了 open(id, name) 把 Popup.open() 顶掉了，无参调用会在
            //   `pid = undefined` 上抛 "Cannot assign [undefined] to int"，
            //   连带整页弹窗一张都截不到（实测踩过）。visible 是 Popup 的别名属性，
            //   不经过那个同名函数。
            d.visible = true
            return d.title || d.shotName || "(无标题弹窗)"
        }
        return ""
    }
}