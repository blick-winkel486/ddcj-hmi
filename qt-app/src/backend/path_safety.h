#pragma once

#include <QString>

// 姓名 → 安全目录名（人脸照片目录 data/face/<姓名>/）。
// 姓名会直接当目录名用，屏上软键盘打不出 '/'，但接口传进来的字符串不能假设干净 ——
// 一个 ".." 就能把照片写到库外。退化结果（"." / 空）一律返回空串，
// 交给调用处现成的"姓名不能为空"分支拒掉。
//
// ★ 2026-12-09 G-017：从 face_service.cpp 匿名 namespace 原样迁出。
//   这是安全相关纯函数，独立成文件才能进单测（原实现 0 覆盖，改错不会报错）。
QString safeDirName(const QString& name);