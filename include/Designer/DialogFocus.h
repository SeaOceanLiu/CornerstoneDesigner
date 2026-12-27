// DialogFocus.h
// CornerstoneDesigner
//
// 模态对话框关闭后的文本焦点收口：引擎 Popup::close 不主动清 FocusManager，
// 键盘 ESC/Return/程序外隐藏时焦点可能滞留在已隐藏对话框的输入控件上。
// - 对话框创建时登记其输入控件归属；关闭回调仅在焦点确实属于该对话框时
//   记录“输入控件 → 对话框”并在路由层即时按非文本焦点处理，同时投递
//   FocusLost 清空引擎 FocusManager。
// - ColorPicker 内部弹窗外层控件在关闭时不会清焦点（仅 closePopup() 移回），
//   这里跟踪设计器 owner UI/子视口创建及 JSON 布局载入的 ColorPicker：
//   弹窗可见期间记录其所属实例的内部 hex 输入焦点，弹窗关闭后该残留焦点
//   在路由层视为非文本，避免隐藏 hex EditBox 拦截撤销/重做。

#pragma once

#include "Control.h"
#include "DynamicApi.h"
#include "PropertyNames.h"
#include "UICornerstone.h"

#include <string>
#include <unordered_map>

namespace Designer::DialogFocus {

namespace detail {

inline std::unordered_map<UIControlHandle, Control>& staleFocusDialogs() {
    static std::unordered_map<UIControlHandle, Control> map;
    return map;
}

inline std::unordered_map<UIControlHandle, Control>& dialogInputOwners() {
    static std::unordered_map<UIControlHandle, Control> map;
    return map;
}

struct TrackedColorPicker {
    Control control;
    UIInstance instance = nullptr;
};

inline std::unordered_map<UIControlHandle, TrackedColorPicker>& colorPickerControls() {
    static std::unordered_map<UIControlHandle, TrackedColorPicker> map;
    return map;
}

inline std::unordered_map<UIControlHandle, Control>& colorPickerFocusOwners() {
    static std::unordered_map<UIControlHandle, Control> map;
    return map;
}

}  // namespace detail

inline void registerDialogInputs(const Control& dialog,
                                 std::initializer_list<Control> inputs) {
    if (!dialog.IsValid()) return;
    auto& owners = detail::dialogInputOwners();
    for (const Control& input : inputs) {
        if (input.IsValid()) owners[input.Handle()] = dialog;
    }
}

// 仅当焦点控件确属该对话框登记输入时才收口，避免把属性面板等外部输入误标为
// 已关闭对话框的残留焦点（如允许点外编辑的槽弹窗场景）。
inline void releaseAfterDialogClose(UICornerstone::UICornerstone* ui, const Control& dialog) {
    if (!ui || !dialog.IsValid()) return;
    const UICornerstone::FocusedEditInfo info = ui->GetFocusedEditInfo();
    if (!info.IsEditControl() || !info.control.IsValid()) return;
    auto& owners = detail::dialogInputOwners();
    auto ownerIt = owners.find(info.control.Handle());
    if (ownerIt == owners.end()) return;
    if (!ownerIt->second.IsValid() || ownerIt->second.Handle() != dialog.Handle()) return;
    detail::staleFocusDialogs()[info.control.Handle()] = dialog;
    UIEvent event{};
    event.type = UI_EVENT_FOCUS_LOST;
    ui->PushEvent(event);
}

inline bool isStaleEditFocus(const Control& control) {
    if (!control.IsValid()) return false;
    auto& map = detail::staleFocusDialogs();
    auto it = map.find(control.Handle());
    if (it == map.end()) return false;
    const Control& dialog = it->second;
    if (!dialog.IsValid()) return true;
    return !dialog.GetBool(PropertyNames::kVisible);
}

// 登记设计器创建或布局载入的 ColorPicker（owner UI 或画布子视口实例）。
inline void trackColorPicker(UICornerstone::UICornerstone* ui, const Control& picker) {
    if (!ui || !picker.IsValid()) return;
    detail::TrackedColorPicker tracked;
    tracked.control = picker;
    tracked.instance = ui->Handle();
    detail::colorPickerControls()[picker.Handle()] = tracked;
}

inline Control createTrackedColorPicker(UICornerstone::UICornerstone* ui,
                                        float x, float y, float w, float h,
                                        const std::string& color) {
    Control picker = ui ? ui->CreateColorPicker(x, y, w, h, color) : Control();
    trackColorPicker(ui, picker);
    return picker;
}

inline bool isColorPickerTracked(UICornerstone::UICornerstone* ui, const Control& picker) {
    if (!ui || !picker.IsValid()) return false;
    auto& pickers = detail::colorPickerControls();
    auto it = pickers.find(picker.Handle());
    return it != pickers.end() && it->second.control.IsValid() &&
           it->second.instance == ui->Handle();
}

// 路由层使用：仅当焦点控件确实来自某 ColorPicker 所属实例且该弹窗打开过时记录
// 内部 hex 焦点；弹窗关闭/隐藏后该焦点按非文本处理（弹窗重新打开后自动失效）。
inline bool isStaleColorPickerFocus(UICornerstone::UICornerstone* ui, const Control& control) {
    if (!ui || !control.IsValid()) return false;
    auto& api = UICornerstone::Dyn::API();
    if (!api.fnGetFocusedEditInfo) return false;
    UIEditFocusInfo raw{};
    if (!api.fnGetFocusedEditInfo(ui->Handle(), &raw) || !raw.control ||
        raw.control != control.Handle())
        return false;
    auto& pickers = detail::colorPickerControls();
    auto& owners = detail::colorPickerFocusOwners();
    for (auto it = pickers.begin(); it != pickers.end();) {
        if (!it->second.control.IsValid()) {
            it = pickers.erase(it);
            continue;
        }
        if (it->second.instance == raw.instance &&
            it->second.control.GetBool(PropertyNames::kPopupVisible)) {
            owners[raw.control] = it->second.control;
        }
        ++it;
    }
    auto ownerIt = owners.find(raw.control);
    if (ownerIt == owners.end()) return false;
    if (!ownerIt->second.IsValid()) {
        owners.erase(ownerIt);
        return false;
    }
    return !ownerIt->second.GetBool(PropertyNames::kPopupVisible);
}

}  // namespace Designer::DialogFocus
