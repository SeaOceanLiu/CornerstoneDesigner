// EventGlue.cpp
// CornerstoneDesigner

#include "Designer/EventGlue.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace Designer {
namespace {

constexpr unsigned char kAsciiSpace = 0x20;
constexpr unsigned char kAsciiDel = 0x7f;

struct Decl {
    std::string handler;
    bool tooltip = false;
};

struct Binding {
    std::string controlId;
    std::string handler;
};

struct Model {
    bool cpp = false;
    std::vector<Decl> decls;
    std::vector<std::string> eventHandlers;
    std::vector<Binding> tooltipBindings;
    std::vector<std::string> benchMenus;
    bool hasTooltip = false;
};

bool isAsciiAlpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

bool isCIdentifier(const std::string& s) {
    if (s.empty()) return false;
    const unsigned char first = (unsigned char)s[0];
    if (!(isAsciiAlpha(first) || first == '_')) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (!(isAsciiAlpha(c) || isAsciiDigit(c) || c == '_')) return false;
    }
    static const char* const kKeywords[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do",
        "double", "else", "enum", "extern", "float", "for", "goto", "if",
        "inline", "int", "long", "register", "restrict", "return", "short",
        "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
        "unsigned", "void", "volatile", "while", "_Alignas", "_Alignof",
        "_Atomic", "_Bool", "_Complex", "_Generic", "_Imaginary", "_Noreturn",
        "_Static_assert", "_Thread_local", "alignas", "alignof", "and",
        "and_eq", "asm", "bitand", "bitor", "bool", "catch", "char16_t",
        "char32_t", "class", "compl", "const_cast", "constexpr", "decltype",
        "delete", "dynamic_cast", "explicit", "export", "false", "friend",
        "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr",
        "operator", "or", "or_eq", "private", "protected", "public",
        "reinterpret_cast", "static_assert", "static_cast", "template", "this",
        "thread_local", "throw", "true", "try", "typeid", "typename", "using",
        "virtual", "wchar_t", "xor", "xor_eq"
    };
    for (const char* kw : kKeywords)
        if (s == kw) return false;
    return true;
}

bool isReservedHandlerName(const std::string& s) {
    static const char* const kReserved[] = {
        // 生成胶水自身符号/类型
        "g_inst", "g_ui", "g_cs_host_api",
        "cs_register_event_actions", "cs_apply_runtime_bindings", "cs_tooltip_provider",
        "cs_detail_set_ptr_checked",
        "UITooltipContext", "CsGeneratedHostApi",
        // 引擎公开头 / C++ 已知冲突类型与命名空间
        "Control", "ControlState", "Event", "UICornerstone", "UIWindowFlags",
        "UIEvent", "UIEventType", "UIEventDropFile", "UIEventData", "UIEventCallback",
        "UIInstance", "UIContext", "UIControlHandle", "UIWindowHandle",
        "UIRenderDeviceHandle", "UIInputBackendHandle", "UITextRendererHandle",
        "UIResourceProviderHandle", "UIFontHandle", "UITextHandle", "UITextureHandle",
        "UIActionCallback", "UITooltipProviderCallback", "UIColor", "UIStateColor",
        "UIRect", "UIInstanceConfig", "UIBackendCallbacks", "UIListCellControlLayout",
        "UIDragPayload", "UIDropHint",
        // C/C++ 基础头常见类型、命名空间与入口（与集成侧 d21IsReservedHandlerName 保持一致）
        "main", "std", "NULL", "size_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
        "int8_t", "int16_t", "int32_t", "int64_t", "uintptr_t", "intptr_t",
        "PropertyNames", "bool", "wchar_t", "char16_t", "char32_t", "nullptr", "true",
        "false", "FILE", "printf", "fprintf", "sprintf", "snprintf", "vprintf", "puts",
        "putchar", "fopen", "fclose", "fread", "fwrite", "malloc", "calloc", "realloc",
        "free", "memcpy", "memmove", "memset", "memcmp", "strlen", "strcmp", "strncmp",
        "strcpy", "strncpy", "strcat", "strncat", "strchr", "strstr", "min", "max",
        "abs", "atoi", "atof", "exit", "abort", "assert", "offsetof",
        "INT_MAX", "INT_MIN", "UINT_MAX"
    };
    for (const char* r : kReserved)
        if (s == r) return true;
    if (s.rfind("UICornerstone_", 0) == 0) return true;
    return false;
}

