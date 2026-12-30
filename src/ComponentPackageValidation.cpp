// ComponentPackageValidation.cpp
// CornerstoneDesigner - 设计 19 阶段 A/G：标准组件包严格校验实现
// 与引擎 CR20261228001 `ComponentValidation` / `StrictJson` 的校验口径对齐。

#include "Designer/ComponentPackageValidation.h"

#include "Designer/UnicodeNameCategories.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <set>

namespace Designer {
namespace ComponentPackageValidation {

namespace {

using json = nlohmann::json;

namespace keys {
constexpr const char* kComponents = "components";
constexpr const char* kProps = "props";
constexpr const char* kParts = "parts";
constexpr const char* kTemplate = "template";
constexpr const char* kType = "type";
constexpr const char* kChildren = "children";
constexpr const char* kTabs = "tabs";
constexpr const char* kPage = "page";
constexpr const char* kLeadingControl = "leadingControl";
constexpr const char* kTrailingControl = "trailingControl";
constexpr const char* kEditorControl = "editorControl";
constexpr const char* kCellControls = "cellControls";
constexpr const char* kControl = "control";
constexpr const char* kEvents = "events";
constexpr const char* kBind = "bind";
constexpr const char* kSchema = "schema";
constexpr const char* kInclude = "include";
constexpr const char* kExclude = "exclude";
constexpr const char* kPropertyMap = "propertyMap";
constexpr const char* kPanel = "panel";
constexpr const char* kImage = "image";
constexpr const char* kImageResource = "image-resource";
constexpr const char* kChecked = "checked";
constexpr const char* kCheckState = "check-state";
}  // namespace keys

// 内建控件类型全集 27 项 + 历史别名 image-button（保留占用且可作为布局类型）
const char* const kReservedNames[] = {
    "label", "button", "edit-box", "combo-box", "text-area", "code-editor",
    "check-box", "progress-bar", "slider", "scroll-bar", "panel", "win-frame",
    "color-picker", "popup", "confirm-popup", "dialog", "context-menu", "menu-bar",
    "numeric-up-down", "splitter", "tree-view", "list-view", "tab-control", "image",
    "animation", "shape", "status-bar", "image-button"
};

bool isReservedControlType(const std::string& name) {
    for (const char* s : kReservedNames)
        if (name == s) return true;
    return false;
}

bool isValidUtf8(const std::string& s) {
    std::size_t i = 0;
    const std::size_t n = s.size();
    while (i < n) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80u) { ++i; continue; }
        int len = 0;
        std::uint32_t cp = 0;
        if (b >= 0xC2u && b <= 0xDFu) { len = 2; cp = b & 0x1Fu; }
        else if (b >= 0xE0u && b <= 0xEFu) { len = 3; cp = b & 0x0Fu; }
        else if (b >= 0xF0u && b <= 0xF4u) { len = 4; cp = b & 0x07u; }
        else return false;
        if (i + static_cast<std::size_t>(len) > n) return false;
        for (int k = 1; k < len; ++k) {
            const unsigned char c =
                static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
            if ((c & 0xC0u) != 0x80u) return false;
            cp = (cp << 6u) | (c & 0x3Fu);
        }
        if (len == 2 && cp < 0x80u) return false;
        if (len == 3 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) return false;
        if (len == 4 && (cp < 0x10000u || cp > 0x10FFFFu)) return false;
        i += static_cast<std::size_t>(len);
    }
    return true;
}

bool decodeStrictUtf8(const std::string& s, std::vector<std::uint32_t>& cps) {
    cps.clear();
    std::size_t i = 0;
    const std::size_t n = s.size();
    while (i < n) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80u) { cps.push_back(b); ++i; continue; }
        int len = 0;
        std::uint32_t cp = 0;
        if (b >= 0xC2u && b <= 0xDFu) { len = 2; cp = b & 0x1Fu; }
        else if (b >= 0xE0u && b <= 0xEFu) { len = 3; cp = b & 0x0Fu; }
        else if (b >= 0xF0u && b <= 0xF4u) { len = 4; cp = b & 0x07u; }
        else return false;
        if (i + static_cast<std::size_t>(len) > n) return false;
        for (int k = 1; k < len; ++k) {
            const unsigned char c =
                static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
            if ((c & 0xC0u) != 0x80u) return false;
            cp = (cp << 6u) | (c & 0x3Fu);
        }
        if (len == 2 && cp < 0x80u) return false;
        if (len == 3 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) return false;
        if (len == 4 && (cp < 0x10000u || cp > 0x10FFFFu)) return false;
        cps.push_back(cp);
        i += static_cast<std::size_t>(len);
    }
    return true;
}

