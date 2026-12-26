// FileWatcher.cpp
// CornerstoneDesigner
//
// 轮询文件监视模块实现（设计 21 阶段 2 S2-T1）。仅依赖 C++17 标准库与 Win32
// 文件系统 API（\\?\ 长路径、UTF-8/UTF-16 转换、FindFirstFileW 枚举、流式 hash）。

#include "Designer/FileWatcher.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <filesystem>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace Designer {
namespace {

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
constexpr std::size_t kReadChunkSize = 64u * 1024u;
constexpr double kMillisecondsPerSecond = 1000.0;

struct DiskState {
    bool exists = false;
    std::string hash;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
};

void fnvUpdate(std::uint64_t& state, const unsigned char* data, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        state ^= static_cast<std::uint64_t>(data[i]);
        state *= kFnvPrime;
    }
}

std::string fnvHex(std::uint64_t state) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(state));
    return std::string(buffer);
}

bool utf8ToWide(const std::string& input, std::wstring& output) {
    output.clear();
    if (input.empty()) return true;
    if (input.size() > static_cast<std::size_t>(INT_MAX)) return false;
    const int inputLength = static_cast<int>(input.size());
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), inputLength, nullptr, 0);
    if (needed <= 0) return false;
    output.resize(static_cast<std::size_t>(needed));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), inputLength, output.data(), needed) > 0;
}

bool wideToUtf8(const std::wstring& input, std::string& output) {
    output.clear();
    if (input.empty()) return true;
    if (input.size() > static_cast<std::size_t>(INT_MAX)) return false;
    const int inputLength = static_cast<int>(input.size());
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), inputLength,
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return false;
    output.resize(static_cast<std::size_t>(needed));
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), inputLength,
                               output.data(), needed, nullptr, nullptr) > 0;
}

// 归一化相对路径：'/' 分隔、折叠 . 与重复分隔符；拒绝绝对路径、盘符、.. 与非法字符。
bool normalizeRelativePath(const std::string& input, std::string& output) {
    output.clear();
    if (input.empty()) return false;
    std::wstring utf8Check;
    if (!utf8ToWide(input, utf8Check)) return false;

    std::string path = input;
    for (char& ch : path) {
        if (ch == '\\') ch = '/';
    }
    if (path.empty() || path[0] == '/') return false;
    if (path.size() >= 2 &&
        ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':') {
        return false;
    }
    for (unsigned char ch : path) {
        if (ch < 0x20 || ch == ':' || ch == '<' || ch == '>' || ch == '"' || ch == '|' ||
            ch == '?' || ch == '*') {
            return false;
        }
    }

    std::string normalized;
    normalized.reserve(path.size());
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t slash = path.find('/', start);
        if (slash == std::string::npos) slash = path.size();
        if (slash > start) {
            const std::string segment = path.substr(start, slash - start);
            if (segment == "..") return false;
            if (segment != ".") {
                if (!normalized.empty()) normalized.push_back('/');
                normalized.append(segment);
            }
        }
        if (slash == path.size()) break;
        start = slash + 1;
    }
    if (normalized.empty()) return false;
    output = std::move(normalized);
    return true;
}

bool isUnderSourceRoot(const std::string& rel, const std::set<std::string>& roots) {
    for (const std::string& root : roots) {
        if (root == ".") {
            if (!rel.empty()) return true;
            continue;
        }
        if (rel.size() > root.size() && rel.compare(0, root.size(), root) == 0 &&
            rel[root.size()] == '/') {
            return true;
        }
    }
    return false;
}

bool isExcludedPath(const std::string& rel, const std::set<std::string>& excludes) {
    for (const std::string& root : excludes) {
        if (root.empty()) continue;
        if (rel == root) return true;
        if (rel.size() > root.size() && rel.compare(0, root.size(), root) == 0 &&
            rel[root.size()] == '/') {
            return true;
        }
    }
    return false;
}

