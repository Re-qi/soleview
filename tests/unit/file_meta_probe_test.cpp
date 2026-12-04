// #53：信息浮层文件元数据读取的纯回归。
// 本地路径由 MetadataPanel 同步调用 FileMetaProbe::read，UNC 路径把同一个函数
// 投到后台——两条路径共用这一份口径，这里用真文件钉住字段与「不存在时的取值」。
#include "FileMetaProbe.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>

#include <cstdio>

static int g_failures = 0;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            ++g_failures; \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir dir;
    CHECK(dir.isValid());
    if (!dir.isValid()) {
        std::printf("filemeta.pure: FAIL (temp dir)\n");
        return 1;
    }

    // 1) 真 PNG：字节数 / 修改时间与 QFileInfo 完全一致，无 EXIF 时 dpi 为 0。
    const QString png = dir.filePath(QStringLiteral("meta-53.png"));
    {
        QImage img(32, 24, QImage::Format_RGB32);
        img.fill(0xFF3366CC);
        CHECK(img.save(png, "PNG"));
    }
    const QFileInfo info(png);
    const FileMeta meta = FileMetaProbe::read(png);
    CHECK(meta.valid);
    CHECK(meta.bytes == info.size());
    CHECK(meta.bytes > 0);
    CHECK(meta.modified.isValid());
    CHECK(meta.modified.toSecsSinceEpoch() == info.lastModified().toSecsSinceEpoch());
    // 无 EXIF 的 PNG：分辨率按 0 返回，浮层据此走 @96 估算。
    CHECK(meta.dpi.x == 0.0);
    CHECK(meta.dpi.y == 0.0);
    CHECK(meta.exif.tags.isEmpty());
    CHECK(!meta.exif.hasGps);

    // 2) 不存在的路径：保持「valid + bytes=0 + 时间无效」——与改造前
    //    QFileInfo::size()/lastModified() 在浮层里的取值逐字一致，不改变显示语义。
    const FileMeta missing = FileMetaProbe::read(dir.filePath(QStringLiteral("nope-53.png")));
    CHECK(missing.valid);
    CHECK(missing.bytes == 0);
    CHECK(!missing.modified.isValid());
    CHECK(missing.exif.tags.isEmpty());

    // 3) 空文件：0 字节仍然是有效结果，不能被当成「未知」。
    const QString empty = dir.filePath(QStringLiteral("empty-53.png"));
    {
        QFile f(empty);
        CHECK(f.open(QIODevice::WriteOnly));
        f.close();
    }
    const FileMeta emptyMeta = FileMetaProbe::read(empty);
    CHECK(emptyMeta.valid);
    CHECK(emptyMeta.bytes == 0);

    if (g_failures == 0) {
        std::printf("filemeta.pure: PASS\n");
        return 0;
    }
    std::printf("filemeta.pure: FAIL (%d)\n", g_failures);
    return 1;
}
