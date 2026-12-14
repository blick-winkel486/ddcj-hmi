# T3 审计报告：AI 视觉与人脸层

- **审计范围**：`qt-app/src/backend/` 下 `aivision.*`、`inference_manager.*`、`face_service.*`、`facestore.*`、`aicameraview.*`，并核实了上下游装配（`app_core.cpp`、`subsystem_model.*`、`main.cpp`）与 QML 调用方（`FaceAuthDialog.qml`、`FaceLibrary.qml`、`CameraPreview.qml`、`videoview.*` 登记表）。
- **审计方式**：全量逐文件人工通读（aivision.cpp 1122 行 / inference_manager.cpp 240 行 / face_service.cpp 336 行 / facestore.cpp 256 行 / aicameraview.cpp 108 行 + 全部头文件与 QML），只读不改。
- **优先级口径**：P0 交付阻断 / P1 重要 / P2 改进 / P3 建议。
- **总体结论**：这一层的**工程纪律明显高于常规水平**——每线程常驻 RKNN ctx、推理后台线程化、SQLite 单线程归属、"失败如实标注不造假数"等设计都有真实踩坑记录支撑；`rknn_outputs_get/release` 的释放路径逐分支核对**无泄漏**。但存在 **7 项 P1**：集中在"删除人脸的一致性缺口""预热进程无自愈""持锁等进程阻塞主线程""ctx 失败永不重试""镜像关键点交换疑似数学错误""AI 层零单测"。真板切到 `/dev/video0` 后还有一批文案/配置语义失配（T3-13/14/38）。

---

## 一、P1 级发现（重要）

### T3-01 删除人脸后界面列表不刷新（数据与显示脱节）
- **维度**：功能 / 架构
- **优先级**：P1
- **位置**：`FaceLibrary.qml:22`（`property var faces: AppCore.subsys.faceLib`）、`FaceLibrary.qml:88`（`onClicked: AppCore.subsys.removeFace(modelData.id)`）、`subsystem_model.h:63`（`QVariantList faceLib() const;` 为普通方法，非 `Q_PROPERTY`+NOTIFY）、`face_service.cpp:148-155`
- **问题描述**：`faceLib()` 没有 Q_PROPERTY/NOTIFY 包装，QML 侧用 `property var faces: ...` 中转——这种写法只在组件创建时求值一次。删除人员后后端 `load()` 会 `emit changed()` → `SubsystemModel::faceChanged`，但 FaceLibrary.qml **没有任何 Connections 监听 faceChanged**，`faces` 不会重新拉取。结果是：点"删除"后**界面上被删的人仍在列表里**，必须手动点"刷新"或重进页面。录入路径靠 211 行手动 `loadFaceLib()` 兜底，删除路径没有兜底。屏侧序号 id（load 里 `i+1` 生成）与界面持有的旧列表继续错位，**再点一次"删除"可能删错人**（旧列表第 N 项对应新库里的另一个人）。
- **优化方向**：① `faceLib` 升级为 `Q_PROPERTY(... NOTIFY faceChanged)`；② 或在 FaceLibrary.qml 加 `Connections { onFaceChanged: faces = AppCore.subsys.faceLib }`；③ 同时把屏侧序号改为库内真实 id 透传，消除"序号↔姓名"这层易漂移的间接映射。
- **预期收益**：删除即刷新，消除"删错人"的操作风险（人脸库直接关联高危操作授权名单）。

### T3-02 删除人脸只删库记录，照片目录永久残留（db/jpg 一致性破坏）
- **维度**：功能 / 真机适配
- **优先级**：P1
- **位置**：`face_service.cpp:153`（注释明说"目录 data/face/<name>/ 由调用方删（照片不在库里）"）、`FaceLibrary.qml:84-89`（调用方实际只调 `removeFace`，**没有任何删目录代码**）、`facestore.cpp:148-156`（`removePerson` 只执行 `DELETE FROM people`，靠 CASCADE 删 faces 行）
- **问题描述**：删除人员后 `data/face/<姓名>/enroll_*.jpg` 永久残留：① 已删除人员的照片持续留在板子上（隐私/审计残留，还会出现在"文件管理"页可被导出）；② 之后**同名重新录入**时新照片写进同一个旧目录，`enroll_<时间戳>.jpg` 不断叠加，目录体积只增不减；③ 若照片目录被人工删除而库记录还在（或反之），`photo_path` 成为死链。注释声称的"调用方负责删"这一契约**没有任何一端实现**。
- **优化方向**：在 `FaceService::removeFace` 内（删库成功后）同步删除 `data/face/<姓名>/` 目录，或把目录清理收进 FaceStore::removePerson 的调用约定里并真正落地；删除失败（目录非空/只读）时给出明确回执。
- **预期收益**：库与照片目录始终一致，删除操作真正"删干净"，消除隐私残留与磁盘慢性膨胀。

### T3-03 startWarm/stopWarm 持全局锁同步等待进程启停，主线程可被阻塞数秒
- **维度**：代码质量（线程安全）/ 性能
- **优先级**：P1
- **位置**：`aivision.cpp:194-252`（`startWarm`：`QMutexLocker lk(&g_stateMx)` 覆盖全程，245 行 `waitForStarted(3000)`）、`aivision.cpp:254-268`（`stopWarm`：持锁 `kill()` + `waitForFinished(800)`）
- **问题描述**：`g_stateMx` 是所有取帧路径（`grabFrame`/`hasReusableFrame`/`warmRunning`）都要拿的锁。而 `startWarm` 在**持锁状态下**等 gst 子进程启动（最长 3 秒），`stopWarm` 持锁等进程退出（0.8 秒+）。这两个函数由 QML 弹层 `onOpened`/`onClosed` 在**主线程**调用（FaceAuthDialog.qml:50/53、FaceLibrary.qml:138/140）——等价于在主线程同步等待外部进程。这正是本项目 2026-11-02"AI 不许阻塞主线程"教训（AI 掐灭 Modbus 轮询）的同型隐患：授权弹层开/关瞬间，若 eMMC 慢/低温下 gst 启动拉长，事件循环被按住，Modbus 接收通知与超时定时器全部延迟。同窗口内任何线程调 `grabFrame`（取景 tick、认领线程）也会在锁上排队。
- **优化方向**：把"进程启停等待"移出临界区——锁内只做状态判定与指针交换，`QProcess` 的 start/kill 改异步（`start()` 后靠 `started`/`errorOccurred` 信号置位），或至少把 `waitForStarted` 的等待放到锁外并用原子状态收尾；`stopWarm` 同理。附带说明：`warmFrameFor`（286-297 行）特意演示了"锁内只拷目录、解码放锁外"的正确写法，这两个函数应当对齐。
- **预期收益**：弹层开/关期间主线程事件循环零阻塞，Modbus 轮询不受 AI 生命周期动作牵连；后台取帧不再被主线程的锁等待拖住。

