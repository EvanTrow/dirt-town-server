// Redirects the game's data home ("%APPDATA%\Dirt Town") into the server folder.
//
// The game, and SDL inside it, find %APPDATA% with SHGetFolderPathW, which dirttown.exe imports
// from shell32. The shim swaps that import table entry at load time; no game code is patched.
#include <windows.h>
#include <shlobj.h>

#include <cstring>
#include <string>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {
void EnsureInitFromHook();  // fake_steam.cpp
}

namespace {

using SHGetFolderPathW_t = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
SHGetFolderPathW_t o_SHGetFolderPathW = nullptr;

HRESULT WINAPI H_SHGetFolderPathW(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR path) {
    if ((csidl & 0xFF) == CSIDL_APPDATA && path) {
        dt::srv::EnsureInitFromHook();
        const auto& c = dt::srv::Cfg();
        if (!c.dataDir.empty()) {
            std::string dir = dt::srv::ResolvePath(c.dataDir);
            CreateDirectoryA(dir.c_str(), nullptr);
            int n = MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, path, MAX_PATH);
            if (n > 0) {
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    DT_INFO("data: the game's %%APPDATA%% is %s", dir.c_str());
                }
                return S_OK;
            }
        }
    }
    return o_SHGetFolderPathW(hwnd, csidl, token, flags, path);
}

}  // namespace

namespace dt::srv {

// Called from DllMain: only touches the exe's import table.
void InstallDataDirHook() {
    auto base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<char*>(base + d->Name), "shell32.dll") != 0) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
        auto slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<char*>(ibn->Name), "SHGetFolderPathW") != 0) continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            o_SHGetFolderPathW = reinterpret_cast<SHGetFolderPathW_t>(slots->u1.Function);
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(&H_SHGetFolderPathW);
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            return;
        }
    }
}

}  // namespace dt::srv
