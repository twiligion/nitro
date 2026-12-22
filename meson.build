project('nitro', 'c',
  version: '0.1.0',
  default_options: [
    'buildtype=minsize',
    'warning_level=2',
  ]
)

cc = meson.get_compiler('c')

c_flags = cc.get_supported_arguments([
  '-Wno-unused-parameter',
  '-Wwrite-strings',
  '-Wno-string-plus-int',
])

nitro_exe = executable('nitro',
  'nitro.c',
  c_args: c_flags,
  install: true,
  install_dir: get_option('sbindir')
)

pam_dep = cc.find_library('pam', required: true)

pam_nitro = shared_module('pam_nitro',
  'pam_nitro.c',
  name_prefix: '',
  dependencies: [pam_dep],
  c_args: c_flags,
  install: true,
)

cargo = find_program('cargo', required: true)

is_debug = get_option('buildtype') == 'debug'
cargo_profile = is_debug ? 'debug' : 'release'
cargo_args = [
  'build',
  '--manifest-path', meson.current_source_dir() / 'rs/Cargo.toml',
  '--target-dir', meson.current_build_dir() / 'cargo-target',
]

if not is_debug
  cargo_args += '--release'
endif

nitroctl_rs = custom_target('nitroctl-rs',
  output: 'nitroctl',
  input: files('rs/Cargo.toml', 'rs/Cargo.lock', 'rs/src/main.rs'),
  console: true,
  install: true,
  install_dir: get_option('bindir'),
  command: [
    'sh', '-c',
    'out="$1"; cargo_bin="$2"; shift 2; "$cargo_bin" "$@" && cp "$TARGET_DIR/$PROFILE/nitroctl" "$out"',
    'sh', # $0
    '@OUTPUT@', # $1
    cargo, # $2
    cargo_args, # $@
  ],
  env: {
    'TARGET_DIR': meson.current_build_dir() / 'cargo-target',
    'PROFILE': cargo_profile,
  }
)

install_man('nitro.8', 'rs/man/nitroctl.1', 'halt.8')
install_data('rs/completions/_nitroctl',
  install_dir: get_option('datadir') / 'zsh/site-functions'
)
