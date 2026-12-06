#include "log.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <mutex>

namespace dt::log {

namespace {
std::mutex g_mu;
FILE* g_file = nullptr;
std::string g_path;
std::size_t g_max = 0;
bool g_echo = false;

void RotateLocked() {
    if (!g_file || g_max == 0) return;
    long size = std::ftell(g_file);
    if (size < 0 || std::size_t(size) < g_max) return;
    std::fclose(g_file);
    std::string old = g_path + ".1";
    MoveFileExA(g_path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = std::fopen(g_path.c_str(), "ab");
}
}  // namespace

void Open(const std::string& path, std::size_t maxBytes, bool echoStdout) {
    std::lock_guard lk(g_mu);
    if (g_file) std::fclose(g_file);
    g_path = path;
    g_max = maxBytes;
    g_echo = echoStdout;
    g_file = std::fopen(path.c_str(), "ab");
}

void Close() {
    std::lock_guard lk(g_mu);
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
}

void WriteV(const char* level, const char* fmt, va_list ap) {
    char msg[2048];
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2200];
    std::snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%s] %s\n", st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level, msg);
    std::lock_guard lk(g_mu);
    if (g_file) {
        std::fputs(line, g_file);
        std::fflush(g_file);
        RotateLocked();
    }
    if (g_echo) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (out && out != INVALID_HANDLE_VALUE) {
            DWORD written;
            WriteFile(out, line, DWORD(std::strlen(line)), &written, nullptr);
        }
    }
    OutputDebugStringA(line);
}

void Write(const char* level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteV(level, fmt, ap);
    va_end(ap);
}

}  // namespace dt::log
