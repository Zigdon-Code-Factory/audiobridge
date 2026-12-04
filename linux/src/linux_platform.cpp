#include "linux_platform.h"
#include <gio/gio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace LinuxPlatform {
std::string dataDir() {
    auto path = std::filesystem::path(g_get_user_data_dir()) / "audiobridge-server";
    struct stat st{};
    if (g_mkdir_with_parents(path.c_str(), 0700) != 0 || lstat(path.c_str(), &st) != 0 ||
        !S_ISDIR(st.st_mode) || st.st_uid != getuid() || chmod(path.c_str(), 0700) != 0)
        throw std::runtime_error("Cannot open private AudioBridge server data directory");
    return path.string();
}
std::string exeDir() {
    std::vector<char> name(4096);
    auto n = readlink("/proc/self/exe", name.data(), name.size()-1);
    if (n <= 0 || n >= static_cast<ssize_t>(name.size()-1)) return "./";
    return std::filesystem::path(std::string(name.data(), n)).parent_path().string() + "/";
}
bool atomicWrite(const std::string& path, const std::string& bytes) {
    std::string temporary = path + ".tmp.XXXXXX";
    int fd = mkstemp(temporary.data());
    if (fd < 0) return false;
    bool ok = fchmod(fd, 0600) == 0;
    size_t offset = 0;
    while (ok && offset < bytes.size()) {
        const auto n = write(fd, bytes.data()+offset, bytes.size()-offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        offset += n;
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok) ok = rename(temporary.c_str(), path.c_str()) == 0;
    if (!ok) unlink(temporary.c_str());
    return ok;
}
std::wstring wide(const std::string& value) {
    glong length = 0;
    g_autofree gunichar* chars = g_utf8_to_ucs4(value.c_str(), value.size(), nullptr, &length, nullptr);
    if (!chars) return {};
    return std::wstring(chars, chars + length);
}
std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    std::vector<gunichar> chars(value.begin(), value.end());
    g_autofree char* s = g_ucs4_to_utf8(chars.data(), chars.size(), nullptr, nullptr, nullptr);
    return s ? s : "";
}
namespace {
constexpr const char* playerInterface = "org.mpris.MediaPlayer2.Player";
constexpr const char* playerPath = "/org/mpris/MediaPlayer2";
GVariant* call(GDBusConnection* bus, const char* dest, const char* path, const char* iface,
               const char* method, GVariant* parameters, const GVariantType* replyType) {
    return g_dbus_connection_call_sync(bus, dest, path, iface, method, parameters, replyType,
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 350, nullptr, nullptr);
}
std::string propertyString(GVariant* dict, const char* name) {
    const char* text = nullptr;
    return dict && g_variant_lookup(dict, name, "&s", &text) && text ? text : "";
}
std::string quote(const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c < 32) { char b[7]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
        else out += c;
    }
    return out + "\"";
}
struct Player { std::string service; GVariant* properties = nullptr; };
Player active(GDBusConnection* bus) {
    g_autoptr(GVariant) list = call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "ListNames", nullptr, G_VARIANT_TYPE("(as)"));
    if (!list) return {};
    g_autoptr(GVariant) names = g_variant_get_child_value(list, 0);
    GVariantIter it;
    const char* name;
    g_variant_iter_init(&it, names);
    Player selected;
    unsigned count=0;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(900);
    while (g_variant_iter_next(&it, "&s", &name)) {
        if(std::chrono::steady_clock::now()>deadline)break;
        if (!g_str_has_prefix(name, "org.mpris.MediaPlayer2.") || ++count > 12) continue;
        g_autoptr(GVariant) result = call(bus, name, playerPath, "org.freedesktop.DBus.Properties",
            "GetAll", g_variant_new("(s)", playerInterface), G_VARIANT_TYPE("(a{sv})"));
        if (!result) continue;
        auto* props = g_variant_get_child_value(result, 0);
        bool playing = propertyString(props, "PlaybackStatus") == "Playing";
        if (selected.service.empty() || playing) {
            if (selected.properties) g_variant_unref(selected.properties);
            selected = {name, props};
        } else g_variant_unref(props);
        if (playing) break;
    }
    return selected;
}
}
std::string mediaAction(int command) {
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return "PC media service unavailable";
    auto p = active(bus);
    if (p.properties) g_variant_unref(p.properties);
    const char* method = command == 0x10 ? "PlayPause" : command == 0x11 ? "Next" : command == 0x12 ? "Previous" : nullptr;
    if (p.service.empty() || !method) return "No active PC media session";
    g_autoptr(GVariant) reply = call(bus, p.service.c_str(), playerPath, playerInterface, method, nullptr, G_VARIANT_TYPE_UNIT);
    return reply ? "" : "PC media action failed";
}
std::string mediaInfo() {
    static constexpr const char* empty = R"({"t":"","a":"","al":"","s":0,"p":0,"d":0})";
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return empty;
    auto p = active(bus);
    g_autoptr(GVariant) props = p.properties;
    if (!props) return empty;
    g_autoptr(GVariant) meta = g_variant_lookup_value(props, "Metadata", G_VARIANT_TYPE("a{sv}"));
    if (!meta) return empty;
    std::string artist;
    g_autoptr(GVariant) artists = g_variant_lookup_value(meta, "xesam:artist", G_VARIANT_TYPE("as"));
    if (artists) {
        GVariantIter it; const char* item; g_variant_iter_init(&it, artists);
        while (g_variant_iter_next(&it, "&s", &item)) { if (!artist.empty()) artist += ", "; artist += item; }
    }
    gint64 length=0, position=0;
    g_variant_lookup(meta, "mpris:length", "x", &length);
    g_variant_lookup(props, "Position", "x", &position);
    auto status = propertyString(props,"PlaybackStatus");
    return "{\"t\":" + quote(propertyString(meta,"xesam:title")) +
        ",\"a\":" + quote(artist) + ",\"al\":" + quote(propertyString(meta,"xesam:album")) +
        ",\"s\":" + (status == "Playing" ? "1" : status == "Paused" ? "2" : "0") +
        ",\"p\":" + std::to_string(std::max<gint64>(0,position)/1000) +
        ",\"d\":" + std::to_string(std::max<gint64>(0,length)/1000) + "}";
}
}
