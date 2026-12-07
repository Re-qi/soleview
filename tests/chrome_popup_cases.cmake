# 弹出菜单 / 上下悬浮铬件显隐隔离 · 回归用例表
#
# 由 CMakeLists.txt（注册 CTest）与 tests/chrome_popup_isolation.cmake（执行）共同 include，
# 避免「测试名列表」和「用例定义」两处漂移。
#
# 每个用例只用 MainWindow::runSmokeCommand 已有命令驱动真实显隐状态机，
# 断言全部来自 --smoke report 落盘的 Temp/zoom-report.txt（dock / top / popup 等字段），
# 截图只作辅助取证，不参与判定。
#   EXPECT1/EXPECT2 与 report 命令一一对应；EXPECT2 为空表示该用例只有一行报告。
#   额外 FILES 是命令顺带落盘的结构报告，用来证明菜单确实被构造并弹出。

function(soleview_chrome_case name smoke expect1 expect2)
    set(QV_CASE_${name}_SMOKE "${smoke}" PARENT_SCOPE)
    set(QV_CASE_${name}_EXPECT1 "${expect1}" PARENT_SCOPE)
    set(QV_CASE_${name}_EXPECT2 "${expect2}" PARENT_SCOPE)
    set(QV_CASE_${name}_FILES "${ARGN}" PARENT_SCOPE)
endfunction()

set(SOLEVIEW_CHROME_CASES
    baseline
    canvas_context_menu
    settings_combo_popup
    topbar_hamburger_menu
    topbar_menu_close
    settings_combo_close
    dock_locked
    dock_locked_with_canvas_menu
    dock_unlock_restores
    dock_hotzone_hover
    dock_keyboard_focus
    dock_slider_drag
    filmstrip_toggle
    filmstrip_navigation
    filmstrip_context_menu
    hud_tab_toggle
    hud_esc_priority
    hud_layer_esc_priority
    hud_deactivate
    hud_hist_fold_persist
    ctxmenu_default_grouping
    ctxmenu_quick_custom
    ctxmenu_quick_empty
    ctxmenu_mouse_close_window
    ctxmenu_mouse_quit
)

# 合成光标固定在窗口中央（1080x815），既不在顶栏 76px 热区，也不在底部 124px 热区。
# 这样 dockvis / top 的变化只能来自被测试的那一个条件，不会被真实鼠标位置干扰。

soleview_chrome_case(baseline
    "hover:540:400,report"
    "dock=0;dockvis=0;dockop=0.00;top=0;popup=0;popuptop=0;docklock=0;toplock=0"
    "")

# 画布中央右键：菜单必须真的开着（popup=1），且不是顶栏菜单（popuptop=0）；
# 底岛与顶栏都必须保持隐藏。
soleview_chrome_case(canvas_context_menu
    "hover:540:400,ctxmenu,report"
    "popup=1;popuptop=0;dock=0;dockvis=0;dockop=0.00;top=0"
    ""
    "Temp/ctxmenu-report.txt")

# 设置页 QComboBox 下拉：与底岛、顶栏都无关的第三方弹窗。
soleview_chrome_case(settings_combo_popup
    "hover:540:400,settingscombo:0:0,report"
    "popup=1;popuptop=0;top=0;dock=0;dockvis=0;dockop=0.00"
    ""
    "Temp/settings-combos.txt")

# 顶栏三横菜单：只认顶栏自有菜单的范围判断必须继续生效（top 保持可见），
# 同时不能把底岛误唤出来。
soleview_chrome_case(topbar_hamburger_menu
    "hover:540:400,hamburger,report"
    "popup=1;popuptop=1;top=2;dock=0;dockvis=0;dockop=0.00"
    "")

# 同一次运行里先记录「弹出时」再记录「关闭后」：theme: 会走 Theme::apply 的
# 收起全部弹出层路径，等价于用户按 Esc / 点击别处关闭菜单。
soleview_chrome_case(topbar_menu_close
    "hover:540:400,hamburger,report,theme:dark,report"
    "popup=1;popuptop=1;top=2;dockvis=0;dockop=0.00"
    "popup=0;popuptop=0;top=0;dock=0;dockvis=0;dockop=0.00")