bool resolveProjectRoot(const std::string& input, std::wstring& output) {
    output.clear();
    std::wstring wideInput;
    if (!utf8ToWide(input, wideInput) || wideInput.empty()) return false;
    try {
        std::error_code ec;
        std::filesystem::path absolutePath = std::filesystem::absolute(std::filesystem::path(wideInput), ec);
        if (ec) return false;
        std::wstring native = absolutePath.lexically_normal().native();
        for (wchar_t& ch : native) {
            if (ch == L'/') ch = L'\\';
        }
        while (native.size() > 1 && native.back() == L'\\') {
            if (native.size() == 3 && native[1] == L':') break;
            if (native.size() == 2 && native[1] == L':') break;
            native.pop_back();
        }
        if (native.size() == 2 && native[1] == L':') native.push_back(L'\\');
        if (native.empty()) return false;
        const bool driveAbsolute = native.size() >= 3 &&
            ((native[0] >= L'A' && native[0] <= L'Z') || (native[0] >= L'a' && native[0] <= L'z')) &&
            native[1] == L':' && native[2] == L'\\';
        const bool uncAbsolute = native.size() >= 2 && native[0] == L'\\' && native[1] == L'\\';
        if (!driveAbsolute && !uncAbsolute) return false;
        output = std::move(native);
        return true;
    } catch (...) {
        return false;
    }
}

std::wstring toExtendedPath(const std::wstring& nativeAbsolute) {
    if (nativeAbsolute.rfind(L"\\\\?\\", 0) == 0) return nativeAbsolute;
    if (nativeAbsolute.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + nativeAbsolute.substr(2);
    return L"\\\\?\\" + nativeAbsolute;
}

bool buildExtendedPath(const std::wstring& rootNative, const std::string& rel, std::wstring& output) {
    std::wstring full = rootNative;
    if (!rel.empty()) {
        std::wstring relWide;
        if (!utf8ToWide(rel, relWide)) return false;
        for (wchar_t& ch : relWide) {
            if (ch == L'/') ch = L'\\';
        }
        if (full.empty()) return false;
        if (full.back() != L'\\') full.push_back(L'\\');
        full.append(relWide);
    }
    if (full.empty()) return false;
    output = toExtendedPath(full);
    return true;
}

bool statRegularFile(const std::wstring& rootNative, const std::string& rel,
                     std::uint64_t& sizeOut, std::int64_t& mtimeOut) {
    std::wstring fullPath;
    if (!buildExtendedPath(rootNative, rel, fullPath)) return false;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &data)) return false;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    ULARGE_INTEGER fileSize{};
    fileSize.LowPart = data.nFileSizeLow;
    fileSize.HighPart = data.nFileSizeHigh;
    ULARGE_INTEGER writeTime{};
    writeTime.LowPart = data.ftLastWriteTime.dwLowDateTime;
    writeTime.HighPart = data.ftLastWriteTime.dwHighDateTime;
    sizeOut = static_cast<std::uint64_t>(fileSize.QuadPart);
    mtimeOut = static_cast<std::int64_t>(writeTime.QuadPart);
    return true;
}

bool hashFileBytes(const std::wstring& rootNative, const std::string& rel, std::string& hashHex) {
    hashHex.clear();
    std::wstring fullPath;
    if (!buildExtendedPath(rootNative, rel, fullPath)) return false;
    HANDLE handle = CreateFileW(fullPath.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    std::uint64_t state = kFnvOffsetBasis;
    std::vector<unsigned char> buffer(kReadChunkSize);
    bool ok = true;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            ok = false;
            break;
        }
        if (read == 0) break;
        fnvUpdate(state, buffer.data(), static_cast<std::size_t>(read));
    }
    CloseHandle(handle);
    if (!ok) return false;
    hashHex = fnvHex(state);
    return true;
}

DiskState probeDiskPath(const std::wstring& rootNative, const std::string& rel) {
    DiskState state;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    if (!statRegularFile(rootNative, rel, size, mtime)) return state;
    std::string hash;
    if (!hashFileBytes(rootNative, rel, hash)) return state;
    state.exists = true;
    state.hash = std::move(hash);
    state.size = size;
    state.mtime = mtime;
    return state;
}

}  // namespace

FileWatcher::FileWatcher() = default;
FileWatcher::~FileWatcher() = default;

