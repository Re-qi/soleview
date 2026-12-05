#pragma once

// #25 D3-1 M1：统一流式行源（短方案 §5）。
//
// 所有「流式建层」格式的唯一出口：只吐紧密排列的行带（RGB888 或 RGBA8888），
// 不认识 TileStore、不认识 QWidget。M2/M3 新增 JpegRowPump/BmpRowPump/
// TiffStripRowPump 时不再复制第三条解码管线。
//
// 线程契约：在后台车道创建与读取；open() 只读文件头，readRows() 逐行 inflate。

#include <QColorSpace>
#include <QSize>
#include <QString>

#include <memory>

namespace TileRowPump {

// 与 RegionProvider/TileBuilder 共用的行带高度（256 行）。
constexpr int kBandRows = 256;

class RowPump
{
public:
    virtual ~RowPump() = default;

    // 打开并完成头解析；失败返回 false 并填 err。
    virtual bool open(QString *err) = 0;

    virtual QSize size() const = 0;

    // 源色彩空间；无效 == sRGB 直通（M1 的 PNG 仍由 tileEligible 排除 ICC）。
    virtual QColorSpace colorSpace() const { return QColorSpace(); }

    // 行带每像素字节数：3=RGB888，4=RGBA8888（内存序 R,G,B,A）。
    virtual int channels() const = 0;

    // 读至多 want 行到 dst（每行 width()*channels() 字节，紧密无 padding）。
    // 返回实际读到的行数；0=EOF；-1=错误（err 填原因）。
    virtual int readRows(int want, uchar *dst, QString *err) = 0;

    // 已读行里是否出现过 alpha<255（RGBA 头不等于真有透明像素）。
    virtual bool alphaSeen() const { return false; }
};

// PNG 逐行 inflate → 直接按目标通道装带，不整图驻留。
// wantAlpha=true 时保留 alpha 输出 4ch RGBA8888；否则不透明图输出 3ch RGB888
// （libpng 展开态直接进带缓冲，零额外拷贝，PBRMAX 不退化）。
class PngRowPump : public RowPump
{
public:
    PngRowPump(const QString &path, bool wantAlpha);
    ~PngRowPump() override;

    PngRowPump(const PngRowPump &) = delete;
    PngRowPump &operator=(const PngRowPump &) = delete;

    bool open(QString *err) override;
    QSize size() const override;
    QColorSpace colorSpace() const override;
    int channels() const override;
    int readRows(int want, uchar *dst, QString *err) override;
    bool alphaSeen() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace TileRowPump
