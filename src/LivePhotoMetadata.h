#pragma once

#include <QByteArray>
#include <QString>

// 实况照片（Live Photo / Motion Photo）字节级探测与抽取（本单 B1 · Issue #12）。
// ---------------------------------------------------------------------------
// 零多媒体依赖：只做容器结构解析与原始字节拷贝，主程序与 soleview-live 共用。
// 不解码视频、不重编码，导出的 MP4/MOV 与文件里原来的字节逐一相同。
//
// 支持形态（2 类共 6 种）：
//   Android Motion Photo
//     1) Google 旧版：JPEG XMP 的 GCamera:MicroVideo="1" + GCamera:MicroVideoOffset
//        （从文件尾回溯的偏移）；
//     2) Google 新版：XMP Container:Directory 中 Item:Semantic="MotionPhoto" 的
//        条目 Item:Length（从文件尾回溯）；
//     3) Samsung 动图照片：尾部 MotionPhoto_Data 标记，其后即嵌入式 MP4；
//     4) 同目录同 stem 的侧车视频（IMG_001.jpg + IMG_001.mp4/.mov）。
//   Apple 实况图
//     5) .livp 压缩容器（ZIP，内含静图 .heic/.heif/.jpg/.jpeg/.png + 视频 .mov/.mp4）；
//     6) 同目录同 stem 的静图 + .mov 侧车（IMG_0001.HEIC/.JPG + IMG_0001.MOV）。
//
// 偏移定位的嵌入式视频一律强制 ISO BMFF `ftyp` box 校验：4 字节大端 box size
// 在 8..256 之间且 +4..+7 为 "ftyp"。名义偏移不命中时在前后 ±64 KB 窗口内扫描
// 合法 ftyp 自动纠偏（部分厂家会在视频前追加元数据字节，直接按名义偏移切会把
// 视频头切坏）。找不到合法 ftyp 一律判定「不是有效实况视频」，绝不误报。
namespace LivePhoto {

enum class Kind {
    None = 0,
    AndroidMotionPhoto = 1,
    AppleLivePhoto = 2,
};

enum class Source {
    EmbeddedSlice = 0,   // 同一文件内的字节切片（偏移 + 长度）
    ZipEntry = 1,        // .livp 压缩包内条目
    Sidecar = 2,         // 同目录同 stem 的独立视频文件
};

struct Info {
    Kind kind = Kind::None;
    Source source = Source::EmbeddedSlice;
    bool live = false;

    QString path;          // 被探测的静图 / .livp 容器路径
    qint64 videoOffset = -1;   // EmbeddedSlice：纠偏后的 ftyp 起点
    qint64 videoSize = 0;      // 视频字节数（EmbeddedSlice 截至文件尾）
    QString videoEntry;    // ZipEntry：视频条目名
    QString videoPath;     // Sidecar：视频文件路径
    QString stillEntry;    // .livp：主静图条目名
    QString stillExt;      // .livp：主静图真实扩展名（小写、不带点）
    QString flavor;        // google-legacy / google-directory / samsung /
                           // android-sidecar / livp / apple-sidecar
    QString detail;        // 可读识别依据（探针、设置页与回执用）

    bool valid() const { return live; }
};

// 视频导出上限：正常实况视频只有几秒到几十秒，256 MB 足够；超限一律拒绝，
// 避免把异常文件（例如整个视频文件被错当成切片）全量读进内存或写盘。
constexpr qint64 kMaxVideoBytes = 256LL * 1024 * 1024;

// 路径探针。只读必要片段（JPEG 头部 XMP / 文件尾标记 / .livp 中央目录），
// 不整文件读入；文件不可读、格式不认识、ftyp 不合法都返回 live=false 并写 detail。
Info probeFile(const QString &path);

// 无重编码导出：把原始 MP4/MOV 字节原样写到 destPath（已存在则覆盖）。
// 导出前重新校验长度与 ftyp；任何异常返回 false 并填可展示的中文 error。
bool extractVideoToFile(const Info &info, const QString &destPath, QString *error = nullptr);

// 从 .livp 内存读出主静图字节与真实扩展名（不落盘）。供主程序静图解码链路使用。
bool extractLivpStillImage(const QString &livpPath, QByteArray *outBytes,
                           QString *outExt, QString *error = nullptr);

// ISO BMFF ftyp box 校验：bytes[pos..pos+8) 为合法 box 时返回 true。
// 公开给单测，产品代码只在内部偏移校验里调用。
bool isValidFtyp(const QByteArray &bytes, qint64 pos = 0);

QString kindName(Kind kind);
QString sourceName(Source source);

} // namespace LivePhoto
