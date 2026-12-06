# 控件视觉与交互测试参考

适用控件：`ContextMenu`、`WinFrame`、`Dialog`、`Popup`、`ConfirmPopup`、`Splitter`、`ScrollBar`。

测试分三层：

1. **设计期**：工具箱放置、属性面板、层级/裁剪、保存重开。
2. **预览**：`F5` 独立预览窗口，验证运行时绘制与原生交互；绑定事件会打印 `[Events]` 日志。
3. **导出**：导出 C/C++ 工程，验证自定义 handler、弹窗打开/关闭、事件结果。

> 设计画布会对 `ContextMenu`、`WinFrame`、`Dialog`、`Popup` 等使用编辑态强制显示；不能只凭画布可见判断运行时行为。预览/导出以模型 `visible` 为准。
>
> 代码示例中的 `ui` / `inst` 不是全局变量：设计器导出 C 工程生成 `UIInstance g_inst`（C ABI），导出 C++ 工程生成 `UICornerstone::UICornerstone* g_ui`（Binding）；二者都由 `main` 创建实例后赋值。自写 C++ Binding 宿主才需要 lambda 捕获实例。

## 0. 通用准备

- 新建一个空白工程，画布建议 1280×800。
- 放置一个辅助 Button：`btnOpen`，用于后续代码打开弹窗/窗体。
- 需要事件验证时，在事件页签绑定 handler；预览看 `[Events]` 日志，完整业务代码在导出工程验证。
- 每个用例结束保存 `.csd`，重新打开再预览一次，确认模型往返。

## 1. ContextMenu

### 视觉检查

- [ ] 属性面板类型标识行下方能看到“目标控件 id”，可选画布根或任意控件。
- [ ] 普通控件属性面板统一使用 TreeView；ContextMenu 的 `items` 位于“常规”组内。
- [ ] 选中 ContextMenu 不自动展开“常规”组；手动展开后，items、锚定、droppable、close-on-click-outside 等组内行可见。
- [ ] `items` 输入框在“常规”组内，格式为 `复制@Ctrl+C`、分隔线单独 `--`。
- [ ] 切换控件后，标签列/编辑器列之间的 splitter 跟随新的标签列宽；不得压住类型、目标控件、Dialog 按钮文本等顶层动态行的编辑器；展开分组后仍不覆盖。
- [ ] 菜单自动宽高贴合内容，长文本不溢出；靠近窗口边缘时位置被钳制。
- [ ] 菜单层级高于普通控件；设计画布只用于编辑。

### 交互检查

- [ ] 预览中在目标控件上右键，菜单出现在鼠标附近（预览已在 LoadLayout 后补 metadata 目标绑定）。
- [ ] 点击条目：菜单关闭，`[Events]` 打印对应控件/handler。
- [ ] 按 Esc 或点击菜单外：菜单关闭。
- [ ] 目标控件隐藏/禁用时：不弹出。
- [ ] 目标 ID 不存在、菜单 items 为空：不弹出或给出明确提示。
- [ ] 删除目标控件后：目标绑定被清理或不再生效。
- [ ] 条目增删/重排后，事件树仍对应正确条目。
- [ ] 保存重开后目标 ID、items、事件都保留。

### 失败排查

- 右键无菜单：先确认当前是预览/导出运行，不是设计画布；再查目标 ID、items、控件 visible/enabled。
- 点不中 ContextMenu：优先用控件树；设计器现已修复 Popup 族命中与设计期浮层拦截，若仍失败记录复现步骤。
- items 行不能输入：先确认右下角/控件树中只选中了 ContextMenu 本体；多选时专用行按多选规则隐藏或只读，这是预期。items 位于“常规”组，需手动展开该组；若展开后仍空白，检查属性树编辑器是否被全量重建销毁，并记录复现步骤。
- 画布点击选不中：已修正窗口坐标→画布坐标换算；若仍出现，记录鼠标位置、缩放档位和控件 rect。
- 运行态第一次弹出被普通控件遮挡、第二次正常：引擎 CR20261202001（首次已挂 bench 的 Popup 未重排到末尾）；关闭再开可验证，等引擎修复后复测首次置顶。

