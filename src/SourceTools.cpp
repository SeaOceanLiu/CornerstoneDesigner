// SourceTools.cpp
// CornerstoneDesigner
//
// 源码文件工具（design 21 阶段 1 T2）实现。

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <windows.h>
#endif

#include "Designer/SourceTools.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Designer {
namespace {

namespace fs = std::filesystem;

constexpr int kMaxWriteAttempts = 8;
constexpr int kRetryDelayMs = 10;
constexpr std::size_t kLongPathThreshold = 220; // 先绝对化再判断；为临时文件后缀预留余量
constexpr std::size_t kUtf8BomLen = 3;
constexpr char kUtf8Bom[kUtf8BomLen] = { '\xEF', '\xBB', '\xBF' };

// 同一进程内串行化“读-改-写”序列，避免两个线程同时通过 hash 校验后互相覆盖。
std::mutex g_writeMutex;

enum class CommitResult { Success, Changed, Error };

bool isValidUtf8Range(const char* data, std::size_t size);

// ==================== 路径 / 原始文件 I/O ====================

// UTF-8 路径 → filesystem::path（捕获 u8path/filesystem 异常）；Windows 先绝对化，
// 绝对路径（含临时后缀余量）超过阈值时加 \\?\ 前缀规避 MAX_PATH。
bool toFsPath(const std::string& s, fs::path& out, std::string& err) {
    err.clear();
    if (!isValidUtf8Range(s.data(), s.size()) || s.find('\0') != std::string::npos) {
        err = u8"路径不是有效的 UTF-8 编码或包含非法字符";
        return false;
    }
    try {
        fs::path p = fs::u8path(s);
#ifdef _WIN32
        const std::wstring raw = p.wstring();
        if (raw.rfind(L"\\\\?\\", 0) == 0 || raw.rfind(L"\\\\.\\", 0) == 0) {
            out = std::move(p);
            return true;
        }
        std::error_code ec;
        fs::path abs = fs::absolute(p, ec);
        if (ec) {
            err = u8"无法解析绝对路径（系统错误码 " + std::to_string(ec.value()) + u8"）";
            return false;
        }
        abs = abs.lexically_normal();
        abs.make_preferred();
        std::wstring ws = abs.wstring();
        if (ws.size() > kLongPathThreshold) {
            if (ws.rfind(L"\\\\", 0) == 0)
                ws = L"\\\\?\\UNC\\" + ws.substr(2);
            else
                ws = L"\\\\?\\" + ws;
            out = fs::path(ws);
        } else {
            out = std::move(abs);
        }
#else
        out = std::move(p);
#endif
        return true;
    } catch (const std::exception&) {
        err = u8"路径转换失败：包含非法 UTF-8 或无法转换为文件系统路径";
        return false;
    } catch (...) {
        err = u8"路径转换失败：包含非法 UTF-8 或无法转换为文件系统路径";
        return false;
    }
}

fs::path makeTempPath(const fs::path& target) {
    static std::atomic<unsigned long long> counter{ 0 };
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
    fs::path tmp = target;
    tmp += L".tmp" + std::to_wstring(pid) + L"_" + std::to_wstring(++counter);
    return tmp;
#else
    fs::path tmp = target;
    tmp += ".tmp" + std::to_string(++counter);
    return tmp;
#endif
}

void removeQuiet(const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
}

bool readRawFile(const std::string& path, std::string& bytes, bool& exists, std::string& err) {
    bytes.clear();
    exists = false;
    err.clear();
    fs::path p;
    if (!toFsPath(path, p, err)) return false;
    try {
        std::error_code ec;
        const bool ex = fs::exists(p, ec);
        if (ec) {
            err = u8"无法访问路径（系统错误码 " + std::to_string(ec.value()) + u8"）";
            return false;
        }
        if (!ex) return true;
        exists = true;
        std::ifstream f(p, std::ios::binary);
        if (!f) {
            err = u8"无法打开文件";
            return false;
        }
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        if (f.bad()) {
            err = u8"读取文件失败";
            return false;
        }
        return true;
    } catch (const std::exception&) {
        bytes.clear();
        exists = false;
        err = u8"读取文件异常";
        return false;
    } catch (...) {
        bytes.clear();
        exists = false;
        err = u8"读取文件异常";
        return false;
    }
}

bool writeRawFile(const fs::path& p, const std::string& bytes, std::string& err) {
    err.clear();
    try {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        if (!f) {
            err = u8"无法创建临时文件";
            return false;
        }
        if (!bytes.empty())
            f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.flush();
        if (!f.good()) {
            err = u8"写入临时文件失败";
            return false;
        }
        f.close();
        if (f.fail()) {
            err = u8"关闭临时文件失败";
            return false;
        }
        return true;
    } catch (const std::exception&) {
        err = u8"写入临时文件异常";
        return false;
    } catch (...) {
        err = u8"写入临时文件异常";
        return false;
    }
}

bool replaceAtomic(const fs::path& tmp, const fs::path& target, bool replaceExisting, std::string& err) {
    err.clear();
#ifdef _WIN32
    DWORD flags = MOVEFILE_WRITE_THROUGH;
    if (replaceExisting) flags |= MOVEFILE_REPLACE_EXISTING;
    if (!MoveFileExW(tmp.c_str(), target.c_str(), flags)) {
        const DWORD code = GetLastError();
        if (code == ERROR_ACCESS_DENIED) {
            err = u8"原子替换失败：拒绝访问（目标可能只读或被占用，Win32 错误 5）";
        } else if (code == ERROR_SHARING_VIOLATION) {
            err = u8"原子替换失败：文件被其他程序占用（Win32 错误 32）";
        } else {
            err = u8"原子替换失败（Win32 错误 " + std::to_string(static_cast<unsigned long>(code)) + u8"）";
        }
        return false;
    }
    return true;
#else
    std::error_code ec;
    if (!replaceExisting) {
        if (fs::exists(target, ec)) {
            err = u8"目标文件已存在";
            return false;
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        err = u8"原子替换失败";
        return false;
    }
    return true;
#endif
}

std::uint64_t contentHash(const std::string& bytes) {
    std::uint64_t h = 1469598103934665603ULL;
    for (char ch : bytes) {
        const unsigned char c = static_cast<unsigned char>(ch);
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

bool writeFileAtomicRaw(const std::string& path, const std::string& bytes,
                        bool replaceExisting, std::string& err) {
    err.clear();
    fs::path target;
    if (!toFsPath(path, target, err)) {
        err = u8"写入文件失败：" + path + u8"（" + err + u8"）";
        return false;
    }
    fs::path tmp;
    try {
        tmp = makeTempPath(target);
    } catch (...) {
        err = u8"写入文件失败：" + path + u8"（无法生成临时文件路径）";
        return false;
    }
    if (!writeRawFile(tmp, bytes, err)) {
        removeQuiet(tmp);
        err = u8"写入文件失败：" + path + u8"（" + err + u8"）";
        return false;
    }
    if (!replaceAtomic(tmp, target, replaceExisting, err)) {
        removeQuiet(tmp);
        err = u8"写入文件失败：" + path + u8"（" + err + u8"）";
        return false;
    }
    return true;
}

// 写临时文件后重新读取磁盘按内容 hash 校验基线，未变化才原子替换。
CommitResult commitIfUnchanged(const std::string& path, bool baseExists, const std::string& baseRaw,
                               const std::string& newRaw, bool replaceExisting, std::string& err) {
    err.clear();
    fs::path target;
    if (!toFsPath(path, target, err)) return CommitResult::Error;
    fs::path tmp;
    try {
        tmp = makeTempPath(target);
    } catch (...) {
        err = u8"无法生成临时文件路径";
        return CommitResult::Error;
    }
    if (!writeRawFile(tmp, newRaw, err)) {
        removeQuiet(tmp);
        return CommitResult::Error;
    }
    std::string curRaw;
    bool curExists = false;
    std::string readErr;
    if (!readRawFile(path, curRaw, curExists, readErr)) {
        removeQuiet(tmp);
        err = readErr;
        return CommitResult::Error;
    }
    const bool unchanged = baseExists
        ? (curExists && curRaw.size() == baseRaw.size() && contentHash(curRaw) == contentHash(baseRaw))
        : !curExists;
    if (!unchanged) {
        removeQuiet(tmp);
        return CommitResult::Changed;
    }
    if (!replaceAtomic(tmp, target, replaceExisting, err)) {
        removeQuiet(tmp);
        // 重新读取当前磁盘：内容已变说明并发写入（重试）；仍与基线一致说明权限/只读/占用等 I/O 错误。
        std::string nowRaw;
        bool nowExists = false;
        std::string rereadErr;
        if (readRawFile(path, nowRaw, nowExists, rereadErr)) {
            const bool changed = baseExists
                ? (!nowExists || nowRaw.size() != baseRaw.size() || contentHash(nowRaw) != contentHash(baseRaw))
                : nowExists;
            if (changed) return CommitResult::Changed;
        }
        if (err.empty()) err = rereadErr.empty() ? u8"原子替换失败" : rereadErr;
        return CommitResult::Error;
    }
    return CommitResult::Success;
}

// ==================== UTF-8 / 文档编码 ====================

bool isValidUtf8Range(const char* data, std::size_t size) {
    std::size_t i = 0;
    while (i < size) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        int extra = 0;
        unsigned int cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(extra) >= size) return false;
        for (int k = 1; k <= extra; ++k) {
            const unsigned char cc = static_cast<unsigned char>(data[i + static_cast<std::size_t>(k)]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (extra == 1 && cp < 0x80) return false;
        if (extra == 2 && cp < 0x800) return false;
        if (extra == 3 && cp < 0x10000) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += static_cast<std::size_t>(extra) + 1;
    }
    return true;
}

bool startsWithUtf8Bom(const std::string& raw) {
    return raw.size() >= kUtf8BomLen &&
           static_cast<unsigned char>(raw[0]) == 0xEF &&
           static_cast<unsigned char>(raw[1]) == 0xBB &&
           static_cast<unsigned char>(raw[2]) == 0xBF;
}

struct DecodedSource {
    SourceDocument doc;
    std::vector<std::size_t> map; // 规范化文本偏移 → 原始字节偏移（构建映射时 size = text.size()+1）
    std::size_t contentStart = 0;
};

bool decodeSourceBytes(const std::string& raw, bool buildMap, DecodedSource& out, std::string& err) {
    err.clear();
    const bool bom = startsWithUtf8Bom(raw);
    const std::size_t contentStart = bom ? kUtf8BomLen : 0;
    if (!isValidUtf8Range(raw.data() + contentStart, raw.size() - contentStart)) {
        err = u8"文件不是有效的 UTF-8 编码";
        return false;
    }
    out.doc.utf8Bom = bom;
    out.contentStart = contentStart;
    out.map.clear();
    if (buildMap) out.map.reserve(raw.size() - contentStart + 1);
    std::string text;
    text.reserve(raw.size() - contentStart);
    bool crlf = false;
    for (std::size_t i = contentStart; i < raw.size();) {
        if (buildMap) out.map.push_back(i);
        const char c = raw[i];
        if (c == '\r') {
            if (i + 1 < raw.size() && raw[i + 1] == '\n') {
                crlf = true;
                i += 2;
            } else {
                i += 1;
            }
            text.push_back('\n');
        } else {
            text.push_back(c);
            ++i;
        }
    }
    if (buildMap) out.map.push_back(raw.size());
    out.doc.crlf = crlf;
    out.doc.text = std::move(text);
    return true;
}

std::string convertNewlines(const std::string& text, const std::string& eol) {
    if (eol == "\n") return text;
    std::string out;
    out.reserve(text.size() + text.size() / 8 + 8);
    for (char c : text) {
        if (c == '\n') out += eol;
        else out.push_back(c);
    }
    return out;
}

bool encodeSourceDocument(const SourceDocument& doc, std::string& bytes, std::string& err) {
    err.clear();
    if (!isValidUtf8(doc.text)) {
        err = u8"源码内容不是有效的 UTF-8 编码";
        return false;
    }
    std::string normalized;
    normalized.reserve(doc.text.size());
    for (std::size_t i = 0; i < doc.text.size(); ++i) {
        const char c = doc.text[i];
        if (c == '\r') {
            if (i + 1 < doc.text.size() && doc.text[i + 1] == '\n') ++i;
            normalized.push_back('\n');
        } else {
            normalized.push_back(c);
        }
    }
    bytes.clear();
    bytes.reserve(normalized.size() * 2 + kUtf8BomLen);
    if (doc.utf8Bom) bytes.append(kUtf8Bom, kUtf8BomLen);
    if (doc.crlf) {
        for (char c : normalized) {
            if (c == '\n') bytes += "\r\n";
            else bytes.push_back(c);
        }
    } else {
        bytes += normalized;
    }
    return true;
}

bool isWhitespaceOnly(const std::string& s) {
    for (char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\f' && c != '\v')
            return false;
    }
    return true;
}

// 统计 raw[start..] 末尾连续换行数量（识别 CRLF 为一个换行）。
int trailingLineBreakCount(const std::string& raw, std::size_t start) {
    std::size_t pos = raw.size();
    int count = 0;
    while (pos > start) {
        const char c = raw[pos - 1];
        if (c == '\n') {
            ++count;
            if (pos >= start + 2 && raw[pos - 2] == '\r') pos -= 2;
            else pos -= 1;
        } else if (c == '\r') {
            ++count;
            pos -= 1;
        } else {
            break;
        }
    }
    return count;
}

// ==================== 词法 / 顶层函数扫描 ====================

enum class TokenKind { Identifier, Number, String, Char, Punct };

struct Token {
    TokenKind kind;
    std::size_t begin;
    std::size_t end;
};

bool isIdentStartByte(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u >= 0x80;
}

bool isIdentContinueByte(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return isIdentStartByte(c) || (u >= '0' && u <= '9');
}

bool isAsciiWordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool isCppKeyword(const std::string& s) {
    static const char* const kKeywords[] = {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool",
        "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class",
        "co_await", "co_return", "co_yield", "compl", "concept", "const", "const_cast",
        "consteval", "constexpr", "constinit", "continue", "decltype", "default", "delete",
        "do", "double", "dynamic_cast", "else", "enum", "explicit", "export", "extern",
        "false", "float", "for", "friend", "goto", "if", "inline", "int", "long",
        "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator",
        "or", "or_eq", "private", "protected", "public", "register", "reinterpret_cast",
        "requires", "return", "short", "signed", "sizeof", "static", "static_assert",
        "static_cast", "struct", "switch", "template", "this", "thread_local", "throw",
        "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using",
        "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
        "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex", "_Decimal128", "_Decimal32",
        "_Decimal64", "_Generic", "_Imaginary", "_Noreturn", "_Pragma", "_Static_assert",
        "_Thread_local", "restrict"
    };
    for (const char* kw : kKeywords) {
        if (s == kw) return true;
    }
    return false;
}

bool isAnnotationKeyword(const std::string& s) {
    return s == "__attribute__" || s == "__declspec" || s == "alignas" ||
           s == "noexcept" || s == "throw" || s == "decltype" || s == "requires";
}

bool isParamNameCandidate(const std::string& s) {
    if (s.empty() || !isIdentStartByte(s[0]) || isCppKeyword(s)) return false;
    return !(s[0] >= '0' && s[0] <= '9');
}

enum class CondKind { FalseLiteral, TrueLiteral, Unknown };

struct CondEntry {
    bool parentActive;
    bool active;
    CondKind kind;
};

int parseLiteralCondition(const std::string& rest) {
    // 仅识别字面 0/1（忽略空白与注释）；其余条件保守视为未知并按两支都扫描。
    std::string s;
    for (std::size_t i = 0; i < rest.size();) {
        const char c = rest[i];
        if (c == '/' && i + 1 < rest.size() && rest[i + 1] == '*') {
            const std::size_t p = rest.find("*/", i + 2);
            i = (p == std::string::npos) ? rest.size() : p + 2;
            continue;
        }
        if (c == '/' && i + 1 < rest.size() && rest[i + 1] == '/') break;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            ++i;
            continue;
        }
        s.push_back(c);
        ++i;
    }
    if (s == "0") return 0;
    if (s == "1") return 1;
    return -1;
}

// 消费整条预处理指令（含续行/注释），维护 #if/#ifdef/#elif/#else/#endif 条件栈。
std::size_t handleDirective(const std::string& text, std::size_t hashPos,
                            std::vector<CondEntry>& condStack) {
    const std::size_t n = text.size();
    std::size_t i = hashPos + 1;
    while (i < n && (text[i] == ' ' || text[i] == '\t')) ++i;
    const std::size_t nameBegin = i;
    while (i < n && isIdentContinueByte(text[i])) ++i;
    const std::string name = text.substr(nameBegin, i - nameBegin);
    std::string rest;
    while (i < n) {
        const char c = text[i];
        if (c == '\\' && i + 1 < n) {
            if (text[i + 1] == '\n') {
                i += 2;
                rest.push_back(' ');
                continue;
            }
            if (text[i + 1] == '\r' && i + 2 < n && text[i + 2] == '\n') {
                i += 3;
                rest.push_back(' ');
                continue;
            }
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            const std::size_t p = text.find("*/", i + 2);
            i = (p == std::string::npos) ? n : p + 2;
            rest.push_back(' ');
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            i += 2;
            while (i < n) {
                if (text[i] == '\\' && i + 1 < n) {
                    if (text[i + 1] == '\n') {
                        i += 2;
                        continue;
                    }
                    if (text[i + 1] == '\r' && i + 2 < n && text[i + 2] == '\n') {
                        i += 3;
                        continue;
                    }
                }
                if (text[i] == '\n' || text[i] == '\r') break;
                ++i;
            }
            continue;
        }
        if (c == '\n') {
            ++i;
            break;
        }
        if (c == '\r') {
            ++i;
            if (i < n && text[i] == '\n') ++i;
            break;
        }
        rest.push_back(c);
        ++i;
    }

    const bool parentActive = condStack.empty() ? true : condStack.back().active;
    if (name == "if" || name == "ifdef" || name == "ifndef") {
        CondKind kind = CondKind::Unknown;
        if (name == "if") {
            const int lit = parseLiteralCondition(rest);
            if (lit == 0) kind = CondKind::FalseLiteral;
            else if (lit == 1) kind = CondKind::TrueLiteral;
        }
        const bool active = parentActive && kind != CondKind::FalseLiteral;
        condStack.push_back({ parentActive, active, kind });
    } else if (name == "elif") {
        if (!condStack.empty()) {
            CondEntry& top = condStack.back();
            if (!top.parentActive || top.kind == CondKind::TrueLiteral) {
                top.active = false;
            } else if (top.kind == CondKind::FalseLiteral) {
                const int lit = parseLiteralCondition(rest);
                if (lit == 0) {
                    top.active = false;
                } else if (lit == 1) {
                    top.active = true;
                    top.kind = CondKind::TrueLiteral;
                } else {
                    top.active = true;
                    top.kind = CondKind::Unknown;
                }
            } else {
                // 未知前支：保守跳过字面 0 分支，其余继续扫描
                top.active = parseLiteralCondition(rest) != 0;
            }
        }
    } else if (name == "else") {
        if (!condStack.empty()) {
            CondEntry& top = condStack.back();
            if (!top.parentActive) top.active = false;
            else if (top.kind == CondKind::FalseLiteral) top.active = true;
            else if (top.kind == CondKind::TrueLiteral) top.active = false;
            else top.active = true; // 未知条件：两分支都扫描，避免漏掉真实定义
        }
    } else if (name == "endif") {
        if (!condStack.empty()) condStack.pop_back();
    }
    return i;
}

std::size_t scanQuoted(const std::string& text, std::size_t quotePos, char quote) {
    const std::size_t n = text.size();
    std::size_t i = quotePos + 1;
    while (i < n) {
        const char c = text[i];
        if (c == '\\') {
            if (i + 2 < n && text[i + 1] == '\r' && text[i + 2] == '\n') i += 3;
            else if (i + 1 < n) i += 2;
            else i += 1;
            continue;
        }
        if (c == quote) return i + 1;
        if (c == '\n' || c == '\r') return i;
        ++i;
    }
    return n;
}

bool tryScanRawString(const std::string& text, std::size_t start, std::size_t& endOut) {
    static const char* const kPrefixes[] = { "u8R\"", "uR\"", "UR\"", "LR\"", "R\"" };
    std::size_t prefixLen = 0;
    for (const char* p : kPrefixes) {
        const std::size_t len = std::char_traits<char>::length(p);
        if (text.compare(start, len, p) == 0) {
            prefixLen = len;
            break;
        }
    }
    if (prefixLen == 0) return false;
    const std::size_t delimBegin = start + prefixLen;
    std::size_t i = delimBegin;
    while (i < text.size() && text[i] != '(') {
        const char c = text[i];
        if (c == '\n' || c == '\r' || c == '"' || c == '\\' || c == ' ' || c == '\t' || c == ')')
            return false;
        if (i - delimBegin >= 16) return false;
        ++i;
    }
    if (i >= text.size() || text[i] != '(') return false;
    const std::string delim = text.substr(delimBegin, i - delimBegin);
    const std::string closeSeq = ")" + delim + "\"";
    const std::size_t closePos = text.find(closeSeq, i + 1);
    endOut = (closePos == std::string::npos) ? text.size() : closePos + closeSeq.size();
    return true;
}

std::vector<Token> tokenize(const std::string& text) {
    std::vector<Token> out;
    const std::size_t n = text.size();
    std::size_t i = 0;
    bool lineHasToken = false;
    std::vector<CondEntry> condStack;
    auto isActive = [&]() { return condStack.empty() || condStack.back().active; };
    auto pushToken = [&](TokenKind kind, std::size_t begin, std::size_t end) {
        if (isActive()) out.push_back({ kind, begin, end });
    };
    while (i < n) {
        const char c = text[i];
        if (c == '\n') {
            ++i;
            lineHasToken = false;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r') {
            ++i;
            continue;
        }
        if (c == '\\' && i + 1 < n) {
            if (text[i + 1] == '\n') {
                i += 2;
                continue;
            }
            if (text[i + 1] == '\r' && i + 2 < n && text[i + 2] == '\n') {
                i += 3;
                continue;
            }
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            i += 2;
            while (i < n) {
                if (text[i] == '\\' && i + 1 < n) {
                    if (text[i + 1] == '\n') {
                        i += 2;
                        continue;
                    }
                    if (text[i + 1] == '\r' && i + 2 < n && text[i + 2] == '\n') {
                        i += 3;
                        continue;
                    }
                }
                if (text[i] == '\n') break;
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            i += 2;
            while (i < n) {
                if (text[i] == '*' && i + 1 < n && text[i + 1] == '/') {
                    i += 2;
                    break;
                }
                if (text[i] == '\n') lineHasToken = false;
                ++i;
            }
            continue;
        }
        if (c == '#' && !lineHasToken) {
            i = handleDirective(text, i, condStack);
            lineHasToken = false;
            continue;
        }
        std::size_t tokenEnd = 0;
        if (tryScanRawString(text, i, tokenEnd)) {
            pushToken(TokenKind::String, i, tokenEnd);
            i = tokenEnd;
            lineHasToken = true;
            continue;
        }
        // 普通字符串字面量（含 u8/u/U/L 前缀）
        bool isStr = false;
        std::size_t quotePos = 0;
        if (c == '"') {
            quotePos = i;
            isStr = true;
        } else if (i + 1 < n) {
            if (c == 'u' && i + 2 < n && text[i + 1] == '8' && text[i + 2] == '"') {
                quotePos = i + 2;
                isStr = true;
            } else if ((c == 'u' || c == 'U' || c == 'L') && text[i + 1] == '"') {
                quotePos = i + 1;
                isStr = true;
            }
        }
        if (isStr) {
            tokenEnd = scanQuoted(text, quotePos, '"');
            pushToken(TokenKind::String, i, tokenEnd);
            i = tokenEnd;
            lineHasToken = true;
            continue;
        }
        // 字符字面量（含 u8/u/U/L 前缀）
        bool isChr = false;
        quotePos = 0;
        if (c == '\'') {
            quotePos = i;
            isChr = true;
        } else if (i + 1 < n) {
            if (c == 'u' && i + 2 < n && text[i + 1] == '8' && text[i + 2] == '\'') {
                quotePos = i + 2;
                isChr = true;
            } else if ((c == 'u' || c == 'U' || c == 'L') && text[i + 1] == '\'') {
                quotePos = i + 1;
                isChr = true;
            }
        }
        if (isChr) {
            tokenEnd = scanQuoted(text, quotePos, '\'');
            pushToken(TokenKind::Char, i, tokenEnd);
            i = tokenEnd;
            lineHasToken = true;
            continue;
        }
        if (c >= '0' && c <= '9') {
            std::size_t j = i + 1;
            while (j < n && (isIdentContinueByte(text[j]) || text[j] == '.' || text[j] == '\'')) ++j;
            pushToken(TokenKind::Number, i, j);
            i = j;
            lineHasToken = true;
            continue;
        }
        if (isIdentStartByte(c)) {
            std::size_t j = i + 1;
            while (j < n && isIdentContinueByte(text[j])) ++j;
            pushToken(TokenKind::Identifier, i, j);
            i = j;
            lineHasToken = true;
            continue;
        }
        pushToken(TokenKind::Punct, i, i + 1);
        ++i;
        lineHasToken = true;
    }
    return out;
}

std::string tokenText(const std::string& text, const Token& t) {
    return text.substr(t.begin, t.end - t.begin);
}

bool tokenIs(const std::string& text, const Token& t, const char* lit) {
    const std::size_t len = std::char_traits<char>::length(lit);
    return t.end - t.begin == len && text.compare(t.begin, len, lit) == 0;
}

char tokenPunct(const std::string& text, const Token& t) {
    return (t.end == t.begin + 1) ? text[t.begin] : '\0';
}

std::string trimAscii(const std::string& s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' || s[a] == '\f' || s[a] == '\v'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n' || s[b - 1] == '\f' || s[b - 1] == '\v'))
        --b;
    return s.substr(a, b - a);
}

bool isLinkageSpecHeader(const std::string& text, const std::vector<Token>& toks,
                         std::size_t startTok, std::size_t braceTok) {
    if (startTok + 2 != braceTok) return false;
    return tokenIs(text, toks[startTok], "extern") && toks[startTok + 1].kind == TokenKind::String;
}

bool parseFunctionHeader(const std::string& text, const std::vector<Token>& toks,
                         std::size_t startTok, std::size_t braceTok, SourceFunction& fn) {
    if (startTok >= braceTok) return false;
    struct ParenPair {
        std::size_t open;
        std::size_t close;
    };
    std::vector<ParenPair> topParens;
    int parenDepth = 0;
    int bracketDepth = 0;
    std::size_t openIdx = 0;
    for (std::size_t k = startTok; k < braceTok; ++k) {
        const Token& tk = toks[k];
        if (tk.kind == TokenKind::Punct) {
            const char c = tokenPunct(text, tk);
            if (c == '(') {
                if (parenDepth == 0) openIdx = k;
                ++parenDepth;
            } else if (c == ')') {
                if (parenDepth > 0) {
                    --parenDepth;
                    if (parenDepth == 0) topParens.push_back({ openIdx, k });
                }
            } else if (c == '[') {
                ++bracketDepth;
            } else if (c == ']') {
                if (bracketDepth > 0) --bracketDepth;
            } else if (parenDepth == 0 && bracketDepth == 0 && c == '=') {
                return false;
            }
        }
    }
    if (parenDepth != 0) return false;
    if (topParens.empty()) return false;

    std::size_t paramPairIdx = static_cast<std::size_t>(-1);
    std::size_t nameTokIdx = 0;
    for (std::size_t p = topParens.size(); p-- > 0;) {
        const std::size_t o = topParens[p].open;
        const std::size_t c = topParens[p].close;
        if (o <= startTok) continue;
        const std::size_t candName = o - 1;
        if (candName < startTok) continue;
        const Token& nt = toks[candName];
        if (nt.kind != TokenKind::Identifier) continue;
        const std::string name = tokenText(text, nt);
        if (isAnnotationKeyword(name) || isCppKeyword(name)) continue;
        if (candName >= startTok + 2 &&
            tokenPunct(text, toks[candName - 1]) == ':' &&
            tokenPunct(text, toks[candName - 2]) == ':') {
            continue; // 排除限定成员 Foo::bar
        }
        if (candName > startTok && tokenPunct(text, toks[candName - 1]) == '~') {
            continue; // 排除析构函数 Foo::~Foo
        }
        if (candName == startTok) continue; // 需要返回类型 token
        if (o + 1 < c) {
            const char firstParam = tokenPunct(text, toks[o + 1]);
            if (firstParam == '*' || firstParam == '&') continue; // 排除函数指针声明误判
        }
        paramPairIdx = p;
        nameTokIdx = candName;
        break;
    }
    if (paramPairIdx == static_cast<std::size_t>(-1)) return false;

    const std::size_t paramOpen = topParens[paramPairIdx].open;
    const std::size_t paramClose = topParens[paramPairIdx].close;
    for (std::size_t p = paramPairIdx + 1; p < topParens.size(); ++p) {
        const std::size_t o = topParens[p].open;
        if (o == 0) return false;
        const Token& bt = toks[o - 1];
        if (bt.kind != TokenKind::Identifier) return false;
        const std::string bn = tokenText(text, bt);
        if (!isAnnotationKeyword(bn) && bn != "noexcept" && bn != "throw" && bn != "decltype")
            return false;
    }

    fn.name = tokenText(text, toks[nameTokIdx]);
    fn.returnType = trimAscii(text.substr(toks[startTok].begin, toks[nameTokIdx].begin - toks[startTok].begin));
    fn.parameters = trimAscii(text.substr(toks[paramOpen].end, toks[paramClose].begin - toks[paramOpen].end));
    fn.nameOffset = toks[nameTokIdx].begin;
    fn.defStart = toks[startTok].begin;
    return true;
}

std::size_t findMatchingBrace(const std::string& text, const std::vector<Token>& toks,
                              std::size_t openIdx, std::size_t limit) {
    int depth = 0;
    for (std::size_t k = openIdx; k < limit; ++k) {
        if (toks[k].kind != TokenKind::Punct) continue;
        const char c = tokenPunct(text, toks[k]);
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) return k;
        }
    }
    return static_cast<std::size_t>(-1);
}

