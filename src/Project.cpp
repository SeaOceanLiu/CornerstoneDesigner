// Project.cpp
// CornerstoneDesigner
//
// 工程清单（.cdproj）、新建工程骨架、生成文件防覆盖守卫、派生布局严格校验与工程模板实现（设计 21 阶段 1）。

#include "Designer/Project.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace Designer {

namespace {

namespace fs = std::filesystem;

constexpr const char* kBom = "\xEF\xBB\xBF";
constexpr const char* kDefaultLayoutRel = "ui/main.csd";
constexpr const char* kDefaultGeneratedDir = "build/generated";
constexpr const char* kDefaultSourceRoot = "src";
constexpr const char* kCmakeTargetName = "cornerstone_app";
constexpr const char* kInitialControlId = "label_1";
constexpr const char* kInitialControlCaption = "Hello Cornerstone";
constexpr int kInitialControlX = 40;
constexpr int kInitialControlY = 40;
constexpr int kInitialControlWidth = 240;
constexpr int kInitialControlHeight = 32;
constexpr int kInitialControlFontSize = 16;
constexpr const char* kInitialControlTextColor = "#FFFFFFFF";
constexpr size_t kMaxProjectNameBytes = 128;
constexpr size_t kLongPathThreshold = 250;
constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

constexpr const char* kRequiredRuntimeDlls[] = {
    "UICornerstone.dll",
    "UIBackend_sdl3.dll",
    "SDL3.dll",
    "SDL3_ttf.dll",
    "SDL3_image.dll",
};

std::atomic<uint64_t> g_tempSequence{ 0 };

// 单遍占位符替换：替换结果不会再被后续占位符扫描（避免标题含 @W@/@H@ 被二次替换）
std::string replacePlaceholdersOnce(const std::string& text,
                                    const std::vector<std::pair<std::string, std::string>>& replacements) {
    std::string out;
    out.reserve(text.size() + 64);
    size_t i = 0;
    while (i < text.size()) {
        bool matched = false;
        for (const auto& kv : replacements) {
            if (!kv.first.empty() && text.compare(i, kv.first.size(), kv.first) == 0) {
                out += kv.second;
                i += kv.first.size();
                matched = true;
                break;
            }
        }
        if (!matched) {
            out.push_back(text[i]);
            ++i;
        }
    }
    return out;
}

// CMake 双引号字符串转义（公共 API 直接传入任意工程名时仍可生成可解析脚本）
std::string cmakeEscapeQuoted(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '$': out += "\\$"; break;
            case '\r':
            case '\n':
            case '\t': out.push_back(' '); break;
            default: out.push_back((char)c); break;
        }
    }
    return out;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

std::string pathJoin(const std::string& base, const std::string& rel) {
    if (base.empty()) return rel;
    if (rel.empty()) return base;
    if (base.back() == '/') return base + rel;
    return base + "/" + rel;
}

std::string parentDirectory(const std::string& absPath) {
    if (absPath.empty()) return {};
    return fs::u8path(absPath).parent_path().generic_u8string();
}

// UTF-8 → 绝对、正斜杠、词法规范化路径（不添加 \\?\ 前缀）
std::string toAbsoluteNormalized(const std::string& utf8) {
    if (utf8.empty()) return {};
    std::string s = utf8;
    for (char& c : s)
        if (c == '\\') c = '/';
    if (s.rfind("//?/", 0) == 0) s = s.substr(4);
    std::error_code ec;
    fs::path raw = fs::u8path(s);
    fs::path abs;
    if (raw.is_absolute()) {
        abs = raw;
    } else {
        const fs::path cwd = fs::current_path(ec);
        if (ec) return {};
        abs = cwd / raw;
    }
    abs = abs.lexically_normal();
    std::string out = abs.generic_u8string();
    if (out.rfind("//?/", 0) == 0) out = out.substr(4);
    while (out.size() > 1 && out.back() == '/') {
        if (out.size() == 3 && out[1] == ':') break;
        out.pop_back();
    }
    return out;
}

// UTF-8 → filesystem 路径（Windows 超长路径自动加 \\?\ 前缀）
fs::path toFsPath(const std::string& utf8) {
    fs::path p = fs::u8path(utf8);
#ifdef _WIN32
    if (p.wstring().size() > kLongPathThreshold) {
        std::error_code ec;
        const fs::path abs = fs::absolute(p, ec);
        std::wstring ws = (ec ? p : abs).lexically_normal().wstring();
        for (wchar_t& c : ws)
            if (c == L'/') c = L'\\';
        if (ws.rfind(L"\\\\?\\", 0) != 0) {
            if (ws.rfind(L"\\\\", 0) == 0)
                ws = L"\\\\?\\UNC\\" + ws.substr(2);
            else
                ws = L"\\\\?\\" + ws;
        }
        return fs::path(ws);
    }
#endif
    return p;
}

bool isDirectoryPath(const std::string& utf8) {
    std::error_code ec;
    return !utf8.empty() && fs::is_directory(toFsPath(utf8), ec) && !ec;
}

bool isRegularFilePath(const std::string& utf8) {
    std::error_code ec;
    return !utf8.empty() && fs::is_regular_file(toFsPath(utf8), ec) && !ec;
}

bool isPathInsideRoot(const std::string& rootAbs, const std::string& candidateAbs) {
    std::string r = rootAbs;
    std::string c = candidateAbs;
#ifdef _WIN32
    r = toLowerAscii(r);
    c = toLowerAscii(c);
#endif
    while (r.size() > 1 && r.back() == '/') r.pop_back();
    while (c.size() > 1 && c.back() == '/') c.pop_back();
    if (r.empty() || c.size() <= r.size()) return false;
    if (c.compare(0, r.size(), r) != 0) return false;
    return c[r.size()] == '/';
}

bool isWindowsReservedDeviceName(const std::string& name) {
    std::string base = name;
    const size_t dot = base.find('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
    base = toLowerAscii(base);
    static const char* kReserved[] = { "con", "prn", "aux", "nul",
                                       "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
                                       "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9" };
    for (const char* r : kReserved)
        if (base == r) return true;
    return false;
}

bool readFileBytes(const std::string& absPath, std::string& out, bool& exists, std::string& err) {
    out.clear();
    exists = false;
    std::error_code ec;
    const fs::path fp = toFsPath(absPath);
    exists = fs::exists(fp, ec);
    if (ec) {
        err = u8"无法访问文件：" + absPath;
        return false;
    }
    if (!exists) return true;
    if (!fs::is_regular_file(fp, ec) || ec) {
        err = u8"路径不是普通文件：" + absPath;
        return false;
    }
    std::ifstream f(fp, std::ios::binary);
    if (!f) {
        err = u8"无法读取文件：" + absPath;
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (f.bad()) {
        err = u8"读取文件失败：" + absPath;
        return false;
    }
    return true;
}

bool writeFileAtomic(const std::string& absPath, const std::string& content, std::string& err) {
    const std::string parent = parentDirectory(absPath);
    if (!parent.empty()) {
        std::error_code ecDir;
        fs::create_directories(toFsPath(parent), ecDir);
        if (ecDir) {
            err = u8"无法创建目录：" + parent;
            return false;
        }
    }
    const uint64_t seq = g_tempSequence.fetch_add(1);
#ifdef _WIN32
    const unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    const unsigned long pid = 0;
#endif
    const std::string tempPath = absPath + ".tmp." + std::to_string(pid) + "." + std::to_string(seq);
    {
        std::ofstream f(toFsPath(tempPath), std::ios::binary | std::ios::trunc);
        if (!f) {
            err = u8"无法写入临时文件：" + tempPath;
            return false;
        }
        f.write(content.data(), (std::streamsize)content.size());
        f.flush();
        const bool ok = f.good();
        f.close();
        if (!ok || f.fail()) {
            std::error_code ecRm;
            fs::remove(toFsPath(tempPath), ecRm);
            err = u8"写入临时文件失败：" + tempPath;
            return false;
        }
    }
#ifdef _WIN32
    // 目标文件可能被短暂共享锁（索引/杀软/并发读取）占用：对共享/拒绝访问类错误短暂重试，
    // 避免原子替换偶发失败（原文件保持不变）。
    BOOL moved = FALSE;
    DWORD moveCode = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
        moved = MoveFileExW(toFsPath(tempPath).wstring().c_str(), toFsPath(absPath).wstring().c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (moved) break;
        moveCode = GetLastError();
        if (moveCode != ERROR_ACCESS_DENIED && moveCode != ERROR_SHARING_VIOLATION &&
            moveCode != ERROR_LOCK_VIOLATION) {
            break;
        }
        Sleep((DWORD)(5 * (attempt + 1)));
    }
    if (!moved) {
        const DWORD code = moveCode;
        std::error_code ecRm;
        fs::remove(toFsPath(tempPath), ecRm);
        err = u8"原子替换文件失败（错误码 " + std::to_string((unsigned long)code) + u8"）：" + absPath;
        return false;
    }
#else
    std::error_code ecRen;
    fs::rename(toFsPath(tempPath), toFsPath(absPath), ecRen);
    if (ecRen) {
        std::error_code ecRm;
        fs::remove(toFsPath(tempPath), ecRm);
        err = u8"原子替换文件失败：" + absPath;
        return false;
    }
#endif
    return true;
}

bool copyFileEntry(const std::string& srcAbs, const std::string& dstAbs, std::string& err) {
    const std::string parent = parentDirectory(dstAbs);
    if (!parent.empty()) {
        std::error_code ecDir;
        fs::create_directories(toFsPath(parent), ecDir);
        if (ecDir) {
            err = u8"无法创建目录：" + parent;
            return false;
        }
    }
    std::error_code ec;
    fs::copy_file(toFsPath(srcAbs), toFsPath(dstAbs), fs::copy_options::overwrite_existing, ec);
    if (ec) {
        err = u8"复制文件失败：" + srcAbs + u8" -> " + dstAbs;
        return false;
    }
    return true;
}

bool copyDirectoryRecursive(const std::string& srcAbs, const std::string& dstAbs, std::string& err) {
    std::error_code ec;
    fs::create_directories(toFsPath(dstAbs), ec);
    if (ec) {
        err = u8"无法创建目录：" + dstAbs;
        return false;
    }
    const fs::path srcRoot = toFsPath(srcAbs);
    fs::recursive_directory_iterator it(srcRoot, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        err = u8"无法遍历目录：" + srcAbs;
        return false;
    }
    const fs::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            err = u8"遍历目录失败：" + srcAbs;
            return false;
        }
        const fs::directory_entry& entry = *it;
        const fs::path rel = entry.path().lexically_relative(srcRoot);
        if (rel.empty()) continue;
        const std::string dstChild = pathJoin(dstAbs, rel.generic_u8string());
        std::error_code ecEntry;
        if (entry.is_directory(ecEntry) && !ecEntry) {
            fs::create_directories(toFsPath(dstChild), ecEntry);
            if (ecEntry) {
                err = u8"无法创建目录：" + dstChild;
                return false;
            }
        } else if (entry.is_regular_file(ecEntry) && !ecEntry) {
            if (!copyFileEntry(entry.path().generic_u8string(), dstChild, err)) return false;
        }
    }
    return true;
}

