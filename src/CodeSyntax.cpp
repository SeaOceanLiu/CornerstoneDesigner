// CodeSyntax.cpp
// CornerstoneDesigner - 阶段 3：C/C++ 与 JSON 词法高亮（设计 21 §8.3 / CR20261224001）
// 负责识别 C/C++ 的注释、字符串/字符字面量、预处理指令、关键字、类型、函数名与数字，
// 以及 JSON/JSONC 的键、字符串、数字、字面量、标点与注释；
// 输出 UTF-8 字节偏移区间，由 CodeEditor 以可加载样式定义提交给引擎 code-editor。

#include "Designer/CodeSyntax.h"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace Designer {
namespace CodeSyntax {

namespace {

bool isAsciiAlpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

bool isIdentStart(unsigned char c) {
    return isAsciiAlpha(c) || c == '_' || c >= 0x80;
}

bool isIdentChar(unsigned char c) {
    return isAsciiAlpha(c) || isAsciiDigit(c) || c == '_' || c >= 0x80;
}

bool inSorted(std::string_view key, const std::vector<std::string>& sorted) {
    std::size_t lo = 0, hi = sorted.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const std::string_view cur(sorted[mid]);
        if (cur < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < sorted.size() && sorted[lo] == key;
}

const std::vector<std::string>& keywordSet() {
    static const std::vector<std::string> set = [] {
        std::vector<std::string> v = {
            "alignas", "alignof", "asm", "break", "case", "catch", "class", "co_await",
            "co_return", "co_yield", "concept", "const", "const_cast", "consteval",
            "constexpr", "constinit", "continue", "decltype", "default", "delete", "do",
            "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false",
            "final", "for", "friend", "goto", "if", "inline", "mutable", "namespace",
            "new", "noexcept", "nullptr", "operator", "override", "private", "protected",
            "public", "register", "reinterpret_cast", "requires", "return", "sizeof",
            "static", "static_assert", "static_cast", "struct", "switch", "template",
            "this", "thread_local", "throw", "true", "try", "typedef", "typeid",
            "typename", "union", "using", "virtual", "volatile", "while",
            "__inline", "__inline__", "__forceinline", "__restrict", "__restrict__"
        };
        std::sort(v.begin(), v.end());
        return v;
    }();
    return set;
}

const std::vector<std::string>& typeSet() {
    static const std::vector<std::string> set = [] {
        std::vector<std::string> v = {
            "auto", "bool", "char", "char8_t", "char16_t", "char32_t", "double", "float",
            "int", "long", "short", "signed", "unsigned", "void", "wchar_t",
            "size_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t",
            "uint8_t", "uint16_t", "uint32_t", "uint64_t", "intptr_t", "uintptr_t",
            "ssize_t", "FILE", "string", "wstring", "string_view", "vector", "array",
            "deque", "list", "map", "unordered_map", "set", "unordered_set", "pair",
            "tuple", "optional", "variant", "shared_ptr", "unique_ptr", "weak_ptr",
            "function", "ostream", "istream", "stringstream", "ostringstream",
            "istringstream"
        };
        std::sort(v.begin(), v.end());
        return v;
    }();
    return set;
}

bool isTypeIntroKeyword(std::string_view s) {
    return s == "struct" || s == "class" || s == "union" || s == "enum" ||
           s == "typedef" || s == "using";
}

bool isTypeQualifierKeyword(std::string_view s) {
    return s == "const" || s == "constexpr" || s == "consteval" || s == "constinit" ||
           s == "volatile" || s == "static" || s == "extern" || s == "inline" ||
           s == "virtual" || s == "explicit" || s == "mutable" || s == "friend" ||
           s == "final" || s == "override" || s == "typename" || s == "register" ||
           s == "thread_local" || s == "__inline" || s == "__inline__" ||
           s == "__forceinline";
}

void addSpan(std::vector<HighlightSpan>& out, std::size_t start, std::size_t end,
             const char* style) {
    if (end <= start) return;
    if (!out.empty() && out.back().styleName == style &&
        out.back().end == static_cast<std::uint32_t>(start)) {
        out.back().end = static_cast<std::uint32_t>(end);
        return;
    }
    HighlightSpan s;
    s.start = static_cast<std::uint32_t>(start);
    s.end = static_cast<std::uint32_t>(end);
    s.styleName = style;
    out.push_back(std::move(s));
}

bool matchRawStringPrefix(const std::string& text, std::size_t i, std::size_t& prefixLen) {
    static const char* const kPrefixes[] = {"u8R\"", "uR\"", "UR\"", "LR\"", "R\""};
    for (const char* p : kPrefixes) {
        const std::size_t len = std::strlen(p);
        if (i + len <= text.size() && text.compare(i, len, p) == 0) {
            prefixLen = len;
            return true;
        }
    }
    return false;
}

bool scanRawString(const std::string& text, std::size_t i, std::size_t prefixLen,
                   std::size_t& outEnd) {
    const std::size_t n = text.size();
    const std::size_t delimStart = i + prefixLen;
    std::size_t open = delimStart;
    while (open < n && open - delimStart <= 16) {
        const unsigned char c = static_cast<unsigned char>(text[open]);
        if (c == '(') break;
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == ')' || c == '\\' ||
            c < 0x20) {
            return false;
        }
        ++open;
    }
    if (open >= n || text[open] != '(' || open - delimStart > 16) return false;
    std::string needle = ")";
    needle.append(text, delimStart, open - delimStart);
    needle.push_back('"');
    const std::size_t close = text.find(needle, open + 1);
    outEnd = (close == std::string::npos) ? n : close + needle.size();
    return true;
}

bool matchStringOrCharPrefix(const std::string& text, std::size_t i, char& quote,
                             std::size_t& quotePos) {
    const std::size_t n = text.size();
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '"' || c == '\'') {
        quote = static_cast<char>(c);
        quotePos = i;
        return true;
    }
    if (c == 'u' && i + 2 < n && text[i + 1] == '8' &&
        (text[i + 2] == '"' || text[i + 2] == '\'')) {
        quote = text[i + 2];
        quotePos = i + 2;
        return true;
    }
    if ((c == 'u' || c == 'U' || c == 'L') && i + 1 < n &&
        (text[i + 1] == '"' || text[i + 1] == '\'')) {
        quote = text[i + 1];
        quotePos = i + 1;
        return true;
    }
    return false;
}

}  // namespace