### T3-04 RKNN ctx 初始化失败后"永不重试"，一次瞬时故障 = 整个进程周期 AI 不可用
- **维度**：真机适配（NPU 驱动异常恢复）
- **优先级**：P1
- **位置**：`aivision.cpp:44-45`（`DDCJ_THREAD_CTX` 宏内 `if (!s.tried) { s.tried = true; ... }`，注释明说"失败不重试（tried 挡住）"）、`aivision.cpp:411-438 / 460-482 / 978-1001`（`ensureModel`/`ensureHelmet`/`ensureSface` 同样 `static tried` 一次性判定）
- **问题描述**：ctx 探测失败（模型文件被临时占用、NPU 驱动加载时序未就绪、`/root/models` 挂载慢等瞬时原因）后，**该线程生命周期内永不重试**；`ensure*` 的进程级 `static tried` 同理。应用是 systemd 常驻服务（Restart=always 只在进程退出时救），所以一次启动期瞬态失败 = AI/刷脸授权**永久降级到密码兜底**，直到人工重启服务。自检页 `lastRunAgeSec`（inference_manager.cpp:235-240）能发现"不出结果"，但没有任何自愈路径。对交付后的现场（无人值守开关柜）而言，这属于"可检测但不可恢复"的设计缺口。
- **优化方向**：给 `tried/ok` 加"失败后 N 分钟允许重试"的退避（记时间戳而非布尔），或在自检发现"引擎未就绪"时提供一键重载；`ensure*` 至少在模型文件重新出现（`QFile::exists` 转真）时重新探测。
- **预期收益**：瞬态 NPU/文件系统故障自愈，减少现场"刷脸突然全员失效"的上门重启需求。

### T3-05 预热流（g_warm 子进程）无健康监控、无自愈，死亡后授权退化为 8 秒级冷抓循环
- **维度**：真机适配（摄像头热插拔/被占用/断流恢复）
- **优先级**：P1
- **位置**：`aivision.cpp:184-268`（`g_warm` 全生命周期：无 `errorOccurred`/`finished` 信号连接，无周期巡检）、`aivision.cpp:279`（`readLatestJpg` 3 秒新鲜度判定）、`FaceAuthDialog.qml:50`（`warmStart` 仅在弹层 `onOpened` 调一次）、`aivision.cpp:118-166`（`captureViaGst` 失败探测最坏 8 秒）
- **问题描述**：预热管线死了（v4l2src 设备被占、摄像头被拔、gst 崩溃）后完全静默：`warmFrameFor` 只在下次取帧时发现 `NotRunning` 而 fallthrough——MIPI 源下落到 `captureViaGst` 冷抓（每次起进程+8 秒探测）；IPC 源下无预览实例同样冷抓。弹层期间**没有任何代码重启预热**（`warmStart` 只在 onOpened 调用），于是 600ms 的识别循环实际变成"每 ~8 秒一次冷抓尝试"，用户看到的是无限"取不到画面"。帧过旧（>3 秒）同样只返回空，无降级提示、无恢复动作。低温下 sensor 出图慢、首帧迟迟不落盘时，表现相同且无反馈。
- **优化方向**：① 给 `g_warm` 连 `errorOccurred/finished` 信号，异常退出即打日志并（带退避地）自动重启；② 弹层存续期间周期性健康检查（进程活着 + 目录里有新鲜帧），异常时把状态透给 QML（"摄像头无画面，请检查接线"而不是"请正对摄像头"）；③ `captureViaGst` 对"设备不存在/忙"给出快速失败（监听 stderr 的 not-negotiated/device-or-resource-busy，而非干等 8 秒）。
- **预期收益**：摄像头插拔/占用/低温场景从"静默死循环"变成"秒级发现 + 自动恢复 + 明确提示"，现场排障方向不再误导。

### T3-06 AI/人脸层单元测试覆盖为 0
- **维度**：可测试性 / 代码质量
- **优先级**：P1
- **位置**：`qt-app/tests/tst_pure.cpp`（82 项测试中没有任何一项涉及 aivision/face/inference；grep 无命中）
- **问题描述**：82 项单测全部落在 CRC/RTU 切帧/记录区/信息区，AI 视觉与人脸层 **0 覆盖**。而这一层恰恰存在大量**纯函数、完全可单测却没测**的逻辑：`estimateAffine2D`（6×6 高斯消元）、`warpAffineBgr`（逆矩阵最近邻采样）、`safeDirName`（路径穿越防护——安全相关！）、`FaceStore::cosine/match/loadAll（同名均值）/enroll`、YuNet/YOLOX 解码的坐标还原数学。其中 T3-07（关键点交换）、T3-11（均值模板）、T3-23（归一化契约）这类问题，一份 20 行的纯函数测试就能当场暴露。根因是 `AiVision` 全 static + 硬编码 `/root/models` + 全局状态（T3-24）， FaceStore 的模型路径也硬编码默认值——不依赖注入就测不了。
- **优化方向**：① 优先给 `safeDirName`、`estimateAffine2D`、`FaceStore`（dbPath 可传参，天然可测）补单测；② 把对齐几何、解码数学抽成无 Qt 依赖的纯函数放入可测单元；③ `DDCJ_THREAD_CTX` 逻辑改普通函数后配合假 ctx 接口测生命周期。
- **预期收益**：识别链路的数学正确性从"靠 PC 脚本口头对齐"变成"每次构建回归验证"，防止后续改动静默破坏对齐/解码。