soleview_chrome_case(settings_combo_close
    "hover:540:400,settingscombo:0:0,report,theme:dark,report"
    "popup=1;popuptop=0;top=0;dockvis=0;dockop=0.00"
    "popup=0;popuptop=0;top=0;dock=0;dockvis=0;dockop=0.00"
    "Temp/settings-combos.txt")

# 底栏原有合法保持条件：锁定、解锁、底部热区、键盘焦点、滑杆拖动。
soleview_chrome_case(dock_locked
    "hover:540:400,lockdock,report"
    "docklock=1;dock=2;dockvis=1;dockop=1.00;top=0;popup=0"
    "")

soleview_chrome_case(dock_locked_with_canvas_menu
    "hover:540:400,lockdock,ctxmenu,report"
    "popup=1;popuptop=0;docklock=1;dock=2;dockvis=1;dockop=1.00;top=0"
    ""
    "Temp/ctxmenu-report.txt")

soleview_chrome_case(dock_unlock_restores
    "hover:540:400,lockdock,unlockdock,report"
    "docklock=0;dock=0;dockvis=0;dockop=0.00;popup=0"
    "")

soleview_chrome_case(dock_hotzone_hover
    "hover:540:745,report"
    "dock=2;dockvis=1;dockop=1.00;top=0;popup=0"
    "")

soleview_chrome_case(dock_keyboard_focus
    "hover:540:400,ctrlfocus,report"
    "dock=2;dockvis=1;dockop=1.00;popup=0"
    "")

soleview_chrome_case(dock_slider_drag
    "hover:540:400,ctrldragstart,ctrldragto:2,report"
    "dock=2;dockvis=1;dockop=1.00;popup=0;docklock=0"
    "")

# The standard window's bottom island is 62 logical pixels from the window edge
# （底栏改 596x44 后从 72 变为 62：44 高 + 18 外边距）。
soleview_chrome_case(filmstrip_toggle
    "hover:540:400,lockdock,browser,report,browser,report"
    "filmstrip=1;filmcurrent=0;filminview=1;dockbottom=62;margins=0,0,0,0;dockvis=1"
    "filmstrip=0;dockbottom=62;margins=0,0,0,0;dockvis=1")

soleview_chrome_case(filmstrip_navigation
    "hover:540:400,browser,filmright,report,filmclick,report"
    "filmstrip=1;filmcurrent=1;filminview=1;dockvis=0"
    "filmstrip=1;filmcurrent=0;filminview=1;dockvis=0")

soleview_chrome_case(filmstrip_context_menu
    "hover:540:400,browser,ctxmenu,report"
    "filmstrip=1;popup=1;dockvis=0;top=0"
    ""
    "Temp/ctxmenu-report.txt")

# ===========================================================================
# 图片信息 HUD：Tab 双向开关走真实路由，
# Esc 优先、失活保持可见、直方图折叠跨切图；HUD 显隐不得误触发上下栏与托盘。
# ===========================================================================

# Tab 双向：第一次 tab 开（hud/menuhud 同步勾选），第二次 tab 关；
# 全程底岛/顶栏/缩略图托盘都保持隐藏（dockvis=0/top=0/filmstrip=0/popup=0）。
soleview_chrome_case(hud_tab_toggle
    "hover:540:400,tab,report,tab,report"
    "hud=1;menuhud=1;dockvis=0;top=0;popup=0;filmstrip=0"
    "hud=0;menuhud=0;dockvis=0;top=0;popup=0;filmstrip=0")

# Esc 优先：HUD 可见时第一次 Esc 只关 HUD 并消费该键——第二行报告存在本身就
# 证明窗口没有退出（esc_exit 默认 true，若 Esc 泄漏走退出规则进程就没了），
# 同时菜单勾选态被同步清理。
soleview_chrome_case(hud_esc_priority
    "hover:540:400,tab,report,esc,report"
    "hud=1;menuhud=1;winstate=0"
    "hud=0;menuhud=0;winstate=0")

# 失活保持可见：点桌面或切到别的应用时信息 HUD 与菜单勾选均保持不变，不自动收起。
soleview_chrome_case(hud_deactivate
    "hover:540:400,tab,report,deactivate,report"
    "hud=1;menuhud=1"
    "hud=1;menuhud=1")

