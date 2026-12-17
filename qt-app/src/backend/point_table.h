#pragma once
// ============================================================
// 点表寄存器地址常量（依据《7寸触摸屏智能操作终端_Modbus点表_V1.1》）
// ------------------------------------------------------------
// 项目前提：GD32 主板固件不改 → 点表就是屏侧能拿到的全部数据与全部可下发目标。
// 所有控制/参数下发都必须映射到这里的地址或线圈，不允许出现点表之外的寄存器。
//
// ★ 这里只放"地址/线圈编号"与"设置键 ↔ 寄存器"的声明式映射，不放任何逻辑。
//   改点表 = 只改这一个文件，然后跑
//   `开发资料/modbus/04_部署/point_table_snapshot.py --diff` 看影响面。
// ★ G-032（2026-12-10）：SettingReg/kSettingRegs 原先藏在 subsystem_model.cpp 的
//   匿名 namespace 里 —— 等于"点表地址"与"设置键映射"两份事实源，改点表要动两处，
//   漏一处就变成"下发一套地址、回读另一套"。现在映射与地址同文件维护。
// ============================================================
#include <QtGlobal>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QSet>

namespace PT {
// --- 区块 1：基本配置参数区 0x0000~0x003B（R/W，FRAM 掉电保持） ---
constexpr int MODULE_ADDR      = 0x0000; // 模块地址 1~247 默认 1
constexpr int BAUD_RATE        = 0x0001; // 对外 RS485 波特率，默认 9600（屏侧链路固定 115200）
constexpr int WIRELESS_ALM     = 0x0002; // 无线测温告警值 ÷10℃，默认 600(60.0)，12 点共用
constexpr int ENV_TEMP_ALM     = 0x0003; // 环境温度告警值 ÷10℃，默认 600(60.0)
constexpr int ENV_HUM_ALM      = 0x0004; // 环境湿度告警值 ÷10%RH，默认 900(90.0)
constexpr int HEAT1_T_START    = 0x0005; // 加热1 温控启动 ÷10℃ 默认 50
constexpr int HEAT1_T_STOP     = 0x0006; // 加热1 温控停止 ÷10℃ 默认 150
constexpr int HEAT1_H_START    = 0x0007; // 加热1 湿控启动 ÷10%RH 默认 800
constexpr int HEAT1_H_STOP     = 0x0008; // 加热1 湿控停止 ÷10%RH 默认 500
constexpr int HEAT2_T_START    = 0x0009;
constexpr int HEAT2_T_STOP     = 0x000A;
constexpr int HEAT2_H_START    = 0x000B;
constexpr int HEAT2_H_STOP     = 0x000C;
constexpr int SET_YEAR         = 0x000D; // 时间设置—年（写后同步 DS1302）
constexpr int SET_MONTH        = 0x000E;
constexpr int SET_DAY          = 0x000F;
constexpr int SET_HOUR         = 0x0010;
constexpr int SET_MINUTE       = 0x0011;
constexpr int SET_SECOND       = 0x0012;
constexpr int SMOKE_ALM        = 0x0013; // 烟感告警值 ppm，默认 900（接口2=烟感有效）
constexpr int AA_ALM           = 0x0014; // 局放超声波告警 dBμV，默认 30
constexpr int TEV_ALM          = 0x0015; // 局放地电波告警 dBmV，默认 30
constexpr int UHF_ALM          = 0x0016; // 局放特高频告警 dBm，默认 -30（有符号）
constexpr int FIRE_ALM         = 0x0017; // 弧光告警值，默认 500（接口2=弧光有效）
constexpr int MODE_SET         = 0x0018; // .0加热1 .1加热2 .2除湿 .3排风；1=自动 0=手动
constexpr int SENSOR2_TYPE     = 0x0019; // 0不用/1弧光/2烟感/3机械特性，默认 1
constexpr int EVENT_CLR        = 0x001C; // 低字节写 0x10 清事件
constexpr int DEVICE_RST       = 0x001D; // 低字节写 0x10 装置复归
constexpr int WIRELESS_A1_H    = 0x001E; // 12 点地址配对起始（A1高 … C4低 共 24 字，到 0x0035）
constexpr int VOICE_CTRL       = 0x0036; // 语音控制位域（MCU 执行后自动清 0）
constexpr int CTRL_IF_SW       = 0x0037; // .0 进入控制界面 / .1 退出控制界面
constexpr int BACKLIGHT_SET    = 0x0038; // 背光延时关闭 min，0~60，默认 5，0=常亮
constexpr int ADMIN_CODE       = 0x0039; // 管理员密码 1~9999，默认 1234
constexpr int SOFT_VER         = 0x003A; // 软件版本 一位小数（11 → V1.1）
constexpr int FLASH_INIT       = 0x003B; // ★禁止写入（误写触发主板 FRAM 参数初始化，现场参数全丢）
// ★ 第二轮审计 R2-A-24（2026-12-12）：禁止再用地址区间推断可写性。
//   0x001A/0x001B 未定义，MODULE_ADDR/BAUD_RATE 当前无屏侧写入口；
//   区间曾经把它们一起放行，等于把"位于配置区"误当"主板允许写"。
//   可写性只由下面的逐点白名单回答；0x003A/0x003B 及信息/记录区永远不写。

// --- 设置键 ↔ 配置区寄存器映射（唯一入口，G-032） ---
// applySettings() 按它下发，syncSettingsFromConfig() 按它把主板配置区反解回显示值 ——
// 一份映射两处共用，改点表 = 改这里，不必再动 subsystem_model.cpp。
// ★ 2026-12-09 / 审计 G-044：合法域并入元数据。组批路径不再 `raw & 0xFFFF`，界面传 99999
//   会被静默截成 34463 写错值（而 setBacklightMin 等单值槽各有 qBound，同一寄存器
//   两条路径一条有界一条无界）。现在 applySettings 统一按 minV/maxV 校验。
//   min/max 是**界面显示值**的口径：整型项是整数，非整型项是点表 ÷10 后的物理值。
//   点表给出明确域的照抄（模块地址/背光/密码/传感器类型/弧光），
//   其余项点表未给 → 用宽范围兜住明显手误，不当业务阈值使用（阈值是现场配置项）。
enum class SettingRangeOrigin { Board, ScreenEngineering };

inline const char* settingRangeOriginText(SettingRangeOrigin origin)
{
    return origin == SettingRangeOrigin::Board ? "点表明确范围" : "屏侧工程限制";
}

struct SettingReg {
    const char* key;
    int reg;
    bool isInt;
    const char* label;
    double minV;           // 合法下限（含）
    double maxV;           // 合法上限（含）
    const char* rangeText; // 提示用：越界时回给用户看的人话域
    SettingRangeOrigin origin = SettingRangeOrigin::ScreenEngineering;
};
inline constexpr SettingReg kSettingRegs[] = {
    {"moduleAddr",   MODULE_ADDR,   true,  "模块地址",           1,     247,   "1~247", SettingRangeOrigin::Board},
    // 测温/温度类：÷10℃。点表未给告警域，取 -40~150℃（开关柜内外可能的物理范围，
    // 只挡明显的量纲错误，如把 60.0 写成 600）
    {"wtAlarm",      WIRELESS_ALM,  false, "无线测温告警值",    -40,   150,   "-40.0~150.0 ℃"},
    {"envTempAlarm", ENV_TEMP_ALM,  false, "环境温度告警值",    -40,   150,   "-40.0~150.0 ℃"},
    {"envHumAlarm",  ENV_HUM_ALM,   false, "环境湿度告警值",      0,   100,   "0.0~100.0 %RH"},
    {"heat1TStart",  HEAT1_T_START, false, "加热1 启控温度",    -40,   150,   "-40.0~150.0 ℃"},
    {"heat1TStop",   HEAT1_T_STOP,  false, "加热1 停控温度",    -40,   150,   "-40.0~150.0 ℃"},
    {"heat1HStart",  HEAT1_H_START, false, "加热1 启控湿度",      0,   100,   "0.0~100.0 %RH"},
    {"heat1HStop",   HEAT1_H_STOP,  false, "加热1 停控湿度",      0,   100,   "0.0~100.0 %RH"},
    {"heat2TStart",  HEAT2_T_START, false, "加热2 启控温度",    -40,   150,   "-40.0~150.0 ℃"},
    {"heat2TStop",   HEAT2_T_STOP,  false, "加热2 停控温度",    -40,   150,   "-40.0~150.0 ℃"},
    {"heat2HStart",  HEAT2_H_START, false, "加热2 启控湿度",      0,   100,   "0.0~100.0 %RH"},
    {"heat2HStop",   HEAT2_H_STOP,  false, "加热2 停控湿度",      0,   100,   "0.0~100.0 %RH"},
    // 点表未给告警上限，烟雾取 1~2000 ppm（传感器量程量级，只防 0/超量程手误）
    {"smokeAlarm",   SMOKE_ALM,     true,  "烟雾告警值",          1,  2000,   "1~2000 ppm"},
    // 局放三类量纲不同（dBμV / dBmV / dBm），点表只给了默认值；用宽域只挡量纲错误
    {"aaAlarm",      AA_ALM,        true,  "超声波(AA)告警值",  -20,   120,   "-20~120 dBμV"},
    {"tevAlarm",     TEV_ALM,       true,  "暂态地电压(TEV)告警值", -20, 80,  "-20~80 dBmV"},
    {"uhfAlarm",     UHF_ALM,       true,  "特高频(UHF)告警值", -100,   30,   "-100~30 dBm"},
    // ★ 第二轮审计 K11（2026-12-12）：本字段 minV/maxV/rangeText 都是**点表 raw 口径**
    //   （0~1024，默认 500）。界面按物理量 mW/cm² 显示与录入（500 raw = 5.00 mW/cm²），
    //   换算走 info_parse.h 的 arclight::rawToMw / mwToRaw，参数页由 Input.srcScale 承担。
    //   rangeText 里必须同时写清两种口径，否则现场只看到 "0~1024" 会以为单位是 mW/cm²。
    {"fireAlarm",    FIRE_ALM,      true,  "火焰告警值",          0,  1024,   "0~1024 raw（= 0~10.24 mW/cm²，界面按 mW/cm² 显示）", SettingRangeOrigin::Board},
    {"sensor2Type",  SENSOR2_TYPE,  true,  "第二传感器类型",      0,     3,   "0~3（0不用/1弧光/2烟感/3机械特性）", SettingRangeOrigin::Board},
    {"backlight",    BACKLIGHT_SET, true,  "背光时间(分)",        0,    60,   "0~60 分钟（0=常亮）", SettingRangeOrigin::Board},
    {"adminCode",    ADMIN_CODE,    true,  "操作密码",            1,  9999,   "1~9999", SettingRangeOrigin::Board}
};

// --- 区块 2：设备信息区 0x0100~0x013B（只读） ---
// 一次整块读 51 字（0x0100~0x0132）。**轮询长度和回读窗口都必须用这个常量**：
// 原来轮询处写裸 51、回读处写 0x30（48），两边不一致 —— 末尾 3 个字（时钟
// 0x0130~0x0132）会被 readbackValue 判成"配置区"而恒返回 0，扩点表时必踩。
constexpr int INFO_WORDS       = 51;
constexpr int SW1_STATE        = 0x0100; // 开入直读 + .7 高压带电合成位
constexpr int ALARM1           = 0x0101; // .15故障 .14总告警 .13局放 .12弧光 .10烟感
constexpr int ALARM2           = 0x0102; // .15湿度2 .14温度2 .13湿度1 .12温度1；.0~.11 无线测温 12 点告警
constexpr int RELAY_STATE      = 0x0103; // .0加热1 .1加热2 .2排风 .3除湿 .4照明 .5告警 .6闭锁状态 .7闭锁动作
constexpr int LISTING_STATE    = 0x0104; // 0停电 1送电 2已接地 3禁止合闸有人操作 4未知
constexpr int EVENT_NUM        = 0x0105;
constexpr int PERIPH_STAT      = 0x0106; // .1无线测温 .2温湿度1 .3温湿度2 .4弧光 .5局放 .6烟感 .9触摸屏 .10语音 .11语音唤醒 .15人体感应
constexpr int TEMP1            = 0x0107; constexpr int HUM1 = 0x0108;
constexpr int TEMP2            = 0x0109; constexpr int HUM2 = 0x010A;
constexpr int T_A1             = 0x010B; // 12 点无线测温起点（A1,B1,C1,A2,B2,C2,A3,B3,C3,A4,B4,C4）
constexpr int AA_NUM           = 0x0117; constexpr int AA_AMP = 0x0118;
constexpr int AA_MEAN          = 0x0119; constexpr int AA_ALARM = 0x011A;
constexpr int TEV_NUM          = 0x011B; constexpr int TEV_AMP = 0x011C;
constexpr int TEV_MEAN         = 0x011D; constexpr int TEV_ALARM = 0x011E;
constexpr int UHF_NUM          = 0x011F; constexpr int UHF_AMP = 0x0120;
constexpr int UHF_MEAN         = 0x0121; constexpr int UHF_ALARM = 0x0122;
constexpr int FIRE_U           = 0x0123; // 弧光电压 0~1024，÷100 = mW/cm²
constexpr int SMOKE_NUM        = 0x0124; // 烟雾浓度 ppm
constexpr int WT_STATE         = 0x0125; // 12 点在线位
constexpr int DATA_FLAG        = 0x0126;
constexpr int DISP_CTRL1       = 0x0127; // 主板→屏 页面跳转控制
constexpr int DISP_CTRL2       = 0x0128; // 视频画面切换
constexpr int NOW_YEAR         = 0x012D; // 主板实时时钟（DS1302）
// --- 区块 3/4：记录区 ---
constexpr int EVENT_TOTAL      = 161;    // 0x0200 区总字数（单帧上限 125，必须拆两帧读）
constexpr int EVENT_BASE       = 0x0200; // 161 字，20 条 ×8 字 + 末字有效条数
constexpr int OP_TOTAL         = 141;    // 0x0D00 区总字数
constexpr int OP_BASE          = 0x0D00; // 141 字，20 条 ×7 字 + 末字有效条数

// --- 控制线圈（功能码 0x05） ---
// ★ 第二轮审计 K01（2026-12-12）：线圈号 → 0x0103 继电器状态字的位号。
//   两边的顺序**不是**一回事：
//     线圈 1..5   = 加热1 / 加热2 / 排风 / 除湿 / 照明
//     0x0103 位序 = bit0加热1 / bit1加热2 / bit2排风 / bit3除湿 / bit4照明
//   除湿和排风在对侧是交换的。原实现直接拿 setManualOutput 的 idx 当回读位号，
//   于是 idx2 除湿去等 bit2（排风）、idx3 排风去等 bit3（除湿）：本路真的成功
//   会报"未生效"，而另一路本来就开着时又会立刻误报"已生效"，界面与审计
//   双双失据。这里显式给映射，禁止再复用 idx 或 coils[] 的下标。
//   下标 = setManualOutput 的 idx：0加热1 1加热2 2除湿 3排风 4照明
inline constexpr int kRelayRbBit[5] = { 0, 1, 3, 2, 4 };
constexpr int COIL_HEAT1       = 1;
constexpr int COIL_HEAT2       = 2;
constexpr int COIL_FAN         = 3;
constexpr int COIL_DEHUM       = 4;
constexpr int COIL_LIGHT       = 5;
constexpr int COIL_RESET       = 7;      // 装置复归
constexpr int COIL_CLR_EVENT   = 8;      // 清除事件记录
constexpr int COIL_CLR_OP      = 9;      // 清除操作记录
constexpr int COIL_SELFCHECK   = 11;     // 带电检测自检（验电）
constexpr int COIL_NOCLOSE     = 13;     // 禁止合闸 投入/解除
constexpr int COIL_LISTING     = 14;     // 挂牌 / 摘牌
// ★ R2-A-24：逐点白名单与参数批量边界（单一来源）。
//   原 CFG_FIRST/LAST_WRITABLE 区间已删除：0x001A/0x001B 未定义、
//   0x0000/0x0001 无当前屏侧写入口，不能再被"配置区"三个字一并放行。
inline bool isWritableRegister(int addr)
{
    for (const auto& r : kSettingRegs)
        if (r.reg == addr && r.reg != MODULE_ADDR) return true; // 模块地址只读，元数据不等于写入口
    switch (addr) {
    // 对时 0x000D~0x0012
    case SET_YEAR: case SET_MONTH: case SET_DAY:
    case SET_HOUR: case SET_MINUTE: case SET_SECOND:
    // 自动模式、语音位域、控制界面开关
    case MODE_SET: case VOICE_CTRL: case CTRL_IF_SW:
    // 12 点地址配对（逐字列举，禁止用 + idx*2 扩大白名单）
    case WIRELESS_A1_H:     case WIRELESS_A1_H + 1:
    case WIRELESS_A1_H + 2: case WIRELESS_A1_H + 3:
    case WIRELESS_A1_H + 4: case WIRELESS_A1_H + 5:
    case WIRELESS_A1_H + 6: case WIRELESS_A1_H + 7:
    case WIRELESS_A1_H + 8: case WIRELESS_A1_H + 9:
    case WIRELESS_A1_H + 10: case WIRELESS_A1_H + 11:
    case WIRELESS_A1_H + 12: case WIRELESS_A1_H + 13:
    case WIRELESS_A1_H + 14: case WIRELESS_A1_H + 15:
    case WIRELESS_A1_H + 16: case WIRELESS_A1_H + 17:
    case WIRELESS_A1_H + 18: case WIRELESS_A1_H + 19:
    case WIRELESS_A1_H + 20: case WIRELESS_A1_H + 21:
    case WIRELESS_A1_H + 22: case WIRELESS_A1_H + 23:
        return true;
    default:
        return false;
    }
}

// 批量入口只接受通用参数映射；time/mode/control/voice/pair 由各自 C++ 槽构造。
// 通用参数同时受 kSettingRegs 的 raw 合法域约束，不允许 QML 用任意 raw 绕过。
inline constexpr int kMaxParamBatchItems = 32;

enum class ParamItemError {
    None, NotMap, BadCount, BadAddress, BadValue, Duplicate, Skipped
};

inline ParamItemError validateParamItem(const QVariantMap& m, bool allowSkip = false)
{
    bool addrOk = false;
    const int addr = m.value(QStringLiteral("addr")).toInt(&addrOk);
    if (!addrOk || addr < 0 || addr > 0xFFFF) return ParamItemError::BadAddress;
    bool valOk = false;
    const int val = m.value(QStringLiteral("val")).toInt(&valOk);
    if (!valOk || val < 0 || val > 0xFFFF) return ParamItemError::BadValue;
    const QString skip = m.value(QStringLiteral("skip")).toString();
    if (!skip.isEmpty()) return allowSkip ? ParamItemError::None : ParamItemError::Skipped;
    // ★ 审计修复 A2：参数批量只接受真正可写的寄存器。
    //   模块地址（0x0000）在 kSettingRegs 里只是只读元数据，不在写白名单内；
    //   以前校验只看元数据表 → 放行，组帧下发后才被 doWrite 白名单拦下。
    if (!isWritableRegister(addr)) return ParamItemError::BadAddress;

    for (const auto& r : kSettingRegs) {
        if (r.reg != addr) continue;
        // ★ 2026-12-15：配置区按 16 位有符号语义下发/回读（uhfAlarm -100~30、
        //   aaAlarm/tevAlarm 下限为负）。qint16 以 0xFFFF→-1 还原补码，
        //   历史实现把 65506 当正数比 maxV=30 → 整批合法参数被误判 BadValue。
        //   非整型项点表口径为 ÷10（如 600 → 60.0℃）。
        const double raw = r.isInt ? double(qint16(quint16(val))) : double(qint16(quint16(val))) / 10.0;
        if (raw < r.minV || raw > r.maxV) return ParamItemError::BadValue;
        return ParamItemError::None;
    }
    return ParamItemError::BadAddress;
}

inline ParamItemError validateParamBatch(const QVariantList& items, bool allowSkip = false)
{
    if (items.size() > kMaxParamBatchItems) return ParamItemError::BadCount;
    QSet<int> seen;
    for (const QVariant& v : items) {
        if (v.type() != QVariant::Map) return ParamItemError::NotMap;
        const QVariantMap m = v.toMap();
        const ParamItemError e = validateParamItem(m, allowSkip);
        if (e != ParamItemError::None) return e;
        if (!m.value(QStringLiteral("skip")).toString().isEmpty()) continue;
        const int addr = m.value(QStringLiteral("addr")).toInt();
        if (seen.contains(addr)) return ParamItemError::Duplicate;
        seen.insert(addr);
    }
    return ParamItemError::None;
}

inline const char* paramItemErrorText(ParamItemError e)
{
    switch (e) {
    case ParamItemError::None:       return "";
    case ParamItemError::NotMap:     return "每一项必须是地址/值映射";
    case ParamItemError::BadCount:   return "参数批次超过 32 项上限";
    case ParamItemError::BadAddress: return "地址不在逐点可写白名单";
    case ParamItemError::BadValue:   return "数值不在该参数合法域";
    case ParamItemError::Duplicate:  return "批次内寄存器地址重复";
    case ParamItemError::Skipped:    return "参数批次入口不允许 skip 项";
    }
    return "参数批次非法";
}

} // namespace PT

// --- 无线测温 12 点的固定命名（4 组 × 3 相，见点表 0x010B~0x0116 / 0x001E~0x0035） ---
// inline constexpr：头文件里放数组，多个 .cpp 包含只保留一份（C++17）。
inline constexpr const char* kPointNames[12] = {
    "上触臂 A", "上触臂 B", "上触臂 C",
    "下触臂 A", "下触臂 B", "下触臂 C",
    "母线 A",   "母线 B",   "母线 C",
    "电缆出线 A", "电缆出线 B", "电缆出线 C"
};
inline constexpr const char* kPointTags[12] = {
    "A1","B1","C1","A2","B2","C2","A3","B3","C3","A4","B4","C4"
};
inline constexpr const char* kPhases[12] = {
    "A","B","C","A","B","C","A","B","C","A","B","C"
};