### T3-07 embedFace 的镜像关键点交换疑似数学错误（鼻尖↔左嘴角互换）
- **维度**：功能（识别链路正确性）
- **优先级**：P1（触发条件受限，但触发即刷脸全废）
- **位置**：`aivision.cpp:1015-1018`（`if (src[0].x() > src[1].x()) { std::swap(src[0], src[1]); std::swap(src[2], src[4]); }`）
- **问题描述**：YuNet 五点序为〔右眼, 左眼, 鼻尖, 右嘴角, 左嘴角〕。图像**水平镜像**时正确的交换是 [0↔1]（双眼）和 **[3↔4]**（左右嘴角），**鼻尖 [2] 保持不动**。代码却交换了 `src[2]`（鼻尖）与 `src[4]`（左嘴角）——对齐目标点随之错位（鼻尖被仿射到左嘴角参考位置、右嘴角对着镜像后位置），对齐图结构性扭曲，SFace 相似度会整体塌掉。另外**注释与条件也矛盾**：注释写"右眼在左眼**左边**时交换"，代码条件 `src[0].x() > src[1].x()` 是右眼在**右边**。当前路径（180° 旋转预修正）不触发该分支，所以板测"认出 0.62"掩盖了它；一旦 MIPI sensor 驱动配置了水平翻转（GC2053 有镜像寄存器），刷脸将全员失败且极难排查。
- **优化方向**：① 核对 PC 端 `yunet_decode.py` 的 align 是否同样写错——若 PC 脚本同错则"数值验证一致"本身就带着这个错；② 修正为 [0↔1]+[3↔4]；③ 用镜像测试图（T3-06 的单测）验证交换后相似度不塌。
- **预期收益**：消除镜像传感器场景下的整链路失效地雷，注释与实现对齐。

---

## 二、P2 级发现（改进）

### T3-08 两处头文件的线程纪律注释与实现严重过时（"每帧 rknn_init/destroy"）
- **维度**：架构 / 代码质量
- **优先级**：P2
- **位置**：`inference_manager.h:33-36`（"AiVision::detectFaces / detectHelmet 每次调用自己 rknn_init + rknn_destroy，不共享 context"）、`face_service.h:11-13`（同样表述）
- **问题描述**：实现早已改为**每线程常驻 thread_local ctx**（aivision.cpp:25-48 有完整说明，README §4.4 也以常驻 ctx 为实测口径），但两个头文件的"设计前提"注释仍描述旧机制。后续维护者若信了注释（比如"既然每帧 init，那我可以在任意线程随便调"或反向"绝不能常驻"），会做出破坏现状的改动。这是本项目 AGENTS.md"纠正要留痕"纪律未贯穿到注释层的案例。
- **优化方向**：同步两处头文件注释为"每线程常驻 ctx + thread_local 析构"现状，并注明权威出处。
- **预期收益**：消除文档级误导，降低接手者按旧注释改动引发真实 bug 的概率。

### T3-09 estimateAffine2D 实现的是 6 参全仿射，注释却声称等价 estimateAffinePartial2D（相似变换）
- **维度**：功能（对齐质量）
- **优先级**：P2
- **位置**：`aivision.cpp:895-934`（实现解 6 参正规方程）、`aivision.cpp:897`（注释"等价 cv2.estimateAffinePartial2D 无 LMEDS 的普通最小二乘"）
- **问题描述**：`estimateAffinePartial2D` 求的是 4 自由度**相似变换**（旋转/缩放/平移，Umeyama 闭式解），对非正脸有天然约束（不会把脸"扭"变形）；本实现解的是 6 自由度全仿射——侧脸/大表情时会把五官**剪切扭曲**到模板位置，SFace 特征失真，1:N 分数下降。注释与实现不等价，而下游阈值 0.363 是按 OpenCV 标准管线（相似变换）标定的默认值。板上实测"0.62"能工作，但容错余量被吃掉多少未知。
- **优化方向**：① 对照 PC 端 `yunet_decode.py` 的 align 实际用的是哪种（若 PC 用 `estimateAffinePartial2D` 则板上实现已偏离验证口径）；② 换相似变换闭式解，或至少用侧脸样本 A/B 比对两种变换下的相似度分布再决策。
- **预期收益**：侧脸/表情场景识别率提升、误拒率下降，且对齐口径与 PC 验证、阈值标定真正一致。

### T3-10 FaceStore::enroll 无事务，people/faces 两表可产生孤儿记录
- **维度**：功能（库一致性）
- **优先级**：P2
- **位置**：`facestore.cpp:110-146`（先 INSERT people 拿 pid，再 INSERT faces；两步之间无 `transaction()`/`commit()`）
- **问题描述**：people 插入成功后 faces 插入失败（磁盘满、约束冲突）会留下**无脸的 person**；`loadAll()` 用 JOIN faces，该人不会出现在界面列表与比对候选里，但 `personCount()`（COUNT people）会计它——`info()` 显示"3 人"而界面只有 2 人，且该姓名被 UNIQUE 占用后，下次录入同名会命中孤儿行、faceCount 语义混乱。断电窗口（WAL 只保护单语句）同样可造成。
- **优化方向**：enroll 包 `QSqlDatabase::transaction()` … `commit()`，任一步失败整体回滚；顺带在 open() 后对存量库做一次"无脸 person"清理或计数口径统一（以 JOIN 计人数）。
- **预期收益**：录入原子性 + 人数口径唯一，杜绝"界面 2 人、自检 3 人"这类现场无法解释的状态。

### T3-11 同名多脸"平均后归一化"的合并策略削弱区分度
- **维度**：功能（1:N 比对算法）
- **优先级**：P2
- **位置**：`facestore.cpp:168-190`（loadAll：同名 embedding 逐维相加再归一化）、`facestore.cpp:46-48`（注释"同名多张脸取平均"）
- **问题描述**：把不同姿态/光照的多张脸 embedding 求均值，得到的是"折中模板"——它与本人任一张实际照的相似度通常**低于**两张单照各自的最高相似度（均值向量的模长被姿态差异稀释），也拉大与他人的距离，等价于同时抬高 FAR 与 FRR。多模板比对的通行做法是存多向量、match 取 max。当前 faceCount>1 的人越多，该效应越明显，而阈值 0.363 是单照口径标定的。
- **优化方向**：Person 保留向量列表，match 时取逐人 max；或至少把"均值模板"与"多模板 max"用已录库做一次 A/B（同阈值下的命中/误命中计数）再定夺。
- **预期收益**：多张录入真正提升（而非稀释）识别率，阈值语义与标定口径对齐。