std::string CppStyleDefsJson(bool light) {
    if (light) {
        return R"JSON({"version":1,"name":"cpp-light","styles":{"comment":{"foreground":"#5C7699"},"preprocessor":{"foreground":"#8250DF"},"string":{"foreground":"#B45309"},"char":{"foreground":"#B45309"},"keyword":{"foreground":"#1D4ED8"},"type":{"foreground":"#0F766E"},"function":{"foreground":"#7C3AED"},"number":{"foreground":"#047857"}}})JSON";
    }
    return R"JSON({"version":1,"name":"cpp-dark","styles":{"comment":{"foreground":"#6A9955"},"preprocessor":{"foreground":"#C586C0"},"string":{"foreground":"#CE9178"},"char":{"foreground":"#CE9178"},"keyword":{"foreground":"#569CD6"},"type":{"foreground":"#4EC9B0"},"function":{"foreground":"#DCDCAA"},"number":{"foreground":"#B5CEA8"}}})JSON";
}

std::string JsonStyleDefsJson(bool light) {
    if (light) {
        return R"JSON({"version":1,"name":"json-light","styles":{"comment":{"foreground":"#5C7699"},"key":{"foreground":"#1D4ED8"},"string":{"foreground":"#B45309"},"number":{"foreground":"#047857"},"literal":{"foreground":"#7C3AED"},"punctuation":{"foreground":"#52627A"}}})JSON";
    }
    return R"JSON({"version":1,"name":"json-dark","styles":{"comment":{"foreground":"#6A9955"},"key":{"foreground":"#9CDCFE"},"string":{"foreground":"#CE9178"},"number":{"foreground":"#B5CEA8"},"literal":{"foreground":"#569CD6"},"punctuation":{"foreground":"#9AA7B8"}}})JSON";
}

std::string StyleDefsJson(Language language, bool light) {
    return language == Language::Json ? JsonStyleDefsJson(light) : CppStyleDefsJson(light);
}

Language LanguageForPath(const std::string& relPath) {
    const std::size_t slash = relPath.find_last_of("/\\");
    const std::size_t dot = relPath.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return Language::Cpp;
    std::string ext = relPath.substr(dot);
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (ext == ".json" || ext == ".jsonc" || ext == ".csd" || ext == ".cdproj") return Language::Json;
    return Language::Cpp;
}

