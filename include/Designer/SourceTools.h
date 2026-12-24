// SourceTools.h
// CornerstoneDesigner
//
// 源码文件工具（design 21 阶段 1 T2）：
// - UTF-8 路径安全 I/O、Windows 长路径（\\?\）与临时文件原子替换写
// - UTF-8 BOM / CRLF / CR 读取规范化（内存统一 '\n'）与保存还原
// - C/C++ 顶层函数定义扫描（跳过行/块注释、字符串/字符字面量、预处理行）
// - event/tooltip 回调签名匹配与默认函数桩文本
// - 用户回调文件：读最新磁盘仅末尾追加缺失桩；空/默认桩精确删除（引用检查 + 并发 hash 重试）

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace Designer {

enum class CallbackKind { Event, Tooltip };

// 源码文档：text 为规范化文本（无 UTF-8 BOM，换行统一 '\n'）。
// 默认值（utf8Bom=true, crlf=false）适合新写源码文件；读取已有文件时按原文件状态回填，
// 写回时保持已有文件的 BOM/换行状态。
struct SourceDocument {
    std::string text;
    bool utf8Bom = true;
    bool crlf = false;
};

// 顶层函数定义（偏移均相对传入的文本；通常为 SourceDocument.text）。
struct SourceFunction {
    std::string name;
    std::string returnType;    // 函数名之前的返回类型/声明符文本（trim）
    std::string parameters;    // 括号内参数原文（trim，保留内部空白/注释）
    std::size_t nameOffset = 0;
    std::size_t defStart = 0;  // 定义起点：签名首 token 字节偏移
    std::size_t defEnd = 0;    // 定义终点：匹配的结束 '}' 之后（删除范围终点）
    std::size_t bodyStart = 0; // '{' 之后：函数体内容起点
    std::size_t bodyEnd = 0;   // 结束 '}' 的偏移：函数体内容终点
    int line = 1;              // 定义起点所在行号（1 基）
};

// 删除默认桩函数的结果。
struct DeleteStubResult {
    bool deleted = false;       // 已从源码删除函数定义
    bool found = false;         // 找到顶层函数定义（最后一次尝试）
    bool keptNonDefault = false; // 函数体非空/非默认桩，保留源码
    bool keptReferenced = false; // 其余源码仍引用该符号，保留源码
    bool conflict = false;      // 多次并发修改冲突，放弃写入
    bool error = false;         // I/O、编码或写入错误
    std::string reason;         // 中文说明
};

// 标识符 / UTF-8 校验。
bool isValidCIdentifier(const std::string& name);
bool isValidUtf8(const std::string& bytes);

// 文档 I/O（UTF-8 路径 + 长路径安全；writeSourceDocument 使用临时文件原子替换）。
bool readSourceDocument(const std::string& path, SourceDocument& out, std::string& err);
bool writeSourceDocument(const std::string& path, const SourceDocument& doc, std::string& err);

// 顶层函数定义扫描（只匹配全局作用域定义，非声明/非调用/非成员；支持 extern "C" 块）。
std::vector<SourceFunction> listFunctions(const std::string& text);
// 唯一查找指定名称的定义；未找到或同名多定义返回 false 并给出原因。
bool findFunctionDefinition(const std::string& text, const std::string& name,
                            SourceFunction& out, std::string& err);

// 回调签名匹配：同时校验返回类型与参数（忽略注释/空白/换行；参数名可变；
// 允许 typedef/const 差异；不匹配时 reason 为中文原因）。
// - event 返回类型必须为 void（允许 static/inline/extern、extern "C"、属性等前缀/说明符）；
// - tooltip 返回类型必须为 const char* 或 char const*。
bool matchEventSignature(const SourceFunction& fn, std::string& reason);
bool matchTooltipSignature(const SourceFunction& fn, std::string& reason);
// 便捷重载：显式传入返回类型文本与参数文本。
bool matchEventSignature(const std::string& returnType, const std::string& parameters, std::string& reason);
bool matchTooltipSignature(const std::string& returnType, const std::string& parameters, std::string& reason);
bool matchCallbackSignature(const SourceFunction& fn, CallbackKind kind, std::string& reason);

// 默认函数桩文本：规范化 LF、无 BOM、末尾含换行。
// 新文件由 appendMissingStub 写入 UTF-8 BOM；也可用默认 SourceDocument（utf8Bom=true）写出。
std::string defaultStubText(const std::string& handler, CallbackKind kind);

// 读取磁盘最新内容：若已有函数定义直接返回 true（不重写、appended=false）；
// 空文件（0 字节，含新建文件）按新源码文件补 UTF-8 BOM 后写入桩；已有非空文件保留
// 全部既有字节/BOM/换行风格，末尾按空行分隔追加缺失桩并原子写回。
// 读后写前发生并发修改会重新读取重试；多次竞争返回 false 并给出错误。
bool appendMissingStub(const std::string& path, const std::string& handler, CallbackKind kind,
                       std::string& err, bool* appended = nullptr);

// 删除空白/未改写默认桩且返回类型/参数签名匹配的函数定义（含一个相邻空行分隔）；
// 非空/含用户注释或语句/签名不符/引用/无法确认/并发改为非空时保留函数并返回 deleted=false。
// 注意（调用方责任）：本 API 只检查被删除文件自身的剩余文本；调用方必须先扫描工程范围
// 其他用户源码（排除 build/generated 等生成胶水及该符号自身声明/定义），确认无引用后再调用。
DeleteStubResult deleteDefaultStubIfUnused(const std::string& path, const std::string& handler);

// 按 ASCII 标识符词边界在文本中查找符号（供引用检查/占位检查）。
bool sourceContainsIdentifier(const std::string& text, const std::string& identifier);

}  // namespace Designer