### T3-12 detectFaces 运行时推理失败静默返回空，"推理故障"被吞成"画面里没人"
- **维度**：功能（可诊断性）
- **优先级**：P2
- **位置**：`aivision.cpp:783-784`（`rknn_inputs_set`/`rknn_run` 失败直接 `return out`，无日志、不写 lastError）、`aivision.cpp:789-791`（outputs_get 失败同）
- **问题描述**：helmet 路径专门修过这个坑（inference_manager.cpp:189-198 注明"模型在、init 过不去时必须说清楚，否则排查方向完全相反"），但人脸路径的**运行期失败**（init 成功、run 失败——NPU 运行中异常、内存不足）仍是静默空列表：界面显示"0 张脸"、认领线程报 `no_face`"画面里没检测到人脸"。自检的 `lastRunAgeSec` 只看时间不算成败，无法区分。这是 README 自己总结的"AI 最典型故障形态"的盲区残留。
- **优化方向**：失败分支统一走 `setAiErrLocked` + 一次 qWarning；`done` 信号或 `lastInfo` 里带"上次推理错误"标志，自检页把"推理报错"与"没检出"分成两行。
- **预期收益**：NPU 运行期异常可在现场被一眼定位，不再伪装成人脸问题。

### T3-13 MIPI 源（/dev/video0）没有旋转配置入口，倒装只能改代码
- **维度**：真机适配（双源差异）
- **优先级**：P2
- **位置**：`aivision.cpp:172-178`（`rotationForSource`：非 ipc2 一律读 `DDCJ_IPC1_ROTATE`，`/dev/video0` 意外落到 IPC1 的旋转值上）
- **问题描述**：倒装摄像头"必须先翻转再推理"是实测铁律（README §四：不翻转 0 检出）。但旋转环境变量只有 IPC1/IPC2 两路，**板载 MIPI 无从配置**：`/dev/video0` 会被错误地套用 `DDCJ_IPC1_ROTATE`（不设则 0）。真板 GC2053 若倒装，没有任何配置能救——只能改源码重编。同时"MIPI 落到 IPC1 的旋转值"这个语义本身就是错位耦合。
- **优化方向**：`rotationForSource` 增加按来源分派（`DDCJ_MIPI_ROTATE` 或按 source 前缀 `/dev/video` 判定），与 VideoView 的显示旋转共用同一来源口径，保证"操作员看到的"与"模型吃的"一致。
- **预期收益**：真板装配方向（倒装/吸顶）可纯配置适配，不用改代码重发版。

### T3-14 MIPI 源下 InferenceManager 的跳过文案语义错误，误导排障
- **维度**：真机适配 / 功能
- **优先级**：P2
- **位置**：`inference_manager.cpp:69-76`（`hasReusableFrame()==false` 时 `m_info = "未检测（视频页未打开，不为此单独起一路 RTSP）"`）、`aivision.cpp:299-320`（MIPI 源且无预热时 hasReusableFrame 恒为 false）
- **问题描述**：真板部署 `DDCJ_AI_SOURCE=/dev/video0` 且无人刷脸时（预热只随授权/录入弹层开启），视频页 AI 条**永远**显示"视频页未打开，不为此单独起一路 RTSP"——但真板取帧与视频页/RTSP 毫无关系（MIPI 直连，无会话数限制）。运维按这条文案去"打开视频页"毫无作用，且自检（app_core.cpp:699-702 同一句"视频页未打开时不取帧"）同样误导。跳过本身是合理的（避免定时器冷抓），**错的是把 IPC 时代的理由当成了普适文案**。
- **优化方向**：按 source 类型区分"跳过原因"文案（IPC→RTSP 会话约束；MIPI→摄像头未预热/未启用持续取帧）；更进一步可以评估 MIPI 源下是否值得常驻一路低频取帧（它没有会话成本）。
- **预期收益**：真板自检/视频页提示与事实一致，现场排障不再被引向"打开视频页"。

### T3-15 同一帧最多做三次独立的缩放/格式转换（detectFaces / detectHelmet / embedFace 各自为政）
- **维度**：性能
- **优先级**：P2
- **位置**：`aivision.cpp:735-736`（letterboxBgr：scaled+SmoothTransformation+convertToFormat(BGR888)）、`aivision.cpp:501-502`（detectHelmet 重复一次 416 letterbox，含 scaled+convert）、`aivision.cpp:941`（warpAffineBgr 又一次 `convertToFormat(Format_BGR888)`）
- **问题描述**：`InferenceTask::process`（inference_manager.cpp:177-215）对同一帧先 detectFaces（640 letterbox 全帧转换）再 detectHelmet（416 letterbox 再转一次）再（wantCompare 时）embedFace（第三次 convertToFormat）。每次 `QImage::scaled(SmoothTransformation)` 是高质量插值（CPU 昂贵），640×648 帧上三段合计保守估计 50-100ms 纯预处理，且各段都伴随 MB 级临时分配。对 2G RAM / 双核 A55 的板子，这是推理周期里可观的无谓开销。检测场景用 FastTransformation 精度损失可忽略（模型本身就是粗粒度特征）。
- **优化方向**：① detectFaces 与 detectHelmet 共享一次 BGR888 基础转换（两次 letterbox 从同一 BGR 帧出发）；② 检测路径 scaled 降级 FastTransformation；③ embedFace 的 BGR 转换复用 letterbox 阶段的产物。
- **预期收益**：单轮推理预处理耗时预估减半，NPU 之外的 CPU 占用下降，视频页/取景/Modbus 轮询获得更多 CPU 余量。

### T3-16 每帧推理伴随多块 MB 级临时缓冲的高频分配/释放，长期堆碎片风险
- **维度**：性能 / 内存
- **优先级**：P2
- **位置**：`aivision.cpp:727`（`out.assign(640*640*3)` ≈1.2MB u8）、`aivision.cpp:763-764`（`std::vector<float> fin` ≈4.9MB）、`aivision.cpp:496/510`（helmet 同型两块）、`aivision.cpp:545-546`（输出拷贝 3549×7 float）、rknn_outputs_get 每次的驱动侧缓冲
- **问题描述**：VideoView 侧专门做过"复用同一 QImage、只在尺寸变化时重分配"的优化（videoview.h:120-123 注释，明确说压测看到的内存增长一部分就是这类分配抖动），AI 侧却每 5 秒+每次刷脸都走"分配-释放"循环。glibc 长期运行下碎片会让 RSS 缓慢上涨——正是 README §4.4 用 `DDCJ_MEM_PROBE` 排查的对象之一。常驻线程的 ctx 已经解决了大头，输入/输出缓冲是剩下的固定节奏抖动源。
- **优化方向**：按线程缓存输入缓冲（尺寸不变时复用 `std::vector` 容量，只 memset 边带）；输出拷贝同理；`rknn_outputs_get` 可考察 `want_float=0` 直读量化输出省一份拷贝。
- **预期收益**：7×24 常驻运行堆水位稳定，降低"运行三周内存涨"型工单概率。

