// CanvasPane.h
// CornerstoneDesigner
//
// 中央画布：canvasArea 内工具栏下方创建**子视口**（承载被设计布局内容）。
// 纸面+网格画在**子视口内部**（最初设计）：
//   - 网格 = 单元瓦片纹理（白底 + #303030 线）+ scale-type=tile 平铺铺满视口；
//   - resize/splitter 只更新视口与瓦片 Image 的 rect（零纹理重建）；
//   - 仅缩放档/gridCell 变化时重建小瓦片（几 KB）。
// 事件回退（UICornerstone v1.1.1）：子视口内未被消费的事件回退 owner 树，
// splitter 拖拽等 owner 交互不受影响。主循环须显式驱动子视口
// ProcessEvents/Update/Render（见 App::run）。
// 交互：双击工具箱项 → 视口内放置控件；点击控件选中（选中框=Shape 多图元）、
// 拖动移动（网格吸附）；鼠标源由 App 注入（SDL 轮询）。

#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <set>
#include <map>
#include <unordered_map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

#include <nlohmann/json.hpp>

#include "Control.h"
#include "ControlModel.h"
#include "UICornerstoneAPI.h"
#include "Designer/Project.h"
#include "Designer/CodeEditor.h"
#include "Designer/FileWatcher.h"
#include "Designer/ComponentPackageValidation.h"

class Event;

namespace UICornerstone {
class UICornerstone;
}

namespace Designer {

class ThemeVariablesDialog {
public:
    using ApplyFn = std::function<bool(const nlohmann::json&, std::string&)>;
    void Open(UICornerstone::UICornerstone* ui, const nlohmann::json& vars, ApplyFn onApply);
    bool IsOpen() const;
    void Close();
private:
    void EnsureCreated();
    void Layout();
    void Refresh();
    void StoreVar();
    void LoadVar();
    UICornerstone::UICornerstone* m_ui = nullptr;
    nlohmann::json m_vars = nlohmann::json::object();
    ApplyFn m_onApply;
    Control m_dlg, m_list, m_name, m_value, m_status;
    Control m_add, m_del, m_apply, m_cancel;
    int m_selected = -1;
    int m_rows = 0;
    std::string m_loadedName;
    bool m_loading = false;
};

class ThemeManagerDialog {
public:
    using ApplyFn = std::function<bool(const nlohmann::json&, std::string&)>;
    using AssignClassFn = std::function<std::string(const std::string&)>;
    void Open(UICornerstone::UICornerstone* ui, const nlohmann::json& theme,
              ApplyFn onApply, AssignClassFn onAssignClass);
    bool IsOpen() const;
    void Close();
    Control DialogHandle() const { return m_dlg; }
    Control RuleListHandle() const { return m_ruleList; }
private:
    void EnsureCreated();
    void Layout();
    void RefreshRules();
    void RefreshVariants();
    bool StoreRule();   // 仅“更新规则/新增规则”显式写入；返回是否成功
    bool StoreCondition();
    void LoadCondition();
    void LoadRule();
    void SelectRule(int index);
    bool EnsureRuleTarget();   // 无选中规则时按当前选择器自动建规则（应用按钮兜底）
    nlohmann::json* scope();
    Control MakeLabel(const std::string& text, float x, float y, float w);
    Control MakeEdit(float x, float y, float w, const std::string& value = "");
    Control MakeCombo(float x, float y, float w,
                      const std::vector<std::pair<std::string, std::string>>& items);
    UICornerstone::UICornerstone* m_ui = nullptr;
    nlohmann::json m_draft = nlohmann::json::object();
    ApplyFn m_onApply;
    AssignClassFn m_onAssignClass;
    Control m_dlg, m_ruleList, m_selector, m_status;
    Control m_bg, m_text, m_border, m_textShadow;
    Control m_font, m_fontSize, m_radius, m_boxShadow;
    Control m_padL, m_padT, m_padR, m_padB;
    Control m_shadowX, m_shadowY, m_shadowBlur;   // 文字阴影偏移/柔光（shadow-offset-x/y、text-shadow-blur）
    Control m_shadowOn;                            // 文字阴影启用（shadow bool）
    Control m_add, m_del, m_updateRule, m_assign, m_varsBtn, m_apply, m_cancel;
    Control m_variantCombo, m_variantName, m_variantAdd, m_variantDel;
    Control m_scopeAddMedia, m_scopeAddContainer;
    Control m_condId, m_condQuery, m_condContainer;
    ThemeVariablesDialog m_varsDlg;
    bool m_colorSet[4] = { false, false, false, false };
    std::string m_colorValue[4];       // ColorPicker 当前颜色（无属性读回通道，只能缓存 color-changed）
    std::string m_loadedColorHex[4];   // LoadRule 时的颜色快照（未修改的颜色不写回）
    std::vector<std::string> m_fonts;
    std::vector<std::string> m_scopeKeys;
    std::string m_variant;
    int m_selected = -1;
    int m_ruleRows = 0;
    bool m_loading = false;
};

class CanvasPane {
public:
    CanvasPane();
    ~CanvasPane();
    CanvasPane(const CanvasPane&) = delete;
    CanvasPane& operator=(const CanvasPane&) = delete;

    // 创建：须在主布局 LoadLayout 后调用（canvasArea 已存在）。
    // toolbarH：canvasArea 顶部工具栏高度，子视口从该位置下方开始。
    // resourceRoot：assets 资源根（用于把字体等资源注册进内存 provider，供视口内控件解析）。

    bool Create(UICornerstone::UICornerstone& ui, Control canvasArea, float toolbarH,
                const std::string& resourceRoot);

    void Destroy();

    // 布局轮询（App 每帧调用）：canvasArea 矩形变化时同步视口与网格 rect（零纹理重建）。
    void TickLayout(float deltaSeconds);

    // 交互轮询（App 每帧调用）：放置/选中/拖动（鼠标源由 App 注入）。
    void TickInput();

    // 子视口驱动（App 主循环调用；v1.1.1 事件回退要求驱动其事件循环）
    void ProcessViewportEvents();
    void UpdateViewport(float deltaSeconds);
    void RenderViewport();
    UICornerstone::UICornerstone* Viewport() const { return m_viewport.get(); }

    // 工具箱联动：双击工具箱项 → 视口内放置对应控件
    void SetToolboxTree(Control tree);
    void locateToolboxNode(const std::string& query);   // F1.3：按名称定位工具项（展开+选中+滚动 ✗）
    void applyJsonFontSize(int px);   // F3.5：设置编辑域字号（10–28 钳制 + 标签回显 ✓）
    void SetDragCursorFn(std::function<void(bool)> fn) { m_dragCursorFn = std::move(fn); }
    // 鼠标源（App 注入 SDL 轮询；返回左键是否按下，填充窗口坐标）
    using MouseSourceFn = std::function<bool(float&, float&)>;
    void SetMouseSource(MouseSourceFn src) { m_mouseSource = std::move(src); }
    using KeySourceFn = std::function<bool()>;   // 返回 Delete 键按下沿（每帧轮询一次）
    void SetKeySource(KeySourceFn src) { m_keySource = std::move(src); }
    using CtrlSourceFn = std::function<bool()>;  // Ctrl 按住态（每帧轮询一次；多选修饰键）
    void SetCtrlSource(CtrlSourceFn src) { m_ctrlSource = std::move(src); }
    using MiddleSourceFn = std::function<bool(float&, float&)>;  // 中键按下 + 窗口坐标
    void SetMiddleSource(MiddleSourceFn src) { m_middleSource = std::move(src); }
    using SpaceSourceFn = std::function<bool()>; // 空格按住态（空格+左键拖拽平移）
    void SetSpaceSource(SpaceSourceFn src) { m_spaceSource = std::move(src); }
    using ShiftSourceFn = std::function<bool()>; // Shift 按住态（组件实例角手柄等比锁/自由切换）
    void SetShiftSource(ShiftSourceFn src) { m_shiftSource = std::move(src); }

    // 右侧控件树（tvTree）：画布控件增删/选中双向同步。
    void SetCanvasTree(Control tree);
    // P0-105：控件树拖拽父子（引擎内置换序 → reordered 回调回写模型/画布）
    void onTreeReordered(const Event& e);           // 仅记录参数（泵内不重入 ✗）
    void applyTreeReorder(const std::string& srcId, int hintKind,
                          const std::string& hintTarget);   // 下一帧处理
    bool m_treeReorderPending = false;
    std::string m_treeReorderSrc, m_treeReorderHintTarget;
    int m_treeReorderHintKind = 0;
    bool m_pendingPropRowsRebuild = false;   // Shape 图形类型切换：延迟重建属性行（回调内销毁本控件 ✗）
    bool m_pendingPropRefresh = false;       // Splitter 方向切换：延迟回填属性面板/选中框（回调内回填 ✗）
    // P0-105：控件树右键动作
    void treeDelete();
    void treeMoveInParent(int delta);
    void treeMoveToRoot();
    void syncZOrder(const std::string& parentId);   // 引擎 z 序 = 树序（树底=最前 ✓，与新建/载入一致 ✗）
    bool engineParentOf(const std::string& modelParentId, Control& outParent,
                        float& outOriginX, float& outOriginY);
    std::string benchTreeNodeLabel() const;   // 控件树画布根节点标签（Bench 控件 id）
    void selectTreeRow(const std::string& id);   // P0-107：右键行同步选中（模型+树）
    void applyStatePreview();         // P0-114：应用当前选中控件的记忆态 + 回显组合框 ✓
    void clearAllStatePreviews();     // P0-114：全部恢复真实态（预览模式/重建 ✗）
    int StatePreviewModeOf(const std::string& id) const;
    std::unordered_map<std::string, int> m_statePreviewById;   // P0-114：每控件记忆（0/缺省=跟随 ✗）
    std::function<void(int)> m_statePreviewUiFn;               // P0-114：回显组合框（选中变化 ✗）
    void ensureBenchId();                     // P0-112：bench id 预置/自愈（唯一 ✗）
    void syncTreeAdd(const std::string& parentId, const std::string& id,
                     const std::string& label);   // 层级挂接（parentId 空=顶层）
    void syncTreeRemove(const std::string& id);
    void syncTreeRename(const std::string& id, const std::string& label);   // 树节点标签更新
    void syncTreeSelection();
    // 控件 id 重命名（用户需求：代码引用）——模型/引用（子 parentId、tabs page-id、
    // 放置目标、选中集）/引擎 id 注册/锚定父 child-id/控件树 全链更新。
    // false = 无效（空/重复/含空白/保留键）——未做任何修改。
    bool renameControlId(const std::string& oldId, std::string newId);
    // 控件 id 行编辑完成再提交（防逐键改名致树节点反复重建——500ms 空闲/回车/切换选中）
    void commitPendingIdRename();

