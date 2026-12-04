#pragma once
// Logging for the shared phone-client code (client_*.h). Each app installs a sink that
// forwards to its native log (logcat on Android, os_log on iOS); without one, messages
// go to stderr, which is what the host tests use.
#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace abclient {

enum class LogLevel { Info, Error };
using LogSink = void (*)(LogLevel level, const char* message);

inline std::atomic<LogSink>& logSink() {
    static std::atomic<LogSink> sink{nullptr};
    return sink;
}
inline void setLogSink(LogSink sink) { logSink().store(sink); }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void writeLog(LogLevel level, const char* format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (LogSink sink = logSink().load()) {
        sink(level, message);
    } else {
        std::fprintf(stderr, "[AudioBridge] %s\n", message);
    }
}

} // namespace abclient

#define AB_LOGI(...) ::abclient::writeLog(::abclient::LogLevel::Info, __VA_ARGS__)
#define AB_LOGE(...) ::abclient::writeLog(::abclient::LogLevel::Error, __VA_ARGS__)