### T3-17 captureViaGst 的进程通信脆弱：固定临时文件名 + 按空格切分管道
- **维度**：代码质量（健壮性）
- **优先级**：P2
- **位置**：`aivision.cpp:123`（`/tmp/ddcj_ai_<pid>.jpg` 固定名）、`aivision.cpp:146`（`pipe.split(' ', SkipEmptyParts)`）、`aivision.cpp:144-166`（QProcess 合并通道但从不读输出）
- **问题描述**：① 临时文件名只按 pid 区分——当前冷抓恰好只发生在 FaceService 的单个后台线程（主线程被 hasReusableFrame 挡住），**纯属侥幸无冲突**；一旦两处并发冷抓（未来任何一个新调用点），会互相覆盖/读到半截 JPEG。② 管道按空格切分意味着 RTSP URL 含空格/引号即碎裂（含空格的凭证真实存在）。③ `MergedChannels` 收了输出却从不读，大日志量下可能阻塞子进程管道（gst 每帧刷日志时）。这些问题单独都难触发，合起来是"现在没事、改一处就炸"的定时雷。
- **优化方向**：临时文件加单调序号/QUuid；管道参数用 `QProcess::setArguments` 列表传递避免 split；输出要么分离丢弃要么接 readyRead 消费。
- **预期收益**：冷抓路径对并发与特殊字符免疫，消除隐患。

### T3-18 grabFrame 的主线程冷抓路径无 API 级防护，全靠调用方自觉
- **维度**：架构 / 线程安全
- **优先级**：P2
- **位置**：`aivision.cpp:322-366`（`grabFrameImpl` ② ③ 分支保留主线程同步冷抓能力）、`aivision.cpp:56-58`（注释自认"主线程与后台线程都会调"）
- **问题描述**：`grabFrame()` 是 public API，内部含"起 QProcess + 等待最多 8 秒"的路径。当前安全的原因是每个调用点都恰好先做了 `hasReusableFrame()` 预检（InferenceManager 69 行、AiCameraView 51 行）——**防线在调用方而不在 API**。未来任何人在主线程直接调 `grabFrame()`（比如某个 QML 想自己取一帧），就是一次 8 秒级事件循环冻结，重演 2026-11-02 事故。审计维度看，这是"约定优于防护"的典型反模式。
- **优化方向**：API 上把冷抓能力显式隔离（如 `grabFrameQuick()` 只读廉价源返回空、`grabFrameBlocking()` 命名上警示并断言非主线程），或在 `grabFrameImpl` 冷抓分支加 `QThread::currentThread() == qApp->thread()` 时拒绝执行并打日志。
- **预期收益**：从机制上杜绝主线程冷抓，防线从注释变成代码。

### T3-19 FaceService 析构的 requestInterruption() 是空操作
- **维度**：代码质量
- **优先级**：P2
- **位置**：`face_service.cpp:33-42`（析构：`t->requestInterruption(); t->wait(8000)`）、`face_service.cpp:228-264 / 294-332`（两处线程 lambda 内**没有任何 `isInterruptionRequested()` 检查点**）
- **问题描述**：`requestInterruption()` 只置标志，配合检查点才有效；两个工作 lambda 里没有检查点，所以这行代码**不产生任何效果**，退出全靠 `wait(8000)` 硬等。冷抓+推理最坏约 8-9 秒，恰好在兜底边缘——一旦某次更慢（gst 卡死被 8000ms 循环放过后又叠加推理），就会走到"析构继续（退出路径可能崩）"的警告分支。代码意图（尽快中断）与实现（完全没中断）不符。
- **优化方向**：lambda 内在"取帧前/推理前"两个自然边界检查中断标志并提前返回；或把冷抓等待改成可中断的事件循环等待。
- **预期收益**：关进程/重服务的确定性提升，消除随机崩溃窗口。

### T3-20 比对阈值无 UI 入口、且从未按现场标定
- **维度**：功能 / 安全
- **优先级**：P2
- **位置**：`facestore.cpp:95`（默认 0.363 = OpenCV SFace 官方通用值）、`subsystem_model.h:115`（`setFaceThreshold` Q_INVOKABLE 存在）、QML 全库 grep 无 `setFaceThreshold` 调用
- **问题描述**：后端完整实现了阈值读写（meta 表、校验 0~1），但**没有任何 QML 调用它**——现场永远用 0.363。该值是 OpenCV 在通用人脸集上的推荐余弦阈值，与本项目"倒装 IPC→翻转、竖幅 MIPI 384×648 低清输入、自写对齐（T3-09 全仿射）"的链路并不匹配：阈值偏高则误拒（授权体验差、退密码），偏低则误放（高危操作被"长得像的人"通过）。叠加"无活体检测（已决策不做，照片可绕过）"，0.363 的余量实际由运气决定。
- **优化方向**：在人脸库或参数设置页补阈值调整入口（带二次确认）；交付前用现场光照/距离/人员做一次 FAR/FRR 标定，把定值写进文档；审计记录里已有 score，可先离线统计分布再定。
- **预期收益**：刷脸授权的安全余量从"默认值"变成"现场标定值"，误放/误拒可控。

### T3-21 录入无质量门槛，一张差照片永久拉低该人识别率
- **维度**：功能
- **优先级**：P2
- **位置**：`face_service.cpp:282-336`（enrollAsync：取到 128 维即入库，不看检测 score/正脸度/清晰度）、`facestore.cpp:92`（faces.quality 字段建了但**从不写入**，恒 0）
- **问题描述**：录入时一张模糊、侧 45°、背光的脸照会被原样入库；T3-11 的均值合并还会让它污染同名已有模板。库里的坏样本没有任何标记（quality 恒 0），后续无法筛选"该重录谁"。识别端"挑面积最大的脸"也不看 score，低置信框同样参与比对。
- **优化方向**：入库前设最低门槛（YuNet score、框最小尺寸、双眼间距阈值，必要时方差判模糊）；enroll 时把检测 score 写进 quality 列；比对端对低分框跳过或降权。
- **预期收益**：录入质量可控，坏样本可识别可重录，整体命中率稳定。

