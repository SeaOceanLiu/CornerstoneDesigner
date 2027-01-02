// DialogStyle.h
// CornerstoneDesigner
//
// 设计器对话框/弹窗统一字体与按钮状态样式（与 current designer palette 一致）。

#pragma once

#include "Control.h"
#include "PropertyNames.h"
#include "UICornerstone.h"
#include "Designer/DesignerPalette.h"

namespace Designer::DialogStyle {

inline constexpr const char* kFontName = "harmonyos-sans-sc-regular";
inline constexpr int kFontSize = 16;
inline constexpr int kLargeFontSize = 18;

inline void styleLabel(Control c, int fontSize = kFontSize) {
    if (!c.IsValid()) return;
    c.SetString(PropertyNames::kFont, kFontName);
    c.SetInt(PropertyNames::kFontSize, fontSize);
    c.SetColor(PropertyNames::kText, Palette::Text());
}

inline void styleInput(Control c, int fontSize = kFontSize) {
    if (!c.IsValid()) return;
    c.SetString(PropertyNames::kFont, kFontName);
    c.SetInt(PropertyNames::kFontSize, fontSize);
    const std::string type = c.GetType();
    if (type == "label") {   // 槽管理弹窗等统一字号列表会混入 Label：不得套输入框底色/边框
        c.SetColor(PropertyNames::kText, Palette::Text());
        return;
    }
    const UIColor text = Palette::Text();
    if (type == "check-box") {
        c.SetColor(PropertyNames::kText, text);
        return;
    }
    if (type == "color-picker") {
        // 取色器收起态由主题/引擎保持透明无框；此处仅同步文字色，避免显式底色/边框破坏约定
        c.SetColor(PropertyNames::kText, text);
        return;
    }
    const UIColor bg = Palette::FieldBg();
    const UIColor line = Palette::Line();
    const UIColor focus = Palette::Accent();
    c.SetStateColor(PropertyNames::kBackground, UIStateColor{bg, bg, bg, bg});
    c.SetStateColor(PropertyNames::kText, UIStateColor{text, text, text, text});
    c.SetStateColor(PropertyNames::kBorder, UIStateColor{line, focus, focus, line});
    c.SetBool(PropertyNames::kBorderVisible, true);
}

inline void styleButton(Control b, int fontSize = kFontSize) {
    if (!b.IsValid()) return;
    b.SetStateColor(PropertyNames::kBackground, UIStateColor{
        Palette::DialogButtonBg(),        // normal
        Palette::DialogButtonHover(),     // hover
        Palette::DialogButtonPress(),     // pressed
        Palette::DialogButtonDisBg()      // disabled
    });
    b.SetStateColor(PropertyNames::kBorder, UIStateColor{
        Palette::DialogButtonBorder(),
        Palette::DialogButtonHoverBorder(),
        Palette::DialogButtonPressBorder(),
        Palette::DialogButtonDisBorder()
    });
    b.SetStateColor(PropertyNames::kText, UIStateColor{
        Palette::DialogButtonText(),
        Palette::DialogButtonHoverText(),
        Palette::DialogButtonHoverText(),
        Palette::DialogButtonDisText()
    });
    b.SetBool(PropertyNames::kBorderVisible, true);
    b.SetBool(PropertyNames::kTransparent, false);
    b.SetFloat(PropertyNames::kCornerRadius, 5.0f);
    b.SetString(PropertyNames::kFont, kFontName);
    b.SetInt(PropertyNames::kFontSize, fontSize);
}

inline void styleDialogChrome(UICornerstone::UICornerstone* ui, Control dlg, int fontSize = kFontSize) {
    if (!dlg.IsValid()) return;
    dlg.SetColor(PropertyNames::kBackground, Palette::DialogBg());
    dlg.SetColor(PropertyNames::kBorder, Palette::DialogBorder());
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
