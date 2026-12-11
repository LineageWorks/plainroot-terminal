project('plainroot-terminal', 'cpp', version: '0.1.0', meson_version: '>=1.3',
        default_options: ['cpp_std=c++23', 'warning_level=3'])
glib = dependency('glib-2.0', version: '>=2.66')
gio = dependency('gio-2.0', version: '>=2.66')
fribidi = dependency('fribidi')
toolkit = dependency('plainroot-toolkit', version: '>= 0.32.2')
ui = dependency('plainroot-ui', version: '>= 0.52.0')
render = dependency('plainroot-render')
image = dependency('plainroot-image')
core = dependency('plainroot-core')
i18n = dependency('plainroot-i18n')
util = meson.get_compiler('cpp').find_library('util', required: false)
threads = dependency('threads')
terminal = get_option('terminal')
ghostty = disabler()
if terminal.allowed()
  ghostty = dependency('libghostty-vt', version: '>=1.0.2', required: false)
  if not ghostty.found()
    ghostty = dependency('libghostty-vt-static', version: '>=1.0.2',
                         static: true, required: terminal)
  endif
endif
src = include_directories('src')

pty_test = executable('terminal-pty-test', 'src/pty.cpp', 'tests/pty_test.cpp',
  include_directories: src, dependencies: [glib, util, threads],
  build_by_default: get_option('build_tests'))
test('Terminal shell and PTY lifecycle', pty_test)

if ghostty.found()
  executable('plainroot-terminal', 'src/main.cpp', 'src/pty.cpp', 'src/vt.cpp', 'src/view.cpp',
    dependencies: [glib, gio, fribidi, util, threads, ghostty, toolkit, ui, render, image, core, i18n],
    install: true)
  vt_test = executable('terminal-vt-test', 'src/vt.cpp', 'tests/vt_test.cpp',
    include_directories: src, dependencies: [ghostty, image, core],
    build_by_default: get_option('build_tests'))
  test('Terminal Unicode, Kitty graphics and scrollback', vt_test)
  install_data('data/org.plainroot.Terminal.desktop', install_dir: get_option('datadir') / 'applications')
  subdir('po')
else
  summary('Executable', 'Skipped without libghostty-vt >= 1.0.2', section: 'Terminal')
endif
