project('sirinia', ['c', 'cpp'],
  version: '0.0.2',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# App version: single source of truth is the project() version above
# (see "Versioning" in README.md). Exposed to the binary so the UI and
# startup log can show it.
add_project_arguments('-DSIRINIA_VERSION="' + meson.project_version() + '"', language: 'cpp')

# noctalia-ui is vendored verbatim in lib/ (the consumer pattern documented in
# upstream CONTRIBUTING.md: copy lib/ and run subdir('lib')). The codec pack is
# enabled so Image can decode JPEG/PNG/WebP album artwork.
noctalia_ui_build_codecs = true
subdir('lib')

libmpdclient_dep = dependency('libmpdclient', version: '>=2.20')
threads_dep = dependency('threads')
libcurl_dep = dependency('libcurl')
nlohmann_json_dep = dependency('nlohmann_json')

executable('sirinia',
  sources: files(
    'src/main.cpp',
    'src/app/application.cpp',
    'src/models/models.cpp',
    'src/mpd/mpd_client.cpp',
    'src/mpd/mpd_worker.cpp',
    'src/ui/main_window.cpp',
    'src/system/icon_resolver.cpp',
    'src/system/mpris_server.cpp',
    'src/theme/noctalia_palette.cpp',
    'src/metadata/artist_artwork.cpp',
  ),
  dependencies: [
    noctalia_ui_dep,
    noctalia_ui_codecs_dep,
    libmpdclient_dep,
    threads_dep,
    libcurl_dep,
    nlohmann_json_dep,
  ],
  include_directories: include_directories('src'),
  cpp_args: [
    '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic',
    '-fno-strict-aliasing', '-fno-strict-overflow',
  ],
  install: true,
)

# Library assets (glyph font + metadata) install beside the application assets,
# mirroring the upstream shell layout: <datadir>/sirinia/assets.
install_subdir('lib/assets',
  install_dir: get_option('datadir') / 'sirinia',
)

install_data('assets/sirinia.desktop',
  install_dir: get_option('datadir') / 'applications',
)

# Unit tests for the pure-logic layers (run with `meson test`).
test_models = executable('test_models',
  sources: files(
    'tests/test_models.cpp',
    'src/models/models.cpp',
  ),
  include_directories: include_directories('src'),
)
test('models', test_models)

test_icon_resolver = executable('test_icon_resolver',
  sources: files(
    'tests/test_icon_resolver.cpp',
    'src/system/icon_resolver.cpp',
  ),
  dependencies: [
    dependency('gio-2.0'),
    noctalia_ui_dep,
  ],
  include_directories: include_directories('src'),
)
test('icon-resolver', test_icon_resolver)

test_theme = executable('test_theme',
  sources: files(
    'tests/test_theme.cpp',
    'src/theme/noctalia_palette.cpp',
  ),
  dependencies: [
    noctalia_ui_dep,
  ],
  include_directories: include_directories('src'),
)
test('theme', test_theme)

foreach icon_size : ['512x512', '256x256', '128x128', '64x64']
  install_data(files('assets/icons/hicolor' / icon_size / 'apps' / 'sirinia.png'),
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / icon_size / 'apps',
  )
endforeach
