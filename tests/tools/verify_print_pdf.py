"""X-1 / #13 PDF 几何自动核验。

用法：python tests/tools/verify_print_pdf.py <pdf-dir>
读取 <pdf-dir>/expected.txt（由 soleview-print-pdf-probe 写出），
解析每份 PDF 的 MediaBox、内容流 cm 矩阵与裁切路径，核对：
  - 300 dpi 1:1 实际尺寸误差 <= 0.5 mm
  - MediaBox = 纸张 mm
  - 四边页边距生效（裁切区 = 可打印区）
  - 1:1 超边时图像仍为物理原尺寸且被裁切
  - 预览路径与直接打印路径几何一致（<= 0.1 mm 或 1 设备像素）
"""

import re
import sys
import zlib
from pathlib import Path

PT_PER_MM = 72.0 / 25.4
TOL_MM = 0.5
TOL_SAME_MM = 0.1


def mat_mul(m1, m2):
    """PDF 矩阵：(a,b,c,d,e,f)，cm 为 CTM = CTM * M。"""
    a1, b1, c1, d1, e1, f1 = m1
    a2, b2, c2, d2, e2, f2 = m2
    return (
        a1 * a2 + c1 * b2,
        b1 * a2 + d1 * b2,
        a1 * c2 + c1 * d2,
        b1 * c2 + d1 * d2,
        a1 * e2 + c1 * f2 + e1,
        b1 * e2 + d1 * f2 + f1,
    )


def xform(m, x, y):
    a, b, c, d, e, f = m
    return (a * x + c * y + e, b * x + d * y + f)


def bbox(points):
    return (min(p[0] for p in points), min(p[1] for p in points),
            max(p[0] for p in points), max(p[1] for p in points))


def parse_content(pdf_bytes):
    """返回 (image_bbox_pt, clip_bbox_pt)，单位 pt，原点左下。"""
    media = re.search(rb"/MediaBox\s*\[\s*([\d.-]+)\s+([\d.-]+)\s+([\d.-]+)\s+([\d.-]+)\s*\]",
                      pdf_bytes)
    if not media:
        raise RuntimeError("MediaBox not found")
    page = tuple(float(media.group(i)) for i in range(1, 5))

    streams = []
    for m in re.finditer(rb"stream\r?\n", pdf_bytes):
        start = m.end()
        end = pdf_bytes.find(b"endstream", start)
        if end < 0:
            continue
        raw = pdf_bytes[start:end]
        try:
            dec = zlib.decompress(raw)
        except Exception:
            dec = raw
        if b" cm" in dec and b" Do" in dec:
            streams.append(dec)
    if not streams:
        raise RuntimeError("content stream with cm/Do not found")
    stream = streams[-1]

    identity = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)
    ctm = identity
    stack = []
    images = []
    clips = []
    path = []
    tokens = re.findall(
        rb"/[A-Za-z0-9]+|[-\d.]+|[qQ]|W\*|cm|Do|m|l|h|n", stream)
    i = 0
    while i < len(tokens):
        t = tokens[i]
        if t == b"q":
            stack.append(ctm)
        elif t == b"Q":
            if stack:
                ctm = stack.pop()
        elif t == b"cm":
            nums = []
            j = i - 1
            while j >= 0 and len(nums) < 6 and re.fullmatch(rb"[-\d.]+", tokens[j]):
                nums.insert(0, float(tokens[j]))
                j -= 1
            if len(nums) == 6:
                ctm = mat_mul(ctm, tuple(nums))
        elif t == b"m" or t == b"l":
            # 紧跟的两个数是路径点（可能与 cm 共用 token 流）。
            nums = []
            j = i - 1
            while j >= 0 and len(nums) < 2 and re.fullmatch(rb"[-\d.]+", tokens[j]):
                nums.insert(0, float(tokens[j]))
                j -= 1
            if len(nums) == 2:
                path.append(xform(ctm, nums[0], nums[1]))
        elif t == b"W*":
            if path:
                clips.append(bbox(path))
            path = []
        elif t.startswith(b"/Im") and i + 1 < len(tokens) and tokens[i + 1] == b"Do":
            images.append(bbox([xform(ctm, 0, 0), xform(ctm, 1, 0),
                                xform(ctm, 0, 1), xform(ctm, 1, 1)]))
        i += 1

    if not images:
        raise RuntimeError("image Do not found in content stream")
    return page, images[-1], (clips[-1] if clips else None)