int lineNumberAt(const std::vector<std::size_t>& lineStarts, std::size_t offset) {
    auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
    return static_cast<int>(it - lineStarts.begin());
}

void scanTopLevel(const std::string& text, const std::vector<Token>& toks,
                  const std::vector<std::size_t>& lineStarts,
                  std::size_t from, std::size_t to, std::vector<SourceFunction>& out) {
    std::size_t i = from;
    while (i < to) {
        if (tokenIs(text, toks[i], ";")) {
            ++i;
            continue;
        }
        const std::size_t start = i;
        int paren = 0;
        int bracket = 0;
        std::size_t j = i;
        bool terminated = false;
        for (; j < to; ++j) {
            const Token& tk = toks[j];
            if (tk.kind != TokenKind::Punct) continue;
            const char c = tokenPunct(text, tk);
            if (c == '(') {
                ++paren;
            } else if (c == ')') {
                if (paren > 0) --paren;
            } else if (c == '[') {
                ++bracket;
            } else if (c == ']') {
                if (bracket > 0) --bracket;
            } else if (paren == 0 && bracket == 0) {
                if (c == ';') {
                    ++j;
                    terminated = true;
                    break;
                }
                if (c == '}') {
                    ++j;
                    terminated = true;
                    break;
                }
                if (c == '{') {
                    break;
                }
            }
        }
        if (terminated) {
            i = j;
            continue;
        }
        if (j >= to) break;
        const std::size_t braceIdx = j;
        if (isLinkageSpecHeader(text, toks, start, braceIdx)) {
            const std::size_t closeIdx = findMatchingBrace(text, toks, braceIdx, to);
            if (closeIdx == static_cast<std::size_t>(-1)) break;
            scanTopLevel(text, toks, lineStarts, braceIdx + 1, closeIdx, out);
            i = closeIdx + 1;
            continue;
        }
        SourceFunction fn;
        if (parseFunctionHeader(text, toks, start, braceIdx, fn)) {
            const std::size_t closeIdx = findMatchingBrace(text, toks, braceIdx, to);
            if (closeIdx == static_cast<std::size_t>(-1)) break; // 边界无法确认，不记录
            fn.bodyStart = toks[braceIdx].end;
            fn.bodyEnd = toks[closeIdx].begin;
            fn.defEnd = toks[closeIdx].end;
            fn.line = lineNumberAt(lineStarts, fn.defStart);
            out.push_back(std::move(fn));
            i = closeIdx + 1;
        } else {
            const std::size_t closeIdx = findMatchingBrace(text, toks, braceIdx, to);
            if (closeIdx == static_cast<std::size_t>(-1)) break;
            i = closeIdx + 1;
        }
    }
}

