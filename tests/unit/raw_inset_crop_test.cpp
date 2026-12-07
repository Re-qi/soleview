// 机身有效画幅（LibRaw raw_inset_crops[0]）→ params.cropbox 换算与守卫单测。
//
// 坐标系与守卫口径由 60+ 个真实 RAW 样本实测得出（不是推测）：
//   * raw_inset_crops[0] 是**传感器原始坐标**（含 left_margin / top_margin）——
//     实测所有带 margin 的机种都是「raw 坐标成立、去边距活动区坐标不成立」。
//   * params.cropbox 是 (x, y, w, h)，x/y 为**去边距后的活动区相对坐标**
//     （= cleft - left_margin），[2]/[3] 是宽高而非 x2/y2。实测把 [2..3] 当
//     x2/y2 填会得到 7020x4680（多裁一圈），按宽高填才得到正确的 7008x4672。
//   * cropbox 在旋转之前生效，sizes.flip 由 libraw 处理，无需按 flip 换算
//     （实测 flip=5/6 的机种裁切后方向与尺寸都正确）。
//
// 本单测覆盖：Sony ARW 真实样本、Canon 带 margin 样本、flip=5/6 样本、
// 边界保护、非法 inset、全幅 crop 不误裁。
#include "RawImageLoader.h"

#include <QCoreApplication>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    } else {
        std::printf("OK: %s\n", what);
    }
}

struct Crop {
    bool apply;
    unsigned cb[4];
};