void FileWatcher::Configure(const std::string& projectRoot,
                            const std::vector<std::string>& sourceRoots,
                            const std::vector<std::string>& callbackFiles,
                            const std::vector<std::string>& managedGeneratedFiles,
                            int pollIntervalMs,
                            int debounceMs,
                            const std::vector<std::string>& excludeRoots) {
    m_configured = false;
    m_rootNative.clear();
    m_sourceRoots.clear();
    m_excludedRoots.clear();
    m_callbackFiles.clear();
    m_managedGeneratedFiles.clear();
    m_baseline.clear();
    m_pending.clear();
    m_pollIntervalMs = pollIntervalMs < 0 ? 0 : pollIntervalMs;
    m_debounceMs = debounceMs < 0 ? 0 : debounceMs;
    m_pollAccumMs = 0.0;
    m_quietMs = 0.0;

    std::wstring rootNative;
    if (!resolveProjectRoot(projectRoot, rootNative)) return;
    m_rootNative = std::move(rootNative);

    for (const std::string& item : sourceRoots) {
        if (item == ".") {
            m_sourceRoots.insert(".");
            continue;
        }
        std::string rel;
        if (normalizeRelativePath(item, rel)) m_sourceRoots.insert(std::move(rel));
    }
    for (const std::string& item : excludeRoots) {
        std::string rel;
        if (normalizeRelativePath(item, rel)) m_excludedRoots.insert(std::move(rel));
    }
    for (const std::string& item : callbackFiles) {
        std::string rel;
        if (normalizeRelativePath(item, rel)) m_callbackFiles.insert(std::move(rel));
    }
    for (const std::string& item : managedGeneratedFiles) {
        std::string rel;
        if (normalizeRelativePath(item, rel)) m_managedGeneratedFiles.insert(std::move(rel));
    }
    m_configured = true;
}

void FileWatcher::Reset() {
    m_configured = false;
    m_rootNative.clear();
    m_sourceRoots.clear();
    m_excludedRoots.clear();
    m_callbackFiles.clear();
    m_managedGeneratedFiles.clear();
    m_baseline.clear();
    m_pending.clear();
    m_pollIntervalMs = kDefaultPollIntervalMs;
    m_debounceMs = kDefaultDebounceMs;
    m_pollAccumMs = 0.0;
    m_quietMs = 0.0;
}

bool FileWatcher::IsConfigured() const {
    return m_configured;
}

void FileWatcher::SetCallbackFiles(const std::vector<std::string>& callbackFiles) {
    if (!m_configured) return;
    std::set<std::string> next;
    for (const std::string& item : callbackFiles) {
        std::string rel;
        if (normalizeRelativePath(item, rel)) next.insert(std::move(rel));
    }
    if (next == m_callbackFiles) return;
    std::vector<std::string> added;
    for (const std::string& rel : next) {
        if (m_callbackFiles.find(rel) == m_callbackFiles.end()) added.push_back(rel);
    }
    m_callbackFiles = std::move(next);
    for (const std::string& rel : added) {
        if (m_baseline.find(rel) != m_baseline.end() || m_pending.find(rel) != m_pending.end()) continue;
        if (rolesForPath(rel) == 0) continue;
        DiskState snap = probeDiskPath(m_rootNative, rel);
        BaselineEntry entry;
        if (snap.exists) {
            entry.exists = true;
            entry.hash = std::move(snap.hash);
            entry.size = snap.size;
            entry.mtime = snap.mtime;
        }
        m_baseline[rel] = std::move(entry);
    }
    cleanupUnwatched();
}

void FileWatcher::SetManagedGeneratedFiles(const std::vector<std::string>& managedGeneratedFiles) {
    if (!m_configured) return;
    std::set<std::string> next;
    for (const std::string& item : managedGeneratedFiles) {
        std::string rel;
        if (normalizeRelativePath(item, rel)) next.insert(std::move(rel));
    }
    if (next == m_managedGeneratedFiles) return;
    std::vector<std::string> added;
    for (const std::string& rel : next) {
        if (m_managedGeneratedFiles.find(rel) == m_managedGeneratedFiles.end()) added.push_back(rel);
    }
    m_managedGeneratedFiles = std::move(next);
    for (const std::string& rel : added) {
        if (m_baseline.find(rel) != m_baseline.end() || m_pending.find(rel) != m_pending.end()) continue;
        if (rolesForPath(rel) == 0) continue;
        DiskState snap = probeDiskPath(m_rootNative, rel);
        BaselineEntry entry;
        if (snap.exists) {
            entry.exists = true;
            entry.hash = std::move(snap.hash);
            entry.size = snap.size;
            entry.mtime = snap.mtime;
        }
        m_baseline[rel] = std::move(entry);
    }
    cleanupUnwatched();
}