// ==================== 签名匹配 ====================

std::vector<std::vector<std::string>> splitParameterTokens(const std::string& parameters) {
    std::vector<std::vector<std::string>> result;
    const std::vector<Token> toks = tokenize(parameters);
    if (toks.empty()) return result;
    std::vector<std::string> cur;
    int paren = 0;
    int bracket = 0;
    int brace = 0;
    for (const Token& tk : toks) {
        std::string s = tokenText(parameters, tk);
        if (s == "," && paren == 0 && bracket == 0 && brace == 0) {
            result.push_back(std::move(cur));
            cur.clear();
            continue;
        }
        if (s == "(") ++paren;
        else if (s == ")") { if (paren > 0) --paren; }
        else if (s == "[") ++bracket;
        else if (s == "]") { if (bracket > 0) --bracket; }
        else if (s == "{") ++brace;
        else if (s == "}") { if (brace > 0) --brace; }
        cur.push_back(std::move(s));
    }
    result.push_back(std::move(cur));
    return result;
}

std::string describeParams(const std::vector<std::string>& toks) {
    if (toks.empty()) return u8"<空>";
    std::string out;
    for (const auto& t : toks) {
        if (!out.empty()) out.push_back(' ');
        out += t;
    }
    return out;
}

bool typeMatchesVoidPtr(const std::vector<std::string>& ts) {
    if (ts.size() < 2 || ts[0] != "void" || ts[1] != "*") return false;
    for (std::size_t i = 2; i < ts.size(); ++i) {
        if (ts[i] != "const") return false;
    }
    return true;
}

