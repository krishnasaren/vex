#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#  define NOMINMAX
#  include <windows.h>
#elif defined(__APPLE__)
#  include <mach-o/dyld.h>
#  include <unistd.h>
#elif defined(__linux__)
#  include <unistd.h>
#endif

namespace vex::toolchain {
namespace fs = std::filesystem;

inline fs::path executablePath(const char* argv0) {
#if defined(_WIN32)
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length > 0 && length < buffer.size()) {
        buffer.resize(length);
        return fs::path(buffer);
    }
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::vector<char> buffer(size + 1, '\0');
        if (_NSGetExecutablePath(buffer.data(), &size) == 0)
            return fs::weakly_canonical(fs::path(buffer.data()));
    }
#elif defined(__linux__)
    std::array<char, 4096> buffer{};
    const ssize_t length = ::readlink(
        "/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length > 0)
        return fs::path(std::string(buffer.data(),
                                    static_cast<std::size_t>(length)));
#endif

    std::error_code ec;
    fs::path candidate = argv0 && *argv0 ? fs::path(argv0) : fs::path{};
    if (candidate.is_relative())
        candidate = fs::absolute(candidate, ec);
    if (!ec && !candidate.empty() && fs::exists(candidate, ec))
        return fs::weakly_canonical(candidate, ec);
    return {};
}

inline fs::path resourceRoot(const fs::path& executable) {
    if (executable.empty())
        return {};

    const fs::path executableDir = executable.parent_path();
    const std::array<fs::path, 3> candidates = {
        executableDir,
        executableDir.parent_path(),
        fs::current_path()
    };

    for (const fs::path& candidate : candidates) {
        std::error_code ec;
        if (fs::is_directory(candidate / "runtime", ec))
            return fs::weakly_canonical(candidate, ec);
    }
    return {};
}

inline bool supportsBundledLinuxX86_64(std::string_view targetTriple) {
    std::string triple(targetTriple);
    std::transform(triple.begin(), triple.end(), triple.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return triple.find("linux") != std::string::npos &&
           (triple.find("x86_64") != std::string::npos ||
            triple.find("amd64") != std::string::npos);
}

inline fs::path runtimeArchive(const fs::path& root,
                               std::string_view targetTriple) {
    if (!supportsBundledLinuxX86_64(targetTriple))
        return {};
    const fs::path path = root / "runtime" / "libvexruntime.a";
    return fs::is_regular_file(path) ? path : fs::path{};
}

inline fs::path startupArchive(const fs::path& root,
                               std::string_view targetTriple) {
    if (!supportsBundledLinuxX86_64(targetTriple))
        return {};
    const fs::path path = root / "runtime" / "libvexcrt_start.a";
    return fs::is_regular_file(path) ? path : fs::path{};
}

inline fs::path compilerRTArchive(const fs::path& root,
                                 std::string_view targetTriple) {
    std::string triple(targetTriple);
    std::transform(triple.begin(), triple.end(), triple.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (triple.find("linux") == std::string::npos)
        return {};

    std::string archive;
    if (triple.find("aarch64") != std::string::npos ||
        triple.find("arm64") != std::string::npos) {
        archive = "libclang_rt.builtins-aarch64.a";
    } else if (triple.find("riscv64") != std::string::npos) {
        archive = "libclang_rt.builtins-riscv64.a";
    } else if (triple.find("x86_64") != std::string::npos ||
               triple.find("amd64") != std::string::npos) {
        archive = "libclang_rt.builtins-x86_64.a";
    } else {
        return {};
    }

    const fs::path path = root / "runtime" / "builtins" / archive;
    return fs::is_regular_file(path) ? path : fs::path{};
}

} // namespace vex::toolchain