void FileWatcher::Prime() {
    if (!m_configured) return;
    m_baseline.clear();
    m_pending.clear();
    m_pollAccumMs = 0.0;
    m_quietMs = 0.0;

    std::set<std::string> candidates;
    std::size_t visited = 0;
    std::size_t files = 0;
    for (const std::string& root : m_sourceRoots) {
        if (visited >= kMaxScanEntries || files >= kMaxWatchedFiles) break;
        enumerateDirectory(root == "." ? std::string() : root, 0, visited, files, candidates);
    }
    for (const std::string& rel : m_callbackFiles) candidates.insert(rel);
    for (const std::string& rel : m_managedGeneratedFiles) candidates.insert(rel);

    for (const std::string& rel : candidates) {
        if (rolesForPath(rel) == 0) continue;
        DiskState snap = probeDiskPath(m_rootNative, rel);
        BaselineEntry entry;
        if (snap.exists) {
            entry.exists = true;
            entry.hash = std::move(snap.hash);
            entry.size = snap.size;
            entry.mtime = snap.mtime;
        }
        m_baseline[rel] = std::move(entry);
    }
}

void FileWatcher::NotifySelfWrite(const std::string& relInput) {
    if (!m_configured) return;
    std::string rel;
    if (!normalizeRelativePath(relInput, rel)) return;
    if (rolesForPath(rel) == 0 && m_baseline.find(rel) == m_baseline.end() &&
        m_pending.find(rel) == m_pending.end()) {
        return;
    }
    m_pending.erase(rel);
    DiskState snap = probeDiskPath(m_rootNative, rel);
    BaselineEntry entry;
    if (snap.exists) {
        entry.exists = true;
        entry.hash = std::move(snap.hash);
        entry.size = snap.size;
        entry.mtime = snap.mtime;
    }
    m_baseline[rel] = std::move(entry);
    if (m_pending.empty()) m_quietMs = 0.0;
}

void FileWatcher::ScanNow() {
    if (!m_configured) return;
    const bool changed = scanInternal();
    if (changed) m_quietMs = 0.0;
}

std::vector<FileChange> FileWatcher::Tick(double deltaSeconds) {
    if (!m_configured) return {};
    const double deltaMs = deltaSeconds > 0.0 ? deltaSeconds * kMillisecondsPerSecond : 0.0;
    m_pollAccumMs += deltaMs;
    bool scanned = false;
    bool pendingChanged = false;
    if (m_pollIntervalMs <= 0 || m_pollAccumMs >= static_cast<double>(m_pollIntervalMs)) {
        m_pollAccumMs = 0.0;
        pendingChanged = scanInternal();
        scanned = true;
    }
    if (m_pending.empty()) {
        m_quietMs = 0.0;
        return {};
    }
    if (scanned && pendingChanged) {
        m_quietMs = 0.0;
    } else {
        m_quietMs += deltaMs;
    }
    if (m_quietMs >= static_cast<double>(m_debounceMs)) {
        return takePending();
    }
    return {};
}

std::vector<FileChange> FileWatcher::FlushPending() {
    if (!m_configured) return {};
    return takePending();
}

std::vector<std::string> FileWatcher::WatchedFiles() const {
    std::vector<std::string> result;
    if (!m_configured) return result;
    std::set<std::string> all;
    for (const auto& kv : m_baseline) all.insert(kv.first);
    for (const auto& kv : m_pending) all.insert(kv.first);
    for (const std::string& rel : m_callbackFiles) all.insert(rel);
    for (const std::string& rel : m_managedGeneratedFiles) all.insert(rel);
    result.reserve(all.size());
    for (const std::string& rel : all) {
        if (rolesForPath(rel) != 0) result.push_back(rel);
    }
    return result;
}