    // ── 事件面板（F4：右栏"事件"Tab）──
    // 绑定行：事件类型 ComboBox（按控件类型注册表过滤）+ handler EditBox + 建议命名/添加；
    // 已绑定列表：控件 id + 事件名 + handler + 删除（动态行——选中变化时重建）；
    // 持久化 extended["events"] = { "onClick": "handlerName" }（引擎布局 JSON 1:1）；
    // 冲突/不合规：C 标识符校验 + handler 唯一（ev_err 红字提示，拒绝添加）。
    void SetEventPanel(Control typeCombo, Control handlerEdit, Control suggestBtn,
                       Control addBtn, Control errLabel, Control listHost);
    void SetEventPanelVisible(bool visible);   // 事件 Tab 激活/离开：懒建/销毁 ListView
    void refreshEventPanel();      // 选中变化 / 绑定增删后刷新（下拉 + 列表）
    // 菜单事件（方案 2+菜单树）：menu-bar 选中时事件页显示菜单树
    void ensureMenuEventTree();
    void refreshMenuEventPanel();
    void syncMenuEventSelection();
    bool addOrUpdateMenuEventBinding(const std::string& path, const std::string& handler);
    bool removeMenuEventBinding(const std::string& path);
    std::string menuItemHandlerAt(const std::string& path) const;
    // StatusBar/ContextMenu 扁平 item 事件（status:<n> / ctx:<n>）
    void refreshFlatItemEventPanel();
    void syncFlatItemEventSelection();
    bool addOrUpdateFlatItemEventBinding(const std::string& path, const std::string& handler);
    bool removeFlatItemEventBinding(const std::string& path);
    std::string flatItemHandlerAt(const std::string& path) const;
    std::string suggestFlatItemHandlerName(const std::string& ctrlId, const std::string& path) const;
    bool addEventBinding(const std::string& ctrlId, const std::string& jsonEvent,
                         const std::string& handler);
    bool removeEventBinding(const std::string& ctrlId, const std::string& jsonEvent);
    bool addInstanceEventBinding(const std::string& instanceId, const std::string& eventKey,
                                 const std::string& handler);   // C3：实例 _comp_ 事件 ✗
    bool isValidIdentifier(const std::string& name) const;      // C 标识符规范
    // 全体绑定中唯一；excludeMenuPath 用于更新当前菜单项时排除其旧值
    bool isHandlerNameUnique(const std::string& name,
                             const std::string& excludeMenuPath = std::string()) const;
    std::string suggestHandlerName(const std::string& ctrlId, const std::string& jsonEvent) const;
    std::string suggestMenuHandlerName(const std::string& ctrlId, const std::string& menuPath) const;
    struct EventBinding {
        std::string controlId, jsonEvent, handler;
        std::string menuPath;   // 菜单项路径（普通控件为空）；仅导出/报告区分同 control+event
    };
    std::vector<EventBinding> collectEventBindings() const;     // 先序遍历全树（导出用）
    // 画布设置对话框（P0-84 绕过：对话框输入通道已证可用——id/窗口标题）
    void ShowBenchSettingsDialog();
    Control CreateViewportColorPickerForTest(float cx, float cy, float w, float h,
                                              const std::string& color);

    // P1-b 放置目标提示：主实例 statusBar（statusHint 段显示当前目标容器）。
    void SetStatusTarget(Control statusBar);
    // 属性面板容器（Delete 键归属判定：面板内编辑时画布不删控件——SDL 轮询不感知引擎焦点）。
    void SetPropertyPanel(Control panel) { m_propPanel = panel; }
    // 宿主导出的模态浮层（App 自有 Dialog）打开时，阻断画布 SDL 轮询交互
    void SetExternalOverlay(bool on) { m_externalOverlay = on; }

    // P2 多选：对齐命令下拉（tb_align，选中 ≥2 启用）+ 执行
    // （0-5：左/水平居中/右/顶/垂直居中/底；作用于选择集全局包围盒）。
    void SetAlignCommandControl(Control combo);
    void AlignSelection(int mode);
    // 引擎浮层消费点击标记（App 在工具栏下拉/菜单项回调中调用）：本帧画布交互跳过，
    // 防弹层项点击落到画布（SDL 轮询独立于引擎路由）误清选择。
    void SuppressCanvasClickThisFrame() { m_suppressCanvasClick = true; }

    // P1 预览模式（设计↔预览切换）：清选择/去网格线/关设计器交互（控件交互由引擎
    // 子视口事件驱动）；退出恢复网格与放置目标提示。
    void SetPreviewMode(bool on);
    void SetStatePreview(int mode);   // P0-114：设计态状态预览（0=跟随 1=常态 2=悬停 3=按下 4=禁用 ✗）
    void SetStatePreviewUiCallback(std::function<void(int)> fn) { m_statePreviewUiFn = std::move(fn); }
    void ShowRawJsonDialog();   // F3.5：所选控件原始 JSON（查看/编辑/应用 ✗）
    void ShowSlotManagerDialog();   // CR20261121001：声明式槽控件管理（目标/槽位/JSON 编辑）
    void ShowThemeDialog();     // 项目顶层 theme JSON（高级；预览/导出生效）
    void ShowThemeManagerDialog();   // 可视化主题管理器（规则/类）
    // CR20261129004：事件面板 → 控件级 Tooltip 回调（生成 handler 代码）
    bool addTooltipCallback(const std::string& ctrlId, const std::string& handler);
    bool removeTooltipCallback(const std::string& ctrlId);
    void ShowTooltipCodeDialog(const std::string& handler);
    std::vector<std::pair<std::string, std::string>> collectTooltipCallbacks() const;
    nlohmann::json tooltipCallbacksJson() const;
    bool ApplyThemeFile(const std::string& path);   // 独立加载/应用主题文件（模板/用户文件）
    bool ResetSelectedDefaults();                    // 重置选中控件/组件实例的外观显式覆盖（回退主题/默认）
    void OnDesignerThemeChanged();                   // 设计器 UI 主题切换后刷新属性面板等动态配色
    bool ExportThemePackage(const std::string& path);   // 设计 19：导出 cornerstone.theme 主题包
    std::string ProjectThemeText() const;   // 项目主题 JSON（预览实例即时同步用）
    // 设计 19：组件包导出/导入（阶段 A）与组件映射表生成（阶段 G）
    bool ExportComponentPackage(const std::string& path);          // 导出全部组件包
    bool ExportSelectedComponentPackage(const std::string& path);  // 导出选中/当前编辑组件包（含依赖闭包）
    bool ImportComponentPackage(const std::string& path);          // 导入标准组件包（或旧布局 components 兼容）
    bool GenerateComponentMapFromPackage(const std::string& packagePath,
                                         const std::string& outPath);   // 生成 .ccompmap.json（默认前缀映射）
    bool GenerateComponentMapFromPackage(const std::string& packagePath,
                                         const std::string& outPath, bool onlyConflicts);
    bool GenerateComponentMapFromPackages(const std::vector<std::string>& packagePaths,
                                          const std::string& outPath, bool onlyConflicts = false);
    void ShowGenerateComponentMapDialog(const std::string& packagePath,
                                        const std::string& outPath);
    void ShowGenerateComponentMapDialog(const std::vector<std::string>& packagePaths,
                                        const std::string& outPath);
    std::string assignStyleClassToSelection(const std::string& cls);

    void ShowCreateComponentDialog();   // 组件系统：选中控件创建组件（名称对话框 ✗）
    void EditSelectedComponent();   // C2：编辑选中组件实例（进入模板编辑 ✗）
    bool EnterComponentEdit(const std::string& name);
    void ExitComponentEdit(bool apply);
    bool IsEditingComponent() const { return !m_editingComponent.empty(); }
    void ShowComponentPropsDialog();   // C2：组件 props 声明（JSON 编辑 ✗）
    void ShowComponentPartsDialog();   // CR20261211003：组件 parts 可视化声明
    bool applyComponentPartsText(const std::string& text);   // 高级 JSON/校验入口
    void loadComponentPartEditor(int index);
    void saveComponentPartFromEditor();
    void deleteComponentPartFromEditor();
    void refreshComponentPartsList();
    void ShowColorExprDialog(const std::string& id, const std::string& prop,
                            const std::string& grp, const std::string& state);   // C4：颜色槽表达式（引擎 P0-110 前的绑定入口 ✗）
    void ShowPropExprDialog(const std::string& id, const std::string& key,
                            const std::string& title);   // P109：数值/布尔属性表达式入口 ✗
    void ShowInstancePropsDialog();   // C3：组件实例 props 传值（JSON 编辑 ✗）
    void DeleteSelectedComponent();   // 组件管理：删除组件定义及其全部实例（✗）
    void ConfirmDeleteComponent(const std::string& name);   // 确认删除（含嵌入检查 ✗）
    void DeleteComponentByName(const std::string& name);    // 工具箱右键删除 ✗
    void EditComponentByName(const std::string& name);      // 工具箱右键编辑 ✗
    void RenameSelectedComponent();                         // 组件管理：重命名选中实例的组件
    void RenameComponentByName(const std::string& name);    // 工具箱右键重命名
    void ShowRenameComponentDialog(const std::string& oldName);
    bool renameComponent(const std::string& oldName, const std::string& newName,
                         std::string& err);                 // 重命名定义并同步全部引用/实例（可撤销）
    bool IsComponentName(const std::string& id) const { return m_components.contains(id); }
    bool componentEmbeddedIn(const std::string& name, std::string* by) const;
    bool applyComponentDelete(const std::string& name);   // 实际删除（延迟消费/自测复用 ✗）
    void buildComponentPropRows(ControlModel& m);
    // CR20261213001：嵌套组件 part 叶子写回（path 为 part 名链；外部值只写 parts 子树）
    void writeNestedComponentPart(const std::string& id,
                                  const std::vector<std::string>& path,
                                  const std::string& leafPath,
                                  const nlohmann::json& value);
    void applyInstanceStateProps(const std::string& text);
    bool EnsureCodeEditorProject(bool activate, std::string& err);
    void syncWorkspaceCanvasVisibility();
    void ShowMessageDialog(const std::string& msg);   // C2：阻断性提示（模态对话框 ✗）
    void ShowAboutPopup(const std::string& msg);      // 关于：UICornerstone 弹层（点外部关闭）
    void ensureCompBar();
    void setCompBarVisible(bool on, const std::string& name);   // C2 模式条（独占第二行 ✗）
    bool applyComponentPropsText(const std::string& text);
    bool applyRawJsonText(const std::string& text, const std::string& targetId, bool whole);
    void ShowHandlerCodeDialog(const std::string& handler);   // F4.6：编辑事件生成代码（函数体 ✗）
    void DragCodeEditor(float x, float y, bool down);   // 代码编辑器窗口拖动（legacy/工程模式）
    void DragSlotDialog(float x, float y, bool down);
    bool pointInAnyVisiblePopup(float x, float y);   // 主实例/子视口可见 Popup 命中
    bool pointInDesignPopupControl(float x, float y); // 设计期常显的项目 Popup 族（不阻断画布点选）
    void applyHandlerCodeText(const std::string& handler, const std::string& includes,
                              const std::string& body);
    bool createComponentFromSelection(const std::string& name,
                                     const std::string& sourceId = std::string());   // 模板=源控件子树 ✗
    void syncToolboxComponents();                                  // 工具箱"组件"动态分组 ✓
    Control createComponentPlaceholder(const std::string& name, float x, float y,
                                       float w, float h);           // 设计态占位块 ✗
    // C4：实例画布内可视化（模板展开为幽灵控件；不序列化/不进树/不参与选择 ✗）
    void expandComponentGhosts(const std::string& instanceId);
    void clearComponentGhosts(const std::string& instanceId);
    void expandAllComponentGhosts();
    void tickComponentGhosts();
    bool updateComponentGhostRoot(const std::string& instanceId);  // 实例 R/模板 D变化 → 原地更新幽灵根 rect/scale
    std::string buildGhostNode(const nlohmann::json& node, const std::string& parentId,
                               const std::string& owner, const nlohmann::json& props,
                               int depth, bool rootOverride, float rootW, float rootH,
                               std::set<std::string>& stack);
    static bool isGhostModel(const ControlModel& m) {
        return m.props.extended.contains("_compGhost");
    }
    bool isComponentType(const std::string& type) const {
        return m_components.is_object() && m_components.contains(type);
    }
    bool IsPreviewMode() const { return m_previewMode; }

