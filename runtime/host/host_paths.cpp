#include "host_paths.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <array>
#include <string>

namespace HostPaths {

std::filesystem::path ExeDir()
{
#ifdef _WIN32
    std::array<wchar_t, 32768> buffer{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length && length < buffer.size())
        return std::filesystem::path(buffer.data(), buffer.data() + length).parent_path();
#else
    std::array<char, 4096> buffer{};
    const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length > 0 && static_cast<std::size_t>(length) < buffer.size())
        return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(length)))
            .parent_path();
#endif
    return std::filesystem::current_path();
}

} // namespace HostPaths
