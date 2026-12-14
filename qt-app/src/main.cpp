#include <QGuiApplication>
#include <QFont>
#include <QFontDatabase>
#include <QScreen>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <qqml.h>
#include <QQuickWindow>
#include <QTimer>
#include <QImage>
#include <QPainter>
#include <QDir>
#include <QPointer>
// R2-A-36：主程序直接依赖具体模块，不再通过 backend.h 聚合层借类型。
#include "app_core.h"
#include "switchboard_model.h"
#include "subsystem_model.h"
#include "modbus_manager.h"
#include "inference_manager.h"
#include "history_store.h"
#include "point_table.h"
#include <csignal>
#include <functional>          // 截图驱动用 std::function 自引用（链式步进）
#include "videoview.h"
#include "aivision.h"      // AiVision 静态推理接口
#include "aicameraview.h"  // MIPI 实时取景（QQuickPaintedItem，不走 image:// 换 URL）
#include "backend/logsys.h"

// ★ 2026-11-02：SIGTERM/SIGINT 不能让它直接打死进程 ——
//   systemctl stop/restart 发的是 SIGTERM，Qt 默认会立刻退出，于是：
//   ① 正在录的 gst-launch 被带走，mp4 只写了 ftyp+free+mdat(size=0)、没有 moov → 播放器打不开
//      （实测 12 段录像里 7 段是这种状态，用户看到的就是"导出的视频播不了"）；
//   ② SQLite 也来不及收尾。
//   做法：信号处理函数只置一个 sig_atomic_t 标志（异步信号安全），
//   主线程用定时器轮询到后走 QCoreApplication::quit()，让析构函数把录像收干净。
static volatile sig_atomic_t g_quitRequested = 0;
static void onTermSignal(int) { g_quitRequested = 1; }

// 任意触摸/鼠标/按键事件 → 通知 AppCore 复位熄屏计时(0x0038 背光延时)
// 放在 C++ 事件过滤里, 避免 QML 顶层 MouseArea 与页面滚动/点击抢事件
class ActivityFilter : public QObject {
public:
    ActivityFilter(AppCore* c, QObject* parent = nullptr) : QObject(parent), m_core(c) {}
protected:
    bool eventFilter(QObject*, QEvent* e) override {
        switch (e->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::KeyPress:
            if (m_core) m_core->notifyActivity();
            break;
        default: break;
        }
        return false;   // 不拦截, 事件继续正常派发
    }
private:
    QPointer<AppCore> m_core;
};

