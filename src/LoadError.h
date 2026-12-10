#pragma once

#include <QMetaType>
#include <QString>

#include <functional>

#include "PathNormalize.h"

// 解码失败类别（派单《格式兼容诊断提示》2026-11-18）。
//
// 判定一律落在 loader 层（PsdLoader 的错误分支、ImageCache 的魔数白名单），
// UI 层只按类别取文案——禁止在 UI 上对错误字符串做 contains/startsWith 匹配。
enum class LoadErrorCategory {
    None,             // 不是失败（正常）
    Corrupt,          // 头部合法但图像数据读取失败：截断、坏块、I/O 失败
    Unsupported,      // 魔数不匹配，或不在支持白名单里
    NoCompatPreview,  // PSD/PSB 专属：结构可解析，但内嵌合成预览缺失
    TooLarge,         // 尺寸超出解码门限（DecodeLimits）：没去申请内存，不是文件坏
    ShortMemory,      // 门限内但当前可用物理内存不足：解码前就跳过，防止换页把整机冻死。
                      // 与 TooLarge 分开：文件本身没超尺寸，也不是文件损坏，换台机器/关点程序就能开。
    CompressedRaw,    // 压缩版哈苏 3FR/FFF：全尺寸主图是 Compression=7 JPEG 条带，
                      // 开源解码器（LibRaw/Rawspeed）都不支持；文件没坏，只是解不出全尺寸。
};

Q_DECLARE_METATYPE(LoadErrorCategory)

namespace LoadError {

// 解码失败但 loader 没给类别时的兜底（#53）。
//
// probe 是「读文件头按魔数补判」的本地探测（ImageCache::classifyByMagic），它要
// open 文件。调用点在 GUI 线程（解码结果 QueuedConnection 回投），所以：
//   * 本地路径：照旧调 probe，行为不变；
//   * UNC 路径：保持当前类别（通常是 None = 通用解码错误）。网络路径本身不能当作
//     「共享不可达」的证据——路径是网络盘不等于共享此刻断了；而要补出更准的文案
//     就得再 open/stat 一次，等于在 GUI 线程多一个 SMB 往返，掉线时正好卡在这里。
// probe 只在本地路径被调用，调用方据此保证网络路径不产生额外 I/O。
inline LoadErrorCategory classifyUnknown(const QString &path, LoadErrorCategory current,
                                         const std::function<LoadErrorCategory()> &probe)
{
    if (current != LoadErrorCategory::None || PathNormalize::isUncPath(path)) {
        return current;
    }
    return probe();
}

}   // namespace LoadError
