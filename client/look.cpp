#include "look.h"

#include <algorithm>
#include <mutex>

#include "../common/log.h"
#include "resource.h"

namespace dt::client::look {

namespace {

std::once_flag g_once;
bool g_head = false, g_body = false, g_type = false;

// Our own module: the fonts are resources of version.dll, not of the game's exe.
HMODULE Self() {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Self), &m);
    return m;
}

bool AddFont(HMODULE mod, int id, const char* name) {
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL h = res ? LoadResource(mod, res) : nullptr;
    void* data = h ? LockResource(h) : nullptr;
    DWORD size = res ? SizeofResource(mod, res) : 0;
    DWORD count = 0;
    // Private to this process, and kept until it exits.
    if (data && size && AddFontMemResourceEx(data, size, nullptr, &count) && count) return true;
    DT_WARN("look: cannot load the %s font (error %lu); using a Windows font", name, GetLastError());
    return false;
}

void Load() {
    HMODULE mod = Self();
    g_head = AddFont(mod, IDR_FONT_ROBOTO_BOLD, "Roboto Bold");
    g_body = AddFont(mod, IDR_FONT_ROBOTO_REGULAR, "Roboto Regular");
    g_type = AddFont(mod, IDR_FONT_COURIER_PRIME, "Courier Prime");
}

int Mix(int a, int b, int t, int n) { return a + (b - a) * t / n; }

}  // namespace

void LoadFonts() { std::call_once(g_once, Load); }

HFONT MakeFont(Face face, int px) {
    LoadFonts();
    const wchar_t* name = L"Segoe UI";
    int weight = FW_NORMAL;
    switch (face) {
        case Face::Head:
            name = g_head ? L"Roboto" : L"Segoe UI";
            weight = FW_BOLD;
            break;
        case Face::Body: name = g_body ? L"Roboto" : L"Segoe UI"; break;
        case Face::Type: name = g_type ? L"Courier Prime" : L"Consolas"; break;
    }
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, name);
}

void Fill(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void Paper(HDC dc, const RECT& r, COLORREF top, COLORREF bottom, COLORREF rule, int step) {
    int h = r.bottom - r.top;
    if (h <= 0) return;
    // The ruling sits as far under the paper as `rule` sits under `top`, so it stays faint as the
    // paper darkens towards the bottom.
    int dr = GetRValue(rule) - GetRValue(top), dg = GetGValue(rule) - GetGValue(top), db = GetBValue(rule) - GetBValue(top);
    constexpr int kBands = 32;
    for (int i = 0; i < kBands; ++i) {
        RECT band{r.left, r.top + h * i / kBands, r.right, r.top + h * (i + 1) / kBands};
        if (band.bottom <= band.top) continue;
        int cr = Mix(GetRValue(top), GetRValue(bottom), i, kBands - 1);
        int cg = Mix(GetGValue(top), GetGValue(bottom), i, kBands - 1);
        int cb = Mix(GetBValue(top), GetBValue(bottom), i, kBands - 1);
        Fill(dc, band, RGB(cr, cg, cb));
        if (step <= 1) continue;
        HBRUSH b = CreateSolidBrush(RGB(std::clamp(cr + dr, 0, 255), std::clamp(cg + dg, 0, 255), std::clamp(cb + db, 0, 255)));
        int first = int(r.top + ((band.top - r.top + step - 1) / step) * step);
        for (int y = std::max(first, int(r.top) + step); y < band.bottom; y += step) {
            RECT line{r.left, y, r.right, y + 1};
            FillRect(dc, &line, b);
        }
        for (int x = r.left + step; x < r.right; x += step) {
            RECT line{x, band.top, x + 1, band.bottom};
            FillRect(dc, &line, b);
        }
        DeleteObject(b);
    }
}

}  // namespace dt::client::look
