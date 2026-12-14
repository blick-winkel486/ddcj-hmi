import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import "qrc:/src/qml/components"

// 文件管理: 录像/图片/报表/配置文件浏览与导出
// 数据: AppCore.subsys.fileList[{name,size,time,type,path,sim}]
// ★ 驱动接口: 真机由文件系统/录像管理写入; 导出调 subsys.exportFile(name)
// ★ 2026-12-09 / 审计 G-023：录像入口口径统一为「事件联动」。
//   需求没有定义"手动录像"按钮，VideoPage 也没有这个入口 —— 按"没有的东西不能显示成有"，
//   文案不再指向不存在的操作；界面不新增手动录像键（能力是否要另立需求，未定案）。
// 排版(2026-10-24 重构): 原版 4 张 64 高卡片, 底部空白 ~400。现: 新增类型筛选 TabBar,
//   文件卡 fillHeight 均分(图标 + 名称/大小时间 + 导出), 页面铺满。
PageBase {
    title: "文件管理"
    contentSpacing: 14
    fillHeight: true
    id: page
    property var files: AppCore.subsys.fileList
    function typeColor(t){
        return Theme.ink3;   // 类型是分类，不是状态：一律墨色，颜色只留给告警
    }
    // 当前筛选下还剩几条。Repeater 的 visible 只管自己显不显示，
    // 布局里"一条都不剩"是另一种状态，得单独算出来。
    // ★ 用 page.tabIdx 而不是直接读 typeTab.currentIndex：visCount 绑定在 Page 上，
    //   Page 的属性在建子项之前就要算一次，那时 typeTab 还不存在，直接引用会报
    //   ReferenceError 并把绑定打死（之后再也不刷新）。tabIdx 是 Page 自己的属性，
    //   先有默认值 0，由 TabBar 在切换时回写。
    property int tabIdx: 0
    function matchType(t){
        if (tabIdx === 0) return true;
        if (tabIdx === 1) return t === "录像";
        if (tabIdx === 2) return t === "图片";
        if (tabIdx === 3) return t === "报表";
        if (tabIdx === 4) return t === "配置";
        return true;
    }
    readonly property int visCount: {
        var n = 0;
        for (var i = 0; i < files.length; ++i)
            if (matchType(files[i].type)) n++;
        return n;
    }

    RecordsNav {
        index: 2
        onSelect: function(i) {
            if (i === 0) AppCore.requestOpenSection("事件记录")
            else if (i === 1) AppCore.requestOpenSection("操作记录")
            else if (i === 3) AppCore.requestOpenSection("录像回放")
        }
    }

    // ---------- 刷新 + 类型筛选 ----------
    RowLayout { Layout.fillWidth: true; Layout.leftMargin: 20; Layout.rightMargin: 20; spacing: 10
        Btn { text: "刷新列表"; variant: "outline"; fs: 14
            Layout.preferredHeight: 52; Layout.preferredWidth: 108
            onClicked: AppCore.subsys.refreshFiles() }
        Item { Layout.fillWidth: true }
        // 样式收在 components/Tabs.qml。★ 5 个页签，索引是硬约定：
        // 改顺序必须同步改 page.matchType() 和下面 Repeater 的 visible，
        // 否则"筛选出来的是另一类文件"。
        Tabs {
            id: typeTab; Layout.preferredWidth: 340
            model: ["全部", "录像", "图片", "报表", "配置"]
            onCurrentIndexChanged: page.tabIdx = currentIndex
        }
    }

    // ---------- 空状态 ----------
    // ★ 2026-10-28：这张卡不只是"友好提示"，它还是布局的支柱。
    //   本页的卡片全靠 Layout.fillHeight 均分剩余高度。筛选后如果一张都不剩，
    //   ColumnLayout 里就没有任何 fillHeight 子项，实测整个内容会被推到页面中部
    //   （标题从 y=10 掉到 y=265，筛选行跑到 y=690），看着像界面崩了。
    //   给它 fillHeight 就保证"至少有一个能吸收多余空间"的项。
    ColumnLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.leftMargin: 16; Layout.rightMargin: 16
        spacing: 12
        visible: page.visCount === 0
        Item { Layout.fillHeight: true }
        EmptyState {
            icon: "folder"
            title: page.tabIdx === 1 ? "还没有录像文件"
                : page.tabIdx === 2 ? "还没有监控图片"
                : page.tabIdx === 3 ? "还没有报表文件"
                : page.tabIdx === 4 ? "还没有配置文件"
                : "还没有任何文件"
            body: page.tabIdx === 1
                  ? "录像由告警/操作事件联动产生：告警触发后 8 秒短录；有人操作柜内时按「操作录像时长」分段。未接入摄像头时录制的是测试画面。"
                  : page.tabIdx === 2
                  ? "监控图片由屏侧在「视频」页抓取并保存，可在文件管理中导出留证。"
                  : page.tabIdx === 3
                  ? "报表与审计记录由屏侧生成并保存；生成后可在此刷新，再导出到 U 盘。"
                  : "配置由屏侧保存；录像、图片和报表也保存在本机，可在文件管理中统一导出到 U 盘。"
        }
        Btn {
            Layout.alignment: Qt.AlignHCenter
            text: "刷新列表"
            variant: "outline"; fs: 14
            Layout.preferredHeight: 52; Layout.preferredWidth: 108
            onClicked: AppCore.subsys.refreshFiles()
        }
        Item { Layout.fillHeight: true }
    }

    // 只实例化当前筛选下的文件 —— 原来全量 Repeater + delegate 内 visible 隐藏，
    // 文件上百时不可见的卡片也照样建（每张多个 Btn/Label），进页明显卡。
    function visibleFiles() {
        var out = []
        for (var i = 0; i < files.length; ++i)
            if (page.matchType(files[i].type)) out.push(files[i])
        return out
    }

    // ---------- 文件卡片(均分剩余高度) ----------
    Repeater {
        model: page.visibleFiles()
        Card {
            // 有没有实际文件，只看 path —— sim 说的是"内容是不是测试画面"，
            // 两件事不能互相代替（录像现在真落盘了，但没接 IPC 时内容是彩条）。
            readonly property bool hasFile:
                modelData.path !== undefined && String(modelData.path).length > 0

            Layout.fillWidth: true
            Layout.leftMargin: 20; Layout.rightMargin: 20
            Layout.preferredHeight: 108
            RowLayout { anchors.fill: parent; anchors.margins: 12; spacing: 10
                Rectangle { width: 42; height: 42; radius: 6; color: Theme.surface2; Layout.alignment: Qt.AlignVCenter
                    Label { anchors.centerIn: parent; text: modelData.type
                        color: page.typeColor(modelData.type); font.pixelSize: 12; font.bold: true } }
                ColumnLayout { Layout.alignment: Qt.AlignVCenter; spacing: 3
                    RowLayout { Layout.fillWidth: true; spacing: 8
                        Label { text: modelData.name; font.pixelSize: 14; font.bold: true; color: Theme.ink
                            elide: Text.ElideMiddle; Layout.fillWidth: true }
                        // ★ sim 的语义 2026-10-28 改了：文件是真的（盘上有、
                        // 大小是实测），但内容是测试画面（videotestsrc），
                        // 不是柜内监控。所以标"测试画面"而不是"模拟"。
                        // 判"有没有文件"看 path 是否为空，不看 sim —— 两件不同的事。
                        Rectangle {
                            visible: modelData.sim === true && hasFile
                            width: 66; height: 20; radius: 10
                            color: Theme.surface2; border.color: Theme.line; border.width: 1
                            Label { anchors.centerIn: parent; text: "测试画面"
                                font.pixelSize: 12; color: Theme.ink2 }
                        }
                    }
                    // ★ 第二轮审计 K29（2026-12-12）：把录像的**残缺标注**显示出来。
                    //   原来 note 只在文件数据里带着，这一页从来不读 —— 于是
                    //   "残缺（进程被中断，末段可能损坏）"这类话在界面上根本看不到，
                    //   用户照样以为录到了完整证据。残缺比测试画面更需要显眼：测试画面
                    //   至少能放，残缺可能根本放不出来。
                    //   ⚠ text 必须兜底成空串：多数文件根本没有 note 这个键，
                    //   直接绑 modelData.note 会报 "Unable to assign [undefined] to QString"
                    //   （本轮实测踩到 —— QML 错误从 0 变成 2，自检页当场报出来）。
                    Label {
                        visible: hasFile && String(modelData.note === undefined ? ""
                                                                              : modelData.note)
                                                    .indexOf("残缺") >= 0
                        text: String(modelData.note === undefined ? "" : modelData.note)
                        font.pixelSize: 12; color: Theme.warn
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                    Label { text: modelData.size + "  ·  " + modelData.time; font.pixelSize: 12; color: Theme.ink3 }
                }
                Item { Layout.fillWidth: true }
                // 录像才给"预览"：报表/配置是文本，抽帧没有意义
                Btn {
                    visible: hasFile && modelData.type === "录像"
                    text: "预览"
                    variant: "outline"; fs: 12
                    // 一行里最多三个按钮（预览/导出/删除），必须给死宽度，
                    // 否则 Button 按内容自适应会把最后一个挤出屏幕（实测删除键被裁到屏幕外）。
                    Layout.preferredWidth: 58; Layout.preferredHeight: 52
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: previewDlg.openFor(modelData.name)
                }
                // 没有实际文件就别给"导出"，点了只会报错。
                // 用灰标签而不是 disabled 按钮：Button 设了 palette.button 后
                // 禁用态仍是绿的（实测），看着像能点 —— 标签没有这种歧义。
                Rectangle {
                    visible: !hasFile
                    width: 58; height: 40; radius: Theme.rBtn
                    Layout.alignment: Qt.AlignVCenter
                    color: Theme.surface2; border.color: Theme.line; border.width: 1
                    Label { anchors.centerIn: parent; text: "无文件"
                        font.pixelSize: 12; color: Theme.ink3 }
                }
                Btn {
                    visible: hasFile
                    text: "导出"
                    // 每行都实心蓝会变成一排蓝按钮 —— 只有本页唯一主操作才实心
                    variant: "outline"; fs: 12
                    Layout.preferredWidth: 58; Layout.preferredHeight: 52
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: {
                        if (modelData.type === "人脸附件")
                            AppCore.requestFaceExportAuth(modelData.name)
                        else
                            AppCore.subsys.exportFile(modelData.name)
                    }
                }
                // ★ 2026-11-02 新增：删除本机文件。
                //   走二次确认（删除是唯一"不可恢复"的文件操作），
                //   后端还会挡三种情况：只有登记没实体 / 正在录制 / 不在 data 目录内。
                Btn {
                    visible: hasFile
                    text: "删除"
                    variant: "dangerText"; fs: 12
                    Layout.preferredWidth: 58; Layout.preferredHeight: 52
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: { delDlg.targetName = modelData.name; delDlg.open() }
                }
            }
        }
    }

    // ============================================================
    // 录像逐帧预览：共享会话管理；本页只负责帧网格
    // ============================================================
    RecordPreviewDialog {
        id: previewDlg
        titleText: "录像预览"
        modeText: "逐帧预览"

        // ★ 2026-11-02 ScrollView → Flickable：ScrollView 在板上鼠标拖不动、滚轮也不滚
        //   （内部包了一层自己的 Flickable 却不接受鼠标拖动，实测裸 Flickable 正常）。
        Flickable {
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.margins: 12
            clip: true
            contentWidth: width
            contentHeight: contentGrid.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            GridLayout {
                id: contentGrid
                width: 520
                columns: 2
                columnSpacing: 10; rowSpacing: 8

                Repeater {
                    model: previewDlg.frames
                    ColumnLayout {
                        spacing: 3
                        Rectangle {
                            Layout.preferredWidth: 252; Layout.preferredHeight: 142
                            color: Theme.mediaBg; radius: 4
                            Image {
                                anchors.fill: parent; anchors.margins: 1
                                source: modelData
                                sourceSize.width: 250
                                fillMode: Image.PreserveAspectFit
                                asynchronous: true
                            }
                        }
                        Label {
                            text: "第 " + (index * previewDlg.stepSec) + " 秒"
                            font.pixelSize: 12; color: Theme.muted
                        }
                    }
                }
            }
        }
    }

    // 删除确认（删除是本页唯一"不可恢复"的操作，必须二次确认）
    DialogCard {
        id: delDlg
        property string targetName: ""
        title: "删除文件"
        mode: "danger"
        okText: "删除"
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                text: "确认删除「" + delDlg.targetName + "」？"
                font.pixelSize: 15; color: Theme.ink; wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: "本机文件会被真正删掉，不可恢复。已导出到 U 盘的副本不受影响。"
                font.pixelSize: 12; color: Theme.ink3; lineHeight: 1.5
                wrapMode: Text.WordWrap
            }
        }
        onAccepted: AppCore.subsys.deleteFile(delDlg.targetName)
    }

    // 截图模式用（见 main.qml shotDialog）：登记本页全部弹窗，弹窗才能进验收图
    readonly property var shotDialogList: [previewDlg, delDlg]

}
