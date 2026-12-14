# ============================================================
# 七寸 Linux 显控终端 · Qt 应用工程文件
# 目标平台: RK3568 (aarch64) Debian 11, eglfs + GPU 渲染
# 开发期: PC 上 Qt Creator 直接打开本文件即可编译运行(竖屏 600x1024 窗口)
# 交叉编译: 用板子 SDK 里的 qmake(aarch64) 替换本机 qmake 即可
# ============================================================
QT += quick qml quickcontrols2 sql network
CONFIG += c++17
TARGET = ddcj_terminal
TEMPLATE = app

# 资源(所有 qml 打入二进制, 部署到板子只需一个可执行 + 少量 so)
RESOURCES += qml.qrc

SOURCES += \
    src/main.cpp \
    src/backend/app_core.cpp \
    src/backend/backlight.cpp \
    src/backend/debug_hooks.cpp \
    src/backend/param_draft.cpp \
    src/backend/switchboard_model.cpp \
    src/backend/info_parse.cpp \
    src/backend/subsystem_model.cpp \
    src/backend/record_store.cpp \
    src/backend/face_service.cpp \
    src/backend/media_store.cpp \
    src/backend/history_store.cpp \
    src/backend/inference_manager.cpp \
    src/backend/modbus_manager.cpp \
    src/backend/record_reader.cpp \
    src/backend/modbusclient.cpp \
    src/backend/auditlog.cpp \
    src/backend/eventdecode.cpp \
    src/backend/videoview.cpp \
    src/backend/aivision.cpp \
    src/backend/ai_context.cpp \
    src/backend/ai_framesource.cpp \
    src/backend/aicameraview.cpp \
    src/backend/facestore.cpp \
    src/backend/logsys.cpp \
    src/backend/optrace.cpp \
    src/backend/ai_geom.cpp \
    src/backend/path_safety.cpp \
    src/backend/media_logic.cpp \
    src/backend/media_files.cpp \
    src/backend/write_state.cpp \
    src/backend/write_txn.cpp

HEADERS += \
    src/backend/app_core.h \
    src/backend/backlight.h \
    src/backend/debug_hooks.h \
    src/backend/param_draft.h \
    src/backend/backend_util.h \
    src/backend/cfg_sync.h \
    src/backend/point_table.h \
    src/backend/modbus_manager.h \
    src/backend/record_reader.h \
    src/backend/history_store.h \
    src/backend/inference_manager.h \
    src/backend/switchboard_model.h \
    src/backend/info_parse.h \
    src/backend/subsystem_model.h \
    src/backend/record_store.h \
    src/backend/face_service.h \
    src/backend/media_store.h \
    src/backend/modbusclient.h \
    src/backend/auditlog.h \
    src/backend/eventdecode.h \
    src/backend/videoview.h \
    src/backend/aivision.h \
    src/backend/ai_context.h \
    src/backend/ai_framesource.h \
    src/backend/aicameraview.h \
    src/backend/facestore.h \
    src/backend/logsys.h \
    src/backend/optrace.h \
    src/backend/ai_geom.h \
    src/backend/path_safety.h \
    src/backend/media_logic.h \
    src/backend/media_files.h \
    src/backend/write_state.h \
    src/backend/write_txn.h \
    src/backend/ai_retry.h \
    src/backend/txn_finish.h \
    src/backend/warm_refs.h \
    src/backend/audit_maint.h \
    src/backend/audit_export.h \
    src/backend/helmet_state.h \
    src/backend/logsys_shutdown.h \
    src/backend/listing_state.h \
    src/backend/op_edge.h \
    src/backend/param_batch.h \
    src/backend/param_unlock.h \
    src/backend/photo_publish.h \
    src/backend/point_addr.h \
    src/backend/pwd_lock.h \
    src/backend/queued_write.h \
    src/backend/rec_validity.h \
    src/backend/rec_session.h \
    src/backend/frame_watch.h \
    src/backend/auth_session.h \
    src/backend/frame_buffer.h \
    src/backend/ai_device_lease.h \
    src/backend/warm_scheduler.h \
    src/backend/ai_source.h \
    src/backend/ai_tensor_layout.h