std::vector<HighlightSpan> HighlightCpp(const std::string& text) {
    std::vector<HighlightSpan> out;
    const std::size_t n = text.size();
    if (n == 0) return out;
    out.reserve(n / 8 + 8);

    const auto& keywords = keywordSet();
    const auto& types = typeSet();
    bool atLineStart = true;
    bool expectTypeName = false;

    auto scanQuoted = [&](std::size_t start, char quote, std::size_t quotePos) -> std::size_t {
        std::size_t j = quotePos + 1;
        while (j < n) {
            const char ch = text[j];
            if (ch == '\\') {
                j += (j + 1 < n) ? 2 : 1;
                continue;
            }
            if (ch == quote) {
                ++j;
                break;
            }
            if (ch == '\n') break;
            ++j;
        }
        addSpan(out, start, j, quote == '\'' ? "char" : "string");
        return j;
    };

    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            atLineStart = true;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            ++i;
            continue;
        }

        // 预处理指令：行首（忽略前导空白）'#' 到逻辑行尾（支持反斜杠续行）。
        if (c == '#' && atLineStart) {
            std::size_t j = i;
            while (j < n) {
                if (text[j] == '\\') {
                    std::size_t k = j + 1;
                    if (k < n && text[k] == '\r') ++k;
                    if (k < n && text[k] == '\n') {
                        j = k + 1;
                        continue;
                    }
                }
                if (text[j] == '\n') break;
                ++j;
            }
            addSpan(out, i, j, "preprocessor");
            i = j;
            atLineStart = false;
            expectTypeName = false;
            continue;
        }

        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            std::size_t j = i + 2;
            while (j < n && text[j] != '\n') ++j;
            addSpan(out, i, j, "comment");
            i = j;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            std::size_t j = i + 2;
            bool hadNewline = false;
            while (j + 1 < n && !(text[j] == '*' && text[j + 1] == '/')) {
                if (text[j] == '\n') hadNewline = true;
                ++j;
            }
            const std::size_t end = (j + 1 < n) ? j + 2 : n;
            if (hadNewline) atLineStart = true;   // 跨行块注释后的行首仍可接预处理指令
            addSpan(out, i, end, "comment");
            i = end;
            continue;
        }

        atLineStart = false;

        // 原始字符串字面量（R"delim(...)delim"，含 u8/u/U/L 前缀）。
        std::size_t rawPrefixLen = 0;
        if (matchRawStringPrefix(text, i, rawPrefixLen)) {
            std::size_t end = n;
            if (scanRawString(text, i, rawPrefixLen, end)) {
                addSpan(out, i, end, "string");
                i = end;
                continue;
            }
        }

        // 普通字符串/字符字面量（含 u8/u/U/L 前缀）。
        {
            char quote = 0;
            std::size_t quotePos = 0;
            if (matchStringOrCharPrefix(text, i, quote, quotePos)) {
                i = scanQuoted(i, quote, quotePos);
                expectTypeName = false;
                continue;
            }
        }

        // 数字字面量（十进制/十六进制/二进制、浮点、分隔符、后缀）。
        if (isAsciiDigit(c) || (c == '.' && i + 1 < n && isAsciiDigit(text[i + 1]))) {
            std::size_t j = i;
            if (text[j] == '0' && j + 1 < n && (text[j + 1] == 'x' || text[j + 1] == 'X' ||
                                                 text[j + 1] == 'b' || text[j + 1] == 'B')) {
                j += 2;
                while (j < n && (isAsciiDigit(text[j]) || (text[j] >= 'a' && text[j] <= 'f') ||
                                 (text[j] >= 'A' && text[j] <= 'F') || text[j] == '\'')) {
                    ++j;
                }
            } else {
                bool seenDot = false;
                bool seenExp = false;
                while (j < n) {
                    const unsigned char d = static_cast<unsigned char>(text[j]);
                    if (isAsciiDigit(d) || d == '\'') {
                        ++j;
                    } else if (d == '.' && !seenDot) {
                        seenDot = true;
                        ++j;
                    } else if ((d == 'e' || d == 'E' || d == 'p' || d == 'P') && !seenExp) {
                        seenExp = true;
                        ++j;
                        if (j < n && (text[j] == '+' || text[j] == '-')) ++j;
                    } else {
                        break;
                    }
                }
            }
            while (j < n && (isIdentChar(static_cast<unsigned char>(text[j])) || text[j] == '\'')) ++j;
            addSpan(out, i, j, "number");
            i = j;
            expectTypeName = false;
            continue;
        }

        // 标识符：关键字 / 类型名 / 函数名（调用或定义后紧跟 '('）。
        if (isIdentStart(c)) {
            std::size_t j = i + 1;
            while (j < n && isIdentChar(static_cast<unsigned char>(text[j]))) ++j;
            const std::string_view word(text.data() + i, j - i);
            if (inSorted(word, keywords)) {
                addSpan(out, i, j, "keyword");
                if (isTypeIntroKeyword(word)) {
                    expectTypeName = true;
                } else if (!isTypeQualifierKeyword(word)) {
                    expectTypeName = false;
                }
            } else if (inSorted(word, types)) {
                addSpan(out, i, j, "type");
                expectTypeName = false;
            } else {
                std::size_t k = j;
                while (k < n && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r')) ++k;
                if (expectTypeName) {
                    // 跳过 struct/class/enum 等嵌套引导词后首个标识符作为类型名
                    addSpan(out, i, j, "type");
                    expectTypeName = false;
                } else if (k < n && text[k] == '(') {
                    addSpan(out, i, j, "function");
                }
            }
            i = j;
            continue;
        }

        if (c == ';' || c == '{' || c == '}' || c == '=' || c == ')' || c == ',') {
            expectTypeName = false;
        }
        ++i;
    }
    return out;
}

