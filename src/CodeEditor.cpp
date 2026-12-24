// CodeEditor.cpp
// CornerstoneDesigner
//
// 阶段 1/2 多文件代码编辑器实现（设计 21 §8）。
// TextArea 能力边界（引擎评审 Q4）：word-wrap=false / auto-scroll=false；无 undo/行号/高亮；
// setText 不触发 text-changed；只读由应用层拦截（引擎 read-only 的 Del 缺口由 text-changed 回滚兜底）；
// 跳转用 setSelection(off,off) + 逻辑行号（无换行时等价 getCursorLayoutLine）+ scroll-y。

#define NOMINMAX
#include "Designer/CodeEditor.h"

#include "Designer/DialogStyle.h"
#include "Event.h"
#include "PropertyNames.h"
#include "UICornerstone.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#undef CreateDialog   // 避免 Win32 宏（CreateDialogA/W）污染引擎 API 符号
#endif

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kTreeMaxNodes = 4000;
constexpr int kTreeMaxDepth = 12;

// 嵌入主界面工作区：中央工作区使用 TabControl（main_layout.json workspaceTabs），
// 索引 0 为画布页，其余为源码文件页（trailingControl 关闭按钮）；画布工具栏 anchorOffset top=40。
constexpr float kWorkspaceBarH = 40.0f;
constexpr float kStatusHeight = 24.0f;
constexpr int kEditorFontSize = 16;
constexpr int kEditorLineHeight = 22;

// 阶段 2 外部变更 / 保存冲突确认框布局
constexpr float kPromptDialogW = 580.0f;
constexpr float kPromptLabelX = 16.0f;
constexpr float kPromptLabelY = 16.0f;
constexpr float kPromptLabelW = 548.0f;
constexpr float kPromptLabelFontSize = 16.0f;
constexpr float kPromptButtonH = 30.0f;
constexpr float kExternalPromptDialogH = 280.0f;
constexpr float kExternalPromptLabelH = 198.0f;
constexpr float kExternalReloadBtnX = 154.0f;
constexpr float kExternalKeepBtnX = 296.0f;
constexpr float kExternalBtnY = 230.0f;
constexpr float kExternalReloadBtnW = 130.0f;
constexpr float kExternalKeepBtnW = 130.0f;
constexpr float kSaveConflictDialogH = 260.0f;
constexpr float kSaveConflictLabelH = 168.0f;
constexpr float kSaveConflictOverwriteBtnX = 110.0f;
constexpr float kSaveConflictReloadBtnX = 242.0f;
constexpr float kSaveConflictCancelBtnX = 374.0f;
constexpr float kSaveConflictBtnY = 206.0f;
constexpr float kSaveConflictOverwriteBtnW = 120.0f;
constexpr float kSaveConflictReloadBtnW = 120.0f;
constexpr float kSaveConflictCancelBtnW = 96.0f;
constexpr std::size_t kMaxFailureDetailCount = 3;

const UIColor kColPanel{0x25, 0x2B, 0x35, 0xFF};
const UIColor kColField{0x17, 0x1B, 0x22, 0xFF};
const UIColor kColTreeBg{0x1B, 0x1F, 0x27, 0xFF};
const UIColor kColPanelAlt{0x2D, 0x34, 0x40, 0xFF};
const UIColor kColLine{0x3C, 0x46, 0x55, 0xFF};
const UIColor kColText{0xDC, 0xE5, 0xF2, 0xFF};
const UIColor kColMuted{0x9A, 0xA7, 0xB8, 0xFF};
const UIColor kColAccent{0x3B, 0x73, 0xD1, 0xFF};
const UIColor kColSelected{0x2A, 0x4A, 0x7A, 0xFF};
const UIColor kColHover{0x2D, 0x34, 0x40, 0xFF};
const UIColor kColError{0xFF, 0x90, 0x90, 0xFF};

// 对话框文本按列宽预换行（Label 仅按 \n 分行、不自动换行）。
std::string WrapDialogText(const std::string& text, std::size_t width) {
    std::string out;
    std::size_t col = 0;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            out += '\n';
            col = 0;
            ++i;
            continue;
        }
        std::size_t len = 1;
        if ((c >> 5) == 0x6) len = 2;
        else if ((c >> 4) == 0xE) len = 3;
        else if ((c >> 3) == 0x1E) len = 4;
        if (col >= width) {
            out += '\n';
            col = 0;
        }
        out.append(text, i, len);
        i += len;
        ++col;
    }
    return out;
}

const char* const kNoFileStatus = u8"未打开文件 · 纯文本模式（阶段 1/2 无语法高亮/行号/撤销）";
const char* const kEditorPlaceholder = u8"从左侧文件树选择文件打开（支持 .c/.cpp/.h/.hpp）";

#ifdef _WIN32
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out((std::size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    out.resize((std::size_t)len - 1);
    return out;
}
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out((std::size_t)len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
    out.resize((std::size_t)len - 1);
    return out;
}
#else
std::wstring Utf8ToWide(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}
std::string WideToUtf8(const std::wstring& w) {
    return std::string(w.begin(), w.end());
}
#endif

fs::path PathFromUtf8(const std::string& s) {
    return fs::path(Utf8ToWide(s));
}

std::string PathToUtf8(const fs::path& p) {
    return WideToUtf8(p.wstring());
}

fs::path NormalizeAbsPath(const fs::path& p) {
    std::error_code ec;
    fs::path abs = p.is_absolute() ? p : fs::absolute(p, ec);
    if (ec) abs = p;
    fs::path norm = fs::weakly_canonical(abs, ec);
    if (ec) norm = abs.lexically_normal();
    return norm;
}

#ifdef _WIN32
// 超长路径统一 \\?\ 前缀（绝对且已规范化；UNC 走 \\?\UNC\）
std::wstring WideLongPath(const fs::path& abs) {
    std::wstring ws = abs.wstring();
    if (ws.rfind(L"\\\\?\\", 0) == 0) return ws;
    std::error_code ec;
    fs::path a = fs::absolute(abs, ec);
    if (ec) a = abs;
    a = a.lexically_normal();
    ws = a.wstring();
    for (auto& ch : ws) {
        if (ch == L'/') ch = L'\\';
    }
    if (ws.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + ws.substr(2);
    return L"\\\\?\\" + ws;
}
#endif

fs::path IoPath(const fs::path& abs) {
#ifdef _WIN32
    const std::wstring ws = abs.wstring();
    if (ws.size() > 240 && ws.rfind(L"\\\\?\\", 0) != 0) return fs::path(WideLongPath(abs));
#endif
    return abs;
}

bool WideEqualsNoCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'Z') ca = (wchar_t)(ca - L'A' + L'a');
        if (cb >= L'A' && cb <= L'Z') cb = (wchar_t)(cb - L'A' + L'a');
        if (ca != cb) return false;
    }
    return true;
}

// 取 candAbs 相对 rootAbs 的路径（'/' 分隔）；越界/含 .. 返回 false。
bool SplitUnderRoot(const fs::path& rootAbs, const fs::path& candAbs, bool allowRoot,
                    std::string& relOut) {
    relOut.clear();
    std::vector<fs::path> rootComps;
    std::vector<fs::path> candComps;
    for (const auto& c : rootAbs) {
        if (c.empty() || c == fs::path(".")) continue;
        rootComps.push_back(c);
    }
    for (const auto& c : candAbs) {
        if (c.empty() || c == fs::path(".")) continue;
        candComps.push_back(c);
    }
    if (candComps.size() < rootComps.size()) return false;
    if (candComps.size() == rootComps.size()) {
        if (!allowRoot) return false;
        for (std::size_t i = 0; i < rootComps.size(); ++i) {
            if (!WideEqualsNoCase(rootComps[i].wstring(), candComps[i].wstring())) return false;
        }
        relOut = ".";
        return true;
    }
    for (std::size_t i = 0; i < rootComps.size(); ++i) {
        if (!WideEqualsNoCase(rootComps[i].wstring(), candComps[i].wstring())) return false;
    }
    std::string rel;
    for (std::size_t i = rootComps.size(); i < candComps.size(); ++i) {
        const std::wstring w = candComps[i].wstring();
        if (w == L"." || w == L"..") return false;
        if (!rel.empty()) rel += "/";
        rel += WideToUtf8(w);
    }
    if (rel.empty()) return false;
    relOut = rel;
    return true;
}

bool Utf8ToWideChecked(const std::string& s, std::wstring& out);

bool ResolveUnderRoot(const fs::path& rootAbs, const std::string& input, bool allowRoot,
                      std::string& outRel, fs::path& outAbs, std::string& err) {
    outRel.clear();
    outAbs.clear();
    err.clear();
    if (input.empty()) {
        err = "路径为空";
        return false;
    }
    if (input.find('\0') != std::string::npos) {
        err = "路径包含非法字符";
        return false;
    }
    std::wstring checkedWide;
    if (!Utf8ToWideChecked(input, checkedWide)) {
        err = "路径不是有效的 UTF-8 编码";
        return false;
    }
    fs::path p = PathFromUtf8(input);
    fs::path cand = p.is_absolute() ? p : (rootAbs / p);
    fs::path norm = NormalizeAbsPath(cand);
    std::string rel;
    if (!SplitUnderRoot(rootAbs, norm, allowRoot, rel)) {
        err = "路径不在工程根目录内（禁止越界）：" + input;
        return false;
    }
    outRel = rel;
    outAbs = norm;
    return true;
}

bool SameRelKey(const std::string& a, const std::string& b) {
#ifdef _WIN32
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
#else
    return a == b;
#endif
}

std::string FileNameOf(const std::string& rel) {
    const std::size_t pos = rel.find_last_of("/\\");
    return pos == std::string::npos ? rel : rel.substr(pos + 1);
}

bool IsAllowedSourceExtName(const std::string& name) {
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot);
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return ext == ".c" || ext == ".cpp" || ext == ".h" || ext == ".hpp";
}

bool IsValidUtf8(const std::string& s) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    const std::size_t n = s.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = p[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        int len = 0;
        std::uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = (std::uint32_t)(c & 0x1F);
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = (std::uint32_t)(c & 0x0F);
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = (std::uint32_t)(c & 0x07);
        } else {
            return false;
        }
        if (i + (std::size_t)len > n) return false;
        for (int k = 1; k < len; ++k) {
            const unsigned char b = p[i + (std::size_t)k];
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (std::uint32_t)(b & 0x3F);
        }
        if (len == 2 && cp < 0x80) return false;
        if (len == 3 && cp < 0x800) return false;
        if (len == 4 && cp < 0x10000) return false;
        if (cp > 0x10FFFF) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += (std::size_t)len;
    }
    return true;
}

// UTF-8 → 宽字符（严格校验非法序列；空串合法返回 true）
bool Utf8ToWideChecked(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.empty()) return true;
#ifdef _WIN32
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return false;
    std::wstring tmp((std::size_t)len, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, tmp.data(), len) <= 0)
        return false;
    tmp.resize((std::size_t)len - 1);
    out = std::move(tmp);
    return true;
#else
    if (!IsValidUtf8(s)) return false;
    out.assign(s.begin(), s.end());
    return true;
#endif
}

// CRLF/CR → \n；stripBom=true 时剥离文件头 UTF-8 BOM。
std::string NormalizeNewlines(const std::string& in, bool stripBom) {
    std::size_t i = 0;
    if (stripBom && in.size() >= 3 &&
        (unsigned char)in[0] == 0xEF && (unsigned char)in[1] == 0xBB && (unsigned char)in[2] == 0xBF) {
        i = 3;
    }
    std::string out;
    out.reserve(in.size());
    while (i < in.size()) {
        const char c = in[i];
        if (c == '\r') {
            if (i + 1 < in.size() && in[i + 1] == '\n') ++i;
            out.push_back('\n');
        } else {
            out.push_back(c);
        }
        ++i;
    }
    return out;
}

int NormalizePrefixLen(const std::string& raw, int cursor) {
    if (cursor <= 0) return 0;
    if (cursor > (int)raw.size()) cursor = (int)raw.size();
    return (int)NormalizeNewlines(raw.substr(0, (std::size_t)cursor), true).size();
}

bool DecodeDocument(const std::string& bytes, std::string& textOut, bool& bomOut,
                    bool& crlfOut, bool& crOnlyOut, std::string& err) {
    bomOut = false;
    crlfOut = false;
    crOnlyOut = false;
    std::size_t start = 0;
    if (bytes.size() >= 3 &&
        (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF) {
        bomOut = true;
        start = 3;
    }
    std::string content = bytes.substr(start);
    if (content.find('\0') != std::string::npos) {
        err = "文件包含二进制内容（NUL），请使用外部编辑器打开";
        return false;
    }
    if (!IsValidUtf8(content)) {
        err = "文件不是有效的 UTF-8 编码，请使用外部编辑器打开或显式转码";
        return false;
    }
    std::size_t crlf = 0, cr = 0, lf = 0;
    for (std::size_t i = 0; i < content.size(); ++i) {
        if (content[i] == '\r') {
            if (i + 1 < content.size() && content[i + 1] == '\n') {
                ++crlf;
                ++i;
            } else {
                ++cr;
            }
        } else if (content[i] == '\n') {
            ++lf;
        }
    }
    if (crlf > 0 && crlf >= lf && crlf >= cr) {
        crlfOut = true;
    } else if (cr > 0 && cr > lf) {
        crOnlyOut = true;
    }
    textOut = NormalizeNewlines(content, false);
    return true;
}

std::string EncodeDocument(const std::string& text, bool bom, bool crlf, bool crOnly) {
    std::string out;
    if (bom) out.append("\xEF\xBB\xBF", 3);
    if (crOnly) {
        out.reserve(out.size() + text.size());
        for (char c : text) out.push_back(c == '\n' ? '\r' : c);
    } else if (crlf) {
        out.reserve(out.size() + text.size() + text.size() / 16);
        for (char c : text) {
            if (c == '\n') {
                out.push_back('\r');
                out.push_back('\n');
            } else {
                out.push_back(c);
            }
        }
    } else {
        out += text;
    }
    return out;
}

std::uint64_t Fnv1a64(const std::string& s) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= (std::uint64_t)c;
        h *= 1099511628211ULL;
    }
    return h;
}

bool IsIdentStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool IsIdentChar(char c) {
    return IsIdentStart(c) || (c >= '0' && c <= '9');
}