bool isValidComponentName(const std::string& name, std::string* err) {
    std::vector<std::uint32_t> cps;
    if (!decodeStrictUtf8(name, cps)) {
        if (err) *err = u8"不是合法 UTF-8";
        return false;
    }
    if (cps.empty() || cps.size() > 64) {
        if (err) *err = u8"长度必须为 1–64 个 Unicode 码点";
        return false;
    }
    bool prevUnderscore = false;
    for (std::uint32_t cp : cps) {
        if (cp < 0x80u) {
            const bool ok = (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
                            (cp >= '0' && cp <= '9') || cp == '_' || cp == '-';
            if (!ok) {
                if (err) *err = u8"包含不允许的 ASCII 字符";
                return false;
            }
            if (cp == '_' && prevUnderscore) {
                if (err) *err = u8"不得包含连续下划线 __";
                return false;
            }
            prevUnderscore = (cp == '_');
        } else {
            if (!UnicodeNameCategories::isLnm(cp)) {
                if (err) *err = u8"包含不允许的非 ASCII 字符";
                return false;
            }
            prevUnderscore = false;
        }
    }
    if (isReservedControlType(name)) {
        if (err) *err = u8"与内建控件类型同名";
        return false;
    }
    return true;
}

bool isValidPartToken(const std::string& token) {
    if (token.empty()) return false;
    if (token.find('.') != std::string::npos ||
        token.find("__") != std::string::npos ||
        token.find('/') != std::string::npos ||
        token.find('\\') != std::string::npos)
        return false;
    return true;
}

bool isPlaceholderValue(const json& v) {
    if (!v.is_string()) return false;
    const std::string s = v.get<std::string>();
    return s.size() >= 4 && s.rfind("{{", 0) == 0 &&
           s.rfind("}}") == s.size() - 2;
}

std::string ptrEscape(const std::string& key) {
    std::string out;
    out.reserve(key.size() + 4);
    for (char c : key) {
        if (c == '~') out += "~0";
        else if (c == '/') out += "~1";
        else out.push_back(c);
    }
    return out;
}

std::string ptrJoin(const std::string& base, const std::string& key) {
    return base + "/" + ptrEscape(key);
}

std::string ptrIndex(const std::string& base, std::size_t idx) {
    return base + "/" + std::to_string(idx);
}

bool strictPathMatches(const PartTypeSpec& spec, const std::string& path) {
    if (path.empty()) return false;
    for (const auto& f : spec.fields) {
        if (f.path.empty()) continue;
        if (path == f.path) return true;
        if (path.size() > f.path.size() &&
            path.compare(0, f.path.size(), f.path) == 0 &&
            path[f.path.size()] == '.')
            return true;
    }
    return false;
}

const PartFieldSpec* findPartField(const PartTypeSpec& spec, const std::string& path) {
    for (const auto& f : spec.fields)
        if (f.path == path) return &f;
    return nullptr;
}

const PartTypeSpec* findPartType(const std::vector<PartTypeSpec>& catalog,
                                 const std::string& schema) {
    for (const auto& t : catalog)
        if (t.schema == schema) return &t;
    return nullptr;
}

bool pathMatchesArray(const json& arr, const std::string& path) {
    if (!arr.is_array()) return false;
    for (const auto& e : arr) {
        if (!e.is_string()) continue;
        const std::string p = e.get<std::string>();
        if (path == p) return true;
        if (path.size() > p.size() && path.compare(0, p.size(), p) == 0 &&
            path[p.size()] == '.')
            return true;
    }
    return false;
}

bool descriptorAllowed(const json& ec, const std::string& path) {
    if (ec.contains(keys::kExclude) && ec[keys::kExclude].is_array() &&
        pathMatchesArray(ec[keys::kExclude], path))
        return false;
    if (ec.contains(keys::kInclude) && ec[keys::kInclude].is_array() &&
        pathMatchesArray(ec[keys::kInclude], path))
        return true;
    return false;
}

bool isColorValue(const json& v) {
    if (isPlaceholderValue(v)) return true;
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s.size() != 7 && s.size() != 9) return false;
        if (s[0] != '#') return false;
        for (std::size_t i = 1; i < s.size(); ++i) {
            const char c = s[i];
            const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                             (c >= 'A' && c <= 'F');
            if (!hex) return false;
        }
        return true;
    }
    if (v.is_object()) {
        for (const char* k : {"r", "g", "b"}) {
            if (!v.contains(k) || !(v[k].is_number_integer() || v[k].is_number_unsigned()))
                return false;
        }
        return true;
    }
    return false;
}

struct LeafIssue {
    std::string path;
    std::string message;
};

void addLeafIssue(std::vector<LeafIssue>& out, const std::string& path,
                  const std::string& msg) {
    LeafIssue issue;
    issue.path = path;
    issue.message = msg;
    out.push_back(std::move(issue));
}

void validateColorsValue(const json& colors, const json& ec, const std::string& ptr,
                         const std::string& typeRef, std::vector<LeafIssue>& issues) {
    static const char* kGroups[] = {"background", "border", "text", "text-shadow"};
    static const char* kStates[] = {"normal", "hover", "pressed", "disabled"};
    static const unsigned kStateBits[] = {1u, 2u, 4u, 8u};
    if (!colors.is_object()) {
        addLeafIssue(issues, ptr, u8"colors 必须是 object");
        return;
    }
    auto allowedMask = [&](const std::string& group) -> unsigned {
        if (typeRef == "#/$defs/colors-input") {
            if (group == "background" || group == "border") return 1u | 2u | 8u;
            if (group == "text") return 1u;
            return 0u;
        }
        if (typeRef == "#/$defs/colors-3state")
            return (group == "background" || group == "border") ? (1u | 2u | 8u) : 0u;
        if (typeRef == "#/$defs/colors-3full") return 1u | 2u | 8u;
        return 15u;
    };
    bool anyProvidedAllowed = false;
    for (auto it = colors.begin(); it != colors.end(); ++it) {
        bool known = false;
        for (const char* g : kGroups) if (it.key() == g) { known = true; break; }
        if (!known) {
            addLeafIssue(issues, ptr + "/" + ptrEscape(it.key()), u8"未知 colors 分组");
            continue;
        }
        const unsigned mask = allowedMask(it.key());
        if (mask == 0u) {
            addLeafIssue(issues, ptr + "/" + ptrEscape(it.key()),
                         u8"该 colors 类型不允许此分组: " + it.key());
            continue;
        }
        const std::string base = "colors." + it.key();
        const json& gv = it.value();
        if (gv.is_string()) {
            if (!(mask & 1u)) {
                addLeafIssue(issues, ptr + "/" + it.key(),
                             u8"该 colors 分组不允许 normal 状态");
                continue;
            }
            if (!descriptorAllowed(ec, base + ".normal")) continue;
            anyProvidedAllowed = true;
            if (!isColorValue(gv))
                addLeafIssue(issues, ptr + "/" + ptrEscape(it.key()), u8"颜色格式非法");
            continue;
        }
        if (!gv.is_object()) {
            addLeafIssue(issues, ptr + "/" + ptrEscape(it.key()),
                         u8"颜色组必须是 string/object");
            continue;
        }
        for (auto sit = gv.begin(); sit != gv.end(); ++sit) {
            int stateIdx = -1;
            for (int i = 0; i < 4; ++i)
                if (sit.key() == kStates[i]) { stateIdx = i; break; }
            if (stateIdx < 0) {
                addLeafIssue(issues,
                             ptr + "/" + ptrEscape(it.key()) + "/" + ptrEscape(sit.key()),
                             u8"未知颜色状态");
                continue;
            }
            if (!(mask & kStateBits[stateIdx])) {
                addLeafIssue(issues,
                             ptr + "/" + ptrEscape(it.key()) + "/" + ptrEscape(sit.key()),
                             u8"该 colors 类型不允许此状态: " + sit.key());
                continue;
            }
            if (!descriptorAllowed(ec, base + "." + sit.key())) continue;
            anyProvidedAllowed = true;
            if (!isColorValue(sit.value()))
                addLeafIssue(issues,
                             ptr + "/" + ptrEscape(it.key()) + "/" + ptrEscape(sit.key()),
                             u8"颜色格式非法");
        }
    }
    if (!colors.empty() && !anyProvidedAllowed) {
        addLeafIssue(issues, ptr, u8"colors 没有任何允许字段（include/exclude）");
    }
}