    // 删除选中控件：销毁视口控件 + 移除模型 + 取消选中（清空属性面板/隐藏选中框）。
    void deleteSelected();
    // F2.5 撤销/重做（快照式：模型序列化入栈；同键短时编辑合并为一步）
    static constexpr size_t kMaxUndoSteps = 50;     // 需求 F2.5：至少 50 步
    void commitUndo(const std::string& coalesceKey = "");   // 操作后记录（加载/恢复期挂起）
    bool Undo();
    bool Redo();
    bool CanUndo() const { return m_undoPos > 0; }
    bool CanRedo() const { return m_undoPos + 1 < m_undoStack.size(); }
    // 滚轮滚动动态区（mouse-wheel 事件载荷 scrollY；propDynamic 与 tabProperty 双订阅）
    void ScrollDynamicBy(float scrollY);

    std::set<size_t> m_fixedWidthRows;   // 固定宽行（ColorPicker 120，宽度同步跳过）
    float m_seenDynW = -1.0f;            // 动态区容器宽观测（splitter 拖动后同步滚动条/行宽）
    float m_seenDynH = -1.0f;            // 动态区容器高观测（窗口缩放/弹性高度后同步树/滚动区）
    float m_propTreeLabelNeed = 0.0f;    // 当前属性树最长标签估算宽（深度/缩进后）
    Control m_propSplit;                 // 属性树标签列拖拽分界（Splitter 手柄模式）
    float m_propLabelUserW = 0.0f;       // 用户拖拽后的标签列宽（0=按内容自动）
    int   m_propTreeMaxDepth = 0;        // 当前属性树结构最大层级（估算标签列起点）
    float m_propSplitLastBoundary = 0.0f;// 上一步同步后的分界 x（区分鼠标拖动与双击/键盘）
    float m_seenEvW = 0.0f;              // 事件行宽观测（splitter 拖动）
    void syncDynamicWidth();             // 容器宽变化 → 滚动条/行宽同步
    void syncEventWidth();               // 事件列表行宽跟随（h-flow 按比例）
    void ensureEventList();              // 事件页可见时懒建 ListView

    // 属性面板联动（App 注入；选中回填面板，面板变更回写控件）
    void SetPropertyControls(Control x, Control y, Control w, Control h,
                             Control caption, Control color,
                             Control visible, Control enabled);

    // ── Schema 驱动动态属性区 ──
    // 加载引擎 declarative-ui.schema.json（$defs 按控件类型提供属性清单+类型）。
    bool LoadSchema(const std::string& path);
    bool LoadPartTypes(const std::string& path);
    // propDynamic 容器（主实例 v-flow panel）接线；选中控件时按 schema 重建行。
    void SetDynamicPropsContainer(Control box);
    void rebuildDynamicRows();

    // 缩放档（0.25~2.0）。改变 z → 重建网格瓦片（小纹理）。
    void SetZoom(float zoom);
    float GetZoom() const { return m_zoom; }
    // 缩放变化通知（App 接线：同步缩放档下拉）——所有缩放路径（含滚轮）统一触发
    using ZoomChangedFn = std::function<void()>;
    void SetZoomChangedFn(ZoomChangedFn fn) { m_zoomChangedFn = std::move(fn); }
    // 文档脏标记通知（App 接线：窗口标题"未保存 *"）——编辑提交/撤销/重做时触发
    using DirtyChangedFn = std::function<void()>;
    void SetDirtyChangedFn(DirtyChangedFn fn) { m_dirtyFn = std::move(fn); }
    // 代码编辑器源文件脏状态通知（App 更新窗口标题；不混入画布 m_dirty）
    void SetSourceDirtyChangedFn(DirtyChangedFn fn) { m_sourceDirtyFn = std::move(fn); }

    // 设计画布尺寸（基准窗体，缺省 1280×800）：bench 固定为设计尺寸（不随视口/缩放漂移），
    // 纸面=设计尺寸区域；根级锚定（P0-61）/导出以此为基准。
    void SetCanvasSize(float w, float h);
    float GetCanvasW() const { return m_designW; }
    float GetCanvasH() const { return m_designH; }

    // 画布（Bench）编辑（用户需求）：空白处单击选中画布 → 属性栏可改 id/标题/
    // 尺寸/缩放模式/背景色（alpha=0 透明——游戏场景 UI 叠加透出）。缩放模式与
    // 背景随导出 viewport 携带（预览生效）；标题经 .csd metadata（预览窗口标题）。
    bool IsBenchSelected() const { return m_benchSelected; }
    const std::string& BenchWindowTitle() const { return m_benchTitle; }
    const std::string& BenchId() const { return m_benchId; }
    // 预览实例：.csd metadata 的 contextMenuTargets 不在布局 JSON 内，加载后补绑定。
    void ApplyContextMenuTargets(UICornerstone::UICornerstone* ui);

    void SetGridVisible(bool visible);
    bool IsGridVisible() const { return m_gridVisible; }
    void SetGridCellSize(float px);
    void SetSnapEnabled(bool snap) { m_snapEnabled = snap; }      // 吸附到网格
    bool IsSnapEnabled() const { return m_snapEnabled; }
    void SetAlignEnabled(bool on) { m_alignEnabled = on; }        // 吸附到控件（智能对齐）
    bool IsAlignEnabled() const { return m_alignEnabled; }

    // 内容：渲染 ControlModel 树为画布控件（交互阶段接入）。
    void SetContent(std::unique_ptr<ControlModel> root);
    void Rebuild();

    // 坐标互转（窗口坐标 ↔ 画布逻辑坐标）。
    bool ScreenToCanvas(float sx, float sy, float& cx, float& cy) const;
    bool CanvasToScreen(float cx, float cy, float& sx, float& sy) const;

    // 画布尺寸（画布逻辑坐标）与纸面窗口区域。
    SRect CanvasRect() const;
    SRect ViewportRect() const;

    // 放置控件查询：按 id 取逻辑 rect（供 App/探针使用）。
    bool GetPlacedRect(const std::string& id, SRect& out) const;
    // 放置控件查询：按 id 取控件 rect（引擎 getRect=逻辑值，bench scale 不改 rect；
    // 与 GetPlacedRect 等价，供迁移回归比对）；未找到返回 false。
    bool GetPlacedViewRect(const std::string& id, SRect& out) const;
    // 放置控件查询：按 id 取当前逻辑字号（供 App/探针使用）；未找到返回 false。
    bool GetPlacedFontPx(const std::string& id, float& out) const;
    // 放置控件写入：按 id 设置像素字号（writeFontPx 双路）；未找到返回 false。
    bool SetPlacedFontPx(const std::string& id, float px);
    // 放置控件查询：按 id 取当前背景色（供 App/探针使用）；未找到返回 false。
    bool GetPlacedColor(const std::string& id, UIColor& out) const;

    // 画布控件点击（画布坐标）。
    using ClickHandler = std::function<void(const std::string& id, float cx, float cy)>;
    void SetClickHandler(ClickHandler handler) { m_clickHandler = std::move(handler); }