## 2. WinFrame

### 视觉检查

- [ ] 标题栏、边框、背景、阴影显示正常。
- [ ] 标题字体/字号/文字色在属性面板修改后，设计画布、预览、导出运行一致；重开工程不丢失（CR20261203003）。
- [ ] 右上角关闭按钮背景色在“背景色”组的 `close-button` 四态槽可编辑；只改 normal 时 hover/pressed/disabled 保持默认；透明色不遮挡图标/点击（CR20261203004）。
- [ ] 子控件落在内容区，不进入标题栏；坐标相对内容区。
- [ ] `edge-margin` 改变后，边缘命中热区随之变化。
- [ ] 内容超出窗口时按预期裁剪，不溢出窗口外。
- [ ] 最小尺寸约 `100×60`，标题栏拖拽/缩放不破坏布局。

### 交互检查

- [ ] 拖标题栏：窗口移动。
- [ ] 拖四边/四角：八方向缩放；边缘出现对应光标，移出后恢复。
- [ ] `resizable=false`：不能缩放。
- [ ] 点击窗口：置顶到同级控件前面。
- [ ] 点击关闭按钮：窗口隐藏，`onClose` 触发。
- [ ] 缩放后子控件位置/尺寸符合锚点或绝对坐标预期。
- [ ] 设计画布“可见”复选框可控制模型 `visible`；预览按该值显示/隐藏。
- [ ] 保存重开后标题、可见性、子控件层级保留。

### 代码显示示例（导出工程）

> 事件注册由设计器完成：在事件页给 `btnOpen` 的 `onClick` 绑定 `onBtnOpen_Click`，导出工程的 `main.c`/`main.cpp` 会自动注册。用户只实现事件文件里的 handler。
>
> - **导出 C 工程**：生成 `events.c` 与 `UIInstance g_inst`（C ABI）。
> - **导出 C++ 工程**：生成 `events.cpp` 与 `UICornerstone::UICornerstone* g_ui`（C++ Binding；只链接 Binding，不要调用 C ABI `UICornerstone_FindControl`，否则 LNK2019）。

```c
// 导出 C 工程 events.c
void onBtnOpen_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    UIControlHandle wf = UICornerstone_FindControl(g_inst, "winFrameTest");
    if (wf) UICornerstone_SetBool(g_inst, wf, "visible", 1);
}
```

```cpp
// 导出 C++ 工程 events.cpp
void onBtnOpen_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    auto wf = g_ui->FindControl("winFrameTest");
    if (wf.IsValid())
        wf.SetBool(PropertyNames::kVisible, true);
}
```

- `g_inst` / `g_ui` 都由设计器生成、`main` 创建实例后自动赋值，不要改注册代码。
- 只有在**自写 C++ Binding 宿主**、手动 `SetCallback` 注册控件事件时，才需要自己捕获实例：

```cpp
// 仅用于自写 C++ Binding 宿主；设计器导出工程不需要这样改注册
btn.SetCallback(PropertyNames::kEventClick, [ui = ui.get()](const Event&) {
    auto wf = ui->FindControl("winFrameTest");
    if (wf.IsValid()) wf.SetBool(PropertyNames::kVisible, true);
});
```

### 获取 WinFrame 内部控件实例

WinFrame 是复合控件，业务子控件挂在 **ClientPanel** 下。分两类获取：

1. **有 id 的业务子控件**（例如 JSON 中 `id:"edit_5"`）：直接 `FindControl("edit_5")`。`FindControl` 查的是实例级 id 表，WinFrame/容器内的子控件也会注册，不是只查顶层。
2. **WinFrame 固定内部件**（`title-bar` / `title-label` / `close-button` / `client-panel`）：它们没有用户 id，必须用 `GetPtr`。

C++ Binding：

