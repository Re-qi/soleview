#pragma once

#include <QString>

// 路径归一化（#48）：Windows 的 8.3 短路径（`PROGRA~1`、`LONGNA~1.PNG`）与长名
// 在字符串上完全不相等。旧快捷方式、COM/脚本调用、部分第三方文件管理器会用短
// 路径启动，目录索引按字符串比路径就会 indexOf == -1 → 页码/选中/翻页全落到首张。
//
// 这里只做两件事，不引入任何 Qt GUI 依赖，方便纯测试直接覆盖：
//   toLongPath  —— GetLongPathNameW 把短名还原成长名；失败（路径不存在、无权限、
//                  非 Windows）一律回退原路径，绝不返回空串。
//   pathKey     —— 索引比较用的键：长路径 + 分隔符归一 + 大小写折叠。
namespace PathNormalize {

// 8.3 短路径 → 长路径。空串原样返回；非 Windows 原样返回。
QString toLongPath(const QString &path);

// 比较键：toLongPath 之后统一成 '/' 分隔并折叠大小写（Windows 语义大小写不敏感）。
QString pathKey(const QString &path);

// 两个路径是否指向同一位置（长路径 + 大小写不敏感）。
bool samePath(const QString &a, const QString &b);

// #53：是不是网络（UNC）路径。Qt 内部统一用 '/'，UNC 落成 "//server/share"；
// 也接受原生 "\\\\server\\share" 写法。纯字符串判断，不做任何 I/O —— 调用方
// 用它决定「要不要在 GUI 线程碰文件系统」，判断本身绝不能自己去问网络。
bool isUncPath(const QString &path);

}   // namespace PathNormalize