    // ── 项目/布局 IO（菜单：新建/打开/保存/另存为/导入 JSON/导出 JSON）──
    bool SaveProject(const std::string& path);      // 写 .csd（metadata + layout 整包）
    bool OpenProject(const std::string& path);      // 读 .csd → 重建画布（清空前置）
    bool ExportLayout(const std::string& path);     // 写引擎兼容布局 JSON（F7.1）
    bool moveTabPage(const std::string& tabsId, int from, int to);   // 页序调整（拖动排序内核）
    bool ExportCode(const std::string& dir);        // F4.4/F7.2/F7.3：可编译 C 宿主工程导出
    bool ExportCodeCpp(const std::string& dir);     // F7.4：可编译 C++（C++ Binding）宿主工程导出
    bool ExportReport(const std::string& dir, int shotW = 0, int shotH = 0);   // F7.3：项目报告（report.md + screenshot.png；shotW/H>0 表示截图已由调用方（预览实例）写入）
    bool WriteScreenshotPng(const std::string& path, const uint8_t* px, int w, int h);   // 轻量 PNG 写出（报告截图共用编码器）
    void SetShareDir(const std::string& dir) { m_shareDir = dir; }   // 设计器 exe 目录（sdk 头/DLL/assets 分发源）
    bool ImportLayout(const std::string& path);     // 读引擎布局 JSON → 重建画布
    void NewProject();                              // 清空画布（新建）
    nlohmann::json serializeLayoutJson(bool stripThemeDefaults = false) const;   // 模型树 → 引擎兼容布局 JSON；runtime=true 去除设计器默认显式样式
    bool buildFromLayoutJson(const nlohmann::json& layout, bool useViewportSize);  // 布局 JSON → 画布
    void clearCanvas();                             // 清空全部画布控件/模型/树节点
    const std::string& ProjectPath() const { return m_projectPath; }
    void SetProjectPath(const std::string& p) { m_projectPath = p; }
    void SetStatusHint(const std::string& text) { setStatusHint(text); }   // 状态栏提示（App 用）
    const std::string& StatusHintText() const { return m_statusHintText; }   // 最近一次全局状态栏提示（自测用）
    bool SelfTestIo(const std::string& dir);        // auto=2 自测：放置→保存→打开→导出→导入往返
    void SelfTestPlaceSample();                     // auto=3 冒烟：放置少量样例控件（预览窗口测试）

    // ── 设计 21 阶段 1：工程模式 / 回调入口 / 代码编辑器 ──
    bool IsProjectMode() const { return m_hasProject; }
    const ProjectManifest& ProjectInfo() const { return m_project; }
    const nlohmann::json& CallbackEntries() const { return m_callbackEntries; }
    std::string ProjectDisplayName() const;
    std::string SuggestedConvertProjectName() const;
    std::string ProjectManifestPath() const { return m_hasProject ? m_project.manifestPath : std::string(); }
    std::string ProjectRootPath() const { return m_hasProject ? m_project.projectRoot : std::string(); }
    std::string ValidatorExePath() const;
    bool CreateProject(const std::string& parentDir, const std::string& name,
                       const std::string& language, std::string& err);
    bool OpenProjectDocument(const std::string& cdprojPath, std::string& err);
    bool SaveProjectDocument(std::string& err);
    bool SaveProjectAsDocument(const std::string& parentDir, const std::string& newName,
                               std::string& err);
    bool ConvertLegacyToProject(const std::string& parentDir, const std::string& name,
                                const std::string& language, std::string& err);
    bool RegenerateProjectArtifacts(std::string& err, bool* conflict = nullptr);
    bool OpenCodeEditor(const std::string& relFile = std::string(),
                        const std::string& symbol = std::string());
    // 在代码编辑工作区打开/激活虚拟文档（原始 JSON/主题 JSON/槽 JSON/组件属性等，不落盘，保存时 apply）
    bool OpenEditorVirtualDocument(const std::string& key, const std::string& title,
                                   const std::string& text, const std::string& language,
                                   std::function<bool(const std::string&, std::string&)> apply);
    void SetCodeEditorOptions(const CodeEditorOptions& options);
    void RequestCloseCodeEditor();                    // 返回画布页入口（dirty 确认由 CodeEditor 处理）
    void CloseCodeEditorProject();
    void TickCodeEditor(double deltaSeconds);
    bool IsCodeEditorDirty() const;
    bool HasUnsavedSourceChanges() const;
    bool IsCodeEditorOpen() const;                    // 工作区编辑页是否当前可见（画布页时 false，文件标签保留）
    void SetWorkspaceCanvasActive(bool active);       // 工作区页切换：画布页可见性/输入/子视口互斥
    bool IsWorkspaceCanvasActive() const { return m_workspaceCanvasActive; }
    CodeEditor& CodeEditorWindow() { return m_codeEditor; }
    const CodeEditor& CodeEditorWindow() const { return m_codeEditor; }
    std::vector<std::string> BrokenProjectCallbacks() const;   // 当前 broken 回调入口（排序）
    std::string SelfTestIdOfType(const std::string& type) const;   // auto=3：样例控件 id（预览实例校验）
    std::string SelfTestLastIdOfType(const std::string& type) const; // auto=3：最后一个该类型样例控件 id

    // ── 资源面板（布局级 resourceProviders：插入/删除按钮 + 名称弹窗 + 目录对话框）──
    void SetResourcePanel(Control list);            // lvResource 接线（App）
    bool AddResourceProvider(const std::string& name, const std::string& path);   // 唯一校验
    bool UpdateSelectedResourceProvider(const std::string& name, const std::string& path);  // 修改选中行（唯一校验排除自身）
    bool SelectedResourceProvider(std::string& name, std::string& path) const;    // 选中行回填（App 弹窗）
    void RemoveSelectedResourceProvider();          // 删除列表选中行
    void refreshResourceList();                     // 列表重填（名称/路径）
    void mountResourceProviders();                  // 设计态挂载（LoadLayout 顶层 resourceProviders）
    const std::vector<std::pair<std::string, std::string>>& ResourceProviders() const { return m_resourceProviders; }

private:
    // 画布内容（被设计控件，z 序 = vector 序）
    struct PlacedControl {
        std::unique_ptr<ControlModel> model;
        Control ctl;
        std::string parentId;        // 容器子控件：父容器 id（空=画布根）
    };

    void refreshLayout();          // 同步视口与网格 Image rect（零重建）
    void applyCanvasSize();        // 设计尺寸 → SetCanvasSize（P0-61③ 即时）+ 视口/纸面/滚动条刷新
    void selectBench();            // 选中画布（Bench）——属性面板显示画布行
    void buildBenchRows();         // 画布属性动态行（id/标题/缩放模式/背景色）
    void applyBenchBackground();   // 画布背景 → 设计器画布视口（WYSIWYG；alpha=0 透明）
    void updateViewportRect();     // 视口尺寸 = 内容区扣除滚动条边条（设计尺寸/缩放变化须重算）
    void updateGridRect();         // 纸面/网格 rect = 设计尺寸（逻辑；drawRect=设计尺寸×zoom）
    void clampPan();               // 平移钳制（纸面小于视口→居中；大于→边缘不越界）
    void applyPan();               // 平移 → 视口锚点偏移（recompute 会重置锚点，须重算增量）
    void onWheel(float scrollY);   // 滚轮：Ctrl=按档缩放（光标锚点）；普通=垂直滚动
    void SetZoomAt(float zoom, float sx, float sy);   // 缩放并保持光标下画布点屏幕位置不变
    void syncScrollBars();         // 画布滚动条：rect/范围/值/可见性（纸面超出视口时显示）
    void updateStatusPos(bool inVp, float cx, float cy);   // 状态栏鼠标画布坐标（视口外 "-"）
    void registerGridTile();       // 生成瓦片 PNG → RegisterResource（含首次 provider 触发）
    void createGridImage();        // 在子视口内创建网格 Image（scale-type=tile）
    void rebuildGridTile();        // registerGridTile + createGridImage（缩放档变化）
    void styleControl(const std::string& toolboxId, Control ctl,
                      ControlModel& model);   // 放置控件默认样式（白纸上可见；同步模型 colors）