```cpp
auto wf = g_ui->FindControl("win_2");
if (!wf.IsValid()) return;

// 1) WinFrame 内的业务子控件：按 id 直接查
auto edit = g_ui->FindControl("edit_5");
if (edit.IsValid())
    edit.SetString(PropertyNames::kTextContent, "hello");

// 2) 固定内部件：GetPtr 取裸句柄，再包装成 Control
void* ch = wf.GetPtr(PropertyNames::kClientPanel);   // "client-panel"
if (ch) {
    auto client = g_ui->FromHandle(ch);
    // 往 WinFrame 添加子控件必须挂 client，不要直接 wf.AddChild(...)
    // client.AddChild(child);
}
```

C ABI：

```c
UIControlHandle wf = UICornerstone_FindControl(inst, "win_2");
UIControlHandle edit = UICornerstone_FindControl(inst, "edit_5");   // 业务子控件

void* ch = NULL;
if (wf && UICornerstone_GetPtr(inst, wf, "client-panel", &ch) && ch) {
    UIControlHandle client = (UIControlHandle)ch;
    // UICornerstone_AddChildControl(inst, client, child);
}
```

注意事项：

- `FindControl` 返回空/无效表示 id 不存在或未注册；使用前必须 `IsValid()`（C ABI 判 `NULL`）。
- **没有 `WinFrame::FindControl()` / 子树作用域版本**：C++ Binding 和 C ABI 的 `FindControl` 都是实例级平铺 id 表，也不提供公开的子控件枚举。设计器工程要求 id 全局唯一，因此按 id 直接查即可；如果多个实例可能复用同名 id，建议用前缀 id（如 `win_2.edit_5`）并在创建时 `SetControlId`，或自己维护 `id -> Control` 映射。
- 业务子控件有 id 才能被 `FindControl` 找到；编程式 `CreateXxx` 默认不注册 id，需要时调用 `SetControlId`，或保留创建返回的 `Control`/句柄。
- **向 WinFrame 添加子控件时，父级必须是 `client-panel`**，不能用 WinFrame 本体；标题栏/框架不是内容区。
- 标题建议用 `wf.SetString(PropertyNames::kTitle, "...")`（C ABI `UICornerstone_SetString(inst, wf, "title", ...)`），这样宿主 `m_title` 与 title-label 同步；不要只改 `title-label` 的 caption。
- 事件回调里的 `ctl` 是触发事件的控件句柄；如果它是 WinFrame 子控件，按 id `FindControl` 查找其他兄弟/子控件即可。

## 3. Dialog

### 视觉检查

- [ ] 属性面板有“确认按钮文本”“取消按钮文本”行，修改后设计画布立即更新。
- [ ] “显示确认按钮”可隐藏确认按钮。
- [ ] 内容子控件在内容区正确布局，按钮不遮挡内容。
- [ ] 居中/尺寸/背景/边框/阴影符合设置；层级在普通控件之上。

### 交互检查

- [ ] 预览中通过“可见”复选框或代码打开。
- [ ] 点确定：`onConfirm` 触发，弹窗关闭。
- [ ] 点取消：`onCancel` 触发，弹窗关闭。
- [ ] Esc/点击外部：按 `close-on-esc`、`close-on-click-outside` 关闭。
- [ ] `confirm-visible=false` 时确定按钮隐藏。
- [ ] 弹窗打开时点击下层控件不穿透；关闭后恢复。
- [ ] 一次只打开一个 Dialog；重复打开无残留。
- [ ] 保存重开后按钮文本、可见性、内容、事件保留。

### 代码打开示例（导出工程）

> 同样由设计器注册事件；在 `btnOpenDialog` 的 `onClick` 绑定 handler。C 工程用 `g_inst` + C ABI，C++ 工程用 `g_ui` + Binding。

```c
// 导出 C 工程 events.c
void onBtnOpenDialog_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    UIControlHandle dlg = UICornerstone_FindControl(g_inst, "dlgTest");
    if (dlg) UICornerstone_SetBool(g_inst, dlg, "visible", 1);
}
```

```cpp
// 导出 C++ 工程 events.cpp
void onBtnOpenDialog_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    auto dlg = g_ui->FindControl("dlgTest");
    if (dlg.IsValid())
        dlg.SetBool(PropertyNames::kVisible, true);
}
```

