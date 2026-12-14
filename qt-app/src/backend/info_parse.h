#pragma once
// ============================================================
// 信息区（0x0100 起）纯解析
// ------------------------------------------------------------
// 只做「寄存器 → 物理量/布尔」的映射，不碰任何类成员、不发信号、不做状态机。
// 这样 tests/ 可以直接喂一段寄存器断言结果；applyInfoBlock 只负责把快照写进
// m_deviceStatus / m_primaryDiagram 并处理"掩码 / 告警上升沿"这类有状态逻辑。
//
// ★ 为什么值得单独抽：点表改址或位定义调整时，错的不是编译，是界面上的数字；
//   以前只能上真机碰运气，现在改完跑一遍单测就知道有没有把 0x0107 读成湿度。
// ============================================================

#include <QString>
#include <QVector>

// ============================================================
// ★ 第二轮审计 K11（2026-12-12）：弧光量纲统一收口
// ------------------------------------------------------------
// 点表里弧光有两个口径，原实现把它们混着用，页面上的数字/单位/阈值线
// 三者不能同时成立：
//   0x0123 FIRE_U      原始电压 raw 0~1024，parseInfoBlock 里已经 ÷100；
//   0x0017 FIRE_ALM    告警值，**raw 口径**，默认 500（点表范围 0~1024）。
// 于是 `ArcProtect.qml` 拿物理值 1.20 去比 raw 阈值 500：趋势线贴地、
// 页面上写"0 ~ 1024"却显示 `toFixed(0)` 的 1，参数页把 500 标成 500 mW/cm²。
//
// 口径决定（2026-12-12，本轮）：**界面与业务统一用物理量 mW/cm²**，
// 只有"写点表/读点表"这一层保留 raw。理由：
//   · 需求与现场读数是"弧光强度 x.xx mW/cm²"，运维不该心算 /100；
//   · 阈值是给同一根柱条/趋势线比的，必须与被测量同量纲；
//   · raw 0~1024 是主板电气域，屏侧不该让它漏到界面。
// 下面两个函数是唯一的换算出口，页面/模型都必须走它们。
// ============================================================
namespace arclight {

// raw 0~1024 → 物理量 mW/cm²（÷100，点表比例）。
constexpr double kRawToMw = 0.01;
constexpr int    kRawMax  = 1024;      // 电气域上限
constexpr double kMwMax   = 10.24;     // 对应物理上限

inline double rawToMw(int raw) { return double(raw) * kRawToMw; }

// 物理量 → raw（写参数回主板用），带钳位与四舍五入。
inline int mwToRaw(double mw)
{
    if (!(mw > 0.0)) return 0;
    const int r = int(mw / kRawToMw + 0.5);
    return r > kRawMax ? kRawMax : r;
}

// 阈值合法性：raw 0~1024 之外一律不可信（点表口径）。
inline bool rawInRange(int raw) { return raw >= 0 && raw <= kRawMax; }

}  // namespace arclight

// R2-F-29：只解析结构上有效的控制字，不猜主板页面编码表。
// 页面码非零表示有跳转请求，但必须由显式配置映射成 section；视频只认 1/2。
namespace display_control {
inline bool validPage(quint16 raw) { return raw != 0; }
inline bool validVideo(quint16 raw) { return raw == 1 || raw == 2; }
inline bool shouldEmit(bool valid, quint16 prev, quint16 cur, qint64 nowMs, qint64 lastMs) {
    return valid && cur != prev && (lastMs <= 0 || nowMs < lastMs || nowMs - lastMs >= 3000);
}
} // namespace display_control

struct InfoSnapshot {
    // ---- 0x0100 开入 ----
    bool inClose = false, inOpen = false, inTest = false;
    bool inWork = false, inEarth = false, inStore = false, inSpare = false;
    bool live = false;                 // .7 高压带电合成位
    int  breakerState = 2;             // 0 分闸 / 1 合闸 / 2 未知（两位都断或都通）
    int  handcart = 2;                 // 0 工作位 / 1 试验位 / 2 中间

    // ---- 0x0101 / 0x0102 告警 ----
    bool almPd = false, almArc = false, almSmoke = false;
    bool almFault = false;              // 0x0101.15 自检/装置故障
    bool almH2 = false, almT2 = false, almH1 = false, almT1 = false;

    // ---- 0x0103 继电器 ----
    bool heat1 = false, heat2 = false, fan = false, dehumid = false;
    bool light = false, alarm = false, lockClosed = false, lockAction = false;

    // ---- 0x0104 挂牌状态原值（0~4）----
    int listingState = -1;

    // ---- 0x0106 外设在线 ----
    bool pWireless = false, pWsd1 = false, pWsd2 = false, pArc = false;
    bool pPd = false, pSmoke = false, pTouch = false, pVoice = false, pHuman = false;

    // ---- 0x0107~0x010A 温湿度 ----
    double temp1 = 0, hum1 = 0, temp2 = 0, hum2 = 0;

    // ---- 0x0117~0x0122 局放 ----
    int pdAA_amp = 0, pdAA_mean = 0, pdAA_num = 0;
    int pdTEV_amp = 0, pdTEV_mean = 0, pdTEV_num = 0;
    int pdUHF_amp = 0, pdUHF_mean = 0, pdUHF_num = 0;
    bool pdAA_alm = false, pdTEV_alm = false, pdUHF_alm = false;

    // ---- 0x0123 弧光 / 0x0124 烟感 ----
    double arc = 0;                    // 0x0123 ÷ 100 = mW/cm²
    int    smoke = 0;                  // ppm

    // ---- 0x0127 / 0x0128 主板显示控制原值（具体页面映射需联调） ----
    quint16 displayPage = 0;
    quint16 displayVideo = 0;

    // ---- 0x010B~0x0116 十二点测温 / 0x0125 在线位 ----
    QVector<double> temps;             // 12 个，已 ÷10
    QVector<bool>   online;            // 12 个
    QVector<bool>   almBits;           // 12 个（0x0102 .0~.11，按点序）

    // ---- 0x012D~0x0132 主板时钟 ----
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    bool clockValid = false;           // 年 2000~2100，且 QDate/QTime 完整合法
    QString boardClock;                // "yyyy-MM-dd HH:mm:ss"；无效时为空
    bool shortBlock = false;           // 不足 51 字：主板时钟字段缺失（疑似点表版本不一致）
    int  rawWords = 0;                 // 实际收到的字数（日志用）
};

// regs 从 0x0100 起；size < 0x30 时调用方应直接返回（本函数按越界取 0 处理）
InfoSnapshot parseInfoBlock(const QVector<quint16>& regs);
