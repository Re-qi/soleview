#!/usr/bin/env bash
# 把 SoleView 装进系统应用菜单（GNOME / MATE / Cinnamon / Xfce / KDE 通用）。
#
# 只装「启动器 + 图标 + .desktop」三样，不动构建产物：启动器指向 build/soleview，
# 重新编译后菜单里运行的就是新版本。
#
# 用法：
#   sudo packaging/linux/install-desktop.sh              # 安装
#   sudo packaging/linux/install-desktop.sh --uninstall  # 卸载（只删这三样）
#
# 环境变量：
#   SOLEVIEW_BIN     可执行文件路径，默认 <repo>/build/soleview
#   SOLEVIEW_QT_DIR  Qt 前缀目录，默认 /opt/Qt/6.11.2/gcc_arm64（写进启动器的默认值）
#
# 依赖：ImageMagick（`convert`，用于从 resources/soleview.ico 拆各尺寸 PNG）。
#       仅安装阶段需要；想把 .ico 预转换成 PNG 放进仓库的话可以彻底去掉这一依赖。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
QT_DIR="${SOLEVIEW_QT_DIR:-/opt/Qt/6.11.2/gcc_arm64}"
BIN="${SOLEVIEW_BIN:-${ROOT}/build/soleview}"
ICO="${ROOT}/resources/soleview.ico"

BIN_DIR="/usr/local/bin"
APPS_DIR="/usr/share/applications"
ICON_ROOT="/usr/share/icons/hicolor"
DESKTOP_FILE="${APPS_DIR}/soleview.desktop"
LAUNCHER="${BIN_DIR}/soleview"

refresh_caches() {
  command -v update-desktop-database >/dev/null && update-desktop-database "${APPS_DIR}" || true
  command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -f -t "${ICON_ROOT}" 2>/dev/null || true
}

if [[ "${1:-}" == "--uninstall" ]]; then
  rm -f "${DESKTOP_FILE}" "${LAUNCHER}"
  for d in "${ICON_ROOT}"/*/apps/soleview.png; do
    [[ -e "$d" ]] && rm -f "$d"
  done
  refresh_caches
  echo "已从应用菜单移除 SoleView"
  exit 0
fi

[[ -x "${BIN}" ]] || { echo "找不到可执行文件 ${BIN}，请先构建（见 docs/LINUX.md）" >&2; exit 1; }
[[ -f "${ICO}" ]] || { echo "找不到图标 ${ICO}" >&2; exit 1; }
command -v convert >/dev/null || { echo "缺少 ImageMagick（convert），无法从 .ico 拆尺寸：apt install imagemagick" >&2; exit 1; }

# ---------- 1. 启动器 ----------
# .desktop 的 Exec 写不了多行 shell，把环境准备收进一个薄启动器。
# 注意 QT_DIR/BIN 用 ${VAR:-default} 展开而不是直接写死：重编译后无需重装菜单项。
cat > "${LAUNCHER}" <<EOF
#!/usr/bin/env bash
# SoleView 启动器（由 packaging/linux/install-desktop.sh 生成）
set -euo pipefail
QT_DIR="\${SOLEVIEW_QT_DIR:-${QT_DIR}}"
BIN="\${SOLEVIEW_BIN:-${BIN}}"
export LD_LIBRARY_PATH="\${QT_DIR}/lib\${LD_LIBRARY_PATH:+:\${LD_LIBRARY_PATH}}"
export QT_PLUGIN_PATH="\${QT_DIR}/plugins\${QT_PLUGIN_PATH:+:\${QT_PLUGIN_PATH}}"
export QT_QPA_PLATFORM="\${QT_QPA_PLATFORM:-xcb}"
exec "\${BIN}" "\$@"
EOF
chmod 0755 "${LAUNCHER}"

# ---------- 2. 图标：从 Windows .ico 拆出各尺寸 PNG ----------
# hicolor 主题按尺寸分目录；缺哪个尺寸，菜单/任务栏会拿相邻尺寸缩放，小尺寸下发虚。
for size in 16 20 24 32 40 48 64 128 256; do
  idx=""
  case "$size" in
    16) idx=0;; 20) idx=1;; 24) idx=2;; 32) idx=3;;
    40) idx=4;; 48) idx=5;; 64) idx=6;; 128) idx=7;; 256) idx=8;;
  esac
  out_dir="${ICON_ROOT}/${size}x${size}/apps"
  install -d "${out_dir}"
  convert "${ICO}[${idx}]" "${out_dir}/soleview.png"
  chmod 0644 "${out_dir}/soleview.png"
done

# ---------- 3. 菜单项 ----------
# Exec/TryExec 用绝对路径：菜单宿主进程的 PATH 未必含 /usr/local/bin，
# 一旦 TryExec 解析失败，桌面规范要求把整条入口隐藏——表现就是「装了但菜单里看不到」。
cat > "${DESKTOP_FILE}" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=SoleView
GenericName=Image Viewer
GenericName[zh_CN]=图片查看器
Comment=Fast image viewer with RAW, HEIF, JXL, PSD and panorama support
Comment[zh_CN]=支持 RAW / HEIF / JXL / PSD 与全景图的快速看图器
Exec=${LAUNCHER} %F
TryExec=${LAUNCHER}
Icon=soleview
Terminal=false
StartupNotify=true
StartupWMClass=SoleView
Categories=Graphics;Viewer;Photography;
Keywords=image;viewer;photo;raw;heif;jxl;webp;psd;panorama;
Keywords[zh_CN]=图片;看图;照片;缩略图;全景;
MimeType=image/png;image/jpeg;image/gif;image/bmp;image/tiff;image/webp;image/x-icon;image/svg+xml;image/avif;image/heic;image/heif;image/x-jxl;image/x-exr;image/x-canon-cr2;image/x-canon-cr3;image/x-nikon-nef;image/x-sony-arw;image/x-adobe-dng;image/vnd.adobe.photoshop;
EOF
chmod 0644 "${DESKTOP_FILE}"

# ---------- 4. 刷新缓存 ----------
refresh_caches

echo "安装完成："
echo "  菜单项  ${DESKTOP_FILE}"
echo "  启动器  ${LAUNCHER}  ->  ${BIN}"
echo "  图标    ${ICON_ROOT}/{16,20,24,32,40,48,64,128,256}/apps/soleview.png"
echo "终端里也可直接敲：soleview 图片路径"
echo "设为默认看图程序：xdg-mime default soleview.desktop image/png（逐个 MIME 设置）"