# ---- GStreamer（视频实时画面）----
# 板上 pkg-config 三个模块齐全（2026-10-28 实测：libgstreamer/libgstapp 含 dev
# 符号链接、gst.h、appsink/rtspsrc/mppvideodec 插件都在）。
# 本机 WSL **没装** dev 包 → 这里条件编译，缺库时 VideoView 退化成空实现
# （界面上会直接写"本机编译未链接 GStreamer"），不能因为本机缺库就让整个工程编不过。
GST_PKGS = gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0
# ★ 2026-12-09 / 审计 G-111：交叉脚本显式传 CONFIG+=ddcj_gst 作为权威启用路径。
#   WSL 交叉编译时 packagesExist 依赖脚本 export 的 PKG_CONFIG，链路更脆弱，
#   pkg-config 丢配置就静默降级成"没视频"。显式开关与探测取或。
CONFIG(ddcj_gst) {
    CONFIG   += link_pkgconfig
    PKGCONFIG += $$GST_PKGS
    DEFINES  += DDCJ_HAVE_GST
} else:packagesExist($$GST_PKGS) {
    CONFIG   += link_pkgconfig
    PKGCONFIG += $$GST_PKGS
    DEFINES  += DDCJ_HAVE_GST
} else {
    message("GStreamer dev 未装 → VideoView 编成空实现（本机看不到画面，板上可以）")
}

# ---- RKNN（NPU 推理：人脸检测）----
# 板上 /usr/lib/librknnrt.so 在；头文件 rknn_api.h 从 SDK 的
# external/rknpu2/runtime/Linux/librknn_api/include/ 拷到 /usr/include/。
# 本机 WSL 是 x86，没有 aarch64 runtime → 只在 aarch64 上启用，
# 否则整个工程在本机编不过（与 GStreamer 那条一样的处理思路）。
# ★ 2026-12-09 / 审计 G-111：WSL 交叉编译 host=x86、target=aarch64，
#   QMAKE_HOST.arch 探测永不触发 → 交叉脚本显式传 CONFIG+=ddcj_rknn 作为权威启用路径。
CONFIG(ddcj_rknn) {
    DEFINES += DDCJ_HAVE_RKNN
    LIBS    += -lrknnrt
} else:contains(QMAKE_HOST.arch, aarch64)|contains(QMAKE_HOST.arch, arm64) {
    exists(/usr/include/rknn_api.h):exists(/usr/lib/librknnrt.so) {
        DEFINES += DDCJ_HAVE_RKNN
        LIBS    += -lrknnrt
        message("RKNN: 已启用（NPU 人脸检测）")
    } else {
        message("RKNN: 缺 rknn_api.h 或 librknnrt.so → AI 编成未启用")
    }
} else {
    message("RKNN: 非 aarch64 目标 → AI 编成未启用（板上才跑）")
}

# ---- pthread（交叉 glibc 2.31 sysroot）----
# ★ 2026-12-10：G-105 日志异步写线程引入 std::thread。本机 host 构建因 glibc 2.34+
#   pthread 已并入 libc 无需处理；但板上 sysroot 是 glibc 2.31（libpthread 独立），
#   Qt 默认的 -lpthread 会被 --as-needed 丢弃，ld 报
#   "logsys.o: undefined reference to pthread_create / libpthread.so.0 DSO missing"。
#   交叉构建（脚本显式 CONFIG+=ddcj_gst）时强制保留 pthread。
CONFIG(ddcj_gst) {
    QMAKE_LFLAGS += -Wl,--no-as-needed
    # sysroot 的 libpthread.so 是错误链接脚本 `GROUP ( libc.so.6 )`（glibc 2.31 下
    # pthread_create 仍在独立 libpthread-2.31.so，不在 libc）→ -lpthread 解析不到符号。
    # 显式按 soname 链接真实的 libpthread.so.0（-L 已包含 sysroot 的 aarch64 库目录）。
    LIBS += -l:libpthread.so.0
}

# 让 #include "backend.h" / "modbusclient.h" 能定位到 src/backend/
INCLUDEPATH += src/backend

# RTU 阶段再开（需板上 apt install libqt5serialport5-dev）：
# QT += serialport