bool isKnownPartTypeRef(const std::string& ref) {
    return ref == "#/$defs/colors-full" || ref == "#/$defs/colors-input" ||
           ref == "#/$defs/colors-3state" || ref == "#/$defs/colors-3full" ||
           ref == "#/$defs/font-spec" || ref == "#/$defs/shadow" ||
           ref == "#/$defs/box-shadow";
}

void validateLeafValueInto(const std::string& schema, const json& ec, const json& v,
                           const std::vector<PartTypeSpec>& catalog,
                           const std::string& ptr, std::vector<LeafIssue>& issues) {
    if (!v.is_object()) {
        addLeafIssue(issues, ptr, u8"内嵌部件必须是 object");
        return;
    }
    const PartTypeSpec* partSpec = findPartType(catalog, schema);
    if (!partSpec) {
        addLeafIssue(issues, ptr, u8"part schema 不在 part 类型注册表: " + schema);
        return;
    }
    if (schema == keys::kImage && v.contains(keys::kImage) &&
        v.contains(keys::kImageResource)) {
        addLeafIssue(issues, ptr, u8"image 与 image-resource 互斥");
    }
    if (schema == "check-box" && v.contains(keys::kChecked) &&
        v.contains(keys::kCheckState)) {
        addLeafIssue(issues, ptr, u8"checked 与 check-state 不能同时出现");
    }
    if (v.contains(keys::kParts)) {
        addLeafIssue(issues, ptr, u8"叶/根 part 值不允许 parts");
        return;
    }
    static const char* kAlign9Values[] = {
        "top-left", "mid-left", "bottom-left",
        "top-right", "mid-right", "bottom-right",
        "top-center", "center", "bottom-center"
    };
    for (auto it = v.begin(); it != v.end(); ++it) {
        const std::string key = it.key();
        const std::string fptr = ptr + "/" + ptrEscape(key);
        const json& fv = it.value();
        if (isPlaceholderValue(fv)) continue;
        const PartFieldSpec* fieldDef = findPartField(*partSpec, key);
        if (!fieldDef) {
            addLeafIssue(issues, fptr, u8"字段不在 part 类型注册表: " + key);
            continue;
        }
        const std::string fieldRef = fieldDef->typeRef;
        const bool objectField = isKnownPartTypeRef(fieldRef);
        if (!objectField && !descriptorAllowed(ec, key)) {
            addLeafIssue(issues, fptr, u8"字段不在 include 允许字段表");
            continue;
        }
        if (fieldRef == "#/$defs/color") {
            if (!isColorValue(fv)) addLeafIssue(issues, fptr, u8"颜色格式非法");
            continue;
        }
        if (fieldRef == "#/$defs/align9") {
            if (!fv.is_string()) {
                addLeafIssue(issues, fptr, u8"alignment 必须是 string");
            } else {
                const std::string val = fv.get<std::string>();
                bool ok = false;
                for (const char* e : kAlign9Values)
                    if (val == e) { ok = true; break; }
                if (!ok) addLeafIssue(issues, fptr, u8"枚举非法: " + val);
            }
            continue;
        }
        if (!fieldDef->enumValues.empty()) {
            bool ok = false;
            if (fv.is_string()) {
                const std::string val = fv.get<std::string>();
                for (const auto& ev : fieldDef->enumValues)
                    if (ev == val) { ok = true; break; }
            }
            if (!ok) addLeafIssue(issues, fptr, u8"枚举值非法");
            continue;
        }
        const std::string& ty = fieldDef->type;
        if (ty == "char") {
            if (!fv.is_string() || fv.get<std::string>().size() > 1)
                addLeafIssue(issues, fptr, u8"char 必须是空串或单字节字符");
            continue;
        }
        if (ty == "string") {
            if (!fv.is_string()) addLeafIssue(issues, fptr, u8"期望 string");
            continue;
        }
        if (ty == "number") {
            if (!fv.is_number()) addLeafIssue(issues, fptr, u8"期望 number");
            continue;
        }
        if (ty == "integer") {
            if (!(fv.is_number_integer() || fv.is_number_unsigned()))
                addLeafIssue(issues, fptr, u8"期望 integer");
            continue;
        }
        if (ty == "boolean") {
            if (!fv.is_boolean()) addLeafIssue(issues, fptr, u8"期望 boolean");
            continue;
        }
        if (ty == "color") {
            if (!isColorValue(fv)) addLeafIssue(issues, fptr, u8"颜色格式非法");
            continue;
        }
        if (!objectField) {
            addLeafIssue(issues, fptr, u8"字段类型不支持的 part 字段");
            continue;
        }
        if (key == "colors") {
            validateColorsValue(fv, ec, fptr, fieldRef, issues);
            continue;
        }
        if (key == "font" && fv.is_object()) {
            for (auto fit = fv.begin(); fit != fv.end(); ++fit) {
                const std::string fk = fit.key();
                const std::string sub = "font." + fk;
                if (isPlaceholderValue(fit.value())) continue;
                if (fk != "name" && fk != "size" && fk != "style") {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                 u8"font 未知字段（仅 name/size/style）");
                    continue;
                }
                if (!descriptorAllowed(ec, sub)) {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                 u8"字段不在 include 允许字段表");
                } else if (fk == "name" && !fit.value().is_string()) {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                 u8"font.name 必须是 string");
                } else if (fk == "size" &&
                           !(fit.value().is_number_integer() ||
                             fit.value().is_number_unsigned())) {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                 u8"font.size 必须是 integer");
                } else if (fk == "style") {
                    if (fit.value().is_array()) {
                        for (const auto& sv : fit.value())
                            if (!sv.is_string())
                                addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                             u8"font.style 数组元素必须是 string");
                    } else if (!fit.value().is_string()) {
                        addLeafIssue(issues, fptr + "/" + ptrEscape(fk),
                                     u8"font.style 必须是 string/array");
                    }
                }
            }
            continue;
        }
        if (key == "shadow" && fv.is_object()) {
            for (auto sit = fv.begin(); sit != fv.end(); ++sit) {
                const std::string sk = sit.key();
                const std::string sub = "shadow." + sk;
                if (isPlaceholderValue(sit.value())) continue;
                if (sk != "enabled" && sk != "blur" && sk != "offset") {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(sk),
                                 u8"shadow 未知字段（仅 enabled/offset/blur）");
                    continue;
                }
                if (sk == "offset" && !sit.value().is_object()) {
                    addLeafIssue(issues, fptr + "/offset", u8"shadow.offset 必须是 object");
                    continue;
                }
                if (sk == "offset" && sit.value().is_object()) {
                    for (auto oit = sit.value().begin(); oit != sit.value().end(); ++oit) {
                        const std::string ok = oit.key();
                        const std::string op = "shadow.offset." + ok;
                        if (isPlaceholderValue(oit.value())) continue;
                        if (ok != "x" && ok != "y") {
                            addLeafIssue(issues, fptr + "/offset/" + ptrEscape(ok),
                                         u8"offset 未知字段（仅 x/y）");
                        } else if (!descriptorAllowed(ec, op)) {
                            addLeafIssue(issues, fptr + "/offset/" + ptrEscape(ok),
                                         u8"字段不在 include 允许字段表");
                        } else if (!oit.value().is_number()) {
                            addLeafIssue(issues, fptr + "/offset/" + ptrEscape(ok),
                                         u8"offset 分量必须是 number");
                        }
                    }
                    continue;
                }
                if (!descriptorAllowed(ec, sub)) {
                    addLeafIssue(issues, fptr + "/" + ptrEscape(sk),
                                 u8"字段不在 include 允许字段表");
                    continue;
                }
                if (sk == "enabled" && !sit.value().is_boolean()) {
                    addLeafIssue(issues, fptr + "/enabled", u8"shadow.enabled 必须是 boolean");
                } else if (sk == "blur") {
                    if (!sit.value().is_number()) {
                        addLeafIssue(issues, fptr + "/blur", u8"shadow.blur 必须是 number");
                    } else {
                        const double b = sit.value().get<double>();
                        if (b < 0 || b > 64)
                            addLeafIssue(issues, fptr + "/blur", u8"shadow.blur 超出 [0,64]");
                    }
                }
            }
            continue;
        }
        if (key == "box-shadow" && fv.is_object()) {
            static const char* kFields[] = {"color", "offset-x", "offset-y", "blur", "spread"};
            static const char* kStates[] = {"hover", "pressed", "disabled"};
            auto fieldPath = [](const std::string& state, const std::string& field) {
                return std::string("box-shadow.") +
                       (state.empty() ? "" : state + ".") + field;
            };
            auto anyStateFieldAllowed = [&](const std::string& state) {
                for (const char* f : kFields)
                    if (descriptorAllowed(ec, fieldPath(state, f)))
                        return true;
                return false;
            };
            auto validateState = [&](const json& obj, const std::string& state) {
                for (const char* f : kFields) {
                    if (!obj.contains(f)) continue;
                    const std::string p = fieldPath(state, f);
                    if (!descriptorAllowed(ec, p)) continue;
                    const json& fv2 = obj[f];
                    if (isPlaceholderValue(fv2)) continue;
                    const std::string fpath = fptr + "/" +
                        (state.empty() ? "" : state + "/") + f;
                    if (std::string(f) == "color") {
                        if (!isColorValue(fv2))
                            addLeafIssue(issues, fpath, u8"box-shadow.color 格式非法");
                    } else if (!fv2.is_number()) {
                        addLeafIssue(issues, fpath,
                                     u8"box-shadow 数值字段必须是 number");
                    } else if (std::string(f) == "blur") {
                        const double b = fv2.get<double>();
                        if (b < 0 || b > 64)
                            addLeafIssue(issues, fpath, u8"box-shadow.blur 超出 [0,64]");
                    } else if (std::string(f) == "spread" &&
                               fv2.get<double>() < 0) {
                        addLeafIssue(issues, fpath, u8"box-shadow.spread 不能为负");
                    }
                }
                for (auto oit = obj.begin(); oit != obj.end(); ++oit) {
                    bool known = false;
                    for (const char* f : kFields)
                        if (oit.key() == f) { known = true; break; }
                    if (known) continue;
                    if (state.empty() &&
                        (oit.key() == "hover" || oit.key() == "pressed" ||
                         oit.key() == "disabled"))
                        continue;
                    const std::string p = fieldPath(state, oit.key());
                    if (descriptorAllowed(ec, p))
                        addLeafIssue(issues, fptr + "/" +
                                         (state.empty() ? "" : state + "/") +
                                         ptrEscape(oit.key()),
                                     u8"box-shadow 未知字段");
                }
            };
            validateState(fv, "");
            for (const char* stateName : kStates) {
                if (!fv.contains(stateName)) continue;
                const json& sv = fv[stateName];
                const bool anyAllowed = anyStateFieldAllowed(stateName);
                if (!sv.is_object()) {
                    if (anyAllowed)
                        addLeafIssue(issues, fptr + "/" + stateName,
                                     u8"box-shadow 状态必须是 object");
                    continue;
                }
                validateState(sv, stateName);
            }
            continue;
        }
        addLeafIssue(issues, fptr, u8"字段不在 part 类型注册表对象分支: " + key);
    }
}