// 校验 UTF-8 字节序列（拒绝过长编码/代理区/超范围/控制字符）；返回是否合法
bool isValidUtf8Text(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if (c < 0x20 || c == 0x7F) return false;
            ++i;
            continue;
        }
        uint32_t cp = 0;
        size_t extra = 0;
        if (c >= 0xC2 && c <= 0xDF) {
            cp = c & 0x1F;
            extra = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            cp = c & 0x0F;
            extra = 2;
        } else if (c >= 0xF0 && c <= 0xF4) {
            cp = c & 0x07;
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= s.size()) return false;
        for (size_t j = 1; j <= extra; ++j) {
            const unsigned char cc = (unsigned char)s[i + j];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
            (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
            return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;           // 代理区
        if (cp >= 0x80 && cp <= 0x9F) return false;              // C1 控制字符
        if (cp == 0xFFFE || cp == 0xFFFF || (cp >= 0xFDD0 && cp <= 0xFDEF))
            return false;                                        // 非字符
        i += extra + 1;
    }
    return true;
}

// PropertyNames.h 校验：要求存在非注释行中的 kJsonContextMenuId = "context-menu-id" 定义
bool headerContainsContextMenuId(const std::string& path, bool& exists, bool& valid, std::string& err) {
    std::string text;
    if (!readFileBytes(path, text, exists, err)) return false;
    valid = false;
    if (!exists) return true;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos) {
            const bool commentLine = line.compare(first, 2, "//") == 0 || line.compare(first, 1, "*") == 0;
            if (!commentLine && line.find("kJsonContextMenuId") != std::string::npos &&
                line.find('=') != std::string::npos &&
                line.find("context-menu-id") != std::string::npos) {
                valid = true;
                break;
            }
        }
        if (end == text.size()) break;
        start = end + 1;
    }
    return true;
}

// 新建失败/异常时清理已写入的工程目录（原本为空目录则恢复为空目录）
struct TargetCleanup {
    std::string targetAbs;
    bool active = false;
    bool restoreEmpty = false;
    ~TargetCleanup() {
        if (!active || targetAbs.empty()) return;
        try {
            std::error_code ec;
            fs::remove_all(toFsPath(targetAbs), ec);
            if (restoreEmpty) {
                std::error_code ec2;
                fs::create_directories(toFsPath(targetAbs), ec2);
            }
        } catch (...) {
        }
    }
    void dismiss() { active = false; }
};

struct SkeletonShareInputs {
    std::string apiHeader;
    std::string propertyNamesHeader;
    std::string bindingDir;
    std::string runtimeDir;
    std::string assetsDir;
};

bool pickRegularFile(const std::vector<std::string>& candidates, std::string& picked) {
    for (const auto& c : candidates)
        if (isRegularFilePath(c)) {
            picked = c;
            return true;
        }
    return false;
}

bool pickDirectory(const std::vector<std::string>& candidates, std::string& picked) {
    for (const auto& c : candidates)
        if (isDirectoryPath(c)) {
            picked = c;
            return true;
        }
    return false;
}

bool assetsHasFonts(const std::string& assetsDir) {
    const std::string fontsDir = pathJoin(assetsDir, "fonts");
    if (!isDirectoryPath(fontsDir)) return false;
    std::error_code ec;
    fs::directory_iterator it(toFsPath(fontsDir), ec);
    if (ec) return false;
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) return false;
        std::error_code ecEntry;
        if (!it->is_regular_file(ecEntry) || ecEntry) continue;
        const std::string ext = toLowerAscii(it->path().extension().u8string());
        if (ext == ".ttf" || ext == ".otf") return true;
    }
    return false;
}

bool resolveShareInputs(const std::string& shareDir, SkeletonShareInputs& out, std::string& err) {
    if (shareDir.empty()) {
        err = u8"未指定 shareDir（设计器 share/发布包目录，需含 sdk 或 binding/runtime/assets）";
        return false;
    }
    const std::string share = toAbsoluteNormalized(shareDir);
    if (share.empty() || !isDirectoryPath(share)) {
        err = u8"shareDir 不存在或不是目录：" + shareDir;
        return false;
    }
    const std::string parent = parentDirectory(share);

    // UICornerstoneAPI.h：优先 binding/include，其次 sdk/include / include
    const std::vector<std::string> apiCandidates = {
        pathJoin(share, "binding/include/UICornerstoneAPI.h"),
        pathJoin(share, "sdk/binding/include/UICornerstoneAPI.h"),
        pathJoin(share, "sdk/include/UICornerstoneAPI.h"),
        pathJoin(share, "include/UICornerstoneAPI.h"),
        pathJoin(share, "sdk/UICornerstoneAPI.h"),
        pathJoin(share, "UICornerstoneAPI.h"),
    };
    if (!pickRegularFile(apiCandidates, out.apiHeader)) {
        err = u8"shareDir 中找不到 UICornerstoneAPI.h（应位于 binding/include 或 sdk/include）：" + share;
        return false;
    }
    {
        std::string apiText;
        bool apiExists = false;
        if (!readFileBytes(out.apiHeader, apiText, apiExists, err)) return false;
        if (!apiExists || apiText.find("UICornerstone_CreateInstanceFromPlugin") == std::string::npos ||
            apiText.find("UICornerstone_LoadLayout") == std::string::npos ||
            apiText.find("UICornerstone_GetControlId") == std::string::npos ||
            apiText.find("UICornerstone_SetTooltipProvider") == std::string::npos) {
            err = u8"UICornerstoneAPI.h 内容不匹配（缺少 T1/T4 所需 C ABI 声明）：" + out.apiHeader;
            return false;
        }
    }

    // PropertyNames.h 候选顺序：binding/include -> tools -> sdk/include / include；
    // 必须包含 kJsonContextMenuId，拒绝旧副本。
    const std::vector<std::string> propertyNameCandidates = {
        pathJoin(share, "binding/include/PropertyNames.h"),
        pathJoin(share, "sdk/binding/include/PropertyNames.h"),
        pathJoin(share, "tools/PropertyNames.h"),
        pathJoin(share, "sdk/tools/PropertyNames.h"),
        pathJoin(share, "sdk/include/PropertyNames.h"),
        pathJoin(share, "include/PropertyNames.h"),
    };
    std::vector<std::string> rejected;
    for (const auto& cand : propertyNameCandidates) {
        bool exists = false, valid = false;
        std::string readErr;
        if (!headerContainsContextMenuId(cand, exists, valid, readErr)) continue;
        if (!exists) continue;
        if (!valid) {
            rejected.push_back(cand);
            continue;
        }
        out.propertyNamesHeader = cand;
        break;
    }
    if (out.propertyNamesHeader.empty()) {
        err = u8"shareDir 中找不到包含 kJsonContextMenuId 的 PropertyNames.h（拒绝旧副本）";
        if (!rejected.empty()) {
            err += u8"；已拒绝：";
            for (size_t i = 0; i < rejected.size(); ++i) {
                if (i) err += ", ";
                err += rejected[i];
            }
        }
        return false;
    }

    // C++ binding：保留 cmake/include/src/samples 相对结构
    const std::vector<std::string> bindingCandidates = {
        pathJoin(share, "binding"),
        pathJoin(share, "sdk/binding"),
    };
    if (!pickDirectory(bindingCandidates, out.bindingDir) ||
        !isRegularFilePath(pathJoin(out.bindingDir, "CMakeLists.txt"))) {
        err = u8"shareDir 中找不到 binding/（需含 CMakeLists.txt）：" + share;
        return false;
    }

    // 运行时 DLL
    const std::vector<std::string> runtimeCandidates = {
        pathJoin(share, "sdk/runtime"),
        pathJoin(share, "runtime"),
        share,
        pathJoin(share, "sdk"),
    };
    auto runtimeComplete = [](const std::string& dir) {
        if (dir.empty() || !isDirectoryPath(dir)) return false;
        for (const char* dll : kRequiredRuntimeDlls)
            if (!isRegularFilePath(pathJoin(dir, dll))) return false;
        return true;
    };
    for (const auto& cand : runtimeCandidates) {
        if (runtimeComplete(cand)) {
            out.runtimeDir = cand;
            break;
        }
    }
    if (out.runtimeDir.empty() && runtimeComplete(parent)) out.runtimeDir = parent;
    if (out.runtimeDir.empty()) {
        err = u8"shareDir 缺少运行时 DLL（需要 UICornerstone.dll/UIBackend_sdl3.dll/SDL3.dll/SDL3_ttf.dll/SDL3_image.dll）：" + share;
        return false;
    }

    // assets/（含 fonts/ 默认字体）
    const std::vector<std::string> assetCandidates = {
        pathJoin(share, "assets"),
        pathJoin(share, "sdk/assets"),
        pathJoin(parent, "assets"),
    };
    for (const auto& cand : assetCandidates) {
        if (isDirectoryPath(cand) && assetsHasFonts(cand)) {
            out.assetsDir = cand;
            break;
        }
    }
    if (out.assetsDir.empty()) {
        err = u8"shareDir 中找不到含 fonts/ 默认字体的 assets 目录：" + share;
        return false;
    }
    return true;
}

std::string buildInitialCsdText(const std::string& projectName) {
    nlohmann::json meta;
    meta["canvas"] = {
        { "width", (double)kDefaultProjectWindowWidth },
        { "height", (double)kDefaultProjectWindowHeight },
        { "title", projectName },
    };
    meta["callbackEntries"] = nlohmann::json::object();
    meta["tooltipCallbacks"] = nlohmann::json::object();
    meta["contextMenuTargets"] = nlohmann::json::object();
    meta["partMigration"] = 3;

    nlohmann::json layout;
    layout["viewport"] = {
        { "width", (double)kDefaultProjectWindowWidth },
        { "height", (double)kDefaultProjectWindowHeight },
        { "background", "#FFFFFFFF" },
        { "id", "canvas" },
    };
    nlohmann::json startControl;
    startControl["type"] = "label";
    startControl["id"] = kInitialControlId;
    startControl["rect"] = {
        { "x", kInitialControlX },
        { "y", kInitialControlY },
        { "w", kInitialControlWidth },
        { "h", kInitialControlHeight },
    };
    startControl["caption"] = kInitialControlCaption;
    startControl["font-size"] = kInitialControlFontSize;
    startControl["font"] = { { "size", kInitialControlFontSize } };
    startControl["colors"] = { { "text", { { "normal", kInitialControlTextColor } } } };
    layout["controls"] = nlohmann::json::array({ startControl });

    nlohmann::json csd;
    csd["app"] = "CornerstoneDesigner";
    csd["version"] = 1;
    csd["metadata"] = std::move(meta);
    csd["layout"] = std::move(layout);
    return csd.dump(2) + "\n";
}