bool typeMatchesEventHandle(const std::vector<std::string>& ts) {
    if (typeMatchesVoidPtr(ts)) return true;
    bool sawHandle = false;
    for (const auto& t : ts) {
        if (t == "const") continue;
        if (t == "UIControlHandle" && !sawHandle) {
            sawHandle = true;
            continue;
        }
        return false;
    }
    return sawHandle;
}

bool typeMatchesTooltipContext(const std::vector<std::string>& ts) {
    std::size_t starPos = ts.size();
    int starCount = 0;
    for (std::size_t i = 0; i < ts.size(); ++i) {
        if (ts[i] == "*") {
            ++starCount;
            starPos = i;
        }
    }
    if (starCount != 1) return false;
    bool hasConstBefore = false;
    int baseCount = 0;
    for (std::size_t i = 0; i < starPos; ++i) {
        const std::string& t = ts[i];
        if (t == "const") {
            hasConstBefore = true;
            continue;
        }
        if (t == "struct" || t == "class") continue;
        if (t == "UITooltipContext") {
            ++baseCount;
            continue;
        }
        return false;
    }
    if (!hasConstBefore || baseCount != 1) return false;
    for (std::size_t i = starPos + 1; i < ts.size(); ++i) {
        if (ts[i] != "const") return false;
    }
    return true;
}

