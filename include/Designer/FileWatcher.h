// FileWatcher.h
// CornerstoneDesigner
//
// 轮询文件监视模块（设计 21 阶段 2 S2-T1）：
// - 监控工程根目录（"."）或指定源码根递归下全部文件（跳过 VCS 与构建输出）与显式回调/受管生成文件
// - 每路径记录原始字节 FNV-1a 64 hash、size 与高精度 mtime 基线
// - size/mtime 变化后读内容 hash 确认；同 hash 仅更新基线不产生事件
// - pending 按路径相对基线合并，静默 debounceMs 后由 Tick 输出；
//   FlushPending 立即输出并清 pending；NotifySelfWrite 更新基线并丢弃该路径 pending
// - 非法/越界相对路径忽略；Windows 长路径与中文路径经 \\?\ 处理
// - 不依赖 Project/CanvasPane/CodeEditor/引擎 Binding（纯 C++17 + Win32）

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Designer {

struct FileChange {
    enum class Kind { Modified, Deleted, Created };
    std::string rel;
    Kind kind = Kind::Modified;
    unsigned roles = 0;
    std::string oldHash;
    std::string newHash;
};

inline constexpr unsigned kFileWatchRoleSource = 1u;
inline constexpr unsigned kFileWatchRoleCallback = 2u;
inline constexpr unsigned kFileWatchRoleManagedGenerated = 4u;

class FileWatcher {
public:
    static constexpr int kDefaultPollIntervalMs = 500;
    static constexpr int kDefaultDebounceMs = 250;

    FileWatcher();
    ~FileWatcher();
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    // 配置监视范围；非法/越界路径忽略。Configure 不扫描，需调用 Prime 建立基线。
    // sourceRoots 支持 "." 表示工程根目录；excludeRoots 下文件/目录不纳入监视。
    void Configure(const std::string& projectRoot,
                   const std::vector<std::string>& sourceRoots,
                   const std::vector<std::string>& callbackFiles,
                   const std::vector<std::string>& managedGeneratedFiles,
                   int pollIntervalMs = kDefaultPollIntervalMs,
                   int debounceMs = kDefaultDebounceMs,
                   const std::vector<std::string>& excludeRoots = {});
    void Reset();
    bool IsConfigured() const;
    // 更新显式文件列表；新增且已存在的文件立即记录基线，避免误报 Created。
    void SetCallbackFiles(const std::vector<std::string>& callbackFiles);
    void SetManagedGeneratedFiles(const std::vector<std::string>& managedGeneratedFiles);

    void Prime();
    void NotifySelfWrite(const std::string& rel);
    void ScanNow();
    std::vector<FileChange> Tick(double deltaSeconds);
    std::vector<FileChange> FlushPending();
    std::vector<std::string> WatchedFiles() const;
    std::string BaselineHash(const std::string& rel) const;
    static std::string HashHex(const std::string& bytes);

private:
    struct BaselineEntry {
        bool exists = false;
        std::string hash;
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
    };

    struct PendingEntry {
        FileChange::Kind kind = FileChange::Kind::Modified;
        std::string oldHash;
        std::string newHash;
        std::uint64_t newSize = 0;
        std::int64_t newMtime = 0;
    };

    static constexpr std::size_t kMaxWatchedFiles = 4096;
    static constexpr std::size_t kMaxScanEntries = 20000;
    static constexpr int kMaxDirectoryDepth = 32;

    unsigned rolesForPath(const std::string& rel) const;
    void enumerateDirectory(const std::string& relDir, int depth,
                            std::size_t& visited, std::size_t& files,
                            std::set<std::string>& out) const;
    bool scanInternal();
    std::vector<FileChange> takePending();
    void cleanupUnwatched();

    bool m_configured = false;
    std::wstring m_rootNative;
    std::set<std::string> m_sourceRoots;
    std::set<std::string> m_excludedRoots;
    std::set<std::string> m_callbackFiles;
    std::set<std::string> m_managedGeneratedFiles;
    std::map<std::string, BaselineEntry> m_baseline;
    std::map<std::string, PendingEntry> m_pending;
    int m_pollIntervalMs = kDefaultPollIntervalMs;
    int m_debounceMs = kDefaultDebounceMs;
    double m_pollAccumMs = 0.0;
    double m_quietMs = 0.0;
};

}  // namespace Designer
