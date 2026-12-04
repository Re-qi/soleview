#include "PathNormalize.h"

#include <QDir>
#include <QVector>

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace PathNormalize {

QString toLongPath(const QString &path)
{
    if (path.isEmpty()) {
        return path;
    }
#ifdef Q_OS_WIN
    // GetLongPathNameW 只认反斜杠形式；Qt 内部一律用 '/'，这里先转原生命名，
    // 拿到长名后再转回 Qt 形式，保证与 QFileInfo/目录扫描给出的串逐字可比。
    const QString native = QDir::toNativeSeparators(path);
    // 路径可能超过 MAX_PATH（\\?\ 前缀、深层目录）：按返回值逐步加长重试。
    // 先按 MAX_PATH 起算，足够绝大多数情况；不够时系统返回所需长度。
    wchar_t stackBuf[MAX_PATH];
    DWORD n = ::GetLongPathNameW(reinterpret_cast<const wchar_t *>(native.utf16()),
                                 stackBuf, MAX_PATH);
    if (n == 0) {
        // 不存在 / 不可访问 / 已是长名但系统拒绝：回退原路径，不改变调用方语义。
        return path;
    }
    if (n < MAX_PATH) {
        const QString out = QString::fromWCharArray(stackBuf, int(n));
        return QDir::fromNativeSeparators(out);
    }
    // 需要 n+1 个字符（含结尾 0）。
    QVector<wchar_t> buf(int(n) + 1);
    const DWORD n2 = ::GetLongPathNameW(
        reinterpret_cast<const wchar_t *>(native.utf16()), buf.data(), DWORD(buf.size()));
    if (n2 == 0 || n2 >= DWORD(buf.size())) {
        return path;
    }
    return QDir::fromNativeSeparators(QString::fromWCharArray(buf.constData(), int(n2)));
#else
    return path;
#endif
}

QString pathKey(const QString &path)
{
    QString key = toLongPath(path);
    if (key.isEmpty()) {
        return key;
    }
    key.replace(QLatin1Char('\\'), QLatin1Char('/'));
    // 同一路径不同写法（盘符大小写、文件名大小写）在 Windows 上是同一文件。
    return key.toLower();
}

bool samePath(const QString &a, const QString &b)
{
    if (a.isEmpty() || b.isEmpty()) {
        return a.isEmpty() && b.isEmpty();
    }
    return pathKey(a) == pathKey(b);
}

bool isUncPath(const QString &path)
{
    // 只认 "//server" / "\\\\server" 两种前缀；"///x" 这种畸形串与 "//?/C:/x"
    // 设备前缀不算网络共享（后者不是 SMB，误判会让调用方白白跳过后面的检查）。
    if (path.size() < 3) {
        return false;
    }
    const QChar a = path.at(0);
    const QChar b = path.at(1);
    const bool twoSlashes = (a == QLatin1Char('/') && b == QLatin1Char('/'))
                            || (a == QLatin1Char('\\') && b == QLatin1Char('\\'));
    if (!twoSlashes) {
        return false;
    }
    const QChar c = path.at(2);
    return c != QLatin1Char('/') && c != QLatin1Char('\\') && c != QLatin1Char('?');
}

}   // namespace PathNormalize