std::vector<HighlightSpan> HighlightJson(const std::string& text) {
    std::vector<HighlightSpan> out;
    const std::size_t n = text.size();
    if (n == 0) return out;
    out.reserve(n / 8 + 8);

    auto isDigit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            std::size_t j = i + 2;
            while (j < n && text[j] != '\n') ++j;
            addSpan(out, i, j, "comment");
            i = j;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            std::size_t j = i + 2;
            while (j + 1 < n && !(text[j] == '*' && text[j + 1] == '/')) ++j;
            const std::size_t end = (j + 1 < n) ? j + 2 : n;
            addSpan(out, i, end, "comment");
            i = end;
            continue;
        }
        if (c == '"') {
            std::size_t j = i + 1;
            bool closed = false;
            while (j < n) {
                const char ch = text[j];
                if (ch == '\\') {
                    j += (j + 1 < n) ? 2 : 1;
                    continue;
                }
                if (ch == '"') {
                    ++j;
                    closed = true;
                    break;
                }
                if (ch == '\n') break;
                ++j;
            }
            std::size_t k = j;
            while (k < n && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r' || text[k] == '\n')) ++k;
            const bool isKey = closed && k < n && text[k] == ':';
            addSpan(out, i, j, isKey ? "key" : "string");
            i = j;
            continue;
        }
        if (c == '-' || isDigit(c)) {
            if (c == '-' && !(i + 1 < n && isDigit(static_cast<unsigned char>(text[i + 1])))) {
                ++i;
                continue;
            }
            std::size_t j = i;
            if (text[j] == '-') ++j;
            while (j < n && isDigit(static_cast<unsigned char>(text[j]))) ++j;
            if (j < n && text[j] == '.') {
                ++j;
                while (j < n && isDigit(static_cast<unsigned char>(text[j]))) ++j;
            }
            if (j < n && (text[j] == 'e' || text[j] == 'E')) {
                ++j;
                if (j < n && (text[j] == '+' || text[j] == '-')) ++j;
                while (j < n && isDigit(static_cast<unsigned char>(text[j]))) ++j;
            }
            addSpan(out, i, j, "number");
            i = j;
            continue;
        }
        if (isAsciiAlpha(c)) {
            std::size_t j = i + 1;
            while (j < n && (isAsciiAlpha(static_cast<unsigned char>(text[j])) ||
                             isDigit(static_cast<unsigned char>(text[j])) || text[j] == '_')) {
                ++j;
            }
            const std::string_view word(text.data() + i, j - i);
            if (word == "true" || word == "false" || word == "null") {
                addSpan(out, i, j, "literal");
            }
            i = j;
            continue;
        }
        if (c == '{' || c == '}' || c == '[' || c == ']' || c == ':' || c == ',') {
            addSpan(out, i, i + 1, "punctuation");
            ++i;
            continue;
        }
        ++i;
    }
    return out;
}

std::vector<HighlightSpan> Highlight(Language language, const std::string& text) {
    return language == Language::Json ? HighlightJson(text) : HighlightCpp(text);
}

}  // namespace CodeSyntax
}  // namespace Designer
