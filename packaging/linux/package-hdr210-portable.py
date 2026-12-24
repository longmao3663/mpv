#!/usr/bin/env python3
"""Assemble a Linux HDR210 portable archive from a built runtime tarball."""
import argparse
import hashlib
import importlib.util
import json
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--runtime-archive', type=Path, required=True,
                    help='validated Linux runtime tar.gz produced by the Meson build')
    ap.add_argument('--reference', type=Path, required=True,
                    help='mpv-winbuild/hdr210/reference directory')
    ap.add_argument('--mpv-source', type=Path, required=True)
    ap.add_argument('--hdr210-source', type=Path, required=True,
                    help='mpv-src/player/hdr210_remote')
    ap.add_argument('--output-dir', type=Path, required=True, help='new directory')
    ap.add_argument('--package-name', default='mpv-hdr210-linux-x86_64-desktop-v2')
    args = ap.parse_args()
    out = args.output_dir.resolve()
    if out.exists():
        ap.error(f'output already exists: {out}')
    out.mkdir(parents=True)
    with tarfile.open(args.runtime_archive, 'r:gz') as tf:
        tf.extractall(out, filter='data')
    roots = [p for p in out.iterdir() if p.is_dir()]
    if len(roots) != 1:
        ap.error('runtime archive must contain exactly one top-level package directory')
    package = roots[0]
    package.rename(out / args.package_name)
    package = out / args.package_name
    config = package / 'portable_config'
    config.mkdir()
    ref = args.reference / 'portable_config'
    for name in ('scripts', 'script-opts', 'fonts', 'shaders', 'switch-opts'):
        if (ref / name).is_dir():
            shutil.copytree(ref / name, config / name)
    # Use a complex right-button binding on Linux and toggle only on release
    # (or `press` where the backend cannot track button state). This prevents
    # the release belonging to the opening click from being consumed by the
    # modal menu as a close click, while preserving right-click-to-close on a
    # later click. The Windows shared scripts remain unchanged.
    menu_lua = config / 'scripts/menu/menu.lua'
    if menu_lua.is_file():
        menu_text = menu_lua.read_text(encoding='utf-8')
        menu_text = menu_text.replace("(out or ''):gsub('\\0','\\n')",
                                      "(out or ''):gsub('%z','\\n')")
        menu_text = menu_text.replace("if multi then args[#args+1]='--multiple' end",
                                      "if multi then args[#args+1]='--multiple';args[#args+1]='--separate-output' end")
        linux_start = menu_text.index('local function open_linux(')
        linux_end = menu_text.index('local function platform_name()', linux_start)
        linux_menu = menu_text[linux_start:linux_end]
        old_linux_reply = """            local a={'script-message-to',src,'dialog-open-multi-reply'}
            for _,p in ipairs(paths) do a[#a+1]=p end
            mp.commandv(unpack(a))
"""
        if old_linux_reply not in linux_menu:
            ap.error('reference Linux file dialog callback did not match expected source')
        linux_menu = linux_menu.replace(old_linux_reply,
            "            reply(src,'dialog-open-multi-reply-json',utils.format_json(paths))\n", 1)
        if 'dialog-open-multi-reply-json' not in linux_menu:
            ap.error('Linux portable dialog did not receive the JSON callback patch')
        menu_text = menu_text[:linux_start] + linux_menu + menu_text[linux_end:]
        menu_text = menu_text.replace("mp.register_script_message('show',show)\n",
            "mp.register_script_message('show',show)\n"
            "mp.register_script_message('toggle',function() if visible then hide() else show() end end)\n")
        menu_lua.write_text(menu_text, encoding='utf-8')
    dyn_lua = config / 'scripts/menu/dyn_menu.lua'
    if dyn_lua.is_file():
        dyn_text = dyn_lua.read_text(encoding='utf-8')
        old_binding = """mp.add_key_binding('MBTN_RIGHT', 'show', function()
    -- Rebuild dynamic menus immediately before opening. This fixes menus such as
    -- 轨道/章节/播放列表 that may be empty during idle and become populated after a file loads.
    refresh_dynamic_menus()
    mp.commandv('script-message-to', menu_native, 'show')
end)
"""
        new_binding = """mp.add_key_binding('MBTN_RIGHT', 'show', function(ev)
    if ev.event ~= 'up' and ev.event ~= 'press' then return end
    refresh_dynamic_menus()
    mp.commandv('script-message-to', menu_native, 'toggle')
end, {complex=true})
"""
        if old_binding not in dyn_text:
            ap.error('reference dyn_menu.lua right-click binding did not match expected source')
        dyn_lua.write_text(dyn_text.replace(old_binding, new_binding), encoding='utf-8')
    dialog_lua = config / 'scripts/menu/dialog.lua'
    if dialog_lua.is_file():
        dialog_text = dialog_lua.read_text(encoding='utf-8')
        old_handler = """local function open_cb(...)
    for i, v in ipairs({ ... }) do
        local path = tostring(v)
        open_file(i, path, open_action)
    end
end
"""
        new_handler = """local function open_paths(paths)
    for i, v in ipairs(paths) do
        open_file(i, tostring(v), open_action)
    end
end

local function open_cb(...)
    open_paths({ ... })
end

local function open_json_cb(encoded)
    local paths = utils.parse_json(encoded or '')
    if type(paths) ~= 'table' then
        show_error('invalid file selection response')
        return
    end
    open_paths(paths)
end
"""
        if old_handler not in dialog_text:
            ap.error('reference dialog.lua open callback did not match expected source')
        dialog_text = dialog_text.replace(old_handler, new_handler)
        dialog_text = dialog_text.replace("mp.register_script_message('dialog-open-multi-reply', open_cb)\n",
            "mp.register_script_message('dialog-open-multi-reply', open_cb)\n"
            "mp.register_script_message('dialog-open-multi-reply-json', open_json_cb)\n")
        dialog_lua.write_text(dialog_text, encoding='utf-8')
    sys.path.insert(0, str(args.reference.parent))
    recipe = args.reference.parent / 'package_mpv_hdr210.py'
    spec = importlib.util.spec_from_file_location('hdr210_package_recipe', recipe)
    recipe_module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(recipe_module)
    mpv_conf = (ref / 'mpv.conf').read_text(encoding='utf-8-sig')
    mpv_conf = re.sub(r'(?ms)^\[(?:win|linux|macos-arm)\]\s*\n.*?(?=^\[|\Z)', '', mpv_conf)
    mpv_conf = re.sub(r'^hwdec\s*=.*\n?', '', mpv_conf, flags=re.M)
    (config / 'mpv.conf').write_text('vo=gpu-next\ngpu-api=vulkan\nhwdec=auto-safe\n' + mpv_conf)
    bindings = (ref / 'input.conf').read_text(encoding='utf-8-sig')
    # The staged Windows menu includes controls supplied by mpv.net. They have
    # no Linux service backend; omit those menu entries and their dead key
    # bindings while retaining all native mpv and Linux supported bindings.
    bindings = ''.join(line for line in bindings.splitlines(keepends=True)
                       if not re.search(r'#menu: .*mpvnet 功能', line, re.IGNORECASE))
    option_text = subprocess.run([str(package / 'bin/mpv'), '--no-config', '--list-options'],
                                 check=True, capture_output=True, text=True).stdout
    feature_text = subprocess.run([str(package / 'bin/mpv'), '--version', '--msg-level=all=v'],
                                  check=True, capture_output=True, text=True).stderr
    enabled = re.search(r'List of enabled features:\s*(.*)', feature_text)
    features = set(enabled.group(1).split()) if enabled else set()
    has_bluray = 'bluray' in features or bool(re.search(r'(?m)^\s*bluray-device\b', option_text))
    if not has_bluray:
        bindings = ''.join(line for line in bindings.splitlines(keepends=True)
                           if '打开 > 蓝光 ISO' not in line)
    # Drop only Windows-specific hardware decoder bindings. DVD navigation
    # and shared NVDEC bindings remain available when built into this mpv.
    bindings = re.sub(r'(?m)^.*(?:d3d11va|d3d12va).*$\n?', '', bindings)
    (config / 'input.conf').write_text(recipe_module.menu_bindings(bindings), encoding='utf-8')
    shutil.copy2(args.hdr210_source / 'hdr210.lua', config / 'scripts/hdr210.lua')
    bundle = config / 'hdr210'
    (bundle / 'remote').mkdir(parents=True)
    schema = recipe_module.menu_schema()
    (bundle / 'menu.json').write_text(json.dumps(schema, ensure_ascii=False, indent=2) + '\n')
    recipe_module.seed_profiles(config / 'script-opts', schema)
    for name in ('hdr210_profiles.lua', 'hdr210_remote.lua'):
        shutil.copy2(args.hdr210_source / name, bundle / 'remote' / name)
    launcher = package / 'run-mpv.sh'
    launcher.write_text('#!/bin/sh\nset -eu\nAPP_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)\nPATH="$APP_DIR/bin${PATH:+:$PATH}"\nexport PATH\nexec "$APP_DIR/bin/mpv" --config-dir="$APP_DIR/portable_config" "$@"\n')
    launcher.chmod(0o755)
    archive = out.with_suffix('.tar.gz')
    archive_name = archive.name
    archive_command = shlex.quote(archive_name)
    checksum_command = shlex.quote(archive_name + '.sha256')
    (package / 'README-zh_CN.md').write_text(f'''# MPV HDR210 Linux 桌面绿色包

解压后运行 `./run-mpv.sh` 可打开空播放器窗口；运行 `./run-mpv.sh "/path/to/视频文件.mkv"` 可直接播放。包内便携配置默认使用 gpu-next、Vulkan 和自动硬解，并集成项目 ModernZ、右键菜单、文件对话框和 HDR210 菜单。

右键菜单的“打开 > 文件…”和 Ctrl+O 使用 Zenity、kdialog 或 yad 文件选择器（推荐安装 Zenity）。未安装可用选择器时，mpv 会在日志中报告选择器不可用；命令行仍可通过传入文件路径打开媒体。

Ubuntu 24.04 运行库见 `hdr210-runtime-dependencies-debian.txt`。Vulkan loader/ICD、GPU 驱动、Wayland compositor 或 X11 server、VAAPI 驱动由系统提供。HDR210 在受支持的 HDR10 和 Dolby Vision P5 输入上自动接入；实际显示器 HDR 信号仍需在兼容显示器及 compositor 上验收。

校验和基础运行：

```sh
sha256sum -c {checksum_command}
tar -xzf {archive_command}
cd {args.package_name}
./run-mpv.sh --msg-level=all=v "/path/to/视频文件.mkv"
```
''')
    # Rebuild the in-package manifest after all Linux configuration assets
    # and generated files have been installed. Keep paths relative to package.
    manifest = package / 'SHA256SUMS'
    entries = []
    for path in sorted(package.rglob('*')):
        if path.is_file() and path != manifest:
            entries.append(f'{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(package).as_posix()}')
    manifest.write_text('\n'.join(entries) + '\n')
    with tarfile.open(archive, 'w:gz', format=tarfile.PAX_FORMAT) as tf:
        tf.add(package, arcname=package.name, recursive=True)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.with_suffix(archive.suffix + '.sha256').write_text(f'{digest}  {archive.name}\n')
    print(f'{archive}\nSHA256 {digest}')

if __name__ == '__main__':
    main()