bool isValidHandlerName(const std::string& s) {
    return isCIdentifier(s) && !isReservedHandlerName(s);
}

std::string cString(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '?': out += "\\?"; break;
            default:
                if (c < kAsciiSpace || c == kAsciiDel) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\%03o", (unsigned)c);
                    out += buf;
                } else {
                    out += (char)c;
                }
                break;
        }
    }
    out += '"';
    return out;
}

Model buildModel(const GlueBuildInput& input) {
    Model m;
    m.cpp = input.cpp;
    auto findDecl = [&](const std::string& handler) -> int {
        for (size_t i = 0; i < m.decls.size(); ++i)
            if (m.decls[i].handler == handler) return (int)i;
        return -1;
    };

    for (const auto& cb : input.callbacks) {
        if (!isValidHandlerName(cb.handler)) continue;
        if (cb.handler.compare(0, 6, "_comp_") == 0) continue;   // 占位事件不登记宿主入口
        if (findDecl(cb.handler) >= 0) continue;
        const bool tip = (cb.kind == "tooltip");
        m.decls.push_back({ cb.handler, tip });
        if (!tip) m.eventHandlers.push_back(cb.handler);
    }

    for (const auto& kv : input.tooltipBindings) {
        const std::string& controlId = kv.first;
        const std::string& handler = kv.second;
        if (controlId.empty() || !isValidHandlerName(handler)) continue;
        if (handler.compare(0, 6, "_comp_") == 0) continue;
        bool dup = false;
        for (const auto& b : m.tooltipBindings)
            if (b.controlId == controlId) { dup = true; break; }
        if (dup) continue;   // 重复 controlId：保留首个条目，按顺序匹配
        const int idx = findDecl(handler);
        if (idx < 0) {
            m.decls.push_back({ handler, true });
        } else if (!m.decls[(size_t)idx].tooltip) {
            continue;   // 同符号已按 event 声明，不能按 tooltip 签名调用
        }
        m.tooltipBindings.push_back({ controlId, handler });
    }

    for (const auto& kv : input.contextMenuTargets) {
        const std::string& menuId = kv.first;
        const std::string& targetId = kv.second;
        if (menuId.empty() || targetId.empty()) continue;
        if (input.benchId.empty() || targetId != input.benchId) continue;
        bool dup = false;
        for (const auto& id : m.benchMenus)
            if (id == menuId) { dup = true; break; }
        if (!dup) m.benchMenus.push_back(menuId);
    }

    // tooltipBindings 中的新 handler 已加入 decls；任一 tooltip 声明/绑定存在即生成 Provider。
    m.hasTooltip = false;
    for (const auto& d : m.decls)
        if (d.tooltip) { m.hasTooltip = true; break; }
    if (!m.tooltipBindings.empty()) m.hasTooltip = true;
    return m;
}

void emitDeclarations(std::string& out, const Model& m) {
    for (const auto& d : m.decls) {
        if (d.tooltip)
            out += "const char* " + d.handler + "(const UITooltipContext* ctx);\n";
        else
            out += "void " + d.handler + "(UIControlHandle ctl, void* user);\n";
    }
}

std::string buildCHeader(const Model& m) {
    std::string out;
    out += "/* event_bindings.h - Auto-generated by CornerstoneDesigner (C project). */\n";
    out += u8"/* 纯生成胶水：回调声明与宿主注册接口；用户回调实现位于 src/events.c。 */\n";
    out += "#pragma once\n";
    out += "#include \"UICornerstoneAPI.h\"\n\n";
    out += u8"/* Tooltip 回调 DTO：设计器生成头自定义类型（不是引擎 C ABI 类型）。\n";
    out += u8"   key/defaultText 仅在本次回调期间有效，用户回调不得保存其指针。 */\n";
    out += "typedef struct UITooltipContext {\n";
    out += "    UIInstance instance;\n";
    out += "    UIControlHandle control;\n";
    out += "    const char* key;\n";
    out += "    const char* defaultText;\n";
    out += "} UITooltipContext;\n\n";
    out += u8"/* C 工程宿主函数表（src/main.c 经 LoadLibrary/GetProcAddress 填充）。 */\n";
    out += "typedef struct CsGeneratedHostApi {\n";
    out += "    void (*registerAction)(UIInstance, const char*, UIActionCallback, void*);\n";
    out += "    int (*setPtr)(UIInstance, UIControlHandle, const char*, void*);\n";
    out += "    UIControlHandle (*findControl)(UIInstance, const char*);\n";
    out += "    UIControlHandle (*getRoot)(UIInstance);\n";
    out += "    const char* (*getControlId)(UIInstance, UIControlHandle);\n";
    out += "    int (*setTooltipProvider)(UIInstance, UITooltipProviderCallback, void*);\n";
    out += "} CsGeneratedHostApi;\n\n";
    out += "extern UIInstance g_inst;\n\n";
    out += u8"/* 回调声明（定义于 src/events.c） */\n";
    emitDeclarations(out, m);
    out += "\n";
    out += "int cs_register_event_actions(UIInstance inst, const CsGeneratedHostApi* api);\n";
    out += "int cs_apply_runtime_bindings(UIInstance inst, const CsGeneratedHostApi* api);\n";
    return out;
}

