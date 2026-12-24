// EventGlue.h
// CornerstoneDesigner
//
// 阶段 1：生成工程胶水文本（build/generated/event_bindings.h/.c(pp)）。
// 纯生成胶水仅包含回调声明、事件注册与 Tooltip/运行时绑定适配，不包含用户回调函数体。

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace Designer {

// 一条回调入口（对应 .csd metadata.callbackEntries 的一项）。
struct GlueCallbackInfo {
    // 回调函数符号（合法 C 标识符且不与生成胶水/引擎公开符号冲突，全局唯一；
    // 非法/关键字/保留冲突符号在生成时跳过，完整校验由集成侧前置阻断）
    std::string handler;
    std::string kind;      // "event"（默认）或 "tooltip"
};

// 生成 event_bindings.h/.c(pp) 所需输入；向量顺序即生成顺序。
struct GlueBuildInput {
    bool cpp = false;   // false=C 工程（.h/.c）；true=C++ 工程（.h/.cpp）

    // 回调入口：全部有效 handler 生成声明；kind=="event" 的入口在 cs_register_event_actions
    // 中注册为 action；kind=="tooltip" 的入口用于 Tooltip Provider 分派与声明。
    std::vector<GlueCallbackInfo> callbacks;

    // Tooltip 分派表：(controlId, handler)，按控件 id 精确匹配。
    std::vector<std::pair<std::string, std::string>> tooltipBindings;

    // 右键菜单目标：(menuId, targetId)；仅 targetId == benchId 的条目生成画布根 SetPtr。
    std::vector<std::pair<std::string, std::string>> contextMenuTargets;
    std::string benchId;   // 画布 bench 根控件 id
};

// 生成 build/generated/event_bindings.h 文本（UTF-8，不含 BOM；写入方按项目规则补 BOM）。
std::string buildEventBindingsHeader(const GlueBuildInput& input);

// 生成 build/generated/event_bindings.c（cpp=false）或 .cpp（cpp=true）文本（UTF-8，不含 BOM）。
std::string buildEventBindingsSource(const GlueBuildInput& input);

}  // namespace Designer
