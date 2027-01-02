// CodeSyntax.h
// CornerstoneDesigner - 阶段 3：C/C++ / JSON 词法分析与样式定义（设计 21 §8.3）
// 引擎 code-editor 只接收字节区间 span/样式名并渲染；这里负责把源码/JSON 切分为样式区间。

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Designer {
namespace CodeSyntax {

struct HighlightSpan {
    std::uint32_t start = 0;   // UTF-8 字节偏移 [start, end)
    std::uint32_t end = 0;
    std::string styleName;     // 对应可加载样式定义中的样式名
};

enum class Language {
    Cpp,
    Json,
};

// 代码高亮样式定义 JSON（v1，仅 foreground）；按当前主题背景选择亮色或暗色配色。
std::string CppStyleDefsJson(bool light);
std::string JsonStyleDefsJson(bool light);
std::string StyleDefsJson(Language language, bool light);
Language LanguageForPath(const std::string& relPath);

// 对规范化为 LF 的 UTF-8 源码做轻量词法分析，返回有序、不重叠的样式区间。
std::vector<HighlightSpan> HighlightCpp(const std::string& text);
std::vector<HighlightSpan> HighlightJson(const std::string& text);
std::vector<HighlightSpan> Highlight(Language language, const std::string& text);

}  // namespace CodeSyntax
}  // namespace Designer