std::string buildCppHeader(const Model& m) {
    std::string out;
    out += "// event_bindings.h - Auto-generated by CornerstoneDesigner (C++ Binding project).\n";
    out += u8"// 纯生成胶水：回调声明与宿主注册接口；用户回调实现位于 src/events.cpp。\n";
    out += "#pragma once\n";
    out += "#include \"UICornerstoneAPI.h\"\n\n";
    out += "namespace UICornerstone { class UICornerstone; }\n\n";
    out += u8"// Tooltip 回调 DTO：设计器生成头自定义类型（不是引擎 Binding 的 TooltipContext）。\n";
    out += u8"// key/defaultText 仅在本次回调期间有效，用户回调不得保存其指针。\n";
    out += "struct UITooltipContext {\n";
    out += "    UIInstance instance;\n";
    out += "    UIControlHandle control;\n";
    out += "    const char* key;\n";
    out += "    const char* defaultText;\n";
    out += "};\n\n";
    out += "extern UICornerstone::UICornerstone* g_ui;\n\n";
    out += u8"// 回调声明（定义于 src/events.cpp）\n";
    emitDeclarations(out, m);
    out += "\n";
    out += "int cs_register_event_actions(UICornerstone::UICornerstone* ui);\n";
    out += "int cs_apply_runtime_bindings(UICornerstone::UICornerstone* ui);\n";
    return out;
}

