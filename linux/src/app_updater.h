#pragma once
#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <string>

namespace linux_update {
struct Release {std::string version,url,sha256; uint64_t size=0;};
std::string assetName();
std::optional<Release> parseRelease(const std::string& json,const std::string& current,const std::string& asset);
bool validPortable(const std::filesystem::path& dir);
bool extractBundle(const std::filesystem::path& archive,const std::filesystem::path& directory);
std::string sha256(const std::filesystem::path& path);
bool swapPortableBundle(const std::filesystem::path& target,const std::filesystem::path& stage,
                        const std::function<bool(const std::filesystem::path&)>& launch);
int applyUpdate(const std::string& pid,const std::string& stage);
}
class AppUpdater {
public:
    explicit AppUpdater(std::function<void()> restart):restart_(std::move(restart)){}
    ~AppUpdater();
    void check();
    void install();
    std::string stateJson() const;
private:
    void state(std::string phase,std::string message,double progress=0);
    bool busy() const;
    mutable std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> closing_{false};
    std::function<void()> restart_;
    std::optional<linux_update::Release> release_;
    std::string phase_="idle",message_="Check the official GitHub release for a newer Linux build.";
    double progress_=0;
};
