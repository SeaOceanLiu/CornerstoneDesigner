// CornerstoneDesigner
// 设计 19 阶段 A/G：标准组件包严格校验与严格 JSON 解析（与引擎 CR20261228001 校验口径对齐）
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Designer {
namespace ComponentPackageValidation {

// 资源/校验上限：与引擎 CR20261228001 设计 §5.4 对齐
namespace Limits {
constexpr std::size_t kPackageMaxBytes = 16u * 1024u * 1024u;   // 16 MiB
constexpr std::size_t kMapMaxBytes = 4u * 1024u * 1024u;        // 4 MiB
constexpr int kJsonMaxDepth = 64;
constexpr std::size_t kMaxComponents = 1024;
constexpr std::size_t kMaxControlNodes = 16384;
constexpr std::size_t kMaxParts = 1024;
constexpr int kMaxPartsDepth = 8;
constexpr std::size_t kMapMaxGroups = 1024;
constexpr std::size_t kMapMaxEntries = 4096;
}  // namespace Limits

struct PartFieldSpec {
    std::string path;
    std::string type;
    std::string typeRef;
    std::vector<std::string> enumValues;
};

struct PartTypeSpec {
    std::string schema;
    bool root = false;
    bool child = false;
    bool propertyMap = false;
    std::vector<PartFieldSpec> fields;
};

// 严格 JSON 解析：原始字节数上限、可选 UTF-8 BOM、严格 UTF-8、嵌套深度 ≤64、
// 对象重复键（含转义解码键）拒绝。语法错误/超限返回 false 并写入 err。
bool ParseStrictJson(const std::string& input, std::size_t maxBytes,
                     nlohmann::json& out, std::string& err);

// 标准组件包 components 对象严格校验（对齐引擎 validateStandardComponents）：
// - 组件数量 ≤1024、组件名可执行白名单与内建保留名；
// - 组件定义模板根 panel、props/parts 声明、模板默认嵌套 parts（深度 ≤8、叶值字段/类型/
//   占位符规则）、控件节点树（children/tabs.page/槽控件/cellControls/数据子树）与节点数
//   ≤16384、依赖自引用/循环拒绝；
// - 模板中控件 type 与 parts schema 仅允许内建控件类型或 components 内的组件；
//   externalComponents 仅供旧布局 JSON 兼容入口引用既有工程组件（不校验其定义本身）。
bool ValidateComponentSet(
    const nlohmann::json& components,
    const std::map<std::string, const nlohmann::json*>& externalComponents,
    const std::vector<PartTypeSpec>& catalog,
    std::string& err);

}  // namespace ComponentPackageValidation
}  // namespace Designer