class PackageValidator {
public:
    PackageValidator(const json& components,
                     const std::map<std::string, const json*>& externalComponents,
                     const std::vector<PartTypeSpec>& catalog,
                     std::string& err)
        : components_(components), externals_(externalComponents),
          catalog_(catalog), err_(err) {}

    bool run() {
        if (!components_.is_object()) return fail("/components", u8"components 必须是 object");
        if (components_.empty()) return fail("/components", u8"components 不能为空");
        if (components_.size() > Limits::kMaxComponents)
            return fail("/components", u8"组件数量超过上限 1024");
        std::vector<std::string> names;
        names.reserve(components_.size());
        for (auto it = components_.begin(); it != components_.end(); ++it)
            names.push_back(it.key());
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            std::string nameErr;
            if (!isValidComponentName(name, &nameErr))
                return fail(ptrJoin("/components", name),
                            u8"组件名非法: " + (nameErr.empty() ? name : nameErr));
        }
        for (const std::string& name : names) {
            if (!validateComponentDef(name)) return false;
        }
        for (const auto& pending : pendingDefaults_) {
            std::vector<std::string> ancestors;
            if (!validateNestedParts(*pending.partsVal, pending.targetComponent,
                                     pending.path, 0, ancestors))
                return false;
        }
        if (!detectCycles(names)) return false;
        return true;
    }

