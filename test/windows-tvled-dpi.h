/* SPDX-License-Identifier: GPL-2.0-or-later
 * Local process coordinate contract. This never changes Windows scaling.
 * Must be called before initializing any native display/GPU/window API.
 */
#ifndef MP_TVLED_PROCESS_DPI_H
#define MP_TVLED_PROCESS_DPI_H
#include <windows.h>
#include <stdbool.h>
typedef BOOL (WINAPI *tp_set_dpi)(HANDLE);
typedef HANDLE (WINAPI *tp_get_dpi)(void);
typedef BOOL (WINAPI *tp_eq_dpi)(HANDLE,HANDLE);
static bool tvled_is_pmv2(void) {
    HMODULE u=GetModuleHandleW(L"user32.dll");
    if(!u)return false;
    tp_get_dpi get=(tp_get_dpi)(void*)GetProcAddress(u,"GetThreadDpiAwarenessContext");
    tp_eq_dpi eq=(tp_eq_dpi)(void*)GetProcAddress(u,"AreDpiAwarenessContextsEqual");
    return get&&eq&&eq(get(),(HANDLE)(INT_PTR)-4);
}
static bool tvled_init_pmv2(void) {
    HMODULE u=GetModuleHandleW(L"user32.dll");
    if(!u)return false;
    tp_set_dpi set=(tp_set_dpi)(void*)GetProcAddress(u,"SetProcessDpiAwarenessContext");
    if(!set)return false;
    // Access denied is possible if already established by a manifest. Only
    // accept if the actual effective thread context is exactly PMv2.
    if(!tvled_is_pmv2()) (void)set((HANDLE)(INT_PTR)-4);
    return tvled_is_pmv2();
}
#endif