## 4. Popup

### 视觉检查

- [ ] 浮层位置/居中、宽高、背景、边框、阴影正常。
- [ ] 内容子控件不被裁剪；靠近边缘时被钳制。
- [ ] 层级高于普通控件；设计画布为编辑态显示。

### 交互检查

- [ ] 预览中通过“可见”复选框或代码打开。
- [ ] 点击浮层空白区：事件被吸收，不穿透下层。
- [ ] 点击外部/按 Esc：按配置关闭。
- [ ] 关闭后下层控件恢复交互。
- [ ] 调整窗口大小后居中浮层重新居中。
- [ ] 已知视觉残留：浮层关闭后底层 hover 可能保留到鼠标再次移动，不属于穿透。

### 代码打开示例

同 Dialog，把 id 换成 Popup 的 id。主界面“帮助 → 关于”本身就是一个 Popup，可先用来验证打开/关闭/外部点击。

## 5. ConfirmPopup

### 视觉检查

- [ ] 只有确认按钮，没有取消按钮；确认按钮文本/可见性正确。
- [ ] 内容区布局、居中、层级正常。

### 交互检查

- [ ] 点击确认或按 Enter：`onConfirm` 触发，浮层关闭。
- [ ] 按 Esc/点击外部：按配置关闭。
- [ ] `confirm-visible=false` 时确认按钮隐藏。
- [ ] 空白区吸收点击，不穿透。
- [ ] 重复打开/关闭无残留。

### 代码打开示例

同 Dialog/Popup，把 id 换成 ConfirmPopup 的 id。

## 6. Splitter

### 设置方式

**方式 A：普通父容器 + 显式链接**

两个 Panel 和 Splitter 必须是直接兄弟，Splitter 排在 Panel 之后：

```json
{ "type": "panel", "id": "leftPanel", "rect": { "w": 300, "h": 600 } },
{ "type": "panel", "id": "rightPanel", "rect": { "w": 500, "h": 600 } },
{ "type": "splitter", "id": "splitTest",
  "orientation": "vertical",
  "first-linked": "leftPanel",
  "second-linked": "rightPanel" }
```

属性面板类型标识行下方的“第一侧控件 id”“第二侧控件 id”会写入同一份模型并同步引擎指针。

**方式 B：h-flow / v-flow 邻居模式**

不要写链接，按顺序放：

```text
leftPanel → splitter → rightPanel
```

### 视觉检查

- [ ] `vertical` 为竖条、左右分栏；`horizontal` 为横条、上下分栏。
- [ ] 设置 `first-linked`/`second-linked` 或切换 orientation 后，设计器按方向把 second 对齐到 first 右侧（vertical）或下方（horizontal），分割条落在两者之间；旧工程重开或重设方向后自动对齐。
- [ ] 方向切换保持**新跨轴组尺寸**：竖→横组宽不变、横→竖组高不变；first/second 模型与 live 一致，second 右/下边界不超过 parent。
- [ ] 正常链接/打开路径 second 的轴向尺寸由引擎 ratio 决定，不被 first-based align 钉回模型宽度（`second.right`/`bottom` 不越界）。
- [ ] 第二面板右侧/下侧留白时，拖 Splitter/设 ratio 后 `second.right/bottom` 保持原组边界，不被拉到画布边缘（CR20261205001；DLL 8b0b 已实现）。
- [ ] anchor 父容器：三者同 `stretch-y`（竖条）/`stretch-x`（横条）且跨轴 offset 一致 → 跨轴固定、轴向 linked 可调；9 宫格/stretch/fill/单侧/混合/offset 不一致 → 布局优先并提示；方向切换后重新判定（CR20261205001；`linked-layout-mode` 可读）。
- [ ] 无 linked 手柄 Splitter（如属性面板标签列）：`SetFloat(ratio)`/拖拽触发 moved，label-width 1:1；单侧 half-link 只读回 ratio、不 moved（CR20261206001）。
- [ ] 清空 linked：属性面板把 `first-linked`/`second-linked` 选为“（未设置）”后，`GetPtr` 立即为空，拖拽/设 ratio 不再联动旧面板；单侧清空保留另一侧；两侧清空回手柄模式；保存/重开不复活（CR20261203007）。
- [ ] 事件面板：Splitter 选中后事件类型含 `onSplitterMoved`；绑定后设计期拖动/设 ratio 日志出现 handler；导出 `event_list.json` 含该事件（handler 内可用 ctl 的 `ratio` 读回）。CR20261206002 已复验：DLL `eb3c3472…`，导出 `Splitter testing.csd` 后拖动 split_3/split_7，ctl 非空，ratio **58.008%/63.017%**，`GetMovedPosition()` **0.630168**。
- [ ] thickness、线条 normal/hover/drag 色正常。
- [ ] 两侧面板初始比例符合 ratio，没有重叠/缝隙。
- [ ] 属性面板两侧链接行显示当前目标 ID。