bool paramMatches(const std::vector<std::string>& toks, bool (*matcher)(const std::vector<std::string>&)) {
    if (toks.empty()) return false;
    if (matcher(toks)) return true;
    if (toks.size() >= 2 && isParamNameCandidate(toks.back())) {
        std::vector<std::string> withoutName(toks.begin(), toks.end() - 1);
        if (matcher(withoutName)) return true;
    }
    return false;
}

struct SigToken {
    TokenKind kind;
    std::string text;
};

bool isReturnSpecifierKeyword(const std::string& s) {
    static const char* const kSpecifiers[] = {
        "static", "inline", "extern", "virtual", "constexpr", "consteval", "constinit",
        "friend", "register", "_Noreturn", "__inline", "__inline__", "__forceinline",
        "__cdecl", "__stdcall", "__fastcall", "__vectorcall", "__thiscall", "__clrcall",
        "__extension__"
    };
    for (const char* w : kSpecifiers) {
        if (s == w) return true;
    }
    return false;
}

bool isSkipParenKeyword(const std::string& s) {
    return s == "__attribute__" || s == "__attribute" || s == "__declspec" ||
           s == "alignas" || s == "_Alignas";
}

bool isUpperMacroNoise(const std::string& s) {
    bool hasUpper = false;
    for (char ch : s) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u >= 'A' && u <= 'Z') hasUpper = true;
        else if (!((u >= '0' && u <= '9') || u == '_')) return false;
    }
    return hasUpper;
}