// 优先返回函数定义（后接 (...) {）中的符号位置；其次声明/调用；再退回任意词边界匹配。
int FindSymbolOffset(const std::string& text, const std::string& symbol) {
    if (symbol.empty()) return -1;
    std::vector<unsigned char> code(text.size(), 1);
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') {
                code[i] = 0;
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            code[i] = 0;
            code[i + 1] = 0;
            i += 2;
            while (i < text.size()) {
                if (text[i] == '*' && i + 1 < text.size() && text[i + 1] == '/') {
                    code[i] = 0;
                    code[i + 1] = 0;
                    i += 2;
                    break;
                }
                code[i] = 0;
                ++i;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            const char quote = c;
            code[i] = 0;
            ++i;
            while (i < text.size()) {
                code[i] = 0;
                if (text[i] == '\\' && i + 1 < text.size()) {
                    ++i;
                    code[i] = 0;
                    ++i;
                    continue;
                }
                if (text[i] == quote) {
                    ++i;
                    break;
                }
                if (text[i] == '\n') {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        ++i;
    }

    int bestDef = -1, bestCall = -1, bestAny = -1, bestRaw = -1;
    std::size_t pos = 0;
    while ((pos = text.find(symbol, pos)) != std::string::npos) {
        const std::size_t end = pos + symbol.size();
        const bool boundary = (pos == 0 || !IsIdentChar(text[pos - 1])) &&
                              (end >= text.size() || !IsIdentChar(text[end]));
        if (boundary) {
            if (bestRaw < 0) bestRaw = (int)pos;
            if (bestAny < 0 && pos < code.size() && code[pos] != 0) {
                std::size_t j = end;
                while (j < text.size() &&
                       (text[j] == ' ' || text[j] == '\t' || text[j] == '\n' || text[j] == '\r')) {
                    ++j;
                }
                if (j < text.size() && text[j] == '(') {
                    if (bestCall < 0) bestCall = (int)pos;
                    int depth = 0;
                    bool closed = false;
                    std::size_t after = j;
                    for (std::size_t k = j; k < text.size(); ++k) {
                        const char ch = text[k];
                        if (ch == '(') {
                            ++depth;
                        } else if (ch == ')') {
                            --depth;
                            if (depth == 0) {
                                closed = true;
                                after = k + 1;
                                break;
                            }
                        } else if (ch == ';' || ch == '{') {
                            break;
                        }
                    }
                    if (closed) {
                        std::size_t m = after;
                        while (m < text.size() &&
                               (text[m] == ' ' || text[m] == '\t' || text[m] == '\n' || text[m] == '\r')) {
                            ++m;
                        }
                        if (m < text.size() && text[m] == '{') {
                            bestDef = (int)pos;
                            break;
                        }
                    }
                }
                if (bestAny < 0) bestAny = (int)pos;
            }
        }
        pos = end;
    }
    if (bestDef >= 0) return bestDef;
    if (bestCall >= 0) return bestCall;
    if (bestAny >= 0) return bestAny;
    return bestRaw;
}

void LineColOf(const std::string& text, int offset, int& line, int& col) {
    if (offset < 0) offset = 0;
    if (offset > (int)text.size()) offset = (int)text.size();
    line = 1;
    col = 1;
    for (int i = 0; i < offset; ++i) {
        const unsigned char c = (unsigned char)text[(std::size_t)i];
        if (c == '\n') {
            ++line;
            col = 1;
        } else if ((c & 0xC0) != 0x80) {
            ++col;
        }
    }
}

#ifdef _WIN32
const unsigned char* SdlKeyboardState() {
    static const unsigned char* (*getState)(int*) = nullptr;
    static ULONGLONG lastAttempt = 0;
    if (!getState) {
        const ULONGLONG now = GetTickCount64();
        if (lastAttempt != 0 && now - lastAttempt < 2000) return nullptr;
        lastAttempt = now;
        HMODULE mod = GetModuleHandleW(L"SDL3.dll");
        if (!mod) mod = LoadLibraryW(L"SDL3.dll");
        if (mod) {
            getState = reinterpret_cast<const unsigned char* (*)(int*)>(
                GetProcAddress(mod, "SDL_GetKeyboardState"));
        }
    }
    if (!getState) return nullptr;
    int num = 0;
    return getState(&num);
}
#endif

}  // namespace

namespace Designer {

CodeEditor::CodeEditor() = default;

CodeEditor::~CodeEditor() {
    // 生命周期契约：ui 实例须晚于本对象销毁（或先 CloseProject 且 ui 仍存活）。
    // 若 ui 仍有效，隐藏确认框/编辑器页并解绑全部注册回调，避免引擎事件再进入已释放的 this。
    if (m_ui) {
        CloseConfirm();
        HidePromptDialogs();
        if (m_edit.IsValid()) m_edit.SetBool(PropertyNames::kVisible, false);
        if (m_status.IsValid()) m_status.SetBool(PropertyNames::kVisible, false);
        DetachCallbacks();
    }
    ResetUiHandles();
    ClearProjectData();
}

bool CodeEditor::AttachMainUi(UICornerstone::UICornerstone* ui, std::string& err) {
    err.clear();
    if (!ui) {
        err = "UI 实例为空";
        return false;
    }
    if (m_ui != nullptr && m_ui != ui) {
        ReleaseUiForSwitch();
    } else if (m_ui == ui && m_uiReady) {
        AttachCallbacks();
        return true;
    }
    m_ui = ui;
    if (!EnsureUi()) {
        DetachCallbacks();
        ResetUiHandles();
        m_ui = nullptr;
        err = "无法挂载代码编辑器工作区（缺少主界面控件 workspaceTabs/tvProject/canvasArea 或控件创建失败）";
        return false;
    }
    return true;
}

void CodeEditor::SetPageChangedNotify(std::function<void(bool)> pageChangedNotify) {
    m_pageChangedNotify = std::move(pageChangedNotify);
}

// ───────────────────────── 工程生命周期 / 窗口 ─────────────────────────

bool CodeEditor::Open(UICornerstone::UICornerstone* ui, const std::string& projectRoot,
                      const std::vector<std::string>& sourceRoots, std::string& err, bool activate) {
    err.clear();
    if (!ui) {
        err = "UI 实例为空";
        return false;
    }
    if (projectRoot.empty()) {
        err = "工程根目录为空";
        return false;
    }
    std::wstring rootWide;
    if (!Utf8ToWideChecked(projectRoot, rootWide)) {
        err = "工程根目录路径不是有效的 UTF-8 编码：" + projectRoot;
        return false;
    }
    const fs::path rootAbs = NormalizeAbsPath(PathFromUtf8(projectRoot));
    std::error_code ec;
    if (!fs::is_directory(IoPath(rootAbs), ec) || ec) {
        err = "工程根目录不存在或不是目录：" + projectRoot;
        return false;
    }
    std::vector<std::string> roots;
    auto addRoot = [&](const std::string& input, bool explicitRoot) -> bool {
        if (input.empty()) return true;
        std::string rel;
        fs::path abs;
        std::string rerr;
        if (!ResolveUnderRoot(rootAbs, input, true, rel, abs, rerr)) {
            if (explicitRoot) {
                err = "源码根目录非法：" + rerr;
                return false;
            }
            return true;
        }
        // 保存校验通过的源码根（即使当前目录尚不存在；RefreshTree 时按存在性跳过/动态出现）
        for (const auto& existing : roots) {
            if (SameRelKey(existing, rel)) return true;
        }
        roots.push_back(rel);
        return true;
    };
    for (const auto& sr : sourceRoots) {
        if (!addRoot(sr, true)) return false;
    }
    addRoot("include", false);

    if (m_ui != nullptr && m_ui != ui) {
        ReleaseUiForSwitch();
    } else if (m_ui == ui) {
        CloseProject();
    }
    m_ui = ui;
    m_rootAbs = PathToUtf8(rootAbs);
    m_sourceRoots = roots;
    m_projectOpened = true;
    if (!EnsureUi()) {
        m_projectOpened = false;
        if (m_edit.IsValid()) m_edit.SetBool(PropertyNames::kVisible, false);
        if (m_status.IsValid()) m_status.SetBool(PropertyNames::kVisible, false);
        DetachCallbacks();
        ResetUiHandles();
        err = "无法创建代码编辑器界面（UI 实例无效或缺少工作区/工程树/控件创建失败）";
        return false;
    }
    m_collapsedDirs.clear();
    m_statusNote.clear();
    m_statusNoteError = false;
    m_lastStatusCursor = -1;
    m_prevSaveCombo = false;
    RefreshTree();
    RefreshAll();
    if (activate) {
        Show();
    } else {
        m_pageActive = false;
        ApplyPageVisibility();
        RefreshTabs();
    }
    NotifyDirty();
    return true;
}

void CodeEditor::CloseProject() {
    const bool wasActive = IsOpen();
    if (m_uiReady) {
        CloseConfirm();
        HidePromptDialogs();
    }
    SaveActiveCursor();
    // 关闭工程即解绑所有指向 this 的回调（主界面控件保留供再次 Open/EnsureUi 复用并重新绑定）
    DetachCallbacks();
    ClearProjectData();
    if (m_uiReady && m_ui) {
        if (m_tree.IsValid()) {
            m_syncingTree = true;
            m_ui->TreeViewClearItems(m_tree);
            m_syncingTree = false;
        }
        if (m_edit.IsValid()) {
            m_updatingUi = true;
            m_edit.SetString(PropertyNames::kPlaceholder, kEditorPlaceholder);
            ApplyTextToEditor(std::string());
            m_edit.SetBool(PropertyNames::kReadOnly, true);
            m_edit.SetInt(PropertyNames::kScrollX, 0);
            m_edit.SetInt(PropertyNames::kScrollY, 0);
            m_updatingUi = false;
        }
    }
    m_prevSaveCombo = false;
    m_lastStatusCursor = -1;
    ApplyPageVisibility();
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
    if (wasActive && m_pageChangedNotify) m_pageChangedNotify(false);
}

void CodeEditor::ReleaseUiForSwitch() {
    // 切换到不同 UI 实例前：先在旧实例切回画布/隐藏确认框并解绑全部回调，再丢弃句柄与工程数据。
    CloseConfirm();
    HidePromptDialogs();
    if (m_edit.IsValid()) m_edit.SetBool(PropertyNames::kVisible, false);
    if (m_status.IsValid()) m_status.SetBool(PropertyNames::kVisible, false);
    DetachCallbacks();
    ResetUiHandles();
    ClearProjectData();
    NotifyDirty();
    m_ui = nullptr;
}

void CodeEditor::ApplyPageVisibility() {
    const bool active = IsOpen();
    if (m_edit.IsValid()) m_edit.SetBool(PropertyNames::kVisible, active);
    if (m_status.IsValid()) m_status.SetBool(PropertyNames::kVisible, active);
}

void CodeEditor::Show() {
    if (!m_projectOpened || !m_uiReady) return;
    const int active = ActiveIndex();
    if (active < 0) {
        // 没有文件页签时没有可展示的编辑页（保留画布页）
        m_pageActive = false;
        ApplyPageVisibility();
        RefreshTabs();
        return;
    }
    const bool wasActive = m_pageActive;
    m_pageActive = true;
    ApplyPageVisibility();
    Layout();
    RefreshTabs();
    if (!wasActive && m_pageChangedNotify) m_pageChangedNotify(true);
    // 隐藏期间累积的保存冲突/外部变更在再次显示后展示
    UpdatePromptDialogs();
}

void CodeEditor::Hide() {
    if (m_uiReady && m_ui && m_edit.IsValid() && IsOpen()) SaveActiveCursor();
    if (m_uiReady) CloseConfirm();
    // 切回画布页时隐藏提示框，但保留冲突状态与待处理外部变更供 Show 后恢复
    HidePromptDialogs();
    const bool wasActive = m_pageActive;
    m_pageActive = false;
    ApplyPageVisibility();
    RefreshTabs();
    m_prevSaveCombo = false;
    if (wasActive && m_pageChangedNotify) m_pageChangedNotify(false);
}

bool CodeEditor::IsOpen() const {
    return m_uiReady && m_projectOpened && m_pageActive;
}

void CodeEditor::ResetUiHandles() {
    m_canvasArea = Control();
    m_workspaceTabs = Control();
    m_tree = Control();
    m_edit = Control();
    m_status = Control();
    m_tabCloseButtons.clear();
    m_syncedTabTitles.clear();
    m_syncedTabCloseRels.clear();
    m_syncedTabCount = 0;
    m_syncingWorkspaceTab = false;
    m_confirmDlg = Control();
    m_confirmLabel = Control();
    m_confirmSaveBtn = Control();
    m_confirmDiscardBtn = Control();
    m_confirmCancelBtn = Control();
    m_confirmRel.clear();
    m_confirmCloseWindow = false;
    m_confirmSuppressedByConflict = false;
    m_externalDlg = Control();
    m_externalLabel = Control();
    m_externalReloadBtn = Control();
    m_externalKeepBtn = Control();
    m_saveConflictDlg = Control();
    m_saveConflictLabel = Control();
    m_saveConflictOverwriteBtn = Control();
    m_saveConflictReloadBtn = Control();
    m_saveConflictCancelBtn = Control();
    m_externalPromptDirty = false;
    ClearSaveConflictState();
    m_uiReady = false;
    m_callbacksBound = false;
}

void CodeEditor::ClearProjectData() {
    m_tabs.clear();
    m_activeRel.clear();
    m_rootAbs.clear();
    m_sourceRoots.clear();
    m_readOnlyPaths.clear();
    m_collapsedDirs.clear();
    m_statusNote.clear();
    m_statusNoteError = false;
    m_confirmRel.clear();
    m_confirmCloseWindow = false;
    m_confirmSuppressedByConflict = false;
    m_pendingExternal.clear();
    m_externalPromptDirty = false;
    ClearSaveConflictState();
    m_projectOpened = false;
    m_pageActive = false;
    m_lastRootW = 0.0f;
    m_lastRootH = 0.0f;
}

// ───────────────────────── UI 构建 / 布局 ─────────────────────────

bool CodeEditor::EnsureUi() {
    if (!m_ui) return false;
    if (m_uiReady && m_tree.IsValid() && m_edit.IsValid() && m_workspaceTabs.IsValid()) {
        AttachCallbacks();
        return true;
    }

    ResetUiHandles();
    m_canvasArea = m_ui->FindControl("canvasArea");
    m_workspaceTabs = m_ui->FindControl("workspaceTabs");
    m_tree = m_ui->FindControl("tvProject");
    if (!m_canvasArea.IsValid() || !m_workspaceTabs.IsValid() || !m_tree.IsValid()) {
        ResetUiHandles();
        return false;
    }

    m_edit = m_ui->CreateTextArea(0.0f, 0.0f, 800.0f, 500.0f);
    m_status = m_ui->CreateLabel("", 16.0f, 0.0f, 0.0f, 600.0f, kStatusHeight);
    DialogStyle::styleLabel(m_status);
    DialogStyle::styleInput(m_tree);

    if (!m_edit.IsValid() || !m_status.IsValid()) {
        ResetUiHandles();
        return false;
    }

    m_canvasArea.AddChild(m_edit);
    m_canvasArea.AddChild(m_status);
    m_status.SetColor(PropertyNames::kText, kColMuted);

    m_tree.SetColor(PropertyNames::kBackground, kColTreeBg);
    m_tree.SetColor(PropertyNames::kText, kColText);
    m_tree.SetColor(PropertyNames::kBorder, kColLine);
    m_tree.SetColor(PropertyNames::kTreeHover, kColHover);
    m_tree.SetColor(PropertyNames::kTreeSelected, kColSelected);

    m_edit.SetString(PropertyNames::kFont, PropertyNames::kFontMapleMonoNFCNRegular);
    m_edit.SetInt(PropertyNames::kFontSize, kEditorFontSize);
    m_edit.SetInt(PropertyNames::kLineHeight, kEditorLineHeight);
    m_edit.SetBool(PropertyNames::kWordWrap, false);
    m_edit.SetBool(PropertyNames::kAutoScroll, false);
    m_edit.SetFloat(PropertyNames::kScrollbarThickness, 12.0f);
    m_edit.SetContentPadding(8.0f, 6.0f, 8.0f, 6.0f);
    m_edit.SetColor(PropertyNames::kBackground, kColField);
    m_edit.SetColor(PropertyNames::kText, kColText);
    m_edit.SetColor(PropertyNames::kBorder, kColLine);
    m_edit.SetBool(PropertyNames::kBorderVisible, true);
    m_edit.SetString(PropertyNames::kPlaceholder, kEditorPlaceholder);
    m_edit.SetBool(PropertyNames::kReadOnly, true);

    m_uiReady = true;
    m_pageActive = false;
    m_syncedTabCount = 1;   // 主布局预置索引 0“画布”页签
    m_syncedTabTitles.assign(1, u8"画布");
    m_syncedTabCloseRels.assign(1, std::string());
    AttachCallbacks();
    ApplyPageVisibility();
    RefreshTabs();
    Layout();
    return true;
}

void CodeEditor::AttachCallbacks() {
    if (m_callbacksBound || !m_ui) return;
    if (m_workspaceTabs.IsValid()) {
        m_workspaceTabs.SetCallback(PropertyNames::kEventTabChanged, [this](const Event& e) {
            OnWorkspaceTabChanged(e.GetTabChangedIndex());
        });
    }
    if (m_edit.IsValid()) {
        m_edit.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
            OnTextChanged(e.GetTextChanged());
        });
    }
    if (m_tree.IsValid()) {
        m_tree.SetCallback(PropertyNames::kEventSelect, [this](const Event& e) {
            OnTreeSelect(e.GetNodeId());
        });
        m_tree.SetCallback(PropertyNames::kEventExpand, [this](const Event& e) {
            OnTreeFolderState(e.GetNodeId(), true);
        });
        m_tree.SetCallback(PropertyNames::kEventCollapse, [this](const Event& e) {
            OnTreeFolderState(e.GetNodeId(), false);
        });
    }
    for (auto& kv : m_tabCloseButtons) {
        if (!kv.second.IsValid()) continue;
        const std::string rel = kv.first;
        kv.second.SetCallback(PropertyNames::kEventClick, [this, rel](const Event&) {
            RequestCloseTab(rel);
        });
    }
    if (m_confirmSaveBtn.IsValid()) {
        m_confirmSaveBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmSave(); });
    }
    if (m_confirmDiscardBtn.IsValid()) {
        m_confirmDiscardBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmDiscard(); });
    }
    if (m_confirmCancelBtn.IsValid()) {
        m_confirmCancelBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmCancel(); });
    }
    if (m_confirmDlg.IsValid()) {
        m_confirmDlg.SetCallback(PropertyNames::kEventClose, [this](const Event&) {
            // 保存冲突期间临时隐藏关闭确认框：保留状态，冲突结束后恢复
            if (m_confirmSuppressedByConflict) return;
            m_confirmRel.clear();
            m_confirmCloseWindow = false;
        });
    }
    if (m_externalReloadBtn.IsValid()) {
        m_externalReloadBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            ResolveExternalReloadAll();
        });
    }
    if (m_externalKeepBtn.IsValid()) {
        m_externalKeepBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            ResolveExternalKeepAll();
        });
    }
    if (m_saveConflictOverwriteBtn.IsValid()) {
        m_saveConflictOverwriteBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            std::string e;
            ConfirmOverwriteSave(e);
        });
    }
    if (m_saveConflictReloadBtn.IsValid()) {
        m_saveConflictReloadBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            std::string e;
            ConfirmReloadConflict(e);
        });
    }
    if (m_saveConflictCancelBtn.IsValid()) {
        m_saveConflictCancelBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            CancelSaveConflict();
        });
    }
    m_callbacksBound = true;
}