// 新建工程一键构建脚本（build_debug.bat / build_release.bat）。
// CRLF + 纯 ASCII：cmd 以 OEM 代码页读取批处理，非 ASCII 内容可能破坏解析；
// 可执行文件名随工程名（可能含中文/空格），脚本用通配枚举打印实际产物。
std::string buildProjectBuildScriptText(bool release) {
    const char* cfg = release ? "Release" : "Debug";
    std::string s;
    s += "@echo off\r\n";
    s += "rem ============================================================\r\n";
    s += "rem  CornerstoneDesigner - project build script (";
    s += cfg;
    s += ")\r\n";
    s += "rem  Double-click: configure + build; output: build\\";
    s += cfg;
    s += "\\\r\n";
    s += "rem  Requires CMake + Visual Studio (MSVC) toolchain.\r\n";
    s += "rem ============================================================\r\n";
    s += "setlocal\r\n";
    s += "cd /d \"%~dp0\"\r\n";
    s += "\r\n";
    s += "cmake -S . -B build\r\n";
    s += "if errorlevel 1 goto :fail\r\n";
    s += "cmake --build build --config ";
    s += cfg;
    s += "\r\n";
    s += "if errorlevel 1 goto :fail\r\n";
    s += "\r\n";
    s += "echo.\r\n";
    s += "for %%F in (\"build\\";
    s += cfg;
    s += "\\*.exe\") do echo [OK] %%~fF\r\n";
    s += "pause\r\n";
    s += "exit /b 0\r\n";
    s += "\r\n";
    s += ":fail\r\n";
    s += "echo.\r\n";
    s += "echo [FAILED] see messages above.\r\n";
    s += "pause\r\n";
    s += "exit /b 1\r\n";
    return s;
}

std::string escapeCString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\%03o", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    return out;
}

bool parseManifestJson(const nlohmann::json& j, ProjectManifest& out, std::string& err) {
    if (!j.is_object()) {
        err = u8"工程清单必须是 JSON 对象";
        return false;
    }
    auto requireString = [&](const char* key, std::string& dst) -> bool {
        if (!j.contains(key) || !j[key].is_string()) {
            err = std::string(u8"工程清单缺少字符串字段：") + key;
            return false;
        }
        dst = j[key].get<std::string>();
        return true;
    };
    ProjectManifest m;
    if (!requireString("format", m.format)) return false;
    if (!j.contains("version") ||
        !(j["version"].is_number_integer() || j["version"].is_number_unsigned())) {
        err = u8"工程清单缺少整数字段：version";
        return false;
    }
    m.version = j["version"].get<int>();
    if (!requireString("name", m.name)) return false;
    if (!requireString("language", m.language)) return false;
    {
        std::string rawLayout;
        if (!requireString("layout", rawLayout)) return false;
        const std::string norm = normalizeRelativePath(rawLayout);
        if (norm.empty()) {
            err = u8"layout 路径不安全：" + rawLayout;
            return false;
        }
        m.layout = norm;
    }

    if (!j.contains("sourceRoots") || !j["sourceRoots"].is_array()) {
        err = u8"工程清单缺少数组字段：sourceRoots";
        return false;
    }
    m.sourceRoots.clear();
    for (const auto& item : j["sourceRoots"]) {
        if (!item.is_string()) {
            err = u8"sourceRoots 项必须是字符串";
            return false;
        }
        const std::string norm = normalizeRelativePath(item.get<std::string>());
        if (norm.empty()) {
            err = u8"sourceRoots 路径不安全：" + item.get<std::string>();
            return false;
        }
        m.sourceRoots.push_back(norm);
    }

    if (!j.contains("build") || !j["build"].is_object()) {
        err = u8"工程清单缺少对象字段：build";
        return false;
    }
    const auto& b = j["build"];
    if (b.contains("system") && b["system"].is_string()) {
        m.build.system = b["system"].get<std::string>();
    } else {
        err = u8"工程清单缺少字符串字段：build.system";
        return false;
    }
    if (b.contains("file") && b["file"].is_string()) {
        const std::string norm = normalizeRelativePath(b["file"].get<std::string>());
        if (norm.empty()) {
            err = u8"build.file 路径不安全：" + b["file"].get<std::string>();
            return false;
        }
        m.build.file = norm;
    } else {
        err = u8"工程清单缺少字符串字段：build.file";
        return false;
    }
    if (b.contains("outputDir") && b["outputDir"].is_string()) {
        const std::string norm = normalizeRelativePath(b["outputDir"].get<std::string>());
        if (norm.empty()) {
            err = u8"build.outputDir 路径不安全：" + b["outputDir"].get<std::string>();
            return false;
        }
        m.build.outputDir = norm;
    } else {
        err = u8"工程清单缺少字符串字段：build.outputDir";
        return false;
    }

    if (!j.contains("generated") || !j["generated"].is_object()) {
        err = u8"工程清单缺少对象字段：generated";
        return false;
    }
    const auto& g = j["generated"];
    if (g.contains("outputDir") && g["outputDir"].is_string()) {
        const std::string norm = normalizeRelativePath(g["outputDir"].get<std::string>());
        if (norm.empty()) {
            err = u8"generated.outputDir 路径不安全：" + g["outputDir"].get<std::string>();
            return false;
        }
        m.generated.outputDir = norm;
    } else {
        err = u8"工程清单缺少字符串字段：generated.outputDir";
        return false;
    }
    m.generated.files.clear();
    if (g.contains("files")) {
        if (!g["files"].is_object()) {
            err = u8"generated.files 必须是对象";
            return false;
        }
        std::set<std::string> seenKeys;
        for (auto it = g["files"].begin(); it != g["files"].end(); ++it) {
            const std::string normKey = normalizeRelativePath(it.key());
            if (normKey.empty()) {
                err = u8"generated.files 路径不安全：" + it.key();
                return false;
            }
            if (!seenKeys.insert(normKey).second) {
                err = u8"generated.files 存在重复路径：" + normKey;
                return false;
            }
            const auto& rv = it.value();
            if (!rv.is_object()) {
                err = u8"generated.files 记录必须是对象：" + normKey;
                return false;
            }
            if (!rv.contains("hash") || !rv["hash"].is_string()) {
                err = u8"generated.files 记录缺少 hash：" + normKey;
                return false;
            }
            if (!rv.contains("ownership") || !rv["ownership"].is_string()) {
                err = u8"generated.files 记录缺少 ownership：" + normKey;
                return false;
            }
            GeneratedFileRecord rec;
            rec.hash = rv["hash"].get<std::string>();
            rec.ownership = rv["ownership"].get<std::string>();
            m.generated.files[normKey] = std::move(rec);
        }
    }

    if (!m.validate(err)) return false;
    out = std::move(m);
    return true;
}

}  // namespace

// ─────────────────────────── 路径/名称校验工具 ───────────────────────────

bool isValidProjectLanguage(const std::string& language) {
    return language == "c" || language == "cpp";
}

bool isValidProjectName(const std::string& name, std::string* reason) {
    auto fail = [&](const char* msg) {
        if (reason) *reason = msg;
        return false;
    };
    if (name.empty()) return fail(u8"工程名不能为空");
    if (name.size() > kMaxProjectNameBytes) return fail(u8"工程名过长");
    if (name == "." || name == "..") return fail(u8"工程名不能为 . 或 ..");
    if (name.front() == '.' || name.back() == '.' || name.front() == ' ' || name.back() == ' ')
        return fail(u8"工程名不能以点或空格开头/结尾");
    if (!isValidUtf8Text(name))
        return fail(u8"工程名不是合法 UTF-8 或包含控制字符");
    for (unsigned char c : name) {
        if (c < 0x80) {
            const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            c == ' ' || c == '_' || c == '-' || c == '.';
            if (!ok) return fail(u8"工程名包含非法字符（仅允许字母/数字/空格/_/-/. 与非 ASCII 字符）");
        }
    }
    if (isWindowsReservedDeviceName(name)) return fail(u8"工程名是 Windows 保留设备名");
    return true;
}

std::string normalizeRelativePath(const std::string& path) {
    if (path.empty()) return {};
    std::string s = path;
    for (char& c : s)
        if (c == '\\') c = '/';
    if (s.empty() || s.front() == '/') return {};
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7F) return {};
        if (c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return {};
    }
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        if (j > i) {
            std::string seg = s.substr(i, j - i);
            if (seg == "." || seg == "..") return {};
            if (seg.back() == ' ' || seg.back() == '.') return {};
            if (isWindowsReservedDeviceName(seg)) return {};
            parts.push_back(std::move(seg));
        }
        i = j + 1;
    }
    if (parts.empty()) return {};
    std::string out;
    for (size_t k = 0; k < parts.size(); ++k) {
        if (k) out.push_back('/');
        out += parts[k];
    }
    return out;
}

bool isSafeRelativePath(const std::string& path) {
    return !normalizeRelativePath(path).empty();
}

bool resolveProjectPath(const std::string& projectRoot, const std::string& relPath,
                        std::string& absPathOut, std::string& err) {
    absPathOut.clear();
    if (projectRoot.empty()) {
        err = u8"工程根目录为空";
        return false;
    }
    const std::string norm = normalizeRelativePath(relPath);
    if (norm.empty()) {
        err = u8"工程相对路径非法：" + relPath;
        return false;
    }
    const std::string rootAbs = toAbsoluteNormalized(projectRoot);
    if (rootAbs.empty()) {
        err = u8"工程根目录无效：" + projectRoot;
        return false;
    }
    const std::string abs = pathJoin(rootAbs, norm);
    if (!isPathInsideRoot(rootAbs, abs)) {
        err = u8"路径越出工程根目录：" + relPath;
        return false;
    }
    absPathOut = abs;
    return true;
}