private:
    struct PartDeclInfo {
        bool componentTarget = false;
        std::string schema;
        const json* descriptor = nullptr;
        const PartTypeSpec* spec = nullptr;
    };
    struct ComponentInfo {
        const json* def = nullptr;
        std::map<std::string, PartDeclInfo> parts;
        std::set<std::string> deps;
    };
    struct PendingDefaultParts {
        std::string targetComponent;
        const json* partsVal = nullptr;
        std::string path;
    };

    const json& components_;
    const std::map<std::string, const json*>& externals_;
    const std::vector<PartTypeSpec>& catalog_;
    std::string& err_;
    std::map<std::string, ComponentInfo> infos_;
    std::vector<PendingDefaultParts> pendingDefaults_;
    int controlNodeCount_ = 0;
    std::string currentOwner_;

    bool fail(const std::string& path, const std::string& msg) {
        err_ = msg;
        if (!path.empty()) err_ += u8"（" + path + u8"）";
        return false;
    }

    bool hasAnyComponent(const std::string& name) const {
        if (components_.contains(name) && components_[name].is_object()) return true;
        auto it = externals_.find(name);
        return it != externals_.end() && it->second && it->second->is_object();
    }

    bool isExternalComponent(const std::string& name) const {
        if (components_.contains(name) && components_[name].is_object()) return false;
        auto it = externals_.find(name);
        return it != externals_.end() && it->second && it->second->is_object();
    }

    static std::map<std::string, std::string> directChildrenOf(const json& def) {
        std::map<std::string, std::string> directChildren;
        if (!def.is_object() || !def.contains(keys::kTemplate) ||
            !def[keys::kTemplate].is_object())
            return directChildren;
        const json& tmpl = def[keys::kTemplate];
        if (!tmpl.contains(keys::kChildren) || !tmpl[keys::kChildren].is_array())
            return directChildren;
        for (const auto& ch : tmpl[keys::kChildren]) {
            if (!ch.is_object()) continue;
            if (ch.contains("id") && ch["id"].is_string()) {
                const std::string cid = ch["id"].get<std::string>();
                const std::string ctype =
                    ch.contains(keys::kType) && ch[keys::kType].is_string()
                    ? ch[keys::kType].get<std::string>() : std::string();
                directChildren[cid] = ctype;
            }
        }
        return directChildren;
    }

    bool parsePartsDeclarations(
        const std::string& name, const json& def,
        const std::map<std::string, std::string>& directChildren,
        ComponentInfo& info, const std::string& base, bool strictDescriptor = true) {
        if (!def.contains(keys::kParts)) return true;
        const json& partsVal = def[keys::kParts];
        if (!partsVal.is_object())
            return fail(base + "/parts", u8"parts 必须是 object");
        if (partsVal.size() > Limits::kMaxParts)
            return fail(base + "/parts", u8"parts 数量超过上限 1024");
        std::set<std::string> targetIds;
        for (auto pit = partsVal.begin(); pit != partsVal.end(); ++pit) {
            const std::string partName = pit.key();
            const std::string ppath = ptrJoin(base + "/parts", partName);
            if (!isValidPartToken(partName) || partName == "$root")
                return fail(ppath,
                            u8"part 名称必须是单 token（无 . / __ / 路径），且不能使用 $root");
            const json& pd = pit.value();
            if (!pd.is_object())
                return fail(ppath, u8"part 定义必须是 object");
            if (!pd.contains("id") || !pd["id"].is_string() ||
                !pd.contains(keys::kSchema) || !pd[keys::kSchema].is_string())
                return fail(ppath, u8"part 定义必须含 string id 与 schema");
            const std::string id = pd["id"].get<std::string>();
            const std::string schema = pd[keys::kSchema].get<std::string>();
            const bool componentTarget = hasAnyComponent(schema);
            PartDeclInfo decl;
            decl.componentTarget = componentTarget;
            decl.schema = schema;
            decl.descriptor = &pd;
            if (componentTarget) {
                if (id == "$root" || !isValidPartToken(id))
                    return fail(ppath + "/id",
                                u8"组件目标 part 的 id 必须是合法 part token 且不能为 $root");
                for (auto dit = pd.begin(); dit != pd.end(); ++dit) {
                    if (dit.key() != "id" && dit.key() != keys::kSchema)
                        return fail(ppath + "/" + ptrEscape(dit.key()),
                                    u8"组件目标 part 仅允许 id/schema 两键");
                }
                if (!directChildren.count(id))
                    return fail(ppath + "/id", u8"id 不是模板直接子控件: " + id);
                if (directChildren.at(id) != schema)
                    return fail(ppath + "/schema",
                                u8"schema 与目标组件类型不匹配: " + schema + " vs " +
                                    directChildren.at(id));
                if (!targetIds.insert(id).second)
                    return fail(ppath + "/id", u8"同一模板多个 part 指向同一 id: " + id);
                info.deps.insert(schema);
            } else {
                const PartTypeSpec* spec = findPartType(catalog_, schema);
                if (!spec)
                    return fail(ppath + "/schema",
                                u8"schema 必须是注册表叶类型或已知组件名: " + schema);
                decl.spec = spec;
                if (pd.contains(keys::kParts))
                    return fail(ppath + "/parts", u8"叶/根 part descriptor 不允许 parts 字段");
                const bool isRoot = (id == "$root");
                if (isRoot) {
                    if (!spec->root)
                        return fail(ppath + "/id",
                                    u8"该 schema 不允许作为模板根 part: " + schema);
                    if (schema != keys::kPanel)
                        return fail(ppath + "/schema", u8"根 part 的 schema 必须为 panel");
                } else {
                    if (!isValidPartToken(id) || !spec->child)
                        return fail(ppath + "/id",
                                    u8"id 必须为合法 part token 且该 schema 不允许作为直接子 part");
                    if (!directChildren.count(id))
                        return fail(ppath + "/id", u8"id 不是模板直接子控件: " + id);
                    if (directChildren.at(id) != schema)
                        return fail(ppath + "/schema",
                                    u8"schema 与目标控件类型不匹配: " + schema + " vs " +
                                        directChildren.at(id) +
                                        u8"（请在组件编辑 → 组件部件… 中按当前控件类型重新保存该部件，或删除该部件）");
                }
                if (!targetIds.insert(id).second)
                    return fail(ppath + "/id", u8"同一模板多个 part 指向同一 id: " + id);
                for (const char* key : {"include", "exclude"}) {
                    if (!pd.contains(key)) continue;
                    if (!pd[key].is_array())
                        return fail(ppath + "/" + key, u8"include/exclude 必须是字符串数组");
                    for (const auto& e : pd[key]) {
                        if (!e.is_string())
                            return fail(ppath + "/" + key,
                                        u8"include/exclude 数组元素必须是 string");
                        if (!strictDescriptor) continue;   // 旧布局外部组件兼容：忽略旧字段路径（如 rect）
                        const std::string path = e.get<std::string>();
                        if (!strictPathMatches(*spec, path))
                            return fail(ppath + "/" + key,
                                        u8"include/exclude 字段不在 part 类型表: " + path);
                    }
                }
                if (pd.contains(keys::kPropertyMap)) {
                    const json& pm = pd[keys::kPropertyMap];
                    if (!pm.is_object())
                        return fail(ppath + "/propertyMap", u8"propertyMap 必须是 object");
                    if (strictDescriptor && !spec->propertyMap)
                        return fail(ppath + "/propertyMap", u8"该 schema 不允许 propertyMap");
                    for (auto mit = pm.begin(); mit != pm.end(); ++mit) {
                        if (strictDescriptor &&
                            (mit.key().empty() || !strictPathMatches(*spec, mit.key())))
                            return fail(ppath + "/propertyMap/" + ptrEscape(mit.key()),
                                        u8"propertyMap 键不在 part 类型表: " + mit.key());
                        if (!mit.value().is_string())
                            return fail(ppath + "/propertyMap/" + ptrEscape(mit.key()),
                                        u8"propertyMap 映射值必须是 string");
                    }
                }
            }
            info.parts[partName] = std::move(decl);
        }
        (void)name;
        return true;
    }

    bool validateComponentDef(const std::string& name) {
        const std::string base = ptrJoin("/components", name);
        const json& def = components_[name];
        if (!def.is_object())
            return fail(base, u8"组件定义必须是 object");
        if (!def.contains(keys::kTemplate) || !def[keys::kTemplate].is_object())
            return fail(base + "/template", u8"template 必须是 object");
        const json& tmpl = def[keys::kTemplate];
        if (!tmpl.contains(keys::kType) || !tmpl[keys::kType].is_string() ||
            tmpl[keys::kType].get<std::string>() != keys::kPanel)
            return fail(base + "/template/type", u8"组件模板根仅支持 panel");
        ComponentInfo& info = infos_[name];
        info.def = &def;
        if (tmpl.contains(keys::kChildren) && tmpl[keys::kChildren].is_array()) {
            const json& chs = tmpl[keys::kChildren];
            for (std::size_t i = 0; i < chs.size(); ++i) {
                const json& ch = chs[i];
                if (ch.is_object() && ch.contains("id") && ch["id"].is_string() &&
                    ch["id"].get<std::string>() == "$root")
                    return fail(base + "/template/children/" + std::to_string(i) + "/id",
                                u8"组件模板直接子控件 id 不能使用 $root");
            }
        }
        if (def.contains(keys::kProps)) {
            if (!def[keys::kProps].is_object())
                return fail(base + "/props", u8"props 必须是 object");
            for (auto pit = def[keys::kProps].begin(); pit != def[keys::kProps].end(); ++pit) {
                const std::string ppath = base + "/props/" + ptrEscape(pit.key());
                if (!pit.value().is_object() || !pit.value().contains(keys::kType) ||
                    !pit.value()[keys::kType].is_string())
                    return fail(ppath, u8"prop 必须是含 string type 的 object");
                const std::string ptype = pit.value()[keys::kType].get<std::string>();
                if (ptype != "string" && ptype != "number" && ptype != "bool")
                    return fail(ppath, u8"prop type 非法: " + ptype);
            }
        }
        const auto directChildren = directChildrenOf(def);
        controlNodeCount_ = 0;
        currentOwner_ = name;
        if (!visitControl(tmpl, base + "/template")) return false;
        if (!parsePartsDeclarations(name, def, directChildren, info, base)) return false;
        return true;
    }

    bool isSlotKey(const std::string& key) const {
        return key == keys::kLeadingControl || key == keys::kTrailingControl ||
               key == keys::kEditorControl;
    }

    bool handleCellControls(const json& v, const std::string& path) {
        if (!v.is_array())
            return fail(path, u8"cellControls 必须是 array");
        for (std::size_t i = 0; i < v.size(); ++i) {
            const json& item = v[i];
            const std::string ipath = ptrIndex(path, i);
            if (!item.is_object() || !item.contains(keys::kControl) ||
                !item[keys::kControl].is_object())
                return fail(ipath, u8"cellControls 元素必须是含 object control 的对象");
            if (!visitControl(item[keys::kControl], ipath + "/control")) return false;
        }
        return true;
    }

    bool scanStructure(const json& value, const std::string& path,
                       const std::string* skipTopKey = nullptr) {
        if (value.is_array()) {
            for (std::size_t i = 0; i < value.size(); ++i) {
                if (!scanStructure(value[i], ptrIndex(path, i))) return false;
            }
            return true;
        }
        if (!value.is_object()) return true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            const std::string& key = it.key();
            if (skipTopKey && key == *skipTopKey) continue;
            const std::string kpath = ptrJoin(path, key);
            if (isSlotKey(key)) {
                if (!it.value().is_object())
                    return fail(kpath, u8"槽控件字段必须是 object: " + key);
                if (!visitControl(it.value(), kpath)) return false;
                continue;
            }
            if (key == keys::kCellControls) {
                if (!handleCellControls(it.value(), kpath)) return false;
                continue;
            }
            if (key == keys::kProps || key == keys::kParts ||
                key == keys::kEvents || key == keys::kBind)
                continue;
            if (!scanStructure(it.value(), kpath)) return false;
        }
        return true;
    }

    bool visitControl(const json& node, const std::string& path) {
        if (!node.is_object())
            return fail(path, u8"控制节点必须是 object");
        ++controlNodeCount_;
        if (static_cast<std::size_t>(controlNodeCount_) > Limits::kMaxControlNodes)
            return fail(path, u8"控制节点数量超过上限 16384");
        if (!node.contains(keys::kType) || !node[keys::kType].is_string())
            return fail(path + "/type", u8"控制节点缺少 string type");
        const std::string type = node[keys::kType].get<std::string>();
        const bool builtin = isReservedControlType(type);
        const bool component = !builtin && hasAnyComponent(type);
        if (!builtin && !component)
            return fail(path + "/type", u8"组件模板引用了未知/非自包含类型: " + type);
        if (component) {
            auto iit = infos_.find(currentOwner_);
            if (iit != infos_.end()) iit->second.deps.insert(type);
            if (node.contains(keys::kParts))
                pendingDefaults_.push_back(
                    PendingDefaultParts{type, &node[keys::kParts], path + "/parts"});
            // 组件实例节点上的其余字段为 props 值，不做结构/槽控件扫描
            return true;
        }
        if (node.contains(keys::kParts))
            return fail(path + "/parts", u8"普通控件不允许 parts");
        if (node.contains(keys::kChildren)) {
            const json& chs = node[keys::kChildren];
            if (!chs.is_array())
                return fail(path + "/children", u8"children 必须是 array");
            for (std::size_t i = 0; i < chs.size(); ++i) {
                if (!chs[i].is_object())
                    return fail(ptrIndex(path + "/children", i), u8"子控件必须是 object");
                if (!visitControl(chs[i], ptrIndex(path + "/children", i))) return false;
            }
        }
        if (node.contains(keys::kTabs)) {
            const json& tabs = node[keys::kTabs];
            if (!tabs.is_array())
                return fail(path + "/tabs", u8"tabs 必须是 array");
            for (std::size_t i = 0; i < tabs.size(); ++i) {
                const json& tab = tabs[i];
                const std::string tpath = ptrIndex(path + "/tabs", i);
                if (!tab.is_object())
                    return fail(tpath, u8"tab 必须是 object");
                if (tab.contains(keys::kPage)) {
                    if (!tab[keys::kPage].is_object())
                        return fail(tpath + "/page", u8"page 必须是 object");
                    if (!visitControl(tab[keys::kPage], tpath + "/page")) return false;
                }
                static const std::string kPageKey = keys::kPage;
                if (!scanStructure(tab, tpath, &kPageKey)) return false;
            }
        }
        for (auto it = node.begin(); it != node.end(); ++it) {
            const std::string& key = it.key();
            if (key == keys::kChildren || key == keys::kTabs || key == keys::kProps ||
                key == keys::kParts || key == keys::kEvents || key == keys::kBind)
                continue;
            const std::string kpath = ptrJoin(path, key);
            if (isSlotKey(key)) {
                if (!it.value().is_object())
                    return fail(kpath, u8"槽控件字段必须是 object: " + key);
                if (!visitControl(it.value(), kpath)) return false;
                continue;
            }
            if (key == keys::kCellControls) {
                if (!handleCellControls(it.value(), kpath)) return false;
                continue;
            }
            if (!scanStructure(it.value(), kpath)) return false;
        }
        return true;
    }

    static bool containsNull(const json& v) {
        if (v.is_null()) return true;
        if (v.is_array()) {
            for (const auto& e : v) if (containsNull(e)) return true;
            return false;
        }
        if (v.is_object()) {
            for (auto it = v.begin(); it != v.end(); ++it)
                if (containsNull(it.value())) return true;
            return false;
        }
        return false;
    }

    const ComponentInfo* ensureInfo(const std::string& owner) {
        auto iit = infos_.find(owner);
        if (iit != infos_.end()) return &iit->second;
        if (!isExternalComponent(owner)) return nullptr;
        auto eit = externals_.find(owner);
        if (eit == externals_.end() || !eit->second || !eit->second->is_object())
            return nullptr;
        ComponentInfo info;
        info.def = eit->second;
        const auto directChildren = directChildrenOf(*info.def);
        if (!parsePartsDeclarations(owner, *info.def, directChildren, info,
                                    "/external/" + owner, false))
            return nullptr;
        auto res = infos_.emplace(owner, std::move(info));
        return &res.first->second;
    }

    bool validateNestedParts(const json& partsVal, const std::string& owner,
                             const std::string& path, int depth,
                             std::vector<std::string>& ancestors) {
        if (depth > Limits::kMaxPartsDepth)
            return fail(path, u8"嵌套组件部件深度超过 8");
        if (!partsVal.is_object())
            return fail(path, u8"嵌套 parts 必须是 object");
        if (std::find(ancestors.begin(), ancestors.end(), owner) != ancestors.end())
            return fail(path, u8"组件部件递归循环: " + owner);
        const ComponentInfo* info = ensureInfo(owner);
        if (!info) {
            if (!err_.empty()) return false;
            return fail(path, u8"目标组件不存在: " + owner);
        }
        for (auto it = partsVal.begin(); it != partsVal.end(); ++it) {
            const std::string partName = it.key();
            const std::string ppath = path + "/" + ptrEscape(partName);
            if (!isValidPartToken(partName) || partName == "$root")
                return fail(ppath,
                            u8"part 名称必须是单 token（无 . / __ / 路径），且不能使用 $root");
            auto pit = info->parts.find(partName);
            if (pit == info->parts.end())
                return fail(ppath, u8"嵌套 part 未在组件定义中声明");
            const json& pv = it.value();
            if (!pv.is_object())
                return fail(ppath, u8"part 值必须是 object");
            const PartDeclInfo& decl = pit->second;
            if (decl.componentTarget) {
                for (auto vit = pv.begin(); vit != pv.end(); ++vit) {
                    if (vit.key() != keys::kParts)
                        return fail(ppath + "/" + ptrEscape(vit.key()),
                                    u8"组件目标 part 只允许 parts 字段");
                }
                if (!pv.contains(keys::kParts)) continue;
                const json& nested = pv[keys::kParts];
                if (!nested.is_object())
                    return fail(ppath + "/parts", u8"parts 必须是 object");
                if (containsNull(nested))
                    return fail(ppath + "/parts", u8"嵌套 parts 不能包含 null");
                std::vector<std::string> next = ancestors;
                next.push_back(owner);
                if (!validateNestedParts(nested, decl.schema, ppath + "/parts",
                                         depth + 1, next))
                    return false;
            } else {
                if (pv.contains(keys::kParts))
                    return fail(ppath + "/parts", u8"叶/根 part 值不允许 parts");
                const json descriptor = decl.descriptor ? *decl.descriptor : json::object();
                std::vector<LeafIssue> leafIssues;
                validateLeafValueInto(decl.schema, descriptor, pv, catalog_, ppath,
                                      leafIssues);
                if (!leafIssues.empty()) {
                    const auto& e = leafIssues.front();
                    return fail(e.path, e.message);
                }
            }
        }
        return true;
    }

    bool detectCycles(const std::vector<std::string>& names) {
        std::map<std::string, int> color;
        std::vector<std::string> stack;
        std::function<bool(const std::string&)> dfs = [&](const std::string& name) -> bool {
            color[name] = 1;
            stack.push_back(name);
            const ComponentInfo& info = infos_[name];
            for (const std::string& dep : info.deps) {
                if (!components_.contains(dep)) continue;
                const int c = color[dep];
                if (c == 1) {
                    std::string msg = u8"组件依赖循环: ";
                    auto it = std::find(stack.begin(), stack.end(), dep);
                    for (; it != stack.end(); ++it) {
                        if (it != std::find(stack.begin(), stack.end(), dep)) msg += " -> ";
                        msg += *it;
                    }
                    msg += " -> " + dep;
                    return fail(ptrJoin("/components", dep), msg);
                }
                if (c == 0) {
                    if (!dfs(dep)) return false;
                }
            }
            stack.pop_back();
            color[name] = 2;
            return true;
        };
        for (const std::string& n : names) {
            if (color[n] == 0) {
                if (!dfs(n)) return false;
            }
        }
        return true;
    }
};

