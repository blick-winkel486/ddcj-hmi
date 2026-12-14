import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import DDCJ.Keypad 1.0
import "qrc:/src/qml/components"

// ============================================================
// 根窗口: 设计稿竖屏 600x1024 (需求确认文档 §四: 逻辑分辨率 600x1024)
//   顶部蓝条(动态标题 + 通信 + 时钟 + 右侧☰) / 底部5主Tab / 右侧滑出功能菜单 / 人脸认证弹层
//   统一导航: root.goTo(section) —— 底部Tab 与 菜单 均汇聚于此
//   页面(独立组件)如需跳转, 调 AppCore.requestOpenSection(section)
//
// ★ 2026-10-24 按《触摸界面与主板点表一致性分析》收敛:
//   - 功能菜单按主板 0x0019 传感器接口2类型动态显隐:
//       弧光保护页   仅当接口2 = 弧光(1) 时出现(点表 P5, 无该外设时页内无数据可显)
//       机械特性页   仅当接口2 = 机械特性(3) 时出现(点表 P11 仅预留地址)
//       红外测温页   点表无任何红外寄存器 → 已从菜单移除
//   - 高风险操作统一走 AppCore.requestFaceAuth(操作名, 动作码):
//       禁止合闸投入/解除(线圈13) / 挂牌·摘牌(线圈14) / 带电检测自检(线圈11) / 遥控分闸(待确认)
//       认证通过或操作密码(0x0039 adminCode)兜底后 → AppCore.executeAuth(动作码)
//   - 熄屏: 按 0x0038 背光延时(0=常亮)本地计时; 人体感应(0x0106 .15)检出即唤醒
//
// ★ 窗口适配策略: 启动时算一次尺寸后锁死(避免拖动时 resize 请求风暴), canvas scale 兜底圆整误差
// ★ 标题用 ASCII: WSLg 窗口标题栏由 Windows 侧合成器渲染, 无中文字体会变豆腐块。
// ============================================================
ApplicationWindow {
    id: root
    visible: true
    readonly property real designW: 600
    readonly property real designH: 1024

    // ---------- 屏幕方向 ----------
    // 设计稿是 600x1024 竖向，真屏 MX070WS115-A0 原生是 1024x600 横向。QScreen 报横向时
    // 由 canvas 整体转 90°，不去"等比缩一个竖版"——那样只能得到 334x570，缩在左上角（实测）。
    // rotateDeg 的来源见 main.cpp：DDCJ_UI_ROTATE=90(顺时针，缺省) / 270(逆时针)。
    readonly property bool landscape: screenAvailW > screenAvailH
    readonly property int rotateDeg: landscape ? uiRotateDeg : 0

    // ★ 可用区够高（≥ 设计高）时按设计尺寸满铺。0.95 那条余量只对"桌面预览"有意义
    //   （WSLg 窗口要给任务栏留位置）；设备端 vnc / eglfs 没有桌面可让，留 5% 的结果
    //   就是右、下各留一圈黑边 —— 板上实测 570×973，右 30 px / 下 51 px 纯黑。
    readonly property real initH: screenAvailH >= designH ? designH
                                                         : Math.min(designH, screenAvailH * 0.95)
    // 横屏时窗口就是整块屏幕，尺寸交给 canvas 的旋转+缩放去铺满
    readonly property int winW: landscape ? Math.round(screenAvailW)
                                          : Math.round(initH * designW / designH)
    readonly property int winH: landscape ? Math.round(screenAvailH)
                                          : Math.round(initH)

    width:  winW
    height: winH
    // ★ G-203（2026-12-10）：默认仍锁死（见上：防 resize 请求风暴）。调试场景
    //   （VNC 换分辨率 / WSLg 拖屏）用 DDCJ_UI_RESIZE=1 放开上下限，canvas 的
    //   scale 绑定会自己跟随，不用重启。只放开 min/max，不改 width/height 初值 ——
    //   启动尺寸仍按设计稿算一次。
    readonly property bool resizeFree: uiResizeFree === true
    minimumWidth:  resizeFree ? 0 : winW
    maximumWidth:  resizeFree ? 16777215 : winW
    minimumHeight: resizeFree ? 0 : winH
    maximumHeight: resizeFree ? 16777215 : winH
    title: "DDCJ Terminal (600x1024)"
    color: Theme.windowBg

    // ★ G-194（2026-12-10）：section 名的权威清单（全部合法名字只在这里列一次）。
    //   原来同一个中文名在 tabs / sectionUrl / dataSections / systemSections 里各写
    //   一遍，另有约 30 处页面内 requestOpenSection("…") 字面量；拼错不报错，结果
    //   是静默跳回一次图 —— 无告警无日志，现场只会说"点了没反应"。
    //   本轮做三件事：① 清单落在一处；② 启动时校验四张表与清单一致，不一致即
    //   console.warn 列出差异；③ goTo 收到清单外的名字也告警，不再静默兜底。
    //   页面内调用点暂保留字符串（改常量引用牵动全部页面，回归面大于收益），
    //   随 G-093 组件化一并收敛。
    readonly property var sectionNames: [
        "总览", "数据", "温湿度", "无线测温", "局放监测", "弧光保护", "烟感监测",
        "机械特性", "趋势曲线", "视频", "记录", "事件记录", "操作记录", "文件管理",
        "录像回放", "系统", "参数设置", "系统信息", "安全操作", "人脸库", "运行自检"
    ]
    function sectionKnown(section) { return sectionNames.indexOf(section) >= 0 }

    // ★ G-194：启动自检 —— 四张表必须与清单同名同集合（只告警，不改运行行为）
    function validateSections() {
        var bad = []
        for (var i = 0; i < tabs.length; ++i)
            if (!sectionKnown(tabs[i]) || !sectionUrl[tabs[i]]) bad.push("tabs:" + tabs[i])
        var groups = [dataSections, systemSections]
        for (var g = 0; g < groups.length; ++g)
            for (var k = 0; k < groups[g].length; ++k)
                if (!sectionKnown(groups[g][k]) || !sectionUrl[groups[g][k]])
                    bad.push((g === 0 ? "data:" : "system:") + groups[g][k])
        for (var key in sectionUrl)
            if (sectionNames.indexOf(key) < 0) bad.push("url:" + key)
        if (bad.length > 0)
            console.warn("[导航] section 表与清单不一致：" + bad.join(" / "))
    }

    readonly property var tabs: ["总览", "数据", "视频", "记录", "系统"]
    property string pageTitle: "总览"

    // ★ G-125（2026-12-10）：截图模式标记。main.cpp 按 DDCJ_SHOT_DIR 是否设置传入；
    //   截图驱动（components/ShotDriver.qml）据此决定是否做遍历 —— 现场运行恒为 false。
    readonly property bool shotMode: uiShotMode === true

    // ★ G-171（2026-12-10）：弹层/条带层级集中成命名档位，替换原先散落的
    //   2/3/100/200/999/1999999/2000000 五个量级跳跃的魔法数字。顺序（低→高）：
    //   条带 banner < 顶栏 topBar < 弹窗 dialog < 提示条 toast < 熄屏 blank
    //   < 键盘吸收层 absorb < 软键盘 keyboard。
    //   注意：absorb/keyboard 的 1999999/2000000 是"必须高于任何 popup"的历史口径，
    //   两者只差 1（键盘压在吸收层之上），要调必须一起调，别只动一个。
    readonly property var zLayer: ({
        banner: 2,
        topBar: 3,
        dialog: 100,
        toast: 200,
        // ★ 2026-12-11：原来是 999 —— 盖不住弹层。
        //   人脸认证 / 密码框是 Popup，活在 Overlay 里；Overlay 在窗口完成时被重挂到
        //   canvas（见文件末尾 Component.onCompleted），于是它成了 canvas 的直接子项，
        //   与熄屏遮罩所在容器是**兄弟**。QML 的 z 只在同一父项的兄弟之间比较，
        //   所以 999 只能压住页面/顶栏/横幅，压不住 Overlay 里的 Popup
        //   → 熄屏时其他区域都黑了，人脸录入面板仍然亮着（2026-12-11 现场报的问题）。
        //   取值必须高于 Overlay；absorb/keyboard(1999999/2000000) 之下留一档，
        //   以免熄屏时把"吸收层"顶掉（那两层的 z 语义见下方注释）。
        blank: 1999998,
        absorb: 1999999,
        keyboard: 2000000
    })

    // ---------- 导航映射（2026-11-27 按参考稿重排） ----------
    // 一级：总览 / 数据 / 视频 / 记录 / 系统；
    // 数据与系统下的专题页仍按 section 名寻址，底部 Tab 归到父级高亮。
    readonly property var sectionUrl: ({
        "总览":   "pages/PrimaryDiagram.qml",
        "数据":   "pages/DataHome.qml",
        "温湿度": "pages/EnvMonitor.qml",
        "无线测温": "pages/TempMonitor.qml",
        "局放监测": "pages/PartialDischarge.qml",
        "弧光保护": "pages/ArcProtect.qml",
        "烟感监测": "pages/SmokeMonitor.qml",
        "机械特性": "pages/MechChar.qml",
        "趋势曲线": "pages/TrendPage.qml",
        "视频":   "pages/VideoPage.qml",
        "记录":   "pages/EventLog.qml",
        "事件记录": "pages/EventLog.qml",
        "操作记录": "pages/EventLog.qml",
        "文件管理": "pages/FileManager.qml",
        "录像回放": "pages/RecordPlayback.qml",
        "系统":   "pages/SystemHome.qml",
        "参数设置": "pages/ParamSettings.qml",
        "系统信息": "pages/DeviceStatus.qml",
        "安全操作": "pages/SecurityOps.qml",
        "人脸库": "pages/FaceLibrary.qml",
        "运行自检": "pages/SystemCheck.qml"
    })
    readonly property var dataSections: ["数据", "温湿度", "无线测温", "局放监测",
                                         "弧光保护", "烟感监测", "机械特性", "趋势曲线"]
    readonly property var systemSections: ["系统", "参数设置", "系统信息", "安全操作",
                                           "人脸库", "运行自检"]

    function tabIndexFor(section) {
        if (section === "总览") return 0;
        if (dataSections.indexOf(section) >= 0) return 1;
        if (section === "视频") return 2;
        if (section === "事件记录" || section === "操作记录"
                || section === "记录" || section === "文件管理"
                || section === "录像回放") return 3;
        if (systemSections.indexOf(section) >= 0) return 4;
        return -1;
    }

    // ---------- 常驻告警聚合（顶栏下窄带，有告警才出现）----------
    // R2-U-24：severity 0=最高（安全帽/控制异常/自检故障），1=审计故障，
    // 2=安全相关过程告警（测温/弧光/局放），3=普通环境。窄带只显示最高项 +
    // 其余 N 项；点击进入对应页面，不再一律去事件记录。
    // controlReady=false 含“控制被禁止/条件未知/无新鲜数据”，断链时由 commBanner
    // 单独解释；这里仅增加一条可行动的汇总，不把未知写成具体寄存器故障。
    readonly property var alarmList: {
        var out = [];
        function add(text, severity, section) {
            out.push({ text: text, severity: severity, section: section });
        }
        var env = AppCore.subsys.envSensors;
        for (var i = 0; i < env.length; ++i)
            if (env[i].alarm === true) add(env[i].name, 3, "温湿度");
        var pd = AppCore.subsys.pdChannels;
        // 没装局放传感器（页面本身都不出现）时它的读数不该冒到顶栏；
        // sim=true 的是出厂示例数据，也不能当活告警。
        if (AppCore.subsys.pdPresent)
            for (var j = 0; j < pd.length; ++j)
                if (pd[j].alarm === true && pd[j].sim !== true) add(pd[j].name, 2, "局放监测");
        var tp = AppCore.model.tempPoints;
        for (var k = 0; k < tp.length; ++k) if (tp[k].level >= 2) add(tp[k].name, 2, "无线测温");
        var arc = AppCore.subsys.arcData;
        for (var m = 0; m < arc.length; ++m)
            if (arc[m].alarm === true) add(arc[m].label, 2, "弧光保护");
        // ★ G-012（2026-12-09）：审计库降级/不可用与"通信中断"同级，持久进顶栏告警。
        //   这里只做汇总，不重复自检页的明细；审计恢复后 auditOk 回 true，自动消失。
        var ds = AppCore.model.deviceStatus;
        if (ds.auditOk === false)
            add("审计记录不可用" + (ds.auditNote ? "：" + ds.auditNote : ""), 1, "运行自检");
        // ★ 2026-12-10：未戴安全帽。读防抖后的告警态（InferenceManager::helmetViolation），
        //   不读原始 helmetNo —— 那个每 5 秒刷新，直接用会每 5 秒闪一次。
        if (AppCore.inference.helmetViolation)
            add("未戴安全帽 " + AppCore.inference.helmetNo + " 人", 0, "视频");
        // ★ 2026-12-14：柜内异常（规则版粗筛）。2=异常才进顶栏；
        //   1=正常、0=未知（未标定/光照变化/取帧失败）不刷顶栏，避免"未知"被当成告警。
        if (AppCore.inference.cabinetState === 2)
            add("柜内异常：" + AppCore.inference.cabinetInfo, 0, "视频");
        if (AppCore.model.stateKnown && ds.almFault === true) add("自检故障", 0, "运行自检");
        if (AppCore.model.controlReady === false && AppCore.model.stateKnown)
            add("控制异常：当前禁止、条件未知或数据不新鲜", 0, "总览");
        // 同等级保持来源的稳定顺序，不因轮询刷新而跳动。
        out.sort(function(a, b) { return a.severity - b.severity; });
        // K13：断链/超龄时设备事实全部未知，不能把旧环境告警继续顶上顶栏；
        // 审计/安全帽等非寄存器事实仍保留。
        if (!AppCore.model.stateKnown)
            return out.filter(function(a) { return a.severity < 2; });
        return out;
    }
    readonly property string alarmSummary: {
        var a = root.alarmList;
        if (a.length === 0) return "";
        return a[0].text + (a.length > 1 ? "；其余 " + (a.length - 1) + " 项" : "");
    }
    function openTopAlarm() {
        if (root.alarmList.length > 0)
            root.goTo(root.alarmList[0].section);
    }

    // 专题页是否安装由数据页自己按外设判断（局放未接不显示入口、
    // 弧光/机械特性按 0x0019 三选一），壳层不再维护二级菜单。

    // ---------- 熄屏计时(0x0038 背光延时; 人体感应/翻页/认证即复位) ----------
    property int idleSec: 0
    // 持续有人时即使其它字段完全不变也不得熄屏；未知不能当作"无人"。
    readonly property bool blanked: AppCore.model.stateKnown && !AppCore.model.humanPresent &&
                                    AppCore.model.backlightMin > 0 &&
                                    idleSec >= AppCore.model.backlightMin * 60
    // ★ G-201（2026-12-10）：熄屏后这个 Timer 原来照样每秒 +1 —— 而 blanked 一旦为真
    //   就恒为真（只增不减），计数值已无意义，纯属每秒把 CPU 唤醒一次。熄屏期间停掉它；
    //   任何唤醒（触摸/人体感应/翻页把 idleSec 归零）都会让 blanked 变假，running
    //   绑定自动恢复计时，不需要额外 restart。
    Timer {
        interval: 1000; repeat: true
        running: !root.blanked
        onTriggered: {
            // R2-F-30：每拍直接看人体状态，不依赖 deviceStatusChanged 是否发出。
            if (AppCore.model.stateKnown && AppCore.model.humanPresent) root.idleSec = 0
            else root.idleSec += 1
        }
    }
    // ★ 2026-12-09 / 审计 G-089：熄屏时把软键盘与吸收层一起收掉。
    //   原来只盖黑遮罩（z:999），而键盘(z:2000000)/吸收层(z:1999999) 永远在遮罩之上：
    //   停在参数页/密码框时 idle 熄屏，黑屏上仍挂着键盘且键位可点 —— "幽灵键盘"。
    //   收起后唤醒需重新点输入框唤起键盘，属可接受代价。
    onBlankedChanged: {
        // K04：唤醒先恢复真实背光，再隐藏视觉遮罩；熄屏先收会话/焦点，再关背光。
        if (!blanked) {
            AppCore.backlight.setScreenOn(true)
            return
        }
        KeyPad.detach()
        // 焦点留在输入框时键盘会在下一拍又弹出来，这里把活动焦点清掉
        if (root.activeFocusItem)
            root.activeFocusItem.focus = false
        // ★ 第二轮审计 K14（2026-12-12）：熄屏必须作废参数页的"已解锁"。
        //   够不着参数页的 property（它在常驻 Loader 里），所以走 AppCore 统一通知；
        //   否则熄屏前解锁、唤醒后另一个人可以直接改参数。
        AppCore.invalidateParamUnlock("熄屏")
        // K08：熄屏作废当前识别代次与未消费句柄，唤醒后不能沿用熄屏前的授权。
        AppCore.invalidateAuth("熄屏")
        if (faceAuth.opened) faceAuth.close()
        AppCore.backlight.setScreenOn(false)
    }

    // ---------- 统一导航 ----------
    // ★ 2026-11-02：从 StackView + replace 改成"按需创建 + 常驻复用"的页面宿主。
    //   原因：StackView.replace 是**销毁重建**整页，板上实测同步阻塞
    //     环境监控 51 ms / 装置状态 171 ms / 视频 237 ms / 无线测温 328 ms，
    //   表现就是"点一下先卡住、再硬切过去"；重复点同一页还会把滚动位置弹回顶部。
    //   现在每个页面一个常驻 Loader：第一次进入时构建（启动后已在后台预建），
    //   之后切换只改 visible，开销接近 0。
    property string currentPageUrl: "pages/PrimaryDiagram.qml"

    function navGo(url) {
        if (url === currentPageUrl) return;   // 已在目标页：不动（不重建、不重置滚动位置）
        pageHost.show(url);
        currentPageUrl = url;
    }
    // ---------- 弹窗 / 滚动截图通道（G-125：实现已抽到 components/ShotDriver.qml） ----------
    // C++ 驱动（main.cpp 的 DDCJ_SHOT_DIR 模式）调的就是这三个名字 —— 契约不变，
    // 这里只做转发；非截图模式（uiShotMode=false）下 driver 内部第一行即返回。
    function shotDialog(idx) { return shot.shotDialog(idx) }
    function shotScroll() { return shot.shotScroll() }
    function shotScrollReset() { shot.shotScrollReset() }

    function goTo(section) {
        root.pageTitle = section;
        root.idleSec = 0;
        var idx = root.tabIndexFor(section);
        bottomNav.activeIndex = idx;
        var url = root.sectionUrl[section];
        if (!url) {
            // ★ G-194：清单外的名字不静默兜底 —— 原来拼错的 section 表现成
            //   "点一下回到总览"，没有任何线索指向拼写/映射表。
            console.warn("[导航] 未知 section:" + section + "，已退回一次图（查拼写或清单）")
            url = "pages/PrimaryDiagram.qml";
        }
        navGo(url);
        // 事件 / 操作记录共用一个页面：按 section 切内部页签
        if (section === "事件记录" || section === "记录" || section === "操作记录") {
            var want = (section === "操作记录") ? 1 : 0
            Qt.callLater(function() {
                for (var i = 0; i < pageRep.count; ++i) {
                    var ld = pageRep.itemAt(i)
                    if (ld && ld.pageUrl.indexOf("EventLog") >= 0 && ld.item)
                        ld.item.recordTab = want
                }
            })
        }
    }

    Item {
        id: canvas
        width: designW
        height: designH
        anchors.centerIn: parent
        // 竖屏：按窗口等比缩放。横屏：按"转完之后的占位"算（1024x600 恰好 1.0），
        // 再整体围绕中心转 90°，视觉边界正好等于整块屏幕。
        scale: root.landscape ? Math.min(root.width / designH, root.height / designW)
                              : Math.min(root.width / designW, root.height / designH)
        rotation: root.rotateDeg
        transformOrigin: Item.Center
        // 通信中断降级(需求 §5): 页面栈置灰 + 操作禁用（见下方 StackView）；
        // ★ 顶栏不跟着变淡，否则"通信:中断"这个故障提示自己也看不清了
        opacity: 1.0

        // ---------- 顶部栏：深藏青条带（方向 A） ----------
        // 材质全部收在 components/MetalBand.qml（渐变/拉丝/两条棱），
        // 这里只给尺寸；dark: true 取深青蓝渐变 + 白字。
        // ★ 信息分工不变：顶栏只回答"这台装置是谁"（状态标题 + 地址 + 版本）；
        //   页面名由页面自己的标题承担。通信中断红的仍是胶囊，不是整条顶栏。
        MetalBand {
            id: topBar
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 72
            seam: "below"
            dark: true
            z: root.zLayer.topBar

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 18
                anchors.rightMargin: 12
                spacing: 0

                Text {
                    id: clockLabel
                    Layout.alignment: Qt.AlignVCenter
                    text: "00:00"
                    color: topBar.inkColor
                    font.pixelSize: 17
                    font.bold: true
                    font.letterSpacing: 0.6
                }

                Text {
                    id: dayLabel
                    Layout.leftMargin: 8
                    Layout.alignment: Qt.AlignVCenter
                    text: "周一"
                    color: topBar.ink2Color
                    font.pixelSize: 13
                }

                Text {
                    Layout.alignment: Qt.AlignVCenter
                    Layout.maximumWidth: 190
                    visible: text.length > 0
                    text: String(AppCore.subsys.settings.title || "")
                    color: topBar.inkColor
                    font.pixelSize: 14
                    font.bold: true
                    elide: Text.ElideRight
                }

                Item { Layout.fillWidth: true }

                Text {
                    Layout.alignment: Qt.AlignVCenter
                    text: AppCore.model.deviceStatus.comm === false ? "通信中断"
                          : (!AppCore.model.stateKnown ? "状态未知" : "通信正常")
                    color: AppCore.model.deviceStatus.comm === false ? Theme.danger
                          : (!AppCore.model.stateKnown ? Theme.warn : topBar.ink2Color)
                    font.pixelSize: 14
                }

                Item { Layout.fillWidth: true }

                Row {
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 7
                    Rectangle {
                        width: 8; height: 8; radius: 4
                        anchors.verticalCenter: parent.verticalCenter
                        color: !AppCore.model.stateKnown ? Theme.warn : (root.alarmList.length > 0 ? Theme.danger : Theme.ok)
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: !AppCore.model.stateKnown ? "状态未知"
                              : (root.alarmList.length > 0 ? root.alarmList.length + " 项告警" : "无告警")
                        color: !AppCore.model.stateKnown ? Theme.warn : (root.alarmList.length > 0 ? Theme.danger : Theme.ok)
                        font.pixelSize: 14
                        font.bold: true
                    }
                    Icon {
                        name: "check"
                        width: 16; height: 16
                        anchors.verticalCenter: parent.verticalCenter
                        visible: AppCore.model.stateKnown && root.alarmList.length === 0
                        color: Theme.ok
                    }
                }
            }

            Timer { interval: 1000; running: true; repeat: true
                onTriggered: {
                    var d = new Date()
                    clockLabel.text = Qt.formatTime(d, "hh:mm")
                    dayLabel.text = "周" + "日一二三四五六".charAt(d.getDay())
                }
            }
        }

        // 银/深交界金缝由 MetalBand 自带（顶栏 seam:"below"、底栏 seam:"above"）

        // ---------- 通信中断横幅：说明"为什么整页都是未知" ----------
        // 只挂在顶栏下面一条，不压内容。断链时各页会显示"未知/未接/--"，
        // 但没人解释原因的话，那一片灰就会被读成"屏坏了"。
        Rectangle {
            id: commBanner
            anchors.top: topBar.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: commBanner.visible ? 40 : 0
            visible: !AppCore.model.stateKnown
            color: Theme.warnSoft
            z: root.zLayer.banner

            Rectangle {
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 3
                color: Theme.warn
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 12
                spacing: 8
                Rectangle {
                    width: 9; height: 9; radius: 4.5
                    color: Theme.warn
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    Layout.alignment: Qt.AlignVCenter
                    Layout.fillWidth: true
                    // "通信中断"这四个字只留在顶栏胶囊 —— 同一状态不在屏上写两遍
                    text: "实时数据不可用 · 控制指令无法下发"
                    color: Theme.warn
                    font.pixelSize: 13
                    font.bold: true
                    elide: Text.ElideRight
                }
                Text {
                    text: "去检查"
                    color: Theme.ink3
                    font.pixelSize: 12
                    Layout.alignment: Qt.AlignVCenter
                }
                // ★ G-168（2026-12-10）：整条可点，但原来只有一个灰字"去检查"，
                //   没有任何"这是可以按的"符号，也没有按压反馈 —— 现场点一下，
                //   只能靠"页面跳了没跳"倒推有没有点到。尾部补 chevron。
                Icon {
                    name: "chevron"; width: 14; height: 14
                    color: Theme.warn
                    Layout.alignment: Qt.AlignVCenter
                }
            }
            // ★ G-168：按压叠色（10% 白），按下即变亮，抬起还原
            Rectangle {
                anchors.fill: parent
                color: Theme.onSolid
                opacity: commHit.pressed ? 0.10 : 0
                visible: opacity > 0
            }
            MouseArea {
                id: commHit
                anchors.fill: parent
                onClicked: root.goTo("运行自检")
            }
        }

        // ---------- 常驻告警窄带：仅当存在活告警时出现，每页可见 ----------
        Rectangle {
            id: alarmBanner
            anchors.top: commBanner.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: alarmBanner.visible ? 40 : 0
            visible: root.alarmList.length > 0
            color: Theme.dangerSoft
            z: root.zLayer.banner

            Rectangle {
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 3
                color: Theme.danger
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 12
                spacing: 8
                Rectangle {
                    width: 9; height: 9; radius: 4.5
                    color: Theme.danger
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    Layout.alignment: Qt.AlignVCenter
                    Layout.fillWidth: true
                    text: root.alarmSummary
                    color: Theme.danger
                    font.pixelSize: 13
                    font.bold: true
                    elide: Text.ElideRight
                }
                Text {
                    text: "查看"
                    color: Theme.ink3
                    font.pixelSize: 12
                    Layout.alignment: Qt.AlignVCenter
                }
                // ★ G-168（2026-12-10）：同通信横幅 —— 补 chevron 与按压反馈
                Icon {
                    name: "chevron"; width: 14; height: 14
                    color: Theme.danger
                    Layout.alignment: Qt.AlignVCenter
                }
            }
            Rectangle {
                anchors.fill: parent
                color: Theme.onSolid
                opacity: alarmHit.pressed ? 0.10 : 0
                visible: opacity > 0
            }
            MouseArea {
                id: alarmHit
                anchors.fill: parent
                onClicked: root.openTopAlarm()
            }
        }

        // ---------- 页面宿主（按需创建 + 常驻复用）----------
        // 每个页面一个 Loader：第一次访问才设 source（这时构建），之后一直留着，
        // 切换只改 visible。相比 StackView.replace 的"销毁重建"，切换开销从
        // 51~328 ms 降到接近 0，滚动位置也不会被重置。
        // 启动后由一个 400 ms 的定时器把其余页面依次预建（asynchronous: true，
        // 在后台线程建，不占 UI 线程），所以"第一次"进去也不卡。
        Item {
            id: pageHost
            anchors.top: alarmBanner.bottom
            // 软键盘弹出时内容区上收到键盘顶边：600 宽的竖屏，键盘占 318，
            //   不收缩的话点下半屏的输入框会被键盘直接盖住。
            anchors.bottom: KeyPad.active ? softKb.top : bottomNav.top
            anchors.left: parent.left
            anchors.right: parent.right
            // ★ 2026-11-24：断链不再把整块内容压到 45% 透明度。
            //   原来 `opacity: comm===false ? 0.45 : 1.0` 的意图是"置灰=数据不可用"，
            //   但 0.45 在 600 宽的浅底屏上读起来就是"屏幕坏了/被断电"，
            //   而且没有任何一个字解释为什么灰 —— 用户的第一反应只能是"屏幕变暗了"。
            //   现在：内容照常显示（各页自己对"未知/未接"负责，比如一次图的未知态、
            //   环境卡的 --、弧光页的未接），只在顶栏下面挂一条明确的"通信中断"横幅。
            //   禁用操作保留（断链时点按钮只会白跑一趟认证 + 回一条超时）。
            // ★★ 2026-11-24 第二修：原来这里还挂着 `enabled: comm !== false`，结果
            //   **所有页**都被禁 —— 连「运行自检」的"重新检测"和页面滚动都点不动。
            //   自检页检查的恰恰就是"链路断没断"，它必须永远可用；浏览也必须可用
            //   （断链时更要能翻页看最后值、看自检结论）。所以整页不再禁用：
            //   会下发的地方自己判 —— 一次图的五个按钮走 ctlReady（已门控），
            //   其余控制点在断链时会拿到"无响应"的红条反馈，不会静默。
            opacity: 1.0

            readonly property var pageUrls: [
                "pages/PrimaryDiagram.qml", "pages/DataHome.qml",
                "pages/EnvMonitor.qml",     "pages/TempMonitor.qml",
                "pages/PartialDischarge.qml","pages/ArcProtect.qml",
                "pages/SmokeMonitor.qml",   "pages/MechChar.qml",
                "pages/TrendPage.qml",      "pages/VideoPage.qml",
                "pages/EventLog.qml",       "pages/FileManager.qml",
                "pages/RecordPlayback.qml",
                "pages/SystemHome.qml",     "pages/ParamSettings.qml",
                "pages/DeviceStatus.qml",   "pages/SecurityOps.qml",
                "pages/FaceLibrary.qml",    "pages/SystemCheck.qml"
            ]
            property string currentUrl: ""
            // 2026-12-10 / G-087：不可见页门控示范的索引口径。
            //   页面自己拿不到 pageHost，改用各自 item 的 visible（Loader 置 false 时
            //   子项 visible 同步为 false，等价于 currentIndex === idx）；这里留一份
            //   索引供对照/排查。分级处理，仅示范 TempMonitor / EnvMonitor 两个最重页，
            //   其余 16 页本轮保持现状。
            readonly property int currentIndex: pageUrls.indexOf(currentUrl)
            property int preloadIdx: 1        // 0 号由 Component.onCompleted 直接建

            // ★ G-125（2026-12-10）：截图驱动（components/ShotDriver.qml）靠这两个
            //   访问器遍历 Loader —— Repeater 的 id 不跨文件，而 pageHost 是普通 Item
            //   （页面靠 visible 切换，不是 StackView），没有 .item 可取。
            function loaderCount() { return pageRep.count }
            function loaderAt(i) { return pageRep.itemAt(i) }

            Repeater {
                id: pageRep
                model: pageHost.pageUrls
                delegate: Loader {
                    property string pageUrl: modelData
                    // ★ 懒加载用 active，不要用"运行时给 source 赋值"：
                    //   实测在 Repeater 委托里 `ld.source = ld.pageUrl` 不生效
                    //   （Loader.status 一直是 Null、item 为 null，页面全空白）。
                    //   active:false 时 source 绑着也不加载，置 true 才真正创建。
                    property bool wanted: false
                    anchors.fill: parent
                    active: wanted
                    source: pageUrl
                    visible: false
                    // ★ 注释一直说"后台线程建"，但这里原先没设 asynchronous，18 个页面
                    //   全在主线程每 400ms 同步构建（含各页 onCompleted 的重查询）→ 启动后
                    //   持续卡顿。加此项让首建走后台线程，后台建完再回主线程接管。
                    asynchronous: true
                }
            }

            function show(url) {
                KeyPad.detach()               // 换页时把键盘收掉，别跟着漂到下一页
                for (var i = 0; i < pageRep.count; ++i) {
                    var ld = pageRep.itemAt(i);
                    if (!ld) continue;
                    if (ld.pageUrl === url) {
                        ld.wanted = true;         // 第一次进：这里才真正构建，之后复用
                        // 进页重新拍草稿快照（上次退出已回滚过）
                        if (!ld.visible && ld.item && ld.item.resetDraft) ld.item.resetDraft()
                        ld.visible = true;
                    } else if (ld.visible) {
                        // 离开页面：未保存的草稿回滚（参数页自己实现）
                        if (ld.item && ld.item.rollbackDraft) ld.item.rollbackDraft()
                        ld.visible = false;
                    }
                }
                currentUrl = url;
            }

            Component.onCompleted: show("pages/PrimaryDiagram.qml")

            Timer {
                interval: 400; repeat: true
                running: pageHost.preloadIdx < pageHost.pageUrls.length
                onTriggered: {
                    var ld = pageRep.itemAt(pageHost.preloadIdx);
                    if (ld) ld.wanted = true;
                    pageHost.preloadIdx += 1;
                }
            }
        }

        // 细噪点层已删除：深底时代用来把平涂变哑光磨砂；全银亮屏是哑光面，
        // 噪点只在深底成立。贴图 assets/tex/grain_64.png 同步从 qrc 摘除
        // （需要时从 git 历史取回）。

        BottomNav {
            id: bottomNav
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            // 80：5 个 Tab 均分宽度，图标 + 文字两行排布
            height: 80
            onNav: function(idx){
                if (idx >= 0 && idx < root.tabs.length) root.goTo(root.tabs[idx]);
            }
        }

        // ---------- 熄屏遮罩(无人息屏 / 触摸或人体感应唤醒) ----------
        Rectangle {
            // ★ 2026-12-11：挂到 canvas 这一层。原先留在页面容器内部，它的 z 只对容器内
            //   的兄弟生效，跨不到 canvas 同级、声明在后面的 Overlay（所有 Popup 都在那里）
            //   —— 那正是"弹着人脸面板时息屏、面板不黑"的根因。详见 root.zLayer.blank。
            parent: canvas
            anchors.fill: parent
            // ★ 必须盖过顶栏/横幅/弹层（见 root.zLayer），否则熄屏时它们仍亮着、整屏并不"熄灭"
            z: root.zLayer.blank
            color: "#000000"
            opacity: root.blanked ? 1 : 0
            enabled: root.blanked
            // 用显式 bool，不依赖淡入动画中间值（软件渲染下抓不到稳定状态）
            visible: root.blanked
            Behavior on opacity { NumberAnimation { duration: 300 } }
            MouseArea { anchors.fill: parent; onClicked: root.idleSec = 0 }
        }
    }

    // 功能菜单已删除：参考稿用一级 Tab + 数据/系统 Landing 承接全部功能。

    // ---------- 下发回执提示条（G-125 + R2-U-24） ----------
    // 挂在 canvas 里（canvas 承载 scale + rotation，留在窗口层会横置）。
    // 永远位于通信/告警带下方；长失败回执优先向上增长，仍不触碰底栏。
    ToastBar {
        id: toast
        parent: canvas
        closeSize: 44
        z: root.zLayer.toast
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: bottomNav.top
        anchors.bottomMargin: 8
    }

    // ---------- 人脸认证弹层(高风险操作统一入口) ----------
    FaceAuthDialog {
        id: faceAuth
        // ★ 2026-12-04：改成 anchors.centerIn（与 DialogCard 同一口径）。
        //   ① 弹层现在活在 canvas 里（见文件末尾 overlay 重挂），中心是 canvas 的中心；
        //   ② 手写 x/y 会让 Popup 内部几何与画面不同步 —— 点按钮会被判成"点在弹窗外面"，
        //      这是 DialogCard 里记过的坑，这里原本就是手写 x/y，一并改掉。
        anchors.centerIn: Overlay.overlay
        z: root.zLayer.dialog
        property string pendingAction: ""
        // K08/K15/K16：一次性句柄绑定动作与不可变身份快照；人员库写独立消费，
        // 绝不复用控制动作表。request 只在进入弹层前保存，确认后由后端再次核对对象。
        onAccepted: {
            if (faceAuth.pendingAction === "faceEnroll" || faceAuth.pendingAction === "faceRemove"
                    || faceAuth.pendingAction === "faceSetRole"
                    || faceAuth.pendingAction === "faceExport") {
                AppCore.executeFaceWrite(faceAuth.pendingAction, faceAuth.authToken, {})
            } else {
                AppCore.executeAuth(faceAuth.pendingAction, faceAuth.authToken)
            }
        }
        onRejected: console.log("[认证] 已取消")
    }

    // ---------- 截图驱动（G-125：实现已抽到 components/ShotDriver.qml） ----------
    ShotDriver {
        id: shot
        active: root.shotMode
        pageHost: pageHost
        faceAuth: faceAuth
    }

    // ---------- 页面间跳转 / 认证请求 / 活动复位 ----------
    Connections {
        target: AppCore
        function onRequestFaceAuth(operation, action) {
            faceAuth.operation = operation;
            faceAuth.pendingAction = action;
            faceAuth.action = action;
            // 新动作由 FaceAuthDialog.onOpened → AppCore.beginAuth 强制新开会话。
            // 这里不再先 invalidate：K15 的待写请求由 beginAuth 的 cancel 正常作废旧句柄，
            // 但 pendingWrite 必须保留到本次 executeFaceWrite。
            // K41：helmetViolation 由 FaceAuthDialog 直接绑定实时属性，这里不再复制快照。
            if (faceAuth.opened) {
                faceAuth.close()
                Qt.callLater(function() { faceAuth.open() })
            } else {
                faceAuth.open()
            }
        }
        function onRequestOpenSection(section) { root.goTo(section) }
        function onActivity() { root.idleSec = 0; toast.dismiss() }
    }
    Connections {
        target: AppCore.model
        function onControlChanged() {
            // 截图遍历需要覆盖条件专题页；生产模式仍按真实传感器类型回退。
            if (uiShotMode) return
            // 当前页因外设类型变化而失去数据源时, 退回数据页
            if (root.pageTitle === "弧光保护" && AppCore.model.sensor2Type !== 1) root.goTo("数据");
            if (root.pageTitle === "机械特性" && AppCore.model.sensor2Type !== 3) root.goTo("数据");
        }
        function onDeviceStatusChanged() {
            // 人体感应(0x0106 .15)检出 → 亮屏唤醒
            if (AppCore.model.humanPresent) root.idleSec = 0;
        }
        // 下发回执：成功"已生效（状态已回读确认）" / 失败"主板未应答"等
        function onControlFeedback(text, ok) { toast.show(text, ok); }
        function onDisplayNotice(text) { console.warn("[显示控制] " + text); }
        function onDisplayNavigation(section) {
            if (!root.sectionKnown(section)) {
                toast.show("页面跳转映射无效，未执行跳转", false)
                return
            }
            root.goTo(section)
        }
        function onDisplayVideoSelected(channel) { root.goTo("视频"); }
    }
    Connections {
        target: AppCore.subsys
        function onPdChanged() {
            // 局放读数没了(传感器拆掉/换配置) → 停在局放页就没有意义，退回数据页
            if (root.pageTitle === "局放监测" && !AppCore.subsys.pdPresent) root.goTo("数据");
        }
    }

    // ---------- 软键盘（2026-11-24） ----------
    // 挂到 Overlay.overlay 的"父"（也就是窗口 contentItem），而不是 overlay 自己。
    //   Popup 都活在 overlay 里，overlay 本身在这一层又排得极靠上 —— 键盘若留在
    //   overlay 内部，就永远在弹窗/模态阻断层之下，按键收不到（Qt 官方论坛给的
    //   解法就是这两行：parent 取 overlay.parent，z 取 overlay.z + 1）。
    // 只在有输入框拿到焦点时出现（KeyPad.active）。
    // ★ 2026-12-09 修「点键盘左下角/最底边跳到总览/数据」：
    //   SoftKeyboard 的根 Item 只有面板高（height: KeyPad.panelHeight），
    //   面板之外（左下角角落、屏幕最下沿）没有拦截，点击直接穿透到 bottomNav 的 Tab。
    //   这里加一层全屏 MouseArea 吸收面板外的点击（z 比键盘低 1，键盘键仍在上层）。
    MouseArea {
        parent: canvas
        anchors.fill: parent
        z: root.zLayer.absorb
        visible: KeyPad.active
        onClicked: { }      // 吸收，不关键盘也不穿透
    }

    SoftKeyboard {
        id: softKb
        // ★ 2026-12-04：改挂 canvas（原来是 Overlay.overlay.parent）。
        //   canvas 才是承载 scale + rotation 的坐标系，键盘必须跟弹层在同一个坐标系里，
        //   否则键盘也会跟着弹窗一起横过来。
        parent: canvas
        z: root.zLayer.keyboard
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        visible: KeyPad.active
    }

    // ★ 2026-12-04 修「竖装屏上弹窗横着」：
    //   Popup / Dialog 默认都挂在 Overlay.overlay 下，而 overlay 是 canvas 的兄弟节点，
    //   不继承 canvas 的 scale/rotation —— 于是主界面是正的、所有弹层是横的。
    //   overlay 是弹层的唯一宿主（DialogCard / FaceAuthDialog / Select / FaceLibrary 全在里面），
    //   把它整体搬进 canvas，一处改动覆盖全部调用点，不用逐个弹窗改。
    //
    // ★ G-110（2026-12-10）：依赖点与升级检查项 —— 这不是 Qt 的公开契约。
    //   依赖的是两个内部行为：① Overlay.overlay 在窗口完成时已创建（懒创建顺序变了就取到 null）；
    //   ② 框架不会在后续布局/窗口事件里把 overlay 的 parent 复位到 contentItem。
    //   Qt 5.15.13 实测稳定；升级 Qt 后先跑 README §7.4「rotate 弹窗/键盘截图基线清单」——
    //   那份清单是这条行为的第一道闸（本仓库单测不链接 Qt Quick，截不了屏）。
    //   重挂后立即自检一次并告警：parent 被复位时全部弹窗会重新横置，且界面上没有别的迹象。
    Component.onCompleted: {
        // ★ G-194：section 表一致性自检放在这里而不是另开一个 onCompleted ——
        //   同一对象上的同名声明式 handler 会互相覆盖（后写的赢），
        //   另开一处就会把下面这段 overlay 重挂整个顶掉。
        root.validateSections()
        if (root.rotateDeg === 0)
            return;
        var ov = Overlay.overlay;
        if (!ov) {
            console.warn("[overlay] Overlay.overlay 尚未创建，rotate 模式弹窗会横置 —— " +
                         "见 README §7.4 基线清单（Qt " + Qt.application.version + "）");
            return;
        }
        ov.parent = canvas;
        ov.anchors.fill = canvas;
        if (ov.parent !== canvas)
            console.warn("[overlay] 重挂 canvas 未生效（parent 被框架复位，Qt " +
                         Qt.application.version + "）—— 弹窗会横置，见 README §7.4");
    }
}