bool makeProjectRelativePath(const std::string& projectRoot, const std::string& pathOrAbs,
                             std::string& relOut, std::string& err) {
    relOut.clear();
    if (projectRoot.empty() || pathOrAbs.empty()) {
        err = u8"工程根目录或路径为空";
        return false;
    }
    std::string raw = pathOrAbs;
    for (char& c : raw)
        if (c == '\\') c = '/';
    if (raw.rfind("//?/", 0) == 0) raw = raw.substr(4);
    const bool hasDrive = raw.size() >= 2 && std::isalpha((unsigned char)raw[0]) && raw[1] == ':';
    const bool absolute = hasDrive || (!raw.empty() && raw[0] == '/');
    if (!absolute) {
        const std::string norm = normalizeRelativePath(raw);
        if (norm.empty()) {
            err = u8"工程相对路径非法：" + pathOrAbs;
            return false;
        }
        relOut = norm;
        return true;
    }
    const std::string abs = toAbsoluteNormalized(raw);
    const std::string rootAbs = toAbsoluteNormalized(projectRoot);
    if (abs.empty() || rootAbs.empty() || !isPathInsideRoot(rootAbs, abs)) {
        err = u8"路径不在工程根目录内：" + pathOrAbs;
        return false;
    }
    std::string rel = abs.substr(rootAbs.size());
    if (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    const std::string norm = normalizeRelativePath(rel);
    if (norm.empty()) {
        err = u8"路径不在工程根目录内：" + pathOrAbs;
        return false;
    }
    relOut = norm;
    return true;
}

std::string projectSourceExtension(const std::string& language) {
    return language == "cpp" ? "cpp" : "c";
}

std::string projectMainSourceRel(const std::string& language) {
    return "src/main." + projectSourceExtension(language);
}

std::string projectEventsSourceRel(const std::string& language) {
    return "src/events." + projectSourceExtension(language);
}

std::string computeContentHash(const std::string& bytes) {
    uint64_t h = kFnvOffsetBasis;
    for (unsigned char c : bytes) {
        h ^= (uint64_t)c;
        h *= kFnvPrime;
    }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
    return std::string(buf);
}

// ─────────────────────────── ProjectManifest ───────────────────────────

bool ProjectManifest::validate(std::string& err) const {
    if (format != kProjectFormat) {
        err = u8"工程清单 format 不受支持：" + format;
        return false;
    }
    if (version != kProjectVersion) {
        err = u8"工程清单 version 不受支持：" + std::to_string(version);
        return false;
    }
    std::string nameReason;
    if (!isValidProjectName(name, &nameReason)) {
        err = u8"工程名非法：" + nameReason;
        return false;
    }
    if (!isValidProjectLanguage(language)) {
        err = u8"工程语言非法（仅允许 c/cpp）：" + language;
        return false;
    }
    if (normalizeRelativePath(layout).empty()) {
        err = u8"layout 路径不安全：" + layout;
        return false;
    }
    if (sourceRoots.empty()) {
        err = u8"sourceRoots 不能为空";
        return false;
    }
    {
        std::set<std::string> roots;
        for (const auto& r : sourceRoots) {
            const std::string norm = normalizeRelativePath(r);
            if (norm.empty()) {
                err = u8"sourceRoots 路径不安全：" + r;
                return false;
            }
            if (!roots.insert(norm).second) {
                err = u8"sourceRoots 存在重复路径：" + norm;
                return false;
            }
        }
    }
    if (build.system != "cmake") {
        err = u8"build.system 仅支持 cmake：" + build.system;
        return false;
    }
    if (normalizeRelativePath(build.file).empty()) {
        err = u8"build.file 路径不安全：" + build.file;
        return false;
    }
    if (normalizeRelativePath(build.outputDir).empty()) {
        err = u8"build.outputDir 路径不安全：" + build.outputDir;
        return false;
    }
    if (normalizeRelativePath(generated.outputDir).empty()) {
        err = u8"generated.outputDir 路径不安全：" + generated.outputDir;
        return false;
    }
    {
        std::set<std::string> keys;
        for (const auto& kv : generated.files) {
            const std::string normKey = normalizeRelativePath(kv.first);
            if (normKey.empty()) {
                err = u8"generated.files 路径不安全：" + kv.first;
                return false;
            }
            if (!keys.insert(normKey).second) {
                err = u8"generated.files 存在重复路径：" + normKey;
                return false;
            }
            if (kv.second.hash.empty()) {
                err = u8"generated.files 记录缺少 hash：" + normKey;
                return false;
            }
            if (kv.second.ownership != kProjectOwnershipGenerated &&
                kv.second.ownership != kProjectOwnershipUser) {
                err = u8"generated.files ownership 非法：" + normKey + " -> " + kv.second.ownership;
                return false;
            }
        }
    }
    return true;
}

nlohmann::json ProjectManifest::toJson() const {
    auto normOrRaw = [](const std::string& p) {
        const std::string norm = normalizeRelativePath(p);
        return norm.empty() ? p : norm;
    };
    nlohmann::json j;
    j["format"] = format;
    j["version"] = version;
    j["name"] = name;
    j["language"] = language;
    j["layout"] = normOrRaw(layout);
    nlohmann::json roots = nlohmann::json::array();
    for (const auto& r : sourceRoots) roots.push_back(normOrRaw(r));
    j["sourceRoots"] = std::move(roots);
    j["build"] = {
        { "system", build.system },
        { "file", normOrRaw(build.file) },
        { "outputDir", normOrRaw(build.outputDir) },
    };
    nlohmann::json files = nlohmann::json::object();
    for (const auto& kv : generated.files) {
        const std::string key = normalizeRelativePath(kv.first);
        files[key.empty() ? kv.first : key] = {
            { "hash", kv.second.hash },
            { "ownership", kv.second.ownership },
        };
    }
    j["generated"] = {
        { "outputDir", normOrRaw(generated.outputDir) },
        { "files", std::move(files) },
    };
    return j;
}

bool ProjectManifest::load(const std::string& cdprojPath, ProjectManifest& out, std::string& err) {
    err.clear();
    const std::string abs = toAbsoluteNormalized(cdprojPath);
    if (abs.empty()) {
        err = u8"工程清单路径无效：" + cdprojPath;
        return false;
    }
    std::string bytes;
    bool exists = false;
    if (!readFileBytes(abs, bytes, exists, err)) return false;
    if (!exists) {
        err = u8"工程清单不存在：" + cdprojPath;
        return false;
    }
    if (bytes.rfind(kBom, 0) == 0) bytes.erase(0, 3);
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(bytes);
    } catch (const std::exception& e) {
        err = std::string(u8"工程清单 JSON 解析失败：") + e.what();
        return false;
    }
    ProjectManifest parsed;
    if (!parseManifestJson(j, parsed, err)) return false;
    parsed.projectRoot = parentDirectory(abs);
    parsed.manifestPath = abs;
    out = std::move(parsed);
    return true;
}

bool ProjectManifest::saveTo(const std::string& cdprojPath, std::string& err) const {
    err.clear();
    if (cdprojPath.empty()) {
        err = u8"工程清单保存路径为空";
        return false;
    }
    if (!validate(err)) return false;
    const std::string target = toAbsoluteNormalized(cdprojPath);
    if (target.empty()) {
        err = u8"工程清单保存路径无效：" + cdprojPath;
        return false;
    }
    return writeFileAtomic(target, toJson().dump(2) + "\n", err);
}

bool ProjectManifest::save(std::string& err) const {
    std::string target = manifestPath;
    if (target.empty()) {
        if (projectRoot.empty()) {
            err = u8"工程清单没有保存路径（manifestPath/projectRoot 均为空）";
            return false;
        }
        const std::string rootAbs = toAbsoluteNormalized(projectRoot);
        if (rootAbs.empty()) {
            err = u8"工程根目录无效：" + projectRoot;
            return false;
        }
        target = pathJoin(rootAbs, name + ".cdproj");
    }
    return saveTo(target, err);
}

bool ProjectManifest::resolvePath(const std::string& relPath, std::string& absPathOut, std::string& err) const {
    return resolveProjectPath(projectRoot, relPath, absPathOut, err);
}

bool ProjectManifest::relativePath(const std::string& pathOrAbs, std::string& relOut, std::string& err) const {
    return makeProjectRelativePath(projectRoot, pathOrAbs, relOut, err);
}

// ─────────────────────────── 新建工程骨架 ───────────────────────────

bool createProjectSkeleton(const std::string& parentDir,
                           const std::string& projectName,
                           const std::string& language,
                           const std::string& shareDir,
                           std::string& projectDirOut,
                           std::string& err,
                           ProjectManifest* manifestOut) {
    err.clear();
    projectDirOut.clear();
    TargetCleanup cleanup;
    try {
        std::string reason;
        if (!isValidProjectName(projectName, &reason)) {
            err = u8"工程名非法：" + reason;
            return false;
        }
        if (!isValidProjectLanguage(language)) {
            err = u8"工程语言非法（仅允许 c/cpp）：" + language;
            return false;
        }
        if (parentDir.empty()) {
            err = u8"父目录为空";
            return false;
        }
        const std::string parentAbs = toAbsoluteNormalized(parentDir);
        if (parentAbs.empty()) {
            err = u8"父目录无效：" + parentDir;
            return false;
        }
        std::error_code ec;
        fs::create_directories(toFsPath(parentAbs), ec);
        if (ec || !isDirectoryPath(parentAbs)) {
            err = u8"无法创建/访问父目录：" + parentDir;
            return false;
        }
        const std::string targetAbs = pathJoin(parentAbs, projectName);
        bool targetWasEmptyExisting = false;
        ec.clear();
        if (fs::exists(toFsPath(targetAbs), ec)) {
            if (ec || !fs::is_directory(toFsPath(targetAbs), ec) || ec) {
                err = u8"目标路径已存在且不是目录：" + targetAbs;
                return false;
            }
            std::error_code ecEmpty;
            const bool empty = fs::is_empty(toFsPath(targetAbs), ecEmpty);
            if (ecEmpty || !empty) {
                err = u8"目标目录已存在且非空：" + targetAbs;
                return false;
            }
            targetWasEmptyExisting = true;
        } else if (ec) {
            err = u8"无法检查目标目录：" + targetAbs;
            return false;
        }

        // 先完整校验 shareDir 输入，避免创建半成品目录
        SkeletonShareInputs inputs;
        if (!resolveShareInputs(shareDir, inputs, err)) return false;

        cleanup.targetAbs = targetAbs;
        cleanup.restoreEmpty = targetWasEmptyExisting;
        cleanup.active = true;
        ec.clear();
        fs::create_directories(toFsPath(targetAbs), ec);
        if (ec) {
            err = u8"无法创建工程目录：" + targetAbs;
            return false;
        }

        bool ok = true;
        const std::vector<std::string> dirs = {
            "ui", "src", "build/generated", "sdk/include", "sdk/runtime",
        };
        for (const auto& d : dirs) {
            std::error_code ecDir;
            fs::create_directories(toFsPath(pathJoin(targetAbs, d)), ecDir);
            if (ecDir) {
                err = u8"无法创建工程目录：" + pathJoin(targetAbs, d);
                ok = false;
                break;
            }
        }
        if (ok) ok = copyDirectoryRecursive(inputs.bindingDir, pathJoin(targetAbs, "sdk/binding"), err);
        if (ok) ok = copyDirectoryRecursive(inputs.assetsDir, pathJoin(targetAbs, "assets"), err);
        if (ok) ok = copyFileEntry(inputs.apiHeader, pathJoin(targetAbs, "sdk/include/UICornerstoneAPI.h"), err);
        if (ok) ok = copyFileEntry(inputs.propertyNamesHeader, pathJoin(targetAbs, "sdk/include/PropertyNames.h"), err);
        if (ok) {
            // binding 副本内若自带同名 PropertyNames.h，统一覆盖为已校验通过版本（避免旧副本残留）
            const std::string bindingInclude = pathJoin(targetAbs, "sdk/binding/include");
            if (isDirectoryPath(bindingInclude)) {
                ok = copyFileEntry(inputs.propertyNamesHeader, pathJoin(bindingInclude, "PropertyNames.h"), err);
            }
        }
        if (ok) {
            for (const char* dll : kRequiredRuntimeDlls) {
                ok = copyFileEntry(pathJoin(inputs.runtimeDir, dll), pathJoin(targetAbs, std::string("sdk/runtime/") + dll), err);
                if (!ok) break;
            }
        }
        if (ok) {
            // 运行时依赖：复制 runtimeDir 下全部 .dll（必需 5 个已在 resolveShareInputs 校验）
            std::error_code ecIt;
            fs::directory_iterator it(toFsPath(inputs.runtimeDir), ecIt);
            if (ecIt) {
                err = u8"无法遍历运行时目录：" + inputs.runtimeDir;
                ok = false;
            } else {
                const fs::directory_iterator end;
                for (; it != end; it.increment(ecIt)) {
                    if (ecIt) {
                        err = u8"遍历运行时目录失败：" + inputs.runtimeDir;
                        ok = false;
                        break;
                    }
                    std::error_code ecEntry;
                    if (!it->is_regular_file(ecEntry) || ecEntry) continue;
                    const std::string ext = toLowerAscii(it->path().extension().u8string());
                    if (ext != ".dll") continue;
                    const std::string fileName = it->path().filename().u8string();
                    ok = copyFileEntry(pathJoin(inputs.runtimeDir, fileName),
                                       pathJoin(targetAbs, "sdk/runtime/" + fileName), err);
                    if (!ok) break;
                }
            }
        }

        const std::string bom = kBom;
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, projectMainSourceRel(language)),
                                 bom + buildProjectMainText(language, projectName,
                                                            kDefaultProjectWindowWidth, kDefaultProjectWindowHeight),
                                 err);
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, projectEventsSourceRel(language)),
                                 bom + buildProjectEventsSourceText(language), err);
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, "CMakeLists.txt"),
                                 buildProjectCMakeText(language, projectName), err);
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, "build_debug.bat"),
                                 buildProjectBuildScriptText(false), err);
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, "build_release.bat"),
                                 buildProjectBuildScriptText(true), err);
        if (ok)
            ok = writeFileAtomic(pathJoin(targetAbs, kDefaultLayoutRel), buildInitialCsdText(projectName), err);

        ProjectManifest manifest;
        if (ok) {
            manifest.format = kProjectFormat;
            manifest.version = kProjectVersion;
            manifest.name = projectName;
            manifest.language = language;
            manifest.layout = kDefaultLayoutRel;
            manifest.sourceRoots = { kDefaultSourceRoot };
            manifest.build.system = "cmake";
            manifest.build.file = "CMakeLists.txt";
            manifest.build.outputDir = "build";
            manifest.generated.outputDir = kDefaultGeneratedDir;
            manifest.generated.files.clear();
            manifest.projectRoot = targetAbs;
            manifest.manifestPath = pathJoin(targetAbs, projectName + ".cdproj");
            if (!manifest.save(err)) ok = false;
        }
        if (!ok) return false;
        cleanup.dismiss();
        projectDirOut = targetAbs;
        if (manifestOut) *manifestOut = std::move(manifest);
        return true;
    } catch (const std::exception& e) {
        err = std::string(u8"创建工程失败：") + e.what();
        projectDirOut.clear();
        return false;
    } catch (...) {
        err = u8"创建工程失败：未知异常";
        projectDirOut.clear();
        return false;
    }
}