class DuplicateKeySax : public nlohmann::json_sax<nlohmann::json> {
public:
    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t&) override { return true; }
    bool string(string_t&) override { return true; }
    bool binary(binary_t&) override { return true; }
    bool start_object(std::size_t) override {
        frames_.push_back(Frame{true, {}});
        return true;
    }
    bool key(string_t& val) override {
        if (!frames_.empty() && frames_.back().object) {
            if (!frames_.back().keys.insert(val).second) {
                duplicate_ = true;
                duplicateKey_ = val;
                return false;
            }
        }
        return true;
    }
    bool end_object() override {
        if (!frames_.empty()) frames_.pop_back();
        return true;
    }
    bool start_array(std::size_t) override {
        frames_.push_back(Frame{false, {}});
        return true;
    }
    bool end_array() override {
        if (!frames_.empty()) frames_.pop_back();
        return true;
    }
    bool parse_error(std::size_t, const std::string&,
                     const nlohmann::detail::exception& ex) override {
        parseError_ = ex.what();
        return false;
    }

    bool hadDuplicate() const { return duplicate_; }
    const std::string& duplicateKey() const { return duplicateKey_; }
    const std::string& parseError() const { return parseError_; }

private:
    struct Frame {
        bool object = false;
        std::set<std::string> keys;
    };
    std::vector<Frame> frames_;
    bool duplicate_ = false;
    std::string duplicateKey_;
    std::string parseError_;
};

