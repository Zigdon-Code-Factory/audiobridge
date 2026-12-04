#pragma once
#include <string>
namespace LinuxPlatform {
std::string dataDir();
std::string exeDir();
bool atomicWrite(const std::string& path, const std::string& bytes);
std::wstring wide(const std::string& value);
std::string utf8(const std::wstring& value);
std::string mediaAction(int command);
std::string mediaInfo();
}
