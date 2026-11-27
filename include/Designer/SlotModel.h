// SlotModel.h
// CornerstoneDesigner
//
// 槽控件能力注册表与原生 JSON 槽字段辅助。

#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace Designer {

enum class SlotTargetKind {
    Node,
    Row,
    Column,
    Cell,
    MenuItem,
    Tab,
    Segment,
};

struct SlotCapability {
    const char* hostType;
    SlotTargetKind target;
    const char* slotKey;
    bool interactive;
};

const std::vector<SlotCapability>& slotCapabilities();
const SlotCapability* findSlotCapability(const std::string& hostType,
                                         SlotTargetKind target,
                                         const std::string& slotKey);
const char* slotTargetName(SlotTargetKind target);
bool isSlotHost(const std::string& hostType);

const nlohmann::json* getSlotControl(const nlohmann::json& target, const char* slotKey);
void setSlotControl(nlohmann::json& target, const char* slotKey, nlohmann::json control);
void clearSlotControl(nlohmann::json& target, const char* slotKey);

// ListView 旧列/行 icon（引擎 deferred）→ 原生 leadingControl 图片。
// 已有 leadingControl 或 icon 非字符串时不变；成功迁移返回 true。
bool migrateIconToLeading(nlohmann::json& item);

}  // namespace Designer
