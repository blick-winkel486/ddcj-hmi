# ============================================================
# 纯逻辑单元测试（不链接 Qt Quick / 不碰板子）
# ------------------------------------------------------------
# 覆盖"改错不会报错、只会静默算错"的地方：
#   ① Modbus RTU 的 CRC16（帧能不能被认出来全靠它）
#   ② 记录区布局解析（点表缺口 Q7 的字段排布，目前是假设）
#   ③ 文件尺寸串解析 sizeMb/sizeText（录像 6 GB 硬上限的唯一判据，
#      2026-10-28 在这里查出过"上限从上线起就没生效"的真 bug）
#   ④ 温度历史按天/按月分桶（SQL 用 strftime localtime，时区错了
#      曲线整体偏一天；需要 QtSql，库建在 QTemporaryDir 里）
#
#   ⑤ AI 对齐几何（estimateAffine2D / warpAffineBgr，G-017 抽出）
#   ⑥ 路径安全 safeDirName（防 ".." 穿越，安全相关）
#   ⑦ 人脸库 FaceStore（dbPath 可传参，库建在 QTemporaryDir 里）
#   ⑧ 记录区两帧拼接 RecordReader（G-036：错拼=事件页静默显示错数据）
#
# 用法（WSL / 板上均可，只需 Qt5 + qmake）：
#   cd tests && mkdir -p build && cd build
#   qmake .. && make -j3 && ./ddcj_pure_tests
#
# 注意：本工程与主工程互不依赖 —— 主工程 qt-app.pro 不引用这里，
#       所以加测试不会改变 ddcj_terminal 的构建产物。
# ============================================================
# ★ G-017（2026-12-09）：ai_geom 用 QImage → 需要 gui；但**不依赖 Qt Quick**
#   （不链接 QQuickPaintedItem / QQuickImageProvider，aivision.cpp 不进本工程）。
QT += core network sql testlib gui
CONFIG += console testcase c++17
CONFIG -= app_bundle
TEMPLATE = app
TARGET = ddcj_pure_tests

INCLUDEPATH += ../src/backend

SOURCES += \
    tst_pure.cpp \
    ../src/backend/eventdecode.cpp \
    ../src/backend/info_parse.cpp \
    ../src/backend/modbusclient.cpp \
    ../src/backend/record_reader.cpp \
    ../src/backend/history_store.cpp \
    ../src/backend/ai_geom.cpp \
    ../src/backend/path_safety.cpp \
    ../src/backend/facestore.cpp \
    ../src/backend/media_logic.cpp \
    ../src/backend/write_state.cpp \
    ../src/backend/record_store.cpp \
    ../src/backend/optrace.cpp \
    ../src/backend/param_draft.cpp \
    ../src/backend/media_files.cpp \
    ../src/backend/write_txn.cpp

HEADERS += \
    ../src/backend/eventdecode.h \
    ../src/backend/info_parse.h \
    ../src/backend/point_table.h \
    ../src/backend/modbusclient.h \
    ../src/backend/record_reader.h \
    ../src/backend/backend_util.h \
    ../src/backend/cfg_sync.h \
    ../src/backend/history_store.h \
    ../src/backend/ai_geom.h \
    ../src/backend/ai_retry.h \
    ../src/backend/ai_source.h \
    ../src/backend/ai_tensor_layout.h \
    ../src/backend/path_safety.h \
    ../src/backend/facestore.h \
    ../src/backend/media_logic.h \
    ../src/backend/media_pipeline.h \
    ../src/backend/ai_cfg.h \
    ../src/backend/cabinet_watch.h \
    ../src/backend/cabinet_status.h \
    ../src/backend/write_state.h \
    ../src/backend/record_store.h \
    ../src/backend/optrace.h \
    ../src/backend/param_draft.h \
    ../src/backend/media_files.h \
    ../src/backend/txn_finish.h \
    ../src/backend/warm_refs.h \
    ../src/backend/audit_maint.h \
    ../src/backend/audit_export.h \
    ../src/backend/helmet_state.h \
    ../src/backend/logsys_shutdown.h \
    ../src/backend/listing_state.h \
    ../src/backend/op_edge.h \
    ../src/backend/param_batch.h \
    ../src/backend/param_unlock.h \
    ../src/backend/photo_publish.h \
    ../src/backend/point_addr.h \
    ../src/backend/pwd_lock.h \
    ../src/backend/queued_write.h \
    ../src/backend/rec_validity.h \
    ../src/backend/rec_session.h \
    ../src/backend/frame_watch.h \
    ../src/backend/frame_buffer.h \
    ../src/backend/auth_session.h \
    ../src/backend/write_txn.h
