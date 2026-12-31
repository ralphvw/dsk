project('dsk', 'c',
  version: '0.2.0',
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
  '-DDSK_VERSION="@0@"'.format(meson.project_version()),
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
curl_dep = dependency('libcurl', version: '>=7.66', required: false)
if not curl_dep.found()
  # macOS ships libcurl with the SDK and no pkg-config file.
  curl_dep = cc.find_library('curl', has_headers: ['curl/curl.h'], required: true)
endif
src_inc = include_directories('src')

core_src = files(
  'src/core/arena.c',
  'src/core/buf.c',
  'src/core/common.c',
  'src/core/utf8.c',
)
lib_src = core_src + files(
  'src/agent/agent.c',
  'src/app/commands.c',
  'src/app/config.c',
  'src/app/keymap.c',
  'src/app/review.c',
  'src/app/suggest.c',
  'src/app/tasks.c',
  'src/app/tips.c',
  'src/app/update.c',
  'src/app/usage.c',
  'src/llm/deepseek/balance.c',
  'src/llm/deepseek/client.c',
  'src/llm/deepseek/decode.c',
  'src/llm/deepseek/pricing.c',
  'src/llm/deepseek/request.c',
  'src/llm/llm.c',
  'src/llm/message.c',
  'src/loop/loop.c',
  'src/net/http.c',
  'src/net/sse.c',
  'src/render/highlight.c',
  'src/render/markdown.c',
  'src/render/math.c',
  'src/render/rich.c',
  'src/session/session.c',
  'src/tools/bash.c',
  'src/tools/diff.c',
  'src/tools/fs.c',
  'src/tools/tool.c',
  'src/term/clipboard.c',
  'src/term/input.c',
  'src/term/term.c',
  'src/ui/anim.c',
  'src/ui/editor.c',
  'src/ui/screen.c',
  'src/ui/text.c',
  'src/ui/whale.c',
)

dsk_lib = static_library('dsk', lib_src,
  include_directories: [src_inc, third_party_inc],
  link_with: third_party_lib,
  dependencies: [m_dep, curl_dep],
  c_args: warnings,
)
dsk_dep = declare_dependency(
  include_directories: [src_inc, third_party_inc],
  link_with: [dsk_lib, third_party_lib],
  dependencies: [m_dep, curl_dep],
)

dsk_exe = executable('dsk',
  'src/main.c', 'src/app/app.c', 'src/app/picker.c', 'src/app/resume.c',
  'src/app/pulse.c',
  'src/app/transcript.c', 'src/app/headless.c',
  dependencies: dsk_dep,
  c_args: warnings,
  install: true,
)

executable('whale-preview', 'tools/whale_preview.c',
  dependencies: dsk_dep,
  c_args: warnings,
)

executable('md-preview', 'tools/md_preview.c',
  dependencies: dsk_dep,
  c_args: warnings,
)

foreach t : ['core', 'input', 'editor', 'text', 'loop', 'screen', 'sse', 'llm', 'markdown', 'tools', 'session', 'config', 'suggest', 'review', 'usage', 'update', 'tips']
  test(t, executable('test_' + t, 'tests/test_' + t + '.c',
    dependencies: dsk_dep,
    c_args: warnings,
  ))
endforeach

# End to end: the real binary against a local mock of the DeepSeek API.
python = find_program('python3', required: false)
if python.found()
  test('e2e', python,
    args: ['-I', files('tests/e2e.py'), dsk_exe],
    timeout: 120,
  )
endif

# The reference page must keep up with the options and commands.
if python.found()
  test('docs', python,
    args: ['-I', files('tests/docs.py'), dsk_exe, files('src/app/commands.c', 'docs/usage.md')],
  )
endif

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
  executable('fuzz_markdown',
    'fuzz/fuzz_markdown.c', 'src/render/markdown.c', 'src/render/highlight.c',
    'src/render/math.c', 'src/render/rich.c', 'src/ui/text.c', 'src/ui/screen.c',
    'src/ui/anim.c', core_src,
    include_directories: [src_inc, third_party_inc],
    link_with: third_party_lib,
    dependencies: m_dep,
    c_args: warnings + fuzz_args,
    link_args: fuzz_args,
  )
  executable('fuzz_diff',
    'fuzz/fuzz_diff.c', 'src/tools/diff.c', core_src,
    include_directories: [src_inc, third_party_inc],
    link_with: third_party_lib,
    c_args: warnings + fuzz_args,
    link_args: fuzz_args,
  )
  executable('fuzz_session',
    'fuzz/fuzz_session.c', 'src/session/session.c', 'src/agent/agent.c', 'src/llm/message.c',
    'src/tools/tool.c', 'src/tools/fs.c', 'src/tools/bash.c', 'src/tools/diff.c',
    'src/loop/loop.c', core_src,
    include_directories: [src_inc, third_party_inc],
    link_with: third_party_lib,
    c_args: warnings + fuzz_args,
    link_args: fuzz_args,
  )
  executable('fuzz_sse',
    'fuzz/fuzz_sse.c', 'src/net/sse.c', 'src/llm/deepseek/decode.c', 'src/llm/message.c',
    core_src,
    include_directories: [src_inc, third_party_inc],
    link_with: third_party_lib,
    c_args: warnings + fuzz_args,
    link_args: fuzz_args,
  )
endif