// 返回类型 token 化：去掉注释/空白/换行，并剥离 attributes/声明说明符/extern "C"/大写导出宏。
bool significantReturnTokens(const std::string& returnType, std::vector<SigToken>& out,
                             std::string& reason) {
    out.clear();
    reason.clear();
    const std::vector<Token> toks = tokenize(returnType);
    std::size_t i = 0;
    while (i < toks.size()) {
        SigToken st{ toks[i].kind, tokenText(returnType, toks[i]) };
        if (st.kind == TokenKind::Punct && st.text == "[") {
            int depth = 0;
            bool closed = false;
            while (i < toks.size()) {
                if (toks[i].kind == TokenKind::Punct) {
                    const std::string t = tokenText(returnType, toks[i]);
                    if (t == "[") ++depth;
                    else if (t == "]") {
                        --depth;
                        if (depth == 0) {
                            ++i;
                            closed = true;
                            break;
                        }
                    }
                }
                ++i;
            }
            if (!closed) {
                reason = u8"返回类型属性括号不匹配";
                return false;
            }
            continue;
        }
        if (st.kind == TokenKind::Identifier && isSkipParenKeyword(st.text)) {
            ++i;
            if (i < toks.size() && tokenText(returnType, toks[i]) == "(") {
                int depth = 0;
                bool closed = false;
                while (i < toks.size()) {
                    const std::string t = tokenText(returnType, toks[i]);
                    if (t == "(") ++depth;
                    else if (t == ")") {
                        --depth;
                        if (depth == 0) {
                            ++i;
                            closed = true;
                            break;
                        }
                    }
                    ++i;
                }
                if (!closed) {
                    reason = u8"返回类型属性括号不匹配";
                    return false;
                }
            }
            continue;
        }
        if (st.kind == TokenKind::Identifier && st.text == "extern") {
            ++i;
            if (i < toks.size() && toks[i].kind == TokenKind::String) ++i; // extern "C"/"C++"
            continue;
        }
        if (st.kind == TokenKind::Identifier &&
            (isReturnSpecifierKeyword(st.text) || isUpperMacroNoise(st.text))) {
            ++i;
            continue;
        }
        out.push_back(std::move(st));
        ++i;
    }
    return true;
}

bool validateEventReturnType(const std::string& returnType, std::string& reason) {
    reason.clear();
    std::vector<SigToken> sig;
    std::string parseReason;
    if (!significantReturnTokens(returnType, sig, parseReason)) {
        reason = u8"event 返回类型解析失败：" + parseReason;
        return false;
    }
    if (sig.size() == 1 && sig[0].kind == TokenKind::Identifier && sig[0].text == "void")
        return true;
    const std::string actual = trimAscii(returnType);
    reason = std::string(u8"event 返回类型应为 void（允许 static/inline/extern 等前缀及 extern \"C\"），实际：") +
             (actual.empty() ? std::string(u8"<空>") : actual);
    return false;
}

bool validateTooltipReturnType(const std::string& returnType, std::string& reason) {
    reason.clear();
    std::vector<SigToken> sig;
    std::string parseReason;
    if (!significantReturnTokens(returnType, sig, parseReason)) {
        reason = u8"tooltip 返回类型解析失败：" + parseReason;
        return false;
    }
    const bool ok = sig.size() == 3 &&
        sig[2].kind == TokenKind::Punct && sig[2].text == "*" &&
        sig[0].kind == TokenKind::Identifier && sig[1].kind == TokenKind::Identifier &&
        ((sig[0].text == "const" && sig[1].text == "char") ||
         (sig[0].text == "char" && sig[1].text == "const"));
    if (ok) return true;
    const std::string actual = trimAscii(returnType);
    reason = std::string(u8"tooltip 返回类型应为 const char* 或 char const*，实际：") +
             (actual.empty() ? std::string(u8"<空>") : actual);
    return false;
}

bool matchEventSignatureImpl(const std::string& returnType, const std::string& parameters,
                             std::string& reason) {
    reason.clear();
    if (!validateEventReturnType(returnType, reason)) return false;
    const auto params = splitParameterTokens(parameters);
    if (params.size() != 2) {
        reason = std::string(u8"event 回调签名应为 void(UIControlHandle, void*)，实际参数数量：") +
                 std::to_string(params.size());
        return false;
    }
    if (!paramMatches(params[0], typeMatchesEventHandle)) {
        reason = std::string(u8"event 第 1 个参数类型应为 UIControlHandle（typedef void*），实际：") +
                 describeParams(params[0]);
        return false;
    }
    if (!paramMatches(params[1], typeMatchesVoidPtr)) {
        reason = std::string(u8"event 第 2 个参数类型应为 void*，实际：") +
                 describeParams(params[1]);
        return false;
    }
    return true;
}

bool matchTooltipSignatureImpl(const std::string& returnType, const std::string& parameters,
                               std::string& reason) {
    reason.clear();
    if (!validateTooltipReturnType(returnType, reason)) return false;
    const auto params = splitParameterTokens(parameters);
    if (params.size() != 1) {
        reason = std::string(u8"tooltip 回调签名应为 const char*(const UITooltipContext*)，实际参数数量：") +
                 std::to_string(params.size());
        return false;
    }
    if (!paramMatches(params[0], typeMatchesTooltipContext)) {
        reason = std::string(u8"tooltip 第 1 个参数类型应为 const UITooltipContext*，实际：") +
                 describeParams(params[0]);
        return false;
    }
    return true;
}

// ==================== 默认桩 / 函数体判定 ====================