void CodeEditor::DetachCallbacks() {
    if (!m_callbacksBound) return;
    const Control::EventCallback none;
    if (m_workspaceTabs.IsValid()) m_workspaceTabs.SetCallback(PropertyNames::kEventTabChanged, none);
    if (m_edit.IsValid()) m_edit.SetCallback(PropertyNames::kEventTextChanged, none);
    if (m_tree.IsValid()) {
        m_tree.SetCallback(PropertyNames::kEventSelect, none);
        m_tree.SetCallback(PropertyNames::kEventExpand, none);
        m_tree.SetCallback(PropertyNames::kEventCollapse, none);
    }
    for (auto& kv : m_tabCloseButtons) {
        if (kv.second.IsValid()) kv.second.SetCallback(PropertyNames::kEventClick, none);
    }
    if (m_confirmSaveBtn.IsValid()) m_confirmSaveBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_confirmDiscardBtn.IsValid()) m_confirmDiscardBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_confirmCancelBtn.IsValid()) m_confirmCancelBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_confirmDlg.IsValid()) m_confirmDlg.SetCallback(PropertyNames::kEventClose, none);
    if (m_externalReloadBtn.IsValid()) m_externalReloadBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_externalKeepBtn.IsValid()) m_externalKeepBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_saveConflictOverwriteBtn.IsValid()) m_saveConflictOverwriteBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_saveConflictReloadBtn.IsValid()) m_saveConflictReloadBtn.SetCallback(PropertyNames::kEventClick, none);
    if (m_saveConflictCancelBtn.IsValid()) m_saveConflictCancelBtn.SetCallback(PropertyNames::kEventClick, none);
    m_callbacksBound = false;
}

Control CodeEditor::EnsureCloseButton(const std::string& rel) {
    if (!m_ui) return Control();
    for (auto& kv : m_tabCloseButtons) {
        if (SameRelKey(kv.first, rel)) return kv.second;
    }
    Control b = m_ui->CreateButton(u8"×", 0.0f, 0.0f, 18.0f, 18.0f);
    if (!b.IsValid()) return Control();
    // 工厂默认挂到 bench 根；作为 TabControl trailingControl 前先摘除，避免 bench
    // 双挂载/残留（实例 detached 池保活，可随关系变化再挂槽）。
    Control root = m_ui->Root();
    if (root.IsValid()) m_ui->RemoveChild(root, b);
    DialogStyle::styleButton(b, 14);
    b.SetBool(PropertyNames::kBorderVisible, false);
    b.SetFloat(PropertyNames::kCornerRadius, 4.0f);
    b.SetBool(PropertyNames::kVisible, true);
    if (m_callbacksBound) {
        b.SetCallback(PropertyNames::kEventClick, [this, rel](const Event&) {
            RequestCloseTab(rel);
        });
    }
    m_tabCloseButtons.push_back({ rel, b });
    return b;
}

void CodeEditor::OnWorkspaceTabChanged(int index) {
    if (m_syncingWorkspaceTab || !m_uiReady) return;
    if (index <= 0) {
        if (m_pageActive) Hide();
        else RefreshTabs();
        return;
    }
    const int fileIdx = index - 1;
    if (fileIdx < 0 || fileIdx >= (int)m_tabs.size()) {
        RefreshTabs();
        return;
    }
    const std::string rel = m_tabs[(std::size_t)fileIdx].rel;
    if (!SetActive(rel)) {
        RefreshTabs();
        return;
    }
    Show();
}

void CodeEditor::Layout() {
    if (!m_uiReady || !m_ui || !m_canvasArea.IsValid()) return;
    const UIRect area = m_canvasArea.GetRect();
    const float W = std::max(200.0f, area.w);
    const float H = std::max(120.0f, area.h);
    m_lastRootW = W;
    m_lastRootH = H;

    // 编辑页无独立工具栏：TabControl 标签带下方直接为编辑区 + 底部状态行。
    const float editY = kWorkspaceBarH + 6.0f;
    const float statusY = std::max(editY + 48.0f, H - kStatusHeight - 4.0f);
    const float editBottom = statusY - 6.0f;
    const float editH = std::max(40.0f, editBottom - editY);
    if (m_edit.IsValid())
        m_edit.SetRect(8.0f, editY, std::max(80.0f, W - 16.0f), editH);
    if (m_status.IsValid())
        m_status.SetRect(12.0f, statusY, std::max(40.0f, W - 24.0f), kStatusHeight);
}

void CodeEditor::Drag(float x, float y, bool down) {
    // 嵌入主界面工作区后不再支持独立窗口拖动（保留空入口兼容 App 调用）。
    (void)x;
    (void)y;
    (void)down;
}

// ───────────────────────── 文件树 ─────────────────────────

void CodeEditor::RefreshTree() {
    if (!m_ui || !m_tree.IsValid()) return;
    struct SyncGuard {
        bool& flag;
        ~SyncGuard() { flag = false; }
    } guard{ m_syncingTree };
    m_syncingTree = true;
    try {
        m_ui->TreeViewClearItems(m_tree);
        std::size_t nodeCount = 0;
        const fs::path rootAbs = PathFromUtf8(m_rootAbs);
        for (const auto& rootRel : m_sourceRoots) {
            if (nodeCount >= kTreeMaxNodes) break;
            const fs::path dirAbs = (rootRel == ".") ? rootAbs : (rootAbs / PathFromUtf8(rootRel));
            std::error_code ec;
            if (!fs::is_directory(IoPath(dirAbs), ec) || ec) continue;
            const std::string nodeId = "dir:" + rootRel;
            std::string label = (rootRel == ".") ? PathToUtf8(rootAbs.filename()) : rootRel;
            if (label.empty()) label = ".";
            const bool expanded = m_collapsedDirs.count(rootRel) == 0;
            if (m_ui->TreeViewAddNode(m_tree, "", nodeId, label, expanded)) {
                ++nodeCount;
                BuildTreeChildren(rootRel, nodeId, 1, nodeCount);
            }
        }
    } catch (...) {
        // 文件系统/内存异常不得穿过引擎事件回调；由 SyncGuard 复位 m_syncingTree
    }
}

void CodeEditor::BuildTreeChildren(const std::string& relDir, const std::string& parentNodeId,
                                   int depth, std::size_t& nodeCount) {
    if (!m_ui || !m_tree.IsValid() || depth > kTreeMaxDepth || nodeCount >= kTreeMaxNodes) return;
    const fs::path rootAbs = PathFromUtf8(m_rootAbs);
    const fs::path dirAbs = (relDir == ".") ? rootAbs : (rootAbs / PathFromUtf8(relDir));
    std::error_code ec;
    fs::directory_iterator it(IoPath(dirAbs), fs::directory_options::skip_permission_denied, ec);
    if (ec) return;
    struct Entry {
        std::string name;
        bool dir = false;
        bool file = false;
    };
    std::vector<Entry> entries;
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        if (nodeCount + entries.size() >= kTreeMaxNodes) break;
        const fs::directory_entry& de = *it;
        std::error_code sec;
        const fs::file_status st = de.symlink_status(sec);
        if (sec || fs::is_symlink(st)) continue;   // 不跟随符号链接，防越界/环
        const std::string name = PathToUtf8(fs::path(de.path().filename()));
        if (name.empty()) continue;
        if (fs::is_directory(st)) {
            entries.push_back(Entry{name, true, false});
        } else if (fs::is_regular_file(st) && IsAllowedSourceExtName(name)) {
            entries.push_back(Entry{name, false, true});
        }
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.dir != b.dir) return a.dir > b.dir;   // 目录在前
        std::string la = a.name, lb = b.name;
        for (char& c : la) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        for (char& c : lb) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return la < lb;
    });
    for (const auto& en : entries) {
        if (nodeCount >= kTreeMaxNodes) break;
        const std::string childRel = (relDir == "." || relDir.empty()) ? en.name : (relDir + "/" + en.name);
        if (en.dir) {
            const std::string nodeId = "dir:" + childRel;
            const bool expanded = m_collapsedDirs.count(childRel) == 0;
            if (m_ui->TreeViewAddNode(m_tree, parentNodeId, nodeId, en.name, expanded)) {
                ++nodeCount;
                BuildTreeChildren(childRel, nodeId, depth + 1, nodeCount);
            }
        } else if (en.file) {
            const std::string nodeId = "file:" + childRel;
            if (m_ui->TreeViewAddNode(m_tree, parentNodeId, nodeId, en.name, false)) {
                ++nodeCount;
            }
        }
    }
}

bool CodeEditor::RefreshFileTree() {
    if (!m_projectOpened || !m_uiReady || !m_tree.IsValid()) return false;
    RefreshTree();
    return true;
}

void CodeEditor::OnTreeSelect(const std::string& nodeId) {
    if (m_syncingTree) return;
    if (nodeId.rfind("file:", 0) == 0) {
        const std::string rel = nodeId.substr(5);
        std::string err;
        if (!OpenFile(rel, "", err)) {
            SetStatusNote(err.empty() ? (u8"无法打开文件：" + rel) : err, true);
        } else {
            Show();   // 左侧工程树点选文件 → 在工作区激活编辑页
        }
    }
    // 目录选择不修改 m_collapsedDirs：展开/折叠状态仅由 TreeView expand/collapse 回调维护，
    // 避免选中折叠目录后状态与树实际展开态不一致。
}

void CodeEditor::OnTreeFolderState(const std::string& nodeId, bool expanded) {
    if (m_syncingTree) return;
    if (nodeId.rfind("dir:", 0) != 0) return;
    const std::string rel = nodeId.substr(4);
    if (expanded) m_collapsedDirs.erase(rel);
    else m_collapsedDirs.insert(rel);
}

// ───────────────────────── 标签 / 编辑区 / 状态栏 ─────────────────────────

int CodeEditor::ActiveIndex() const {
    if (m_activeRel.empty()) return -1;
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (SameRelKey(m_tabs[i].rel, m_activeRel)) return (int)i;
    }
    return -1;
}

int CodeEditor::FindTab(const std::string& relOrAbs) const {
    if (!m_projectOpened || m_rootAbs.empty()) return -1;
    std::string rel, abs, err;
    if (!NormalizePath(relOrAbs, true, rel, abs, err)) return -1;
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (SameRelKey(m_tabs[i].rel, rel)) return (int)i;
    }
    return -1;
}

bool CodeEditor::NormalizePath(const std::string& relOrAbs, bool requireSourceExt,
                               std::string& outRel, std::string& outAbs, std::string& err) const {
    if (!m_projectOpened || m_rootAbs.empty()) {
        err = "尚未打开代码编辑器工程";
        return false;
    }
    const fs::path rootAbs = PathFromUtf8(m_rootAbs);
    fs::path abs;
    std::string rel;
    if (!ResolveUnderRoot(rootAbs, relOrAbs, false, rel, abs, err)) return false;
    if (requireSourceExt && !IsAllowedSourceExtName(FileNameOf(rel))) {
        err = "仅支持工程内 .c/.cpp/.h/.hpp 文件：" + relOrAbs;
        return false;
    }
    outRel = rel;
    outAbs = PathToUtf8(abs);
    return true;
}

bool CodeEditor::IsReadOnlyRel(const std::string& rel) const {
    for (const auto& p : m_readOnlyPaths) {
        if (SameRelKey(p, rel)) return true;
    }
    return false;
}

void CodeEditor::SaveActiveCursor() {
    if (!m_uiReady || !m_ui || !m_edit.IsValid()) return;
    const int idx = ActiveIndex();
    if (idx < 0) return;
    Buffer& b = m_tabs[(std::size_t)idx];
    const int cur = m_ui->EditBoxGetCursorPosition(m_edit);
    if (cur >= 0) b.cursor = std::clamp(cur, 0, (int)b.text.size());
    b.scrollX = m_edit.GetInt(PropertyNames::kScrollX);
    b.scrollY = m_edit.GetInt(PropertyNames::kScrollY);
}