### 交互检查

- [ ] 编辑画布拖动 Splitter：不触发智能对齐/网格吸附，两侧 Panel 不会因吸附错位；拖动释放后位置不回弹，保存重开保持。普通控件拖拽的对齐仍正常。
- [ ] 预览中拖动分隔条：两侧面板实时改变尺寸。
- [ ] 拖到极限受 first-min/second-min 限制，不把一侧拖没。
- [ ] 悬停/拖动颜色和光标变化，移出后恢复。
- [ ] 松开触发 `onSplitterMoved`，日志出现比例。
- [ ] 外层窗口缩放宽高：分栏链重新布局，不重叠/越界。
- [ ] 链接 ID 无效、两个 Panel 不同父容器：拖动不联动，不崩溃。
- [ ] 保存重开后链接、orientation、ratio、min size 保留。

### 已知限制

- 父容器是带 layout 引擎的 Panel（包括 anchor 等）时，Splitter 可能进入 engine-managed 模式，显式 `first-linked/second-linked` 不生效。请改用 h-flow/v-flow 邻居模式，或把三者放进无 layout 的普通容器。
- 普通容器保存/导出时，设计器会把带 `first-linked/second-linked` 的 Splitter 稳定排到两侧 Panel 之后；h-flow/v-flow 容器保持原邻居顺序。
- 如果导出 `layout.json` 中链接存在但预览仍不联动，保留最小布局用于定位。

## 7. ScrollBar

### 视觉检查

- [ ] 水平/垂直方向正确；thickness 与设计一致。
- [ ] 滑块长度随 page-size 变化；轨道/滑块 normal/hover/pressed 颜色正常。
- [ ] 范围 min/max、value 与属性面板一致。

### 交互检查

- [ ] 拖动滑块：value 实时变化，滑块跟手。
- [ ] 点击轨道：按 page-size 翻页。
- [ ] 鼠标滚轮落在滚动条上：按 step-size 步进（上减下增）。
- [ ] value 到达 min/max 后继续操作被钳制。
- [ ] `position-changed` 触发 `[Events]` 日志。
- [ ] 水平/垂直方向都测一遍。
- [ ] 保存重开后方向、范围、page-size、step-size、value 保留。

### 说明

独立 ScrollBar 只产生滚动值，不会自动滚动另一个控件。要验证“内容滚动”，请用 TextArea/ComboBox 的内嵌滚动条，或在导出工程中把 `onPositionChanged` 的值写回目标控件滚动属性。

## 8. 通用回归清单

- [ ] 保存 `.csd` → 关闭 → 重新打开 → 预览，控件、属性、链接、事件均保留。
- [ ] 设计画布选中、拖动、缩放、层级调整正常；弹层/WinFrame 可点选。
- [ ] 隐藏/禁用状态下不响应交互；恢复后正常。
- [ ] 窗口缩放后布局、Splitter、弹层位置正确。
- [ ] 导出 JSON 通过 `validate_layout --strict`。
- [ ] 导出 C/C++ 工程可编译；按钮打开弹窗/窗体、确认/取消、Splitter/ScrollBar 事件正常。
- [ ] `designer.log` / Console 无异常；`[Events]` 日志与绑定一致。