std::string defaultBodyLines(const std::string& handler, CallbackKind kind) {
    if (kind == CallbackKind::Event) {
        return std::string(u8"    (void)ctl;\n") +
               u8"    (void)user;\n" +
               u8"    // TODO: 实现 " + handler + u8"\n";
    }
    return std::string(u8"    (void)ctx;\n") +
           u8"    return NULL;   /* NULL=保持默认；\"\"=隐藏；其它=替换文本 */\n";
}

std::string normalizeBodyForCompare(const std::string& body) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= body.size()) {
        const std::size_t nl = body.find('\n', start);
        const std::size_t end = (nl == std::string::npos) ? body.size() : nl;
        std::string line = body.substr(start, end - start);
        std::size_t a = 0;
        std::size_t b = line.size();
        while (a < b && (line[a] == ' ' || line[a] == '\t' || line[a] == '\r' || line[a] == '\f' || line[a] == '\v'))
            ++a;
        while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t' || line[b - 1] == '\r' || line[b - 1] == '\f' || line[b - 1] == '\v'))
            --b;
        if (b > a) lines.push_back(line.substr(a, b - a));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

} // namespace

// ==================== 公共 API ====================

bool isValidCIdentifier(const std::string& name) {
    if (name.empty()) return false;
    const char c0 = name[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || c0 == '_')) return false;
    for (std::size_t i = 1; i < name.size(); ++i) {
        if (!isAsciiWordChar(name[i])) return false;
    }
    return !isCppKeyword(name);
}

bool isValidUtf8(const std::string& bytes) {
    return isValidUtf8Range(bytes.data(), bytes.size());
}

bool readSourceDocument(const std::string& path, SourceDocument& out, std::string& err) {
    err.clear();
    out = SourceDocument{};
    std::string raw;
    bool exists = false;
    if (!readRawFile(path, raw, exists, err)) {
        err = u8"读取文件失败：" + path + u8"（" + err + u8"）";
        return false;
    }
    if (!exists) {
        err = u8"文件不存在：" + path;
        return false;
    }
    DecodedSource decoded;
    if (!decodeSourceBytes(raw, false, decoded, err)) {
        err = err + u8"：" + path;
        return false;
    }
    out = std::move(decoded.doc);
    return true;
}

bool writeSourceDocument(const std::string& path, const SourceDocument& doc, std::string& err) {
    err.clear();
    std::string bytes;
    if (!encodeSourceDocument(doc, bytes, err)) {
        err = err + u8"：" + path;
        return false;
    }
    std::lock_guard<std::mutex> lock(g_writeMutex);
    return writeFileAtomicRaw(path, bytes, true, err);
}

std::vector<SourceFunction> listFunctions(const std::string& text) {
    std::vector<SourceFunction> out;
    const std::vector<Token> toks = tokenize(text);
    if (toks.empty()) return out;
    std::vector<std::size_t> lineStarts;
    lineStarts.push_back(0);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') lineStarts.push_back(i + 1);
    }
    scanTopLevel(text, toks, lineStarts, 0, toks.size(), out);
    return out;
}

bool findFunctionDefinition(const std::string& text, const std::string& name,
                            SourceFunction& out, std::string& err) {
    err.clear();
    out = SourceFunction{};
    const std::vector<SourceFunction> all = listFunctions(text);
    std::vector<SourceFunction> matches;
    for (const auto& fn : all) {
        if (fn.name == name) matches.push_back(fn);
    }
    if (matches.empty()) {
        err = u8"未找到函数定义：" + name;
        return false;
    }
    if (matches.size() > 1) {
        err = u8"存在多个同名函数定义：" + name;
        return false;
    }
    out = matches.front();
    return true;
}

bool matchEventSignature(const SourceFunction& fn, std::string& reason) {
    return matchEventSignature(fn.returnType, fn.parameters, reason);
}

bool matchTooltipSignature(const SourceFunction& fn, std::string& reason) {
    return matchTooltipSignature(fn.returnType, fn.parameters, reason);
}

bool matchEventSignature(const std::string& returnType, const std::string& parameters, std::string& reason) {
    return matchEventSignatureImpl(returnType, parameters, reason);
}

bool matchTooltipSignature(const std::string& returnType, const std::string& parameters, std::string& reason) {
    return matchTooltipSignatureImpl(returnType, parameters, reason);
}

bool matchCallbackSignature(const SourceFunction& fn, CallbackKind kind, std::string& reason) {
    if (kind == CallbackKind::Event) return matchEventSignature(fn, reason);
    return matchTooltipSignature(fn, reason);
}

std::string defaultStubText(const std::string& handler, CallbackKind kind) {
    if (kind == CallbackKind::Event) {
        return std::string(u8"void ") + handler + u8"(UIControlHandle ctl, void* user) {\n" +
               defaultBodyLines(handler, kind) + u8"}\n";
    }
    return std::string(u8"const char* ") + handler + u8"(const UITooltipContext* ctx) {\n" +
           defaultBodyLines(handler, kind) + u8"}\n";
}

bool appendMissingStub(const std::string& path, const std::string& handler, CallbackKind kind,
                       std::string& err, bool* appended) {
    err.clear();
    if (appended) *appended = false;
    std::lock_guard<std::mutex> lock(g_writeMutex);
    if (!isValidCIdentifier(handler)) {
        err = u8"回调函数名不是合法的 C 标识符：" + handler;
        return false;
    }
    const std::string stub = defaultStubText(handler, kind);
    std::string lastCommitErr;
    for (int attempt = 0; attempt < kMaxWriteAttempts; ++attempt) {
        std::string raw;
        bool exists = false;
        std::string readErr;
        if (!readRawFile(path, raw, exists, readErr)) {
            err = u8"读取文件失败：" + path + u8"（" + readErr + u8"）";
            return false;
        }
        bool existsCrlf = false;
        std::size_t contentStart = 0;
        if (exists) {
            DecodedSource decoded;
            std::string decErr;
            if (!decodeSourceBytes(raw, false, decoded, decErr)) {
                err = decErr + u8"：" + path;
                return false;
            }
            for (const auto& fn : listFunctions(decoded.doc.text)) {
                if (fn.name == handler) return true; // 已有定义，不重写
            }
            existsCrlf = decoded.doc.crlf;
            contentStart = decoded.contentStart;
        }
        std::string newRaw;
        if (exists && !raw.empty()) {
            const std::string eol = existsCrlf ? "\r\n" : "\n";
            newRaw = raw;
            if (raw.size() > contentStart) {
                const int breaks = trailingLineBreakCount(raw, contentStart);
                if (breaks == 0) newRaw += eol;
                if (breaks < 2) newRaw += eol;
            }
            newRaw += convertNewlines(stub, eol);
        } else {
            // 新建文件或既有 0 字节空文件：按新源码文件口径补 UTF-8 BOM。
            newRaw.reserve(kUtf8BomLen + stub.size());
            newRaw.append(kUtf8Bom, kUtf8BomLen);
            newRaw += stub;
        }
        std::string commitErr;
        const CommitResult cr = commitIfUnchanged(path, exists, raw, newRaw, exists, commitErr);
        if (cr == CommitResult::Success) {
            if (appended) *appended = true;
            return true;
        }
        if (cr == CommitResult::Error) {
            err = u8"写入文件失败：" + path + u8"（" + commitErr + u8"）";
            return false;
        }
        if (!commitErr.empty()) lastCommitErr = commitErr;
        std::this_thread::sleep_for(std::chrono::milliseconds(kRetryDelayMs));
    }
    err = u8"并发修改冲突，追加回调函数桩失败：" + path;
    if (!lastCommitErr.empty()) err += u8"（" + lastCommitErr + u8"）";
    return false;
}

