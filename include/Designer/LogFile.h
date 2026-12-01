// LogFile.h
// 日志文件大小上限与轮转（designer.log / launcher.log）。
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <io.h>   // _dup2 / _fileno
#endif

namespace Designer::LogFile {

inline constexpr std::uintmax_t kDesignerMaxBytes = 16ull * 1024 * 1024;  // 16 MiB
inline constexpr std::uintmax_t kLauncherMaxBytes = 2ull * 1024 * 1024;   // 2 MiB

inline std::uintmax_t fileSize(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
    return ec ? 0 : size;
}

// 达到上限时把当前文件轮转为 <path>.1（覆盖旧备份）；失败则截断当前文件。
inline void rotateIfNeeded(const std::string& path, std::uintmax_t maxBytes) {
    std::error_code ec;
    const auto p = std::filesystem::u8path(path);
    const auto size = std::filesystem::file_size(p, ec);
    if (ec || size < maxBytes) return;
    const auto old = std::filesystem::u8path(path + ".1");
    std::filesystem::remove(old, ec);
    std::filesystem::rename(p, old, ec);
    if (ec) {
        ec.clear();
        std::filesystem::resize_file(p, 0, ec);
    }
}

// 重定向 stdout/stderr 追加到 path（先轮转）；header 写入新文件首行。
inline bool openAppend(const std::string& path, const char* header, std::uintmax_t maxBytes) {
#ifdef _WIN32
    rotateIfNeeded(path, maxBytes);
    std::fflush(stdout);
    std::fflush(stderr);
    const std::wstring wpath = std::filesystem::u8path(path).wstring();
    FILE* f = nullptr;
    if (_wfreopen_s(&f, wpath.c_str(), L"a", stdout) != 0 || !f) return false;
    // stderr 复制 stdout 的 fd：重复打开同一文件会被共享模式拒绝，导致日志路径未生效。
    const int outFd = _fileno(stdout);
    if (outFd >= 0) _dup2(outFd, _fileno(stderr));
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::fprintf(stdout, "\n--- %s %s %s ---\n", header, __DATE__, __TIME__);
    std::fflush(stdout);
    return true;
#else
    (void)path;
    (void)header;
    (void)maxBytes;
    return false;
#endif
}

// 运行期达到上限：先释放当前日志，再删除旧 .1、当前转 .1，最后新开 designer.log 继续写。
inline bool rotateOpenLog(const std::string& path, std::uintmax_t maxBytes) {
#ifdef _WIN32
    std::error_code ec;
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
    if (ec || size < maxBytes) return false;
    std::fprintf(stdout, "\n--- log rotated to .1 (size cap) ---\n");
    std::fflush(stdout);
    std::fflush(stderr);
    // 先切到 NUL 释放文件句柄，否则 Windows 下无法 rename 正在写入的日志。
    FILE* nul = nullptr;
    if (_wfreopen_s(&nul, L"NUL", L"a", stdout) != 0 || !nul) return false;
    const int nulFd = _fileno(stdout);
    if (nulFd >= 0) _dup2(nulFd, _fileno(stderr));
    rotateIfNeeded(path, maxBytes);
    return openAppend(path, "CornerstoneDesigner runtime rotation", maxBytes);
#else
    (void)path;
    (void)maxBytes;
    return false;
#endif
}

}  // namespace Designer::LogFile
