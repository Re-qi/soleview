// 链接替身：ThumbnailBrowser 只需要 ImageCache 的缩略图请求入口与 Chrome 的
// 减少动效开关；真实实现分别拖着解码队列与整套 Chrome 依赖，这里给出最小定义，
// 让锚点回归单测可以单独链接 ThumbnailBrowser.cpp。
#include "Chrome.h"
#include "ImageCache.h"

ImageCache::ImageCache(QObject *parent)
    : QObject(parent)
{
}

ImageCache::~ImageCache() = default;

void ImageCache::requestThumbnail(const QString &path, const QSize &size,
                                  ImageCache::ThumbPriority priority)
{
    Q_UNUSED(path);
    Q_UNUSED(size);
    Q_UNUSED(priority);
}

namespace Chrome {

bool reducedMotion()
{
    return false;
}

} // namespace Chrome