// ─────────────────────────── GeneratedFileGuard ───────────────────────────

namespace {

std::string findGeneratedRecordKey(const ProjectManifest& manifest, const std::string& rel) {
    auto it = manifest.generated.files.find(rel);
    if (it != manifest.generated.files.end()) return it->first;
    for (const auto& kv : manifest.generated.files) {
        if (normalizeRelativePath(kv.first) == rel) return kv.first;
    }
    return {};
}

void setGeneratedRecord(ProjectManifest& manifest, const std::string& rel, const GeneratedFileRecord& rec) {
    for (auto it = manifest.generated.files.begin(); it != manifest.generated.files.end();) {
        if (normalizeRelativePath(it->first) == rel)
            it = manifest.generated.files.erase(it);
        else
            ++it;
    }
    manifest.generated.files[rel] = rec;
}

void eraseGeneratedRecord(ProjectManifest& manifest, const std::string& rel) {
    for (auto it = manifest.generated.files.begin(); it != manifest.generated.files.end();) {
        if (normalizeRelativePath(it->first) == rel)
            it = manifest.generated.files.erase(it);
        else
            ++it;
    }
}

struct SavedRecord {
    bool had = false;
    std::string key;
    GeneratedFileRecord rec;
};

SavedRecord snapshotRecord(const ProjectManifest& manifest, const std::string& rel) {
    SavedRecord saved;
    const std::string key = findGeneratedRecordKey(manifest, rel);
    if (key.empty()) return saved;
    auto it = manifest.generated.files.find(key);
    if (it == manifest.generated.files.end()) return saved;
    saved.had = true;
    saved.key = key;
    saved.rec = it->second;
    return saved;
}

void restoreRecord(ProjectManifest& manifest, const std::string& rel, const SavedRecord& saved) {
    eraseGeneratedRecord(manifest, rel);
    if (saved.had) manifest.generated.files[saved.key] = saved.rec;
}

}  // namespace

bool GeneratedFileGuard::writeGeneratedFile(const std::string& relPath, const std::string& content,
                                            std::string& err, bool* conflict) {
    err.clear();
    if (conflict) *conflict = false;
    const std::string rel = normalizeRelativePath(relPath);
    if (rel.empty()) {
        err = u8"生成文件路径非法：" + relPath;
        return false;
    }
    std::string abs;
    if (!resolveProjectPath(m_manifest.projectRoot, rel, abs, err)) return false;

    const SavedRecord saved = snapshotRecord(m_manifest, rel);
    const bool hasRecord = saved.had;
    const std::string baselineHash = hasRecord ? saved.rec.hash : std::string();
    const std::string ownership = hasRecord ? saved.rec.ownership : std::string();
    if (hasRecord && ownership == kProjectOwnershipUser) {
        err = u8"生成文件已由用户接管，拒绝自动覆盖：" + rel;
        return false;
    }

    std::string diskBytes;
    bool diskExists = false;
    if (!readFileBytes(abs, diskBytes, diskExists, err)) return false;
    if (diskExists) {
        const std::string diskHash = computeContentHash(diskBytes);
        const bool canOverwrite = hasRecord &&
                                  ownership == kProjectOwnershipGenerated &&
                                  baselineHash == diskHash;
        if (!canOverwrite) {
            if (conflict) *conflict = true;
            setGeneratedRecord(m_manifest, rel, GeneratedFileRecord{ diskHash, kProjectOwnershipUser });
            std::string saveErr;
            if (!m_manifest.save(saveErr)) {
                restoreRecord(m_manifest, rel, saved);
                err = u8"生成文件被用户修改且保存清单失败（未覆盖生成文件）：" + rel + u8"：" + saveErr;
                return false;
            }
            err = hasRecord
                      ? (u8"生成文件内容与基线不一致（视为用户修改，标记 user，不覆盖）：" + rel)
                      : (u8"生成文件已存在且无基线记录（视为用户文件，标记 user，不覆盖）：" + rel);
            return false;
        }
    }

    if (!writeFileAtomic(abs, content, err)) return false;
    setGeneratedRecord(m_manifest, rel, GeneratedFileRecord{ computeContentHash(content), kProjectOwnershipGenerated });
    std::string saveErr;
    if (!m_manifest.save(saveErr)) {
        // 清单保存失败：回滚磁盘与内存基线，避免“文件已换但基线未持久化”
        if (diskExists) {
            std::string rollbackErr;
            writeFileAtomic(abs, diskBytes, rollbackErr);
        } else {
            std::error_code ecRm;
            fs::remove(toFsPath(abs), ecRm);
        }
        restoreRecord(m_manifest, rel, saved);
        err = u8"生成文件写入后保存清单失败，已尝试回滚：" + rel + u8"：" + saveErr;
        return false;
    }
    return true;
}

bool GeneratedFileGuard::takeoverGeneratedFile(const std::string& relPath, std::string& err) {
    err.clear();
    const std::string rel = normalizeRelativePath(relPath);
    if (rel.empty()) {
        err = u8"生成文件路径非法：" + relPath;
        return false;
    }
    std::string abs;
    if (!resolveProjectPath(m_manifest.projectRoot, rel, abs, err)) return false;
    std::string diskBytes;
    bool diskExists = false;
    if (!readFileBytes(abs, diskBytes, diskExists, err)) return false;
    const SavedRecord saved = snapshotRecord(m_manifest, rel);
    std::string hash;
    if (diskExists) {
        hash = computeContentHash(diskBytes);
    } else {
        if (saved.had) hash = saved.rec.hash;
        if (hash.empty()) hash = computeContentHash(std::string());
    }
    setGeneratedRecord(m_manifest, rel, GeneratedFileRecord{ hash, kProjectOwnershipUser });
    std::string saveErr;
    if (!m_manifest.save(saveErr)) {
        restoreRecord(m_manifest, rel, saved);
        err = u8"保存清单失败（接管未持久化）：" + rel + u8"：" + saveErr;
        return false;
    }
    return true;
}

bool GeneratedFileGuard::replaceGeneratedFileWithBackup(const std::string& relPath,
                                                        const std::string& content,
                                                        std::string& err) {
    err.clear();
    const std::string rel = normalizeRelativePath(relPath);
    if (rel.empty()) {
        err = u8"生成文件路径非法：" + relPath;
        return false;
    }
    std::string abs;
    if (!resolveProjectPath(m_manifest.projectRoot, rel, abs, err)) return false;
    std::string diskBytes;
    bool diskExists = false;
    if (!readFileBytes(abs, diskBytes, diskExists, err)) return false;
    if (diskExists) {
        if (!writeFileAtomic(abs + ".bak", diskBytes, err)) return false;
    }
    const SavedRecord saved = snapshotRecord(m_manifest, rel);
    if (!writeFileAtomic(abs, content, err)) return false;
    setGeneratedRecord(m_manifest, rel, GeneratedFileRecord{ computeContentHash(content), kProjectOwnershipGenerated });
    std::string saveErr;
    if (!m_manifest.save(saveErr)) {
        if (diskExists) {
            std::string rollbackErr;
            writeFileAtomic(abs, diskBytes, rollbackErr);
        } else {
            std::error_code ecRm;
            fs::remove(toFsPath(abs), ecRm);
        }
        restoreRecord(m_manifest, rel, saved);
        err = u8"生成文件替换后保存清单失败，已尝试回滚：" + rel + u8"：" + saveErr;
        return false;
    }
    return true;
}

