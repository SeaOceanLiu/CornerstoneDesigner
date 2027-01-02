// DesignerPalette.h
// CornerstoneDesigner
//
// 设计器自身 UI 调色板（暗色 / 明亮极光玻璃）：供主布局之外由代码显式着色的
// 属性面板动态行、对话框与浮动条读取当前设计器主题的配色。

#pragma once

#include "UICornerstone.h"
#include "Control.h"
#include "PropertyNames.h"
#include "DynamicApi.h"
#include "Designer/ConstDef.h"

namespace Designer::Palette {

inline bool& LightFlag() {
    static bool light = false;
    return light;
}
inline bool IsLight() { return LightFlag(); }
inline void SetLight(bool light) { LightFlag() = light; }

inline UIColor Pick(UIColor dark, UIColor light) { return IsLight() ? light : dark; }

// 主界面与对话框基础色
inline UIColor WindowBg()    { return Pick(UIColor{0x20, 0x20, 0x20, 255}, UIColor{0xEF, 0xF8, 0xFF, 255}); }
inline UIColor PanelBg()     { return Pick(UIColor{0x25, 0x2B, 0x35, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor PanelAlt()    { return Pick(UIColor{0x2D, 0x34, 0x40, 255}, UIColor{0xEA, 0xF4, 0xFF, 255}); }
inline UIColor FieldBg()     { return Pick(UIColor{0x17, 0x1B, 0x22, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor Line()        { return Pick(UIColor{0x3C, 0x46, 0x55, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor Text()        { return Pick(UIColor{0xDC, 0xE5, 0xF2, 255}, UIColor{0x0B, 0x1F, 0x3A, 255}); }
inline UIColor Muted()       { return Pick(UIColor{0x9A, 0xA7, 0xB8, 255}, UIColor{0x52, 0x62, 0x7A, 255}); }
inline UIColor Accent()      { return Pick(UIColor{0x4C, 0x8D, 0xFF, 255}, UIColor{0x25, 0x63, 0xEB, 255}); }
inline UIColor AccentHover() { return Pick(UIColor{0x6A, 0xA3, 0xFF, 255}, UIColor{0x3B, 0x82, 0xF6, 255}); }
inline UIColor AccentPressed(){ return Pick(UIColor{0x3B, 0x73, 0xD1, 255}, UIColor{0x1D, 0x4E, 0xD8, 255}); }

// 属性面板（深色原 #1E1E1E/#E0E0E0/#404040/#4A90D9）
inline UIColor PropBg()         { return Pick(UIColor{0x1E, 0x1E, 0x1E, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor PropText()       { return Pick(UIColor{0xE0, 0xE0, 0xE0, 255}, UIColor{0x0B, 0x1F, 0x3A, 255}); }
inline UIColor PropBorder()     { return Pick(UIColor{0x40, 0x40, 0x40, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor PropBorderFocus(){ return Pick(UIColor{0x4A, 0x90, 0xD9, 255}, UIColor{0x25, 0x63, 0xEB, 255}); }
inline UIColor PropLabel()      { return Pick(UIColor{0x90, 0x90, 0x90, 255}, UIColor{0x52, 0x62, 0x7A, 255}); }
inline UIColor PropTitle()      { return Pick(UIColor{0xE8, 0xE8, 0xE8, 255}, UIColor{0x0C, 0x2D, 0x6B, 255}); }
inline UIColor PropRowText()    { return Pick(UIColor{0xB8, 0xB8, 0xB8, 255}, UIColor{0x3E, 0x5C, 0x7A, 255}); }
inline UIColor PropRowTextHover(){ return Pick(UIColor{0xE8, 0xE8, 0xE8, 255}, UIColor{0x0C, 0x2D, 0x6B, 255}); }
inline UIColor PropRowTextDisabled(){ return Pick(UIColor{0x90, 0x90, 0x90, 255}, UIColor{0x94, 0xA7, 0xBD, 255}); }
inline UIColor PropSplitLine()  { return Pick(UIColor{0x33, 0x33, 0x33, 255}, UIColor{0xCF, 0xE6, 0xFA, 255}); }
inline UIColor PropSplitHover() { return Pick(UIColor{0x4A, 0x90, 0xD9, 255}, UIColor{0x25, 0x63, 0xEB, 255}); }
inline UIColor PropSplitDrag()  { return Pick(UIColor{0x3E, 0x7A, 0xC8, 255}, UIColor{0x1D, 0x4E, 0xD8, 255}); }
inline UIColor PropTreeBg()     { return Pick(UIColor{0x25, 0x25, 0x25, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor PropTreeBorder() { return Pick(UIColor{0x25, 0x25, 0x25, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor PropTreeText()   { return Pick(UIColor{0xD0, 0xD0, 0xD0, 255}, UIColor{0x0B, 0x1F, 0x3A, 255}); }
inline UIColor PropTreeHover()  { return Pick(UIColor{0x33, 0x33, 0x33, 255}, UIColor{0xEA, 0xF6, 0xFF, 255}); }
inline UIColor PropTreeSelected(){ return Pick(UIColor{0x0A, 0x3A, 0x5A, 255}, UIColor{0xC9, 0xE8, 0xFF, 255}); }

// 对话框按钮四态（DialogStyle）
inline UIColor DialogBg()           { return Pick(UIColor{0x25, 0x2B, 0x35, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor DialogBorder()       { return Pick(UIColor{0x3C, 0x46, 0x55, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor DialogButtonBg()     { return Pick(UIColor{0x2D, 0x34, 0x40, 255}, UIColor{0xEE, 0xF7, 0xFF, 255}); }
inline UIColor DialogButtonHover()  { return Pick(UIColor{0x4C, 0x8D, 0xFF, 255}, UIColor{0x25, 0x63, 0xEB, 255}); }
inline UIColor DialogButtonPress()  { return Pick(UIColor{0x3B, 0x73, 0xD1, 255}, UIColor{0x1D, 0x4E, 0xD8, 255}); }
inline UIColor DialogButtonDisBg()  { return Pick(UIColor{0x2B, 0x30, 0x38, 255}, UIColor{0xE2, 0xEC, 0xF8, 255}); }
inline UIColor DialogButtonBorder() { return Pick(UIColor{0x3C, 0x46, 0x55, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor DialogButtonHoverBorder(){ return Pick(UIColor{0x6A, 0xA3, 0xFF, 255}, UIColor{0x3B, 0x82, 0xF6, 255}); }
inline UIColor DialogButtonPressBorder(){ return Pick(UIColor{0x3B, 0x73, 0xD1, 255}, UIColor{0x1D, 0x4E, 0xD8, 255}); }
inline UIColor DialogButtonDisBorder(){ return Pick(UIColor{0x34, 0x3B, 0x46, 255}, UIColor{0xCF, 0xE6, 0xFA, 255}); }
inline UIColor DialogButtonText()   { return Pick(UIColor{0xDC, 0xE5, 0xF2, 255}, UIColor{0x0B, 0x1F, 0x3A, 255}); }
inline UIColor DialogButtonHoverText(){ return UIColor{0xFF, 0xFF, 0xFF, 255}; }
inline UIColor DialogButtonDisText(){ return Pick(UIColor{0x9A, 0xA7, 0xB8, 255}, UIColor{0x7C, 0x90, 0xA8, 255}); }

// 代码编辑区（明/暗设计器主题与代码语法高亮配色）
inline UIColor CodeEditorBg()           { return Pick(UIColor{0x17, 0x1B, 0x22, 255}, UIColor{0xFF, 0xFF, 0xFF, 255}); }
inline UIColor CodeEditorText()         { return Pick(UIColor{0xDC, 0xE5, 0xF2, 255}, UIColor{0x0B, 0x1F, 0x3A, 255}); }
inline UIColor CodeEditorBorder()       { return Pick(UIColor{0x3C, 0x46, 0x55, 255}, UIColor{0xB9, 0xD9, 0xFA, 255}); }
inline UIColor CodeEditorGutterBg()     { return Pick(UIColor{0x1B, 0x1F, 0x27, 255}, UIColor{0xF4, 0xFA, 0xFF, 255}); }
inline UIColor CodeEditorGutterText()   { return Pick(UIColor{0x9A, 0xA7, 0xB8, 255}, UIColor{0x6B, 0x7F, 0x99, 255}); }
inline UIColor CodeEditorGutterBorder() { return Pick(UIColor{0x3C, 0x46, 0x55, 255}, UIColor{0xCF, 0xE6, 0xFA, 255}); }
inline UIColor CodeEditorCurrentLine()  { return Pick(UIColor{0x21, 0x2B, 0x3A, 255}, UIColor{0xEA, 0xF4, 0xFF, 255}); }
inline UIColor CodeEditorSelection()    { return Pick(UIColor{0x2A, 0x4A, 0x7A, 255}, UIColor{0xC7, 0xE0, 0xFF, 255}); }

// 其他设计器运行时控件
inline UIColor ErrorText()  { return Pick(UIColor{0xFF, 0x90, 0x90, 255}, UIColor{0xC6, 0x28, 0x3F, 255}); }
inline UIColor WarningText(){ return Pick(UIColor{0xF0, 0xA0, 0x40, 255}, UIColor{0xA1, 0x5C, 0x00, 255}); }
inline UIColor CompBarBg()  { return Pick(UIColor{0x22, 0x26, 0x2E, 255}, UIColor{0xEA, 0xF4, 0xFF, 255}); }
inline UIColor CompBarText(){ return Pick(UIColor{0x8F, 0xC8, 0xFF, 255}, UIColor{0x0B, 0x3B, 0x6B, 255}); }
inline UIColor DisabledBg(){ return Pick(UIColor{0x2B, 0x30, 0x38, 255}, UIColor{0xE2, 0xEC, 0xF8, 255}); }
inline UIColor DisabledText(){ return Pick(UIColor{0x9A, 0xA7, 0xB8, 255}, UIColor{0x7C, 0x90, 0xA8, 255}); }

// 滚动条（与 designer_theme.json / designer_theme_light.json 同步）
inline UIColor ScrollTrack()       { return Pick(UIColor{0x1B, 0x1F, 0x27, 255}, UIColor{0xEA, 0xF4, 0xFF, 255}); }
inline UIColor ScrollThumb()       { return Pick(UIColor{0x56, 0x64, 0x79, 255}, UIColor{0x8F, 0xB6, 0xE8, 255}); }
inline UIColor ScrollThumbHover()  { return Pick(UIColor{0x6A, 0xA3, 0xFF, 255}, UIColor{0x3B, 0x82, 0xF6, 255}); }
inline UIColor ScrollThumbPressed(){ return Pick(UIColor{0x4C, 0x8D, 0xFF, 255}, UIColor{0x25, 0x63, 0xEB, 255}); }
inline UIColor MenuHoverBg()       { return Pick(UIColor{0x2F, 0x36, 0x44, 255}, UIColor{0xDF, 0xF2, 0xFF, 255}); }

// 新建的动态控件不在启动时 ApplyTheme 的覆盖范围：重设 classes 触发引擎按当前
// 设计器主题规则对该控件重应用一次（不记录显式属性，不影响后续换肤）。
inline void ApplyThemeToDynamicControl(Control c) {
    if (!c.IsValid()) return;
    const std::string cls = c.GetString(PropertyNames::kClasses);
    c.SetString(PropertyNames::kClasses, cls);
}

// ── 内嵌受管滚动条（CR20261230002 D4/D7）：动态控件经 GetPtr 统一厚度并按当前主题着色 ──
inline void ConfigureDesignerScrollBars(UICornerstone::UICornerstone* ui, Control host,
                                        float thickness = ConstDef::kScrollbarThickness) {
    if (!ui || !host.IsValid()) return;
    bool thicknessApplied = false;
    for (const char* key : { PropertyNames::kScrollBarProp, PropertyNames::kHScrollBarProp,
                             PropertyNames::kListScrollBar }) {
        void* raw = host.GetPtr(key);
        if (!raw) continue;
        Control bar = ui->FromHandle(static_cast<UIControlHandle>(raw));
        if (!bar.IsValid()) continue;
        if (!thicknessApplied) {
            bar.SetFloat(PropertyNames::kThickness, thickness);
            thicknessApplied = true;
        }
        ApplyThemeToDynamicControl(bar);
    }
}

inline Control CreateThemedComboBox(UICornerstone::UICornerstone* ui,
                                    float x, float y, float w, float h,
                                    float xScale = 1.0f, float yScale = 1.0f) {
    if (!ui) return Control();
    Control c = ui->CreateComboBox(x, y, w, h, xScale, yScale);
    ConfigureDesignerScrollBars(ui, c);
    return c;
}

}  // namespace Designer::Palette