DeleteStubResult deleteDefaultStubIfUnused(const std::string& path, const std::string& handler) {
    DeleteStubResult result;
    std::lock_guard<std::mutex> lock(g_writeMutex);
    if (!isValidCIdentifier(handler)) {
        result.error = true;
        result.reason = u8"回调函数名不是合法的 C 标识符：" + handler;
        return result;
    }
    std::string lastCommitErr;
    for (int attempt = 0; attempt < kMaxWriteAttempts; ++attempt) {
        std::string raw;
        bool exists = false;
        std::string readErr;
        if (!readRawFile(path, raw, exists, readErr)) {
            result.error = true;
            result.reason = u8"读取文件失败：" + path + u8"（" + readErr + u8"）";
            return result;
        }
        if (!exists) {
            result.found = false;
            result.deleted = false;
            result.reason = u8"源文件不存在：" + path;
            return result;
        }
        DecodedSource decoded;
        std::string decErr;
        if (!decodeSourceBytes(raw, true, decoded, decErr)) {
            result.error = true;
            result.reason = decErr + u8"：" + path;
            return result;
        }
        const std::string& text = decoded.doc.text;
        std::vector<SourceFunction> matches;
        for (const auto& fn : listFunctions(text)) {
            if (fn.name == handler) matches.push_back(fn);
        }
        if (matches.empty()) {
            result.found = false;
            result.deleted = false;
            result.reason = u8"未找到函数定义，无需删除：" + handler;
            return result;
        }
        if (matches.size() > 1) {
            result.found = true;
            result.deleted = false;
            result.reason = u8"存在多个同名函数定义，无法确认删除目标：" + handler;
            return result;
        }
        const SourceFunction& fn = matches.front();
        result.found = true;
        std::string eventReason;
        std::string tooltipReason;
        const bool isEvent = matchEventSignature(fn, eventReason);
        const bool isTooltip = !isEvent && matchTooltipSignature(fn, tooltipReason);
        if (!isEvent && !isTooltip) {
            result.deleted = false;
            result.reason = u8"函数签名不是合法回调签名，保留源码：" + handler + u8"（" + eventReason + u8"）";
            return result;
        }
        const std::string body = (fn.bodyEnd > fn.bodyStart)
            ? text.substr(fn.bodyStart, fn.bodyEnd - fn.bodyStart) : std::string();
        const bool blank = isWhitespaceOnly(body);
        bool defaultBody = false;
        if (!blank) {
            const CallbackKind kind = isEvent ? CallbackKind::Event : CallbackKind::Tooltip;
            defaultBody = normalizeBodyForCompare(body) ==
                          normalizeBodyForCompare(defaultBodyLines(handler, kind));
        }
        if (!blank && !defaultBody) {
            result.deleted = false;
            result.keptNonDefault = true;
            result.reason = u8"函数体包含用户代码、注释或已改写，保留源码：" + handler;
            return result;
        }

        std::size_t delStart = fn.defStart;
        std::size_t delEnd = fn.defEnd;
        // 删除范围包含签名所在行的前导缩进（仅空白时）
        {
            std::size_t lineBegin = 0;
            if (delStart > 0) {
                const std::size_t nl = text.rfind('\n', delStart - 1);
                lineBegin = (nl == std::string::npos) ? 0 : nl + 1;
            }
            bool onlyWs = true;
            for (std::size_t k = lineBegin; k < delStart; ++k) {
                if (text[k] != ' ' && text[k] != '\t') {
                    onlyWs = false;
                    break;
                }
            }
            if (onlyWs) delStart = lineBegin;
        }
        // 连同定义行尾空格/一个换行删除
        {
            std::size_t ws = delEnd;
            while (ws < text.size() && (text[ws] == ' ' || text[ws] == '\t')) ++ws;
            if (ws < text.size() && text[ws] == '\n') delEnd = ws + 1;
        }
        // 删除一个相邻空行分隔（优先前导空行，其次后继空行）
        bool removedBlank = false;
        if (delStart > 0 && text[delStart - 1] == '\n') {
            const std::size_t q = (delStart >= 2) ? text.rfind('\n', delStart - 2) : std::string::npos;
            const std::size_t lineBegin = (q == std::string::npos) ? 0 : q + 1;
            bool blankLine = true;
            for (std::size_t k = lineBegin; k + 1 < delStart; ++k) {
                if (text[k] != ' ' && text[k] != '\t') {
                    blankLine = false;
                    break;
                }
            }
            if (blankLine) {
                delStart = lineBegin;
                removedBlank = true;
            }
        }
        if (!removedBlank) {
            std::size_t k = delEnd;
            while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
            if (k < text.size() && text[k] == '\n') delEnd = k + 1;
        }

        std::string remaining = text.substr(0, delStart) + text.substr(delEnd);
        if (sourceContainsIdentifier(remaining, handler)) {
            result.deleted = false;
            result.keptReferenced = true;
            result.reason = u8"函数仍被其他源码内容引用，保留源码：" + handler;
            return result;
        }
        if (decoded.map.size() != text.size() + 1 || delEnd > text.size()) {
            result.error = true;
            result.reason = u8"内部偏移映射异常，取消删除：" + handler;
            return result;
        }
        const std::size_t rawStart = decoded.map[delStart];
        const std::size_t rawEnd = decoded.map[delEnd];
        std::string newRaw = raw.substr(0, rawStart) + raw.substr(rawEnd);
        std::string commitErr;
        const CommitResult cr = commitIfUnchanged(path, true, raw, newRaw, true, commitErr);
        if (cr == CommitResult::Success) {
            result.deleted = true;
            result.reason = u8"已删除未使用的默认函数桩：" + handler;
            return result;
        }
        if (cr == CommitResult::Error) {
            result.error = true;
            result.reason = u8"写入文件失败：" + path + u8"（" + commitErr + u8"）";
            return result;
        }
        if (!commitErr.empty()) lastCommitErr = commitErr;
        std::this_thread::sleep_for(std::chrono::milliseconds(kRetryDelayMs));
    }
    result.conflict = true;
    result.deleted = false;
    result.reason = u8"并发修改冲突，放弃删除函数：" + path;
    if (!lastCommitErr.empty()) result.reason += u8"（" + lastCommitErr + u8"）";
    return result;
}

bool sourceContainsIdentifier(const std::string& text, const std::string& identifier) {
    if (identifier.empty()) return false;
    std::size_t pos = 0;
    while ((pos = text.find(identifier, pos)) != std::string::npos) {
        const bool leftOk = (pos == 0) || !isAsciiWordChar(text[pos - 1]);
        const std::size_t end = pos + identifier.size();
        const bool rightOk = (end >= text.size()) || !isAsciiWordChar(text[end]);
        if (leftOk && rightOk) return true;
        ++pos;
    }
    return false;
}

} // namespace Designer