std::string FileWatcher::BaselineHash(const std::string& relInput) const {
    if (!m_configured) return {};
    std::string rel;
    if (!normalizeRelativePath(relInput, rel)) return {};
    const auto it = m_baseline.find(rel);
    if (it == m_baseline.end() || !it->second.exists) return {};
    return it->second.hash;
}

std::string FileWatcher::HashHex(const std::string& bytes) {
    std::uint64_t state = kFnvOffsetBasis;
    for (unsigned char ch : bytes) {
        state ^= static_cast<std::uint64_t>(ch);
        state *= kFnvPrime;
    }
    return fnvHex(state);
}

unsigned FileWatcher::rolesForPath(const std::string& rel) const {
    unsigned roles = 0;
    if (isUnderSourceRoot(rel, m_sourceRoots) && !isExcludedPath(rel, m_excludedRoots)) {
        roles |= kFileWatchRoleSource;
    }
    if (m_callbackFiles.find(rel) != m_callbackFiles.end()) roles |= kFileWatchRoleCallback;
    if (m_managedGeneratedFiles.find(rel) != m_managedGeneratedFiles.end()) {
        roles |= kFileWatchRoleManagedGenerated;
    }
    return roles;
}

void FileWatcher::enumerateDirectory(const std::string& relDir, int depth,
                                     std::size_t& visited, std::size_t& files,
                                     std::set<std::string>& out) const {
    if (visited >= kMaxScanEntries || files >= kMaxWatchedFiles) return;
    std::wstring dirExt;
    if (!buildExtendedPath(m_rootNative, relDir, dirExt)) return;
    std::wstring pattern = dirExt;
    if (!pattern.empty() && pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');

    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return;
    for (;;) {
        if (visited >= kMaxScanEntries || files >= kMaxWatchedFiles) break;
        const wchar_t* name = data.cFileName;
        const bool isDotOrDotDot = name[0] == L'.' &&
            (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'));
        if (!isDotOrDotDot) {
            ++visited;
            std::string nameUtf8;
            if (wideToUtf8(std::wstring(name), nameUtf8) && !nameUtf8.empty()) {
                const bool isDir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const bool isReparse = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                const std::string childRel = relDir.empty() ? nameUtf8 : relDir + "/" + nameUtf8;
                if (isDir) {
                    const bool skipDir = nameUtf8 == ".git" || nameUtf8 == ".svn" ||
                        nameUtf8 == ".hg" || isExcludedPath(childRel, m_excludedRoots);
                    if (!skipDir && !isReparse && depth < kMaxDirectoryDepth) {
                        enumerateDirectory(childRel, depth + 1, visited, files, out);
                    }
                } else if (!isExcludedPath(childRel, m_excludedRoots)) {
                    if (out.insert(childRel).second) ++files;
                }
            }
        }
        if (!FindNextFileW(handle, &data)) break;
    }
    FindClose(handle);
}

bool FileWatcher::scanInternal() {
    if (!m_configured) return false;
    std::set<std::string> candidates;
    std::size_t visited = 0;
    std::size_t files = 0;
    for (const std::string& root : m_sourceRoots) {
        if (visited >= kMaxScanEntries || files >= kMaxWatchedFiles) break;
        enumerateDirectory(root == "." ? std::string() : root, 0, visited, files, candidates);
    }
    for (const std::string& rel : m_callbackFiles) candidates.insert(rel);
    for (const std::string& rel : m_managedGeneratedFiles) candidates.insert(rel);
    for (const auto& kv : m_baseline) candidates.insert(kv.first);
    for (const auto& kv : m_pending) candidates.insert(kv.first);

    bool pendingChanged = false;
    for (const std::string& rel : candidates) {
        if (rolesForPath(rel) == 0) {
            if (m_pending.erase(rel) > 0) pendingChanged = true;
            m_baseline.erase(rel);
            continue;
        }

        std::uint64_t statSize = 0;
        std::int64_t statMtime = 0;
        const bool statOk = statRegularFile(m_rootNative, rel, statSize, statMtime);

        DiskState current;
        if (statOk) {
            auto baseIt = m_baseline.find(rel);
            if (baseIt != m_baseline.end() && baseIt->second.exists &&
                baseIt->second.size == statSize && baseIt->second.mtime == statMtime) {
                current.exists = true;
                current.hash = baseIt->second.hash;
                current.size = statSize;
                current.mtime = statMtime;
            } else {
                std::string hash;
                if (hashFileBytes(m_rootNative, rel, hash)) {
                    current.exists = true;
                    current.hash = std::move(hash);
                    current.size = statSize;
                    current.mtime = statMtime;
                }
            }
        }

        auto baseIt = m_baseline.find(rel);
        const bool baselineExists = baseIt != m_baseline.end() && baseIt->second.exists;
        const std::string baselineHash = baselineExists ? baseIt->second.hash : std::string();
        if (baselineExists && current.exists && current.hash == baselineHash) {
            if (baseIt->second.size != current.size || baseIt->second.mtime != current.mtime) {
                baseIt->second.size = current.size;
                baseIt->second.mtime = current.mtime;
            }
            if (m_pending.erase(rel) > 0) pendingChanged = true;
            continue;
        }

        bool hasChange = false;
        PendingEntry next;
        if (baselineExists && current.exists) {
            hasChange = true;
            next.kind = FileChange::Kind::Modified;
            next.oldHash = baselineHash;
            next.newHash = current.hash;
            next.newSize = current.size;
            next.newMtime = current.mtime;
        } else if (!baselineExists && current.exists) {
            hasChange = true;
            next.kind = FileChange::Kind::Created;
            next.newHash = current.hash;
            next.newSize = current.size;
            next.newMtime = current.mtime;
        } else if (baselineExists && !current.exists) {
            hasChange = true;
            next.kind = FileChange::Kind::Deleted;
            next.oldHash = baselineHash;
        }

        auto pendingIt = m_pending.find(rel);
        if (!hasChange) {
            if (pendingIt != m_pending.end()) {
                m_pending.erase(pendingIt);
                pendingChanged = true;
            }
        } else if (pendingIt == m_pending.end()) {
            m_pending[rel] = std::move(next);
            pendingChanged = true;
        } else if (pendingIt->second.kind != next.kind ||
                   pendingIt->second.oldHash != next.oldHash ||
                   pendingIt->second.newHash != next.newHash) {
            pendingIt->second = std::move(next);
            pendingChanged = true;
        } else {
            pendingIt->second.newSize = next.newSize;
            pendingIt->second.newMtime = next.newMtime;
        }
    }
    return pendingChanged;
}

std::vector<FileChange> FileWatcher::takePending() {
    std::vector<FileChange> changes;
    changes.reserve(m_pending.size());
    for (const auto& kv : m_pending) {
        const std::string& rel = kv.first;
        const PendingEntry& pending = kv.second;
        FileChange change;
        change.rel = rel;
        change.kind = pending.kind;
        change.roles = rolesForPath(rel);
        change.oldHash = pending.oldHash;
        change.newHash = pending.newHash;
        changes.push_back(std::move(change));

        if (pending.kind != FileChange::Kind::Deleted) {
            BaselineEntry entry;
            entry.exists = true;
            entry.hash = pending.newHash;
            entry.size = pending.newSize;
            entry.mtime = pending.newMtime;
            m_baseline[rel] = std::move(entry);
        } else if (rolesForPath(rel) == kFileWatchRoleSource) {
            // 纯 sourceRoot 发现的文件删除后不保留空基线，避免长期累积；重建时按新文件 Created。
            m_baseline.erase(rel);
        } else {
            // 显式 callback/generated 保留缺失基线（仍被显式列表监视，等待后续 Created）。
            m_baseline[rel] = BaselineEntry{};
        }
    }
    m_pending.clear();
    m_quietMs = 0.0;
    return changes;
}

void FileWatcher::cleanupUnwatched() {
    for (auto it = m_baseline.begin(); it != m_baseline.end();) {
        if (rolesForPath(it->first) == 0) {
            it = m_baseline.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (rolesForPath(it->first) == 0) {
            it = m_pending.erase(it);
        } else {
            ++it;
        }
    }
    if (m_pending.empty()) m_quietMs = 0.0;
}

}  // namespace Designer