    void tickInput();              // 交互轮询：放置/选中/拖动
    void processPendingPropRowsRebuild();   // Shape 图形类型切换 → 延迟重建属性行
    void placeControl(const std::string& toolboxId, float cx, float cy, bool fromDrag = false);
    Control createViewportControl(const std::string& toolboxId, float x, float y,
                                  float w, float h, ControlModel& model) const;
    bool hitTest(float cx, float cy, std::string& outId);   // 非 const：子控件命中需 placedById（非 const）
    ControlModel* findModel(const std::string& id);
    PlacedControl* placedById(const std::string& id);
    // P1-a：控件画布全局原点（沿 parentId 链累加局部 rect；WinFrame 加 ClientPanel 内容偏移）
    void globalOriginOf(const PlacedControl& pc, float& gx, float& gy);
    // P1-b：容器 id → 挂载父控件（WinFrame 严格 ClientPanel）+ 内容区全局 rect
    bool resolveContainer(const std::string& id, Control& outParent, SRect& outContentRect);
    // StatusBar：释放拖动/缩放后回吸到父内容区底部并铺满宽度
    void snapStatusBarToDock(PlacedControl& pc);
    void setPlaceTarget(const std::string& id);   // 更新当前放置目标 + 状态栏提示
    void refreshPlaceTargetHint();
    void setStatusHint(const std::string& text);  // 状态栏 statusHint 段写入 + 重排（P0-53 过渡）
    void writeStatusItem(const char* itemId, const std::string& text);   // 状态栏段写入 + 重排
    void refreshStatusRight();                    // 状态栏右段：缩放/控件数/网格
    void refreshStatusSelection();                // 状态栏选中状态段：未选中控件 / 已选中 N 个控件
    // 智能对齐（x/y 为选中控件局部坐标，引用修正）：命中轴吸附+参考线更新；返回命中轴
    void applyAlignSnap(float& x, float& y, float w, float h, bool& hitX, bool& hitY);
    void selectItem(const std::string& id);
    // P2 多选：选择集维护（m_selectedId = 主选 = 末位）、次级外框、包围盒、组拖动
    void setSelection(std::vector<std::string> ids);
    void toggleSelection(const std::string& id);
    void updateSelOutlines();
    // P2 框选（橡皮筋）：空白处按下拖动 → 相交控件选择（Ctrl=并入当前选择；微小移动=空白点击）
    void beginBand(float cx, float cy, bool additive);   // 起框：重建面板置顶（z 序）+ 记录起点
    void updateBand(float cx, float cy);
    void finalizeBand(float cx, float cy);
    void selectionGlobalBBox(float& x, float& y, float& w, float& h);
    void parentGlobalOriginOf(const PlacedControl& pc, float& px, float& py);
    // P0-61：锚定目标父级——容器子控件→容器；顶层→根（bench，经 Root() 暴露）
    Control anchorParentOf(const PlacedControl& pc);
    // P0-59：引擎重排（布局切换/锚点应用）后同步全部模型 rect——防模型失配致选不中
    void syncModelsFromEngine();
    void beginGroupDrag(const std::string& primaryId);
    void applyGroupDelta(float dx, float dy);          // 引擎路径：增量
    void applyGroupFromStart(float dx, float dy);      // 设计器路径：起始快照绝对
    std::string readCaptionOf(const std::string& id);  // 多选共有属性：caption 读取（含内部 Label 直控）
    void applyCaptionTo(const std::string& id, const std::string& v);
    void writeColorSlotTo(const std::string& id, const std::string& prop,
                          const std::string& grpName, const UIColor& c);   // P2 多选：颜色槽批量写
    // CR20261211002：Dialog/ConfirmPopup 按钮对象的嵌套颜色槽（extended[key].colors.*）
    void writeDialogButtonColor(const std::string& id, const std::string& key,
                                const std::string& grpName, const std::string& state,
                                const UIColor& c);
    void writeStringPropTo(const std::string& id, const std::string& prop,
                           const std::string& v);                          // P2 多选：string 行批量写
    void applyComboItemsText(ControlModel& m, const std::string& text);    // 结构化：combo items 文本 → 模型 + 引擎同步
    void applyStatusBarItemsText(ControlModel& m, const std::string& text);  // 结构化：状态栏段
    void applyListColumnsText(ControlModel& m, const std::string& text);     // 结构化：列表列（标题|宽度）
    void applyListRowsText(ControlModel& m, const std::string& text);        // 结构化：列表行（| 分隔单元格）
    void syncListRows(ControlModel& m, int engineRowCount);                  // 列表行引擎重放（列变更后亦调用）
    void applyTreeItemsText(ControlModel& m, const std::string& text);       // 结构化：树节点（> 数量=层级）
    // 结构化模型 → 引擎同步（加载/打开路径复用；文本编辑路径由 apply*Text 调用）
    // oldIds/oldCount：引擎当前（旧）状态——编辑路径按旧移除，加载路径传空/0
    void syncComboItems(ControlModel& m);
    void syncStatusBarItems(ControlModel& m, const nlohmann::json& oldItems);
    void syncListColumns(ControlModel& m, int engineColCount);
    void syncTreeItems(ControlModel& m);
    void applyMenusText(ControlModel& m, const std::string& text);         // 结构化：menu-bar menus（> 层级/@快捷键/-- 分隔）
    void syncMenus(ControlModel& m, const nlohmann::json& oldMenus);
    void bindMenuEvents(ControlModel& m, Control panel, const nlohmann::json& items,
                        const std::string& basePath);   // 递归回放 events.onClick
    void applyTabsText(ControlModel& m, const std::string& text);          // 结构化：tab-control tabs（一行一页签标题）
    void syncTabs(ControlModel& m, const nlohmann::json& oldTabs);
    void applyContextMenuItemsText(ControlModel& m, const std::string& text); // 结构化：context-menu items
    void syncContextMenuItems(ControlModel& m, const nlohmann::json& oldItems);
    void bindContextMenuTarget(const std::string& menuId);
    // CR20261211005：context-menu-id JSON 字段 ↔ m_contextMenuTargets/旧 metadata 兼容迁移
    void setTargetContextMenuField(const std::string& targetId, const std::string& menuId);
    void clearContextMenuFieldForMenu(const std::string& menuId, bool unbindEngine = false);
    void syncBenchContextMenuBinding();
    void setContextMenuTargetMapping(const std::string& menuId, const std::string& targetId);
    void rebuildContextMenuTargetsFromFields();
    void migrateLegacyContextMenuTargets(const std::map<std::string, std::string>& legacy);
    void pruneContextMenuTargetsForIds(const std::vector<std::string>& removedIds);
    void bindAllContextMenuTargets();
    std::map<std::string, std::string> m_contextMenuTargets;   // ContextMenu id -> target control id
    void removePlacedSubtree(const std::string& rootId);                   // 销毁放置控件子树（引擎/模型/树）
    std::string resolvedParentIdOf(const std::string& targetId);
    void syncTabCurrentToPage(const std::string& pageId);   // 树选页 Panel → 切换所属 TabControl 当前页
    bool effectivelyVisible(const PlacedControl& pc);        // 自身+祖先链引擎可见位（隐藏页子树不参与命中）
    bool isTabPage(const std::string& id);                   // id 是否 Tab 页 Panel（父为 TabControl）
    bool isSelectedTabPage();                                // 选中项=Tab 页 Panel（禁手柄/禁反向同步）
    int  tabItemIndexAt(const std::string& tabId, float cx, float cy,
                        bool clampToNearest);   // P0-91① 页签项命中（局部→画布；clamp=拖放就近钳位）
    void writeTabColorTo(const std::string& id, const std::string& key, const UIColor& c);  // P0-90 页签配色
    // Tab 页删除：文本行 ↔ 旧页配对（标题优先；等行数按序兜底=就地改标题）+ 确认弹窗
    nlohmann::json pairTabsWithOld(const nlohmann::json& oldTabs,
                                   const std::vector<std::string>& lines,
                                   std::vector<std::string>& deletedOut);
    void showTabDeleteConfirm(const std::string& tabsId, const std::string& pendingText,
                              const std::string& msg);
    Control m_tabDeleteDlg;                                  // 删除页确认对话框（懒建复用）
    ThemeManagerDialog m_themeMgr;
    std::map<std::string, std::string> m_tooltipCallbacks;   // 控件 id → Tooltip handler（随工程 metadata 保存）

    // CR20261121001：声明式槽控件管理
    struct SlotTargetInfo {
        std::string label;
        std::string kind;                       // tree/list-column/list-row/list-cell/menu/context-menu/tab/status
        std::vector<std::string> path;          // extended JSON 内路径（数组用十进制下标）
        std::string slotKey;                    // leadingControl/editorControl；cellControls 为空
        bool cellEntry = false;                 // true=cellControls[] 条目
        int cellCol = -1;
    };
    std::vector<SlotTargetInfo> m_slotTargets;
    std::string m_slotHostId;
    Control m_slotDlg, m_slotTargetCombo, m_slotHint, m_slotEditBtn, m_slotPropBtn,
            m_slotAddBtn, m_slotTypeCombo, m_slotKindCombo, m_slotClearBtn, m_slotCloseBtn;
    Control m_slotCellRow, m_slotCellCol, m_slotCellHint;
    std::vector<std::string> m_slotKindValues;   // 槽位类型下拉平行表（leadingControl/editorControl/cellControls）
    bool m_slotDlgPropHide = false;   // 属性编辑主动隐藏对话框：忽略 close 回调
    bool m_slotDlgDragging = false;
    float m_slotDlgDragOffX = 0.0f, m_slotDlgDragOffY = 0.0f;
    void buildSlotTargets(ControlModel& m);
    nlohmann::json* resolveSlotTarget(ControlModel& m, const SlotTargetInfo& t);
    nlohmann::json slotTargetTemplate(const SlotTargetInfo& t);
    bool applySlotTargetJson(const std::string& hostId, const SlotTargetInfo& t,
                             const std::string& body);
    bool upsertSlotCell(const std::string& hostId, int row, int col, const std::string& type);
    bool clearSlotTarget(const std::string& hostId, const SlotTargetInfo& t);
    void refreshSlotTargetCombo();
    void refreshSlotTypeCombo();
    void refreshSlotKindCombo();
    std::string selectedSlotKind() const;
    void setSlotKindValue(const std::string& value);
    bool currentSlotActionTarget(SlotTargetInfo& out) const;   // 修改属性/编辑 JSON/清空：cell 模式按行列定位
    void refreshSlotCellAddUi();

    // CR20261121001 第三批：设计画布直显槽控件（ghost，仅引擎瞬态，不入模型/撤销/导出）。
    // 槽 JSON 才是唯一数据源；ghost 只在设计画布按同一 JSON 重建视觉效果。
    enum class SlotGhostKind {
        HostOwned,      // 引擎宿主持有 shared_ptr（list/tab/status）：宿主 sync 替换/删除
        TreeLeading,    // TreeView 借用语义（item-leading-control）：需先解绑再销毁
        TreeEditor,     // TreeView 借用语义（setNodeEditorControl）
        MenuLeading,    // MenuPanel 借用语义（item-leading-control）：需先解绑再销毁
        ContextItem,    // CR20261126001：ContextMenu 条目借用语义（MenuItemSetLeadingControl）
    };
    struct SlotGhost {
        Control ctl;
        Control host;           // 借用语义解绑用（tree/menu 面板）；HostOwned 为空
        std::string targetId;   // tree node id / menu item id
        std::string matchKey;   // 与 SlotTargetInfo 对应的稳定键（属性编辑定位）
        SlotGhostKind kind = SlotGhostKind::HostOwned;
    };
    std::unordered_map<std::string, std::vector<SlotGhost>> m_slotGhosts;   // host id → ghosts
    int m_slotGhostSeq = 0;
    Control createSlotGhost(const nlohmann::json& slot, const std::string& ownerDesc);
    void applySlotGhostProps(Control ctl, const std::string& type,
                             const nlohmann::json& props);
    void applyCaptionLabelProps(Control ctl, const std::string& type,
                                const nlohmann::json& cl);
    void clearSlotGhosts(const std::string& hostId);
    void clearAllSlotGhosts();
    void syncSlotGhosts(ControlModel& m);
    void refreshSlotGhosts(const std::string& hostId);
    Control slotGhostForTarget(const std::string& hostId, const SlotTargetInfo& t);

    // 完整方案：把槽控件作为临时属性对象接入右侧属性面板（不进入 m_items/导出）
    bool m_slotPropEditActive = false;
    bool m_slotPropEditClosing = false;
    std::string m_slotPropHostId;
    std::string m_slotPropTempId;
    int m_slotPropSeq = 0;
    SlotTargetInfo m_slotPropTarget;
    PlacedControl m_slotPropPlaced;
    bool beginSlotPropEdit(const std::string& hostId, const SlotTargetInfo& t);
    void endSlotPropEdit(bool restoreHostSelection);
    void syncSlotPropToHost();
    Control rebindSlotPropGhost();
    void refreshSlotPropUi();

