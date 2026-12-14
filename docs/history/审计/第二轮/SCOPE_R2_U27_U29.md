# SCOPE · R2-U-27 / R2-U-29

> 审计：第二轮；日期：2026-12-12。
> 执行约束：只改下列文件；不运行测试/构建/页面；不执行 git 写操作。

## 修改文件（9）

1. `qt-app/src/qml/pages/PrimaryDiagram.qml`
   - 删除硬编码“10 kV”，无权威电压等级配置源时仅显示“Ⅰ段母线”。
2. `qt-app/src/qml/pages/MechChar.qml`（经 lead 明确追加授权，仅 U27 相关 hunk）
   - 电流图例 `Theme.surface2` → `Theme.primary`，与电流曲线同色。
   - “累计分合” → “本机保留记录”，不把有限缓存条数当终身累计。
3. `qt-app/src/qml/components/CameraPreview.qml`
   - 状态条硬编码 RGBA → `Theme.mediaBg` 同源色 + 0.82 透明度；不新增 Theme 文件。
4. `qt-app/src/qml/components/BoundSelect.qml`
   - 记录实际 `connectedSource/connectedSignal`。
   - `source` 或 `notifySignal` 在 Ready 后变化时先解旧连接、重读初值并连接新信号；销毁时断开实际连接。
5. `qt-app/src/qml/components/BoundToggle.qml`
   - 与 BoundSelect 相同的动态重连/断连处理。
6. `qt-app/src/qml/components/PageBase.qml`
   - 监听 `base.height` 与 `base.fillHeight` 变化，重新执行命令式 `col.applyFill()`；保留避免 `height ↔ implicitHeight` 绑定环的写法。
7. `qt-app/src/qml/pages/EventBoardRecordsCard.qml`
   - 删除未赋值 `msg` 属性及依赖它的不可见提示 Label。
8. `qt-app/src/qml/pages/RecordPlayback.qml`
   - **只读核对，未修改**：当前通过 `playbackDlg.frames/frameCount/stepSec/succeeded` 消费共享组件；共享组件 `RecordPreviewDialog.acceptResult(name, data)` 的局部入参最终执行 `payload = data`（第 87 行）。未回退 agent-13 的改动。
9. `docs/history/审计/第二轮/05_UI与用户体验.md`
   - U27/U29 追加静态修复状态、保留未覆盖范围；映射表回填，不把部分修复标成整条关闭。
10. `docs/history/审计/第二轮/07_独立复核与需求覆盖矩阵.md`
    - “零、修复轮次补记”追加 U27/U29 状态；实际修复进度表追加两行，保留标题编辑/顶栏、acceptTimer、对象树递归查找等待项。

> 注：上表第 8 项为核对记录，实际写入文件共 9 个（含 lead 追加授权的 MechChar）。

## 明确不在本包、未修改

- `pages/ParamSettings.qml`：状态标题编辑保留，待主包移除无效编辑或接入真实消费者。
- `main.qml`：状态标题顶栏接入未做。
- `FaceAuthDialog.qml`：`acceptTimer` 未删，留主包。
- `components/DialogCard.qml`：对象树递归查找未改，留主包。
- `Theme` 定义文件：按 lead 指示不新增/不修改；状态条复用 `Theme.mediaBg`。

## 验证边界

仅做精确 edit 与静态引用核对：`PrimaryDiagram` 不再含“10 kV Ⅰ段母线”，`MechChar` 不再含“累计分合”，`EventBoardRecordsCard` 不再含 `recCard.msg`，`RecordPlayback` 无旧 `.data` 消费。未运行测试、构建、页面或真机；未执行任何 git 写操作。


## 最终补记（2026-12-12）

状态标题已绑定 main.qml 顶栏；acceptTimer 已删除；参数输入使用显式注册表，DialogCard 支持 focusTarget。相关提交：9adf62c、3baac0e、ac6f7f6。最终页面遍历 36 PNG、QML 错误 0、MISMATCH 0。