std::string buildCSource(const Model& m) {
    std::string out;
    out += "/* event_bindings.c - Auto-generated by CornerstoneDesigner (C project). */\n";
    out += u8"/* 纯生成胶水：事件 action 注册、全局上下文赋值、Tooltip Provider 适配、运行时绑定。 */\n";
    out += "#include \"event_bindings.h\"\n";
    out += "#include <limits.h>\n";
    out += "#include <stddef.h>\n";
    out += "#include <string.h>\n\n";

    if (m.hasTooltip) {
        out += u8"/* 宿主函数表指针（仅在 cs_register_event_actions 中赋值；供 Tooltip Provider 反查控件 id）。 */\n";
        out += "static const CsGeneratedHostApi* g_cs_host_api = NULL;\n\n";
        out += u8"/* 引擎 UITooltipProviderCallback 适配：按控件 id 分派到设计器 Tooltip 回调。\n";
        out += u8"   返回 0=保持默认、-1=抑制、>0=替换（所需长度含 NUL；cap 不足时不写 out，由引擎扩容重试）。 */\n";
        out += "static int cs_tooltip_provider(void* user, UIControlHandle control,\n";
        out += "                               const char* key, const char* defaultText,\n";
        out += "                               char* out, int cap) {\n";
        out += "    const char* (*tip_cb)(const UITooltipContext*) = NULL;\n";
        out += "    const char* id;\n";
        out += "    const char* text = NULL;\n";
        out += "    UITooltipContext tip;\n";
        out += "    (void)user;\n";
        out += "    if (!control || !g_inst || !g_cs_host_api || !g_cs_host_api->getControlId) return 0;\n";
        out += "    id = g_cs_host_api->getControlId(g_inst, control);\n";
        out += "    if (!id || !id[0]) return 0;\n";
        for (size_t i = 0; i < m.tooltipBindings.size(); ++i) {
            if (i == 0) out += "    if (strcmp(id, ";
            else out += "    } else if (strcmp(id, ";
            out += cString(m.tooltipBindings[i].controlId) + ") == 0) {\n";
            out += "        tip_cb = " + m.tooltipBindings[i].handler + ";\n";
        }
        if (!m.tooltipBindings.empty()) out += "    }\n";
        out += "    if (!tip_cb) return 0;\n";
        out += "    tip.instance = g_inst;\n";
        out += "    tip.control = control;\n";
        out += "    tip.key = key ? key : \"\";\n";
        out += "    tip.defaultText = defaultText ? defaultText : \"\";\n";
        out += "    text = tip_cb(&tip);\n";
        out += "    if (!text) return 0;\n";
        out += "    if (!text[0]) return -1;\n";
        out += "    {\n";
        out += "        size_t len = strlen(text);\n";
        out += "        int need;\n";
        out += "        if (len >= (size_t)INT_MAX) return 0;\n";
        out += "        need = (int)len + 1;\n";
        out += "        if (cap <= 0 || cap < need || !out) return need;\n";
        out += "        memcpy(out, text, (size_t)need);\n";
        out += "        return need;\n";
        out += "    }\n";
        out += "}\n\n";
    }

    out += "int cs_register_event_actions(UIInstance inst, const CsGeneratedHostApi* api) {\n";
    if (m.hasTooltip) out += "    UIInstance prev_inst;\n";
    out += "    if (!inst || !api) return 0;\n";
    if (!m.eventHandlers.empty())
        out += "    if (!api->registerAction) return 0;\n";
    if (m.hasTooltip)
        out += "    if (!api->setTooltipProvider || !api->getControlId) return 0;\n";
    if (m.hasTooltip) out += "    prev_inst = g_inst;\n";
    out += "    g_inst = inst;\n";
    if (!m.eventHandlers.empty()) {
        for (const auto& h : m.eventHandlers)
            out += "    api->registerAction(inst, " + cString(h) + ", " + h + ", NULL);\n";
    }
    if (m.hasTooltip) {
        out += "    if (!api->setTooltipProvider(inst, cs_tooltip_provider, NULL)) {\n";
        out += "        g_inst = prev_inst;\n";
        out += "        return 0;\n";
        out += "    }\n";
        out += "    g_cs_host_api = api;\n";
    }
    out += "    return 1;\n";
    out += "}\n\n";

    out += "int cs_apply_runtime_bindings(UIInstance inst, const CsGeneratedHostApi* api) {\n";
    if (m.benchMenus.empty()) {
        out += "    (void)inst;\n";
        out += "    (void)api;\n";
        out += "    return 1;\n";
    } else {
        out += "    UIControlHandle root;\n";
        out += "    UIControlHandle menu;\n";
        out += "    if (!inst || !api) return 0;\n";
        out += "    if (!api->getRoot || !api->findControl || !api->setPtr) return 0;\n";
        out += "    root = api->getRoot(inst);\n";
        out += "    if (!root) return 0;\n";
        for (const auto& mid : m.benchMenus) {
            out += "    menu = api->findControl(inst, " + cString(mid) + ");\n";
            out += "    if (!menu) return 0;\n";
            out += "    if (!api->setPtr(inst, root, \"context-menu\", menu)) return 0;\n";
        }
        out += "    return 1;\n";
    }
    out += "}\n";
    return out;
}