    Control m_tabDeleteLabel;
    std::string m_pendingTabsId;                             // 待确认的 tabs 编辑（id/文本）
    std::string m_pendingTabsText;
    bool m_tabDeleteConfirmed = false;                       // 确认后放行一次（防弹窗循环）
    // 页签排序拖动（P0-91③：TabGetItemRect 判落点 + TabMovePage 迁移）
    std::string m_tabDragId;
    int m_tabDragFrom = -1;
    int m_tabDragTo = -1;
    bool m_tabDragActive = false;
    Control m_tabDragGhost;                  // 拖动光标旁小图标（拖动可见性反馈）           // 目标容器 → 实际父 id（TabControl→当前页 Panel）
    void applyShapePointsText(ControlModel& m, const std::string& text);   // 结构化：shape points（一行一点 x,y）
    void syncShapePoints(ControlModel& m);
    // Shape 多图元：结构化列表编辑（每个图元一组字段控件）
    int  syncShapePrimitives(ControlModel& m);   // 模型 primitives → 引擎（返回实际添加数）
    int  addShapePrimitive(ControlModel& m, const std::string& shape);   // 追加图元 → 返回索引
    bool removeShapePrimitive(ControlModel& m, size_t idx);              // 删除图元
    bool moveShapePrimitive(ControlModel& m, size_t from, size_t to);    // 调整图元顺序
    // 索引句柄常驻：同一 prim:ops:<i> 行池键复用同一 Panel；图元数减少时不清理高索引，
    // 再次增加可继续更新回调。仅内存不整洁，非句柄泄漏/悬垂。
    std::unordered_map<int, Control> m_primOpUp;     // 图元操作条：上移
    std::unordered_map<int, Control> m_primOpDown;   // 图元操作条：下移
    std::unordered_map<int, Control> m_primOpDel;    // 图元操作条：删除
    void setShapePrimitiveField(ControlModel& m, size_t idx, const std::string& key,
                                const nlohmann::json& value);
    void setShapePrimitiveRect(ControlModel& m, size_t idx, int slot, float value);
    void applyShapePrimitivePointsText(ControlModel& m, size_t idx, const std::string& text);
    void applyModelToEngine(PlacedControl& pc);     // 模型属性 → 引擎控件（加载应用）
    void alignSplitterLinkedLayout(const std::string& id);  // linked 面板/分割条跨轴对齐
    bool applySplitterDragRatio(const std::string& id, float x, float y);  // 拖拽目标 → linked ratio
    bool isSplitterLinkedManual(const Control& ctl) const;  // linked-layout-mode == manual
    bool isSplitterFlowMode(const Control& ctl) const;      // linked-layout-mode == flow
    void syncSplitterLinkedModels(const std::string& id);  // 方向 union 后回写 splitter+first/second 模型
    bool normalizeSplitterUnionGeometry(const std::string& id);  // Manual 兜底：live union + ratio apply
    bool applySplitterOrientation(const std::string& id, const std::string& orient);  // 方向行 SetBool+模型同步
    void ensureSelHandle(Control target);   // 引擎 HandleControl 附加（选中框+8向手柄+光标）
    void detachSelHandle();                 // 分离并隐藏
    static int rectFilterThunk(UIControlHandle target, float* x, float* y,
                               float* w, float* h, void* userData);
    int filterRect(float& x, float& y, float& w, float& h);   // 网格吸附（HandleControl 拖拽几何过滤）
    bool componentResizeFilter(float& x, float& y, float& w, float& h, bool& outHandled);
    // CR20261216001：组件实例手柄拖动状态（按下前由 ProcessViewportEvents 探针记录）
    bool  m_rectDragActive = false;
    int   m_rectDragType = 0;       // HandleControl HandleType（2..9 为手柄；1=Move）
    std::string m_rectDragId;
    SRect m_rectDragStart;
    bool  m_handleProbeDown = false;
    void fillPropertyPanel();      // 选中变化 → 属性面板回填
    void applyModelRect(ControlModel* m);   // 模型 rect → 视口控件 rect + 选中框

    std::vector<PlacedControl> m_items;
    std::string m_selectedId;                   // 主选（= m_selIds 末位；空=未选中）
    std::string m_projectPath;                  // 当前 .csd 路径（空=未关联文件）
    std::vector<std::pair<std::string, std::string>> m_resourceProviders;   // 布局级资源挂载点
    Control m_resList;                          // 资源列表（lvResource，主实例）
    int m_resRows = 0;                          // 引擎列表当前行数（RemoveRow 越界不报——记账）
    std::vector<std::string> m_selIds;          // P2 多选：选择集
    std::vector<Control> m_selOutlines;         // P2 多选：次级选中外框池（橙 1px 描边）
    Control m_alignCombo;                       // P2 多选：tb_align（≥2 启用）
    bool m_suppressCanvasClick = false;         // 引擎浮层消费点击 → 本帧画布交互跳过
    bool m_externalOverlay = false;             // App 自有 Dialog 打开 → 画布轮询交互整体跳过
    bool m_previewMode = false;                 // P1 预览模式（设计器交互关闭）
    bool m_gridVisibleSaved = true;             // 进入预览前的网格开关（退出恢复）
    // P2 框选（橡皮筋）
    bool  m_bandActive = false;
    bool  m_bandAdditive = false;               // Ctrl 启动：并入当前选择
    float m_bandSX = 0, m_bandSY = 0;           // 起始点（画布逻辑坐标）
    Control m_bandRect;                         // 框选矩形（半透明填充+描边，视口内）
    Control m_selHandle;           // 引擎 HandleControl（选中框+8向手柄+方向光标，附加 target）
    bool  m_selHandleBound = false; // 手柄当前是否绑定 target（Flow Splitter 不挂手柄，走引擎原生拖拽）
    bool  m_propSync = false;      // 属性面板回填中（抑制回写）
    Control m_propX, m_propY, m_propW, m_propH, m_propCaption, m_propVisible, m_propEnabled;
    Control m_captionEditor;    // 动态区文本行编辑器（caption/title——与固定区"文本"双向同步）
    // E 方案同类型复用：行集按 schema 类型确定（同类型行集相同）——切换同类控件
    // 跳过销毁重建，仅执行各行刷值闭包（读控件当前值回填行显示）
    std::vector<std::function<void()>> m_rowRefreshers;
    std::string m_rowsBuiltSig;                 // 已建行集的类型签名（空=未建）
    std::set<std::string> m_collapsedGroups = {
        "背景色", "边框色", "字体及阴影", "常规", "轮廓阴影", "多图元", "内嵌文本",
        "轮廓阴影 · hover", "轮廓阴影 · pressed", "轮廓阴影 · disabled",
        u8"内嵌滚动条",
        u8"内嵌按钮(confirm)", u8"内嵌按钮(cancel)",
        u8"内嵌按钮(confirm) · 内嵌文本", u8"内嵌按钮(cancel) · 内嵌文本"};   // 缺省全收起：展开组时才创建/刷新动态行（含取色器 swatch）
    // CR20261213001：组件实例嵌套部件分组（默认收起；键=part 路径）
    std::set<std::string> m_expandedCompPartGroups;
    // CR20261213002：组件部件叶子节点（默认收起；键=part 路径，展开时才创建字段行）
    std::set<std::string> m_expandedCompParts;
    // 部件叶子内的字段分组（常规/背景色/边框色/字体及阴影/轮廓阴影，默认收起）
    std::set<std::string> m_expandedCompPartFieldGroups;
    // Shape 多图元：每个图元的字段行可独立收起（键=控件 id + "#" + 图元序号）
    std::set<std::string> m_collapsedPrims;
    Control m_propColor;           // 颜色（color-changed 事件回调：onOK 确认触发）
    std::string m_lastColorHex;    // 上次回填/已应用的颜色（echo 抑制）
    void onColorPicked(unsigned char r, unsigned char g, unsigned char b);

    // Schema 驱动动态属性区
    Control m_propDynamic;                       // propDynamic 容器（absolute 自管布局）
    Control m_dynScroll;                         // 容器底部滚动条（position-changed 驱动）
    // CR20261117002：属性行 TreeView（编辑器槽承载现有行控件；旧平铺行保留做池/回退）
    Control m_propTree;
    bool m_treePropsActive = false;              // 当前趟使用 TreeView 行（普通控件）；bench/组件仍平铺
    bool m_treeBuilding = false;                 // 建树期间忽略 expand/collapse 回调
    int m_propTreeIdSeq = 0;                     // 树节点 id 序号（增量更新时只增不减，避免撞旧节点）
    std::unordered_map<std::string, std::vector<std::string>> m_propTreeChildren;  // 父 id → 直接子 id（增量更新用）
    std::unordered_set<UIControlHandle> m_treeAttachedHandles;  // 当前挂在树上的编辑器（离开树模式时重挂）
    std::unordered_map<UIControlHandle, std::string> m_treeEditorNode;  // 编辑器 → 当前树节点 id（解绑/重挂）
    std::unordered_map<UIControlHandle, std::string> m_treeCaptionBackup;  // CheckBox 树模式清空的 caption 原值
    // 部件字段分组纯树节点（tree 模式不建占位 Button；位于 beforeRow 行之前）
    struct CompFieldGroupNode {
        size_t beforeRow = 0;
        std::string leafKey;
        std::string group;
        std::string title;
        std::string parentGroup;   // 空=直接挂叶子；非空=挂在同叶子的父分组节点下
    };
    std::vector<CompFieldGroupNode> m_compFieldGroupNodes;
    std::set<std::string> m_pendingTreeDeltas;   // 待增量更新的组/图元节点 id（空=全量重建）
    std::vector<std::string> m_treeDeltas;       // 本次 rebuild 应用的增量节点 id
    void ensurePropTree();
    void buildPropertyTree();
    void emitPropertyTreeSpec(const std::function<void(const std::string& id,
        const std::string& parent, const std::string& label, bool expanded,
        const Control& editor)>& emit);
    void applyPropertyTreeDelta(const std::string& nodeId);
    void attachPropTreeEditor(const std::string& nodeId, Control editor);
    void pruneTreeEditorSets(const std::unordered_set<UIControlHandle>& attachedNow);
    void hideFlatRowsNotOnTree();
    void setPropTreeMode(bool on);
    void ensurePropSplitter();
    void syncPropSplitter();
    void applyPropTreeLabelWidth();
    float propTreeLabelStartX() const;
    std::unique_ptr<nlohmann::json> m_schema;    // 引擎 declarative-ui.schema.json
    // CR20261214004/15001：叶 part 类型/字段注册表（引擎 docs/schema/part-types.json 同名副本）
    struct PartFieldInfo {
        std::string path;
        std::string type;        // string/number/integer/boolean/char（或空=由 typeRef/enum 推导）
        std::string typeRef;     // #/$defs/...
        std::string runtimeKey;  // 表内 runtimeKey（空=path）
        std::vector<std::string> enums;
        int applyOrder = 0;
    };
    struct PartTypeInfo {
        std::string schema;
        std::string controlType;
        bool root = false;
        bool child = false;
        bool propertyMap = false;
        std::vector<std::string> fields;
        std::vector<PartFieldInfo> fieldInfos;
    };
    std::vector<PartTypeInfo> m_partTypeInfos;
    const PartTypeInfo* findPartType(const std::string& schema) const;
    const PartFieldInfo* findPartField(const std::string& schema,
                                       const std::string& path) const;
    std::vector<std::string> partTypeFields(const std::string& schema) const;
    std::vector<ComponentPackageValidation::PartTypeSpec> partTypeValidationCatalog() const;
    bool validateComponentPackageStrict(
        const nlohmann::json& components,
        const std::map<std::string, const nlohmann::json*>& externalComponents,
        std::string& err) const;
    bool exportComponentPackageSet(const std::set<std::string>& names,
                                   const std::string& path,
                                   const std::string& overrideName,
                                   const nlohmann::json* overrideDef);
    bool buildComponentMapTable(const std::vector<std::string>& packagePaths,
                                bool onlyConflicts, nlohmann::json& table, bool& noEntries);
    void updateComponentMapPreview();
    std::string mapTablePreviewText(const nlohmann::json& table, bool noEntries) const;
    int m_partMigration = 3;   // 新工程=3；旧 .csd 缺省=1：v2 补 shadow include，v3 补默认 propertyMap
    void migrateComponentPartIncludes();
    void migrateComponentPartPropertyMaps();
    void ensurePartRuntimeMap(nlohmann::json& pd) const;
    std::vector<Control> m_dynamicRows;          // 本趟生效行控件（滚动偏移/宽度同步用）
    std::vector<float>   m_dynamicRowY;          // 各行未滚动时的 baseY（与 rows 对齐）
    // 动态行池（跨类型复用——隐藏不销毁，换控件时重排+刷值；仅首次创建慢）
    std::unordered_map<std::string, Control> m_rowPool;      // 行种类 → 常驻控件
    std::unordered_set<std::string> m_rowPoolUsed;           // 本趟使用标记（未用→隐藏）
    Control takePoolRow(const std::string& kind, const std::function<Control()>& create);
    void hideUnusedPoolRows();
    float m_dynScrollMax = 0;                    // 滚动范围（内容高-视野高，<0 归零）
    Control m_schemaTarget;                      // 当前行集对应的目标控件（主选——读回/回填）
    std::vector<Control> m_schemaTargets;        // P2 多选：批量写目标（全部选中）
    std::string m_schemaType;
    void applyDynScroll(float value);            // 滚动 → 行偏移+超界隐藏