// ============================================================
// 设计令牌表（G-124，2026-12-10）
// ------------------------------------------------------------
// 原实现把 ~95 行色值表内联在 main() 的装配流程里：要读启动时序必须先翻过
// 一整页颜色。抽成独立函数后 main() 只留一行注册，表的条目与注释原样搬走
// （值一个都没动，视觉零变化）。
// 为什么不用 qmlRegisterSingletonType：注册方式一变就牵动 19 个页面的 Theme
// 引用路径，收益（静态类型检查）远小于回归面 —— 键名拼错的问题改由 ThemeCheck
// 口径承担，见 G-166 的注释。
// ============================================================
static QVariantMap buildTheme()
{
    const QVariantMap theme{
        // ============================================================
        // 设计系统 D · 浅色工业风（2026-11-24 质感收口）
        //   演进：中性灰 → 银框深屏 → 全银亮屏 → 本次按 ISA-101 高性能 HMI 收口。
        //   口径：
        //   ① 面：条带 < 页底(中灰) < 内嵌块 < 图板 < 卡片(白)，分层靠明度差，
        //      不靠深灰框；边框统一发丝线 line，卡片与背景的边界交给明度差 + 顶缘高光；
        //   ② 墨：ink / ink2 / ink3 三档，标签与注释走 ink3，不用更浅的第四档；
        //   ③ 状态色：只标异常（danger / warn / ok），正常行中性，不上色条；
        //      深饱和色兼作文字/色点/描边/实心底，类别靠形状承载；
        //   ④ 金属：银条去掉古铜金缝（浅银上发脏），全站强调色只留深藏青 primary；
        //      拉丝纹理降到 0.3 透明度，只留一丝方向感。
        // ============================================================
        // ---- 旧键：名字保持不变，13 个页面继续按原样绑定 ----
        //   （2026-11-23 二次收口：okInk/badInk/warnInk/success/accent/headerBg/border
        //    等历史别名全部并到亮档/Fill 两套命名，页面不再出现"同一个色两个名字"）
        // ★ 2026-11-27 深色科技风（按《开关柜 HMI 界面设计 · 扁平科技风》）：
        //   深藏青底 + 细网格、卡片 #0F2438 + 1px 青边、青色标题/强调、
        //   绿色状态点、琥珀警示块。键名全部沿用，页面绑定不变。
        {QStringLiteral("primary"),  QStringLiteral("#35C8F5")},  // 标题/强调/选中
        {QStringLiteral("primaryFill"), QStringLiteral("#12617F")}, // 主按钮填充（白字）
        //   ★ 2026-11-24 视觉调研后提亮（依据 ISA-101 / IEC 60073 / IMD 的 HMI 配色惯例）：
        //     原来 danger #6E0A04 / ok #07401F 是"深栗 / 墨绿"，白底对比 10.8:1 够，
        //     但饱和度太低 —— 一米外看告警红跟正文墨色几乎同调，该"跳"的跳不出来。
        //     语义不动（国内配电惯例：红=合闸/带电、绿=分闸/接地、琥珀=挂牌/警示），
        //     只把红绿各提一档到"饱和但仍旧沉稳"的明度，告警才真正显眼。
        {QStringLiteral("danger"),   QStringLiteral("#FF6B6B")},  // 告警文字/色点
        {QStringLiteral("dangerFill"), QStringLiteral("#8C2A2A")},  // 实心危险按钮（白字）
        {QStringLiteral("pageBg"),   QStringLiteral("#0B1929")},  // 页底：深藏青
        {QStringLiteral("windowBg"), QStringLiteral("#061120")},  // 屏外框（更深）
        {QStringLiteral("mediaBg"),  QStringLiteral("#061019")},  // 视频/预览画面框
        {QStringLiteral("muted"),    QStringLiteral("#7E97AB")},  // 与 ink3 同值
        {QStringLiteral("titlePx"),       28},
        {QStringLiteral("pageMargin"),    20},
        {QStringLiteral("pageTopMargin"), 10},

        // ---- 新键：设计令牌（页面只认这些，不写裸色值） ----
        // 表面四档明度阶梯：页底(中灰) < 内嵌块 < 卡片(白)；分层靠明度差 + 发丝线，不靠深灰框
        {QStringLiteral("surface"),  QStringLiteral("#0F2438")},  // 卡片面
        {QStringLiteral("surface2"), QStringLiteral("#0C2033")},  // 内嵌块/表头/离线瓦片
        {QStringLiteral("canvas"),   QStringLiteral("#0F2438")},  // 一次图图板
        {QStringLiteral("line"),     QStringLiteral("#1D4A66")},  // 卡片描边（1px 青边）
        {QStringLiteral("line2"),    QStringLiteral("#16374D")},  // 卡内发丝线
        {QStringLiteral("ink"),      QStringLiteral("#EAF6FF")},  // 主文字/数字
        {QStringLiteral("ink2"),     QStringLiteral("#B9CEE0")},  // 次文字
        {QStringLiteral("ink3"),     QStringLiteral("#7E97AB")},  // 标签/注释
        {QStringLiteral("ok"),       QStringLiteral("#3EDC81")},  // 正常（绿点/文字）
        {QStringLiteral("okFill"),   QStringLiteral("#14724A")},
        {QStringLiteral("okSoft"),   QStringLiteral("#123D33")},
        {QStringLiteral("dangerSoft"), QStringLiteral("#3A1A1D")},
        {QStringLiteral("warn"),     QStringLiteral("#E8B84B")},  // 琥珀警示
        {QStringLiteral("warnSoft"), QStringLiteral("#3A3218")},
        {QStringLiteral("warnFill"), QStringLiteral("#6B5320")},
        {QStringLiteral("primarySoft"), QStringLiteral("#123A52")},
        // ★ 2026-12-09 / 审计 G-092：带 alpha 的档位键 —— 原来 Btn/Panel/EnvMonitor/TempMonitor
        //   各自手抄 Qt.rgba(0.208,0.784,0.961,…) 的浅青/浅绿副本，改主题色不会跟。
        //   这里集中登记（值与原硬编码等价，视觉不变）：#AARRGGBB。
        {QStringLiteral("primaryEdge"), QStringLiteral("#8C35C8F5")},  // 描边 55%
        {QStringLiteral("primaryGlow"), QStringLiteral("#2935C8F5")},  // 顶光 16%
        {QStringLiteral("primaryTint"), QStringLiteral("#2435C8F5")},  // 面积填充 14%
        {QStringLiteral("okTint"),      QStringLiteral("#243EDC81")},  // 正常卡底色 14%
        {QStringLiteral("okEdge"),      QStringLiteral("#593EDC81")},  // 正常卡描边 35%
        {QStringLiteral("okTint12"),    QStringLiteral("#1F3EDC81")},  // 面积填充 12%
        // ---- 深色科技风新增令牌（系统页色块 / 网格 / 强调块）----
        {QStringLiteral("amberBg"),     QStringLiteral("#3A3218")},
        {QStringLiteral("amberBorder"), QStringLiteral("#7A6320")},
        {QStringLiteral("redBg"),       QStringLiteral("#4A1D22")},
        {QStringLiteral("redBorder"),   QStringLiteral("#8C2A2A")},
        {QStringLiteral("cyanBg"),      QStringLiteral("#123A52")},
        // 实心状态底（primaryFill/dangerFill/okFill）上的文字：
        // 白字对这些深色的对比 10.4~13.9:1，是全表唯一允许的白色文字。
        {QStringLiteral("onSolid"), QStringLiteral("#FFFFFF")},
        // 弹窗遮罩（Overlay.modal）：45% 黑，DialogCard/FaceAuthDialog/人脸库录入弹窗共用
        {QStringLiteral("scrim"), QStringLiteral("#73000000")},

        // ---- 仪表环/进度条 ----
        // 轨迹用比 surface2 再沉一档的灰；弧色跟随语义：正常 primary、告警 danger、注意 warn。
        {QStringLiteral("gaugeTrack"), QStringLiteral("#123A52")},
        {QStringLiteral("gaugeAccent"), QStringLiteral("#35C8F5")},

        // ---- 顶栏深藏青条带（方向 A：深色顶框把"仪器外壳"先框出来） ----
        // 底栏仍走钛银金属条；顶栏单独一套深青蓝渐变 + 白字。
        {QStringLiteral("bandDarkTop"),  QStringLiteral("#0A1B2E")},
        {QStringLiteral("bandDarkInk"),  QStringLiteral("#EAF6FF")},
        {QStringLiteral("bandDarkInk2"), QStringLiteral("#8FA6BA")},

        // ---- 顶栏/底栏：钛银金属条 ----
        //   两条棱定"金属"：上沿 1px 高光、下沿 1px 暗边；中间做静态渐变 + 拉丝贴图。
        //   条带比页底沉一档（L*85 vs 90），内容卡片最亮（L*95）—— 框不抢焦点。
        {QStringLiteral("bandInk"),    QStringLiteral("#EAF6FF")},  // 深条带上的字
        {QStringLiteral("bandInk2"),   QStringLiteral("#7E97AB")},
        {QStringLiteral("bandPress"),  QStringLiteral("#123A52")},
        {QStringLiteral("bandTop"),      QStringLiteral("#0A1B2E")},
        {QStringLiteral("bandEdge"),     QStringLiteral("#123A52")},

        // ---- 几何 ----
        // rCard/rBtn 全仓在用（9 + 13 处）。原来还登记 rChip、pad 两个，
        // 全仓 0 处引用：胶囊的圆角本就该等于自身高度的一半（Chip.qml 由
        // height 推），页内间距也没走令牌 —— 留着只会让人以为改这两个值能全局生效。
        {QStringLiteral("rCard"), 8},   // 科技风卡片圆角
        {QStringLiteral("rBtn"),  6},   // 按钮/输入框同一档

        // ---- 贴图 ----
        // ★ G-167（2026-12-10）：深底网格贴图路径只登记一处。PageBase（通用页底）
        //   与 PrimaryDiagram（一次图页底）原来各自写死字符串，换贴图必须两处同改。
        {QStringLiteral("gridTex"), QStringLiteral("qrc:/assets/tex/grid_40.png")},

        // ---- 一次图图纸配色（G-173，2026-12-10）----
        // ★ 独立配色，**有意**不与状态色（ok / danger / warn）共用，也不互相引用：
        //   图纸是"白纸 + 浅蓝线稿"的印刷惯例；diagramOn 的"红 = 合闸/带电"、
        //   diagramOff 的"绿 = 分闸/接地"是配电惯例，与页面状态色"红 = 告警"
        //   语义正好相反。合并两组键会让改一个顺手改坏另一个，故单独成表。
        {QStringLiteral("diagramWire"),      QStringLiteral("#7EB6DE")},  // 线稿
        {QStringLiteral("diagramWireDim"),   QStringLiteral("#B7CCDB")},  // 辅助线
        {QStringLiteral("diagramOn"),        QStringLiteral("#B3261E")},  // 合/带电
        {QStringLiteral("diagramOff"),       QStringLiteral("#106B34")},  // 分/接地
        {QStringLiteral("diagramUnknown"),   QStringLiteral("#8A9AA8")},  // 未知
        {QStringLiteral("diagramLabel"),     QStringLiteral("#6B7F8F")},  // 器件标签
        {QStringLiteral("diagramValue"),     QStringLiteral("#2E3B45")},  // 数值
        {QStringLiteral("diagramPaper"),     QStringLiteral("#FFFFFF")},  // 图纸白底
        {QStringLiteral("diagramPaperEdge"), QStringLiteral("#D5E3EE")},  // 图纸卡描边
    };
    return theme;
}

