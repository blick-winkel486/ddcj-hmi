#pragma once
// ============================================================
// 操作轨迹（一次高风险操作的全链留痕）
// ------------------------------------------------------------
// 与审计库的分工：
//   审计库（AuditLog）  记**终态**：谁、在什么时间、对哪个目标、做了什么、成没成。
//                       一条操作一条记录，用于事后追责与导出。
//   操作轨迹（本模块）  记**过程**：这次操作经过哪几段、每段耗时多少、卡在哪一段。
//                       用于"按一次按钮没反应/半天才生效"这类故障的定位。
//
// 为什么需要它：下发闭环本身有回执，但回执散在日志里，没有按"一次操作"串起来。
//   现场问"我 10 点 03 分按的那个挂牌到底怎么了"，只能人肉在几千行里翻。
//
// 串接方式：process 内单线程，用一条"当前轨迹"承接各阶段的 stage() 调用；
//   操作由谁发起（认证 / 参数保存 / 对时）都是同一套阶段名，事后格式统一。
// 收尾：由 AppCore 的 1 秒定时器调 idleTick()，空闲超过 kIdleMs 就落一条汇总。
//   —— 下发是异步的（回执 1.5s、回读 3.5s），不能在发起处就 end()。
// ============================================================

#include <QString>
#include <QVariantList>

namespace OpTrace {

// 开一条轨迹。返回轨迹号，实为三段：OP-<MMdd-HHmmss>-<NN>
//   <MMdd-HHmmss> = 月日-时分秒，<NN> = 进程内序号（g_seq % 100 的两位补零，00~99 循环）。
//   示例：OP-1210-100744-07。
//   （2026-12-09/G-207 更正：原"四段式"说法与实现不符，按 optrace.cpp 的
//    "OP-%1-%2"（%1=MMdd-HHmmss、%2=两位序号）如实描述。）
// 已有未收尾的轨迹会先按"被新操作打断"收掉，不会丢；结果显式为
// interrupted/未收尾、ok=false，绝不能把"没有失败阶段"误标成成功。
QString begin(const QString& action, const QString& auth = QString());

// 追加一个阶段。没有打开的轨迹时自动开一条（动作名取 phase），
// 这样"没用认证、直接下发的参数保存"也有轨迹。
// ok=false 的阶段会标成失败，汇总时取最坏。
void stage(const QString& phase, const QString& detail, bool ok = true);

// 主动收尾（一般不用：绝大多数由 idleTick 自动收）
void end(bool ok, const QString& summary = QString());

// 由 1 秒定时器驱动：当前轨迹空闲超过阈值就收尾并落汇总
void idleTick();

// 清空内存里所有轨迹（含正在进行的）。给"清空审计库"用：
//   审计库清了、页面上「最近操作轨迹」还挂着一堆旧条目，看起来像没清干净。
//   ★ 只清内存，不动 run.log（日志是只追加的取证流，不随界面清空）。
void clear();

bool    active();
QString currentId();

// 最近轨迹（新的在前）。正在进行的排最前且 open=true，
// 其余 open=false 并按收尾时间倒序；n 为总条数上限。
// 每条额外带 interrupted/result：被新 begin 打断时为 interrupted=true、result="未收尾"，
// ok=false；旧版 UI 仅看 ok=false 会显示"失败"，读取 result 的 UI 应优先显示"未收尾"。
QVariantList recent(int n = 20);

} // namespace OpTrace