void CodeEditor::ApplyTextToEditor(const std::string& text) {
    if (!m_edit.IsValid()) return;
    m_edit.SetString(PropertyNames::kTextContent, text);
    // TextArea 的 setText 隐藏了非虚 EditBox::setText：属性通道 SetString 只改文本，
    // 行缓存/滚动条要等下一帧 update 才重建；setWordWrap(false) 会立即 rebuildLines（恒 false）。
    m_edit.SetBool(PropertyNames::kWordWrap, false);
}

void CodeEditor::RefreshEditor() {
    if (!m_uiReady || !m_ui || !m_edit.IsValid()) return;
    const int idx = ActiveIndex();
    m_updatingUi = true;
    if (idx < 0) {
        m_edit.SetString(PropertyNames::kPlaceholder, kEditorPlaceholder);
        ApplyTextToEditor(std::string());
        m_edit.SetBool(PropertyNames::kReadOnly, true);
        m_edit.SetInt(PropertyNames::kScrollX, 0);
        m_edit.SetInt(PropertyNames::kScrollY, 0);
        m_lastStatusCursor = -1;
    } else {
        Buffer& b = m_tabs[(std::size_t)idx];
        m_edit.SetString(PropertyNames::kPlaceholder, "");
        m_edit.SetBool(PropertyNames::kReadOnly, IsReadOnlyRel(b.rel));
        ApplyTextToEditor(b.text);
        const int cur = std::clamp(b.cursor, 0, (int)b.text.size());
        m_ui->EditBoxSetSelection(m_edit, cur, cur);
        m_edit.SetInt(PropertyNames::kScrollX, b.scrollX);
        m_edit.SetInt(PropertyNames::kScrollY, b.scrollY);
        b.cursor = cur;
        b.scrollX = m_edit.GetInt(PropertyNames::kScrollX);
        b.scrollY = m_edit.GetInt(PropertyNames::kScrollY);
        m_lastStatusCursor = cur;
    }
    m_updatingUi = false;
}

void CodeEditor::RefreshTabs() {
    if (!m_uiReady || !m_ui || !m_workspaceTabs.IsValid()) return;
    const std::size_t n = m_tabs.size();
    const int desiredTabs = (int)n + 1;   // 索引 0 = 画布

    while (m_syncedTabCount > desiredTabs) {
        const int last = m_syncedTabCount - 1;
        m_ui->TabRemovePage(m_workspaceTabs, last);
        --m_syncedTabCount;
        if (m_syncedTabTitles.size() > (std::size_t)last) m_syncedTabTitles.resize((std::size_t)last);
        if (m_syncedTabCloseRels.size() > (std::size_t)last)
            m_syncedTabCloseRels.resize((std::size_t)last);
    }
    while (m_syncedTabCount < desiredTabs) {
        m_ui->TabAddPage(m_workspaceTabs, "");
        ++m_syncedTabCount;
        m_syncedTabTitles.push_back(std::string());
        m_syncedTabCloseRels.push_back(std::string());
    }
    if (m_syncedTabTitles.size() < (std::size_t)m_syncedTabCount)
        m_syncedTabTitles.resize((std::size_t)m_syncedTabCount);
    if (m_syncedTabCloseRels.size() < (std::size_t)m_syncedTabCount)
        m_syncedTabCloseRels.resize((std::size_t)m_syncedTabCount);

    auto setTitle = [&](int idx, const std::string& title) {
        if (idx < 0 || (std::size_t)idx >= m_syncedTabTitles.size()) return;
        if (m_syncedTabTitles[(std::size_t)idx] == title) return;
        m_ui->TabSetTitle(m_workspaceTabs, idx, title);
        m_syncedTabTitles[(std::size_t)idx] = title;
    };
    setTitle(0, u8"画布");
    UIColor tabBg = m_workspaceTabs.GetColor(PropertyNames::kTabBackground);
    UIColor tabSel = m_workspaceTabs.GetColor(PropertyNames::kTabSelectedBackground);
    if (tabBg.a == 0) tabBg = UIColor{0x25, 0x2B, 0x35, 0xFF};
    if (tabSel.a == 0) tabSel = UIColor{0x2D, 0x34, 0x40, 0xFF};
    const UIStateColor closeBg{
        tabBg,                                // 常态：与当前 Tab 页背景一致（下方按激活页覆盖）
        UIColor{0x4C, 0x8D, 0xFF, 0xFF},      // hover：清晰可见
        UIColor{0x3B, 0x73, 0xD1, 0xFF},      // pressed：清晰可见
        UIColor{0x2B, 0x30, 0x38, 0xFF}       // disabled
    };
    for (std::size_t i = 0; i < n; ++i) {
        const int tabIdx = (int)i + 1;
        const Buffer& buf = m_tabs[i];
        setTitle(tabIdx, FileNameOf(buf.rel) + (buf.dirty ? " *" : ""));
        Control btn = EnsureCloseButton(buf.rel);
        if (!btn.IsValid()) continue;
        const bool attached = (std::size_t)tabIdx < m_syncedTabCloseRels.size() &&
                              !m_syncedTabCloseRels[(std::size_t)tabIdx].empty() &&
                              SameRelKey(m_syncedTabCloseRels[(std::size_t)tabIdx], buf.rel);
        if (!attached) {
            if (!m_ui->TabSetTabTrailingControl(m_workspaceTabs, tabIdx, btn)) {
                // 旧 DLL 缺符号/挂载失败：本页不显示关闭按钮，下次刷新重试
                continue;
            }
            if (!m_ui->TabSetTabTrailingInteractive(m_workspaceTabs, tabIdx, true)) {
                Control none;
                m_ui->TabSetTabTrailingControl(m_workspaceTabs, tabIdx, none);
                continue;
            }
            m_syncedTabCloseRels[(std::size_t)tabIdx] = buf.rel;
        }
        const bool activeTab = IsOpen() && SameRelKey(buf.rel, m_activeRel);
        UIStateColor bg = closeBg;
        bg.normal = activeTab ? tabSel : tabBg;
        btn.SetStateColor(PropertyNames::kBackground, bg);
        btn.SetBool(PropertyNames::kBorderVisible, false);
        btn.SetBool(PropertyNames::kVisible, true);
    }

    int desiredIndex = 0;
    if (IsOpen()) {
        const int active = ActiveIndex();
        if (active >= 0 && active + 1 < m_syncedTabCount) desiredIndex = active + 1;
    }
    const int cur = m_workspaceTabs.GetInt(PropertyNames::kTabCurrentIndex);
    if (cur != desiredIndex) {
        m_syncingWorkspaceTab = true;
        m_workspaceTabs.SetInt(PropertyNames::kTabCurrentIndex, desiredIndex);
        m_syncingWorkspaceTab = false;
    }
}

Control CodeEditor::TabCloseButtonHandle(int fileIndex) const {
    if (fileIndex < 0 || (std::size_t)fileIndex >= m_tabs.size()) return Control();
    for (const auto& kv : m_tabCloseButtons) {
        if (SameRelKey(kv.first, m_tabs[(std::size_t)fileIndex].rel)) return kv.second;
    }
    return Control();
}

void CodeEditor::RefreshAll() {
    RefreshTabs();
    RefreshEditor();
    RefreshStatus();
}

void CodeEditor::RefreshStatus() {
    m_statusCache = ComposeStatus();
    if (m_status.IsValid()) {
        m_status.SetString(PropertyNames::kCaption, m_statusCache);
        m_status.SetColor(PropertyNames::kText, m_statusNoteError ? kColError : kColMuted);
    }
}

void CodeEditor::SetStatusNote(const std::string& note, bool error) {
    m_statusNote = note;
    m_statusNoteError = error;
    RefreshStatus();
}

std::string CodeEditor::ComposeStatus() const {
    int idx = ActiveIndex();
    std::string s;
    if (idx < 0) {
        s = m_projectOpened ? kNoFileStatus : u8"未打开工程";
    } else {
        const Buffer& b = m_tabs[(std::size_t)idx];
        int line = 1, col = 1;
        LineColOf(b.text, b.cursor, line, col);
        s = b.rel;
        s += u8"  |  UTF-8";
        if (b.utf8Bom) s += u8" BOM";
        s += b.crOnly ? u8" CR" : (b.crlf ? u8" CRLF" : u8" LF");
        s += b.dirty ? u8"  |  未保存 *" : u8"  |  已保存";
        if (b.externalChanged) s += u8"  |  外部已变更";
        if (b.externalMissing) s += u8"  |  磁盘缺失";
        if (IsReadOnlyRel(b.rel)) s += u8"  |  只读";
        s += u8"  |  行 " + std::to_string(line) + u8" 列 " + std::to_string(col);
    }
    if (!m_statusNote.empty()) s += u8"  |  " + m_statusNote;
    return s;
}

// ───────────────────────── 文件操作 API ─────────────────────────

bool CodeEditor::OpenFile(const std::string& relOrAbsPath, const std::string& focusSymbol, std::string& err) {
    err.clear();
    if (!m_projectOpened || !m_uiReady) {
        err = "尚未打开代码编辑器工程";
        return false;
    }
    std::string rel, abs;
    if (!NormalizePath(relOrAbsPath, true, rel, abs, err)) return false;
    const int existing = FindTab(rel);
    if (existing >= 0) {
        SaveActiveCursor();
        m_activeRel = m_tabs[(std::size_t)existing].rel;
        m_statusNote.clear();
        m_statusNoteError = false;
        RefreshTabs();
        RefreshEditor();
        if (!focusSymbol.empty()) ApplySymbolFocus(m_tabs[(std::size_t)existing], focusSymbol);
        RefreshStatus();
        return true;
    }

    std::string bytes;
    bool exists = false;
    if (!ReadFileBytes(abs, bytes, exists, err)) return false;
    Buffer buf;
    buf.rel = rel;
    if (exists) {
        if (!DecodeDocument(bytes, buf.text, buf.utf8Bom, buf.crlf, buf.crOnly, err)) return false;
        buf.savedText = buf.text;
        buf.diskHash = Fnv1a64(bytes);   // 原始磁盘字节基线（外部变更/保存冲突校验用）
        buf.diskExists = true;
        buf.dirty = false;
    } else {
        buf.text.clear();
        buf.savedText.clear();
        buf.utf8Bom = true;     // 新文件默认 UTF-8 BOM + LF
        buf.crlf = false;
        buf.crOnly = false;
        buf.dirty = false;
        buf.diskHash = Fnv1a64(std::string());
        buf.diskExists = false;
    }
    buf.cursor = 0;
    buf.scrollX = 0;
    buf.scrollY = 0;

    SaveActiveCursor();
    m_tabs.push_back(std::move(buf));
    m_activeRel = m_tabs.back().rel;
    m_statusNote.clear();
    m_statusNoteError = false;
    RefreshTabs();
    RefreshEditor();
    if (!focusSymbol.empty()) ApplySymbolFocus(m_tabs.back(), focusSymbol);
    RefreshStatus();
    NotifyDirty();
    return true;
}

bool CodeEditor::SaveFile(const std::string& relPath, std::string& err) {
    err.clear();
    if (!m_projectOpened) {
        err = u8"尚未打开工程";
        return false;
    }
    std::string rel, abs;
    if (!NormalizePath(relPath, true, rel, abs, err)) return false;
    const int idx = FindTab(rel);
    if (idx < 0) {
        err = u8"文件未在编辑器中打开：" + rel;
        return false;
    }
    Buffer& b = m_tabs[(std::size_t)idx];
    if (IsReadOnlyRel(b.rel)) {
        err = u8"只读/受管文件，禁止保存：" + b.rel;
        return false;
    }
    if (ActiveIndex() == idx) SaveActiveCursor();

    // 写前校验当前磁盘与缓冲区基线（diskHash + diskExists）；不一致则绝不覆盖
    const DiskState disk = ReadDiskState(abs);
    if (!DiskMatchesBaseline(b, disk)) {
        std::string reason;
        if (!disk.readable) {
            reason = disk.exists ? u8"磁盘内容无法读取或确认（可能已被外部修改/超过 2MB）"
                                 : u8"无法确认磁盘状态（文件可能已被外部删除或不可访问）";
        } else if (!disk.exists && b.diskExists) {
            reason = u8"文件已在磁盘上被外部删除";
        } else if (disk.exists && !b.diskExists) {
            reason = u8"文件已在外部新建（磁盘已存在同名文件）";
        } else if (disk.exists && b.diskExists) {
            reason = u8"文件已在磁盘上被外部修改";
        } else {
            reason = u8"磁盘状态与缓冲基线不一致";
        }
        m_saveConflictRel = b.rel;
        m_saveConflictReason = reason;
        m_saveConflictLastError.clear();
        m_saveConflictPromptDirty = true;
        b.externalChanged = true;
        b.externalMissing = !disk.exists;
        b.observedExternalValid = true;
        b.observedExternalExists = disk.exists;
        b.observedExternalHash = disk.readable ? disk.hash : 0;
        RemovePendingExternal(b.rel);
        m_externalPromptDirty = true;
        // 保存冲突优先：关闭确认框临时隐藏，冲突处理完毕后再恢复
        if (m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_confirmSuppressedByConflict = true;
            m_confirmDlg.SetBool(PropertyNames::kVisible, false);
        }
        err = u8"保存冲突：" + reason + u8"，未覆盖：" + b.rel;
        RefreshTabs();
        SetStatusNote(err, true);
        if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
        return false;
    }
    if (!WriteBufferToDisk(b, abs, err)) return false;
    AfterSaveConflictCleared();
    return true;
}

bool CodeEditor::SaveCurrent(std::string& err) {
    err.clear();
    if (!m_projectOpened || !m_uiReady) {
        err = "尚未打开代码编辑器工程";
        return false;
    }
    const int idx = ActiveIndex();
    if (idx < 0) {
        err = "当前没有打开的文件";
        return false;
    }
    SaveActiveCursor();
    return SaveFile(m_tabs[(std::size_t)idx].rel, err);
}

bool CodeEditor::SaveAll(std::string& err) {
    err.clear();
    if (!m_projectOpened || !m_uiReady) {
        err = u8"尚未打开代码编辑器工程";
        return false;
    }
    if (!m_saveConflictRel.empty()) {
        err = u8"保存全部停止：存在未处理的保存冲突：" + m_saveConflictRel;
        if (IsOpen()) UpdatePromptDialogs();
        return false;
    }
    SaveActiveCursor();
    std::vector<std::string> dirtyRels;
    for (const auto& b : m_tabs) {
        if (b.dirty) dirtyRels.push_back(b.rel);
    }
    std::string failures;
    bool allOk = true;
    for (const auto& rel : dirtyRels) {
        std::string e;
        if (!SaveFile(rel, e)) {
            allOk = false;
            if (!m_saveConflictRel.empty() && SameRelKey(m_saveConflictRel, rel)) {
                // 遇保存冲突立即停止，不静默跳过后续脏文件
                err = u8"保存全部停止：" + (e.empty() ? (u8"保存冲突：" + rel) : e);
                break;
            }
            if (!failures.empty()) failures += "; ";
            failures += rel + ": " + (e.empty() ? std::string(u8"保存失败") : e);
        }
    }
    if (allOk) return true;
    if (err.empty()) err = u8"保存全部失败：" + failures;
    return false;
}

