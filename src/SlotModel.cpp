// SlotModel.cpp
// CornerstoneDesigner

#include "Designer/SlotModel.h"

#include <utility>

namespace Designer {

const std::vector<SlotCapability>& slotCapabilities() {
    static const std::vector<SlotCapability> kCapabilities = {
        { "tree-view", SlotTargetKind::Node, "leadingControl", true },
        { "tree-view", SlotTargetKind::Node, "editorControl", true },
        { "list-view", SlotTargetKind::Row, "leadingControl", true },
        { "list-view", SlotTargetKind::Column, "leadingControl", true },
        { "list-view", SlotTargetKind::Cell, "cellControls", true },
        { "menu-bar", SlotTargetKind::MenuItem, "leadingControl", true },
        { "context-menu", SlotTargetKind::MenuItem, "leadingControl", true },
        { "tab-control", SlotTargetKind::Tab, "leadingControl", true },
        { "status-bar", SlotTargetKind::Segment, "leadingControl", true },
    };
    return kCapabilities;
}

const SlotCapability* findSlotCapability(const std::string& hostType,
                                         SlotTargetKind target,
                                         const std::string& slotKey) {
    for (const auto& cap : slotCapabilities())
        if (hostType == cap.hostType && target == cap.target && slotKey == cap.slotKey)
            return &cap;
    return nullptr;
}

const char* slotTargetName(SlotTargetKind target) {
    switch (target) {
        case SlotTargetKind::Node: return "node";
        case SlotTargetKind::Row: return "row";
        case SlotTargetKind::Column: return "column";
        case SlotTargetKind::Cell: return "cell";
        case SlotTargetKind::MenuItem: return "menu-item";
        case SlotTargetKind::Tab: return "tab";
        case SlotTargetKind::Segment: return "segment";
    }
    return "unknown";
}

bool isSlotHost(const std::string& hostType) {
    for (const auto& cap : slotCapabilities())
        if (hostType == cap.hostType) return true;
    return false;
}

const nlohmann::json* getSlotControl(const nlohmann::json& target, const char* slotKey) {
    if (!target.is_object() || !slotKey || !target.contains(slotKey)) return nullptr;
    return &target[slotKey];
}

void setSlotControl(nlohmann::json& target, const char* slotKey, nlohmann::json control) {
    if (!target.is_object() || !slotKey) return;
    target[slotKey] = std::move(control);
}

void clearSlotControl(nlohmann::json& target, const char* slotKey) {
    if (!target.is_object() || !slotKey) return;
    target.erase(slotKey);
}

bool migrateIconToLeading(nlohmann::json& item) {
    if (!item.is_object()) return false;
    if (!item.contains("icon") || !item["icon"].is_string()) return false;
    if (item.contains("leadingControl") && !item["leadingControl"].is_null()) return false;

    nlohmann::json control = {
        { "type", "image" },
        { "image", item["icon"] },
    };
    item["leadingControl"] = std::move(control);
    item.erase("icon");
    return true;
}

}  // namespace Designer