def within(a, b, tol=TOL_MM):
    return abs(a - b) <= tol


def main():
    if len(sys.argv) < 2:
        print("usage: verify_print_pdf.py <pdf-dir>")
        return 2
    root = Path(sys.argv[1])
    lines = (root / "expected.txt").read_text(encoding="utf-8").splitlines()
    cases = {}
    same = None
    for line in lines:
        parts = line.split("|")
        if parts[0] == "same":
            same = list(map(float, parts[1:]))
        else:
            cases[parts[0]] = list(map(float, parts[1:]))

    failures = []

    def check(cond, msg):
        if not cond:
            failures.append(msg)
        print(("PASS " if cond else "FAIL ") + msg)

    for name, exp in cases.items():
        pdf = root / (name + ".pdf")
        page, image, clip = parse_content(pdf.read_bytes())
        paper_w, paper_h, ix, iy, iw, ih, pl, pt, pr, pb, is_clipped = exp
        pw_pt, ph_pt = paper_w * PT_PER_MM, paper_h * PT_PER_MM
        check(within(page[2] - page[0], pw_pt, 0.5)
              and within(page[3] - page[1], ph_pt, 0.5),
              f"{name}: MediaBox {page[2]:.2f}x{page[3]:.2f}pt ~= {paper_w:g}x{paper_h:g}mm")

        x_mm = (image[0] - page[0]) / PT_PER_MM
        y_mm = (page[3] - image[3]) / PT_PER_MM   # 上边距（PDF 左下原点 → 翻转）
        w_mm = (image[2] - image[0]) / PT_PER_MM
        h_mm = (image[3] - image[1]) / PT_PER_MM
        check(within(w_mm, iw, TOL_MM) and within(h_mm, ih, TOL_MM),
              f"{name}: image {w_mm:.3f}x{h_mm:.3f}mm ~= expected {iw:.3f}x{ih:.3f}mm")
        check(within(x_mm, ix, TOL_MM) and within(y_mm, iy, TOL_MM),
              f"{name}: image at ({x_mm:.3f},{y_mm:.3f})mm ~= ({ix:.3f},{iy:.3f})mm")

        if name in ("margins", "clipped") and clip:
            cl, ct = (clip[0] - page[0]) / PT_PER_MM, (page[3] - clip[3]) / PT_PER_MM
            cr, cb = (clip[2] - page[0]) / PT_PER_MM, (page[3] - clip[1]) / PT_PER_MM
            check(within(cl, pl, TOL_MM) and within(ct, pt, TOL_MM)
                  and within(cr, pr, TOL_MM) and within(cb, pb, TOL_MM),
                  f"{name}: clip ({cl:.2f},{ct:.2f},{cr:.2f},{cb:.2f}) "
                  f"~= printable ({pl:g},{pt:g},{pr:g},{pb:g}) mm")
        if is_clipped:
            check(w_mm > (pr - pl) + TOL_MM,
                  f"{name}: 1:1 oversize kept physical size (no silent shrink)")

    if same:
        ax, ay, aw, ah, bx, by, bw, bh = same
        _, img1, _ = parse_content((root / "preview-path.pdf").read_bytes())
        _, img2, _ = parse_content((root / "direct-path.pdf").read_bytes())
        d = [abs((img1[k] - img2[k]) / PT_PER_MM) for k in range(4)]
        check(max(d) <= TOL_SAME_MM,
              f"preview vs direct: max delta {max(d):.4f}mm <= {TOL_SAME_MM}mm "
              f"(sizes {aw:.3f}x{ah:.3f} vs {bw:.3f}x{bh:.3f}mm expected)")

    if failures:
        print(f"RESULT: FAIL ({len(failures)} checks)")
        return 1
    print("RESULT: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