bool CodeEditor::CloseTab(const std::string& relPath, bool force, std::string& err) {
    err.clear();
    if (!m_projectOpened) {
        err = "尚未打开工程";
        return false;
    }
    std::string rel, abs;
    if (!NormalizePath(relPath, true, rel, abs, err)) return false;
    const int idx = FindTab(rel);
    if (idx < 0) {
        err = "标签未打开：" + rel;
        return false;
    }
    const std::string closingRel = m_tabs[(std::size_t)idx].rel;
    const Buffer& target = m_tabs[(std::size_t)idx];
    if (target.dirty && !force) {
        err = "文件有未保存修改，拒绝关闭（请保存或 force 放弃修改）：" + target.rel;
        return false;
    }
    const int curIdx = ActiveIndex();
    SaveActiveCursor();
    const bool closingActive = (curIdx == idx);
    std::string newActive = m_activeRel;
    if (closingActive) {
        if (idx + 1 < (int)m_tabs.size()) newActive = m_tabs[(std::size_t)idx + 1].rel;
        else if (idx > 0) newActive = m_tabs[(std::size_t)idx - 1].rel;
        else newActive.clear();
    }
    m_tabs.erase(m_tabs.begin() + idx);
    m_activeRel = newActive;
    // 清理已关闭标签的外部变更 pending / 保存冲突状态
    RemovePendingExternal(closingRel);
    if (!m_saveConflictRel.empty() && SameRelKey(m_saveConflictRel, closingRel)) {
        ClearSaveConflictState();
        RestoreSuppressedConfirm();
    }
    if (closingActive) {
        m_statusNote.clear();
        m_statusNoteError = false;
    }
    RefreshTabs();
    if (closingActive) RefreshEditor();
    RefreshStatus();
    NotifyDirty();
    if (m_tabs.empty() && m_pageActive) Hide();
    else if (IsOpen()) UpdatePromptDialogs();
    else HidePromptDialogs();
    return true;
}

int CodeEditor::TabCount() const {
    return (int)m_tabs.size();
}

std::vector<std::string> CodeEditor::OpenTabs() const {
    std::vector<std::string> out;
    out.reserve(m_tabs.size());
    for (const auto& b : m_tabs) out.push_back(b.rel);
    return out;
}

bool CodeEditor::HasTab(const std::string& relPath) const {
    return FindTab(relPath) >= 0;
}

bool CodeEditor::IsDirty(const std::string& relPath) const {
    const int idx = FindTab(relPath);
    return idx >= 0 && m_tabs[(std::size_t)idx].dirty;
}

std::string CodeEditor::TextOf(const std::string& relPath) const {
    const int idx = FindTab(relPath);
    return idx >= 0 ? m_tabs[(std::size_t)idx].text : std::string();
}

bool CodeEditor::SetText(const std::string& relPath, const std::string& text) {
    if (!m_projectOpened) return false;
    std::string rel, abs, err;
    if (!NormalizePath(relPath, true, rel, abs, err)) return false;
    const int idx = FindTab(rel);
    if (idx < 0) return false;
    Buffer& b = m_tabs[(std::size_t)idx];
    if (IsReadOnlyRel(b.rel)) return false;
    if (text.find('\0') != std::string::npos) return false;
    const std::string normalized = NormalizeNewlines(text, true);
    if (!IsValidUtf8(normalized)) return false;
    if (normalized.size() > kMaxFileBytes) return false;
    b.text = normalized;
    b.dirty = (b.text != b.savedText);
    if (IsPendingExternal(b.rel)) m_externalPromptDirty = true;
    m_statusNote.clear();
    m_statusNoteError = false;
    const int cur = std::clamp(b.cursor, 0, (int)b.text.size());
    b.cursor = cur;
    if (ActiveIndex() == idx && m_uiReady && m_ui && m_edit.IsValid()) {
        m_updatingUi = true;
        ApplyTextToEditor(b.text);
        m_ui->EditBoxSetSelection(m_edit, cur, cur);
        m_edit.SetInt(PropertyNames::kScrollX, b.scrollX);
        m_edit.SetInt(PropertyNames::kScrollY, b.scrollY);
        m_updatingUi = false;
        m_lastStatusCursor = cur;
    }
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
    return true;
}

bool CodeEditor::SetActive(const std::string& relPath) {
    if (!m_projectOpened || !m_uiReady) return false;
    const int idx = FindTab(relPath);
    if (idx < 0) return false;
    if (ActiveIndex() == idx) return true;
    SaveActiveCursor();
    m_activeRel = m_tabs[(std::size_t)idx].rel;
    m_statusNote.clear();
    m_statusNoteError = false;
    RefreshTabs();
    RefreshEditor();
    RefreshStatus();
    return true;
}

std::string CodeEditor::ActivePath() const {
    const int idx = ActiveIndex();
    return idx >= 0 ? m_tabs[(std::size_t)idx].rel : std::string();
}

bool CodeEditor::HasUnsavedChanges() const {
    return AnyDirty();
}

void CodeEditor::SetReadOnlyPaths(const std::vector<std::string>& relPaths) {
    m_readOnlyPaths.clear();
    for (const auto& p : relPaths) {
        std::string rel, abs, err;
        if (NormalizePath(p, true, rel, abs, err)) m_readOnlyPaths.insert(rel);
    }
    if (m_uiReady && m_ui && m_edit.IsValid()) {
        const int idx = ActiveIndex();
        const bool ro = (idx >= 0) ? IsReadOnlyRel(m_tabs[(std::size_t)idx].rel) : true;
        m_updatingUi = true;
        m_edit.SetBool(PropertyNames::kReadOnly, ro);
        m_updatingUi = false;
    }
    RefreshStatus();
}

bool CodeEditor::IsReadOnly(const std::string& relPath) const {
    if (!m_projectOpened) return false;
    std::string rel, abs, err;
    if (!NormalizePath(relPath, true, rel, abs, err)) return false;
    return IsReadOnlyRel(rel);
}

bool CodeEditor::OpenExternalCurrent(std::string& err) {
    err.clear();
    const int idx = ActiveIndex();
    if (idx < 0) {
        err = "当前没有打开的文件";
        return false;
    }
    const std::string rel = m_tabs[(std::size_t)idx].rel;
    std::string nrel, abs;
    if (!NormalizePath(rel, true, nrel, abs, err)) return false;
    const fs::path p = PathFromUtf8(abs);
    std::error_code ec;
    if (!fs::exists(IoPath(p), ec)) {
        err = "文件尚未保存到磁盘：" + rel;
        return false;
    }
#ifdef _WIN32
    const std::wstring wpath = IoPath(p).wstring();
    HINSTANCE r = ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        const std::wstring quoted = L"\"" + wpath + L"\"";
        r = ShellExecuteW(nullptr, L"open", L"notepad.exe", quoted.c_str(), nullptr, SW_SHOWNORMAL);
    }
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        err = "无法调用外部编辑器打开文件：" + rel;
        return false;
    }
    return true;
#else
    err = "当前平台不支持外部打开";
    return false;
#endif
}

bool CodeEditor::RevealSymbol(const std::string& relPath, const std::string& symbol) {
    if (!m_projectOpened || !m_uiReady || symbol.empty()) return false;
    const int idx = FindTab(relPath);
    if (idx < 0) return false;
    if (ActiveIndex() != idx) {
        if (!SetActive(m_tabs[(std::size_t)idx].rel)) return false;
    }
    const bool ok = ApplySymbolFocus(m_tabs[(std::size_t)idx], symbol);
    RefreshStatus();
    return ok;
}

bool CodeEditor::ApplySymbolFocus(Buffer& buf, const std::string& symbol) {
    if (symbol.empty() || !m_uiReady || !m_ui || !m_edit.IsValid()) return false;
    const int offset = FindSymbolOffset(buf.text, symbol);
    if (offset < 0) {
        SetStatusNote(u8"未找到符号：" + symbol + u8"（已打开文件）", false);
        return false;
    }
    const int cur = std::clamp(offset, 0, (int)buf.text.size());
    m_ui->EditBoxSetSelection(m_edit, cur, cur);
    int line = 1, col = 1;
    LineColOf(buf.text, cur, line, col);
    const UIRect er = m_edit.GetRect();
    const int viewH = std::max(kEditorLineHeight, (int)er.h - 12);
    const int visibleLines = std::max(1, viewH / kEditorLineHeight);
    int target = (line - 1) * kEditorLineHeight - (visibleLines / 3) * kEditorLineHeight;
    if (target < 0) target = 0;
    buf.cursor = cur;
    buf.scrollX = 0;
    buf.scrollY = target;
    m_edit.SetInt(PropertyNames::kScrollX, buf.scrollX);
    m_edit.SetInt(PropertyNames::kScrollY, buf.scrollY);
    buf.scrollX = m_edit.GetInt(PropertyNames::kScrollX);
    buf.scrollY = m_edit.GetInt(PropertyNames::kScrollY);
    m_lastStatusCursor = cur;
    SetStatusNote(u8"已定位符号：" + symbol + u8"（行 " + std::to_string(line) + u8"）", false);
    return true;
}

// ───────────────────────── 文本变更 / 跳转 / 确认框 ─────────────────────────

void CodeEditor::RollbackActiveEditor(Buffer& buf, const std::string& message) {
    if (!m_ui || !m_edit.IsValid()) return;
    const int keepX = buf.scrollX;
    const int keepY = buf.scrollY;
    int cur = m_ui->EditBoxGetCursorPosition(m_edit);
    if (cur < 0) cur = buf.cursor;
    cur = std::clamp(cur, 0, (int)buf.text.size());
    buf.cursor = cur;
    m_updatingUi = true;
    ApplyTextToEditor(buf.text);
    m_ui->EditBoxSetSelection(m_edit, cur, cur);
    m_edit.SetInt(PropertyNames::kScrollX, keepX);
    m_edit.SetInt(PropertyNames::kScrollY, keepY);
    m_updatingUi = false;
    m_lastStatusCursor = cur;
    SetStatusNote(message, true);
}

void CodeEditor::OnTextChanged(const std::string& raw) {
    if (m_updatingUi) return;
    const int idx = ActiveIndex();
    if (idx < 0 || !m_edit.IsValid() || !m_ui) return;
    Buffer& b = m_tabs[(std::size_t)idx];

    if (IsReadOnlyRel(b.rel)) {
        // 应用层只读兜底：引擎 read-only 的 Del 缺口/程序化旁路也会走到这里 → 回滚缓冲区文本
        RollbackActiveEditor(b, u8"只读/受管文件已锁定，禁止修改");
        return;
    }

    int rawCursor = m_ui->EditBoxGetCursorPosition(m_edit);
    if (rawCursor < 0 || rawCursor > (int)raw.size()) rawCursor = (int)raw.size();
    const std::string normalized = NormalizeNewlines(raw, true);
    if (raw.find('\0') != std::string::npos || normalized.find('\0') != std::string::npos) {
        RollbackActiveEditor(b, u8"文本包含非法 NUL 字符，已拒绝修改");
        return;
    }
    if (normalized.size() > kMaxFileBytes) {
        RollbackActiveEditor(b, u8"单文件超过 2MB 上限，已拒绝修改（请使用外部编辑器）");
        return;
    }
    const int mappedCursor = NormalizePrefixLen(raw, rawCursor);

    if (normalized == b.text) {
        if (raw != normalized) {
            // 引擎侧文本含 \r/BOM，但规范化后与缓冲一致：回写规范化文本
            const int sx = m_edit.GetInt(PropertyNames::kScrollX);
            const int sy = m_edit.GetInt(PropertyNames::kScrollY);
            const int cur = std::clamp(mappedCursor, 0, (int)b.text.size());
            m_updatingUi = true;
            ApplyTextToEditor(b.text);
            m_ui->EditBoxSetSelection(m_edit, cur, cur);
            m_edit.SetInt(PropertyNames::kScrollX, sx);
            m_edit.SetInt(PropertyNames::kScrollY, sy);
            m_updatingUi = false;
            b.cursor = cur;
            m_lastStatusCursor = cur;
        }
        return;
    }

    b.text = normalized;
    b.dirty = (b.text != b.savedText);
    if (IsPendingExternal(b.rel)) m_externalPromptDirty = true;
    b.cursor = std::clamp(mappedCursor, 0, (int)b.text.size());
    if (raw != normalized) {
        const int sx = m_edit.GetInt(PropertyNames::kScrollX);
        const int sy = m_edit.GetInt(PropertyNames::kScrollY);
        m_updatingUi = true;
        ApplyTextToEditor(b.text);
        m_ui->EditBoxSetSelection(m_edit, b.cursor, b.cursor);
        m_edit.SetInt(PropertyNames::kScrollX, sx);
        m_edit.SetInt(PropertyNames::kScrollY, sy);
        m_updatingUi = false;
    }
    b.scrollX = m_edit.GetInt(PropertyNames::kScrollX);
    b.scrollY = m_edit.GetInt(PropertyNames::kScrollY);
    m_lastStatusCursor = b.cursor;
    m_statusNote.clear();
    m_statusNoteError = false;
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
}

void CodeEditor::RequestCloseTab(const std::string& rel) {
    const int idx = FindTab(rel);
    if (idx < 0) return;
    const std::string actual = m_tabs[(std::size_t)idx].rel;
    if (m_tabs[(std::size_t)idx].dirty) {
        ShowCloseConfirm(actual);
        return;
    }
    std::string err;
    if (!CloseTab(actual, false, err)) {
        SetStatusNote(err.empty() ? u8"关闭标签失败" : err, true);
        return;
    }
    SetStatusNote(u8"已关闭：" + actual, false);
}

void CodeEditor::RequestCloseActiveTab() {
    const int idx = ActiveIndex();
    if (idx < 0) {
        SetStatusNote(u8"当前没有打开的文件", false);
        return;
    }
    RequestCloseTab(m_tabs[(std::size_t)idx].rel);
}