bool checkDecodedStringsUtf8(const json& j, std::string& bad) {
    if (j.is_string()) {
        const std::string& s = j.get_ref<const std::string&>();
        if (!isValidUtf8(s)) { bad = s; return false; }
        return true;
    }
    if (j.is_array()) {
        for (const auto& e : j)
            if (!checkDecodedStringsUtf8(e, bad)) return false;
        return true;
    }
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!isValidUtf8(it.key())) { bad = it.key(); return false; }
            if (!checkDecodedStringsUtf8(it.value(), bad)) return false;
        }
        return true;
    }
    return true;
}

}  // namespace

bool ParseStrictJson(const std::string& input, std::size_t maxBytes,
                     nlohmann::json& out, std::string& err) {
    err.clear();
    if (input.size() > maxBytes) {
        err = u8"JSON 超过大小上限（" + std::to_string(maxBytes) + u8" 字节）";
        return false;
    }
    std::string body = input;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEFu &&
        static_cast<unsigned char>(body[1]) == 0xBBu &&
        static_cast<unsigned char>(body[2]) == 0xBFu) {
        body.erase(0, 3);
    }
    if (body.empty()) {
        err = u8"JSON 为空";
        return false;
    }
    if (!isValidUtf8(body)) {
        err = u8"JSON 不是合法 UTF-8";
        return false;
    }
    {
        int depth = 0;
        bool inStr = false;
        bool esc = false;
        for (char ch : body) {
            if (inStr) {
                if (esc) esc = false;
                else if (ch == '\\') esc = true;
                else if (ch == '"') inStr = false;
                continue;
            }
            if (ch == '"') { inStr = true; continue; }
            if (ch == '{' || ch == '[') {
                ++depth;
                if (depth > Limits::kJsonMaxDepth) {
                    err = u8"JSON 嵌套深度超过上限 64";
                    return false;
                }
            } else if (ch == '}' || ch == ']') {
                if (depth > 0) --depth;
            }
        }
    }
    {
        DuplicateKeySax sax;
        const bool ok = nlohmann::json::sax_parse(body, &sax);
        if (sax.hadDuplicate()) {
            err = u8"重复的 JSON 对象键：" + sax.duplicateKey();
            return false;
        }
        if (!ok) {
            err = sax.parseError().empty() ? u8"JSON 解析失败" : sax.parseError();
            return false;
        }
    }
    out = nlohmann::json::parse(body, nullptr, false);
    if (out.is_discarded()) {
        err = u8"JSON 解析失败";
        return false;
    }
    std::string bad;
    if (!checkDecodedStringsUtf8(out, bad)) {
        err = u8"JSON 字符串不是合法 UTF-8";
        return false;
    }
    return true;
}

bool ValidateComponentSet(
    const nlohmann::json& components,
    const std::map<std::string, const nlohmann::json*>& externalComponents,
    const std::vector<PartTypeSpec>& catalog,
    std::string& err) {
    err.clear();
    PackageValidator validator(components, externalComponents, catalog, err);
    return validator.run();
}

}  // namespace ComponentPackageValidation
}  // namespace Designer