Crop run(int rawW, int rawH, int left, int top, int actW, int actH,
         int cleft, int ctop, int cw, int ch)
{
    Crop c{false, {0, 0, 0, 0}};
    c.apply = computeRawInsetCropbox(rawW, rawH, left, top, actW, actH,
                                     cleft, ctop, cw, ch, c.cb);
    return c;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    // ------------------------------------------------------------------
    // 1. 本单核心：Sony A7 IV Lossless ARW（DSC02598.ARW 实测字段）
    //    传感器区 7168x5120，inset=12,8,7008,4672，无 margin。
    //    期望裁到 7008x4672（真实有效画幅），而不是 7168x5120（右侧 160px、
    //    底边 448px 黑边）。
    // ------------------------------------------------------------------
    {
        const Crop c = run(7168, 5120, 0, 0, 7168, 5120, 12, 8, 7008, 4672);
        check(c.apply, "Sony ARW：inset 合法，裁切生效");
        check(c.cb[0] == 12 && c.cb[1] == 8, "Sony ARW：cropbox x/y = cleft/ctop（无 margin）");
        // 关键：[2]/[3] 必须是宽高，不是 x2/y2（7020/4680 是错的）
        check(c.cb[2] == 7008 && c.cb[3] == 4672,
              "Sony ARW：cropbox[2]/[3] 是宽高 7008x4672，不是 x2/y2");
    }

    // ------------------------------------------------------------------
    // 2. 带 margin 的 Canon 机种：cropbox x/y 必须是**活动区相对**坐标
    //    RAW_CANON_1DM2.CR2 实测：raw=3596x2360 left=74 top=12 w=3522 h=2348
    //    inset=84,20,3504,2335 → cropbox 必须是 (10, 8, 3504, 2335)。
    //    若误按 raw 坐标填 (84,20) 会裁成 3438x2328（多裁 66px/7px）。
    // ------------------------------------------------------------------
    {
        const Crop c = run(3596, 2360, 74, 12, 3522, 2348, 84, 20, 3504, 2335);
        check(c.apply, "Canon 1DM2（带 margin）：裁切生效");
        check(c.cb[0] == 10 && c.cb[1] == 8,
              "Canon 1DM2：cropbox x/y 已扣除 margin（84-74=10, 20-12=8）");
        check(c.cb[2] == 3504 && c.cb[3] == 2335, "Canon 1DM2：cropbox 宽高 = inset 宽高");
    }

    // ------------------------------------------------------------------
    // 3. flip=5 / flip=6 机种：cropbox 在旋转之前生效，无需按 flip 换算，
    //    宽高原样透传即可（libraw 自己按 flip 输出旋转后的尺寸）。
    //    RAW_CANON_1DMARK3.CR2 实测 flip=5；RAW_CANON_G9.CR2 实测 flip=6。
    // ------------------------------------------------------------------
    {
        // 1DMARK3：raw=3984x2622 left=76 top=20 w=3908 h=2600 inset=88,26,3888,2591
        const Crop c5 = run(3984, 2622, 76, 20, 3908, 2600, 88, 26, 3888, 2591);
        check(c5.apply, "Canon 1DMARK3（flip=5）：裁切生效");
        check(c5.cb[0] == 12 && c5.cb[1] == 6 && c5.cb[2] == 3888 && c5.cb[3] == 2591,
              "Canon 1DMARK3（flip=5）：宽高原样透传，不按 flip 换算");
        // G9：raw=4104x3048 left=48 top=12 w=4032 h=3024 inset=64,24,4000,3000
        const Crop c6 = run(4104, 3048, 48, 12, 4032, 3024, 64, 24, 4000, 3000);
        check(c6.apply, "Canon G9（flip=6）：裁切生效");
        check(c6.cb[0] == 16 && c6.cb[1] == 12 && c6.cb[2] == 4000 && c6.cb[3] == 3000,
              "Canon G9（flip=6）：宽高原样透传，不按 flip 换算");
    }

    // ------------------------------------------------------------------
    // 4. 全幅 crop 一律不裁（严防误裁本来就正常的相机 RAW）
    //    RAW_CANON_POWERSHOT_A3200IS_CHDK.DNG 实测 inset == 活动区。
    // ------------------------------------------------------------------
    {
        const Crop c = run(4416, 3296, 96, 56, 4320, 3240, 96, 56, 4320, 3240);
        check(!c.apply, "全幅 crop（inset == 活动区）：不裁切");
        check(c.cb[0] == 0 && c.cb[1] == 0 && c.cb[2] == 0 && c.cb[3] == 0,
              "全幅 crop：cropbox 不被写入");
    }

    // ------------------------------------------------------------------
    // 5. 非法 inset：宽高为 0（LibRaw 用 65535/0 表示「无 inset」）
    //    RAW_CANON_POWERSHOT_SX110IS_CHDK.CR2 实测 inset=65535,65535,0,0
    // ------------------------------------------------------------------
    {
        const Crop c = run(3720, 2772, 6, 12, 3684, 2760, 65535, 65535, 0, 0);
        check(!c.apply, "非法 inset（宽高为 0）：不裁切");
        const Crop c2 = run(3720, 2772, 6, 12, 3684, 2760, 0, 0, 0, 0);
        check(!c2.apply, "零尺寸 inset：不裁切");
        const Crop c3 = run(3720, 2772, 6, 12, 3684, 2760, 0, 0, -100, -100);
        check(!c3.apply, "负尺寸 inset：不裁切");
    }

    // ------------------------------------------------------------------
    // 6. 边界保护：inset 越界一律不裁（宁可留黑边也不瞎裁）
    // ------------------------------------------------------------------
    {
        // 超出传感器原始区
        const Crop a = run(7168, 5120, 0, 0, 7168, 5120, 12, 8, 7200, 4672);
        check(!a.apply, "inset 宽超出传感器区：不裁切");
        const Crop b = run(7168, 5120, 0, 0, 7168, 5120, 12, 8, 7008, 5200);
        check(!b.apply, "inset 高超出传感器区：不裁切");
        // 负起点
        const Crop c = run(7168, 5120, 0, 0, 7168, 5120, -4, 8, 7008, 4672);
        check(!c.apply, "inset 起点为负：不裁切");
        // 起点落在 margin 之内（不在有效活动区里）
        const Crop d = run(3596, 2360, 74, 12, 3522, 2348, 10, 20, 3504, 2335);
        check(!d.apply, "inset 起点早于 margin（不在活动区内）：不裁切");
        // 右/下边缘越过活动区边界
        const Crop e = run(3596, 2360, 74, 12, 3522, 2348, 84, 20, 3600, 2335);
        check(!e.apply, "inset 右边缘越过活动区：不裁切");
    }

    // ------------------------------------------------------------------
    // 7. 退化尺寸：raw / 活动区尺寸非法时不裁
    // ------------------------------------------------------------------
    {
        check(!run(0, 5120, 0, 0, 7168, 5120, 12, 8, 7008, 4672).apply,
              "raw 宽为 0：不裁切");
        check(!run(7168, 5120, 0, 0, 0, 5120, 12, 8, 7008, 4672).apply,
              "活动区宽为 0：不裁切");
        check(!run(7168, 5120, -1, 0, 7168, 5120, 12, 8, 7008, 4672).apply,
              "margin 为负：不裁切");
        // cropbox 传空指针也不能崩
        check(computeRawInsetCropbox(7168, 5120, 0, 0, 7168, 5120, 12, 8, 7008, 4672,
                                     nullptr),
              "cropbox 传 nullptr：仍返回 true 且不崩溃");
    }

    // ------------------------------------------------------------------
    // 8. 只裁单边也生效（宽或高任一严格小于活动区即可）
    // ------------------------------------------------------------------
    {
        // 仅右侧有黑边
        const Crop c = run(7168, 5120, 0, 0, 7168, 5120, 0, 0, 7008, 5120);
        check(c.apply, "仅宽小于活动区（右侧黑边）：裁切生效");
        check(c.cb[2] == 7008 && c.cb[3] == 5120, "仅宽裁切：宽高正确");
        // 仅底边有黑边
        const Crop d = run(7168, 5120, 0, 0, 7168, 5120, 0, 0, 7168, 4672);
        check(d.apply, "仅高小于活动区（底边黑边）：裁切生效");
        check(d.cb[2] == 7168 && d.cb[3] == 4672, "仅高裁切：宽高正确");
    }

    std::printf("RESULT: %s (%d failures)\n", g_failures ? "FAILED" : "PASSED",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