int main(int argc, char *argv[])
{
    // 高分屏自适应: Qt5/Qt6 均默认启用高 DPI 缩放, 无需手动 setAttribute
    QGuiApplication app(argc, argv);
    app.setApplicationName("DD-CJ Terminal");

    // ★ 2026-11-20 设计系统 A（精密仪器）：字体打进二进制，板端不装字体也能保证排版一致。
    //   板上原来只有文泉驿正黑一个 Regular —— 粗体靠伪粗，数字也没有"仪表感"。
    //   Noto Sans SC（OFL 许可，可随产品分发）注册后整个应用统一使用。
    {
        const int fid = QFontDatabase::addApplicationFont(
                            QStringLiteral(":/assets/fonts/NotoSansSC-VF.ttf"));
        if (fid >= 0) {
            const QStringList fams = QFontDatabase::applicationFontFamilies(fid);
            if (!fams.isEmpty()) {
                QFont f(fams.first());
                f.setPixelSize(14);
                f.setStyleStrategy(QFont::PreferAntialias);
                QGuiApplication::setFont(f);
            }
        }
    }

    // ★ 日志统一出口**必须最先装**：装在 AppCore 之前，才能把启动期那些话也留住
    //   （现场最常见的故障恰恰落在启动段：串口打不开、模型加载失败、盘只读）。
    //   装之前发生的日志走 Qt 默认处理器，只到 stderr，不落盘。
    LogSys::install();
    LogSys::logStartupSnapshot();

    // 退出信号：交给主线程收尾（见上面 g_quitRequested 的说明）
    // ★ G-060（2026-12-09）：核对确认 SIGTERM 与 SIGINT 走**同一条** graceful 路径
    //   （systemctl stop/restart 发 SIGTERM）。收尾链：quit() → AppCore/HistoryStore
    //   析构 → rollupMinute + flushPending；flush 失败/未落库条数由 ~HistoryStore
    //   打累计丢失日志（见 history_store.cpp），退出期数据丢失从此可度量。
    std::signal(SIGTERM, onTermSignal);
    std::signal(SIGINT,  onTermSignal);
    {
        QTimer* quitPoll = new QTimer(&app);
        QObject::connect(quitPoll, &QTimer::timeout, []() {
            if (g_quitRequested) {
                qInfo() << "[退出] 收到 SIGTERM/SIGINT，正在收尾（录像最多等 6 秒/路）";
                QCoreApplication::quit();
            }
        });
        quitPoll->start(200);
    }

    // ===== 临时截图模式(仅开发用): DDCJ_SHOT_DIR 设置时, 遍历全部页面离屏截图存 PNG,
    //     跑完自动退出; 不影响正常启动(不设该环境变量即普通运行) =====
    const QString shotDir = qEnvironmentVariable("DDCJ_SHOT_DIR");

    // 唯一应用核心: 聚合 数据模型 / Modbus / 推理 三层(C++ 做重活)
    AppCore core;
    ActivityFilter filter(&core);
    qApp->installEventFilter(&filter);

    // 视频画面：自己画（appsink → QImage → QSG 纹理），不用 qmlglsink
    // —— 板上没有 libQt5GStreamer*，但 GStreamer 本体是齐的。
    qmlRegisterType<VideoView>("DDCJ.Video", 1, 0, "VideoView");
    // MIPI 实时取景（人脸录入/刷脸授权）：QQuickPaintedItem 直接画 AiVision::lastFrame()，
    // 不走 image:// 换 URL —— 换 URL 会让每 500ms 回一次 "Loading"（画面闪 + 卡）。
    qmlRegisterType<AiCameraView>("DDCJ.Ai", 1, 0, "AiCameraView");

    // 软键盘状态单例（纯 QML，无 C++ 依赖）：
    //   板端没有物理键盘、也没有 QtQuick.VirtualKeyboard，文本输入只有这块屏自己。
    //   不用 QPlatformInputContext 插件、不设 QT_IM_MODULE —— 插件方式在
    //   vnc 平台下会另开一个窗口，而这里只需要场景内的一个键盘层。
    qmlRegisterSingletonType(QUrl(QStringLiteral("qrc:/src/qml/components/KeyPad.qml")),
                             "DDCJ.Keypad", 1, 0, "KeyPad");

    QQmlApplicationEngine engine;
    // 取景正路径是 AiCameraView 自绘，不再注册无消费者的 image://aiface provider。
    // 暴露给 QML: AppCore.model / AppCore.modbus / AppCore.inference
    engine.rootContext()->setContextProperty("AppCore", &core);

    // 设计稿颜色集中一处：QML 里用 Theme.xxx，改配色只改这张表。
    // ★ 之前同一批色值在 19 个 QML 里抄了 297 次（如 #0b3d91 出现 36 次），
    //   改一次配色要全仓替换，必然漂移。这里只做"同值改名"，视觉零变化。
    // ★ G-166（2026-12-10，保留/后续）：Theme 以 QVariantMap 暴露，键名拼错
    //   （Theme.primaryFill 写成 Theme.primaryfill）不会报任何错 —— QML 侧只拿到
    //   undefined，颜色静默变黑/透明，现场表现是"某块界面没颜色"，离根因很远。
    //   根治两条路：① qmlRegisterSingletonType + Q_PROPERTY 直出（键名编译期可见，
    //   但要动 19 个页面的引用方式，回归面大于收益）；② 保留现状 + ThemeCheck 冒烟
    //   （启动时把 QML 里出现的 Theme.* 与表键集合比对，缺键即告警）。本轮取②口径，
    //   ThemeCheck 随界面基线截图任务一并做，不夹带在纯装配改动里。
    engine.rootContext()->setContextProperty(QStringLiteral("Theme"), buildTheme());

    // 屏幕可用区(任务栏除外): WSLg/xcb 下 QML 的 Screen 附加属性取不到(实测 undefined),
    // 从 C++ 传入, 供 main.qml 计算窗口初始尺寸(600x1024 设计稿等比铺满屏幕高度)
    {
        int availW = 1280, availH = 900;
        if (QScreen* sc = QGuiApplication::primaryScreen()) {
            const QRect g = sc->availableGeometry();
            if (g.width()  > 0) availW = g.width();
            if (g.height() > 0) availH = g.height();
        }
        if (!shotDir.isEmpty()) { availW = 600; availH = 2000; }   // 截图模式: 固定满尺寸 600x1024
        engine.rootContext()->setContextProperty("screenAvailW", availW);
        engine.rootContext()->setContextProperty("screenAvailH", availH);
        // ★ G-125（2026-12-10）：截图驱动已抽成 components/ShotDriver.qml，它要自己知道
        //   "现在是不是截图模式"才能条件工作（现场运行恒 false，遍历零开销）。
        //   判据与上面这条同一个来源，不另起口径。
        engine.rootContext()->setContextProperty("uiShotMode", !shotDir.isEmpty());
        // ★ G-203（2026-12-10）：窗口尺寸默认启动算一次就锁死（防拖动时的 resize
        //   请求风暴），代价是 VNC 换分辨率 / WSLg 拖窗后界面不跟随、必须重启。
        //   调试场景用环境变量开口：DDCJ_UI_RESIZE=1 → 允许自由缩放，产品路径不变。
        engine.rootContext()->setContextProperty("uiResizeFree",
            qEnvironmentVariable("DDCJ_UI_RESIZE") == QLatin1String("1"));

        // 真屏 MX070WS115-A0 原生是 1024x600 横向，界面设计稿是 600x1024 竖向。
        // 屏幕上电未经 eglfs 旋转时（QScreen 仍报 1024x600），由界面自己整体转 90°，
        // 否则按竖向等比缩放只能得到 334x570，缩在角落。
        // 方向由机箱装配决定：DDCJ_UI_ROTATE=90(顺时针，缺省) / 270(逆时针)。
        // 若走 QT_QPA_EGLFS_ROTATION 让 QScreen 直接报 600x1024，本项不生效。
        int uiRot = qEnvironmentVariableIntValue("DDCJ_UI_ROTATE");
        if (uiRot != 90 && uiRot != 270) uiRot = 90;
        engine.rootContext()->setContextProperty("uiRotateDeg", uiRot);

        // 真屏首件排障第一问：系统到底有没有做旋转。报 600x1024 = 已转（DDCJ_UI_ROTATE 不参与）；
        // 报 1024x600 = 没转，由界面兜底转一次。
        qInfo().noquote() << QStringLiteral("[显示] 屏幕可用区 %1x%2 · %3 · 界面旋转 %4°")
                                 .arg(availW).arg(availH)
                                 .arg(availW > availH ? QStringLiteral("横屏")
                                                      : QStringLiteral("竖屏"))
                                 .arg(availW > availH ? uiRot : 0);
    }

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated,
                     &app, [&](QObject *obj, const QUrl &) {
                         if (!obj) app.exit(-1);
                     });
    engine.load(QUrl(QStringLiteral("qrc:/src/qml/main.qml")));

    // ★ 2026-12-10：QML 加载期错误自检。首帧后 2 秒补一条汇总 —— 只在已有错误时打：
    //   页面是 Loader 懒加载的，此刻为 0 不代表干净（实测同一份错误两次运行分别数到
    //   2 条和 0 条），所以"0 条"这种安心话不打；真正的兜底是 logsys 里首次命中即升格。
    QTimer::singleShot(2000, &app, []() {
        const int n = LogSys::qmlLoadErrorCount();
        if (n > 0) {
            qCritical() << "[启动自检] 启动 2 秒内 QML 加载期错误" << n
                        << "条 —— 明细见上方 qWarning 原文";
        }
    });

    core.startAll(); // 启动后台: mock 数据 / Modbus 轮询 / 推理推演

    // ---- 截图模式: 依次切到每个页面, 各截一张 PNG ----
    //     注意: 不能直接 invokeMethod(root,"goTo") —— goTo 是 QML 里的 JS 函数,
    //     不在 metaobject 中, C++ 调不到(静默失败)。改发 AppCore.requestOpenSection
    //     信号, 由 main.qml 的 Connections 转到 root.goTo()。
    if (!shotDir.isEmpty()) {
        // ★ 页面清单已按点表收敛: 红外测温(点表无源)移除;
        //   机械特性/弧光保护随 0x0019 传感器接口2类型显隐, 默认接口2=弧光 → 只截弧光保护
        // ★ 运行自检以前不在清单里（12 个 section 漏了它），这一页改任何东西
        //   都没有验收图 —— 和弹窗、滚动帧同一类盲区，都是"驱动没走到"而不是"没改坏"。
        const QStringList sections = {
            "总览", "数据", "温湿度", "无线测温", "局放监测",
            "弧光保护", "烟感监测", "机械特性", "趋势曲线", "视频",
            "事件记录", "文件管理", "系统", "参数设置", "系统信息",
            "安全操作", "人脸库", "运行自检"
        };
        // ★ 步进必须"截完这张再翻下一页"。原来外层固定 950ms 一步、内层各自轮询，
        //   两者不同步：视频页要起两路 GStreamer，3s 兜底超时后这张图晚 0.16s 才落盘，
        //   那时应用已经翻到后面的页面 —— 日志实测顺序 03→05→06→07→08→04，
        //   文件名却照样叫 04_视频.png，一张标错名字的图比缺一张更坏（缺了会发现，
        //   错的一直在归档里当证据用）。改成链式驱动 + 不匹配显式报 MISMATCH。
        auto step = std::make_shared<int>(0);
        auto advance = std::make_shared<std::function<void()>>();
        auto dialogPass = std::make_shared<std::function<void(QObject *, const QString &, int, int)>>();
        auto scrollPass = std::make_shared<std::function<void(QObject *, const QString &, int, int)>>();
        // 截图 + 白边 + 标题条：页面/滚动/弹窗三趟共用一段，同一件事不写三遍。
        // ★ pad 公式（6 + 页号×4）不能动：归档里的旧图按这个边距对齐，改了就不是同一套基线。
        auto saveShot = [&engine, shotDir](const QString &stem, const QString &caption,
                                           int idx, const QColor &ink) -> bool {
            QObject *r = engine.rootObjects().value(0);
            QQuickWindow *w = r ? qobject_cast<QQuickWindow *>(r) : nullptr;
            if (!w) return false;
            QImage img = w->grabWindow();
            const int pad = 6 + idx * 4;
            QImage out(img.width() + pad * 2, img.height() + pad * 2,
                       QImage::Format_ARGB32_Premultiplied);
            out.fill(Qt::white);
            QPainter p(&out);
            p.drawImage(pad, pad, img);
            p.setPen(ink);
            p.drawText(pad + 8, pad + 18, caption);
            p.end();
            // ★ 目录必须自己建: 不建则 save() 静默失败, 而日志照样打 "saved"(踩过)
            QDir().mkpath(shotDir);
            const bool ok = out.save(shotDir + "/" + stem + ".png");
            // 三趟共用这一条日志：原来只有页面趟打，弹窗趟静默 —— 数不对时
            // 分不清"没截到"还是"截了没记"。
            if (ok) qInfo() << "[shot] saved" << stem;
            else    qWarning() << "[shot] FAILED" << stem;
            return ok;
        };
        // ★ 弹窗也要能验收。原来驱动只走页面，9 个弹窗一张图都没进过归档，
        //   于是"弹窗还是 Qt 默认样式"这件事在验收口径里是隐形的。
        //   页面用一行 `readonly property var shotDialogList: [dlgA, dlgB]` 登记，
        //   root.shotDialog(i) 关掉上一个、打开第 i 个并返回它的标题；
        //   返回空串 = 这一页截完，交回 advance 翻页。
        *dialogPass = [&app, saveShot, advance, dialogPass](
                          QObject *root, const QString &sec, int idx, int di) {
            QVariant res;
            // ★ 出入参都必须是 QVariant：QML 里不带类型声明的函数注册成
            //   shotDialog(QVariant)，① 传 int 报 "No such method"；② 用
            //   Q_RETURN_ARG(QString) 取返回值会静默转换失败 —— 两种都是
            //   "一张弹窗图都截不到"，而且第二种连报错都没有（实测踩过）。
            QMetaObject::invokeMethod(root, "shotDialog",
                                      Q_RETURN_ARG(QVariant, res), Q_ARG(QVariant, di));
            const QString title = res.toString();
            if (title.isEmpty()) { (*advance)(); return; }
            const QString stem = QString("%1_%2_弹窗%3").arg(idx, 2, 10, QChar('0')).arg(sec).arg(di);
            // 300ms：Popup 的进入动效 + 一次渲染，不等就会截到半透明
            QTimer::singleShot(300, &app, [saveShot, dialogPass, root, sec, idx, di, stem, title]() {
                saveShot(stem, stem + ": " + title, idx, Qt::black);
                (*dialogPass)(root, sec, idx, di + 1);
            });
        };
        // ★ 页面往下滚不进去的那一段，以前没有任何一张图证明过它长什么样
        //   （功能设置「加热温控」整块就在折线以下）。每推一屏截一张，推不动为止。
        //   上限 5 张：真有无限长列表时不至于把归档灌满。
        *scrollPass = [&app, saveShot, dialogPass, scrollPass](
                          QObject *root, const QString &sec, int idx, int si) {
            QVariant moved;
            QMetaObject::invokeMethod(root, "shotScroll", Q_RETURN_ARG(QVariant, moved));
            if (!moved.toBool() || si >= 5) { (*dialogPass)(root, sec, idx, 0); return; }
            const QString stem = QString("%1_%2_滚%3").arg(idx, 2, 10, QChar('0')).arg(sec).arg(si + 1);
            // 150ms：contentY 改过要下一帧才落到画面上
            QTimer::singleShot(150, &app, [saveShot, scrollPass, root, sec, idx, si, stem]() {
                saveShot(stem, stem + " (向下滚动)", idx, Qt::black);
                (*scrollPass)(root, sec, idx, si + 1);
            });
        };
        *advance = [&app, &core, &engine, saveShot, sections, step, advance, scrollPass]() {
            if (*step >= sections.size()) { QCoreApplication::quit(); return; }
            const QString sec = sections.at(*step);
            const int idx = *step;
            ++(*step);
            QMetaObject::invokeMethod(&core, "requestOpenSection", Q_ARG(QString, sec));
            // 轮询等待翻页生效且标题稳定 5 帧(事件循环繁忙时固定延迟会飘)
            QTimer *poll = new QTimer(&app);
            auto ticks = std::make_shared<int>(0);
            QObject::connect(poll, &QTimer::timeout, &app,
                             [&app, &engine, saveShot, poll, ticks, sec, idx, advance, scrollPass]() {
                QObject *root = engine.rootObjects().value(0);
                const QString cur = root ? root->property("pageTitle").toString() : QString();
                const bool settled = (cur == sec && *ticks >= 5);
                const bool timeout = (*ticks >= 80);          // 8s 兜底：视频页要建两路管线
                ++(*ticks);
                if (!settled && !timeout) return;
                poll->stop();
                poll->deleteLater();
                if (!root) { QTimer::singleShot(0, &app, [advance]() { (*advance)(); }); return; }
                const QString stem = QString("%1_%2").arg(idx, 2, 10, QChar('0')).arg(sec);
                saveShot(stem,
                         stem + "  [current: " + cur + "]"
                         + (settled ? QString() : QString("  <<< MISMATCH")),
                         idx, settled ? QColor(Qt::black) : QColor(Qt::red));
                if (!settled)
                    qWarning() << "[shot] MISMATCH" << sec << "实际停在" << cur
                               << "(标题没 settle, 这张图不能用)";
                // 标题没 settle 的页不能接着截它的滚动帧/弹窗 —— 那只会截到别的页，
                // 还挂在别的页的名字下（同上：错名的图比缺图更坏）。
                if (settled && root) {
                    QTimer::singleShot(150, &app, [scrollPass, root, sec, idx]() {
                        (*scrollPass)(root, sec, idx, 0);
                    });
                } else {
                    QTimer::singleShot(150, &app, [advance]() { (*advance)(); });
                }
            });
            poll->start(100);
        };
        QTimer::singleShot(1500, &app, [advance]() { (*advance)(); });
    }

    const int rc = app.exec();
    // 退出前把最后几行刷盘：现场最常见的操作就是"出事了直接拔电源"，
    // 攒在用户态缓冲里的末尾几行往往正是要看的几行。
    qInfo() << "[退出] 进程结束 rc=" << rc;
    LogSys::flush();
    return rc;
}