std::string buildCppSource(const Model& m) {
    std::string out;
    out += "// event_bindings.cpp - Auto-generated by CornerstoneDesigner (C++ Binding project).\n";
    out += u8"// 纯生成胶水：事件 action 注册、全局上下文赋值、Tooltip Provider 适配、运行时绑定。\n";
    out += "#include \"event_bindings.h\"\n";
    out += "#include \"UICornerstone.h\"\n";
    out += "#include \"Control.h\"\n";
    out += "#include \"UICornerstoneAPI.h\"\n";
    out += "#include <string>\n\n";

    if (!m.benchMenus.empty()) {
        out += "namespace {\n";
        out += u8"// CR20261220001：新 Binding 的 Control::SetPtr 返回 bool；旧工程 sdk/binding 头返回 void 时保持编译兼容。\n";
        out += "template <typename T>\n";
        out += "auto cs_detail_set_ptr_checked(T& control, const char* prop, void* value, int)\n";
        out += "    -> decltype(static_cast<bool>(control.SetPtr(prop, value))) {\n";
        out += "    return static_cast<bool>(control.SetPtr(prop, value));\n";
        out += "}\n";
        out += "template <typename T>\n";
        out += "bool cs_detail_set_ptr_checked(T& control, const char* prop, void* value, long) {\n";
        out += "    control.SetPtr(prop, value);\n";
        out += "    return true;\n";
        out += "}\n";
        out += "}  // namespace\n\n";
    }

    out += "int cs_register_event_actions(UICornerstone::UICornerstone* ui) {\n";
    if (m.hasTooltip) out += "    UICornerstone::UICornerstone* prev_ui;\n";
    out += "    if (!ui) return 0;\n";
    if (m.hasTooltip) out += "    prev_ui = g_ui;\n";
    out += "    g_ui = ui;\n";
    for (const auto& h : m.eventHandlers) {
        out += "    ui->RegisterAction(" + cString(h) + ", [](Control c) {\n";
        out += "        try {\n";
        out += "            " + h + "(c.Handle(), nullptr);\n";
        out += "        } catch (...) {\n";
        out += "        }\n";
        out += "    });\n";
    }
    if (m.hasTooltip) {
        out += "    if (!ui->SetTooltipProvider([](const UICornerstone::UICornerstone::TooltipContext& ctx,\n";
        out += "                                      std::string& out) -> UICornerstone::UICornerstone::TooltipResult {\n";
        out += "        try {\n";
        out += "            const std::string id = ctx.control.IsValid() ? ctx.control.GetId() : std::string();\n";
        out += "            if (id.empty()) return UICornerstone::UICornerstone::TooltipResult::Keep;\n";
        out += "            const char* (*tipCb)(const UITooltipContext*) = nullptr;\n";
        for (size_t i = 0; i < m.tooltipBindings.size(); ++i) {
            if (i == 0) out += "            if (id == ";
            else out += "            } else if (id == ";
            out += cString(m.tooltipBindings[i].controlId) + ") {\n";
            out += "                tipCb = " + m.tooltipBindings[i].handler + ";\n";
        }
        if (!m.tooltipBindings.empty()) out += "            }\n";
        out += "            if (!tipCb) return UICornerstone::UICornerstone::TooltipResult::Keep;\n";
        out += "            UITooltipContext tip;\n";
        out += "            tip.instance = g_ui ? g_ui->Handle() : nullptr;\n";
        out += "            tip.control = ctx.control.IsValid() ? ctx.control.Handle() : nullptr;\n";
        out += "            tip.key = ctx.key.c_str();\n";
        out += "            tip.defaultText = ctx.defaultText.c_str();\n";
        out += "            const char* text = tipCb(&tip);\n";
        out += "            if (!text) return UICornerstone::UICornerstone::TooltipResult::Keep;\n";
        out += "            if (!text[0]) return UICornerstone::UICornerstone::TooltipResult::Suppress;\n";
        out += "            out = text;\n";
        out += "            return UICornerstone::UICornerstone::TooltipResult::Replace;\n";
        out += "        } catch (...) {\n";
        out += "            return UICornerstone::UICornerstone::TooltipResult::Keep;\n";
        out += "        }\n";
        out += "    })) {\n";
        out += "        g_ui = prev_ui;\n";
        out += "        return 0;\n";
        out += "    }\n";
    }
    out += "    return 1;\n";
    out += "}\n\n";

    out += "int cs_apply_runtime_bindings(UICornerstone::UICornerstone* ui) {\n";
    if (m.benchMenus.empty()) {
        out += "    (void)ui;\n";
        out += "    return 1;\n";
    } else {
        out += "    if (!ui) return 0;\n";
        out += u8"    // CR20261220001：检查 SetPtr 返回值；旧工程 void 头由兼容包装视为成功（仍保留 Root/FindControl 预检）。\n";
        out += "    Control root = ui->Root();\n";
        out += "    if (!root.IsValid()) return 0;\n";
        out += "    Control menu;\n";
        for (const auto& mid : m.benchMenus) {
            out += "    menu = ui->FindControl(" + cString(mid) + ");\n";
            out += "    if (!menu.IsValid()) return 0;\n";
            out += "    if (!cs_detail_set_ptr_checked(root, \"context-menu\", menu.Handle(), 0)) return 0;\n";
        }
        out += "    return 1;\n";
    }
    out += "}\n";
    return out;
}

}  // namespace

std::string buildEventBindingsHeader(const GlueBuildInput& input) {
    const Model m = buildModel(input);
    return m.cpp ? buildCppHeader(m) : buildCHeader(m);
}

std::string buildEventBindingsSource(const GlueBuildInput& input) {
    const Model m = buildModel(input);
    return m.cpp ? buildCppSource(m) : buildCSource(m);
}

}  // namespace Designer
