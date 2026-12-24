// DialogStyle.h
// CornerstoneDesigner
//
// 设计器对话框/弹窗统一字体与按钮状态样式（与 layouts/designer_theme.json 一致）。

#pragma once

#include "Control.h"
#include "PropertyNames.h"
#include "UICornerstone.h"

namespace Designer::DialogStyle {

inline constexpr const char* kFontName = "harmonyos-sans-sc-regular";
inline constexpr int kFontSize = 16;
inline constexpr int kLargeFontSize = 18;

inline void styleLabel(Control c, int fontSize = kFontSize) {
    if (!c.IsValid()) return;
    c.SetString(PropertyNames::kFont, kFontName);
    c.SetInt(PropertyNames::kFontSize, fontSize);
}

inline void styleInput(Control c, int fontSize = kFontSize) {
    if (!c.IsValid()) return;
    c.SetString(PropertyNames::kFont, kFontName);
    c.SetInt(PropertyNames::kFontSize, fontSize);
}

inline void styleButton(Control b, int fontSize = kFontSize) {
    if (!b.IsValid()) return;
    b.SetStateColor(PropertyNames::kBackground, UIStateColor{
        UIColor{0x2D, 0x34, 0x40, 255},   // normal --ds-panel-alt
        UIColor{0x4C, 0x8D, 0xFF, 255},   // hover --ds-accent
        UIColor{0x3B, 0x73, 0xD1, 255},   // pressed --ds-accent-pressed
        UIColor{0x2B, 0x30, 0x38, 255}    // disabled
    });
    b.SetStateColor(PropertyNames::kBorder, UIStateColor{
        UIColor{0x3C, 0x46, 0x55, 255},   // normal --ds-line
        UIColor{0x6A, 0xA3, 0xFF, 255},   // hover --ds-accent-hover
        UIColor{0x3B, 0x73, 0xD1, 255},
        UIColor{0x34, 0x3B, 0x46, 255}
    });
    b.SetStateColor(PropertyNames::kText, UIStateColor{
        UIColor{0xDC, 0xE5, 0xF2, 255},   // normal --ds-text
        UIColor{0xFF, 0xFF, 0xFF, 255},
        UIColor{0xFF, 0xFF, 0xFF, 255},
        UIColor{0x9A, 0xA7, 0xB8, 255}    // disabled --ds-muted
    });
    b.SetBool(PropertyNames::kBorderVisible, true);
    b.SetBool(PropertyNames::kTransparent, false);
    b.SetFloat(PropertyNames::kCornerRadius, 5.0f);
    b.SetString(PropertyNames::kFont, kFontName);
    b.SetInt(PropertyNames::kFontSize, fontSize);
}

inline void styleDialogChrome(UICornerstone::UICornerstone* ui, Control dlg, int fontSize = kFontSize) {
    if (!dlg.IsValid()) return;
    dlg.SetColor(PropertyNames::kBackground, UIColor{0x25, 0x2B, 0x35, 255});   // --ds-panel
    dlg.SetColor(PropertyNames::kBorder, UIColor{0x3C, 0x46, 0x55, 255});       // --ds-line
    dlg.SetBool(PropertyNames::kBorderVisible, true);
    if (!ui) return;
    if (void* h = dlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control b = ui->FromHandle(h);
        styleButton(b, fontSize);
    }
    if (void* h = dlg.GetPtr(PropertyNames::kCancelButton)) {
        Control b = ui->FromHandle(h);
        styleButton(b, fontSize);
    }
}

}  // namespace Designer::DialogStyle
