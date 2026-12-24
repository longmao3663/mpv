project('cinema-civetweb', 'c', version: '1.16', license: 'MIT')

headers = include_directories('include')
deps = [dependency('threads')]
if host_machine.system() == 'windows'
    deps += meson.get_compiler('c').find_library('ws2_32')
endif
library = static_library('cinema-civetweb', 'src/civetweb.c',
    include_directories: headers,
    dependencies: deps,
    c_args: ['-DNO_SSL', '-DNO_CGI', '-DNO_FILES', '-DNO_CACHING'],
    override_options: ['warning_level=0'],
)
cinema_civetweb = declare_dependency(link_with: library, dependencies: deps,
    include_directories: headers)