# 直方图折叠跨切图：折叠后翻到下一张，折叠态保持（hudfold=1→1）且 HUD 不被关掉。
soleview_chrome_case(hud_hist_fold_persist
    "hover:540:400,info,histtoggle,report,next,report"
    "hud=1;hudfold=1;menuhud=1"
    "hud=1;hudfold=1;menuhud=1")

# ===========================================================================
# PSD 图层浮层（浮层标准统一 2026-11-14）：全屏打开图层浮层后，第一次 Esc 只
# 收起浮层（layers=1→0）且窗口保持全屏（winstate=8→8）——改前 Esc 会直接退出
# 全屏。用例夹具用版本管理内的分层 PSD（走 _PSD 通道，见 isolation 脚本）。
# ===========================================================================
soleview_chrome_case(hud_layer_esc_priority
    "hover:540:400,fullscreen,layers,report,esc,report"
    "layers=1;hud=0;winstate=4"
    "layers=0;hud=0;winstate=4")
set(QV_CASE_hud_layer_esc_priority_PSD "shell-ext/testdata/test-thumb.psd")

# ===========================================================================
# 应用内右键菜单（2026-11-14 全量配置修订）：三层收纳结构回归
# ===========================================================================

# 菜单必须真的弹出且不是顶栏菜单；结构报告（Temp/ctxmenu-report.txt）递归
# 导出首层与各层子菜单的标签/勾选/单选/可用态与几何，逐项验收用它断言。
# #88 起顶部快捷区可自定义：默认五项为 打开 / 复制 / 重命名 / 删除 / 设置，
# 「置顶」不在默认快捷区，因此仍留在正文（ctxbodytop=1）；「设置」在快捷区，
# 正文不再重复，但整条菜单必须仍然可达（ctxsettings=1）。
soleview_chrome_case(ctxmenu_default_grouping
    "hover:540:400,ctxmenu,report"
    "popup=1;popuptop=0;dock=0;dockvis=0;dockop=0.00;top=0;ctxquick=5;ctxquickids=open_image/copy_clipboard/rename_file/delete_file/settings;ctxdup=0;ctxbodytop=1;ctxsettings=1"
    ""
    "Temp/ctxmenu-report.txt")

# #88 自定义快捷区：改配置后快捷区顺序即配置顺序（信息 / 置顶），置顶从正文
# 消失（ctxbodytop=0），设置回到正文原位（ctxsettings=1），正文无重复（ctxdup=0）。
soleview_chrome_case(ctxmenu_quick_custom
    "hover:540:400,quickcfg:image_info/always_on_top,ctxmenu,report"
    "popup=1;ctxquick=2;ctxquickids=image_info/always_on_top;ctxdup=0;ctxbodytop=0;ctxsettings=1"
    ""
    "Temp/ctxmenu-report.txt")

# #88 显式清空快捷区：整行与下方分隔线一起消失（ctxquick=0），正文完整回退
# （置顶回到正文），设置仍在正文原位，正文依旧没有重复项。
soleview_chrome_case(ctxmenu_quick_empty
    "hover:540:400,quickcfg:empty,ctxmenu,report"
    "popup=1;ctxquick=0;ctxquickids=-;ctxdup=0;ctxbodytop=1;ctxsettings=1"
    ""
    "Temp/ctxmenu-report.txt")

# #85 端到端回归：用**真实鼠标事件**（QMouseEvent press+release）点击右键菜单底部
# 「关闭窗口」/「退出」，断言主窗口确实关闭（closed=1）。
# 与 ctxmenuenter 的关键区别：后者走 setActiveAction + 回车，**绕过** Qt 的鼠标命中
# 测试，所以旧用例一直测不出本缺陷。根因是 CtxMenu::sizeHint() 把菜单高度压到
# QMenu::sizeHint() 以下，Qt 的 actionAt 命中测试随之丢掉底部动作行。
# 这两个用例不走 report（窗口一关进程就退），断言全部落在 Temp/ctxclick-report.txt。
soleview_chrome_case(ctxmenu_mouse_close_window
    "hover:540:400,ctxmenuclick:close_window"
    ""
    ""
    "Temp/ctxclick-report.txt")

soleview_chrome_case(ctxmenu_mouse_quit
    "hover:540:400,ctxmenuclick:quit"
    ""
    ""
    "Temp/ctxclick-report.txt")
