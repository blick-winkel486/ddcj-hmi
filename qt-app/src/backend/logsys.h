#pragma once
// ============================================================
// 统一日志出口（时间戳 / 级别 / 模块 / 落盘 / 滚动）
// ------------------------------------------------------------
// 为什么单独抽一层：
//   ① 现场"三个月前那一刻发生了什么"只能靠日志。原先只走 stdout → journald，
//      journald 一旦没配持久化，重启即全丢，复盘无从下手。
//   ② 165 处 qInfo/qWarning 各自手写 "[通信]" "[下发]" 前缀 —— 重名（"自检" 与
//      "运行自检"、"帽子框" 与 "帽子诊断"）、没有级别、没有时间戳，事后只能人眼比对。
//
// 做法：**一处调用点都不改**。在全局消息处理器里统一加时间戳/级别，并把消息开头
//   已有的 "[xxx]" 认成模块名；认不到就退回 Qt 的分类名（QML 的 console.log 是 "qml"）。
// 这样既拿到了结构化格式，又不用去动 165 处 qInfo —— 动它们才是真正的风险。
// ============================================================

#include <QString>
#include <QStringList>

namespace LogSys {

// 安装全局消息处理器。logDir 为空 = <程序目录>/data/log
// 幂等：重复调用只生效一次（测试里会 repeated 调）。
void install(const QString& logDir = QString());

// 同步落盘：等写线程把当前队列全部写完并 flush 到盘上（上限 3s，超时只告警不阻塞）。
// ★ 2026-12-09 / 审计 G-105：写盘改为异步队列后，Fatal 与退出路径需要它保证末尾几行不丢。
void flush();

// 退出收尾：flush 剩余队列 → 停写线程 → 关文件；幂等。
// ★ G-105：install() 已用 atexit 注册一次；显式调用只用于测试或提前收尾。
void shutdown();

// 当前日志文件绝对路径（未安装 / 无法落盘时为空）
QString currentFile();
QString currentDir();

// 启动快照：版本、构建、系统、关键目录可写性、关键环境变量（RTSP 密码打码）。
// 目的：出事时第一屏就能确认"当时跑的是哪一版、连的是哪台设备、盘是不是可写"。
void logStartupSnapshot();

// ★ 2026-12-09 / 审计 G-029：URL 凭据脱敏（纯函数，线程安全）。
//   把文本中任意 `scheme://user:pass@host` 的 userinfo 换成 `***@`，
//   保留 scheme 与 host/path（排查"连的是哪台 IPC"仍可看）；
//   无 "://" / 无 "@" 原样返回；文本里出现多处 URL 时循环处理。
//   全局消息处理器已对整行调用它 —— 普通日志不用再手动打码。
QString sanitizeUrl(const QString& text);

// ★ 2026-12-10：QML 加载期错误（组件不可用 / 类型赋值失败 / 重复属性）计数与样本。
//   Qt 只把它们当 qWarning 打进日志，没人会来看 —— 但它们意味着某个页面或组件整体
//   没加载出来（TrendStrip 重复属性那次，局放/弧光/烟感三页趋势卡全是空的）。
//   启动自检与「运行自检」页据此升格成显式故障。样本最多留 8 条。
int qmlLoadErrorCount();
QStringList qmlLoadErrorSamples();

// 回放样本原文时临时关闭计数：样本本身就含特征串，再过一遍 handler 会自激
// （「运行自检」页的 note 就是原文）。
void setQmlErrorMute(bool on);

} // namespace LogSys