bool GeneratedFileGuard::writeGeneratedRuntimeLayout(const std::string& layoutJson,
                                                     std::string& err, bool* conflict,
                                                     const std::string& validatorExe) {
    err.clear();
    if (conflict) *conflict = false;
    const std::string outDir = normalizeRelativePath(m_manifest.generated.outputDir);
    if (outDir.empty()) {
        err = u8"generated.outputDir 路径非法：" + m_manifest.generated.outputDir;
        return false;
    }
    const std::string rel = pathJoin(outDir, "layout.json");
    std::string text = layoutJson;
    if (text.rfind(kBom, 0) == 0) text.erase(0, 3);
    nlohmann::json parsed;
    try {
        parsed = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        err = std::string(u8"派生布局 JSON 解析失败：") + e.what();
        return false;
    }
    if (!validateDerivedLayoutJson(parsed, err)) return false;
    if (!validatorExe.empty()) {
        std::error_code ecTmp;
        const fs::path tmpDir = fs::temp_directory_path(ecTmp);
        if (ecTmp) {
            err = u8"无法获取临时目录用于 strict 校验";
            return false;
        }
        const uint64_t seq = g_tempSequence.fetch_add(1);
#ifdef _WIN32
        const unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
        const unsigned long pid = 0;
#endif
        const std::string tempPath = pathJoin(tmpDir.generic_u8string(),
                                              "cs_layout_validate_" + std::to_string(pid) + "_" +
                                                  std::to_string(seq) + ".json");
        if (!writeFileAtomic(tempPath, text, err)) return false;
        std::string log, strictErr;
        const bool okStrict = validateLayoutStrict(tempPath, validatorExe, log, strictErr);
        std::error_code ecRm;
        fs::remove(toFsPath(tempPath), ecRm);
        if (!okStrict) {
            err = strictErr.empty() ? u8"布局 strict 校验失败" : strictErr;
            return false;
        }
    }
    return writeGeneratedFile(rel, text, err, conflict);
}

// ─────────────────────────── 派生布局校验 ───────────────────────────

namespace {

bool addScopedControlId(const nlohmann::json& obj, bool includeId,
                        std::set<std::string>& seenIds,
                        const std::string& scope, const std::string& where, std::string& err) {
    if (!includeId || !obj.is_object()) return true;
    if (!obj.contains("id") || !obj["id"].is_string()) return true;
    const std::string id = obj["id"].get<std::string>();
    if (id.empty()) return true;
    if (!seenIds.insert(id).second) {
        err = u8"派生布局存在重复控件 id：" + id + u8"（作用域：" + scope +
              u8"，位置：" + where + u8"）";
        return false;
    }
    return true;
}

bool walkLayoutControl(const nlohmann::json& node, std::set<std::string>& seenIds,
                       const std::string& scope, const std::string& where, std::string& err);

bool walkMenuItems(const nlohmann::json& items, bool includeItemIds,
                   std::set<std::string>& seenIds,
                   const std::string& scope, const std::string& where, std::string& err) {
    if (!items.is_array()) return true;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (!item.is_object()) continue;
        const std::string itemWhere = where + "[" + std::to_string(i) + "]";
        // 仅经 populateMenuPanel 解析的菜单项 id 会注册进 controlsById（menu-bar / 内嵌 context-menu /
        // status-bar item.menu / 嵌套子菜单）；status-bar 外层条目与独立 context-menu 条目自身 id 不注册。
        if (!addScopedControlId(item, includeItemIds, seenIds, scope, itemWhere, err)) return false;
        if (item.contains("leadingControl") && item["leadingControl"].is_object()) {
            if (!walkLayoutControl(item["leadingControl"], seenIds, scope,
                                   itemWhere + ".leadingControl", err))
                return false;
        }
        if (item.contains("menu") && item["menu"].is_object() &&
            item["menu"].contains("items") && item["menu"]["items"].is_array()) {
            // status-bar item.menu → populateMenuPanel，菜单项 id 注册进 controlsById
            if (!walkMenuItems(item["menu"]["items"], true, seenIds, scope,
                               itemWhere + ".menu.items", err))
                return false;
        }
        if (item.contains("items") && item["items"].is_array()) {
            // 嵌套子菜单沿用当前 includeItemIds（menu-bar/内嵌 context-menu 递归注册；独立 context-menu 不注册）
            if (!walkMenuItems(item["items"], includeItemIds, seenIds, scope,
                               itemWhere + ".items", err))
                return false;
        }
    }
    return true;
}

bool walkTreeNodes(const nlohmann::json& items, std::set<std::string>& seenIds,
                   const std::string& scope, const std::string& where, std::string& err) {
    if (!items.is_array()) return true;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& node = items[i];
        if (!node.is_object()) continue;
        const std::string nodeWhere = where + "[" + std::to_string(i) + "]";
        // 树节点 id 不是控件 id（不注册进 controlsById），仅校验其槽控件与子节点
        if (node.contains("leadingControl") && node["leadingControl"].is_object()) {
            if (!walkLayoutControl(node["leadingControl"], seenIds, scope,
                                   nodeWhere + ".leadingControl", err))
                return false;
        }
        if (node.contains("editorControl") && node["editorControl"].is_object()) {
            if (!walkLayoutControl(node["editorControl"], seenIds, scope,
                                   nodeWhere + ".editorControl", err))
                return false;
        }
        if (node.contains("children") && node["children"].is_array()) {
            if (!walkTreeNodes(node["children"], seenIds, scope, nodeWhere + ".children", err))
                return false;
        }
    }
    return true;
}

bool walkLayoutControl(const nlohmann::json& node, std::set<std::string>& seenIds,
                       const std::string& scope, const std::string& where, std::string& err) {
    if (!node.is_object()) return true;
    if (!addScopedControlId(node, true, seenIds, scope, where, err)) return false;

    if (node.contains("children") && node["children"].is_array()) {
        for (size_t i = 0; i < node["children"].size(); ++i) {
            if (!walkLayoutControl(node["children"][i], seenIds, scope,
                                   where + ".children[" + std::to_string(i) + "]", err))
                return false;
        }
    }
    for (const char* slotKey : { "leadingControl", "editorControl" }) {
        if (node.contains(slotKey) && node[slotKey].is_object()) {
            if (!walkLayoutControl(node[slotKey], seenIds, scope,
                                   where + "." + slotKey, err))
                return false;
        }
    }
    // list-view columns[].leadingControl / rows[].leadingControl / rows[].cellControls[].control
    if (node.contains("columns") && node["columns"].is_array()) {
        for (size_t i = 0; i < node["columns"].size(); ++i) {
            const auto& col = node["columns"][i];
            if (col.is_object() && col.contains("leadingControl") && col["leadingControl"].is_object()) {
                if (!walkLayoutControl(col["leadingControl"], seenIds, scope,
                                       where + ".columns[" + std::to_string(i) + "].leadingControl", err))
                    return false;
            }
        }
    }
    if (node.contains("rows") && node["rows"].is_array()) {
        for (size_t i = 0; i < node["rows"].size(); ++i) {
            const auto& row = node["rows"][i];
            if (!row.is_object()) continue;
            const std::string rowWhere = where + ".rows[" + std::to_string(i) + "]";
            if (row.contains("leadingControl") && row["leadingControl"].is_object()) {
                if (!walkLayoutControl(row["leadingControl"], seenIds, scope,
                                       rowWhere + ".leadingControl", err))
                    return false;
            }
            if (row.contains("cellControls") && row["cellControls"].is_array()) {
                for (size_t j = 0; j < row["cellControls"].size(); ++j) {
                    const auto& cc = row["cellControls"][j];
                    if (cc.is_object() && cc.contains("control") && cc["control"].is_object()) {
                        if (!walkLayoutControl(cc["control"], seenIds, scope,
                                               rowWhere + ".cellControls[" + std::to_string(j) + "].control", err))
                            return false;
                    }
                }
            }
        }
    }
    // tab-control tabs[].page / tabs[].leadingControl / tabs[].trailingControl
    if (node.contains("tabs") && node["tabs"].is_array()) {
        for (size_t i = 0; i < node["tabs"].size(); ++i) {
            const auto& tab = node["tabs"][i];
            if (!tab.is_object()) continue;
            const std::string tabWhere = where + ".tabs[" + std::to_string(i) + "]";
            if (tab.contains("page") && tab["page"].is_object()) {
                if (!walkLayoutControl(tab["page"], seenIds, scope, tabWhere + ".page", err))
                    return false;
            }
            if (tab.contains("leadingControl") && tab["leadingControl"].is_object()) {
                if (!walkLayoutControl(tab["leadingControl"], seenIds, scope,
                                       tabWhere + ".leadingControl", err))
                    return false;
            }
            if (tab.contains("trailingControl") && tab["trailingControl"].is_object()) {
                if (!walkLayoutControl(tab["trailingControl"], seenIds, scope,
                                       tabWhere + ".trailingControl", err))
                    return false;
            }
        }
    }
    // 任意控件内嵌 "context-menu": {items:[...]}（parseControl 末尾复用 populateMenuPanel 解析，
    // 菜单项 id 注册进 controlsById；leadingControl/嵌套 items 递归）
    if (node.contains("context-menu") && node["context-menu"].is_object()) {
        const auto& inlineMenu = node["context-menu"];
        if (inlineMenu.contains("items") && inlineMenu["items"].is_array()) {
            if (!walkMenuItems(inlineMenu["items"], true, seenIds, scope,
                               where + ".context-menu.items", err))
                return false;
        }
    }
    const std::string type = node.contains("type") && node["type"].is_string()
                                 ? node["type"].get<std::string>()
                                 : std::string();
    if (type == "tree-view" && node.contains("items") && node["items"].is_array()) {
        if (!walkTreeNodes(node["items"], seenIds, scope, where + ".items", err)) return false;
    } else if (type == "menu-bar" && node.contains("menus") && node["menus"].is_array()) {
        for (size_t i = 0; i < node["menus"].size(); ++i) {
            const auto& menu = node["menus"][i];
            if (!menu.is_object() || !menu.contains("items") || !menu["items"].is_array()) continue;
            // menu-bar 菜单项经 populateMenuPanel 解析，id 纳入宿主作用域（嵌套子菜单同）
            if (!walkMenuItems(menu["items"], true, seenIds, scope,
                               where + ".menus[" + std::to_string(i) + "].items", err))
                return false;
        }
    } else if (type == "status-bar" && node.contains("items") && node["items"].is_array()) {
        // 状态栏条目自身 id 不注册进 controlsById；仅校验 leadingControl 与 item.menu.items
        if (!walkMenuItems(node["items"], false, seenIds, scope, where + ".items", err)) return false;
    } else if (type == "context-menu" && node.contains("items") && node["items"].is_array()) {
        // 独立 context-menu 条目自身 id 不注册进 controlsById；仍校验 leadingControl
        if (!walkMenuItems(node["items"], false, seenIds, scope, where + ".items", err)) return false;
    }
    return true;
}