### T3-22 FaceStore::cosine 隐含"输入已归一化"契约，无防御校验
- **维度**：功能 / 代码质量
- **优先级**：P2
- **位置**：`facestore.cpp:206-212`（cosine 实为点积，注释依赖"a、b 已 L2 归一化"）、`face_service.cpp:116-138`（match 转换后不检查范数）
- **问题描述**：当前链路上 AiVision::embedFace 保证归一化、FaceStore::enroll 再 normalize 一次，所以正确。但 `FaceService::match` 是 Q_INVOKABLE 暴露给 QML 的接口（`matchFace`），从 QVariantList 重建的向量**没有范数校验**——一旦未来任何调用方传入非归一化向量，点积≠余弦，比对分数静默错误（不抛错、不告警，授权决策直接失真）。
- **优化方向**：match/cosine 入口做范数校验（偏离 1 超过容差即归一化或拒绝），把契约从注释升级为运行时防护。
- **预期收益**：比对数学的健壮性不再依赖调用链自觉。

### T3-23 aivision.cpp 1122 行巨石文件 + 全 static + 全局可变状态，是本层多数问题的结构性根因
- **维度**：架构 / 可测试性
- **优先级**：P2
- **位置**：`aivision.cpp` 全文件（7 类职责：来源解析 / gst 进程管理 / YuNet 推理解码 / SFace 对齐 / YOLOX 解码 / 几何算法 / QML provider 混在一体）；全局态：`g_stateMx/g_aiErr`（61-63）、`g_warm/g_warmDir/g_warmSrc`（184-186）、`g_frameMx/g_lastFrame`（369-370）
- **问题描述**：README §二宣称的架构是"aivision = 取帧层，换设备只改一处"，实际该文件还承担三个模型的完整推理解码、对齐几何、预热进程管理和 image provider。全 static + 5 组全局可变状态导致：不可实例化、不可注入模型路径（T3-06 单测缺口根因）、并发语义只能靠两把锁 + 注释维持（T3-03/18 的锁设计压力全来源于此）。同类项目通常把"帧源（FrameSource） / 推理引擎（每模型一个类） / 对齐几何"拆成三个可测单元。
- **优化方向**：按"帧源接口 / 单模型引擎 / 几何纯函数"三块拆文件，模型路径构造注入，全局态收进单例或显式上下文对象；QML provider 独立成对。拆分本身不改变行为，可配合现有 82 项测试回归。
- **预期收益**：换 MIPI 真正"只改一处"成为现实；每个单元可独立测试；锁的职责域收窄。

### T3-24 DDCJ_THREAD_CTX 宏把 20 行逻辑压成单行，可读性与工具兼容性差
- **维度**：代码质量
- **优先级**：P2
- **位置**：`aivision.cpp:45`（宏定义，单行无换行）、`aivision.cpp:47 / 450 / 975`（三处展开）
- **问题描述**：thread_local ctx 的获取、init、query、错误处理全部塞进一个单行宏，无缩进不可调试（断点进不了语义行）、IDE 折叠/高亮失效，且是 README §0.4 提到的本机构建 4 条"defined but not used"假警告的贡献者之一（宏内定义的工具函数调用点全在 `#ifdef` 内）。宏还隐式依赖调用方持锁约定（`ensureModel` 的 static 与 thread_local slot 的关系靠人脑维持）。
- **优化方向**：改成模板函数或普通函数 + 显式参数（模型路径获取器），ctx slot 保持 thread_local；三个模型共用一份实现。
- **预期收益**：核心生命周期逻辑可读、可断点、可单测，维护成本显著下降。

---

## 三、P3 级发现（建议）

### T3-25 detectFaces 缺 letterbox 黑边过滤（helmet 有、人脸没有），还原坐标可为负
- **维度**：功能
- **优先级**：P3
- **位置**：`aivision.cpp:862-878`（坐标还原直接 `(b.x - padX)/scale`，无 pad 交集校验）；对照 `aivision.cpp:655-671`（helmet 的 85% 内容区交集过滤）
- **问题描述**：贴边目标框部分落在黑边内时，还原到原图坐标出现负值/越界（QML 画框越出画面）；helmet 路径 2026-11-02 已加"框与内容区交集 ≥85%"过滤，人脸路径没有同款防护，同类误检（把"脸+黑边"当一个目标）未设防。当前 YuNet 对纯黑边检出率低，实际触发少。
- **优化方向**：移植 helmet 的交集过滤到 detectFaces；还原时 clamp 到原图边界。
- **预期收益**：贴边场景框语义正确，两模型预处理纪律一致。

### T3-26 安全帽类别语义完全依赖训练类别顺序，无运行时校验
- **维度**：功能 / 真机适配
- **优先级**：P3
- **位置**：`aivision.cpp:642-647`（`cls==0 → 戴`）、`aivision.h:106-107`（注释自认"顺序按训练时 class 顺序"）
- **问题描述**：换一版 helmet.rknn（类别顺序变了或单类）后，"戴/未戴"**直接反转**且无任何报警——这对安全告警语义是致命的（未戴报成戴）。输出 shape 有校验（530-536 行）但语义无校验。`decode_in_inference` 那次踩坑（563-566 行注释）已经证明"换模型版本时输出约定会变"。
- **优化方向**：导出模型时把类别名固化进张量名或 meta；运行时首次推理做一次与已知样张的类别一致性自检（复用 selfTest 思路）。
- **预期收益**：换模型不再静默反转安全语义。

### T3-27 两处诊断日志的 static 标志非线程安全，且 release 无条件输出
- **维度**：代码质量（线程安全）
- **优先级**：P3
- **位置**：`aivision.cpp:581 / 630 / 686`（`static bool once` / `static int dbgN`，被 ai-infer 线程与 FaceService 临时线程并发首调）
- **问题描述**：thread_local ctx 让 detectFaces/detectHelmet 可在两个线程同时首跑，`static` 标志的读改写构成 data race（最坏双打印，功能无害但属 UB）。另外 `[帽子诊断]`/`[帽子框]` 每次**进程启动**都打（8 条），现场 run.log 里与正常日志混排。
- **优化方向**：`std::atomic` 或归入已持锁段；诊断日志挂 `DDCJ_AI_DEBUG` 环境变量。
- **预期收益**：消除 UB，日志按需输出。