bool CodeEditor::EnsureConfirmDialog() {
    if (!m_ui) return false;
    if (m_confirmDlg.IsValid() && m_confirmLabel.IsValid() && m_confirmSaveBtn.IsValid() &&
        m_confirmDiscardBtn.IsValid() && m_confirmCancelBtn.IsValid()) {
        return true;
    }
    m_confirmDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0.0f, 0.0f, 520.0f, 190.0f);
    if (!m_confirmDlg.IsValid()) {
        m_confirmDlg = Control();
        m_confirmLabel = Control();
        m_confirmSaveBtn = Control();
        m_confirmDiscardBtn = Control();
        m_confirmCancelBtn = Control();
        m_confirmRel.clear();
        m_confirmCloseWindow = false;
        return false;
    }
    m_confirmDlg.SetBool(PropertyNames::kConfirmVisible, false);
    if (void* h = m_confirmDlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    if (void* h = m_confirmDlg.GetPtr(PropertyNames::kCancelButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    m_confirmDlg.SetBool(PropertyNames::kCloseOnClickOutside, false);
    m_confirmDlg.SetBool(PropertyNames::kCloseOnEsc, true);
    DialogStyle::styleDialogChrome(m_ui, m_confirmDlg);

    m_confirmLabel = m_ui->CreateLabel("", 16.0f, 20.0f, 22.0f, 480.0f, 108.0f);
    DialogStyle::styleLabel(m_confirmLabel);
    m_confirmSaveBtn = m_ui->CreateButton(u8"保存并关闭", 154.0f, 144.0f, 110.0f, 28.0f);
    m_confirmDiscardBtn = m_ui->CreateButton(u8"放弃修改", 274.0f, 144.0f, 110.0f, 28.0f);
    m_confirmCancelBtn = m_ui->CreateButton(u8"取消", 394.0f, 144.0f, 110.0f, 28.0f);
    DialogStyle::styleButton(m_confirmSaveBtn);
    DialogStyle::styleButton(m_confirmDiscardBtn);
    DialogStyle::styleButton(m_confirmCancelBtn);
    if (!m_confirmLabel.IsValid() || !m_confirmSaveBtn.IsValid() ||
        !m_confirmDiscardBtn.IsValid() || !m_confirmCancelBtn.IsValid()) {
        // 失败路径：隐藏已打开的确认窗、清理部分句柄，避免遗留孤立窗口/回调
        if (m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_confirmDlg.SetBool(PropertyNames::kVisible, false);
        }
        const Control::EventCallback none;
        if (m_confirmSaveBtn.IsValid()) m_confirmSaveBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_confirmDiscardBtn.IsValid()) m_confirmDiscardBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_confirmCancelBtn.IsValid()) m_confirmCancelBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_confirmDlg.IsValid()) m_confirmDlg.SetCallback(PropertyNames::kEventClose, none);
        m_confirmDlg = Control();
        m_confirmLabel = Control();
        m_confirmSaveBtn = Control();
        m_confirmDiscardBtn = Control();
        m_confirmCancelBtn = Control();
        m_confirmRel.clear();
        m_confirmCloseWindow = false;
        return false;
    }
    m_confirmLabel.SetColor(PropertyNames::kText, kColText);
    m_confirmDlg.AddChild(m_confirmLabel);
    m_confirmDlg.AddChild(m_confirmSaveBtn);
    m_confirmDlg.AddChild(m_confirmDiscardBtn);
    m_confirmDlg.AddChild(m_confirmCancelBtn);
    m_confirmSaveBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmSave(); });
    m_confirmDiscardBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmDiscard(); });
    m_confirmCancelBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) { OnConfirmCancel(); });
    m_confirmDlg.SetCallback(PropertyNames::kEventClose, [this](const Event&) {
        if (m_confirmSuppressedByConflict) return;
        m_confirmRel.clear();
        m_confirmCloseWindow = false;
    });
    m_confirmDlg.SetBool(PropertyNames::kVisible, false);
    return true;
}

void CodeEditor::ShowCloseConfirm(const std::string& rel) {
    if (!EnsureConfirmDialog()) {
        SetStatusNote(u8"无法创建关闭确认对话框", true);
        return;
    }
    if (m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_confirmDlg.SetBool(PropertyNames::kVisible, false);
    }
    m_confirmRel = rel;
    m_confirmCloseWindow = false;
    if (m_confirmSaveBtn.IsValid()) m_confirmSaveBtn.SetString(PropertyNames::kCaption, u8"保存并关闭");
    if (m_confirmDiscardBtn.IsValid()) m_confirmDiscardBtn.SetString(PropertyNames::kCaption, u8"放弃修改");
    if (m_confirmLabel.IsValid()) {
        m_confirmLabel.SetString(PropertyNames::kCaption,
            WrapDialogText(u8"文件 " + rel + u8" 有未保存修改。\n请选择：保存后关闭 / 放弃修改 / 取消。", 28));
    }
    m_confirmDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    m_confirmDlg.SetBool(PropertyNames::kVisible, true);
    UpdatePromptDialogs();
}

void CodeEditor::ShowWindowCloseConfirm() {
    if (!EnsureConfirmDialog()) {
        SetStatusNote(u8"无法创建关闭窗口确认对话框", true);
        return;
    }
    if (m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_confirmDlg.SetBool(PropertyNames::kVisible, false);
    }
    m_confirmRel.clear();
    m_confirmCloseWindow = true;
    int dirtyCount = 0;
    std::string names;
    for (const auto& b : m_tabs) {
        if (!b.dirty) continue;
        ++dirtyCount;
        if (!names.empty()) names += u8"、";
        names += FileNameOf(b.rel);
        if (names.size() > 180) { names += u8"…"; break; }
    }
    if (m_confirmSaveBtn.IsValid()) m_confirmSaveBtn.SetString(PropertyNames::kCaption, u8"全部保存并关闭");
    if (m_confirmDiscardBtn.IsValid()) m_confirmDiscardBtn.SetString(PropertyNames::kCaption, u8"放弃修改");
    if (m_confirmLabel.IsValid()) {
        m_confirmLabel.SetString(PropertyNames::kCaption,
            WrapDialogText(u8"有 " + std::to_string(dirtyCount) + u8" 个文件未保存：" + names +
            u8"\n请选择：全部保存并隐藏窗口 / 放弃全部修改并隐藏 / 取消。", 28));
    }
    m_confirmDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    m_confirmDlg.SetBool(PropertyNames::kVisible, true);
    UpdatePromptDialogs();
}

void CodeEditor::CloseConfirm() {
    m_confirmRel.clear();
    m_confirmCloseWindow = false;
    m_confirmSuppressedByConflict = false;
    if (m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_confirmDlg.SetBool(PropertyNames::kVisible, false);
    }
}

void CodeEditor::OnConfirmCancel() {
    CloseConfirm();
    if (IsOpen()) UpdatePromptDialogs();
}

void CodeEditor::RevertAllDirtyBuffers() {
    bool any = false;
    for (auto& b : m_tabs) {
        if (!b.dirty) continue;
        b.text = b.savedText;
        b.dirty = false;
        b.cursor = std::clamp(b.cursor, 0, (int)b.text.size());
        b.scrollX = 0;
        b.scrollY = 0;
        any = true;
    }
    if (!any) return;
    m_updatingUi = true;
    RefreshAll();
    m_updatingUi = false;
    m_statusNote.clear();
    m_statusNoteError = false;
    RefreshStatus();
    NotifyDirty();
}

void CodeEditor::RequestCloseWindow() {
    if (!m_projectOpened || !m_uiReady || !IsOpen()) return;
    if (!AnyDirty()) {
        Hide();
        return;
    }
    ShowWindowCloseConfirm();
}

bool CodeEditor::IsWindowCloseConfirmOpen() const {
    return m_confirmCloseWindow && m_confirmDlg.IsValid() &&
           m_confirmDlg.GetBool(PropertyNames::kPopupVisible);
}

bool CodeEditor::IsTabCloseConfirmOpen() const {
    return !m_confirmCloseWindow && !m_confirmRel.empty() &&
           m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible);
}

bool CodeEditor::ConfirmWindowCloseSave(std::string& err) {
    err.clear();
    if (!m_confirmCloseWindow) {
        err = u8"当前未处于关闭窗口确认";
        return false;
    }
    if (!SaveAll(err)) return false;
    CloseConfirm();
    Hide();
    return true;
}

void CodeEditor::ConfirmWindowCloseDiscard() {
    if (!m_confirmCloseWindow) return;
    RevertAllDirtyBuffers();
    CloseConfirm();
    Hide();
}

void CodeEditor::CancelWindowClose() {
    CloseConfirm();
    if (IsOpen()) UpdatePromptDialogs();
}

void CodeEditor::OnConfirmSave() {
    if (m_confirmCloseWindow) {
        std::string err;
        if (!ConfirmWindowCloseSave(err)) {
            const std::string msg = u8"保存全部失败：" + (err.empty() ? std::string(u8"未知错误") : err);
            SetStatusNote(msg, true);
            if (m_confirmLabel.IsValid()) {
                m_confirmLabel.SetString(PropertyNames::kCaption,
                    WrapDialogText(u8"关闭窗口前保存失败。\n" + msg + u8"\n请重试，或选择放弃修改/取消。", 28));
            }
        }
        return;
    }
    const std::string rel = m_confirmRel;
    if (rel.empty()) return;
    std::string err;
    if (!SaveFile(rel, err)) {
        // 保存失败：保留确认框并提示，允许重试/放弃/取消
        const std::string msg = u8"保存失败：" + (err.empty() ? rel : err);
        SetStatusNote(msg, true);
        if (m_confirmLabel.IsValid()) {
            m_confirmLabel.SetString(PropertyNames::kCaption,
                WrapDialogText(u8"文件 " + rel + u8" 保存失败。\n" + msg + u8"\n请重试，或选择放弃修改/取消。", 28));
        }
        return;
    }
    CloseConfirm();
    if (!CloseTab(rel, true, err)) {
        SetStatusNote(err, true);
        return;
    }
    SetStatusNote(u8"已保存并关闭：" + rel, false);
}

void CodeEditor::OnConfirmDiscard() {
    if (m_confirmCloseWindow) {
        ConfirmWindowCloseDiscard();
        return;
    }
    const std::string rel = m_confirmRel;
    if (rel.empty()) return;
    std::string err;
    if (!CloseTab(rel, true, err)) {
        // 关闭失败同样保留确认框并提示
        SetStatusNote(err, true);
        return;
    }
    CloseConfirm();
    SetStatusNote(u8"已放弃修改并关闭：" + rel, false);
}

// ───────────────────────── 外部变更 / 保存冲突（阶段 2） ─────────────────────────

CodeEditor::DiskState CodeEditor::ReadDiskState(const std::string& absUtf8) const {
    DiskState d;
    std::string bytes;
    bool exists = false;
    std::string rerr;
    if (ReadFileBytes(absUtf8, bytes, exists, rerr)) {
        d.readable = true;
        d.exists = exists;
        d.hash = exists ? Fnv1a64(bytes) : 0;
        return d;
    }
    d.readable = false;
    d.error = rerr;
    std::error_code ec;
    d.exists = fs::exists(IoPath(PathFromUtf8(absUtf8)), ec) && !ec;
    d.hash = 0;
    return d;
}

bool CodeEditor::DiskMatchesBaseline(const Buffer& buf, const DiskState& disk) const {
    if (!disk.readable) return false;
    if (disk.exists != buf.diskExists) return false;
    if (!disk.exists) return true;
    return disk.hash == buf.diskHash;
}

bool CodeEditor::WriteBufferToDisk(Buffer& buf, const std::string& absUtf8, std::string& err) {
    const std::string bytes = EncodeDocument(buf.text, buf.utf8Bom, buf.crlf, buf.crOnly);
    if (!AtomicWriteFile(absUtf8, bytes, err)) return false;
    buf.savedText = buf.text;
    buf.diskHash = Fnv1a64(bytes);
    buf.diskExists = true;
    buf.dirty = false;
    buf.externalChanged = false;
    buf.externalMissing = false;
    buf.externalPending = false;
    buf.observedExternalValid = false;
    buf.observedExternalExists = true;
    buf.observedExternalHash = buf.diskHash;
    RemovePendingExternal(buf.rel);
    const bool clearedConflict = !m_saveConflictRel.empty() && SameRelKey(m_saveConflictRel, buf.rel);
    if (clearedConflict) ClearSaveConflictState();
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
    if (m_fileWrittenNotify) {
        const std::string writtenRel = buf.rel;
        m_fileWrittenNotify(writtenRel);
    }
    return true;
}

CodeEditor::ReloadResult CodeEditor::ReloadBufferFromDisk(Buffer& buf, std::string& err) {
    err.clear();
    RemovePendingExternal(buf.rel);
    buf.externalPending = false;
    std::string rel, abs;
    if (!NormalizePath(buf.rel, true, rel, abs, err)) return ReloadResult::Failed;
    std::string bytes;
    bool exists = false;
    if (!ReadFileBytes(abs, bytes, exists, err)) {
        std::error_code ec;
        const bool nowExists = fs::exists(IoPath(PathFromUtf8(abs)), ec) && !ec;
        buf.externalChanged = true;
        buf.externalMissing = !nowExists;
        if (err.empty()) err = u8"无法读取磁盘文件：" + buf.rel;
        return nowExists ? ReloadResult::Failed : ReloadResult::Missing;
    }
    if (!exists) {
        // 缺失文件保守处理：保留原缓冲/脏状态与基线，仅标记缺失/陈旧，不自动关闭标签
        buf.externalChanged = true;
        buf.externalMissing = true;
        err = u8"文件在磁盘上不存在，已保留当前缓冲并标记缺失：" + buf.rel;
        return ReloadResult::Missing;
    }
    std::string newText;
    bool bom = false, crlf = false, crOnly = false;
    std::string derr;
    if (!DecodeDocument(bytes, newText, bom, crlf, crOnly, derr)) {
        // 解码失败保守处理：保留原缓冲不丢数据，保持陈旧标记，等待显式覆盖/取消
        buf.externalChanged = true;
        buf.externalMissing = false;
        err = derr.empty() ? std::string(u8"磁盘文件解码失败") : derr;
        return ReloadResult::Failed;
    }
    buf.text = newText;
    buf.savedText = newText;
    buf.utf8Bom = bom;
    buf.crlf = crlf;
    buf.crOnly = crOnly;
    buf.diskHash = Fnv1a64(bytes);
    buf.diskExists = true;
    buf.dirty = false;
    buf.externalChanged = false;
    buf.externalMissing = false;
    buf.externalPending = false;
    buf.observedExternalValid = false;
    buf.observedExternalExists = true;
    buf.observedExternalHash = buf.diskHash;
    buf.cursor = std::clamp(buf.cursor, 0, (int)buf.text.size());
    if (buf.scrollX < 0) buf.scrollX = 0;
    if (buf.scrollY < 0) buf.scrollY = 0;
    return ReloadResult::Loaded;
}

int CodeEditor::FindTabByRel(const std::string& rel) const {
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        if (SameRelKey(m_tabs[i].rel, rel)) return (int)i;
    }
    return -1;
}

bool CodeEditor::IsPendingExternal(const std::string& rel) const {
    for (const auto& p : m_pendingExternal) {
        if (SameRelKey(p, rel)) return true;
    }
    return false;
}

void CodeEditor::RemovePendingExternal(const std::string& rel) {
    for (auto it = m_pendingExternal.begin(); it != m_pendingExternal.end(); ++it) {
        if (SameRelKey(*it, rel)) {
            m_pendingExternal.erase(it);
            m_externalPromptDirty = true;
            break;
        }
    }
    const int idx = FindTabByRel(rel);
    if (idx >= 0) m_tabs[(std::size_t)idx].externalPending = false;
}

void CodeEditor::ClearSaveConflictState() {
    m_saveConflictRel.clear();
    m_saveConflictReason.clear();
    m_saveConflictLastError.clear();
    m_saveConflictPromptDirty = false;
}

void CodeEditor::RestoreSuppressedConfirm() {
    if (!m_confirmSuppressedByConflict) return;
    m_confirmSuppressedByConflict = false;
    if (!m_uiReady || !IsOpen()) return;
    if (!m_confirmCloseWindow && m_confirmRel.empty()) return;
    if (!m_confirmDlg.IsValid()) return;
    m_confirmDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    if (!m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_confirmDlg.SetBool(PropertyNames::kVisible, true);
    }
}

void CodeEditor::AfterSaveConflictCleared() {
    RestoreSuppressedConfirm();
    if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
}