bool validateScopeRoots(const nlohmann::json& roots, const nlohmann::json& dialogs,
                        std::set<std::string>& seenIds, const std::string& scope,
                        std::string& err) {
    if (roots.is_array()) {
        for (size_t i = 0; i < roots.size(); ++i) {
            if (!walkLayoutControl(roots[i], seenIds, scope,
                                   "roots[" + std::to_string(i) + "]", err))
                return false;
        }
    }
    if (dialogs.is_array()) {
        for (size_t i = 0; i < dialogs.size(); ++i) {
            if (!walkLayoutControl(dialogs[i], seenIds, scope,
                                   "dialogs[" + std::to_string(i) + "]", err))
                return false;
        }
    }
    return true;
}

}  // namespace

bool validateDerivedLayoutJson(const nlohmann::json& layout, std::string& err) {
    err.clear();
    if (!layout.is_object()) {
        err = u8"派生布局必须是 JSON 对象";
        return false;
    }
    static const char* kForbiddenKeys[] = {
        "metadata", "callbackEntries", "tooltipCallbacks", "handlers",
        "handlerIncludes", "contextMenuTargets", "probe", "_states",
    };
    for (const char* key : kForbiddenKeys) {
        if (layout.contains(key)) {
            err = std::string(u8"派生布局不得包含设计器字段：") + key;
            return false;
        }
    }

    // 宿主作用域：viewport.id + controls/layouts（引擎优先取 layouts 数组）+ dialogs + 全部递归槽控件/菜单项 id
    std::set<std::string> hostIds;
    if (layout.contains("viewport") && layout["viewport"].is_object()) {
        const auto& vp = layout["viewport"];
        if (vp.contains("id") && vp["id"].is_string()) {
            const std::string id = vp["id"].get<std::string>();
            if (!id.empty()) hostIds.insert(id);
        }
    }
    const bool hasLayoutsArray = layout.contains("layouts") && layout["layouts"].is_array();
    const char* rootKey = hasLayoutsArray ? "layouts" : "controls";
    const nlohmann::json emptyArray = nlohmann::json::array();
    const nlohmann::json& rootControls = layout.contains(rootKey) ? layout[rootKey] : emptyArray;
    const nlohmann::json& dialogs = layout.contains("dialogs") ? layout["dialogs"] : emptyArray;
    if (!validateScopeRoots(rootControls, dialogs, hostIds, "host", err)) return false;

    // 组件模板各自独立作用域：模板内 id 在实例化时会加 <instanceId>__ 前缀，
    // 故同一模板内重复阻断；跨模板/与宿主同名允许（避免误报）。
    if (layout.contains("components") && layout["components"].is_object()) {
        for (auto it = layout["components"].begin(); it != layout["components"].end(); ++it) {
            const auto& def = it.value();
            if (!def.is_object()) continue;
            if (!def.contains("template") || !def["template"].is_object()) continue;
            std::set<std::string> componentIds;
            const std::string scope = "component:" + it.key();
            if (!walkLayoutControl(def["template"], componentIds, scope, "components." + it.key() + ".template", err))
                return false;
        }
    }
    return true;
}

// ─────────────────────────── 外部 strict 校验 ───────────────────────────

bool validateLayoutStrict(const std::string& layoutPath,
                          const std::string& validatorExe,
                          std::string& log,
                          std::string& err) {
    log.clear();
    err.clear();
    if (validatorExe.empty()) {
        log = u8"未提供 validate_layout 路径，跳过 strict 校验";
        return true;
    }
    const std::string layoutAbs = toAbsoluteNormalized(layoutPath);
    const std::string validatorAbs = toAbsoluteNormalized(validatorExe);
    if (layoutAbs.empty()) {
        err = u8"布局路径无效：" + layoutPath;
        return false;
    }
    if (validatorAbs.empty()) {
        err = u8"校验器路径无效：" + validatorExe;
        return false;
    }
    if (!isRegularFilePath(validatorAbs)) {
        err = u8"校验器不存在：" + validatorExe;
        return false;
    }
    if (!isRegularFilePath(layoutAbs)) {
        err = u8"布局文件不存在：" + layoutPath;
        return false;
    }
#ifdef _WIN32
    wchar_t tempDir[MAX_PATH + 1] = L"";
    const DWORD dirLen = GetTempPathW(MAX_PATH + 1, tempDir);
    if (dirLen == 0 || dirLen > MAX_PATH) {
        err = u8"无法获取临时目录";
        return false;
    }
    wchar_t tempFile[MAX_PATH + 1] = L"";
    if (GetTempFileNameW(tempDir, L"cdv", 0, tempFile) == 0) {
        err = u8"无法创建校验输出临时文件";
        return false;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hLog = CreateFileW(tempFile, GENERIC_WRITE | GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (hLog == INVALID_HANDLE_VALUE) {
        DeleteFileW(tempFile);
        err = u8"无法打开校验输出临时文件";
        return false;
    }
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              OPEN_EXISTING, 0, nullptr);
    const std::wstring exeW = toFsPath(validatorAbs).wstring();
    const std::wstring layoutW = toFsPath(layoutAbs).wstring();
    const std::wstring cmd = L"\"" + exeW + L"\" --strict \"" + layoutW + L"\"";
    std::vector<wchar_t> cmdLine(cmd.begin(), cmd.end());
    cmdLine.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hLog;
    si.hStdError = hLog;
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(exeW.c_str(), cmdLine.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    const DWORD startErr = started ? 0 : GetLastError();
    CloseHandle(hLog);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!started) {
        DeleteFileW(tempFile);
        err = u8"启动校验器失败（错误码 " + std::to_string((unsigned long)startErr) + u8"）：" + validatorExe;
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    {
        std::ifstream f(fs::path(tempFile), std::ios::binary);
        if (f) log.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    DeleteFileW(tempFile);
    if (exitCode == 0) return true;
    err = u8"布局 strict 校验失败（退出码 " + std::to_string((unsigned long)exitCode) + u8"）";
    if (!log.empty()) err += u8"：" + log;
    return false;
#else
    err = u8"当前平台不支持调用外部 validate_layout.exe";
    return false;
#endif
}

// ─────────────────────────── 工程模板 ───────────────────────────

std::string buildProjectMainText(const std::string& language,
                                 const std::string& windowTitle,
                                 int width,
                                 int height) {
    const std::string title = windowTitle.empty() ? std::string("Cornerstone Project") : windowTitle;
    const std::string escapedTitle = escapeCString(title);
    const std::string widthText = std::to_string(width);
    const std::string heightText = std::to_string(height);
    if (language == "cpp") {
        std::string out = u8R"MAINCPP(// main.cpp - CornerstoneDesigner 工程宿主（C++ Binding 工程）
// 使用 sdk/binding 的纯动态加载 C++ Binding：Create -> cs_register_event_actions（须先于 LoadLayout）
// -> LoadLayout(layout.json) -> cs_apply_runtime_bindings -> 帧循环。
//
// 构建：cmake -S . -B build && cmake --build build --config Release
// 运行：可执行文件（关闭窗口退出）或加 --frames N 跑 N 帧后退出。
#include "UICornerstone.h"
#include "event_bindings.h"

#include <windows.h>
#include <wchar.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

static std::string read_text_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(65001);
    {
        wchar_t exePath[32768] = L"";
        DWORD n = GetModuleFileNameW(NULL, exePath, 32768);
        if (n > 0 && n < 32768) {
            wchar_t* slash = wcsrchr(exePath, L'\\');
            if (slash) { *slash = 0; SetCurrentDirectoryW(exePath); }
        }
    }
    int maxFrames = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) maxFrames = atoi(argv[++i]);

    auto ui = UICornerstone::UICornerstone::Create(
        UICornerstone::UICornerstone::Config{}
            .WithBackend("sdl3")
            .WithResourceRoot("assets")
            .WithWindow(u8"@T@", @W@, @H@)
            .WithWindowFlags(UIWindowFlags::Resizable));
    if (!ui) {
        std::fprintf(stderr, u8"创建引擎实例失败（详见引擎日志）\n");
        return 1;
    }
    if (!cs_register_event_actions(ui.get())) {
        std::fprintf(stderr, u8"事件回调注册失败\n");
        return 1;
    }
    const std::string layout = read_text_file("layout.json");
    if (layout.empty() || !ui->LoadLayout(layout)) {
        std::fprintf(stderr, u8"加载 layout.json 失败（详见引擎日志）\n");
        return 1;
    }
    if (!cs_apply_runtime_bindings(ui.get())) {
        std::fprintf(stderr, u8"运行时绑定失败（详见引擎日志）\n");
        return 1;
    }

    using Clock = std::chrono::steady_clock;
    auto last = Clock::now();
    int frame = 0;
    while (!ui->IsQuitRequested() && (maxFrames <= 0 || frame < maxFrames)) {
        ui->ProcessEvents();
        auto now = Clock::now();
        double dt = std::chrono::duration<double>(now - last).count();
        last = now;
        if (dt > 0.1) dt = 0.1;
        ui->Update(dt);
        ui->Clear();
        ui->Render();
        ui->Present();
        ++frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    return 0;
}
)MAINCPP";
        return replacePlaceholdersOnce(out, {
            { "@T@", escapedTitle },
            { "@W@", widthText },
            { "@H@", heightText },
        });
    }

    std::string out = u8R"MAIN(// main.c - CornerstoneDesigner 工程宿主（C 工程）
// 显式动态加载 UICornerstone.dll（LoadLibrary + GetProcAddress 函数表，无需导入库）：
// CreateInstanceFromPlugin -> cs_register_event_actions（须先于 LoadLayout）
// -> LoadLayout(layout.json) -> cs_apply_runtime_bindings -> 帧循环。
//
// 构建：cmake -S . -B build && cmake --build build --config Release
// 运行：可执行文件（关闭窗口退出）或加 --frames N 跑 N 帧后退出。
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "UICornerstoneAPI.h"
#include "event_bindings.h"

static UIInstance (__cdecl *fnCreateInstanceFromPlugin)(const char*, const UIInstanceConfig*);
static void (__cdecl *fnDestroyInstance)(UIInstance);
static int (__cdecl *fnProcessEvents)(UIInstance);
static void (__cdecl *fnUpdate)(UIInstance, double);
static void (__cdecl *fnClear)(UIInstance);
static void (__cdecl *fnRender)(UIInstance);
static void (__cdecl *fnPresent)(UIInstance);
static int (__cdecl *fnIsQuitRequested)(UIInstance);
static int (__cdecl *fnLoadLayout)(UIInstance, const char*);
static void (__cdecl *fnRegisterAction)(UIInstance, const char*, UIActionCallback, void*);
static int (__cdecl *fnSetPtr)(UIInstance, UIControlHandle, const char*, void*);
static UIControlHandle (__cdecl *fnFindControl)(UIInstance, const char*);
static UIControlHandle (__cdecl *fnGetRoot)(UIInstance);
static const char* (__cdecl *fnGetControlId)(UIInstance, UIControlHandle);
static int (__cdecl *fnSetTooltipProvider)(UIInstance, UITooltipProviderCallback, void*);

#define RESOLVE(var, name)                                                        \
    do {                                                                          \
        *(void**)(&(var)) = (void*)GetProcAddress(core, "UICornerstone_" name);   \
        if (!(var)) {                                                             \
            fprintf(stderr, u8"缺少 C ABI 导出：UICornerstone_" name "\n");        \
            FreeLibrary(core);                                                    \
            return 2;                                                             \
        }                                                                         \
    } while (0)

static int load_layout_file(UIInstance inst, const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    char* buf = (char*)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = 0;
    int ok = fnLoadLayout(inst, buf);
    free(buf);
    return ok;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(65001);
    {
        wchar_t exePath[32768] = L"";
        DWORD n = GetModuleFileNameW(NULL, exePath, 32768);
        if (n > 0 && n < 32768) {
            wchar_t* slash = wcsrchr(exePath, L'\\');
            if (slash) { *slash = 0; SetCurrentDirectoryW(exePath); }
        }
    }
    int maxFrames = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) maxFrames = atoi(argv[++i]);

    HMODULE core = LoadLibraryA("UICornerstone.dll");
    if (!core) { fprintf(stderr, u8"无法加载 UICornerstone.dll（需与本程序同目录）\n"); return 1; }
    RESOLVE(fnCreateInstanceFromPlugin, "CreateInstanceFromPlugin");
    RESOLVE(fnDestroyInstance, "DestroyInstance");
    RESOLVE(fnProcessEvents, "ProcessEvents");
    RESOLVE(fnUpdate, "Update");
    RESOLVE(fnClear, "Clear");
    RESOLVE(fnRender, "Render");
    RESOLVE(fnPresent, "Present");
    RESOLVE(fnIsQuitRequested, "IsQuitRequested");
    RESOLVE(fnLoadLayout, "LoadLayout");
    RESOLVE(fnRegisterAction, "RegisterAction");
    RESOLVE(fnSetPtr, "SetPtr");
    RESOLVE(fnFindControl, "FindControl");
    RESOLVE(fnGetRoot, "GetRoot");
    RESOLVE(fnGetControlId, "GetControlId");
    RESOLVE(fnSetTooltipProvider, "SetTooltipProvider");

    UIInstanceConfig cfg = UI_INSTANCE_CONFIG_DEFAULT;
    cfg.windowTitle = u8"@T@";
    cfg.windowWidth = @W@;
    cfg.windowHeight = @H@;
    cfg.windowFlags = UICORN_WINDOW_FLAG_RESIZABLE;
    cfg.resourceRoot = "assets";

    UIInstance inst = fnCreateInstanceFromPlugin("sdl3", &cfg);
    if (!inst) {
        fprintf(stderr, u8"创建引擎实例失败（详见引擎日志）\n");
        FreeLibrary(core);
        return 1;
    }

    CsGeneratedHostApi api;
    memset(&api, 0, sizeof(api));
    api.registerAction = fnRegisterAction;
    api.setPtr = fnSetPtr;
    api.findControl = fnFindControl;
    api.getRoot = fnGetRoot;
    api.getControlId = fnGetControlId;
    api.setTooltipProvider = fnSetTooltipProvider;

    if (!cs_register_event_actions(inst, &api)) {
        fprintf(stderr, u8"事件回调注册失败\n");
        fnDestroyInstance(inst);
        FreeLibrary(core);
        return 1;
    }
    if (!load_layout_file(inst, "layout.json")) {
        fprintf(stderr, u8"加载 layout.json 失败（详见引擎日志）\n");
        fnDestroyInstance(inst);
        FreeLibrary(core);
        return 1;
    }
    if (!cs_apply_runtime_bindings(inst, &api)) {
        fprintf(stderr, u8"运行时绑定失败（详见引擎日志）\n");
        fnDestroyInstance(inst);
        FreeLibrary(core);
        return 1;
    }

    LARGE_INTEGER qpf, qplast, qpnow;
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&qplast);
    int frame = 0;
    while (!fnIsQuitRequested(inst) && (maxFrames <= 0 || frame < maxFrames)) {
        fnProcessEvents(inst);
        QueryPerformanceCounter(&qpnow);
        double dt = (double)(qpnow.QuadPart - qplast.QuadPart) / (double)qpf.QuadPart;
        qplast = qpnow;
        if (dt > 0.1) dt = 0.1;
        fnUpdate(inst, dt);
        fnClear(inst);
        fnRender(inst);
        fnPresent(inst);
        ++frame;
        Sleep(16);
    }

    fnDestroyInstance(inst);
    FreeLibrary(core);
    return 0;
}
)MAIN";
    return replacePlaceholdersOnce(out, {
        { "@T@", escapedTitle },
        { "@W@", widthText },
        { "@H@", heightText },
    });
}

