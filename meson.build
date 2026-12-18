project('fathom', 'c',
  version: '0.1.0',
  meson_version: '>=1.3.0',
  default_options: [
    'c_std=c17',
    'warning_level=3',
    'werror=true',
    'buildtype=debugoptimized',
    'b_ndebug=if-release',
  ],
)

cc = meson.get_compiler('c')

add_project_arguments(
  '-D_POSIX_C_SOURCE=200809L',
  '-D_DARWIN_C_SOURCE',
  '-D_DEFAULT_SOURCE',
  '-DUTF8PROC_STATIC',
  '-DFATHOM_VERSION="@0@"'.format(meson.project_version()),
  language: 'c',
)

warnings = cc.get_supported_arguments(
  '-Wshadow',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wvla',
  '-Wimplicit-fallthrough',
  '-Wformat=2',
  '-Wundef',
  '-Wcast-align',
  '-Wnull-dereference',
)

# Vendored libraries: built quietly, included as system headers.
third_party_inc = include_directories(
  'third_party/yyjson', 'third_party/md4c', 'third_party/utf8proc',
  is_system: true,
)
third_party_lib = static_library('third_party',
  'third_party/yyjson/yyjson.c',
  'third_party/md4c/md4c.c',
  'third_party/utf8proc/utf8proc.c',
  include_directories: third_party_inc,
  c_args: ['-w'],
  override_options: ['werror=false', 'warning_level=0'],
)

m_dep = cc.find_library('m', required: false)
src_inc = include_directories('src')

core_src = files(
  'src/core/arena.c',
  'src/core/buf.c',
  'src/core/common.c',
  'src/core/utf8.c',
)
lib_src = core_src + files(
  'src/loop/loop.c',
  'src/term/input.c',
  'src/term/term.c',
  'src/ui/anim.c',
  'src/ui/editor.c',
  'src/ui/screen.c',
  'src/ui/text.c',
  'src/ui/whale.c',
)

fathom_lib = static_library('fathom', lib_src,
  include_directories: [src_inc, third_party_inc],
  link_with: third_party_lib,
  dependencies: m_dep,
  c_args: warnings,
)
fathom_dep = declare_dependency(
  include_directories: [src_inc, third_party_inc],
  link_with: [fathom_lib, third_party_lib],
  dependencies: m_dep,
)

executable('fathom', 'src/main.c', 'src/app/app.c',
  dependencies: fathom_dep,
  c_args: warnings,
  install: true,
)

executable('whale-preview', 'tools/whale_preview.c',
  dependencies: fathom_dep,
  c_args: warnings,
)

foreach t : ['core', 'input', 'editor', 'text', 'loop', 'screen']
  test(t, executable('test_' + t, 'tests/test_' + t + '.c',
    dependencies: fathom_dep,
    c_args: warnings,
  ))
endforeach

# Fuzzers need clang with libFuzzer, e.g. CC=$(brew --prefix llvm)/bin/clang.
if get_option('fuzz')
  fuzz_args = ['-fsanitize=fuzzer,address,undefined', '-g']
  executable('fuzz_input',
    'fuzz/fuzz_input.c', 'src/term/input.c', core_src,
    include_directories: [src_inc, third_party_inc],
    link_with: third_party_lib,
    c_args: warnings + fuzz_args,
    link_args: fuzz_args,
  )
endif