    // 交互状态
    // F2.5 撤销/重做栈（m_undoStack[m_undoPos]=当前状态；coalesce 0.7s 内同键覆盖合并）
    std::vector<std::string> m_undoStack;
    size_t m_undoPos = 0;
    std::string m_undoKey;
    double m_undoTime = 0.0;
    bool m_undoSuspended = false;       // 加载/恢复期不记录
    bool m_engineRectDirty = false;     // 引擎手柄拖拽/缩放中 rect 变化（松开提交一次）
    std::string m_engineRectId;
    bool m_dragOrigValid = false;       // 设计器拖动起始 rect（未移动不记历史）
    SRect m_dragOrigRect{ 0, 0, 0, 0 };
    bool m_listColDragActive = false;
    std::string m_listColDragId;
    int m_listColDragIndex = -1;
    float m_listColDragStartCx = 0;
    float m_listColDragStartWidth = 0;
    float m_listColDragLastWidth = 0;
    void restoreSnapshot(const std::string& json);
    void resetUndo();

    // F4.4/F7.2 代码导出生成器（ExportLayout 事件侧车与 ExportCode 共用）
    std::string buildEventsHeaderText(bool cppBinding = false) const;   // events.h（唯一 handler 声明序）
    std::string buildEventsSourceText(bool cppBinding = false) const;   // events.c / events.cpp 骨架实现
    std::string buildEventListText() const;      // event_list.json（机器可读）
    std::string buildMainCText() const;          // F7.3：宿主 main.c（LoadLibrary 显式 C ABI）
    std::string buildMainCppText() const;        // F7.4：宿主 main.cpp（C++ Binding）
    std::string buildHostCMakeText() const;      // F7.3/F7.4：生成工程 CMakeLists.txt（C 版）
    std::string buildHostCppCMakeText() const;   // F7.4：生成工程 CMakeLists.txt（C++ Binding 版）
    std::string buildHostReadmeText(bool cpp) const;   // 生成工程 README（C / C++）
    std::string buildBuildScriptText(bool release) const;   // 生成工程一键构建脚本（bat，CRLF）
    bool exportProject(const std::string& dir, bool cpp);   // 共用导出实现
    static std::string cEscape(const std::string& s);        // C 字符串转义
    bool validateEventBindings(std::string& badName) const;   // 非法标识符/重名 → false
    std::string m_shareDir;                      // 设计器 exe 目录（App 注入）

    bool  m_mouseWasDown = false;
    bool  m_dragging = false;
    float m_dragOffX = 0, m_dragOffY = 0;
    std::string m_dragId;
    std::string m_dragParentId;   // 拖动起始的父容器 id（子控件拖动转局部用）
    // P2 多选组拖动：设计器路径=起始快照；引擎 HandleControl 路径=逐帧增量（filterRect）
    struct GroupEntry { std::string id; SRect startLocal; };
    std::vector<GroupEntry> m_groupEntries;
    float m_groupStartX = 0, m_groupStartY = 0;   // 主选起始全局（设计器路径）
    float m_groupPrevX = 0, m_groupPrevY = 0;     // 主选上帧局部（引擎路径增量基准）
    bool  m_groupDrag = false;
    std::function<void(bool)> m_dragCursorFn;   // 拖放光标回调（保留接口）
    bool m_dragCursorOn = false;
    Control m_dragGhost;          // 拖放跟随图标（鼠标旁控件小图标 ghost）
    Control m_alignV;             // 对齐辅助线（竖 1px——拖动中显示）
    Control m_alignH;             // 对齐辅助线（横 1px）
    Control m_dragCtl;

