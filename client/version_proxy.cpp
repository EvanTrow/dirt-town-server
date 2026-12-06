// version.dll proxy: forwards every documented VERSION.dll export to the system copy.
//
// The game imports three of these (GetFileVersionInfoA, GetFileVersionInfoSizeA, VerQueryValueA),
// but any other DLL in the process that loads "version.dll" also gets this one from the game
// folder, so all of them are forwarded.
#define VER_H  // keep winver.h's declarations out; this file defines the exports itself
#include <windows.h>

#include <mutex>

namespace {
HMODULE g_real = nullptr;
std::once_flag g_once;

FARPROC Real(const char* name) {
    std::call_once(g_once, [] {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH);
        wcscpy_s(path + n, MAX_PATH - n, L"\\version.dll");
        g_real = LoadLibraryW(path);
    });
    return g_real ? GetProcAddress(g_real, name) : nullptr;
}

template <class F>
F Get(const char* name) {
    return reinterpret_cast<F>(Real(name));
}
}  // namespace

#define DT_FWD(ret, name, params, args, failValue)                                       \
    extern "C" __declspec(dllexport) ret WINAPI name params {                            \
        static auto fn = Get<ret(WINAPI*) params>(#name);                                \
        if (!fn) {                                                                       \
            SetLastError(ERROR_PROC_NOT_FOUND);                                          \
            return failValue;                                                            \
        }                                                                                \
        return fn args;                                                                  \
    }

DT_FWD(BOOL, GetFileVersionInfoA, (LPCSTR f, DWORD h, DWORD l, LPVOID d), (f, h, l, d), FALSE)
DT_FWD(BOOL, GetFileVersionInfoW, (LPCWSTR f, DWORD h, DWORD l, LPVOID d), (f, h, l, d), FALSE)
DT_FWD(BOOL, GetFileVersionInfoExA, (DWORD fl, LPCSTR f, DWORD h, DWORD l, LPVOID d), (fl, f, h, l, d), FALSE)
DT_FWD(BOOL, GetFileVersionInfoExW, (DWORD fl, LPCWSTR f, DWORD h, DWORD l, LPVOID d), (fl, f, h, l, d), FALSE)
DT_FWD(DWORD, GetFileVersionInfoSizeA, (LPCSTR f, LPDWORD h), (f, h), 0)
DT_FWD(DWORD, GetFileVersionInfoSizeW, (LPCWSTR f, LPDWORD h), (f, h), 0)
DT_FWD(DWORD, GetFileVersionInfoSizeExA, (DWORD fl, LPCSTR f, LPDWORD h), (fl, f, h), 0)
DT_FWD(DWORD, GetFileVersionInfoSizeExW, (DWORD fl, LPCWSTR f, LPDWORD h), (fl, f, h), 0)
DT_FWD(BOOL, VerQueryValueA, (LPCVOID b, LPCSTR s, LPVOID* p, PUINT l), (b, s, p, l), FALSE)
DT_FWD(BOOL, VerQueryValueW, (LPCVOID b, LPCWSTR s, LPVOID* p, PUINT l), (b, s, p, l), FALSE)
DT_FWD(DWORD, VerFindFileA, (DWORD f, LPCSTR a, LPCSTR b, LPCSTR c, LPSTR d, PUINT e, LPSTR g, PUINT h),
       (f, a, b, c, d, e, g, h), 0)
DT_FWD(DWORD, VerFindFileW, (DWORD f, LPCWSTR a, LPCWSTR b, LPCWSTR c, LPWSTR d, PUINT e, LPWSTR g, PUINT h),
       (f, a, b, c, d, e, g, h), 0)
DT_FWD(DWORD, VerInstallFileA, (DWORD f, LPCSTR a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPSTR g, PUINT h),
       (f, a, b, c, d, e, g, h), 0)
DT_FWD(DWORD, VerInstallFileW, (DWORD f, LPCWSTR a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPWSTR g, PUINT h),
       (f, a, b, c, d, e, g, h), 0)
DT_FWD(DWORD, VerLanguageNameA, (DWORD l, LPSTR s, DWORD n), (l, s, n), 0)
DT_FWD(DWORD, VerLanguageNameW, (DWORD l, LPWSTR s, DWORD n), (l, s, n), 0)
