#pragma once
// CornerstoneDesigner 全局共享常量（design/guidelines/design-rules.md §2）。
// 仅放跨模块共享常量；模块内部常量放各模块匿名 namespace 的 constexpr。

namespace Designer::ConstDef {

inline constexpr float kMinGridCell = 5.0f;   // 画布网格间距 / 网格吸附最小单元格（像素）
inline constexpr float kScrollbarThickness = 8.0f;   // 设计器统一滚动条厚度（逻辑像素）

}  // namespace Designer::ConstDef
