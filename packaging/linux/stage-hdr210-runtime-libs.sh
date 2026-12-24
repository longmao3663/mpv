#!/bin/sh
set -eu

if [ "$#" -ne 4 ]; then
    printf 'Usage: %s PACKAGE_ROOT BUILD_DEP_ROOT X11_RUNTIME_ROOT MULTIARCH_TRIPLET\n' "$0" >&2
    exit 2
fi

package_root=$1
build_dep_root=$2
x11_runtime_root=$3
multiarch_triplet=$4
package_libdir=$package_root/lib/$multiarch_triplet
license_dir=$package_root/share/doc/mpv/licenses

copy_runtime_library() {
    source=$1
    destination=$2
    if [ ! -f "$source" ]; then
        printf 'Missing runtime library: %s\n' "$source" >&2
        exit 1
    fi
    install -D -m 755 "$source" "$destination"
}

copy_copyright() {
    source=$1
    name=$2
    if [ ! -f "$source" ]; then
        printf 'Missing copyright notice: %s\n' "$source" >&2
        exit 1
    fi
    install -D -m 644 "$source" "$license_dir/$name"
}

copy_runtime_library "$build_dep_root/usr/lib/$multiarch_triplet/libdvdnav.so.4" \
    "$package_libdir/libdvdnav.so.4"
copy_runtime_library "$build_dep_root/usr/lib/$multiarch_triplet/libdvdread.so.8" \
    "$package_libdir/libdvdread.so.8"
copy_runtime_library "$build_dep_root/usr/lib/$multiarch_triplet/libluajit-5.1.so.2" \
    "$package_libdir/libluajit-5.1.so.2"
copy_runtime_library "$x11_runtime_root/usr/lib/$multiarch_triplet/libXpresent.so.1" \
    "$package_libdir/libXpresent.so.1"

copy_copyright "$build_dep_root/usr/share/doc/libdvdnav4/copyright" \
    libdvdnav-copyright
copy_copyright "$build_dep_root/usr/share/doc/libdvdread8t64/copyright" \
    libdvdread-copyright
copy_copyright "$build_dep_root/usr/share/doc/libluajit-5.1-2/copyright" \
    luajit-copyright
copy_copyright "$x11_runtime_root/usr/share/doc/libxpresent1/copyright" \
    libxpresent-copyright