### T3-28 InferenceManager 析构的 terminate() 后备路径会跳过 thread_local 析构
- **维度**：内存 / 线程安全
- **优先级**：P3
- **位置**：`inference_manager.cpp:49-60`（`terminate()` + `wait(1000)`）
- **问题描述**：强杀线程时 RknnCtxSlot 析构不执行（ctx 句柄泄漏），且若正在 `rknn_run` 中途被杀，NPU 驱动侧会话状态不可预期——不过走到 terminate 的前提本来就是 NPU 已经不响应，此时进程即将退出，泄漏无实害。属于"最坏路径的设计债"。
- **优化方向**：terminate 前最后尝试一次优雅退出；或注释明确接受该路径的泄漏语义。
- **预期收益**：边界路径行为明确化。

### T3-29 本地图片源的后缀判断大小写敏感，大写扩展名落入 8 秒无效冷抓
- **维度**：功能（边界）
- **优先级**：P3
- **位置**：`aivision.cpp:306 / 327 / 87`（`endsWith(".jpg")/".png"` 均大小写敏感）
- **问题描述**：`DDCJ_AI_SOURCE=D:/X.JPG` 时：`sourceDescription` 判不出"本地图片"、`hasReusableFrame` 返回 false、`grabFrameImpl` 把 "X.JPG" 当 IPC/设备源交给 `rtspsrc location=X.JPG`——gst 无效地址空跑到 8 秒超时，AI 条显示"取帧失败"。离线验模型场景（本机/现场排障）配置稍不规范即踩。
- **优化方向**：统一 `endsWith` 前做大小写不敏感比较（或集中一个 `isLocalImagePath()` 工具函数，三处共用）。
- **预期收益**：调试钩子配置容错。

### T3-30 AiFrameProvider 已无 QML 消费者，成为注册在案的死路径；相关注释过时
- **维度**：架构
- **优先级**：P3
- **位置**：`main.cpp:125`（provider 仍注册）、`aivision.cpp:388-407`（实现保留）、`FaceAuthDialog.qml:132`（注释仍说"现在直接显示……C++ 侧 AiFrameProvider"——实际 12-09 已换成 AiCameraView）、`aivision.h:111-113`
- **问题描述**：12-09 取景全面改 `AiCameraView` 后，`image://aiface/live` 已无任何 QML 引用（grep 证实），provider 是纯死代码但仍在每次启动注册；FaceAuthDialog 的注释还指着旧机制，违反"注释跟着实现走"的纪律。
- **优化方向**：删除 provider 与注册（或明确标注"保留备用于离线工具"），修正两处注释。
- **预期收益**：减少死代码与误导。

### T3-31 CameraPreview.refreshMs 声明并传入但已无任何实现消费（死参数）
- **维度**：代码质量
- **优先级**：P3
- **位置**：`CameraPreview.qml:35`（`property int refreshMs: 500`）、`FaceAuthDialog.qml:154`（`refreshMs: 500` 仍在传）、`CameraPreview.qml:134`（注释自认"不再需要定时换 URL"）
- **问题描述**：取帧节拍已内化到 AiCameraView 的 66ms tick，refreshMs 无消费者；调用方还在传值，误导后续维护者以为可调节刷新率。
- **优化方向**：删除该属性与传参，或在 AiCameraView 上真正暴露节拍配置。
- **预期收益**：组件接口与行为一致。

### T3-32 FaceService::info() 的 note 是开发期硬编码文案，与运行时模型状态脱钩
- **维度**：功能（自检口径）
- **优先级**：P3
- **位置**：`face_service.cpp:94`（`"模型层（YuNet/SFace）已数值验证，库层就绪"` 无条件返回）
- **问题描述**：模型缺失/未链接 RKNN 时 note 仍是"已数值验证"——自检页（消费 faceInfo）会把"库就绪"和"模型可用"混为一谈，违背本项目"没有的东西不能显示成有"的第一口径。
- **优化方向**：note 动态拼 `AiVision::rknnBuilt() + ensureSface()` 的真实状态。
- **预期收益**：自检信息如实。

### T3-33 识别/比对每次全量 loadAll + 每任务新建销毁 QThread
- **维度**：性能
- **优先级**：P3
- **位置**：`face_service.cpp:240 / 131`（每次 match 前全表查询）、`face_service.cpp:228 / 294`（每次任务 `QThread::create` + `deleteLater`）
- **问题描述**：600ms 刷脸循环里每轮全表 SELECT + 新建线程；人脸库规模小（几十人）时无感，但属"可避免的每轮固定开销"，且库增大后无缓存上限意识。InferenceManager 那边已示范了"常驻线程 + busy 跳过"的成熟模式，FaceService 每次现起线程是两套风格并存。
- **优化方向**：内存缓存人员向量（enroll/remove 时失效）；线程复用 InferenceManager 模式或 QThreadPool。
- **预期收益**：刷脸循环开销降低，代码风格统一。

### T3-34 warpAffineBgr 最近邻采样，对齐质量略低于标准管线的双线性
- **维度**：功能（对齐质量）
- **优先级**：P3
- **位置**：`aivision.cpp:955-956`（`floor(sx+0.5)` 最近邻）
- **问题描述**：OpenCV warpAffine 默认 INTER_LINEAR；最近邻在 112×112 上引入锯齿状边缘，特征提取输入与 PC 验证管线存在细微数值差（板上已实测可用，属精度余量问题而非错误）。
- **优化方向**：双线性采样实现代价很低（每像素 4 邻域加权），可 A/B 相似度分布后决定是否升级。
- **预期收益**：对齐与 PC 口径完全一致，边际识别率提升。

### T3-35 面积比较用 int 隐式截断，且候选/NMS 上限的多人场景语义未在界面声明
- **维度**：代码质量
- **优先级**：P3
- **位置**：`inference_manager.cpp:210-213`（`int bigArea = big.box.width()*big.box.height()`，QRectF qreal→int narrowing；对照 face_service.cpp:199 用 double 是对的）、`aivision.cpp:859`（keep 16 上限）、`aivision.cpp:623`（keep 32 上限）
- **问题描述**：qreal→int 在超大分辨率下截断（当前 640 级别无实害，两处风格还不一致）；多人超过 16 张脸时静默截断，无提示。
- **优化方向**：统一 double；上限超限时日志一句话。
- **预期收益**：数学一致性，风格统一。