void CodeEditor::HidePromptDialogs() {
    if (m_externalDlg.IsValid() && m_externalDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_externalDlg.SetBool(PropertyNames::kVisible, false);
    }
    if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_saveConflictDlg.SetBool(PropertyNames::kVisible, false);
    }
}

bool CodeEditor::EnsureExternalPromptDialog() {
    if (!m_ui) return false;
    if (m_externalDlg.IsValid() && m_externalLabel.IsValid() &&
        m_externalReloadBtn.IsValid() && m_externalKeepBtn.IsValid()) {
        return true;
    }
    m_externalDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0.0f, 0.0f,
                                       kPromptDialogW, kExternalPromptDialogH);
    if (!m_externalDlg.IsValid()) {
        m_externalDlg = Control();
        m_externalLabel = Control();
        m_externalReloadBtn = Control();
        m_externalKeepBtn = Control();
        m_externalPromptDirty = true;
        return false;
    }
    m_externalDlg.SetBool(PropertyNames::kConfirmVisible, false);
    if (void* h = m_externalDlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    if (void* h = m_externalDlg.GetPtr(PropertyNames::kCancelButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    m_externalDlg.SetBool(PropertyNames::kCloseOnClickOutside, false);
    m_externalDlg.SetBool(PropertyNames::kCloseOnEsc, false);
    DialogStyle::styleDialogChrome(m_ui, m_externalDlg);

    m_externalLabel = m_ui->CreateLabel("", kPromptLabelFontSize, kPromptLabelX, kPromptLabelY,
                                        kPromptLabelW, kExternalPromptLabelH);
    DialogStyle::styleLabel(m_externalLabel);
    m_externalReloadBtn = m_ui->CreateButton(u8"全部重新加载", kExternalReloadBtnX, kExternalBtnY,
                                             kExternalReloadBtnW, kPromptButtonH);
    m_externalKeepBtn = m_ui->CreateButton(u8"保留本地", kExternalKeepBtnX, kExternalBtnY,
                                           kExternalKeepBtnW, kPromptButtonH);
    DialogStyle::styleButton(m_externalReloadBtn);
    DialogStyle::styleButton(m_externalKeepBtn);
    if (!m_externalLabel.IsValid() || !m_externalReloadBtn.IsValid() || !m_externalKeepBtn.IsValid()) {
        if (m_externalDlg.IsValid() && m_externalDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_externalDlg.SetBool(PropertyNames::kVisible, false);
        }
        const Control::EventCallback none;
        if (m_externalReloadBtn.IsValid()) m_externalReloadBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_externalKeepBtn.IsValid()) m_externalKeepBtn.SetCallback(PropertyNames::kEventClick, none);
        m_externalDlg = Control();
        m_externalLabel = Control();
        m_externalReloadBtn = Control();
        m_externalKeepBtn = Control();
        m_externalPromptDirty = true;
        return false;
    }
    m_externalLabel.SetColor(PropertyNames::kText, kColText);
    m_externalDlg.AddChild(m_externalLabel);
    m_externalDlg.AddChild(m_externalReloadBtn);
    m_externalDlg.AddChild(m_externalKeepBtn);
    m_externalReloadBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
        ResolveExternalReloadAll();
    });
    m_externalKeepBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
        ResolveExternalKeepAll();
    });
    m_externalDlg.SetBool(PropertyNames::kVisible, false);
    return true;
}

bool CodeEditor::EnsureSaveConflictDialog() {
    if (!m_ui) return false;
    if (m_saveConflictDlg.IsValid() && m_saveConflictLabel.IsValid() &&
        m_saveConflictOverwriteBtn.IsValid() && m_saveConflictReloadBtn.IsValid() &&
        m_saveConflictCancelBtn.IsValid()) {
        return true;
    }
    m_saveConflictDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0.0f, 0.0f,
                                           kPromptDialogW, kSaveConflictDialogH);
    if (!m_saveConflictDlg.IsValid()) {
        m_saveConflictDlg = Control();
        m_saveConflictLabel = Control();
        m_saveConflictOverwriteBtn = Control();
        m_saveConflictReloadBtn = Control();
        m_saveConflictCancelBtn = Control();
        m_saveConflictPromptDirty = true;
        return false;
    }
    m_saveConflictDlg.SetBool(PropertyNames::kConfirmVisible, false);
    if (void* h = m_saveConflictDlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    if (void* h = m_saveConflictDlg.GetPtr(PropertyNames::kCancelButton)) {
        Control b = m_ui->FromHandle(h);
        if (b.IsValid()) b.SetBool(PropertyNames::kVisible, false);
    }
    m_saveConflictDlg.SetBool(PropertyNames::kCloseOnClickOutside, false);
    m_saveConflictDlg.SetBool(PropertyNames::kCloseOnEsc, false);
    DialogStyle::styleDialogChrome(m_ui, m_saveConflictDlg);

    m_saveConflictLabel = m_ui->CreateLabel("", kPromptLabelFontSize, kPromptLabelX, kPromptLabelY,
                                            kPromptLabelW, kSaveConflictLabelH);
    DialogStyle::styleLabel(m_saveConflictLabel);
    m_saveConflictOverwriteBtn = m_ui->CreateButton(u8"覆盖保存", kSaveConflictOverwriteBtnX,
                                                    kSaveConflictBtnY, kSaveConflictOverwriteBtnW,
                                                    kPromptButtonH);
    m_saveConflictReloadBtn = m_ui->CreateButton(u8"重新加载", kSaveConflictReloadBtnX,
                                                 kSaveConflictBtnY, kSaveConflictReloadBtnW,
                                                 kPromptButtonH);
    m_saveConflictCancelBtn = m_ui->CreateButton(u8"取消", kSaveConflictCancelBtnX,
                                                 kSaveConflictBtnY, kSaveConflictCancelBtnW,
                                                 kPromptButtonH);
    DialogStyle::styleButton(m_saveConflictOverwriteBtn);
    DialogStyle::styleButton(m_saveConflictReloadBtn);
    DialogStyle::styleButton(m_saveConflictCancelBtn);
    if (!m_saveConflictLabel.IsValid() || !m_saveConflictOverwriteBtn.IsValid() ||
        !m_saveConflictReloadBtn.IsValid() || !m_saveConflictCancelBtn.IsValid()) {
        if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_saveConflictDlg.SetBool(PropertyNames::kVisible, false);
        }
        const Control::EventCallback none;
        if (m_saveConflictOverwriteBtn.IsValid()) m_saveConflictOverwriteBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_saveConflictReloadBtn.IsValid()) m_saveConflictReloadBtn.SetCallback(PropertyNames::kEventClick, none);
        if (m_saveConflictCancelBtn.IsValid()) m_saveConflictCancelBtn.SetCallback(PropertyNames::kEventClick, none);
        m_saveConflictDlg = Control();
        m_saveConflictLabel = Control();
        m_saveConflictOverwriteBtn = Control();
        m_saveConflictReloadBtn = Control();
        m_saveConflictCancelBtn = Control();
        m_saveConflictPromptDirty = true;
        return false;
    }
    m_saveConflictLabel.SetColor(PropertyNames::kText, kColText);
    m_saveConflictDlg.AddChild(m_saveConflictLabel);
    m_saveConflictDlg.AddChild(m_saveConflictOverwriteBtn);
    m_saveConflictDlg.AddChild(m_saveConflictReloadBtn);
    m_saveConflictDlg.AddChild(m_saveConflictCancelBtn);
    m_saveConflictOverwriteBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
        std::string e;
        ConfirmOverwriteSave(e);
    });
    m_saveConflictReloadBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
        std::string e;
        ConfirmReloadConflict(e);
    });
    m_saveConflictCancelBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
        CancelSaveConflict();
    });
    m_saveConflictDlg.SetBool(PropertyNames::kVisible, false);
    return true;
}

void CodeEditor::RefreshExternalPromptText() {
    if (!m_externalLabel.IsValid()) return;
    std::string s = u8"检测到以下已打开文件发生外部变更（"
        + std::to_string(m_pendingExternal.size()) + u8" 个）：\n";
    std::string dirtyNames;
    for (const auto& rel : m_pendingExternal) {
        s += u8"  " + rel;
        const int idx = FindTabByRel(rel);
        if (idx >= 0) {
            const Buffer& b = m_tabs[(std::size_t)idx];
            if (b.externalMissing) s += u8"  [磁盘缺失]";
            else if (!b.diskExists) s += u8"  [外部新建]";
            if (b.dirty) {
                s += u8"  [本地未保存]";
                if (!dirtyNames.empty()) dirtyNames += u8"、";
                dirtyNames += rel;
            }
        }
        s += "\n";
    }
    if (!dirtyNames.empty()) {
        s += u8"\n注意：以下文件有本地未保存修改，选择“全部重新加载”将放弃本地修改：\n  "
            + dirtyNames + "\n";
    }
    s += u8"\n请选择：全部重新加载（使用磁盘内容） / 保留本地（标记外部已变更，保存时将提示冲突）。";
    m_externalLabel.SetString(PropertyNames::kCaption, WrapDialogText(s, 32));
}

void CodeEditor::RefreshSaveConflictText() {
    if (!m_saveConflictLabel.IsValid()) return;
    std::string s = u8"保存冲突：" + m_saveConflictReason + u8"。\n"
        + u8"文件：" + m_saveConflictRel + u8"\n"
        + u8"未覆盖磁盘内容。\n"
        + u8"请选择：覆盖保存（用当前缓冲覆盖磁盘） / 重新加载（放弃本地修改，从磁盘读取） / 取消（保持缓冲与磁盘不变）。";
    if (!m_saveConflictLastError.empty()) s += u8"\n上次操作失败：" + m_saveConflictLastError;
    m_saveConflictLabel.SetString(PropertyNames::kCaption, WrapDialogText(s, 32));
}

void CodeEditor::ShowExternalPromptDialog() {
    if (!EnsureExternalPromptDialog()) return;
    RefreshExternalPromptText();
    m_externalPromptDirty = false;
    m_externalDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    m_externalDlg.SetBool(PropertyNames::kVisible, true);
}

void CodeEditor::ShowSaveConflictDialog() {
    if (!EnsureSaveConflictDialog()) return;
    RefreshSaveConflictText();
    m_saveConflictPromptDirty = false;
    m_saveConflictDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    m_saveConflictDlg.SetBool(PropertyNames::kVisible, true);
}

void CodeEditor::UpdatePromptDialogs() {
    if (!m_uiReady || !IsOpen()) {
        HidePromptDialogs();
        return;
    }
    if (!m_saveConflictRel.empty()) {
        // 优先级：保存冲突 > 关闭确认 > 外部变更提示；保存冲突期间临时隐藏关闭确认
        if (m_externalDlg.IsValid() && m_externalDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_externalDlg.SetBool(PropertyNames::kVisible, false);
        }
        if (m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_confirmSuppressedByConflict = true;
            m_confirmDlg.SetBool(PropertyNames::kVisible, false);
        }
        if (!EnsureSaveConflictDialog()) {
            HidePromptDialogs();
            return;
        }
        if (!m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            ShowSaveConflictDialog();
        } else if (m_saveConflictPromptDirty) {
            RefreshSaveConflictText();
            m_saveConflictPromptDirty = false;
        }
        return;
    }
    if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
        m_saveConflictDlg.SetBool(PropertyNames::kVisible, false);
    }
    const bool confirmActive = m_confirmCloseWindow || !m_confirmRel.empty();
    if (confirmActive) {
        if (m_externalDlg.IsValid() && m_externalDlg.GetBool(PropertyNames::kPopupVisible)) {
            m_externalDlg.SetBool(PropertyNames::kVisible, false);
        }
        return;
    }
    if (!m_pendingExternal.empty()) {
        if (!EnsureExternalPromptDialog()) {
            HidePromptDialogs();
            return;
        }
        if (!m_externalDlg.GetBool(PropertyNames::kPopupVisible)) {
            ShowExternalPromptDialog();
        } else if (m_externalPromptDirty) {
            RefreshExternalPromptText();
            m_externalPromptDirty = false;
        }
        return;
    }
    HidePromptDialogs();
}

void CodeEditor::NotifyExternalChanges(const std::vector<std::string>& relPaths) {
    if (!m_projectOpened || m_rootAbs.empty()) return;
    bool touched = false;
    for (const auto& input : relPaths) {
        std::string rel, abs, nerr;
        if (!NormalizePath(input, true, rel, abs, nerr)) continue;
        const int idx = FindTabByRel(rel);
        if (idx < 0) continue;   // 未打开文件忽略
        Buffer& b = m_tabs[(std::size_t)idx];
        const DiskState disk = ReadDiskState(abs);
        if (DiskMatchesBaseline(b, disk)) {
            // 同 hash（含仅 mtime touch）或磁盘已恢复基线：忽略并撤销 pending
            if (b.externalPending) {
                RemovePendingExternal(b.rel);
                b.externalPending = false;
                m_externalPromptDirty = true;
            }
            b.externalChanged = false;
            b.externalMissing = false;
            b.observedExternalValid = false;
            b.observedExternalExists = disk.exists;
            b.observedExternalHash = disk.readable ? disk.hash : 0;
            touched = true;
            continue;
        }
        const bool curExists = disk.exists;
        const std::uint64_t curHash = disk.readable ? disk.hash : 0;
        if (b.observedExternalValid && b.observedExternalExists == curExists &&
            (!curExists || b.observedExternalHash == curHash)) {
            // 同一外部状态已通知/已保留：重复通知合并，不重复入队弹窗
            b.externalChanged = true;
            b.externalMissing = !curExists;
            continue;
        }
        b.observedExternalValid = true;
        b.observedExternalExists = curExists;
        b.observedExternalHash = curHash;
        b.externalChanged = true;
        b.externalMissing = !curExists;
        if (!b.externalPending) {
            b.externalPending = true;
            m_pendingExternal.push_back(b.rel);
        }
        m_externalPromptDirty = true;
        touched = true;
    }
    if (!touched) return;
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
    if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
}

bool CodeEditor::NotifyHostWrite(const std::string& relPath) {
    if (!m_projectOpened || m_rootAbs.empty()) return false;
    std::string rel, abs, nerr;
    if (!NormalizePath(relPath, true, rel, abs, nerr)) return false;
    const int idx = FindTabByRel(rel);
    if (idx < 0) return false;   // 未打开文件：宿主写后 watcher 基线已同步，无需 UI 提示
    Buffer& b = m_tabs[(std::size_t)idx];
    if (b.dirty) {
        // 有未保存本地修改：不静默覆盖用户编辑，交由外部变更提示/保存冲突保护
        NotifyExternalChanges({ rel });
        return false;
    }
    if (m_uiReady && m_ui && ActiveIndex() == idx) SaveActiveCursor();
    std::string e;
    const ReloadResult r = ReloadBufferFromDisk(b, e);
    if (r != ReloadResult::Loaded) {
        // 缺失/解码失败等异常保守退回外部提示，不丢缓冲
        NotifyExternalChanges({ rel });
        return false;
    }
    RemovePendingExternal(rel);
    m_externalPromptDirty = true;
    if (!m_saveConflictRel.empty() && SameRelKey(m_saveConflictRel, rel)) {
        ClearSaveConflictState();
        RestoreSuppressedConfirm();
    }
    RefreshTabs();
    if (m_uiReady) RefreshEditor();
    RefreshStatus();
    NotifyDirty();
    if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
    return true;
}

