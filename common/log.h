// Thread-safe logging to a rotating file and, when one is attached, the console.
#pragma once
#include <cstdarg>
#include <string>

namespace dt::log {

// path: log file. maxBytes: rotate to "<path>.1" when exceeded. echoStdout: also print to stdout.
void Open(const std::string& path, std::size_t maxBytes, bool echoStdout);
void Close();

void Write(const char* level, const char* fmt, ...);
void WriteV(const char* level, const char* fmt, va_list ap);

}  // namespace dt::log

#define DT_INFO(...) ::dt::log::Write("info", __VA_ARGS__)
#define DT_WARN(...) ::dt::log::Write("warn", __VA_ARGS__)
#define DT_ERROR(...) ::dt::log::Write("error", __VA_ARGS__)
