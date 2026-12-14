#include "info_parse.h"
#include "point_table.h"

#include <QDate>
#include <QStringList>
#include <QTime>

namespace {

quint16 w(const QVector<quint16>& r, int addr)
{
    const int i = addr - PT::SW1_STATE;
    return (i >= 0 && i < r.size()) ? r.at(i) : quint16(0);
}

int ws(const QVector<quint16>& r, int addr)
{
    return int(qint16(w(r, addr)));
}

} // namespace

InfoSnapshot parseInfoBlock(const QVector<quint16>& r)
{
    InfoSnapshot s;
    s.rawWords = r.size();

    // ---- 0x0100 开入 ----
    const quint16 sw1 = w(r, PT::SW1_STATE);
    s.inClose = bool(sw1 & (1 << 0));
    s.inOpen  = bool(sw1 & (1 << 1));
    s.inTest  = bool(sw1 & (1 << 2));
    s.inWork  = bool(sw1 & (1 << 3));
    s.inEarth = bool(sw1 & (1 << 4));
    s.inStore = bool(sw1 & (1 << 5));
    s.inSpare = bool(sw1 & (1 << 6));
    s.live    = bool(sw1 & (1 << 7));

    // 断路器三态：合位/分位是互斥辅助接点，只有"一断一通"才下结论；
    // 两位都断或都通 = 接线异常/信号缺失 → 未知。这是整屏唯一"往危险方向默认"的量。
    s.breakerState = 2;
    if (s.inClose && !s.inOpen)      s.breakerState = 1;
    else if (!s.inClose && s.inOpen) s.breakerState = 0;
    // 手车工作/试验辅助接点同样只接受 XOR：双通是矛盾输入，不按工作位优先。
    s.handcart = 2;
    if (s.inWork != s.inTest) s.handcart = s.inWork ? 0 : 1;

    // ---- 0x0101 / 0x0102 告警 ----
    const quint16 alarm1 = w(r, PT::ALARM1);
    const quint16 alarm2 = w(r, PT::ALARM2);
    s.almPd    = bool(alarm1 & (1 << 13));
    s.almFault = bool(alarm1 & (1 << 15)); // 自检故障，独立于总告警 .14
    s.almArc   = bool(alarm1 & (1 << 12));
    s.almSmoke = bool(alarm1 & (1 << 10));
    s.almH2    = bool(alarm2 & (1 << 15));
    s.almT2    = bool(alarm2 & (1 << 14));
    s.almH1    = bool(alarm2 & (1 << 13));
    s.almT1    = bool(alarm2 & (1 << 12));

    // ---- 0x0103 继电器 ----
    const quint16 relay = w(r, PT::RELAY_STATE);
    s.heat1      = bool(relay & (1 << 0));
    s.heat2      = bool(relay & (1 << 1));
    s.fan        = bool(relay & (1 << 2));
    s.dehumid    = bool(relay & (1 << 3));
    s.light      = bool(relay & (1 << 4));
    s.alarm      = bool(relay & (1 << 5)) || bool(alarm1 & (1 << 14)) || s.almFault;
    s.lockClosed = bool(relay & (1 << 6));
    s.lockAction = bool(relay & (1 << 7));

    // ---- 0x0104 挂牌 ----
    s.listingState = int(w(r, PT::LISTING_STATE));

    // ---- 0x0106 外设在线 ----
    const quint16 per = w(r, PT::PERIPH_STAT);
    s.pWireless = bool(per & (1 << 1));
    s.pWsd1     = bool(per & (1 << 2));
    s.pWsd2     = bool(per & (1 << 3));
    s.pArc      = bool(per & (1 << 4));
    s.pPd       = bool(per & (1 << 5));
    s.pSmoke    = bool(per & (1 << 6));
    s.pTouch    = bool(per & (1 << 9));
    s.pVoice    = bool(per & (1 << 10));
    s.pHuman    = bool(per & (1 << 15));

    // ---- 0x0107~0x010A 温湿度（温 ÷10 ℃ / 湿 ÷10 %RH，都是有符号）----
    // ★ 2026-11-24 修：湿度原来直接取原值，没除 10 —— 主板回 580 时屏上会显示
    //   "580 %RH"（温湿度卡、告警判据 0x0004=900 全是 ÷10 口径，只有这一处漏了）。
    s.temp1 = ws(r, PT::TEMP1) / 10.0;
    s.hum1  = ws(r, PT::HUM1) / 10.0;
    s.temp2 = ws(r, PT::TEMP2) / 10.0;
    s.hum2  = ws(r, PT::HUM2) / 10.0;

    // ---- 0x0117~0x0122 局放 ----
    s.pdAA_amp   = ws(r, PT::AA_AMP);
    s.pdAA_mean  = ws(r, PT::AA_MEAN);
    s.pdAA_num   = w(r, PT::AA_NUM);
    s.pdTEV_amp  = ws(r, PT::TEV_AMP);
    s.pdTEV_mean = ws(r, PT::TEV_MEAN);
    s.pdTEV_num  = w(r, PT::TEV_NUM);
    s.pdUHF_amp  = ws(r, PT::UHF_AMP);
    s.pdUHF_mean = ws(r, PT::UHF_MEAN);
    s.pdUHF_num  = w(r, PT::UHF_NUM);
    s.pdAA_alm   = w(r, PT::AA_ALARM) != 0;
    s.pdTEV_alm  = w(r, PT::TEV_ALARM) != 0;
    s.pdUHF_alm  = w(r, PT::UHF_ALARM) != 0;

    // ---- 0x0123 弧光 / 0x0124 烟感 ----
    s.arc   = w(r, PT::FIRE_U) / 100.0;
    s.smoke = w(r, PT::SMOKE_NUM);

    // ---- 0x0127 / 0x0128 只解析原值；无权威页面编码表，不在这里猜映射 ----
    s.displayPage = w(r, PT::DISP_CTRL1);
    s.displayVideo = w(r, PT::DISP_CTRL2);

    // ---- 0x010B~0x0116 十二点测温 + 0x0125 在线位 ----
    const quint16 wt = w(r, PT::WT_STATE);
    s.temps.reserve(12);
    s.online.reserve(12);
    s.almBits.reserve(12);
    for (int i = 0; i < 12; ++i) {
        s.temps.append(ws(r, PT::T_A1 + i) / 10.0);
        s.online.append(bool(wt & (1 << i)));
        s.almBits.append(bool(alarm2 & (1 << i)));
    }

    // ---- 0x012D~0x0132 主板时钟 ----
    s.shortBlock = r.size() < (PT::NOW_YEAR + 6 - PT::SW1_STATE);
    s.year   = w(r, PT::NOW_YEAR);
    s.month  = w(r, PT::NOW_YEAR + 1);
    s.day    = w(r, PT::NOW_YEAR + 2);
    s.hour   = w(r, PT::NOW_YEAR + 3);
    s.minute = w(r, PT::NOW_YEAR + 4);
    s.second = w(r, PT::NOW_YEAR + 5);
    // R2-F-25 / R2-A-30：年月日的粗范围不等于真实日期；必须同时用
    // QDate/QTime 校验 2 月 30 日、24 时、60 分/秒等非法值。
    const QDate date(s.year, s.month, s.day);
    const QTime time(s.hour, s.minute, s.second);
    s.clockValid = s.year >= 2000 && s.year <= 2100
                   && date.isValid() && time.isValid();
    // boardClock 默认空：完整校验失败必须保持未知，不能拼一个貌似合法的字符串。
    if (s.clockValid) {
        s.boardClock = QStringLiteral("%1-%2-%3 %4:%5:%6")
            .arg(s.year).arg(s.month, 2, 10, QLatin1Char('0')).arg(s.day, 2, 10, QLatin1Char('0'))
            .arg(s.hour, 2, 10, QLatin1Char('0')).arg(s.minute, 2, 10, QLatin1Char('0'))
            .arg(s.second, 2, 10, QLatin1Char('0'));
    }
    return s;
}