    Control m_toolboxTree;
    Control m_toolboxSearch;              // F1.3：工具箱搜索框（edit-box，text-changed 定位）
    std::string m_handlerIncludes;        // F4.6：events.c 头文件包含（随工程保存 ✗）
    std::map<std::string, std::string> m_handlerBodies;   // F4.6：handler 函数体（随工程保存 ✗）
    // ── 设计 21 阶段 1：工程模式状态与辅助 ──
    bool m_hasProject = false;
    ProjectManifest m_project;
    nlohmann::json m_callbackEntries = nlohmann::json::object();
    CodeEditor m_codeEditor;              // 工程多文件/虚拟文档代码编辑器
    bool m_openingProject = false;
    bool m_codeEditorProjectOpen = false;
    FileWatcher m_fileWatcher;            // 阶段 2：工程源码/显式回调/受管生成物轮询监视
    std::set<std::string> m_brokenCallbacks;   // 当前校验失败的回调入口 handler
    DirtyChangedFn m_sourceDirtyFn;
    nlohmann::json buildCsdDocument() const;
    bool validateProjectArtifacts(std::string& err) const;
    bool projectCallbackEntryValid(const std::string& handler, const std::string& expectedKind,
                                   std::string& err) const;
    bool prepareProjectBindingHandler(const std::string& handler, const std::string& kind,
                                      std::string& err);
    bool projectHandlerReferenced(const std::string& handler) const;
    bool scanProjectSourceReference(const std::string& handler,
                                    const std::string& excludeRel) const;
    void removeProjectCallbackIfUnused(const std::string& handler);
    void cleanupUnreferencedProjectCallbacks();
    void regenerateAfterBindingChange(const char* context);
    void syncCodeEditorReadOnlyPaths();
    void configureProjectWatcher();
    std::vector<std::string> collectWatcherCallbackFiles() const;
    std::vector<std::string> collectWatcherManagedGeneratedFiles() const;
    void updateWatcherCallbackFiles();
    void notifyHostSourceWrite(const std::string& rel);
    // 设计器自身写工程布局/清单/生成物后同步 watcher 基线与已打开编辑器缓冲（根 "." 全量监控下避免误报外部变更）
    void notifyProjectFileSelfWrite(const std::string& absOrRelPath);
    void handleProjectExternalChanges(const std::vector<FileChange>& changes);
    void refreshProjectCallbackValidity();
    void clearProjectState();
    std::string resolveValidatorExeForRoot(const std::string& projectRoot) const;
    bool validateRuntimeLayoutStrictText(const std::string& layoutText,
                                         const std::string& validatorExe,
                                         std::string& err) const;
    nlohmann::json m_pendingRemovedStubs = nlohmann::json::array();
    void applyUndoStubTransitions(const std::string& leavingSnap,
                                  const std::string& targetSnap, bool undo);
    // 工程/文档切换回滚快照（打开/新建/转换/另存失败时恢复当前工程、画布、legacy handlers 与 CodeEditor 缓冲）
    struct CanvasStateSnapshot {
        bool hasProject = false;
        ProjectManifest project;
        nlohmann::json callbackEntries = nlohmann::json::object();
        std::string projectPath;
        std::string benchTitle;
        float designW = 1280.0f;
        float designH = 800.0f;
        nlohmann::json layout = nlohmann::json::object();
        std::map<std::string, std::string> tooltipCallbacks;
        std::map<std::string, std::string> contextMenuTargets;
        int partMigration = 3;
        std::string handlerIncludes;
        std::map<std::string, std::string> handlerBodies;
        std::string selectedId;
        std::vector<std::string> undoStack;
        size_t undoPos = 0;
        std::string undoKey;
        double undoTime = 0.0;
        nlohmann::json pendingRemovedStubs = nlohmann::json::array();
        bool codeEditorOpened = false;
        bool codeEditorVisible = false;
        std::string codeEditorActive;
        std::vector<std::string> codeEditorTabs;
        std::vector<std::pair<std::string, std::string>> codeEditorTexts;
        std::vector<std::string> codeEditorDirty;
    };
    CanvasStateSnapshot captureCanvasState() const;
    void restoreCanvasState(const CanvasStateSnapshot& snap);
    bool validateLayoutForOpen(const nlohmann::json& layout, std::string& err) const;
    // 仅自测故障注入（默认空；生产路径不触发）；stage 名称见 Create/Open/Convert/SaveAs 内调用点
    std::function<bool(const char*)> m_projectOpFault;
    nlohmann::json m_components = nlohmann::json::object();   // 组件系统：定义（引擎 components 区 ✗）
    nlohmann::json m_theme = nlohmann::json::object();        // 项目顶层 theme（fonts/colors）
    Control m_compDlg, m_compDlgName;                          // 创建组件对话框（懒建复用）
    Control m_exprDlg, m_exprEdit, m_exprLabel;                // 表达式对话框（颜色/属性共用，懒建复用）
    std::string m_exprTarget, m_exprProp, m_exprGrp, m_exprState;
    std::string m_pendingComponentName;   // 延迟创建（对话框回调内不销毁控件 ✗）
    std::string m_compSrcId;              // 打开创建对话框时的源控件 id（防弹窗点选改选 ✗）
    std::string m_pendingComponentDelete;   // 延迟删除组件（回调内不销毁控件 ✗）
    std::string m_compDeleteName;           // 待确认删除的组件名
    Control m_confirmDlg, m_confirmLabel;   // 确认对话框（懒建复用）
    std::vector<Control> m_compPropRows;   // 组件实例 props 动态行（原始控件 ✗）
    std::string m_editingComponent;       // C2：正在编辑的组件名（空=设计画布）
    std::string m_pendingEnterComponent;  // C2：延迟进入组件编辑（菜单回调内不重建画布 ✗）
    int m_pendingExitComponent = -1;      // C2：延迟退出（-1 无 / 0 取消 / 1 应用）
    std::unordered_map<std::string, size_t> m_ghostSig;       // C4：实例幽灵展开签名
    std::unordered_map<std::string, Control> m_ghostFallback; // C4：缺模板时的占位标签
    bool m_ghostBuilding = false;         // C4：幽灵构建中（抑制树同步 ✗）
    std::string m_compEditSaved;          // C2：进入组件编辑前的主工程快照（JSON）
    Control m_compBarParts;               // CR20261211003：组件 parts 声明按钮
    Control m_compPartsDlg;               // 可视化 parts 声明
    Control m_compPartsChild;
    Control m_compPartsName;
    Control m_compPartsList;              // 已声明部件列表（原生表头+可滚动，替代原概要标签）
    Control m_compPartsSaveBtn;
    Control m_compPartsDelBtn;
    int m_compPartsListRows = 0;
    std::vector<Control> m_compPartsChecks;
    std::vector<std::string> m_compPartsCheckFields;
    std::vector<std::string> m_compPartsChildIds;
    std::vector<std::string> m_compPartsChildTypes;
    nlohmann::json m_compPartsDraft = nlohmann::json::object();
    Control m_compRenameDlg, m_compRenameEdit;
    std::string m_compRenameOld;
    std::string m_pendingRenameOld, m_pendingRenameNew;   // 延迟重命名（对话框回调内不重建控件 ✗）
    Control m_mapDlg, m_mapOnlyChk, m_mapPreview;   // 组件映射表预览确认对话框（懒建复用）
    std::vector<std::string> m_mapDlgPkgs;
    std::string m_mapDlgOut;
    std::string m_mapPreviewAllText, m_mapPreviewOnlyText;
    Control m_compBar;              // C2：组件编辑条（主 UI 第二行，独占不遮挡 ✗）
    Control m_compBarLabel;
    Control m_compBarProps;
    Control m_compBarExit;
    bool m_compBarOn = false;       // 组件编辑条逻辑开关（工作区切到编辑页时保持隐藏）
    Control m_msgDlg, m_msgLabel;   // 阻断提示对话框（懒建复用）
    Control m_aboutPopup, m_aboutLabel;   // 关于弹层（懒建复用；无按钮）
    float m_compBarH = 0.0f;        // 0=隐藏；36=占用第二行（视口下移 ✓）
    float m_pressX = 0.0f, m_pressY = 0.0f;   // 双击判定：按下位置（画布逻辑坐标）
    std::string m_lastClickId;            // 双击判定：上次点击控件 id
    double m_lastClickTime = 0.0;         // 双击判定：上次点击时刻
    bool m_toolboxSearchSelecting = false;   // F1.3：程序化选中（不布防放置候选 ✗）
    Control m_canvasTree;          // 控件树（主实例 tvTree）
    Control m_statusTarget;        // 主实例 statusBar（放置目标提示）
    Control m_propPanel;           // 主实例 propertyPanel（Delete 归属判定）
    bool m_panelEditActive = false;   // 鼠标最后按下在属性面板内（Delete 归面板编辑器）
    std::string m_placeTargetId;   // 当前放置目标容器 id（空=画布根；双通道更新，最新者优先）
    bool    m_treeSync = false;    // 编程式树操作中（抑制 select 回调回环）
    std::string m_lastToolId;
    std::string m_pendingPlaceTool;   // 放置待定工具 id（画布点击放置——P1-a）
    std::chrono::steady_clock::time_point m_lastToolTime;
    int   m_seq = 0;
    MouseSourceFn  m_mouseSource;
    KeySourceFn    m_keySource;
    CtrlSourceFn   m_ctrlSource;
    MiddleSourceFn m_middleSource;
    SpaceSourceFn  m_spaceSource;
    ShiftSourceFn  m_shiftSource;
    // 画布滚动条（canvasArea 子级：视口右缘/下缘让条，非覆盖）
    Control m_hScroll, m_vScroll;
    float m_vpW = 0, m_vpH = 0;    // 实际视口尺寸（内容区扣除滚动条边条）
    bool  m_scrollSync = false;    // 滚动条程序化同步中（抑制回调）
    // 画布平移（中键拖拽 / 空格+左键拖拽）：逻辑偏移 + 引擎锚点增量记账
    float m_panX = 0, m_panY = 0;
    float m_panAppliedX = 0, m_panAppliedY = 0;
    bool  m_panning = false;
    bool  m_middleWasDown = false;
    float m_panStartSX = 0, m_panStartSY = 0, m_panStartX = 0, m_panStartY = 0;
    ZoomChangedFn m_zoomChangedFn;
    DirtyChangedFn m_dirtyFn;

    float m_seenX = 0, m_seenY = 0, m_seenW = 0, m_seenH = 0;   // 观测缓存

    UICornerstone::UICornerstone* m_ui = nullptr;
    Control m_canvasArea;
    Control m_canvasToolbar;        // 主布局 canvasToolbar（编辑页激活时隐藏）
    bool m_workspaceCanvasActive = true;   // 工作区当前页=画布（false=代码编辑页）
    std::string m_statusHintText;          // 最近一次状态栏 statusHint 文本（供自测/诊断）
    std::string m_statusSelectionText;     // 最近一次状态栏 statusSelection 文本（供自测/诊断）
    std::unique_ptr<UICornerstone::UICornerstone> m_viewport;   // 子视口（承载纸面/网格/被设计内容）
    Control m_grid;                                             // 网格瓦片 Image（子视口内）

    // 画布区绝对坐标（窗口系）与内容区尺寸（工具栏下方）
    float m_areaX = 0, m_areaY = 0;
    float m_contentW = 0, m_contentH = 0;
    float m_toolbarH = 40.0f;
    std::string m_resourceRoot;    // assets 资源根（字体注册用）

    float m_zoom = 1.0f;
    float m_designW = 1280.0f;     // 设计画布（基准窗体）尺寸
    float m_designH = 800.0f;
    // 画布（Bench）属性（导出 viewport 携带；标题入 .csd metadata）
    UIColor m_benchBg{255, 255, 255, 255}; // 画布背景色（缺省白=纸面；alpha=0 透明=透出底层）
    int m_benchScaleMode = 0;      // 0=off 1=fit 2=stretch
    std::string m_benchTitle;      // 窗口标题（预览窗 / 代码生成）
    std::string m_benchId;         // 画布 id（代码引用；viewport.id）
    bool m_benchSelected = false;  // 画布选中态（与控件选择互斥）
    Control m_benchDlg, m_benchDlgId, m_benchDlgTitle;   // 画布设置对话框（复用）
    // 事件面板句柄（App 接线）
    Control m_evType, m_evHandler, m_evSuggest, m_evAdd, m_evErr, m_evHost;
    Control m_evList;                 // ListView 绑定信息（控件/事件/handler/操作）
    int m_evListRows = 0;
    bool m_evTabActive = false;       // 事件页可见才创建 ListView（避免隐藏 ListView 重置全局光标）
    std::vector<Control> m_evRows;    // 旧动态绑定行（保留清理兼容）
    std::vector<std::string> m_evTypeItems;   // 事件下拉值平行表（选中索引 → JSON 事件名）
    std::string m_evHandlerCtx;               // 事件面板当前上下文（控件/菜单项）；切换时清空 handler
    Control m_evMenuTree;             // 菜单事件树（menu-bar 选中时）
    Control m_evCode;                 // 菜单事件代码按钮（普通事件模式隐藏）
    Control m_evDel;                  // 菜单事件删除按钮（普通事件模式隐藏）
    std::string m_selectedMenuPath;   // 当前菜单项路径（menu:<i>/<j>...）
    bool m_evMenuSync = false;        // 程序化树选中/刷新中
    bool m_ctxMenuSyncing = false;    // ContextMenu items 重建中（防 applyModel 递归）
    // 控件 id 行待提交状态（编辑完成再改名）
    std::string m_idRenameTarget, m_idRenameText;
    std::chrono::steady_clock::time_point m_idRenameDeadline;
    bool m_idRenamePending = false;
    Control m_idRenameEdit;   // 当前 id 行 EditBox（焦点转移提交）
    Control m_idDlg, m_idDlgLabel;
    std::string m_idConfirmOld, m_idConfirmNew;
    std::string m_idConfirmPendingOld, m_idConfirmPendingNew;
    int m_idConfirmPendingRefs = 0;
    bool m_idConfirmShowPending = false;
    bool m_idConfirmAwaiting = false;
    std::string m_idApplyOld, m_idApplyNew;
    bool m_idApplyReplace = false;
    bool m_idApplyPending = false;
    int countHandlerRefs(const std::string& oldId) const;
    int replaceHandlerRefs(const std::string& oldId, const std::string& newId);
    void showIdRenameConfirm(int refs, const std::string& oldId, const std::string& newId);
    void ensureIdConfirmDialog();
    void processIdApply();
    bool  m_gridVisible = true;
    float m_gridCell = 40.0f;      // 画布逻辑坐标网格间距
    bool  m_snapEnabled = true;    // 吸附到网格
    bool  m_alignEnabled = true;   // 吸附到控件（智能对齐——独立开关）

    std::unique_ptr<ControlModel> m_root;
    ClickHandler m_clickHandler;
};

}  // namespace Designer