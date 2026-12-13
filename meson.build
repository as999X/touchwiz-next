project('goya-desktop', 'c', version: '1.0-alpha6', default_options: ['c_std=gnu11', 'warning_level=1', 'optimization=2'])
# snprintf into fixed buffers cuts long text on purpose
add_project_arguments('-Wno-format-truncation', language: 'c')
add_project_arguments('-DWLR_USE_UNSTABLE', '-Wno-unused-parameter', '-Wno-missing-field-initializers', language: 'c')
scanner = find_program('wayland-scanner')
protos = []
foreach x : ['xdg-shell', 'wlr-layer-shell-unstable-v1']
  xml = files('protocols' / x + '.xml')
  protos += custom_target(x + '-h', input: xml, output: x + '-protocol.h', command: [scanner, 'server-header', '@INPUT@', '@OUTPUT@'])
  protos += custom_target(x + '-c', input: xml, output: x + '-protocol.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
endforeach
deps = [dependency('wlroots-0.18'), dependency('wayland-server'), dependency('xkbcommon'), dependency('cairo'),
  dependency('pangocairo'), dependency('gdk-pixbuf-2.0'), dependency('libdrm'), dependency('pixman-1'),
  dependency('xcb'), dependency('gio-2.0'), dependency('threads'), meson.get_compiler('c').find_library('m'), meson.get_compiler('c').find_library('crypt'), dependency('libjpeg')]
executable('goya-desktop', 'src/main.c', 'src/views.c', 'src/input.c', 'src/im.c', 'src/apps.c', 'src/ui.c', 'src/notify.c', 'src/tw.c', 'src/lock.c', 'src/kbd.c', 'src/osk.c', 'src/boot.c', 'src/cachekeep.c', 'src/cast.c', 'lib/tw_i18n.c', protos,
  dependencies: deps, install: true)
executable('tabwiz-lookd', 'src/lookd.c', install: true)
executable('goya-sounds', 'src/sounds.c', dependencies: [dependency('gstreamer-1.0'), dependency('gstreamer-app-1.0'), meson.get_compiler('c').find_library('dl', required: false)], install: true)

# libtw: the shared library of the TabWizDE apps (C, no GTK, no Python)
cprotos = []
foreach x : ['xdg-shell', 'text-input-unstable-v3']
  xml = files('protocols' / x + '.xml')
  cprotos += custom_target(x + '-client-h', input: xml, output: x + '-client-protocol.h', command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
  cprotos += custom_target(x + '-client-c', input: xml, output: x + '-client-protocol.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
endforeach
twdeps = [dependency('wayland-client'), dependency('xkbcommon'), dependency('cairo'), dependency('pangocairo'),
  dependency('libcurl'), dependency('json-c'), dependency('gstreamer-1.0'), dependency('gstreamer-app-1.0'), dependency('gstreamer-video-1.0'),
  dependency('libjpeg'), dependency('gio-2.0'), dependency('gdk-pixbuf-2.0'), dependency('threads'), meson.get_compiler('c').find_library('m')]
libtw = shared_library('tw', 'lib/tw_wl.c', 'lib/tw_draw.c', 'lib/tw_ui.c', 'lib/tw_net.c', 'lib/tw_video.c', 'lib/tw_util.c', 'lib/tw_media.c', 'lib/tw_looks.c', 'lib/tw_i18n.c', cprotos,
  dependencies: twdeps, include_directories: include_directories('lib'), install: true, install_dir: get_option('prefix') / 'lib')
tw = declare_dependency(link_with: libtw, include_directories: include_directories('lib'), dependencies: twdeps)
capps = {
  'goya-tw-test': ['capps/goya-tw-test.c'],
  'goya-youtube': ['capps/youtube/main.c', 'capps/youtube/servers.c'],
  'goya-gamehub': ['capps/gamehub/main.c', 'capps/gamehub/controls.c'],
  'goya-video': ['capps/video/main.c'],
  'goya-volume': ['capps/volume/main.c'],
  'goya-calculator': ['capps/calculator/main.c'],
  'goya-memo': ['capps/memo/main.c'],
  'goya-alarm': ['capps/alarm/main.c'],
  'goya-calendar': ['capps/calendar/main.c'],
  'goya-easter': ['capps/easter/main.c'],
  'goya-soundtest': ['capps/soundtest/main.c'],
  'goya-photopick': ['capps/photopick/main.c'],
  'goya-camera': ['capps/camera/main.c'],
  'goya-photoeditor': ['capps/photoeditor/main.c'],
  'goya-gallery': ['capps/gallery/main.c'],
  'goya-musichub': ['capps/musichub/main.c', 'capps/youtube/servers.c'],
  'goya-allshare': ['capps/allshare/main.c'],
  'goya-weather': ['capps/weather/main.c'],
  'goya-worldclock': ['capps/worldclock/main.c'],
  'goya-videohub': ['capps/videohub/main.c'],
  'goya-store': ['capps/store/main.c'],
  'goya-ramwarn': ['capps/ramwarn/main.c'],
  'goya-lockstyle': ['capps/lockstyle/main.c'],
  'goya-themes': ['capps/themes/main.c'],
  'goya-search': ['capps/search/main.c'],
  'goya-wallpaper': ['capps/wallpaper/main.c'],
  'goya-ai': ['capps/ai/main.c'],
  'goya-translate': ['capps/translate/main.c'],
  'goya-powercloud': ['capps/powercloud/main.c'],
  'goya-setup': ['capps/setup/main.c'],
}
foreach name, srcs : capps
  executable(name, srcs, dependencies: tw, install: true, install_rpath: get_option('prefix') / 'lib')
endforeach
# the music player reads tags and covers with the GStreamer discoverer
# My Files asks GIO which apps open a file (Open with)
executable('goya-myfiles', 'capps/myfiles/main.c', dependencies: [tw, dependency('gio-unix-2.0')], install: true, install_rpath: get_option('prefix') / 'lib')
executable('goya-terminal', 'capps/terminal/main.c', dependencies: [tw, dependency('vterm'), meson.get_compiler('c').find_library('util')], install: true, install_rpath: get_option('prefix') / 'lib')
executable('goya-settings', 'capps/settings/main.c', dependencies: [tw, meson.get_compiler('c').find_library('crypt')], install: true, install_rpath: get_option('prefix') / 'lib')
executable('goya-music', 'capps/music/main.c', dependencies: [tw, dependency('gstreamer-pbutils-1.0')], install: true, install_rpath: get_option('prefix') / 'lib')
# AllShare Play on other desktops (Phosh, Sway): screencopy + its own touch screen and keyboard (/dev/uinput)
sc_xml = files('protocols/wlr-screencopy-unstable-v1.xml')
sc_src = [custom_target('sc-client-h', input: sc_xml, output: 'wlr-screencopy-unstable-v1-client-protocol.h', command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('sc-client-c', input: sc_xml, output: 'wlr-screencopy-unstable-v1-protocol.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
executable('goya-castd', 'capps/allshare/castd.c', sc_src, dependencies: [dependency('wayland-client'), dependency('pixman-1'), dependency('libjpeg'), dependency('threads'), meson.get_compiler('c').find_library('m')], install: true)
# Phosh: its "portrait" (270) is upside down on this landscape screen; goya-rotfix turns it into 90
om_xml = files('protocols/wlr-output-management-unstable-v1.xml')
om_src = [custom_target('om-client-h', input: om_xml, output: 'wlr-output-management-unstable-v1-client-protocol.h', command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('om-client-c', input: om_xml, output: 'wlr-output-management-unstable-v1-protocol.c', command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
executable('goya-rotfix', 'capps/allshare/rotfix.c', om_src, dependencies: [dependency('wayland-client')], install: true)
# live wallpapers of the lock screen: raw pictures for the desktop (TabWizDE's looping pictures or the user's videos)
executable('goya-livewall', 'capps/livewall/main.c', dependencies: [dependency('gstreamer-1.0'), dependency('gstreamer-app-1.0')], install: true)
