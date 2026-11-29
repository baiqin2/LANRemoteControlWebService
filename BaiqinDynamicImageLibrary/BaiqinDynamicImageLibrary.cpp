#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#pragma comment(linker, "/subsystem:windows")
#pragma comment(linker, "/entry:wWinMainCRTStartup")
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include "BaiqinDynamicImageLibraryConfig.h"
#pragma execution_character_set("utf-8")

static void GetExeDir(LPWSTR buf, DWORD cchBuf) {
    GetModuleFileNameW(NULL, buf, cchBuf);
    if (LPWSTR p = wcsrchr(buf, L'\\')) p[1] = L'\0';
}
static BOOL ReleaseOne(int id, LPCWSTR name) {
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return FALSE;
    HGLOBAL g = LoadResource(NULL, r);
    if (!g) return FALSE;                       // 修复 C6387: LockResource 的参数不能为 NULL
    DWORD sz = SizeofResource(NULL, r);
    void* bits = LockResource(g);
    if (!bits || !sz) return FALSE;
    WCHAR path[MAX_PATH]; GetExeDir(path, MAX_PATH); wcscat_s(path, MAX_PATH, name);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    DWORD w; BOOL ok = WriteFile(f, bits, sz, &w, NULL); CloseHandle(f);
    return ok && w == sz;
}
static void ReleaseIfMissing(int id, LPCWSTR name) {
    WCHAR path[MAX_PATH]; GetExeDir(path, MAX_PATH); wcscat_s(path, MAX_PATH, name);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) ReleaseOne(id, name);
}
// 修复 C28251: wWinMain 需与 winbase.h 中声明的 SAL 批注一致 (_In_/_In_opt_)
int WINAPI wWinMain(_In_ HINSTANCE h, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int) {
    (void)h;
    ReleaseIfMissing(BAIQIN_DYNIMG_GIF_RESOURCE_ID, BAIQIN_DYNIMG_GIF_FILENAME);
    ReleaseIfMissing(BAIQIN_DYNIMG_CURSOR_RESOURCE_ID, BAIQIN_DYNIMG_CURSOR_FILENAME);
    ReleaseIfMissing(BAIQIN_DYNIMG_POPUP_LEFT_ID, BAIQIN_DYNIMG_POPUP_LEFT_GIF);
    ReleaseIfMissing(BAIQIN_DYNIMG_POPUP_RIGHT_ID, BAIQIN_DYNIMG_POPUP_RIGHT_GIF);
    return 0;
}
