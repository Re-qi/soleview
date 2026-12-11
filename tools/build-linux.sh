#!/usr/bin/env bash
# SoleView Linux 构建脚本（Ubuntu 24.04 / aarch64 实测；x86_64 把 QT_ARCH 改为 linux_gcc_64）。
#
# 用法：
#   tools/build-linux.sh              # 装依赖（需 root）后配置 + 编译
#   QT_ARCH=linux_gcc_64 tools/build-linux.sh
#   SOLEVIEW_QT_DIR=/opt/Qt/6.11.2/gcc_64 BUILD_DIR=build tools/build-linux.sh
#
# 环境变量：
#   QT_VERSION      默认 6.11.2
#   QT_ARCH         默认 linux_gcc_arm64
#   SOLEVIEW_QT_DIR Qt 前缀目录，默认 /opt/Qt/<ver>/<arch>
#   BUILD_DIR       默认 <repo>/build
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
QT_VERSION="${QT_VERSION:-6.11.2}"
QT_ARCH="${QT_ARCH:-linux_gcc_arm64}"
QT_DIR="${SOLEVIEW_QT_DIR:-/opt/Qt/${QT_VERSION}/${QT_ARCH}}"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build}"

echo "==> 1/4 Qt ${QT_VERSION} (${QT_ARCH})"
if [[ ! -d "${QT_DIR}" ]]; then
  echo "    未找到 ${QT_DIR}，用 aqtinstall 安装到 /opt/Qt"
  python3 -m pip install --quiet --index-url https://pypi.org/simple aqtinstall
  # 官方 linux_* 包不含 LinguistTools，翻译由系统 lrelease 兜底（见 CMakeLists.txt）
  case "${QT_ARCH}" in
    *arm64*) QT_HOST="linux_arm64" ;;
    *)       QT_HOST="linux" ;;
  esac
  python3 -m aqt install-qt "${QT_HOST}" desktop "${QT_VERSION}" "${QT_ARCH}" \
      -O /opt/Qt -m qtimageformats
fi

echo "==> 2/4 系统依赖"
if command -v apt-get >/dev/null; then
  apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config \
    libraw-dev libheif-dev libwebp-dev libopenjp2-7-dev libtiff-dev libjpeg-dev \
    libpng-dev zlib1g-dev libarchive-dev libjxl-dev libopenexr-dev \
    libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0 \
    libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 \
    libxkbcommon-x11-0 libgl1-mesa-dri libfontconfig1 fonts-noto-cjk \
    qt6-l10n-tools \
    libheif-plugin-libde265 libheif-plugin-dav1d libheif-plugin-ffmpegdec >/dev/null
else
  echo "    非 apt 系统：请自行安装上面的依赖（Qt 6.11、libraw、libheif、libjxl、libwebp、libtiff、libarchive）"
fi

echo "==> 3/4 配置与编译"
cmake -S "${ROOT}" -B "${BUILD_DIR}" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_TESTING=ON \
      -DCMAKE_PREFIX_PATH="${QT_DIR}"
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "==> 4/4 完成"
ls -lh "${BUILD_DIR}/soleview"
echo
echo "运行：LD_LIBRARY_PATH=${QT_DIR}/lib ${BUILD_DIR}/soleview <图片>"
echo "测试：LD_LIBRARY_PATH=${QT_DIR}/lib ctest --test-dir ${BUILD_DIR} -j4"
echo "装进菜单：sudo ${ROOT}/packaging/linux/install-desktop.sh"
