civetweb = subproject('cinema-civetweb')
dependencies += civetweb.get_variable('cinema_civetweb')
if win32
    dependencies += [cc.find_library('bcrypt'), cc.find_library('ws2_32')]
endif
sources += files('server.c')

foreach asset: ['index.html', 'app.js', 'hdr210.js', 'style.css', 'schema.json']
    sources += custom_target('hdr210-remote-' + asset,
        input: 'web/' + asset,
        output: asset + '.inc',
        command: [file2string, '@INPUT@', '@OUTPUT@', '@SOURCE_ROOT@'],
    )
endforeach

if linux
    global_mpv_dir = join_paths(get_option('sysconfdir'), 'mpv')
    install_data('hdr210.lua', install_dir: join_paths(global_mpv_dir, 'scripts'))
    install_data('menu.json', install_dir: join_paths(global_mpv_dir, 'hdr210'))
    install_data(['hdr210_profiles.lua', 'hdr210_remote.lua'],
        install_dir: join_paths(global_mpv_dir, 'hdr210', 'remote'))
endif