bool CodeEditor::HasPendingExternalChanges() const {
    return !m_pendingExternal.empty();
}

std::vector<std::string> CodeEditor::PendingExternalFiles() const {
    return m_pendingExternal;
}

bool CodeEditor::IsExternalChangePromptOpen() const {
    return !m_pendingExternal.empty() && m_externalDlg.IsValid() &&
           m_externalDlg.GetBool(PropertyNames::kPopupVisible);
}

bool CodeEditor::IsExternallyChanged(const std::string& relPath) const {
    if (!m_projectOpened) return false;
    std::string rel, abs, err;
    if (!NormalizePath(relPath, true, rel, abs, err)) return false;
    const int idx = FindTabByRel(rel);
    if (idx < 0) return false;
    const Buffer& b = m_tabs[(std::size_t)idx];
    return b.externalChanged || b.externalPending || b.externalMissing;
}

void CodeEditor::ResolveExternalReloadAll() {
    if (!m_projectOpened) return;
    if (m_pendingExternal.empty()) {
        if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
        return;
    }
    if (m_uiReady && m_ui) SaveActiveCursor();
    const std::vector<std::string> pending = m_pendingExternal;
    int reloaded = 0;
    int missing = 0;
    std::vector<std::string> failures;
    bool clearedConflict = false;
    for (const auto& rel : pending) {
        const int idx = FindTabByRel(rel);
        if (idx < 0) {
            RemovePendingExternal(rel);
            continue;
        }
        Buffer& b = m_tabs[(std::size_t)idx];
        std::string e;
        const ReloadResult r = ReloadBufferFromDisk(b, e);
        RemovePendingExternal(rel);
        if (r == ReloadResult::Loaded) {
            ++reloaded;
            if (!m_saveConflictRel.empty() && SameRelKey(m_saveConflictRel, rel)) {
                ClearSaveConflictState();
                clearedConflict = true;
            }
        } else if (r == ReloadResult::Missing) {
            ++missing;
        } else {
            failures.push_back(rel + u8": " + (e.empty() ? std::string(u8"重新加载失败") : e));
        }
    }
    for (auto& b : m_tabs) b.externalPending = false;
    m_pendingExternal.clear();
    m_externalPromptDirty = true;
    RefreshTabs();
    if (m_uiReady) RefreshEditor();
    RefreshStatus();
    NotifyDirty();
    std::string note;
    if (failures.empty() && missing == 0) {
        note = u8"已全部重新加载外部变更文件（" + std::to_string(reloaded) + u8" 个）";
    } else {
        note = u8"已重新加载 " + std::to_string(reloaded) + u8" 个文件";
        if (missing > 0) note += u8"，缺失保留缓冲 " + std::to_string(missing) + u8" 个";
        if (!failures.empty()) {
            note += u8"，失败 " + std::to_string(failures.size()) + u8" 个：";
            for (std::size_t i = 0; i < failures.size() && i < kMaxFailureDetailCount; ++i) {
                if (i > 0) note += u8"；";
                note += failures[i];
            }
        }
    }
    SetStatusNote(note, !failures.empty() || missing > 0);
    if (clearedConflict) RestoreSuppressedConfirm();
    if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
}

void CodeEditor::ResolveExternalKeepAll() {
    if (!m_projectOpened) return;
    if (m_pendingExternal.empty()) {
        if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
        return;
    }
    if (m_uiReady && m_ui) SaveActiveCursor();
    const std::vector<std::string> pending = m_pendingExternal;
    for (const auto& rel : pending) {
        const int idx = FindTabByRel(rel);
        if (idx >= 0) {
            Buffer& b = m_tabs[(std::size_t)idx];
            b.externalPending = false;
            b.externalChanged = true;
        }
        RemovePendingExternal(rel);
    }
    for (auto& b : m_tabs) b.externalPending = false;
    m_pendingExternal.clear();
    m_externalPromptDirty = true;
    RefreshTabs();
    RefreshStatus();
    NotifyDirty();
    SetStatusNote(u8"已保留本地内容；外部变更保持陈旧标记，后续保存将提示冲突", false);
    if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
}

bool CodeEditor::IsSaveConflictPromptOpen() const {
    return !m_saveConflictRel.empty() && m_saveConflictDlg.IsValid() &&
           m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible);
}

std::string CodeEditor::SaveConflictFile() const {
    return m_saveConflictRel;
}

bool CodeEditor::ConfirmOverwriteSave(std::string& err) {
    err.clear();
    if (m_saveConflictRel.empty()) {
        err = u8"当前没有保存冲突";
        return false;
    }
    const std::string rel = m_saveConflictRel;
    const int idx = FindTabByRel(rel);
    if (idx < 0) {
        ClearSaveConflictState();
        AfterSaveConflictCleared();
        err = u8"冲突文件已关闭：" + rel;
        SetStatusNote(err, true);
        return false;
    }
    Buffer& b = m_tabs[(std::size_t)idx];
    if (IsReadOnlyRel(b.rel)) {
        err = u8"只读/受管文件，禁止保存：" + b.rel;
        m_saveConflictLastError = err;
        m_saveConflictPromptDirty = true;
        SetStatusNote(err, true);
        if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            RefreshSaveConflictText();
            m_saveConflictPromptDirty = false;
        }
        return false;
    }
    if (ActiveIndex() == idx) SaveActiveCursor();
    std::string nrel, nabs, nerr;
    if (!NormalizePath(b.rel, true, nrel, nabs, nerr)) {
        err = nerr.empty() ? (u8"无法解析冲突文件路径：" + b.rel) : nerr;
        m_saveConflictLastError = err;
        m_saveConflictPromptDirty = true;
        SetStatusNote(err, true);
        if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            RefreshSaveConflictText();
            m_saveConflictPromptDirty = false;
        }
        return false;
    }
    std::string werr;
    if (!WriteBufferToDisk(b, nabs, werr)) {
        err = u8"覆盖保存失败：" + (werr.empty() ? std::string(u8"写入磁盘失败") : werr);
        m_saveConflictLastError = err;
        m_saveConflictPromptDirty = true;
        SetStatusNote(err, true);
        if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            RefreshSaveConflictText();
            m_saveConflictPromptDirty = false;
        }
        return false;
    }
    ClearSaveConflictState();
    AfterSaveConflictCleared();
    SetStatusNote(u8"已覆盖保存冲突文件：" + rel, false);
    return true;
}

bool CodeEditor::ConfirmReloadConflict(std::string& err) {
    err.clear();
    if (m_saveConflictRel.empty()) {
        err = u8"当前没有保存冲突";
        return false;
    }
    const std::string rel = m_saveConflictRel;
    const int idx = FindTabByRel(rel);
    if (idx < 0) {
        ClearSaveConflictState();
        AfterSaveConflictCleared();
        err = u8"冲突文件已关闭：" + rel;
        SetStatusNote(err, true);
        return false;
    }
    Buffer& b = m_tabs[(std::size_t)idx];
    if (ActiveIndex() == idx) SaveActiveCursor();
    std::string rerr;
    const ReloadResult r = ReloadBufferFromDisk(b, rerr);
    if (r != ReloadResult::Loaded) {
        if (r == ReloadResult::Missing) {
            // 缺失保守处理：保留缓冲/脏状态与标签，标记缺失；保留冲突框供覆盖保存或取消
            err = rerr.empty() ? (u8"文件在磁盘上不存在，无法重新加载：" + rel) : rerr;
        } else {
            err = u8"重新加载失败：" + (rerr.empty() ? std::string(u8"磁盘内容无法读取或解码") : rerr);
        }
        m_saveConflictLastError = err;
        m_saveConflictPromptDirty = true;
        RefreshTabs();
        if (m_uiReady) RefreshEditor();
        SetStatusNote(err, true);
        if (m_saveConflictDlg.IsValid() && m_saveConflictDlg.GetBool(PropertyNames::kPopupVisible)) {
            RefreshSaveConflictText();
            m_saveConflictPromptDirty = false;
        }
        return false;
    }
    ClearSaveConflictState();
    RefreshTabs();
    if (m_uiReady) RefreshEditor();
    RefreshStatus();
    NotifyDirty();
    AfterSaveConflictCleared();
    SetStatusNote(u8"已从磁盘重新加载并放弃本地修改：" + rel, false);
    return true;
}

void CodeEditor::CancelSaveConflict() {
    if (m_saveConflictRel.empty()) {
        if (IsOpen()) UpdatePromptDialogs(); else HidePromptDialogs();
        return;
    }
    ClearSaveConflictState();
    AfterSaveConflictCleared();
    SetStatusNote(u8"已取消保存冲突，缓冲与磁盘保持不变", false);
}

void CodeEditor::SetFileWrittenNotify(std::function<void(const std::string& rel)> fileWrittenNotify) {
    m_fileWrittenNotify = std::move(fileWrittenNotify);
}

// ───────────────────────── 文件 IO ─────────────────────────

bool CodeEditor::ReadFileBytes(const std::string& absUtf8, std::string& bytes, bool& exists,
                               std::string& err) const {
    bytes.clear();
    exists = false;
    const fs::path io = IoPath(PathFromUtf8(absUtf8));
    std::error_code ec;
    const bool ex = fs::exists(io, ec);
    if (ec) {
        err = "无法访问文件：" + absUtf8;
        return false;
    }
    if (!ex) {
        exists = false;
        return true;
    }
    if (!fs::is_regular_file(io, ec) || ec) {
        err = "目标不是普通文件：" + absUtf8;
        return false;
    }
    const std::uintmax_t sz = fs::file_size(io, ec);
    if (ec) {
        err = "无法读取文件大小：" + absUtf8;
        return false;
    }
    if (sz > (std::uintmax_t)kMaxFileBytes) {
        err = "文件过大（超过 2MB 上限），请使用外部编辑器打开：" + absUtf8;
        return false;
    }
    std::ifstream in(io, std::ios::binary);
    if (!in) {
        err = "无法打开文件：" + absUtf8;
        return false;
    }
    bytes.resize((std::size_t)sz);
    if (sz > 0) {
        in.read(bytes.data(), (std::streamsize)sz);
        const std::streamsize got = in.gcount();
        if (in.bad() || got != (std::streamsize)sz) {
            err = "读取文件失败（文件可能被修改或截断）：" + absUtf8;
            return false;
        }
        bytes.resize((std::size_t)got);
    }
    exists = true;
    return true;
}

bool CodeEditor::AtomicWriteFile(const std::string& absUtf8, const std::string& bytes,
                                 std::string& err) const {
#ifdef _WIN32
    const fs::path abs = PathFromUtf8(absUtf8);
    const fs::path parent = abs.parent_path();
    if (!parent.empty()) {
        const fs::path parentIo = IoPath(parent);
        std::error_code ec;
        if (!fs::exists(parentIo, ec)) {
            ec.clear();
            fs::create_directories(parentIo, ec);
            if (ec) {
                err = "无法创建目录：" + PathToUtf8(parent);
                return false;
            }
        }
    }
    static std::atomic<unsigned long> seq{0};
    const std::wstring targetW = WideLongPath(abs);
    const std::wstring tempW = targetW + L".csed_tmp_" +
        std::to_wstring((unsigned long)GetCurrentProcessId()) + L"_" +
        std::to_wstring(++seq);
    HANDLE h = CreateFileW(tempW.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "无法创建临时文件（目标目录不可写）：" + absUtf8;
        return false;
    }
    bool ok = true;
    std::size_t off = 0;
    while (off < bytes.size()) {
        const DWORD chunk = (DWORD)std::min<std::size_t>(bytes.size() - off, 1024u * 1024u);
        DWORD written = 0;
        if (!WriteFile(h, bytes.data() + off, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        off += (std::size_t)written;
    }
    if (ok && !FlushFileBuffers(h)) ok = false;
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tempW.c_str());
        err = "写入临时文件失败：" + absUtf8;
        return false;
    }
    if (!MoveFileExW(tempW.c_str(), targetW.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(tempW.c_str());
        err = "原子替换文件失败（错误码 " + std::to_string((unsigned long)code) + "）：" + absUtf8;
        return false;
    }
    return true;
#else
    (void)absUtf8;
    (void)bytes;
    err = "当前平台不支持原子写入";
    return false;
#endif
}

// ───────────────────────── 每帧驱动 / 通知 ─────────────────────────

void CodeEditor::Tick(double deltaSeconds) {
    (void)deltaSeconds;
    if (!m_uiReady || !m_ui || !m_canvasArea.IsValid()) return;
    // 工作区尺寸随主窗口/分割条变化：即使当前显示画布页也同步标签栏布局
    const UIRect area = m_canvasArea.GetRect();
    if (area.w > 1.0f && area.h > 1.0f &&
        (std::fabs(area.w - m_lastRootW) > 0.5f || std::fabs(area.h - m_lastRootH) > 0.5f)) {
        Layout();
    }
    if (!IsOpen()) {
        m_prevSaveCombo = false;
        return;
    }
    // 隐藏期间累积的待处理外部变更 / 保存冲突在再次显示后展示
    UpdatePromptDialogs();
    if (m_edit.IsValid() && m_ui) {
        const int idx = ActiveIndex();
        if (idx >= 0) {
            Buffer& b = m_tabs[(std::size_t)idx];
            const int cur = m_ui->EditBoxGetCursorPosition(m_edit);
            if (cur >= 0) b.cursor = std::clamp(cur, 0, (int)b.text.size());
            b.scrollX = m_edit.GetInt(PropertyNames::kScrollX);
            b.scrollY = m_edit.GetInt(PropertyNames::kScrollY);
            if (b.cursor != m_lastStatusCursor) {
                m_lastStatusCursor = b.cursor;
                RefreshStatus();
            }
        }
    }
#ifdef _WIN32
    if (const unsigned char* st = SdlKeyboardState()) {
        const bool ctrl = st[224] != 0 || st[228] != 0;   // LCTRL / RCTRL
        const bool shift = st[225] != 0 || st[229] != 0;  // LSHIFT / RSHIFT
        const bool s = st[22] != 0;                        // SDL_SCANCODE_S
        const bool combo = ctrl && s;
        if (combo && !m_prevSaveCombo) {
            std::string err;
            if (shift) {
                if (SaveAll(err)) SetStatusNote(u8"已保存全部文件", false);
                else SetStatusNote(err.empty() ? u8"保存全部失败" : err, true);
            } else {
                if (SaveCurrent(err)) SetStatusNote(u8"已保存当前文件", false);
                else SetStatusNote(err.empty() ? u8"保存失败" : err, true);
            }
        }
        m_prevSaveCombo = combo;
    }
#endif
}

void CodeEditor::SetDirtyNotify(std::function<void()> dirtyNotify) {
    m_dirtyNotify = std::move(dirtyNotify);
    m_lastNotifiedDirty = AnyDirty();
}

bool CodeEditor::AnyDirty() const {
    for (const auto& b : m_tabs) {
        if (b.dirty) return true;
    }
    return false;
}

void CodeEditor::NotifyDirty() {
    const bool d = AnyDirty();
    if (d != m_lastNotifiedDirty) {
        m_lastNotifiedDirty = d;
        if (m_dirtyNotify) m_dirtyNotify();
    }
}

}  // namespace Designer