std::string buildProjectEventsSourceText(const std::string& language) {
    if (language == "cpp") {
        return u8R"EVENTS(// events.cpp - 用户事件回调实现（由用户维护；设计器仅在末尾追加缺失函数桩）
#include "UICornerstone.h"
#include "event_bindings.h"

UICornerstone::UICornerstone* g_ui = nullptr;
)EVENTS";
    }
    return u8R"EVENTS(// events.c - 用户事件回调实现（由用户维护；设计器仅在末尾追加缺失函数桩）
#include "UICornerstoneAPI.h"
#include "event_bindings.h"

UIInstance g_inst = NULL;
)EVENTS";
}

std::string buildProjectCMakeText(const std::string& language, const std::string& projectName) {
    const std::string name = projectName.empty() ? std::string("app") : projectName;
    const std::string escapedName = cmakeEscapeQuoted(name);
    if (language == "cpp") {
        std::string out = u8R"CMK(# CornerstoneDesigner 工程构建脚本（C++ Binding 工程）
# CMake target 固定为 ASCII 名称 @TARGET@，可执行文件 OUTPUT_NAME 保留工程名（支持中文工程名）。
cmake_minimum_required(VERSION 3.16)
project("@PROJECT_NAME@" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_options(/utf-8)
endif()

# 发布包无核心构建树：置空跳过 binding 自带样例的构建
set(UICORNERSTONE_CORE_OUTPUT "" CACHE PATH "核心库产物目录（发布包置空）")
add_subdirectory(sdk/binding UICornerstoneBinding)

add_executable(@TARGET@
    src/main.cpp
    src/events.cpp
    build/generated/event_bindings.cpp
)
target_include_directories(@TARGET@ PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/build/generated"
)
target_link_libraries(@TARGET@ PRIVATE UICornerstoneBinding)

set_target_properties(@TARGET@ PROPERTIES
    WIN32_EXECUTABLE "$<CONFIG:Release>"
    OUTPUT_NAME "@PROJECT_NAME@"
)
if(MSVC)
    target_link_options(@TARGET@ PRIVATE "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>")
endif()

# 运行依赖拷到 exe 旁（引擎按 exe 工作目录解析 DLL / layout.json / assets）
if(WIN32)
    file(GLOB _RUNTIME_DLLS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/runtime/*.dll")
    add_custom_command(TARGET @TARGET@ POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/build/generated/layout.json"
            "$<TARGET_FILE_DIR:@TARGET@>/layout.json"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:@TARGET@>/assets"
    )
    if(_RUNTIME_DLLS)
        add_custom_command(TARGET @TARGET@ POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${_RUNTIME_DLLS}
                "$<TARGET_FILE_DIR:@TARGET@>"
        )
    endif()
endif()
)CMK";
        return replacePlaceholdersOnce(out, {
            { "@PROJECT_NAME@", escapedName },
            { "@TARGET@", kCmakeTargetName },
        });
    }

    std::string out = u8R"CMK(# CornerstoneDesigner 工程构建脚本（C 工程，LoadLibrary 动态加载 C ABI）
# CMake target 固定为 ASCII 名称 @TARGET@，可执行文件 OUTPUT_NAME 保留工程名（支持中文工程名）。
cmake_minimum_required(VERSION 3.16)
project("@PROJECT_NAME@" LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_options(/utf-8)
endif()

add_executable(@TARGET@
    src/main.c
    src/events.c
    build/generated/event_bindings.c
)
target_include_directories(@TARGET@ PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/build/generated"
)

set_target_properties(@TARGET@ PROPERTIES
    WIN32_EXECUTABLE "$<CONFIG:Release>"
    OUTPUT_NAME "@PROJECT_NAME@"
)
if(MSVC)
    target_link_options(@TARGET@ PRIVATE "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>")
endif()

# 运行依赖拷到 exe 旁（引擎按 exe 工作目录解析 DLL / layout.json / assets）
if(WIN32)
    file(GLOB _RUNTIME_DLLS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/runtime/*.dll")
    add_custom_command(TARGET @TARGET@ POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/build/generated/layout.json"
            "$<TARGET_FILE_DIR:@TARGET@>/layout.json"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:@TARGET@>/assets"
    )
    if(_RUNTIME_DLLS)
        add_custom_command(TARGET @TARGET@ POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${_RUNTIME_DLLS}
                "$<TARGET_FILE_DIR:@TARGET@>"
        )
    endif()
endif()
)CMK";
    return replacePlaceholdersOnce(out, {
        { "@PROJECT_NAME@", escapedName },
        { "@TARGET@", kCmakeTargetName },
    });
}

bool updateProjectCmakeProjectName(const std::string& cmakePath,
                                   const std::string& oldProjectName,
                                   const std::string& newProjectName,
                                   bool& changed,
                                   std::string& err) {
    changed = false;
    err.clear();
    if (cmakePath.empty()) {
        err = u8"CMake 文件路径为空";
        return false;
    }
    if (oldProjectName.empty()) {
        err = u8"旧工程名不能为空";
        return false;
    }
    if (newProjectName.empty()) {
        err = u8"新工程名不能为空";
        return false;
    }
    const std::string abs = toAbsoluteNormalized(cmakePath);
    if (abs.empty()) {
        err = u8"CMake 文件路径无效：" + cmakePath;
        return false;
    }
    std::string bytes;
    bool exists = false;
    if (!readFileBytes(abs, bytes, exists, err)) return false;
    if (!exists) {
        err = u8"CMake 文件不存在：" + cmakePath;
        return false;
    }
    if (oldProjectName == newProjectName) return true;

    const std::string oldEscaped = cmakeEscapeQuoted(oldProjectName);
    const std::string newEscaped = cmakeEscapeQuoted(newProjectName);
    // 精确匹配生成模板 token；单遍替换避免新工程名中的 token 被二次替换。
    const std::string updated = replacePlaceholdersOnce(bytes, {
        { "project(\"" + oldEscaped + "\"", "project(\"" + newEscaped + "\"" },
        { "OUTPUT_NAME \"" + oldEscaped + "\"", "OUTPUT_NAME \"" + newEscaped + "\"" },
    });
    if (updated == bytes) return true;
    if (!writeFileAtomic(abs, updated, err)) return false;
    changed = true;
    return true;
}

}  // namespace Designer