### T3-36 同秒重复录入被 INSERT OR IGNORE 静默吞掉；同名重录不更新 role
- **维度**：功能（库一致性）
- **优先级**：P3
- **位置**：`facestore.cpp:137-144`（`INSERT OR IGNORE` 命中 UNIQUE(photo_path) 时无 affected rows 检查，函数仍返回 true）、`facestore.cpp:119-134`（people 已存在时直接用旧 pid，role 不更新）
- **问题描述**：同秒内同路径（理论上同名连续采集）插入被静默忽略，界面报"录入成功"但 faceCount 不变；同名人员无法通过重录改角色（运维→管理员需先删再录，而删除又有 T3-01/02 的问题）。
- **优化方向**：检查 numRowsAffected 并返回"该照片已存在"；enroll 支持 role upsert。
- **预期收益**：录入结果如实，角色管理闭环。

### T3-37 removePerson 的返回值被调用方丢弃，删除不存在的人静默"成功"
- **维度**：功能
- **优先级**：P3
- **位置**：`face_service.cpp:153`（`m_faces.removePerson(name)` 不接返回值）、`facestore.cpp:148-156`
- **问题描述**：`numRowsAffected()==0`（人不存在）时 removeFace 仍走 load() 刷新并正常返回，QML 无任何反馈；与 T3-01 的旧列表叠加时，用户以为删成功了。
- **优化方向**：透传删除结果给 QML 提示。
- **预期收益**：删除操作有确定回执。

### T3-38 取景显示的帧与识别用的帧可能不一致（lastFrame 仅在取帧成功时更新）
- **维度**：功能（UX 一致性）/ 真机适配
- **优先级**：P3
- **位置**：`aivision.cpp:372-380`（`grabFrame` 仅成功时写 `g_lastFrame`）、`aivision.cpp:56-63`（`AiCameraView::tick` 在 `hasReusableFrame()==false` 时只显示旧帧）、`FaceAuthDialog.qml:81`（识别侧报 no_frame）
- **问题描述**：摄像头断流时，识别循环每轮报"取不到画面"，取景框却**持续显示断流前的最后一帧**（live 仍为 true，`m_lastFrameAt` 超时逻辑在 aicameraview.h 声明了 `m_lastFrameAt` 但 tick 里只更新从未判定超时回退）——用户看着"明明有画面"而提示说"没画面"，两个信息源互相矛盾，违背"取景的用途是让人自己纠正"的设计初衷。低温/断流场景尤其误导。
- **优化方向**：AiCameraView 用 `m_lastFrameAt` 判定帧龄（如 >2 秒置 live=false 显示"等待摄像头画面"）；lastFrame 加时间戳供 UI 判断新鲜度。
- **预期收益**：取景与识别提示口径一致，断流一眼可见。

---

## 四、已核对无问题的项（正面确认，供后续审计引用）

| 项 | 结论 |
|---|---|
| `rknn_outputs_get/release` 释放路径 | detectFaces / detectHelmet / embedFace 三处所有 return 分支逐一核对：get 失败无需 release、异常分支与正常路径均先拷贝再 release、**无泄漏、无 use-after-free**（helmet 的 UAF 已于 11-02 修复并留注释） |
| 输出张量越界防护 | helmet 校验 `size >= 3549*7*float`（530-536）、SFace 校验 `>=128 float`（1048-1051）——换模型版本不再硬解垃圾框 |
| rknn ctx 线程安全 | 每线程 thread_local 常驻、析构 destroy，两线程不共享（InferenceTask 与 FaceService 各自持锁调用 `ensure*`，`g_stateMx` 覆盖 static 探测） |
| SQLite 线程归属 | 全部 SQL 调用核实在主线程（recognize/enroll 的查库写库均经 QueuedConnection 回主线程；compareHook 在 onTaskDone 主线程执行），符合"连接归属创建线程"纪律 |
| SQL 注入 | 全部 prepare + bindValue，无拼接 |
| 路径穿越 | `safeDirName` 过滤 `/ \ : ..`，退化名拒绝（建议补测，见 T3-06） |
| "不造假数"口径 | sim 标志、未启用如实写原因、空库/没画面/没脸/未命中逐原因区分——全链路贯彻 |
| `warmFrameFor` 锁设计 | 锁内只拷目录字符串、JPEG 解码在锁外——正确的临界区收缩示范 |
| VideoView 登记表跨线程 | `isPreviewing/frameForSource` 查表取帧同锁完成、析构摘表同锁，后台线程取预览帧无悬空窗口 |
| QImage 跨线程 | 所有共享路径（g_lastFrame、signal 传参、paint 只读）均隐式共享只读或深拷贝，无写竞争 |
| 5000ms 定时器错峰 | 已按 11-02 教训与 Modbus 2000ms 轮询错开，且推理已后台化 |

---

## 五、统计

| 优先级 | 数量 | 编号 |
|---|---|---|
| **P0（交付阻断）** | **0** | — |
| **P1（重要）** | **7** | T3-01 删除后列表不刷新 / T3-02 孤儿照片目录 / T3-03 持锁等进程阻塞主线程 / T3-04 ctx 失败永不重试 / T3-05 预热进程无自愈 / T3-06 零单测 / T3-07 镜像关键点交换错误 |
| **P2（改进）** | **17** | T3-08 ~ T3-24 |
| **P3（建议）** | **14** | T3-25 ~ T3-38 |
| **合计** | **38** | |

**维度分布**：功能正确性 13 条 / 真机适配 7 条 / 线程与内存 6 条 / 性能 5 条 / 架构与可测试性 4 条 / 代码质量与文档口径 3 条。

**修复优先顺序建议**（按风险×成本）：
1. 先修一致性双联（T3-01/02，纯 QML/删除逻辑，半天级）；2. 再修 T3-07/09 对齐数学并同步补 T3-06 单测（一次闭环）；3. T3-03/05/04 是一组"弹层开合 + 预热生命周期"的线程化改造，建议合并成一个迭代；4. 其余 P2 按接触到时顺带处理。

> 审计只读约束已遵守：本任务未改动任何源码文件。