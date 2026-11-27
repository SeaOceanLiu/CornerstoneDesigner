// CanvasPane.cpp
// CornerstoneDesigner
//
// 中央画布实现（纸面+网格在子视口内部，tile 平铺）：
// - 子视口覆盖 canvasArea 内容区（工具栏下方），承载全部画布内容；
// - 网格 = 小瓦片纹理（白底 + 线）+ scale-type=tile 平铺铺满视口：
//     resize/splitter → 只 SetViewport + SetRect（零纹理重建）
//     -/+ 缩放/gridCell → 重建小瓦片（几 KB）
// - 视口创建须晚于首次 RegisterResource（内存 provider 在首次注册时才创建并挂载
//   owner；子视口初始化时是资源 provider 的指针拷贝，挂载后再创建才能解析）。

#include "Designer/CanvasPane.h"
#include "Designer/ConstDef.h"

#include "Designer/ControlModel.h"
#include "Designer/SlotModel.h"

#include "UICornerstone.h"
#include "Control.h"
#include "DynamicApi.h"
#include "Event.h"
#include "PropertyNames.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <cctype>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <vector>
#include <filesystem>
#include <sstream>
#include <ctime>
#include <set>
#include <map>

namespace {

// ── 轻量 RGBA → PNG 编码（IDAT zlib stored 封装，无第三方依赖）──
void putU32(std::vector<unsigned char>& out, unsigned v) {
    out.push_back((unsigned char)(v >> 24)); out.push_back((unsigned char)(v >> 16));
    out.push_back((unsigned char)(v >> 8));  out.push_back((unsigned char)v);
}

void putTag(std::vector<unsigned char>& out, const char* t) {
    for (int i = 0; t[i]; ++i) out.push_back((unsigned char)t[i]);
}

unsigned long crc32(unsigned long crc, const unsigned char* buf, int len) {
    static unsigned long table[256];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < 256; ++i) {
            unsigned long c = (unsigned long)i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xedb88320UL ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    crc ^= 0xffffffffUL;
    for (int i = 0; i < len; ++i) crc = table[(crc ^ buf[i]) & 0xff] ^ (crc >> 8);
    return crc ^ 0xffffffffUL;
}

void pngChunk(std::vector<unsigned char>& out, const char* t,
              const std::vector<unsigned char>& data) {
    putU32(out, (unsigned)data.size());
    putTag(out, t);
    size_t start = out.size();
    for (auto b : data) out.push_back(b);
    unsigned long c = crc32(0, reinterpret_cast<const unsigned char*>(t), 4);
    c = crc32(c, out.data() + start, (int)data.size());
    putU32(out, (unsigned)c);
}

// zlib stored 流封装（PNG IDAT 要求 zlib 容器：2 字节头 + stored 块 + Adler-32）
std::vector<unsigned char> zlibWrapStored(const std::vector<unsigned char>& raw) {
    std::vector<unsigned char> out;
    out.reserve(raw.size() + raw.size() / 65535 * 5 + 16);
    out.push_back(0x78);
    out.push_back(0x01);
    size_t off = 0;
    while (off < raw.size()) {
        size_t block = std::min<size_t>(65535, raw.size() - off);
        bool final = (off + block == raw.size());
        out.push_back(final ? 0x01 : 0x00);
        out.push_back((unsigned char)(block & 0xFF));
        out.push_back((unsigned char)((block >> 8) & 0xFF));
        out.push_back((unsigned char)(~(block & 0xFF) & 0xFF));
        out.push_back((unsigned char)(~((block >> 8) & 0xFF) & 0xFF));
        out.insert(out.end(), raw.begin() + off, raw.begin() + off + block);
        off += block;
    }
    unsigned long s1 = 1, s2 = 0;
    for (unsigned char b : raw) { s1 = (s1 + b) % 65521; s2 = (s2 + s1) % 65521; }
    unsigned long a = (s2 << 16) | s1;
    out.push_back((unsigned char)((a >> 24) & 0xFF));
    out.push_back((unsigned char)((a >> 16) & 0xFF));
    out.push_back((unsigned char)((a >> 8) & 0xFF));
    out.push_back((unsigned char)(a & 0xFF));
    return out;
}

// 通用 RGBA → PNG（F7.3 项目报告截图复用网格瓦片同款编码器；pixels=top-down RGBA8888）
std::vector<unsigned char> buildRgbaPng(int w, int h, const unsigned char* pixels) {
    std::vector<unsigned char> raw;
    raw.reserve((size_t)(w * 4 + 1) * h);
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);   // 行滤波：None
        raw.insert(raw.end(), pixels + (size_t)y * w * 4, pixels + (size_t)(y + 1) * w * 4);
    }
    const std::vector<unsigned char> idat = zlibWrapStored(raw);
    std::vector<unsigned char> png;
    png.reserve(idat.size() + 128);
    const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    png.insert(png.end(), sig, sig + 8);
    std::vector<unsigned char> ihdr;
    putU32(ihdr, (unsigned)w);
    putU32(ihdr, (unsigned)h);
    ihdr.push_back(8);    // 位深
    ihdr.push_back(6);    // 颜色类型：RGBA
    ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pngChunk(png, "IHDR", ihdr);
    pngChunk(png, "IDAT", idat);
    pngChunk(png, "IEND", {});
    return png;
}

constexpr int kGridDotStep = 4;                // 网格点线：沿线每 4px 一个点（交点处必有）
constexpr unsigned char kGridLineR = 0xB0;     // 网格线浅灰（避免干扰控件边界色判断）
constexpr unsigned char kGridLineG = 0xB0;
constexpr unsigned char kGridLineB = 0xB0;
constexpr unsigned char kGridLineA = 0xC0;

// 网格瓦片：tilePx×tilePx，底色=画布（Bench）背景色 + 对比色点线（每 cellPx 一条，
// 左上边界对齐）。线色按底色亮度取对比（浅底加深 / 深底提亮 / 透明底中性灰）——
// 任意底色下网格可见（用户需求：画布使用设置的背景色且网格不消失）。
// 平铺后线在 0, cellPx, 2*cellPx… 处连续；瓦片右/下边缘不画线（由下一瓦片左/上边界提供）。
// showLines=false 生成纯底色瓦片（网格开关经瓦片重生成实现）。
std::vector<unsigned char> buildGridTilePng(int tilePx, int cellPx, bool showLines,
                                            unsigned char br, unsigned char bg,
                                            unsigned char bb, unsigned char ba) {
    // 对比线色：相对亮度 0.299R+0.587G+0.114B
    const float lum = (0.299f * br + 0.587f * bg + 0.114f * bb) / 255.0f;
    unsigned char lr, lg, lb;
    if (ba == 0) {                 // 透明底：中性灰（可见）
        lr = 0x9A; lg = 0x9A; lb = 0x9A;
    } else if (lum > 0.5f) {       // 浅底 → 同色系加深（55%）
        lr = (unsigned char)(br * 0.55f);
        lg = (unsigned char)(bg * 0.55f);
        lb = (unsigned char)(bb * 0.55f);
    } else {                       // 深底 → 向白混合 55%（提亮）
        lr = (unsigned char)(br + (255 - br) * 0.55f);
        lg = (unsigned char)(bg + (255 - bg) * 0.55f);
        lb = (unsigned char)(bb + (255 - bb) * 0.55f);
    }
    const unsigned char la = (ba == 0) ? 0xFF : (ba < 200 ? 200 : ba);   // 线不透明度下限（半透明底可读）
    std::vector<unsigned char> raw;
    raw.reserve((size_t)tilePx * ((size_t)tilePx * 4 + 1));
    for (int y = 0; y < tilePx; ++y) {
        raw.push_back(0);   // filter 0
        bool yLine = (y % cellPx == 0);
        for (int x = 0; x < tilePx; ++x) {
            const bool line = showLines && (yLine || (x % cellPx == 0));
            if (line && (x + y) % kGridDotStep == 0) {   // 沿线点阵（交点处必有）
                raw.push_back(lr); raw.push_back(lg);
                raw.push_back(lb); raw.push_back(la);
            } else {
                raw.push_back(br); raw.push_back(bg); raw.push_back(bb); raw.push_back(ba);
            }
        }
    }
    std::vector<unsigned char> idat = zlibWrapStored(raw);

    std::vector<unsigned char> png;
    png.reserve(idat.size() + 128);
    const unsigned char sig[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    png.insert(png.end(), sig, sig + 8);

    std::vector<unsigned char> ihdr;
    putU32(ihdr, (unsigned)tilePx); putU32(ihdr, (unsigned)tilePx);
    ihdr.push_back(8);
    ihdr.push_back(6);   // RGBA
    ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pngChunk(png, "IHDR", ihdr);
    pngChunk(png, "IDAT", idat);
    pngChunk(png, "IEND", {});
    return png;
}

constexpr int kTileCells = 4;                  // 每瓦片最大 4×4 格（减少每帧平铺绘制调用数）
constexpr int kMaxTilePx = 512;                // 瓦片尺寸上限（防缩放档过大）

// ── 属性面板：动态行排版节奏（统一相对位置：描述行 + 控件行 + 组间距）──
constexpr float kPropLblFont = 18.0f;          // 描述行字号（与属性面板分组标题一致）
constexpr float kPropLblH = 26.0f;             // 描述行高（18 号字可读）
constexpr float kPropCtlH = 26.0f;             // 控件行高
constexpr float kPropGapLbl = 2.0f;            // 描述行与控件行间距
constexpr float kPropRowGap = 8.0f;            // 行组间距
// 属性 TextArea 高度（保证≥3 整行可视——含内部滚动条出现时的扣减）：
// 文本行高 ≈24px（18 号字号实测）+ 上下边距 ≈8 + 横/竖滚动条厚 16 → 3×24+8+16 = 96
constexpr float kPropTextAreaH = 98.0f;        // 普通文本行：≥3 整行（滚动条出现仍满足）
constexpr float kPropItemsH = 120.0f;          // 结构化 items 行：≥4 整行（多行数据编辑）
constexpr float kPropCheckH = 24.0f;           // 勾选行高
constexpr float kPropInsetX = 2.0f;            // 行控件左边距
constexpr float kPropRowInset = 16.0f;         // 行宽左右留白合计（右侧滚动条通道）
constexpr float kPropBarW = 12.0f;             // 动态区滚动条宽（浮于行区右侧）
constexpr float kPropScrollHideBand = 40.0f;   // 滚动隐藏缓冲带（行移出视口上/下沿的判定余量）
constexpr float kColorRowW = 120.0f;           // 颜色槽行宽（固定，不随面板伸缩）
constexpr float kShadowStep = 0.5f;            // 阴影偏移步进
constexpr float kShadowRange = 50.0f;          // 阴影偏移范围（±）

// 属性面板深色主题（编程创建控件无主题：显式与深色面板协调）
constexpr UIColor kPropPanelBg{0x1E, 0x1E, 0x1E, 255};
constexpr UIColor kPropPanelText{0xE0, 0xE0, 0xE0, 255};
constexpr UIColor kPropPanelBorder{0x40, 0x40, 0x40, 255};
constexpr UIColor kPropPanelBorderFocus{0x4A, 0x90, 0xD9, 255};

// ── 画布/工具箱 ──
constexpr float kToolboxColorRowW = 120.0f;    // 工具箱颜色项宽
constexpr int kTreeItemH = 28;                 // 控件树行高
constexpr float kResizeEpsilon = 0.5f;         // resize 缘判定像素容差（几何等价阈值）
constexpr float kAlignThreshold = 6.0f;        // 智能对齐吸附阈值（边缘/中心对齐——像素）
constexpr float kBandMinDrag = 3.0f;           // 框选判定阈值（画布逻辑像素——小于视为空白点击）
constexpr float kDefaultFontPx = 16.0f;        // 控件字号读失败时的回落缺省（引擎缺省字号）
constexpr float kMinContentH = 8.0f;           // 资源面板内容高度下限（钳制）
constexpr float kCanvasBarW = 12.0f;           // 画布滚动条边条宽（视口右缘/下缘让条）
constexpr float kZoomMax = 2.0f;               // 画布缩放上限
constexpr float kSliderMin = 0.0f;             // Slider 工具项创建参数：范围/缺省值
constexpr float kSliderMax = 100.0f;
constexpr float kSliderDefault = 50.0f;
constexpr float kCascStep = 16.0f;             // 放置瀑布偏移步长（避免完全重叠）
constexpr int kCascMod = 8;                    // 瀑布偏移取模周期
constexpr float kPropDynHDefault = 440.0f;     // 动态行区兜底高（与布局声明一致）

// 工具箱项 → 图标路径（拖放 ghost 跟随图案；与 main_layout 工具箱 leadingControl 一致）
std::string toolboxIconOf(const std::string& tb) {
    static const std::pair<const char*, const char*> kIcons[] = {
        { "tBtn", "gen/icons/button.svg" }, { "tLabel", "gen/icons/label.svg" },
        { "tImage", "gen/icons/image.svg" }, { "tCheck", "gen/icons/check-box.svg" },
        { "tEdit", "gen/icons/edit-box.svg" }, { "tArea", "gen/icons/text-area.svg" },
        { "tBar", "gen/icons/progress-bar.svg" }, { "tSlider", "gen/icons/slider.svg" },
        { "tScroll", "gen/icons/scroll-bar.svg" }, { "tShape", "gen/icons/shape.svg" },
        { "tPanel", "gen/icons/panel.svg" }, { "tWin", "gen/icons/win-frame.svg" },
        { "tSplit", "gen/icons/splitter.svg" }, { "tTabs", "gen/icons/tab-control.svg" },
        { "tCombo", "gen/icons/combo-box.svg" }, { "tList", "gen/icons/list-view.svg" },
        { "tTree", "gen/icons/tree-view.svg" }, { "tNum", "gen/icons/numeric-up-down.svg" },
        { "tColor", "gen/icons/color-picker.svg" }, { "tMenu", "gen/icons/menu-bar.svg" },
        { "tStatus", "gen/icons/status-bar.svg" }, { "tAni", "gen/icons/animation.svg" },
        { "tDialog", "gen/icons/dialog.svg" }, { "tCtx", "gen/icons/context-menu.svg" },
    };
    for (const auto& ic : kIcons)
        if (tb == ic.first) return ic.second;
    return std::string();
}

// F1.3：工具箱目录（组 id/组标签/项 id/项标签）——搜索定位用（与 main_layout 工具箱 items 同源 ✗）
struct ToolboxCatalogEntry { const char* group; const char* groupLabel; const char* id; const char* label; };
static const ToolboxCatalogEntry kToolboxCatalog[] = {
    { "grpBasic", "基础控件", "tBtn", "按钮 Button" },
    { "grpBasic", "基础控件", "tLabel", "标签 Label" },
    { "grpBasic", "基础控件", "tImage", "图片 Image" },
    { "grpBasic", "基础控件", "tCheck", "复选框 CheckBox" },
    { "grpBasic", "基础控件", "tEdit", "输入框 EditBox" },
    { "grpBasic", "基础控件", "tArea", "多行文本 TextArea" },
    { "grpBasic", "基础控件", "tBar", "进度条 ProgressBar" },
    { "grpBasic", "基础控件", "tSlider", "滑块 Slider" },
    { "grpBasic", "基础控件", "tScroll", "滚动条 ScrollBar" },
    { "grpBasic", "基础控件", "tShape", "图形 Shape" },
    { "grpContainer", "容器控件", "tPanel", "面板 Panel" },
    { "grpContainer", "容器控件", "tWin", "窗口 WinFrame" },
    { "grpContainer", "容器控件", "tSplit", "分割条 Splitter" },
    { "grpContainer", "容器控件", "tTabs", "页签 TabControl" },
    { "grpList", "列表/树控件", "tCombo", "下拉框 ComboBox" },
    { "grpList", "列表/树控件", "tList", "列表 ListView" },
    { "grpList", "列表/树控件", "tTree", "树 TreeView" },
    { "grpAdv", "高级控件", "tNum", "数字框 NumericUpDown" },
    { "grpAdv", "高级控件", "tColor", "取色器 ColorPicker" },
    { "grpAdv", "高级控件", "tMenu", "菜单 MenuBar" },
    { "grpAdv", "高级控件", "tStatus", "状态栏 StatusBar" },
    { "grpAdv", "高级控件", "tAni", "动画 Animation" },
    { "grpAdv", "高级控件", "tDialog", "弹窗 Dialog" },
    { "grpAdv", "高级控件", "tCtx", "右键菜单 ContextMenu" },
    { "grpAdv", "高级控件", "tPopup", "弹层 Popup" },
    { "grpAdv", "高级控件", "tConfirm", "确认框 ConfirmPopup" },
};

// 字体名大小写不敏感比较（引擎 P0-46 读回枚举名小写化——清单为驼峰原名）
bool ieqNoCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i]))
            return false;
    return true;
}

// 路径类属性（资源/文件引用）：值中任何换行/空白都非合法路径成分——
// TextArea 多行文本天然携带换行（尾随或误回车），写回前必须清理，
// 否则引擎 loadFromFile 以 'xxx.png\n' 打开必然失败
bool isPathLikeProp(const std::string& p) {
    return p == "image" || p == "image-resource" ||
           p == "normal-image" || p == "hover-image" ||
           p == "pressed-image" || p == "disabled-image" ||
           p == "path" ||      // P0-24：引擎 "path" ≡ "animation" 别名（Animation 资源引用读回兜底）
           p == "animation" || p == "file" || p == "font-file";
}

std::string sanitizePropValue(const std::string& prop, std::string s) {
    auto isEolWs = [](char c) {
        return c == '\n' || c == '\r' || c == ' ' || c == '\t';
    };
    if (isPathLikeProp(prop)) {
        // 路径类：移除全部换行 + 首尾空白
        s.erase(std::remove_if(s.begin(), s.end(),
                               [](char c) { return c == '\n' || c == '\r'; }),
                s.end());
        while (!s.empty() && isEolWs(s.front())) s.erase(s.begin());
        while (!s.empty() && isEolWs(s.back())) s.pop_back();
        return s;
    }
    // 文本类：仅裁尾随换行（多行正文保留内部换行）
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

}  // namespace

namespace Designer {

static std::string slotTargetMatchKey(const std::vector<std::string>& path,
                                      const std::string& slotKey,
                                      bool cellEntry, int cellCol);
static std::string menuItemMatchKey(const std::string& itemPath);

static void stripGhostJson(nlohmann::json& j);   // C4：JSON 视图/载入剥离幽灵（定义见 F3.5 段）
static std::string wrapDialogText(const std::string& text, size_t width);   // 通知/确认对话框换行

// P0-114：状态预览键（0=跟随/1=常态/2=悬停/3=按下/4=禁用 ✗）
static const char* kStatePreviewKeys[] = { "normal", "normal", "hover", "pressed", "disabled" };

// 控件文本字号（px）：统一 font-size 键（引擎已废弃 caption-size，并全控件
// 归一 Int 分发域——Label/Button 均 setIntProperty/getIntProperty）；
// 读失败（0）回落 16（引擎缺省字号）。
static float readFontPx(const Control& ctl) {
    const float v = (float)ctl.GetInt(PropertyNames::kFontSize);
    return v > 0 ? v : kDefaultFontPx;
}
static void writeFontPx(Control& ctl, float px) {
    ctl.SetInt(PropertyNames::kFontSize, (int)px);
}

CanvasPane::CanvasPane() = default;
CanvasPane::~CanvasPane() = default;

bool CanvasPane::Create(UICornerstone::UICornerstone& ui, Control canvasArea, float toolbarH,
                        const std::string& resourceRoot) {
    m_ui = &ui;
    m_canvasArea = canvasArea;
    m_toolbarH = toolbarH;
    m_resourceRoot = resourceRoot;
    if (!m_canvasArea.IsValid() || !m_ui) return false;

    // 画布滚动条（canvasArea 子级；纸面超出视口时显示——视口右缘/下缘让条，非覆盖）
    m_vScroll = m_ui->CreateScrollBar(0, 0, kCanvasBarW, 100, 0);
    m_hScroll = m_ui->CreateScrollBar(0, 0, 100, kCanvasBarW, 1);
    if (m_vScroll.IsValid()) {
        m_canvasArea.AddChild(m_vScroll);
        m_vScroll.SetBool(PropertyNames::kVisible, false);
        m_vScroll.SetCallback(PropertyNames::kEventPositionChanged, [this](const Event& e) {
            if (m_scrollSync) return;
            m_panY = -e.GetValueChanged();
            clampPan();
            applyPan();
            syncScrollBars();
        });
    }
    if (m_hScroll.IsValid()) {
        m_canvasArea.AddChild(m_hScroll);
        m_hScroll.SetBool(PropertyNames::kVisible, false);
        m_hScroll.SetCallback(PropertyNames::kEventPositionChanged, [this](const Event& e) {
            if (m_scrollSync) return;
            m_panX = -e.GetValueChanged();
            clampPan();
            applyPan();
            syncScrollBars();
        });
    }

    // 顺序关键：先注册瓦片资源（触发 owner 内存 provider 创建并挂载），
    // 再创建子视口（视口初始化时继承 owner 的 provider 指针）。
    registerGridTile();
    refreshLayout();
    createGridImage();
    applyCanvasSize();     // 设计画布尺寸（基准窗体）→ bench 固定 1280×800
    // 滚轮：子视口根（Bench）容器级 wheel 回调（P0-61 Root()）——Ctrl 缩放/普通垂直滚动
    if (m_viewport) {
        Control root = m_viewport->Root();
        if (root.IsValid())
            root.SetCallback(PropertyNames::kEventMouseWheel, [this](const Event& e) {
                onWheel(e.GetValueChanged());
            });
    }
    resetUndo();   // F2.5：初始基线（空画布）——保证首个操作（如放置）可撤销
    return true;
}

void CanvasPane::Destroy() {
    if (m_grid.IsValid()) m_grid.Destroy();
    m_grid = Control();
    m_viewport.reset();   // 子视口共享 owner 后端，此处仅释放代理
    m_ui = nullptr;
    m_root = nullptr;
}

// 子视口驱动（App 主循环显式调用；事件回退经其事件循环生效）：
void CanvasPane::ProcessViewportEvents() {
    if (m_viewport) m_viewport->ProcessEvents();
}
void CanvasPane::UpdateViewport(float deltaSeconds) {
    if (m_viewport) m_viewport->Update((double)deltaSeconds);
    // P0-114：状态预览必须在引擎 Update **之后**、Render 之前强制——引擎 Update 会按鼠标位置
    // 回写 hover/normal（放 TickInput 会被覆盖 → 鼠标移动时闪动 ✗）。遍历各控件记忆态，
    // 值不同才写，避免无谓重绘。
    for (auto& [id, mode] : m_statePreviewById) {
        if (mode <= 0 || mode >= 5) continue;
        PlacedControl* p = placedById(id);
        if (!p || !p->ctl.IsValid()) continue;
        if (p->ctl.GetEnum(PropertyNames::kState) != kStatePreviewKeys[mode])
            p->ctl.SetEnum(PropertyNames::kState, kStatePreviewKeys[mode]);
    }
    // 设计器编辑态常显：ContextMenu/Popup/Dialog/WinFrame 的引擎内部关闭逻辑
    // 可能把 visible 置 false；每帧恢复（不改变模型/导出）。
    for (auto& it : m_items) {
        const std::string& tp = it.model->props.type;
        if ((tp == "context-menu" || tp == "popup" || tp == "dialog" || tp == "win-frame") &&
            it.ctl.IsValid() && !it.ctl.GetBool(PropertyNames::kVisible))
            it.ctl.SetBool(PropertyNames::kVisible, 1);
    }
    // 控件 id 行：回车或焦点转移后提交（取消空闲定时弹确认 ✗）
    if (m_idRenamePending && m_idRenameEdit.IsValid() && m_ui &&
        !m_ui->DebugIsControlFocused(m_ui->Handle(), m_idRenameEdit.Handle()))
        commitPendingIdRename();
}
void CanvasPane::RenderViewport() {
    if (m_viewport) m_viewport->Render();
}

// 视口尺寸 = 内容区扣除滚动条边条（高溢出→右缘竖条占宽、滚 Y；宽溢出→下缘横条占高、
// 滚 X；按满尺寸判定、独立预留防振荡）。设计尺寸/缩放变化须重算——SetViewport 触发
// resized→recompute（锚点重置，调用方须随后重放平移）。
void CanvasPane::updateViewportRect() {
    if (!m_ui) return;
    const bool overH = (m_designH * m_zoom) > m_contentH + 0.5f;
    const bool overW = (m_designW * m_zoom) > m_contentW + 0.5f;
    m_vpW = m_contentW - (overH ? kCanvasBarW : 0.0f);
    m_vpH = m_contentH - (overW ? kCanvasBarW : 0.0f);
    if (!m_viewport) {
        m_viewport = m_ui->CreateViewport(m_areaX, m_areaY + m_toolbarH + m_compBarH, m_vpW, m_vpH);
    } else {
        m_viewport->SetViewport(m_areaX, m_areaY + m_toolbarH + m_compBarH, m_vpW, m_vpH);
    }
}

// 同步视口与网格 Image 的 rect（零纹理重建）。
// canvasArea.GetRect() 为相对父（middleArea）的局部坐标；窗口绝对坐标 = 父偏移 + 局部。
void CanvasPane::refreshLayout() {
    if (!m_ui || !m_canvasArea.IsValid()) return;
    UIRect area = m_canvasArea.GetRect();

    float ox = 0, oy = 0;
    Control parent = m_ui->FindControl("middleArea");
    if (parent.IsValid()) { UIRect pr = parent.GetRect(); ox = pr.x; oy = pr.y; }
    m_areaX = ox + area.x;
    m_areaY = oy + area.y;

    float top = m_toolbarH + m_compBarH;
    m_contentW = area.w;
    m_contentH = area.h - top;
    if (m_compBar.IsValid())
        m_compBar.SetRect(m_areaX, m_areaY + m_toolbarH, area.w, 36);   // 独占第二行 ✓
    if (m_contentH < kMinContentH) m_contentH = kMinContentH;

    updateViewportRect();   // 视口尺寸 = 内容区扣除滚动条边条

    updateGridRect();   // 纸面 rect = 设计尺寸（与视口尺寸解耦）
    m_panAppliedX = m_panAppliedY = 0;   // SetViewport→recompute 重置锚点——记账归零
    clampPan();
    applyPan();
    syncScrollBars();
}

// 设计画布尺寸（基准窗体）：off 模式 SetCanvasSize 仅记录——SetViewport（同值）强制
// resized→recompute，使 bench 固定为设计尺寸（不随视口/缩放漂移；P0-61 根锚定与导出基准）。
void CanvasPane::applyCanvasSize() {
    if (!m_viewport) return;
    m_viewport->SetCanvasSize(m_designW, m_designH);   // P0-61③：即时应用（setRect+recompute+reflow）
    updateViewportRect();   // 边条预留随设计尺寸变化（SetViewport→recompute）
    updateGridRect();
    m_panAppliedX = m_panAppliedY = 0;   // recompute 重置锚点——记账归零
    clampPan();
    applyPan();
    syncScrollBars();
    refreshStatusRight();
}

// 纸面/网格 rect = 设计尺寸（逻辑；drawRect=设计尺寸×zoom——纸面随缩放缩放）
void CanvasPane::updateGridRect() {
    if (m_grid.IsValid()) m_grid.SetRect(0, 0, m_designW, m_designH);
}

void CanvasPane::SetCanvasSize(float w, float h) {
    if (w < 320.0f) w = 320.0f;
    if (h < 240.0f) h = 240.0f;
    if (w == m_designW && h == m_designH) return;
    m_designW = w;
    m_designH = h;
    applyCanvasSize();
    commitUndo("canvas");   // F2.5：画布尺寸为独立撤销步
}

// 状态栏鼠标画布坐标（逻辑坐标；视口外 "-"）——取整去抖，仅变化时写入。
void CanvasPane::updateStatusPos(bool inVp, float cx, float cy) {
    static bool lastValid = false;
    static int lastX = 0, lastY = 0;
    int ix = 0, iy = 0;
    if (inVp) { ix = (int)std::lround(cx); iy = (int)std::lround(cy); }
    if (inVp == lastValid && ix == lastX && iy == lastY) return;
    lastValid = inVp;
    lastX = ix;
    lastY = iy;
    if (inVp)
        writeStatusItem("statusPos", u8"坐标 " + std::to_string(ix) + ", " + std::to_string(iy));
    else
        writeStatusItem("statusPos", u8"坐标 -");
}

// 平移钳制：纸面小于视口→居中；大于→边缘不越出视口（可平移查看全貌）。
void CanvasPane::clampPan() {
    const float vw = m_vpW / m_zoom, vh = m_vpH / m_zoom;
    if (m_designW <= vw) {
        m_panX = (vw - m_designW) * 0.5f;
    } else {
        if (m_panX > 0.0f) m_panX = 0.0f;
        if (m_panX < vw - m_designW) m_panX = vw - m_designW;
    }
    if (m_designH <= vh) {
        m_panY = (vh - m_designH) * 0.5f;
    } else {
        if (m_panY > 0.0f) m_panY = 0.0f;
        if (m_panY < vh - m_designH) m_panY = vh - m_designH;
    }
}

// 平移 → 引擎视口锚点（增量）：recomputeViewportTransform 会把锚点重置为视口原点
// （SetViewport/SetCanvasSize 路径），故 recompute 后须把记账清零再重算；
// 缩放变化（setScale 不重置锚点）走增量更新。
void CanvasPane::applyPan() {
    if (!m_viewport) return;
    const float tx = m_panX * m_zoom, ty = m_panY * m_zoom;
    m_viewport->SetViewportAnchor(tx - m_panAppliedX, ty - m_panAppliedY);
    m_panAppliedX = tx;
    m_panAppliedY = ty;
}

// 画布滚动条：rect/范围/值/可见性。右缘竖条=滚 Y（高溢出时显示）；下缘横条=滚 X
// （宽溢出时显示）；值 = 平移取反（向右/下滚动 = 纸面向左/上移动）。可见性判定与
// refreshLayout 的边条预留同口径（满尺寸比较）——不重叠、不振荡。
void CanvasPane::syncScrollBars() {
    if (!m_hScroll.IsValid() || !m_vScroll.IsValid()) return;
    const float vw = m_vpW / m_zoom, vh = m_vpH / m_zoom;
    const bool overH = (m_designH * m_zoom) > m_contentH + 0.5f;
    const bool overW = (m_designW * m_zoom) > m_contentW + 0.5f;
    m_scrollSync = true;
    // 右缘竖条：滚 Y
    m_vScroll.SetRect(m_vpW, m_toolbarH, kCanvasBarW, m_vpH);
    m_vScroll.SetFloat(PropertyNames::kRangeMin, 0.0f);
    m_vScroll.SetFloat(PropertyNames::kRangeMax, overH ? (m_designH - vh) : 1.0f);
    m_vScroll.SetFloat(PropertyNames::kPageSize, vh);
    m_vScroll.SetFloat(PropertyNames::kStepSize, 40.0f);
    m_vScroll.SetFloat(PropertyNames::kValue, overH ? -m_panY : 0.0f);
    m_vScroll.SetBool(PropertyNames::kVisible, overH);
    // 下缘横条：滚 X
    m_hScroll.SetRect(0, m_toolbarH + m_vpH, m_vpW, kCanvasBarW);
    m_hScroll.SetFloat(PropertyNames::kRangeMin, 0.0f);
    m_hScroll.SetFloat(PropertyNames::kRangeMax, overW ? (m_designW - vw) : 1.0f);
    m_hScroll.SetFloat(PropertyNames::kPageSize, vw);
    m_hScroll.SetFloat(PropertyNames::kStepSize, 40.0f);
    m_hScroll.SetFloat(PropertyNames::kValue, overW ? -m_panX : 0.0f);
    m_hScroll.SetBool(PropertyNames::kVisible, overW);
    m_scrollSync = false;
}

// 生成瓦片 PNG 并注册（首次调用触发 owner 内存 provider 创建/挂载）。
void CanvasPane::registerGridTile() {
    if (!m_ui) return;
    int cellPx = (int)std::ceil(m_gridCell * m_zoom);
    if (cellPx < 2) cellPx = 2;
    // 瓦片格数按上限缩减（不得改 cellPx——否则大档位网格间距被压缩，100/200 无区别）：
    // cellPx×tileCells ≤ kMaxTilePx，至少 1 格（cellPx 超上限时瓦片即单格）
    int tileCells = kMaxTilePx / cellPx;
    if (tileCells < 1) tileCells = 1;
    if (tileCells > kTileCells) tileCells = kTileCells;
    int tilePx = cellPx * tileCells;

    std::vector<unsigned char> png = buildGridTilePng(tilePx, cellPx, m_gridVisible,
                                                      m_benchBg.r, m_benchBg.g,
                                                      m_benchBg.b, m_benchBg.a);
    if (png.empty()) return;
    if (!m_ui->RegisterResource("dc_canvas_grid", png.data(), png.size())) {
        std::printf("[CanvasPane] RegisterResource grid tile failed\n");
    }
}

// 在子视口内创建网格 Image（scale-type=tile）。重建时先销毁旧图。
void CanvasPane::createGridImage() {
    if (!m_viewport || !m_ui) return;
    if (m_grid.IsValid()) { m_grid.Destroy(); m_grid = Control(); }
    // rect=逻辑尺寸（bench scale=zoom 下÷zoom 抵消，drawRect 铺满视口物理区）；
    // 瓦片纹理按 cellPx=gridCell×zoom 物理密度生成（tile 几何平铺不缩放纹理）
    m_grid = m_viewport->CreateImage("provider:dc_canvas_grid", 0, 0,
                                     m_designW, m_designH);
    if (!m_grid.IsValid()) {
        std::printf("[CanvasPane] CreateImage(grid) failed\n");
        return;
    }
    m_grid.SetEnum(PropertyNames::kScaleType, PropertyNames::kScaleTypeTile);
    m_grid.SetBool(PropertyNames::kVisible, true);   // Image 恒可见（网格开关经瓦片重生成）
}

// 重建网格瓦片（缩放档/gridCell 变化）。
// 不销毁重建 m_grid（新建 Image 会挂到视口顶层，不透明瓦片盖住已放置控件——
// "缩放后控件消失"根因）：覆盖注册同名资源后经 "image-resource" 属性触发重载，
// 控件对象不动、z 序保持原位。
void CanvasPane::rebuildGridTile() {
    if (!m_viewport) return;
    registerGridTile();
    if (m_grid.IsValid())
        m_grid.SetString(PropertyNames::kImageResource, "provider:dc_canvas_grid");
    else
        createGridImage();   // 首次：创建（此时位于底层，先于放置控件）
}

// 放置控件默认样式：白纸上可见（浅色面 + 深色字 + 描边）。
// 编程创建的控件不带主题样式：Button 默认面色透明（露出视口深底）、Hover 蓝（引擎缺省）。
// UIColor → "#RRGGBBAA"（模型颜色记录用；与引擎布局 JSON 1:1）
static std::string uiColorHex(const UIColor& c) {
    char b[12];
    std::snprintf(b, sizeof(b), "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
    return b;
}
// 模型颜色记录：extended["colors"][组] = {normal/hover/pressed/disabled}（引擎兼容形态）
static void recordModelColors(ControlModel& model, const char* grp, const UIStateColor& sc) {
    model.props.extended["colors"][grp] = {
        {"normal", uiColorHex(sc.normal)}, {"hover", uiColorHex(sc.hover)},
        {"pressed", uiColorHex(sc.pressed)}, {"disabled", uiColorHex(sc.disabled)},
    };
}

static UIStateColor designerFaceColors() {
    return UIStateColor{ UIColor{0xFA, 0xFA, 0xFA, 255}, UIColor{0xE8, 0xF0, 0xFE, 255},
                         UIColor{0xD8, 0xD8, 0xD8, 255}, UIColor{0xF0, 0xF0, 0xF0, 255} };
}

static UIStateColor designerBorderColors() {
    return UIStateColor{ UIColor{0xB0, 0xB0, 0xB0, 255}, kPropPanelBorderFocus,
                         kPropPanelBorderFocus, UIColor{0xC0, 0xC0, 0xC0, 255} };
}

static UIStateColor designerTextColors() {
    return UIStateColor{ UIColor{0x33, 0x33, 0x33, 255}, UIColor{0x33, 0x33, 0x33, 255},
                         UIColor{0x33, 0x33, 0x33, 255}, UIColor{0x99, 0x99, 0x99, 255} };
}

static UIStateColor designerTabTextColors() {
    return UIStateColor{ UIColor{0xEB, 0xEB, 0xEB, 255}, UIColor{0xEB, 0xEB, 0xEB, 255},
                         UIColor{0xEB, 0xEB, 0xEB, 255}, UIColor{0x99, 0x99, 0x99, 255} };
}

static UIStateColor designerShadowColors() {
    return UIStateColor{ UIColor{0, 0, 0, 90}, UIColor{0, 0, 0, 90},
                         UIColor{0, 0, 0, 110}, UIColor{0, 0, 0, 40} };
}

static bool colorGroupEquals(const nlohmann::json& group, const UIStateColor& sc) {
    if (!group.is_object()) return false;
    auto same = [](const nlohmann::json& v, const UIColor& c) {
        return v.is_string() && v.get<std::string>() == uiColorHex(c);
    };
    return same(group.value("normal", nlohmann::json()), sc.normal) &&
           same(group.value("hover", nlohmann::json()), sc.hover) &&
           same(group.value("pressed", nlohmann::json()), sc.pressed) &&
           same(group.value("disabled", nlohmann::json()), sc.disabled);
}

static void stripDefaultColorGroup(nlohmann::json& colors, const char* key,
                                   const UIStateColor& sc) {
    auto it = colors.find(key);
    if (it != colors.end() && colorGroupEquals(*it, sc)) colors.erase(it);
}

// 运行布局专用：项目主题存在时，去掉设计器放置控件时写入的“默认外观”显式颜色。
// 用户手动改过的颜色不会匹配默认值，因此会保留并继续覆盖主题。
static void stripDesignerDefaultColors(nlohmann::json& node) {
    if (!node.is_object()) return;
    const std::string type = node.value("type", std::string());
    if (node.contains("colors") && node["colors"].is_object()) {
        auto& colors = node["colors"];
        if (type == "button") {
            stripDefaultColorGroup(colors, "background", designerFaceColors());
            stripDefaultColorGroup(colors, "border", designerBorderColors());
            stripDefaultColorGroup(colors, "text", designerTextColors());
            stripDefaultColorGroup(colors, "text-shadow", designerShadowColors());
        } else if (type == "tab-control") {
            stripDefaultColorGroup(colors, "text", designerTabTextColors());
            stripDefaultColorGroup(colors, "background", designerFaceColors());
            stripDefaultColorGroup(colors, "border", designerBorderColors());
        } else if (type == "label" || type == "numeric-up-down" || type == "combo-box") {
            stripDefaultColorGroup(colors, "text", designerTextColors());
        } else if (type == "check-box") {
            stripDefaultColorGroup(colors, "text", designerTextColors());
            stripDefaultColorGroup(colors, "border", designerBorderColors());
        }
        if (colors.empty()) node.erase("colors");
    }
    if (node.contains("children") && node["children"].is_array())
        for (auto& child : node["children"]) stripDesignerDefaultColors(child);
    if (node.contains("tabs") && node["tabs"].is_array())
        for (auto& tab : node["tabs"])
            if (tab.is_object() && tab.contains("page")) stripDesignerDefaultColors(tab["page"]);
}

void CanvasPane::styleControl(const std::string& toolboxId, Control ctl, ControlModel& model) {
    const UIStateColor face = designerFaceColors();
    const UIStateColor border = designerBorderColors();
    const UIStateColor text = designerTextColors();
    const UIStateColor shadow = designerShadowColors();
    if (toolboxId == "tBtn") {
        ctl.SetStateColor(PropertyNames::kBackground, face);
        ctl.SetStateColor(PropertyNames::kBorder, border);
        ctl.SetStateColor(PropertyNames::kText, text);
        ctl.SetStateColor(PropertyNames::kTextShadow, shadow);
        recordModelColors(model, "background", face);
        recordModelColors(model, "border", border);
        recordModelColors(model, "text", text);
        recordModelColors(model, "text-shadow", shadow);
    } else if (toolboxId == "tTabs") {
        // TabControl：页签文字用**亮色四态**——引擎页签底为深色（硬编码，P0-90 前不可配），
        // 深字在深底上不可读（用户实测"黑底深字"）；背景/边框仍写模型（导出/P0-90 后生效）
        const UIStateColor tabText = designerTabTextColors();
        ctl.SetStateColor(PropertyNames::kText, tabText);
        ctl.SetStateColor(PropertyNames::kBackground, face);
        ctl.SetStateColor(PropertyNames::kBorder, border);
        recordModelColors(model, "text", tabText);
        recordModelColors(model, "background", face);
        recordModelColors(model, "border", border);
    } else if (toolboxId == "tLabel" || toolboxId == "tCheck" ||
               toolboxId == "tNum" || toolboxId == "tCombo") {
        ctl.SetStateColor(PropertyNames::kText, text);
        recordModelColors(model, "text", text);
        if (toolboxId == "tCheck") {
            ctl.SetStateColor(PropertyNames::kBorder, border);
            recordModelColors(model, "border", border);
        }
    }
}

void CanvasPane::TickLayout(float deltaSeconds) {
    (void)deltaSeconds;
    if (!m_ui || !m_canvasArea.IsValid()) return;
    UIRect area = m_canvasArea.GetRect();
    bool changed = (area.x != m_seenX) || (area.y != m_seenY) ||
                   (area.w != m_seenW) || (area.h != m_seenH);
    m_seenX = area.x; m_seenY = area.y; m_seenW = area.w; m_seenH = area.h;
    if (changed) {
        refreshLayout();   // 零重建：仅同步视口与网格 rect
    }
}

void CanvasPane::SetZoom(float zoom) {
    if (zoom < 0.25f) zoom = 0.25f;
    if (zoom > kZoomMax) zoom = kZoomMax;
    if (zoom == m_zoom) return;
    m_zoom = zoom;
    // 画布缩放交给引擎（画布语义）：控件逻辑 rect 不变，drawRect/字号由
    // refreshScaleWith 链自动跟随（override 防 resize recompute 重置）
    if (m_viewport) m_viewport->SetInstanceScale(m_zoom, m_zoom);
    rebuildGridTile();   // 瓦片纹理按新物理密度重建 + image-resource 重载
    updateGridRect();    // 纸面 rect = 设计尺寸（drawRect=设计尺寸×zoom）
    updateViewportRect();   // 边条预留随缩放变化（SetViewport→recompute→锚点重置）
    m_panAppliedX = m_panAppliedY = 0;
    clampPan();
    applyPan();
    syncScrollBars();
    refreshStatusRight();   // 状态栏缩放百分比同步
    if (m_zoomChangedFn) m_zoomChangedFn();
}

// 缩放并保持光标下画布点屏幕位置不变（滚轮缩放锚点）：
// 旧画布点 = (mouse-area)/oldZoom - pan；新 pan = (mouse-area)/newZoom - 旧画布点。
void CanvasPane::SetZoomAt(float zoom, float sx, float sy) {
    const float cx = (sx - m_areaX) / m_zoom - m_panX;
    const float cy = (sy - (m_areaY + m_toolbarH + m_compBarH)) / m_zoom - m_panY;
    SetZoom(zoom);
    m_panX = (sx - m_areaX) / m_zoom - cx;
    m_panY = (sy - (m_areaY + m_toolbarH + m_compBarH)) / m_zoom - cy;
    clampPan();
    applyPan();
    syncScrollBars();
}

// 滚轮：Ctrl+滚轮=按档缩放（光标锚点）；普通滚轮=垂直滚动（一档 40 逻辑像素）。
// 事件源：子视口根（Bench 容器级 wheel 回调，P0-61 Root()）。
void CanvasPane::onWheel(float scrollY) {
    if (scrollY == 0.0f) return;
    static const float kZooms[] = { 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f };
    float mx = 0, my = 0;
    if (m_mouseSource) m_mouseSource(mx, my);
    if (m_ctrlSource && m_ctrlSource()) {
        float nz = m_zoom;
        if (scrollY > 0.0f) {          // 放大：取大于当前的最小档
            nz = kZooms[5];
            for (int i = 0; i < 6; ++i)
                if (kZooms[i] > m_zoom + 0.001f) { nz = kZooms[i]; break; }
        } else {                       // 缩小：取小于当前的最大档
            nz = kZooms[0];
            for (int i = 5; i >= 0; --i)
                if (kZooms[i] < m_zoom - 0.001f) { nz = kZooms[i]; break; }
        }
        SetZoomAt(nz, mx, my);
        return;
    }
    m_panY += scrollY * 40.0f;   // 向上滚 → 查看上方（纸面下移）
    clampPan();
    applyPan();
    syncScrollBars();
}

void CanvasPane::SetGridCellSize(float px) {
    if (px < ConstDef::kSnapThreshold) px = ConstDef::kSnapThreshold;
    if (px == m_gridCell) return;
    m_gridCell = px;
    rebuildGridTile();
}

void CanvasPane::SetGridVisible(bool visible) {
    if (visible == m_gridVisible) return;
    m_gridVisible = visible;
    rebuildGridTile();   // 重生成瓦片（带线/纯白）——仅去网格线、白底背景保持
    refreshStatusRight();   // 状态栏网格开关状态同步
}

void CanvasPane::SetContent(std::unique_ptr<ControlModel> root) {
    m_root = std::move(root);
    Rebuild();
}

void CanvasPane::Rebuild() {
    refreshLayout();   // 控件树渲染随交互阶段接入
}

// 窗口坐标 → 画布逻辑坐标：视口内容铺满，画布逻辑坐标 = 视口内窗口像素 / z。
bool CanvasPane::ScreenToCanvas(float sx, float sy, float& cx, float& cy) const {
    if (!m_viewport) return false;
    if (m_zoom <= 0) return false;
    cx = (sx - m_areaX) / m_zoom - m_panX;   // 纸面原点 = 视口原点 + pan×zoom
    cy = (sy - (m_areaY + m_toolbarH + m_compBarH)) / m_zoom - m_panY;
    return true;
}

bool CanvasPane::CanvasToScreen(float cx, float cy, float& sx, float& sy) const {
    if (m_zoom <= 0) return false;
    sx = ((cx + m_panX) * m_zoom) + m_areaX;
    sy = ((cy + m_panY) * m_zoom) + m_areaY + m_toolbarH + m_compBarH;
    return true;
}

// 画布逻辑可视区域（内容区 / z）。
SRect CanvasPane::CanvasRect() const {
    if (m_zoom <= 0) return SRect{ 0, 0, 0, 0 };
    return SRect{ 0, 0, m_contentW / m_zoom, m_contentH / m_zoom };
}

bool CanvasPane::GetPlacedRect(const std::string& id, SRect& out) const {
    for (const auto& it : m_items) {
        if (it.model && it.model->props.id == id) {
            out = it.model->props.rect;
            return true;
        }
    }
    return false;
}

bool CanvasPane::GetPlacedViewRect(const std::string& id, SRect& out) const {
    for (const auto& it : m_items) {
        if (it.model && it.model->props.id == id) {
            if (!it.ctl.IsValid()) return false;
            const UIRect r = it.ctl.GetRect();
            out = SRect{ r.x, r.y, r.w, r.h };
            return true;
        }
    }
    return false;
}

bool CanvasPane::GetPlacedFontPx(const std::string& id, float& out) const {
    for (const auto& it : m_items) {
        if (it.model && it.model->props.id == id) {
            if (!it.ctl.IsValid()) return false;
            out = readFontPx(it.ctl);
            return true;
        }
    }
    return false;
}

bool CanvasPane::SetPlacedFontPx(const std::string& id, float px) {
    for (auto& it : m_items) {
        if (it.model && it.model->props.id == id) {
            if (!it.ctl.IsValid()) return false;
            writeFontPx(it.ctl, px);
            return true;
        }
    }
    return false;
}

bool CanvasPane::GetPlacedColor(const std::string& id, UIColor& out) const {
    for (const auto& it : m_items) {
        if (it.model && it.model->props.id == id) {
            if (!it.ctl.IsValid()) return false;
            out = it.ctl.GetColor(PropertyNames::kBackground);
            return true;
        }
    }
    return false;
}

// 视口窗口区域（内容区绝对坐标，含工具栏）。
SRect CanvasPane::ViewportRect() const {
    if (!m_viewport) return SRect{ 0, 0, 0, 0 };
    return SRect{ m_areaX, m_areaY + m_toolbarH + m_compBarH, m_vpW, m_vpH };
}

// ── 交互：放置 / 选中 / 拖动 ──

// 工具箱 id → 规格（默认逻辑尺寸 / 缺省标题 / id 前缀）。
static bool controlSpec(const std::string& tb, float& w, float& h,
                        const char*& caption, const char*& prefix) {
    struct Spec { const char* id; float w, h; const char* cap; const char* pfx; };
    static const Spec kSpecs[] = {
        { "tBtn",    120, 32,  "按钮",        "btn" },
        { "tLabel",  120, 24,  "标签",        "label" },
        { "tImage",  120, 80,  "图片",        "image" },
        { "tCheck",  120, 24,  "复选框",      "check" },
        { "tEdit",   140, 28,  "输入框",      "edit" },
        { "tArea",   180, 90,  "文本域",      "area" },
        { "tBar",    160, 18,  "进度条",      "bar" },
        { "tSlider", 140, 24,  "滑块",        "slider" },
        { "tScroll", 140, 16,  "滚动条",      "scroll" },
        { "tShape",  80,  80,  "形状",        "shape" },
        { "tPanel",  200, 150, "面板",        "panel" },
        { "tWin",    240, 160, "窗口",        "win" },
        { "tSplit",  6,   140, "分割器",      "split" },
        { "tTabs",   200, 150, "选项卡(占位)", "tabs" },
        { "tCombo",  140, 28,  "下拉框",      "combo" },
        { "tList",   160, 120, "列表",        "list" },
        { "tTree",   160, 120, "树",          "tree" },
        { "tNum",    110, 28,  "数字输入",    "num" },
        { "tColor",  80,  32,  "颜色",        "color" },
        { "tMenu",   220, 28,  "菜单",        "menu" },
        { "tStatus", 220, 28,  "状态栏",       "status" },
        { "tAni",    120, 120, "动画",        "ani" },
        { "tDialog", 240, 150, "对话框",      "dlg" },
        { "tCtx",    140, 80,  "右键菜单",     "ctx" },
        { "tPopup",  160, 100, "弹窗",        "popup" },
        { "tConfirm", 200, 100, "确认框",      "confirm" },
    };
    for (const auto& s : kSpecs) {
        if (tb == s.id) { w = s.w; h = s.h; caption = s.cap; prefix = s.pfx; return true; }
    }
    return false;
}

// 工具箱 id → 引擎控件类型串（与布局 JSON type 一致）。
static std::string controlTypeOf(const std::string& tb) {
    static const std::pair<const char*, const char*> kMap[] = {
        { "tBtn", "button" },   { "tLabel", "label" },   { "tImage", "image" },
        { "tCheck", "check-box" }, { "tEdit", "edit-box" }, { "tArea", "text-area" },
        { "tBar", "progress-bar" }, { "tSlider", "slider" }, { "tScroll", "scroll-bar" },
        { "tShape", "shape" },  { "tPanel", "panel" },   { "tWin", "win-frame" },
        { "tSplit", "splitter" }, { "tTabs", "tab-control" }, { "tCombo", "combo-box" },
        { "tList", "list-view" }, { "tTree", "tree-view" }, { "tNum", "numeric-up-down" },
        { "tColor", "color-picker" }, { "tMenu", "menu-bar" }, { "tStatus", "status-bar" },
        { "tAni", "animation" }, { "tDialog", "dialog" }, { "tCtx", "context-menu" },
        { "tPopup", "popup" }, { "tConfirm", "confirm-popup" },
    };
    for (const auto& m : kMap)
        if (tb == m.first) return m.second;
    return "panel";
}

// 引擎控件类型串 → 工具箱 id（controlTypeOf 的反查；槽控件 JSON 复用普通创建路径）。
static const char* toolboxIdOfControlType(const std::string& type) {
    static const std::pair<const char*, const char*> kMap[] = {
        { "button", "tBtn" },   { "label", "tLabel" },   { "image", "tImage" },
        { "check-box", "tCheck" }, { "edit-box", "tEdit" }, { "text-area", "tArea" },
        { "progress-bar", "tBar" }, { "slider", "tSlider" }, { "scroll-bar", "tScroll" },
        { "shape", "tShape" },  { "panel", "tPanel" },   { "win-frame", "tWin" },
        { "splitter", "tSplit" }, { "tab-control", "tTabs" }, { "combo-box", "tCombo" },
        { "list-view", "tList" }, { "tree-view", "tTree" }, { "numeric-up-down", "tNum" },
        { "color-picker", "tColor" }, { "menu-bar", "tMenu" }, { "status-bar", "tStatus" },
        { "animation", "tAni" }, { "dialog", "tDialog" }, { "context-menu", "tCtx" },
        { "popup", "tPopup" }, { "confirm-popup", "tConfirm" },
    };
    for (const auto& m : kMap)
        if (type == m.first) return m.second;
    return nullptr;
}

// P1-a/P1-b：容器类控件（内容区可承载子控件——WinFrame 严格 ClientPanel）
static bool isContainerType(const std::string& type) {
    return type == "panel" || type == "win-frame" ||
           type == "popup" || type == "dialog" ||
           type == "tab-control";   // 放置目标 = 当前页 Panel（页 Panel 设计器自管）
}

// 视口内按工具箱 id 创建控件（坐标为视口局部物理像素）。
Control CanvasPane::createViewportControl(const std::string& tb, float x, float y,
                                          float w, float h, ControlModel& model) const {
    const std::string cap = model.props.extended.value("caption", "");
    Control ctl;
    if (tb == "tBtn")    ctl = m_viewport->CreateButton(cap, x, y, w, h);
    else if (tb == "tLabel")  ctl = m_viewport->CreateLabel(cap, 14.0f, x, y, w, h);
    else if (tb == "tCheck")  ctl = m_viewport->CreateCheckBox(cap, x, y, w, h);
    else if (tb == "tEdit")   ctl = m_viewport->CreateEditBox(x, y, w, h);
    else if (tb == "tArea") {
        ctl = m_viewport->CreateTextArea(x, y, w, h);
        if (ctl.IsValid()) ctl.SetBool(PropertyNames::kAutoScroll, false);   // P0-68：设计控件编辑式光标跟随
    }
    else if (tb == "tBar")    ctl = m_viewport->CreateProgressBar(x, y, w, h);
    else if (tb == "tSlider") ctl = m_viewport->CreateSlider(x, y, w, h, kSliderMin, kSliderMax, kSliderDefault);
    else if (tb == "tScroll") ctl = m_viewport->CreateScrollBar(x, y, w, h, 0);
    else if (tb == "tShape")  ctl = m_viewport->CreateShape(x, y, w, h);
    else if (tb == "tNum")    ctl = m_viewport->CreateNumericUpDown(x, y, w, h);
    else if (tb == "tColor")  ctl = m_viewport->CreateColorPicker(x, y, w, h, "#3478F6");
    else if (tb == "tCombo")  ctl = m_viewport->CreateComboBox(x, y, w, h);
    else if (tb == "tList")   ctl = m_viewport->CreateListView(x, y, w, h);
    else if (tb == "tTree")   ctl = m_viewport->CreateTreeView(x, y, w, h);
    else if (tb == "tSplit")  ctl = m_viewport->CreateSplitter(x, y, w, h, 0);
    else if (tb == "tTabs")   ctl = m_viewport->CreateTabControl(x, y, w, h);
    else if (tb == "tCtx") {
        ctl = m_viewport->CreateContextMenu(x, y, w, h);
        // 引擎右键菜单语义创建后默认隐藏（显示经 popup 调用）——设计器编辑态常显；
        // P0-28：关闭 dismiss 语义（外部点击/Esc 不隐藏——取消选择不再消失）
        if (ctl.IsValid()) {
            ctl.SetBool("close-on-click-outside", 0);
            ctl.SetBool("close-on-esc", 0);
            ctl.SetBool(PropertyNames::kVisible, 1);
            // CR20261113001：CreateContextMenu 已显式 setRect，引擎保持 Absolute；
            // 设计态 visible=1 不再居中，无需额外 SetRect 兜底。
        }
    } else if (tb == "tMenu")   ctl = m_viewport->CreateMenuBar(x, y, w, h);
    else if (tb == "tWin")
        ctl = m_viewport->CreateWinFrame(cap, x, y, w, h);
    else if (tb == "tDialog") {
        // 真实 Dialog 控件（引擎探针实证 colors 生效；此前占位映射 WinFrame
        // 致"背景被内容面板遮挡"误判——组合语义非引擎缺陷）；
        // P0-28：关闭 dismiss 语义（编辑态常显）
        ctl = m_viewport->CreateDialog(u8"确定", u8"取消", x, y, w, h);
        if (ctl.IsValid()) {
            ctl.SetBool("close-on-click-outside", 0);
            ctl.SetBool("close-on-esc", 0);
        }
    }
    else if (tb == "tPopup") {
        // P0-27d：真实 Popup（不自动 open——编辑态显式 visible；引擎清单
        // P0-28：close-on-click-outside/close-on-esc 关闭 dismiss 语义）
        ctl = m_viewport->CreatePopup(x, y, w, h);
        if (ctl.IsValid()) {
            ctl.SetBool("close-on-click-outside", 0);
            ctl.SetBool("close-on-esc", 0);
            ctl.SetBool(PropertyNames::kVisible, 1);
        }
    } else if (tb == "tConfirm") {
        // P0-27d：真实 ConfirmPopup（confirmText 单参数签名；同 Popup 编辑态语义）
        ctl = m_viewport->CreateConfirmPopup(u8"确定", x, y, w, h);
        if (ctl.IsValid()) {
            ctl.SetBool("close-on-click-outside", 0);
            ctl.SetBool("close-on-esc", 0);
            ctl.SetBool(PropertyNames::kVisible, 1);
        }
    } else if (tb == "tStatus")
        ctl = m_viewport->CreateStatusBar(x, y, w, h);
    else if (tb == "tImage") {
        // 缺省样例图（引擎 assets 随构建拷贝；此前用画布网格纹理 provider:dc_canvas_grid
        // 系设计器内部资源——导出后在预览/应用侧无法解析）。**存在性守卫**：加载路径
        // 的模型已有 image（用户值）时不得覆盖。
        const std::string img = model.props.extended.value("image", "assets/images/bitmap1.bmp");
        ctl = m_viewport->CreateImage(img, x, y, w, h);
        if (!model.props.extended.contains("image")) model.props.extended["image"] = img;
    } else if (tb == "tAni") {
        // 缺省动画（assets 必备文件）：创建即加载——空路径创建引擎不支持
        // （prepare 对未加载 throw 回滚，引擎清单 P0-25）；用户经 path 行换动画。
        // **存在性守卫**：加载路径的模型已有 path（用户值）时不得覆盖。
        const std::string anim = model.props.extended.value(
            "path", "assets/animations/rotateBtn/rotateBtn.jsonc");
        ctl = m_viewport->CreateAnimation(anim, x, y, w, h);
        // 放置即播放（预览意图）；此后 path 换动画由引擎 wasPlaying 语义保持状态
        if (ctl.IsValid()) ctl.SetBool(PropertyNames::kPlaying, 1);
        if (!model.props.extended.contains("path")) model.props.extended["path"] = anim;
        if (!model.props.extended.contains("playing")) model.props.extended["playing"] = true;
    } else ctl = m_viewport->CreatePanel(x, y, w, h);   // 占位类型
    return ctl;
}

void CanvasPane::placeControl(const std::string& toolboxId, float cx, float cy, bool fromDrag) {
    if (!m_viewport) return;
    float w = 120, h = 32;
    const char* caption = "";
    const char* prefix = "ctl";
    const bool isComp = isComponentType(toolboxId);
    if (isComp && toolboxId == m_editingComponent) {
        const std::string msg = u8"不能把组件自身放入其模板（会产生递归）";
        setStatusHint(msg);
        ShowMessageDialog(msg);
        return;
    }
    if (isComp) {
        w = 200; h = 120;
        const auto& tmpl = m_components[toolboxId].value("template", nlohmann::json::object());
        if (tmpl.is_object() && tmpl.contains("rect") && tmpl["rect"].is_object()) {
            w = tmpl["rect"].value("w", w);
            h = tmpl["rect"].value("h", h);
        }
        prefix = "comp";
    } else if (!controlSpec(toolboxId, w, h, caption, prefix)) {
        return;
    }

    // P1-b 放置目标双通道（07 §4.2，最新者优先）：
    //   ①画布命中——命中容器内容区（命中子控件则上溯最近容器祖先）→ 目标=该容器；
    //   ②控件树显式指定——树中选中容器 → 目标=该容器（m_placeTargetId）；
    //   未命中/未指定 → 画布根。WinFrame 严格 ClientPanel（标题栏/框架命中不深入）。
    std::string targetParentId;      // 空=画布根
    Control targetParent;            // 有效=容器挂载（AddChild）；无效=bench 根（工厂默认）
    SRect contentRect{ 0, 0, 0, 0 }; // 目标容器内容区全局 rect（坐标换算/钳制）
    {
        std::string candId;
        if (hitTest(cx, cy, candId)) {
            PlacedControl* pc = placedById(candId);
            // 命中非容器 → 沿父链上溯最近容器（放置为容器内兄弟控件）
            while (pc && !isContainerType(pc->model->props.type) && !pc->parentId.empty()) {
                candId = pc->parentId;
                pc = placedById(candId);
            }
            if (pc && isContainerType(pc->model->props.type)) {
                Control par;
                SRect cr;
                // 内容区判定（WinFrame：标题栏/框架命中不深入——沿用当前目标）
                if (resolveContainer(candId, par, cr) &&
                    cx >= cr.x && cx < cr.x + cr.w && cy >= cr.y && cy < cr.y + cr.h)
                    targetParentId = candId;
            }
        }
        if (targetParentId.empty() && !m_placeTargetId.empty()) {
            // 通道②回退：树选中的当前放置目标（已删除则清理）
            if (placedById(m_placeTargetId)) targetParentId = m_placeTargetId;
            else m_placeTargetId.clear();
        }
        if (!targetParentId.empty()) {
            if (resolveContainer(targetParentId, targetParent, contentRect))
                m_placeTargetId = targetParentId;   // 通道①更新当前目标（最新者优先）
            else
                targetParentId.clear();
        }
    }

    // 拖放放置：左上角=落点（精确、无瀑布）；双击中央：居中+瀑布防重叠
    float casc = fromDrag ? 0.0f : (float)(m_seq % kCascMod) * kCascStep;
    float x = fromDrag ? cx : (cx - w / 2 + casc);
    float y = fromDrag ? cy : (cy - h / 2 + casc);
    if (toolboxId == "tStatus") {
        // StatusBar 是贴底横条：缺省铺满目标内容区底缘，不跟随落点/网格吸附。
        // 这样双击/拖放/轻微点击都不会把它留在网格线上；后续尺寸变化由锚定保持。
        const float areaX = targetParent.IsValid() ? contentRect.x : 0.0f;
        const float areaY = targetParent.IsValid() ? contentRect.y : 0.0f;
        const float areaW = targetParent.IsValid() ? contentRect.w : m_designW;
        const float areaH = targetParent.IsValid() ? contentRect.h : m_designH;
        w = areaW > 0.0f ? areaW : w;
        x = areaX;
        y = areaY + areaH - h;
        if (y < areaY) y = areaY;
    } else if (m_snapEnabled) {
        x = std::round(x / m_gridCell) * m_gridCell;
        y = std::round(y / m_gridCell) * m_gridCell;
    }

    auto model = std::make_unique<ControlModel>();
    model->props.type = isComp ? toolboxId : controlTypeOf(toolboxId);
    // P0-113：id 防撞——载入工程后 m_seq 可能与既有 id 重叠（重复 id 致无法选中/撤销挂死 ✗）
    {
        std::string newId;
        do { newId = std::string(prefix) + "_" + std::to_string(++m_seq); }
        while (findModel(newId));
        model->props.id = std::move(newId);
    }
    model->props.rect = { x, y, w, h };
    if (isComp) model->props.extended["props"] = nlohmann::json::object();   // 实例传值（可 JSON 编辑 ✗）
    else model->props.extended["caption"] = caption;

    // 逻辑 rect 直建（bench scale=zoom 负责渲染缩放）
    Control ctl = isComp ? createComponentPlaceholder(toolboxId, x, y, w, h)
                         : createViewportControl(toolboxId, x, y, w, h, *model);
    if (!ctl.IsValid()) {
        return;
    }
    if (!isComp)
        styleControl(toolboxId, ctl, *model);   // 编程创建无主题样式：显式浅色面/深字/描边（同步模型）

    // P1-b 容器挂载：AddChild 到容器 + 坐标换算为容器局部（钳制内容区，rect 记账同步）；
    // 双击（非拖放）落容器 → 内容区居中（显式目标容器的直觉落位）
    if (targetParent.IsValid()) {
        float lx, ly;
        if (fromDrag) { lx = x - contentRect.x; ly = y - contentRect.y; }
        else          { lx = (contentRect.w - w) * 0.5f; ly = (contentRect.h - h) * 0.5f; }
        if (lx > contentRect.w - w) lx = contentRect.w - w;
        if (ly > contentRect.h - h) ly = contentRect.h - h;
        if (lx < 0) lx = 0;
        if (ly < 0) ly = 0;
        m_viewport->AddChild(targetParent, ctl);
        ctl.SetRect(lx, ly, w, h);
        model->props.rect = { lx, ly, w, h };
        // TabControl 目标：实际挂载父 = 当前页 Panel——记账 parentId 同步解析（否则
        // 序列化丢页内子树）
        if (PlacedControl* tp = placedById(targetParentId))
            if (tp->model->props.type == "tab-control")
                targetParentId = resolvedParentIdOf(targetParentId);
        refreshPlaceTargetHint();   // 通道①命中已更新目标 → 状态栏同步
        syncModelsFromEngine();     // P0-59：容器挂载触发重排（布局容器）——同步全部模型
    }
    m_items.push_back({ std::move(model), ctl, targetParentId });   // P1-a：容器子控件记账
    // P0-59：引擎 id 表注册（child-id 定位前提）——必须注册到**子视口实例**的 id 表
    // （根 bench 的 findChildById 查其自身 context；主实例注册查不到）
    if (m_viewport) m_viewport->SetControlId(ctl, m_items.back().model->props.id);
    // 用户需求：StatusBar 缺省底拉伸（贴父容器/根底缘、水平拉伸）——顶层首次锚定自动切根布局
    if (toolboxId == "tStatus") {
        PlacedControl& pc = m_items.back();
        Control par = anchorParentOf(pc);
        if (par.IsValid()) {
            if (pc.parentId.empty() && par.GetEnum(PropertyNames::kLayout) != "anchor")
                par.SetEnum(PropertyNames::kLayout, "anchor");
            par.SetString(PropertyNames::kChildTargetId, pc.model->props.id);
            par.SetEnum(PropertyNames::kChildAnchor, "bottom-stretch");
            pc.model->props.extended["anchor"] = "bottom-stretch";
            syncModelsFromEngine();   // P0-60：锚点 setter 即时重排——同步全部模型
        }
    }
    refreshStatusRight();   // 状态栏控件数同步

    // 记录逻辑基础字号（引擎字号属性存逻辑值，缩放由 refreshScaleWith 自动跟随）；
    // 供动态行 getter 读失败时的回填兜底
    m_items.back().model->props.extended["font-size"] = readFontPx(ctl);

    // 控件树同步：新增节点（层级挂接——容器子控件挂父节点下；标签 = 默认标题 + id）
    syncTreeAdd(m_items.back().parentId, m_items.back().model->props.id,
                std::string(isComp ? (u8"[组件] " + toolboxId) : std::string(caption)) + " " +
                    m_items.back().model->props.id);

    // TabControl：放置即用——默认两页（页 Panel/树节点经 applyTabsText→syncTabs 创建，
    // 随放置一步撤销；页内放置/页背景编辑从控件树选中页节点开始）。
    // 注意：applyTabsText 会向 m_items 追加页 Panel——先存被放置控件 id（back() 不再指向它）
    const std::string placedId = m_items.back().model->props.id;
    if (toolboxId == "tTabs") {
        const nlohmann::json tabs = m_items.back().model->props.extended.value("tabs", nlohmann::json::array());
        if (!tabs.is_array() || tabs.empty())
            if (ControlModel* tm2 = findModel(placedId)) applyTabsText(*tm2, u8"页 1\n页 2");
    }
    if (isComp) expandComponentGhosts(placedId);   // C4：放置即见模板可视化 ✗
    // 选中新控件（HandleControl setTarget 重新附加，alwaysOnTop 置顶）
    m_selectedId.clear();
    selectItem(placedId);
    commitUndo();   // F2.5：放置为独立撤销步
}

// 有效可见性：自身 + 祖先链的引擎可见位。非当前 Tab 页由引擎 applyCurrentPage 置
// visible=false（模型不镜像该内部切换）——隐藏页及其子树不得参与命中（否则反向遍历
// 命中最后创建的隐藏页 → 放置/选中目标错页）。
bool CanvasPane::effectivelyVisible(const PlacedControl& pc) {
    for (const PlacedControl* p = &pc; p != nullptr;) {
        if (p->ctl.IsValid() && !p->ctl.GetBool(PropertyNames::kVisible)) return false;
        p = p->parentId.empty() ? nullptr : placedById(p->parentId);
    }
    return true;
}

bool CanvasPane::hitTest(float cx, float cy, std::string& outId) {
    // 轮 1：容器子控件优先（深度语义；helper 全局原点——含父链与 WinFrame 内容偏移）
    for (auto it = m_items.rbegin(); it != m_items.rend(); ++it) {
        if (it->parentId.empty()) continue;
        if (!effectivelyVisible(*it)) continue;
        if (it->model->props.extended.contains("_compGhost")) continue;
        // Tab 页 Panel：几何由引擎管理（applyCurrentPage 设内容区 rect）——模型 rect 为
        // 设计器记账（新建页=整 Tab 大小，会覆盖页签带 → 点页签被误判为点页 ✗）。
        // 命中用**引擎 rect**（Tab 局部）+ 父全局原点。
        if (it->model->props.type == "panel" && it->ctl.IsValid()) {
            PlacedControl* par = it->parentId.empty() ? nullptr : placedById(it->parentId);
            if (par && par->model->props.type == "tab-control") {
                const UIRect pr = it->ctl.GetRect();
                float pgx = 0, pgy = 0;
                parentGlobalOriginOf(*it, pgx, pgy);
                const float gx2 = pgx + pr.x, gy2 = pgy + pr.y;
                if (cx >= gx2 && cx < gx2 + pr.w && cy >= gy2 && cy < gy2 + pr.h) {
                    outId = it->model->props.id;
                    return true;
                }
                continue;
            }
        }
        float gx = 0, gy = 0;
        globalOriginOf(*it, gx, gy);
        const SRect& lr = it->model->props.rect;
        if (cx >= gx && cx < gx + lr.w && cy >= gy && cy < gy + lr.h) {
            outId = it->model->props.id;
            return true;
        }
    }
    // 轮 2：顶层控件
    for (auto it = m_items.rbegin(); it != m_items.rend(); ++it) {
        if (!it->parentId.empty()) continue;
        if (!effectivelyVisible(*it)) continue;
        if (it->model->props.extended.contains("_compGhost")) continue;
        const SRect& r = it->model->props.rect;
        if (cx >= r.x && cx < r.x + r.w && cy >= r.y && cy < r.y + r.h) {
            outId = it->model->props.id;
            return true;
        }
    }
    return false;
}

ControlModel* CanvasPane::findModel(const std::string& id) {
    if (m_slotPropEditActive && m_slotPropPlaced.model &&
        id == m_slotPropPlaced.model->props.id)
        return m_slotPropPlaced.model.get();
    for (auto& it : m_items)
        if (it.model->props.id == id) return it.model.get();
    return nullptr;
}

void CanvasPane::selectItem(const std::string& id) {
    setSelection(id.empty() ? std::vector<std::string>{}
                            : std::vector<std::string>{ id });
}

// P0-114：设计态状态预览——选中控件强制渲染 normal/hover/pressed/disabled（引擎 state 枚举 ✗）。
// 仅引擎瞬态：不入模型/撤销/导出；设计画布无交互，四态色否则无法预览 ✓。
void CanvasPane::clearAllStatePreviews() {
    for (auto& [id, mode] : m_statePreviewById) {
        (void)mode;
        if (PlacedControl* pc = placedById(id))
            if (pc->ctl.IsValid())
                pc->ctl.SetEnum(PropertyNames::kState,
                                pc->ctl.GetBool(PropertyNames::kEnabled) ? "normal" : "disabled");
    }
    m_statePreviewById.clear();
}

int CanvasPane::StatePreviewModeOf(const std::string& id) const {
    auto it = m_statePreviewById.find(id);
    return it == m_statePreviewById.end() ? 0 : it->second;
}

// 选中变化：只应用"该控件自己"的记忆态；其它控件的预览保持不变（用户需求 ✗）。
void CanvasPane::applyStatePreview() {
    if (!m_selectedId.empty()) {
        if (PlacedControl* pc = placedById(m_selectedId)) {
            const int mode = StatePreviewModeOf(m_selectedId);
            if (mode > 0 && mode < 5 && pc->ctl.IsValid())
                pc->ctl.SetEnum(PropertyNames::kState, kStatePreviewKeys[mode]);
        }
    }
    if (m_statePreviewUiFn)
        m_statePreviewUiFn(m_selectedId.empty() ? 0 : StatePreviewModeOf(m_selectedId));
}

void CanvasPane::SetStatePreview(int mode) {
    if (mode < 0 || mode > 4) mode = 0;
    if (m_selectedId.empty()) {         // 无选中：组合框回显跟随（不设置 ✗）
        if (m_statePreviewUiFn) m_statePreviewUiFn(0);
        return;
    }
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || !pc->ctl.IsValid()) return;
    if (mode == 0) {
        m_statePreviewById.erase(m_selectedId);
        pc->ctl.SetEnum(PropertyNames::kState,
                        pc->ctl.GetBool(PropertyNames::kEnabled) ? "normal" : "disabled");
    } else {
        m_statePreviewById[m_selectedId] = mode;
        pc->ctl.SetEnum(PropertyNames::kState, kStatePreviewKeys[mode]);
    }
    if (m_statePreviewUiFn) m_statePreviewUiFn(mode);
}

// P2 多选：选择集统一入口（去重/过滤失效 id；末位=主选）——手柄/外框/面板/树/对齐启用同步。
void CanvasPane::setSelection(std::vector<std::string> ids) {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);   // 切换选中/树选择：结束槽属性临时编辑
    commitPendingIdRename();   // 切换选中前先提交未完成的 id 编辑
    std::vector<std::string> norm;
    for (const auto& id : ids) {
        if (id.empty() || !findModel(id)) continue;
        if (std::find(norm.begin(), norm.end(), id) != norm.end()) continue;
        norm.push_back(id);
    }
    const bool benchWas = m_benchSelected;
    m_benchSelected = false;   // 控件选择/清空 → 画布取消选中（互斥）
    if (norm == m_selIds && !benchWas) {
        // 同 id 重选：选中控件可能已被原地重建（组件转换等 ✗）——手柄须重新指向当前 ctl，
        // 否则 HandleControl 持有已销毁对象 → 下一帧 Render 访问释放内存崩溃 ✗。
        if (!m_selectedId.empty()) {
            PlacedControl* cur = placedById(m_selectedId);
            if (cur && cur->ctl.IsValid()) {
                ensureSelHandle(cur->ctl);
                updateSelOutlines();
            }
        }
        return;
    }
    m_selIds = std::move(norm);
    m_selectedId = m_selIds.empty() ? std::string() : m_selIds.back();

    PlacedControl* pc = m_selectedId.empty() ? nullptr : placedById(m_selectedId);
    // Tab 页 Panel：几何由 TabControl 管理——不建手柄（锁死在 Tab 内，禁拖动/缩放）
    if (pc && pc->ctl.IsValid() && !isSelectedTabPage()) ensureSelHandle(pc->ctl);
    else detachSelHandle();
    updateSelOutlines();
    if (m_alignCombo.IsValid())
        m_alignCombo.SetBool(PropertyNames::kEnabled, m_selIds.size() >= 2);
    fillPropertyPanel();
    syncTreeSelection();
    rebuildDynamicRows();
    refreshEventPanel();
    applyStatePreview();   // P0-114：选中变化 → 恢复到新选中（跟随=不强制 ✗）
    if (m_clickHandler) m_clickHandler(m_selectedId, 0, 0);
}

// 选中画布（Bench）——空白单击路径；与控件选择互斥（setSelection 清 bench 标记）。
void CanvasPane::selectBench() {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    commitPendingIdRename();   // 切换画布前先提交未完成的 id 编辑
    m_benchSelected = true;
    m_selIds.clear();
    m_selectedId.clear();
    detachSelHandle();
    updateSelOutlines();
    if (m_alignCombo.IsValid()) m_alignCombo.SetBool(PropertyNames::kEnabled, false);
    fillPropertyPanel();
    syncTreeSelection();
    rebuildDynamicRows();
    refreshEventPanel();
    applyStatePreview();   // P0-114：清选中 → 恢复旧目标 ✓
    if (m_clickHandler) m_clickHandler(std::string(), 0, 0);
}

// P2 多选：Ctrl+单击切换成员。
void CanvasPane::toggleSelection(const std::string& id) {
    std::vector<std::string> ids = m_selIds;
    auto it = std::find(ids.begin(), ids.end(), id);
    if (it != ids.end()) ids.erase(it);
    else ids.push_back(id);
    setSelection(std::move(ids));
}

// P2 多选：次级选中外框（主选由 HandleControl 呈现）——橙 1px 描边，池化复用。
void CanvasPane::updateSelOutlines() {
    if (!m_viewport) return;
    if (m_slotPropEditActive) {
        for (auto& o : m_selOutlines)
            if (o.IsValid()) o.SetBool(PropertyNames::kVisible, 0);
        return;
    }
    const size_t need = m_selIds.size() > 1 ? m_selIds.size() - 1 : 0;
    while (m_selOutlines.size() < need) {
        Control p = m_viewport->CreatePanel(0, 0, 1, 1);
        if (!p.IsValid()) break;
        p.SetBool(PropertyNames::kAlwaysOnTop, 1);      // z 序置顶（后续新增控件不覆盖）
        p.SetBool(PropertyNames::kTransparent, 1);      // 仅描边
        p.SetBool(PropertyNames::kBorderVisible, 1);
        const UIColor kOutline{0xFF, 0x88, 0x00, 0xC0};   // 四态同色（hover 不落回默认深色）
        p.SetStateColor(PropertyNames::kBorder,
                        UIStateColor{kOutline, kOutline, kOutline, kOutline});
        p.SetBool(PropertyNames::kVisible, 0);
        m_selOutlines.push_back(p);
    }
    size_t k = 0;
    for (size_t i = 0; i + 1 < m_selIds.size(); ++i) {   // 末位=主选（不描边）
        PlacedControl* pc = placedById(m_selIds[i]);
        if (!pc || !pc->ctl.IsValid()) continue;
        float gx = 0, gy = 0;
        globalOriginOf(*pc, gx, gy);
        const SRect& r = pc->model->props.rect;
        Control& o = m_selOutlines[k++];
        o.SetRect(gx, gy, r.w, r.h);
        o.SetBool(PropertyNames::kVisible, 1);
    }
    for (size_t i = k; i < m_selOutlines.size(); ++i)
        m_selOutlines[i].SetBool(PropertyNames::kVisible, 0);
}

// P2 框选：起框——重建面板（新控件追加到视口末尾=置顶；容器后放置也不会盖住框）
// + 记录起点与并入模式。面板颜色/尺寸由 updateBand 首帧创建。
void CanvasPane::beginBand(float cx, float cy, bool additive) {
    if (m_bandRect.IsValid()) {
        m_bandRect.Destroy();
        m_bandRect = Control();
    }
    m_bandActive = true;
    m_bandAdditive = additive;
    m_bandSX = cx;
    m_bandSY = cy;
}

// P2 框选：拖拽中更新橡皮筋矩形（画布逻辑坐标；视口裁剪由渲染承担）。
void CanvasPane::updateBand(float cx, float cy) {
    if (!m_viewport) return;
    if (!m_bandRect.IsValid()) {
        m_bandRect = m_viewport->CreatePanel(0, 0, 1, 1);
        if (!m_bandRect.IsValid()) return;
        m_bandRect.SetBool(PropertyNames::kAlwaysOnTop, 1);   // 后续新增控件不覆盖
        // 四态同色（鼠标始终在框内 → hover 态；仅设 normal 会落回默认深色"黑底"）
        const UIColor kBandFill{0x4A, 0x90, 0xD9, 0x30};
        const UIColor kBandLine{0x4A, 0x90, 0xD9, 0xC0};
        m_bandRect.SetBool(PropertyNames::kTransparent, 0);   // 半透明填充可见
        m_bandRect.SetBool(PropertyNames::kBorderVisible, 1);
        m_bandRect.SetStateColor(PropertyNames::kBackground,
                                 UIStateColor{kBandFill, kBandFill, kBandFill, kBandFill});
        m_bandRect.SetStateColor(PropertyNames::kBorder,
                                 UIStateColor{kBandLine, kBandLine, kBandLine, kBandLine});
    }
    const float x0 = std::min(m_bandSX, cx), y0 = std::min(m_bandSY, cy);
    m_bandRect.SetRect(x0, y0, std::fabs(cx - m_bandSX), std::fabs(cy - m_bandSY));
    m_bandRect.SetBool(PropertyNames::kVisible, 1);
}

// P2 框选：松开判定——微小移动=空白点击（非并入清空/并入不变）；否则相交控件集
// （可见控件；祖先去重防组拖动双倍位移；Ctrl 启动并入当前选择）。
// 上下文：起点在容器内容区内部 → 仅选该容器后代（容器内框选子控件）；起点画布空白/
// 容器框架区 → 顶层语义（容器优先——框架区起框选容器本体）。
void CanvasPane::finalizeBand(float cx, float cy) {
    m_bandActive = false;
    if (m_bandRect.IsValid()) m_bandRect.SetBool(PropertyNames::kVisible, 0);
    const float x0 = std::min(m_bandSX, cx), y0 = std::min(m_bandSY, cy);
    const float x1 = std::max(m_bandSX, cx), y1 = std::max(m_bandSY, cy);
    const bool dragged = (x1 - x0) >= kBandMinDrag || (y1 - y0) >= kBandMinDrag;
    // 起点容器解析（框选上下文）：起点命中容器内容区（含后代命中→上溯最近容器）
    std::string bandRoot;
    {
        std::string hitId;
        if (hitTest(m_bandSX, m_bandSY, hitId)) {
            PlacedControl* pc = placedById(hitId);
            while (pc && !isContainerType(pc->model->props.type) && !pc->parentId.empty()) {
                hitId = pc->parentId;
                pc = placedById(hitId);
            }
            if (pc && isContainerType(pc->model->props.type)) {
                Control par;
                SRect cr;
                if (resolveContainer(hitId, par, cr) &&
                    m_bandSX >= cr.x && m_bandSX < cr.x + cr.w &&
                    m_bandSY >= cr.y && m_bandSY < cr.y + cr.h)
                    bandRoot = hitId;   // WinFrame 标题栏/框架命中不算（选容器本体）
            }
        }
    }
    if (!dragged) {
        if (m_bandAdditive) return;                  // Ctrl 空白点击：选择不变
        if (!bandRoot.empty()) selectItem(bandRoot); // 容器内容区单击 → 选中容器本体
        else selectBench();                          // 画布空白单击：选中画布（Bench）
        return;
    }
    auto isDescendantOf = [&](const std::string& id, const std::string& root) -> bool {
        PlacedControl* p = placedById(id);
        while (p && !p->parentId.empty()) {
            if (p->parentId == root) return true;
            p = placedById(p->parentId);
        }
        return false;
    };
    std::vector<std::string> hits;
    for (auto& it : m_items) {
        if (!it.ctl.IsValid()) continue;
        if (!effectivelyVisible(it)) continue;
        if (!bandRoot.empty() && !isDescendantOf(it.model->props.id, bandRoot)) continue;
        float gx = 0, gy = 0;
        globalOriginOf(it, gx, gy);
        const SRect& r = it.model->props.rect;
        if (gx < x1 && gx + r.w > x0 && gy < y1 && gy + r.h > y0)
            hits.push_back(it.model->props.id);
    }
    // 祖先去重：某成员的祖先也在命中集 → 去掉成员（保留容器，子控件随动）
    std::vector<std::string> top;
    for (const auto& id : hits) {
        bool hasSelAncestor = false;
        PlacedControl* p = placedById(id);
        while (p && !p->parentId.empty()) {
            p = placedById(p->parentId);
            if (!p) break;
            if (std::find(hits.begin(), hits.end(), p->model->props.id) != hits.end()) {
                hasSelAncestor = true;
                break;
            }
        }
        if (!hasSelAncestor) top.push_back(id);
    }
    if (m_bandAdditive) {
        std::vector<std::string> merged = m_selIds;
        for (const auto& id : top)
            if (std::find(merged.begin(), merged.end(), id) == merged.end())
                merged.push_back(id);
        setSelection(std::move(merged));
    } else {
        setSelection(std::move(top));
    }
}

// P2 多选：选择集全局包围盒（画布逻辑坐标）。
void CanvasPane::selectionGlobalBBox(float& x, float& y, float& w, float& h) {
    x = y = w = h = 0;
    bool first = true;
    float minX = 0, minY = 0, maxX = 0, maxY = 0;
    for (const auto& id : m_selIds) {
        PlacedControl* pc = placedById(id);
        if (!pc || !pc->ctl.IsValid()) continue;
        float gx = 0, gy = 0;
        globalOriginOf(*pc, gx, gy);
        const SRect& r = pc->model->props.rect;
        if (first) { minX = gx; minY = gy; maxX = gx + r.w; maxY = gy + r.h; first = false; }
        else {
            if (gx < minX) minX = gx;
            if (gy < minY) minY = gy;
            if (gx + r.w > maxX) maxX = gx + r.w;
            if (gy + r.h > maxY) maxY = gy + r.h;
        }
    }
    if (!first) { x = minX; y = minY; w = maxX - minX; h = maxY - minY; }
}

// P0-61：锚定目标父级——容器子控件→容器；顶层→根（bench，经 Root() 暴露）。
Control CanvasPane::anchorParentOf(const PlacedControl& pc) {
    if (!pc.parentId.empty()) {
        PlacedControl* p = placedById(pc.parentId);
        return (p && p->ctl.IsValid()) ? p->ctl : Control();
    }
    return m_viewport ? m_viewport->Root() : Control();
}

// StatusBar 的几何由底缘决定：允许通过手柄进入拖动/缩放路径，但释放后
// 统一回吸到目标内容区底部并铺满宽度，避免停留在网格线或半途位置。
void CanvasPane::snapStatusBarToDock(PlacedControl& pc) {
    if (!pc.model || pc.model->props.type != "status-bar") return;
    float w = pc.model->props.rect.w;
    const float h = pc.model->props.rect.h;
    float x = 0.0f;
    float y = 0.0f;
    if (pc.parentId.empty()) {
        if (m_designW > 0.0f) w = m_designW;
        y = m_designH - h;
    } else {
        Control parent;
        SRect cr{};
        if (!resolveContainer(pc.parentId, parent, cr)) return;
        w = cr.w;
        y = cr.h - h;
    }
    if (y < 0.0f) y = 0.0f;
    pc.model->props.rect = SRect{ x, y, w, h };
    if (pc.ctl.IsValid()) pc.ctl.SetRect(x, y, w, h);
    if (pc.model->props.id == m_selectedId) fillPropertyPanel();
    updateSelOutlines();
}

// P0-59：引擎重排（布局切换/锚点应用/容器挂载）后同步全部模型 rect——
// 引擎会移动多个子控件（未锚定者塌左上等），设计器模型必须跟随，否则 hitTest 失配选不中。
void CanvasPane::syncModelsFromEngine() {
    for (auto& it : m_items) {
        if (!it.ctl.IsValid()) continue;
        const UIRect r = it.ctl.GetRect();
        it.model->props.rect = SRect{ r.x, r.y, r.w, r.h };
    }
    if (!m_selectedId.empty()) fillPropertyPanel();
    updateSelOutlines();
}

// P2 多选：控件父容器全局原点（含 WinFrame ClientPanel 内容偏移；顶层=0）。
void CanvasPane::parentGlobalOriginOf(const PlacedControl& pc, float& px, float& py) {
    px = 0; py = 0;
    if (pc.parentId.empty()) return;
    PlacedControl* par = placedById(pc.parentId);
    if (!par) return;
    globalOriginOf(*par, px, py);
    if (par->model->props.type == "win-frame" && par->ctl.IsValid()) {
        void* h = par->ctl.GetPtr("client-panel");
        if (h) {
            const auto cr = m_viewport->FromHandle(h).GetRect();
            px += cr.x; py += cr.y;
        }
    }
}

// P2 多选组拖动：快照其余成员起始局部 rect + 主选起始全局/局部（设计器路径用绝对；
// 引擎路径用 m_groupPrev 增量基准）。
void CanvasPane::beginGroupDrag(const std::string& primaryId) {
    m_groupDrag = false;
    m_groupEntries.clear();
    if (m_selIds.size() < 2) return;
    PlacedControl* pp = placedById(primaryId);
    if (!pp) return;
    float pgx = 0, pgy = 0;
    globalOriginOf(*pp, pgx, pgy);
    m_groupStartX = pgx;
    m_groupStartY = pgy;
    m_groupPrevX = pp->model->props.rect.x;
    m_groupPrevY = pp->model->props.rect.y;
    for (const auto& id : m_selIds) {
        if (id == primaryId) continue;
        PlacedControl* pc = placedById(id);
        if (!pc || !pc->ctl.IsValid()) continue;
        m_groupEntries.push_back({ id, pc->model->props.rect });
    }
    m_groupDrag = !m_groupEntries.empty();
}

// P2 多选组拖动：其余选中增量平移（父不动 → 局部增量 = 全局增量）+ 外框跟随。
void CanvasPane::applyGroupDelta(float dx, float dy) {
    if (!m_groupDrag) return;
    for (auto& e : m_groupEntries) {
        PlacedControl* pc = placedById(e.id);
        if (!pc || !pc->ctl.IsValid()) continue;
        SRect& r = pc->model->props.rect;
        r.x += dx; r.y += dy;
        pc->ctl.SetRect(r.x, r.y, r.w, r.h);
    }
    updateSelOutlines();
}

// P2 多选组拖动：设计器路径——按起始快照绝对落位（主选已由拖动路径写绝对位置）。
void CanvasPane::applyGroupFromStart(float dx, float dy) {
    if (!m_groupDrag) return;
    for (auto& e : m_groupEntries) {
        PlacedControl* pc = placedById(e.id);
        if (!pc || !pc->ctl.IsValid()) continue;
        SRect& r = pc->model->props.rect;
        r.x = e.startLocal.x + dx;
        r.y = e.startLocal.y + dy;
        pc->ctl.SetRect(r.x, r.y, r.w, r.h);
    }
    updateSelOutlines();
}

// P2 多选对齐：命令下拉接线（≥2 启用）。
void CanvasPane::SetAlignCommandControl(Control combo) {
    m_alignCombo = combo;
    if (m_alignCombo.IsValid())
        m_alignCombo.SetBool(PropertyNames::kEnabled, m_selIds.size() >= 2);
}

// P2 多选对齐/分布（0-5 对齐六模式、6 等宽、7 等高、8 水平分布、9 垂直分布）：
// 局部换算写回；手柄/外框/面板同步。
void CanvasPane::AlignSelection(int mode) {
    if (m_alignCombo.IsValid())
        m_alignCombo.SetInt(PropertyNames::kSelectedIndex, -1);   // 命令式：执行后清选中（下次任意项可触发）
    if (m_selIds.size() < 2 || mode < 0 || mode > 9) return;

    // 等宽/等高：以主选（最后选中）为基准，保左/上缘改宽/高
    if (mode == 6 || mode == 7) {
        const ControlModel* ref = findModel(m_selectedId);
        if (!ref) return;
        const float rw = ref->props.rect.w, rh = ref->props.rect.h;
        for (const auto& id : m_selIds) {
            PlacedControl* pc = placedById(id);
            if (!pc || !pc->ctl.IsValid()) continue;
            SRect& r = pc->model->props.rect;
            if (mode == 6) r.w = rw; else r.h = rh;
            pc->ctl.SetRect(r.x, r.y, r.w, r.h);
        }
        updateSelOutlines();
        fillPropertyPanel();
        commitUndo();   // F2.5：等宽/等高为独立撤销步
        return;
    }

    // 分布：按左/上缘排序等间距（首末不动；间隙可为负——重叠时仍等距）
    if (mode == 8 || mode == 9) {
        std::vector<PlacedControl*> sel;
        for (const auto& id : m_selIds) {
            PlacedControl* pc = placedById(id);
            if (pc && pc->ctl.IsValid()) sel.push_back(pc);
        }
        if (sel.size() < 2) return;
        const bool horizontal = (mode == 8);
        std::sort(sel.begin(), sel.end(), [&](PlacedControl* a, PlacedControl* b) {
            float ax = 0, ay = 0, bx2 = 0, by2 = 0;
            globalOriginOf(*a, ax, ay);
            globalOriginOf(*b, bx2, by2);
            return (horizontal ? ax : ay) < (horizontal ? bx2 : by2);
        });
        float fgx = 0, fgy = 0, lgx = 0, lgy = 0;
        globalOriginOf(*sel.front(), fgx, fgy);
        globalOriginOf(*sel.back(), lgx, lgy);
        const float firstSize = horizontal ? sel.front()->model->props.rect.w
                                           : sel.front()->model->props.rect.h;
        const float lastSize  = horizontal ? sel.back()->model->props.rect.w
                                           : sel.back()->model->props.rect.h;
        const float span  = horizontal ? (lgx + lastSize - fgx) : (lgy + lastSize - fgy);
        float total = 0.0f;
        for (auto* pc : sel)
            total += horizontal ? pc->model->props.rect.w : pc->model->props.rect.h;
        const float gap = (span - total) / (float)(sel.size() - 1);
        float cursor = horizontal ? fgx : fgy;
        for (auto* pc : sel) {
            float gx = 0, gy = 0;
            globalOriginOf(*pc, gx, gy);
            const float w = pc->model->props.rect.w, h = pc->model->props.rect.h;
            const float nx = horizontal ? cursor : gx;
            const float ny = horizontal ? gy : cursor;
            float px = 0, py = 0;
            parentGlobalOriginOf(*pc, px, py);
            pc->model->props.rect.x = nx - px;
            pc->model->props.rect.y = ny - py;
            pc->ctl.SetRect(nx - px, ny - py, w, h);
            cursor += (horizontal ? w : h) + gap;
        }
        updateSelOutlines();
        fillPropertyPanel();
        commitUndo();   // F2.5：分布为独立撤销步
        return;
    }

    // 六对齐：选择集全局包围盒
    float bx = 0, by = 0, bw = 0, bh = 0;
    selectionGlobalBBox(bx, by, bw, bh);
    for (const auto& id : m_selIds) {
        PlacedControl* pc = placedById(id);
        if (!pc || !pc->ctl.IsValid()) continue;
        float gx = 0, gy = 0;
        globalOriginOf(*pc, gx, gy);
        const float w = pc->model->props.rect.w, h = pc->model->props.rect.h;
        float nx = gx, ny = gy;
        switch (mode) {
        case 0: nx = bx; break;                          // 左对齐
        case 1: nx = bx + (bw - w) * 0.5f; break;        // 水平居中
        case 2: nx = bx + bw - w; break;                 // 右对齐
        case 3: ny = by; break;                          // 顶对齐
        case 4: ny = by + (bh - h) * 0.5f; break;        // 垂直居中
        default: ny = by + bh - h; break;                // 底对齐
        }
        float px = 0, py = 0;
        parentGlobalOriginOf(*pc, px, py);
        pc->model->props.rect.x = nx - px;
        pc->model->props.rect.y = ny - py;
        pc->ctl.SetRect(nx - px, ny - py, w, h);
    }
    updateSelOutlines();
    fillPropertyPanel();
    commitUndo();   // F2.5：对齐为独立撤销步
}

// 选中变化 → 属性面板回填（m_propSync 抑制回写）；未选中清零。
// P2 多选：X/Y/W/H=选择集包围盒（只读）；caption/色/可见/启用=共有值（编辑批量写全部）。
void CanvasPane::fillPropertyPanel() {
    if (!m_propX.IsValid()) return;
    m_propSync = true;
    if (m_ui) {
        if (auto b = m_ui->FindControl("propSlots"); b.IsValid()) {
            bool en = false;
            if (!m_slotPropEditActive && !m_benchSelected && m_selIds.size() == 1) {
                const ControlModel* mm = findModel(m_selectedId);
                en = mm && isSlotHost(mm->props.type);
            }
            b.SetBool(PropertyNames::kEnabled, en);
        }
    }
    if (m_propVisible.IsValid()) m_propVisible.SetBool(PropertyNames::kVisible, true);   // 画布选中曾隐藏 → 恢复
    if (m_propEnabled.IsValid()) m_propEnabled.SetBool(PropertyNames::kVisible, true);
    if (m_slotPropEditActive && m_slotPropPlaced.model) {
        // 槽控件临时属性对象：几何由宿主管理（只读回显），caption/可见/启用/动态 schema 行可编辑
        const ControlModel& sm = *m_slotPropPlaced.model;
        const Control& sc = m_slotPropPlaced.ctl;
        const UIRect gr = sc.IsValid() ? sc.GetRect() : UIRect{};
        m_propX.SetBool(PropertyNames::kEnabled, false);
        m_propY.SetBool(PropertyNames::kEnabled, false);
        m_propW.SetBool(PropertyNames::kEnabled, false);
        m_propH.SetBool(PropertyNames::kEnabled, false);
        m_propX.SetFloat(PropertyNames::kValue, gr.x);
        m_propY.SetFloat(PropertyNames::kValue, gr.y);
        m_propW.SetFloat(PropertyNames::kValue, gr.w);
        m_propH.SetFloat(PropertyNames::kValue, gr.h);
        const bool noText = (sm.props.type == "image" || sm.props.type == "animation");
        if (m_propCaption.IsValid()) {
            m_propCaption.SetBool(PropertyNames::kVisible, !noText);
            m_propCaption.SetString(PropertyNames::kTextContent,
                sm.props.extended.value("caption", std::string()));
        }
        if (m_propColor.IsValid()) m_propColor.SetBool(PropertyNames::kVisible, false);
        if (m_propVisible.IsValid()) {
            const bool visExpr = sm.props.extended.contains("visible") &&
                                 sm.props.extended["visible"].is_string();
            m_propVisible.SetBool(PropertyNames::kChecked, sm.props.visible);
            m_propVisible.SetBool(PropertyNames::kTriState, visExpr ? 1 : 0);
            if (visExpr) m_propVisible.SetEnum(PropertyNames::kCheckState,
                                               PropertyNames::kCheckIndeterminate);
            m_propVisible.SetBool(PropertyNames::kEnabled, visExpr ? 0 : 1);
        }
        if (m_propEnabled.IsValid()) {
            const bool enExpr = sm.props.extended.contains("enabled") &&
                                sm.props.extended["enabled"].is_string();
            const bool en = sm.props.extended.contains("enabled") &&
                            sm.props.extended["enabled"].is_boolean()
                                ? sm.props.extended["enabled"].get<bool>()
                                : (sc.IsValid() ? sc.GetBool(PropertyNames::kEnabled) : true);
            m_propEnabled.SetBool(PropertyNames::kChecked, en);
            m_propEnabled.SetBool(PropertyNames::kTriState, enExpr ? 1 : 0);
            if (enExpr) m_propEnabled.SetEnum(PropertyNames::kCheckState,
                                              PropertyNames::kCheckIndeterminate);
            m_propEnabled.SetBool(PropertyNames::kEnabled, enExpr ? 0 : 1);
        }
        m_propSync = false;
        return;
    }
    if (m_benchSelected) {
        // 画布（Bench）：X/Y 无意义（只读 0）；W/H = 设计画布尺寸（可编辑 → SetCanvasSize）；
        // caption/颜色/可见/启用 隐藏（画布行在动态区）
        m_propX.SetBool(PropertyNames::kEnabled, false);
        m_propY.SetBool(PropertyNames::kEnabled, false);
        m_propW.SetBool(PropertyNames::kEnabled, true);
        m_propH.SetBool(PropertyNames::kEnabled, true);
        m_propX.SetFloat(PropertyNames::kValue, 0);
        m_propY.SetFloat(PropertyNames::kValue, 0);
        m_propW.SetFloat(PropertyNames::kValue, m_designW);
        m_propH.SetFloat(PropertyNames::kValue, m_designH);
        if (m_propCaption.IsValid()) m_propCaption.SetBool(PropertyNames::kVisible, false);
        if (m_propColor.IsValid()) m_propColor.SetBool(PropertyNames::kVisible, false);
        if (m_propVisible.IsValid()) m_propVisible.SetBool(PropertyNames::kVisible, false);
        if (m_propEnabled.IsValid()) m_propEnabled.SetBool(PropertyNames::kVisible, false);
        m_propSync = false;
        return;
    }
    if (m_selIds.size() > 1) {
        float bx = 0, by = 0, bw = 0, bh = 0;
        selectionGlobalBBox(bx, by, bw, bh);
        m_propX.SetFloat(PropertyNames::kValue, bx);
        m_propY.SetFloat(PropertyNames::kValue, by);
        m_propW.SetFloat(PropertyNames::kValue, bw);
        m_propH.SetFloat(PropertyNames::kValue, bh);
        m_propX.SetBool(PropertyNames::kEnabled, false);   // 只读：批量移动经拖动/对齐
        m_propY.SetBool(PropertyNames::kEnabled, false);
        m_propW.SetBool(PropertyNames::kEnabled, false);
        m_propH.SetBool(PropertyNames::kEnabled, false);
        // caption：全部一致 → 显示；否则空（编辑写全部）
        std::string cap = readCaptionOf(m_selIds.front());
        for (size_t i = 1; i < m_selIds.size(); ++i)
            if (readCaptionOf(m_selIds[i]) != cap) { cap.clear(); break; }
        m_propCaption.SetString(PropertyNames::kTextContent, cap);
        // 颜色：全部一致 → 显示；否则缺省
        UIColor cc{0x4A, 0x90, 0xD9, 255};
        bool first = true;
        for (const auto& id : m_selIds) {
            const PlacedControl* pc = placedById(id);
            if (!pc || !pc->ctl.IsValid()) continue;
            const UIColor c = pc->ctl.GetColor(PropertyNames::kBackground);
            if (first) { cc = c; first = false; }
            else if (c.r != cc.r || c.g != cc.g || c.b != cc.b) { cc = UIColor{0x4A, 0x90, 0xD9, 255}; break; }
        }
        if (m_propColor.IsValid()) {
            char hex[8];
            std::snprintf(hex, sizeof(hex), "#%02X%02X%02X", cc.r, cc.g, cc.b);
            m_propColor.SetString(PropertyNames::kColor, hex);
            m_lastColorHex = hex;
        }
        // 可见/启用：全部为真 → 勾选（编辑写全部）
        bool allVis = true, allEn = true;
        for (const auto& id : m_selIds) {
            const PlacedControl* pc = placedById(id);
            if (!pc || !pc->ctl.IsValid()) continue;
            if (!pc->ctl.GetBool(PropertyNames::kVisible)) allVis = false;
            if (!pc->ctl.GetBool(PropertyNames::kEnabled)) allEn = false;
        }
        m_propVisible.SetBool(PropertyNames::kChecked, allVis);
        m_propEnabled.SetBool(PropertyNames::kChecked, allEn);
        m_propSync = false;
        return;
    }
    m_propX.SetBool(PropertyNames::kEnabled, true);   // 单选：恢复可编辑
    m_propY.SetBool(PropertyNames::kEnabled, true);
    m_propW.SetBool(PropertyNames::kEnabled, true);
    m_propH.SetBool(PropertyNames::kEnabled, true);
    const ControlModel* m = findModel(m_selectedId);
    const PlacedControl* pc = m ? placedById(m->props.id) : nullptr;
    m_propX.SetFloat(PropertyNames::kValue, m ? m->props.rect.x : 0);
    m_propY.SetFloat(PropertyNames::kValue, m ? m->props.rect.y : 0);
    m_propW.SetFloat(PropertyNames::kValue, m ? m->props.rect.w : 0);
    m_propH.SetFloat(PropertyNames::kValue, m ? m->props.rect.h : 0);
    // caption 回填：check-box/win-frame 的文本在内部 Label（经句柄直控读）
    m_propCaption.SetString(PropertyNames::kTextContent, readCaptionOf(m_selectedId));
    // 颜色回填：读控件背景色（normal 态），失败用缺省；SetString 走 ColorPicker
    // 的 hex 写入口（setColor），记录 hex 供回调 echo 抑制
    UIColor cc{0x4A, 0x90, 0xD9, 255};
    if (pc && pc->ctl.IsValid())
        cc = pc->ctl.GetColor(PropertyNames::kBackground);
    if (m_propColor.IsValid()) {
        char hex[8];
        std::snprintf(hex, sizeof(hex), "#%02X%02X%02X", cc.r, cc.g, cc.b);
        m_propColor.SetString(PropertyNames::kColor, hex);
        m_lastColorHex = hex;
    }
    // 可见/启用回填（读控件实际值；未选中清零）
    m_propVisible.SetBool(PropertyNames::kChecked, pc ? pc->ctl.GetBool(PropertyNames::kVisible) : false);
    m_propEnabled.SetBool(PropertyNames::kChecked, pc ? pc->ctl.GetBool(PropertyNames::kEnabled) : false);
    // 表达式占位：固定复选框禁用 + 混合态（与 dynamic 表达式行联动 ✗）
    if (m_propVisible.IsValid()) {
        const bool visExpr = pc && pc->model->props.extended.contains("visible") &&
                             pc->model->props.extended["visible"].is_string();
        m_propVisible.SetBool(PropertyNames::kTriState, visExpr ? 1 : 0);
        if (visExpr) m_propVisible.SetEnum(PropertyNames::kCheckState, PropertyNames::kCheckIndeterminate);
        m_propVisible.SetBool(PropertyNames::kEnabled, visExpr ? 0 : 1);
    }
    if (m_propEnabled.IsValid()) {
        const bool enExpr = pc && pc->model->props.extended.contains("enabled") &&
                            pc->model->props.extended["enabled"].is_string();
        m_propEnabled.SetBool(PropertyNames::kTriState, enExpr ? 1 : 0);
        if (enExpr) m_propEnabled.SetEnum(PropertyNames::kCheckState, PropertyNames::kCheckIndeterminate);
        m_propEnabled.SetBool(PropertyNames::kEnabled, enExpr ? 0 : 1);
    }
    m_propSync = false;
}

// 模型 rect → 视口控件 rect（逻辑直写，bench scale 负责渲染缩放；
// HandleControl 每帧按 target getDrawRect 绘制，自动跟随）。
void CanvasPane::applyModelRect(ControlModel* m) {
    if (!m) return;
    if (PlacedControl* pc = placedById(m->props.id))
        pc->ctl.SetRect(m->props.rect.x, m->props.rect.y, m->props.rect.w, m->props.rect.h);
    commitUndo("rect:" + m->props.id);   // F2.5：X/Y/W/H NUD（0.7s 合并）
}

void CanvasPane::SetPropertyControls(Control x, Control y, Control w, Control h,
                                     Control caption, Control color,
                                     Control visible, Control enabled) {
    m_propX = x; m_propY = y; m_propW = w; m_propH = h;
    m_propCaption = caption; m_propColor = color;
    m_propVisible = visible; m_propEnabled = enabled;
    visible.SetBool(PropertyNames::kTriState, false);    // bool 两态（引擎缺省三态循环）
    enabled.SetBool(PropertyNames::kTriState, false);
    // 可见/启用勾选（check-changed，intVal=CheckState）→ 被选控件标准属性直写
    m_propVisible.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e) {
        if (m_propSync) return;
        const bool v = e.GetCheckState() != 0;
        for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
            PlacedControl* pc = placedById(id);
            if (!pc || !pc->ctl.IsValid()) continue;
            pc->ctl.SetBool(PropertyNames::kVisible, v);
            pc->model->props.visible = v;   // 模型同步（保存数据源）
            pc->model->props.extended.erase("visible");   // 显式勾选覆盖 {{...}} 占位
        }
        if (auto it = m_rowPool.find("exprfixed:visible");
            it != m_rowPool.end() && it->second.IsValid())
            it->second.SetString(PropertyNames::kTextContent, v ? "true" : "false");
        commitUndo("b:visible");   // F2.5：可见性勾选
    });
    m_propEnabled.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e) {
        if (m_propSync) return;
        const bool v = e.GetCheckState() != 0;
        for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
            PlacedControl* pc = placedById(id);
            if (!pc || !pc->ctl.IsValid()) continue;
            pc->ctl.SetBool(PropertyNames::kEnabled, v);
            pc->model->props.extended["enabled"] = v;   // 模型同步（保存数据源）
        }
        if (auto it = m_rowPool.find("exprfixed:enabled");
            it != m_rowPool.end() && it->second.IsValid())
            it->second.SetString(PropertyNames::kTextContent, v ? "true" : "false");
        commitUndo("b:enabled");   // F2.5：启用勾选
    });
    // NUD 事件载荷为 Float（GetValueChanged）；lambda 按值捕获（不可悬空）
    auto bindRect = [this](Control nud, int which) {
        nud.SetCallback(PropertyNames::kEventValueChanged, [this, which](const Event& e) {
            if (m_propSync) return;
            const float v = e.GetValueChanged();
            if (m_benchSelected) {   // 画布：W/H 行 = 设计画布尺寸
                if (which == 2) SetCanvasSize(v, m_designH);
                else if (which == 3) SetCanvasSize(m_designW, v);
                return;
            }
            ControlModel* m = findModel(m_selectedId);
            if (!m) return;
            if (which == 0) m->props.rect.x = v;
            else if (which == 1) m->props.rect.y = v;
            else if (which == 2) m->props.rect.w = v;
            else m->props.rect.h = v;
            applyModelRect(m);
        });
    };
    bindRect(m_propX, 0);
    bindRect(m_propY, 1);
    bindRect(m_propW, 2);
    bindRect(m_propH, 3);
    m_propCaption.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
        if (m_propSync) return;
        if (m_selIds.empty()) return;
        const std::string v = e.GetTextChanged();
        // 动态区文本行同步（先行——不依赖控件写路径，防回环）
        if (m_captionEditor.IsValid()) {
            m_propSync = true;
            m_captionEditor.SetString(PropertyNames::kTextContent, v);
            m_propSync = false;
        }
        for (const auto& id : m_selIds)   // P2 多选：批量写全部选中
            applyCaptionTo(id, v);
    });
    // 颜色：ColorPicker 经 color-changed（onOK 确认触发，Binding Event
    // GetChangedColor 取 UIColor 载荷）
    m_propColor.SetCallback(PropertyNames::kEventColorChanged, [this](const Event& e) {
        const UIColor c = e.GetChangedColor();
        onColorPicked(c.r, c.g, c.b);
    });
}

// 用户确认颜色 → 写选中控件背景色（normal 态）+ 模型记录。
void CanvasPane::onColorPicked(unsigned char r, unsigned char g, unsigned char b) {
    if (m_selIds.empty()) return;
    const UIColor c{ r, g, b, 255 };
    char hex[8];
    std::snprintf(hex, sizeof(hex), "#%02X%02X%02X", r, g, b);
    m_lastColorHex = hex;
    for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
        ControlModel* m = findModel(id);
        PlacedControl* pc = placedById(id);
        if (!m || !pc || !pc->ctl.IsValid()) continue;
        pc->ctl.SetColor(PropertyNames::kBackground, c);
        m->props.extended["color"] = hex;
    }
}

// P2 多选共有属性：caption 读取（check-box/win-frame 的文本在内部 Label，经句柄直控读）。
std::string CanvasPane::readCaptionOf(const std::string& id) {
    const ControlModel* m = findModel(id);
    if (!m) return "";
    std::string capVal = m->props.extended.value("caption", "");
    const PlacedControl* pc = placedById(id);
    if (pc && pc->ctl.IsValid() && m_ui) {
        const std::string& tp = m->props.type;
        if (tp == "check-box" || tp == "win-frame") {
            void* h = pc->ctl.GetPtr(tp == "win-frame"
                ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel);
            if (h) capVal = m_viewport->FromHandle(h).GetString(PropertyNames::kCaption);
        }
    }
    return capVal;
}

// P2 多选共有属性：caption 写入（类型特例：check-box/win-frame 内部 Label 直控）。
void CanvasPane::applyCaptionTo(const std::string& id, const std::string& v) {
    ControlModel* m = findModel(id);
    if (!m) return;
    m->props.extended["caption"] = v;
    PlacedControl* pc = placedById(id);
    if (!pc || !pc->ctl.IsValid()) return;
    const std::string& tp = m->props.type;
    if ((tp == "check-box" || tp == "win-frame") && m_ui) {
        void* h = pc->ctl.GetPtr(tp == "win-frame"
            ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel);
        if (h) {
            m_viewport->FromHandle(h).SetString(PropertyNames::kCaption, v);
            commitUndo("t:caption");   // F2.5：caption 编辑（0.7s 合并）
            return;
        }
    }
    pc->ctl.SetString(PropertyNames::kCaption, v);
    commitUndo("t:caption");   // F2.5：caption 编辑（0.7s 合并）
}

// P2 多选：颜色槽写回单个目标——text/text-shadow 组经内部 caption/title Label 直控
// （类型分派；caption 直控结果存 model.extended，CheckBox recreate 后拖动结束恢复用）。
void CanvasPane::writeColorSlotTo(const std::string& id, const std::string& prop,
                                  const std::string& grpName, const UIColor& c) {
    if (m_propSync) return;   // 面板回填/行创建中的程序化取色不写模型、不入撤销
    ControlModel* m = findModel(id);
    PlacedControl* pc = placedById(id);
    if (!m || !pc || !pc->ctl.IsValid()) return;
    char hex8[12];
    std::snprintf(hex8, sizeof(hex8), "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
    // 引擎兼容颜色形态：extended["colors"][组][态]（与布局 JSON 1:1——保存/导出零转换）
    const std::string state = (prop.size() > grpName.size() && prop[grpName.size()] == '.')
        ? prop.substr(grpName.size() + 1) : "normal";
    m->props.extended["colors"][grpName][state] = hex8;
    if (grpName == "text" || grpName == "text-shadow") {
        const char* capKey = (m->props.type == "win-frame")
            ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel;
        void* capH = pc->ctl.GetPtr(capKey);
        if (capH) {
            // 宿主级同步：caption 重建按宿主状态色重着色（Button::rebuildCaption 用
            // m_textColor）——仅设内部 Label 会被重建覆盖（撤销/重开后文字变灰）
            pc->ctl.SetColor(prop.c_str(), c);
            m_viewport->FromHandle(capH).SetColor(prop.c_str(), c);
            commitUndo("c:" + grpName);   // F2.5：颜色编辑（同组 0.7s 合并——多选批量=一步）
            return;
        }
    }
    pc->ctl.SetColor(prop.c_str(), c);
    commitUndo("c:" + grpName);   // F2.5：颜色编辑（同组 0.7s 合并——多选批量=一步）
}

// P2 多选：string 行写回单个目标——check-box/win-frame 内部 Label 直控；
// 路径类记录 extended（引擎只写不读的显示兜底）。
void CanvasPane::writeStringPropTo(const std::string& id, const std::string& prop,
                                   const std::string& v) {
    ControlModel* m = findModel(id);
    PlacedControl* pc = placedById(id);
    if (!m || !pc || !pc->ctl.IsValid()) return;
    const std::string& tp = m->props.type;
    m->props.extended[prop] = v;   // 模型同步（保存数据源——全部字符串键）
    if (tp == "check-box" || tp == "win-frame") {
        void* h = pc->ctl.GetPtr(tp == "win-frame"
            ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel);
        if (h) {
            m_viewport->FromHandle(h).SetString(PropertyNames::kCaption, v);
            commitUndo("t:" + prop);   // F2.5：文本编辑（同键 0.7s 合并——多选批量=一步）
            return;
        }
    }
    pc->ctl.SetString(prop.c_str(), v);
    commitUndo("t:" + prop);   // F2.5：文本编辑（同键 0.7s 合并——多选批量=一步）
}

// 前向声明（定义在后面的结构化/事件区）
static std::vector<std::string> splitNonEmptyLines(const std::string& text);
static std::vector<std::string> splitUnescaped(const std::string& s, char sep);
static std::string fieldUnescape(const std::string& s, const char* special);
static bool parseFlatItemPath(const std::string& path, const char* prefix, int& idx);
static bool isFlatItemType(const std::string& type);

// 结构化：context-menu items 文本（一行一项：caption@shortcut；-- separator）+ 事件保留。
void CanvasPane::applyContextMenuItemsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& ln : lines) {
        if (ln == "--") { arr.push_back({ { "type", "separator" } }); continue; }
        const auto f = splitUnescaped(ln, '@');
        const std::string caption = fieldUnescape(f.empty() ? std::string() : f[0], "@");
        if (caption.empty()) continue;
        nlohmann::json it = { { "caption", caption } };
        if (f.size() > 1 && !f[1].empty()) it["shortcut"] = fieldUnescape(f[1], "@");
        arr.push_back(std::move(it));
    }
    const nlohmann::json oldItems = m.props.extended.value("items", nlohmann::json::array());
    if (oldItems.is_array()) {
        for (size_t i = 0; i < arr.size() && i < oldItems.size(); ++i) {
            if (arr[i].is_object() && oldItems[i].is_object() &&
                oldItems[i].contains("events") && oldItems[i]["events"].is_object())
                arr[i]["events"] = oldItems[i]["events"];
        }
    }
    m.props.extended["items"] = std::move(arr);
    syncContextMenuItems(m, oldItems);
    commitUndo("struct:" + m.props.id);
}

// ContextMenu 无 remove-item C ABI：items 变化时重建控件，保留 id/rect/样式/事件。
void CanvasPane::syncContextMenuItems(ControlModel& m, const nlohmann::json& oldItems) {
    (void)oldItems;
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !m_viewport || m_ctxMenuSyncing) return;
    // CR20261126001：ContextMenu 内部 MenuPanel 句柄不可达，条目槽画布直显待引擎
    // 补 C ABI；这里先清空旧缓存（如有），预览/导出不受影响。
    clearSlotGhosts(m.props.id);
    m_ctxMenuSyncing = true;
    // items 重建会销毁旧 ContextMenu；先以引擎当前外框回写模型，避免拖动后
    // 因模型尚未同步而把菜单重建回旧位置。
    if (pc->ctl.IsValid()) {
        const UIRect cur = pc->ctl.GetRect();
        if (cur.w > 0.0f && cur.h > 0.0f)
            m.props.rect = SRect{ cur.x, cur.y, cur.w, cur.h };
        pc->ctl.Destroy();
    }
    const auto r = m.props.rect;
    pc->ctl = m_viewport->CreateContextMenu(r.x, r.y, r.w, r.h);
    if (pc->ctl.IsValid()) {
        Control parent;
        float ox = 0, oy = 0;
        if (!pc->parentId.empty() && engineParentOf(pc->parentId, parent, ox, oy)) {
            parent.AddChild(pc->ctl);
            pc->ctl.SetRect(r.x, r.y, r.w, r.h);
        } else {
            m_viewport->Root().AddChild(pc->ctl);
        }
        m_viewport->SetControlId(pc->ctl, m.props.id);
        pc->ctl.SetBool("close-on-click-outside", 0);
        pc->ctl.SetBool("close-on-esc", 0);
        pc->ctl.SetBool(PropertyNames::kVisible, 1);
        // 应用除 items 外的属性；m_ctxMenuSyncing 阻止递归重建。
        applyModelToEngine(*pc);
        const auto& items = m.props.extended.value("items", nlohmann::json::array());
        if (items.is_array()) {
            for (size_t i = 0; i < items.size(); ++i) {
                if (!items[i].is_object()) continue;
                if (items[i].value("type", "") == "separator") {
                    m_viewport->ContextMenuAddSeparator(pc->ctl);
                    continue;
                }
                const std::string caption = items[i].value("caption", "");
                if (caption.empty()) continue;
                Control mi = m_viewport->ContextMenuAddItemEx(
                    pc->ctl, caption, items[i].value("shortcut", ""));
                if (!mi.IsValid()) continue;
                // CR20261126001：画布直显条目槽（借用语义；MenuPanel 内部句柄不可达，
                // 用 ContextMenuAddItemEx 返回的 MenuItem 句柄直接挂载）。
                if (items[i].contains("leadingGap") && items[i]["leadingGap"].is_number())
                    m_viewport->MenuItemSetLeadingGap(mi, items[i]["leadingGap"].get<float>());
                if (items[i].contains("leadingControl") &&
                    items[i]["leadingControl"].is_object()) {
                    Control ghost = createSlotGhost(items[i]["leadingControl"],
                                                    "ctx:" + std::to_string(i) + " leadingControl");
                    if (ghost.IsValid()) {
                        if (m_viewport->MenuItemSetLeadingControl(mi, &ghost)) {
                            SlotGhost g;
                            g.ctl = ghost;
                            g.host = mi;
                            g.matchKey = slotTargetMatchKey(
                                { "items", std::to_string(i) },
                                PropertyNames::kJsonLeadingControl, false, -1);
                            g.kind = SlotGhostKind::ContextItem;
                            m_slotGhosts[m.props.id].push_back(std::move(g));
                        } else {
                            ghost.Destroy();
                        }
                    }
                }
                if (items[i].contains("events") && items[i]["events"].is_object()) {
                    const std::string h = items[i]["events"].value("onClick", std::string());
                    if (!h.empty()) {
                        const std::string cid = m.props.id;
                        const std::string path = "ctx:" + std::to_string(i);
                        mi.SetCallback(PropertyNames::kEventClick, [cid, path, h](const Event&) {
                            std::printf("[Events] %s %s: %s\n", cid.c_str(), path.c_str(), h.c_str());
                        });
                    }
                }
            }
        }
    }
    m_ctxMenuSyncing = false;
    if (auto it = m_slotGhosts.find(m.props.id);
        it != m_slotGhosts.end() && !it->second.empty())
        std::printf("[Slots] canvas context ghosts: %s x%zu\n",
                    m.props.id.c_str(), it->second.size());
    // CR20261112002：引擎负责 MenuPanel → ContextMenu 外框同步；设计器只把
    // 最终外框尺寸回写模型，保留 x/y（不再用临时 MenuPanel 测量）。
    if (pc->ctl.IsValid()) {
        m_viewport->ContextMenuSyncSize(pc->ctl);
        const UIRect cur = pc->ctl.GetRect();
        if (cur.w > 0.0f && cur.h > 0.0f) {
            // CR20261113001：显式 setRect 后引擎保持 Absolute，visible=1 不再
            // 居中；只同步内容尺寸，x/y 由引擎保留，无需再次 SetRect 恢复。
            m.props.rect.w = cur.w;
            m.props.rect.h = cur.h;
            if (m_selectedId == m.props.id) fillPropertyPanel();
            updateSelOutlines();
        }
    }
    bindContextMenuTarget(m.props.id);
}

void CanvasPane::bindContextMenuTarget(const std::string& menuId) {
    PlacedControl* menu = placedById(menuId);
    if (!menu || !menu->ctl.IsValid()) return;
    auto it = m_contextMenuTargets.find(menuId);
    if (it == m_contextMenuTargets.end() || it->second.empty()) return;
    if (it->second == m_benchId) {
        Control root = m_viewport ? m_viewport->Root() : Control();
        if (root.IsValid()) root.SetPtr(PropertyNames::kPropContextMenu, menu->ctl.Handle());
        return;
    }
    PlacedControl* target = placedById(it->second);
    if (!target || !target->ctl.IsValid()) return;
    target->ctl.SetPtr(PropertyNames::kPropContextMenu, menu->ctl.Handle());
}

static UIColor hexToColor(const std::string& hex);   // 定义见后（拖动恢复段）

// 结构化：行式文本 → 非空行清单（\r 忽略）。
static std::vector<std::string> splitNonEmptyLines(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\r') continue;
        if (c == '\n') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

// 结构化：combo-box items 文本 → 模型（一行一项；跳过空行）+ 引擎同步
// （ClearItems + AddItem；引擎无 GetItem 读回——模型为数据源）。
void CanvasPane::applyComboItemsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> labels = splitNonEmptyLines(text);
    const nlohmann::json oldItems = m.props.extended.value("items", nlohmann::json::array());
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = 0; i < labels.size(); ++i) {
        const bool reuse = oldItems.is_array() && i < oldItems.size() && oldItems[i].is_object();
        nlohmann::json e = reuse ? oldItems[i] : nlohmann::json::object();
        e["label"] = labels[i];
        if (!e.contains("value") || !e["value"].is_string() || e["value"].get<std::string>().empty())
            e["value"] = labels[i];
        arr.push_back(std::move(e));
    }
    m.props.extended["items"] = std::move(arr);
    syncComboItems(m);
    commitUndo("struct:" + m.props.id);   // F2.5：combo items 编辑（0.7s 合并）
}

// 结构化：combo-box items 模型 → 引擎（ClearItems + AddItem；加载/打开路径复用）。
void CanvasPane::syncComboItems(ControlModel& m) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    m_viewport->ComboBoxClearItems(pc->ctl);
    const nlohmann::json items = m.props.extended.value("items", nlohmann::json::array());
    if (!items.is_array()) return;
    for (const auto& it : items) {
        std::string lab, val;
        if (it.is_object()) { lab = it.value("label", ""); val = it.value("value", lab); }
        else if (it.is_string()) lab = val = it.get<std::string>();
        if (!lab.empty()) m_viewport->ComboBoxAddItem(pc->ctl, lab, val);
    }
}

static std::vector<std::string> splitUnescaped(const std::string& s, char sep);   // 定义见后（行式读取段）
static std::string fieldUnescape(const std::string& s, const char* special);
static std::string fieldEscape(const std::string& s, const char* special);

// 统一结构化 item 属性（各行式编辑器共用）：
// 背景色 → 字体色 → 字号 → 字体名 → 阴影色 → 偏移x → 偏移y
// （严格按序、空字段跳过、尾部可省；类型不符=忽略该字段）
struct StructItemAttrs {
    std::string bg, tc, fontName, sc;   // '#RRGGBB[AA]' / 字体枚举 token
    std::string hoverBg;                // P0-64：显式悬停背景色（hb# 前缀；仅悬停态）
    int fontSize = 0;                   // 0 = 继承
    float ox = 1.0f, oy = 1.0f;
    float radius = 0.0f;                // P0-72①：菜单面板阴影半径（r# 前缀）
    bool hasRadius = false;             // 显式给出（含 0——r#0 = 去掉阴影，须往返保留）
    bool empty() const {
        return bg.empty() && tc.empty() && fontName.empty() && sc.empty() &&
               hoverBg.empty() && fontSize == 0 && !hasRadius;
    }
};
// 引擎当前支持的字体 token（FontName 枚举 6 项；schema 枚举的超集暂不支持）。
static bool isSupportedFontToken(const std::string& t) {
    static const char* const kFonts[] = {
        "asul-bold", "harmonyos-sans-sc-regular", "harmonyos-sans-sc-thin",
        "maplemono-nf-cn-regular", "muyao-softbrush", "quando-regular",
    };
    for (const char* f : kFonts)
        if (_stricmp(t.c_str(), f) == 0) return true;
    return false;
}

// f = 按 '@' 拆分的字段序列；off = 属性起始下标（文本字段之后）。
// 解析：'#色' 按序填 背景→字体色→阴影色（空字段=跳过色位，封顶阴影槽）；
// 数字按序填 字号→偏移x→偏移y；其余字符串=字体名——类型容忍（误置槽位自动归位）。
static StructItemAttrs parseStructAttrs(const std::vector<std::string>& f, size_t off) {
    StructItemAttrs a;
    int cpos = 0, num = 0;
    for (size_t i = off; i < f.size(); ++i) {
        const std::string& s = f[i];
        if (s.empty()) {
            if (cpos < 2) ++cpos;
            continue;
        }
        if (s.size() >= 9 && s[0] == 'h' && s[1] == 'b' && s[2] == '#') {
            a.hoverBg = s.substr(2);   // 键前缀：悬停背景色（P0-64）
            continue;
        }
        if (s.size() >= 3 && s[0] == 'r' && s[1] == '#') {
            try { a.radius = std::stof(s.substr(2)); } catch (...) { a.radius = 0.0f; }   // 菜单面板阴影半径（P0-72①）
            if (a.radius < 0.0f) a.radius = 0.0f;
            a.hasRadius = true;   // r#0 显式（去掉阴影）——往返保留
            continue;
        }
        if (s.size() >= 8 && s[1] == '#' && (s[0] == 'b' || s[0] == 't' || s[0] == 's')) {
            const std::string c = s.substr(1);   // 键前缀色（消歧义，免占位）：b#背景 t#字体色 s#阴影
            if (s[0] == 'b') a.bg = c;
            else if (s[0] == 't') a.tc = c;
            else a.sc = c;
            continue;
        }
        if (s.size() >= 7 && s[0] == '#') {
            if (cpos == 0) a.bg = s;
            else if (cpos == 1) a.tc = s;
            else if (cpos == 2) a.sc = s;
            if (cpos < 3) ++cpos;
        } else if (std::isdigit((unsigned char)s[0]) ||
                   ((s[0] == '-' || s[0] == '+') && s.size() > 1 &&
                    std::isdigit((unsigned char)s[1]))) {
            if (num == 0) {
                try { a.fontSize = std::stoi(s); } catch (...) { a.fontSize = 0; }
                if (a.fontSize < 0) a.fontSize = 0;
                ++num;
            } else if (num == 1) {
                try { a.ox = std::stof(s); } catch (...) { a.ox = 1.0f; }
                ++num;
            } else if (num == 2) {
                try { a.oy = std::stof(s); } catch (...) { a.oy = 1.0f; }
                ++num;
            }
        } else if (a.fontName.empty()) {
            a.fontName = s;
        }
    }
    return a;
}
// 输出 item 属性到行式文本：色位仅在需要保持后续槽位时输出空占位；
// 阴影存在而字号未设 → 输出 "0" 占位（继承字号，保证偏移归位）。
static void appendStructAttrs(std::string& seg, const StructItemAttrs& a) {
    const bool hasSc = !a.sc.empty();
    std::vector<std::string> f;
    if (!a.bg.empty()) f.push_back(a.bg);
    else if (!a.tc.empty() || hasSc) f.push_back("");      // 占位：保持字体色槽位
    if (!a.tc.empty()) f.push_back(a.tc);
    else if (hasSc) f.push_back("");                      // 占位：保持阴影色槽位
    if (a.fontSize > 0) f.push_back(std::to_string(a.fontSize));
    else if (hasSc) f.push_back("0");                     // 占位：保持偏移数字槽位
    if (!a.fontName.empty()) f.push_back(a.fontName);
    if (hasSc) {
        f.push_back(a.sc);
        f.push_back(std::to_string((int)a.ox));
        f.push_back(std::to_string((int)a.oy));
    }
    for (const auto& v : f) { seg += "@"; seg += v; }
    if (!a.hoverBg.empty()) { seg += "@hb#"; seg += a.hoverBg; }   // 键前缀：悬停背景色
    if (a.hasRadius) {                                            // 键前缀：菜单面板阴影半径（P0-72①；0=显式去掉）
        seg += "@r#";
        seg += std::to_string((int)a.radius);
    }
}

// 结构化：status-bar items 文本 → 模型（一行一段"文本@属性..."；统一属性序）
// + 引擎同步（按模型旧 id 移除 + 重新添加 + P0-55 段色 + P0-58 段级字号/阴影
// + P0-63⑤ 段级字体名）。
void CanvasPane::applyStatusBarItemsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    struct Seg { std::string text; StructItemAttrs a; };
    std::vector<Seg> segs;
    for (const auto& ln : lines) {
        const std::vector<std::string> p = splitUnescaped(ln, '@');
        Seg s;
        s.text = fieldUnescape(p.empty() ? std::string() : p[0], "@");
        s.a = parseStructAttrs(p, 1);
        segs.push_back(std::move(s));
    }
    const nlohmann::json oldItems = m.props.extended.value("items", nlohmann::json::array());
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = 0; i < segs.size(); ++i) {
        const StructItemAttrs& a = segs[i].a;
        const bool reuse = oldItems.is_array() && i < oldItems.size() && oldItems[i].is_object();
        nlohmann::json e = reuse ? oldItems[i] : nlohmann::json::object();
        if (!e.contains("id") || !e["id"].is_string() || e["id"].get<std::string>().empty())
            e["id"] = "stb_" + std::to_string(i);
        e["text"] = segs[i].text;
        for (const char* k : { "background-color", "hover-background-color", "text-color",
                               "font-size", "font-name", "text-shadow",
                               "text-shadow-offset-x", "text-shadow-offset-y" })
            e.erase(k);
        if (!a.bg.empty()) e["background-color"] = a.bg;
        if (!a.hoverBg.empty()) e["hover-background-color"] = a.hoverBg;
        if (!a.tc.empty()) e["text-color"] = a.tc;
        if (a.fontSize > 0) e["font-size"] = a.fontSize;
        if (!a.fontName.empty()) e["font-name"] = a.fontName;
        if (!a.sc.empty()) {
            e["text-shadow"] = a.sc;
            e["text-shadow-offset-x"] = a.ox;
            e["text-shadow-offset-y"] = a.oy;
        }
        arr.push_back(std::move(e));
    }
    // 保留同下标段的 events（文本编辑不改段数时稳定；删除/重排按新下标重建）。
    if (oldItems.is_array()) {
        for (size_t i = 0; i < arr.size() && i < oldItems.size(); ++i) {
            if (!arr[i].is_object() || !oldItems[i].is_object()) continue;
            if (oldItems[i].contains("events") && oldItems[i]["events"].is_object())
                arr[i]["events"] = oldItems[i]["events"];
        }
    }
    m.props.extended["items"] = std::move(arr);
    syncStatusBarItems(m, oldItems);
    commitUndo("struct:" + m.props.id);   // F2.5：status-bar items 编辑（0.7s 合并）   // 按旧 id 移除（缩短列表不留残段）+ 重建
}

// 结构化：status-bar items 模型 → 引擎（按 oldItems 旧 id 移除 + 重新添加 + 段色/字号/
// 字体/阴影；加载/打开路径 oldItems 传空）。
void CanvasPane::syncStatusBarItems(ControlModel& m, const nlohmann::json& oldItems) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    clearSlotGhosts(m.props.id);   // 画布直显：旧段槽随段移除/替换
    if (oldItems.is_array())
        for (const auto& it : oldItems)
            if (it.is_object() && it.contains("id"))
                m_viewport->StatusBarRemoveItem(pc->ctl, it.value("id", ""));
    const nlohmann::json items = m.props.extended.value("items", nlohmann::json::array());
    if (!items.is_array()) return;
    for (const auto& it : items) {
        if (!it.is_object()) continue;
        const std::string id = it.value("id", "");
        if (id.empty()) continue;
        m_viewport->StatusBarAddItem(pc->ctl, id, it.value("text", ""), false);
        const std::string tc = it.value("text-color", "");
        if (!tc.empty()) m_viewport->StatusBarSetItemTextColor(pc->ctl, id, hexToColor(tc), nullptr);
        const std::string bg = it.value("background-color", "");
        if (!bg.empty()) m_viewport->StatusBarSetItemBackgroundColor(pc->ctl, id, hexToColor(bg));
        const int fs = it.value("font-size", 0);
        if (fs > 0) m_viewport->StatusBarSetItemFontSize(pc->ctl, id, (float)fs);
        const std::string fn = it.value("font-name", "");
        if (!fn.empty() && isSupportedFontToken(fn))
            m_viewport->StatusBarSetItemFontName(pc->ctl, id, fn);
        const std::string sc = it.value("text-shadow", "");
        if (!sc.empty())
            m_viewport->StatusBarSetItemTextShadow(pc->ctl, id, hexToColor(sc),
                it.value("text-shadow-offset-x", 1.0f), it.value("text-shadow-offset-y", 1.0f));
        const std::string hbg = it.value("hover-background-color", "");
        if (!hbg.empty())
            m_viewport->StatusBarSetItemHoverBackgroundColor(pc->ctl, id, hexToColor(hbg));
    }
    // 设计期 item 点击打点：StatusBar 只有控件级 status-item-click（int 段索引），
    // 按当前模型 items 查 action；导出/预览由 LayoutParser events.onClick 接管。
    const std::string cid = m.props.id;
    pc->ctl.SetCallback(PropertyNames::kEventStatusItemClick, [this, cid](const Event& e) {
        const ControlModel* mm = findModel(cid);
        if (!mm) return;
        const auto& arr = mm->props.extended.value("items", nlohmann::json::array());
        const int i = e.GetIntVal();
        if (!arr.is_array() || i < 0 || i >= (int)arr.size() || !arr[(size_t)i].is_object()) return;
        const std::string h = arr[(size_t)i].contains("events") && arr[(size_t)i]["events"].is_object()
            ? arr[(size_t)i]["events"].value("onClick", std::string()) : std::string();
        if (!h.empty()) std::printf("[Events] %s status:%d: %s\n", cid.c_str(), i, h.c_str());
    });
    syncSlotGhosts(m);   // 画布直显：段 leadingControl
}

static UIColor hexToColor(const std::string& hex);   // 定义见后（拖动恢复段）

// 结构化：list-view columns 文本 → 模型（一行一列"标题@宽度@属性..."；宽度缺省 100；
// 统一属性序）+ 引擎同步（按旧数量从尾移除 + 逐列添加 + 表头样式/背景/阴影/字体）
// + 行重放（列变更清空行单元格）。
void CanvasPane::applyListColumnsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    struct Col { std::string title; float width = 100.0f; StructItemAttrs a; };
    std::vector<Col> cols;
    for (const auto& ln : lines) {
        const std::vector<std::string> f = splitUnescaped(ln, '@');
        Col c;
        c.title = fieldUnescape(f.empty() ? std::string() : f[0], "@");
        if (f.size() > 1 && !f[1].empty()) {
            try { c.width = std::stof(f[1]); } catch (...) { c.width = 100.0f; }
        }
        if (c.width < 20.0f) c.width = 20.0f;
        c.a = parseStructAttrs(f, 2);
        cols.push_back(std::move(c));
    }
    const nlohmann::json oldCols = m.props.extended.value("columns", nlohmann::json::array());
    const int oldColCount = oldCols.is_array() ? (int)oldCols.size() : 0;
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = 0; i < cols.size(); ++i) {
        const Col& c = cols[i];
        const bool reuse = oldCols.is_array() && i < oldCols.size() && oldCols[i].is_object();
        nlohmann::json e = reuse ? oldCols[i] : nlohmann::json::object();
        e["title"] = c.title;
        e["width"] = c.width;
        for (const char* k : { "header-background", "header-color", "header-size",
                               "header-font-name", "header-shadow",
                               "header-shadow-offset-x", "header-shadow-offset-y" })
            e.erase(k);
        if (!c.a.bg.empty()) e["header-background"] = c.a.bg;
        if (!c.a.tc.empty()) e["header-color"] = c.a.tc;
        if (c.a.fontSize > 0) e["header-size"] = c.a.fontSize;
        if (!c.a.fontName.empty()) e["header-font-name"] = c.a.fontName;
        if (!c.a.sc.empty()) {
            e["header-shadow"] = c.a.sc;
            e["header-shadow-offset-x"] = c.a.ox;
            e["header-shadow-offset-y"] = c.a.oy;
        }
        arr.push_back(std::move(e));
    }
    m.props.extended["columns"] = std::move(arr);
    syncListColumns(m, oldColCount);
    commitUndo("struct:" + m.props.id);   // F2.5：columns 编辑（0.7s 合并）   // 按引擎旧列数移除（缩短列表不留残列）+ 重建
}

// 结构化：list-view columns 模型 → 引擎（按 engineColCount 旧列数从尾移除 + 逐列添加 +
// 表头全样式 + 行重放；加载/打开路径 engineColCount=0）。
void CanvasPane::syncListColumns(ControlModel& m, int engineColCount) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    for (int i = engineColCount - 1; i >= 0; --i) m_viewport->ListViewRemoveColumn(pc->ctl, i);
    const nlohmann::json cols = m.props.extended.value("columns", nlohmann::json::array());
    if (cols.is_array()) {
        for (size_t i = 0; i < cols.size(); ++i) {
            const auto& c = cols[i];
            if (!c.is_object()) continue;
            m_viewport->ListViewAddColumn(pc->ctl, c.value("title", ""), c.value("width", 100.0f));
            const std::string hc = c.value("header-color", "");
            const int hs = c.value("header-size", 0);
            if (!hc.empty() || hs > 0) {
                const UIColor h = hc.empty() ? UIColor{235, 235, 235, 255} : hexToColor(hc);
                m_viewport->ListViewSetColumnHeaderStyle(pc->ctl, (int)i, h, hs);
            }
            const std::string hb = c.value("header-background", "");
            if (!hb.empty())
                m_viewport->ListViewSetColumnHeaderBackground(pc->ctl, (int)i, hexToColor(hb));
            const std::string hsh = c.value("header-shadow", "");
            if (!hsh.empty())
                m_viewport->ListViewSetColumnHeaderShadow(pc->ctl, (int)i, hexToColor(hsh),
                    c.value("header-shadow-offset-x", 1.0f), c.value("header-shadow-offset-y", 1.0f));
            const std::string hfn = c.value("header-font-name", "");
            if (!hfn.empty() && isSupportedFontToken(hfn))
                m_viewport->ListViewSetColumnHeaderFontName(pc->ctl, (int)i, hfn);
        }
    }
    // 引擎列变更会清空既有行单元格（insertColumn 插空串）——按模型重放行内容/样式
    const nlohmann::json rows = m.props.extended.value("rows", nlohmann::json::array());
    syncListRows(m, rows.is_array() ? (int)rows.size() : 0);
}

static std::vector<std::string> splitUnescaped(const std::string& s, char sep);   // 定义见后（行式读取段）
static std::string fieldUnescape(const std::string& s, const char* special);

// 结构化：list-view rows 文本 → 模型（一行一记录，单元格 | 分隔；单元格"内容@属性..."，
// 统一属性序；单元格字体名引擎暂不支持——模型保留）+ 引擎重放。
void CanvasPane::applyListRowsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    const nlohmann::json old = m.props.extended.value("rows", nlohmann::json::array());
    nlohmann::json arr = nlohmann::json::array();
    std::set<std::string> usedRowIds;
    if (old.is_array())
        for (const auto& r : old)
            if (r.is_object() && r.contains("id") && r["id"].is_string() &&
                !r["id"].get<std::string>().empty())
                usedRowIds.insert(r["id"].get<std::string>());
    for (size_t i = 0; i < lines.size(); ++i) {
        nlohmann::json cells = nlohmann::json::array();
        for (const auto& seg : splitUnescaped(lines[i], '|')) {
            const std::vector<std::string> p = splitUnescaped(seg, '@');
            const std::string t = fieldUnescape(p.empty() ? std::string() : p[0], "|@");
            const StructItemAttrs a = parseStructAttrs(p, 1);
            if (a.empty()) {
                cells.push_back(t);
            } else {
                nlohmann::json e = { {"text", t} };
                if (!a.bg.empty()) e["background-color"] = a.bg;
                if (!a.hoverBg.empty()) e["hover-background-color"] = a.hoverBg;   // P0-64③
                if (!a.tc.empty()) e["text-color"] = a.tc;
                if (a.fontSize > 0) e["font-size"] = a.fontSize;
                if (!a.fontName.empty()) e["font-name"] = a.fontName;
                if (!a.sc.empty()) {
                    e["text-shadow"] = a.sc;
                    e["text-shadow-offset-x"] = a.ox;
                    e["text-shadow-offset-y"] = a.oy;
                }
                cells.push_back(std::move(e));
            }
        }
        const bool reuse = old.is_array() && i < old.size() && old[i].is_object();
        nlohmann::json row = reuse ? old[i] : nlohmann::json::object();
        if (!row.contains("id") || !row["id"].is_string() || row["id"].get<std::string>().empty()) {
            // 新行统一 r<0-based 下标>；旧 id 原样保留
            const std::string base = "r" + std::to_string(i);
            std::string id = base;
            int suffix = 2;
            while (usedRowIds.count(id)) id = base + "_" + std::to_string(suffix++);
            row["id"] = id;
        }
        usedRowIds.insert(row["id"].get<std::string>());
        row["cells"] = std::move(cells);   // leadingControl/cellControls 等槽字段保留
        arr.push_back(std::move(row));
    }
    const int oldCount = old.is_array() ? (int)old.size() : 0;
    m.props.extended["rows"] = std::move(arr);
    syncListRows(m, oldCount);
    commitUndo("struct:" + m.props.id);   // F2.5：rows 编辑（0.7s 合并）
}

// 结构化：list-view rows 模型 → 引擎重放（RemoveRow 从尾 + AddRow + 单元格样式/字体；
// 列变更会清空引擎行单元格——applyListColumnsText 后亦调用本函数重放）。
void CanvasPane::syncListRows(ControlModel& m, int engineRowCount) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    clearSlotGhosts(m.props.id);   // 画布直显：旧行/列/cell 槽随行重建
    const nlohmann::json rows = m.props.extended.value("rows", nlohmann::json::array());
    if (!rows.is_array()) return;
    for (int i = engineRowCount - 1; i >= 0; --i) m_viewport->ListViewRemoveRow(pc->ctl, i);
    for (const auto& r : rows) {
        if (!r.is_object()) continue;
        std::vector<std::string> texts;
        const auto& cells = r.value("cells", nlohmann::json::array());
        if (cells.is_array())
            for (const auto& c : cells)
                texts.push_back(c.is_string() ? c.get<std::string>()
                                              : (c.is_object() ? c.value("text", "") : std::string()));
        m_viewport->ListViewAddRow(pc->ctl, r.value("id", ""), texts);
    }
    for (int ri = 0; ri < (int)rows.size(); ++ri) {
        const auto& r = rows[(size_t)ri];
        if (!r.is_object()) continue;
        const auto& cells = r.value("cells", nlohmann::json::array());
        if (!cells.is_array()) continue;
        for (int ci = 0; ci < (int)cells.size(); ++ci) {
            const auto& c = cells[(size_t)ci];
            if (!c.is_object()) continue;
            const std::string bg = c.value("background-color", "");
            const std::string tc = c.value("text-color", "");
            const std::string sc = c.value("text-shadow", "");
            const int fs = c.value("font-size", 0);
            if (!bg.empty() || fs > 0)   // 仅字号 → 背景透明占位（alpha 0 不绘制）
                m_viewport->ListViewSetCellStyle(pc->ctl, ri, ci,
                    bg.empty() ? UIColor{0, 0, 0, 0} : hexToColor(bg), fs);
            const std::string fname = c.value("font-name", "");
            if (!fname.empty() && isSupportedFontToken(fname))
                m_viewport->ListViewSetCellFontName(pc->ctl, ri, ci, fname);
            const std::string hbg = c.value("hover-background-color", "");
            if (!hbg.empty())   // P0-64③：单元格显式悬停背景（可无常态背景——P0-65① hasBg 门槛）
                m_viewport->ListViewSetCellHoverBackgroundColor(pc->ctl, ri, ci, hexToColor(hbg));
            if (!tc.empty()) m_viewport->ListViewSetCellTextColor(pc->ctl, ri, ci, hexToColor(tc));
            if (!sc.empty())
                m_viewport->ListViewSetCellShadow(pc->ctl, ri, ci, hexToColor(sc),
                    c.value("text-shadow-offset-x", 1.0f), c.value("text-shadow-offset-y", 1.0f));
        }
    }
    syncSlotGhosts(m);   // 画布直显：列/行 leadingControl + cellControls
}

static std::string treeLabelEscape(const std::string& s);     // 定义见后（行式读取段）
static std::string treeLabelUnescape(const std::string& s);
static std::vector<std::string> splitUnescaped(const std::string& s, char sep);
static std::string fieldUnescape(const std::string& s, const char* special);

// 结构化：tree-view items 文本 → 模型（层级 = 行首 '>' 数量，1 个/层；行首空格保留为
// 标签内容；"标签@属性..."统一属性序；标签首 '>'、'@'、'\' 经转义；空行忽略）
// + 引擎同步（ClearItems + AddNode 重建；id 自动生成 tn_i；父索引恒小于子——父先建）。
void CanvasPane::applyTreeItemsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    // 旧节点先序副本：同节点数时按位置保留 leadingControl/editorControl/expanded/userData 等
    std::vector<nlohmann::json> oldFlat;
    {
        std::function<void(const nlohmann::json&)> flatten = [&](const nlohmann::json& arr) {
            if (!arr.is_array()) return;
            for (const auto& it : arr) {
                if (!it.is_object()) continue;
                oldFlat.push_back(it);
                if (it.contains("children")) flatten(it["children"]);
            }
        };
        flatten(m.props.extended.value("items", nlohmann::json::array()));
    }
    struct Node {
        std::string id; std::string label; int parent = -1;
        StructItemAttrs a;
    };
    std::vector<Node> nodes;
    std::vector<std::pair<int, int>> stack;   // (depth, node index)
    for (const auto& ln : lines) {
        size_t mark = 0;
        while (mark < ln.size() && ln[mark] == '>') ++mark;   // 层级标记（转义 '\>' 不计）
        const int depth = (int)mark;
        while (!stack.empty() && stack.back().first >= depth) stack.pop_back();
        const std::vector<std::string> f = splitUnescaped(ln.substr(mark), '@');
        Node n;
        n.id = "tn_" + std::to_string(nodes.size() + 1);
        n.label = treeLabelUnescape(f.empty() ? std::string() : f[0]);   // 行首空格保留；转义还原
        n.a = parseStructAttrs(f, 1);
        n.parent = stack.empty() ? -1 : stack.back().second;
        nodes.push_back(std::move(n));
        stack.push_back({ depth, (int)nodes.size() - 1 });
    }
    // 模型：嵌套 JSON（反向挂接——子先入父）；同节点数按先序保留未知/槽字段
    std::vector<nlohmann::json> jn(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const StructItemAttrs& a = nodes[i].a;
        const bool reuse = oldFlat.size() == nodes.size() && i < oldFlat.size();
        nlohmann::json node = reuse ? oldFlat[i] : nlohmann::json::object();
        if (reuse && node.contains("id") && node["id"].is_string() &&
            !node["id"].get<std::string>().empty())
            nodes[i].id = node["id"].get<std::string>();
        node["id"] = nodes[i].id;
        node["label"] = nodes[i].label;
        node.erase("children");
        for (const char* k : { "background-color", "hover-background-color", "text-color",
                               "font-size", "font-name", "text-shadow",
                               "text-shadow-offset-x", "text-shadow-offset-y" })
            node.erase(k);
        if (!a.bg.empty()) node["background-color"] = a.bg;
        if (!a.hoverBg.empty()) node["hover-background-color"] = a.hoverBg;   // P0-64③
        if (!a.tc.empty()) node["text-color"] = a.tc;
        if (a.fontSize > 0) node["font-size"] = a.fontSize;
        if (!a.fontName.empty()) node["font-name"] = a.fontName;
        if (!a.sc.empty()) {
            node["text-shadow"] = a.sc;
            node["text-shadow-offset-x"] = a.ox;
            node["text-shadow-offset-y"] = a.oy;
        }
        jn[i] = std::move(node);
    }
    for (int i = (int)nodes.size() - 1; i >= 0; --i) {
        if (nodes[i].parent < 0) continue;
        auto& ch = jn[(size_t)nodes[i].parent]["children"];
        if (ch.is_null()) ch = nlohmann::json::array();
        ch.insert(ch.begin(), jn[i]);   // 反序遍历（子先于父完成）+ 头插 = 兄弟顺序与输入一致
    }
    nlohmann::json roots = nlohmann::json::array();
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].parent < 0) roots.push_back(jn[i]);
    m.props.extended["items"] = std::move(roots);
    syncTreeItems(m);
    commitUndo("struct:" + m.props.id);   // F2.5：tree items 编辑（0.7s 合并）
}

// 结构化：tree-view items 模型 → 引擎（ClearItems + 先序 AddNode + 节点样式/字体；
// 加载/打开路径复用）。
void CanvasPane::syncTreeItems(ControlModel& m) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    clearSlotGhosts(m.props.id);   // 画布直显：旧节点槽随 ClearItems 销毁
    const nlohmann::json items = m.props.extended.value("items", nlohmann::json::array());
    if (!items.is_array()) return;
    m_viewport->TreeViewClearItems(pc->ctl);
    std::function<void(const nlohmann::json&, const std::string&)> walk =
        [&](const nlohmann::json& arr, const std::string& pid) {
        if (!arr.is_array()) return;
        for (const auto& it : arr) {
            if (!it.is_object()) continue;
            const std::string id = it.value("id", "");
            if (id.empty()) continue;
            m_viewport->TreeViewAddNode(pc->ctl, pid, id, it.value("label", ""), true);
            const std::string tc = it.value("text-color", "");
            if (!tc.empty()) m_viewport->TreeViewSetNodeTextColor(pc->ctl, id, hexToColor(tc), nullptr);
            const std::string bg = it.value("background-color", "");
            if (!bg.empty()) m_viewport->TreeViewSetNodeBackgroundColor(pc->ctl, id, hexToColor(bg));
            const std::string hbg = it.value("hover-background-color", "");
            if (!hbg.empty())
                m_viewport->TreeViewSetNodeHoverBackgroundColor(pc->ctl, id, hexToColor(hbg));
            const std::string sc = it.value("text-shadow", "");
            if (!sc.empty())
                m_viewport->TreeViewSetNodeShadow(pc->ctl, id, hexToColor(sc),
                    it.value("text-shadow-offset-x", 1.0f), it.value("text-shadow-offset-y", 1.0f));
            // 逐节点字体：名称走专用 API（size<=0 继承）；仅字号走通用链
            const int fs = it.value("font-size", 0);
            const std::string fn = it.value("font-name", "");
            const bool wantFont = !fn.empty() && isSupportedFontToken(fn);
            if (wantFont) {
                m_viewport->TreeViewSetNodeFont(pc->ctl, id, fn, fs);
            } else if (fs > 0) {
                pc->ctl.SetString(PropertyNames::kTreeItemId, id);
                pc->ctl.SetInt(PropertyNames::kTreeItemFontSize, fs);
            }
            if (it.contains("children")) walk(it["children"], id);
        }
    };
    walk(items, "");
    syncSlotGhosts(m);   // 画布直显：节点 leadingControl / editorControl
}

// 放置/记账用：解析目标容器在模型中的实际父 id（TabControl → 当前页 Panel id；
// 其余容器=自身）。序列化按 parentId 组树——TabControl 记账必须落到页 Panel。
// id 是否 Tab 页 Panel（页几何由 TabControl 引擎侧管理——禁手柄/禁拖动/禁反向同步）
bool CanvasPane::isTabPage(const std::string& id) {
    PlacedControl* pgp = placedById(id);
    PlacedControl* par = (pgp && !pgp->parentId.empty()) ? placedById(pgp->parentId) : nullptr;
    return par && par->model->props.type == "tab-control";
}

bool CanvasPane::isSelectedTabPage() {
    return isTabPage(m_selectedId);
}

// 页序调整（用户需求：拖动页签排序的内核）。引擎仅支持追加——以"池保活"往返实现
// 任意位置插入：摘除 [lo..end)（TabRemovePage 句柄保活）→ 按新序 TabAddPage+TabSetPage
// 重挂；模型 arr 同步重排 + 树标签重排号 + 当前页跟随。
bool CanvasPane::moveTabPage(const std::string& tabsId, int from, int to) {
    ControlModel* m = findModel(tabsId);
    PlacedControl* pc = placedById(tabsId);
    if (!m || !pc || !pc->ctl.IsValid() || !m_viewport) return false;
    if (!m->props.extended.contains("tabs") || !m->props.extended["tabs"].is_array()) return false;
    nlohmann::json& arr = m->props.extended["tabs"];
    const int n = (int)arr.size();
    if (from < 0 || to < 0 || from >= n || to >= n || from == to) return false;
    const int curIdx = pc->ctl.GetInt(PropertyNames::kTabCurrentIndex);
    const std::string curPageId = (curIdx >= 0 && curIdx < n)
        ? arr[(size_t)curIdx].value("page-id", std::string()) : std::string();
    // 引擎迁移（P0-91③：内部 erase+insert——页 shared_ptr 原样、不经池）
    if (!m_viewport->TabMovePage(pc->ctl, from, to)) return false;
    // 模型 arr 同序重排 + 树标签重排号 + 当前页跟随（按 id 重定位）
    nlohmann::json moved = arr[(size_t)from];
    arr.erase(arr.begin() + from);
    arr.insert(arr.begin() + to, moved);
    for (int i = 0; i < n; ++i) {
        const std::string pid = arr[(size_t)i].value("page-id", "");
        const std::string title = arr[(size_t)i].value("title", "");
        syncTreeRename(pid, u8"页 " + std::to_string(i + 1) + u8"·" + title);
        if (!curPageId.empty() && pid == curPageId)
            pc->ctl.SetInt(PropertyNames::kTabCurrentIndex, i);
    }
    commitUndo("struct:" + tabsId);
    return true;
}

// P0-91①：页签项命中（TabGetItemRect；Tab 局部逻辑坐标 → 画布坐标）。
// clampToNearest=true（拖放目标位）：未命中按最近项中心就近钳位（全在右侧 → 0）；
// false（点击判定）：未命中返回 -1（空白页签——不得钳位误判为项）。
int CanvasPane::tabItemIndexAt(const std::string& tabId, float cx, float cy, bool clampToNearest) {
    PlacedControl* pc = placedById(tabId);
    if (!pc || !pc->ctl.IsValid() || !m_viewport) return -1;
    const nlohmann::json tabs = pc->model->props.extended.value("tabs", nlohmann::json::array());
    const int n = tabs.is_array() ? (int)tabs.size() : 0;
    if (n <= 0) return -1;
    float tx0 = 0, ty0 = 0;
    globalOriginOf(*pc, tx0, ty0);
    int before = -1;
    for (int i = 0; i < n; ++i) {
        UIRect r{};
        if (!m_viewport->TabGetItemRect(pc->ctl, i, r)) continue;
        const float gx = tx0 + r.x, gy = ty0 + r.y;
        if (cx >= gx && cx < gx + r.w && cy >= gy && cy < gy + r.h) return i;
        if (clampToNearest && gx + r.w * 0.5f < cx) before = i;
    }
    if (!clampToNearest) return -1;
    return before >= 0 ? before : 0;
}

// P0-90：Tab 页签配色写入（tab-* 单色键直通；extended 字符串持久化，与导出/导入同形）
void CanvasPane::writeTabColorTo(const std::string& id, const std::string& key, const UIColor& c) {
    ControlModel* m = findModel(id);
    PlacedControl* pc = placedById(id);
    if (!m || !pc || !pc->ctl.IsValid()) return;
    char hex8[12];
    std::snprintf(hex8, sizeof(hex8), "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
    m->props.extended[key] = hex8;
    pc->ctl.SetColor(key.c_str(), c);
    commitUndo("c:" + key);
}

// 树选中页 Panel（父为 TabControl）→ 同步切换当前页：所见即所编/所放（用户反馈）
void CanvasPane::syncTabCurrentToPage(const std::string& pageId) {
    const PlacedControl* pc = placedById(pageId);
    PlacedControl* par = pc ? placedById(pc->parentId) : nullptr;
    if (!par || par->model->props.type != "tab-control" || !par->ctl.IsValid()) return;
    const nlohmann::json tabs = par->model->props.extended.value("tabs", nlohmann::json::array());
    if (!tabs.is_array()) return;
    for (size_t i = 0; i < tabs.size(); ++i)
        if (tabs[i].value("page-id", "") == pageId) {
            par->ctl.SetInt(PropertyNames::kTabCurrentIndex, (int)i);
            return;
        }
}

std::string CanvasPane::resolvedParentIdOf(const std::string& targetId) {
    const PlacedControl* pc = placedById(targetId);
    if (!pc || pc->model->props.type != "tab-control") return targetId;
    const int cur = pc->ctl.IsValid() ? pc->ctl.GetInt(PropertyNames::kTabCurrentIndex) : -1;
    const nlohmann::json tabs = pc->model->props.extended.value("tabs", nlohmann::json::array());
    if (!tabs.is_array() || cur < 0 || cur >= (int)tabs.size()) return targetId;
    const std::string pageId = tabs[(size_t)cur].value("page-id", "");
    return pageId.empty() ? targetId : pageId;
}

// 销毁放置控件子树（含后代）：引擎控件销毁 + 模型条目移除 + 树节点移除（无选择语义；
// 页 Panel 移除/清空等内部流程用）。选中项落在子树内 → 取消选中。
void CanvasPane::removePlacedSubtree(const std::string& rootId) {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    std::vector<std::string> toRemove;
    std::function<void(const std::string&)> collect = [&](const std::string& pid) {
        if (std::find(toRemove.begin(), toRemove.end(), pid) != toRemove.end()) return;
        toRemove.push_back(pid);
        for (auto& it : m_items)
            if (it.parentId == pid) collect(it.model->props.id);
    };
    collect(rootId);
    const bool selHit = std::find(toRemove.begin(), toRemove.end(), m_selectedId) != toRemove.end();
    // 画布直显槽：宿主销毁前先解绑（借用语义）
    for (const auto& id : toRemove) clearSlotGhosts(id);
    for (auto rit = toRemove.rbegin(); rit != toRemove.rend(); ++rit) {
        if (PlacedControl* pc = placedById(*rit))
            if (pc->ctl.IsValid()) pc->ctl.Destroy();
        for (auto it = m_items.begin(); it != m_items.end(); ++it)
            if (it->model->props.id == *rit) { m_items.erase(it); break; }
        m_ghostFallback.erase(*rit);   // C4：随实例面板销毁（勿再 Destroy ✗）
        m_ghostSig.erase(*rit);
        syncTreeRemove(*rit);
    }
    for (auto it = m_contextMenuTargets.begin(); it != m_contextMenuTargets.end();) {
        if (std::find(toRemove.begin(), toRemove.end(), it->first) != toRemove.end() ||
            std::find(toRemove.begin(), toRemove.end(), it->second) != toRemove.end())
            it = m_contextMenuTargets.erase(it);
        else ++it;
    }
    if (selHit) selectItem("");
    refreshStatusRight();
}

// 结构化：tab-control tabs 文本 → 模型（一行一页签标题；空行忽略；页 id 按索引保留）
// + 引擎同步（尾删 + 逐页标题/新增——页 Panel 设计器自管）。
// tabs 文本行 ↔ 旧页配对：①标题精确匹配（保内容：插入/删除/改序）；
// ②等行数且未命中 → 按序兜底（就地改标题）；③无匹配 → 新页（无 id）。
// 未匹配的旧页 = 被删（deletedOut）。原实现仅按序配对：删除中间/首行时页 id 整体错位
// → 引擎尾删误删其它页、被删页控件残留（用户实测）。
nlohmann::json CanvasPane::pairTabsWithOld(const nlohmann::json& oldTabs,
                                           const std::vector<std::string>& lines,
                                           std::vector<std::string>& deletedOut) {
    const int oldCount = oldTabs.is_array() ? (int)oldTabs.size() : 0;
    nlohmann::json arr = nlohmann::json::array();
    std::vector<bool> used((size_t)oldCount, false);
    for (size_t i = 0; i < lines.size(); ++i) {
        int matchIdx = -1;
        std::string pid;
        if (oldCount > 0) {
            for (int j = 0; j < oldCount; ++j)   // ①标题匹配
                if (!used[(size_t)j] && oldTabs[(size_t)j].is_object() &&
                    oldTabs[(size_t)j].value("title", "") == lines[i]) {
                    pid = oldTabs[(size_t)j].value("page-id", "");
                    used[(size_t)j] = true;
                    matchIdx = j;
                    break;
                }
            if (pid.empty() && (int)lines.size() == oldCount && i < (size_t)oldCount &&
                oldTabs[i].is_object() && !used[i]) {   // ②等行数按序兜底（就地改标题）
                pid = oldTabs[i].value("page-id", "");
                used[i] = true;
                matchIdx = (int)i;
            }
        }
        // 保留匹配 tab 的 icon/leadingControl/scale 等原生字段；仅更新标题
        nlohmann::json e = (matchIdx >= 0 && oldTabs[(size_t)matchIdx].is_object())
                               ? oldTabs[(size_t)matchIdx]
                               : nlohmann::json::object();
        e["title"] = lines[i];
        if (!pid.empty()) e["page-id"] = pid;
        else e.erase("page-id");
        arr.push_back(std::move(e));
    }
    for (int j = 0; j < oldCount; ++j)
        if (!used[(size_t)j])
            deletedOut.push_back(oldTabs[(size_t)j].value("page-id", std::string()));
    return arr;
}

// 删除页确认弹窗（懒建复用）：确定 → 放行一次重入 applyTabsText；取消 → 行文本按模型还原。
void CanvasPane::showTabDeleteConfirm(const std::string& tabsId, const std::string& pendingText,
                                      const std::string& msg) {
    if (!m_ui) return;
    if (!m_tabDeleteDlg.IsValid()) {
        m_tabDeleteDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 420, 150);
        if (!m_tabDeleteDlg.IsValid()) return;
        auto lb = m_ui->CreateLabel(u8"", 16.0f, 16, 20, 388, 70);
        m_tabDeleteDlg.AddChild(lb);
        m_tabDeleteLabel = lb;
        m_tabDeleteDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            const bool ok = (e.GetCloseResult() == 1);
            const std::string id = m_pendingTabsId;
            const std::string text = m_pendingTabsText;
            m_pendingTabsId.clear();
            m_pendingTabsText.clear();
            if (ok && !id.empty()) {
                if (ControlModel* mm = findModel(id)) {
                    m_tabDeleteConfirmed = true;
                    applyTabsText(*mm, text);
                    m_tabDeleteConfirmed = false;
                }
            } else {
                rebuildDynamicRows();   // 取消：行文本还原（以模型为准）
            }
        });
        m_tabDeleteDlg.SetBool(PropertyNames::kVisible, 0);
    }
    if (m_tabDeleteLabel.IsValid())
        m_tabDeleteLabel.SetString(PropertyNames::kCaption, msg);
    m_pendingTabsId = tabsId;
    m_pendingTabsText = pendingText;
    m_tabDeleteDlg.SetBool(PropertyNames::kVisible, 1);
}

void CanvasPane::applyTabsText(ControlModel& m, const std::string& text) {
    std::fflush(stdout);
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    const nlohmann::json oldTabs = m.props.extended.value("tabs", nlohmann::json::array());
    std::vector<std::string> deleted;
    nlohmann::json arr = pairTabsWithOld(oldTabs, lines, deleted);
    // 被删页含控件 → 弹窗确认（取消则行文本还原；确认经 m_tabDeleteConfirmed 放行一次）
    if (!m_tabDeleteConfirmed) {
        std::string msg;
        for (const auto& d : deleted) {
            if (d.empty()) continue;
            int kids = 0;
            for (const auto& it : m_items)
                if (it.parentId == d) ++kids;
            if (kids <= 0) continue;
            std::string title = d;
            if (oldTabs.is_array())
                for (const auto& o : oldTabs)
                    if (o.is_object() && o.value("page-id", "") == d) {
                        title = o.value("title", d);
                        break;
                    }
            if (msg.empty()) msg = u8"以下页含控件，确认删除？ ";
            else msg += u8"、";
            msg += title;
            msg += u8"（" + std::to_string(kids) + u8" 个控件）";
        }
        if (!msg.empty()) {
            showTabDeleteConfirm(m.props.id, text, msg);
            return;   // 暂缓应用（确认/取消回调处理）
        }
    }
    m.props.extended["tabs"] = std::move(arr);
    syncTabs(m, oldTabs);
    commitUndo("struct:" + m.props.id);   // F2.5：tabs 编辑（0.7s 合并）
}

// 结构化：tab-control tabs 模型 → 引擎（尾删多余页（引擎页 + 页 Panel 子树）+ 逐页
// 标题/新增页；页 Panel 自管（与 TabControl 同实例））。加载路径 oldTabs 传空。
void CanvasPane::syncTabs(ControlModel& m, const nlohmann::json& oldTabs) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_viewport) return;
    clearSlotGhosts(m.props.id);   // 画布直显：旧页签槽先解绑
    // m_items 会在新增页时 push_back 扩容——PlacedControl* 会悬垂，句柄/rect 先取副本
    Control tabCtl = pc->ctl;   // 非 const（Binding Tab* 方法签名 Control&）
    const SRect tabRect = pc->model->props.rect;
    const nlohmann::json tabs = m.props.extended.value("tabs", nlohmann::json::array());
    const int oldCount = oldTabs.is_array() ? (int)oldTabs.size() : 0;
    const int newCount = tabs.is_array() ? (int)tabs.size() : 0;
    auto keptInNew = [&](const std::string& pid) {
        if (pid.empty() || !tabs.is_array()) return false;
        for (const auto& t : tabs)
            if (t.is_object() && t.value("page-id", "") == pid) return true;
        return false;
    };
    // 删除：旧页 page-id 未出现在新 arr → 按旧索引**降序** TabRemovePage + 子树移除
    // （按 id 判定支持删除任意行；降序保持低索引稳定——原实现仅尾删，删中间/首行误删尾页）
    for (int i = oldCount - 1; i >= 0; --i) {
        const std::string pageId = oldTabs[(size_t)i].value("page-id", "");
        if (keptInNew(pageId)) continue;
        m_viewport->TabRemovePage(tabCtl, i);
        if (!pageId.empty()) removePlacedSubtree(pageId);
    }
    // 缺句柄的页：创建页 Panel（加载路径页已由 walk 预建 → 跳过；引擎挂载统一在下方）
    for (int i = 0; i < newCount; ++i) {
        const std::string title = tabs[(size_t)i].value("title", "");
        std::string pageId = tabs[(size_t)i].value("page-id", "");
        PlacedControl* pagePc = pageId.empty() ? nullptr : placedById(pageId);
        if (pagePc && pagePc->ctl.IsValid()) continue;
        auto pageModel = std::make_unique<ControlModel>();
        pageModel->props.type = "panel";
        pageModel->props.id = "tabpage_" + std::to_string(++m_seq);
        pageModel->props.extended = nlohmann::json::object();   // 恒对象（value() 安全）
        const SRect r = tabRect;
        pageModel->props.rect = { 0, 0, r.w, r.h };
        Control pageCtl = createViewportControl("tPanel", 0, 0, r.w, r.h, *pageModel);
        if (!pageCtl.IsValid()) continue;
        pageId = pageModel->props.id;
        m_items.push_back({ std::move(pageModel), pageCtl, m.props.id });
        m_viewport->SetControlId(pageCtl, pageId);
        syncTreeAdd(m.props.id, pageId, u8"页 " + std::to_string(i + 1) + u8"·" + title);
        m.props.extended["tabs"][(size_t)i]["page-id"] = pageId;
    }
    // 引擎挂载（引擎仅支持追加，序 = 保留旧页旧序 + 其余按 arr 序追加）：
    // ① 保留旧页：按旧序 TabSetPage/Title；② 旧 arr 中不存在的页（新页/加载预建页）：
    // TabAddPage 追加 + TabSetPage/Title（**加载路径必须走此分支**——否则页成孤儿 → 崩溃）
    auto inOldTabs = [&](const std::string& pid) {
        if (pid.empty() || !oldTabs.is_array()) return false;
        for (const auto& o : oldTabs)
            if (o.is_object() && o.value("page-id", "") == pid) return true;
        return false;
    };
    auto titleOfPageId = [&](const std::string& pid) -> std::string {
        if (tabs.is_array())
            for (const auto& t : tabs)
                if (t.is_object() && t.value("page-id", "") == pid) return t.value("title", "");
        return std::string();
    };
    int enginePos = 0;
    for (int j = 0; j < oldCount; ++j) {
        const std::string pid = oldTabs[(size_t)j].value("page-id", "");
        if (!keptInNew(pid)) continue;
        PlacedControl* pagePc = placedById(pid);
        if (!pagePc || !pagePc->ctl.IsValid()) continue;
        const std::string title = titleOfPageId(pid);
        m_viewport->TabSetPage(tabCtl, enginePos, pagePc->ctl);
        m_viewport->TabSetTitle(tabCtl, enginePos, title);
        syncTreeRename(pid, u8"页 " + std::to_string(enginePos + 1) + u8"·" + title);
        ++enginePos;
    }
    // 注意：上方创建循环会把新 page-id 回写模型——此处须重读（本地 tabs 为旧副本）
    const nlohmann::json tabsNow = m.props.extended.value("tabs", nlohmann::json::array());
    for (int i = 0; i < newCount; ++i) {
        const std::string pid = tabsNow.is_array() && i < (int)tabsNow.size()
            ? tabsNow[(size_t)i].value("page-id", "") : std::string();
        if (pid.empty() || inOldTabs(pid)) continue;
        PlacedControl* pagePc = placedById(pid);
        if (!pagePc || !pagePc->ctl.IsValid()) continue;
        const std::string title = tabsNow[(size_t)i].value("title", "");
        m_viewport->TabAddPage(tabCtl, title);
        m_viewport->TabSetPage(tabCtl, enginePos, pagePc->ctl);
        m_viewport->TabSetTitle(tabCtl, enginePos, title);
        syncTreeRename(pid, u8"页 " + std::to_string(enginePos + 1) + u8"·" + title);
        ++enginePos;
    }
    // 页模型 rect 同步（引擎 applyCurrentPage 设内容区 rect——模型记账须一致：
    // 否则新建页模型=整 Tab 大小，hitTest 覆盖页签带 → 点页签被误判为点页）
    for (int i = 0; i < newCount; ++i) {
        const std::string pid = tabsNow.is_array() && i < (int)tabsNow.size()
            ? tabsNow[(size_t)i].value("page-id", "") : std::string();
        PlacedControl* pg = pid.empty() ? nullptr : placedById(pid);
        if (!pg || !pg->ctl.IsValid()) continue;
        const UIRect pr = pg->ctl.GetRect();
        pg->model->props.rect = SRect{ pr.x, pr.y, pr.w, pr.h };
    }
    syncSlotGhosts(m);   // 画布直显：页签 leadingControl
}

// 菜单标签转义（'\'→'\\'、'@'→'\@'；行首 '>' → '\>'）。
static std::string menuLabelEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '@') out += "\\@";
        else out += c;
    }
    if (!out.empty() && out[0] == '>') out.insert(out.begin(), '\\');
    return out;
}

// 结构化：menu-bar menus 文本 → 模型（菜单行无 '>'；项行 '>'×层级；'--'=分隔符；
// 项"标题@快捷键"；转义 '\'） + 引擎同步（旧菜单按 caption 移除后重建——P0-69①）。
void CanvasPane::applyMenusText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    struct Node {
        bool menu = false;          // true=顶层菜单；false=菜单项
        bool separator = false;
        std::string caption, shortcut;
        StructItemAttrs a;          // 面板级属性（仅菜单行：字号/字体名/阴影半径）
        int depth = 0, parent = -1;
    };
    std::vector<Node> nodes;
    std::vector<std::pair<int, int>> stack;   // (depth, node index)
    for (const auto& ln : lines) {
        size_t mark = 0;
        while (mark < ln.size() && ln[mark] == '>') ++mark;
        const std::string rest = ln.substr(mark);
        Node n;
        n.depth = (int)mark;
        if (mark == 0) {
            n.menu = true;   // 顶层菜单行（面板级属性：@字号@字体名...@r#半径——统一属性序）
            const std::vector<std::string> f = splitUnescaped(rest, '@');
            n.caption = fieldUnescape(f.empty() ? std::string() : f[0], ">@");
            n.a = parseStructAttrs(f, 1);
        } else if (rest == "--") {
            n.separator = true;
        } else {
            const std::vector<std::string> f = splitUnescaped(rest, '@');   // 首个未转义 @ 分标题/快捷键
            n.caption = fieldUnescape(f.empty() ? std::string() : f[0], ">@");
            if (f.size() > 1) n.shortcut = f[1];
        }
        while (!stack.empty() && stack.back().first >= n.depth) stack.pop_back();
        n.parent = stack.empty() ? -1 : stack.back().second;
        nodes.push_back(std::move(n));
        stack.push_back({ (int)mark, (int)nodes.size() - 1 });
    }
    // 模型：嵌套 JSON（反序挂接 + 头插保持顺序——同 tree 修复口径）
    std::vector<nlohmann::json> jn(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].menu) {
            jn[i] = { { "caption", nodes[i].caption }, { "items", nlohmann::json::array() } };
            const StructItemAttrs& a = nodes[i].a;   // 面板级属性（P0-72①）
            if (a.fontSize > 0 || !a.fontName.empty()) {
                nlohmann::json fo = nlohmann::json::object();
                if (a.fontSize > 0) fo["size"] = a.fontSize;
                if (!a.fontName.empty()) fo["name"] = a.fontName;
                jn[i]["font"] = std::move(fo);
            }
            if (a.hasRadius) jn[i]["shadow-radius"] = a.radius;   // 0 = 显式去掉阴影（引擎语义待定，P0-77）
        } else if (nodes[i].separator) {
            jn[i] = { { "type", "separator" } };
        } else {
            jn[i] = { { "caption", nodes[i].caption } };
            if (!nodes[i].shortcut.empty()) jn[i]["shortcut"] = nodes[i].shortcut;
        }
    }
    for (int i = (int)nodes.size() - 1; i >= 0; --i) {
        if (nodes[i].parent < 0) continue;
        auto& items = jn[(size_t)nodes[i].parent]["items"];
        if (items.is_null()) items = nlohmann::json::array();
        items.insert(items.begin(), jn[i]);
    }
    nlohmann::json menus = nlohmann::json::array();
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].parent < 0 && nodes[i].menu) menus.push_back(jn[i]);
    const nlohmann::json oldMenus = m.props.extended.value("menus", nlohmann::json::array());
    // B1/B5：按原始数组下标（separator 也计数）保留旧事件；路径失配只提示，不做 caption 迁移。
    std::map<std::string, nlohmann::json> oldEvents;
    std::function<void(const nlohmann::json&, const std::string&)> collectEvents =
        [&](const nlohmann::json& items, const std::string& base) {
            if (!items.is_array()) return;
            for (size_t i = 0; i < items.size(); ++i) {
                const auto& it = items[i];
                if (!it.is_object()) continue;
                const std::string path = base + "/" + std::to_string(i);
                if (it.contains("events") && it["events"].is_object() && !it["events"].empty())
                    oldEvents[path] = it["events"];
                if (it.contains("items")) collectEvents(it["items"], path);
            }
        };
    if (oldMenus.is_array())
        for (size_t i = 0; i < oldMenus.size(); ++i) {
            const auto& mn = oldMenus[i];
            if (mn.is_object() && mn.contains("items"))
                collectEvents(mn["items"], "menu:" + std::to_string(i));
        }
    std::set<std::string> kept;
    // G5：菜单项文本只改 caption/shortcut/结构；按路径保留 leadingControl/checked/userData 等
    static const std::set<std::string> kMenuEdited = { "caption", "shortcut", "type", "items", "events" };
    std::function<void(nlohmann::json&, const nlohmann::json&)> mergeOldMenuFields =
        [&](nlohmann::json& newItems, const nlohmann::json& oldItems) {
            if (!newItems.is_array() || !oldItems.is_array()) return;
            const size_t n = std::min(newItems.size(), oldItems.size());
            for (size_t i = 0; i < n; ++i) {
                auto& ni = newItems[i];
                const auto& oi = oldItems[i];
                if (!ni.is_object() || !oi.is_object()) continue;
                for (auto it = oi.begin(); it != oi.end(); ++it)
                    if (!kMenuEdited.count(it.key()) && !ni.contains(it.key()))
                        ni[it.key()] = it.value();
                if (ni.contains("items") && oi.contains("items"))
                    mergeOldMenuFields(ni["items"], oi["items"]);
            }
        };
    if (oldMenus.is_array()) {
        const size_t n = std::min(menus.size(), oldMenus.size());
        for (size_t i = 0; i < n; ++i)
            if (menus[i].is_object() && oldMenus[i].is_object() &&
                menus[i].contains("items") && oldMenus[i].contains("items"))
                mergeOldMenuFields(menus[i]["items"], oldMenus[i]["items"]);
    }
    std::function<void(nlohmann::json&, const std::string&)> restoreEvents =
        [&](nlohmann::json& items, const std::string& base) {
            if (!items.is_array()) return;
            for (size_t i = 0; i < items.size(); ++i) {
                auto& it = items[i];
                if (!it.is_object()) continue;
                const std::string path = base + "/" + std::to_string(i);
                if (it.value("type", "") == "separator") continue;   // separator 不绑定
                auto e = oldEvents.find(path);
                if (e != oldEvents.end() && !e->second.empty()) {
                    it["events"] = e->second;
                    kept.insert(path);
                }
                if (it.contains("items")) restoreEvents(it["items"], path);
            }
        };
    for (size_t i = 0; i < menus.size(); ++i)
        if (menus[i].is_object() && menus[i].contains("items"))
            restoreEvents(menus[i]["items"], "menu:" + std::to_string(i));
    const size_t dropped = oldEvents.size() - kept.size();
    m.props.extended["menus"] = std::move(menus);
    syncMenus(m, oldMenus);
    if (dropped > 0)
        setStatusHint(u8"菜单结构变化：有 " + std::to_string(dropped) +
                      u8" 个事件绑定路径失效（可撤销）");
    commitUndo("struct:" + m.props.id);   // F2.5：menus 编辑（0.7s 合并）
}

// 结构化：menu-bar menus 模型 → 引擎（按 oldMenus 旧 caption 移除 + 逐菜单重建 panel；
// 加载/打开路径 oldMenus 传空）。
void CanvasPane::bindMenuEvents(ControlModel& m, Control panel, const nlohmann::json& items,
                                const std::string& basePath) {
    if (!items.is_array() || !m_viewport) return;
    const std::string cid = m.props.id;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& it = items[i];
        if (!it.is_object()) continue;
        const std::string itemPath = basePath + "/" + std::to_string(i);
        if (it.value("type", "") == "separator") {
            m_viewport->MenuPanelAddSeparator(panel);
            continue;
        }
        Control mi = m_viewport->CreateMenuItem(it.value("caption", ""), 0);
        if (!mi.IsValid()) continue;
        const std::string sc = it.value("shortcut", "");
        if (!sc.empty()) mi.SetString(PropertyNames::kShortcut, sc);
        m_viewport->MenuPanelAddItem(panel, mi);
        // CR20261126001：MenuItem 运行期 gap（无槽也可先设，挂槽后生效）
        if (it.contains("leadingGap") && it["leadingGap"].is_number())
            m_viewport->MenuItemSetLeadingGap(mi, it["leadingGap"].get<float>());
        // 画布直显：菜单条目 leadingControl。经 MenuPanel 的
        // item-id + item-leading-control 通用属性挂载（借用语义，由设计器保活）。
        if (it.contains("leadingControl") && it["leadingControl"].is_object()) {
            const std::string itemId = "__menu_slot_" + std::to_string(++m_slotGhostSeq);
            mi.SetString(PropertyNames::kTreeItemId, itemId);
            Control ghost = createSlotGhost(it["leadingControl"], itemPath + " leadingControl");
            if (ghost.IsValid()) {
                panel.SetString(PropertyNames::kTreeItemId, itemId);
                panel.SetPtr(PropertyNames::kTreeItemLeadingControl, ghost.Handle());
                SlotGhost g;
                g.ctl = ghost;
                g.host = panel;
                g.targetId = itemId;
                g.matchKey = menuItemMatchKey(itemPath);
                g.kind = SlotGhostKind::MenuLeading;
                m_slotGhosts[m.props.id].push_back(std::move(g));
            }
        }
        // 设计期只 SetCallback 打点，不碰 MenuItem::setOnClick/m_onClick（避免双重触发）。
        if (it.contains("events") && it["events"].is_object()) {
            const std::string handler = it["events"].value("onClick", std::string());
            if (!handler.empty()) {
                mi.SetCallback(PropertyNames::kEventClick,
                               [cid, handler, itemPath](const Event&) {
                                   std::printf("[Events] %s %s: %s\n",
                                               cid.c_str(), itemPath.c_str(), handler.c_str());
                               });
            }
        }
        if (it.contains("items") && it["items"].is_array()) {
            Control sub = m_viewport->CreateMenuPanel(1.0f, 1.0f);
            if (sub.IsValid()) {
                bindMenuEvents(m, sub, it["items"], itemPath);
                m_viewport->MenuItemSetSubMenu(mi, sub);
            }
        }
    }
}

void CanvasPane::syncMenus(ControlModel& m, const nlohmann::json& oldMenus) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_viewport) return;
    // 画布直显：旧菜单面板/条目槽借用语义，先解绑再销毁。bindMenuEvents 创建槽时
    // 可能临时扩容 m_items → PlacedControl* 会悬垂，bar 句柄先取副本。
    clearSlotGhosts(m.props.id);
    Control bar = pc->ctl;
    // 菜单面板/项必须创建在**画布视口实例**（与 MenuBar 同实例）——弹出定位基于
    // 面板自身 BENCH（attachMenuPanel：bench = 面板实例 bench + MenuBar drawRect 坐标域），
    // 创建在主实例会落到主 bench → 弹层位置错乱。
    if (oldMenus.is_array())
        for (const auto& om : oldMenus)
            if (om.is_object()) m_viewport->MenuBarRemoveMenu(bar, om.value("caption", ""));
    const nlohmann::json menus = m.props.extended.value("menus", nlohmann::json::array());
    if (!menus.is_array()) return;
    for (size_t i = 0; i < menus.size(); ++i) {
        const auto& mn = menus[i];
        if (!mn.is_object()) continue;
        Control panel = m_viewport->CreateMenuPanel(1.0f, 1.0f);
        if (!panel.IsValid()) continue;
        bindMenuEvents(m, panel, mn.value("items", nlohmann::json::array()),
                       "menu:" + std::to_string(i));
        // P0-72③ 已交付（引擎 addMenu 自动回放 bar 状态）——原设计器手动回放过渡已删
        m_viewport->MenuBarAddMenu(bar, mn.value("caption", ""), panel);
        // 每菜单属性在回放之后应用（P0-72①：menus[i].font/shadow-radius——与引擎
        // JSON 解析同序，避免被 bar 值覆盖）
        if (mn.contains("font") && mn["font"].is_object()) {
            if (mn["font"].contains("size") && mn["font"]["size"].is_number())
                panel.SetInt(PropertyNames::kFontSize, mn["font"]["size"].get<int>());
            if (mn["font"].contains("name") && mn["font"]["name"].is_string())
                panel.SetString(PropertyNames::kFont, mn["font"]["name"].get<std::string>());
        }
        if (mn.contains("shadow-radius") && mn["shadow-radius"].is_number())
            panel.SetFloat(PropertyNames::kShadowRadius, mn["shadow-radius"].get<float>());
    }
    if (auto it = m_slotGhosts.find(m.props.id);
        it != m_slotGhosts.end() && !it->second.empty())
        std::printf("[Slots] canvas menu ghosts: %s x%zu\n",
                    m.props.id.c_str(), it->second.size());
}

// 结构化：shape points 文本 → 模型（一行一点"x,y"；空行忽略）+ 引擎同步
// （ShapeSetPoints 全量替换——无需移除 API）。
void CanvasPane::applyShapePointsText(ControlModel& m, const std::string& text) {
    const std::vector<std::string> lines = splitNonEmptyLines(text);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& ln : lines) {
        const size_t comma = ln.find(',');
        if (comma == std::string::npos) continue;
        float x = 0, y = 0;
        try { x = std::stof(ln.substr(0, comma)); } catch (...) { continue; }
        try { y = std::stof(ln.substr(comma + 1)); } catch (...) { continue; }
        arr.push_back({ { "x", x }, { "y", y } });
    }
    m.props.extended["points"] = std::move(arr);
    syncShapePoints(m);
    commitUndo("struct:" + m.props.id);   // F2.5：shape points 编辑（0.7s 合并）
}

// 结构化：shape points 模型 → 引擎（全量替换）。
void CanvasPane::syncShapePoints(ControlModel& m) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_ui) return;
    const nlohmann::json pts = m.props.extended.value("points", nlohmann::json::array());
    std::vector<std::pair<float, float>> out;
    if (pts.is_array())
        for (const auto& p : pts)
            if (p.is_object() && p.contains("x") && p.contains("y"))
                out.push_back({ p.value("x", 0.0f), p.value("y", 0.0f) });
    m_viewport->ShapeSetPoints(pc->ctl, out);
}

// ── Shape 多图元：结构化模型操作（UI 每行字段控件 → 模型 → 引擎）──
// 图元键与引擎 parser 一致：shape / rect:[x,y,w,h] / fill / stroke / line-width /
// radius / ring-width / points:[{x,y}]。primitives 非空时替代单图元渲染。

int CanvasPane::addShapePrimitive(ControlModel& m, const std::string& shape) {
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array()) arr = nlohmann::json::array();
    const float w = m.props.rect.w > 0.0f ? m.props.rect.w * 0.5f : 40.0f;
    const float h = m.props.rect.h > 0.0f ? m.props.rect.h * 0.5f : 40.0f;
    nlohmann::json o = { { "shape", shape },
                         { "rect", { 0.0f, 0.0f, w, h } },
                         { "fill", "#4A90D9FF" } };
    arr.push_back(std::move(o));
    const int idx = (int)arr.size() - 1;
    syncShapePrimitives(m);
    commitUndo("prim:add:" + m.props.id);
    m_pendingPropRowsRebuild = true;   // 新图元 → 字段行重建
    return idx;
}

bool CanvasPane::removeShapePrimitive(ControlModel& m, size_t idx) {
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array() || idx >= arr.size()) return false;
    arr.erase(arr.begin() + (long)idx);
    if (arr.empty()) m.props.extended.erase("primitives");
    // 删除后序号整体前移：清空该控件的逐图元收起状态，避免折叠错位
    const std::string prefix = m.props.id + "#";
    for (auto it = m_collapsedPrims.begin(); it != m_collapsedPrims.end();) {
        if (it->rfind(prefix, 0) == 0) it = m_collapsedPrims.erase(it);
        else ++it;
    }
    syncShapePrimitives(m);
    commitUndo("prim:del:" + m.props.id);
    m_pendingPropRowsRebuild = true;
    return true;
}

bool CanvasPane::moveShapePrimitive(ControlModel& m, size_t from, size_t to) {
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array() || from >= arr.size() || to >= arr.size() || from == to)
        return false;
    nlohmann::json item = arr[from];
    arr.erase(arr.begin() + (long)from);
    arr.insert(arr.begin() + (long)to, std::move(item));
    // 顺序变化 → 逐图元收起状态按序号失效，清空避免折叠错位
    const std::string prefix = m.props.id + "#";
    for (auto it = m_collapsedPrims.begin(); it != m_collapsedPrims.end();) {
        if (it->rfind(prefix, 0) == 0) it = m_collapsedPrims.erase(it);
        else ++it;
    }
    syncShapePrimitives(m);
    // 同控件图元移动共享合并键：0.7s 内连续移动合并为一步（影响小，暂按此粒度）
    commitUndo("prim:move:" + m.props.id);
    m_pendingPropRowsRebuild = true;
    return true;
}

void CanvasPane::setShapePrimitiveField(ControlModel& m, size_t idx, const std::string& key,
                                        const nlohmann::json& value) {
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array() || idx >= arr.size() || !arr[idx].is_object()) return;
    arr[idx][key] = value;
    syncShapePrimitives(m);
    commitUndo("prim:" + m.props.id + ":" + std::to_string(idx));
}

void CanvasPane::setShapePrimitiveRect(ControlModel& m, size_t idx, int slot, float value) {
    if (slot < 0 || slot > 3) return;
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array() || idx >= arr.size() || !arr[idx].is_object()) return;
    nlohmann::json& o = arr[idx];
    if (!o.contains("rect") || !o["rect"].is_array() || o["rect"].size() < 4)
        o["rect"] = nlohmann::json::array({ 0.0f, 0.0f, 0.0f, 0.0f });
    o["rect"][slot] = value;
    syncShapePrimitives(m);
    commitUndo("prim:" + m.props.id + ":" + std::to_string(idx) + ":rect");
}

void CanvasPane::applyShapePrimitivePointsText(ControlModel& m, size_t idx,
                                               const std::string& text) {
    auto& arr = m.props.extended["primitives"];
    if (!arr.is_array() || idx >= arr.size() || !arr[idx].is_object()) return;
    nlohmann::json pts = nlohmann::json::array();
    for (const auto& ln : splitNonEmptyLines(text)) {
        const size_t comma = ln.find(',');
        if (comma == std::string::npos) continue;
        float x = 0, y = 0;
        try { x = std::stof(ln.substr(0, comma)); } catch (...) { continue; }
        try { y = std::stof(ln.substr(comma + 1)); } catch (...) { continue; }
        pts.push_back({ { "x", x }, { "y", y } });
    }
    arr[idx]["points"] = std::move(pts);
    syncShapePrimitives(m);
    commitUndo("prim:" + m.props.id + ":" + std::to_string(idx) + ":pts");
}

int CanvasPane::syncShapePrimitives(ControlModel& m) {
    PlacedControl* pc = placedById(m.props.id);
    if (!pc || !pc->ctl.IsValid() || !m_viewport) return 0;
    m_viewport->ShapeClearPrimitives(pc->ctl);
    const nlohmann::json arr = m.props.extended.value("primitives", nlohmann::json::array());
    if (!arr.is_array()) return 0;
    int added = 0;
    for (const auto& o : arr) {
        if (!o.is_object()) continue;
        const std::string shape = o.value("shape", std::string());
        if (shape.empty()) continue;
        float x = 0, y = 0, w = 0, h = 0;
        if (o.contains("rect") && o["rect"].is_array() && o["rect"].size() >= 4) {
            x = o["rect"][0].get<float>();
            y = o["rect"][1].get<float>();
            w = o["rect"][2].get<float>();
            h = o["rect"][3].get<float>();
        }
        const int idx = m_viewport->ShapeAddPrimitive(pc->ctl, shape, x, y, w, h);
        if (idx < 0) continue;
        ++added;
        if (o.contains("fill") && o["fill"].is_string())
            m_viewport->ShapeSetPrimitiveColor(pc->ctl, idx, "fill",
                                                hexToColor(o["fill"].get<std::string>()));
        if (o.contains("stroke") && o["stroke"].is_string())
            m_viewport->ShapeSetPrimitiveColor(pc->ctl, idx, "stroke",
                                                hexToColor(o["stroke"].get<std::string>()));
        auto setPrimitiveFloat = [&](const char* key, const char* prop) {
            if (o.contains(key) && o[key].is_number())
                m_viewport->ShapeSetPrimitiveFloat(pc->ctl, idx, prop, o[key].get<float>());
        };
        setPrimitiveFloat("line-width", "line-width");
        setPrimitiveFloat("ring-width", "ring-width");
        setPrimitiveFloat("radius", "radius");
        if (o.contains("points") && o["points"].is_array()) {
            std::vector<std::pair<float, float>> pts;
            for (const auto& p : o["points"])
                if (p.is_object() && p.contains("x") && p.contains("y"))
                    pts.push_back({ p.value("x", 0.0f), p.value("y", 0.0f) });
            m_viewport->ShapeSetPrimitivePoints(pc->ctl, idx, pts);
        }
    }
    return added;
}

// ── Schema 驱动动态属性区 ──

// JSON 键（camelCase）→ 运行时属性名（kebab-case）。
// （92 键统一后 camelCase 特例映射已清空——schema 键即运行时键）
static std::string jsonKeyToProp(const std::string& key) {
    std::string out;
    for (char c : key) {
        if (std::isupper(static_cast<unsigned char>(c))) {
            out += '-';
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else {
            out += c;
        }
    }
    return out;
}

// P0-26 schema 重构：colors 组态子集解析——类型 def 的 colors.$ref → 组 def →
// 子组 $ref → state-color-N → 态名清单。返回 { 子组名 → 态名清单 }；
// 类型未声明 colors（组件实例等）返回空 → 动态区不生成颜色组。
static std::map<std::string, std::vector<std::string>> resolveColorGroups(
    const nlohmann::json& defs, const nlohmann::json& typeDef) {
    std::map<std::string, std::vector<std::string>> out;
    static const std::map<std::string, std::vector<std::string>> kStateSets = {
        { "state-color-4",  { "normal", "hover", "pressed", "disabled" } },
        { "state-color-3d", { "normal", "hover", "disabled" } },
        { "state-color-3p", { "normal", "hover", "pressed" } },
        { "state-color-2",  { "normal", "hover" } },
        { "state-color-1",  { "normal" } },
    };
    if (!typeDef.contains("properties") || !typeDef["properties"].contains("colors"))
        return out;
    const auto& colorsDecl = typeDef["properties"]["colors"];
    if (!colorsDecl.contains("$ref")) return out;
    const std::string colorsRef = colorsDecl["$ref"].get<std::string>();
    static const std::string kPrefix = "#/$defs/";
    if (colorsRef.rfind(kPrefix, 0) != 0) return out;
    const std::string colorsDefName = colorsRef.substr(kPrefix.size());
    if (!defs.contains(colorsDefName) || !defs[colorsDefName].contains("properties"))
        return out;
    for (auto it = defs[colorsDefName]["properties"].begin();
         it != defs[colorsDefName]["properties"].end(); ++it) {
        if (!it.value().contains("$ref")) continue;
        const std::string scRef = it.value()["$ref"].get<std::string>();
        if (scRef.rfind(kPrefix, 0) != 0) continue;
        const auto& states = kStateSets.find(scRef.substr(kPrefix.size()));
        if (states != kStateSets.end()) out[it.key()] = states->second;
    }
    return out;
}

bool CanvasPane::LoadSchema(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        std::printf("[CanvasPane] schema not found: %s\n", path.c_str());
        return false;
    }
    std::string text;
    char buf[4096];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    fclose(f);
    try {
        m_schema = std::make_unique<nlohmann::json>(nlohmann::json::parse(text));
        std::printf("[CanvasPane] schema loaded (%zu defs)\n",
                    (*m_schema)["$defs"].size());
        return true;
    } catch (const std::exception& e) {
        std::printf("[CanvasPane] schema parse failed: %s\n", e.what());
        m_schema.reset();
        return false;
    }
}

void CanvasPane::SetDynamicPropsContainer(Control box) {
    m_propDynamic = box;
    if (m_propDynamic.IsValid()) {
        m_propDynamic.SetBool(PropertyNames::kClipChildren, true);   // 真裁剪（滚动）
        rebuildDynamicRows();
    }
}

// CR20261117002：属性行 TreeView（复用现有平铺行控件作为 editorControl）。
// 普通控件走 TreeView；bench/组件模板仍保留原平铺行（树隐藏）。
namespace {
struct PropTreeSpecNode {
    std::string id;
    std::string parent;
    std::string label;
    bool expanded = true;
    Control editor;
};
}  // namespace

// P2-2：标签列宽随面板宽度/最长标签自适应，窄面板给编辑列留最小可用宽；18 号字基础列更宽。
static float propLabelTextWidth(const std::string& s) {
    float w = 0.0f;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { w += 10.5f; i += 1; }
        else if ((c & 0xE0) == 0xC0) { w += 18.0f; i += 2; }
        else if ((c & 0xF0) == 0xE0) { w += 18.0f; i += 3; }
        else { w += 18.0f; i += 4; }
    }
    return w;
}

static float propTreeLabelWidth(float boxW, float need = 0.0f) {
    float lw = std::max(190.0f, need);
    if (lw > 300.0f) lw = 300.0f;                 // 长字段优先展示，编辑列仍保留至少 150
    if (lw < 90.0f) lw = 90.0f;
    if (boxW > 0.0f && lw > boxW - 150.0f)
        lw = std::max(90.0f, boxW - 150.0f);      // 编辑列最小 150（极窄面板保留标签最小宽）
    return lw;
}

static float propTreeNeededLabelWidth(const std::vector<PropTreeSpecNode>& specs) {
    std::unordered_map<std::string, std::string> parentOf;
    for (const auto& s : specs) parentOf[s.id] = s.parent;
    auto depthOf = [&](const std::string& id) {
        int d = 0;
        std::string p = parentOf.count(id) ? parentOf[id] : std::string();
        while (!p.empty() && d < 16) {
            ++d;
            auto it = parentOf.find(p);
            if (it == parentOf.end()) break;
            p = it->second;
        }
        return d;
    };
    float need = 0.0f;
    for (const auto& s : specs)
        need = std::max(need, propLabelTextWidth(s.label) + depthOf(s.id) * 12.0f + 12.0f);
    return need;
}

// 行池 CheckBox 的原始 caption（离开树模式/复用后兜底恢复，避免空标题）。
static std::string poolCheckboxCaption(const std::string& kind) {
    if (kind.rfind("chk:", 0) == 0) return kind.substr(4);
    if (kind == "chkshadow:enabled") return "shadow.enabled";
    if (kind.rfind("emb:chk:", 0) == 0) {
        const size_t p = kind.find(':', 8);   // emb:chk:<handle>:<path>
        if (p != std::string::npos) return kind.substr(p + 1);
    }
    return std::string();
}

// 只保留当前真正挂在树上的编辑器；被移除/重建替换掉的编辑器立即重挂回 propDynamic，
// 避免 m_treeAttachedHandles / m_treeCaptionBackup 长期累积与离开树模式时无意义重挂。
void CanvasPane::pruneTreeEditorSets(const std::unordered_set<UIControlHandle>& attachedNow) {
    for (auto it = m_treeAttachedHandles.begin(); it != m_treeAttachedHandles.end();) {
        if (attachedNow.count(*it)) { ++it; continue; }
        const UIControlHandle h = *it;
        for (auto& [kind, c] : m_rowPool) {
            if (!c.IsValid() || c.Handle() != h) continue;
            m_propDynamic.AddChild(c);                     // 单父：回到 propDynamic
            c.SetBool(PropertyNames::kVisible, false);     // 离开树的旧编辑器显式收口
            auto bit = m_treeCaptionBackup.find(h);
            if (bit != m_treeCaptionBackup.end()) {
                c.SetString(PropertyNames::kCaption, bit->second);
                m_treeCaptionBackup.erase(bit);
            }
            break;
        }
        it = m_treeAttachedHandles.erase(it);
        m_treeEditorNode.erase(h);
    }
    // 备份中不属于当前树的句柄：能找回控件则恢复 caption，然后清掉
    for (auto it = m_treeCaptionBackup.begin(); it != m_treeCaptionBackup.end();) {
        if (attachedNow.count(it->first)) { ++it; continue; }
        for (auto& [kind, c] : m_rowPool) {
            if (!c.IsValid() || c.Handle() != it->first) continue;
            c.SetString(PropertyNames::kCaption, it->second);
            c.SetBool(PropertyNames::kVisible, false);
            m_propDynamic.AddChild(c);
            break;
        }
        it = m_treeCaptionBackup.erase(it);
    }
}

void CanvasPane::ensurePropTree() {
    if (!m_ui || !m_propDynamic.IsValid()) return;
    const UIRect box = m_propDynamic.GetRect();
    if (!m_propTree.IsValid()) {
        m_propTree = m_ui->CreateTreeView(0, 0, box.w, box.h);
        if (!m_propTree.IsValid()) return;
        m_propTree.SetBool(PropertyNames::kThemeEligible, false);
        m_propTree.SetBool(PropertyNames::kBorderVisible, false);
        m_propTree.SetBool(PropertyNames::kDraggable, false);
        m_propTree.SetBool(PropertyNames::kDroppable, false);
        m_propTree.SetBool(PropertyNames::kReorderable, false);
        m_propTree.SetBool(PropertyNames::kLabelEditing, false);
        m_propTree.SetFloat(PropertyNames::kLabelWidth, propTreeLabelWidth(box.w));
        m_propTree.SetFloat(PropertyNames::kRowHeight, 26.0f);
        m_propTree.SetFloat(PropertyNames::kIndentWidth, 12.0f);
        m_propTree.SetInt(PropertyNames::kFontSize, 18);
        m_propTree.SetColor(PropertyNames::kBackground, UIColor{0x25, 0x25, 0x25, 255});
        m_propTree.SetColor(PropertyNames::kBorder, UIColor{0x25, 0x25, 0x25, 255});
        m_propTree.SetColor(PropertyNames::kText, UIColor{0xD0, 0xD0, 0xD0, 255});
        m_propTree.SetColor(PropertyNames::kTreeHover, UIColor{0x33, 0x33, 0x33, 255});
        m_propTree.SetColor(PropertyNames::kTreeSelected, UIColor{0x0A, 0x3A, 0x5A, 255});
        // C ABI AddChild 会从 bench 摘除旧父（单父）；不是直接 addControl
        m_propDynamic.AddChild(m_propTree);
        m_propTree.SetCallback(PropertyNames::kEventExpand, [this](const Event& e) {
            if (m_treeBuilding) return;
            const std::string id = e.GetNodeId();
            if (id.rfind("pg:", 0) == 0) m_collapsedGroups.erase(id.substr(3));
            else if (id.rfind("pp:", 0) == 0)
                m_collapsedPrims.erase(m_selectedId + "#" + id.substr(3));
            else
                return;
            // 展开后才生成该组/图元的字段行与编辑器（增量更新该子树）
            m_pendingTreeDeltas.insert(id);
            m_pendingPropRowsRebuild = true;
        });
        m_propTree.SetCallback(PropertyNames::kEventCollapse, [this](const Event& e) {
            if (m_treeBuilding) return;
            const std::string id = e.GetNodeId();
            if (id.rfind("pg:", 0) == 0) m_collapsedGroups.insert(id.substr(3));
            else if (id.rfind("pp:", 0) == 0)
                m_collapsedPrims.insert(m_selectedId + "#" + id.substr(3));
            else
                return;
            m_pendingTreeDeltas.insert(id);
            m_pendingPropRowsRebuild = true;
        });
    }
    m_propTree.SetRect(0, 0, box.w, box.h);
}

void CanvasPane::setPropTreeMode(bool on) {
    if (on) {
        if (m_propTree.IsValid()) {
            const UIRect box = m_propDynamic.GetRect();
            m_propTree.SetRect(0, 0, box.w, box.h);
            m_propTree.SetFloat(PropertyNames::kLabelWidth, propTreeLabelWidth(box.w));
            m_propTree.SetBool(PropertyNames::kVisible, true);
        }
        if (m_dynScroll.IsValid())
            m_dynScroll.SetBool(PropertyNames::kVisible, false);
        return;
    }
    // CR20261119001：离开树模式时把树上的编辑器重挂回 propDynamic（单父），并恢复 caption。
    if (m_propDynamic.IsValid()) {
        for (auto& [kind, c] : m_rowPool) {
            if (!c.IsValid()) continue;
            const UIControlHandle h = c.Handle();
            if (m_treeAttachedHandles.count(h) == 0) continue;
            m_propDynamic.AddChild(c);
            auto it = m_treeCaptionBackup.find(h);
            if (it != m_treeCaptionBackup.end()) {
                c.SetString(PropertyNames::kCaption, it->second);
                m_treeCaptionBackup.erase(it);
            }
        }
        // 树模式期间被其他路径复用的 CheckBox：按行池键兜底重建 caption
        for (auto& [kind, c] : m_rowPool) {
            if (!c.IsValid() || c.GetType() != PropertyNames::kControlTypeCheckBox)
                continue;
            const std::string cap = poolCheckboxCaption(kind);
            if (!cap.empty()) c.SetString(PropertyNames::kCaption, cap);
        }
    }
    m_treeAttachedHandles.clear();
    m_treeEditorNode.clear();
    m_treeCaptionBackup.clear();
    if (m_propTree.IsValid()) {
        m_propTree.SetBool(PropertyNames::kVisible, false);
        if (m_ui) m_ui->TreeViewClearItems(m_propTree);
        m_propTreeChildren.clear();
    }
    // 切回平铺：重新同步滚动条/行宽（宽度缓存可能在树模式下已更新）
    m_seenDynW = -1.0f;
}

// 编辑器挂树：CR20261119001 引擎已修复 TreeView 内部派发；恢复单父：
// 编辑器只在 TreeView children 中，propDynamic 不再保留副本。
void CanvasPane::attachPropTreeEditor(const std::string& nid, Control editor) {
    if (nid.empty() || !editor.IsValid()) return;
    const UIControlHandle eh = editor.Handle();
    // 旧节点仍引用同一编辑器 → 先显式解绑，让 TreeView syncRowControls 清掉旧记账
    auto old = m_treeEditorNode.find(eh);
    if (old != m_treeEditorNode.end()) {
        m_ui->TreeViewSetNodeEditorControl(m_propTree, old->second, nullptr);
        m_treeEditorNode.erase(old);
    }
    m_propDynamic.AddChild(editor);      // 若在旧父/树，先回归 propDynamic
    m_propDynamic.RemoveChild(editor);   // 单父：从 propDynamic 摘除（保活）
    editor.SetBool(PropertyNames::kVisible, true);
    if (editor.GetType() == PropertyNames::kControlTypeCheckBox) {
        if (m_treeCaptionBackup.find(eh) == m_treeCaptionBackup.end())
            m_treeCaptionBackup[eh] = editor.GetString(PropertyNames::kCaption);
        editor.SetString(PropertyNames::kCaption, "");   // 树节点标签已显示键名
    }
    m_ui->TreeViewSetNodeEditorLayout(m_propTree, nid, 0.0f, 6.0f);
    const UIRect er = editor.GetRect();
    float h = (er.h > 0.0f) ? er.h : 26.0f;
    if (h < 26.0f) h = 26.0f;
    if (h > 26.5f) m_ui->TreeViewSetNodeRowHeight(m_propTree, nid, h);
    if (m_ui->TreeViewSetNodeEditorControl(m_propTree, nid, &editor)) {
        m_treeAttachedHandles.insert(eh);
        m_treeEditorNode[eh] = nid;
    } else {
        // 绑定失败：恢复单父/可见性，并撤销 caption 备份与任何旧挂接记账
        m_treeAttachedHandles.erase(eh);
        m_treeEditorNode.erase(eh);
        auto bit = m_treeCaptionBackup.find(eh);
        if (bit != m_treeCaptionBackup.end()) {
            editor.SetString(PropertyNames::kCaption, bit->second);
            m_treeCaptionBackup.erase(bit);
        }
        m_propDynamic.AddChild(editor);
        editor.SetBool(PropertyNames::kVisible, false);
    }
}

void CanvasPane::hideFlatRowsNotOnTree() {
    for (auto& c : m_dynamicRows) {
        if (!c.IsValid()) continue;
        if (m_treeAttachedHandles.count(c.Handle()) == 0)
            c.SetBool(PropertyNames::kVisible, false);
    }
    if (m_dynScroll.IsValid()) m_dynScroll.SetBool(PropertyNames::kVisible, false);
}

// 将本趟平铺行映射为树节点描述（不直接改树）：组标题→父节点，标签+编辑器→叶节点；
// 图元标题→带删除按钮的父节点，字段成为其子节点。折叠组/图元只登记占位子节点。
void CanvasPane::emitPropertyTreeSpec(const std::function<void(
        const std::string& id, const std::string& parent, const std::string& label,
        bool expanded, const Control& editor)>& emit) {
    std::unordered_map<UIControlHandle, std::string> keyByHandle;
    for (const auto& kv : m_rowPool)
        if (kv.second.IsValid()) keyByHandle[kv.second.Handle()] = kv.first;

    auto captionOf = [](const Control& c) -> std::string {
        std::string s = c.GetString(PropertyNames::kCaption);
        if (s.empty()) s = c.GetString(PropertyNames::kTextContent);
        return s;
    };
    auto stripMarks = [](std::string s) -> std::string {
        if (s.rfind("[-] ", 0) == 0) s = s.substr(4);
        else if (s.rfind("[+] ", 0) == 0) s = s.substr(4);
        return s;
    };
    // 行池组键约定：grp:<组名>[:收|:开]，组名本身不得包含 ':'（否则这里会被截断）
    auto groupNameOf = [](const std::string& key) -> std::string {
        const size_t p = key.rfind(':');
        return (p > 4) ? key.substr(4, p - 4) : key.substr(4);
    };
    auto nextId = [this](const char* prefix) {
        return std::string(prefix) + std::to_string(++m_propTreeIdSeq);
    };

    int skipped = 0;
    std::unordered_map<std::string, std::string> groupIds;
    std::string currentGroup, currentPrim;
    std::string pendingLabel, pendingParent;
    bool pendingValid = false;
    auto parentNow = [&]() -> std::string {
        return currentPrim.empty() ? currentGroup : currentPrim;
    };
    auto flushPending = [&]() {
        if (!pendingValid) return;
        if (!pendingLabel.empty())
            emit(nextId("pl:"), pendingParent, pendingLabel, true, Control());
        pendingValid = false;
        pendingLabel.clear();
        pendingParent.clear();
    };

    for (const auto& c : m_dynamicRows) {
        if (!c.IsValid()) continue;
        auto kit = keyByHandle.find(c.Handle());
        if (kit == keyByHandle.end()) {
            ++skipped;   // 非行池控件（新增直建行）不静默丢弃：一次性诊断
            continue;
        }
        const std::string& key = kit->second;

        if (key.rfind("grp:", 0) == 0) {
            flushPending();
            const std::string gname = groupNameOf(key);
            std::string parent;
            if (gname.rfind(u8"轮廓阴影 · ", 0) == 0)
                parent = groupIds.count(u8"轮廓阴影") ? groupIds[u8"轮廓阴影"] : std::string();
            const std::string gid = "pg:" + gname;
            const bool collapsed = m_collapsedGroups.count(gname) != 0;
            emit(gid, parent, gname, !collapsed, Control());
            groupIds[gname] = gid;
            currentGroup = gid;
            currentPrim.clear();
            if (collapsed)
                emit("ph:" + gid, gid, u8"…", true, Control());
            continue;
        }
        if (key.rfind("prim:hdr:", 0) == 0) {
            flushPending();
            const std::string idxs = key.substr(9);
            const std::string hdr = stripMarks(captionOf(c));
            const std::string pid = "pp:" + idxs;
            const std::string primKey = m_selectedId + "#" + idxs;
            const bool collapsed = m_collapsedPrims.count(primKey) != 0;
            Control del;
            auto dit = m_rowPool.find("prim:ops:" + idxs);
            if (dit != m_rowPool.end() && dit->second.IsValid()) del = dit->second;
            emit(pid, currentGroup, hdr, !collapsed, del);
            currentPrim = pid;
            if (collapsed)
                emit("ph:" + pid, pid, u8"…", true, Control());
            continue;
        }
        if (key.rfind("type:", 0) == 0) {
            flushPending();
            emit(nextId("pt:"), currentGroup, stripMarks(captionOf(c)), true, Control());
            continue;
        }
        if (key.rfind("lbl:", 0) == 0) {
            flushPending();
            pendingLabel = stripMarks(captionOf(c));
            pendingValid = !pendingLabel.empty();
            if (pendingLabel.rfind(u8"⚠", 0) == 0) {
                currentPrim.clear();          // 溢出提示属于“多图元”组，不挂最后一个图元
                pendingParent = currentGroup;
            } else {
                pendingParent = parentNow();
            }
            continue;
        }
        if (key == "prim:collapseAll") {
            flushPending();
            continue;   // 树节点自带展开/折叠，旧按钮隐藏
        }
        if (key.rfind("prim:ops:", 0) == 0 ||
            key.rfind("prim:del:", 0) == 0) {
            continue;   // 已作为图元标题节点的 editorControl
        }
        if (c.GetType() == PropertyNames::kControlTypeLabel) {
            flushPending();
            emit(nextId("pl:"), parentNow(), captionOf(c), true, Control());
            continue;
        }

        // 编辑器行：标签（若有）+ 控件作为 editorControl
        std::string label, parent;
        if (pendingValid) {
            label = pendingLabel;
            parent = pendingParent;
            pendingValid = false;
            pendingLabel.clear();
            pendingParent.clear();
        } else {
            parent = parentNow();
        }
        emit(nextId("pe:"), parent, label, true, c);
    }
    flushPending();
    if (skipped > 0)
        std::printf("[PropTree] %d dynamic row(s) not in row pool (skipped)\n", skipped);
}

void CanvasPane::buildPropertyTree() {
    if (!m_ui || !m_propDynamic.IsValid()) return;
    ensurePropTree();
    if (!m_propTree.IsValid()) return;

    const UIRect box = m_propDynamic.GetRect();
    m_propTree.SetRect(0, 0, box.w, box.h);
    m_propTree.SetBool(PropertyNames::kVisible, true);

    m_treeBuilding = true;
    m_ui->TreeViewClearItems(m_propTree);
    m_propTreeChildren.clear();
    m_propTreeIdSeq = 0;

    std::vector<PropTreeSpecNode> specs;
    emitPropertyTreeSpec([&](const std::string& id, const std::string& parent,
                             const std::string& label, bool expanded,
                             const Control& editor) {
        specs.push_back(PropTreeSpecNode{id, parent, label, expanded, editor});
    });
    m_propTreeLabelNeed = propTreeNeededLabelWidth(specs);
    m_propTree.SetFloat(PropertyNames::kLabelWidth,
                        propTreeLabelWidth(box.w, m_propTreeLabelNeed));

    // 全部先按展开创建（addChild 对收起父节点会自动展开）；最后按状态收起
    std::unordered_set<UIControlHandle> attachedNow;
    for (const auto& s : specs) {
        if (!m_ui->TreeViewAddNode(m_propTree, s.parent, s.id, s.label, true))
            continue;
        m_propTreeChildren[s.parent].push_back(s.id);
        m_propTreeChildren[s.id].clear();
        if (s.editor.IsValid()) {
            attachPropTreeEditor(s.id, s.editor);
            if (m_treeEditorNode.count(s.editor.Handle()))
                attachedNow.insert(s.editor.Handle());
        }
    }
    for (const auto& s : specs)
        if (!s.expanded) m_ui->TreeViewCollapseNode(m_propTree, s.id);

    m_treeBuilding = false;
    pruneTreeEditorSets(attachedNow);   // 全量重建后裁掉未再挂树的旧编辑器
    hideFlatRowsNotOnTree();   // 标签/组标题等非编辑器行不参与树绘制
}

// P2-1：展开/折叠只更新目标组/图元子树，不 ClearItems——保留树滚动位置与其他行焦点。
void CanvasPane::applyPropertyTreeDelta(const std::string& nodeId) {
    if (!m_ui || !m_propTree.IsValid()) {
        buildPropertyTree();
        return;
    }
    float nx = 0, ny = 0, nw = 0, nh = 0;
    if (!m_ui->TreeViewGetNodeRect(m_propTree, nodeId, nx, ny, nw, nh)) {
        buildPropertyTree();   // 节点已删/不可见：退回全量
        return;
    }

    std::vector<PropTreeSpecNode> specs;
    emitPropertyTreeSpec([&](const std::string& id, const std::string& parent,
                             const std::string& label, bool expanded,
                             const Control& editor) {
        specs.push_back(PropTreeSpecNode{id, parent, label, expanded, editor});
    });
    const PropTreeSpecNode* target = nullptr;
    for (const auto& s : specs)
        if (s.id == nodeId) { target = &s; break; }
    if (!target) {
        buildPropertyTree();
        return;
    }
    m_propTreeLabelNeed = propTreeNeededLabelWidth(specs);
    if (m_propDynamic.IsValid()) {
        const UIRect box = m_propDynamic.GetRect();
        m_propTree.SetFloat(PropertyNames::kLabelWidth,
                            propTreeLabelWidth(box.w, m_propTreeLabelNeed));
    }
    const bool targetExpanded = target->expanded;

    m_treeBuilding = true;
    // 临时展开，避免 addChild 对收起父节点自动展开/触发事件；最后再按状态收起
    m_ui->TreeViewExpandNode(m_propTree, nodeId);

    std::function<void(const std::string&)> dropMap = [&](const std::string& id) {
        auto mit = m_propTreeChildren.find(id);
        if (mit == m_propTreeChildren.end()) return;
        for (const auto& cid : mit->second) dropMap(cid);
        m_propTreeChildren.erase(mit);
    };
    std::unordered_set<std::string> oldSubtree;
    std::function<void(const std::string&)> collectOld = [&](const std::string& id) {
        oldSubtree.insert(id);
        auto mit = m_propTreeChildren.find(id);
        if (mit != m_propTreeChildren.end())
            for (const auto& cid : mit->second) collectOld(cid);
    };
    auto oldIt = m_propTreeChildren.find(nodeId);
    if (oldIt != m_propTreeChildren.end()) {
        const std::vector<std::string> oldChildren = oldIt->second;
        for (const auto& cid : oldChildren) collectOld(cid);
        for (const auto& cid : oldChildren) {
            m_ui->TreeViewRemoveNode(m_propTree, cid);
            dropMap(cid);
        }
        m_propTreeChildren[nodeId].clear();
    }
    // 以实际挂接集合为准：先移除旧子树编辑器，再按新子树成功挂接补回
    std::unordered_set<UIControlHandle> attachedNow = m_treeAttachedHandles;
    for (auto it = m_treeEditorNode.begin(); it != m_treeEditorNode.end();) {
        if (oldSubtree.count(it->second)) {
            attachedNow.erase(it->first);
            it = m_treeEditorNode.erase(it);
        } else {
            ++it;
        }
    }

    std::unordered_map<std::string, std::vector<const PropTreeSpecNode*>> byParent;
    for (const auto& s : specs) byParent[s.parent].push_back(&s);

    std::vector<const PropTreeSpecNode*> added;
    bool addFailed = false;
    std::function<void(const std::string&)> addChildren = [&](const std::string& parent) {
        auto it = byParent.find(parent);
        if (it == byParent.end()) return;
        for (const auto* s : it->second) {
            if (addFailed) return;
            if (!m_ui->TreeViewAddNode(m_propTree, s->parent, s->id, s->label, true)) {
                std::printf("[PropTree] AddNode failed id=%s parent=%s -> full rebuild\n",
                            s->id.c_str(), s->parent.c_str());
                addFailed = true;
                return;
            }
            m_propTreeChildren[s->parent].push_back(s->id);
            m_propTreeChildren[s->id].clear();
            if (s->editor.IsValid()) {
                attachPropTreeEditor(s->id, s->editor);
                if (m_treeEditorNode.count(s->editor.Handle()))
                    attachedNow.insert(s->editor.Handle());
            }
            added.push_back(s);
            addChildren(s->id);
        }
    };
    addChildren(nodeId);
    if (addFailed) {
        m_treeBuilding = false;
        buildPropertyTree();   // 部分子树失败 → 全量重建，避免缺失子树长期存在
        return;
    }

    for (const auto* s : added)
        if (!s->expanded) m_ui->TreeViewCollapseNode(m_propTree, s->id);
    if (!targetExpanded) m_ui->TreeViewCollapseNode(m_propTree, nodeId);
    m_treeBuilding = false;

    pruneTreeEditorSets(attachedNow);   // 被折叠移除的编辑器立即隐藏/恢复 caption

    m_propTree.SetBool(PropertyNames::kVisible, true);
    hideFlatRowsNotOnTree();
}

// 结构化：combo-box items 模型 → 行式文本（一行一项）。
static std::string comboItemsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("items") && ex["items"].is_array()) {
        for (const auto& it : ex["items"]) {
            std::string lab;
            if (it.is_object()) lab = it.value("label", "");
            else if (it.is_string()) lab = it.get<std::string>();
            if (lab.empty()) continue;
            if (!out.empty()) out += "\n";
            out += lab;
        }
    }
    return out;
}

// 结构化：status-bar items 模型 → 行式文本（一行一段"文本@属性..."；统一属性序）。
static std::string statusBarItemsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("items") && ex["items"].is_array()) {
        for (const auto& it : ex["items"]) {
            std::string t;
            if (it.is_object()) t = it.value("text", "");
            else if (it.is_string()) t = it.get<std::string>();
            if (t.empty()) continue;
            StructItemAttrs a;
            if (it.is_object()) {
                a.bg = it.value("background-color", "");
                a.hoverBg = it.value("hover-background-color", "");
                a.tc = it.value("text-color", "");
                a.fontSize = it.value("font-size", 0);
                a.fontName = it.value("font-name", "");
                a.sc = it.value("text-shadow", "");
                a.ox = it.value("text-shadow-offset-x", 1.0f);
                a.oy = it.value("text-shadow-offset-y", 1.0f);
            }
            std::string line = fieldEscape(t, "@");
            appendStructAttrs(line, a);
            if (!out.empty()) out += "\n";
            out += line;
        }
    }
    return out;
}

// 结构化：字段文本转义（'\' 与 special 字符前加 '\'）——与属性/单元格分隔消歧。
static std::string contextMenuItemsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (!ex.contains("items") || !ex["items"].is_array()) return out;
    for (const auto& it : ex["items"]) {
        if (!it.is_object()) continue;
        if (!out.empty()) out += "\n";
        if (it.value("type", "") == "separator") { out += "--"; continue; }
        out += fieldEscape(it.value("caption", ""), "@");
        const std::string sc = it.value("shortcut", "");
        if (!sc.empty()) out += "@" + fieldEscape(sc, "@");
    }
    return out;
}

static std::string fieldEscape(const std::string& s, const char* special) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        if (c == '\\' || strchr(special, c) != nullptr) out += '\\';
        out += c;
    }
    return out;
}

// 结构化：list-view columns 模型 → 行式文本（一行一列"标题@宽度@属性..."；统一属性序）。
static std::string listColumnsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("columns") && ex["columns"].is_array()) {
        for (const auto& it : ex["columns"]) {
            if (!it.is_object()) continue;
            StructItemAttrs a;
            a.bg = it.value("header-background", "");
            a.tc = it.value("header-color", "");
            a.fontSize = it.value("header-size", 0);
            a.fontName = it.value("header-font-name", "");
            a.sc = it.value("header-shadow", "");
            a.ox = it.value("header-shadow-offset-x", 1.0f);
            a.oy = it.value("header-shadow-offset-y", 1.0f);
            std::string line = fieldEscape(it.value("title", ""), "@");
            line += "@" + std::to_string((int)it.value("width", 100.0f));
            appendStructAttrs(line, a);
            if (!out.empty()) out += "\n";
            out += line;
        }
    }
    return out;
}

// P0-59：锚定 14 档（与 schema common.anchor enum 一致——含 fill 四边拉伸）
static const char* const kAnchorValues[14] = {
    "top-left", "top-center", "top-right", "mid-left", "center", "mid-right",
    "bottom-left", "bottom-center", "bottom-right",
    "top-stretch", "bottom-stretch", "left-stretch", "right-stretch", "fill",
};
static const char* const kAnchorLabels[14] = {
    u8"左上", u8"上中", u8"右上", u8"左中", u8"居中", u8"右中",
    u8"左下", u8"下中", u8"右下", u8"顶拉伸", u8"底拉伸", u8"左拉伸", u8"右拉伸",
    u8"填充（四边）",
};
// P0-59：布局模式 5 档
static const char* const kLayoutValues[5] = { "absolute", "h-flow", "v-flow", "anchor", "grid" };
static const char* const kLayoutLabels[5] = { u8"绝对", "h-flow", "v-flow", "anchor", "grid" };

// 结构化：list-view rows 模型 → 行式文本（一行一记录，单元格 | 分隔；
// 单元格"内容@属性..."统一属性序）。
static std::string listRowsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("rows") && ex["rows"].is_array()) {
        for (const auto& it : ex["rows"]) {
            if (!it.is_object()) continue;
            std::string line;
            if (it.contains("cells") && it["cells"].is_array())
                for (const auto& c : it["cells"]) {
                    std::string text;
                    StructItemAttrs a;
                    if (c.is_string()) {
                        text = c.get<std::string>();
                    } else if (c.is_object()) {
                        text = c.value("text", "");
                        a.bg = c.value("background-color", "");
                        a.hoverBg = c.value("hover-background-color", "");
                        a.tc = c.value("text-color", "");
                        a.fontSize = c.value("font-size", 0);
                        a.fontName = c.value("font-name", "");
                        a.sc = c.value("text-shadow", "");
                        a.ox = c.value("text-shadow-offset-x", 1.0f);
                        a.oy = c.value("text-shadow-offset-y", 1.0f);
                    }
                    std::string seg = fieldEscape(text, "|@");
                    appendStructAttrs(seg, a);
                    if (!line.empty()) line += "|";
                    line += seg;
                }
            if (!out.empty()) out += "\n";
            out += line;
        }
    }
    return out;
}

// 结构化：按未转义分隔符拆分（'\x' 序列整体保留——交由 fieldUnescape 还原）。
static std::vector<std::string> splitUnescaped(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            cur += s[i];
            cur += s[i + 1];
            ++i;
        } else if (s[i] == sep) {
            out.push_back(std::move(cur));
            cur.clear();
        } else {
            cur += s[i];
        }
    }
    out.push_back(std::move(cur));
    return out;
}
// 结构化：转义序列还原（'\\' 与 '\'+special → 原字符；其余 '\x' 保留——用户原始反斜杠不丢失）。
static std::string fieldUnescape(const std::string& s, const char* special) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() &&
            (s[i + 1] == '\\' || strchr(special, s[i + 1]) != nullptr)) {
            out += s[i + 1];
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

// 结构化：tree 标签转义（'\' 与 '@' 前加 '\'；标签首 '>' → '\>'）——层级标记/属性消歧。
static std::string treeLabelEscape(const std::string& s) {
    std::string out = fieldEscape(s, "@");
    if (!out.empty() && out[0] == '>') out.insert(out.begin(), '\\');
    return out;
}
static std::string treeLabelUnescape(const std::string& s) { return fieldUnescape(s, ">@"); }

// 结构化：tree-view items 模型 → 行式文本（层级 = 行首 '>' 数量，1 个/层；空格归标签；
// "标签@属性..."统一属性序）。
static std::string treeItemsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    std::function<void(const nlohmann::json&, int)> walk = [&](const nlohmann::json& arr, int depth) {
        if (!arr.is_array()) return;
        for (const auto& it : arr) {
            if (!it.is_object()) continue;
            if (!out.empty()) out += "\n";
            out.append((size_t)depth, '>');
            out += treeLabelEscape(it.value("label", ""));
            StructItemAttrs a;
            a.bg = it.value("background-color", "");
            a.hoverBg = it.value("hover-background-color", "");
            a.tc = it.value("text-color", "");
            a.fontSize = it.value("font-size", 0);
            a.fontName = it.value("font-name", "");
            a.sc = it.value("text-shadow", "");
            a.ox = it.value("text-shadow-offset-x", 1.0f);
            a.oy = it.value("text-shadow-offset-y", 1.0f);
            appendStructAttrs(out, a);
            if (it.contains("children")) walk(it["children"], depth + 1);
        }
    };
    if (ex.contains("items")) walk(ex["items"], 0);
    return out;
}

// 结构化：menu-bar menus 模型 → 行式文本（菜单行无 '>'；项 '>'×层级；'--' 分隔；
// 项"标题@快捷键"；标签转义）。
static std::string menusText(const ControlModel& m) {
    std::string out;
    std::function<void(const nlohmann::json&, int)> walk = [&](const nlohmann::json& items, int depth) {
        if (!items.is_array()) return;
        for (const auto& it : items) {
            if (!it.is_object()) continue;
            if (!out.empty()) out += "\n";
            out.append((size_t)depth, '>');
            if (it.value("type", "") == "separator") {
                out += "--";
            } else {
                out += menuLabelEscape(it.value("caption", ""));
                const std::string sc = it.value("shortcut", "");
                if (!sc.empty()) out += "@" + sc;
            }
            if (it.contains("items")) walk(it["items"], depth + 1);
        }
    };
    const auto& ex = m.props.extended;
    if (ex.contains("menus") && ex["menus"].is_array())
        for (const auto& mn : ex["menus"]) {
            if (!mn.is_object()) continue;
            if (!out.empty()) out += "\n";
            std::string line = menuLabelEscape(mn.value("caption", ""));
            StructItemAttrs a;   // 面板级属性（P0-72①：字号/字体名/阴影半径）
            if (mn.contains("font") && mn["font"].is_object()) {
                if (mn["font"].contains("size") && mn["font"]["size"].is_number())
                    a.fontSize = mn["font"]["size"].get<int>();
                if (mn["font"].contains("name") && mn["font"]["name"].is_string())
                    a.fontName = mn["font"]["name"].get<std::string>();
            }
            if (mn.contains("shadow-radius") && mn["shadow-radius"].is_number()) {
                a.radius = mn["shadow-radius"].get<float>();
                a.hasRadius = true;
            }
            appendStructAttrs(line, a);
            out += line;
            walk(mn.value("items", nlohmann::json::array()), 1);
        }
    return out;
}

// 结构化：tab-control tabs 模型 → 行式文本（一行一页签标题）。
static std::string tabsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("tabs") && ex["tabs"].is_array())
        for (const auto& t : ex["tabs"]) {
            if (!t.is_object()) continue;
            if (!out.empty()) out += "\n";
            out += t.value("title", "");
        }
    return out;
}

// 结构化：shape points 模型 → 行式文本（一行一点"x,y"）。
static std::string shapePointsText(const ControlModel& m) {
    std::string out;
    const auto& ex = m.props.extended;
    if (ex.contains("points") && ex["points"].is_array()) {
        for (const auto& p : ex["points"]) {
            if (!p.is_object()) continue;
            char b[48];
            std::snprintf(b, sizeof(b), "%g,%g", p.value("x", 0.0f), p.value("y", 0.0f));
            if (!out.empty()) out += "\n";
            out += b;
        }
    }
    return out;
}

// 结构化：按类型/键分发行式读取（combo/status/tree items、list columns/rows、shape points）。
static std::string structRowText(const ControlModel& m, const std::string& key) {
    if (m.props.type == "list-view")
        return key == "rows" ? listRowsText(m) : listColumnsText(m);
    if (m.props.type == "status-bar") return statusBarItemsText(m);
    if (m.props.type == "context-menu") return contextMenuItemsText(m);
    if (m.props.type == "tree-view") return treeItemsText(m);
    if (m.props.type == "shape" && key == "points") return shapePointsText(m);
    if (m.props.type == "menu-bar" && key == "menus") return menusText(m);
    if (m.props.type == "tab-control" && key == "tabs") return tabsText(m);
    return comboItemsText(m);
}

// P2 多选：类型 def 的键集（merged properties + colors@伪键）——共有属性交集过滤用。
static std::set<std::string> schemaKeySet(const nlohmann::json& defs, const std::string& type) {
    std::set<std::string> keys;
    if (!defs.contains(type)) return keys;
    const auto& d = defs[type];
    if (!d.contains("properties")) return keys;
    nlohmann::json merged = d["properties"];
    const auto& common = defs["common"]["properties"];
    for (auto it = common.begin(); it != common.end(); ++it)
        if (!merged.contains(it.key())) merged[it.key()] = it.value();
    for (auto it = merged.begin(); it != merged.end(); ++it) {
        if (it.key() == "colors") {
            for (const auto& [grpName, states] : resolveColorGroups(defs, d))
                keys.insert("colors@" + grpName);
        } else {
            keys.insert(it.key());
        }
    }
    return keys;
}

// 动态行池：同种类行跨类型复用（隐藏不销毁——内存换性能；仅首次创建走引擎 CreateX）。
// 首次某 kind → create 创建并入容器/入库；再次 → 取出复用（可见置真），调用方随后
// 重设 rect/样式/回调（回调覆盖注册；闭包按当前选中重绑）。未用行由 hideUnusedPoolRows 隐藏。
Control CanvasPane::takePoolRow(const std::string& kind, const std::function<Control()>& create) {
    auto it = m_rowPool.find(kind);
    if (it != m_rowPool.end() && it->second.IsValid()) {
        m_rowPoolUsed.insert(kind);
        it->second.SetBool(PropertyNames::kVisible, true);
        return it->second;
    }
    Control c = create();
    if (c.IsValid()) {
        // 动态行统一 18 号字（与属性面板分组标题一致；不支持的控件静默忽略）
        c.SetInt(PropertyNames::kFontSize, 18);
        m_propDynamic.AddChild(c);   // 仅首次创建入容器
        m_rowPool[kind] = c;
        m_rowPoolUsed.insert(kind);
    }
    return c;
}

// 本趟未使用的池行隐藏（常驻保留——下次同类直接复用）
void CanvasPane::hideUnusedPoolRows() {
    for (auto& [kind, c] : m_rowPool)
        if (m_rowPoolUsed.count(kind) == 0 && c.IsValid())
            c.SetBool(PropertyNames::kVisible, false);
}

// 选中控件 → 按 schema 类型生成动态属性行（label 行 + 编辑控件行）。
// 支持 string(EditBox)/number·integer(NUD)/boolean(CheckBox)；嵌套对象、枚举、
// 布局资源类（rect/actors/luotiAni…）首版跳过。
// 布局自管（absolute）：Panel::addControl 不触发 v-flow reflow（仅 Bench 会），
// 初始叠放根因——行 y 手动累加；底部 ScrollBar 做"窗口滚动"（超界行隐藏，
// 等效裁剪——引擎 panel 无裁剪能力）。
// 行池复用：切换控件不销毁行——未用行隐藏、复用行重排+刷值（仅首次创建慢）。
// 画布设置对话框（P0-84 绕过）：对话框输入通道已证可用（同资源弹窗）；引擎修复
// 画布行内联输入后本对话框可保留为便捷入口（不影响）。
void CanvasPane::ShowBenchSettingsDialog() {
    if (!m_ui) return;
    if (!m_benchDlg.IsValid()) {
        m_benchDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 380, 190);
        if (!m_benchDlg.IsValid()) return;
        auto lbI = m_ui->CreateLabel(u8"画布 id", 16.0f, 20, 24, 70, 26);
        m_benchDlgId = m_ui->CreateEditBox(100, 24, 250, 26);
        auto lbT = m_ui->CreateLabel(u8"窗口标题", 16.0f, 20, 64, 70, 26);
        m_benchDlgTitle = m_ui->CreateEditBox(100, 64, 250, 26);
        m_benchDlg.AddChild(lbI);
        m_benchDlg.AddChild(m_benchDlgId);
        m_benchDlg.AddChild(lbT);
        m_benchDlg.AddChild(m_benchDlgTitle);
        m_benchDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            if (e.GetCloseResult() != 1) return;   // 取消
            const std::string rawId = m_benchDlgId.IsValid()
                ? m_benchDlgId.GetString(PropertyNames::kTextContent) : "";
            const std::string title = m_benchDlgTitle.IsValid()
                ? m_benchDlgTitle.GetString(PropertyNames::kTextContent) : "";
            std::string id;
            for (char c : rawId)
                if (!std::isspace((unsigned char)c)) id += c;   // 空白（含换行）全移除
            bool idOk = true;
            if (id == "@bench") idOk = false;
            for (auto& it : m_items)
                if (it.model && it.model->props.id == id) idOk = false;
            if (!id.empty() && !idOk) {
                setStatusHint(u8"画布 id 未修改（空白/重复/保留键）：" + id);
            } else if (!id.empty() && id != m_benchId) {
                const std::string oldBench = m_benchId;
                for (auto& [menuId, targetId] : m_contextMenuTargets)
                    if (targetId == oldBench) targetId = id;
                m_benchId = id;
                syncTreeRename("@bench", benchTreeNodeLabel());
                commitUndo("bench-id");   // F2.5：对话框 id 编辑
                setStatusHint(u8"画布 id 已改为：" + id);
            }
            if (title != m_benchTitle) {
                m_benchTitle = title;
                commitUndo("bench-title");   // F2.5：对话框标题编辑
            }
            setStatusHint(u8"画布属性已更新（id / 标题）");
            rebuildDynamicRows();   // 行显示同步
        });
        m_benchDlg.SetBool(PropertyNames::kVisible, 0);   // 首开即关（复用）
    }
    m_benchDlgId.SetString(PropertyNames::kTextContent, m_benchId);
    m_benchDlgTitle.SetString(PropertyNames::kTextContent, m_benchTitle);
    m_benchDlg.SetBool(PropertyNames::kVisible, 1);
}

// 画布（Bench）属性动态行：类型 / id（代码引用）/ 窗口标题 / 缩放模式 / 背景色
// （alpha 支持——00 透明：不填充透出底层，游戏场景 UI 叠加）。行池前缀 "bench:"。
void CanvasPane::buildBenchRows() {
    const UIRect box = m_propDynamic.GetRect();
    const float viewH = box.h, barW = kPropBarW;
    if (!m_dynScroll.IsValid()) {
        m_dynScroll = m_ui->CreateScrollBar(box.w - barW, 0.0f, barW, viewH, 0);
        m_dynScroll.SetFloat(PropertyNames::kRangeMin, 0.0f);
        m_dynScroll.SetFloat(PropertyNames::kPageSize, viewH);
        m_dynScroll.SetFloat(PropertyNames::kStepSize, kPropCheckH);
        m_dynScroll.SetCallback(PropertyNames::kEventPositionChanged,
                                [this](const Event& e) { applyDynScroll(e.GetValueChanged()); });
        m_propDynamic.AddChild(m_dynScroll);
    }
    m_dynScroll.SetBool(PropertyNames::kVisible, true);
    m_schemaTarget = Control();
    m_schemaType.clear();
    const float rowW = box.w - kPropRowInset;
    const float lblFont = kPropLblFont, lblH = kPropLblH, ctlH = kPropCtlH,
          gapLbl = kPropGapLbl, rowGap = kPropRowGap;
    float y = kPropInsetX;
    int rows = 0;
    std::string genKeys;
    auto makeLabel = [&](const std::string& label) {
        Control lb = takePoolRow("bench:lbl:" + label, [&] {
            return m_ui->CreateLabel(label, lblFont, 0, 0, rowW, lblH);
        });
        lb.SetColor(PropertyNames::kText, UIColor{0x90, 0x90, 0x90, 255});
        lb.SetRect(kPropInsetX, y, rowW, lblH);
        m_dynamicRows.push_back(lb);
        m_dynamicRowY.push_back(y);
        y += lblH + gapLbl;
    };
    // 快路径：行集已建 → 仅刷值（同控件行池口径）
    if (m_rowsBuiltSig == "bench" && !m_rowRefreshers.empty()) {
        m_propSync = true;
        for (auto& fn : m_rowRefreshers)
            if (fn) fn();
        m_propSync = false;
        applyDynScroll(m_dynScroll.GetFloat(PropertyNames::kValue));
        return;
    }
    m_rowPoolUsed.clear();   // 切到画布：隐藏上一控件留下的池行（防重叠 ✗）
    hideUnusedPoolRows();
    m_rowsBuiltSig = "bench";
    // 类型行
    {
        Control lb = takePoolRow("bench:type", [&] {
            return m_ui->CreateLabel(u8"画布（Bench）", kPropLblFont, 0, 0, rowW, kPropLblH);
        });
        lb.SetColor(PropertyNames::kText, UIColor{0xE8, 0xE8, 0xE8, 255});
        lb.SetRect(kPropInsetX, y, rowW, kPropLblH);
        m_dynamicRows.push_back(lb);
        m_dynamicRowY.push_back(y);
        y += kPropLblH + kPropRowGap;
        ++rows;
        genKeys += " [画布]";
    }
    // 文本行（id / 标题）共用样式
    auto makeTextRow = [&](const std::string& kind, const std::string& label,
                           const std::function<std::string()>& get,
                           const std::function<void(const std::string&)>& set) {
        makeLabel(label);
        Control ta = takePoolRow(kind, [&] {
            return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
        });
        ta.SetRect(kPropInsetX, y, rowW, kPropCtlH);
        ta.SetStateColor(PropertyNames::kBackground,
                         UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
        ta.SetStateColor(PropertyNames::kText,
                         UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
        ta.SetStateColor(PropertyNames::kBorder,
                         UIStateColor{kPropPanelBorder, kPropPanelBorderFocus, kPropPanelBorderFocus, kPropPanelBorder});
        ta.SetString(PropertyNames::kTextContent, get());
        m_rowRefreshers.push_back([ta, get]() mutable {
            ta.SetString(PropertyNames::kTextContent, get());
        });
        ta.SetCallback(PropertyNames::kEventTextChanged, [this, get, set](const Event& e) {
            if (m_propSync) return;
            const std::string v = sanitizePropValue("caption", e.GetTextChanged());
            if (v == get()) return;
            set(v);
        });
        m_dynamicRows.push_back(ta);
        m_dynamicRowY.push_back(y);
        y += kPropCtlH + rowGap;
        ++rows;
    };
    makeTextRow("bench:id", u8"画布 id（代码引用）",
                [this]() { return m_benchId; },
                [this](const std::string& v) {
                    std::string t = v;
                    const auto b = t.find_first_not_of(" \t");
                    const auto e2 = t.find_last_not_of(" \t");
                    t = (b == std::string::npos) ? std::string() : t.substr(b, e2 - b + 1);
                    bool ok = true;
                    for (char c : t)
                        if (std::isspace((unsigned char)c)) ok = false;
                    if (ok)
                        for (auto& it : m_items)
                            if (it.model && it.model->props.id == t) ok = false;
                    if (!ok) {
                        setStatusHint(u8"画布 id 未修改（空白/与控件重复）：" + t);
                        return;
                    }
                    const std::string oldBench = m_benchId;
                    for (auto& [menuId, targetId] : m_contextMenuTargets)
                        if (targetId == oldBench) targetId = t;
                    m_benchId = t;
                    syncTreeRename("@bench", benchTreeNodeLabel());   // 树根节点显示 Bench 控件 id
                    commitUndo("bench-id");   // F2.5：画布 id（编辑完成 0.7s 合并）
                    setStatusHint(u8"画布 id 已改为：" + t);
                });
    makeTextRow("bench:title", u8"窗口标题",
                [this]() { return m_benchTitle; },
                [this](const std::string& v) { m_benchTitle = v; commitUndo("bench-title"); });
    // P0-84 绕过：对话框输入通道（已证可用）——提供 id/标题 的可用编辑入口
    {
        makeLabel(u8"画布设置");
        Control b = takePoolRow("bench:dlg", [&] {
            return m_ui->CreateButton(u8"画布设置…（id / 窗口标题）", kPropInsetX, y, rowW, kPropCtlH);
        });
        b.SetRect(kPropInsetX, y, rowW, kPropCtlH);
        b.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            ShowBenchSettingsDialog();
        });
        m_dynamicRows.push_back(b);
        m_dynamicRowY.push_back(y);
        y += kPropCtlH + rowGap;
        ++rows;
        genKeys += " dlg";
    }
    // 缩放模式（off/fit/stretch；导出 viewport.scale-mode——预览/应用生效）
    {
        makeLabel(u8"缩放模式");
        Control cb = takePoolRow("bench:scale", [&] {
            Control c = m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
            m_ui->ComboBoxAddItem(c, "off", "0");
            m_ui->ComboBoxAddItem(c, "fit", "1");
            m_ui->ComboBoxAddItem(c, "stretch", "2");
            return c;
        });
        cb.SetRect(kPropInsetX, y, rowW, ctlH);
        cb.SetInt(PropertyNames::kSelectedIndex, m_benchScaleMode);
        m_rowRefreshers.push_back([this, cb]() mutable {
            cb.SetInt(PropertyNames::kSelectedIndex, m_benchScaleMode);
        });
        cb.SetCallback(PropertyNames::kEventSelectionChanged, [this, cb](const Event&) mutable {
            if (m_propSync) return;
            const int idx = cb.GetInt(PropertyNames::kSelectedIndex);
            if (idx < 0 || idx > 2) return;
            m_benchScaleMode = idx;
            commitUndo("bench-scale");   // F2.5
            setStatusHint(idx == 0 ? u8"缩放模式：off（画布跟随窗口）"
                          : idx == 1 ? u8"缩放模式：fit（等比居中）"
                                     : u8"缩放模式：stretch（拉伸铺满）");
        });
        m_dynamicRows.push_back(cb);
        m_dynamicRowY.push_back(y);
        y += ctlH + rowGap;
        ++rows;
        genKeys += " scale-mode";
    }
    // 背景色（ColorPicker 含 alpha；00 透明 = 不填充/透出底层——游戏场景 UI 叠加）
    {
        makeLabel(u8"背景色（alpha=00 透明）");
        char hex[12];
        std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X",
                      m_benchBg.r, m_benchBg.g, m_benchBg.b, m_benchBg.a);
        Control cp = takePoolRow("bench:bg", [&] {
            return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, hex);
        });
        cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
        cp.SetString(PropertyNames::kColor, hex);
        cp.SetString(PropertyNames::kTextContent, hex);
        m_rowRefreshers.push_back([this, cp]() mutable {
            char h2[12];
            std::snprintf(h2, sizeof(h2), "#%02X%02X%02X%02X",
                          m_benchBg.r, m_benchBg.g, m_benchBg.b, m_benchBg.a);
            cp.SetString(PropertyNames::kColor, h2);
            cp.SetString(PropertyNames::kTextContent, h2);
        });
        cp.SetCallback(PropertyNames::kEventColorChanged, [this](const Event& e) {
            if (m_propSync) return;
            m_benchBg = e.GetChangedColor();
            applyBenchBackground();
            commitUndo("bench-bg");   // F2.5：颜色编辑（0.7s 合并）
        });
        m_fixedWidthRows.insert(m_dynamicRows.size());
        m_dynamicRows.push_back(cp);
        m_dynamicRowY.push_back(y);
        y += ctlH + rowGap;
        ++rows;
        genKeys += " background";
    }
    hideUnusedPoolRows();
    m_dynScrollMax = (y + kPropInsetX) - viewH;
    if (m_dynScrollMax < 0) m_dynScrollMax = 0;
    m_dynScroll.SetFloat(PropertyNames::kRangeMax, m_dynScrollMax > 0 ? m_dynScrollMax : 1.0f);
    m_dynScroll.SetFloat(PropertyNames::kValue, 0.0f);
    m_dynScroll.SetBool(PropertyNames::kVisible, m_dynScrollMax > 0);
    applyDynScroll(0.0f);
}

// 画布背景 → 网格瓦片底色（WYSIWYG：纸面=设计区、底色=Bench 背景、网格线取对比色）。
void CanvasPane::applyBenchBackground() {
    rebuildGridTile();
}

// C3：组件实例 props 动态行——按声明 type 生成 文本/数字/勾选/颜色 行
// 走行池复用：切换控件仅隐藏旧行，不销毁（销毁随界面/程序结束 ✗）
void CanvasPane::buildComponentPropRows(ControlModel& m) {
    m_rowsBuiltSig.clear();
    m_rowPoolUsed.clear();
    hideUnusedPoolRows();
    const UIRect box = m_propDynamic.GetRect();
    const float rowW = box.w - kPropRowInset;
    const float viewH = box.h, barW = kPropBarW;
    if (!m_dynScroll.IsValid()) {
        m_dynScroll = m_ui->CreateScrollBar(box.w - barW, 0.0f, barW, viewH, 0);
        if (m_dynScroll.IsValid()) {
            m_dynScroll.SetFloat(PropertyNames::kRangeMin, 0.0f);
            m_dynScroll.SetFloat(PropertyNames::kPageSize, viewH);
            m_dynScroll.SetFloat(PropertyNames::kStepSize, kPropCheckH);
            m_dynScroll.SetCallback(PropertyNames::kEventPositionChanged,
                                    [this](const Event& e) { applyDynScroll(e.GetValueChanged()); });
            m_propDynamic.AddChild(m_dynScroll);
        }
    }
    float y = kPropInsetX;
    auto label = [&](const std::string& key, const std::string& text) {
        Control lb = takePoolRow(key, [&] {
            return m_ui->CreateLabel(text, kPropLblFont, kPropInsetX, y, rowW, kPropLblH);
        });
        lb.SetRect(kPropInsetX, y, rowW, kPropLblH);
        lb.SetString(PropertyNames::kCaption, text);
        lb.SetColor(PropertyNames::kText, UIColor{ 0x90, 0x90, 0x90, 255 });
        m_compPropRows.push_back(lb);
        m_dynamicRows.push_back(lb);
        m_dynamicRowY.push_back(y);
        y += kPropLblH + kPropGapLbl;
    };
    label("comp:title", u8"[组件] " + m.props.type);
    // 组件实例 id（与普通控件同口径：代码引用；回车/移开/500ms 提交 ✗）
    if (m_selIds.size() == 1) {
        if (ControlModel* mm = findModel(m_selectedId)) {
            label("comp:idlabel", u8"控件 id（代码引用）");
            Control ta = takePoolRow("comp:id", [&] {
                return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
            });
            ta.SetRect(kPropInsetX, y, rowW, kPropCtlH);
            ta.SetStateColor(PropertyNames::kBackground,
                             UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
            ta.SetStateColor(PropertyNames::kText,
                             UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
            ta.SetStateColor(PropertyNames::kBorder,
                             UIStateColor{kPropPanelBorder, kPropPanelBorderFocus,
                                          kPropPanelBorderFocus, kPropPanelBorder});
            ta.SetString(PropertyNames::kTextContent,
                         (m_idRenamePending && m_idRenameTarget == m_selectedId)
                             ? m_idRenameText : mm->props.id);
            ta.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
                if (m_propSync) return;
                ControlModel* m2 = findModel(m_selectedId);
                if (!m2) return;
                const std::string v = e.GetTextChanged();
                if (v == m2->props.id) { m_idRenamePending = false; return; }
                m_idRenameTarget = m_selectedId;
                m_idRenameText = v;
                m_idRenamePending = true;
                bool validCandidate = !v.empty() && v != "@bench";
                for (char c : v)
                    if (std::isspace((unsigned char)c)) validCandidate = false;
                if (validCandidate)
                    for (auto& it : m_items)
                        if (it.model && it.model->props.id == v) validCandidate = false;
                m_idRenameDeadline = validCandidate
                    ? std::chrono::steady_clock::now() + std::chrono::milliseconds(500)
                    : std::chrono::steady_clock::time_point::max();
            });
            ta.SetCallback(PropertyNames::kEventEnter, [this](const Event&) {
                commitPendingIdRename();
            });
            m_idRenameEdit = ta;
            m_compPropRows.push_back(ta);
            m_dynamicRows.push_back(ta);
            m_dynamicRowY.push_back(y);
            y += kPropCtlH + kPropRowGap;
        }
    }
    const auto& decl = m_components[m.props.type].value("props", nlohmann::json::object());
    const auto& cur = m.props.extended.value("props", nlohmann::json::object());
    if (decl.is_object()) {
        for (auto it = decl.begin(); it != decl.end(); ++it) {
            const std::string pname = it.key();
            if (!it.value().is_object()) continue;   // 损坏的声明项跳过（防 get<bool> 抛 ✗）
            const std::string ptype = it.value().value("type", std::string("string"));
            label("comp:lbl:" + pname, pname + "（" + ptype + "）");
            if (ptype == "bool") {
                bool v = false;
                if (cur.contains(pname) && cur[pname].is_boolean())
                    v = cur[pname].get<bool>();
                else if (it.value().contains("default") && it.value()["default"].is_boolean())
                    v = it.value()["default"].get<bool>();
                Control cb = takePoolRow("comp:check:" + pname, [&] {
                    return m_ui->CreateCheckBox("", kPropInsetX, y, 24, kPropCheckH);
                });
                cb.SetRect(kPropInsetX, y, 24, kPropCheckH);
                cb.SetBool(PropertyNames::kTriState, false);
                cb.SetInt(PropertyNames::kCheckState, v ? 1 : 0);
                cb.SetCallback(PropertyNames::kEventCheckChanged,
                               [this, pname](const Event& e) {
                    ControlModel* mm = findModel(m_selectedId);
                    if (!mm) return;
                    mm->props.extended["props"][pname] = (e.GetCheckState() != 0);
                    commitUndo("comp:prop:" + pname);
                    expandComponentGhosts(mm->props.id);   // C4：改值即见 ✓
                });
                m_compPropRows.push_back(cb);
                m_dynamicRows.push_back(cb);
                m_dynamicRowY.push_back(y);
            } else {
                std::string v;
                if (ptype == "number") {
                    double dv = 0.0;
                    if (cur.contains(pname) && cur[pname].is_number())
                        dv = cur[pname].get<double>();
                    else if (it.value().contains("default") && it.value()["default"].is_number())
                        dv = it.value()["default"].get<double>();
                    std::ostringstream os;
                    os << dv;
                    v = os.str();
                } else {
                    v = cur.contains(pname) && cur[pname].is_string()
                        ? cur[pname].get<std::string>()
                        : (it.value().contains("default") && it.value()["default"].is_string()
                               ? it.value()["default"].get<std::string>() : std::string());
                }
                // 颜色型字符串 prop（#/无# 6/8 位 hex）→ 取色器（改色即见 ✗）
                std::string hx = v;
                if (!hx.empty() && hx[0] == '#') hx = hx.substr(1);
                bool isColorVal = (ptype == "string") &&
                                  (hx.size() == 6 || hx.size() == 8) && !hx.empty();
                for (char ch : hx)
                    if (!std::isxdigit((unsigned char)ch)) isColorVal = false;
                if (isColorVal) {
                    char pickHex[12];
                    std::snprintf(pickHex, sizeof(pickHex), "#%s", hx.c_str());
                    Control pk = takePoolRow("comp:color:" + pname, [&] {
                        return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW,
                                                       kPropCtlH, pickHex);
                    });
                    pk.SetRect(kPropInsetX, y, kColorRowW, kPropCtlH);
                    pk.SetString(PropertyNames::kColor, pickHex);
                    pk.SetString(PropertyNames::kTextContent, pickHex);
                    pk.SetCallback(PropertyNames::kEventColorChanged,
                                   [this, pname](const Event& e) {
                        ControlModel* mm = findModel(m_selectedId);
                        if (!mm) return;
                        const UIColor cv = e.GetChangedColor();
                        char h[12];
                        std::snprintf(h, sizeof(h), "#%02X%02X%02X%02X",
                                      cv.r, cv.g, cv.b, cv.a);
                        mm->props.extended["props"][pname] = h;
                        commitUndo("comp:prop:" + pname);
                        const std::string tmpl = m_components.contains(mm->props.type)
                            ? m_components[mm->props.type].value(
                                  "template", nlohmann::json::object()).dump()
                            : std::string();
                        if (tmpl.find("{{" + pname + "}}") == std::string::npos)
                            setStatusHint(u8"模板未引用 {{" + pname +
                                          u8"}}：该颜色不会影响实例（模板颜色槽点 fx 绑定）");
                        expandComponentGhosts(mm->props.id);
                    });
                    m_compPropRows.push_back(pk);
                    m_dynamicRows.push_back(pk);
                    m_dynamicRowY.push_back(y);
                    m_fixedWidthRows.insert(m_dynamicRows.size() - 1);
                    y += kPropCtlH + kPropRowGap;
                    continue;
                }
                const std::string ek = ptype == "number" ? "comp:num:" + pname
                                                         : "comp:edit:" + pname;
                Control eb = takePoolRow(ek, [&] {
                    return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
                });
                eb.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                eb.SetString(PropertyNames::kTextContent, v);
                eb.SetString(PropertyNames::kPlaceholder,
                             ptype == "number" ? u8"数字（如 16）" : std::string());
                eb.SetCallback(PropertyNames::kEventTextChanged,
                               [this, pname, ptype](const Event& e) {
                    ControlModel* mm = findModel(m_selectedId);
                    if (!mm) return;
                    const std::string t = e.GetTextChanged();
                    if (ptype == "number") {
                        try { mm->props.extended["props"][pname] = std::stod(t); }
                        catch (...) { return; }   // 非法数字不写
                    } else {
                        mm->props.extended["props"][pname] = t;
                    }
                    commitUndo("comp:prop:" + pname);
                    expandComponentGhosts(mm->props.id);   // C4：改值即见 ✓
                });
                m_compPropRows.push_back(eb);
                m_dynamicRows.push_back(eb);
                m_dynamicRowY.push_back(y);
            }
            y += kPropCtlH + kPropRowGap;
        }
    }
    m_dynScrollMax = (y + kPropInsetX) - viewH;
    if (m_dynScrollMax < 0) m_dynScrollMax = 0;
    if (m_dynScroll.IsValid()) {
        m_dynScroll.SetFloat(PropertyNames::kRangeMax, m_dynScrollMax > 0 ? m_dynScrollMax : 1.0f);
        m_dynScroll.SetFloat(PropertyNames::kValue, 0.0f);
        m_dynScroll.SetBool(PropertyNames::kVisible, m_dynScrollMax > 0);
    }
    applyDynScroll(0.0f);
}

// Shape 顶层属性 → 图形类型生效性（引擎 Shape::draw 语义）。
// 不生效的行不生成：避免用户改半径/环宽/填充却看不到任何变化（用户反馈）。
static bool shapeKeyApplies(const std::string& kind, const std::string& key) {
    if (key != "fill" && key != "stroke" && key != "line-width" &&
        key != "radius" && key != "ring-width" && key != "points")
        return true;                      // 通用/自定义键不受限
    if (kind == "filled-rect") return key == "fill";
    if (kind == "rect")
        return key != "radius" && key != "ring-width" && key != "points";
    if (kind == "round-rect")
        return key != "ring-width" && key != "points";
    if (kind == "circle" || kind == "ellipse")
        return key != "radius" && key != "points";
    if (kind == "polyline")
        return key == "stroke" || key == "line-width" || key == "points";
    if (kind == "polygon")
        return key == "fill" || key == "stroke" || key == "line-width" || key == "points";
    return true;                          // 未知类型：全部保留
}

// 多图元模式下不再使用的顶层单图元字段（primitives 非空时直接隐藏）。
static bool shapeSinglePrimKey(const std::string& key) {
    return key == "shape" || key == "fill" || key == "stroke" ||
           key == "line-width" || key == "radius" || key == "ring-width" ||
           key == "points";
}

// 图形类型提示（属性面板"图形类型"行下方一行说明——当前类型哪些属性真正生效）
static std::string shapeKindHint(const std::string& kind) {
    if (kind == "filled-rect") return u8"生效：填充（无描边/线宽）";
    if (kind == "rect")        return u8"生效：填充/描边/线宽";
    if (kind == "round-rect")  return u8"生效：填充/描边/线宽/半径";
    if (kind == "circle" || kind == "ellipse") return u8"生效：填充/描边/线宽/环宽";
    if (kind == "polyline")    return u8"生效：描边/线宽/points（≥2 点）";
    if (kind == "polygon")     return u8"生效：填充/描边/线宽/points（≥3 点）";
    return u8"生效：填充/描边/线宽";
}

void CanvasPane::rebuildDynamicRows() {
    // processPending 会先填 m_treeDeltas；直接重建（选中变化等）丢弃未应用的树增量
    if (m_treeDeltas.empty()) m_pendingTreeDeltas.clear();
    struct TreeDeltaReset {
        std::vector<std::string>& v;
        ~TreeDeltaReset() { v.clear(); }
    } treeDeltaReset{ m_treeDeltas };
    m_compPropRows.clear();   // 行池复用：仅隐藏，不销毁（销毁随界面/程序结束 ✗）
    m_dynamicRows.clear();
    m_dynamicRowY.clear();
    m_fixedWidthRows.clear();
    m_captionEditor = Control();
    m_schemaTarget = Control();
    m_schemaTargets.clear();
    m_rowRefreshers.clear();
    m_rowPoolUsed.clear();
    if (!m_propDynamic.IsValid()) return;
    // 切换选中/行集：滚动复位（沿用上一选中滚动值会让新行上移到固定区 → 重叠 ✗）
    if (m_dynScroll.IsValid()) m_dynScroll.SetFloat(PropertyNames::kValue, 0.0f);
    if (m_benchSelected) {
        m_treePropsActive = false;
        setPropTreeMode(false);
        buildBenchRows();
        return;   // 画布（Bench）行集
    }
    const ControlModel* m = findModel(m_selectedId);
    if (!m) {   // 未选中：动态区留空（滚动条一并隐藏；池行全隐藏不销毁）
        m_treePropsActive = false;
        setPropTreeMode(false);
        if (m_dynScroll.IsValid()) m_dynScroll.SetBool(PropertyNames::kVisible, false);
        m_rowsBuiltSig.clear();
        m_schemaTargets.clear();
        hideUnusedPoolRows();
        return;
    }
    PlacedControl* pc = placedById(m->props.id);
    if (!pc || !pc->ctl.IsValid()) { hideUnusedPoolRows(); return; }
    if (isComponentType(m->props.type)) {   // 组件实例：props 动态行（输入/勾选 ✗）
        m_treePropsActive = false;
        setPropTreeMode(false);
        buildComponentPropRows(*const_cast<ControlModel*>(m));
        return;
    }
    // 普通控件：树行模式（bench/组件仍走原平铺行）；树创建失败则回退平铺
    ensurePropTree();
    m_treePropsActive = m_propTree.IsValid();
    setPropTreeMode(m_treePropsActive);
    if (!m_schema) { hideUnusedPoolRows(); return; }

    const auto& defs = (*m_schema)["$defs"];
    if (!defs.contains(m->props.type)) { hideUnusedPoolRows(); return; }
    const nlohmann::json& def = defs[m->props.type];
    if (!def.contains("properties")) { hideUnusedPoolRows(); return; }

    // P2 多选：批量写目标（全部选中；读回/回填以主选为准）+ 行集签名含全部类型
    m_schemaTargets.clear();
    std::string typeSig;
    for (const auto& id : m_selIds) {
        PlacedControl* t = placedById(id);
        if (!t || !t->ctl.IsValid()) continue;
        m_schemaTargets.push_back(t->ctl);
        if (!typeSig.empty()) typeSig += ",";
        typeSig += t->model->props.type;
    }
    // Shape：图形类型参与行集签名（圆/多边形/折线的可选属性集不同——切换即重建行）
    if (m->props.type == "shape" && m_selIds.size() == 1 && pc->ctl.IsValid()) {
        typeSig += "|" + pc->ctl.GetEnum(PropertyNames::kShape);
        // 多图元：图元数量/类型/数值都参与签名——切换选中即显示对应值（免逐行 refresher）
        typeSig += "|pr:" +
            m->props.extended.value("primitives", nlohmann::json::array()).dump();
    }
    if (m_schemaTargets.empty()) return;

    // E 方案快路径：同类型行集相同（schema 确定）——跳过销毁重建，仅执行各行
    // 刷值闭包（读选中控件当前值回填行显示，毫秒级）；P2 多选签名含全部类型
    if (m_rowsBuiltSig == typeSig && !m_rowRefreshers.empty() &&
        m_treeDeltas.empty() &&
        (!m_treePropsActive || m_propTree.IsValid())) {
        m_schemaTarget = pc->ctl;
        m_propSync = true;   // 程序化回填不触发联动回调
        for (auto& fn : m_rowRefreshers)
            if (fn) fn();
        m_propSync = false;
        if (m_treePropsActive) {
            m_propTree.SetBool(PropertyNames::kVisible, true);
            if (m_dynScroll.IsValid()) m_dynScroll.SetBool(PropertyNames::kVisible, false);
        } else {
            applyDynScroll(m_dynScroll.GetFloat(PropertyNames::kValue));
        }
        return;
    }

    // 行创建阶段统一静默：复用池控件回填值会触发 change 回调（旧值→新值），
    // 不放行会写回相同值并产生虚假撤销/脏标记（多图元行尤其明显）。
    const bool prevPropSync = m_propSync;
    m_propSync = true;

    // 合并 common（allOf $ref）与类型自有属性
    // （P0-26 重构后 common 仅真通用键：id/enabled/visible/margin/scale/rect 等）
    nlohmann::json merged = def["properties"];
    const auto& commonProps = defs["common"]["properties"];
    for (auto it = commonProps.begin(); it != commonProps.end(); ++it)
        if (!merged.contains(it.key())) merged[it.key()] = it.value();

    // 跳过：布局/资源/嵌套复杂对象/事件类；caption/enabled/visible 固定区已有
    // （schema 键名已统一 kebab——skip 名单同步 kebab）
    static const char* kSkip[] = {
        "type", "name", "rect", "scale", "margin",   // layout/anchor 走定制行（P0-59）；id 走重命名定制行
        "events", "context-menu", "actors", "luotiAni", "caption-label",
        "file", "resourceId", "providerName",   // 解析期键（引擎无运行时 setter）
        "match-parent-rect", "debug-draw",
        "expand", "offset", "size", "style", "alignment",
        "check-state", "vertical-align", "popup", "position",
        "caption", "enabled", "visible",
        "font-file", "font-resource",   // 资源路径类（border-visible 已随 P0-26 视觉组下放启用）
        "flow-weight",                                     // 布局权重（画布自由布局无意义）
        "col", "colSpan", "row", "rowSpan", "gap", "padding",   // 容器布局键
    };

    const UIRect box = m_propDynamic.GetRect();    // 容器实际尺寸（v-flow 排布后）
    const float viewH = box.h, barW = kPropBarW;
    const float viewRowsH = viewH;                 // 行区全高（滚动条浮于右侧）

    // 滚动条：首次创建常驻（orientation=0 垂直；position-changed → applyDynScroll）
    if (!m_dynScroll.IsValid()) {
        m_dynScroll = m_ui->CreateScrollBar(box.w - barW, 0.0f, barW, viewH, 0);
        m_dynScroll.SetFloat(PropertyNames::kRangeMin, 0.0f);
        m_dynScroll.SetFloat(PropertyNames::kPageSize, viewRowsH);
        m_dynScroll.SetFloat(PropertyNames::kStepSize, kPropCheckH);
    m_dynScroll.SetCallback(PropertyNames::kEventPositionChanged,
                            [this](const Event& e) { applyDynScroll(e.GetValueChanged()); });
    m_propDynamic.AddChild(m_dynScroll);
    // 容器级滚轮（引擎 Panel mouse-wheel 事件，载荷 floatVal=scrollY：+1 上/-1 下）：
    // 最近订阅者消费——动态区内由 propDynamic、面板其他区域由 tabProperty（App 接线）
    m_propDynamic.SetCallback(PropertyNames::kEventMouseWheel, [this](const Event& e) {
        ScrollDynamicBy(e.GetValueChanged());
    });
    }
    m_dynScroll.SetBool(PropertyNames::kVisible, true);

    m_schemaTarget = pc->ctl;
    m_schemaType = m->props.type;
    // 无文字概念的控件（图片/动画）：固定区 caption 行隐藏（背景色行已退役——
    // 背景色统一走动态区 colors.background.normal 色槽）
    const bool noText = (m_schemaType == "image" || m_schemaType == "animation");
    if (m_propCaption.IsValid())
        m_propCaption.SetBool(PropertyNames::kVisible, !noText);
    if (m_propColor.IsValid())
        m_propColor.SetBool(PropertyNames::kVisible, false);   // 已退役：动态区背景色槽替代
    const bool textIsCaption = (m_schemaType == "label" || m_schemaType == "button" ||
                                m_schemaType == "check-box" || m_schemaType == "image-button");

    // Shape：当前图形类型（行过滤/提示用）+ 是否处于多图元模式（primitives 非空
    // 时引擎用多图元替代单图元渲染，顶层 fill/stroke/... 不参与绘制）
    std::string shapeKind;
    bool shapeMultiPrim = false;
    if (m_schemaType == "shape" && m_selIds.size() == 1) {
        shapeKind = m_schemaTarget.GetEnum(PropertyNames::kShape);
        if (shapeKind.empty())
            shapeKind = m->props.extended.value("shape", std::string("rect"));
        if (m->props.extended.contains("primitives") &&
            m->props.extended["primitives"].is_array())
            shapeMultiPrim = !m->props.extended["primitives"].empty();
    }

    float y = kPropInsetX;
    // 动态行排版节奏（统一相对位置：描述行 22 + 2 + 控件行 26 + 组间距 8）
    const float lblFont = kPropLblFont, lblH = kPropLblH, ctlH = kPropCtlH,
          gapLbl = kPropGapLbl, rowGap = kPropRowGap;
    const float rowW = box.w - kPropRowInset;   // 右侧留滚动条通道

    int rows = 0;
    std::string genKeys;
    // 分类折叠：分组标题行（扁平按钮）——点击展开/收起，收起组不创建行
    // （E 签名含折叠状态：切换组时重建、状态不变时同类 refresh 复用不受影响）
    auto makeGroupHeader = [&](const std::string& name, float indent = 0.0f) {
        const bool collapsed = m_collapsedGroups.count(name) != 0;
        Control hb = takePoolRow("grp:" + name + (collapsed ? ":收" : ":开"), [&] {
            return m_ui->CreateButton(
                std::string(collapsed ? "[+] " : "[-] ") + name, 0, 0, rowW - indent, kPropCtlH);
        });
        hb.SetStateColor(PropertyNames::kBackground,
                         UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
        hb.SetStateColor(PropertyNames::kBorder,
                         UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
        hb.SetStateColor(PropertyNames::kText,
                         UIStateColor{UIColor{0xB8, 0xB8, 0xB8, 255}, UIColor{0xE8, 0xE8, 0xE8, 255},
                                      UIColor{0xE8, 0xE8, 0xE8, 255}, UIColor{0x90, 0x90, 0x90, 255}});
        hb.SetRect(kPropInsetX + indent, y, rowW - indent, kPropCtlH);
        hb.SetCallback(PropertyNames::kEventClick, [this, name](const Event&) {
            if (m_collapsedGroups.count(name)) m_collapsedGroups.erase(name);
            else m_collapsedGroups.insert(name);
            rebuildDynamicRows();   // 重排：仅创建展开组的行
        });
        m_dynamicRows.push_back(hb);
        m_dynamicRowY.push_back(y);
        y += ctlH + kPropRowGap;
        ++rows;
        genKeys += " [组:" + name + (collapsed ? "|收" : "|开") + "]";
    };
    auto groupCollapsed = [&](const std::string& name) {
        return m_collapsedGroups.count(name) != 0;
    };
    bool commonHeaderDone = false;   // 常规组标题哨兵（colors 段后首个通用行前插入）
    std::string lastOwner;           // 当前属性分组（组切换时插组标题行）
    auto makeLabel = [&](const std::string& label) {
        Control lb = takePoolRow("lbl:" + label, [&] {
            return m_ui->CreateLabel(label, lblFont, 0, 0, rowW, lblH);
        });
        lb.SetColor(PropertyNames::kText, UIColor{0x90, 0x90, 0x90, 255});
        lb.SetRect(kPropInsetX, y, rowW, lblH);
        m_dynamicRows.push_back(lb);
        m_dynamicRowY.push_back(y);
        y += lblH + gapLbl;
    };
    // 先收集再排序：nlohmann 对象按字母序遍历，资源/路径类键（animation、
    // 四态图等）会被普通属性切断——聚尾生成（用户视角的属性分组）
    std::vector<std::pair<std::string, const nlohmann::json*>> kvs;
    for (auto it = merged.begin(); it != merged.end(); ++it) {
        // colors 键按子组拆伪键（colors@background 等）——分组排序后同组连续呈现
        if (it.key() == "colors") {
            const auto cg = resolveColorGroups((*m_schema)["$defs"], def);
            for (const auto& [grpName, states] : cg)
                kvs.push_back({"colors@" + grpName, &it.value()});
            continue;
        }
        kvs.push_back({it.key(), &it.value()});
    }
    // P2 多选：仅保留全部选中类型的共有键（同类型=全集；交集空则只有组标题/类型行）
    if (m_selIds.size() > 1) {
        std::set<std::string> common = schemaKeySet(defs, m->props.type);
        for (size_t i = 0; i + 1 < m_selIds.size(); ++i) {
            const ControlModel* mi = findModel(m_selIds[i]);
            if (!mi) continue;
            const std::set<std::string> ks = schemaKeySet(defs, mi->props.type);
            std::set<std::string> inter;
            for (const auto& k : common)
                if (ks.count(k)) inter.insert(k);
            common.swap(inter);
        }
        kvs.erase(std::remove_if(kvs.begin(), kvs.end(),
                                 [&](const auto& kv) { return !common.count(kv.first); }),
                  kvs.end());
    }
    // Shape：多图元分组优先于轮廓阴影（常用），其余控件仍为 阴影→多图元
    const bool shapeGroupOrder = (m_schemaType == "shape");
    auto groupOf = [shapeGroupOrder](const std::string& key) -> int {
        if (key == "colors@background") return 0;                    // 背景色
        if (key == "colors@border") return 1;                        // 边框色
        if (key == "colors@text" || key == "colors@text-shadow") return 2;  // 字体及阴影
        std::string p0 = jsonKeyToProp(key);
        if (key == "text" || key == "font" || p0 == "font-size" ||
            key == "text-shadow-blur") return 2;
        if (key == "primitives") return 4;                           // 多图元（Shape 结构化列表）
        if (key == "box-shadow") return shapeGroupOrder ? 5 : 4;      // 阴影
        return 3;                                                    // 常规
    };
    std::stable_sort(kvs.begin(), kvs.end(), [&](const auto& a, const auto& b) {
        const int ga = groupOf(a.first), gb = groupOf(b.first);
        if (ga != gb) return ga < gb;
        return !isPathLikeProp(jsonKeyToProp(a.first)) &&
               isPathLikeProp(jsonKeyToProp(b.first));   // 组内：资源/路径类聚尾
    });
    int lastGroup = -1;   // 当前已呈现组序号（-1=尚未）
    // 类型标识行（选中控件类型一目了然——首字母大写的 schema 类型名；多选显示计数）
    if (!m_schemaType.empty()) {
        std::string typeName;
        if (m_selIds.size() > 1) {
            typeName = u8"多选 ×" + std::to_string(m_selIds.size());
        } else {
            typeName = m_schemaType;
            typeName[0] = std::toupper((unsigned char)typeName[0]);
        }
        Control lb = takePoolRow("type:" + typeName, [&] {
            return m_ui->CreateLabel(typeName, kPropLblFont, 0, 0, rowW, kPropLblH);
        });
        lb.SetColor(PropertyNames::kText, UIColor{0xE8, 0xE8, 0xE8, 255});
        lb.SetRect(kPropInsetX, y, rowW, kPropLblH);
        m_dynamicRows.push_back(lb);
        m_dynamicRowY.push_back(y);
        y += kPropLblH + kPropRowGap;
        ++rows;
        genKeys += " [类型:" + typeName + "]";
    }
    // 槽控件通用对齐（schema alignment 在普通面板 kSkip 中，这里为槽属性补齐）
    if (m_slotPropEditActive && m_slotPropPlaced.model &&
        (m_schemaType == "label" || m_schemaType == "button" ||
         m_schemaType == "edit-box" || m_schemaType == "combo-box" ||
         m_schemaType == "text-area")) {
        makeGroupHeader(u8"文本对齐");
        if (!groupCollapsed(u8"文本对齐")) {
            makeLabel(u8"对齐方式");
            Control align = takePoolRow("slotalign", [&] {
                return m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
            });
            align.SetRect(kPropInsetX, y, rowW, ctlH);
            m_ui->ComboBoxClearItems(align);
            static const char* kAlignNames[] = {
                "top-left", "top-center", "top-right",
                "mid-left", "center", "mid-right",
                "bottom-left", "bottom-center", "bottom-right"
            };
            for (const char* a : kAlignNames) m_ui->ComboBoxAddItem(align, a, a);
            auto readAlign = [this]() -> std::string {
                if (!m_slotPropPlaced.model) return "mid-left";
                const auto& ex = m_slotPropPlaced.model->props.extended;
                if (ex.contains("alignment") && ex["alignment"].is_string())
                    return ex["alignment"].get<std::string>();
                return "mid-left";
            };
            auto setAlignIndex = [align](const std::string& a) mutable {
                static const char* names[] = { "top-left", "top-center", "top-right",
                    "mid-left", "center", "mid-right",
                    "bottom-left", "bottom-center", "bottom-right" };
                for (int i = 0; i < 9; ++i)
                    if (a == names[i]) { align.SetInt(PropertyNames::kSelectedIndex, i); return; }
                align.SetInt(PropertyNames::kSelectedIndex, 3);
            };
            setAlignIndex(readAlign());
            m_rowRefreshers.push_back([this, align, readAlign, setAlignIndex]() mutable {
                setAlignIndex(readAlign());
            });
            align.SetCallback(PropertyNames::kEventSelectionChanged,
                              [this, align](const Event&) {
                if (!m_slotPropPlaced.model || !m_slotPropPlaced.ctl.IsValid()) return;
                static const char* names[] = { "top-left", "top-center", "top-right",
                    "mid-left", "center", "mid-right",
                    "bottom-left", "bottom-center", "bottom-right" };
                const int idx = align.GetInt(PropertyNames::kSelectedIndex);
                if (idx < 0 || idx >= 9) return;
                m_slotPropPlaced.model->props.extended["alignment"] = names[idx];
                m_slotPropPlaced.ctl.SetEnum(PropertyNames::kAlign, names[idx]);
                commitUndo("slotalign");
            });
            m_dynamicRows.push_back(align);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " slotalign";
        }
    }
    // 槽位参数（宿主条目字段，不属于槽控件 JSON）：tree editor 布局 / menu-context gap
    if (m_slotPropEditActive) {
        const bool treeEditor = (m_slotPropTarget.kind == "tree" &&
                                 m_slotPropTarget.slotKey == "editorControl");
        const bool treeLeading = (m_slotPropTarget.kind == "tree" &&
                                  m_slotPropTarget.slotKey == "leadingControl");
        const bool gapField = (m_slotPropTarget.kind == "menu" ||
                               m_slotPropTarget.kind == "context-menu");
        const bool cellLayout = (m_slotPropTarget.kind == "list-cell");
        makeGroupHeader(u8"槽位参数");
        if (!groupCollapsed(u8"槽位参数")) {
            const bool anyField = treeEditor || treeLeading || gapField || cellLayout;
                auto addTargetNud = [&](const std::string& label, const std::string& key,
                                        float defaultValue,
                                        const std::function<void(float)>& apply) {
                    makeLabel(label);
                    Control n = takePoolRow("slottgt:" + key, [&] {
                        return m_ui->CreateNumericUpDown(0, 0, rowW, ctlH);
                    });
                    n.SetRect(kPropInsetX, y, rowW, ctlH);
                    n.SetInt(PropertyNames::kDecimals, 0);
                    n.SetFloat(PropertyNames::kStep, 1.0f);
                    auto readVal = [this, key, defaultValue]() -> float {
                        ControlModel* hm = findModel(m_slotPropHostId);
                        nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                        return tj ? tj->value(key, defaultValue) : defaultValue;
                    };
                    n.SetFloat(PropertyNames::kValue, readVal());
                    m_rowRefreshers.push_back([this, n, readVal]() mutable {
                        n.SetFloat(PropertyNames::kValue, readVal());
                    });
                    n.SetCallback(PropertyNames::kEventValueChanged,
                                  [this, key, apply](const Event& e) {
                                      if (m_propSync) return;
                                      ControlModel* hm = findModel(m_slotPropHostId);
                                      nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                                      if (!tj) return;
                                      (*tj)[key] = e.GetValueChanged();
                                      apply(e.GetValueChanged());
                                      commitUndo("slottgt:" + key);
                                  });
                    m_dynamicRows.push_back(n);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " slottgt:" + key;
                };
                auto applyTreeEditor = [this](const char* key) {
                    ControlModel* hm = findModel(m_slotPropHostId);
                    nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                    PlacedControl* hp = placedById(m_slotPropHostId);
                    if (!tj || !hp || !hp->ctl.IsValid() || !m_viewport) return;
                    const std::string node = tj->value("id", std::string());
                    if (node.empty()) return;
                    if (std::strcmp(key, "editorWidth") == 0 || std::strcmp(key, "editorGap") == 0)
                        m_viewport->TreeViewSetNodeEditorLayout(hp->ctl, node,
                            tj->value("editorWidth", 0.0f), tj->value("editorGap", 0.0f));
                    else if (std::strcmp(key, "rowHeight") == 0)
                        m_viewport->TreeViewSetNodeRowHeight(hp->ctl, node,
                            tj->value("rowHeight", 0.0f));
                };
                auto applyGap = [this](float v) {
                    if (!m_viewport) return;
                    const std::string key = slotTargetMatchKey(
                        m_slotPropTarget.path, m_slotPropTarget.slotKey,
                        m_slotPropTarget.cellEntry, m_slotPropTarget.cellCol);
                    auto it = m_slotGhosts.find(m_slotPropHostId);
                    if (it == m_slotGhosts.end()) return;
                    for (auto& g : it->second) {
                        if (g.matchKey != key) continue;
                        if (g.kind == SlotGhostKind::ContextItem) {
                            m_viewport->MenuItemSetLeadingGap(g.host, v);
                        } else if (g.kind == SlotGhostKind::MenuLeading) {
                            g.host.SetString(PropertyNames::kTreeItemId, g.targetId);
                            g.host.SetFloat(PropertyNames::kTreeItemLeadingGap, v);
                        }
                        break;
                    }
                };
                auto applyTreeLeading = [this](float v) {
                    ControlModel* hm = findModel(m_slotPropHostId);
                    nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                    PlacedControl* hp = placedById(m_slotPropHostId);
                    if (!tj || !hp || !hp->ctl.IsValid()) return;
                    const std::string node = tj->value("id", std::string());
                    if (node.empty()) return;
                    hp->ctl.SetString(PropertyNames::kTreeItemId, node);
                    hp->ctl.SetFloat(PropertyNames::kTreeItemLeadingGap, v);
                };
                if (treeEditor) {
                    addTargetNud(u8"编辑器宽度", "editorWidth", 0.0f,
                                 [applyTreeEditor](float) { applyTreeEditor("editorWidth"); });
                    addTargetNud(u8"编辑器间距", "editorGap", 0.0f,
                                 [applyTreeEditor](float) { applyTreeEditor("editorGap"); });
                    addTargetNud(u8"行高", "rowHeight", 0.0f,
                                 [applyTreeEditor](float) { applyTreeEditor("rowHeight"); });
                    makeLabel(u8"编辑器对齐");
                    Control align = takePoolRow("slottgt:editorAlign", [&] {
                        return m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                    });
                    align.SetRect(kPropInsetX, y, rowW, ctlH);
                    m_ui->ComboBoxClearItems(align);
                    static const char* kAligns[] = {
                        "top-left", "top-center", "top-right",
                        "mid-left", "center", "mid-right",
                        "bottom-left", "bottom-center", "bottom-right"
                    };
                    for (const char* a : kAligns) m_ui->ComboBoxAddItem(align, a, a);
                    auto readAlign = [this]() -> std::string {
                        ControlModel* hm = findModel(m_slotPropHostId);
                        nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                        return tj ? tj->value("editorAlign", std::string("mid-left")) : "mid-left";
                    };
                    const std::string curAlign = readAlign();
                    int curIdx = 3;
                    for (int i = 0; i < 9; ++i) if (curAlign == kAligns[i]) curIdx = i;
                    align.SetInt(PropertyNames::kSelectedIndex, curIdx);
                    m_rowRefreshers.push_back([this, align, readAlign]() mutable {
                        const std::string a = readAlign();
                        for (int i = 0; i < 9; ++i) {
                            const char* names[] = { "top-left", "top-center", "top-right",
                                "mid-left", "center", "mid-right",
                                "bottom-left", "bottom-center", "bottom-right" };
                            if (a == names[i]) { align.SetInt(PropertyNames::kSelectedIndex, i); break; }
                        }
                    });
                    align.SetCallback(PropertyNames::kEventSelectionChanged,
                                      [this, align](const Event&) {
                        ControlModel* hm = findModel(m_slotPropHostId);
                        nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                        PlacedControl* hp = placedById(m_slotPropHostId);
                        if (!tj || !hp || !hp->ctl.IsValid() || !m_viewport) return;
                        static const char* names[] = { "top-left", "top-center", "top-right",
                            "mid-left", "center", "mid-right",
                            "bottom-left", "bottom-center", "bottom-right" };
                        const int idx = align.GetInt(PropertyNames::kSelectedIndex);
                        if (idx < 0 || idx >= 9) return;
                        (*tj)["editorAlign"] = names[idx];
                        const std::string node = tj->value("id", std::string());
                        if (!node.empty())
                            m_viewport->TreeViewSetNodeEditorAlign(hp->ctl, node, names[idx]);
                        commitUndo("slottgt:editorAlign");
                    });
                    m_dynamicRows.push_back(align);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " slottgt:editorAlign";
                } else if (treeLeading) {
                    addTargetNud(u8"槽与文字间距", "leadingGap", 6.0f,
                                 [applyTreeLeading](float v) { applyTreeLeading(v); });
                } else if (gapField) {
                    addTargetNud(u8"槽与文字间距", "leadingGap", 6.0f,
                                 [applyGap](float v) { applyGap(v); });
                } else if (cellLayout) {
                    makeLabel(u8"单元格槽布局");
                    Control lay = takePoolRow("slottgt:cellLayout", [&] {
                        return m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                    });
                    lay.SetRect(kPropInsetX, y, rowW, ctlH);
                    m_ui->ComboBoxClearItems(lay);
                    m_ui->ComboBoxAddItem(lay, "leading", "leading");
                    m_ui->ComboBoxAddItem(lay, "fill", "fill");
                    auto readLayout = [this]() -> std::string {
                        ControlModel* hm = findModel(m_slotPropHostId);
                        nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                        return tj ? tj->value("layout", std::string("leading")) : "leading";
                    };
                    lay.SetInt(PropertyNames::kSelectedIndex, readLayout() == "fill" ? 1 : 0);
                    m_rowRefreshers.push_back([this, lay, readLayout]() mutable {
                        lay.SetInt(PropertyNames::kSelectedIndex, readLayout() == "fill" ? 1 : 0);
                    });
                    // 行池复用：选区回调需读当前控件，不能缓存旧 lay
                    lay.SetCallback(PropertyNames::kEventSelectionChanged,
                                    [this, lay](const Event&) {
                        ControlModel* hm = findModel(m_slotPropHostId);
                        nlohmann::json* tj = hm ? resolveSlotTarget(*hm, m_slotPropTarget) : nullptr;
                        PlacedControl* hp = placedById(m_slotPropHostId);
                        if (!tj || !hp || !hp->ctl.IsValid() || !m_viewport) return;
                        const int idx = lay.GetInt(PropertyNames::kSelectedIndex);
                        const std::string newLayout = idx == 1 ? "fill" : "leading";
                        (*tj)["layout"] = newLayout;
                        int row = -1;
                        if (m_slotPropTarget.path.size() > 1) {
                            try { row = std::stoi(m_slotPropTarget.path[1]); } catch (...) {}
                        }
                        const int col = tj->value("col", m_slotPropTarget.cellCol);
                        if (row >= 0 && col >= 0) {
                            Control ghost = m_slotPropPlaced.ctl;
                            m_viewport->ListViewClearCellControl(hp->ctl, row, col);
                            m_viewport->RemoveChild(hp->ctl, ghost);   // 清 parent（未挂则失败无碍）
                            if (newLayout == "fill")
                                m_viewport->ListViewSetCellControl(hp->ctl, row, col, ghost,
                                    UI_LIST_CELL_LAYOUT_FILL);
                            else
                                m_viewport->ListViewSetCellLeadingControl(hp->ctl, row, col, ghost);
                        }
                        commitUndo("slottgt:cellLayout");
                    });
                    m_dynamicRows.push_back(lay);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " slottgt:cellLayout";
                } else if (!anyField) {
                    makeLabel(u8"当前槽位无额外布局参数");
                }
            }
    }
    for (const auto& kv : kvs) {
        std::string key = kv.first;
        if (m_slotPropEditActive && key == "id") continue;   // 临时属性对象不可重命名
        bool skip = false;
        for (const char* s : kSkip)
            if (key == s) { skip = true; break; }
        if (!skip && m_schemaType == "button" &&
            (key == "image" || key == "image-resource" || key == "imageResource"))
            skip = true;   // Button 无 image 运行时分发（资源入口是四态图/animation）
        if (skip) continue;
        // Shape：图形类型不生效的属性不生成行；多图元模式下顶层单图元字段全部隐藏
        if (m_schemaType == "shape" && m_selIds.size() == 1) {
            if (shapeMultiPrim && shapeSinglePrimKey(key)) continue;
            if (!shapeKeyApplies(shapeKind, key)) continue;
        }
        const nlohmann::json& spec = *kv.second;
        // 组切换：按排序组序号呈现组标题（同组连续→仅一次；折叠组跳过行创建）
        const int grp = groupOf(kv.first);
        static const char* kGroupNamesDefault[] = { "背景色", "边框色", "字体及阴影", "常规", "轮廓阴影", "多图元" };
        static const char* kGroupNamesShape[]   = { "背景色", "边框色", "字体及阴影", "常规", "多图元", "轮廓阴影" };
        const char* const* kGroupNames = shapeGroupOrder ? kGroupNamesShape : kGroupNamesDefault;
        if (lastGroup != grp) {
            makeGroupHeader(kGroupNames[grp]);
            lastGroup = grp;
        }
        if (m_collapsedGroups.count(kGroupNames[grp])) continue;   // 收起：不创建该组行
        std::string colorSubGrp;   // colors 伪键的子组名（非伪键为空）
        if (key.rfind("colors@", 0) == 0) {
            colorSubGrp = key.substr(7);
            key = "colors";
        }
        const std::string t = spec.value("type", "");

        // 颜色组展开：colors.<组>.<态> → 运行时 "组[.态]"（normal 省略后缀，键名点号风格）
        // 行先放占位 Button（背景=当前色+hex 文本），点击才创建 ColorPicker（3.5s 构建惰性化）
        if (key == "colors" && spec.is_object()) {
            // P0-26 schema 重构：按类型 def 声明的态子集生成（colors-full 四态/
            // colors-menu 三态/colors-basic1 单态……），未声明组不生成；
            // 子组归属四分组（background→背景色、border→边框色、text/text-shadow→字体及阴影）
            const auto colorGroupsAll =
                resolveColorGroups((*m_schema)["$defs"], def);
            const std::string owner = (colorSubGrp == "background") ? "背景色"
                                    : (colorSubGrp == "border") ? "边框色"
                                    : "字体及阴影";
            if (groupCollapsed(owner)) continue;   // 收起：不创建该组色槽
            auto itg = colorGroupsAll.find(colorSubGrp);
            if (itg == colorGroupsAll.end()) continue;
            const auto& [grpName, states] = *itg;
        bool hasShadow = def.contains("properties") &&
                         def["properties"].contains("shadow");
        // P2 多选：全部选中类型都声明 shadow 才生成阴影段（交集语义）
        if (hasShadow && m_selIds.size() > 1) {
            for (const auto& id : m_selIds) {
                const ControlModel* mi = findModel(id);
                if (!mi || !defs.contains(mi->props.type) ||
                    !defs[mi->props.type].contains("properties") ||
                    !defs[mi->props.type]["properties"].contains("shadow")) {
                    hasShadow = false;
                    break;
                }
            }
        }
        const bool isListLike = (m_schemaType == "list-view" ||
                                 m_schemaType == "tree-view");
        auto renderShadowRows = [&]() {
            if (!hasShadow || isListLike) return;
            const bool isLabelT = (m_schemaType == "label");
            const bool legacyInner = (m_schemaType == "button" ||
                                      m_schemaType == "check-box" ||
                                      m_schemaType == "win-frame");
            const char* attLabelKey = (m_schemaType == "win-frame")
                ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel;
            Control shTarget = m_schemaTarget;
            if (legacyInner && !isLabelT) {
                void* h = m_schemaTarget.GetPtr(attLabelKey);
                if (h) shTarget = m_viewport->FromHandle(h);
            }
            makeLabel("shadow.enabled");
            if (IsEditingComponent()) {
                // 组件模板：shadow.enabled 直接输入 true/false/{{prop}}（✗）
                std::string stxt;
                bool hasModelBool = false, modelBool = false;
                if (auto it = m->props.extended.find("shadow");
                    it != m->props.extended.end()) {
                    if (it->is_string()) stxt = it->get<std::string>();
                    else if (it->is_object() && it->contains("enabled")) {
                        const auto& ev = (*it)["enabled"];
                        if (ev.is_string()) stxt = ev.get<std::string>();
                        else if (ev.is_boolean()) { modelBool = ev.get<bool>(); hasModelBool = true; }
                    } else if (it->is_boolean()) {
                        modelBool = it->get<bool>();
                        hasModelBool = true;
                    }
                }
                if (stxt.empty()) {
                    bool on = hasModelBool
                        ? modelBool
                        : ((m_schemaType == "label" || m_schemaType == "button")
                               ? m_schemaTarget.GetBool(PropertyNames::kShadow)
                               : (shTarget.IsValid() && shTarget.GetBool(PropertyNames::kShadow)));
                    stxt = on ? "true" : "false";
                }
                Control eb = takePoolRow("exprshadow:enabled", [&] {
                    return m_ui->CreateEditBox(kPropInsetX, y, rowW, ctlH);
                });
                eb.SetRect(kPropInsetX, y, rowW, ctlH);
                eb.SetString(PropertyNames::kTextContent, stxt);
                eb.SetString(PropertyNames::kPlaceholder, "true / false / {{flag}}");
                eb.SetCallback(PropertyNames::kEventTextChanged,
                               [this](const Event& e2) {
                    ControlModel* mm = findModel(m_selectedId);
                    if (!mm) return;
                    const std::string tx = e2.GetTextChanged();
                    auto& exm = mm->props.extended;
                    const bool obj = exm.contains("shadow") && exm["shadow"].is_object();
                    if (tx.empty()) {
                        if (obj) exm["shadow"]["enabled"] = false;
                        else exm.erase("shadow");
                        for (const auto& id : m_selIds) {
                            PlacedControl* pc2 = placedById(id);
                            if (!pc2 || !pc2->ctl.IsValid()) continue;
                            if (pc2->model->props.type == "win-frame") {
                                void* h = pc2->ctl.GetPtr(PropertyNames::kTitleLabel);
                                if (h) m_viewport->FromHandle(h).SetBool(PropertyNames::kShadow, false);
                            } else pc2->ctl.SetBool(PropertyNames::kShadow, false);
                        }
                        commitUndo("b:shadow");
                        return;
                    }
                    if (tx.find("{{") != std::string::npos) {
                        if (obj) exm["shadow"]["enabled"] = tx;
                        else exm["shadow"] = tx;
                        commitUndo("b:shadow");
                        return;
                    }
                    if (tx != "true" && tx != "false" && tx != "1" && tx != "0") {
                        if (obj) exm["shadow"]["enabled"] = tx;
                        else exm["shadow"] = tx;
                        commitUndo("b:shadow");
                        return;
                    }
                    const bool bv = (tx == "true" || tx == "1");
                    if (obj) exm["shadow"]["enabled"] = bv;
                    else exm["shadow"] = bv;
                    for (const auto& id : m_selIds) {
                        PlacedControl* pc2 = placedById(id);
                        if (!pc2 || !pc2->ctl.IsValid()) continue;
                        if (pc2->model->props.type == "win-frame") {
                            void* h = pc2->ctl.GetPtr(PropertyNames::kTitleLabel);
                            if (h) m_viewport->FromHandle(h).SetBool(PropertyNames::kShadow, bv);
                        } else pc2->ctl.SetBool(PropertyNames::kShadow, bv);
                    }
                    commitUndo("b:shadow");
                });
                m_dynamicRows.push_back(eb);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " shadow.enabled";
            } else {
                Control cb = takePoolRow("chkshadow:enabled", [&] {
                    return m_ui->CreateCheckBox("shadow.enabled", 0, 0, rowW, ctlH);
                });
                cb.SetRect(kPropInsetX, y, rowW, ctlH);
                cb.SetBool(PropertyNames::kTriState, false);
                bool on = false;
                if (m_schemaType == "label") on = m_schemaTarget.GetBool(PropertyNames::kShadow);
                else if (m_schemaType == "button") on = m_schemaTarget.GetBool(PropertyNames::kShadow);
                else on = shTarget.IsValid() && shTarget.GetBool(PropertyNames::kShadow);
                cb.SetBool(PropertyNames::kChecked, on);
                m_rowRefreshers.push_back([this, cb]() mutable {
                    const bool ron = m_schemaType == "win-frame"
                        ? [&] { void* h = m_schemaTarget.GetPtr(PropertyNames::kTitleLabel);
                                return h && m_viewport->FromHandle(h).GetBool(PropertyNames::kShadow); }()
                        : m_schemaTarget.GetBool(PropertyNames::kShadow);
                    cb.SetBool(PropertyNames::kChecked, ron);
                });
                cb.SetCallback(PropertyNames::kEventCheckChanged, [this](const Event& e2) {
                    const bool on2 = e2.GetCheckState() != 0;
                    for (const auto& id : m_selIds) {
                        PlacedControl* pc2 = placedById(id);
                        if (!pc2 || !pc2->ctl.IsValid()) continue;
                        auto& exm2 = pc2->model->props.extended;
                        if (exm2.contains("shadow") && exm2["shadow"].is_object())
                            exm2["shadow"]["enabled"] = on2;
                        else
                            exm2["shadow"] = on2;
                        if (pc2->model->props.type == "win-frame") {
                            void* h = pc2->ctl.GetPtr(PropertyNames::kTitleLabel);
                            if (h) m_viewport->FromHandle(h).SetBool(PropertyNames::kShadow, on2);
                            continue;
                        }
                        pc2->ctl.SetBool(PropertyNames::kShadow, on2);
                    }
                });
                m_dynamicRows.push_back(cb);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " shadow.enabled";
            }
            static const char* kOff[] = { "shadow.offset.x", "shadow.offset.y" };
            static const char* kOffProp[] = { "shadow-offset-x", "shadow-offset-y" };
            for (int oi = 0; oi < 2; ++oi) {
                makeLabel(kOff[oi]);
                Control nud = takePoolRow(std::string("nudshadow:") + (oi == 0 ? "x" : "y"), [&] {
                    return m_ui->CreateNumericUpDown(0, 0, rowW, ctlH);
                });
                nud.SetRect(kPropInsetX, y, rowW, ctlH);
                nud.SetFloat(PropertyNames::kStep, kShadowStep);
                nud.SetFloat(PropertyNames::kRangeMin, -kShadowRange);
                nud.SetFloat(PropertyNames::kRangeMax, kShadowRange);
                const float v = shTarget.IsValid() ? shTarget.GetFloat(kOffProp[oi]) : 0.0f;
                nud.SetFloat(PropertyNames::kValue, v);
                m_rowRefreshers.push_back([this, nud, legacyInner, attLabelKey, oi]() mutable {
                    float rv = 0.0f;
                    if (m_schemaType == "label" || !legacyInner) {
                        rv = m_schemaTarget.GetFloat(kOffProp[oi]);
                    } else {
                        void* h = m_schemaTarget.GetPtr(attLabelKey);
                        if (h) rv = m_viewport->FromHandle(h).GetFloat(kOffProp[oi]);
                    }
                    nud.SetFloat(PropertyNames::kValue, rv);
                });
                nud.SetCallback(PropertyNames::kEventValueChanged,
                                [this, oi](const Event& e2) {
                    const float v2 = e2.GetValueChanged();
                    for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中（类型分派）
                        PlacedControl* pc2 = placedById(id);
                        if (!pc2 || !pc2->ctl.IsValid()) continue;
                        pc2->model->props.extended[kOffProp[oi]] = v2;   // 模型同步
                        const std::string& tp2 = pc2->model->props.type;
                        const bool legacy2 = (tp2 == "button" || tp2 == "check-box" ||
                                              tp2 == "win-frame");
                        if (tp2 == "label" || !legacy2) {
                            pc2->ctl.SetFloat(kOffProp[oi], v2);
                            continue;
                        }
                        void* h = pc2->ctl.GetPtr(tp2 == "win-frame"
                            ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel);
                        if (h) m_viewport->FromHandle(h).SetFloat(kOffProp[oi], v2);
                    }
                });
                m_dynamicRows.push_back(nud);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " " + std::string(kOff[oi]);
            }
        };

            // 字体及阴影组续：shadow 行紧随 text/text-shadow 槽（同组连续不重复标题）
                const std::string gk = grpName;   // schema 子组名即运行时组键（text-shadow）
                for (const std::string& st : states) {
                    // 背景色入动态区（固定区背景色行已退役——schema 驱动统一）；
                    // win-frame 无 hover/pressed 状态机（窗口语义）——不可达槽跳过
                    // （text.normal/disabled 可达保留）
                    if (m_schemaType == "win-frame" && grpName == "text" &&
                        (st == "hover" || st == "pressed"))
                        continue;
                    const std::string prop = gk + (st == "normal"
                        ? std::string() : ("." + st));
                    const std::string lbl = grpName + "." + st;
                    // 内部文本 Label 的暴露键按类型分派：WinFrame 用其专有 title-label
                    // （caption-label 不为其发明新键——92 键一致性），其余用 caption-label
                    const char* capKey = (m_schemaType == "win-frame")
                        ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel;
                    // 回读：text/textShadow 组的实际色在内部 Label 上
                    // （Button 基类字段不反映直控结果）——从其读
                    UIColor cc;
                    if ((grpName == "text" || grpName == "text-shadow") && m_ui) {
                        void* capH = m_schemaTarget.GetPtr(capKey);
                        cc = capH ? m_viewport->FromHandle(capH).GetColor(prop.c_str())
                                  : m_schemaTarget.GetColor(prop.c_str());
                    } else {
                        cc = m_schemaTarget.GetColor(prop.c_str());
                    }
                    const std::string state = (prop.size() > grpName.size() &&
                                               prop[grpName.size()] == '.')
                        ? prop.substr(grpName.size() + 1) : "normal";
                    // P0-106：模型未显式设置该状态 → 显示 normal 值（与运行时回退一致 ✗）
                    {
                        bool explicitSet = false;
                        if (const ControlModel* mm = findModel(m_schemaTarget.GetId());
                            mm && mm->props.extended.contains("colors")) {
                            const auto& cs = mm->props.extended["colors"];
                            explicitSet = cs.contains(grpName) && cs[grpName].is_object() &&
                                          cs[grpName].contains(state) &&
                                          cs[grpName][state].is_string() &&
                                          !cs[grpName][state].get<std::string>().empty();
                        }
                        if (!explicitSet && state != "normal")
                            cc = m_schemaTarget.GetColor((grpName + ".normal").c_str());
                    }
                    char hex[12];
                    std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X",
                                  cc.r, cc.g, cc.b, cc.a);
                    std::string exprRaw;
                    if (const ControlModel* mm = findModel(m_schemaTarget.GetId());
                        mm && mm->props.extended.contains("colors")) {
                        const auto& cs2 = mm->props.extended["colors"];
                        if (cs2.contains(grpName) && cs2[grpName].is_object() &&
                            cs2[grpName].contains(state) && cs2[grpName][state].is_string()) {
                            const std::string v = cs2[grpName][state].get<std::string>();
                            if (v.find("{{") != std::string::npos) exprRaw = v;
                        }
                    }
                    const bool exprSlot = !exprRaw.empty();
                    makeLabel(exprSlot ? lbl + u8"（表达式）" : lbl);

                    // 颜色槽：ColorPicker；组件模板编辑开启表达式输入（P0-110 ✓）
                    Control cp = takePoolRow("color:" + prop + ":" + grpName, [&] {
                        return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, hex);
                    });
                    cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
                    const bool allowExpr = IsEditingComponent() || exprSlot;
                    cp.SetBool(PropertyNames::kAllowExpression, allowExpr ? 1 : 0);
                    cp.SetString(PropertyNames::kColorExpression, exprRaw);   // 空=hex；静默
                    cp.SetString(PropertyNames::kColor, hex);                 // 复用行：回退色
                    cp.SetCallback(PropertyNames::kEventColorChanged,
                                   [this, prop, grpName](const Event& e) {
                        const UIColor c = e.GetChangedColor();
                        for (const auto& id : m_selIds)   // P2 多选：批量写全部选中
                            writeColorSlotTo(id, prop, grpName, c);
                    });
                    // P0-110：表达式输入/清空 → 模型颜色串（空串由随后 color-changed 写 hex）
                    cp.SetCallback(PropertyNames::kEventExpressionChanged,
                                   [this, grpName, state](const Event& e) {
                        const std::string ex = e.GetExpression();
                        for (const auto& id : m_selIds) {
                            ControlModel* mm = findModel(id);
                            if (!mm) continue;
                            mm->props.extended["colors"][grpName][state] = ex;
                        }
                        commitUndo("c:expr");
                    });
                    m_fixedWidthRows.insert(m_dynamicRows.size());
                    m_dynamicRows.push_back(cp);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + lbl;
                    // E：刷值闭包（同类型复用时重读色值回填槽）
                    m_rowRefreshers.push_back([this, cp, prop, grpName, gk, st, capKey]() mutable {
                        // 表达式槽也回填回退色（仅显示；取色器回调按同色忽略，不覆盖占位符 ✗）
                        UIColor cc2;
                        if ((grpName == "text" || grpName == "text-shadow") && m_ui) {
                            void* capH = m_schemaTarget.GetPtr(capKey);
                            cc2 = capH ? m_viewport->FromHandle(capH).GetColor(prop.c_str())
                                       : m_schemaTarget.GetColor(prop.c_str());
                        } else {
                            cc2 = m_schemaTarget.GetColor(prop.c_str());
                        }
                        char hex2[12];
                        std::snprintf(hex2, sizeof(hex2), "#%02X%02X%02X%02X",
                                      cc2.r, cc2.g, cc2.b, cc2.a);
                        std::string raw2;
                        if (const ControlModel* mm = findModel(m_schemaTarget.GetId());
                            mm && mm->props.extended.contains("colors")) {
                            const auto& cs = mm->props.extended["colors"];
                            if (cs.contains(grpName) && cs[grpName].is_object() &&
                                cs[grpName].contains(st) && cs[grpName][st].is_string()) {
                                const std::string v = cs[grpName][st].get<std::string>();
                                if (v.find("{{") != std::string::npos) raw2 = v;
                            }
                        }
                        cp.SetBool(PropertyNames::kAllowExpression,
                                   (IsEditingComponent() || !raw2.empty()) ? 1 : 0);
                        cp.SetString(PropertyNames::kColorExpression, raw2);
                        cp.SetString(PropertyNames::kColor, hex2);   // Picker 自身 color 域（勿写目标属性名）
                    });
                }
            if (colorSubGrp == "text-shadow") renderShadowRows();

            continue;
        }

        // Shape 多图元：结构化列表编辑（添加/删除 + 每个图元一组字段控件）。
        // 专用输入替代 JSON 行：形状下拉、rect X/Y/W/H、颜色、线宽/半径/环宽、点集。
        if (key == "primitives" && m_schemaType == "shape") {
            if (m_selIds.size() != 1) continue;
            ControlModel* pm = findModel(m_selectedId);
            if (!pm) continue;
            nlohmann::json prims = pm->props.extended.value("primitives", nlohmann::json::array());
            if (!prims.is_array()) prims = nlohmann::json::array();

            makeLabel(u8"图元列表");
            {
                Control ab = takePoolRow("prim:add", [&] {
                    return m_ui->CreateButton(u8"＋ 添加图元", 0, 0, rowW, ctlH);
                });
                ab.SetRect(kPropInsetX, y, rowW, ctlH);
                ab.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                    ControlModel* m2 = findModel(m_selectedId);
                    if (m2) addShapePrimitive(*m2, "rect");
                });
                m_dynamicRows.push_back(ab);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " prim:add";
            }
            if (prims.empty()) makeLabel(u8"（暂无图元：点击上方按钮添加）");
            // 全部收起/展开（图元多时快速折叠）
            if (!prims.empty()) {
                const std::string baseKey = pm->props.id + "#";
                bool allCollapsed = true;
                for (size_t i = 0; i < prims.size(); ++i)
                    if (!m_collapsedPrims.count(baseKey + std::to_string(i))) {
                        allCollapsed = false;
                        break;
                    }
                Control cb2 = takePoolRow("prim:collapseAll", [&] {
                    return m_ui->CreateButton(u8"", 0, 0, rowW, ctlH);
                });
                cb2.SetRect(kPropInsetX, y, rowW, ctlH);
                cb2.SetString(PropertyNames::kCaption,
                              allCollapsed ? u8"展开全部图元" : u8"收起全部图元");
                cb2.SetCallback(PropertyNames::kEventClick,
                                [this, baseKey, allCollapsed](const Event&) {
                    ControlModel* m2 = findModel(m_selectedId);
                    if (!m2) return;
                    const nlohmann::json arr =
                        m2->props.extended.value("primitives", nlohmann::json::array());
                    if (!arr.is_array()) return;
                    for (size_t k = 0; k < arr.size(); ++k) {
                        const std::string kk = baseKey + std::to_string(k);
                        if (allCollapsed) m_collapsedPrims.erase(kk);
                        else m_collapsedPrims.insert(kk);
                    }
                    rebuildDynamicRows();
                });
                m_dynamicRows.push_back(cb2);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " prim:collapseAll";
            }

            // 属性面板按“前 → 后”显示：最上面是前景图元，最下面是背景图元；
            // primitives 数组仍按绘制顺序（后者覆盖前者），显示时反向遍历。
            for (size_t d = 0; d < prims.size(); ++d) {
                const size_t i = prims.size() - 1 - d;   // 模型数组索引
                if (!prims[i].is_object()) continue;
                const std::string pshape = prims[i].value("shape", std::string("rect"));
                const std::string primKey = pm->props.id + "#" + std::to_string(i);
                const bool pCollapsed = m_collapsedPrims.count(primKey) != 0;
                const std::string hdr = std::string(pCollapsed ? "[+] " : "[-] ") +
                                        u8"图元 " + std::to_string(d + 1) + " · " + pshape;
                // 标题行（左，点击收起/展开）+ 图元操作条（上移/下移/删除）
                const float opsW = 140.0f;
                Control hb = takePoolRow("prim:hdr:" + std::to_string(i), [&] {
                    return m_ui->CreateButton(u8"", 0, 0, rowW - opsW - 8.0f, kPropCtlH);
                });
                hb.SetRect(kPropInsetX, y, rowW - opsW - 8.0f, kPropCtlH);
                hb.SetString(PropertyNames::kCaption, hdr);
                hb.SetStateColor(PropertyNames::kBackground,
                                 UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
                hb.SetStateColor(PropertyNames::kBorder,
                                 UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
                hb.SetStateColor(PropertyNames::kText,
                                 UIStateColor{UIColor{0xB8, 0xB8, 0xB8, 255}, UIColor{0xE8, 0xE8, 0xE8, 255},
                                              UIColor{0xE8, 0xE8, 0xE8, 255}, UIColor{0x90, 0x90, 0x90, 255}});
                hb.SetCallback(PropertyNames::kEventClick, [this, primKey](const Event&) {
                    if (m_collapsedPrims.count(primKey)) m_collapsedPrims.erase(primKey);
                    else m_collapsedPrims.insert(primKey);
                    rebuildDynamicRows();
                });
                m_dynamicRows.push_back(hb);
                m_dynamicRowY.push_back(y);
                // 操作条：h-flow 面板承载 上移/下移/删除；树模式作为图元节点的 editorControl
                Control ops = takePoolRow("prim:ops:" + std::to_string(i), [&] {
                    Control p = m_ui->CreatePanel(0, 0, opsW, kPropCtlH);
                    p.SetBool(PropertyNames::kThemeEligible, false);
                    p.SetBool(PropertyNames::kBorderVisible, false);
                    p.SetColor(PropertyNames::kBackground, UIColor{0, 0, 0, 0});
                    p.SetEnum(PropertyNames::kLayout, "h-flow");
                    Control bu = m_ui->CreateButton(u8"上移", 0, 0, 44.0f, kPropCtlH);
                    Control bd = m_ui->CreateButton(u8"下移", 0, 0, 44.0f, kPropCtlH);
                    Control bx = m_ui->CreateButton(u8"删除", 0, 0, 52.0f, kPropCtlH);
                    bu.SetInt(PropertyNames::kFontSize, 18);
                    bd.SetInt(PropertyNames::kFontSize, 18);
                    bx.SetInt(PropertyNames::kFontSize, 18);
                    p.AddChild(bu);
                    p.AddChild(bd);
                    p.AddChild(bx);
                    m_primOpUp[i] = bu;
                    m_primOpDown[i] = bd;
                    m_primOpDel[i] = bx;
                    return p;
                });
                ops.SetRect(kPropInsetX + rowW - opsW, y, opsW, kPropCtlH);
                if (auto uit = m_primOpUp.find(i); uit != m_primOpUp.end() && uit->second.IsValid()) {
                    uit->second.SetBool(PropertyNames::kEnabled, i + 1 < prims.size());
                    uit->second.SetCallback(PropertyNames::kEventClick, [this, i](const Event&) {
                        ControlModel* m2 = findModel(m_selectedId);
                        if (m2) moveShapePrimitive(*m2, i, i + 1);   // 前移一层（前景）
                    });
                }
                if (auto dit = m_primOpDown.find(i); dit != m_primOpDown.end() && dit->second.IsValid()) {
                    dit->second.SetBool(PropertyNames::kEnabled, i > 0);
                    dit->second.SetCallback(PropertyNames::kEventClick, [this, i](const Event&) {
                        ControlModel* m2 = findModel(m_selectedId);
                        if (m2 && i > 0) moveShapePrimitive(*m2, i, i - 1);   // 后移一层（背景）
                    });
                }
                if (auto xit = m_primOpDel.find(i); xit != m_primOpDel.end() && xit->second.IsValid()) {
                    xit->second.SetCallback(PropertyNames::kEventClick, [this, i](const Event&) {
                        ControlModel* m2 = findModel(m_selectedId);
                        if (m2) removeShapePrimitive(*m2, i);
                    });
                }
                m_fixedWidthRows.insert(m_dynamicRows.size());
                m_dynamicRows.push_back(ops);
                m_dynamicRowY.push_back(y);
                y += kPropCtlH + rowGap;
                ++rows;
                genKeys += " prim:hdr:" + std::to_string(i);
                if (pCollapsed) continue;   // 收起：只保留标题/删除行

                const nlohmann::json rect = prims[i].value("rect", nlohmann::json::array());
                auto rectVal = [&rect](int s) -> float {
                    return (rect.is_array() && (size_t)s < rect.size() && rect[s].is_number())
                               ? rect[s].get<float>() : 0.0f;
                };

                // 形状下拉（改变该图元的类型 → 字段适用性变化，延迟重建）
                {
                    static const char* kShapeVals[] = { "rect", "filled-rect", "round-rect",
                                                        "circle", "ellipse", "polyline", "polygon" };
                    makeLabel(u8"形状");
                    Control scb = takePoolRow("prim:" + std::to_string(i) + ":shape", [&] {
                        Control c = m_ui->CreateComboBox(0, 0, rowW, ctlH);
                        for (int k2 = 0; k2 < 7; ++k2)
                            m_ui->ComboBoxAddItem(c, kShapeVals[k2], kShapeVals[k2]);
                        return c;
                    });
                    scb.SetRect(kPropInsetX, y, rowW, ctlH);
                    int ci = 0;
                    for (int k2 = 0; k2 < 7; ++k2)
                        if (pshape == kShapeVals[k2]) { ci = k2; break; }
                    scb.SetInt(PropertyNames::kSelectedIndex, ci);
                    scb.SetCallback(PropertyNames::kEventSelectionChanged,
                                    [this, i, scb](const Event&) mutable {
                        if (m_propSync) return;
                        static const char* kVals[] = { "rect", "filled-rect", "round-rect",
                                                       "circle", "ellipse", "polyline", "polygon" };
                        const int idx2 = scb.GetInt(PropertyNames::kSelectedIndex);
                        if (idx2 < 0 || idx2 >= 7) return;
                        ControlModel* m2 = findModel(m_selectedId);
                        if (!m2) return;
                        setShapePrimitiveField(*m2, i, "shape", kVals[idx2]);
                        m_pendingPropRowsRebuild = true;
                    });
                    m_dynamicRows.push_back(scb);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " prim:shape:" + std::to_string(i);
                }

                // 数值字段行（rect X/Y/W/H + 线宽/半径/环宽）
                auto addPrimNumRow = [&](const std::string& field, const std::string& label,
                                         float value, bool isRect, int slot) {
                    makeLabel(label);
                    Control nud = takePoolRow("prim:" + std::to_string(i) + ":" + field, [&] {
                        return m_ui->CreateNumericUpDown(0, 0, rowW, kPropCtlH);
                    });
                    nud.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                    nud.SetFloat(PropertyNames::kStep, 1.0f);
                    nud.SetInt(PropertyNames::kDecimals, 1);
                    nud.SetFloat(PropertyNames::kValue, value);
                    nud.SetCallback(PropertyNames::kEventValueChanged,
                                    [this, i, isRect, slot, field](const Event& e) {
                        if (m_propSync) return;
                        ControlModel* m2 = findModel(m_selectedId);
                        if (!m2) return;
                        if (isRect) setShapePrimitiveRect(*m2, i, slot, e.GetValueChanged());
                        else setShapePrimitiveField(*m2, i, field, e.GetValueChanged());
                    });
                    m_dynamicRows.push_back(nud);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " prim:" + std::to_string(i) + ":" + field;
                };
                addPrimNumRow("rect-x", u8"X（相对 Shape 左上角）", rectVal(0), true, 0);
                addPrimNumRow("rect-y", u8"Y", rectVal(1), true, 1);
                addPrimNumRow("rect-w", u8"宽", rectVal(2), true, 2);
                addPrimNumRow("rect-h", u8"高", rectVal(3), true, 3);

                // 颜色行（fill/stroke）
                auto addPrimColorRow = [&](const std::string& field, const std::string& label) {
                    makeLabel(label);
                    std::string hex = prims[i].value(field, std::string("#00000000"));
                    if (hex.empty() || hex[0] != '#') hex = "#" + hex;
                    Control cp = takePoolRow("primcolor:" + std::to_string(i) + ":" + field, [&] {
                        return m_ui->CreateColorPicker(0, 0, kColorRowW, ctlH, hex);
                    });
                    cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
                    cp.SetString(PropertyNames::kColor, hex);
                    cp.SetString(PropertyNames::kTextContent, hex);
                    cp.SetCallback(PropertyNames::kEventColorChanged,
                                   [this, i, field](const Event& e) {
                        ControlModel* m2 = findModel(m_selectedId);
                        if (!m2) return;
                        const UIColor c = e.GetChangedColor();
                        char h2[12];
                        std::snprintf(h2, sizeof(h2), "#%02X%02X%02X%02X",
                                      c.r, c.g, c.b, c.a);
                        setShapePrimitiveField(*m2, i, field, std::string(h2));
                    });
                    m_dynamicRows.push_back(cp);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " primcolor:" + std::to_string(i) + ":" + field;
                };

                if (shapeKeyApplies(pshape, "fill")) addPrimColorRow("fill", u8"填充色");
                if (shapeKeyApplies(pshape, "stroke")) addPrimColorRow("stroke", u8"描边色");
                if (shapeKeyApplies(pshape, "line-width"))
                    addPrimNumRow("line-width", u8"线宽",
                                  prims[i].value("line-width", 1.0f), false, 0);
                if (shapeKeyApplies(pshape, "radius"))
                    addPrimNumRow("radius", u8"圆角半径",
                                  prims[i].value("radius", 0.0f), false, 0);
                if (shapeKeyApplies(pshape, "ring-width"))
                    addPrimNumRow("ring-width", u8"环带宽度（>0 空心）",
                                  prims[i].value("ring-width", 0.0f), false, 0);

                // 点集（仅 polyline/polygon）：一行一点 x,y
                if (shapeKeyApplies(pshape, "points")) {
                    makeLabel(u8"顶点（一行一点 x,y）");
                    std::string ptxt;
                    if (prims[i].contains("points") && prims[i]["points"].is_array()) {
                        for (const auto& p : prims[i]["points"]) {
                            if (!p.is_object()) continue;
                            char b[48];
                            std::snprintf(b, sizeof(b), "%g,%g",
                                          p.value("x", 0.0f), p.value("y", 0.0f));
                            if (!ptxt.empty()) ptxt += "\n";
                            ptxt += b;
                        }
                    }
                    Control pta = takePoolRow("prim:pts:" + std::to_string(i), [&] {
                        return m_ui->CreateTextArea(0, 0, rowW, kPropItemsH);
                    });
                    pta.SetRect(kPropInsetX, y, rowW, kPropItemsH);
                    pta.SetBool(PropertyNames::kAutoScroll, false);
                    pta.SetStateColor(PropertyNames::kBackground,
                                      UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
                    pta.SetStateColor(PropertyNames::kText,
                                      UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
                    pta.SetStateColor(PropertyNames::kBorder,
                                      UIStateColor{kPropPanelBorder, kPropPanelBorderFocus, kPropPanelBorderFocus, kPropPanelBorder});
                    pta.SetString(PropertyNames::kTextContent, ptxt);
                    pta.SetCallback(PropertyNames::kEventTextChanged,
                                    [this, i](const Event& e) {
                        if (m_propSync) return;
                        ControlModel* m2 = findModel(m_selectedId);
                        if (m2) applyShapePrimitivePointsText(*m2, i, e.GetTextChanged());
                    });
                    m_dynamicRows.push_back(pta);
                    m_dynamicRowY.push_back(y);
                    y += kPropItemsH + rowGap;
                    ++rows;
                    genKeys += " prim:pts:" + std::to_string(i);
                }
            }
            // 溢出提示：当前引擎尚不裁剪图元（CR20261117001 待交付）——提醒避免影响相邻控件
            {
                bool overflow = false;
                const float cw = pm->props.rect.w, ch = pm->props.rect.h;
                for (const auto& o : prims) {
                    if (!o.is_object()) continue;
                    const nlohmann::json r = o.value("rect", nlohmann::json::array());
                    if (r.is_array() && r.size() >= 4) {
                        const float x = r[0].get<float>(), y2 = r[1].get<float>();
                        const float w2 = r[2].get<float>(), h2 = r[3].get<float>();
                        if (x < -0.01f || y2 < -0.01f ||
                            x + w2 > cw + 0.01f || y2 + h2 > ch + 0.01f)
                            overflow = true;
                    }
                    if (o.contains("points") && o["points"].is_array()) {
                        for (const auto& p : o["points"]) {
                            if (!p.is_object()) continue;
                            const float px = p.value("x", 0.0f), py = p.value("y", 0.0f);
                            if (px < 0.0f || py < 0.0f || px > cw || py > ch) {
                                overflow = true;
                                break;
                            }
                        }
                    }
                }
                if (overflow) {
                    const bool clipOn = !m_schemaTarget.IsValid() ||
                                        m_schemaTarget.GetBool(PropertyNames::kClipShape);
                    const std::string warn = clipOn
                        ? u8"⚠ 有图元超出控件范围（超出部分会被裁剪）"
                        : u8"⚠ 有图元超出控件范围（clip=false，会画到控件外）";
                    Control ow = takePoolRow("prim:overflow", [&] {
                        return m_ui->CreateLabel(warn, lblFont, 0, 0, rowW, lblH);
                    });
                    ow.SetRect(kPropInsetX, y, rowW, lblH);
                    ow.SetString(PropertyNames::kCaption, warn);
                    ow.SetColor(PropertyNames::kText, UIColor{0xF0, 0xA0, 0x40, 255});
                    m_dynamicRows.push_back(ow);
                    m_dynamicRowY.push_back(y);
                    y += lblH + 4.0f;
                    ++rows;
                    genKeys += " prim:overflow";
                }
            }
            continue;
        }

        // 结构化：行式列表编辑（combo-box.items / status-bar.items / list-view.columns；
        // 模型持有 + 引擎同步；单选——结构化数据不做批量写；一行一项，空行忽略）
        const bool structItems = (key == "items" && (m_schemaType == "combo-box" ||
                                                     m_schemaType == "status-bar" ||
                                                     m_schemaType == "context-menu" ||
                                                     m_schemaType == "tree-view"));
        const bool structCols  = (key == "columns" && m_schemaType == "list-view");
        const bool structRows  = (key == "rows" && m_schemaType == "list-view");
        const bool structPts   = (key == "points" && m_schemaType == "shape");
        const bool structMenus = (key == "menus" && m_schemaType == "menu-bar");
        const bool structTabs  = (key == "tabs" && m_schemaType == "tab-control");
        if (structItems || structCols || structRows || structPts ||
            structMenus || structTabs) {
            if (m_selIds.size() != 1) continue;
            // 结构化行的格式说明拆成多行，避免单行过长被属性列裁切。
            // 提示行放在字段标签之前，保证最后一条普通标签与 TextArea 配对。
            std::vector<std::string> structHints;
            std::string structPrimary;
            if (structTabs) {
                structPrimary = u8"tabs（每行一页签）";
            } else if (structMenus) {
                structPrimary = u8"menus（菜单/项）";
                structHints = { u8"菜单行；项 > 层级；项@快捷键", u8"-- 表示分隔符" };
            } else if (structPts) {
                structPrimary = u8"points（一行一点 x,y）";
            } else if (structCols) {
                structPrimary = u8"columns（每行一列）";
                structHints = { u8"标题@宽度@背景色@字体色", u8"字号@字体名@阴影色@偏移" };
            } else if (structRows) {
                structPrimary = u8"rows（每行一记录）";
                structHints = { u8"单元格用 | 分隔；单元内容",
                                u8"背景色@字体色@字号@字体名", u8"阴影色@偏移" };
            } else if (m_schemaType == "status-bar") {
                structPrimary = u8"items（每行一段文本）";
                structHints = { u8"文本@背景色@字体色@字号", u8"字体名@阴影色@偏移" };
            } else if (m_schemaType == "context-menu") {
                structPrimary = u8"items（每行一项）";
                structHints = { u8"caption@shortcut；-- 分隔" };
            } else if (m_schemaType == "tree-view") {
                structPrimary = u8"items（每行一节点）";
                structHints = { u8"> 表示层级；标签@背景色@字体色",
                                u8"字号@字体名@阴影色@偏移" };
            } else {
                structPrimary = u8"items（每行一项）";
            }
            for (const auto& h : structHints) makeLabel(h);
            makeLabel(structPrimary);
            Control ta = takePoolRow("struct:" + key + ":" + m_schemaType, [&] {
                return m_ui->CreateTextArea(0, 0, rowW, kPropItemsH);
            });
            ta.SetRect(kPropInsetX, y, rowW, kPropItemsH);
            ta.SetBool(PropertyNames::kAutoScroll, false);   // P0-68：编辑式光标跟随（显式，不依赖缺省）
            ta.SetStateColor(PropertyNames::kBackground,
                             UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
            ta.SetStateColor(PropertyNames::kText,
                             UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
            ta.SetStateColor(PropertyNames::kBorder,
                             UIStateColor{kPropPanelBorder, kPropPanelBorderFocus, kPropPanelBorderFocus, kPropPanelBorder});
            ta.SetString(PropertyNames::kTextContent, structRowText(*m, key));
            m_rowRefreshers.push_back([this, ta, key]() mutable {
                if (const ControlModel* mm = findModel(m_selectedId))
                    ta.SetString(PropertyNames::kTextContent, structRowText(*mm, key));
            });
            ta.SetCallback(PropertyNames::kEventTextChanged, [this, key](const Event& e) {
                if (m_propSync) return;
                ControlModel* mm = findModel(m_selectedId);
                if (!mm) return;
                if (mm->props.type == "list-view") {
                    if (key == "rows") applyListRowsText(*mm, e.GetTextChanged());
                    else applyListColumnsText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "status-bar") {
                    applyStatusBarItemsText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "context-menu") {
                    applyContextMenuItemsText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "tree-view") {
                    applyTreeItemsText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "shape") {
                    applyShapePointsText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "menu-bar") {
                    applyMenusText(*mm, e.GetTextChanged());
                } else if (mm->props.type == "tab-control") {
                    applyTabsText(*mm, e.GetTextChanged());
                } else {
                    applyComboItemsText(*mm, e.GetTextChanged());
                }
            });
            m_dynamicRows.push_back(ta);
            m_dynamicRowY.push_back(y);
            y += kPropItemsH + rowGap;
            ++rows;
            genKeys += " " + key;
            continue;
        }

        // 独立色键（x-color / $ref→color def，如 list-view header-text/header-background/
        // header-shadow）：ColorPicker 行（批量写全部选中；读回主选）。
        bool isColorKey = false;
        if (spec.is_object()) {
            if (spec.value("x-color", false)) {
                isColorKey = true;
            } else if (spec.contains("$ref") && spec["$ref"].is_string()) {
                const std::string ref = spec["$ref"].get<std::string>();
                const std::string dn = ref.substr(ref.find_last_of('/') + 1);
                if (defs.contains(dn) && defs[dn].value("x-color", false)) isColorKey = true;
            }
        }
        if (isColorKey) {
            makeLabel(key);
            const std::string cprop = jsonKeyToProp(key);
            UIColor cc{0x4A, 0x90, 0xD9, 255};
            if (m_schemaTarget.IsValid()) cc = m_schemaTarget.GetColor(cprop.c_str());
            char hex[12];
            std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X", cc.r, cc.g, cc.b, cc.a);
            Control cp = takePoolRow("xcolor:" + key, [&] {
                return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, hex);
            });
            cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
            cp.SetString(PropertyNames::kColor, hex);              // 复用行：重填当前值（Picker 自身 color 域）
            cp.SetString(PropertyNames::kTextContent, hex);
            m_rowRefreshers.push_back([this, cp, cprop]() mutable {
                const UIColor c2 = m_schemaTarget.GetColor(cprop.c_str());
                char h2[12];
                std::snprintf(h2, sizeof(h2), "#%02X%02X%02X%02X", c2.r, c2.g, c2.b, c2.a);
                cp.SetString(PropertyNames::kColor, h2);           // Picker 自身 color 域（勿写目标属性名）
                cp.SetString(PropertyNames::kTextContent, h2);
            });
            cp.SetCallback(PropertyNames::kEventColorChanged, [this, cprop](const Event& e) {
                const UIColor c = e.GetChangedColor();
                const std::string h = uiColorHex(c);
                for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
                    PlacedControl* pc2 = placedById(id);
                    if (!pc2 || !pc2->ctl.IsValid()) continue;
                    pc2->ctl.SetColor(cprop.c_str(), c);
                    pc2->model->props.extended[cprop] = h;   // 模型同步
                }
                commitUndo("c:" + cprop);   // 颜色编辑入撤销栈（同键 0.7s 合并）
            });
            m_fixedWidthRows.insert(m_dynamicRows.size());
            m_dynamicRows.push_back(cp);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " " + key;
            continue;
        }

        // 控件 id（用户需求：代码引用——重命名行；单选；全链更新见 renameControlId）
        if (key == "id") {
            if (m_selIds.size() != 1) continue;
            ControlModel* mm = findModel(m_selectedId);
            if (!mm) continue;
            makeLabel(u8"控件 id（代码引用）");
            Control ta = takePoolRow("edit:id", [&] {
                return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
            });
            ta.SetRect(kPropInsetX, y, rowW, kPropCtlH);
            ta.SetStateColor(PropertyNames::kBackground,
                             UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
            ta.SetStateColor(PropertyNames::kText,
                             UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
            ta.SetStateColor(PropertyNames::kBorder,
                             UIStateColor{kPropPanelBorder, kPropPanelBorderFocus, kPropPanelBorderFocus, kPropPanelBorder});
            ta.SetString(PropertyNames::kTextContent,
                         (m_idRenamePending && m_idRenameTarget == m_selectedId)
                             ? m_idRenameText : mm->props.id);
            m_rowRefreshers.push_back([this, ta]() mutable {
                if (m_idRenamePending && m_idRenameTarget == m_selectedId) {
                    ta.SetString(PropertyNames::kTextContent, m_idRenameText);   // 保留编辑中文本
                    return;
                }
                ControlModel* m2 = findModel(m_selectedId);
                if (m2) ta.SetString(PropertyNames::kTextContent, m2->props.id);
            });
            ta.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
                if (m_propSync) return;
                ControlModel* m2 = findModel(m_selectedId);
                if (!m2) return;
                const std::string v = e.GetTextChanged();
                if (v == m2->props.id) {   // 无变化/程序回填
                    m_idRenamePending = false;
                    return;
                }
                // 编辑完成再提交（500ms 空闲；回车立即；切换选中时提交）
                // 仅"有效候选"启动计时——退格清空/中间非法态不自动回退（用户：删完未及时输入被复原）
                m_idRenameTarget = m_selectedId;
                m_idRenameText = v;
                m_idRenamePending = true;
                bool validCandidate = !v.empty() && v != "@bench";
                for (char c : v)
                    if (std::isspace((unsigned char)c)) validCandidate = false;
                if (validCandidate)
                    for (auto& it : m_items)
                        if (it.model && it.model->props.id == v) validCandidate = false;
                (void)validCandidate;   // 回车/焦点转移时统一校验，不做空闲定时
            });
            ta.SetCallback(PropertyNames::kEventEnter, [this](const Event&) {
                commitPendingIdRename();
            });
            m_idRenameEdit = ta;
            m_dynamicRows.push_back(ta);
            m_dynamicRowY.push_back(y);
            y += kPropCtlH + rowGap;
            ++rows;
            genKeys += " id";
            continue;
        }

        // 布局模式（容器，P0-59 运行期切换）：绝对/h-flow/v-flow/anchor/grid
        if (key == "layout") {
            if (m_selIds.size() != 1) continue;
            makeLabel(u8"布局模式");
            Control lcb = takePoolRow("enum:layout", [&] {
                Control c = m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                for (int i = 0; i < 5; ++i) m_ui->ComboBoxAddItem(c, kLayoutLabels[i], kLayoutValues[i]);
                return c;
            });
            lcb.SetRect(kPropInsetX, y, rowW, ctlH);
            const std::string curLay = m_schemaTarget.GetEnum(PropertyNames::kLayout);
            int curIdx = 0;
            for (int i = 0; i < 5; ++i) if (curLay == kLayoutValues[i]) { curIdx = i; break; }
            lcb.SetInt(PropertyNames::kSelectedIndex, curIdx);
            m_rowRefreshers.push_back([this, lcb]() mutable {
                const std::string rl = m_schemaTarget.GetEnum(PropertyNames::kLayout);
                for (int i = 0; i < 5; ++i)
                    if (rl == kLayoutValues[i]) { lcb.SetInt(PropertyNames::kSelectedIndex, i); return; }
                lcb.SetInt(PropertyNames::kSelectedIndex, -1);
            });
            lcb.SetCallback(PropertyNames::kEventSelectionChanged, [this, lcb](const Event&) mutable {
                if (m_propSync) return;
                const int idx = lcb.GetInt(PropertyNames::kSelectedIndex);
                if (idx < 0 || idx >= 5) return;
                ControlModel* mm = findModel(m_selectedId);
                if (!mm) return;
                if (PlacedControl* pc2 = placedById(mm->props.id))
                    if (pc2->ctl.IsValid())
                        pc2->ctl.SetEnum(PropertyNames::kLayout, kLayoutValues[idx]);
                mm->props.extended["layout"] = kLayoutValues[idx];
                syncModelsFromEngine();   // 布局切换触发引擎重排——同步全部模型
            });
            m_dynamicRows.push_back(lcb);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " layout";
            continue;
        }

        // 锚定（子控件级，P0-59/P0-61）：写父容器或根（顶层）的 child-id + anchor /
        // anchor-offset-x/y；生效前提 = 目标为 anchor 布局——顶层首次锚定时自动切根布局
        if (key == "anchor" || key == "anchorOffset") {
            if (m_selIds.size() != 1) continue;
            PlacedControl* selfPc = placedById(m_selectedId);
            if (!selfPc) continue;
            Control par = anchorParentOf(*selfPc);
            if (!par.IsValid()) continue;
            if (key == "anchor") {
                makeLabel(u8"锚定（anchor）");
                Control acb = takePoolRow("enum:anchor", [&] {
                    Control c = m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                    for (int i = 0; i < 14; ++i) m_ui->ComboBoxAddItem(c, kAnchorLabels[i], kAnchorValues[i]);
                    return c;
                });
                acb.SetRect(kPropInsetX, y, rowW, ctlH);
                par.SetString(PropertyNames::kChildTargetId, selfPc->model->props.id);
                const std::string curA = par.GetEnum(PropertyNames::kChildAnchor);
                int curI = -1;
                for (int i = 0; i < 14; ++i) if (curA == kAnchorValues[i]) { curI = i; break; }
                acb.SetInt(PropertyNames::kSelectedIndex, curI);
                m_rowRefreshers.push_back([this, acb]() mutable {
                    PlacedControl* s2 = placedById(m_selectedId);
                    if (!s2) return;
                    Control p2 = anchorParentOf(*s2);
                    if (!p2.IsValid()) return;
                    p2.SetString(PropertyNames::kChildTargetId, s2->model->props.id);
                    const std::string rA = p2.GetEnum(PropertyNames::kChildAnchor);
                    for (int i = 0; i < 14; ++i)
                        if (rA == kAnchorValues[i]) { acb.SetInt(PropertyNames::kSelectedIndex, i); return; }
                    acb.SetInt(PropertyNames::kSelectedIndex, -1);
                });
                acb.SetCallback(PropertyNames::kEventSelectionChanged, [this, acb](const Event&) mutable {
                    if (m_propSync) return;
                    const int idx = acb.GetInt(PropertyNames::kSelectedIndex);
                    if (idx < 0 || idx >= 14) return;
                    PlacedControl* s2 = placedById(m_selectedId);
                    if (!s2) return;
                    Control p2 = anchorParentOf(*s2);
                    if (!p2.IsValid()) return;
                    // 顶层首次锚定：根切 anchor 布局（未锚定叠加物经 P0-60 稀疏保持原位）
                    if (s2->parentId.empty() && p2.GetEnum(PropertyNames::kLayout) != "anchor")
                        p2.SetEnum(PropertyNames::kLayout, "anchor");
                    p2.SetString(PropertyNames::kChildTargetId, s2->model->props.id);
                    p2.SetEnum(PropertyNames::kChildAnchor, kAnchorValues[idx]);
                    s2->model->props.extended["anchor"] = kAnchorValues[idx];
                    syncModelsFromEngine();   // P0-60：引擎 setter 即时重排——同步全部模型
                });
                m_dynamicRows.push_back(acb);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " anchor";
                continue;
            }
            for (int oi = 0; oi < 2; ++oi) {   // anchorOffset：X/Y 两行
                makeLabel(oi == 0 ? u8"锚定偏移 X" : u8"锚定偏移 Y");
                Control nud = takePoolRow(std::string("nudanchor:") + (oi == 0 ? "x" : "y"), [&] {
                    return m_ui->CreateNumericUpDown(0, 0, rowW, kPropCtlH);
                });
                nud.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                nud.SetFloat(PropertyNames::kStep, 1.0f);
                par.SetString(PropertyNames::kChildTargetId, selfPc->model->props.id);
                const float v0 = oi == 0 ? par.GetFloat(PropertyNames::kChildAnchorOffsetX)
                                         : par.GetFloat(PropertyNames::kChildAnchorOffsetY);
                nud.SetFloat(PropertyNames::kValue, v0);
                m_rowRefreshers.push_back([this, nud, oi]() mutable {
                    PlacedControl* s2 = placedById(m_selectedId);
                    if (!s2) return;
                    Control p2 = anchorParentOf(*s2);
                    if (!p2.IsValid()) return;
                    p2.SetString(PropertyNames::kChildTargetId, s2->model->props.id);
                    const float rv = oi == 0 ? p2.GetFloat(PropertyNames::kChildAnchorOffsetX)
                                             : p2.GetFloat(PropertyNames::kChildAnchorOffsetY);
                    nud.SetFloat(PropertyNames::kValue, rv);
                });
                nud.SetCallback(PropertyNames::kEventValueChanged, [this, oi](const Event& e) {
                    PlacedControl* s2 = placedById(m_selectedId);
                    if (!s2) return;
                    Control p2 = anchorParentOf(*s2);
                    if (!p2.IsValid()) return;
                    p2.SetString(PropertyNames::kChildTargetId, s2->model->props.id);
                    p2.SetFloat(oi == 0 ? PropertyNames::kChildAnchorOffsetX
                                        : PropertyNames::kChildAnchorOffsetY,
                                e.GetValueChanged());
                    s2->model->props.extended[oi == 0 ? "anchor-offset-x" : "anchor-offset-y"]
                        = e.GetValueChanged();   // 模型同步（保存数据源）
                    syncModelsFromEngine();   // P0-60：引擎 setter 即时重排——同步全部模型
                });
                m_dynamicRows.push_back(nud);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += oi == 0 ? " anchor-offset-x" : " anchor-offset-y";
            }
            continue;
        }

        // box-shadow：object 字段拆成独立动态行（阴影组）。
        // 模型统一保存完整对象；引擎按 box-shadow-color/offset/radius/spread 分键实时写入。
        if (key == "box-shadow") {
            auto shadowField = [&](const std::string& field, const std::string& label,
                                   const char* prop, float minV, float maxV, float step) {
                makeLabel(label);
                Control nud = takePoolRow("boxnud:" + field, [&] {
                    return m_ui->CreateNumericUpDown(0, 0, rowW, ctlH);
                });
                nud.SetRect(kPropInsetX, y, rowW, ctlH);
                nud.SetFloat(PropertyNames::kStep, step);
                nud.SetFloat(PropertyNames::kRangeMin, minV);
                nud.SetFloat(PropertyNames::kRangeMax, maxV);
                const float v = m_schemaTarget.GetFloat(prop);
                nud.SetFloat(PropertyNames::kValue, v);
                m_rowRefreshers.push_back([this, nud, prop]() mutable {
                    nud.SetFloat(PropertyNames::kValue, m_schemaTarget.GetFloat(prop));
                });
                nud.SetCallback(PropertyNames::kEventValueChanged,
                                [this, field, prop](const Event& e) {
                    if (m_propSync) return;
                    const float v2 = e.GetValueChanged();
                    for (const auto& id : m_selIds) {
                        ControlModel* mm = findModel(id);
                        PlacedControl* pc2 = placedById(id);
                        if (!mm || !pc2 || !pc2->ctl.IsValid()) continue;
                        auto& ex = mm->props.extended;
                        if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                            ex["box-shadow"] = nlohmann::json::object();
                        ex["box-shadow"][field] = v2;
                        pc2->ctl.SetFloat(prop, v2);
                    }
                    // 只改 blur/spread/offset 时给一个可见的默认阴影色，避免
                    // 用户误以为字段无效（颜色 alpha=0 时引擎不会绘制）。
                    bool hasColor = false;
                    for (const auto& id : m_selIds) {
                        PlacedControl* pc2 = placedById(id);
                        if (pc2 && pc2->ctl.IsValid() &&
                            pc2->ctl.GetColor(PropertyNames::kBoxShadowColor).a > 0) {
                            hasColor = true;
                            break;
                        }
                    }
                    if (!hasColor) {
                        const std::string defHex = "#00000066";
                        for (const auto& id : m_selIds) {
                            ControlModel* mm = findModel(id);
                            PlacedControl* pc2 = placedById(id);
                            if (!mm || !pc2 || !pc2->ctl.IsValid()) continue;
                            auto& ex = mm->props.extended;
                            if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                                ex["box-shadow"] = nlohmann::json::object();
                            ex["box-shadow"]["color"] = defHex;
                            pc2->ctl.SetColor(PropertyNames::kBoxShadowColor, UIColor{0, 0, 0, 102});
                        }
                    }
                    commitUndo("box-shadow");
                });
                m_dynamicRows.push_back(nud);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " box-shadow." + field;
            };

            makeLabel(u8"box-shadow.color");
            const UIColor bc = m_schemaTarget.GetColor(PropertyNames::kBoxShadowColor);
            const std::string bhex = uiColorHex(bc);
            Control cp = takePoolRow("boxcolor:color", [&] {
                return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, bhex.c_str());
            });
            cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
            m_rowRefreshers.push_back([this, cp]() mutable {
                cp.SetString(PropertyNames::kColor,
                             uiColorHex(m_schemaTarget.GetColor(PropertyNames::kBoxShadowColor)));
            });
            cp.SetCallback(PropertyNames::kEventColorChanged, [this](const Event& e) {
                if (m_propSync) return;
                const UIColor c = e.GetChangedColor();
                const std::string hex = uiColorHex(c);
                for (const auto& id : m_selIds) {
                    ControlModel* mm = findModel(id);
                    PlacedControl* pc2 = placedById(id);
                    if (!mm || !pc2 || !pc2->ctl.IsValid()) continue;
                    auto& ex = mm->props.extended;
                    if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                        ex["box-shadow"] = nlohmann::json::object();
                    ex["box-shadow"]["color"] = hex;
                    pc2->ctl.SetColor(PropertyNames::kBoxShadowColor, c);
                }
                commitUndo("box-shadow");
            });
            m_dynamicRows.push_back(cp);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " box-shadow.color";

            shadowField("offset-x", u8"box-shadow.offset-x",
                        PropertyNames::kBoxShadowOffsetX, -256.0f, 256.0f, 1.0f);
            shadowField("offset-y", u8"box-shadow.offset-y",
                        PropertyNames::kBoxShadowOffsetY, -256.0f, 256.0f, 1.0f);
            shadowField("blur", u8"box-shadow.blur",
                        PropertyNames::kBoxShadowRadius, 0.0f, 64.0f, 1.0f);
            shadowField("spread", u8"box-shadow.spread",
                        PropertyNames::kBoxShadowSpread, 0.0f, 64.0f, 1.0f);

            // CR20261116002：hover/pressed/disabled 状态行。状态默认折叠；
            // 每态 5 字段，未设置的字段由引擎 Get* 返回 normal 生效值。
            const bool hasShadowStates = spec.is_object() &&
                spec.contains("properties") && spec["properties"].is_object() &&
                spec["properties"].contains("hover");
            if (hasShadowStates) {
                auto stateColorRow = [&](const std::string& st, const std::string& label) {
                    makeLabel(label);
                    const std::string prop = "box-shadow-color." + st;
                    const UIColor sc = m_schemaTarget.GetColor(prop.c_str());
                    const std::string shex = uiColorHex(sc);
                    Control cp = takePoolRow("boxstatecolor:" + st, [&] {
                        return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, shex.c_str());
                    });
                    cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
                    cp.SetString(PropertyNames::kColor, shex);
                    m_rowRefreshers.push_back([this, cp, prop]() mutable {
                        cp.SetString(PropertyNames::kColor,
                                     uiColorHex(m_schemaTarget.GetColor(prop.c_str())));
                    });
                    cp.SetCallback(PropertyNames::kEventColorChanged,
                                   [this, st, prop](const Event& e) {
                        if (m_propSync) return;
                        const UIColor c = e.GetChangedColor();
                        const std::string hex = uiColorHex(c);
                        for (const auto& id : m_selIds) {
                            ControlModel* mm = findModel(id);
                            PlacedControl* pc2 = placedById(id);
                            if (!mm || !pc2 || !pc2->ctl.IsValid()) continue;
                            auto& ex = mm->props.extended;
                            if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                                ex["box-shadow"] = nlohmann::json::object();
                            auto& bs = ex["box-shadow"];
                            if (!bs.contains(st) || !bs[st].is_object())
                                bs[st] = nlohmann::json::object();
                            bs[st]["color"] = hex;
                            pc2->ctl.SetColor(prop.c_str(), c);
                        }
                        commitUndo("box-shadow." + st);
                    });
                    m_dynamicRows.push_back(cp);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + label;
                };

                auto stateField = [&](const std::string& st, const std::string& field,
                                      const std::string& label, const std::string& prop,
                                      float minV, float maxV, float step) {
                    makeLabel(label);
                    Control nud = takePoolRow("boxstatenud:" + st + ":" + field, [&] {
                        return m_ui->CreateNumericUpDown(0, 0, rowW, kPropCtlH);
                    });
                    nud.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                    nud.SetFloat(PropertyNames::kStep, step);
                    nud.SetFloat(PropertyNames::kRangeMin, minV);
                    nud.SetFloat(PropertyNames::kRangeMax, maxV);
                    const float v = m_schemaTarget.GetFloat(prop.c_str());
                    nud.SetFloat(PropertyNames::kValue, v);
                    m_rowRefreshers.push_back([this, nud, prop]() mutable {
                        nud.SetFloat(PropertyNames::kValue,
                                     m_schemaTarget.GetFloat(prop.c_str()));
                    });
                    nud.SetCallback(PropertyNames::kEventValueChanged,
                                    [this, st, field, prop](const Event& e) {
                        if (m_propSync) return;
                        const float v2 = e.GetValueChanged();
                        const std::string colorProp = "box-shadow-color." + st;
                        for (const auto& id : m_selIds) {
                            ControlModel* mm = findModel(id);
                            PlacedControl* pc2 = placedById(id);
                            if (!mm || !pc2 || !pc2->ctl.IsValid()) continue;
                            auto& ex = mm->props.extended;
                            if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                                ex["box-shadow"] = nlohmann::json::object();
                            auto& bs = ex["box-shadow"];
                            if (!bs.contains(st) || !bs[st].is_object())
                                bs[st] = nlohmann::json::object();
                            bs[st][field] = v2;
                            pc2->ctl.SetFloat(prop.c_str(), v2);

                            // 数值状态字段可编辑但状态色仍透明时，补一个可见默认色；
                            // 显式写入的 alpha=0 不覆盖（保留“该状态关闭阴影”语义）。
                            const bool explicitColor =
                                bs[st].contains("color") && bs[st]["color"].is_string();
                            const UIColor eff = pc2->ctl.GetColor(colorProp.c_str());
                            if (!explicitColor && eff.a == 0) {
                                bs[st]["color"] = "#00000066";
                                pc2->ctl.SetColor(colorProp.c_str(), UIColor{0, 0, 0, 102});
                            }
                        }
                        commitUndo("box-shadow." + st);
                    });
                    m_dynamicRows.push_back(nud);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + label;
                };

                auto renderStateRows = [&](const std::string& st, const std::string& display) {
                    const std::string group = std::string(u8"轮廓阴影 · ") + display;
                    makeGroupHeader(group, 12.0f);
                    if (m_collapsedGroups.count(group)) return;
                    stateColorRow(st, "box-shadow." + st + ".color");
                    stateField(st, "offset-x", "box-shadow." + st + ".offset-x",
                               "box-shadow-offset-x." + st, -256.0f, 256.0f, 1.0f);
                    stateField(st, "offset-y", "box-shadow." + st + ".offset-y",
                               "box-shadow-offset-y." + st, -256.0f, 256.0f, 1.0f);
                    stateField(st, "blur", "box-shadow." + st + ".blur",
                               "box-shadow-radius." + st, 0.0f, 64.0f, 1.0f);
                    stateField(st, "spread", "box-shadow." + st + ".spread",
                               "box-shadow-spread." + st, 0.0f, 64.0f, 1.0f);
                };

                renderStateRows("hover", u8"hover");
                renderStateRows("pressed", u8"pressed");
                renderStateRows("disabled", u8"disabled");
            }
            continue;
        }

        // font 对象键特判：字体名 string 行（引擎 kFont 运行时分发——
        // P032_37 批 button/check-box/win-frame 等补齐；font 为 $ref(font-spec)
        // 无 type 字段——按 key 判定而非 type）
        std::string effT = t;
        if (key == "font") effT = "string";

        // 通用枚举行（如 Shape 的 shape=rect/filled-rect/round-rect/circle/...）：
        // schema inline enum → ComboBox；此前只处理 string/number/integer/boolean，
        // enum 被直接 continue，导致 Shape 类型无法选择。
        if (spec.is_object() && spec.contains("enum") && spec["enum"].is_array()) {
            std::vector<std::string> enumVals;
            for (const auto& ev : spec["enum"])
                if (ev.is_string()) enumVals.push_back(ev.get<std::string>());
            if (!enumVals.empty()) {
                const std::string enumProp = jsonKeyToProp(key);
                makeLabel(key == "shape" ? u8"图形类型" : key);
                Control ecb = takePoolRow("enum:" + key, [&] {
                    Control c = m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                    for (int i = 0; i < (int)enumVals.size(); ++i)
                        m_ui->ComboBoxAddItem(c, enumVals[i], enumVals[i]);
                    return c;
                });
                ecb.SetRect(kPropInsetX, y, rowW, ctlH);
                auto indexOfEnum = [&]() -> int {
                    const std::string cur = m_schemaTarget.GetEnum(enumProp.c_str());
                    for (int i = 0; i < (int)enumVals.size(); ++i)
                        if (ieqNoCase(cur, enumVals[i])) return i;
                    return 0;
                };
                ecb.SetInt(PropertyNames::kSelectedIndex, indexOfEnum());
                m_rowRefreshers.push_back([this, ecb, enumProp, enumVals]() mutable {
                    const std::string cur = m_schemaTarget.GetEnum(enumProp.c_str());
                    for (int i = 0; i < (int)enumVals.size(); ++i)
                        if (ieqNoCase(cur, enumVals[i])) {
                            ecb.SetInt(PropertyNames::kSelectedIndex, i);
                            break;
                        }
                });
                ecb.SetCallback(PropertyNames::kEventSelectionChanged,
                                [this, ecb, enumProp, key, enumVals](const Event&) mutable {
                    if (m_propSync) return;
                    const int idx = ecb.GetInt(PropertyNames::kSelectedIndex);
                    if (idx < 0 || idx >= (int)enumVals.size()) return;
                    for (const auto& id : m_selIds) {
                        PlacedControl* pc2 = placedById(id);
                        if (!pc2 || !pc2->ctl.IsValid()) continue;
                        pc2->ctl.SetEnum(enumProp.c_str(), enumVals[idx].c_str());
                        pc2->model->props.extended[key] = enumVals[idx];
                    }
                    commitUndo("e:" + enumProp);
                    // Shape：图形类型决定可选属性集 → 延迟重建行（回调内不销毁本控件 ✗）
                    if (key == "shape") m_pendingPropRowsRebuild = true;
                });
                m_dynamicRows.push_back(ecb);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                ++rows;
                genKeys += " " + key;
                // Shape：图形类型 → 生效属性提示（现类型哪些字段真正影响绘制）
                if (key == "shape") {
                    const std::string curKind = m_schemaTarget.GetEnum(PropertyNames::kShape);
                    makeLabel(shapeKindHint(curKind.empty() ? shapeKind : curKind));
                    if (shapeMultiPrim)
                        makeLabel(u8"多图元模式：顶层图形属性被 primitives 替代");
                }
                continue;
            }
        }

        if (effT != "string" && effT != "number" && effT != "integer" && effT != "boolean") continue;

        // font 对象键：字体名 ComboBox（注册字体清单枚举——防手输拼写错误；
        // 写回/读回经引擎 P0-46 string 别名通道 → Enum）
        if (key == "font") {
            makeLabel(key);
            // 引擎字体枚举清单 API（单一数据源——P047_48 批 2.3）；
            // P0-47 扩展：kFont 未设置时引擎读回实际生效的缺省字体名——
            // 无需"(缺省)"虚拟项，直接按读回名匹配选中
            const auto fontNames = UICornerstone::UICornerstone::GetFontNames();
            Control fcb = takePoolRow("enum:font", [&] {
                Control c = m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
                for (int i = 0; i < (int)fontNames.size(); ++i)
                    m_ui->ComboBoxAddItem(c, fontNames[i], fontNames[i]);
                return c;
            });
            fcb.SetRect(kPropInsetX, y, rowW, ctlH);
            const std::string cur = m_schemaTarget.GetString(PropertyNames::kFont);
            int curIdx = 0;
            for (int i = 0; i < (int)fontNames.size(); ++i)
                if (ieqNoCase(cur, fontNames[i])) curIdx = i;
            fcb.SetInt(PropertyNames::kSelectedIndex, curIdx);
            m_rowRefreshers.push_back([this, fcb, fontNames]() mutable {
                const std::string cur2 = m_schemaTarget.GetString(PropertyNames::kFont);
                for (int i = 0; i < (int)fontNames.size(); ++i)
                    if (ieqNoCase(cur2, fontNames[i])) {
                        fcb.SetInt(PropertyNames::kSelectedIndex, i);
                        break;
                    }
            });
            fcb.SetCallback(PropertyNames::kEventSelectionChanged,
                            [this, fcb, fontNames](const Event&) mutable {
                const int idx = fcb.GetInt(PropertyNames::kSelectedIndex);
                if (idx >= 0 && idx < (int)fontNames.size()) {
                    for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
                        PlacedControl* pc2 = placedById(id);
                        if (!pc2 || !pc2->ctl.IsValid()) continue;
                        pc2->ctl.SetString(PropertyNames::kFont, fontNames[idx]);
                        pc2->model->props.extended["font"] = fontNames[idx];   // 模型同步
                    }
                }
            });
            m_dynamicRows.push_back(fcb);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " font";
            continue;
        }

        // schema 键 → 运行时属性：kebab 规则 + 引擎命名差异特例
        std::string prop = jsonKeyToProp(key);
        if (key == "text" && textIsCaption) prop = PropertyNames::kCaption;
        if (key == "border-visible") continue;   // 已并入边框色组（槽后开关行）——通用循环不生成

        // （path→animation 特判已删：引擎 P0-24 别名生效，path 即运行时键）
        // UI 标签统一使用层级点号；运行时属性仍用 kebab-case。
        makeLabel(key == "text-shadow-blur" ? u8"text-shadow.blur" : key);

        if (effT == "string") {
            // TextArea：多行值（如 Label 文本含换行）直接输入真实换行，
            // 无需转义；行高 40 容两行，超出内部滚动
            Control ta = takePoolRow("txt:" + key, [&] {
                return m_ui->CreateTextArea(0, 0, rowW, kPropTextAreaH);
            });
            ta.SetRect(kPropInsetX, y, rowW, kPropTextAreaH);
            ta.SetBool(PropertyNames::kAutoScroll, false);   // P0-68：编辑式光标跟随（显式，不依赖缺省）
            // 编程创建无主题：显式深色面板协调样式
            ta.SetStateColor(PropertyNames::kBackground,
                             UIStateColor{kPropPanelBg, kPropPanelBg, kPropPanelBg, kPropPanelBg});
            ta.SetStateColor(PropertyNames::kText,
                             UIStateColor{kPropPanelText, kPropPanelText, kPropPanelText, kPropPanelText});
            ta.SetStateColor(PropertyNames::kBorder,
                             UIStateColor{kPropPanelBorder, kPropPanelBorderFocus, kPropPanelBorderFocus, kPropPanelBorder});
            // 内部文本 Label 键分派：check-box（无 caption 属性分发）与 win-frame
            // （title 键）经其内部 Label 直控（Label caption 读写完整）；其余直设属性
            const bool viaLabel = (m_schemaType == "check-box" || m_schemaType == "win-frame");
            const char* innerKey = (m_schemaType == "win-frame")
                ? PropertyNames::kTitleLabel : PropertyNames::kCaptionLabel;
            std::string v;
            if (viaLabel) {
                void* h = m_schemaTarget.GetPtr(innerKey);
                v = h ? m_viewport->FromHandle(h).GetString(PropertyNames::kCaption) : "";
            } else {
                v = m_schemaTarget.GetString(prop.c_str());
                // 路径类引擎只写不读（normal-image 等）——extended 兜底显示
                if (v.empty() && isPathLikeProp(prop)) {
                    if (ControlModel* m2 = findModel(m_selectedId))
                        v = m2->props.extended.value(prop, "");
                }
            }
            ta.SetString(PropertyNames::kTextContent, v);
            // E：刷值闭包（同类型复用时重读选中控件值回填）
            m_rowRefreshers.push_back([this, ta, prop, viaLabel, innerKey]() mutable {
                std::string rv;
                if (viaLabel) {
                    void* h = m_schemaTarget.GetPtr(innerKey);
                    rv = h ? m_viewport->FromHandle(h).GetString(PropertyNames::kCaption) : "";
                } else {
                    rv = m_schemaTarget.GetString(prop.c_str());
                    if (rv.empty() && isPathLikeProp(prop)) {
                        if (ControlModel* m2 = findModel(m_selectedId))
                            rv = m2->props.extended.value(prop, "");
                    }
                }
                ta.SetString(PropertyNames::kTextContent, rv);
            });
            // 文本行（caption/title）与固定区"文本"行双向同步
            const bool isCaptionRow = (prop == PropertyNames::kCaption || prop == "title");
            if (isCaptionRow) m_captionEditor = ta;
            ta.SetCallback(PropertyNames::kEventTextChanged,
                           [this, prop, isCaptionRow](const Event& e) {
                               if (m_propSync) return;
                               if (m_selIds.empty()) return;
                               const std::string v2 =
                                   sanitizePropValue(prop, e.GetTextChanged());
                               if (isCaptionRow && m_propCaption.IsValid()) {
                                   m_propSync = true;
                                   m_propCaption.SetString(PropertyNames::kTextContent, v2);
                                   m_propSync = false;
                               }
                               if (isPathLikeProp(prop)) {
                                   // textChanged 每键写回——过滤明显无效中间态
                                   // （空串/无扩展名且非 provider: 引用），避免
                                   // loadFromFile 过程性失败日志刷屏；空串引擎无
                                   // 卸载语义，保持上次有效值
                                   const bool providerRef =
                                       v2.rfind("provider:", 0) == 0;
                                   // 空串放行（引擎加载失败 → Actor 无纹理 →
                                   // 图消失 = 用户视角的"删除"）；仅过滤非空
                                   // 无扩展名的中间态（'D:' 等 drive-relative
                                   // 会拼 basePath 刷失败日志）
                                   if (!providerRef && !v2.empty() &&
                                       v2.find('.') == std::string::npos)
                                       return;
                               }
                               for (const auto& id : m_selIds)   // P2 多选：批量写全部选中
                                   writeStringPropTo(id, prop, v2);
                               // playing 状态不干预：引擎 wasPlaying 语义
                               // （播放中换动画→重播、暂停中换→保持暂停）；
                               // 首次预览由 placeControl 放置时自动播放承担
                           });
            m_dynamicRows.push_back(ta);
            m_dynamicRowY.push_back(y);
            y += kPropTextAreaH + rowGap;
        } else if (effT == "number" || effT == "integer") {
            const bool isInt = (t == "integer");
            auto extNum = [&](const std::string& k) -> float {
                auto it = m->props.extended.find(k);
                return (it != m->props.extended.end() && it->is_number())
                    ? it->get<float>() : 0.0f;
            };
            const auto exIt = m->props.extended.find(prop);
            const bool textRow = IsEditingComponent() ||
                                 (exIt != m->props.extended.end() && exIt->is_string());
            if (textRow) {
                // 组件模板：数值行直接输入数字或 {{prop}}（无需 fx ✗）
                std::string txt;
                if (exIt != m->props.extended.end() && exIt->is_string()) {
                    txt = exIt->get<std::string>();
                } else {
                    float v = isInt ? (float)m_schemaTarget.GetInt(prop.c_str())
                                    : m_schemaTarget.GetFloat(prop.c_str());
                    if (v <= 0 && (prop == "font-size" || prop == "caption-size"))
                        v = extNum("font-size");
                    std::ostringstream os;
                    if (isInt) os << (int)v; else os << v;
                    txt = os.str();
                }
                Control eb = takePoolRow("exprnum:" + key, [&] {
                    return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
                });
                eb.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                eb.SetString(PropertyNames::kTextContent, txt);
                eb.SetString(PropertyNames::kPlaceholder, "{{fontSize}}");
                eb.SetCallback(PropertyNames::kEventTextChanged,
                               [this, prop, isInt](const Event& e) {
                    ControlModel* mm = findModel(m_selectedId);
                    if (!mm) return;
                    const std::string tx = e.GetTextChanged();
                    if (tx.empty()) {
                        mm->props.extended.erase(prop);
                        commitUndo("n:" + prop);
                        return;
                    }
                    if (tx.find("{{") != std::string::npos) {
                        mm->props.extended[prop] = tx;
                        commitUndo("n:" + prop);
                        return;
                    }
                    try {
                        const double dv = std::stod(tx);
                        for (const auto& id : m_selIds) {
                            PlacedControl* pc2 = placedById(id);
                            if (!pc2 || !pc2->ctl.IsValid()) continue;
                            if (isInt) pc2->ctl.SetInt(prop.c_str(), (int)dv);
                            else pc2->ctl.SetFloat(prop.c_str(), (float)dv);
                            pc2->model->props.extended[prop] =
                                isInt ? nlohmann::json((int)dv) : nlohmann::json(dv);
                        }
                        mm->props.extended[prop] =
                            isInt ? nlohmann::json((int)dv) : nlohmann::json(dv);
                    } catch (...) {
                        mm->props.extended[prop] = tx;   // 保留用户输入待修正
                    }
                    commitUndo("n:" + prop);
                });
                m_dynamicRows.push_back(eb);
                m_dynamicRowY.push_back(y);
                y += ctlH + rowGap;
                genKeys += " " + key;
                ++rows;
                continue;
            }
            Control nud = takePoolRow("nud:" + key, [&] {
                return m_ui->CreateNumericUpDown(0, 0, rowW, kPropCtlH);
            });
            nud.SetRect(kPropInsetX, y, rowW, kPropCtlH);
            nud.SetFloat(PropertyNames::kStep, isInt ? 1.0f : 0.1f);
            nud.SetInt(PropertyNames::kDecimals, isInt ? 0 : 1);
            float v = isInt ? (float)m_schemaTarget.GetInt(prop.c_str())
                            : m_schemaTarget.GetFloat(prop.c_str());
            if (v <= 0 && (prop == "font-size" || prop == "caption-size"))
                v = extNum("font-size");
            if (v > 0) nud.SetFloat(PropertyNames::kValue, v);
            m_rowRefreshers.push_back([this, nud, prop, isInt,
                                       fsFallback = extNum("font-size")]() mutable {
                float rv = isInt ? (float)m_schemaTarget.GetInt(prop.c_str())
                                 : m_schemaTarget.GetFloat(prop.c_str());
                if (rv <= 0 && (prop == "font-size" || prop == "caption-size"))
                    rv = fsFallback;
                if (rv > 0) nud.SetFloat(PropertyNames::kValue, rv);
            });
            nud.SetCallback(PropertyNames::kEventValueChanged,
                            [this, prop, isInt](const Event& e) {
                                const float v2 = e.GetValueChanged();
                                for (const auto& id : m_selIds) {
                                    PlacedControl* pc2 = placedById(id);
                                    if (!pc2 || !pc2->ctl.IsValid()) continue;
                                    if (isInt) pc2->ctl.SetInt(prop.c_str(), (int)v2);
                                    else pc2->ctl.SetFloat(prop.c_str(), v2);
                                    pc2->model->props.extended[prop] =
                                        isInt ? nlohmann::json((int)v2) : nlohmann::json(v2);

                                    // text-shadow.blur 单独可编辑：若文字阴影尚未启用/颜色透明，
                                    // 自动启用并补默认色，避免“改了 blur 但看不到效果”。
                                    if (prop == PropertyNames::kTextShadowBlur && v2 > 0.0f) {
                                        auto& ex2 = pc2->model->props.extended;
                                        if (ex2.contains("shadow") && ex2["shadow"].is_object())
                                            ex2["shadow"]["enabled"] = true;
                                        else
                                            ex2["shadow"] = true;
                                        pc2->ctl.SetBool(PropertyNames::kShadow, true);

                                        const UIColor shc = pc2->ctl.GetColor(PropertyNames::kTextShadow);
                                        if (shc.a == 0) {
                                            if (!ex2.contains("colors") || !ex2["colors"].is_object())
                                                ex2["colors"] = nlohmann::json::object();
                                            auto& cg = ex2["colors"];
                                            if (!cg.contains("text-shadow") || !cg["text-shadow"].is_object())
                                                cg["text-shadow"] = nlohmann::json::object();
                                            cg["text-shadow"]["normal"] = "#00000078";
                                            pc2->ctl.SetColor(PropertyNames::kTextShadow,
                                                              UIColor{0, 0, 0, 120});
                                        }
                                    }
                                }
                                commitUndo("n:" + prop);
                            });
            m_dynamicRows.push_back(nud);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
        } else if (IsEditingComponent()) {
            // 组件模板：bool 行直接输入 true/false/{{prop}}（无需 raw JSON/fx ✗）
            std::string txt;
            if (auto it = m->props.extended.find(prop);
                it != m->props.extended.end() && it->is_string()) {
                txt = it->get<std::string>();
            } else {
                bool bv = false;
                if (prop == PropertyNames::kReorderable) {
                    bv = m->props.extended.value(PropertyNames::kReorderable, false);
                } else {
                    bv = m_schemaTarget.GetBool(prop.c_str());
                }
                txt = bv ? "true" : "false";
            }
            Control eb = takePoolRow("exprbool:" + key, [&] {
                return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
            });
            eb.SetRect(kPropInsetX, y, rowW, kPropCtlH);
            eb.SetString(PropertyNames::kTextContent, txt);
            eb.SetString(PropertyNames::kPlaceholder, "true / false / {{flag}}");
            eb.SetCallback(PropertyNames::kEventTextChanged,
                           [this, prop](const Event& e) {
                ControlModel* mm = findModel(m_selectedId);
                if (!mm) return;
                const std::string t = e.GetTextChanged();
                if (t.empty()) {
                    mm->props.extended.erase(prop);
                    commitUndo("b:" + prop);
                    return;
                }
                bool bv = false;
                bool isBool = false;
                if (t == "true" || t == "1") { bv = true; isBool = true; }
                else if (t == "false" || t == "0") { bv = false; isBool = true; }
                if (!isBool) {
                    mm->props.extended[prop] = t;   // 占位/非法输入留待修正
                    commitUndo("b:" + prop);
                    return;
                }
                for (const auto& id : m_selIds) {
                    PlacedControl* pc2 = placedById(id);
                    if (!pc2 || !pc2->ctl.IsValid()) continue;
                    if (prop == PropertyNames::kReorderable) {
                        pc2->ctl.SetBool(PropertyNames::kReorderable, 0);
                        pc2->ctl.SetBool(PropertyNames::kDraggable, 0);
                        pc2->ctl.SetBool(PropertyNames::kDroppable, 0);
                    } else {
                        pc2->ctl.SetBool(prop.c_str(), bv);
                    }
                    pc2->model->props.extended[prop] = bv;
                }
                commitUndo("b:" + prop);
            });
            m_dynamicRows.push_back(eb);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
        } else {
            Control cb = takePoolRow("chk:" + key, [&] {
                return m_ui->CreateCheckBox(key, 0, 0, rowW, kPropCheckH);
            });
            cb.SetRect(kPropInsetX, y, rowW, kPropCheckH);
            cb.SetBool(PropertyNames::kTriState, false);   // bool 属性两态（引擎缺省三态循环）
            // CheckBox 不发 click，发 check-changed（intVal=CheckState 枚举）
            cb.SetCallback(PropertyNames::kEventCheckChanged,
                           [this, prop](const Event& e) {
                const bool v2 = e.GetCheckState() != 0;
                for (const auto& id : m_selIds) {   // P2 多选：批量写全部选中
                    PlacedControl* pc2 = placedById(id);
                    if (!pc2 || !pc2->ctl.IsValid()) continue;
                    if (prop == PropertyNames::kReorderable) {
                        // 设计态：旗标只进模型（导出/预览生效）；live 控件保持关闭——
                        // 否则引擎内置拖拽在设计画布内激活，与宿主页签拖动互斗（双 ghost）✗
                        pc2->ctl.SetBool(PropertyNames::kReorderable, 0);
                        pc2->ctl.SetBool(PropertyNames::kDraggable, 0);
                        pc2->ctl.SetBool(PropertyNames::kDroppable, 0);
                    } else {
                        pc2->ctl.SetBool(prop.c_str(), v2);
                    }
                    pc2->model->props.extended[prop] = v2;   // 模型同步
                }
                commitUndo("b:" + prop);   // F2.5：勾选行
                // Shape clip 切换：多图元溢出提示文案依赖 clip 状态 → 延迟重建行
                if (prop == PropertyNames::kClipShape) m_pendingPropRowsRebuild = true;
            });
            // 勾选状态回填（引擎 getter 补齐后 text-shadow-enable 等可读回）；
            // reorderable 读模型（设计态 live 恒关闭，读 live 会"勾选即弹回"）✓
            auto checkedOf = [this, prop]() -> bool {
                if (prop == PropertyNames::kReorderable) {
                    if (ControlModel* m = findModel(m_schemaTarget.GetId()))
                        return m->props.extended.value(PropertyNames::kReorderable, false);
                }
                return m_schemaTarget.GetBool(prop.c_str());
            };
            cb.SetBool(PropertyNames::kChecked, checkedOf());
            m_rowRefreshers.push_back([this, cb, prop, checkedOf]() mutable {
                cb.SetBool(PropertyNames::kChecked, checkedOf());
            });
            m_dynamicRows.push_back(cb);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
        }
        ++rows;
        genKeys += " " + key;
    }

    // ── 通用内嵌控件（CR20261116001）：属性级 x-embedded-control ──
    // 默认折叠组；展开后按目标 $defs 生成标量行；读写经 GetPtr(handle)，
    // 模型持久化到 host.extended[persist][path]；hostForwarded/exclude/propertyMap
    // 与引擎 schema 契约一致（V1：Button/CheckBox caption-label → label）。
    {
        auto resolveSpec = [&](const nlohmann::json& sp) -> const nlohmann::json* {
            if (sp.is_object() && sp.contains("$ref") && sp["$ref"].is_string()) {
                const std::string ref = sp["$ref"].get<std::string>();
                const size_t slash = ref.find_last_of('/');
                const std::string dn = slash == std::string::npos ? ref : ref.substr(slash + 1);
                if (defs.contains(dn)) return &defs[dn];
            }
            return &sp;
        };
        auto pathMatch = [](const std::string& p, const nlohmann::json& arr) {
            if (!arr.is_array()) return false;
            for (const auto& e : arr) {
                if (!e.is_string()) continue;
                const std::string s = e.get<std::string>();
                if (p == s) return true;
                if (p.size() > s.size() && p.compare(0, s.size(), s) == 0 && p[s.size()] == '.')
                    return true;
            }
            return false;
        };
        auto innerNow = [this](const std::string& handle) -> Control {
            if (!m_schemaTarget.IsValid() || handle.empty()) return Control();
            void* h = m_schemaTarget.GetPtr(handle.c_str());
            return h ? m_viewport->FromHandle(h) : Control();
        };
        auto writeModelPath = [this](const std::string& persist, const std::string& path,
                                     const nlohmann::json& v) {
            ControlModel* mm = findModel(m_selectedId);
            if (!mm) return;
            nlohmann::json* node = &mm->props.extended[persist];
            if (!node->is_object()) *node = nlohmann::json::object();
            std::string rest = path;
            for (;;) {
                const size_t dot = rest.find('.');
                if (dot == std::string::npos) { (*node)[rest] = v; break; }
                const std::string head = rest.substr(0, dot);
                if (!node->contains(head) || !(*node)[head].is_object())
                    (*node)[head] = nlohmann::json::object();
                node = &(*node)[head];
                rest = rest.substr(dot + 1);
            }
        };
        auto ensureShadow = [this](Control in) {
            if (!in.IsValid() || in.GetBool(PropertyNames::kShadow)) return;
            in.SetBool(PropertyNames::kShadow, true);
            if (m_schemaTarget.IsValid()) m_schemaTarget.SetBool(PropertyNames::kShadow, true);
            if (ControlModel* mm = findModel(m_selectedId)) {
                auto& sh = mm->props.extended["shadow"];
                if (sh.is_object()) sh["enabled"] = true;
                else sh = true;
            }
            if (in.GetColor(PropertyNames::kTextShadow).a == 0)
                writeColorSlotTo(m_selectedId, "text-shadow", "text-shadow", UIColor{0, 0, 0, 120});
        };
        for (const auto& kv : merged.items()) {
            const nlohmann::json& spec = kv.value();
            if (!spec.is_object() || !spec.contains("x-embedded-control") ||
                !spec["x-embedded-control"].is_object())
                continue;
            const nlohmann::json& ec = spec["x-embedded-control"];
            const std::string targetType = ec.value("schema", std::string());
            if (targetType.empty() || !defs.contains(targetType) ||
                !defs[targetType].contains("properties"))
                continue;
            if (ec.contains("owned") && ec["owned"].is_boolean() && !ec["owned"].get<bool>())
                continue;
            const std::string handle = ec.value("handle", kv.key());
            const std::string persist = ec.value("persist", kv.key());
            const std::string groupName = ec.value("group", std::string(u8"内嵌控件"));
            makeGroupHeader(groupName);
            if (m_collapsedGroups.count(groupName)) continue;
            Control inner = innerNow(handle);
            if (!inner.IsValid()) {
                makeLabel(u8"内嵌控件不可用：" + (handle.empty() ? u8"未知句柄" : handle));
                continue;
            }
            if (ec.contains("hostForwarded")) {
                const bool hostFont = pathMatch("font", ec["hostForwarded"]) ||
                                      pathMatch("font-size", ec["hostForwarded"]);
                const bool hostColor = pathMatch("colors", ec["hostForwarded"]);
                if (hostFont || hostColor)
                    makeLabel(u8"字体/颜色：用上方分组");
            }
            auto fwd = [&](const std::string& p) {
                return ec.contains("hostForwarded") && pathMatch(p, ec["hostForwarded"]);
            };
            auto exc = [&](const std::string& p) {
                return ec.contains("exclude") && pathMatch(p, ec["exclude"]);
            };
            auto inc = [&](const std::string& p) {
                if (!ec.contains("include") || !ec["include"].is_array() || ec["include"].empty())
                    return true;
                return pathMatch(p, ec["include"]);
            };
            auto runtimeOf = [&](const std::string& p) -> std::string {
                if (ec.contains("propertyMap") && ec["propertyMap"].is_object() &&
                    ec["propertyMap"].contains(p) && ec["propertyMap"][p].is_string())
                    return ec["propertyMap"][p].get<std::string>();
                return p;
            };
            struct EmbField {
                std::string path, runtime, type;
                std::vector<std::string> enums;
            };
            std::vector<EmbField> fields;
            auto addField = [&](const std::string& path, const nlohmann::json& raw) {
                if (fwd(path) || exc(path) || !inc(path)) return;
                static const char* kUnsafe[] = {
                    "type", "clickable", "debug-draw", "expand", "offset", "size", "style",
                    "font-file", "font-resource", "caption", "font", "font-size", "colors",
                    "text-shadow-blur",
                };
                for (const char* u : kUnsafe)
                    if (path == u) return;
                const nlohmann::json* sp = resolveSpec(raw);
                if (!sp || !sp->is_object()) return;
                EmbField f;
                f.path = path;
                f.runtime = runtimeOf(path);
                f.type = sp->value("type", std::string());
                if (sp->contains("enum") && (*sp)["enum"].is_array()) {
                    for (const auto& e : (*sp)["enum"])
                        if (e.is_string()) f.enums.push_back(e.get<std::string>());
                    if (!f.enums.empty()) f.type = "enum";
                }
                if (f.type != "integer" && f.type != "number" &&
                    f.type != "boolean" && f.type != "string" && f.type != "enum")
                    return;
                fields.push_back(std::move(f));
            };
            const auto& tprops = defs[targetType]["properties"];
            for (const auto& p : tprops.items()) {
                if (p.key() == "shadow") continue;
                addField(p.key(), p.value());
            }
            // shadow 对象：hostForwarded 已排除 enabled/offset，仅生成 blur
            // （propertyMap：shadow.blur → text-shadow-blur）
            if (tprops.contains("shadow")) {
                const nlohmann::json* sh = resolveSpec(tprops["shadow"]);
                if (sh && sh->is_object() && sh->contains("properties"))
                    for (const auto& q : (*sh)["properties"].items())
                        addField("shadow." + q.key(), q.value());
            }
            for (const auto& f : fields) {
                makeLabel(f.path);
                const std::string rowKey = std::string("emb:") +
                    (f.type == "enum" ? "enum" : f.type == "boolean" ? "chk" :
                     f.type == "string" ? "txt" : "nud") +
                    ":" + handle + ":" + f.path;
                if (f.type == "enum") {
                    Control cb = takePoolRow(rowKey, [&] {
                        Control c = m_ui->CreateComboBox(0, 0, rowW, ctlH);
                        for (const auto& v : f.enums) m_ui->ComboBoxAddItem(c, v, v);
                        return c;
                    });
                    cb.SetRect(kPropInsetX, y, rowW, ctlH);
                    auto idxNow = [innerNow, handle, f]() -> int {
                        Control in = innerNow(handle);
                        if (!in.IsValid()) return -1;
                        const std::string cur = in.GetEnum(f.runtime.c_str());
                        for (int i = 0; i < (int)f.enums.size(); ++i)
                            if (ieqNoCase(cur, f.enums[i])) return i;
                        return -1;
                    };
                    cb.SetInt(PropertyNames::kSelectedIndex, idxNow());
                    m_rowRefreshers.push_back([cb, idxNow]() mutable {
                        cb.SetInt(PropertyNames::kSelectedIndex, idxNow());
                    });
                    cb.SetCallback(PropertyNames::kEventSelectionChanged,
                                   [this, cb, f, persist, handle,
                                    innerNow, writeModelPath](const Event&) mutable {
                        if (m_propSync) return;
                        const int idx = cb.GetInt(PropertyNames::kSelectedIndex);
                        if (idx < 0 || idx >= (int)f.enums.size()) return;
                        Control in = innerNow(handle);
                        if (in.IsValid())
                            in.SetEnum(f.runtime.c_str(), f.enums[idx].c_str());
                        writeModelPath(persist, f.path, f.enums[idx]);
                        commitUndo("emb:" + persist + ":" + f.path);
                    });
                    m_dynamicRows.push_back(cb);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + rowKey;
                    continue;
                }
                if (f.type == "boolean") {
                    Control cb = takePoolRow(rowKey, [&] {
                        return m_ui->CreateCheckBox(f.path, 0, 0, rowW, kPropCheckH);
                    });
                    cb.SetRect(kPropInsetX, y, rowW, kPropCheckH);
                    cb.SetBool(PropertyNames::kTriState, false);
                    auto boolNow = [innerNow, handle, f]() -> bool {
                        Control in = innerNow(handle);
                        return in.IsValid() && in.GetBool(f.runtime.c_str());
                    };
                    cb.SetBool(PropertyNames::kChecked, boolNow());
                    m_rowRefreshers.push_back([cb, boolNow]() mutable {
                        cb.SetBool(PropertyNames::kChecked, boolNow());
                    });
                    cb.SetCallback(PropertyNames::kEventCheckChanged,
                                   [this, f, persist, handle,
                                    innerNow, writeModelPath](const Event& e) {
                        if (m_propSync) return;
                        const bool v = e.GetCheckState() != 0;
                        Control in = innerNow(handle);
                        if (in.IsValid()) in.SetBool(f.runtime.c_str(), v);
                        writeModelPath(persist, f.path, v);
                        commitUndo("emb:" + persist + ":" + f.path);
                    });
                    m_dynamicRows.push_back(cb);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + rowKey;
                    continue;
                }
                if (f.type == "integer" || f.type == "number") {
                    Control nud = takePoolRow(rowKey, [&] {
                        return m_ui->CreateNumericUpDown(0, 0, rowW, kPropCtlH);
                    });
                    nud.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                    nud.SetFloat(PropertyNames::kStep, f.type == "integer" ? 1.0f : 0.1f);
                    nud.SetInt(PropertyNames::kDecimals, f.type == "integer" ? 0 : 1);
                    auto valNow = [innerNow, handle, f]() -> float {
                        Control in = innerNow(handle);
                        if (!in.IsValid()) return 0.0f;
                        return f.type == "integer" ? (float)in.GetInt(f.runtime.c_str())
                                                   : in.GetFloat(f.runtime.c_str());
                    };
                    nud.SetFloat(PropertyNames::kValue, valNow());
                    m_rowRefreshers.push_back([nud, valNow]() mutable {
                        nud.SetFloat(PropertyNames::kValue, valNow());
                    });
                    nud.SetCallback(PropertyNames::kEventValueChanged,
                                    [this, f, persist, handle,
                                     innerNow, writeModelPath, ensureShadow](const Event& e) {
                        if (m_propSync) return;
                        const float v = e.GetValueChanged();
                        Control in = innerNow(handle);
                        if (in.IsValid()) {
                            if (f.type == "integer") in.SetInt(f.runtime.c_str(), (int)v);
                            else in.SetFloat(f.runtime.c_str(), v);
                            if (f.path == "shadow.blur" && v > 0.0f) ensureShadow(in);
                        }
                        writeModelPath(persist, f.path,
                                       f.type == "integer" ? nlohmann::json((int)v)
                                                           : nlohmann::json(v));
                        commitUndo("emb:" + persist + ":" + f.path);
                    });
                    m_dynamicRows.push_back(nud);
                    m_dynamicRowY.push_back(y);
                    y += ctlH + rowGap;
                    ++rows;
                    genKeys += " " + rowKey;
                    continue;
                }
                if (f.type == "string") {
                    Control eb = takePoolRow(rowKey, [&] {
                        return m_ui->CreateEditBox(0, 0, rowW, kPropCtlH);
                    });
                    eb.SetRect(kPropInsetX, y, rowW, kPropCtlH);
                    auto strNow = [innerNow, handle, f]() -> std::string {
                        Control in = innerNow(handle);
                        return in.IsValid() ? in.GetString(f.runtime.c_str()) : std::string();
                    };
                    eb.SetString(PropertyNames::kTextContent, strNow());
                    m_rowRefreshers.push_back([eb, strNow]() mutable {
                        eb.SetString(PropertyNames::kTextContent, strNow());
                    });
                    eb.SetCallback(PropertyNames::kEventTextChanged,
                                   [this, f, persist, handle,
                                    innerNow, writeModelPath](const Event& e) {
                        if (m_propSync) return;
                        const std::string v = e.GetTextChanged();
                        Control in = innerNow(handle);
                        if (in.IsValid()) in.SetString(f.runtime.c_str(), v);
                        writeModelPath(persist, f.path, v);
                        commitUndo("emb:" + persist + ":" + f.path);
                    });
                    m_dynamicRows.push_back(eb);
                    m_dynamicRowY.push_back(y);
                    y += kPropCtlH + rowGap;
                    ++rows;
                    genKeys += " " + rowKey;
                    continue;
                }
            }
        }
    }

    // 组件模板：visible/enabled 固定开关的表达式行（直接输入 {{prop}} ✗）
    if (IsEditingComponent() && m_selIds.size() == 1) {
        auto syncFixed = [this](const std::string& k, bool expr, bool bv) {
            Control cb = (k == "visible") ? m_propVisible : m_propEnabled;
            if (!cb.IsValid()) return;
            const bool old = m_propSync;
            m_propSync = true;
            cb.SetBool(PropertyNames::kTriState, expr ? 1 : 0);
            if (expr) cb.SetEnum(PropertyNames::kCheckState, PropertyNames::kCheckIndeterminate);
            else cb.SetBool(PropertyNames::kChecked, bv);
            cb.SetBool(PropertyNames::kEnabled, expr ? 0 : 1);
            m_propSync = old;
        };
        for (const std::string fk : { std::string("visible"), std::string("enabled") }) {
            makeLabel(fk + u8"（表达式）");
            std::string txt;
            if (auto it = m->props.extended.find(fk);
                it != m->props.extended.end() && it->is_string()) {
                txt = it->get<std::string>();
            } else if (fk == "visible") {
                txt = m->props.visible ? "true" : "false";
            } else {
                txt = m_schemaTarget.GetBool(fk.c_str()) ? "true" : "false";
            }
            Control eb = takePoolRow("exprfixed:" + fk, [&] {
                return m_ui->CreateEditBox(kPropInsetX, y, rowW, kPropCtlH);
            });
            eb.SetRect(kPropInsetX, y, rowW, kPropCtlH);
            eb.SetString(PropertyNames::kTextContent, txt);
            eb.SetString(PropertyNames::kPlaceholder, "{{flag}}");
            eb.SetCallback(PropertyNames::kEventTextChanged,
                           [this, fk, syncFixed](const Event& e) {
                ControlModel* mm = findModel(m_selectedId);
                if (!mm) return;
                const std::string t = e.GetTextChanged();
                if (t.find("{{") != std::string::npos) {
                    mm->props.extended[fk] = t;   // 占位符原样保留
                    if (fk == "visible") {
                        mm->props.visible = true;
                        for (const auto& id : m_selIds)
                            if (PlacedControl* p2 = placedById(id)) p2->model->props.visible = true;
                    }
                    syncFixed(fk, true, true);
                    commitUndo("b:" + fk);
                    return;
                }
                if (t.empty()) {
                    mm->props.extended.erase(fk);
                    const bool cur = (fk == "visible")
                        ? (placedById(m_selectedId) && placedById(m_selectedId)->ctl.IsValid()
                               ? placedById(m_selectedId)->ctl.GetBool(PropertyNames::kVisible)
                               : true)
                        : (m_schemaTarget.GetBool(fk.c_str()));
                    syncFixed(fk, false, cur);
                    commitUndo("b:" + fk);
                    return;
                }
                const bool bv = (t == "true" || t == "1");
                if (t != "true" && t != "false" && t != "1" && t != "0") {
                    mm->props.extended[fk] = t;
                    syncFixed(fk, true, true);
                    commitUndo("b:" + fk);
                    return;
                }
                mm->props.extended.erase(fk);
                if (fk == "visible") mm->props.visible = bv;
                for (const auto& id : m_selIds) {
                    PlacedControl* pc2 = placedById(id);
                    if (!pc2 || !pc2->ctl.IsValid()) continue;
                    if (fk == "visible") pc2->model->props.visible = bv;
                    pc2->ctl.SetBool(fk.c_str(), bv);
                }
                syncFixed(fk, false, bv);
                commitUndo("b:" + fk);
            });
            m_dynamicRows.push_back(eb);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " " + fk + ":expr";
        }
    }

    // P0-90：Tab 页签配色行（单色键；引擎 tab-* 直通——extended 持久化 + 引擎读回刷新）
    // 归入"页签配色"分组（可折叠，与其他分组一致）；"内容区底色"不生成——内容区被
    // 当前页 Panel 完全覆盖（applyCurrentPage 页 rect=内容区），视觉无效（用户实测）
    if (m_schemaType == "tab-control" && m_selIds.size() == 1) {
        makeGroupHeader(u8"页签配色");
        if (!m_collapsedGroups.count(u8"页签配色")) {
        static const struct { const char* key; const char* label; } kTabColors[] = {
            { PropertyNames::kTabBackground,         u8"页签背景（常态）" },
            { PropertyNames::kTabHoverBackground,    u8"页签背景（悬停）" },
            { PropertyNames::kTabSelectedBackground, u8"页签背景（选中）" },
            { PropertyNames::kTabIndicatorColor,     u8"选中指示条" },
        };
        for (const auto& tc : kTabColors) {
            makeLabel(tc.label);
            PlacedControl* pcT = placedById(m_selectedId);
            char hex[12] = "#00000000";
            if (pcT && pcT->ctl.IsValid()) {
                const UIColor cc = pcT->ctl.GetColor(tc.key);
                std::snprintf(hex, sizeof(hex), "#%02X%02X%02X%02X", cc.r, cc.g, cc.b, cc.a);
            }
            Control cp = takePoolRow(std::string("tabcolor:") + tc.key, [&] {
                return m_ui->CreateColorPicker(kPropInsetX, y, kColorRowW, ctlH, hex);
            });
            cp.SetRect(kPropInsetX, y, kColorRowW, ctlH);
            cp.SetString(PropertyNames::kColor, hex);
            cp.SetString(PropertyNames::kTextContent, hex);
            const std::string keyCopy = tc.key;
            m_rowRefreshers.push_back([this, cp, keyCopy]() mutable {
                PlacedControl* pcR = placedById(m_selectedId);
                if (!pcR || !pcR->ctl.IsValid()) return;
                const UIColor cc = pcR->ctl.GetColor(keyCopy.c_str());
                char h2[12];
                std::snprintf(h2, sizeof(h2), "#%02X%02X%02X%02X", cc.r, cc.g, cc.b, cc.a);
                cp.SetString(PropertyNames::kColor, h2);
                cp.SetString(PropertyNames::kTextContent, h2);
            });
            cp.SetCallback(PropertyNames::kEventColorChanged, [this, keyCopy](const Event& e) {
                if (m_propSync) return;
                writeTabColorTo(m_selectedId, keyCopy, e.GetChangedColor());
            });
            m_fixedWidthRows.insert(m_dynamicRows.size());
            m_dynamicRows.push_back(cp);
            m_dynamicRowY.push_back(y);
            y += ctlH + rowGap;
            ++rows;
            genKeys += " ";
            genKeys += keyCopy;
        }
        }
    }

    // （Button 资源 5 行已删——引擎 P0-19 schema 补齐 normal/hover/pressed/
    // disabled-image + animation 后由通用 string 行生成，读回/写回/清理全兼容）

    // 文字阴影统一段（def 驱动：P0-26 schema 声明 shadow 的类型全覆盖）：
    // enabled：label/button/check-box 自身键（引擎分发 Label→setShadow /
    //   Button→textShadowEnable / CheckBox→宿主+caption 同步）；win-frame 经
    //   title-label 直控；其余类型自身键（引擎 P0-26 补齐的内部 Label 转发：
    //   valueLabel/closedLabel/textLabel/渲染助手）
    // offset：label 自身 / button+check-box+win-frame 内部 Label 直控 / 其余自身键
    // 例外：list-view/tree-view 的阴影为 item 级专用键（cell/item-text-shadow），
    //   通用 shadow 键不适用——暂不生成（后续单独行）

    // 行池：本趟未用行隐藏（保留常驻）；复用行统一刷值（读当前选中回填——
    // 新建行的创建期赋值冗余但无害，复用行由此拿到新控件值）
    if (m_schemaType == "context-menu" && m_selIds.size() == 1) {
        makeLabel(u8"目标控件 id");
        Control cb = takePoolRow("ctx:target", [&] {
            return m_ui->CreateComboBox(kPropInsetX, y, rowW, ctlH);
        });
        cb.SetRect(kPropInsetX, y, rowW, ctlH);
        cb.SetBool(PropertyNames::kEditable, true);   // 允许手填 id
        cb.SetInt(PropertyNames::kFontSize, 18);
        m_ui->ComboBoxClearItems(cb);   // 行池复用：必须清旧项，否则索引映射错位 ✗
        std::vector<std::string> targetIds;
        targetIds.push_back(m_benchId);
        m_ui->ComboBoxAddItem(cb, u8"画布：" + m_benchId, m_benchId);
        for (const auto& it : m_items) {
            if (!it.model || it.model->props.id == m_selectedId) continue;
            targetIds.push_back(it.model->props.id);
            m_ui->ComboBoxAddItem(cb, it.model->props.id + u8"  [" + it.model->props.type + u8"]",
                                  it.model->props.id);
        }
        auto it = m_contextMenuTargets.find(m_selectedId);
        const std::string cur = it == m_contextMenuTargets.end() ? std::string() : it->second;
        cb.SetString(PropertyNames::kTextContent, cur);
        auto applyTarget = [this, cb](const std::string& targetIn) {
            ControlModel* m = findModel(m_selectedId);
            if (!m || m->props.type != "context-menu") return;
            const std::string target = targetIn;
            if (target.empty()) m_contextMenuTargets.erase(m_selectedId);
            else if (target != m_benchId && !placedById(target)) {
                setStatusHint(u8"ContextMenu 目标控件不存在：" + target);
                return;
            } else m_contextMenuTargets[m_selectedId] = target;
            bindContextMenuTarget(m_selectedId);
            commitUndo("ctx-target");
        };
        cb.SetCallback(PropertyNames::kEventSelectionChanged,
                       [this, cb, applyTarget, targetIds](const Event&) {
            const int idx = cb.GetInt(PropertyNames::kSelectedIndex);
            const std::string target =
                (idx >= 0 && idx < (int)targetIds.size()) ? targetIds[(size_t)idx]
                                                         : cb.GetString(PropertyNames::kTextContent);
            applyTarget(target);
        });
        cb.SetCallback(PropertyNames::kEventTextChanged,
                       [this, cb, applyTarget](const Event&) {
            applyTarget(cb.GetString(PropertyNames::kTextContent));
        });
        m_dynamicRows.push_back(cb);
        m_dynamicRowY.push_back(y);
        y += ctlH + rowGap;
        ++rows;
        genKeys += " ctx:target";
    }
    hideUnusedPoolRows();
    // 折叠/展开增量重建：行值未变化——跳过 refresher，保留当前编辑器焦点/未提交文本（P2-1）
    if (m_treeDeltas.empty() && !m_rowRefreshers.empty())
        for (auto& fn : m_rowRefreshers)
            if (fn) fn();
    m_propSync = prevPropSync;   // 行创建/回填完毕，恢复联动

    // CR20261117002：普通控件把平铺行映射到 TreeView（组/图元为父节点，编辑器挂槽）。
    // 折叠/展开走 m_treeDeltas 增量更新目标子树；选中切换才全量建树。
    if (m_treePropsActive) {
        if (m_treeDeltas.empty()) {
            buildPropertyTree();
        } else {
            for (const auto& id : m_treeDeltas)
                applyPropertyTreeDelta(id);
        }
    }

    // 行集就绪：签名含折叠状态（切换折叠 → 重建展开组；状态不变同类 → refresh 快路径）
    {
        std::string coll;
        for (const auto& g : m_collapsedGroups) coll += g + ",";
        for (const auto& p : m_collapsedPrims) coll += p + ";";
        m_rowsBuiltSig = typeSig + "|" + coll;   // P2 多选：签名含全部选中类型
    }
    m_dynScrollMax = (y + kPropInsetX) - viewRowsH;
    if (m_dynScrollMax < 0) m_dynScrollMax = 0;
    m_dynScroll.SetFloat(PropertyNames::kRangeMax, m_dynScrollMax > 0 ? m_dynScrollMax : 1.0f);
    m_dynScroll.SetFloat(PropertyNames::kValue, 0.0f);
    m_dynScroll.SetBool(PropertyNames::kVisible, !m_treePropsActive && m_dynScrollMax > 0);
    applyDynScroll(0.0f);
}

// 滚动 → 行偏移（超界裁剪由 propDynamic 的 clip-children 承担，纯偏移）。
// 滚轮滚动动态区（mouse-wheel 事件载荷 scrollY 驱动；+1 向上 → 内容下移）
void CanvasPane::ScrollDynamicBy(float scrollY) {
    if (m_treePropsActive) return;   // TreeView 自管滚轮/滚动
    if (!m_dynScroll.IsValid() || m_dynScrollMax <= 0) return;
    float v = m_dynScroll.GetFloat(PropertyNames::kValue) - scrollY * kPropCheckH;
    if (v < 0) v = 0;
    if (v > m_dynScrollMax) v = m_dynScrollMax;
    m_dynScroll.SetFloat(PropertyNames::kValue, v);   // setValue → position-changed → applyDynScroll
}


// 动态区宽度跟随（splitter 拖动 propertyPanel 宽变化）：滚动条贴右缘、普通行宽同步；
// 色槽宽固定 120 不参与（参考外观区形态）。
// hex 字符串（#RRGGBBAA / #RRGGBB）→ UIColor（解析失败返回黑）
static UIColor hexToColor(const std::string& hex) {
    if (hex.size() < 7 || hex[0] != '#') return UIColor{0, 0, 0, 255};
    auto byte = [&](size_t off) -> unsigned char {
        auto v = std::strtol(hex.substr(off, 2).c_str(), nullptr, 16);
        return static_cast<unsigned char>(v);
    };
    UIColor c{ byte(1), byte(3), byte(5), 255 };
    if (hex.size() >= 9) c.a = byte(7);
    return c;
}

void CanvasPane::syncDynamicWidth() {
    if (!m_propDynamic.IsValid() || !m_dynScroll.IsValid()) return;
    const UIRect box = m_propDynamic.GetRect();
    const bool wChanged = box.w > kPropRowInset && box.w != m_seenDynW;
    const bool hChanged = box.h > 0.0f && box.h != m_seenDynH;
    if (!wChanged && !hChanged) return;
    if (wChanged) m_seenDynW = box.w;
    if (hChanged) m_seenDynH = box.h;
    if (m_treePropsActive && m_propTree.IsValid()) {
        m_propTree.SetRect(0, 0, box.w, box.h);
        if (wChanged)
            m_propTree.SetFloat(PropertyNames::kLabelWidth,
                                propTreeLabelWidth(box.w, m_propTreeLabelNeed));
        return;   // 树行自管宽度/滚动条
    }
    if (hChanged) {
        // 平铺模式：重建以更新行裁剪/滚动条 page-size（窗口高度变化时）
        rebuildDynamicRows();
        return;
    }
    const float rowW = box.w - kPropRowInset;   // 右侧留滚动条通道
    m_dynScroll.SetRect(box.w - kPropBarW, 0.0f, kPropBarW, box.h);
    for (size_t i = 0; i < m_dynamicRows.size(); ++i) {
        if (!m_dynamicRows[i].IsValid()) continue;
        if (m_fixedWidthRows.count(i)) continue;   // ColorPicker 行宽固定 120
        UIRect r = m_dynamicRows[i].GetRect();
        m_dynamicRows[i].SetRect(r.x, r.y, rowW, r.h);
    }
}

void CanvasPane::syncEventWidth() {
    if (!m_evHost.IsValid() || m_evRows.empty()) return;
    const float w = m_evHost.GetRect().w;
    if (w <= 100.0f || w == m_seenEvW) return;
    // 行宽变化：重建行（h-flow 按新宽度重排；保留 v-flow 的 y，避免全部跑到顶部 ✗）
    refreshEventPanel();
    m_seenEvW = w;
}

void CanvasPane::applyDynScroll(float value) {
    if (m_treePropsActive) return;   // TreeView 行不参与平铺滚动
    const float viewH = m_propDynamic.IsValid() ? m_propDynamic.GetRect().h
                                                : kPropDynHDefault;  // 兜底：与布局声明 propDynamic 高一致
    for (size_t i = 0; i < m_dynamicRows.size(); ++i) {
        if (!m_dynamicRows[i].IsValid() || i >= m_dynamicRowY.size()) continue;
        const float vy = m_dynamicRowY[i] - value;
        const UIRect r = m_dynamicRows[i].GetRect();
        m_dynamicRows[i].SetRect(r.x, vy, r.w, r.h);
        // clip-children 已开启但绘制仍可穿透（引擎嵌套 clip 语义），超界隐藏兜底
        m_dynamicRows[i].SetBool(PropertyNames::kVisible, vy > -kPropScrollHideBand && vy < viewH);
    }
}

// 引擎 HandleControl：选中框+8 向手柄+方向光标+拖拽 resize（原生组件，
// 挂 target 父容器+alwaysOnTop，draw 按 target getDrawRect 跟随 bench scale）。
// 首次创建并接线几何 filter（网格吸附）；改选经 SetHandleTarget 复用切换；
// detach 经 SetHandleTarget 空 target（移出容器+恢复光标）。
void CanvasPane::ensureSelHandle(Control target) {
    if (!m_viewport || !m_ui || m_slotPropEditActive) return;
    if (!m_selHandle.IsValid()) {
        m_selHandle = m_viewport->CreateHandleControl(target, 0, 0, 1, 1);
        if (!m_selHandle.IsValid()) return;
        m_viewport->SetHandleRectFilter(m_selHandle, &CanvasPane::rectFilterThunk, this);
    } else {
        m_viewport->SetHandleTarget(m_selHandle, target);
    }
}

// 取消选中/删除目标：detach（移出容器+恢复光标），实例保留复用。
void CanvasPane::detachSelHandle() {
    if (m_selHandle.IsValid())
        m_viewport->SetHandleTarget(m_selHandle, Control());
}

// 拖拽几何过滤（HandleControl setRect 前回调，target 局部逻辑坐标）：
// 网格吸附量化（四边独立贴网格；引擎 minSize 钳位在前，filter 值最终）。
int CanvasPane::rectFilterThunk(UIControlHandle, float* x, float* y,
                                float* w, float* h, void* userData) {
    return static_cast<CanvasPane*>(userData)->filterRect(*x, *y, *w, *h);
}

int CanvasPane::filterRect(float& x, float& y, float& w, float& h) {
    const float g = m_gridCell;
    const ControlModel* m = findModel(m_selectedId);
    if (!m) return 0;
    const SRect& p = m->props.rect;   // 上帧 filter 输出——锚定边推断基准

    // 纯移动（尺寸未变，Move 手柄/选框拖拽）：智能对齐优先（引擎拖动路径全覆盖），
    // 未命中轴回退网格；对齐与网格均未命中时不改动
    if (std::fabs(w - p.w) < kResizeEpsilon && std::fabs(h - p.h) < kResizeEpsilon) {
        bool hitX = false, hitY = false;
        if (m_alignEnabled) applyAlignSnap(x, y, w, h, hitX, hitY);   // 吸附到控件（独立）
        if (m_snapEnabled) {                                          // 吸附到网格（独立）
            if (!hitX) x = std::round(x / g) * g;
            if (!hitY) y = std::round(y / g) * g;
        }
        // P2 多选组拖动：主选过滤后局部位置增量 → 其余成员同步平移
        if (m_groupDrag) {
            const float dx = x - m_groupPrevX, dy = y - m_groupPrevY;
            if (dx != 0.0f || dy != 0.0f) {
                applyGroupDelta(dx, dy);
                m_groupPrevX = x;
                m_groupPrevY = y;
            }
        }
        return (m_snapEnabled || (m_alignEnabled && (hitX || hitY))) ? 1 : 0;
    }
    if (!m_snapEnabled) return 0;

    // resize：量化尺寸；按锚定边保持对缘（NW/W/SW 动左缘 → 保持右缘 = p 右缘，
    // p 已贴网格 + w 量化 → 新 x 自动贴网格，对缘不漂移）
    w = std::round(w / g) * g;
    h = std::round(h / g) * g;
    if (w < g) w = g;
    if (h < g) h = g;
    const bool leftFixed = std::fabs(x - p.x) < kResizeEpsilon;   // 左缘未动（SE/E/S 族）
    const bool topFixed  = std::fabs(y - p.y) < kResizeEpsilon;   // 上缘未动（SE/E/S 族）
    if (!leftFixed) x = (p.x + p.w) - w;
    if (!topFixed)  y = (p.y + p.h) - h;
    return 1;
}

// Shape 图形类型切换的延迟行重建（回调内销毁 ComboBox 会吞事件 ✗ → tick/自测显式调用）
void CanvasPane::processPendingPropRowsRebuild() {
    if (!m_pendingPropRowsRebuild) return;
    m_pendingPropRowsRebuild = false;
    if (m_selectedId.empty()) {
        m_pendingTreeDeltas.clear();
        m_treeDeltas.clear();
        return;
    }
    m_rowsBuiltSig.clear();
    m_treeDeltas.assign(m_pendingTreeDeltas.begin(), m_pendingTreeDeltas.end());
    m_pendingTreeDeltas.clear();
    rebuildDynamicRows();
}

void CanvasPane::tickInput() {
    if (m_idConfirmShowPending) {
        m_idConfirmShowPending = false;
        showIdRenameConfirm(m_idConfirmPendingRefs, m_idConfirmPendingOld,
                            m_idConfirmPendingNew);
    }
    processIdApply();   // id 改名确认结果（替换代码 + 改名一次撤销）
    // Shape 图形类型切换：延迟重建属性行（新类型的生效属性集不同）
    processPendingPropRowsRebuild();
    // C2：菜单/按钮回调内不重建画布（引擎事件分发期间销毁控件会吞事件 ✗）——延迟到 tick
    if (!m_pendingEnterComponent.empty()) {
        const std::string name = m_pendingEnterComponent;
        m_pendingEnterComponent.clear();
        if (m_previewMode) SetPreviewMode(false);
        if (!EnterComponentEdit(name))
            setStatusHint(u8"无法进入组件编辑：" + name);
    }
    if (m_pendingExitComponent >= 0) {
        const int apply = m_pendingExitComponent;
        m_pendingExitComponent = -1;
        ExitComponentEdit(apply == 1);
    }
    tickComponentGhosts();   // C4：模板/属性/尺寸变化 → 实例可视化自动刷新 ✗
    if (m_externalOverlay) {   // App 自有模态 Dialog：阻断画布拖动/点击/Delete
        if (m_mouseSource) {
            float ex = 0.0f, ey = 0.0f;
            m_mouseWasDown = m_mouseSource(ex, ey);
        }
        return;
    }
    // 画布平移（中键拖拽 / 空格+左键拖拽）：视图操作——预览态也可用
    if (m_viewport && m_mouseSource) {
        float pwx = 0, pwy = 0;
        const bool pdown = m_mouseSource(pwx, pwy);
        const bool pInVp = (pwx >= m_areaX && pwx < m_areaX + m_vpW &&
                            pwy >= m_areaY + m_toolbarH + m_compBarH &&
                            pwy < m_areaY + m_toolbarH + m_compBarH + m_vpH);
        {   // 状态栏鼠标坐标（画布逻辑坐标；预览态同样更新）
            float ccx = 0, ccy = 0;
            ScreenToCanvas(pwx, pwy, ccx, ccy);
            updateStatusPos(pInVp, ccx, ccy);
        }
        const bool pDownEdge = pdown && !m_mouseWasDown;
        const bool space = m_spaceSource && m_spaceSource();
        float mx2 = 0, my2 = 0;
        const bool midDown = m_middleSource && m_middleSource(mx2, my2);
        const bool midEdge = midDown && !m_middleWasDown;
        m_middleWasDown = midDown;
        if (pointInAnyVisiblePopup(pwx, pwy)) {   // 可见 Popup 命中：不启动/继续画布平移
            m_suppressCanvasClick = false;        // 菜单/浮层回调的点击抑制在本帧消费
            m_mouseWasDown = pdown;
            return;
        }
        if (!m_panning && pInVp && (midEdge || (space && pDownEdge))) {
            m_panning = true;
            m_panStartSX = pwx;
            m_panStartSY = pwy;
            m_panStartX = m_panX;
            m_panStartY = m_panY;
            m_mouseWasDown = pdown;
            return;
        }
        if (m_panning) {
            if (midDown || (space && pdown)) {
                m_panX = m_panStartX + (pwx - m_panStartSX) / m_zoom;
                m_panY = m_panStartY + (pwy - m_panStartSY) / m_zoom;
                clampPan();
                applyPan();
                syncScrollBars();   // 拖动平移 → 滚动条滑块同步
            } else {
                m_panning = false;   // 松开结束
            }
            m_mouseWasDown = pdown;
            return;
        }
    }
    if (m_previewMode) return;   // 预览模式：设计器交互关闭（控件交互由引擎事件驱动）
    // Delete 键：删除选中控件（键源每帧轮询一次，返回按下沿）；
    // 属性面板编辑中（鼠标最后按下在面板内）→ Delete 归面板编辑器（SDL 轮询不感知引擎焦点）
    const bool delEdge = m_keySource && m_keySource();
    if (delEdge && !m_panelEditActive) deleteSelected();
    syncDynamicWidth();   // 动态区宽度跟随（splitter 拖动后滚动条贴边/行宽同步）
    syncEventWidth();     // 事件列表行宽跟随（h-flow 按比例）

    if (!m_viewport || !m_mouseSource) return;
    float wx = 0, wy = 0;
    bool down = m_mouseSource(wx, wy);

    // 视口区域判定（窗口坐标；工具栏/分割器/面板均在区域外，不参与画布交互）
    const float vx0 = m_areaX, vy0 = m_areaY + m_toolbarH + m_compBarH;
    const bool inVp = (wx >= vx0 && wx < vx0 + m_vpW &&
                       wy >= vy0 && wy < vy0 + m_vpH);

    float cx = 0, cy = 0;
    ScreenToCanvas(wx, wy, cx, cy);

    const bool downEdge = down && !m_mouseWasDown;
    const bool upEdge = !down && m_mouseWasDown;

    // 引擎浮层消费本帧点击（工具栏下拉/菜单项——App 回调标记）：画布交互整体跳过。
    // 弹层项显示在画布上方，引擎按 P0-52 路由 owner；设计器 SDL 轮询须同步跳过，
    // 否则该次按下被当作画布空白点击 → 误清选择。
    if (m_suppressCanvasClick) {
        m_suppressCanvasClick = false;
        m_mouseWasDown = down;
        return;
    }
    // 引擎可见 Popup（ColorPicker Dialog/ComboBox 下拉/ContextMenu 等）命中：
    // SDL 原始轮询跳过画布选择/拖动；外部点击仍按引擎 outside-click 语义处理。
    if (pointInAnyVisiblePopup(wx, wy)) {
        m_mouseWasDown = down;
        return;
    }

    if (m_slotPropEditActive) {   // 槽属性编辑：仅画布内点击结束；属性面板点击不干扰
        if (inVp && downEdge) {
            m_mouseWasDown = down;
            endSlotPropEdit(true);
            return;
        }
        m_mouseWasDown = down;
        return;
    }
    // 编辑对话框/浮层覆盖画布：画布不响应鼠标（点击对话框不应被当作空白点击清选择 ✗）
    if (m_externalOverlay ||
        m_slotJsonEditor.IsOpen() || m_compPropsEditor.IsOpen() ||
        m_jsonEditor.IsOpen() || m_codeEditor.IsOpen() || m_themeEditor.IsOpen() || m_themeMgr.IsOpen() ||
        (m_compDlg.IsValid() && m_compDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_confirmDlg.IsValid() && m_confirmDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_msgDlg.IsValid() && m_msgDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_aboutPopup.IsValid() && m_aboutPopup.GetBool(PropertyNames::kPopupVisible)) ||
        (m_tabDeleteDlg.IsValid() && m_tabDeleteDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_idDlg.IsValid() && m_idDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_exprDlg.IsValid() && m_exprDlg.GetBool(PropertyNames::kPopupVisible)) ||
        (m_slotDlg.IsValid() && m_slotDlg.GetBool(PropertyNames::kVisible)) ||
        (m_benchDlg.IsValid() && m_benchDlg.GetBool(PropertyNames::kPopupVisible))) {
        m_mouseWasDown = down;
        return;
    }

    // 页签排序拖动（P0-91③）：释放时按目标位 TabMovePage 迁移；拖动中状态栏提示
    if (m_tabDragActive) {
        if (!down) {
            if (m_tabDragTo >= 0 && m_tabDragTo != m_tabDragFrom)
                moveTabPage(m_tabDragId, m_tabDragFrom, m_tabDragTo);
            m_tabDragActive = false;
            m_tabDragId.clear();
            m_tabDragFrom = m_tabDragTo = -1;
            if (m_tabDragGhost.IsValid()) {   // 拖动结束：销毁小图标
                m_tabDragGhost.Destroy();
                m_tabDragGhost = Control();
            }
        } else {
            const int to = tabItemIndexAt(m_tabDragId, cx, cy, /*clampToNearest=*/true);
            if (to >= 0 && to != m_tabDragTo) {
                m_tabDragTo = to;
                setStatusHint(u8"页序调整：释放后移动到第 " + std::to_string(to + 1) + u8" 位");
            }
            if (m_tabDragGhost.IsValid()) {   // 小图标跟随光标
                m_tabDragGhost.SetBool(PropertyNames::kVisible, 1);
                m_tabDragGhost.SetRect(cx + 12.0f, cy + 12.0f, 32.0f, 32.0f);
            }
        }
        m_mouseWasDown = down;
        return;
    }

    if (m_listColDragActive) {
        ControlModel* m = findModel(m_listColDragId);
        PlacedControl* pc = placedById(m_listColDragId);
        if (!m || !pc || !pc->ctl.IsValid() ||
            !m->props.extended.contains("columns") ||
            !m->props.extended["columns"].is_array() ||
            m_listColDragIndex < 0 ||
            m_listColDragIndex >= static_cast<int>(m->props.extended["columns"].size())) {
            if (pc && pc->ctl.IsValid())
                m_viewport->ListViewCancelColumnResize(pc->ctl);
            m_listColDragActive = false;
            m_listColDragId.clear();
            m_listColDragIndex = -1;
            m_mouseWasDown = down;
            return;
        }
        if (down) {
            float gx = 0, gy = 0;
            globalOriginOf(*pc, gx, gy);
            const float w = m_viewport->ListViewUpdateColumnResize(pc->ctl, cx - gx);
            if (w >= 0.0f) {
                m->props.extended["columns"][m_listColDragIndex]["width"] = w;
                m_listColDragLastWidth = w;
                setStatusHint(u8"列宽：第 " + std::to_string(m_listColDragIndex + 1) +
                              u8" 列 " + std::to_string(static_cast<int>(w)) + u8" px");
            }
        } else {
            m_viewport->ListViewEndColumnResize(pc->ctl, true);
            if (std::fabs(m_listColDragLastWidth - m_listColDragStartWidth) >= 0.5f)
                commitUndo("listcol:" + m_listColDragId);
            fillPropertyPanel();
            refreshPlaceTargetHint();
            m_listColDragActive = false;
            m_listColDragId.clear();
            m_listColDragIndex = -1;
        }
        m_mouseWasDown = down;
        return;
    }

    // Delete 归属：鼠标最后按下位置在属性面板内 → 面板编辑中（画布 Delete 忽略）。
    // 面板为 middleArea 子级（h-flow）——全局 rect = middleArea 原点 + 局部。
    if (downEdge) {
        bool inPanel = false;
        if (m_propPanel.IsValid()) {
            UIRect pr = m_propPanel.GetRect();
            Control ma = m_ui->FindControl("middleArea");
            if (ma.IsValid()) {
                const UIRect mr = ma.GetRect();
                pr.x += mr.x; pr.y += mr.y;
            }
            inPanel = (wx >= pr.x && wx < pr.x + pr.w && wy >= pr.y && wy < pr.y + pr.h);
        }
        m_panelEditActive = inPanel;
    }

    // 拖放 ghost：候选活跃时——鼠标旁跟随控件图标（画布内可见）；结束销毁
    {
        const bool curOn = !m_pendingPlaceTool.empty();
        if (curOn && !m_dragGhost.IsValid()) {
            const std::string icon = toolboxIconOf(m_pendingPlaceTool);
            if (!icon.empty()) {
                m_dragGhost = m_viewport->CreateImage(icon, 0, 0, 32.0f, 32.0f);
                if (m_dragGhost.IsValid()) {
                    m_dragGhost.SetBool(PropertyNames::kAlwaysOnTop, 1);   // z 序置顶
                    m_dragGhost.SetInt(PropertyNames::kAlpha, 180);   // 半透明
                    m_dragGhost.SetBool(PropertyNames::kVisible, 0);
                }
            }
        }
        if (curOn && m_dragGhost.IsValid()) {
            if (inVp) {
                m_dragGhost.SetBool(PropertyNames::kVisible, 1);
                m_dragGhost.SetRect(cx + 12.0f, cy + 12.0f, 32.0f, 32.0f);
            } else {
                m_dragGhost.SetBool(PropertyNames::kVisible, 0);
            }
        }
        if (!curOn && m_dragGhost.IsValid()) {
            m_dragGhost.Destroy();
            m_dragGhost = Control();
        }
    }

    // P2 框选：拖拽中更新橡皮筋矩形（画布逻辑坐标）
    if (m_bandActive && down) updateBand(cx, cy);

    // 工具拖放（拖放模式）：工具箱项按下（kEventSelect）→ 拖到画布松开 → 放置于松开处；
    // 在工具箱内松开（普通单击）→ 不放置、仅清除候选
    if (!m_pendingPlaceTool.empty() && !down) {
        if (inVp) placeControl(m_pendingPlaceTool, cx, cy, true);   // 拖放：左上角=落点
        m_pendingPlaceTool.clear();
    }

    // 引擎 HandleControl 拖拽感知：rect 差异（filter 吸附后引擎 setRect）→
    // 同步模型/属性面板（吸附已由 filter 实时承担，此处纯同步）
    if (m_selectedId.empty() == false && m_dragId.empty() && !isSelectedTabPage()) {
        if (ControlModel* m = findModel(m_selectedId)) {
            if (PlacedControl* pc = placedById(m->props.id); pc && pc->ctl.IsValid()) {
                const UIRect vr = pc->ctl.GetRect();
                if (vr.w != m->props.rect.w || vr.h != m->props.rect.h ||
                    vr.x != m->props.rect.x || vr.y != m->props.rect.y) {
                    m->props.rect = SRect{ vr.x, vr.y, vr.w, vr.h };
                    fillPropertyPanel();
                    m_engineRectDirty = true;   // F2.5：引擎手柄拖拽/缩放中
                    m_engineRectId = m_selectedId;
                }
            }
        }
    }
    if (m_engineRectDirty && !down) {   // F2.5：松开 → 手柄拖拽/缩放一次撤销步
        m_engineRectDirty = false;
        if (!m_engineRectId.empty()) {
            // StatusBar 允许手柄拖动/缩放，但释放后回吸到底部全宽（不保留半途位置）
            if (PlacedControl* epc = placedById(m_engineRectId);
                epc && epc->model && epc->model->props.type == "status-bar")
                snapStatusBarToDock(*epc);
            commitUndo("rect:" + m_engineRectId);
        }
        m_engineRectId.clear();
    }

    // 拖动已选中控件
    if (!m_dragId.empty()) {
        ControlModel* m = findModel(m_dragId);
        if (!m) { m_dragId.clear(); m_mouseWasDown = down; return; }
        if (down) {
            float nx = cx - m_dragOffX, ny = cy - m_dragOffY;   // 画布全局目标
            // 智能对齐吸附（优先于网格；独立开关 m_alignEnabled）：边缘/中心最小差；命中显示参考线
            float lineX = -1.0f, lineY = -1.0f;
            if (m_alignEnabled) {
                const float w = m->props.rect.w, h = m->props.rect.h;
                const float dXs[3] = { nx, nx + w * 0.5f, nx + w };
                const float dYs[3] = { ny, ny + h * 0.5f, ny + h };
                float bestX = kAlignThreshold + 1.0f, bestY = kAlignThreshold + 1.0f;
                float snapDx = 0.0f, snapDy = 0.0f;
                for (auto& it : m_items) {
                    if (it.model->props.id == m_dragId || !it.ctl.IsValid()) continue;
                    float ogx = 0, ogy = 0;
                    globalOriginOf(it, ogx, ogy);
                    const float ow = it.model->props.rect.w, oh = it.model->props.rect.h;
                    const float oXs[3] = { ogx, ogx + ow * 0.5f, ogx + ow };
                    const float oYs[3] = { ogy, ogy + oh * 0.5f, ogy + oh };
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j) {
                            const float dx = oXs[j] - dXs[i];
                            if (std::fabs(dx) < bestX) { bestX = std::fabs(dx); snapDx = dx; lineX = oXs[j]; }
                            const float dy = oYs[j] - dYs[i];
                            if (std::fabs(dy) < bestY) { bestY = std::fabs(dy); snapDy = dy; lineY = oYs[j]; }
                        }
                }
                if (bestX > kAlignThreshold) lineX = -1.0f; else nx += snapDx;
                if (bestY > kAlignThreshold) lineY = -1.0f; else ny += snapDy;
                // 参考线懒创建（橙色 1px——画布全高/全宽）
                if (!m_alignV.IsValid()) {
                    m_alignV = m_viewport->CreatePanel(0, 0, 1, 100);
                    if (m_alignV.IsValid()) {
                        m_alignV.SetBool(PropertyNames::kAlwaysOnTop, 1);   // z 序置顶
                        m_alignV.SetColor("background", UIColor{0xFF, 0x88, 0x00, 0xC0});
                        m_alignV.SetBool("border-visible", 0);
                    }
                }
                if (!m_alignH.IsValid()) {
                    m_alignH = m_viewport->CreatePanel(0, 0, 100, 1);
                    if (m_alignH.IsValid()) {
                        m_alignH.SetBool(PropertyNames::kAlwaysOnTop, 1);   // z 序置顶
                        m_alignH.SetColor("background", UIColor{0xFF, 0x88, 0x00, 0xC0});
                        m_alignH.SetBool("border-visible", 0);
                    }
                }
                // 每帧无条件更新显示状态（远离隐藏/命中显示——拖走再拖回均正确）
                const float cvH = m_contentH / m_zoom, cvW = m_contentW / m_zoom;
                if (m_alignV.IsValid()) {
                    m_alignV.SetBool(PropertyNames::kVisible, lineX >= 0);
                    if (lineX >= 0) m_alignV.SetRect(lineX, 0, 1, cvH);
                }
                if (m_alignH.IsValid()) {
                    m_alignH.SetBool(PropertyNames::kVisible, lineY >= 0);
                    if (lineY >= 0) m_alignH.SetRect(0, lineY, cvW, 1);
                }
            }
            // 网格吸附：智能未命中的轴才回退网格（智能优先）
            if (m_snapEnabled) {
                if (lineX < 0) nx = std::round(nx / m_gridCell) * m_gridCell;
                if (lineY < 0) ny = std::round(ny / m_gridCell) * m_gridCell;
            }
            // P2 多选组拖动：全局增量（局部换算前捕获；其余成员按起始快照平移）
            const float gdx = nx - m_groupStartX, gdy = ny - m_groupStartY;
            // 子控件：全局 → 容器局部（父全局原点 + WinFrame ClientPanel 内容偏移）
            if (!m_dragParentId.empty()) {
                if (PlacedControl* par = placedById(m_dragParentId)) {
                    float pgx = 0, pgy = 0;
                    globalOriginOf(*par, pgx, pgy);
                    if (par->model->props.type == "win-frame" && par->ctl.IsValid()) {
                        void* h = par->ctl.GetPtr("client-panel");
                        if (h) {
                            const auto cr = m_viewport->FromHandle(h).GetRect();
                            pgx += cr.x; pgy += cr.y;
                        }
                    }
                    nx -= pgx; ny -= pgy;
                }
            }
            m->props.rect.x = nx;
            m->props.rect.y = ny;
            if (m_dragCtl.IsValid())
                m_dragCtl.SetRect(nx, ny, m->props.rect.w, m->props.rect.h);
            if (m_groupDrag) applyGroupFromStart(gdx, gdy);   // P2 多选组拖动
            fillPropertyPanel();   // 拖动中同步属性面板（m_propSync 抑制回写）
        } else {
            if (m_alignV.IsValid()) m_alignV.SetBool(PropertyNames::kVisible, 0);
            if (m_alignH.IsValid()) m_alignH.SetBool(PropertyNames::kVisible, 0);
            // CheckBox 拖动 → setRect → recreate → 内部 caption 全新重建
            // （文本/直控色丢失）——从 model.extended 恢复
            if (m->props.type == "check-box" && m_dragCtl.IsValid()) {
                void* h = m_dragCtl.GetPtr(PropertyNames::kCaptionLabel);
                if (h) {
                    auto cap = m_viewport->FromHandle(h);
                    cap.SetString(PropertyNames::kCaption,
                                  m->props.extended.value("caption", ""));
                    const auto& ex = m->props.extended;
                    static const char* kCC[] = { "text", "text.hover", "text.pressed",
                                                 "text.disabled", "text-shadow",
                                                 "text-shadow.hover", "text-shadow.pressed",
                                                 "text-shadow.disabled" };
                    for (const char* k : kCC) {
                        auto it = ex.find(std::string(k) + "-color");
                        if (it != ex.end() && it.value().is_string()) {
                            cap.SetColor(k, hexToColor(it.value().get<std::string>()));
                        }
                    }
                }
            }
            if (m_dragOrigValid) {   // F2.5：拖动有位移 → 撤销步（单击未移动不记录）
                if (ControlModel* dm = findModel(m_dragId);
                    dm && dm->props.type == "status-bar") {
                    if (PlacedControl* sp = placedById(m_dragId))
                        snapStatusBarToDock(*sp);   // 释放后回吸底部全宽
                }
                if (ControlModel* dm = findModel(m_dragId))
                    if (dm->props.rect.x != m_dragOrigRect.x ||
                        dm->props.rect.y != m_dragOrigRect.y)
                        commitUndo("rect:" + m_dragId);
                m_dragOrigValid = false;
            }
            m_dragId.clear();   // 松开结束拖动
            m_groupDrag = false;
            m_groupEntries.clear();
        }
        m_mouseWasDown = down;
        return;
    }

    // 按下沿：选中控件手柄带让给 HandleControl（拖拽 resize）；控件命中 → 选中并
    // 拖动；空白 → 取消选中。P2 多选：Ctrl+单击切换成员；多选成员拖动=组拖动。
    if (downEdge && inVp) {
        // C2：双击组件实例 → 进入组件编辑（450ms 内同 id；放在选中/拖动之前 ✗）
        if (!IsEditingComponent()) {
            std::string hit;
            if (hitTest(cx, cy, hit)) {
                const auto now = std::chrono::steady_clock::now();
                const double t = std::chrono::duration<double>(now.time_since_epoch()).count();
                if (hit == m_lastClickId && t - m_lastClickTime < 0.45) {
                    PlacedControl* p = placedById(hit);
                    if (p && isComponentType(p->model->props.type)) {
                        const std::string compName = p->model->props.type;
                        m_lastClickId.clear();
                        m_lastClickTime = 0.0;
                        m_mouseWasDown = down;
                        EnterComponentEdit(compName);
                        return;
                    }
                }
                m_lastClickId = hit;
                m_lastClickTime = t;
            } else {
                m_lastClickId.clear();
            }
        }
        // Ctrl+单击：多选切换（优先于手柄让区/拖动——修饰键手势不启动拖拽）；
        // Ctrl+空白按下：启动并入式框选（松开判定，微小移动=不变）
        if (m_ctrlSource && m_ctrlSource()) {
            std::string hit;
            if (hitTest(cx, cy, hit)) {
                toggleSelection(hit);
            } else {
                beginBand(cx, cy, true);   // Ctrl+空白：并入式框选
            }
            m_mouseWasDown = down;
            return;
        }
        // Tab 页签项点击优先于手柄让区：页签带与 Tab 手柄 resize 上缘区重叠——曾被引擎
        // 截获为 resize，致"点页签选不中页/拖不动排序"（第二次点稍低才命中，用户实测两次）
        if (downEdge && inVp) {
            std::string hitItem;
            if (hitTest(cx, cy, hitItem)) {
                PlacedControl* hp = placedById(hitItem);
                if (hp && hp->model->props.type == "tab-control" && hp->ctl.IsValid()) {
                    const int itemIdx = tabItemIndexAt(hitItem, cx, cy, /*clampToNearest=*/false);
                    if (itemIdx >= 0) {
                        const nlohmann::json tabsJ = hp->model->props.extended.value(
                            "tabs", nlohmann::json::array());
                        const std::string pid = (tabsJ.is_array() && itemIdx < (int)tabsJ.size())
                            ? tabsJ[(size_t)itemIdx].value("page-id", "") : "";
                            if (!pid.empty()) {
                                setPlaceTarget(pid);
                                selectItem(pid);   // 选中该页（锁定）
                                m_tabDragActive = true;   // 排序拖动候选（释放时按目标位迁移）
                                m_tabDragId = hitItem;
                                m_tabDragFrom = itemIdx;
                                m_tabDragTo = itemIdx;
                                // 拖动光标旁小图标（复用工具箱 ghost 风格：置顶 + 半透明）
                                if (!m_tabDragGhost.IsValid()) {
                                    const std::string tIcon = toolboxIconOf("tTabs");
                                    if (!tIcon.empty()) {
                                        m_tabDragGhost = m_viewport->CreateImage(tIcon, 0, 0, 32.0f, 32.0f);
                                        if (m_tabDragGhost.IsValid()) {
                                            m_tabDragGhost.SetBool(PropertyNames::kAlwaysOnTop, 1);
                                            m_tabDragGhost.SetInt(PropertyNames::kAlpha, 200);
                                        }
                                    }
                                }
                                if (m_tabDragGhost.IsValid()) {
                                    m_tabDragGhost.SetBool(PropertyNames::kVisible, 1);
                                    m_tabDragGhost.SetRect(cx + 12.0f, cy + 12.0f, 32.0f, 32.0f);
                                }
                                m_mouseWasDown = down;
                                return;
                            }
                        m_mouseWasDown = down;
                        return;
                    }
                }
            }
        }
        // 手柄精确让区：HandleHitTest 命中 → HandleControl 接管拖拽；未命中
        // （本体/空白）走设计器逻辑——本体边缘（非手柄处）恢复移动能力。
        if (m_selectedId.empty() == false && m_selHandle.IsValid()) {
            int ht = 0;
            // 坐标域：m_handleAreas 基于 target getDrawRect（父链递归到视口根，
            // 视口根 rect=窗口全局位置）→ 全局域，传 SDL 窗口坐标原样
            const bool hh = m_viewport->HandleHitTest(m_selHandle, wx, wy, ht);
            if (hh) {
                // 多选 + 主选本体移动区（HandleType::Move=1）→ 组拖动（引擎路径增量）
                if (m_selIds.size() > 1 && ht == 1) beginGroupDrag(m_selectedId);
                m_mouseWasDown = down;
                return;
            }
        }
        {
            std::string lvId;
            if (hitTest(cx, cy, lvId)) {
                PlacedControl* pc = placedById(lvId);
                if (pc && pc->ctl.IsValid() && pc->model->props.type == "list-view" &&
                    pc->model->props.extended.contains("columns") &&
                    pc->model->props.extended["columns"].is_array()) {
                    float gx = 0, gy = 0;
                    globalOriginOf(*pc, gx, gy);
                    const float lx = cx - gx, ly = cy - gy;
                    const int col = m_viewport->ListViewHitTestColumnDivider(pc->ctl, lx, ly);
                    if (col >= 0 && col < static_cast<int>(pc->model->props.extended["columns"].size())) {
                        selectItem(lvId);
                        if (m_viewport->ListViewBeginColumnResize(pc->ctl, col, lx)) {
                            m_listColDragActive = true;
                            m_listColDragId = lvId;
                            m_listColDragIndex = col;
                            m_listColDragStartCx = cx;
                            m_listColDragStartWidth =
                                pc->model->props.extended["columns"][col].value("width", 100.0f);
                            m_listColDragLastWidth = m_listColDragStartWidth;
                            setStatusHint(u8"列宽：拖动调整第 " + std::to_string(col + 1) + u8" 列");
                            m_mouseWasDown = down;
                            return;
                        }
                    }
                }
            }
        }
        std::string hit;
        if (hitTest(cx, cy, hit)) {
            // TabControl 点击语义（用户定稿）：
            //   内容区（当前页 rect 内）→ 直接选中该页 Panel（单击即选，不经延迟框选）；
            //   页签项（点击引发引擎切换——本帧 currentIndex 变化）→ 选中新当前页；
            //   其余（空白页签/同项重按）→ 选中整个 Tab 控件本体。
            // 页 Panel 不建手柄（setSelection 侧）且此处早退 → 无法被拖出 Tab 区。
            if (PlacedControl* hpcTab = placedById(hit);
                hpcTab && hpcTab->model->props.type == "tab-control" && hpcTab->ctl.IsValid()) {
                // 精确判定（P0-91① TabGetItemRect——替代 hovered-tab 读回：其依赖最近一次
                // MouseMove，快速移动+点击取到陈旧值，"点项/空白"误判）：
                //   ≥0=点中页签项 → 选中该项的页；-1 且落在当前页 rect（内容区）→ 选中
                //   当前页；否则=空白页签 → 整个 Tab
                const int itemIdx = tabItemIndexAt(hit, cx, cy, /*clampToNearest=*/false);
                const nlohmann::json tabsJ =
                    hpcTab->model->props.extended.value("tabs", nlohmann::json::array());
                std::string pageId;
                if (itemIdx >= 0 && tabsJ.is_array() && itemIdx < (int)tabsJ.size())
                    pageId = tabsJ[(size_t)itemIdx].value("page-id", "");
                if (pageId.empty()) {
                    const std::string curPage = resolvedParentIdOf(hit);
                    if (curPage != hit)
                        if (PlacedControl* pg = placedById(curPage); pg && pg->ctl.IsValid()) {
                            float tx0 = 0, ty0 = 0;
                            globalOriginOf(*hpcTab, tx0, ty0);
                            const UIRect pr = pg->ctl.GetRect();   // 页 rect（Tab 局部=引擎内容区）
                            if (cx >= tx0 + pr.x && cx < tx0 + pr.x + pr.w &&
                                cy >= ty0 + pr.y && cy < ty0 + pr.y + pr.h)
                                pageId = curPage;
                        }
                }
                if (!pageId.empty()) {
                    setPlaceTarget(pageId);
                    selectItem(pageId);   // 直接选中页 Panel（锁定——不拖动）
                    if (itemIdx >= 0) {   // 页签项：进入排序拖动候选（释放时按目标位迁移）
                        m_tabDragActive = true;
                        m_tabDragId = hit;
                        m_tabDragFrom = itemIdx;
                        m_tabDragTo = itemIdx;
                    }
                    m_mouseWasDown = down;
                    return;
                }
                // 空白页签：选中整个 Tab——不早退，落入标准路径（可拖动移动 Tab）
                setPlaceTarget(hit);
            }
            // Tab 页 Panel（点内容空白区）：单击即选、禁拖动（几何由 Tab 管理，锁定在 Tab 内）
            if (isTabPage(hit)) {
                setPlaceTarget(hit);
                selectItem(hit);
                m_mouseWasDown = down;
                return;
            }
            const bool inSel = std::find(m_selIds.begin(), m_selIds.end(), hit) != m_selIds.end();
            // 容器内容区（未选中）：延迟判定——拖动=框选其子控件，单击=选中容器本体
            // （选中后拖动=移动容器——HandleControl 本体路径；WinFrame 标题栏不在此列）
            if (!inSel) {
                PlacedControl* hpc = placedById(hit);
                if (hpc && isContainerType(hpc->model->props.type)) {
                    Control par;
                    SRect cr;
                    if (resolveContainer(hit, par, cr) &&
                        cx >= cr.x && cx < cr.x + cr.w && cy >= cr.y && cy < cr.y + cr.h) {
                        beginBand(cx, cy, false);   // 容器内容区：延迟判定（拖动=框选子控件）
                        m_mouseWasDown = down;
                        return;
                    }
                }
            }
            if (inSel && m_selIds.size() > 1) {
                // 多选成员：保留选择集，命中项升为主选（手柄切换）→ 组拖动（设计器路径）
                if (m_selectedId != hit) {
                    std::vector<std::string> ids = m_selIds;
                    ids.erase(std::remove(ids.begin(), ids.end(), hit), ids.end());
                    ids.push_back(hit);
                    setSelection(std::move(ids));
                }
            } else {
                selectItem(hit);
            }
            if (ControlModel* m = findModel(hit)) {
                // 全局域拖动偏移（子控件经 helper 全局化；拖动中父不动——记父 id 转局部）
                m_dragParentId.clear();
                if (PlacedControl* pc = placedById(hit)) {
                    if (pc->parentId.empty()) {
                        m_dragOffX = cx - pc->model->props.rect.x;
                        m_dragOffY = cy - pc->model->props.rect.y;
                    } else {
                        float gx0 = 0, gy0 = 0;
                        globalOriginOf(*pc, gx0, gy0);
                        m_dragOffX = cx - gx0;
                        m_dragOffY = cy - gy0;
                        m_dragParentId = pc->parentId;
                    }
                    m_dragCtl = pc->ctl;
                }
                m_dragId = hit;
                beginGroupDrag(hit);
                if (ControlModel* dm = findModel(hit)) {   // F2.5：记录起始 rect（未移动不记历史）
                    m_dragOrigRect = dm->props.rect;
                    m_dragOrigValid = true;
                }
            }
        } else {
            // P2 框选：空白处按下 → 启动橡皮筋（松开判定空白点击/框选）
            beginBand(cx, cy, false);
        }
        m_mouseWasDown = down;
        return;
    }

    if (upEdge) {
        // 松开：辅助线隐藏（引擎拖动路径（filter）松开后不再回调——统一在此收尾）
        if (m_alignV.IsValid()) m_alignV.SetBool(PropertyNames::kVisible, 0);
        if (m_alignH.IsValid()) m_alignH.SetBool(PropertyNames::kVisible, 0);
        if (m_bandActive) finalizeBand(cx, cy);   // P2 框选：松开判定
        m_groupDrag = false;   // P2 多选组拖动收尾（引擎路径）
        m_groupEntries.clear();
    }
    m_mouseWasDown = down;
}

CanvasPane::PlacedControl* CanvasPane::placedById(const std::string& id) {
    if (m_slotPropEditActive && m_slotPropPlaced.model &&
        id == m_slotPropPlaced.model->props.id)
        return &m_slotPropPlaced;
    for (auto& it : m_items)
        if (it.model && it.model->props.id == id) return &it;   // moved-from 项 model 为空 ✗
    return nullptr;
}

// P1-a：控件画布全局原点 = 父链逐层（局部 rect + WinFrame ClientPanel 内容偏移）+ 自身局部 rect
void CanvasPane::globalOriginOf(const PlacedControl& pc, float& gx, float& gy) {
    gx = 0.0f; gy = 0.0f;
    std::vector<const PlacedControl*> chain;
    for (const PlacedControl* p = placedById(pc.parentId); p != nullptr;
         p = placedById(p->parentId))
        chain.push_back(p);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const PlacedControl* par = *it;
        if (par->ctl.IsValid()) {
            const auto r = par->ctl.GetRect();
            gx += r.x; gy += r.y;
        } else {
            gx += par->model->props.rect.x; gy += par->model->props.rect.y;
        }
        if (par->model->props.type == "win-frame" && par->ctl.IsValid()) {
            void* h = par->ctl.GetPtr("client-panel");
            if (h) {
                const auto cr = m_viewport->FromHandle(h).GetRect();
                gx += cr.x; gy += cr.y;
            }
        }
    }
    gx += pc.model->props.rect.x;
    gy += pc.model->props.rect.y;
}

// 智能对齐：x/y 为选中控件局部坐标（引用修正）——与其它控件边缘/中心最小差（6px）
// 命中轴吸附 + 参考线每帧更新；hitX/hitY 输出命中态（网格回退用）
void CanvasPane::applyAlignSnap(float& x, float& y, float w, float h,
                                bool& hitX, bool& hitY) {
    hitX = false; hitY = false;
    // 局部 → 全局（子控件经父链换算）
    float gx = x, gy = y;
    PlacedControl* selfPc = placedById(m_selectedId);
    if (selfPc && !selfPc->parentId.empty()) {
        if (PlacedControl* par = placedById(selfPc->parentId)) {
            float pgx = 0, pgy = 0;
            globalOriginOf(*par, pgx, pgy);
            if (par->model->props.type == "win-frame" && par->ctl.IsValid()) {
                void* hh = par->ctl.GetPtr("client-panel");
                if (hh) {
                    const auto cr = m_viewport->FromHandle(hh).GetRect();
                    pgx += cr.x; pgy += cr.y;
                }
            }
            gx += pgx; gy += pgy;
        }
    }
    float lineX = -1.0f, lineY = -1.0f;
    {
        const float dXs[3] = { gx, gx + w * 0.5f, gx + w };
        const float dYs[3] = { gy, gy + h * 0.5f, gy + h };
        float bestX = kAlignThreshold + 1.0f, bestY = kAlignThreshold + 1.0f;
        float snapDx = 0.0f, snapDy = 0.0f;
        for (auto& it : m_items) {
            if (it.model->props.id == m_selectedId || !it.ctl.IsValid()) continue;
            float ogx = 0, ogy = 0;
            globalOriginOf(it, ogx, ogy);
            const float ow = it.model->props.rect.w, oh = it.model->props.rect.h;
            const float oXs[3] = { ogx, ogx + ow * 0.5f, ogx + ow };
            const float oYs[3] = { ogy, ogy + oh * 0.5f, ogy + oh };
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) {
                    const float dx = oXs[j] - dXs[i];
                    if (std::fabs(dx) < bestX) { bestX = std::fabs(dx); snapDx = dx; lineX = oXs[j]; }
                    const float dy = oYs[j] - dYs[i];
                    if (std::fabs(dy) < bestY) { bestY = std::fabs(dy); snapDy = dy; lineY = oYs[j]; }
                }
        }
        if (bestX > kAlignThreshold) lineX = -1.0f; else { x += snapDx; hitX = true; }
        if (bestY > kAlignThreshold) lineY = -1.0f; else { y += snapDy; hitY = true; }
    }
    // 参考线懒创建（橙色 1px——画布全高/全宽）
    if (!m_alignV.IsValid()) {
        m_alignV = m_viewport->CreatePanel(0, 0, 1, 100);
        if (m_alignV.IsValid()) {
            m_alignV.SetBool(PropertyNames::kAlwaysOnTop, 1);   // z 序置顶
            m_alignV.SetColor("background", UIColor{0xFF, 0x88, 0x00, 0xC0});
            m_alignV.SetBool("border-visible", 0);
        }
    }
    if (!m_alignH.IsValid()) {
        m_alignH = m_viewport->CreatePanel(0, 0, 100, 1);
        if (m_alignH.IsValid()) {
            m_alignH.SetBool(PropertyNames::kAlwaysOnTop, 1);   // z 序置顶
            m_alignH.SetColor("background", UIColor{0xFF, 0x88, 0x00, 0xC0});
            m_alignH.SetBool("border-visible", 0);
        }
    }
    const float cvH = m_contentH / m_zoom, cvW = m_contentW / m_zoom;
    if (m_alignV.IsValid()) {
        m_alignV.SetBool(PropertyNames::kVisible, lineX >= 0);
        if (lineX >= 0) m_alignV.SetRect(lineX, 0, 1, cvH);
    }
    if (m_alignH.IsValid()) {
        m_alignH.SetBool(PropertyNames::kVisible, lineY >= 0);
        if (lineY >= 0) m_alignH.SetRect(0, lineY, cvW, 1);
    }
}

// 右侧控件树：select 事件 → 选中画布控件（m_treeSync 抑制编程式回环）。
// 画布（Bench）控件树的根节点：固定内部键（不与控件 id 冲突——重命名校验保留），
// 标签展示 Bench 控件 id（用户需求：根节点显示 Bench 的控件 id）
static constexpr const char* kBenchTreeNode = "@bench";

std::string CanvasPane::benchTreeNodeLabel() const {
    return m_benchId.empty() ? u8"画布" : (u8"画布 " + m_benchId);
}

// P0-112：bench id 预置/自愈——工程 viewport 无 id（或与控件 id 冲突 ✗）时补唯一缺省，
// 避免空 id 跨工程残留与依赖 m_benchId 的查找失效（Root() 已是挂载正路，此处保证记账一致 ✗）。
void CanvasPane::ensureBenchId() {
    if (!m_benchId.empty() && !findModel(m_benchId)) return;
    std::string cand = "canvas";
    for (int n = 2; findModel(cand); ++n) cand = "canvas" + std::to_string(n);
    m_benchId = cand;
    syncTreeRename(kBenchTreeNode, benchTreeNodeLabel());
}

void CanvasPane::SetCanvasTree(Control tree) {
    m_canvasTree = tree;
    if (!m_canvasTree.IsValid()) return;
    m_ui->TreeViewAddNode(m_canvasTree, "", kBenchTreeNode, benchTreeNodeLabel());
    // P0-105：控件树拖拽父子——启用引擎内置换序（P0-96 自含 ✗）+ reordered 回写模型
    m_canvasTree.SetBool(PropertyNames::kReorderable, 1);
    m_canvasTree.SetCallback(PropertyNames::kEventReordered, [this](const Event& e) {
        onTreeReordered(e);
    });
    m_canvasTree.SetCallback(PropertyNames::kEventSelect, [this](const Event& e) {
        if (m_treeSync) return;
        const std::string id = e.GetNodeId();
        if (id == kBenchTreeNode) {   // 画布根节点 → 选中画布（Bench 属性）
            selectBench();
            setPlaceTarget(std::string());
            return;
        }
        if (id.empty() || !findModel(id)) return;   // 空选/未知节点忽略
        selectItem(id);
        syncTabCurrentToPage(id);   // 页节点 → 所属 TabControl 切到该页（所见即所编/所放）
        // P1-b 通道②：树选中容器 → 设为当前放置目标；选中非容器 → 回画布根
        const ControlModel* m = findModel(id);
        setPlaceTarget(m && isContainerType(m->props.type) ? id : std::string());
    });
}

// P0-107：右键命中行 → 同步选中（复刻树 select 回调语义；树视觉选中经 m_treeSync 抑制回环）
void CanvasPane::selectTreeRow(const std::string& id) {
    if (id.empty()) return;
    if (id == kBenchTreeNode) {
        selectBench();
        setPlaceTarget(std::string());
        return;
    }
    if (!findModel(id)) return;
    selectItem(id);   // 内部 syncTreeSelection 已同步树选中（含祖先展开）✓
    syncTabCurrentToPage(id);
    const ControlModel* m = findModel(id);
    setPlaceTarget(m && isContainerType(m->props.type) ? id : std::string());
}

// P0-105：控件树内置换序完成（引擎已移动树节点 ✗）——**泵内仅记录参数**（回调发生在引擎
// 拖拽事件分发中，同步改树/控件会造成重入挂死 ✗），下一帧 TickInput 再回写模型/画布。
void CanvasPane::onTreeReordered(const Event& e) {
    if (m_treeSync) return;
    const std::string dsrc = e.GetDragId();
    const int dkind = e.GetHintKind();
    const std::string dtgt = e.GetHintTargetId();
    m_treeReorderSrc = dsrc;
    m_treeReorderHintKind = dkind;
    m_treeReorderHintTarget = dtgt;
    m_treeReorderPending = !m_treeReorderSrc.empty();
}

// 落点回写（引擎 §1 口径 ✗）：INTO→target（页解析）；BEFORE/AFTER→target 父 + 目标序
//（AFTER +1，源摘除位移补偿）。画布根节点的前后落点=实为"置入画布根"（纠正引擎的根级兄弟 ✗）。
void CanvasPane::applyTreeReorder(const std::string& srcId, int hintKind,
                                  const std::string& hintTarget) {
    PlacedControl* pc = placedById(srcId);
    if (!pc) return;
    std::string newParent;
    bool benchEdge = false;   // 画布根节点上下边缘落点
    if (hintKind == UI_DROP_HINT_INTO) {
        newParent = hintTarget == kBenchTreeNode ? std::string() : resolvedParentIdOf(hintTarget);
    } else if (hintKind == UI_DROP_HINT_BEFORE || hintKind == UI_DROP_HINT_AFTER) {
        if (hintTarget == kBenchTreeNode) {
            benchEdge = true;   // 根级前后 = 置入画布根 ✗
        } else {
            PlacedControl* t = placedById(hintTarget);
            if (!t) return;
            newParent = t->parentId;
        }
    } else {
        return;
    }
    if (newParent == srcId) return;
    // P0-108：换父保屏幕位置——先取旧全局左上角，挂到新父后再换算相对坐标 ✗
    const bool reparent = (pc->parentId != newParent);
    // 目标父不可解析（引擎侧无法挂载 ✗）→ 整体放弃：避免"坐标已按新父换算、引擎仍挂旧父"跳位 ✗
    Control parentCtl;
    float parentGx = 0.0f, parentGy = 0.0f;
    if (!engineParentOf(newParent, parentCtl, parentGx, parentGy)) {
        setStatusHint(u8"目标容器不可用：" + newParent);
        return;
    }
    float oldGx = 0.0f, oldGy = 0.0f;
    if (reparent) globalOriginOf(*pc, oldGx, oldGy);
    pc->parentId = newParent;
    // P0-110：模型扁平序重排——插入位置必须相对"目标元素"的绝对位置 ✗。
    // 旧实现把"兄弟索引"当 m_items 绝对索引：嵌套容器下插错位置 → 模型序与树序错位，
    // 之后上移/下移的相邻项与 z 序反向挂载全部跟着错（用户实测间歇性 ✗）。
    {
        auto srcIt = std::find_if(m_items.begin(), m_items.end(),
                                  [&](const PlacedControl& x) {
                                      return x.model && x.model->props.id == srcId;
                                  });
        if (srcIt != m_items.end()) {
            PlacedControl moved = std::move(*srcIt);
            m_items.erase(srcIt);
            std::ptrdiff_t pos = -1;
            if (hintKind == UI_DROP_HINT_BEFORE || hintKind == UI_DROP_HINT_AFTER) {
                if (hintTarget == kBenchTreeNode) {
                    pos = (std::ptrdiff_t)m_items.size();   // 根级前后：追加为最后一根项
                } else {
                    auto tIt = std::find_if(m_items.begin(), m_items.end(),
                                            [&](const PlacedControl& x) {
                                                return x.model && x.model->props.id == hintTarget;
                                            });
                    if (tIt != m_items.end())
                        pos = (tIt - m_items.begin()) +
                              (hintKind == UI_DROP_HINT_AFTER ? 1 : 0);
                }
            } else {
                // INTO：追加为新父的最后一个子（与引擎树 moveNode(-1) 追加语义一致 ✗）
                for (std::ptrdiff_t i = 0; i < (std::ptrdiff_t)m_items.size(); ++i)
                    if (m_items[(size_t)i].parentId == newParent) pos = i + 1;
                if (pos < 0 && !newParent.empty()) {
                    auto pIt = std::find_if(m_items.begin(), m_items.end(),
                                            [&](const PlacedControl& x) {
                                                return x.model && x.model->props.id == newParent;
                                            });
                    if (pIt != m_items.end()) pos = pIt - m_items.begin() + 1;
                }
            }
            if (pos < 0 || pos > (std::ptrdiff_t)m_items.size())
                pos = (std::ptrdiff_t)m_items.size();
            m_items.insert(m_items.begin() + pos, std::move(moved));
        }
        pc = placedById(srcId);
    }
    // P0-109：引擎真实父（WinFrame→ClientPanel ✗）——曾直接用容器控件，子控件被挂到
    // WinFrame 本体而非 ClientPanel：z 序同步失效 + 坐标基准错位（用户实测间歇性 ✗）
    if (pc && pc->ctl.IsValid()) parentCtl.AddChild(pc->ctl);
    if (reparent && pc && pc->model) {
        pc->model->props.rect.x = oldGx - parentGx;
        pc->model->props.rect.y = oldGy - parentGy;
        if (pc->ctl.IsValid())
            pc->ctl.SetRect(pc->model->props.rect.x, pc->model->props.rect.y,
                            pc->model->props.rect.w, pc->model->props.rect.h);
    }
    if (benchEdge && m_canvasTree.IsValid() && m_ui) {
        // 树节点纠正：引擎已把节点移成根级兄弟 ✗——重新挂到画布根节点下
        m_treeSync = true;
        m_ui->TreeViewMoveNode(m_canvasTree, srcId, kBenchTreeNode, -1);
        m_treeSync = false;
    }
    syncZOrder(newParent);   // P0-107：绘制顺序同步（树底=最前 ✗）
    selectItem(srcId);
    commitUndo("tree-reparent");
    setStatusHint(u8"已调整层级：" + srcId + u8" → " +
                  (newParent.empty() ? std::string(u8"画布根") : newParent));
}

void CanvasPane::treeDelete() { deleteSelected(); }

// 同父内上移/下移（m_items 树序 + 引擎树节点顺序同步）
void CanvasPane::treeMoveInParent(int delta) {
    if (m_selIds.empty()) { setStatusHint(u8"请先在控件树中选择控件"); return; }
    const std::string id = m_selIds.front();
    PlacedControl* pc = placedById(id);
    if (!pc) return;
    const std::string pid = pc->parentId;
    std::vector<std::string> sib;   // 同父兄弟（m_items 树序 ✗）
    for (const auto& x : m_items)
        if (x.parentId == pid) sib.push_back(x.model->props.id);
    auto it = std::find(sib.begin(), sib.end(), id);
    if (it == sib.end()) return;
    const int ord = (int)(it - sib.begin());
    const int tgt = ord + delta;
    if (tgt < 0 || tgt >= (int)sib.size()) return;
    const std::string tgtId = sib[(size_t)tgt];
    // 摘除源 → 定位目标（新索引）→ 插到目标之前/之后。
    // 先定位再移动（moved-from 项 model 为空，后续 find_if 解引用会崩溃 ✗）
    auto src = std::find_if(m_items.begin(), m_items.end(),
                            [&](const PlacedControl& x) {
                                return x.model && x.model->props.id == id;
                            });
    if (src == m_items.end()) return;
    PlacedControl moved = std::move(*src);
    m_items.erase(src);
    auto ti = std::find_if(m_items.begin(), m_items.end(),
                           [&](const PlacedControl& x) {
                               return x.model && x.model->props.id == tgtId;
                           });
    if (ti == m_items.end()) { m_items.push_back(std::move(moved)); }
    else {
        size_t pos = (size_t)(ti - m_items.begin());
        if (delta > 0) ++pos;   // 下移：放到目标之后 ✗
        m_items.insert(m_items.begin() + (std::ptrdiff_t)pos, std::move(moved));
    }
    // 引擎树节点顺序同步（同父、索引=新树序 ✗）
    if (m_canvasTree.IsValid() && m_ui) {
        m_treeSync = true;
        m_ui->TreeViewMoveNode(m_canvasTree, id, pid.empty() ? kBenchTreeNode : pid, tgt);
        m_treeSync = false;
    }
    syncZOrder(pid);   // P0-107：绘制顺序同步（树底=最前 ✗）
    selectItem(id);
    commitUndo("tree-move");
    setStatusHint(u8"已" + std::string(delta < 0 ? u8"上移" : u8"下移") + u8"：" + id);
}

// P0-109：模型父 id → 引擎真实父控件 + 内容区全局原点。
// 根=bench（原点 0,0）；WinFrame→ClientPanel；tab→当前页 Panel；普通容器=自身左上 ✗。
// 直接用容器控件会把子控件挂到 WinFrame 本体而非 ClientPanel → z 序同步失效 + 坐标基准错位。
bool CanvasPane::engineParentOf(const std::string& modelParentId, Control& outParent,
                                float& outOriginX, float& outOriginY) {
    outOriginX = 0.0f;
    outOriginY = 0.0f;
    if (modelParentId.empty()) {
        if (!m_viewport) return false;
        // P0-111：bench 句柄用 Root()（P0-61）——工程 viewport 无 id 时 m_benchId 为空 ✗，
        // FindControl("") 无效 → 根级 AddChild 静默失败而坐标已按根换算（控件跳位用户实测 ✗）
        outParent = m_viewport->Root();
        return outParent.IsValid();
    }
    SRect cr{};
    if (resolveContainer(modelParentId, outParent, cr)) {
        outOriginX = cr.x;
        outOriginY = cr.y;
        return outParent.IsValid();
    }
    if (PlacedControl* p = placedById(modelParentId)) {
        outParent = p->ctl;
        globalOriginOf(*p, outOriginX, outOriginY);
        return outParent.IsValid();
    }
    return false;
}

// P0-107：引擎 z 序同步——容器子控件的绘制顺序 = 控件树顺序（**树底=最前** ✗）。
// 与"新建追加到树底且画布置顶"一致（用户需求 ✗）；载入顺序天然一致，首次调整不再翻转 ✓。
// 实现：对同父子项按树序逐个 RemoveChild+AddChild 重挂（AddChild 追加到末尾=绘制最上 ✓）。
void CanvasPane::syncZOrder(const std::string& parentId) {
    std::vector<PlacedControl*> kids;
    for (auto& it : m_items)
        if (it.parentId == parentId && it.model && !isTabPage(it.model->props.id) &&
            it.ctl.IsValid())
            kids.push_back(&it);
    if (kids.empty()) return;
    Control parent;
    float ox = 0.0f, oy = 0.0f;
    if (!engineParentOf(parentId, parent, ox, oy) || !parent.IsValid()) return;
    for (auto it = kids.begin(); it != kids.end(); ++it) {   // 顺序：树底最后 Add = 绘制最前 ✓
        parent.RemoveChild((*it)->ctl);
        parent.AddChild((*it)->ctl);
    }
}

// 移到画布根（父=bench ✗）
void CanvasPane::treeMoveToRoot() {
    if (m_selIds.empty()) { setStatusHint(u8"请先在控件树中选择控件"); return; }
    const std::string id = m_selIds.front();
    PlacedControl* pc = placedById(id);
    if (!pc || pc->parentId.empty()) return;
    // P0-108：换父保屏幕位置（画布根内容原点 = (0,0) ✗）
    float oldGx = 0.0f, oldGy = 0.0f;
    globalOriginOf(*pc, oldGx, oldGy);
    pc->parentId.clear();
    // P0-110：模型序同步——追加为根级最后一个（与引擎树 append 一致 ✗）
    {
        auto srcIt = std::find_if(m_items.begin(), m_items.end(),
                                  [&](const PlacedControl& x) {
                                      return x.model && x.model->props.id == id;
                                  });
        if (srcIt != m_items.end()) {
            PlacedControl moved = std::move(*srcIt);
            m_items.erase(srcIt);
            m_items.push_back(std::move(moved));
        }
        pc = placedById(id);
    }
    if (pc) {
        pc->model->props.rect.x = oldGx;
        pc->model->props.rect.y = oldGy;
        if (pc->ctl.IsValid())
            pc->ctl.SetRect(oldGx, oldGy,
                            pc->model->props.rect.w, pc->model->props.rect.h);
    }
    if (pc->ctl.IsValid() && m_viewport) {
        Control bench = m_viewport->Root();   // P0-111：不依赖 m_benchId（可能为空 ✗）
        if (bench.IsValid()) bench.AddChild(pc->ctl);
    }
    if (m_canvasTree.IsValid() && m_ui) {
        m_treeSync = true;
        m_ui->TreeViewMoveNode(m_canvasTree, id, kBenchTreeNode, -1);
        m_treeSync = false;
    }
    syncZOrder("");   // P0-107：绘制顺序同步（移到根 = 根级树底 = 最前 ✗）
    selectItem(id);
    commitUndo("tree-to-root");
    setStatusHint(u8"已移到画布根：" + id);
}

// P1-b：主实例 statusBar 接线（放置目标提示；statusHint 段）。
void CanvasPane::SetStatusTarget(Control statusBar) {
    m_statusTarget = statusBar;
    refreshPlaceTargetHint();
    refreshStatusRight();
}

// P1-b：容器 id → 挂载父控件（WinFrame 严格 ClientPanel）+ 内容区全局 rect。
// 内容区全局原点经 globalOriginOf（父链累加 + ClientPanel 偏移——嵌套容器天然正确）。
bool CanvasPane::resolveContainer(const std::string& id, Control& outParent, SRect& outContentRect) {
    PlacedControl* pc = placedById(id);
    if (!pc || !pc->ctl.IsValid() || !isContainerType(pc->model->props.type)) return false;
    float gx = 0, gy = 0;
    globalOriginOf(*pc, gx, gy);
    if (pc->model->props.type == "win-frame") {
        void* h = pc->ctl.GetPtr("client-panel");
        if (!h) return false;
        outParent = m_viewport->FromHandle(h);
        if (!outParent.IsValid()) return false;
        const auto cr = outParent.GetRect();
        outContentRect = { gx + cr.x, gy + cr.y, cr.w, cr.h };
        return true;
    }
    if (pc->model->props.type == "tab-control") {
        // 放置目标 = 当前页 Panel（current-index → 模型 tabs[i].page-id）
        const int cur = pc->ctl.GetInt(PropertyNames::kTabCurrentIndex);   // 运行时键 "currentIndex"（camelCase）
        const nlohmann::json tabs = pc->model->props.extended.value("tabs", nlohmann::json::array());
        if (!tabs.is_array() || cur < 0 || cur >= (int)tabs.size()) return false;
        PlacedControl* pagePc = placedById(tabs[(size_t)cur].value("page-id", ""));
        if (!pagePc || !pagePc->ctl.IsValid()) return false;
        outParent = pagePc->ctl;
        float px = 0, py = 0;
        globalOriginOf(*pagePc, px, py);
        const auto pr = pagePc->ctl.GetRect();
        outContentRect = { px, py, pr.w, pr.h };
        return true;
    }
    outParent = pc->ctl;
    const auto r = pc->ctl.GetRect();
    outContentRect = { gx, gy, r.w, r.h };
    return true;
}

// P1-b：更新当前放置目标（空=画布根）+ 状态栏提示。
void CanvasPane::setPlaceTarget(const std::string& id) {
    if (m_placeTargetId == id) return;
    m_placeTargetId = id;
    refreshPlaceTargetHint();
}

void CanvasPane::refreshPlaceTargetHint() {
    if (!m_statusTarget.IsValid() || !m_ui) return;
    std::string text = u8"放置目标：";
    const ControlModel* m = m_placeTargetId.empty() ? nullptr : findModel(m_placeTargetId);
    if (m) {
        text += m->props.type + " " + m->props.id;
    } else {
        m_placeTargetId.clear();
        text += u8"画布根";
    }
    setStatusHint(text);
}

// 状态栏段写入（引擎 P0-53 已修复：updateStatusItemText 文本变化即触发 relayout）。
void CanvasPane::writeStatusItem(const char* itemId, const std::string& text) {
    if (!m_statusTarget.IsValid() || !m_ui) return;
    m_ui->StatusBarSetItemText(m_statusTarget, itemId, text);
}

void CanvasPane::setStatusHint(const std::string& text) {
    writeStatusItem("statusHint", text);
}

// ══════════════ 项目/布局 IO（菜单：新建/打开/保存/另存为/导入 JSON/导出 JSON）══════════════

// UTF-8 路径 → filesystem::path（MSVC 文件流窄字符按 ANSI 解释——中文/非 ASCII
// 路径会打开失败或生成乱码文件名；u8path 走宽字符路径）
// 超长路径（>250 字符）加 \\?\ 前缀规避 Windows MAX_PATH=260 限制——不依赖系统
// LongPathsEnabled 注册表项；前缀要求绝对且已规范化路径（relative → CWD 展开）
static std::filesystem::path utf8Path(const std::string& s) {
    std::filesystem::path p = std::filesystem::u8path(s);
#ifdef _WIN32
    if (p.wstring().size() > 250) {
        std::wstring ws = std::filesystem::absolute(p).lexically_normal().wstring();
        if (ws.rfind(L"\\\\?\\", 0) != 0) {
            if (ws.rfind(L"\\\\", 0) == 0)
                ws = L"\\\\?\\UNC\\" + ws.substr(2);
            else
                ws = L"\\\\?\\" + ws;
        }
        return std::filesystem::path(ws);
    }
#endif
    return p;
}

// 引擎控件类型串 → 工具箱 id（controlTypeOf 反查；加载/打开路径用）
static std::string toolboxIdOf(const std::string& type) {
    static const char* kAll[] = {
        "tBtn", "tLabel", "tImage", "tCheck", "tEdit", "tArea", "tBar",
        "tSlider", "tScroll", "tShape", "tPanel", "tWin", "tSplit", "tTabs",
        "tCombo", "tList", "tTree", "tNum", "tColor", "tMenu", "tStatus",
        "tAni", "tDialog", "tCtx", "tPopup", "tConfirm",
    };
    for (const char* tb : kAll)
        if (controlTypeOf(tb) == type) return tb;
    return "";
}

// 单个模型 → 引擎兼容属性 JSON（不含 children；保存 .csd 与导出 JSON 共用）。
// schema 感知：仅导出该类型 def（+common）声明的键——strict 校验零外溢
// （模型含放置期记账键如 font-size/caption，类型不支持时不得外发）。
static nlohmann::json modelPropsJson(const ControlModel& m, const nlohmann::json& defs) {
    nlohmann::json j;
    j["type"] = m.props.type;
    if (!m.props.id.empty()) j["id"] = m.props.id;
    j["rect"] = { { "x", m.props.rect.x }, { "y", m.props.rect.y },
                  { "w", m.props.rect.w }, { "h", m.props.rect.h } };
    if (m.props.extended.contains("visible") && m.props.extended["visible"].is_string())
        j["visible"] = m.props.extended["visible"];   // P109：bool 占位符（引擎整串替换）
    else if (!m.props.visible) j["visible"] = false;
    const auto& ex = m.props.extended;
    // 支持键集合（与属性面板 merged 同口径：类型 def + common）
    std::set<std::string> supported;
    const bool hasDefs = defs.is_object();
    if (hasDefs && defs.contains(m.props.type) && defs[m.props.type].contains("properties"))
        for (auto it = defs[m.props.type]["properties"].begin();
             it != defs[m.props.type]["properties"].end(); ++it)
            supported.insert(it.key());
    if (hasDefs && defs.contains("common") && defs["common"].contains("properties"))
        for (auto it = defs["common"]["properties"].begin();
             it != defs["common"]["properties"].end(); ++it)
            supported.insert(it.key());
    auto isSupported = [&](const std::string& k) {
        return !hasDefs || supported.count(k) != 0;
    };
    if (ex.contains("enabled") && isSupported("enabled")) j["enabled"] = ex["enabled"];
    // 颜色：仅导出该类型声明的组/态子集（resolveColorGroups 口径）；
    // P0-106（引擎已实施 ✗）：未显式设置的状态由引擎解析回退 normal——导出只写显式态 ✓
    if (ex.contains("colors") && ex["colors"].is_object() && isSupported("colors")) {
        nlohmann::json out = nlohmann::json::object();
        const auto groups = resolveColorGroups(defs, defs.contains(m.props.type)
            ? defs[m.props.type] : nlohmann::json::object());
        for (auto& [grp, states] : ex["colors"].items()) {
            if (!states.is_object()) continue;
            auto git = groups.find(grp);
            if (git == groups.end()) continue;   // 类型未声明该色组——不外发
            nlohmann::json st = nlohmann::json::object();
            for (auto& [sname, hex] : states.items()) {
                bool declared = false;
                for (const auto& s : git->second)
                    if (s == sname) { declared = true; break; }
                if (declared && hex.is_string()) st[sname] = hex;
            }
            if (!st.empty()) out[grp] = std::move(st);
        }
        if (!out.empty()) j["colors"] = std::move(out);
    }
    if (ex.contains("caption") && isSupported("caption")) j["caption"] = ex["caption"];
    // 字体：对象形态 {name,size} + 顶层 font-size 双发（各类型解析器覆盖面差异：
    // label/button/edit-box/combo-box 读 font 对象；list-view/status-bar/tab-control 读顶层）
    const bool wantFont = (ex.contains("font") && isSupported("font")) ||
                          (ex.contains("font-size") && isSupported("font-size"));
    if (wantFont) {
        nlohmann::json f = nlohmann::json::object();
        if (ex.contains("font") && ex["font"].is_string() && isSupported("font"))
            f["name"] = ex["font"];
        if (ex.contains("font-size") && ex["font-size"].is_number() && isSupported("font-size"))
            f["size"] = (int)ex["font-size"].get<float>();
        if (!f.empty()) j["font"] = std::move(f);
        if (ex.contains("font-size") && ex["font-size"].is_number() && isSupported("font-size"))
            j["font-size"] = (int)ex["font-size"].get<float>();
        else if (ex.contains("font-size") && ex["font-size"].is_string() &&
                 isSupported("font-size"))
            j["font-size"] = ex["font-size"];   // P109：模板占位符原样外发
    }
    // 阴影：模型 bool/字符串 → {enabled, offset}（P109 占位字符串原样）；对象原样
    if (ex.contains("shadow") && isSupported("shadow")) {
        if (ex["shadow"].is_boolean() || ex["shadow"].is_string()) {
            nlohmann::json sh = nlohmann::json::object();
            sh["enabled"] = ex["shadow"];
            if (ex.contains("shadow-offset-x") || ex.contains("shadow-offset-y"))
                sh["offset"] = { { "x", ex.value("shadow-offset-x", 1.0f) },
                                 { "y", ex.value("shadow-offset-y", 1.0f) } };
            j["shadow"] = std::move(sh);
        } else if (ex["shadow"].is_object()) {
            nlohmann::json sh = ex["shadow"];
            if (ex.contains("shadow-offset-x") || ex.contains("shadow-offset-y"))
                sh["offset"] = { { "x", ex.value("shadow-offset-x", 1.0f) },
                                 { "y", ex.value("shadow-offset-y", 1.0f) } };
            j["shadow"] = std::move(sh);
        }
    }
    if (ex.contains("layout") && ex["layout"].is_string() && isSupported("layout"))
        j["layout"] = { { "type", ex["layout"].get<std::string>() } };
    if (ex.contains("anchor") && ex["anchor"].is_string() && isSupported("anchor"))
        j["anchor"] = ex["anchor"];
    if ((ex.contains("anchor-offset-x") || ex.contains("anchor-offset-y")) &&
        isSupported("anchorOffset")) {
        j["anchorOffset"] = { { "left", ex.value("anchor-offset-x", 0.0f) },
                              { "top", ex.value("anchor-offset-y", 0.0f) } };
    }
    for (auto& [k, v] : ex.items()) {
        static const char* kHandled[] = {
            "visible", "enabled", "colors", "caption", "font", "font-size", "color",
            "shadow", "shadow-offset-x", "shadow-offset-y",
            "layout", "anchor", "anchor-offset-x", "anchor-offset-y" };
        bool handled = false;
        for (const char* h : kHandled)
            if (k == h) { handled = true; break; }
        if (handled) continue;
        if (!isSupported(k)) continue;   // 类型不支持的键不外发（strict）
        if (!j.contains(k)) j[k] = v;
    }
    return j;
}

// 模型树 → 引擎兼容布局 JSON（顶层 viewport + controls；保存 .csd 的 layout 段与导出共用）
nlohmann::json CanvasPane::serializeLayoutJson(bool stripThemeDefaults) const {
    const nlohmann::json defs = m_schema ? (*m_schema)["$defs"] : nlohmann::json::object();
    nlohmann::json j;
    {
        // 画布（Bench）属性随导出：背景色（alpha=0 透明——引擎不填充/透出底层）、
        // 缩放模式（off 省略）、id（代码引用——引擎 viewport.id 键待支持，先携带）
        nlohmann::json vp = { { "width", m_designW }, { "height", m_designH } };
        char hex8[12];
        std::snprintf(hex8, sizeof(hex8), "#%02X%02X%02X%02X",
                      m_benchBg.r, m_benchBg.g, m_benchBg.b, m_benchBg.a);
        vp["background"] = hex8;
        if (m_benchScaleMode == 1) vp["scale-mode"] = "fit";
        else if (m_benchScaleMode == 2) vp["scale-mode"] = "stretch";
        if (!m_benchId.empty()) vp["id"] = m_benchId;
        j["viewport"] = std::move(vp);
    }
    std::function<nlohmann::json(const ControlModel&)> node = [&](const ControlModel& m) {
        nlohmann::json jj = modelPropsJson(m, defs);
        if (isComponentType(m.props.type)) {
            // 引擎实例契约：prop 值以顶层键传入（模板中 {{name}} 替换 ✗）
            jj.erase("props");
            const auto& pv = m.props.extended.value("props", nlohmann::json::object());
            if (pv.is_object())
                for (auto it = pv.begin(); it != pv.end(); ++it) jj[it.key()] = it.value();
            if (m.props.extended.contains("events") && m.props.extended["events"].is_object())
                jj["events"] = m.props.extended["events"];
        }
        // ListView 旧列/行 icon（解析 deferred）→ 导出原生 leadingControl 图片
        if (m.props.type == "list-view") {
            if (jj.contains("columns") && jj["columns"].is_array())
                for (auto& c : jj["columns"]) Designer::migrateIconToLeading(c);
            if (jj.contains("rows") && jj["rows"].is_array())
                for (auto& r : jj["rows"]) Designer::migrateIconToLeading(r);
        }
        // 动画：playing 缺省按放置语义（放置即播放）——旧项目模型未记录时导出补 true
        if (m.props.type == "animation" && !jj.contains("playing")) jj["playing"] = true;
        if (m.props.type == "tab-control") {
            // 页 Panel 入 tabs[i].page（引擎 JSON 形态）；page-id 为设计器记账——不外发
            nlohmann::json tabsOut = nlohmann::json::array();
            const auto& tabs = m.props.extended.value("tabs", nlohmann::json::array());
            if (tabs.is_array())
                for (const auto& t : tabs) {
                    if (!t.is_object()) continue;
                    nlohmann::json entry = t;   // 保留 icon/leadingControl/scale 等原生 tab 字段
                    entry["title"] = t.value("title", "");
                    entry.erase("page-id");
                    for (const auto& it : m_items)
                        if (it.model->props.id == t.value("page-id", "")) {
                            entry["page"] = node(*it.model);
                            break;
                        }
                    tabsOut.push_back(std::move(entry));
                }
            jj["tabs"] = std::move(tabsOut);
            return jj;   // 不输出 children（页 Panel 已入 tabs[i].page）
        }
        nlohmann::json kids = nlohmann::json::array();
        for (const auto& it : m_items)
            if (it.parentId == m.props.id &&
                !it.model->props.extended.contains("_compGhost"))
                kids.push_back(node(*it.model));
        if (!kids.empty()) jj["children"] = std::move(kids);
        return jj;
    };
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& it : m_items)
        if (it.parentId.empty()) arr.push_back(node(*it.model));
    j["controls"] = std::move(arr);
    if (!m_components.empty()) j["components"] = m_components;   // 组件定义（引擎顶层键 ✗）
    if (!m_theme.empty()) j["theme"] = m_theme;                  // 项目全局主题（fonts/colors）
    if (!m_resourceProviders.empty()) {   // 布局级资源挂载点（引擎 LoadLayout 顶层键）
        nlohmann::json rp = nlohmann::json::array();
        for (const auto& p : m_resourceProviders)
            rp.push_back({ { "name", p.first }, { "path", p.second } });
        j["resourceProviders"] = std::move(rp);
    }
    if (stripThemeDefaults && !m_theme.empty() && j.contains("controls")) {
        for (auto& ctl : j["controls"]) stripDesignerDefaultColors(ctl);
    }
    return j;
}

// ─────────────────────────── 事件面板（F4） ───────────────────────────
// 事件类型注册表（04 §3.2）：JSON 导出名 / Binding 事件名 / 适用控件类型（逗号集）
struct EventSpec { const char* json; const char* bind; const char* types; };
static const EventSpec kEventSpecs[] = {
    { "onClick",            "click",             "button,label,check-box,combo-box,color-picker,numeric-up-down" },
    { "onTextChanged",      "text-changed",      "edit-box,text-area" },
    { "onEnter",            "enter",             "edit-box,text-area" },
    { "onSelectionChanged", "selection-changed", "combo-box,list-view" },
    { "onSelect",           "select",            "tree-view,list-view" },
    { "onExpand",           "expand",            "tree-view" },
    { "onCollapse",         "collapse",          "tree-view" },
    { "onCheckChanged",     "check-changed",     "check-box" },
    { "onValueChanged",     "value-changed",     "slider,scroll-bar,numeric-up-down,progress-bar" },
    { "onColorChanged",     "color-changed",     "color-picker" },
    { "onCellEditBegin",    "cell-edit-begin",   "list-view" },
    { "onCellEdited",       "cell-edited",      "list-view" },
    { "onCellEditCancel",   "cell-edit-cancel",  "list-view" },
    { "onNodeEditBegin",    "node-edit-begin",   "tree-view" },
    { "onNodeEdited",       "node-edited",       "tree-view" },
    { "onNodeEditCancel",   "node-edit-cancel",   "tree-view" },
    { "onPositionChanged",  "position-changed",  "win-frame" },
    { "onClose",            "close",             "win-frame" },
};

static const EventSpec* findEventSpecByJson(const std::string& json) {
    for (const auto& sp : kEventSpecs)
        if (json == sp.json) return &sp;
    return nullptr;
}

// 模型属性 → 引擎控件（加载/打开路径；复用设计期写回助手——颜色/文本特例一致）
void CanvasPane::applyModelToEngine(PlacedControl& pc) {
    if (!pc.ctl.IsValid()) return;
    ControlModel& m = *pc.model;
    Control ctl = pc.ctl;
    auto& ex = m.props.extended;
    // 导入归一：树/状态栏项 background-color 对象形态（{normal,hover}——引擎导出/外部
    // 布局口径）拆回独立键（编辑模型口径：background-color 串 + hover-background-color）
    if (m.props.type == "tree-view" || m.props.type == "status-bar") {
        std::function<void(nlohmann::json&)> splitBg = [&](nlohmann::json& arr) {
            if (!arr.is_array()) return;
            for (auto& it : arr) {
                if (!it.is_object()) continue;
                if (it.contains("background-color") && it["background-color"].is_object()) {
                    const nlohmann::json bc = it["background-color"];
                    if (bc.contains("normal") && bc["normal"].is_string())
                        it["background-color"] = bc["normal"];
                    else
                        it.erase("background-color");
                    if (bc.contains("hover") && bc["hover"].is_string())
                        it["hover-background-color"] = bc["hover"];
                }
                if (it.contains("children")) splitBg(it["children"]);
            }
        };
        if (ex.contains("items")) splitBg(ex["items"]);
    }
    if (!m.props.visible && !(ex.contains("visible") && ex["visible"].is_string()))
        ctl.SetBool(PropertyNames::kVisible, false);
    if (ex.contains("enabled") && ex["enabled"].is_boolean())
        ctl.SetBool(PropertyNames::kEnabled, ex["enabled"].get<bool>());
    // 颜色（组/态 → writeColorSlotTo 语义：text/text-shadow 走内部 Label）
    if (ex.contains("colors") && ex["colors"].is_object()) {
        for (auto& [grp, states] : ex["colors"].items()) {
            if (!states.is_object()) continue;
            for (auto& [st, hex] : states.items()) {
                if (!hex.is_string()) continue;
                const std::string hexVal = hex.get<std::string>();
                if (hexVal.find("{{") != std::string::npos) continue;   // 模板占位符：保留模型/JSON 原样 ✗
                const std::string prop = grp + (st == "normal" ? "" : "." + st);
                writeColorSlotTo(m.props.id, prop, grp, hexToColor(hexVal));
            }
        }
    }
    if (ex.contains("caption") && ex["caption"].is_string())
        applyCaptionTo(m.props.id, ex["caption"].get<std::string>());
    // P0-109/模板：阴影 {enabled,offset}（bool/字符串占位/对象）→ 引擎
    if (ex.contains("shadow")) {
        const auto& sv = ex["shadow"];
        bool on = false, hasOn = false, hasOff = false;
        float ox = ex.value("shadow-offset-x", 1.0f);
        float oy = ex.value("shadow-offset-y", 1.0f);
        if (sv.is_boolean()) { on = sv.get<bool>(); hasOn = true; }
        else if (sv.is_string()) {
            const std::string ss = sv.get<std::string>();
            if (ss.find("{{") == std::string::npos) {
                on = (ss == "true" || ss == "1");
                hasOn = true;
            }
        } else if (sv.is_object()) {
            if (sv.contains("enabled")) {
                const auto& ev = sv["enabled"];
                if (ev.is_boolean()) { on = ev.get<bool>(); hasOn = true; }
                else if (ev.is_string()) {
                    const std::string ss = ev.get<std::string>();
                    if (ss.find("{{") == std::string::npos) {
                        on = (ss == "true" || ss == "1");
                        hasOn = true;
                    }
                }
            }
            if (sv.contains("offset") && sv["offset"].is_object()) {
                ox = sv["offset"].value("x", ox);
                oy = sv["offset"].value("y", oy);
                hasOff = true;
            }
        }
        if (hasOn || hasOff) {
            Control target = ctl;
            if (m.props.type == "win-frame") {
                void* h = ctl.GetPtr(PropertyNames::kTitleLabel);
                if (h) target = m_viewport->FromHandle(h);
            } else if (m.props.type == "button" || m.props.type == "check-box") {
                void* h = ctl.GetPtr(PropertyNames::kCaptionLabel);
                if (hasOff && h) target = m_viewport->FromHandle(h);
            }
            if (hasOn) {
                if (m.props.type == "win-frame" && target.IsValid())
                    target.SetBool(PropertyNames::kShadow, on);
                else
                    ctl.SetBool(PropertyNames::kShadow, on);
            }
            if (hasOff || ex.contains("shadow-offset-x") || ex.contains("shadow-offset-y")) {
                if (target.IsValid()) {
                    target.SetFloat(PropertyNames::kShadowOffsetX, ox);
                    target.SetFloat(PropertyNames::kShadowOffsetY, oy);
                }
            }
        }
    }
    // box-shadow 对象（CR20261112001）：重建/撤销恢复时回放分键属性
    if (ex.contains("box-shadow") && ex["box-shadow"].is_object()) {
        const auto& bs = ex["box-shadow"];
        if (bs.contains("color") && bs["color"].is_string())
            ctl.SetColor(PropertyNames::kBoxShadowColor,
                         hexToColor(bs["color"].get<std::string>()));
        if (bs.contains("offset-x") && bs["offset-x"].is_number())
            ctl.SetFloat(PropertyNames::kBoxShadowOffsetX, bs["offset-x"].get<float>());
        if (bs.contains("offset-y") && bs["offset-y"].is_number())
            ctl.SetFloat(PropertyNames::kBoxShadowOffsetY, bs["offset-y"].get<float>());
        if (bs.contains("blur") && bs["blur"].is_number())
            ctl.SetFloat(PropertyNames::kBoxShadowRadius, bs["blur"].get<float>());
        if (bs.contains("spread") && bs["spread"].is_number())
            ctl.SetFloat(PropertyNames::kBoxShadowSpread, bs["spread"].get<float>());

        // CR20261116002：状态对象回放（hover/pressed/disabled 部分覆盖）
        auto applyShadowState = [&](const char* st, const nlohmann::json& state) {
            if (!state.is_object()) return;
            const std::string colorKey = std::string("box-shadow-color.") + st;
            if (state.contains("color") && state["color"].is_string())
                ctl.SetColor(colorKey.c_str(), hexToColor(state["color"].get<std::string>()));
            if (state.contains("offset-x") && state["offset-x"].is_number())
                ctl.SetFloat((std::string("box-shadow-offset-x.") + st).c_str(),
                             state["offset-x"].get<float>());
            if (state.contains("offset-y") && state["offset-y"].is_number())
                ctl.SetFloat((std::string("box-shadow-offset-y.") + st).c_str(),
                             state["offset-y"].get<float>());
            if (state.contains("blur") && state["blur"].is_number())
                ctl.SetFloat((std::string("box-shadow-radius.") + st).c_str(),
                             state["blur"].get<float>());
            if (state.contains("spread") && state["spread"].is_number())
                ctl.SetFloat((std::string("box-shadow-spread.") + st).c_str(),
                             state["spread"].get<float>());
        };
        if (bs.contains("hover"))    applyShadowState("hover", bs["hover"]);
        if (bs.contains("pressed"))  applyShadowState("pressed", bs["pressed"]);
        if (bs.contains("disabled")) applyShadowState("disabled", bs["disabled"]);
    }
    // 字体（运行时通用通道：kFont 字符串别名 + kFontSize）
    if (ex.contains("font") && ex["font"].is_string())
        ctl.SetString(PropertyNames::kFont, ex["font"].get<std::string>());
    if (ex.contains("font-size") && ex["font-size"].is_number())
        ctl.SetInt(PropertyNames::kFontSize, ex["font-size"].get<int>());
    // CR20261116001/CR20261127003：内嵌 Label 配置回放（Button/CheckBox caption-label）。
    // 打开/撤销重建走设计器创建路径（不经引擎 LayoutParser），需经 GetPtr 应用到内嵌 Label；
    // 空 caption 由引擎 GetPtr 懒创建 label。
    if (ex.contains("caption-label") && ex["caption-label"].is_object())
        applyCaptionLabelProps(ctl, m.props.type, ex["caption-label"]);
    // 结构化数据（模型 → 引擎同步；复用文本编辑路径的同步函数）
    if (m.props.type == "combo-box" && ex.contains("items")) syncComboItems(m);
    if (m.props.type == "status-bar" && ex.contains("items"))
        syncStatusBarItems(m, nlohmann::json::array());   // 新建控件无旧段
    if (m.props.type == "context-menu" && ex.contains("items") && !m_ctxMenuSyncing)
        syncContextMenuItems(m, nlohmann::json::array()); // 独立右键菜单 items
    if (m.props.type == "list-view" && ex.contains("columns"))
        syncListColumns(m, 0);   // 新建控件无旧列
    if (m.props.type == "tree-view" && ex.contains("items")) syncTreeItems(m);
    if (m.props.type == "shape" && ex.contains("primitives"))
        syncShapePrimitives(m);   // 多图元回放（撤销/重建；空数组 = 清除图元）
    if (m.props.type == "shape" && ex.contains("points"))
        syncShapePoints(m);       // 单图元点集回放（打开/撤销重建路径）
    if (m.props.type == "menu-bar" && ex.contains("menus"))
        syncMenus(m, nlohmann::json::array());   // 新建控件无旧菜单
    // P0-90：Tab 页签配色回放（tab-* 单色键；extended 字符串持久化）
    if (m.props.type == "tab-control") {
        static const char* kTabColorKeys[] = { PropertyNames::kTabBackground,
            PropertyNames::kTabHoverBackground, PropertyNames::kTabSelectedBackground,
            PropertyNames::kTabIndicatorColor, PropertyNames::kTabContentBackground };
        for (const char* k : kTabColorKeys) {
            auto it = ex.find(k);
            if (it != ex.end() && it->is_string())
                ctl.SetColor(k, hexToColor(it->get<std::string>()));
        }
    }
    if (m.props.type == "tab-control" && ex.contains("tabs"))
        syncTabs(m, nlohmann::json::array());    // 新建控件无旧页（页 Panel 由 walk 预建时幂等挂接）
    // 容器布局（锚定生效前提——先于锚定）
    if (ex.contains("layout") && ex["layout"].is_string())
        ctl.SetEnum(PropertyNames::kLayout, ex["layout"].get<std::string>());
    // 容器裁剪开关（Panel 专属；旧布局缺省 false，不改变行为）
    if (ex.contains(PropertyNames::kClipChildren) && ex[PropertyNames::kClipChildren].is_boolean())
        ctl.SetBool(PropertyNames::kClipChildren, ex[PropertyNames::kClipChildren].get<bool>());
    // 锚定（子控件级：父容器/根 child-id + anchor；顶层首次自动切根布局）
    if (ex.contains("anchor") && ex["anchor"].is_string()) {
        Control par = anchorParentOf(pc);
        if (par.IsValid()) {
            if (pc.parentId.empty() && par.GetEnum(PropertyNames::kLayout) != "anchor")
                par.SetEnum(PropertyNames::kLayout, "anchor");
            par.SetString(PropertyNames::kChildTargetId, m.props.id);
            par.SetEnum(PropertyNames::kChildAnchor, ex["anchor"].get<std::string>());
        }
    }
    if (ex.contains("anchor-offset-x") || ex.contains("anchor-offset-y")) {
        Control par = anchorParentOf(pc);
        if (par.IsValid()) {
            par.SetString(PropertyNames::kChildTargetId, m.props.id);
            par.SetFloat(PropertyNames::kChildAnchorOffsetX, ex.value("anchor-offset-x", 0.0f));
            par.SetFloat(PropertyNames::kChildAnchorOffsetY, ex.value("anchor-offset-y", 0.0f));
        }
    }
    // 其余 extended 键：schema 类型分派（enum→SetEnum / boolean / integer / number /
    // x-color→SetColor / string→writeStringPropTo；未知键按 JSON 类型兜底）
    const auto& defs = m_schema ? (*m_schema)["$defs"] : nlohmann::json::object();
    for (auto& [k, v] : ex.items()) {
        static const char* kHandled[] = {
            "visible", "enabled", "colors", "caption", "font", "font-size", "color",
            "shadow", "shadow-offset-x", "shadow-offset-y",
            "layout", "anchor", "anchor-offset-x", "anchor-offset-y" };
        bool handled = false;
        for (const char* h : kHandled)
            if (k == h) { handled = true; break; }
        if (handled) continue;
        if (m.props.type == "combo-box" && k == "items") continue;
        if (m.props.type == "status-bar" && k == "items") continue;
        if (m.props.type == "list-view" && (k == "columns" || k == "rows")) continue;
        if (m.props.type == "tree-view" && k == "items") continue;
        if (m.props.type == "shape" && (k == "points" || k == "primitives"))
            continue;   // 数组键：由 syncShapePoints/syncShapePrimitives 专用路径处理
        // schema 规格（类型 def → common 兜底）
        const nlohmann::json* spec = nullptr;
        if (defs.contains(m.props.type) && defs[m.props.type].contains("properties") &&
            defs[m.props.type]["properties"].contains(k))
            spec = &defs[m.props.type]["properties"][k];
        else if (defs.contains("common") && defs["common"].contains("properties") &&
                 defs["common"]["properties"].contains(k))
            spec = &defs["common"]["properties"][k];
        bool isColorKey = false;
        if (spec) {
            if (spec->value("x-color", false)) isColorKey = true;
            else if (spec->contains("$ref") && (*spec)["$ref"].is_string()) {
                const std::string ref = (*spec)["$ref"].get<std::string>();
                const std::string dn = ref.substr(ref.find_last_of('/') + 1);
                if (defs.contains(dn) && defs[dn].value("x-color", false)) isColorKey = true;
            }
        }
        if (isColorKey && v.is_string()) {
            ctl.SetColor(k.c_str(), hexToColor(v.get<std::string>()));
        } else if (spec && spec->contains("enum") && v.is_string()) {
            ctl.SetEnum(k.c_str(), v.get<std::string>());
        } else if (spec && spec->value("type", "") == "boolean") {
            if (v.is_boolean()) ctl.SetBool(k.c_str(), v.get<bool>());
        } else if (spec && spec->value("type", "") == "integer") {
            if (v.is_number()) ctl.SetInt(k.c_str(), v.get<int>());
        } else if (spec && spec->value("type", "") == "number") {
            if (v.is_number()) ctl.SetFloat(k.c_str(), v.get<float>());
        } else if (v.is_boolean()) {
            ctl.SetBool(k.c_str(), v.get<bool>());
        } else if (v.is_number_integer()) {
            ctl.SetInt(k.c_str(), v.get<int>());
        } else if (v.is_number()) {
            ctl.SetFloat(k.c_str(), v.get<float>());
        } else if (v.is_string()) {
            writeStringPropTo(m.props.id, k, v.get<std::string>());
        }
    }
    // P0-94 设计态：引擎内置拖拽旗标强制关闭（须置于通用 extended 应用**之后**——
    // 否则被覆盖不生效；宿主拖动接管编辑交互，运行时行为经预览/导出生效）。
    // 三个旗标一并关闭：reorderable（内置换序）+ draggable（起拖门控）+ droppable（自目标
    // 解析）——任一开启即让引擎拖拽在设计画布内激活，与宿主拖动互斗（双 ghost/换序失效）✗
    ctl.SetBool(PropertyNames::kReorderable, 0);
    ctl.SetBool(PropertyNames::kDraggable, 0);
    ctl.SetBool(PropertyNames::kDroppable, 0);
    // 事件实演：模型 events → 引擎回调（设计期打点；导出后由宿主 RegisterAction 接管）
    // 注意：不得用空回调"解绑"——绑定层会把空 std::function 包成有效 thunk，
    // 事件触发即 std::bad_function_call（VC 运行库异常）；加载控件为新建无需解绑。
    if (ex.contains("events") && ex["events"].is_object()) {
        for (auto e = ex["events"].begin(); e != ex["events"].end(); ++e) {
            if (!e.value().is_string()) continue;
            if (const EventSpec* sp = findEventSpecByJson(e.key())) {
                const std::string cid = m.props.id;
                const std::string handler = e.value().get<std::string>();
                ctl.SetCallback(sp->bind, [cid, handler](const Event&) {
                    std::printf("[Events] %s: %s\n", cid.c_str(), handler.c_str());
                });
            }
        }
    }

    // 设计器编辑态常显：这些控件运行时/模型可为隐藏，但编辑画布必须可见。
    if (m.props.type == "context-menu" || m.props.type == "popup" ||
        m.props.type == "dialog" || m.props.type == "win-frame")
        ctl.SetBool(PropertyNames::kVisible, 1);
}


// 清空画布（新建/打开/导入前置）：后代先删（控件销毁 + 模型条目移除 + 树节点移除）
// ── F2.5 撤销/重做（快照式：serializeLayoutJson → 栈；同键 0.7s 合并）──

namespace {
struct UndoSuspendGuard {
    bool& flag;
    bool prev;
    explicit UndoSuspendGuard(bool& f) : flag(f), prev(f) { flag = true; }
    ~UndoSuspendGuard() { flag = prev; }
};
double undoNowSeconds() {
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}   // namespace

// F4.6：撤销快照 = 布局 + handler 函数体（代码编辑可撤销 ✗）
static nlohmann::json makeUndoSnapshot(const nlohmann::json& layout,
                                       const std::map<std::string, std::string>& bodies,
                                       const std::string& includes) {
    nlohmann::json j;
    j["layout"] = layout;
    if (!bodies.empty()) {
        nlohmann::json h = nlohmann::json::object();
        for (const auto& [k, v] : bodies) h[k] = v;
        j["handlers"] = std::move(h);
    }
    if (!includes.empty()) j["includes"] = includes;
    return j;
}

void CanvasPane::commitUndo(const std::string& coalesceKey) {
    if (m_undoSuspended) return;
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        syncSlotPropToHost();   // 属性面板改动先回写宿主槽 JSON，再生成撤销快照
    if (m_dirtyFn) m_dirtyFn();   // 窗口标题"未保存 *"（编辑提交；撤销/重做内部不再经此）
    const std::string snap = makeUndoSnapshot(serializeLayoutJson(), m_handlerBodies, m_handlerIncludes).dump();
    const double now = undoNowSeconds();
    if (m_undoStack.empty()) {
        m_undoStack.push_back(snap);
        m_undoPos = 0;
        m_undoKey = coalesceKey;
        m_undoTime = now;
        return;
    }
    if (!coalesceKey.empty() && coalesceKey == m_undoKey && now - m_undoTime < 0.7) {
        m_undoStack[m_undoPos] = snap;   // 合并：覆盖当前位置（保留最终值）
        m_undoTime = now;
        return;
    }
    m_undoStack.resize(m_undoPos + 1);   // 新操作清空重做段
    m_undoStack.push_back(snap);
    if (m_undoStack.size() > kMaxUndoSteps)
        m_undoStack.erase(m_undoStack.begin());
    m_undoPos = m_undoStack.size() - 1;
    m_undoKey = coalesceKey;
    m_undoTime = now;
}

void CanvasPane::resetUndo() {
    m_undoStack.clear();
    m_undoStack.push_back(makeUndoSnapshot(serializeLayoutJson(), m_handlerBodies, m_handlerIncludes).dump());
    m_undoPos = 0;
    m_undoKey.clear();
    m_undoTime = 0.0;
}

void CanvasPane::restoreSnapshot(const std::string& json) {
    nlohmann::json snap = nlohmann::json::parse(json, nullptr, false);
    if (snap.is_discarded()) return;
    nlohmann::json layout = snap;
    if (snap.is_object() && snap.contains("layout") && snap["layout"].is_object()) {
        layout = snap["layout"];
        m_handlerBodies.clear();   // 快照未含 handlers = 该步无代码（旧快照兼容见 else ✗）
        if (snap.contains("handlers") && snap["handlers"].is_object())
            for (auto it = snap["handlers"].begin(); it != snap["handlers"].end(); ++it)
                if (it.value().is_string())
                    m_handlerBodies[it.key()] = it.value().get<std::string>();
        m_handlerIncludes = snap.value("includes", std::string());
    }
    m_undoSuspended = true;
    if (buildFromLayoutJson(layout, true)) refreshStatusRight();
    m_undoSuspended = false;
    refreshEventPanel();   // F4.6：撤销后事件面板/代码状态同步
}

bool CanvasPane::Undo() {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    if (m_undoPos == 0) return false;
    m_undoPos--;
    restoreSnapshot(m_undoStack[m_undoPos]);
    m_undoKey.clear();
    m_undoTime = 0.0;
    setStatusHint(u8"已撤销");
    if (m_dirtyFn) m_dirtyFn();   // 撤销同样偏离已保存态
    return true;
}

bool CanvasPane::Redo() {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    if (m_undoPos + 1 >= m_undoStack.size()) return false;
    m_undoPos++;
    restoreSnapshot(m_undoStack[m_undoPos]);
    m_undoKey.clear();
    m_undoTime = 0.0;
    setStatusHint(u8"已重做");
    if (m_dirtyFn) m_dirtyFn();
    return true;
}

void CanvasPane::clearCanvas() {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    // 画布直显槽先解绑/销毁（借用语义；宿主持有项随后随宿主销毁）
    clearAllSlotGhosts();
    // P0-113：按条目对象收集（不再按 id 去重 ✗）——重复 id 曾致第二项被跳过：
    // 父控件销毁时引擎连带释放其子控件，跳过项变悬垂句柄 → 下次撤销 Destroy 挂死 ✗。
    const size_t n = m_items.size();
    std::unordered_map<std::string, size_t> firstById;
    for (size_t i = 0; i < n; ++i) firstById.emplace(m_items[i].model->props.id, i);
    std::vector<std::vector<size_t>> kids(n);
    std::vector<size_t> roots;
    for (size_t i = 0; i < n; ++i) {
        const std::string& pid = m_items[i].parentId;
        auto it = pid.empty() ? firstById.end() : firstById.find(pid);
        if (it != firstById.end() && it->second != i) kids[it->second].push_back(i);
        else roots.push_back(i);
    }
    std::vector<size_t> order;   // 父先子后
    std::vector<bool> seen(n, false);
    std::function<void(size_t)> dfs = [&](size_t i) {
        if (i >= n || seen[i]) return;
        seen[i] = true;
        order.push_back(i);
        for (size_t c : kids[i]) dfs(c);
    };
    for (size_t r : roots) dfs(r);
    for (size_t i = 0; i < n; ++i) if (!seen[i]) dfs(i);   // 异常结构兜底（环/自父）
    for (auto rit = order.rbegin(); rit != order.rend(); ++rit) {   // 子先父后销毁 ✓
        PlacedControl& pc = m_items[*rit];
        if (pc.ctl.IsValid()) pc.ctl.Destroy();
        syncTreeRemove(pc.model->props.id);
    }
    m_items.clear();
    m_ghostSig.clear();           // C4：实例幽灵随画布销毁 ✓
    m_ghostFallback.clear();
    m_statePreviewById.clear();   // P0-114：控件已随清空销毁 ✓
    m_dragId.clear();
    m_dragParentId.clear();
    m_dragCtl = Control();
    m_placeTargetId.clear();
    selectItem("");
    refreshPlaceTargetHint();
    refreshStatusRight();
}

// 布局 JSON → 画布（打开/导入共用）：清空 → 逐控件创建（设计器自身创建路径——
// 避免引擎解析器覆盖面差异）→ 模型属性应用 → 树/状态同步。useViewportSize=true 时
// 读取顶层 viewport 设置设计画布尺寸（导入外部布局）。
bool CanvasPane::buildFromLayoutJson(const nlohmann::json& layout, bool useViewportSize) {
    if (!m_viewport || !layout.is_object() || !layout.contains("controls") ||
        !layout["controls"].is_array())
        return false;
    UndoSuspendGuard undoSuspend(m_undoSuspended);   // 加载/重建期间不记录撤销
    clearCanvas();
    m_benchId.clear();   // P0-112：先复位——避免上一工程残留（无 viewport.id 时 ✗）
    if (layout.contains("viewport") && layout["viewport"].is_object()) {
        const auto& vp = layout["viewport"];
        if (useViewportSize) {
            const float w = vp.value("width", 0.0f);
            const float h = vp.value("height", 0.0f);
            if (w > 0 && h > 0) SetCanvasSize(w, h);
        }
        // 画布（Bench）属性回填（导入/打开均生效）
        m_benchBg = UIColor{0, 0, 0, 0};
        if (vp.contains("background") && vp["background"].is_string())
            m_benchBg = hexToColor(vp["background"].get<std::string>());
        m_benchScaleMode = 0;
        if (vp.contains("scale-mode") && vp["scale-mode"].is_string()) {
            const std::string sm = vp["scale-mode"].get<std::string>();
            m_benchScaleMode = (sm == "fit") ? 1 : (sm == "stretch") ? 2 : 0;
        }
        m_benchId = vp.value("id", std::string());
        applyBenchBackground();
    }
    // 资源挂载点（顶层 resourceProviders）——回填列表 + 挂载
    m_resourceProviders.clear();
    if (layout.contains("resourceProviders") && layout["resourceProviders"].is_array())
        for (const auto& rp : layout["resourceProviders"])
            if (rp.is_object()) {
                const std::string n = rp.value("name", "");
                const std::string p = rp.value("path", "");
                if (!n.empty() && !p.empty()) m_resourceProviders.push_back({ n, p });
            }
    refreshResourceList();
    mountResourceProviders();
    m_components = (layout.contains("components") && layout["components"].is_object())
                       ? layout["components"] : nlohmann::json::object();
    stripGhostJson(m_components);   // C4：旧版泄漏净化 ✗
    m_theme = (layout.contains("theme") && layout["theme"].is_object())
                       ? layout["theme"] : nlohmann::json::object();
    bool ok = true;
    int count = 0;
    std::function<void(std::unique_ptr<ControlModel>, const std::string&)> walk =
        [&](std::unique_ptr<ControlModel> model, const std::string& pid) {
        if (!model) return;
        if (model->props.extended.contains("_compGhost")) return;   // C4：载入跳过幽灵 ✗
        const std::string tb = toolboxIdOf(model->props.type);
        const bool isComp = tb.empty() && isComponentType(model->props.type);
        if (isComp) {
            // 引擎实例契约：prop 值在实例节点顶层；归一化到 extended["props"]（✗）
            const auto decl = m_components[model->props.type].value("props", nlohmann::json::object());
            if (decl.is_object())
                for (auto it = decl.begin(); it != decl.end(); ++it)
                    if (model->props.extended.contains(it.key())) {
                        model->props.extended["props"][it.key()] = model->props.extended[it.key()];
                        model->props.extended.erase(it.key());
                    }
        }
        if (tb.empty() && !isComp) {
            std::printf("[CanvasPane] load: unknown type '%s' skipped\n", model->props.type.c_str());
            ok = false;
            return;
        }
        std::vector<std::unique_ptr<ControlModel>> kids;
        kids.swap(model->children);
        std::string id = model->props.id;
        // P0-113：载入去重——旧版放置撞号遗留的重复 id 就地改名（保证选中/撤销安全 ✗）
        if (id.empty() || findModel(id)) {
            const std::string base = id.empty() ? std::string("control") : id;
            std::string cand = base;
            for (int n = 2; findModel(cand); ++n) cand = base + "_" + std::to_string(n);
            std::printf("[CanvasPane] load: duplicate id '%s' -> '%s'\n",
                        id.c_str(), cand.c_str());
            id = cand;
            model->props.id = id;
        }
        // 序号防撞：抬高生成序号（与重命名路径同口径 ✗）
        {
            const auto us = id.find_last_of('_');
            if (us != std::string::npos && us + 1 < id.size()) {
                try {
                    const int n = std::stoi(id.substr(us + 1));
                    if (n > m_seq) m_seq = n;
                } catch (...) {}
            }
        }
        const SRect r = model->props.rect;
        Control ctl = isComp ? createComponentPlaceholder(model->props.type, r.x, r.y, r.w, r.h)
                             : createViewportControl(tb, r.x, r.y, r.w, r.h, *model);
        if (!ctl.IsValid()) { ok = false; return; }
        if (!pid.empty()) {
            if (PlacedControl* par = placedById(pid)) {
                if (par->ctl.IsValid()) m_viewport->AddChild(par->ctl, ctl);
                ctl.SetRect(r.x, r.y, r.w, r.h);   // 容器子控件：局部坐标
            }
        }
        m_items.push_back({ std::move(model), ctl, pid });
        if (m_viewport) m_viewport->SetControlId(ctl, id);
        // 本控件条目下标（页子树 walk 会追加——一律用下标，勿用 back() ✗）
        const size_t selfIdx = m_items.size() - 1;
        // TabControl 特例：tabs[i].page → 页 Panel（parentId=TabControl；引擎挂接由
        // applyModelToEngine → syncTabs 统一完成）
        const size_t tabIdx = selfIdx;
        if (m_items[tabIdx].model->props.type == "tab-control") {
            const nlohmann::json tabs =
                m_items[tabIdx].model->props.extended.value("tabs", nlohmann::json::array());
            nlohmann::json tabsModel = nlohmann::json::array();
            if (tabs.is_array())
                for (const auto& t : tabs) {
                    if (!t.is_object()) continue;
                    const nlohmann::json pj = t.value("page", nlohmann::json::object());
                    auto pageModel = ControlModel::fromJson(pj.is_object() ? pj : nlohmann::json::object());
                    if (!pageModel) continue;
                    if (pageModel->props.type.empty()) pageModel->props.type = "panel";
                    if (pageModel->props.id.empty())
                        pageModel->props.id = "tabpage_" + std::to_string(++m_seq);
                    while (findModel(pageModel->props.id))   // P0-113：页 id 防撞 ✗
                        pageModel->props.id = "tabpage_" + std::to_string(++m_seq);
                    const std::string pageId = pageModel->props.id;
                    const std::string pageTitle = t.value("title", "");
                    nlohmann::json tabEntry = t;   // 保留 icon/leadingControl/scale 等原生字段
                    tabEntry.erase("page");
                    tabEntry["title"] = pageTitle;
                    tabEntry["page-id"] = pageId;
                    tabsModel.push_back(std::move(tabEntry));
                    const int pageNo = (int)tabsModel.size();
                    walk(std::move(pageModel), id);   // 创建页 Panel + 后代
                    // 页节点标签统一为"页 N·标题"（walk 通用标签对页不友好——与 syncTabs 一致）
                    syncTreeRename(pageId, u8"页 " + std::to_string(pageNo) + u8"·" + pageTitle);
                }
            m_items[tabIdx].model->props.extended["tabs"] = std::move(tabsModel);
        }
        applyModelToEngine(m_items[selfIdx]);   // 本控件（页子树 walk 后 back() 已非本项——曾致
                                                // Tab 属性/配色/引擎页挂载全部丢失）
        const std::string cap = isComp
            ? (u8"[组件] " + m_items[selfIdx].model->props.type)
            : m_items[selfIdx].model->props.extended.value("caption", "");
        syncTreeAdd(pid, id, cap + " " + id);
        ++count;
        for (auto& k : kids) walk(std::move(k), id);
    };
    for (const auto& cj : layout["controls"]) {
        auto model = ControlModel::fromJson(cj);
        if (model) walk(std::move(model), "");
    }
    ensureBenchId();   // P0-112：缺省/冲突时补唯一 bench id ✗
    expandAllComponentGhosts();   // C4：实例画布内可视化（模板展开 ✗）
    syncToolboxComponents();
    selectItem("");
    refreshPlaceTargetHint();
    refreshStatusRight();
    std::printf("[CanvasPane] layout loaded: %d controls (ok=%d)\n", count, (int)ok);
    return ok;
}

// 保存 .csd（metadata + layout 整包；layout 为唯一数据源）
bool CanvasPane::SaveProject(const std::string& path) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    nlohmann::json csd;
    csd["app"] = "CornerstoneDesigner";
    csd["version"] = 1;
    nlohmann::json meta = { { "canvas", { { "width", m_designW }, { "height", m_designH },
                                           { "title", m_benchTitle } } } };
    if (!m_handlerBodies.empty()) {   // F4.6：事件生成代码（函数体）随工程保存 ✗
        nlohmann::json hb = nlohmann::json::object();
        for (const auto& [k, v] : m_handlerBodies) hb[k] = v;
        meta["handlers"] = std::move(hb);
    }
    if (!m_handlerIncludes.empty()) meta["handlerIncludes"] = m_handlerIncludes;   // F4.6 ✗
    if (!m_contextMenuTargets.empty()) {
        nlohmann::json ct = nlohmann::json::object();
        for (const auto& [mid, tid] : m_contextMenuTargets) ct[mid] = tid;
        meta["contextMenuTargets"] = std::move(ct);
    }
    csd["metadata"] = std::move(meta);
    csd["layout"] = serializeLayoutJson();
    std::ofstream f(utf8Path(path), std::ios::binary);   // 宽字符路径
    if (!f) {
        setStatusHint(u8"保存失败：无法写入文件");
        std::printf("[CanvasPane] save failed (open): %s\n", path.c_str());
        return false;
    }
    f << csd.dump(2);
    const bool ok = f.good();
    f.close();
    if (ok) {
        m_projectPath = path;
        setStatusHint(u8"已保存：" + path);
        std::printf("[CanvasPane] project saved: %s\n", path.c_str());
    } else {
        setStatusHint(u8"保存失败：写入错误");
    }
    return ok;
}

// 打开 .csd（清空前置；画布尺寸取 metadata.canvas）
bool CanvasPane::OpenProject(const std::string& path) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    std::ifstream f(utf8Path(path), std::ios::binary);   // 宽字符路径
    if (!f) { setStatusHint(u8"打开失败：无法读取文件"); return false; }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    nlohmann::json csd;
    try {
        csd = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        std::printf("[CanvasPane] project parse failed: %s\n", e.what());
        setStatusHint(u8"打开失败：JSON 解析错误");
        return false;
    }
    if (!csd.contains("layout")) { setStatusHint(u8"打开失败：缺少 layout 段"); return false; }
    const float w = csd.contains("metadata") ? csd["metadata"].value("canvas", nlohmann::json::object()).value("width", 0.0f) : 0.0f;
    const float h = csd.contains("metadata") ? csd["metadata"].value("canvas", nlohmann::json::object()).value("height", 0.0f) : 0.0f;
    m_benchTitle = csd.contains("metadata")
        ? csd["metadata"].value("canvas", nlohmann::json::object()).value("title", std::string()) : std::string();
    m_handlerBodies.clear();   // F4.6：载入 handler 函数体（缺省空 ✗）
    m_handlerIncludes = csd.contains("metadata") && csd["metadata"].is_object()
        ? csd["metadata"].value("handlerIncludes", std::string()) : std::string();
    if (csd.contains("metadata") && csd["metadata"].is_object() &&
        csd["metadata"].contains("handlers") && csd["metadata"]["handlers"].is_object())
        for (auto it = csd["metadata"]["handlers"].begin();
             it != csd["metadata"]["handlers"].end(); ++it)
            if (it.value().is_string())
                m_handlerBodies[it.key()] = it.value().get<std::string>();
    m_contextMenuTargets.clear();
    if (csd.contains("metadata") && csd["metadata"].is_object() &&
        csd["metadata"].contains("contextMenuTargets") &&
        csd["metadata"]["contextMenuTargets"].is_object())
        for (auto it = csd["metadata"]["contextMenuTargets"].begin();
             it != csd["metadata"]["contextMenuTargets"].end(); ++it)
            if (it.value().is_string()) m_contextMenuTargets[it.key()] = it.value().get<std::string>();
    if (!buildFromLayoutJson(csd["layout"], false)) {
        setStatusHint(u8"打开失败：layout 无效");
        return false;
    }
    if (w > 0 && h > 0) SetCanvasSize(w, h);
    for (const auto& [mid, tid] : m_contextMenuTargets) bindContextMenuTarget(mid);
    resetUndo();   // F2.5：打开文档 = 新撤销基线
    m_projectPath = path;
    setStatusHint(u8"已打开：" + path);
    std::printf("[CanvasPane] project opened: %s\n", path.c_str());
    return true;
}

// F4.4/F7.2：代码导出文本生成器（ExportLayout 事件侧车与 ExportCode 共用）
std::string CanvasPane::buildEventsHeaderText() const {
    std::string out = "// events.h - Auto-generated by CornerstoneDesigner\n"
                      "#pragma once\n"
                      "#include \"UICornerstoneAPI.h\"\n"
                      "#ifdef __cplusplus\nextern \"C\" {\n#endif\n";
    std::vector<std::string> seen;
    for (const auto& b : collectEventBindings())
        if (std::find(seen.begin(), seen.end(), b.handler) == seen.end()) {
            seen.push_back(b.handler);
            out += "void " + b.handler + "(UIControlHandle ctl, void* user);\n";
        }
    out += "#ifdef __cplusplus\n}\n#endif\n";
    return out;
}

std::string CanvasPane::buildEventsSourceText() const {
    std::string out = "// events.c - Auto-generated by CornerstoneDesigner\n"
                      "#include \"events.h\"\n";
    std::string inc = m_handlerIncludes;
    while (!inc.empty() && (inc.back() == '\n' || inc.back() == ' ' || inc.back() == '\r'))
        inc.pop_back();
    if (!inc.empty()) {
        out += inc;
        out += "\n";
    }
    out += "\n";
    std::vector<std::string> seen;
    for (const auto& b : collectEventBindings())
        if (std::find(seen.begin(), seen.end(), b.handler) == seen.end()) {
            seen.push_back(b.handler);
            auto bit = m_handlerBodies.find(b.handler);
            out += "void " + b.handler + "(UIControlHandle ctl, void* user) {\n";
            if (bit != m_handlerBodies.end() && !bit->second.empty()) {
                out += bit->second;   // F4.6：设计器内编辑的函数体（原样导出 ✗）
                if (out.back() != '\n') out += "\n";
            } else {
                out += "    (void)ctl;\n"
                       "    (void)user;\n"
                       "    // TODO: 实现 " + b.handler + "\n";
            }
            out += "}\n\n";
        }
    return out;
}

std::string CanvasPane::buildEventListText() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& b : collectEventBindings()) {
        nlohmann::json item = { { "control", b.controlId }, { "event", b.jsonEvent },
                                { "handler", b.handler } };
        if (!b.menuPath.empty()) item["menuPath"] = b.menuPath;   // 同一 control+event 区分
        arr.push_back(std::move(item));
    }
    return arr.dump(2);
}

std::string CanvasPane::cEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

// F7.3：宿主 main.c——LoadLibrary 显式解析 C ABI（无需导入库）→ CreateInstanceFromPlugin
// （自动加载 UIBackend_<backend>.dll）→ LoadLayoutFromFile → RegisterAction（events.c 实现）
// → 帧循环；--frames N 跑 N 帧自动退出（冒烟/CI）。
std::string CanvasPane::buildMainCText() const {
    std::string regs;
    std::vector<std::string> seen;
    for (const auto& b : collectEventBindings())
        if (std::find(seen.begin(), seen.end(), b.handler) == seen.end()) {
            seen.push_back(b.handler);
            regs += "    fnRegisterAction(inst, \"" + b.handler + "\", " + b.handler + ", NULL);\n";
        }
    if (regs.empty()) regs = "    /* （无事件绑定） */\n";
    const std::string title = cEscape(m_benchTitle.empty()
        ? std::string("Cornerstone Exported App") : m_benchTitle);
    char wbuf[16], hbuf[16];
    std::snprintf(wbuf, sizeof(wbuf), "%d", (int)m_designW);
    std::snprintf(hbuf, sizeof(hbuf), "%d", (int)m_designH);
    std::string ctxBind;
    for (const auto& [mid, tid] : m_contextMenuTargets) {
        if (mid.empty() || tid.empty()) continue;
        if (tid == m_benchId) {
            ctxBind += "    { UIControlHandle t = fnGetRoot(inst); UIControlHandle m = fnFindControl(inst, \"" + cEscape(mid) +
                       "\"); if (t && m) fnSetPtr(inst, t, \"context-menu\", m); }\n";
        } else {
            ctxBind += "    { UIControlHandle t = fnFindControl(inst, \"" + cEscape(tid) +
                       "\"); UIControlHandle m = fnFindControl(inst, \"" + cEscape(mid) +
                       "\"); if (t && m) fnSetPtr(inst, t, \"context-menu\", m); }\n";
        }
    }
    std::string out = R"MAIN(// main.c — Auto-generated by CornerstoneDesigner
// 最小宿主：显式加载 UICornerstone.dll（C ABI，无需导入库）→ 创建实例
// （CreateInstanceFromPlugin 自动加载 UIBackend_sdl3.dll 后端插件）→ 加载 layout.json
// → 注册事件回调（events.c 实现）→ 帧循环。
//
// 构建：cmake -S . -B build && cmake --build build --config Release
// 运行：build\Release\app.exe              （关闭窗口退出）
//       build\Release\app.exe --frames 120 （跑 120 帧后自动退出——冒烟/CI）
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "include/UICornerstoneAPI.h"
#include "events.h"

/* ---- C ABI 函数指针（GetProcAddress 显式解析）---- */
static UIInstance (__cdecl *fnCreateInstanceFromPlugin)(const char*, const UIInstanceConfig*);
static void       (__cdecl *fnDestroyInstance)(UIInstance);
static int        (__cdecl *fnProcessEvents)(UIInstance);
static void       (__cdecl *fnUpdate)(UIInstance, double);
static void       (__cdecl *fnClear)(UIInstance);
static void       (__cdecl *fnRender)(UIInstance);
static void       (__cdecl *fnPresent)(UIInstance);
static int        (__cdecl *fnIsQuitRequested)(UIInstance);
static int        (__cdecl *fnLoadLayout)(UIInstance, const char*);
static void       (__cdecl *fnRegisterAction)(UIInstance, const char*, UIActionCallback, void*);
static UIControlHandle (__cdecl *fnFindControl)(UIInstance, const char*);
static int        (__cdecl *fnSetPtr)(UIInstance, UIControlHandle, const char*, void*);
static UIControlHandle (__cdecl *fnGetRoot)(UIInstance);

#define RESOLVE(var, name)                                                        \
    do {                                                                          \
        *(void**)(&(var)) = (void*)GetProcAddress(core, "UICornerstone_" name);   \
        if (!var) {                                                               \
            fprintf(stderr, u8"缺少 C ABI 导出：UICornerstone_" name "\n");       \
            FreeLibrary(core);                                                    \
            return 2;                                                             \
        }                                                                         \
    } while (0)

/* 读取布局文件（相对本程序工作目录）→ LoadLayout 字符串接口。
   注：C ABI 的 LoadLayoutFromFile 走资源提供者（相对 resourceRoot），
   宿主自行读取后经 LoadLayout 提交可避免资源根耦合。 */
static int load_layout_file(UIInstance inst, const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    char* buf = (char*)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = 0;   /* NUL 终止（等价 '\0'） */
    int ok = fnLoadLayout(inst, buf);
    free(buf);
    return ok;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(65001);   /* 控制台 UTF-8（中文提示） */
    /* 工作目录 = 本程序所在目录（layout.json / assets 相对 exe 解析，双击/任意 cwd 均可用） */
    {
        char exePath[MAX_PATH] = "";
        GetModuleFileNameA(NULL, exePath, MAX_PATH);
        char* slash = strrchr(exePath, 92);   /* 92 = 反斜杠（避免转义歧义） */
        if (slash) *slash = 0;
        SetCurrentDirectoryA(exePath);
    }
    int maxFrames = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) maxFrames = atoi(argv[++i]);

    HMODULE core = LoadLibraryA("UICornerstone.dll");
    if (!core) { fprintf(stderr, u8"无法加载 UICornerstone.dll（需与本程序同目录）\n"); return 1; }
    RESOLVE(fnCreateInstanceFromPlugin, "CreateInstanceFromPlugin");
    RESOLVE(fnDestroyInstance, "DestroyInstance");
    RESOLVE(fnProcessEvents, "ProcessEvents");
    RESOLVE(fnUpdate, "Update");
    RESOLVE(fnClear, "Clear");
    RESOLVE(fnRender, "Render");
    RESOLVE(fnPresent, "Present");
    RESOLVE(fnIsQuitRequested, "IsQuitRequested");
    RESOLVE(fnLoadLayout, "LoadLayout");
    RESOLVE(fnRegisterAction, "RegisterAction");
    RESOLVE(fnFindControl, "FindControl");
    RESOLVE(fnSetPtr, "SetPtr");
    RESOLVE(fnGetRoot, "GetRoot");

    UIInstanceConfig cfg = UI_INSTANCE_CONFIG_DEFAULT;
    cfg.windowTitle  = u8"@T@";
    cfg.windowWidth  = @W@;
    cfg.windowHeight = @H@;
    cfg.windowFlags  = UICORN_WINDOW_FLAG_RESIZABLE;
    cfg.resourceRoot = "assets";

    UIInstance inst = fnCreateInstanceFromPlugin("sdl3", &cfg);
    if (!inst) { fprintf(stderr, u8"创建引擎实例失败（详见引擎日志）\n"); FreeLibrary(core); return 1; }

    /* 事件回调注册（须先于布局解析：解析器在 LoadLayout 时按名查表绑定 onClick） */
@REGS@
    if (!load_layout_file(inst, "layout.json")) {
        fprintf(stderr, u8"加载 layout.json 失败（详见引擎日志）\n");
        fnDestroyInstance(inst);
        FreeLibrary(core);
        return 1;
    }
@CTX@
    int frame = 0;
    while (!fnIsQuitRequested(inst) && (maxFrames <= 0 || frame < maxFrames)) {
        fnProcessEvents(inst);
        fnUpdate(inst, 1.0 / 60.0);
        fnClear(inst);
        fnRender(inst);
        fnPresent(inst);
        ++frame;
    }

    fnDestroyInstance(inst);
    FreeLibrary(core);
    return 0;
}
)MAIN";
    // 占位替换：@T@=窗口标题；@WH@=宽, 高；@REGS@=事件注册行
    auto replaceAll = [](std::string& text, const std::string& from, const std::string& to) {
        for (size_t p = text.find(from); p != std::string::npos; p = text.find(from, p + to.size()))
            text.replace(p, from.size(), to);
    };
    replaceAll(out, "@T@", title);
    replaceAll(out, "@W@", wbuf);
    replaceAll(out, "@H@", hbuf);
    replaceAll(out, "@REGS@", regs);
    replaceAll(out, "@CTX@", ctxBind);
    return out;
}

// F7.3：生成工程 CMakeLists.txt（C11；POST_BUILD 把 DLL/layout/assets 拷到 exe 旁）
std::string CanvasPane::buildHostCMakeText() const {
    return R"CMK(# Auto-generated by CornerstoneDesigner —— 导出应用构建脚本
cmake_minimum_required(VERSION 3.20)
project(exported_app LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_executable(app main.c events.c)
target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")

# Release = GUI 子系统（无控制台窗口）；Debug 保留控制台（日志/printf 排障）。
# /ENTRY:mainCRTStartup：GUI 子系统下仍以 main() 为入口（MSVC）。
set_target_properties(app PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Release>")
target_link_options(app PRIVATE "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>")

# 运行依赖拷到 exe 旁（引擎按 exe 工作目录解析 DLL / layout.json / assets）
if(WIN32)
    file(GLOB _EXPORT_DLLS "${CMAKE_CURRENT_SOURCE_DIR}/*.dll")
    if(_EXPORT_DLLS)
        add_custom_command(TARGET app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_EXPORT_DLLS} "$<TARGET_FILE_DIR:app>"
        )
    endif()
    add_custom_command(TARGET app POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/layout.json" "$<TARGET_FILE_DIR:app>"
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        add_custom_command(TARGET app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:app>/assets"
        )
    endif()
endif()
)CMK";
}

// F7.3/F7.4：生成工程 README（C 裸 C ABI / C++ Binding）
std::string CanvasPane::buildHostReadmeText(bool cpp) const {
    if (cpp)
        return R"RD(# 导出应用（CornerstoneDesigner 生成 —— C++ Binding 工程）

## 构建（一键脚本，推荐）
- 双击 `build_debug.bat` → 产物 `build\Debug\app.exe`（带控制台，日志/printf 可见）
- 双击 `build_release.bat` → 产物 `build\Release\app.exe`（GUI 子系统，**无控制台窗口**）

或手动：
```
cmake -S . -B build
cmake --build build --config Release
```
需要 MSVC（或可编译 C++17 / C11 的工具链）。排障请用 Debug 版（Release 无控制台输出）。

## 运行
```
build\Release\app.exe                 # 关闭窗口退出
build\Release\app.exe --frames 120    # 跑 120 帧后自动退出（冒烟/CI）
```

## 结构
- `main.cpp` — 宿主（C++ Binding：Create → LoadLayout → RegisterAction → 帧循环）
- `events.h` / `events.c` — 事件回调声明与骨架（在 events.c 中实现业务逻辑）
- `layout.json` — 引擎兼容布局（含控件扩展属性与 events 绑定）
- `event_list.json` — 事件清单（机器可读）
- `binding/` — UICornerstone C++ Binding 包（add_subdirectory 集成，纯动态加载，无需导入库）
- `include/` — 引擎头（UICornerstoneAPI.h / PropertyNames.h）
- `*.dll` — 运行时（UICornerstone.dll + UIBackend_sdl3.dll + SDL3 系）
- `assets/` — 字体等资源（文本渲染依赖；可按需裁剪）

## 说明
- 构建后 DLL/layout.json/assets 自动拷贝到 exe 同目录（工作目录按 exe 解析）；
- 布局内 `provider:<name>` 资源引用需在本目录提供对应资源（resourceProviders 块随 layout.json 保留）；
- 运行失败时引擎日志输出到控制台。
)RD";
    return R"RD(# 导出应用（CornerstoneDesigner 生成）

## 构建（一键脚本，推荐）
- 双击 `build_debug.bat` → 产物 `build\Debug\app.exe`（带控制台，日志/printf 可见）
- 双击 `build_release.bat` → 产物 `build\Release\app.exe`（GUI 子系统，**无控制台窗口**）

或手动：
```
cmake -S . -B build
cmake --build build --config Release
```
需要 MSVC（或可编译 C11 的工具链）。排障请用 Debug 版（Release 无控制台输出）。

## 运行
```
build\Release\app.exe                 # 关闭窗口退出
build\Release\app.exe --frames 120    # 跑 120 帧后自动退出（冒烟/CI）
```

## 结构
- `main.c` — 宿主（LoadLibrary 显式 C ABI：创建实例→加载布局→注册动作→帧循环）
- `events.h` / `events.c` — 事件回调声明与骨架（在 events.c 中实现业务逻辑）
- `layout.json` — 引擎兼容布局（含控件扩展属性与 events 绑定）
- `event_list.json` — 事件清单（机器可读）
- `include/UICornerstoneAPI.h` — 引擎 C ABI 头
- `*.dll` — 运行时（UICornerstone.dll + UIBackend_sdl3.dll + SDL3 系）
- `assets/` — 字体等资源（文本渲染依赖；可按需裁剪）

## 说明
- 构建后 DLL/layout.json/assets 自动拷贝到 exe 同目录（工作目录按 exe 解析）；
- 布局内 `provider:<name>` 资源引用需在本目录提供对应资源（resourceProviders 块随 layout.json 保留）；
- 运行失败时引擎日志输出到控制台。
)RD";
}

// F7.3/F7.4：生成工程一键构建脚本（build_debug.bat / build_release.bat）。
// CRLF + 纯 ASCII：cmd 以 OEM 代码页读取批处理，非 ASCII 内容可能破坏解析。
std::string CanvasPane::buildBuildScriptText(bool release) const {
    const char* cfg = release ? "Release" : "Debug";
    const char* exe = release ? "build\\Release\\app.exe" : "build\\Debug\\app.exe";
    std::string s;
    s += "@echo off\r\n";
    s += "rem ============================================================\r\n";
    s += "rem  CornerstoneDesigner - exported project build script (";
    s += cfg;
    s += ")\r\n";
    s += "rem  Double-click: configure + build; output: ";
    s += exe;
    s += "\r\n";
    s += "rem  Requires CMake + Visual Studio (MSVC) toolchain.\r\n";
    s += "rem ============================================================\r\n";
    s += "setlocal\r\n";
    s += "cd /d \"%~dp0\"\r\n";
    s += "\r\n";
    s += "cmake -S . -B build\r\n";
    s += "if errorlevel 1 goto :fail\r\n";
    s += "cmake --build build --config ";
    s += cfg;
    s += "\r\n";
    s += "if errorlevel 1 goto :fail\r\n";
    s += "\r\n";
    s += "echo.\r\n";
    s += "echo [OK] ";
    s += exe;
    s += "\r\n";
    s += "pause\r\n";
    s += "exit /b 0\r\n";
    s += "\r\n";
    s += ":fail\r\n";
    s += "echo.\r\n";
    s += "echo [FAILED] see messages above.\r\n";
    s += "pause\r\n";
    s += "exit /b 1\r\n";
    return s;
}

// F7.4：宿主 main.cpp——C++ Binding（Create → 读 layout.json 经 LoadLayout → RegisterAction
// 包装 events.c 回调 → 帧循环）；--frames N 冒烟。
std::string CanvasPane::buildMainCppText() const {
    std::string regs;
    std::vector<std::string> seen;
    for (const auto& b : collectEventBindings())
        if (std::find(seen.begin(), seen.end(), b.handler) == seen.end()) {
            seen.push_back(b.handler);
            regs += "    ui->RegisterAction(\"" + b.handler + "\", [](Control c) {\n"
                    "        " + b.handler + "(c.Handle(), nullptr);\n"
                    "    });\n";
        }
    if (regs.empty()) regs = "    /* （无事件绑定） */\n";
    const std::string title = cEscape(m_benchTitle.empty()
        ? std::string("Cornerstone Exported App") : m_benchTitle);
    char wbuf[16], hbuf[16];
    std::snprintf(wbuf, sizeof(wbuf), "%d", (int)m_designW);
    std::snprintf(hbuf, sizeof(hbuf), "%d", (int)m_designH);
    std::string ctxBind;
    for (const auto& [mid, tid] : m_contextMenuTargets) {
        if (mid.empty() || tid.empty()) continue;
        if (tid == m_benchId) {
            ctxBind += "    { Control t = ui->Root(); auto m = ui->FindControl(\"" + cEscape(mid) +
                       "\"); if (t.IsValid() && m.IsValid()) t.SetPtr(\"context-menu\", m.Handle()); }\n";
        } else {
            ctxBind += "    if (auto t = ui->FindControl(\"" + cEscape(tid) +
                       "\"); t.IsValid()) if (auto m = ui->FindControl(\"" + cEscape(mid) +
                       "\"); m.IsValid()) t.SetPtr(\"context-menu\", m.Handle());\n";
        }
    }
    std::string out = R"MAINCPP(// main.cpp — Auto-generated by CornerstoneDesigner（C++ Binding 工程）
// 宿主：C++ Binding（纯动态加载——核心 DLL + 后端插件 DLL 运行时解析，无需导入库）
// → Create → 读取 layout.json 经 LoadLayout 提交 → RegisterAction 注册 events.c 回调
// → 帧循环。
//
// 构建：cmake -S . -B build && cmake --build build --config Release
// 运行：build\Release\app.exe              （关闭窗口退出）
//       build\Release\app.exe --frames 120 （跑 120 帧后自动退出——冒烟/CI）
#include "UICornerstone.h"
#include "Control.h"
#include "Event.h"
#include "events.h"

#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

static std::string read_text_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(65001);   /* 控制台 UTF-8（中文提示） */
    /* 工作目录 = 本程序所在目录（layout.json / assets 相对 exe 解析） */
    {
        char exePath[MAX_PATH] = "";
        GetModuleFileNameA(NULL, exePath, MAX_PATH);
        char* slash = strrchr(exePath, 92);   /* 92 = 反斜杠 */
        if (slash) *slash = 0;
        SetCurrentDirectoryA(exePath);
    }
    int maxFrames = 0;
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) maxFrames = atoi(argv[++i]);

    auto ui = UICornerstone::UICornerstone::Create(
        UICornerstone::UICornerstone::Config{}
            .WithBackend("sdl3")
            .WithResourceRoot("assets")
            .WithWindow(u8"@T@", @W@, @H@)
            .WithWindowFlags(UIWindowFlags::Resizable));
    if (!ui) { std::fprintf(stderr, u8"创建引擎实例失败\n"); return 1; }

    /* 事件回调注册（须先于 LoadLayout：解析器按名查表绑定 onClick） */
@REGS@
    const std::string layout = read_text_file("layout.json");
    if (layout.empty() || !ui->LoadLayout(layout)) {
        std::fprintf(stderr, u8"加载 layout.json 失败\n");
        return 1;
    }
@CTX@
    using Clock = std::chrono::steady_clock;
    auto last = Clock::now();
    int frame = 0;
    while (!ui->IsQuitRequested() && (maxFrames <= 0 || frame < maxFrames)) {
        ui->ProcessEvents();

        auto now = Clock::now();
        double dt = std::chrono::duration<double>(now - last).count();
        last = now;
        if (dt > 0.1) dt = 0.1;

        ui->Update(dt);
        ui->Clear();
        ui->Render();
        ui->Present();
        ++frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    return 0;   /* ui 析构自动销毁实例 */
}
)MAINCPP";
    // 占位替换：@T@=窗口标题；@W@/@H@=窗口宽高；@REGS@=事件注册行
    auto replaceAll = [](std::string& text, const std::string& from, const std::string& to) {
        for (size_t p = text.find(from); p != std::string::npos; p = text.find(from, p + to.size()))
            text.replace(p, from.size(), to);
    };
    replaceAll(out, "@T@", title);
    replaceAll(out, "@W@", wbuf);
    replaceAll(out, "@H@", hbuf);
    replaceAll(out, "@REGS@", regs);
    replaceAll(out, "@CTX@", ctxBind);
    return out;
}

// F7.4：生成工程 CMakeLists.txt（C++ Binding；参照 binding/CMakeLists.example.txt）
std::string CanvasPane::buildHostCppCMakeText() const {
    return R"CMK(# Auto-generated by CornerstoneDesigner —— 导出 C++（Binding）工程构建脚本
cmake_minimum_required(VERSION 3.16)
project(exported_cpp_app LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# 发布包无核心构建树：置空跳过 binding 自带样例的构建
set(UICORNERSTONE_CORE_OUTPUT "" CACHE PATH "核心库产物目录（导出工程置空）")

# 引入 binding 包（纯动态加载静态包装库）
add_subdirectory(binding UICornerstoneBinding)

add_executable(app main.cpp events.c)
target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(app PRIVATE UICornerstoneBinding)

# Release = GUI 子系统（无控制台窗口）；Debug 保留控制台（日志/printf 排障）。
# /ENTRY:mainCRTStartup：GUI 子系统下仍以 main() 为入口（MSVC）。
set_target_properties(app PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Release>")
target_link_options(app PRIVATE "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>")

# 运行依赖拷到 exe 旁（引擎按 exe 工作目录解析 DLL / layout.json / assets）
if(WIN32)
    file(GLOB _EXPORT_DLLS "${CMAKE_CURRENT_SOURCE_DIR}/*.dll")
    if(_EXPORT_DLLS)
        add_custom_command(TARGET app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_EXPORT_DLLS} "$<TARGET_FILE_DIR:app>"
        )
    endif()
    add_custom_command(TARGET app POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/layout.json" "$<TARGET_FILE_DIR:app>"
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        add_custom_command(TARGET app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:app>/assets"
        )
    endif()
endif()
)CMK";
}

bool CanvasPane::validateEventBindings(std::string& badName) const {
    std::vector<std::string> seen;
    for (const auto& b : collectEventBindings()) {
        if (!isValidIdentifier(b.handler)) { badName = b.handler; return false; }
        if (std::find(seen.begin(), seen.end(), b.handler) != seen.end()) { badName = b.handler; return false; }
        seen.push_back(b.handler);
    }
    return true;
}

// 导出引擎兼容布局 JSON（F7.1：LayoutParser 可解析；N4 验收面）
bool CanvasPane::ExportLayout(const std::string& path) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    const nlohmann::json j = serializeLayoutJson(true);
    std::ofstream f(utf8Path(path), std::ios::binary);   // 宽字符路径
    if (!f) {
        setStatusHint(u8"导出失败：无法写入文件");
        return false;
    }
    f << j.dump(2);
    const bool ok = f.good();
    f.close();
    if (ok) {
        // F4.3 事件列表导出（与布局同目录同名基）：events.h（函数签名）+ event_list.json（机器可读）
        const auto binds = collectEventBindings();
        std::string base = path;
        const auto dot = base.find_last_of('.');
        const auto sep = base.find_last_of("/\\");
        if (dot != std::string::npos && (sep == std::string::npos || dot > sep))
            base = base.substr(0, dot);
        {   // 文本生成器与 ExportCode 共用（F4.4/F7.2）；带 UTF-8 BOM（MSVC 友好）
            std::ofstream h(utf8Path(base + "_events.h"), std::ios::binary);
            if (h) h << "\xEF\xBB\xBF" << buildEventsHeaderText();
        }
        {
            std::ofstream l(utf8Path(base + "_event_list.json"), std::ios::binary);
            if (l) l << buildEventListText();
        }
        setStatusHint(u8"已导出：" + path + u8"（含事件列表）");
        std::printf("[CanvasPane] layout exported: %s (events=%zu)\n", path.c_str(), binds.size());
    } else {
        setStatusHint(u8"导出失败：写入错误");
    }
    return ok;
}

// F4.4/F7.2 代码骨架导出：目录内四件套（layout.json + events.h + events.c + event_list.json）
bool CanvasPane::ExportCode(const std::string& dir) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    return exportProject(dir, false);   // 可编译 C 项目（裸 C ABI 宿主）
}

bool CanvasPane::ExportCodeCpp(const std::string& dir) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    return exportProject(dir, true);    // 可编译 C++ 项目（C++ Binding 宿主）
}

// F7.3：截图 PNG 写出（复用网格瓦片同款轻量 PNG 编码器——零第三方依赖）
bool CanvasPane::WriteScreenshotPng(const std::string& path, const uint8_t* px, int w, int h) {
    if (!px || w <= 0 || h <= 0) return false;
    const std::vector<unsigned char> png = buildRgbaPng(w, h, px);
    std::ofstream f(utf8Path(path), std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), (std::streamsize)png.size());
    return (bool)f;
}

// F7.3：项目报告导出（report.md + screenshot.png）
// report.md：项目概要（项目文件/画布/生成时间）+ 控件清单/分布 + 事件绑定清单 + 资源；
// screenshot.png：布局截图——优先由调用方（App）从**预览实例**捕获后传入（纯净：无设计器
// 界面/网格/选中框）；shotW/H=0 时回退设计画布 CaptureBench（含设计器视口周边，仅供自测）。
bool CanvasPane::ExportReport(const std::string& dir, int shotW, int shotH) {
    if (IsEditingComponent()) { setStatusHint(u8"组件编辑中：请先返回画布"); return false; }
    std::error_code ec;
    const auto u8dir = utf8Path(dir);
    std::filesystem::create_directories(u8dir, ec);
    if (ec) {
        setStatusHint(u8"导出失败：无法创建目录 " + dir);
        return false;
    }

    // —— 控件清单（模型树先序：根 = parentId 不在控件集合中的项——bench/页面等）——
    std::set<std::string> ids;
    for (const auto& it : m_items) ids.insert(it.model->props.id);
    struct Row { const ControlModel* m; int depth; };
    std::vector<Row> rows;
    std::function<void(const std::string&, int)> walk = [&](const std::string& pid, int depth) {
        for (const auto& it : m_items) {
            if (it.parentId != pid) continue;
            rows.push_back({ it.model.get(), depth });
            walk(it.model->props.id, depth + 1);
        }
    };
    std::vector<std::string> rootParents;
    for (const auto& it : m_items)
        if (!ids.count(it.parentId) &&
            std::find(rootParents.begin(), rootParents.end(), it.parentId) == rootParents.end())
            rootParents.push_back(it.parentId);
    for (const auto& rp : rootParents) walk(rp, 0);

    std::map<std::string, int> typeCounts;
    for (const auto& r : rows) typeCounts[r.m->props.type]++;
    const auto binds = collectEventBindings();

    // —— 截图（先于报告：报告需记录实际像素尺寸）——
    // 调用方已提供（预览实例捕获 + WriteScreenshotPng 写入）→ 直接引用；否则设计画布回退捕获
    const bool shotFromPreview = (shotW > 0 && shotH > 0);
    bool shotOk = shotFromPreview;
    if (!shotOk && m_viewport) {
        const int allocW = (int)(m_designW * m_zoom) + 8;
        const int allocH = (int)(m_designH * m_zoom) + 8;
        const size_t bytes = (size_t)allocW * allocH * 4;
        if (bytes > 0 && bytes < (size_t)64 * 1024 * 1024) {   // 上限 ~64MB（超大画布跳过截图）
            std::vector<uint8_t> px(bytes);
            if (m_viewport->CaptureBench(px.data(), &shotW, &shotH) &&
                shotW > 0 && shotH > 0 && (size_t)shotW * shotH * 4 <= bytes)
                shotOk = WriteScreenshotPng(
                    (u8dir / utf8Path("screenshot.png")).u8string(), px.data(), shotW, shotH);
        }
    }

    // —— report.md ——
    std::ostringstream md;
    md << "# 项目报告\n\n";
    md << "- 项目文件：" << (m_projectPath.empty() ? std::string(u8"（未保存）") : m_projectPath) << "\n";
    md << "- 画布尺寸：" << (int)m_designW << " × " << (int)m_designH
       << "（标题：" << m_benchTitle << "）\n";
    {
        std::time_t t = std::time(nullptr);
        std::tm tmv{};
#ifdef _WIN32
        localtime_s(&tmv, &t);
#else
        localtime_r(&t, &tmv);
#endif
        char ts[32] = {0};
        std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
        md << "- 生成时间：" << ts << "\n";
    }
    md << "- 控件总数：" << rows.size() << "\n";
    md << "- 控件分布：";
    for (const auto& tc : typeCounts) md << tc.first << "×" << tc.second << " ";
    md << "\n- 事件绑定：" << binds.size() << "\n";
    md << "\n## 控件清单\n\n| # | 控件 id | 类型 | 位置 (x, y, w, h) | 标题 |\n";
    md << "|---|---|---|---|---|\n";
    int idx = 1;
    for (const auto& r : rows) {
        const auto& p = r.m->props;
        md << "| " << idx++ << " | " << std::string((size_t)r.depth * 2, ' ') << p.id << " | "
           << p.type << " | " << (int)p.rect.x << ", " << (int)p.rect.y << ", "
           << (int)p.rect.w << ", " << (int)p.rect.h << " | "
           << p.extended.value("caption", std::string()) << " |\n";
    }
    md << "\n## 事件绑定\n\n| # | 控件 id | 菜单路径 | 事件 | handler |\n|---|---|---|---|---|\n";
    idx = 1;
    for (const auto& b : binds)
        md << "| " << idx++ << " | " << b.controlId << " | " << b.menuPath << " | "
           << b.jsonEvent << " | " << b.handler << " |\n";
    if (!m_resourceProviders.empty()) {
        md << "\n## 资源\n\n";
        for (const auto& rp : m_resourceProviders)
            md << "- " << rp.first << "：" << rp.second << "\n";
    }
    md << "\n## 布局截图\n\n";
    if (shotOk)
        md << "![布局截图](screenshot.png)\n\n（screenshot.png——" << shotW << " × " << shotH
           << " 像素"
           << (shotFromPreview ? u8"，预览实例 1:1 纯净截图" :
                (u8"，设计画布当前缩放 " + std::to_string((int)(m_zoom * 100)) + "%" +
                 ((shotW < (int)(m_designW * m_zoom) - 1) ? u8"，当前视图可见区域" : "")))
           << "）\n";
    else
        md << "（未生成——后端不支持像素回读或画布超出尺寸上限）\n";

    std::ofstream rf(u8dir / utf8Path("report.md"), std::ios::binary);
    if (!rf) {
        setStatusHint(u8"导出失败：无法写入 report.md");
        return false;
    }
    rf << md.str();
    const bool ok = (bool)rf;
    if (ok)
        setStatusHint(u8"项目报告已导出：" + dir + (shotOk ? u8"（含截图）" : u8"（无截图）"));
    else
        setStatusHint(u8"导出失败：写入不完整");
    return ok;
}

// F7.3/F7.4：完整可编译宿主工程导出（cpp=false：main.c 裸 C ABI；cpp=true：main.cpp + binding 包）
bool CanvasPane::exportProject(const std::string& dir, bool cpp) {
    std::string bad;
    if (!validateEventBindings(bad)) {
        setStatusHint(u8"导出失败：handler 非法或重名（" + bad + u8"）");
        return false;
    }
    std::error_code ec;
    const auto u8dir = utf8Path(dir);
    std::filesystem::create_directories(u8dir, ec);
    if (ec) {
        setStatusHint(u8"导出失败：无法创建目录 " + dir);
        return false;
    }
    static const std::string kBom = "\xEF\xBB\xBF";   // UTF-8 BOM（MSVC 正确识别中文注释）
    auto writeFile = [&](const char* name, const std::string& text) -> bool {
        std::ofstream f(u8dir / utf8Path(name), std::ios::binary);
        if (!f) return false;
        f << text;
        return (bool)f;
    };
    // 源码类文件带 BOM；JSON/CMake/README 不带（解析器/工具链按无 BOM UTF-8 读取）
    const bool ok = writeFile("layout.json", serializeLayoutJson(true).dump(2)) &&
                    writeFile("events.h", kBom + buildEventsHeaderText()) &&
                    writeFile("events.c", kBom + buildEventsSourceText()) &&
                    writeFile("event_list.json", buildEventListText()) &&
                    (cpp ? writeFile("main.cpp", kBom + buildMainCppText())
                         : writeFile("main.c", kBom + buildMainCText())) &&
                    writeFile("CMakeLists.txt", cpp ? buildHostCppCMakeText() : buildHostCMakeText()) &&
                    writeFile("README.md", buildHostReadmeText(cpp)) &&
                    writeFile("build_debug.bat", buildBuildScriptText(false)) &&
                    writeFile("build_release.bat", buildBuildScriptText(true));
    // 宿主工程分发件——引擎头（exe/sdk/include）+ 运行时 DLL + assets（字体）；
    // C++ 版另拷 binding 包（add_subdirectory 集成）
    std::vector<std::string> missing;
    if (!m_shareDir.empty()) {
        std::error_code ec2;
        const auto share = utf8Path(m_shareDir);
        const auto incDir = u8dir / "include";
        std::filesystem::create_directories(incDir, ec2);
        static const char* kHeaders[] = { "UICornerstoneAPI.h", "PropertyNames.h" };
        for (const char* h : kHeaders) {
            std::error_code ecH;
            std::filesystem::copy_file(share / "sdk" / "include" / h, incDir / h,
                std::filesystem::copy_options::overwrite_existing, ecH);
            if (ecH) missing.push_back(std::string("sdk/include/") + h);
        }
        if (cpp) {
            std::error_code ecB;
            std::filesystem::copy(share / "sdk" / "binding", u8dir / "binding",
                std::filesystem::copy_options::recursive |
                std::filesystem::copy_options::overwrite_existing, ecB);
            if (ecB) missing.push_back("sdk/binding/");
        }
        static const char* kDlls[] = { "UICornerstone.dll", "UIBackend_sdl3.dll",
                                       "SDL3.dll", "SDL3_ttf.dll", "SDL3_image.dll" };
        for (const char* d : kDlls) {
            std::error_code ec3;
            std::filesystem::copy_file(share / d, u8dir / d,
                std::filesystem::copy_options::overwrite_existing, ec3);
            if (ec3) missing.push_back(d);
        }
        std::error_code ec4;
        std::filesystem::copy(share / "assets", u8dir / "assets",
            std::filesystem::copy_options::recursive |
            std::filesystem::copy_options::overwrite_existing, ec4);
        if (ec4) missing.push_back("assets/");
    }
    const std::string kind = cpp ? u8"C++（Binding）" : u8"C";
    if (ok && missing.empty())
        setStatusHint(u8"已导出" + kind + u8"项目：" + dir +
                      u8"（可直接编译：CMake 构建脚本 + 运行时 DLL/assets 已随附）");
    else if (ok)
        setStatusHint(u8"已导出" + kind + u8"项目（部分分发件缺失：" +
                      std::to_string(missing.size()) + u8" 项）");
    else
        setStatusHint(u8"导出失败：写入错误");
    std::printf("[CanvasPane] %s project exported: %s (ok=%d missing=%zu)\n",
                cpp ? "cpp" : "c", dir.c_str(), ok ? 1 : 0, missing.size());
    return ok;
}

// 导入引擎布局 JSON（画布尺寸取顶层 viewport——存在时）
bool CanvasPane::ImportLayout(const std::string& path) {
    std::ifstream f(utf8Path(path), std::ios::binary);   // 宽字符路径
    if (!f) { setStatusHint(u8"导入失败：无法读取文件"); return false; }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        std::printf("[CanvasPane] import parse failed: %s\n", e.what());
        setStatusHint(u8"导入失败：JSON 解析错误");
        return false;
    }
    if (!buildFromLayoutJson(j, true)) {
        setStatusHint(u8"导入失败：controls 无效");
        return false;
    }
    resetUndo();   // F2.5：导入 = 新撤销基线
    setStatusHint(u8"已导入：" + path);
    std::printf("[CanvasPane] layout imported: %s\n", path.c_str());
    return true;
}

// 前向声明：菜单路径解析（定义在事件面板区）
static const nlohmann::json* menuItemAtPath(const nlohmann::json& menus, const std::string& path);

// auto=2 自测：放置 → 保存 → 打开 → 导出 → 导入 往返校验（dir 为临时目录）
bool CanvasPane::SelfTestIo(const std::string& dir) {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) ++pass;
        else { ++fail; std::printf("  FAIL: %s\n", what); }
        std::fflush(stdout);
    };
    std::fflush(stdout);
    NewProject();
    SetCanvasSize(1440.0f, 900.0f);
    m_collapsedGroups.insert(u8"字体及阴影");   // 本测试校验“收起组不建行”的惰性路径
    m_collapsedGroups.insert(u8"内嵌文本");
    placeControl("tBtn", 120, 80, false);
    // CR20261117002 P1-2：树模式折叠组不创建字段行（真正惰性，而非建完再收起）
    check(m_rowPool.count("emb:enum:caption-label:alignment") == 0,
          "designer: collapsed embedded group rows not created");
    check(m_rowPool.count("nud:font-size") == 0,
          "designer: collapsed font group rows not created");
    placeControl("tLabel", 320, 80, false);
    placeControl("tCheck", 1100, 120, false);
    placeControl("tList", 200, 260, false);
    placeControl("tTree", 480, 260, false);
    placeControl("tMenu", 200, 60, false);
    placeControl("tTabs", 700, 420, false);
    placeControl("tPanel", 620, 120, false);
    placeControl("tStatus", 400, 700, false);
    placeControl("tCtx", 500, 500, false);
    placeControl("tImage", 900, 120, false);
    placeControl("tAni", 900, 320, false);
    // 容器子控件（放置目标通道）
    std::string panelId;
    for (auto& it : m_items)
        if (it.model->props.type == "panel") panelId = it.model->props.id;
    m_placeTargetId = panelId;
    placeControl("tLabel", 0, 0, false);
    m_placeTargetId.clear();

    // 写入可校验属性：颜色 / 字号 / 结构化（列头全样式 + 单元格对象）
    std::string listId, childId;
    for (auto& it : m_items) {
        if (it.model->props.type == "list-view") {
            listId = it.model->props.id;
            it.model->props.extended["colors"]["background"]["normal"] = "#112233FF";
            it.model->props.extended["font-size"] = 15;
            it.model->props.extended["columns"] = nlohmann::json::array({
                { { "title", u8"列A" }, { "width", 120.0f }, { "header-color", "#FF0000FF" },
                  { "header-size", 16 }, { "header-font-name", "quando-regular" } } });
            it.model->props.extended["rows"] = nlohmann::json::array({
                { { "id", "r0" }, { "cells", nlohmann::json::array({
                    "A1", { { "text", "B1" }, { "background-color", "#00FF00FF" },
                            { "hover-background-color", "#0000FFFF" }, { "font-size", 12 } } }) } } });
        }
        if (!it.parentId.empty()) childId = it.model->props.id;
    }
    // 树 items 兄弟顺序（回归：模型嵌套反序构建曾致显示与输入相反）——附 hb#
    // （悬停背景；导出对象形态回归——用户问题 3/4）
    for (auto& it : m_items) {
        if (it.model->props.type != "tree-view") continue;
        applyTreeItemsText(*it.model, u8">A@hb#00112233\n>>A1\n>>A2\n>B");
    }
    // 状态栏段 hb#（悬停背景——导出对象形态回归）
    for (auto& it : m_items) {
        if (it.model->props.type != "status-bar") continue;
        applyStatusBarItemsText(*it.model, u8"左段@b#11223344@hb#AABBCCDD\n右段");
    }
    // 状态栏缺省底吸：全宽贴画布底，不按网格落位（避免点击后漂移）
    {
        PlacedControl* sb = nullptr;
        for (auto& it : m_items)
            if (it.model->props.type == "status-bar") { sb = &it; break; }
        check(sb && std::fabs(sb->model->props.rect.y + sb->model->props.rect.h -
                             m_designH) < 1.0f,
              "status-bar: default bottom-docked");
        check(sb && std::fabs(sb->model->props.rect.x) < 1.0f &&
                  std::fabs(sb->model->props.rect.w - m_designW) < 1.0f,
              "status-bar: default full-width");
        if (sb && sb->ctl.IsValid()) {
            const float h = sb->model->props.rect.h;
            sb->model->props.rect = SRect{ 120.0f, 120.0f, 100.0f, h };
            sb->ctl.SetRect(120.0f, 120.0f, 100.0f, h);
            snapStatusBarToDock(*sb);
            check(std::fabs(sb->model->props.rect.y + h - m_designH) < 1.0f &&
                      std::fabs(sb->model->props.rect.w - m_designW) < 1.0f,
                  "status-bar: drag re-docks bottom");
        } else {
            check(false, "status-bar: drag re-docks bottom");
        }
    }
    // 菜单结构（P0-69：层级/快捷键/分隔符 + 顺序往返；P0-72① 面板级属性：字号/字体名/阴影半径）
    for (auto& it : m_items) {
        if (it.model->props.type != "menu-bar") continue;
        applyMenusText(*it.model,
                       u8"文件@@@12@harmonyos-sans-sc-regular@r#12\n>新建@Ctrl+N\n>--\n>退出\n帮助\n>关于");
        const auto& menus = it.model->props.extended.value("menus", nlohmann::json::array());
        check(menus.size() == 2 && menus[0].contains("font") &&
              menus[0]["font"].value("size", 0) == 12 &&
              menus[0]["font"].value("name", "") == "harmonyos-sans-sc-regular" &&
              menus[0].value("shadow-radius", 0.0f) == 12.0f,
              "menus: panel attrs (font/shadow-radius)");
        const std::string rt = menusText(*it.model);
        check(rt.find("r#12") != std::string::npos &&
              rt.find("harmonyos-sans-sc-regular") != std::string::npos,
              "menus: panel attrs round-trip text");
    }
    // StatusBar 颜色（回归：背景/悬停色须随导出携带 + 引擎应用）
    for (auto& it : m_items) {
        if (it.model->props.type != "status-bar") continue;
        writeColorSlotTo(it.model->props.id, "background", "background", UIColor{255, 0, 0, 255});
        writeColorSlotTo(it.model->props.id, "background.hover", "background", UIColor{0, 255, 0, 255});
    }
    // Image provider 路径（回归：加载不得被放置默认值覆盖——曾丢失 provider:test/xxx）
    for (auto& it : m_items) {
        if (it.model->props.type != "image") continue;
        writeStringPropTo(it.model->props.id, "image", "provider:test/bombBlock.jsonc");
    }
    // TabControl：页签 + 页内放置（方案 A：页 Panel 自管 + 容器语义）
    std::string tabsId;
    for (auto& it : m_items)
        if (it.model->props.type == "tab-control") tabsId = it.model->props.id;
    try {
        if (!tabsId.empty()) {
            if (ControlModel* tm = findModel(tabsId)) applyTabsText(*tm, u8"首页\n设置");
            m_placeTargetId = tabsId;              // 放置目标=TabControl → 当前页 Panel
            placeControl("tLabel", 0, 0, false);
            m_placeTargetId.clear();
        }
    } catch (const std::exception& e) {
        std::fflush(stdout);
    }
    // 回归（用户反馈）：指定页放置 + 页 Panel 背景色（模型 + 引擎回读）
    {
        if (!tabsId.empty()) {
            ControlModel* tm = findModel(tabsId);
            const nlohmann::json tabs = tm ? tm->props.extended.value("tabs", nlohmann::json::array())
                                           : nlohmann::json::array();
            if (tabs.is_array() && tabs.size() >= 2) {
                const std::string page2 = tabs[1].value("page-id", "");
                // 1) 指定第 2 页为放置目标（模拟控件树选中页节点）→ 放置应落入该页
                selectItem(page2);
                setPlaceTarget(page2);
                placeControl("tLabel", 0, 0, false);
                std::string placedInP2 = m_selectedId;
                check(!page2.empty() && !placedInP2.empty() &&
                      placedById(placedInP2) && placedById(placedInP2)->parentId == page2,
                      "tab: place into selected page (page 2)");
                // 2) 页 Panel 背景色：模型 + 引擎句柄回读
                writeColorSlotTo(page2, "background", "background", UIColor{0x11, 0x22, 0x33, 0xFF});
                ControlModel* pm = findModel(page2);
                PlacedControl* pp = placedById(page2);
                const std::string hex = pm ? pm->props.extended.value("colors", nlohmann::json::object())
                    .value("background", nlohmann::json::object()).value("normal", std::string())
                    : std::string();
                UIColor eng{0, 0, 0, 0};
                if (pp && pp->ctl.IsValid()) eng = pp->ctl.GetColor("background");
                check(hex == "#112233FF" && eng.r == 0x11 && eng.g == 0x22 && eng.b == 0x33,
                      "tab: page panel background color (model + engine)");
                // 3) 放置即用：新 TabControl 默认两页（放置后选中项即该 TabControl）
                placeControl("tTabs", 900, 500, false);
                const std::string t2 = m_selectedId;
                const nlohmann::json tabs2 = findModel(t2)
                    ? findModel(t2)->props.extended.value("tabs", nlohmann::json::array())
                    : nlohmann::json::array();
                check(tabs2.is_array() && tabs2.size() == 2, "tab: default pages on place");
                deleteSelected();   // 清理（连带页 Panel 子树）
                // 页签文字亮色（引擎页签底深色硬编码——深字不可读，用户实测）
                {
                    ControlModel* tcm = findModel(tabsId);
                    const std::string tn = tcm
                        ? tcm->props.extended.value("colors", nlohmann::json::object())
                              .value("text", nlohmann::json::object())
                              .value("normal", std::string())
                        : std::string();
                    check(tn == "#EBEBEBFF", "tab: light text color for readability");
                }
                // 4) 树选页 → 所属 TabControl 当前页同步切换（所见即所编/所放）
                selectItem(page2);
                syncTabCurrentToPage(page2);
                PlacedControl* tp2 = placedById(tabsId);
                check(tp2 && tp2->ctl.IsValid() &&
                      tp2->ctl.GetInt(PropertyNames::kTabCurrentIndex) == 1,
                      "tab: tree-select page switches current index");
                // 5) 用户流复现：树选页 1 → 落点在该 Tab 矩形内 → 应落页 1（非引擎当前页/末页）
                {
                    const std::string page1 = tabs[0].value("page-id", "");
                    const SRect tr = findModel(tabsId)->props.rect;
                    selectItem(page1);
                    syncTabCurrentToPage(page1);
                    placeControl("tLabel", tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f, false);
                    const std::string newId = m_selectedId;   // placeControl 选中新控件
                    PlacedControl* np = placedById(newId);
                    const std::string landedParent = np ? np->parentId : "";
                    std::printf("[tab-test] page1=%s current=%d new=%s parent=%s\n",
                                page1.c_str(),
                                tp2 && tp2->ctl.IsValid()
                                    ? tp2->ctl.GetInt(PropertyNames::kTabCurrentIndex) : -99,
                                newId.c_str(), landedParent.c_str());
                    check(!page1.empty() && np && np->parentId == page1,
                          "tab: drop over tab lands in tree-selected page");
                    // 清理测试放置（保持既有夹具计数：页 1 恰 1 个 label）
                    if (placedById(newId)) {
                        selectItem(newId);
                        deleteSelected();
                    }
                }
                if (!placedInP2.empty() && placedById(placedInP2)) {
                    selectItem(placedInP2);
                    deleteSelected();
                }
                // 6) 删除含控件页（确认放行）：被删页与其控件真正移除，其余页保 id
                {
                    const std::string pFirst = tabs[0].value("page-id", "");
                    const std::string pSecond = tabs[1].value("page-id", "");
                    selectItem(pSecond);
                    setPlaceTarget(pSecond);
                    placeControl("tLabel", 0, 0, false);
                    const std::string extra = m_selectedId;
                    check(placedById(extra) && placedById(extra)->parentId == pSecond,
                          "tab: control placed into page 2 for delete test");
                    m_tabDeleteConfirmed = true;   // 放行确认门（弹窗交互另行验证）
                    applyTabsText(*findModel(tabsId), u8"首页");   // 删"设置"（含控件）
                    m_tabDeleteConfirmed = false;
                    const nlohmann::json t5 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    check(t5.is_array() && t5.size() == 1 &&
                          t5[0].value("page-id", "") == pFirst &&
                          !placedById(pSecond) && !placedById(extra),
                          "tab: delete page removes it + its controls (title-matched)");
                    applyTabsText(*findModel(tabsId), u8"首页\n设置");   // 还原两页夹具
                }
                // 7) 确认门：含控件页删除未确认时暂缓（弹窗路径；取消=状态不变）
                {
                    const nlohmann::json t6 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    const std::string pFirst2 = t6[0].value("page-id", "");
                    m_tabDeleteConfirmed = false;
                    applyTabsText(*findModel(tabsId), u8"设置");   // 删含控件的"首页"
                    const nlohmann::json t7 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    check(t7.is_array() && t7.size() == 2 && !m_pendingTabsText.empty() &&
                          t7[0].value("page-id", "") == pFirst2,
                          "tab: delete with controls deferred to confirm dialog");
                    std::printf("[tab-test] defer: size=%d pending=%d first=%s\n",
                                t7.is_array() ? (int)t7.size() : -1,
                                m_pendingTabsText.empty() ? 0 : 1, pFirst2.c_str());
                    if (m_tabDeleteDlg.IsValid()) m_tabDeleteDlg.SetBool(PropertyNames::kVisible, 0);
                    m_pendingTabsId.clear();       // 模拟取消（状态不变）
                    m_pendingTabsText.clear();
                    rebuildDynamicRows();
                }
                // 8) 页序调整（P0-91③ TabMovePage）：模型序 + 引擎序同步
                {
                    const nlohmann::json t8 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    const std::string pa = t8[0].value("page-id", "");
                    const std::string pb = t8[1].value("page-id", "");
                    check(moveTabPage(tabsId, 0, 1), "tab: moveTabPage ok (engine TabMovePage)");
                    const nlohmann::json t9 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    const bool modelOk = t9.is_array() && t9.size() == 2 &&
                        t9[0].value("page-id", "") == pb && t9[1].value("page-id", "") == pa;
                    selectItem(pa);
                    syncTabCurrentToPage(pa);
                    PlacedControl* tp4 = placedById(tabsId);
                    const bool engOk = tp4 && tp4->ctl.IsValid() &&
                        tp4->ctl.GetInt(PropertyNames::kTabCurrentIndex) == 1;
                    check(modelOk && engOk, "tab: page reorder syncs model + engine order");
                    moveTabPage(tabsId, 1, 0);   // 还原（首页在前）
                }
                // 9) 池往返回归（P0-91④ 引擎修复）：Remove→Add→SetPage 合法序不再崩溃
                {
                    PlacedControl* tp5 = placedById(tabsId);
                    const nlohmann::json t10 = findModel(tabsId)->props.extended.value(
                        "tabs", nlohmann::json::array());
                    const std::string pB = t10.is_array() && t10.size() > 1
                        ? t10[1].value("page-id", "") : "";
                    PlacedControl* pgB = pB.empty() ? nullptr : placedById(pB);
                    bool ok = tp5 && tp5->ctl.IsValid() && pgB && pgB->ctl.IsValid();
                    if (ok) {
                        m_viewport->TabRemovePage(tp5->ctl, 1);
                        m_viewport->TabAddPage(tp5->ctl, u8"设置");
                        m_viewport->TabSetPage(tp5->ctl, 1, pgB->ctl);
                        ok = pgB->ctl.IsValid();
                    }
                    check(ok, "tab: pool roundtrip (remove+add+setpage) safe");
                }
                // 10) 页签配色（P0-90）：写入 + 模型/引擎读回
                {
                    writeTabColorTo(tabsId, PropertyNames::kTabBackground,
                                    UIColor{0x11, 0x22, 0x33, 0xFF});
                    ControlModel* tm10 = findModel(tabsId);
                    PlacedControl* tp10 = placedById(tabsId);
                    const std::string hx = tm10 ? tm10->props.extended.value(
                        PropertyNames::kTabBackground, std::string()) : "";
                    UIColor engc{0, 0, 0, 0};
                    if (tp10 && tp10->ctl.IsValid())
                        engc = tp10->ctl.GetColor(PropertyNames::kTabBackground);
                    check(hx == "#112233FF" && engc.r == 0x11 && engc.g == 0x22 && engc.b == 0x33,
                          "tab: strip color write (model + engine)");
                    // 保留特征色用于 save/open/导出 往返断言（P0-92）
                    writeTabColorTo(tabsId, PropertyNames::kTabBackground,
                                    UIColor{0x44, 0x55, 0x66, 0xFF});
                    // P0-94：模型置可重排（复刻用户勾选"可重排"——预览/导出应携带）
                    findModel(tabsId)->props.extended[PropertyNames::kReorderable] = true;
                }
                // 11a) P0-94 拖拽属性探针（引擎通道；Phase 1 只读验证 + 设计态约束）
                {
                    PlacedControl* tp12 = placedById(tabsId);
                    if (tp12 && tp12->ctl.IsValid()) {
                        tp12->ctl.SetBool(PropertyNames::kDraggable, 1);
                        const bool d1 = tp12->ctl.GetBool(PropertyNames::kDraggable);
                        tp12->ctl.SetFloat(PropertyNames::kDragThreshold, 6.0f);
                        const float th = tp12->ctl.GetFloat(PropertyNames::kDragThreshold);
                        const bool act = tp12->ctl.GetBool(PropertyNames::kDragActive);
                        tp12->ctl.SetBool(PropertyNames::kDraggable, 0);
                        check(d1 && th >= 5.9f && th <= 6.1f && !act,
                              "drag: properties roundtrip (draggable/threshold/active)");
                    }
                }
                // 11) UI 流模拟（注入鼠标源 + tickInput 驱动）：点击项/空白/拖动排序
                {
                    PlacedControl* tabPc = placedById(tabsId);
                    if (tabPc && tabPc->ctl.IsValid()) {
                        auto savedMouse = m_mouseSource;
                        struct FakeMouse { bool down = false; float wx = 0, wy = 0; };
                        FakeMouse fm;
                        m_mouseSource = [&fm](float& x, float& y) { x = fm.wx; y = fm.wy; return fm.down; };
                        auto toScreen = [this](float cx2, float cy2) {
                            float sx = 0, sy = 0;
                            CanvasToScreen(cx2, cy2, sx, sy);
                            return std::pair<float, float>{ sx, sy };
                        };
                        float tx0 = 0, ty0 = 0;
                        globalOriginOf(*tabPc, tx0, ty0);
                        UIRect r0{}, r1{};
                        check(m_viewport->TabGetItemRect(tabPc->ctl, 0, r0) &&
                              m_viewport->TabGetItemRect(tabPc->ctl, 1, r1),
                              "ui-sim: TabGetItemRect readable");
                        // 页签带命中回归：item0 中心 hitTest 应解析为 Tab（页模型 rect 曾
                        // 覆盖页签带 → 命中页而非 Tab，Tab 点击逻辑被绕过）
                        {
                            std::string hitChk;
                            const bool hitOk = hitTest(tx0 + r0.x + r0.w * 0.5f,
                                                       ty0 + r0.y + r0.h * 0.5f, hitChk);
                            std::printf("[ui-sim] strip-hit: %s (want %s)\n",
                                        hitChk.c_str(), tabsId.c_str());
                            check(hitOk && hitChk == tabsId,
                                  "ui-sim: strip hit resolves to tab (not page)");
                        }
                        // ① 点击页签项 0 → 选中页 0
                        {
                            const auto s = toScreen(tx0 + r0.x + r0.w * 0.5f,
                                                    ty0 + r0.y + r0.h * 0.5f);
                            fm.wx = s.first; fm.wy = s.second; fm.down = false; tickInput();
                            fm.down = true; tickInput();
                            const nlohmann::json tj = findModel(tabsId)->props.extended.value(
                                "tabs", nlohmann::json::array());
                            const std::string want = tj.is_array() && !tj.empty()
                                ? tj[0].value("page-id", "") : "";
                            check(!want.empty() && m_selectedId == want,
                                  "ui-sim: click tab item selects its page");
                            fm.down = false; tickInput();
                        }
                        // ② 点击空白页签（末项右侧 +10）→ 选中整个 Tab
                        {
                            const auto s = toScreen(tx0 + r1.x + r1.w + 10.0f,
                                                    ty0 + r0.y + r0.h * 0.5f);
                            fm.wx = s.first; fm.wy = s.second; fm.down = false; tickInput();
                            fm.down = true; tickInput();
                            check(m_selectedId == tabsId,
                                  "ui-sim: click blank strip selects tab");
                            fm.down = false; tickInput();
                        }
                        // ③ 拖动页签项 0 → 项 1（排序）：按下 → 移动到项 1 → 释放
                        {
                            const auto s0 = toScreen(tx0 + r0.x + r0.w * 0.5f,
                                                     ty0 + r0.y + r0.h * 0.5f);
                            const auto s1 = toScreen(tx0 + r1.x + r1.w * 0.5f,
                                                     ty0 + r1.y + r1.h * 0.5f);
                            const nlohmann::json before = findModel(tabsId)->props.extended.value(
                                "tabs", nlohmann::json::array());
                            const std::string p0 = before[0].value("page-id", "");
                            const std::string p1 = before[1].value("page-id", "");
                            fm.wx = s0.first; fm.wy = s0.second; fm.down = false; tickInput();
                            fm.down = true; tickInput();
                            check(m_tabDragGhost.IsValid(),
                                  "ui-sim: drag ghost created on press (visible feedback)");
                            fm.wx = s1.first; fm.wy = s1.second; tickInput();
                            fm.down = false; tickInput();
                            check(!m_tabDragGhost.IsValid(),
                                  "ui-sim: drag ghost destroyed on release");
                            const nlohmann::json after = findModel(tabsId)->props.extended.value(
                                "tabs", nlohmann::json::array());
                            check(after.is_array() && after.size() == 2 &&
                                  after[0].value("page-id", "") == p1 &&
                                  after[1].value("page-id", "") == p0,
                                  "ui-sim: drag tab item reorders pages");
                        }
                        // ④ 用户流复现：放置全新 Tab → 点击其页签项 0 → 画布选中该页且
                        //    控件树同步（selected-id 读回——用户实测"两次才同步"）
                        {
                            placeControl("tTabs", 950, 520, false);
                            const std::string t2 = m_selectedId;   // placeControl 选中该 Tab
                            PlacedControl* tp2b = placedById(t2);
                            check(tp2b && tp2b->ctl.IsValid(), "ui-sim: fresh tab placed");
                            if (tp2b && tp2b->ctl.IsValid()) {
                                float fx = 0, fy = 0;
                                globalOriginOf(*tp2b, fx, fy);
                                UIRect fr{};
                                m_viewport->TabGetItemRect(tp2b->ctl, 0, fr);
                                {
                                    std::string hprobe;
                                    const bool hok = hitTest(fx + fr.x + fr.w * 0.5f,
                                                             fy + fr.y + fr.h * 0.5f, hprobe);
                                    std::printf("[ui-sim] fresh-tab strip hit: %s (want %s)\n",
                                                hprobe.c_str(), t2.c_str());
                                    (void)hok;
                                }
                                const auto fs = toScreen(fx + fr.x + fr.w * 0.5f,
                                                         fy + fr.y + fr.h * 0.5f);
                                fm.wx = fs.first; fm.wy = fs.second; fm.down = false; tickInput();
                                fm.down = true; tickInput();
                                const nlohmann::json tj2 = findModel(t2)->props.extended.value(
                                    "tabs", nlohmann::json::array());
                                const std::string want2 = tj2.is_array() && !tj2.empty()
                                    ? tj2[0].value("page-id", "") : "";
                                fm.down = false; tickInput();
                                const std::string treeSel =
                                    m_ui->TreeViewGetSelectedId(m_canvasTree);
                                std::printf("[ui-sim] fresh-click: sel=%s want=%s tree=%s\n",
                                            m_selectedId.c_str(), want2.c_str(), treeSel.c_str());
                                check(!want2.empty() && m_selectedId == want2,
                                      "ui-sim: fresh tab click selects its page");
                                check(treeSel == want2,
                                      "ui-sim: fresh tab click syncs tree selection");
                            }
                            selectItem(t2);
                            deleteSelected();   // 清理
                        }
                        // ⑤ 手柄让区重叠复现：先选中 Tab（激活手柄）→ 点页签项上缘
                        //   （2px，落在 resize 区）→ 仍应选中该项的页
                        {
                            PlacedControl* tabPc3 = placedById(tabsId);
                            if (tabPc3 && tabPc3->ctl.IsValid()) {
                                selectItem(tabsId);
                                float gx3 = 0, gy3 = 0;
                                globalOriginOf(*tabPc3, gx3, gy3);
                                UIRect rr{};
                                m_viewport->TabGetItemRect(tabPc3->ctl, 0, rr);
                                const auto s3 = toScreen(gx3 + rr.x + rr.w * 0.5f,
                                                         gy3 + rr.y + 2.0f);   // 上缘 2px
                                fm.wx = s3.first; fm.wy = s3.second; fm.down = false; tickInput();
                                fm.down = true; tickInput();
                                const nlohmann::json tj3 = findModel(tabsId)->props.extended.value(
                                    "tabs", nlohmann::json::array());
                                const std::string w3 = tj3.is_array() && !tj3.empty()
                                    ? tj3[0].value("page-id", "") : "";
                                fm.down = false; tickInput();
                                check(!w3.empty() && m_selectedId == w3,
                                      "ui-sim: item top-edge click (handle zone) selects page");
                            }
                        }
                        // ⑥ 工具拖放（画布侧）：候选 + 画布内释放 → 放置（用户报障回归）
                        {
                            const size_t nBefore = m_items.size();
                            m_pendingPlaceTool = "tBtn";
                            const auto ds = toScreen(100.0f, 600.0f);   // 画布空白区（避开页签项）
                            fm.wx = ds.first; fm.wy = ds.second; fm.down = true; tickInput();
                            fm.down = false; tickInput();   // 画布内释放 → placeControl
                            const bool ok6 = m_items.size() == nBefore + 1 &&
                                             m_pendingPlaceTool.empty();
                            std::printf("[ui-sim] toolbox drop: placed=%d\n", ok6 ? 1 : 0);
                            check(ok6, "ui-sim: toolbox pending tool drops to canvas");
                            if (m_items.size() == nBefore + 1) {
                                selectItem(m_items.back().model->props.id);
                                deleteSelected();
                            }
                        }
                        m_mouseSource = savedMouse;
                        // 还原顺序（拖动测试若已换位——按"首页"标题复位）
                        {
                            const nlohmann::json after = findModel(tabsId)->props.extended.value(
                                "tabs", nlohmann::json::array());
                            int idxHome = -1;
                            if (after.is_array())
                                for (int i2 = 0; i2 < (int)after.size(); ++i2)
                                    if (after[(size_t)i2].value("title", "") == u8"首页")
                                        idxHome = i2;
                            if (idxHome == 1) moveTabPage(tabsId, 1, 0);
                        }
                    }
                }
                m_placeTargetId.clear();
            }
        }
    }
    // 菜单事件：绑定/更新/唯一性/separator 原始下标/收集路径/撤销
    {
        std::string mid;
        for (auto& it : m_items)
            if (it.model->props.type == "menu-bar") mid = it.model->props.id;
        check(!mid.empty(), "menu-events: menu-bar found");
        selectItem(mid);
        check(addOrUpdateMenuEventBinding("menu:0/0", "onMenuNewTest"),
              "menu-events: bind first item");
        check(menuItemHandlerAt("menu:0/0") == "onMenuNewTest",
              "menu-events: handler stored");
        check(addOrUpdateMenuEventBinding("menu:0/0", "onMenuNewTest2"),
              "menu-events: update same item (old excluded)");
        check(menuItemHandlerAt("menu:0/0") == "onMenuNewTest2",
              "menu-events: handler updated");
        check(!addOrUpdateMenuEventBinding("menu:0/2", "onMenuNewTest2"),
              "menu-events: duplicate handler across items rejected");
        check(addOrUpdateMenuEventBinding("menu:0/2", "onMenuExitTest"),
              "menu-events: bind separator-adjacent item (raw index)");
        check(menuItemHandlerAt("menu:0/2") == "onMenuExitTest",
              "menu-events: raw separator index preserved");
        bool foundPath = false;
        for (const auto& b : collectEventBindings())
            if (b.controlId == mid && b.menuPath.find("文件") != std::string::npos &&
                b.handler == "onMenuExitTest") foundPath = true;
        check(foundPath, "menu-events: collect EventBinding menuPath");
        // 菜单文本同结构重建：按路径保留 events（B1/B5）
        applyMenusText(*findModel(mid),
                       u8"文件@@@12@harmonyos-sans-sc-regular@r#12\n>新建@Ctrl+N\n>--\n>退出\n帮助\n>关于");
        check(menuItemHandlerAt("menu:0/0") == "onMenuNewTest2",
              "menu-events: text rebuild preserves path event");
        check(buildEventListText().find("\"menuPath\"") != std::string::npos,
              "menu-events: event_list includes menuPath");
        check(removeMenuEventBinding("menu:0/2"), "menu-events: remove binding");
        check(menuItemHandlerAt("menu:0/2").empty(), "menu-events: handler removed");
        check(Undo(), "menu-events: remove undoable");
        selectItem(mid);   // 撤销重建画布会清空选中，测试重新选中菜单栏
        check(menuItemHandlerAt("menu:0/2") == "onMenuExitTest",
              "menu-events: remove undo restores");
        // 事件页签菜单树：懒建/节点选择/正常模式恢复
        SetEventPanelVisible(true);
        selectItem(mid);
        check(m_evMenuTree.IsValid(), "menu-events: event tree created");
        check(m_ui->TreeViewSelectNode(m_evMenuTree, "menu:0/0"),
              "menu-events: tree item selectable");
        check(m_evCode.IsValid() && m_evCode.GetBool(PropertyNames::kVisible) &&
                  m_evCode.GetBool(PropertyNames::kEnabled),
              "menu-events: code button visible for bound item");
        check(m_evDel.IsValid() && m_evDel.GetBool(PropertyNames::kVisible) &&
                  m_evDel.GetBool(PropertyNames::kEnabled),
              "menu-events: delete button visible for bound item");
        check(m_evType.IsValid() && m_evType.GetInt(PropertyNames::kSelectedIndex) == 0,
              "menu-events: onClick shown in event type row");
        if (m_evHandler.IsValid() && m_evMenuTree.IsValid() && m_evAdd.IsValid()) {
            const UIRect hr = m_evHandler.GetRect();
            const UIRect tr = m_evMenuTree.GetRect();
            Control actions = m_ui->FindControl("ev_actions");
            const UIRect br = actions.IsValid() ? actions.GetRect() : UIRect{0, 0, 0, 0};
            check(tr.y >= hr.y + hr.h - 1.0f && br.y >= tr.y + tr.h - 1.0f,
                  "menu-events: tree between handler and buttons (no overlap)");
        }
        SetEventPanelVisible(false);
        selectItem("");
    }
    // StatusBar / ContextMenu item 事件：模型、路径、收集（设计器侧）
    {
        std::string sbId, ctxId;
        for (auto& it : m_items) {
            if (it.model->props.type == "status-bar") sbId = it.model->props.id;
            if (it.model->props.type == "context-menu") ctxId = it.model->props.id;
        }
        if (!sbId.empty()) {
            selectItem(sbId);
            ControlModel* sm = findModel(sbId);
            auto& items = sm->props.extended["items"];
            if (items.is_array() && !items.empty()) {
                const nlohmann::json old = items;
                items[0]["events"]["onClick"] = "onStatusItemTest";
                syncStatusBarItems(*sm, old);
                check(flatItemHandlerAt("status:0") == "onStatusItemTest",
                      "statusbar: item onClick stored");
                bool found = false;
                for (const auto& b : collectEventBindings())
                    if (b.controlId == sbId && b.handler == "onStatusItemTest" &&
                        b.menuPath.find("状态栏") != std::string::npos) found = true;
                check(found, "statusbar: EventBinding collected");
            }
            selectItem("");
        }
        if (!ctxId.empty()) {
            selectItem(ctxId);
            ControlModel* cm = findModel(ctxId);
            PlacedControl* ctxPc0 = placedById(ctxId);
            check(cm && ctxPc0 && ctxPc0->ctl.IsValid() &&
                      std::fabs(ctxPc0->ctl.GetRect().x - cm->props.rect.x) < 0.01f &&
                      std::fabs(ctxPc0->ctl.GetRect().y - cm->props.rect.y) < 0.01f,
                  "context-menu: initial position is absolute, not centered");
            applyContextMenuItemsText(*cm, u8"复制@Ctrl+C\n--\n删除");
            auto& items = cm->props.extended["items"];
            check(items.is_array() && items.size() == 3, "context-menu: items parsed");
            if (items.is_array() && items.size() >= 3) {
                const nlohmann::json old = items;
                items[0]["events"]["onClick"] = "onCtxCopyTest";
                syncContextMenuItems(*cm, old);
                check(flatItemHandlerAt("ctx:0") == "onCtxCopyTest",
                      "context-menu: item onClick stored");
                bool okCtl = false;
                for (auto& it : m_items)
                    if (it.model->props.id == ctxId && it.ctl.IsValid()) okCtl = true;
                check(okCtl, "context-menu: rebuilt control valid");
            }
            check(cm->props.rect.w > 0.0f && cm->props.rect.h > 0.0f,
                  "context-menu: auto-sized to menu panel");
            const float ctxW = cm->props.rect.w;
            selectItem("");
            check(std::fabs(cm->props.rect.w - ctxW) < 0.01f,
                  "context-menu: width stable after clear");
            selectItem(ctxId);
            check(std::fabs(cm->props.rect.w - ctxW) < 0.01f,
                  "context-menu: width stable after reselect");
            // 模拟移动后取消/重新选择：模型与引擎位置都应保持
            const float movedX = cm->props.rect.x + 37.0f;
            const float movedY = cm->props.rect.y + 23.0f;
            cm->props.rect.x = movedX;
            cm->props.rect.y = movedY;
            if (PlacedControl* cp = placedById(ctxId); cp && cp->ctl.IsValid())
                cp->ctl.SetRect(movedX, movedY, cm->props.rect.w, cm->props.rect.h);
            selectItem("");
            selectItem(ctxId);
            PlacedControl* movedPc = placedById(ctxId);
            check(std::fabs(cm->props.rect.x - movedX) < 0.01f &&
                      std::fabs(cm->props.rect.y - movedY) < 0.01f &&
                      movedPc && movedPc->ctl.IsValid() &&
                      std::fabs(movedPc->ctl.GetRect().x - movedX) < 0.01f &&
                      std::fabs(movedPc->ctl.GetRect().y - movedY) < 0.01f,
                  "context-menu: moved position persists after reselect");
            // items 重建时模型可能尚未回写：重建前必须从引擎当前位置同步
            if (movedPc && movedPc->ctl.IsValid()) {
                const UIRect eng = movedPc->ctl.GetRect();
                cm->props.rect.x = eng.x - 37.0f;   // 模拟拖动后的旧模型位置
                cm->props.rect.y = eng.y - 23.0f;
                syncContextMenuItems(*cm, nlohmann::json::array());
                PlacedControl* rebuilt = placedById(ctxId);
                check(rebuilt && rebuilt->ctl.IsValid() &&
                          std::fabs(cm->props.rect.x - eng.x) < 0.01f &&
                          std::fabs(cm->props.rect.y - eng.y) < 0.01f &&
                          std::fabs(rebuilt->ctl.GetRect().x - eng.x) < 0.01f &&
                          std::fabs(rebuilt->ctl.GetRect().y - eng.y) < 0.01f,
                      "context-menu: rebuild preserves moved position");
            }
            selectItem("");
        }
        // 事件页 item 树（StatusBar/ContextMenu）
        SetEventPanelVisible(true);
        if (!sbId.empty()) {
            selectItem(sbId);
            check(m_evMenuTree.IsValid() && m_ui->TreeViewSelectNode(m_evMenuTree, "status:0"),
                  "statusbar: event tree item selectable");
        }
        if (!ctxId.empty()) {
            selectItem(ctxId);
            check(m_evMenuTree.IsValid() && m_ui->TreeViewSelectNode(m_evMenuTree, "ctx:0"),
                  "context-menu: event tree item selectable");
        }
        SetEventPanelVisible(false);
        selectItem("");
    }
    // CR20261112001 动态行：box-shadow 必须可用；Label 的 text-shadow-blur 必须可见。
    {
        std::string labelId;
        for (const auto& it : m_items)
            if (it.model->props.type == "label" && it.parentId.empty()) {
                labelId = it.model->props.id;
                break;
            }
        if (!labelId.empty()) {
            const auto savedGroups = m_collapsedGroups;
            m_collapsedGroups.erase(u8"常规");
            m_collapsedGroups.erase(u8"字体及阴影");
            m_collapsedGroups.erase(u8"轮廓阴影");
            m_collapsedGroups.erase(u8"轮廓阴影 · hover");
            m_collapsedGroups.erase(u8"轮廓阴影 · pressed");
            m_collapsedGroups.erase(u8"轮廓阴影 · disabled");
            selectItem(labelId);
            bool hasBoxColor = false, hasBoxX = false, hasBoxY = false;
            bool hasBoxBlur = false, hasBoxSpread = false, hasBlur = false;
            bool hasHoverColor = false, hasHoverX = false, hasHoverY = false;
            bool hasHoverBlur = false, hasHoverSpread = false;
            bool hasPressedColor = false, hasDisabledColor = false;
            for (const auto& row : m_dynamicRows) {
                if (!row.IsValid()) continue;
                const std::string cap = row.GetString(PropertyNames::kCaption);
                if (cap.find("box-shadow.color") != std::string::npos) hasBoxColor = true;
                if (cap.find("box-shadow.offset-x") != std::string::npos) hasBoxX = true;
                if (cap.find("box-shadow.offset-y") != std::string::npos) hasBoxY = true;
                if (cap.find("box-shadow.blur") != std::string::npos) hasBoxBlur = true;
                if (cap.find("box-shadow.spread") != std::string::npos) hasBoxSpread = true;
                if (cap.find("text-shadow.blur") != std::string::npos) hasBlur = true;
                if (cap.find("box-shadow.hover.color") != std::string::npos) hasHoverColor = true;
                if (cap.find("box-shadow.hover.offset-x") != std::string::npos) hasHoverX = true;
                if (cap.find("box-shadow.hover.offset-y") != std::string::npos) hasHoverY = true;
                if (cap.find("box-shadow.hover.blur") != std::string::npos) hasHoverBlur = true;
                if (cap.find("box-shadow.hover.spread") != std::string::npos) hasHoverSpread = true;
                if (cap.find("box-shadow.pressed.color") != std::string::npos) hasPressedColor = true;
                if (cap.find("box-shadow.disabled.color") != std::string::npos) hasDisabledColor = true;
            }
            check(hasBoxColor && hasBoxX && hasBoxY && hasBoxBlur && hasBoxSpread,
                  "designer: box-shadow field rows");
            check(hasHoverColor && hasHoverX && hasHoverY && hasHoverBlur && hasHoverSpread &&
                      hasPressedColor && hasDisabledColor,
                  "designer: box-shadow state rows");
            check(hasBlur, "designer: text-shadow.blur dynamic row");

            // text-shadow.blur 行写回：先关闭文字阴影并置透明色，再通过行控件改值，
            // 验证设计器会自动启用阴影/补默认色，而不是让用户以为 blur 无效。
            if (ControlModel* lm = findModel(labelId)) {
                PlacedControl* lp = placedById(labelId);
                lm->props.extended["shadow"] = false;
                if (!lm->props.extended.contains("colors") ||
                    !lm->props.extended["colors"].is_object())
                    lm->props.extended["colors"] = nlohmann::json::object();
                auto& cg = lm->props.extended["colors"];
                if (!cg.contains("text-shadow") || !cg["text-shadow"].is_object())
                    cg["text-shadow"] = nlohmann::json::object();
                cg["text-shadow"]["normal"] = "#00000000";
                if (lp && lp->ctl.IsValid()) applyModelToEngine(*lp);
                auto rowIt = m_rowPool.find("nud:text-shadow-blur");
                if (rowIt != m_rowPool.end() && rowIt->second.IsValid()) {
                    rowIt->second.SetFloat(PropertyNames::kValue, 24.0f);
                    if (lp && lp->ctl.IsValid()) {
                        check(lp->ctl.GetBool(PropertyNames::kShadow) &&
                                  lp->ctl.GetColor(PropertyNames::kTextShadow).a > 0 &&
                                  std::fabs(lp->ctl.GetFloat(PropertyNames::kTextShadowBlur) - 24.0f) < 0.01f,
                              "designer: text-shadow.blur auto-enables visible shadow");
                    }
                } else {
                    check(false, "designer: text-shadow.blur row pool");
                }
            }

            // CR20261116002：模型状态回放 → 引擎状态键（保存/打开前置）
            if (ControlModel* lm = findModel(labelId)) {
                auto& ex = lm->props.extended;
                if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object())
                    ex["box-shadow"] = nlohmann::json::object();
                if (!ex["box-shadow"].contains("hover") || !ex["box-shadow"]["hover"].is_object())
                    ex["box-shadow"]["hover"] = nlohmann::json::object();
                ex["box-shadow"]["hover"]["color"] = "#00000088";
                ex["box-shadow"]["hover"]["blur"] = 18;
                if (PlacedControl* lp = placedById(labelId); lp && lp->ctl.IsValid()) {
                    applyModelToEngine(*lp);
                    check(lp->ctl.GetColor("box-shadow-color.hover").a == 0x88,
                          "designer: box-shadow hover color applied");
                    check(std::fabs(lp->ctl.GetFloat("box-shadow-radius.hover") - 18.0f) < 0.01f,
                          "designer: box-shadow hover blur applied");
                }
            }
            m_collapsedGroups = savedGroups;
            selectItem("");
        } else {
            check(false, "designer: label for shadow rows");
        }
    }
    // Shape 图形类型：schema enum 必须生成下拉行并可切换
    {
        std::string shapeId;
        for (const auto& it : m_items)
            if (it.model->props.type == "shape") { shapeId = it.model->props.id; break; }
        if (shapeId.empty()) {
            placeControl("tShape", 900.0f, 500.0f, false);
            for (const auto& it : m_items)
                if (it.model->props.type == "shape") { shapeId = it.model->props.id; break; }
        }
        const auto savedGroups = m_collapsedGroups;
        m_collapsedGroups.erase(u8"常规");
        m_collapsedGroups.erase(u8"多图元");
        selectItem("");
        m_rowsBuiltSig.clear();   // 强制按展开后的组重建（placeControl 可能已选中过 Shape）
        selectItem(shapeId);
        auto enumIt = m_rowPool.find("enum:shape");
        if (!shapeId.empty() && enumIt != m_rowPool.end() && enumIt->second.IsValid()) {
            ControlModel* sm = findModel(shapeId);
            PlacedControl* sp = placedById(shapeId);
            auto rowGen = [&](const std::string& k) { return m_rowPoolUsed.count(k) != 0; };
            auto shapeKindIs = [&](const char* kind) {
                return sm && sm->props.extended.value("shape", "") == kind &&
                       sp && sp->ctl.IsValid() && sp->ctl.GetEnum(PropertyNames::kShape) == kind;
            };

            // round-rect：填充/描边/线宽/半径行生成；环宽/points 不适用 → 不生成
            enumIt->second.SetInt(PropertyNames::kSelectedIndex, 2);   // round-rect
            processPendingPropRowsRebuild();
            check(shapeKindIs("round-rect"), "designer: Shape type enum row applies");
            // CR20261117002：普通控件属性行已迁移到 TreeView（组节点、旧滚动条隐藏）
            {
                check(m_propTree.IsValid() && m_propTree.GetBool(PropertyNames::kVisible),
                      "designer: property TreeView visible");
                float gx = 0, gy = 0, gw = 0, gh = 0;
                check(m_ui->TreeViewGetNodeRect(m_propTree, u8"pg:常规", gx, gy, gw, gh),
                      "designer: property TreeView group node");
                check(m_dynScroll.IsValid() && !m_dynScroll.GetBool(PropertyNames::kVisible),
                      "designer: property flat scrollbar hidden in tree mode");
                check(propTreeLabelWidth(180.0f) < 190.0f &&
                          propTreeLabelWidth(180.0f) >= 90.0f,
                      "designer: property tree label width adapts");
                check(propTreeLabelWidth(600.0f) == 190.0f,
                      "designer: property tree label width caps");
                check(propTreeLabelWidth(600.0f, 220.0f) == 220.0f &&
                          propTreeLabelWidth(600.0f, 500.0f) == 300.0f &&
                          propTreeLabelWidth(180.0f, 300.0f) == 90.0f,
                      "designer: property tree label width fits long names");
                // 折叠/展开 → 惰性行集：收起不建组内行，展开延迟重建
                check(rowGen("nud:radius"), "designer: tree expanded group rows built");
                const int treeSeqBefore = m_propTreeIdSeq;
                m_ui->TreeViewCollapseNode(m_propTree, u8"pg:常规");
                processPendingPropRowsRebuild();
                check(!rowGen("nud:radius"), "designer: tree collapse drops group rows");
                check(m_propTreeIdSeq > treeSeqBefore,
                      "designer: tree collapse updates subtree incrementally");
                float cgx = 0, cgy = 0, cgw = 0, cgh = 0;
                check(m_ui->TreeViewGetNodeRect(m_propTree, u8"pg:常规", cgx, cgy, cgw, cgh),
                      "designer: collapsed group node retained");
                m_ui->TreeViewExpandNode(m_propTree, u8"pg:常规");
                processPendingPropRowsRebuild();
                check(rowGen("nud:radius"), "designer: tree expand rebuilds group rows");
            }
            // CR20261117001：clip 行（schema 自动生成）→ 引擎/模型（行回调为通用布尔行）
            check(rowGen("chk:clip"), "designer: Shape clip row");
            {
                auto clipChecked = [&]() -> int {
                    auto it = m_rowPool.find("chk:clip");
                    if (it == m_rowPool.end() || !it->second.IsValid()) return -1;
                    return it->second.GetBool(PropertyNames::kChecked) ? 1 : 0;
                };
                check(clipChecked() == 1, "designer: Shape clip row default true");
                if (sp && sp->ctl.IsValid()) sp->ctl.SetBool(PropertyNames::kClipShape, false);
                if (sm) sm->props.extended["clip"] = false;
                m_rowsBuiltSig.clear();
                rebuildDynamicRows();
                check(clipChecked() == 0, "designer: Shape clip row reflects false");
                if (sp && sp->ctl.IsValid()) sp->ctl.SetBool(PropertyNames::kClipShape, true);
                if (sm) sm->props.extended["clip"] = true;
                m_rowsBuiltSig.clear();
                rebuildDynamicRows();
                check(clipChecked() == 1, "designer: Shape clip row reflects true");
            }
            auto setShapeFloat = [&](const char* key, float value, const char* label) {
                auto row = m_rowPool.find(std::string("nud:") + key);
                if (row == m_rowPool.end() || !row->second.IsValid()) {
                    check(false, label);
                    return;
                }
                row->second.SetFloat(PropertyNames::kValue, value);
                check(sp && sp->ctl.IsValid() &&
                          std::fabs(sp->ctl.GetFloat(key) - value) < 0.01f,
                      label);
            };
            setShapeFloat("line-width", 5.0f, "designer: Shape line-width applies");
            setShapeFloat("radius", 12.0f, "designer: Shape radius applies");
            check(rowGen("nud:radius") && !rowGen("nud:ring-width") && !rowGen("nud:points"),
                  "designer: Shape round-rect applicable rows");
            check(rowGen("xcolor:fill") && rowGen("xcolor:stroke"),
                  "designer: Shape fill/stroke color rows");

            // circle：半径不适用（不生成）；环宽可用
            auto e2 = m_rowPool.find("enum:shape");
            check(e2 != m_rowPool.end() && e2->second.IsValid(), "designer: Shape enum row rebuilt");
            if (e2 != m_rowPool.end() && e2->second.IsValid()) {
                e2->second.SetInt(PropertyNames::kSelectedIndex, 3);   // circle
                processPendingPropRowsRebuild();
                check(shapeKindIs("circle"), "designer: Shape enum circle");
                check(!rowGen("nud:radius") && rowGen("nud:ring-width") && rowGen("nud:line-width"),
                      "designer: Shape circle applicable rows");
                setShapeFloat("ring-width", 3.0f, "designer: Shape ring-width applies");
            }

            // polyline：仅描边/线宽/points；fill/radius/ring-width 不生成
            auto e3 = m_rowPool.find("enum:shape");
            if (e3 != m_rowPool.end() && e3->second.IsValid()) {
                e3->second.SetInt(PropertyNames::kSelectedIndex, 5);   // polyline
                processPendingPropRowsRebuild();
                check(shapeKindIs("polyline"), "designer: Shape enum polyline");
                check(!rowGen("xcolor:fill") && rowGen("xcolor:stroke") &&
                          rowGen("nud:line-width") && rowGen("struct:points:shape"),
                      "designer: Shape polyline applicable rows");
            }

            // 多图元：结构化列表编辑器（添加/删除 + 每个图元一组字段控件）
            // 先回到 round-rect，确认单图元字段存在；加入图元后这些顶层字段应全部隐藏
            auto e4 = m_rowPool.find("enum:shape");
            if (e4 != m_rowPool.end() && e4->second.IsValid()) {
                e4->second.SetInt(PropertyNames::kSelectedIndex, 2);   // round-rect
                processPendingPropRowsRebuild();
                check(rowGen("xcolor:fill") && rowGen("xcolor:stroke") &&
                          rowGen("nud:line-width") && rowGen("nud:radius"),
                      "designer: Shape single rows before primitives");
            }
            ControlModel* sm2 = findModel(shapeId);
            PlacedControl* sp2 = placedById(shapeId);
            if (sm2 && sp2 && sp2->ctl.IsValid()) {
                check(rowGen("prim:add"), "designer: Shape primitives add button");
                const int p0 = addShapePrimitive(*sm2, "round-rect");
                check(p0 == 0 && sm2->props.extended["primitives"].size() == 1,
                      "designer: Shape primitives add model");
                processPendingPropRowsRebuild();
                check(rowGen("prim:0:shape") && rowGen("prim:0:radius") &&
                          rowGen("primcolor:0:fill") && !rowGen("prim:0:ring-width"),
                      "designer: Shape primitive field rows (round-rect)");
                check(!rowGen("enum:shape") && !rowGen("xcolor:fill") &&
                          !rowGen("xcolor:stroke") && !rowGen("nud:line-width") &&
                          !rowGen("nud:radius"),
                      "designer: Shape multi-primitive hides single-shape rows");
                check(rowGen("chk:clip"), "designer: Shape clip remains with primitives");
                {
                    bool primListLabel = false;
                    for (auto& r : m_dynamicRows)
                        if (r.IsValid() && r.GetType() == PropertyNames::kControlTypeLabel &&
                            r.GetString(PropertyNames::kCaption) == u8"图元列表")
                            primListLabel = true;
                    check(primListLabel, "designer: Shape primitive list label");
                }
                setShapePrimitiveRect(*sm2, 0, 2, 30.0f);
                setShapePrimitiveRect(*sm2, 0, 3, 24.0f);
                setShapePrimitiveField(*sm2, 0, "radius", 4.0f);
                setShapePrimitiveField(*sm2, 0, "fill", std::string("#FF0000FF"));
                check(std::fabs(sm2->props.extended["primitives"][0]["rect"][2].get<float>() - 30.0f) < 0.01f &&
                          std::fabs(sm2->props.extended["primitives"][0].value("radius", 0.0f) - 4.0f) < 0.01f &&
                          sm2->props.extended["primitives"][0].value("fill", "") == "#FF0000FF",
                      "designer: Shape primitive fields write model");
                // 字段控件回调（NUD → 模型）
                if (auto nrow = m_rowPool.find("prim:0:rect-w");
                    nrow != m_rowPool.end() && nrow->second.IsValid()) {
                    nrow->second.SetFloat(PropertyNames::kValue, 45.0f);
                    check(std::fabs(sm2->props.extended["primitives"][0]["rect"][2].get<float>() - 45.0f) < 0.01f,
                          "designer: Shape primitive NUD row writes model");
                } else {
                    check(false, "designer: Shape primitive NUD row");
                }
                // 第二个图元：多边形（只出现适用字段；points 为行式文本）
                const int p1 = addShapePrimitive(*sm2, "polygon");
                check(p1 == 1, "designer: Shape primitive add second");
                applyShapePrimitivePointsText(*sm2, 1, "40,4\n70,28\n40,28");
                check(sm2->props.extended["primitives"][1]["points"].size() == 3,
                      "designer: Shape primitive points text");
                processPendingPropRowsRebuild();
                check(rowGen("prim:1:shape") && rowGen("prim:pts:1") &&
                          !rowGen("prim:1:radius") && rowGen("primcolor:1:fill"),
                      "designer: Shape primitive rows per type");
                check(rowGen("prim:collapseAll"),
                      "designer: Shape primitives collapse-all row");
                // 图元顺序：操作条 + 模型移动
                check(m_rowPoolUsed.count("prim:ops:0") && m_rowPoolUsed.count("prim:ops:1"),
                      "designer: Shape primitive order controls");
                check(m_primOpUp[0].IsValid() && m_primOpUp[0].GetBool(PropertyNames::kEnabled) &&
                          m_primOpDown[0].IsValid() && !m_primOpDown[0].GetBool(PropertyNames::kEnabled) &&
                          m_primOpUp[1].IsValid() && !m_primOpUp[1].GetBool(PropertyNames::kEnabled) &&
                          m_primOpDown[1].IsValid() && m_primOpDown[1].GetBool(PropertyNames::kEnabled),
                      "designer: Shape primitive order button bounds");
                {
                    const std::string os0 = sm2->props.extended["primitives"][0].value("shape", "");
                    const std::string os1 = sm2->props.extended["primitives"][1].value("shape", "");
                    check(moveShapePrimitive(*sm2, 0, 1),
                          "designer: Shape primitive move front");
                    check(sm2->props.extended["primitives"][0].value("shape", "") == os1 &&
                              sm2->props.extended["primitives"][1].value("shape", "") == os0,
                          "designer: Shape primitive move model");
                    processPendingPropRowsRebuild();
                    check(moveShapePrimitive(*sm2, 1, 0),
                          "designer: Shape primitive move back");
                    processPendingPropRowsRebuild();
                    check(sm2->props.extended["primitives"][0].value("shape", "") == os0,
                          "designer: Shape primitive order restored");
                }
                // Tree 模式：图元标题节点始终存在，字段行按展开状态惰性生成
                check(rowGen("prim:0:shape") && rowGen("prim:hdr:0"),
                      "designer: Shape primitive tree rows built");
                // 图元节点折叠/展开 → 惰性字段行（标题节点保留）
                m_ui->TreeViewCollapseNode(m_propTree, "pp:0");
                processPendingPropRowsRebuild();
                check(!rowGen("prim:0:shape") && rowGen("prim:hdr:0"),
                      "designer: tree prim collapse drops field rows");
                m_ui->TreeViewExpandNode(m_propTree, "pp:0");
                processPendingPropRowsRebuild();
                check(rowGen("prim:0:shape"),
                      "designer: tree prim expand rebuilds field rows");
                // 溢出提示（clip=true 时提示将被裁剪；clip=false 时提示会画到控件外）
                setShapePrimitiveRect(*sm2, 0, 2, 200.0f);
                m_rowsBuiltSig.clear();
                rebuildDynamicRows();
                check(rowGen("prim:overflow"),
                      "designer: Shape primitive overflow warning");
                setShapePrimitiveRect(*sm2, 0, 2, 30.0f);
                m_rowsBuiltSig.clear();
                rebuildDynamicRows();
                check(syncShapePrimitives(*sm2) == 2,
                      "designer: Shape primitives applied to engine");
                // 模型回放（打开/撤销重建路径）
                m_viewport->ShapeClearPrimitives(sp2->ctl);
                applyModelToEngine(*sp2);
                check(syncShapePrimitives(*sm2) == 2,
                      "designer: Shape primitives model replay");
                m_collapsedPrims.insert(shapeId + "#0");
                check(removeShapePrimitive(*sm2, 1) &&
                          sm2->props.extended["primitives"].size() == 1,
                      "designer: Shape primitive delete");
                check(m_collapsedPrims.count(shapeId + "#0") == 0,
                      "designer: Shape primitive delete resets collapse state");
                processPendingPropRowsRebuild();
                check(!rowGen("prim:1:shape"),
                      "designer: Shape primitive rows rebuilt after delete");
                // 保存/打开样本：补回第二个图元
                addShapePrimitive(*sm2, "polygon");
                applyShapePrimitivePointsText(*sm2, 1, "40,4\n70,28\n40,28");
                // 切换选中不应产生虚假撤销（复用池行回填静默）
                const size_t undoBefore = m_undoStack.size();
                selectItem("");
                selectItem(shapeId);
                check(m_undoStack.size() == undoBefore,
                      "designer: Shape primitives selection is silent");
            } else {
                check(false, "designer: Shape primitives target");
            }
        } else {
            check(false, "designer: Shape type enum row");
        }
        // CR20261117001：保存/打开样本（clip=false 保留旧溢出行为）
        if (ControlModel* sm5 = findModel(shapeId))
            sm5->props.extended["clip"] = false;
        if (PlacedControl* sp5 = placedById(shapeId); sp5 && sp5->ctl.IsValid())
            sp5->ctl.SetBool(PropertyNames::kClipShape, false);
        // 清空全部图元 → 顶层单图元字段恢复
        if (ControlModel* sm6 = findModel(shapeId)) {
            while (sm6->props.extended.contains("primitives") &&
                   sm6->props.extended["primitives"].is_array() &&
                   !sm6->props.extended["primitives"].empty())
                removeShapePrimitive(*sm6, 0);
            processPendingPropRowsRebuild();
            check(m_rowPoolUsed.count("enum:shape") && m_rowPoolUsed.count("xcolor:fill") &&
                      m_rowPoolUsed.count("nud:radius") && m_rowPoolUsed.count("nud:line-width"),
                  "designer: Shape single rows restored after primitives cleared");
            // 恢复两个图元供后续 save/open 样本断言（prim:0 round-rect / prim:1 polygon）
            addShapePrimitive(*sm6, "round-rect");
            addShapePrimitive(*sm6, "polygon");
            processPendingPropRowsRebuild();
        }
        m_collapsedGroups = savedGroups;
        selectItem("");
    }
    // CR20261117002 P2-3：树/平铺切换恢复 CheckBox caption（编辑器单父重挂）
    {
        std::string btnId;
        for (auto& it : m_items)
            if (it.model->props.type == "button" && it.parentId.empty()) {
                btnId = it.model->props.id;
                break;
            }
        check(!btnId.empty(), "setup: button for tree checkbox caption");
        const auto savedGroups = m_collapsedGroups;
        m_collapsedGroups.erase(u8"常规");
        selectItem("");
        m_rowsBuiltSig.clear();
        selectItem(btnId);
        auto cbIt = m_rowPool.find("chk:playing");
        check(cbIt != m_rowPool.end() && cbIt->second.IsValid(),
              "designer: tree checkbox editor row");
        if (!btnId.empty() && cbIt != m_rowPool.end() && cbIt->second.IsValid()) {
            check(cbIt->second.GetString(PropertyNames::kCaption).empty(),
                  "designer: tree checkbox caption cleared");
            selectBench();
            check(cbIt->second.GetString(PropertyNames::kCaption) == "playing",
                  "designer: flat checkbox caption restored");
            m_rowsBuiltSig.clear();
            selectItem(btnId);
            if (cbIt != m_rowPool.end() && cbIt->second.IsValid()) {
                m_ui->Render();
                Control rootC = m_ui->FindControl("root");
                Control midC = m_ui->FindControl("middleArea");
                Control tabsC = m_ui->FindControl("propertyTabs");
                UIRect rr = rootC.IsValid() ? rootC.GetRect() : UIRect{};
                UIRect mr = midC.IsValid() ? midC.GetRect() : UIRect{};
                UIRect pr = m_propPanel.GetRect();
                UIRect dr = m_propDynamic.GetRect();
                UIRect tr = m_propTree.GetRect();
                UIRect tabsR = tabsC.IsValid() ? tabsC.GetRect() : UIRect{};
                UIRect tabIt{};
                m_ui->TabGetItemRect(tabsC, 0, tabIt);
                const float pageOff = tabIt.h > 0.0f ? tabIt.h : 0.0f;
                auto globalCenter = [&](const Control& c, float& gx, float& gy) {
                    const UIRect er = c.GetRect();
                    gx = rr.x + mr.x + pr.x + tabsR.x + dr.x + tr.x + er.x + er.w * 0.5f;
                    gy = rr.y + mr.y + pr.y + tabsR.y + pageOff + dr.y + tr.y +
                         er.y + er.h * 0.5f;
                };
                auto clickAt = [&](float gx2, float gy2) {
                    UIEvent down{};
                    down.type = UI_EVENT_MOUSE_DOWN;
                    UI_EVENT_MOUSE_X(&down) = gx2;
                    UI_EVENT_MOUSE_Y(&down) = gy2;
                    UI_EVENT_BUTTON(&down) = 1;
                    m_ui->PushEvent(down);
                    UIEvent up{};
                    up.type = UI_EVENT_MOUSE_UP;
                    UI_EVENT_MOUSE_X(&up) = gx2;
                    UI_EVENT_MOUSE_Y(&up) = gy2;
                    UI_EVENT_BUTTON(&up) = 1;
                    m_ui->PushEvent(up);
                    m_ui->ProcessEvents();
                    m_ui->Update(0.016);
                };
                // 编辑器可操作性：点击归编辑器，不选中树行；CheckBox 可切换
                m_ui->TreeViewClearSelection(m_propTree);
                float gx = 0, gy = 0;
                const bool cbBefore = cbIt->second.GetBool(PropertyNames::kChecked);
                globalCenter(cbIt->second, gx, gy);
                clickAt(gx, gy);
                check(cbIt->second.GetBool(PropertyNames::kChecked) != cbBefore,
                      "designer: tree editor click toggles checkbox");
                check(m_ui->TreeViewGetSelectedId(m_propTree).empty(),
                      "designer: tree editor click does not select row");
                clickAt(gx, gy);
                check(cbIt->second.GetBool(PropertyNames::kChecked) == cbBefore,
                      "designer: tree editor click restores checkbox");
                // EditBox：点击获得焦点（可输入）
                auto idIt = m_rowPool.find("edit:id");
                if (idIt != m_rowPool.end() && idIt->second.IsValid()) {
                    const UIRect ir = idIt->second.GetRect();
                    if (ir.y >= 0.0f && ir.y < tr.h) {
                        m_ui->TreeViewClearSelection(m_propTree);
                        globalCenter(idIt->second, gx, gy);
                        clickAt(gx, gy);
                        check(m_ui->DebugIsControlFocused(m_ui->Handle(),
                                                          idIt->second.Handle()),
                              "designer: tree editor click focuses edit box");
                    }
                }
            }
            // 切到另一类型（树模式全量重建）：旧 CheckBox 句柄应被裁剪并恢复 caption
            std::string labelId;
            for (auto& it : m_items)
                if (it.model->props.type == "label" && it.parentId.empty()) {
                    labelId = it.model->props.id;
                    break;
                }
            if (!labelId.empty()) {
                const UIControlHandle playingH = cbIt->second.Handle();
                selectItem(labelId);
                check(m_treeAttachedHandles.count(playingH) == 0,
                      "designer: stale tree editor handle pruned");
                check(cbIt->second.GetString(PropertyNames::kCaption) == "playing",
                      "designer: pruned checkbox caption restored");
            }
        }
        m_collapsedGroups = savedGroups;
        selectItem("");
    }
    // CR20261116001：Button/CheckBox 内嵌 caption-label 递归行（通用 x-embedded-control）
    {
        std::string btnId, chkId;
        for (auto& it : m_items) {
            if (it.model->props.type == "button") btnId = it.model->props.id;
            if (it.model->props.type == "check-box") chkId = it.model->props.id;
        }
        check(!btnId.empty() && !chkId.empty(), "setup: embedded host controls");
        const auto savedGroups = m_collapsedGroups;
        auto rowGen = [&](const std::string& k) { return m_rowPoolUsed.count(k) != 0; };
        auto openEmbedded = [&](const std::string& id) {
            selectItem("");
            m_rowsBuiltSig.clear();
            selectItem(id);
            const bool collapsed = m_collapsedGroups.count(u8"内嵌文本") != 0;
            m_collapsedGroups.erase(u8"内嵌文本");
            m_rowsBuiltSig.clear();
            rebuildDynamicRows();
            return collapsed;
        };
        auto setEmbNud = [&](const char* key, float v) {
            auto it = m_rowPool.find(std::string("emb:nud:caption-label:") + key);
            if (it != m_rowPool.end() && it->second.IsValid())
                it->second.SetFloat(PropertyNames::kValue, v);
        };
        auto setEmbAlign = [&](int idx) {
            auto it = m_rowPool.find("emb:enum:caption-label:alignment");
            if (it != m_rowPool.end() && it->second.IsValid())
                it->second.SetInt(PropertyNames::kSelectedIndex, idx);
        };
        auto innerOf = [&](const std::string& id) -> Control {
            PlacedControl* pc = placedById(id);
            void* h = pc && pc->ctl.IsValid() ? pc->ctl.GetPtr(PropertyNames::kCaptionLabel) : nullptr;
            return h ? m_viewport->FromHandle(h) : Control();
        };

        // Button：默认折叠 → 展开生成 alignment/line-height/line-spacing-ratio/shadow.blur
        {
            check(openEmbedded(btnId), "designer: embedded group default collapsed (button)");
            check(rowGen("emb:enum:caption-label:alignment") &&
                      rowGen("emb:nud:caption-label:line-height") &&
                      rowGen("emb:nud:caption-label:line-spacing-ratio") &&
                      rowGen("emb:nud:caption-label:shadow.blur"),
                  "designer: embedded caption-label rows (button)");
            setEmbAlign(5);   // bottom-right
            setEmbNud("line-height", 24.0f);
            setEmbNud("line-spacing-ratio", 0.5f);
            setEmbNud("shadow.blur", 12.0f);
            Control inner = innerOf(btnId);
            check(inner.IsValid() &&
                      inner.GetEnum(PropertyNames::kAlign) == "bottom-right" &&
                      inner.GetInt(PropertyNames::kLineHeight) == 24 &&
                      std::fabs(inner.GetFloat(PropertyNames::kLineSpacingRatio) - 0.5f) < 0.01f &&
                      std::fabs(inner.GetFloat(PropertyNames::kTextShadowBlur) - 12.0f) < 0.01f &&
                      inner.GetBool(PropertyNames::kShadow),
                  "designer: embedded rows write inner label (button)");
            ControlModel* mm = findModel(btnId);
            nlohmann::json cl = mm ? mm->props.extended.value("caption-label", nlohmann::json::object())
                                   : nlohmann::json::object();
                        check(cl.value("alignment", "") == "bottom-right" &&
                      cl.value("line-height", 0) == 24 &&
                      std::fabs(cl.value("line-spacing-ratio", 0.0f) - 0.5f) < 0.01f &&
                      cl.contains("shadow") && cl["shadow"].value("blur", 0.0f) == 12.0f,
                  "designer: embedded rows persist model (button)");
        }
        // CheckBox：rename/重建稳定性（引擎 v2：显式 alignment + 宿主快照）
        {
            m_collapsedGroups.insert(u8"内嵌文本");
            check(openEmbedded(chkId), "designer: embedded group default collapsed (check-box)");
            check(rowGen("emb:enum:caption-label:alignment") &&
                      rowGen("emb:nud:caption-label:line-height"),
                  "designer: embedded caption-label rows (check-box)");
            // 引擎 v3（syncCaptionAlignmentFromLabel）：直写 align 不再被 layout 默认重置
            setEmbAlign(5);   // bottom-right
            setEmbNud("line-height", 20.0f);
            setEmbNud("shadow.blur", 8.0f);
            Control inner = innerOf(chkId);
            check(inner.IsValid() && inner.GetEnum(PropertyNames::kAlign) == "bottom-right" &&
                      inner.GetInt(PropertyNames::kLineHeight) == 20 &&
                      std::fabs(inner.GetFloat(PropertyNames::kTextShadowBlur) - 8.0f) < 0.01f,
                  "designer: embedded rows write inner label (check-box)");
            if (PlacedControl* pc = placedById(chkId); pc && pc->ctl.IsValid()) {
                const SRect r = pc->model->props.rect;
                pc->ctl.SetRect(r.x, r.y, r.w, r.h);   // CheckBox recreate 路径
            }
            Control inner2 = innerOf(chkId);
            check(inner2.IsValid() &&
                      inner2.GetEnum(PropertyNames::kAlign) == "bottom-right" &&
                      inner2.GetInt(PropertyNames::kLineHeight) == 20 &&
                      std::fabs(inner2.GetFloat(PropertyNames::kTextShadowBlur) - 8.0f) < 0.01f,
                  "designer: CheckBox recreate preserves embedded fields");
        }
        m_collapsedGroups = savedGroups;
        selectItem("");
    }
    const int n0 = (int)m_items.size();   // 全部构建完成后（含页 Panel/页内控件）
    const int childCount0 = (int)std::count_if(m_items.begin(), m_items.end(),
        [](const PlacedControl& p) { return !p.parentId.empty(); });
    const std::string csd = dir + u8"/自测.csd";   // 中文文件名：覆盖宽字符路径
    const std::string js = dir + u8"/自测.json";
    check(!listId.empty() && !childId.empty(), "setup: list-view & container child placed");
    // 控件 id 重命名（用户需求回归：模型/子引用/拒绝非法/导出携带）
    {
        check(renameControlId(panelId, "myPanel"), "rename: panel id");
        bool idOk = false, refOk = false;
        for (auto& it : m_items) {
            if (it.model->props.id == "myPanel") idOk = true;
            if (it.model->props.id == childId && it.parentId == "myPanel") refOk = true;
        }
        check(idOk, "rename: model id updated");
        check(refOk, "rename: child parentId updated");
        check(!renameControlId("myPanel", ""), "rename: empty rejected");
        check(!renameControlId("myPanel", childId), "rename: duplicate rejected");
        // 代码引用确认替换（词边界）与一次撤销
        m_handlerBodies["__idref"] = "FindControl(\"myPanel\"); // myPanel myPanelX";
        check(countHandlerRefs("myPanel") == 2, "rename: code refs counted (word boundary)");
        check(replaceHandlerRefs("myPanel", "myPanel2") == 2 &&
                  m_handlerBodies["__idref"].find("myPanel2") != std::string::npos &&
                  m_handlerBodies["__idref"].find("myPanelX") != std::string::npos,
              "rename: code refs replaced");
        m_handlerBodies["__idref"] = "FindControl(\"myPanel\");";
        commitUndo("test:idbase");
        m_idApplyOld = "myPanel";
        m_idApplyNew = "myPanelU";
        m_idApplyReplace = true;
        m_idApplyPending = true;
        processIdApply();
        check(findModel("myPanelU") != nullptr &&
                  m_handlerBodies["__idref"].find("myPanelU") != std::string::npos,
              "rename: confirm replace applies id+code");
        check(Undo(), "rename: replace undoable");
        check(findModel("myPanel") != nullptr &&
                  m_handlerBodies["__idref"].find("myPanel") != std::string::npos,
              "rename: undo restores id+code");
        m_handlerBodies.erase("__idref");
    }
    // 连续改名无残留（模拟逐键改名的树同步——中间 id 不应残留节点）
    {
        const std::string b0 = "myPanel", b1 = b0 + "A", b2 = b1 + "B", b3 = b2 + "C";
        check(renameControlId(b0, b1), "rename-seq: 1");
        check(renameControlId(b1, b2), "rename-seq: 2");
        check(renameControlId(b2, b3), "rename-seq: 3");
        if (m_canvasTree.IsValid() && m_ui) {
            check(!m_ui->TreeViewSelectNode(m_canvasTree, b0), "rename-seq: original node gone");
            check(!m_ui->TreeViewSelectNode(m_canvasTree, b1), "rename-seq: intermediate-1 gone");
            check(!m_ui->TreeViewSelectNode(m_canvasTree, b2), "rename-seq: intermediate-2 gone");
            check(m_ui->TreeViewSelectNode(m_canvasTree, b3), "rename-seq: final node present");
        }
        check(renameControlId(b3, b0), "rename-seq: restore");
        for (auto& it : m_items) it.parentId = (it.parentId == b3) ? b0 : it.parentId;
    }
    // 事件面板（F4）：绑定/校验/去重/建议命名
    {
        std::string bId;
        for (auto& it : m_items)
            if (it.model->props.type == "button") bId = it.model->props.id;
        check(!bId.empty(), "events: button found");
        check(addEventBinding(bId, "onClick", "onBtn1_Click"), "events: bind onClick");
        check(!isValidIdentifier("1abc") && isValidIdentifier("_a1"), "events: identifier rules");
        check(!addEventBinding(bId, "onTextChanged", "onX"), "events: non-applicable event rejected");
        check(!addEventBinding(bId, "onClick", "onBtn1_Click"), "events: duplicate handler rejected");
        const std::string sug = suggestHandlerName(bId, "onClick");
        check(sug.rfind("on", 0) == 0 && sug.find("Click") != std::string::npos,
              "events: suggest name");
    }
    // 画布（Bench）属性往返：背景（alpha=00 透明——游戏叠加场景）/缩放模式/id/标题
    m_benchBg = UIColor{0x11, 0x22, 0x33, 0x00};
    m_benchScaleMode = 1;   // fit
    m_benchId = "mainCanvas";
    m_benchTitle = u8"游戏 UI";
    selectBench();
    check(m_benchSelected && m_selectedId.empty(), "bench: select (rows built)");
    {
        // 画布 id/标题行存在且值正确（读回验证——用户"无法添加"回归）
        int idRows = 0, titleRows = 0;
        for (auto& r : m_dynamicRows) {
            if (!r.IsValid()) continue;
            std::string tx = r.GetString(PropertyNames::kTextContent);
            if (tx.empty()) tx = r.GetString(PropertyNames::kCaption);   // 值显示行为 Label
            if (tx == m_benchId) ++idRows;
            if (!m_benchTitle.empty() && tx == m_benchTitle) ++titleRows;
        }
        check(idRows >= 1 && titleRows >= 1, "bench: id/title rows present with values");
    }
    selectItem("");
    check(!m_benchSelected, "bench: cleared by control-selection path");

    // CR20261121001：声明式槽模型（原生 JSON 字段；导出/保存/打开往返）
    check(Designer::isSlotHost("tree-view") && Designer::isSlotHost("list-view") &&
              Designer::isSlotHost("menu-bar") && Designer::isSlotHost("tab-control") &&
              Designer::isSlotHost("status-bar"),
          "slot: capability registry hosts");
    check(Designer::findSlotCapability("list-view", Designer::SlotTargetKind::Column,
                                       "leadingControl") != nullptr,
          "slot: capability registry column leading");
    {
        nlohmann::json legacy = { { "icon", "gen/icons/list-view.svg" } };
        check(Designer::migrateIconToLeading(legacy) && legacy.contains("leadingControl") &&
                  !legacy.contains("icon"),
              "slot: legacy icon migration helper");
    }
    ControlModel* slotTree = nullptr;
    ControlModel* slotList = nullptr;
    ControlModel* slotMenu = nullptr;
    ControlModel* slotTabs = nullptr;
    ControlModel* slotStatus = nullptr;
    for (auto& it : m_items) {
        if (it.model->props.type == "tree-view") slotTree = it.model.get();
        else if (it.model->props.type == "list-view") slotList = it.model.get();
        else if (it.model->props.type == "menu-bar") slotMenu = it.model.get();
        else if (it.model->props.type == "tab-control") slotTabs = it.model.get();
        else if (it.model->props.type == "status-bar") slotStatus = it.model.get();
    }
    if (slotTree) {
        auto& items = slotTree->props.extended["items"];
        if (items.is_array() && !items.empty() && items[0].is_object()) {
            items[0]["leadingControl"] = { { "type", "check-box" }, { "checked", true } };
            items[0]["editorControl"] = { { "type", "edit-box" }, { "caption", "slot" } };
            items[0]["editorWidth"] = 160.0f;
            items[0]["editorGap"] = 6.0f;
            items[0]["editorAlign"] = "mid-left";
            items[0]["rowHeight"] = 30.0f;
        }
        // G5：文本编辑（同节点数）不得丢树节点槽字段
        applyTreeItemsText(*slotTree, u8">A@hb#00112233\n>>A1\n>>A2\n>B");
        const auto& items2 = slotTree->props.extended.value("items", nlohmann::json::array());
        check(items2.is_array() && !items2.empty() && items2[0].contains("leadingControl") &&
                  items2[0].contains("editorControl"),
              "g5: tree slot fields survive item text edit");
    }
    if (slotList) {
        auto& ex = slotList->props.extended;
        if (ex.contains("columns") && ex["columns"].is_array() && !ex["columns"].empty() &&
            ex["columns"][0].is_object()) {
            ex["columns"][0]["leadingControl"] =
                { { "type", "image" }, { "image", "gen/icons/tree-view.svg" } };
        }
        if (ex.contains("rows") && ex["rows"].is_array() && !ex["rows"].empty() &&
            ex["rows"][0].is_object()) {
            ex["rows"][0]["leadingControl"] = { { "type", "check-box" }, { "checked", true } };
            ex["rows"][0]["cellControls"] = nlohmann::json::array({
                { { "col", 1 }, { "control", { { "type", "button" }, { "caption", "cell" } } } } });
        }
        // 旧 icon 迁移夹具：无 leadingControl 的行，导出应转为 leadingControl 图片
        if (!ex.contains("rows") || !ex["rows"].is_array()) ex["rows"] = nlohmann::json::array();
        ex["rows"].push_back({ { "id", "legacy_row" }, { "cells", { "legacy" } },
                               { "icon", "gen/icons/list-view.svg" } });
    }
    if (slotMenu) {
        auto& menus = slotMenu->props.extended["menus"];
        if (menus.is_array() && !menus.empty() && menus[0].is_object() &&
            menus[0].contains("items") && menus[0]["items"].is_array() &&
            !menus[0]["items"].empty() && menus[0]["items"][0].is_object())
            menus[0]["items"][0]["leadingControl"] =
                { { "type", "image" }, { "image", "gen/icons/tree-view.svg" } };
        // G5：菜单文本编辑不得丢菜单项槽字段
        applyMenusText(*slotMenu,
                       u8"文件@@@12@harmonyos-sans-sc-regular@r#12\n>新建@Ctrl+N\n>--\n>退出\n帮助\n>关于");
        const auto& menus2 = slotMenu->props.extended.value("menus", nlohmann::json::array());
        check(menus2.is_array() && !menus2.empty() && menus2[0].contains("items") &&
                  menus2[0]["items"].is_array() && !menus2[0]["items"].empty() &&
                  menus2[0]["items"][0].contains("leadingControl"),
              "g5: menu leading slot survives menu text edit");
    }
    if (slotTabs) {
        auto& tabs = slotTabs->props.extended["tabs"];
        if (tabs.is_array() && !tabs.empty() && tabs[0].is_object())
            tabs[0]["leadingControl"] = { { "type", "check-box" }, { "checked", true } };
        // G5：文本编辑（标题不变）不得丢 tab 槽字段
        applyTabsText(*slotTabs, u8"首页\n设置");
        const auto& tabs2 = slotTabs->props.extended.value("tabs", nlohmann::json::array());
        check(tabs2.is_array() && !tabs2.empty() && tabs2[0].contains("leadingControl"),
              "g5: tab slot survives tab text edit");
    }
    if (slotStatus) {
        auto& items = slotStatus->props.extended["items"];
        if (items.is_array() && !items.empty() && items[0].is_object())
            items[0]["leadingControl"] = { { "type", "image" }, { "image", "gen/icons/list-view.svg" } };
        // G5：文本编辑（同段数）不得丢 status 槽字段
        applyStatusBarItemsText(*slotStatus, u8"左段@b#11223344@hb#AABBCCDD\n右段");
        const auto& items2 = slotStatus->props.extended.value("items", nlohmann::json::array());
        check(items2.is_array() && !items2.empty() && items2[0].contains("leadingControl"),
              "g5: status slot survives item text edit");
    }
    // CR20261121001：槽管理对话框（能力目标枚举）
    {
        ControlModel* tv = nullptr;
        for (auto& it : m_items)
            if (it.model->props.type == "tree-view") { tv = it.model.get(); break; }
        if (tv) {
            selectItem(tv->props.id);
            {
                Control qb = m_ui->FindControl("propSlots");
                check(qb.IsValid() && qb.GetBool(PropertyNames::kEnabled),
                      "slot ui: property quick button enabled");
                Control rb = m_ui->FindControl("propReset");
                Control tp = m_ui->FindControl("tabProperty");
                Control dyn = m_ui->FindControl("propDynamic");
                if (qb.IsValid() && rb.IsValid() && tp.IsValid()) {
                    const UIRect sr = qb.GetRect(), rr = rb.GetRect(), tr = tp.GetRect();
                    check(sr.y + sr.h <= tr.y + tr.h && rr.y + rr.h <= tr.y + tr.h &&
                              sr.y < rr.y,
                          "slot ui: quick button above reset and visible");
                    check(dyn.IsValid() && dyn.GetRect().h > 404.0f,
                          "property dynamic expands with window");
                    check(rr.y + rr.h >= tr.h - 12.0f,
                          "property dynamic fills tab height");
                }
            }
            ShowSlotManagerDialog();
            check(m_slotDlg.IsValid() && m_slotTargetCombo.IsValid() &&
                      m_slotTargets.size() >= 2,
                  "slot ui: dialog targets built");
            check(m_slotDlg.GetPtr(PropertyNames::kConfirmButton) == nullptr &&
                      m_slotDlg.GetPtr(PropertyNames::kCancelButton) == nullptr,
                  "slot ui: popup has no builtin buttons");
            {
                const UIRect pr = m_slotDlg.GetRect();
                check(m_ui->IsPointInVisiblePopup(pr.x + 20.0f, pr.y + 20.0f),
                      "slot ui: visible popup query hit");
                check(!m_ui->IsPointInVisiblePopup(pr.x - 20.0f, pr.y - 20.0f),
                      "slot ui: visible popup query outside");
            }
            {
                // ComboBox 下拉滚动条区域：拖动不得带动槽配置窗
                const UIRect dlgR = m_slotDlg.GetRect();
                const UIRect tc = m_slotTypeCombo.GetRect();
                check(m_ui->ComboBoxGetItemCount(m_slotTypeCombo) > 6,
                      "slot ui: type combo needs scrolling");
                DragSlotDialog(dlgR.x + tc.x + tc.w - 6.0f,
                               dlgR.y + tc.y + tc.h + 24.0f, true);
                DragSlotDialog(dlgR.x + tc.x + tc.w - 2.0f,
                               dlgR.y + tc.y + tc.h + 60.0f, true);
                DragSlotDialog(0.0f, 0.0f, false);
                check(m_slotDlg.GetRect().x == dlgR.x && m_slotDlg.GetRect().y == dlgR.y,
                      "slot ui: combo scrollbar does not drag dialog");
            }
            {
                const Control fontCtrls[] = {
                    m_slotTargetCombo, m_slotKindCombo, m_slotTypeCombo,
                    m_slotHint, m_slotEditBtn, m_slotPropBtn,
                    m_slotClearBtn, m_slotCloseBtn, m_slotAddBtn,
                    m_slotCellHint, m_slotCellRow, m_slotCellCol};
                bool fontsOk = true;
                for (const Control& c : fontCtrls)
                    if (c.IsValid() && c.GetInt(PropertyNames::kFontSize) != 18)
                        fontsOk = false;
                check(fontsOk, "slot ui: dialog fonts are 18 (incl combos)");
                const UIRect dr = m_slotDlg.GetRect();
                const UIRect cr = m_slotCloseBtn.GetRect();   // 弹窗内局部坐标
                check(cr.x > dr.w * 0.5f && cr.y > dr.h * 0.5f &&
                          cr.x + cr.w <= dr.w - 8.0f &&
                          cr.y + cr.h <= dr.h - 8.0f,
                      "slot ui: close button bottom-right");
                const UIRect er = m_slotEditBtn.GetRect(), pr = m_slotPropBtn.GetRect();
                const UIRect clr = m_slotClearBtn.GetRect(), kindR = m_slotKindCombo.GetRect();
                const UIRect tr = m_slotTypeCombo.GetRect();
                const UIRect rr = m_slotCellRow.GetRect(), cr2 = m_slotCellCol.GetRect();
                const UIRect ar = m_slotAddBtn.GetRect();
                check(kindR.y == tr.y && kindR.h == tr.h && tr.w == 200.0f &&
                          rr.y == cr2.y && rr.h == cr2.h && rr.w == tr.w && cr2.w == tr.w &&
                          ar.x == rr.x && ar.w == tr.w && ar.h == tr.h,
                      "slot ui: kind/type/NUD widths aligned");
                check(er.y == pr.y && pr.y == clr.y && clr.y == cr.y &&
                          er.h == pr.h && pr.h == clr.h && clr.h == cr.h &&
                          er.y > ar.y,
                      "slot ui: action buttons on bottom row");
                // 交互控件上的按下不触发拖动
                DragSlotDialog(dr.x + cr.x + cr.w * 0.5f, dr.y + cr.y + cr.h * 0.5f, true);
                DragSlotDialog(dr.x + cr.x + 30.0f, dr.y + cr.y + 20.0f, true);
                DragSlotDialog(0.0f, 0.0f, false);
                check(m_slotDlg.GetRect().x == dr.x && m_slotDlg.GetRect().y == dr.y,
                      "slot ui: drag ignores interactive controls");
                // 空白区域可拖动
                DragSlotDialog(dr.x + 20.0f, dr.y + 70.0f, true);
                DragSlotDialog(dr.x + 60.0f, dr.y + 100.0f, true);
                DragSlotDialog(0.0f, 0.0f, false);
                const UIRect dr2 = m_slotDlg.GetRect();
                check(dr2.x > dr.x && dr2.y > dr.y, "slot ui: blank area drag");
                m_slotDlg.SetRect(dr.x, dr.y, dr.w, dr.h);
            }
            SlotTargetInfo t;
            for (const auto& st : m_slotTargets)
                if (st.kind == "tree") { t = st; break; }
            if (!t.path.empty()) {
                check(beginSlotPropEdit(tv->props.id, t),
                      "slot ui: begin property edit from dialog");
                check(m_slotPropEditActive && !m_dynamicRows.empty(),
                      "slot ui: dialog hide keeps property edit");
                endSlotPropEdit(false);
            }
            if (m_slotDlg.IsValid() && m_slotDlg.GetBool(PropertyNames::kVisible))
                m_slotDlg.SetBool(PropertyNames::kVisible, 0);
            selectItem("");
        } else {
            check(false, "slot ui: tree host missing");
        }
    }
    check(SaveProject(csd), "SaveProject");
    NewProject();
    std::fflush(stdout);
    check(m_items.empty(), "NewProject clears canvas");
    check(OpenProject(csd), "OpenProject");
    std::fflush(stdout);
    // CR20261121001：槽字段 save/open 往返（模型层；引擎 v2 尚未解析的新字段）
    {
        bool treeSlotOk = false, listSlotOk = false, menuSlotOk = false;
        bool tabSlotOk = false, statusSlotOk = false;
        for (auto& it : m_items) {
            const auto& ex = it.model->props.extended;
            if (it.model->props.type == "tree-view" && ex.contains("items") &&
                ex["items"].is_array() && !ex["items"].empty()) {
                const auto& n0 = ex["items"][0];
                treeSlotOk = n0.contains("leadingControl") &&
                             n0["leadingControl"].value("type", "") == "check-box" &&
                             n0.contains("editorControl") &&
                             n0["editorControl"].value("type", "") == "edit-box" &&
                             n0.value("editorWidth", 0.0f) == 160.0f &&
                             n0.value("editorAlign", "") == "mid-left" &&
                             n0.value("rowHeight", 0.0f) == 30.0f;
            } else if (it.model->props.type == "list-view") {
                bool colOk = ex.contains("columns") && ex["columns"].is_array() &&
                             !ex["columns"].empty() &&
                             ex["columns"][0].contains("leadingControl");
                bool rowOk = ex.contains("rows") && ex["rows"].is_array() &&
                             !ex["rows"].empty() && ex["rows"][0].contains("leadingControl") &&
                             ex["rows"][0].contains("cellControls") &&
                             ex["rows"][0]["cellControls"].is_array();
                bool legacyOk = false;
                if (ex.contains("rows") && ex["rows"].is_array())
                    for (const auto& r : ex["rows"])
                        if (r.is_object() && r.value("id", "") == "legacy_row")
                            legacyOk = r.contains("leadingControl") && !r.contains("icon") &&
                                       r["leadingControl"].value("type", "") == "image";
                listSlotOk = colOk && rowOk && legacyOk;
            } else if (it.model->props.type == "menu-bar" && ex.contains("menus") &&
                       ex["menus"].is_array() && !ex["menus"].empty()) {
                const auto& m0 = ex["menus"][0];
                menuSlotOk = m0.contains("items") && m0["items"].is_array() &&
                             !m0["items"].empty() && m0["items"][0].contains("leadingControl");
            } else if (it.model->props.type == "tab-control" && ex.contains("tabs") &&
                       ex["tabs"].is_array() && !ex["tabs"].empty()) {
                tabSlotOk = ex["tabs"][0].contains("leadingControl");
            } else if (it.model->props.type == "status-bar" && ex.contains("items") &&
                       ex["items"].is_array() && !ex["items"].empty()) {
                statusSlotOk = ex["items"][0].contains("leadingControl");
            }
        }
        check(treeSlotOk, "open: tree editor/leading slot fields preserved");
        check(listSlotOk, "open: list column/row/cell slots + icon migration preserved");
        check(menuSlotOk, "open: menu item leading slot preserved");
        check(tabSlotOk, "open: tab leading slot preserved");
        check(statusSlotOk, "open: status item leading slot preserved");
    }
    // P0-92：tab 配色 save/open 往返（schema 白名单透传 + 解析/回放全链）
    {
        bool tcOk = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "tab-control") {
                const std::string v = it2.model->props.extended.value(
                    PropertyNames::kTabBackground, std::string());
                UIColor engc{0, 0, 0, 0};
                if (it2.ctl.IsValid())
                    engc = it2.ctl.GetColor(PropertyNames::kTabBackground);
                if (v == "#445566FF" && engc.r == 0x44 && engc.g == 0x55 && engc.b == 0x66)
                    tcOk = true;
            }
        check(tcOk, "open: tab strip color roundtrip (model + engine)");
    }
    // Shape 多图元 save/open 往返（JSON primitives → 模型 → 引擎重放）
    {
        bool primOk = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "shape") {
                const auto& pv = it2.model->props.extended.value("primitives",
                                                                 nlohmann::json::array());
                if (pv.is_array() && pv.size() == 2) primOk = true;
            }
        check(primOk, "open: shape primitives preserved");
    }
    // CR20261117001：Shape clip 保存/打开往返
    {
        bool clipOk = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "shape")
                clipOk = it2.model->props.extended.value("clip", true) == false &&
                         it2.ctl.IsValid() && !it2.ctl.GetBool(PropertyNames::kClipShape);
        check(clipOk, "open: shape clip=false preserved");
    }
    // CR20261116001：内嵌 caption-label 保存/打开往返（模型 → 引擎内嵌 Label）
    {
        bool embOk = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "button") {
                const nlohmann::json cl =
                    it2.model->props.extended.value("caption-label", nlohmann::json::object());
                void* h = it2.ctl.IsValid() ? it2.ctl.GetPtr(PropertyNames::kCaptionLabel) : nullptr;
                Control inner = h ? m_viewport->FromHandle(h) : Control();
                embOk = cl.value("alignment", "") == "bottom-right" &&
                        cl.value("line-height", 0) == 24 &&
                        cl.contains("shadow") && cl["shadow"].value("blur", 0.0f) == 12.0f &&
                        inner.IsValid() && inner.GetEnum(PropertyNames::kAlign) == "bottom-right" &&
                        inner.GetInt(PropertyNames::kLineHeight) == 24 &&
                        std::fabs(inner.GetFloat(PropertyNames::kTextShadowBlur) - 12.0f) < 0.01f;
            }
        check(embOk, "open: embedded caption-label preserved");
    }
    // CR20261116001：CheckBox 内嵌 alignment 保存/打开往返（引擎 v3 直写修复）
    {
        bool embChkOk = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "check-box") {
                const nlohmann::json cl =
                    it2.model->props.extended.value("caption-label", nlohmann::json::object());
                void* h = it2.ctl.IsValid() ? it2.ctl.GetPtr(PropertyNames::kCaptionLabel) : nullptr;
                Control inner = h ? m_viewport->FromHandle(h) : Control();
                embChkOk = cl.value("alignment", "") == "bottom-right" &&
                           inner.IsValid() &&
                           inner.GetEnum(PropertyNames::kAlign) == "bottom-right" &&
                           inner.GetInt(PropertyNames::kLineHeight) == 20;
            }
        check(embChkOk, "open: check-box embedded alignment preserved");
    }
    check((int)m_items.size() == n0, "open: control count preserved");
    const int childCount1 = (int)std::count_if(m_items.begin(), m_items.end(),
        [](const PlacedControl& p) { return !p.parentId.empty(); });
    check(childCount1 == childCount0, "open: parentId relationships preserved");
    check((int)m_designW == 1440 && (int)m_designH == 900, "open: canvas size from metadata");
    {
        bool evOk = false;
        for (auto& it : m_items)
            if (it.model->props.type == "button") {
                const auto& ev = it.model->props.extended.value("events", nlohmann::json::object());
                evOk = ev.is_object() && ev.value("onClick", "") == "onBtn1_Click";
            }
        check(evOk, "open: event binding preserved");
    }
    {
        bool menuEvOk = false;
        for (auto& it : m_items)
            if (it.model->props.type == "menu-bar") {
                const auto& menus = it.model->props.extended.value("menus", nlohmann::json::object());
                const nlohmann::json* mi = menuItemAtPath(menus, "menu:0/0");
                menuEvOk = mi && mi->contains("events") &&
                    (*mi)["events"].value("onClick", "") == "onMenuNewTest2";
            }
        check(menuEvOk, "open: menu event binding preserved");
    }
    check(m_benchBg.r == 0x11 && m_benchBg.g == 0x22 && m_benchBg.b == 0x33 && m_benchBg.a == 0x00,
          "open: bench background (transparent) preserved");
    check(m_benchScaleMode == 1, "open: bench scale-mode preserved");
    check(m_benchId == "mainCanvas", "open: bench id preserved");
    check(m_benchTitle == u8"游戏 UI", "open: bench title preserved");
    for (auto& it : m_items) {
        if (it.model->props.type != "list-view") continue;
        const auto& ex = it.model->props.extended;
        check(ex.value("font-size", 0) == 15, "open: font-size preserved");
        check(ex.contains("colors") && ex["colors"].contains("background") &&
              ex["colors"]["background"].contains("normal") &&
              ex["colors"]["background"]["normal"].get<std::string>() == "#112233FF",
              "open: colors preserved");
        check(ex.contains("columns") && ex["columns"].size() == 1 &&
              ex["columns"][0].value("header-font-name", "") == "quando-regular" &&
              ex["columns"][0].value("header-size", 0) == 16,
              "open: columns header style preserved");
        check(ex.contains("rows") && ex["rows"][0]["cells"].size() == 2 &&
              ex["rows"][0]["cells"][1].value("text", "") == "B1" &&
              ex["rows"][0]["cells"][1].value("hover-background-color", "") == "#0000FFFF",
              "open: rows object cells preserved");
        // 引擎应用验证：字号读回
        int fs = it.ctl.GetInt(PropertyNames::kFontSize);
        check(fs == 15, "open: engine font-size applied");
    }
    for (auto& it : m_items) {
        if (it.model->props.type != "tree-view") continue;
        const auto& ex = it.model->props.extended;
        check(ex.contains("items") && ex["items"].size() == 2 &&
              ex["items"][0].value("label", "") == "A" &&
              ex["items"][1].value("label", "") == "B",
              "open: tree root order preserved");
        check(ex["items"][0].contains("children") && ex["items"][0]["children"].size() == 2 &&
              ex["items"][0]["children"][0].value("label", "") == "A1" &&
              ex["items"][0]["children"][1].value("label", "") == "A2",
              "open: tree sibling order preserved");
    }
    for (auto& it : m_items) {
        if (it.model->props.type != "menu-bar") continue;
        const auto& ex = it.model->props.extended;
        check(ex.contains("menus") && ex["menus"].size() == 2 &&
              ex["menus"][0].value("caption", "") == "文件" &&
              ex["menus"][1].value("caption", "") == "帮助",
              "open: menus top-level preserved");
        const auto& mi = ex["menus"][0]["items"];
        check(mi.size() == 3 && mi[0].value("caption", "") == "新建" &&
              mi[0].value("shortcut", "") == "Ctrl+N" &&
              mi[1].value("type", "") == "separator" &&
              mi[2].value("caption", "") == "退出",
              "open: menu items order/shortcut/separator preserved");
        check(ex["menus"][1]["items"][0].value("caption", "") == "关于",
              "open: second menu items preserved");
    }
    for (auto& it : m_items) {
        if (it.model->props.type != "tab-control") continue;
        const auto& ex = it.model->props.extended;
        check(ex.contains("tabs") && ex["tabs"].size() == 2 &&
              ex["tabs"][0].value("title", "") == "首页" &&
              ex["tabs"][1].value("title", "") == "设置",
              "open: tabs titles preserved");
        const std::string p0 = ex["tabs"][0].value("page-id", "");
        check(!p0.empty() && !ex["tabs"][1].value("page-id", "").empty(),
              "open: tab page ids present");
        int inPage = 0;
        for (auto& it2 : m_items)
            if (it2.parentId == p0 && it2.model->props.type == "label") ++inPage;
        check(inPage == 1, "open: control inside tab page preserved");
    }
    // CR20261116002：box-shadow 状态对象 save/open 往返 + 引擎回放
    {
        bool modelOk = false, engineOk = false;
        for (auto& it : m_items) {
            if (it.model->props.type != "label") continue;
            const auto& ex = it.model->props.extended;
            if (!ex.contains("box-shadow") || !ex["box-shadow"].is_object()) continue;
            const auto& bs = ex["box-shadow"];
            if (!bs.contains("hover") || !bs["hover"].is_object()) continue;
            const auto& hv = bs["hover"];
            modelOk = hv.value("color", "") == "#00000088" &&
                      std::fabs(hv.value("blur", 0.0f) - 18.0f) < 0.01f;
            if (!modelOk || !it.ctl.IsValid()) continue;
            engineOk = it.ctl.GetColor("box-shadow-color.hover").a == 0x88 &&
                       std::fabs(it.ctl.GetFloat("box-shadow-radius.hover") - 18.0f) < 0.01f;
        }
        check(modelOk, "open: box-shadow hover state model preserved");
        check(engineOk, "open: box-shadow hover state applied to engine");
    }
    check(ExportLayout(js), "ExportLayout");
    // P0-92：布局导出携带 tab 配色键（schema 白名单透传——导出应用经引擎解析生效）
    {
        std::ifstream jf(utf8Path(js), std::ios::binary);
        const std::string jt((std::istreambuf_iterator<char>(jf)),
                             std::istreambuf_iterator<char>());
        check(jt.find("\"tab-background\"") != std::string::npos,
              "export: tab color key carried");
        check(jt.find("\"reorderable\": true") != std::string::npos,
              "export: reorderable carried (preview/runtime drag)");
        // P0-96 已闭环（引擎自含）：不再自动补 draggable/droppable（过渡耦合已回收）
        check(jt.find("\"droppable\": true") == std::string::npos &&
              jt.find("\"draggable\": true") == std::string::npos,
              "export: no draggable/droppable auto-add (P0-96 self-contained)");
    }
    // P0-94 设计态约束联测：向导出布局注入 reorderable=true → 导入后
    // 模型保留该键、引擎侧被强制关闭（宿主拖动接管编辑交互）
    {
        std::ifstream jf2(utf8Path(js), std::ios::binary);
        std::string jt2((std::istreambuf_iterator<char>(jf2)),
                        std::istreambuf_iterator<char>());
        jf2.close();
        const auto p2 = jt2.find("\"type\": \"tab-control\"");
        if (p2 != std::string::npos) {
            jt2.insert(p2, "\"reorderable\": true, ");
            std::ofstream jw(utf8Path(js), std::ios::binary);
            jw << jt2;
        }
    }
    NewProject();
    check(ImportLayout(js), "ImportLayout");
    check((int)m_items.size() == n0, "import: control count preserved");
    // CR20261121001：导出 JSON → 导入模型，槽字段保持
    {
        bool treeSlotOk = false, listSlotOk = false, menuSlotOk = false;
        bool tabSlotOk = false, statusSlotOk = false;
        for (auto& it : m_items) {
            const auto& ex = it.model->props.extended;
            if (it.model->props.type == "tree-view" && ex.contains("items") &&
                ex["items"].is_array() && !ex["items"].empty()) {
                const auto& n0 = ex["items"][0];
                treeSlotOk = n0.contains("editorControl") && n0.contains("leadingControl") &&
                             n0.value("editorWidth", 0.0f) == 160.0f;
            } else if (it.model->props.type == "list-view") {
                bool colOk = ex.contains("columns") && ex["columns"].is_array() &&
                             !ex["columns"].empty() &&
                             ex["columns"][0].contains("leadingControl");
                bool rowOk = ex.contains("rows") && ex["rows"].is_array() &&
                             !ex["rows"].empty() && ex["rows"][0].contains("leadingControl");
                bool legacyOk = false;
                if (ex.contains("rows") && ex["rows"].is_array())
                    for (const auto& r : ex["rows"])
                        if (r.is_object() && r.value("id", "") == "legacy_row")
                            legacyOk = r.contains("leadingControl") && !r.contains("icon");
                listSlotOk = colOk && rowOk && legacyOk;
            } else if (it.model->props.type == "menu-bar" && ex.contains("menus") &&
                       ex["menus"].is_array() && !ex["menus"].empty() &&
                       ex["menus"][0].contains("items") &&
                       ex["menus"][0]["items"].is_array() && !ex["menus"][0]["items"].empty()) {
                menuSlotOk = ex["menus"][0]["items"][0].contains("leadingControl");
            } else if (it.model->props.type == "tab-control" && ex.contains("tabs") &&
                       ex["tabs"].is_array() && !ex["tabs"].empty()) {
                tabSlotOk = ex["tabs"][0].contains("leadingControl");
            } else if (it.model->props.type == "status-bar" && ex.contains("items") &&
                       ex["items"].is_array() && !ex["items"].empty()) {
                statusSlotOk = ex["items"][0].contains("leadingControl");
            }
        }
        check(treeSlotOk, "import: tree slots preserved");
        check(listSlotOk, "import: list slots preserved");
        check(menuSlotOk, "import: menu leading preserved");
        check(tabSlotOk, "import: tab leading preserved");
        check(statusSlotOk, "import: status leading preserved");
    }
    // P0-94 设计态约束（续）：模型保留 reorderable、引擎侧强制关闭
    {
        bool modelKept = false, engineOff = false, foundTab = false;
        for (auto& it2 : m_items)
            if (it2.model->props.type == "tab-control") {
                foundTab = true;
                modelKept = it2.model->props.extended.value(PropertyNames::kReorderable, false);
                if (it2.ctl.IsValid())
                    engineOff = !it2.ctl.GetBool(PropertyNames::kReorderable) &&
                                !it2.ctl.GetBool(PropertyNames::kDraggable) &&
                                !it2.ctl.GetBool(PropertyNames::kDroppable);
            }
        check(foundTab && modelKept, "import: reorderable kept in model");
        check(engineOff, "import: drag flags forced off in engine (design canvas)");
    }
    bool listOk = false;
    for (auto& it : m_items)
        if (it.model->props.type == "list-view" && it.model->props.extended.contains("rows"))
            listOk = true;
    check(listOk, "import: structured data preserved");
    // 引擎级：StatusBar 颜色已应用（背景 normal/hover 与模型一致）
    bool sbColorOk = false;
    for (auto& it : m_items) {
        if (it.model->props.type != "status-bar" || !it.ctl.IsValid()) continue;
        UIColor c = it.ctl.GetColor(PropertyNames::kBackground);
        sbColorOk = (c.r == 255 && c.g == 0 && c.b == 0);
    }
    check(sbColorOk, "import: status-bar colors applied to engine");
    // 回归：Image 的 provider 路径经保存/打开保持（不得被放置默认值覆盖）
    bool imgPathOk = false;
    for (auto& it : m_items)
        if (it.model->props.type == "image")
            imgPathOk = it.model->props.extended.value("image", "") == "provider:test/bombBlock.jsonc";
    check(imgPathOk, "import: image provider path preserved");
    // 导出 JSON 文件级校验：StatusBar 颜色携带（背景 normal/hover）
    {
        std::ifstream jf(utf8Path(js), std::ios::binary);
        std::string jt((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
        bool colorsOk = false, renameOk = false, benchOk = false;
        nlohmann::json jj;
        try {
            jj = nlohmann::json::parse(jt);
            if (jj.contains("viewport") && jj["viewport"].is_object()) {
                const auto& vp = jj["viewport"];
                benchOk = vp.value("background", "") == "#11223300" &&
                          vp.value("scale-mode", "") == "fit" &&
                          vp.value("id", "") == "mainCanvas";
            }
            std::function<void(const nlohmann::json&)> walk = [&](const nlohmann::json& n) {
                if (n.is_object()) {
                    if (n.value("type", "") == "status-bar" && n.contains("colors")) {
                        const auto& c = n["colors"];
                        if (c.contains("background") &&
                            c["background"].value("normal", "") == "#FF0000FF" &&
                            c["background"].value("hover", "") == "#00FF00FF")
                            colorsOk = true;
                    }
                    if (n.value("id", "") == "myPanel") renameOk = true;
                    if (n.contains("controls") && n["controls"].is_array())
                        for (auto& x : n["controls"]) walk(x);
                    if (n.contains("children") && n["children"].is_array())
                        for (auto& x : n["children"]) walk(x);
                }
            };
            walk(jj);
        } catch (...) {}
        check(colorsOk, "export: status-bar colors carried");
        check(renameOk, "export: renamed id carried");
        check(benchOk, "export: bench viewport carried (bg alpha/scale/id)");
        // CR20261121001：原生槽字段导出 + ListView icon 迁移 + Tab 字段保留
        {
            bool expTree = false, expList = false, expMenu = false;
            bool expTab = false, expStatus = false;
            std::function<void(const nlohmann::json&)> walkSlots =
                [&](const nlohmann::json& n) {
                if (!n.is_object()) return;
                const std::string type = n.value("type", "");
                if (type == "tree-view" && n.contains("items") && n["items"].is_array() &&
                    !n["items"].empty()) {
                    const auto& it0 = n["items"][0];
                    expTree = it0.contains("editorControl") && it0.contains("leadingControl") &&
                              it0.value("editorWidth", 0.0f) == 160.0f &&
                              it0.value("rowHeight", 0.0f) == 30.0f;
                } else if (type == "list-view") {
                    bool colOk = n.contains("columns") && n["columns"].is_array() &&
                                 !n["columns"].empty() &&
                                 n["columns"][0].contains("leadingControl");
                    bool rowOk = n.contains("rows") && n["rows"].is_array() &&
                                 !n["rows"].empty() && n["rows"][0].contains("leadingControl");
                    bool legacyOk = false;
                    if (n.contains("rows") && n["rows"].is_array())
                        for (const auto& r : n["rows"])
                            if (r.is_object() && r.value("id", "") == "legacy_row")
                                legacyOk = r.contains("leadingControl") && !r.contains("icon");
                    expList = colOk && rowOk && legacyOk;
                } else if (type == "menu-bar" && n.contains("menus") && n["menus"].is_array() &&
                           !n["menus"].empty() && n["menus"][0].contains("items") &&
                           n["menus"][0]["items"].is_array() && !n["menus"][0]["items"].empty()) {
                    expMenu = n["menus"][0]["items"][0].contains("leadingControl");
                } else if (type == "tab-control" && n.contains("tabs") && n["tabs"].is_array() &&
                           !n["tabs"].empty()) {
                    expTab = n["tabs"][0].contains("leadingControl") &&
                             !n["tabs"][0].contains("page-id");
                } else if (type == "status-bar" && n.contains("items") && n["items"].is_array() &&
                           !n["items"].empty()) {
                    expStatus = n["items"][0].contains("leadingControl");
                }
                for (const char* k : { "controls", "children" }) {
                    if (n.contains(k) && n[k].is_array())
                        for (const auto& x : n[k]) walkSlots(x);
                }
            };
            walkSlots(jj);
            check(expTree, "export: tree editor/leading slots native");
            check(expList, "export: list slots native + icon migrated");
            check(expMenu, "export: menu leading native");
            check(expTab, "export: tab leading preserved + page-id stripped");
            check(expStatus, "export: status leading native");
        }
        // 树/状态栏项 hb# → 独立 hover-background-color 键（引擎 P0-75 已支持；模型 1:1）
        bool hbOk = false, hbTreeOk = false;
        std::function<void(const nlohmann::json&)> walkHb = [&](const nlohmann::json& n) {
            if (n.is_object()) {
                if (n.value("type", "") == "status-bar" && n.contains("items") && n["items"].is_array() &&
                    !n["items"].empty()) {
                    const auto& it0 = n["items"][0];
                    if (it0.value("background-color", "") == "#11223344" &&
                        it0.value("hover-background-color", "") == "#AABBCCDD" &&
                        !it0["background-color"].is_object())
                        hbOk = true;
                }
                if (n.value("type", "") == "tree-view" && n.contains("items") && n["items"].is_array() &&
                    !n["items"].empty()) {
                    const auto& it0 = n["items"][0];
                    if (it0.value("hover-background-color", "") == "#00112233" &&
                        !it0.contains("background-color"))
                        hbTreeOk = true;   // 仅 hover：不引入常态背景
                }
                for (const char* k : { "controls", "children" }) {
                    if (n.contains(k) && n[k].is_array())
                        for (auto& x : n[k]) walkHb(x);
                }
            }
        };
        walkHb(jj);
        check(hbOk, "export: status-bar item hb# standalone key");
        check(hbTreeOk, "export: tree item hb# standalone key");
        // 菜单面板属性（P0-72①）导出携带
        bool menuOk = false;
        std::function<void(const nlohmann::json&)> walkMenu = [&](const nlohmann::json& n) {
            if (n.is_object()) {
                if (n.value("type", "") == "menu-bar" && n.contains("menus") && n["menus"].is_array() &&
                    !n["menus"].empty()) {
                    const auto& m0 = n["menus"][0];
                    if (m0.value("shadow-radius", 0.0f) == 12.0f &&
                        m0.contains("font") && m0["font"].value("size", 0) == 12)
                        menuOk = true;
                }
                for (const char* k : { "controls", "children" }) {
                    if (n.contains(k) && n[k].is_array())
                        for (auto& x : n[k]) walkMenu(x);
                }
            }
        };
        walkMenu(jj);
        check(menuOk, "export: menu panel attrs carried");
        // F4.3：事件列表文件（与导出同名基）
        {
            std::string base = js;
            const auto dot = base.find_last_of('.');
            base = (dot == std::string::npos) ? base : base.substr(0, dot);
            std::ifstream hf(utf8Path(base + "_events.h"), std::ios::binary);
            std::string ht((std::istreambuf_iterator<char>(hf)), std::istreambuf_iterator<char>());
            std::ifstream lf(utf8Path(base + "_event_list.json"), std::ios::binary);
            std::string lt((std::istreambuf_iterator<char>(lf)), std::istreambuf_iterator<char>());
            check(ht.find("void onBtn1_Click(UIControlHandle ctl, void* user);") != std::string::npos,
                  "export: events.h signature");
            check(lt.find("onBtn1_Click") != std::string::npos &&
                  lt.find("\"event\": \"onClick\"") != std::string::npos,
                  "export: event_list.json entry");
        }
    }
    // F4.4/F7.2 代码骨架导出：目录内四件套
    {
        const std::string codeDir = dir + "/自测_代码";
        check(ExportCode(codeDir), "code: export ok");
        auto readText = [&](const std::string& p2) {
            std::ifstream f(utf8Path(p2), std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        check(readText(codeDir + "/layout.json").find("\"controls\"") != std::string::npos,
              "code: layout.json written");
        check(readText(codeDir + "/events.h").find(
                  "void onBtn1_Click(UIControlHandle ctl, void* user);") != std::string::npos,
              "code: events.h declaration");
        {
            const std::string ec = readText(codeDir + "/events.c");
            check(ec.find("#include \"events.h\"") != std::string::npos &&
                  ec.find("void onBtn1_Click(UIControlHandle ctl, void* user) {") != std::string::npos,
                  "code: events.c skeleton");
        }
        check(readText(codeDir + "/event_list.json").find("onBtn1_Click") != std::string::npos,
              "code: event_list.json written");
        // F7.3 宿主工程（可直接编译）
        {
            const std::string mc = readText(codeDir + "/main.c");
            check(mc.find("#include \"events.h\"") != std::string::npos &&
                  mc.find("fnRegisterAction(inst, \"onBtn1_Click\", onBtn1_Click, NULL);") != std::string::npos,
                  "code: main.c host + handler registration");
        }
        check(readText(codeDir + "/CMakeLists.txt").find("add_executable") != std::string::npos,
              "code: CMakeLists.txt written");
        check(readText(codeDir + "/build_debug.bat").find("--config Debug") != std::string::npos &&
              readText(codeDir + "/build_release.bat").find("--config Release") != std::string::npos,
              "code: build scripts (debug/release)");
        check(readText(codeDir + "/CMakeLists.txt").find(
                  "WIN32_EXECUTABLE \"$<CONFIG:Release>\"") != std::string::npos,
              "code: release no-console (WIN32_EXECUTABLE)");
        check(readText(codeDir + "/include/UICornerstoneAPI.h").find(
                  "UICornerstone_CreateInstanceFromPlugin") != std::string::npos,
              "code: C ABI header copied");
        {
            std::error_code ecH;
            check(std::filesystem::exists(utf8Path(codeDir + "/UICornerstone.dll"), ecH) &&
                  std::filesystem::exists(utf8Path(codeDir + "/UIBackend_sdl3.dll"), ecH),
                  "code: runtime DLLs copied");
            check(std::filesystem::exists(utf8Path(codeDir + "/assets/fonts"), ecH),
                  "code: assets copied");
        }
        // F7.4 C++（C++ Binding）工程导出
        {
            const std::string cppDir = dir + "/自测_代码_cpp";
            check(ExportCodeCpp(cppDir), "codec++: export ok");
            const std::string mcp = readText(cppDir + "/main.cpp");
            check(mcp.find("#include \"UICornerstone.h\"") != std::string::npos &&
                  mcp.find("ui->RegisterAction(\"onBtn1_Click\", [](Control c) {") != std::string::npos,
                  "codec++: main.cpp binding host + registration");
            check(readText(cppDir + "/CMakeLists.txt").find("add_subdirectory(binding") != std::string::npos,
                  "codec++: CMakeLists binding subdir");
            std::error_code ecB;
            check(std::filesystem::exists(utf8Path(cppDir + "/binding/CMakeLists.txt"), ecB) &&
                  std::filesystem::exists(utf8Path(cppDir + "/binding/src/UICornerstone.cpp"), ecB),
                  "codec++: binding package copied");
            check(std::filesystem::exists(utf8Path(cppDir + "/include/PropertyNames.h"), ecB),
                  "codec++: PropertyNames.h copied");
            check(std::filesystem::exists(utf8Path(cppDir + "/build_release.bat"), ecB),
                  "codec++: build script present");
        }
    }
    // F2.5 撤销/重做：放置 / 属性（颜色）/ 删除 三步往返
    {
        const size_t n0 = m_items.size();
        placeControl("tBtn", 200, 200, false);
        check(m_items.size() == n0 + 1, "undo: place applied");
        const std::string pid = m_items.back().model->props.id;
        check(Undo() && m_items.size() == n0, "undo: place undone");
        check(Redo() && m_items.size() == n0 + 1, "redo: place redone");
        {
            // 文本色回放保真：撤销/重建后宿主 + 内部 Label 文本色均为样式色 #333333
            //（回归：曾因宿主状态色未同步，重建后 caption 用缺省色渲染为灰）
            PlacedControl* pcB = placedById(pid);
            UIColor hostT{0, 0, 0, 0}, labT{0, 0, 0, 0};
            void* capH2 = nullptr;
            if (pcB && pcB->ctl.IsValid()) {
                hostT = pcB->ctl.GetColor("text");
                capH2 = pcB->ctl.GetPtr(PropertyNames::kCaptionLabel);
            }
            if (capH2) labT = m_viewport->FromHandle(capH2).GetColor("text");
            check(hostT.r == 0x33 && hostT.g == 0x33 && hostT.b == 0x33,
                  "undo: host text color #333333 after rebuild");
            check(labT.r == 0x33 && labT.g == 0x33 && labT.b == 0x33,
                  "undo: caption label text color #333333 after rebuild");
        }
        auto bgNormalOf = [&](const std::string& id) -> std::string {
            const ControlModel* mm = findModel(id);
            if (!mm) return std::string();
            return mm->props.extended.value("colors", nlohmann::json::object())
                .value("background", nlohmann::json::object())
                .value("normal", std::string());
        };
        const std::string oldC = bgNormalOf(pid);
        writeColorSlotTo(pid, "background", "background", UIColor{0x11, 0x22, 0x33, 0xFF});
        const std::string newC = bgNormalOf(pid);
        check(!newC.empty() && newC != oldC, "undo: color write applied");
        check(Undo(), "undo: color undone (flag)");
        check(bgNormalOf(pid) == oldC, "undo: color restored");
        check(Redo(), "redo: color redone (flag)");
        check(bgNormalOf(pid) == newC, "redo: color restored");
        selectItem(pid);
        deleteSelected();
        check(m_items.size() == n0, "undo: delete applied");
        check(Undo() && m_items.size() == n0 + 1, "undo: delete undone");
        check(Redo() && m_items.size() == n0, "redo: delete redone");
    }
    // F2.5 动态行覆盖：X/Y/W/H NUD（applyModelRect）与 caption（applyCaptionTo）可撤销
    {
        placeControl("tBtn", 300, 300, false);
        const std::string pid2 = m_items.back().model->props.id;
        ControlModel* mm2 = findModel(pid2);
        const SRect r0 = mm2->props.rect;
        mm2->props.rect.x = r0.x + 40.0f;
        applyModelRect(mm2);
        check(Undo(), "undo: NUD x change undoable");
        ControlModel* after = findModel(pid2);
        check(after != nullptr && after->props.rect.x == r0.x, "undo: NUD x restored");
        const std::string oldCap = after != nullptr
            ? after->props.extended.value("caption", std::string()) : std::string();
        applyCaptionTo(pid2, u8"新标题");
        check(Undo(), "undo: caption edit undoable");
        ControlModel* after2 = findModel(pid2);
        check(after2 != nullptr && after2->props.extended.value("caption", std::string()) == oldCap,
              "undo: caption restored");
    }
    // F2.5 动态行覆盖：结构化文本行（tree items）可撤销
    {
        const std::string tid = SelfTestIdOfType("tree-view");
        if (!tid.empty()) {
            ControlModel* tm2 = findModel(tid);
            const nlohmann::json oldItems =
                tm2->props.extended.value("items", nlohmann::json::array());
            applyTreeItemsText(*tm2, u8">X@#AABBCCDD");
            check(Undo(), "undo: structured tree items undoable");
            ControlModel* after3 = findModel(tid);
            check(after3 != nullptr &&
                  after3->props.extended.value("items", nlohmann::json::array()) == oldItems,
                  "undo: tree items restored");
        }
    }
    // P0-105：控件树动作（模型级 ✗）——移到根 + 撤销还原
    {
        std::string childId, oldParent;
        for (auto& it : m_items)
            if (!it.parentId.empty()) {
                childId = it.model->props.id;
                oldParent = it.parentId;
                break;
            }
        if (!childId.empty()) {
            selectItem(childId);   // 动作作用于当前选中项 ✗
            float bgx = 0.0f, bgy = 0.0f;
            if (PlacedControl* pcb = placedById(childId)) globalOriginOf(*pcb, bgx, bgy);
            treeMoveToRoot();
            PlacedControl* pc2 = placedById(childId);
            check(pc2 && pc2->parentId.empty(), "tree: move-to-root reparents model");
            float agx = 0.0f, agy = 0.0f;
            if (pc2) globalOriginOf(*pc2, agx, agy);
            check(pc2 && std::fabs(agx - bgx) < 0.5f && std::fabs(agy - bgy) < 0.5f,
                  "tree: move-to-root keeps global position");
            check(Undo(), "tree: move-to-root undoable");
            PlacedControl* pc3 = placedById(childId);
            check(pc3 && pc3->parentId == oldParent, "tree: move-to-root undo restores parent");
        } else {
            check(false, "tree: child fixture missing");
        }
    }
    // P0-112：bench id 预置/自愈（唯一 + 随保存外发 ✗）
    check(!m_benchId.empty() && !findModel(m_benchId), "canvas: bench id preset unique");
    {
        const nlohmann::json sj = serializeLayoutJson();
        check(sj.contains("viewport") && sj["viewport"].value("id", "") == m_benchId,
              "canvas: bench id serialized");
    }
    // P0-111：根句柄（bench）——不依赖工程 viewport id（可能缺失 ✗）
    check(m_viewport && m_viewport->Root().IsValid(), "canvas: bench root handle");
    // P0-107：行命中 API（右键行作用于光标行 ✗）
    {
        const auto r = m_canvasTree.GetRect();
        std::string hit;
        for (float yy = r.y + 2; yy < r.y + r.h && hit.empty(); yy += 4.0f)
            hit = m_ui->TreeViewGetNodeAt(m_canvasTree, r.x + 10, yy);
        check(!hit.empty(), "tree: GetNodeAt hits visible row");
        const std::string miss = m_ui->TreeViewGetNodeAt(m_canvasTree, r.x + 10, r.y + r.h + 20);
        check(miss.empty(), "tree: GetNodeAt misses outside content");
    }
    // P0-110：拖拽重排的模型扁平序（绝对位置相对目标元素 ✗）
    {
        std::vector<std::string> roots;
        for (auto& it : m_items)
            if (it.parentId.empty()) roots.push_back(it.model->props.id);
        if (roots.size() >= 2) {
            const std::string a = roots.front(), b = roots.back();
            applyTreeReorder(a, UI_DROP_HINT_AFTER, b);
            int ia = -1, ib = -1, n = 0;
            for (auto& it : m_items) {
                if (it.model && it.model->props.id == a) ia = n;
                if (it.model && it.model->props.id == b) ib = n;
                ++n;
            }
            check(ia == ib + 1, "tree: drop-after keeps absolute adjacency");
            Undo();
        } else {
            check(false, "tree: root fixture missing");
        }
    }
    // F7.3 项目报告导出（report.md + screenshot.png）
    {
        const std::string rdir = dir + "/selftest_report";
        const bool ok = ExportReport(rdir);
        check(ok, "report: export ok");
        std::ifstream rf(utf8Path(rdir + "/report.md"), std::ios::binary);
        const std::string rt((std::istreambuf_iterator<char>(rf)),
                             std::istreambuf_iterator<char>());
        check(rt.find("## 控件清单") != std::string::npos &&
              rt.find("## 事件绑定") != std::string::npos,
              "report: sections present");
        check(rt.find("控件总数：" + std::to_string(m_items.size())) != std::string::npos,
              "report: control count matches");
        std::ifstream pf(utf8Path(rdir + "/screenshot.png"), std::ios::binary);
        char sig[8] = {0};
        pf.read(sig, 8);
        check(pf.good() && (unsigned char)sig[0] == 0x89 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G',
              "report: screenshot png present");
    }
    // 长路径（>260 字符）保存/打开往返（Windows MAX_PATH 规避——utf8Path 的 \\?\ 前缀）
    {
        std::string longDir = dir + "/";
        for (int i = 0; i < 9; ++i) longDir += "selftest-long-20260716T084504/";
        const std::string longPath = longDir + "long project.csd";
        std::printf("[SELFTEST-IO] long path len=%zu\n", longPath.size());
        if (longPath.size() > 260) {
            std::error_code ec;
            std::filesystem::create_directories(utf8Path(longDir), ec);
            const size_t nBefore = m_items.size();
            bool saveOk = SaveProject(longPath);
            NewProject();
            bool openOk = OpenProject(longPath);
            check(saveOk && openOk && m_items.size() == nBefore,
                  "long-path: save/open roundtrip (>260 chars)");
        } else {
            check(false, "long-path: fixture path length < 261 (unexpected)");
        }
    }
    // P0-113：载入后放置 id 防撞 + 放置撤销（重复 id 曾致无法选中/撤销挂死 ✗）
    {
        const size_t before = m_items.size();
        placeControl("tPanel", 60, 60, false);
        bool ok = m_items.size() == before + 1;
        if (ok) {
            const std::string placedId = m_items.back().model->props.id;
            int cnt = 0;
            for (auto& it : m_items)
                if (it.model->props.id == placedId) ++cnt;
            ok = cnt == 1;
        }
        check(ok, "ids: placement unique after load");
        check(Undo(), "ids: undo after placement ok");
        check(m_items.size() == before, "ids: undo restores item count");
    }
    // P0-114：设计态状态预览（引擎 state 枚举瞬时强制 ✗）
    {
        PlacedControl* pc = nullptr;
        for (auto& it : m_items)
            if (it.ctl.IsValid()) { pc = &it; break; }
        if (pc) {
            pc->ctl.SetEnum(PropertyNames::kState, "hover");
            check(pc->ctl.GetEnum(PropertyNames::kState) == "hover", "state: preview hover");
            pc->ctl.SetEnum(PropertyNames::kState, "pressed");
            check(pc->ctl.GetEnum(PropertyNames::kState) == "pressed", "state: preview pressed");
            pc->ctl.SetEnum(PropertyNames::kState, "disabled");
            check(pc->ctl.GetEnum(PropertyNames::kState) == "disabled", "state: preview disabled");
            pc->ctl.SetEnum(PropertyNames::kState, "normal");
            check(pc->ctl.GetEnum(PropertyNames::kState) == "normal", "state: preview restore");
        } else {
            check(false, "state: fixture missing");
        }
    }
    // P0-114：每控件记忆（切换选中不恢复其它控件 ✗）
    {
        PlacedControl* two[2] = { nullptr, nullptr };
        int n = 0;
        for (auto& it : m_items)
            if (it.ctl.IsValid() && n < 2) two[n++] = &it;
        if (n == 2) {
            selectItem(two[0]->model->props.id);
            SetStatePreview(2);   // hover
            selectItem(two[1]->model->props.id);
            SetStatePreview(3);   // pressed
            check(two[0]->ctl.GetEnum(PropertyNames::kState) == "hover" &&
                  two[1]->ctl.GetEnum(PropertyNames::kState) == "pressed",
                  "state: per-control preview kept");
            selectItem(two[0]->model->props.id);
            SetStatePreview(0);   // 仅恢复当前控件
            check(two[0]->ctl.GetEnum(PropertyNames::kState) == "normal" &&
                  two[1]->ctl.GetEnum(PropertyNames::kState) == "pressed",
                  "state: follow restores only current");
            selectItem(two[1]->model->props.id);
            SetStatePreview(0);
        } else {
            check(false, "state: two fixtures missing");
        }
    }
    // F1.3：工具箱搜索定位（选中+滚动；不布防放置候选 ✗）
    if (m_toolboxTree.IsValid() && m_toolboxSearch.IsValid()) {
        locateToolboxNode("button");
        check(m_ui->TreeViewGetSelectedId(m_toolboxTree) == "tBtn",
              "toolbox: search locates Button");
        check(m_pendingPlaceTool.empty(), "toolbox: search does not arm placing");
        locateToolboxNode("不存在的控件");
    } else {
        check(false, "toolbox: search fixture missing");
    }
    // F4.6：事件生成代码可编辑（函数体随导出/保存/撤销 ✓）
    {
        std::string cid, jsonEv;
        for (auto& it : m_items) {
            if (!it.ctl.IsValid()) continue;
            for (const auto& sp : kEventSpecs) {
                const std::string types = std::string(",") + sp.types + ",";
                if (types.find("," + it.model->props.type + ",") != std::string::npos) {
                    cid = it.model->props.id;
                    jsonEv = sp.json;
                    break;
                }
            }
            if (!cid.empty()) break;
        }
        const std::string handler = "onSelftestCode";
        if (!cid.empty() && isHandlerNameUnique(handler)) {
            check(addEventBinding(cid, jsonEv, handler), "code: bind test handler");
            selectItem(cid);
            const std::string selBefore = m_selectedId;
            ShowHandlerCodeDialog(handler);
            check(m_selectedId == selBefore && !selBefore.empty(),
                  "code: selection kept while editing");
            check(m_codeEditor.IsOpen(), "code: editor dialog ready");
            check(!m_codeEditor.DialogHandle().GetBool(PropertyNames::kConfirmVisible),
                  "code: enter-confirm disabled");
            check(m_codeEditor.TopHandle().IsValid() && m_codeEditor.BodyHandle().IsValid(),
                  "code: includes/body editors present");
            check(m_codeEditor.SliderHandle().IsValid() && m_codeEditor.ZoomHandle().IsValid(),
                  "code: font slider + zoom present");
            {
                std::string f = m_codeEditor.BodyHandle().GetString(PropertyNames::kFont);
                std::string norm;
                for (char ch : f)
                    if (ch != '_' && ch != '-')
                        norm += (char)std::tolower((unsigned char)ch);
                check(norm == "maplemononfcnregular", "code: editor monospace font");
            }
            m_codeEditor.ApplyFontSize(20);
            check(m_codeEditor.BodyHandle().GetInt(PropertyNames::kFontSize) == 20,
                  "code: font size applies");
            m_codeEditor.ApplyFontSize(16);
            m_codeEditor.Close();
            const std::string incBefore = m_handlerIncludes;
            applyHandlerCodeText(handler, "#include <stdio.h>", "    // selftest edited body");
            const std::string src = buildEventsSourceText();
            check(src.find("// selftest edited body") != std::string::npos &&
                  src.find("#include <stdio.h>") != std::string::npos,
                  "code: export uses edited body + includes");
            check(Undo(), "code: body edit undoable");
            check(m_handlerBodies.find(handler) == m_handlerBodies.end() &&
                  m_handlerIncludes == incBefore,
                  "code: undo restores body/includes");
            // 保存/打开往返（metadata.handlers / handlerIncludes ✗）
            m_handlerBodies[handler] = "    // selftest edited body";
            m_handlerIncludes = "#include <stdio.h>";
            const std::string hpath = dir + "/selftest_handler_code.csd";
            const size_t nBefore = m_items.size();
            const bool saveOk = SaveProject(hpath);
            NewProject();
            const bool openOk = OpenProject(hpath);
            check(saveOk && openOk && m_items.size() == nBefore &&
                  m_handlerBodies.count(handler) == 1 &&
                  m_handlerIncludes.find("stdio.h") != std::string::npos,
                  "code: handler body/includes save/open roundtrip");
        } else {
            check(false, "code: fixture missing");
        }
    }
    // F3.5：原始 JSON 应用（改 rect.w → 重建 → 撤销还原 ✗）
    {
        PlacedControl* pc = nullptr;
        for (auto& it : m_items)
            if (it.ctl.IsValid()) { pc = &it; break; }
        if (pc) {
            const std::string id = pc->model->props.id;
            const float oldW = pc->model->props.rect.w;
            selectItem(id);
            ShowRawJsonDialog();
            if (m_jsonEditor.IsOpen() && m_jsonEditor.BodyHandle().IsValid()) {
                const std::string txt =
                    m_jsonEditor.BodyHandle().GetString(PropertyNames::kTextContent);
                nlohmann::json j = nlohmann::json::parse(txt, nullptr, false);
                if (j.is_object() && j.contains("rect") && j["rect"].is_object()) {
                    j["rect"]["w"] = oldW + 10.0f;
                    applyRawJsonText(j.dump(2), id, /*whole=*/false);
                    ControlModel* after = findModel(id);
                    check(after && std::fabs(after->props.rect.w - (oldW + 10.0f)) < 0.01f,
                          "json: edit applied");
                    check(Undo(), "json: edit undoable");
                    ControlModel* back = findModel(id);
                    check(back && std::fabs(back->props.rect.w - oldW) < 0.01f,
                          "json: undo restores");
                } else {
                    check(false, "json: node parse failed");
                }
                {
                    std::string f = m_jsonEditor.BodyHandle().GetString(PropertyNames::kFont);
                    std::string norm;
                    for (char ch : f)
                        if (ch != '_' && ch != '-')
                            norm += (char)std::tolower((unsigned char)ch);
                    check(norm == "maplemononfcnregular", "json: editor uses monospace font");
                }
                check(!m_jsonEditor.DialogHandle().GetBool(PropertyNames::kConfirmVisible),
                      "json: enter-confirm disabled");
                check(m_jsonEditor.ZoomHandle().IsValid(), "json: zoom button present");
                check(m_jsonEditor.SliderHandle().IsValid(), "json: font size slider present");
                m_jsonEditor.ApplyFontSize(20);
                check(m_jsonEditor.BodyHandle().GetInt(PropertyNames::kFontSize) == 20,
                      "json: slider applies font size");
                m_jsonEditor.ApplyFontSize(16);
                const float w0 = m_jsonEditor.DialogHandle().GetRect().w;
                m_jsonEditor.ToggleExpanded();
                check(m_jsonEditor.DialogHandle().GetRect().w > w0, "json: dialog expands");
                m_jsonEditor.ToggleExpanded();
                m_jsonEditor.Close();
            } else {
                check(false, "json: dialog missing");
            }
        } else {
            check(false, "json: fixture missing");
        }
    }
    // C1 组件系统：定义（非破坏）/工具箱放置/导出/往返（✗）
    {
        std::string cid;
        for (auto& it : m_items)
            if (it.ctl.IsValid() && it.model->props.type == "button") {
                cid = it.model->props.id;
                break;
            }
        if (cid.empty())
            for (auto& it : m_items)
                if (it.ctl.IsValid()) { cid = it.model->props.id; break; }
        if (!cid.empty() && !m_components.contains("TestComp")) {
            selectItem(cid);
            const size_t nBefore = m_items.size();
            check(createComponentFromSelection("TestComp"), "comp: create from selection");
            check(m_components.contains("TestComp"), "comp: definition stored");
            check(m_items.size() == nBefore && placedById(cid) &&
                  placedById(cid)->model->props.type != "TestComp",
                  "comp: canvas unchanged (non-destructive)");
            m_ui->TreeViewSelectNode(m_toolboxTree, "grpComponents");
            check(m_ui->TreeViewGetSelectedId(m_toolboxTree) == "grpComponents",
                  "comp: toolbox group present");
            locateToolboxNode("TestComp");
            check(m_ui->TreeViewGetSelectedId(m_toolboxTree) == "TestComp",
                  "comp: toolbox item locatable");
            {
                // 弹窗点击可能改变选择：创建必须以打开对话框时的源 id 为准（✗）
                std::string other;
                for (auto& it : m_items)
                    if (it.model->props.id != cid) { other = it.model->props.id; break; }
                if (!other.empty() && !m_components.contains("SrcComp")) {
                    selectItem(other);
                    check(createComponentFromSelection("SrcComp", cid),
                          "comp: dialog source id used");
                    bool srcOk = m_components["SrcComp"]["template"].value("id", "") == cid;
                    const auto& st = m_components["SrcComp"]["template"];
                    if (!srcOk && st.contains("children") && st["children"].is_array() &&
                        !st["children"].empty())
                        srcOk = st["children"][0].value("id", "") == cid;
                    check(srcOk, "comp: template from dialog source");
                    m_components.erase("SrcComp");
                    syncToolboxComponents();
                    selectItem(cid);
                } else {
                    check(false, "comp: source fixture missing");
                }
            }
            const size_t before = m_items.size();
            placeControl("TestComp", 60, 60, true);
            check(m_items.size() > before && !m_selectedId.empty() &&
                  findModel(m_selectedId) &&
                  findModel(m_selectedId)->props.type == "TestComp",
                  "comp: toolbox placement creates instance");
            const std::string ex = serializeLayoutJson().dump();
            check(ex.find("\"components\"") != std::string::npos &&
                  ex.find("TestComp") != std::string::npos,
                  "comp: export carries definition");
            // C4：实例画布内可视化（模板幽灵展开 + 属性替换 + 不落盘/不参与命中 ✗）
            {
                const std::string iid = m_selectedId;
                auto ghostButton = [&]() -> ControlModel* {
                    for (auto& it : m_items)
                        if (it.model &&
                            it.model->props.extended.value("_compGhost", std::string()) == iid &&
                            it.model->props.type == "button")
                            return it.model.get();
                    return nullptr;
                };
                check(ghostButton() != nullptr, "comp4: instance ghosts expanded");
                check(serializeLayoutJson().dump().find("_compGhost") == std::string::npos,
                      "comp4: ghosts not serialized");
                if (ControlModel* gb = ghostButton()) {
                    // 幽灵中心命中 → 实例本体（不选中内部幽灵 ✗）
                    float gx = 0, gy = 0;
                    if (PlacedControl* ip = placedById(iid)) globalOriginOf(*ip, gx, gy);
                    const SRect ir = findModel(iid)->props.rect;
                    std::string hit;
                    check(hitTest(gx + ir.w * 0.5f, gy + ir.h * 0.5f, hit) && hit == iid,
                          "comp4: ghost hit maps to instance");
                    // 模板 + props 变化 → tick 自动替换（caption {{label}}）
                    m_components["TestComp"]["props"]["label"] = {
                        { "type", "string" }, { "default", "默认" } };
                    bool seeded = false;
                    std::function<void(nlohmann::json&)> seed = [&](nlohmann::json& n) {
                        if (!n.is_object() || seeded) return;
                        if (n.value("type", std::string()) == "button") {
                            n["caption"] = "{{label}}";
                            seeded = true;
                            return;
                        }
                        if (n.contains("children") && n["children"].is_array())
                            for (auto& c : n["children"]) seed(c);
                    };
                    seed(m_components["TestComp"]["template"]);
                    findModel(iid)->props.extended["props"]["label"] = "实例标题";
                    tickComponentGhosts();
                    ControlModel* gb2 = ghostButton();
                    check(seeded && gb2 &&
                          gb2->props.extended.value("caption", std::string()) == "实例标题",
                          "comp4: ghost substitutes instance props");
                    // 尺寸变化 → 根幽灵跟随（缩放语义 ✗）
                    findModel(iid)->props.rect.w += 40.0f;
                    tickComponentGhosts();
                    bool stretched = false;
                    for (auto& it : m_items)
                        if (it.parentId == iid && it.model && isGhostModel(*it.model)) {
                            stretched = std::fabs(it.model->props.rect.w -
                                                  findModel(iid)->props.rect.w) < 0.5f;
                            break;
                        }
                    check(stretched, "comp4: ghost root follows instance size");
                    findModel(iid)->props.rect.w -= 40.0f;
                    tickComponentGhosts();
                    // 颜色占位符：实例 bgColor 变化 → ghost 引擎色同步（✗）
                    {
                        m_components["TestComp"]["props"]["bgColor"] = {
                            { "type", "string" }, { "default", "#FF0000FF" } };
                        bool seededBg = false;
                        std::function<void(nlohmann::json&)> seedBg = [&](nlohmann::json& n) {
                            if (!n.is_object() || seededBg) return;
                            if (n.value("type", std::string()) == "button") {
                                n["colors"]["background"]["normal"] = "{{bgColor}}";
                                seededBg = true;
                                return;
                            }
                            if (n.contains("children") && n["children"].is_array())
                                for (auto& c : n["children"]) seedBg(c);
                        };
                        seedBg(m_components["TestComp"]["template"]);
                        findModel(iid)->props.extended["props"]["bgColor"] = "00FF00FF";
                        m_ghostSig.clear();
                        tickComponentGhosts();
                        bool colorOk = false;
                        for (auto& it : m_items)
                            if (it.model && it.model->props.type == "button" &&
                                it.model->props.extended.value("_compGhost", std::string()) == iid &&
                                it.ctl.IsValid()) {
                                const UIColor c = it.ctl.GetColor("background");
                                colorOk = c.g > 200 && c.r < 40;
                                break;
                            }
                        check(seededBg && colorOk, "comp4: ghost color substitutes prop");
                        // 颜色型实例 prop → 取色器行（改色即见入口 ✗）
                        m_components["TestComp"]["props"]["size"] = {
                            { "type", "number" }, { "default", 18 } };
                        selectItem("");
                        selectItem(iid);
                        rebuildDynamicRows();
                        bool numRow = false;
                        for (auto& kv : m_rowPool)
                            if (kv.first == "comp:num:size" && kv.second.IsValid() &&
                                kv.second.GetString(PropertyNames::kTextContent) == "18")
                                numRow = true;
                        check(numRow, "comp4: number prop row shows value");
                        // 损坏/异型 bool prop 值（字符串）不得抛 get<bool> 崩溃（✗）
                        m_components["TestComp"]["props"]["flag"] = {
                            { "type", "bool" }, { "default", false } };
                        if (ControlModel* im2 = findModel(iid))
                            im2->props.extended["props"]["flag"] = "{{fSize}}";
                        selectItem("");
                        selectItem(iid);
                        rebuildDynamicRows();
                        bool boolRow = false;
                        for (auto& kv : m_rowPool)
                            if (kv.first == "comp:check:flag" && kv.second.IsValid() &&
                                kv.second.GetInt(PropertyNames::kCheckState) == 0)
                                boolRow = true;
                        check(boolRow, "comp4: bool prop string value safe");
                        bool pickerRow = false;
                        for (auto& r : m_compPropRows)
                            if (r.IsValid() &&
                                r.GetType() == PropertyNames::kControlTypeColorPicker)
                                pickerRow = true;
                        check(pickerRow, "comp4: color prop uses picker row");
                        // 实例行切换画布/普通控件不残留（动态行重叠 ✗）
                        const size_t compRows = m_compPropRows.size();
                        selectBench();
                        check(compRows > 0 && m_compPropRows.empty(),
                              "comp4: instance rows cleared on bench");
                        bool benchVisible = false;
                        for (auto& kv : m_rowPool)
                            if (kv.first.rfind("bench:", 0) == 0 && kv.second.IsValid() &&
                                kv.second.GetBool(PropertyNames::kVisible))
                                benchVisible = true;
                        check(benchVisible, "comp4: bench rows visible");
                        std::string stdId;
                        for (auto& it : m_items)
                            if (it.model && it.model->props.type == "button" &&
                                !it.model->props.extended.contains("_compGhost")) {
                                stdId = it.model->props.id;
                                break;
                            }
                        selectItem(stdId);
                        check(m_compPropRows.empty(), "comp4: instance rows cleared on control");
                        bool compShown = false;
                        for (auto& kv : m_rowPool)
                            if (kv.first.rfind("comp:", 0) == 0 && kv.second.IsValid() &&
                                kv.second.GetBool(PropertyNames::kVisible))
                                compShown = true;
                        check(!compShown, "comp4: instance rows hidden on control");
                        bool benchLeft = false;
                        for (auto& kv : m_rowPool)
                            if (kv.first.rfind("bench:", 0) == 0 && kv.second.IsValid() &&
                                kv.second.GetBool(PropertyNames::kVisible))
                                benchLeft = true;
                        check(!benchLeft, "comp4: bench rows hidden on control");
                        selectItem(iid);
                    }
                }
            }
            const std::string cpath = dir + "/selftest_component.csd";
            const bool saveOk = SaveProject(cpath);
            NewProject();
            check(m_components.empty(), "comp: new project clears components");
            const bool openOk = OpenProject(cpath);
            check(saveOk && openOk && m_components.contains("TestComp"),
                  "comp: save/open restores definition");
        } else {
            check(false, "comp: fixture missing");
        }
    }
    // C2 回归：以模型字符串引用进入（重建后不得悬垂 ✗）
    {
        PlacedControl* inst = nullptr;
        for (auto& it : m_items)
            if (it.model->props.type == "TestComp") { inst = &it; break; }
        if (inst && m_components.contains("TestComp")) {
            check(EnterComponentEdit(inst->model->props.type), "comp2: enter via model ref");
            ExitComponentEdit(false);
            check(!IsEditingComponent(), "comp2: cancel returns");
        } else {
            check(false, "comp2: ref fixture missing");
        }
    }
    // C2 组件编辑模式：进入/模板修改/返回应用 + 守卫 + props 声明
    {
        if (m_components.contains("TestComp")) {
            check(EnterComponentEdit("TestComp"), "comp2: enter edit");
            check(IsEditingComponent() && m_items.size() >= 1 &&
                  m_items.front().model->props.type == "panel",
                  "comp2: template loaded (wrapped panel root)");
            check(m_compBar.IsValid() && m_compBar.GetBool(PropertyNames::kVisible) &&
                  m_compBarH > 0.0f,
                  "comp2: mode bar visible (second row)");
            const float oldW = m_items.front().model->props.rect.w;
            m_items.front().model->props.rect.w = oldW + 7.0f;
            check(!SaveProject(dir + "/guard.csd"), "comp2: save blocked during edit");
            check(!applyComponentPropsText("{bad"),
                  "comp2: props invalid rejected");
            check(IsEditingComponent(), "comp2: props invalid keeps editing");
            check(applyComponentPropsText(
                      "{\"label\":{\"type\":\"string\",\"default\":\"x\"},"
                      "\"size\":{\"type\":\"number\",\"default\":18},"
                      "\"checked\":{\"type\":\"bool\",\"default\":false}}"),
                  "comp2: props declare");
            ShowComponentPropsDialog();
            if (m_compPropsEditor.BodyHandle().IsValid()) {
                const std::string ptxt =
                    m_compPropsEditor.BodyHandle().GetString(PropertyNames::kTextContent);
                check(ptxt.find("label") != std::string::npos,
                      "comp2: props persisted on reopen");
            } else {
                check(false, "comp2: props editor missing");
            }
            m_compPropsEditor.Close();
            // JSON 校验失败：应用回调 false 且窗口保持（用户输入不丢）
            {
                if (!m_items.empty()) {
                    selectItem(m_items.front().model->props.id);
                    ShowRawJsonDialog();
                    if (m_jsonEditor.IsOpen() && m_jsonEditor.BodyHandle().IsValid()) {
                        m_jsonEditor.BodyHandle().SetString(
                            PropertyNames::kTextContent, "{bad");
                        check(!m_jsonEditor.ApplyFromBody(),
                              "json: invalid apply returns false");
                        check(m_jsonEditor.IsOpen(), "json: editor stays open on failure");
                        m_jsonEditor.Close();
                    } else {
                        check(false, "json: editor missing");
                    }
                    selectItem("");
                }
            }
            // P109：font-size 占位符——动态行表达式编辑、退出后模板保留（✗）
            {
                std::string fsBid;
                for (auto& it : m_items)
                    if (it.model && it.model->props.type == "button") {
                        fsBid = it.model->props.id;
                        break;
                    }
                if (!fsBid.empty()) {
                    selectItem(fsBid);
                    m_collapsedGroups.erase(u8"字体及阴影");
                    if (ControlModel* bm = findModel(fsBid))
                        bm->props.extended["font-size"] = "{{fontSize}}";
                    rebuildDynamicRows();
                    bool exprRow = false;
                    for (auto& r : m_dynamicRows)
                        if (r.IsValid() &&
                            r.GetType() == PropertyNames::kControlTypeEditBox &&
                            r.GetString(PropertyNames::kTextContent) == "{{fontSize}}")
                            exprRow = true;
                    check(exprRow, "P109: font-size expression row");
                    if (ControlModel* bm = findModel(fsBid))
                        bm->props.extended["visible"] = "{{vis}}";
                    rebuildDynamicRows();
                    bool visExpr = false;
                    for (auto& kv : m_rowPool)
                        if (kv.first == "exprfixed:visible" && kv.second.IsValid() &&
                            kv.second.GetString(PropertyNames::kTextContent) == "{{vis}}")
                            visExpr = true;
                    check(visExpr, "P109: visible direct expression row");
                    // 联动：占位时固定 visible 复选框混合态 + 禁用
                    selectItem("");
                    selectItem(fsBid);
                    check(m_propVisible.GetEnum(PropertyNames::kCheckState) ==
                              PropertyNames::kCheckIndeterminate &&
                          !m_propVisible.GetBool(PropertyNames::kEnabled),
                          "P109: visible fixed checkbox mixed/disabled");
                    // shadow.enabled 组件编辑直接行（模型字符串）
                    if (ControlModel* bm2 = findModel(fsBid))
                        bm2->props.extended["shadow"] = "{{sh}}";
                    rebuildDynamicRows();
                    bool shRow = false;
                    for (auto& kv : m_rowPool)
                        if (kv.first == "exprshadow:enabled" && kv.second.IsValid() &&
                            kv.second.GetString(PropertyNames::kTextContent) == "{{sh}}")
                            shRow = true;
                    check(shRow, "P109: shadow.enabled direct row");
                    // C3：模板事件 _comp_（自动前缀；不生成宿主代码）
                    check(addEventBinding(fsBid, "onClick", "onCompClick"),
                          "C3: template _comp_ event binds");
                    {
                        const ControlModel* bmE = findModel(fsBid);
                        check(bmE && bmE->props.extended.contains("events") &&
                              bmE->props.extended["events"].value("onClick", std::string()) ==
                                  "_comp_onCompClick",
                              "C3: template event prefixed _comp_");
                        bool leaked = false;
                        for (const auto& b : collectEventBindings())
                            if (b.handler.rfind("_comp_", 0) == 0) leaked = true;
                        check(!leaked && buildEventsSourceText().find("_comp_") == std::string::npos,
                              "C3: _comp_ not exported");
                    }
                    // 阴影 offset 模型/序列化（退出重进不丢 ✗）
                    if (ControlModel* bm3 = findModel(fsBid)) {
                        bm3->props.extended["shadow"] = {
                            { "enabled", true },
                            { "offset", { { "x", 1.0f }, { "y", 1.0f } } } };
                        bm3->props.extended["shadow-offset-x"] = 3.0f;
                        bm3->props.extended["shadow-offset-y"] = 4.0f;
                    }
                    {
                        nlohmann::json layS = serializeLayoutJson();
                        nlohmann::json* nS = nullptr;
                        std::function<void(nlohmann::json&)> fnS = [&](nlohmann::json& n) {
                            if (!n.is_object() || nS) return;
                            if (n.value("id", std::string()) == fsBid) { nS = &n; return; }
                            if (n.contains("children") && n["children"].is_array())
                                for (auto& c : n["children"]) fnS(c);
                        };
                        for (auto& c : layS["controls"]) fnS(c);
                        check(nS && nS->contains("shadow") &&
                              (*nS)["shadow"].value("enabled", false) &&
                              (*nS)["shadow"].contains("offset") &&
                              std::fabs((*nS)["shadow"]["offset"].value("x", 0.0f) - 3.0f) < 0.01f &&
                              std::fabs((*nS)["shadow"]["offset"].value("y", 0.0f) - 4.0f) < 0.01f,
                              "P109: shadow offset serialized");
                    }
                    check(!applyRawJsonText("{bad", fsBid, false),
                          "json: invalid apply returns false");
                    // 原始 JSON 路径：font-size 字符串占位可应用（fromJson 保留）
                    {
                        nlohmann::json lay2 = serializeLayoutJson();
                        nlohmann::json* n2 = nullptr;
                        std::function<void(nlohmann::json&)> findN = [&](nlohmann::json& n) {
                            if (!n.is_object() || n2) return;
                            if (n.value("id", std::string()) == fsBid) { n2 = &n; return; }
                            if (n.contains("children") && n["children"].is_array())
                                for (auto& c : n["children"]) findN(c);
                        };
                        for (auto& c : lay2["controls"]) findN(c);
                        if (n2) {
                            (*n2)["font-size"] = "{{fontSize}}";
                            const bool applied = applyRawJsonText(n2->dump(), fsBid, false);
                            check(applied && findModel(fsBid) &&
                                  findModel(fsBid)->props.extended.value(
                                      "font-size", std::string()) == "{{fontSize}}",
                                  "P109: raw JSON font-size survives");
                        } else {
                            check(false, "P109: font-size node missing");
                        }
                    }
                } else {
                    check(false, "P109: template button missing");
                }
            }
            // P110：模板颜色槽取色器表达式模式（allow-expression/color-expression ✗）
            {
                std::string bid;
                for (auto& it : m_items)
                    if (it.model && it.model->props.type == "button") {
                        bid = it.model->props.id;
                        break;
                    }
                if (!bid.empty()) {
                    selectItem(bid);
                    m_collapsedGroups.erase(u8"背景色");   // 展开颜色组（行才建）
                    if (ControlModel* bm = findModel(bid))
                        bm->props.extended["colors"]["background"]["normal"] = "{{bgColor}}";
                    rebuildDynamicRows();
                    bool exprPicker = false;
                    for (auto& r : m_dynamicRows)
                        if (r.IsValid() &&
                            r.GetType() == PropertyNames::kControlTypeColorPicker &&
                            r.GetBool(PropertyNames::kAllowExpression) &&
                            r.GetString(PropertyNames::kColorExpression) == "{{bgColor}}")
                            exprPicker = true;
                    check(exprPicker, "P110: template color picker expression");
                } else {
                    check(false, "P110: template button missing");
                }
            }
            ExitComponentEdit(true);
            check(!IsEditingComponent(), "comp2: exit edit");
            check(m_compBarH == 0.0f, "comp2: second row released");
            check(m_components["TestComp"]["template"]["rect"].value("w", 0.0f) == oldW + 7.0f,
                  "comp2: template updated");
            check(m_components["TestComp"]["props"].contains("label"),
                  "comp2: props stored");
            // C3：实例 _comp_ 事件 → 宿主 handler（模板 key 暴露 + 实例 events 顶层键）
            {
                PlacedControl* inst = nullptr;
                for (auto& it : m_items)
                    if (it.model->props.type == "TestComp") { inst = &it; break; }
                if (inst) {
                    selectItem(inst->model->props.id);
                    refreshEventPanel();
                    bool keyListed = std::find(m_evTypeItems.begin(), m_evTypeItems.end(),
                                               "onCompClick") != m_evTypeItems.end();
                    check(keyListed, "C3: instance event key listed");
                    const std::string iid = inst->model->props.id;
                    check(addInstanceEventBinding(iid, "onCompClick", "onHostCompClick"),
                          "C3: instance event binds host handler");
                    const ControlModel* imE = findModel(iid);
                    check(imE && imE->props.extended.contains("events") &&
                              imE->props.extended["events"].value(
                                  "onCompClick", std::string()) == "onHostCompClick",
                          "C3: instance event stored");
                    const std::string src = buildEventsSourceText();
                    check(src.find("onHostCompClick") != std::string::npos &&
                              src.find("_comp_") == std::string::npos,
                          "C3: host handler exported");
                } else {
                    check(false, "C3: instance for events missing");
                }
            }
            // P109：font-size 占位符保存在模板（序列化不再丢弃 ✗）
            {
                bool fsOk = false;
                std::function<void(const nlohmann::json&)> scan = [&](const nlohmann::json& n) {
                    if (!n.is_object()) return;
                    if (n.value("font-size", std::string()) == "{{fontSize}}") fsOk = true;
                    if (n.contains("font") && n["font"].is_object() &&
                        n["font"].value("size", std::string()) == "{{fontSize}}")
                        fsOk = true;
                    if (n.contains("children") && n["children"].is_array())
                        for (auto& c : n["children"]) scan(c);
                };
                if (m_components.contains("TestComp"))
                    scan(m_components["TestComp"]["template"]);
                check(fsOk, "P109: font-size placeholder saved");
            }
        } else {
            check(false, "comp2: fixture missing");
        }
    }
    // 原始 JSON 重开：滚动复位（防误判"截断" ✗）
    {
        if (!m_items.empty()) {
            selectItem(m_items.front().model->props.id);
            ShowRawJsonDialog();
            if (m_jsonEditor.IsOpen() && m_jsonEditor.BodyHandle().IsValid()) {
                m_jsonEditor.BodyHandle().SetInt(PropertyNames::kScrollY, 1 << 20);
                const int clamped = m_jsonEditor.BodyHandle().GetInt(PropertyNames::kScrollY);
                m_jsonEditor.Close();
                ShowRawJsonDialog();
                const int sy = m_jsonEditor.BodyHandle().IsValid()
                    ? m_jsonEditor.BodyHandle().GetInt(PropertyNames::kScrollY) : -1;
                check(clamped >= 0 && sy == 0, "json: reopen resets scroll");
                m_jsonEditor.Close();
            } else {
                check(false, "json: reopen dialog missing");
            }
            selectItem("");
        } else {
            check(false, "json: reopen fixture missing");
        }
    }
    // 占位符模板保存/打开往返：按钮与占位符均保留（✗）
    {
        const std::string ppath = dir + "/selftest_component_ph.csd";
        if (m_components.contains("TestComp") &&
            m_components["TestComp"]["template"].contains("children") &&
            !m_components["TestComp"]["template"]["children"].empty())
            m_components["TestComp"]["template"]["children"][0]["colors"]["background"]["normal"] =
                "{{bgColor}}";
        const size_t beforeN = m_items.size();
        const bool sOk = SaveProject(ppath);
        NewProject();
        const bool oOk = OpenProject(ppath);
        bool phKept = false;
        if (m_components.contains("TestComp")) {
            std::function<void(const nlohmann::json&)> scan3 = [&](const nlohmann::json& n) {
                if (n.is_object() && n.contains("colors") && n["colors"].contains("background") &&
                    n["colors"]["background"].value("normal", std::string()) == "{{bgColor}}")
                    phKept = true;
                if (n.contains("children") && n["children"].is_array())
                    for (auto& c : n["children"]) scan3(c);
            };
            scan3(m_components["TestComp"]["template"]);
        }
        check(sOk && oOk && m_items.size() == beforeN,
              "comp: save/open with placeholder keeps controls");
        check(phKept, "comp: save/open keeps placeholder color");
    }
    // 原始 JSON 编辑模板按钮颜色为占位符：按钮不丢失、模板保留（✗）
    {
        if (m_components.contains("TestComp") && EnterComponentEdit("TestComp")) {
            std::string bid;
            for (const auto& it : m_items)
                if (it.model->props.type == "button") { bid = it.model->props.id; break; }
            if (!bid.empty()) {
                nlohmann::json lay = serializeLayoutJson();
                nlohmann::json* node = nullptr;
                std::function<nlohmann::json*(nlohmann::json&)> findN =
                    [&](nlohmann::json& n) -> nlohmann::json* {
                        if (n.value("id", std::string()) == bid) return &n;
                        if (n.contains("children") && n["children"].is_array())
                            for (auto& c : n["children"]) if (auto* r = findN(c)) return r;
                        return nullptr;
                    };
                for (auto& c : lay["controls"]) if ((node = findN(c))) break;
                if (node) {
                    (*node)["colors"]["background"]["normal"] = "{{bgColor}}";
                    applyRawJsonText(node->dump(), bid, false);
                }
                bool alive = false;
                for (const auto& it : m_items) if (it.model->props.id == bid) alive = true;
                check(alive, "comp: button survives placeholder JSON edit");
                // 属性面板重建（颜色行刷新）不得把占位符写回 hex（✗）
                selectItem("");
                selectItem(bid);
                bool keptAfterRefresh = false;
                if (const ControlModel* mm = findModel(bid); mm && mm->props.extended.contains("colors")) {
                    const auto& cs = mm->props.extended["colors"];
                    keptAfterRefresh = cs.contains("background") && cs["background"].is_object() &&
                        cs["background"].value("normal", std::string()) == "{{bgColor}}";
                }
                check(keptAfterRefresh, "comp: placeholder survives property refresh");
                ExitComponentEdit(true);
                bool kept2 = false;
                std::function<void(const nlohmann::json&)> scan2 = [&](const nlohmann::json& n) {
                    if (n.is_object() && n.contains("colors") && n["colors"].contains("background") &&
                        n["colors"]["background"].value("normal", std::string()) == "{{bgColor}}")
                        kept2 = true;
                    if (n.contains("children") && n["children"].is_array())
                        for (auto& c : n["children"]) scan2(c);
                };
                scan2(m_components["TestComp"]["template"]);
                check(kept2, "comp: JSON edit placeholder kept in template");
            } else {
                check(false, "comp: template button missing");
                ExitComponentEdit(false);
            }
        } else {
            check(false, "comp: enter for JSON placeholder failed");
        }
    }
    // 组件编辑中整布局 JSON 编辑（无选中）：按钮与占位符保留（✗）
    {
        if (m_components.contains("TestComp") && EnterComponentEdit("TestComp")) {
            nlohmann::json lay = serializeLayoutJson();
            bool seeded = false;
            std::function<void(nlohmann::json&)> seed = [&](nlohmann::json& n) {
                if (n.is_object() && n.value("type", std::string()) == "button") {
                    n["colors"]["background"]["normal"] = "{{bgColor}}";
                    seeded = true;
                    return;
                }
                if (n.contains("children") && n["children"].is_array())
                    for (auto& c : n["children"]) { seed(c); if (seeded) return; }
            };
            for (auto& c : lay["controls"]) { seed(c); if (seeded) break; }
            size_t bn = 0;
            for (const auto& it : m_items) if (it.model->props.type == "button") ++bn;
            if (seeded) applyRawJsonText(lay.dump(), std::string(), true);
            size_t an = 0;
            for (const auto& it : m_items) if (it.model->props.type == "button") ++an;
            check(seeded && bn > 0 && an == bn, "comp: whole-layout JSON edit keeps button");
            ExitComponentEdit(true);
            bool ph = false;
            std::function<void(const nlohmann::json&)> scanp = [&](const nlohmann::json& n) {
                if (n.is_object() && n.contains("colors") && n["colors"].contains("background") &&
                    n["colors"]["background"].value("normal", std::string()) == "{{bgColor}}")
                    ph = true;
                if (n.contains("children") && n["children"].is_array())
                    for (auto& c : n["children"]) scanp(c);
            };
            if (m_components.contains("TestComp")) scanp(m_components["TestComp"]["template"]);
            check(ph, "comp: whole-layout JSON edit keeps placeholder");
        } else {
            check(false, "comp: enter for whole-layout JSON failed");
        }
    }
    // 模板颜色占位符：进入/返回编辑后保持（✗）
    {
        if (m_components.contains("TestComp")) {
            auto& tpl = m_components["TestComp"]["template"];
            nlohmann::json* child = &tpl;
            if (tpl.contains("children") && tpl["children"].is_array() && !tpl["children"].empty())
                child = &tpl["children"][0];
            (*child)["colors"]["background"]["normal"] = "{{bgColor}}";
            check(EnterComponentEdit("TestComp"), "comp: enter for placeholder");
            ExitComponentEdit(true);
            bool kept = false;
            std::function<void(const nlohmann::json&)> scan = [&](const nlohmann::json& n) {
                if (n.is_object() && n.contains("colors") && n["colors"].contains("background") &&
                    n["colors"]["background"].value("normal", std::string()) == "{{bgColor}}")
                    kept = true;
                if (n.contains("children") && n["children"].is_array())
                    for (auto& c : n["children"]) scan(c);
            };
            scan(m_components["TestComp"]["template"]);
            check(kept, "comp: template color placeholder survives edit");
        } else {
            check(false, "comp: placeholder fixture missing");
        }
    }
    // C2：容器根模板内放置（标准控件/组件实例可入容器并可选 ✗）
    {
        std::string pid;
        for (auto& it : m_items) {
            const std::string& tp = it.model->props.type;
            if ((tp == "panel" || tp == "win-frame" || tp == "popup" || tp == "dialog") &&
                it.ctl.IsValid() && !isTabPage(it.model->props.id)) {
                pid = it.model->props.id;
                break;
            }
        }
        if (!pid.empty() && !m_components.contains("ContComp")) {
            selectItem(pid);
            check(createComponentFromSelection("ContComp", pid),
                  "comp2: container template created");
            check(EnterComponentEdit("ContComp"), "comp2: enter container edit");
            if (!m_items.empty()) {
                const std::string rootId = m_items.front().model->props.id;
                const SRect rr = m_items.front().model->props.rect;
                const size_t before = m_items.size();
                placeControl("tBtn", rr.x + 20, rr.y + 20, true);
                check(m_items.size() == before + 1 &&
                      m_items.back().parentId == rootId,
                      "comp2: standard control drops into template root");
                {
                    PlacedControl& nb = m_items.back();
                    float gx = 0, gy = 0;
                    globalOriginOf(nb, gx, gy);
                    const SRect nr = nb.model->props.rect;
                    std::string hit;
                    check(hitTest(gx + nr.w * 0.5f, gy + nr.h * 0.5f, hit) &&
                          hit == nb.model->props.id,
                          "comp2: placed control hit-testable");
                }
                if (m_components.contains("TestComp")) {
                    const size_t before2 = m_items.size();
                    placeControl("TestComp", rr.x + 40, rr.y + 40, true);
                    check(m_items.size() > before2 && !m_selectedId.empty() &&
                          findModel(m_selectedId) &&
                          findModel(m_selectedId)->props.type == "TestComp" &&
                          placedById(m_selectedId) &&
                          placedById(m_selectedId)->parentId == rootId,
                          "comp2: component instance drops into template root");
                    {
                        PlacedControl* nbp = placedById(m_selectedId);
                        if (!nbp) { check(false, "comp2: placed component missing"); }
                        PlacedControl& nb = *nbp;
                        float gx = 0, gy = 0;
                        globalOriginOf(nb, gx, gy);
                        const SRect nr = nb.model->props.rect;
                        std::string hit;
                        check(hitTest(gx + nr.w * 0.5f, gy + nr.h * 0.5f, hit) &&
                              hit == nb.model->props.id,
                              "comp2: nested component hit-testable");
                        check(serializeLayoutJson().dump().find("_compGhost") == std::string::npos,
                              "comp4: template JSON excludes ghosts");
                    }
                }
            }
            ExitComponentEdit(false);   // 丢弃测试改动
        } else {
            check(false, "comp2: container fixture missing");
        }
    }
    // C3：实例 prop 值导出为实例节点顶层键（模板 {{name}} 替换 ✗）
    {
        PlacedControl* inst = nullptr;
        for (auto& it : m_items)
            if (it.model->props.type == "TestComp") { inst = &it; break; }
        if (inst && m_components.contains("TestComp")) {
            inst->model->props.extended["props"]["label"] = "Y";
            nlohmann::json lay = serializeLayoutJson();
            nlohmann::json* node = nullptr;
            std::function<void(nlohmann::json&)> findIt = [&](nlohmann::json& n) {
                if (n.is_object() && n.value("id", "") == inst->model->props.id) {
                    node = &n;
                    return;
                }
                if (n.contains("children") && n["children"].is_array())
                    for (auto& c : n["children"]) findIt(c);
            };
            if (lay.contains("controls") && lay["controls"].is_array())
                for (auto& c : lay["controls"]) findIt(c);
            check(node && node->value("label", "") == "Y" && !node->contains("props"),
                  "comp3: instance props exported as top-level keys");
            inst->model->props.extended["props"].erase("label");
        } else {
            check(false, "comp3: instance missing");
        }
    }
    // 嵌入阻止删除 + 实例 props 动态行
    {
        check(IsComponentName("TestComp") && !IsComponentName("panel"),
              "comp3: component name lookup");
        if (m_components.contains("TestComp") && m_components.contains("ContComp")) {
            const nlohmann::json savedTpl =
                m_components["ContComp"].value("template", nlohmann::json::object());
            if (!m_components["ContComp"]["template"].contains("children") ||
                !m_components["ContComp"]["template"]["children"].is_array())
                m_components["ContComp"]["template"]["children"] = nlohmann::json::array();
            m_components["ContComp"]["template"]["children"].push_back(
                { { "type", "TestComp" }, { "id", "emb" } });
            check(!applyComponentDelete("TestComp"), "comp: delete blocked when embedded");
            check(m_components.contains("TestComp"), "comp: embedded component kept");
            if (m_msgDlg.IsValid()) m_msgDlg.SetBool(PropertyNames::kVisible, 0);
            if (m_aboutPopup.IsValid()) m_aboutPopup.SetBool(PropertyNames::kVisible, 0);
            m_components["ContComp"]["template"] = savedTpl;
        } else {
            check(false, "comp: embed fixture missing");
        }
        PlacedControl* inst = nullptr;
        for (auto& it : m_items)
            if (it.model->props.type == "TestComp") { inst = &it; break; }
        if (inst) {
            selectItem(inst->model->props.id);
            rebuildDynamicRows();
            check(!m_compPropRows.empty(), "comp3: instance props dynamic rows");
            bool idRow = false;
            for (auto& kv : m_rowPool)
                if (kv.first == "comp:id" && kv.second.IsValid() &&
                    kv.second.GetString(PropertyNames::kTextContent) ==
                        inst->model->props.id)
                    idRow = true;
            check(idRow, "comp3: instance id row visible/editable");
        }
    }
    // 组件删除：定义 + 全部实例（可撤销）
    {
        if (m_components.contains("TestComp")) {
            check(applyComponentDelete("TestComp"), "comp: definition deleted");
            check(!m_components.contains("TestComp"), "comp: component removed");
            bool left = false;
            for (auto& it : m_items)
                if (it.model->props.type == "TestComp") left = true;
            check(!left, "comp: instances removed");
            check(Undo(), "comp: delete undoable");
            check(m_components.contains("TestComp"), "comp: undo restores component");
        } else {
            check(false, "comp: delete fixture missing");
        }
    }
    // P0-106：颜色状态缺省回退（引擎已实施 ✗）——新建探针（无显式态）先设自定义 normal
    {
        Control probe = m_viewport ? m_viewport->CreateButton("p106probe", -1000, -1000, 80, 24)
                                   : Control();
        if (probe.IsValid()) {
            const UIColor custom = { 0x12, 0x34, 0x56, 0xFF };
            probe.SetColor(PropertyNames::kBackground, custom);
            const UIColor h = probe.GetColor(PropertyNames::kStateHover);
            const UIColor p = probe.GetColor(PropertyNames::kStatePressed);
            const UIColor d = probe.GetColor(PropertyNames::kStateDisabled);
            check(h.r == custom.r && h.g == custom.g && h.b == custom.b && h.a == custom.a &&
                  p.r == custom.r && p.g == custom.g && p.b == custom.b && p.a == custom.a &&
                  d.r == custom.r && d.g == custom.g && d.b == custom.b && d.a == custom.a,
                  "color: unset states fall back to normal");
            const UIColor hover = { 0xAA, 0xBB, 0xCC, 0xFF };
            probe.SetColor(PropertyNames::kStateHover, hover);
            const UIColor custom2 = { 0x65, 0x43, 0x21, 0xFF };
            probe.SetColor(PropertyNames::kBackground, custom2);
            const UIColor h2 = probe.GetColor(PropertyNames::kStateHover);
            const UIColor p2 = probe.GetColor(PropertyNames::kStatePressed);
            check(h2.r == hover.r && h2.g == hover.g && h2.b == hover.b && h2.a == hover.a &&
                  p2.r == custom2.r && p2.g == custom2.g && p2.b == custom2.b && p2.a == custom2.a,
                  "color: explicit state survives normal change");
            probe.Destroy();
        } else {
            check(false, "color: probe create failed");
        }
    }
    NewProject();
    // P0-108：Binding GetString 长文本读回（8KB，验证新 ABI / 无 256B 截断）
    {
        Control ta = m_ui ? m_ui->CreateTextArea(-1000, -1000, 200, 100) : Control();
        if (ta.IsValid()) {
            std::string longText(8192, 'x');
            longText.front() = 'A';
            longText.back() = 'Z';
            ta.SetString(PropertyNames::kTextContent, longText);
            const std::string back = ta.GetString(PropertyNames::kTextContent);
            check(back.size() == longText.size() && back.front() == 'A' &&
                  back.back() == 'Z',
                  "P108: 8KB text readback");
            ta.Destroy();
        } else {
            check(false, "P108: probe create failed");
        }
    }
    // CR20261117002 残留 3：树模式 → bench → 组件实例 → 普通控件连续切换
    {
        const auto savedGroups = m_collapsedGroups;
        m_collapsedGroups.erase(u8"常规");
        placeControl("tBtn", 200, 200, false);
        const std::string btnId = m_selectedId;
        check(!btnId.empty(), "switch: button fixture");
        check(createComponentFromSelection("SwitchComp") && m_components.contains("SwitchComp"),
              "switch: component fixture");
        if (!btnId.empty() && m_components.contains("SwitchComp")) {
            placeControl("SwitchComp", 420, 200, false);
            const std::string compId = m_selectedId;
            check(!compId.empty(), "switch: component instance");
            selectItem(btnId);
            check(m_propTree.IsValid() && m_propTree.GetBool(PropertyNames::kVisible),
                  "switch: tree visible on normal control");
            check(!m_treeAttachedHandles.empty(), "switch: tree editors attached");
            const size_t treeEditors = m_treeAttachedHandles.size();
            selectBench();
            check(m_propTree.IsValid() && !m_propTree.GetBool(PropertyNames::kVisible),
                  "switch: tree hidden on bench");
            check(m_treeAttachedHandles.empty(), "switch: editors detached on bench");
            selectItem(compId);
            check(!m_propTree.GetBool(PropertyNames::kVisible),
                  "switch: tree hidden on component");
            check(m_treeAttachedHandles.empty(), "switch: editors detached on component");
            selectItem(btnId);
            check(m_propTree.GetBool(PropertyNames::kVisible),
                  "switch: tree visible again");
            check(m_treeAttachedHandles.size() == treeEditors,
                  "switch: editors reattached after roundtrip");
            selectBench();
            selectItem(btnId);
            check(m_propTree.GetBool(PropertyNames::kVisible),
                  "switch: tree stable after second round");
        }
        m_collapsedGroups = savedGroups;
        selectItem("");
    }
    // CR20261126001：槽控件完整属性面板（临时属性对象 + 宿主 JSON 回写）
    {
        selectItem("");
        if (!SelfTestIdOfType("tree-view").empty()) {
            // 复用已有树；否则补一个（自测顺序可能已清理）
        } else {
            placeControl("tTree", 80, 80, false);
        }
        const std::string treeId = SelfTestIdOfType("tree-view");
        ControlModel* host = treeId.empty() ? nullptr : findModel(treeId);
        if (host) {
            host->props.extended["items"] = nlohmann::json::array({
                { { "id", "n1" }, { "label", "node" },
                  { "leadingControl", { { "type", "check-box" },
                                         { "caption", "slot" } } } }
            });
            syncTreeItems(*host);
            selectItem(treeId);
            buildSlotTargets(*host);
            SlotTargetInfo target;
            for (const auto& t : m_slotTargets)
                if (t.kind == "tree" && t.slotKey == "leadingControl") { target = t; break; }
            check(!target.path.empty(), "slot-prop: tree target found");
            check(beginSlotPropEdit(treeId, target), "slot-prop: begin edit");
            check(m_slotPropEditActive && m_selectedId == m_slotPropTempId,
                  "slot-prop: temp selected");
            check(m_slotPropPlaced.ctl.IsValid() && !m_dynamicRows.empty(),
                  "slot-prop: property rows built");
            refreshEventPanel();
            check(m_evType.GetBool(PropertyNames::kEnabled) &&
                      std::find(m_evTypeItems.begin(), m_evTypeItems.end(), "onClick") !=
                          m_evTypeItems.end(),
                  "slot-prop: event panel lists temp slot events");
            check(addEventBinding(m_slotPropTempId, "onClick", "slot_evt"),
                  "slot-prop: temp event binding");
            refreshEventPanel();
            check(std::find(m_evTypeItems.begin(), m_evTypeItems.end(), "onClick") ==
                      m_evTypeItems.end(),
                  "slot-prop: event panel removes bound event");
            host = findModel(treeId);
            bool slotEvOk = false;
            if (host) {
                const auto& items = host->props.extended.value("items", nlohmann::json::array());
                slotEvOk = !items.empty() && items[0].contains("leadingControl") &&
                           items[0]["leadingControl"].contains("events") &&
                           items[0]["leadingControl"]["events"].value("onClick", "") == "slot_evt";
            }
            check(slotEvOk, "slot-prop: slot event synced to host JSON");
            check(buildEventsSourceText().find("void slot_evt") != std::string::npos,
                  "slot-prop: slot event exported");
            check(removeEventBinding(m_slotPropTempId, "onClick"),
                  "slot-prop: temp event unbind");
            refreshEventPanel();
            check(std::find(m_evTypeItems.begin(), m_evTypeItems.end(), "onClick") !=
                      m_evTypeItems.end(),
                  "slot-prop: event panel restores unbound event");
            if (m_slotPropPlaced.model) {
                m_slotPropPlaced.model->props.extended["caption"] = "UI";
                commitUndo("test:slot-prop");
            }
            host = findModel(treeId);
            bool hostJsonOk = false;
            if (host) {
                const auto& items = host->props.extended.value("items", nlohmann::json::array());
                hostJsonOk = !items.empty() && items[0].contains("leadingControl") &&
                             items[0]["leadingControl"].value("caption", "") == "UI";
            }
            check(hostJsonOk, "slot-prop: host slot JSON synced");
            endSlotPropEdit(true);
            check(!m_slotPropEditActive && findModel(treeId) != nullptr,
                  "slot-prop: end edit restores host");

            host = findModel(treeId);
            if (host) {
                auto& items = host->props.extended["items"];
                if (items.is_array() && !items.empty()) {
                    items[0]["leadingControl"] = { { "type", "button" },
                                                    { "caption", "slotBtn" } };
                    syncTreeItems(*host);
                    selectItem(treeId);
                    buildSlotTargets(*host);
                    SlotTargetInfo bt;
                    for (const auto& t : m_slotTargets)
                        if (t.kind == "tree" && t.slotKey == "leadingControl") { bt = t; break; }
                    m_collapsedGroups.insert(u8"背景色");
                    m_collapsedGroups.insert(u8"边框色");
                    m_collapsedGroups.insert(u8"字体及阴影");
                    m_collapsedGroups.insert(u8"内嵌文本");
                    check(beginSlotPropEdit(treeId, bt), "slot-prop: begin button edit");
                    check(m_rowPoolUsed.count("grp:内嵌文本:收") != 0,
                          "slot-prop: embedded group header present");
                    m_collapsedGroups.erase(u8"内嵌文本");
                    rebuildDynamicRows();
                    check(m_rowPoolUsed.count("emb:enum:caption-label:alignment") != 0,
                          "slot-prop: embedded caption-label rows present");
                    m_collapsedGroups.insert(u8"内嵌文本");
                    rebuildDynamicRows();
                    {
                        void* capH = m_slotPropPlaced.ctl.GetPtr(PropertyNames::kCaptionLabel);
                        Control inner = capH ? m_viewport->FromHandle(capH) : Control();
                        check(inner.IsValid(), "slot-prop: button caption-label reachable");
                        if (inner.IsValid()) {
                            const int oldFs = inner.GetInt(PropertyNames::kFontSize);
                            m_slotPropPlaced.ctl.SetInt(PropertyNames::kFontSize, oldFs + 2);
                            check(inner.GetInt(PropertyNames::kFontSize) == oldFs + 2,
                                  "slot-prop: host font-size reaches caption-label");
                            m_slotPropPlaced.ctl.SetInt(PropertyNames::kFontSize, oldFs);
                        }
                        m_collapsedGroups.erase(u8"字体及阴影");
                        rebuildDynamicRows();
                        auto fsIt = m_rowPool.find("nud:font-size");
                        check(fsIt != m_rowPool.end() && fsIt->second.IsValid(),
                              "slot-prop: font-size row available");
                        if (fsIt != m_rowPool.end() && fsIt->second.IsValid() && inner.IsValid()) {
                            const int oldFs = inner.GetInt(PropertyNames::kFontSize);
                            fsIt->second.SetFloat(PropertyNames::kValue, (float)(oldFs + 2));
                            check(inner.GetInt(PropertyNames::kFontSize) == oldFs + 2,
                                  "slot-prop: font-size row reaches caption-label");
                            fsIt->second.SetFloat(PropertyNames::kValue, (float)oldFs);
                        }
                        m_collapsedGroups.insert(u8"字体及阴影");
                        rebuildDynamicRows();
                    }
                    bool colorRowBefore = false;
                    for (auto& r : m_dynamicRows)
                        if (r.IsValid() && r.GetType() == PropertyNames::kControlTypeColorPicker)
                            colorRowBefore = true;
                    check(!colorRowBefore, "slot-prop: color rows lazy until group expanded");
                    m_collapsedGroups.erase(u8"背景色");
                    m_pendingTreeDeltas.insert("pg:背景色");
                    m_pendingPropRowsRebuild = true;
                    processPendingPropRowsRebuild();
                    m_collapsedGroups.erase(u8"边框色");
                    m_pendingTreeDeltas.insert("pg:边框色");
                    m_pendingPropRowsRebuild = true;
                    processPendingPropRowsRebuild();
                    int colorRows = 0, colorAttached = 0, colorVisible = 0;
                    for (auto& r : m_dynamicRows) {
                        if (!r.IsValid() || r.GetType() != PropertyNames::kControlTypeColorPicker)
                            continue;
                        ++colorRows;
                        if (m_treeAttachedHandles.count(r.Handle())) ++colorAttached;
                        if (r.GetBool(PropertyNames::kVisible)) ++colorVisible;
                    }
                    check(colorRows >= 8 && colorAttached == colorRows && colorVisible == colorRows,
                          "slot-prop: button color swatches refresh on group expand");
                    endSlotPropEdit(true);
                    refreshEventPanel();
                    check(m_evHandler.GetString(PropertyNames::kTextContent) != "slot_evt" &&
                              !m_evHandler.GetString(PropertyNames::kTextContent).empty(),
                          "slot-prop: event handler resets after selection change");
                    host = findModel(treeId);
                    if (host) {
                        auto& items2 = host->props.extended["items"];
                        items2[0]["leadingControl"] = {
                            { "type", "button" }, { "caption", "" },
                            { "caption-label", {
                                { "alignment", "top-left" },
                                { "font", { { "size", 22 } } },
                                { "line-height", 30 },
                                { "colors", { { "text", "#FF0000FF" } } }
                            } }
                        };
                        syncTreeItems(*host);
                        selectItem(treeId);
                        buildSlotTargets(*host);
                        SlotTargetInfo et0;
                        for (const auto& t : m_slotTargets)
                            if (t.kind == "tree" && t.slotKey == "leadingControl") { et0 = t; break; }
                        check(beginSlotPropEdit(treeId, et0), "slot-prop: begin empty caption button");
                        void* capH0 = m_slotPropPlaced.ctl.GetPtr(PropertyNames::kCaptionLabel);
                        Control inner0 = capH0 ? m_viewport->FromHandle(capH0) : Control();
                        check(inner0.IsValid() && inner0.GetInt(PropertyNames::kFontSize) == 22 &&
                                  inner0.GetInt(PropertyNames::kLineHeight) == 30 &&
                                  ieqNoCase(inner0.GetEnum(PropertyNames::kAlign), "top-left"),
                              "slot-prop: empty caption nested label replay");
                        if (m_slotPropPlaced.model)
                            m_slotPropPlaced.model->props.extended["caption-label"]["font"]["size"] = 24;
                        commitUndo("test:slot-emb");
                        endSlotPropEdit(true);
                        host = findModel(treeId);
                        bool embHostOk = false;
                        if (host) {
                            const auto& its = host->props.extended.value("items", nlohmann::json::array());
                            embHostOk = !its.empty() && its[0].contains("leadingControl") &&
                                        its[0]["leadingControl"].contains("caption-label") &&
                                        its[0]["leadingControl"]["caption-label"]["font"].value("size", 0) == 24;
                        }
                        check(embHostOk, "slot-prop: empty caption nested label synced");
                        refreshSlotGhosts(treeId);   // 强制按宿主 JSON 重建 ghost，验证回放
                        selectItem(treeId);
                        buildSlotTargets(*host);
                        SlotTargetInfo et1;
                        for (const auto& t : m_slotTargets)
                            if (t.kind == "tree" && t.slotKey == "leadingControl") { et1 = t; break; }
                        check(beginSlotPropEdit(treeId, et1), "slot-prop: reopen empty caption button");
                        void* capH1 = m_slotPropPlaced.ctl.GetPtr(PropertyNames::kCaptionLabel);
                        Control inner1 = capH1 ? m_viewport->FromHandle(capH1) : Control();
                        check(inner1.IsValid() && inner1.GetInt(PropertyNames::kFontSize) == 24,
                              "slot-prop: empty caption nested label rebuild");
                        endSlotPropEdit(true);
                    }
                    host = findModel(treeId);
                    auto& items2 = host->props.extended["items"];
                    items2[0]["editorControl"] = { { "type", "edit-box" },
                                                   { "caption", "edit" } };
                    syncTreeItems(*host);
                    selectItem(treeId);
                    buildSlotTargets(*host);
                    SlotTargetInfo et;
                    for (const auto& t : m_slotTargets)
                        if (t.kind == "tree" && t.slotKey == "editorControl") { et = t; break; }
                    check(!et.path.empty(), "slot-prop: editor target found");
                    check(beginSlotPropEdit(treeId, et), "slot-prop: begin editor edit");
                    check(m_rowPool.count("slottgt:editorWidth") != 0,
                          "slot-prop: target layout rows built");
                    endSlotPropEdit(true);
                }
            }

            if (SelfTestIdOfType("context-menu").empty())
                placeControl("tCtx", 600, 200, false);
            const std::string ctxId = SelfTestIdOfType("context-menu");
            ControlModel* ctx = ctxId.empty() ? nullptr : findModel(ctxId);
            if (ctx) {
                ctx->props.extended["items"] = nlohmann::json::array({
                    { { "caption", "open" },
                      { "leadingControl", { { "type", "label" }, { "caption", "X" } } } }
                });
                syncContextMenuItems(*ctx, nlohmann::json::array());
                selectItem(ctxId);
                buildSlotTargets(*ctx);
                SlotTargetInfo ct;
                for (const auto& t : m_slotTargets)
                    if (t.kind == "context-menu") { ct = t; break; }
                check(!ct.path.empty(), "slot-prop: context target found");
                check(beginSlotPropEdit(ctxId, ct), "slot-prop: begin context edit");
                check(m_slotPropEditActive && !m_dynamicRows.empty(),
                      "slot-prop: context property rows built");
                endSlotPropEdit(true);
            }

            if (SelfTestIdOfType("list-view").empty())
                placeControl("tList", 300, 220, false);
            const std::string listId = SelfTestIdOfType("list-view");
            ControlModel* lv = listId.empty() ? nullptr : findModel(listId);
            if (lv) {
                lv->props.extended["columns"] = nlohmann::json::array({
                    { { "title", "名称" }, { "width", 120.0f } },
                    { { "title", "值" }, { "width", 100.0f } }
                });
                lv->props.extended["rows"] = nlohmann::json::array({
                    { { "id", "r1" }, { "cells", { "Alpha" } },
                      { "cellControls", nlohmann::json::array({
                          { { "col", 0 }, { "layout", "leading" },
                            { "control", { { "type", "button" }, { "caption", "编辑" } } } }
                      }) } }
                });
                syncListColumns(*lv, 0);
                selectItem(listId);
                buildSlotTargets(*lv);
                bool rowLabelOk = false, colLabelOk = false, cellLabelOk = false;
                SlotTargetInfo cl;
                for (const auto& t : m_slotTargets) {
                    if (t.kind == "list-row" && t.label == u8"[行] r0 · leadingControl")
                        rowLabelOk = true;
                    if (t.kind == "list-column" && t.label == u8"[列] c0 · leadingControl")
                        colLabelOk = true;
                    if (t.kind == "list-cell" && t.label == u8"[单元格] r0/c0 · cellControls") {
                        cellLabelOk = true;
                        cl = t;
                    }
                }
                check(rowLabelOk && colLabelOk && cellLabelOk,
                      "slot-prop: list target labels 0-based");
                check(!cl.path.empty(), "slot-prop: list cell target found");
                m_slotHostId = listId;
                refreshSlotKindCombo();
                check(m_slotKindValues.size() == 2 && m_slotKindValues[0] == "leadingControl" &&
                          m_slotKindValues[1] == "cellControls",
                      "slot ui: list kind selector has leading/cell");
                setSlotKindValue("cellControls");
                check(m_slotCellRow.GetBool(PropertyNames::kVisible) &&
                          m_slotCellCol.GetBool(PropertyNames::kVisible) &&
                          m_slotAddBtn.GetRect().y == 194.0f,
                      "slot ui: cell mode shows row/col and moves add button");
                m_slotCellRow.SetFloat(PropertyNames::kValue, 0.0f);
                m_slotCellCol.SetFloat(PropertyNames::kValue, 0.0f);
                SlotTargetInfo actionCell;
                check(currentSlotActionTarget(actionCell) && actionCell.cellCol == 0,
                      "slot ui: cell action target resolves existing cell");
                m_slotCellCol.SetFloat(PropertyNames::kValue, 1.0f);
                check(!currentSlotActionTarget(actionCell),
                      "slot ui: cell action target rejects empty cell");
                setSlotKindValue("leadingControl");
                check(!m_slotCellRow.GetBool(PropertyNames::kVisible) &&
                          m_slotAddBtn.GetRect().y == 146.0f,
                      "slot ui: leading mode hides row/col");
                check(upsertSlotCell(listId, 0, 1, "label"), "slot ui: unified cell add");
                lv = findModel(listId);
                bool cellAdded = false;
                if (lv) {
                    const auto& rows = lv->props.extended.value("rows", nlohmann::json::array());
                    if (rows.is_array() && !rows.empty() && rows[0].contains("cellControls")) {
                        const auto& ccs = rows[0]["cellControls"];
                        cellAdded = ccs.is_array() && ccs.size() == 2 &&
                                    ccs[1].value("col", -1) == 1 &&
                                    ccs[1]["control"].value("type", "") == "label";
                    }
                }
                check(cellAdded, "slot ui: unified cell add writes cellControls");
                setSlotKindValue("cellControls");
                m_slotCellRow.SetFloat(PropertyNames::kValue, 0.0f);
                m_slotCellCol.SetFloat(PropertyNames::kValue, 1.0f);
                SlotTargetInfo addedCell;
                check(currentSlotActionTarget(addedCell) && addedCell.cellCol == 1,
                      "slot ui: cell action target follows row/col after add");
                check(beginSlotPropEdit(listId, addedCell) && m_slotPropEditActive,
                      "slot ui: modify-property path opens added cell");
                endSlotPropEdit(true);
                m_collapsedGroups.insert(u8"内嵌文本");
                check(beginSlotPropEdit(listId, cl), "slot-prop: begin list cell edit");
                check(m_slotPropEditActive && !m_dynamicRows.empty(),
                      "slot-prop: list cell property rows built");
                check(m_rowPoolUsed.count("grp:内嵌文本:收") != 0,
                      "slot-prop: list cell embedded group header");
                m_collapsedGroups.erase(u8"内嵌文本");
                rebuildDynamicRows();
                check(m_rowPoolUsed.count("emb:enum:caption-label:alignment") != 0,
                      "slot-prop: list cell embedded caption-label rows");
                endSlotPropEdit(true);
            }
        } else {
            check(false, "slot-prop: tree host available");
        }
    }
    std::printf("[SELFTEST-IO] pass=%d fail=%d\n", pass, fail);
    return fail == 0;
}

// auto=3 冒烟：放置少量样例控件（预览窗口多实例测试用）
void CanvasPane::SelfTestPlaceSample() {
    NewProject();
    placeControl("tBtn", 200, 150, false);
    placeControl("tLabel", 420, 150, false);
    placeControl("tList", 300, 350, false);
    placeControl("tStatus", 200, 500, false);
    placeControl("tImage", 700, 150, false);
    placeControl("tAni", 700, 350, false);
    placeControl("tMenu", 200, 60, false);
    placeControl("tTabs", 900, 500, false);   // P0-96 预览拖拽旗标联测（模型置可重排）
    // 预览冒烟数据（用户场景回归）：StatusBar **仅设 hover**（部分对象语义——引擎
    // 曾把未给出的 normal 重置为黑，构造缺省 VSCode 蓝丢失；P0-74④ 修复后应保持蓝）
    for (auto& it : m_items) {
        if (it.model->props.type == "status-bar")
            writeColorSlotTo(it.model->props.id, "background.hover", "background", UIColor{0, 255, 0, 255});
    }
    // P0-96：Tab 模型置可重排（序列化自动补 draggable/droppable——预览端到端联测）
    for (auto& it : m_items)
        if (it.model->props.type == "tab-control")
            it.model->props.extended[PropertyNames::kReorderable] = true;
    // 菜单栏 pressed 色（用户问题 2：预览态生效回归）
    for (auto& it : m_items)
        if (it.model->props.type == "menu-bar")
            writeColorSlotTo(it.model->props.id, "background.pressed", "background",
                             UIColor{255, 128, 0, 255});
    // 资源 provider 挂载回归（用户实测口径：test=引擎样例目录；svg 图 + jsonc 动画。
    // 帧注册覆盖两种 src：资产相对键（先资源根）与 jsonc 相对（次 jsonc 目录）——
    // 决定性用例（src 仅 jsonc 目录存在）曾验证通过，用例文件在 Temp/ani_test）
    m_resourceProviders.push_back(
        { "test", "D:/GitSpace/UIControls/subModules/assets/animations/bombBlock" });
    refreshResourceList();
    mountResourceProviders();   // 设计器画布同步挂载（编辑态 provider 引用回归）
    for (auto& it : m_items) {
        if (it.model->props.type == "image")
            writeStringPropTo(it.model->props.id, "image", "provider:test/bomb.svg");
        if (it.model->props.type == "animation")
            writeStringPropTo(it.model->props.id, "path", "provider:test/bombBlock.jsonc");
    }
    // 画布背景灰（#C0C0C0FF——用户问题 1 实测值）
    m_benchBg = UIColor{0xC0, 0xC0, 0xC0, 255};
    applyBenchBackground();
}

std::string CanvasPane::SelfTestIdOfType(const std::string& type) const {
    for (auto& it : m_items)
        if (it.model->props.type == type) return it.model->props.id;
    return std::string();
}

// 新建（清空画布 + 解绑项目路径 + 缺省画布尺寸 + 清资源）
void CanvasPane::NewProject() {
    if (IsEditingComponent()) {
        setStatusHint(u8"组件编辑中：请先返回画布");
        return;
    }
    clearCanvas();
    m_components = nlohmann::json::object();   // 组件系统：新工程无组件定义 ✗
    m_contextMenuTargets.clear();
    m_theme = nlohmann::json::object();        // 新工程无全局主题
    syncToolboxComponents();
    m_handlerBodies.clear();   // F4.6：新工程无事件代码 ✗
    m_handlerIncludes = "#include <stdio.h>";   // F4.6：常用 printf 缺省可用 ✗
    m_benchId.clear();
    ensureBenchId();   // P0-112：新工程预置 bench id ✗
    SetCanvasSize(1280.0f, 800.0f);
    m_resourceProviders.clear();
    refreshResourceList();
    mountResourceProviders();
    m_projectPath.clear();
    resetUndo();   // F2.5：新建 = 新撤销基线
    setStatusHint(u8"已新建项目");
}

// ── 资源面板（布局级 resourceProviders）──

void CanvasPane::SetResourcePanel(Control list) {
    m_resList = list;
    if (m_resList.IsValid())
        m_resList.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event&) {
            std::string n, p;   // 选中行 → 状态栏显示全路径（列宽有限）
            if (SelectedResourceProvider(n, p)) setStatusHint(u8"资源：" + n + " = " + p);
        });
    refreshResourceList();
    mountResourceProviders();
}

// 列表重填（列已在 main_layout.json 声明：名称/路径；行 id rp_i）。
// 注：C ABI RemoveRow 恒返回 1（不反映越界）——按记账行数移除，禁用 while 探测。
void CanvasPane::refreshResourceList() {
    if (!m_resList.IsValid() || !m_ui) return;
    for (int i = m_resRows - 1; i >= 0; --i) m_ui->ListViewRemoveRow(m_resList, i);
    for (size_t i = 0; i < m_resourceProviders.size(); ++i) {
        std::vector<std::string> cells = { m_resourceProviders[i].first,
                                           m_resourceProviders[i].second };
        m_ui->ListViewAddRow(m_resList, "rp_" + std::to_string(i), cells);
    }
    m_resRows = (int)m_resourceProviders.size();
}

// 插入（App 弹窗收集名称+目录后调用）：非空 + 名称唯一校验 → 入列 + 刷新 + 挂载
bool CanvasPane::AddResourceProvider(const std::string& name, const std::string& path) {
    if (name.empty() || path.empty()) {
        setStatusHint(u8"资源添加失败：名称/路径为空");
        return false;
    }
    for (const auto& rp : m_resourceProviders)
        if (rp.first == name) {
            setStatusHint(u8"资源名重复：" + name + u8"（未添加）");
            return false;
        }
    m_resourceProviders.push_back({ name, path });
    refreshResourceList();
    mountResourceProviders();
    setStatusHint(u8"已添加资源：" + name + " = " + path);
    std::printf("[CanvasPane] resource provider added: %s = %s\n", name.c_str(), path.c_str());
    return true;
}

// 选中行（App 弹窗回填用）
bool CanvasPane::SelectedResourceProvider(std::string& name, std::string& path) const {
    if (!m_resList.IsValid()) return false;
    const int idx = m_resList.GetInt(PropertyNames::kSelectedIndex);
    if (idx < 0 || idx >= (int)m_resourceProviders.size()) return false;
    name = m_resourceProviders[(size_t)idx].first;
    path = m_resourceProviders[(size_t)idx].second;
    return true;
}

// 修改选中行：非空 + 名称唯一（排除自身）→ 更新 + 刷新 + 挂载
bool CanvasPane::UpdateSelectedResourceProvider(const std::string& name, const std::string& path) {
    if (!m_resList.IsValid() || !m_ui) return false;
    const int idx = m_resList.GetInt(PropertyNames::kSelectedIndex);
    if (idx < 0 || idx >= (int)m_resourceProviders.size()) {
        setStatusHint(u8"请先在资源列表中选择要修改的条目");
        return false;
    }
    if (name.empty() || path.empty()) {
        setStatusHint(u8"资源修改失败：名称/路径为空");
        return false;
    }
    for (size_t i = 0; i < m_resourceProviders.size(); ++i)
        if ((int)i != idx && m_resourceProviders[i].first == name) {
            setStatusHint(u8"资源名重复：" + name + u8"（未修改）");
            return false;
        }
    m_resourceProviders[(size_t)idx] = { name, path };
    refreshResourceList();
    mountResourceProviders();
    setStatusHint(u8"已修改资源：" + name + " = " + path);
    return true;
}

// 删除（列表选中行）
void CanvasPane::RemoveSelectedResourceProvider() {
    if (!m_resList.IsValid() || !m_ui) return;
    const int idx = m_resList.GetInt(PropertyNames::kSelectedIndex);
    if (idx < 0 || idx >= (int)m_resourceProviders.size()) {
        setStatusHint(u8"请先在资源列表中选择要删除的条目");
        return;
    }
    const std::string name = m_resourceProviders[(size_t)idx].first;
    m_resourceProviders.erase(m_resourceProviders.begin() + idx);
    refreshResourceList();
    mountResourceProviders();
    setStatusHint(u8"已删除资源：" + name);
}

// 设计态挂载：经 LoadLayout 顶层 resourceProviders（引擎 mountPath 懒加载；
// 无独立运行时挂载 API——布局挂载路径无 controls 亦执行）。
// 空列表跳过：无挂载语义，且部分布局会触发 LayoutParser 解析错误噪音（启动/打开日志干扰排障）
void CanvasPane::mountResourceProviders() {
    if (!m_viewport) return;
    if (m_resourceProviders.empty()) return;
    nlohmann::json j;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& rp : m_resourceProviders)
        arr.push_back({ { "name", rp.first }, { "path", rp.second } });
    j["resourceProviders"] = std::move(arr);
    m_viewport->LoadLayout(j.dump());
}

// 状态栏右段：缩放/设计尺寸/控件数/网格（缩放/画布尺寸/网格开关/增删控件时刷新）。
void CanvasPane::refreshStatusRight() {
    std::string txt = u8"缩放 " + std::to_string((int)std::lround(m_zoom * 100.0f)) + "%"
                    + u8"  |  画布 " + std::to_string((int)m_designW) + u8"×"
                    + std::to_string((int)m_designH)
                    + u8"  |  控件 " + std::to_string([this]() {
                        int n = 0;
                        for (const auto& it : m_items)
                            if (!it.model->props.extended.contains("_compGhost")) ++n;
                        return n;
                    }())
                    + u8"  |  网格 " + (m_gridVisible ? u8"开" : u8"关");
    writeStatusItem("statusRight", txt);
}

// P1 预览模式：设计器交互整体关闭（控件交互由引擎子视口事件驱动——ProcessViewportEvents
// 常开）；进入清选择/去网格线/清放置与拖动状态；退出恢复网格并重写放置目标提示。
void CanvasPane::SetPreviewMode(bool on) {
    if (m_previewMode == on) return;
    if (on && m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    m_previewMode = on;
    if (on) {
        clearAllStatePreviews();              // P0-114：预览态用控件真实状态 ✗
        selectItem("");                       // 清选择（手柄/次级外框隐藏）
        if (m_alignV.IsValid()) m_alignV.SetBool(PropertyNames::kVisible, 0);
        if (m_alignH.IsValid()) m_alignH.SetBool(PropertyNames::kVisible, 0);
        m_pendingPlaceTool.clear();
        if (m_dragGhost.IsValid()) { m_dragGhost.Destroy(); m_dragGhost = Control(); }
        m_dragId.clear();
        m_dragParentId.clear();
        m_dragCtl = Control();
        m_groupDrag = false;
        m_groupEntries.clear();
        m_bandActive = false;
        if (m_bandRect.IsValid()) m_bandRect.SetBool(PropertyNames::kVisible, 0);
        m_mouseWasDown = false;
        m_gridVisibleSaved = m_gridVisible;
        SetGridVisible(false);                // 白纸无网格线（复用网格开关瓦片机制）
        setStatusHint(u8"预览模式（F5 或工具栏退出）");
    } else {
        SetGridVisible(m_gridVisibleSaved);
        refreshPlaceTargetHint();
    }
}

// 画布控件增删/选中 → 树同步（编程式，触发 select 回调被 m_treeSync 抑制）。
// tvTree 在主实例，经 m_ui 成员方法操作。
void CanvasPane::syncTreeAdd(const std::string& parentId, const std::string& id,
                             const std::string& label) {
    if (m_ghostBuilding) return;   // C4：幽灵控件不进控件树 ✗
    if (!m_canvasTree.IsValid() || !m_ui) return;
    m_treeSync = true;
    // P1-a 层级：容器子控件挂到父控件节点下（顶层挂画布根节点）
    m_ui->TreeViewAddNode(m_canvasTree, parentId.empty() ? kBenchTreeNode : parentId, id, label);
    m_treeSync = false;
}

void CanvasPane::syncTreeRemove(const std::string& id) {
    if (m_ghostBuilding) return;   // C4：幽灵控件不进控件树 ✗
    if (!m_canvasTree.IsValid() || !m_ui) return;
    m_treeSync = true;
    m_ui->TreeViewRemoveNode(m_canvasTree, id);
    m_treeSync = false;
}

void CanvasPane::syncTreeRename(const std::string& id, const std::string& label) {
    if (m_ghostBuilding) return;   // C4：幽灵控件不进控件树 ✗
    if (!m_canvasTree.IsValid() || !m_ui) return;
    m_treeSync = true;
    m_ui->TreeViewSetNodeLabel(m_canvasTree, id, label);
    m_treeSync = false;
}

// 控件 id 重命名（用户需求：代码引用）——模型/引用/引擎注册/锚定父/控件树 全链更新。
// 引擎 id 表：空串注册=移除该控件全部 id（CABI SetControlId 语义）→ 再注册新 id。
// 控件 id 行：提交待改名（切换选中/回车/空闲到期调用）；失败还原行显示
static bool wordBoundaryAt(const std::string& text, size_t pos, size_t len) {
    const bool leftOk = pos == 0 ||
        !(std::isalnum((unsigned char)text[pos - 1]) || text[pos - 1] == '_');
    const size_t e = pos + len;
    const bool rightOk = e >= text.size() ||
        !(std::isalnum((unsigned char)text[e]) || text[e] == '_');
    return leftOk && rightOk;
}

static int countWordRefs(const std::string& text, const std::string& word) {
    if (word.empty()) return 0;
    int n = 0;
    size_t pos = 0;
    while ((pos = text.find(word, pos)) != std::string::npos) {
        if (wordBoundaryAt(text, pos, word.size())) ++n;
        pos += word.size();
    }
    return n;
}

static std::string replaceWordRefs(const std::string& text, const std::string& oldId,
                                   const std::string& newId, int& n) {
    if (oldId.empty()) return text;
    std::string out;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t p = text.find(oldId, pos);
        if (p == std::string::npos) { out += text.substr(pos); break; }
        out += text.substr(pos, p - pos);
        if (wordBoundaryAt(text, p, oldId.size())) {
            out += newId;
            ++n;
        } else {
            out += oldId;
        }
        pos = p + oldId.size();
    }
    return out;
}

int CanvasPane::countHandlerRefs(const std::string& oldId) const {
    int n = 0;
    for (const auto& [h, body] : m_handlerBodies) n += countWordRefs(body, oldId);
    n += countWordRefs(m_handlerIncludes, oldId);
    return n;
}

int CanvasPane::replaceHandlerRefs(const std::string& oldId, const std::string& newId) {
    int n = 0;
    for (auto& [h, body] : m_handlerBodies)
        body = replaceWordRefs(body, oldId, newId, n);
    m_handlerIncludes = replaceWordRefs(m_handlerIncludes, oldId, newId, n);
    return n;
}

void CanvasPane::ensureIdConfirmDialog() {
    if (m_idDlg.IsValid() || !m_ui) return;
    m_idDlg = m_ui->CreateDialog(u8"同步修改代码", u8"仅改名", 0, 0, 620, 200);
    if (!m_idDlg.IsValid()) return;
    m_idDlg.SetBool("close-on-click-outside", 0);   // 防触发点击/其它浮层误关（误判仅改名 ✗）
    m_idDlgLabel = m_ui->CreateLabel(u8"", 15.0f, 20, 28, 580, 90);
    if (m_idDlgLabel.IsValid()) {
        m_idDlgLabel.SetBool(PropertyNames::kVisible, 1);
        m_idDlg.AddChild(m_idDlgLabel);
    }
    m_idDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
        if (!m_idConfirmAwaiting) return;   // 预创建/被其它浮层关闭 → 忽略 ✗
        m_idConfirmAwaiting = false;
        m_idApplyOld = m_idConfirmOld;
        m_idApplyNew = m_idConfirmNew;
        m_idApplyReplace = (e.GetCloseResult() == 1);   // 1=同步；2/X/ESC=仅改名
        m_idApplyPending = true;
    });
    m_idDlg.SetBool(PropertyNames::kVisible, 0);   // 预创建后立即隐藏（Startup 不显示 ✗）
}

void CanvasPane::showIdRenameConfirm(int refs, const std::string& oldId,
                                     const std::string& newId) {
    if (!m_ui) return;
    m_idConfirmOld = oldId;
    m_idConfirmNew = newId;
    ensureIdConfirmDialog();
    if (!m_idDlg.IsValid()) return;
    m_idConfirmAwaiting = true;
    std::string msg = u8"发现 " + std::to_string(refs) + u8" 处 handler 代码引用旧 id：\n" +
                      oldId + u8"\n是否一并替换为 " + newId +
                      u8"？\n（替换与改名可一次撤销）";
    if (m_idDlgLabel.IsValid())
        m_idDlgLabel.SetString(PropertyNames::kCaption, wrapDialogText(msg, 44));
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    m_idDlg.SetRect(std::floor((rr.w - 620.0f) * 0.5f),
                    std::floor((rr.h - 200.0f) * 0.5f), 620.0f, 200.0f);
    m_idDlg.SetBool(PropertyNames::kVisible, 0);
    m_idDlg.SetBool(PropertyNames::kVisible, 1);
    // “同步修改代码”较长：加宽确认按钮，取消按钮左移避免重叠
    if (void* ch = m_idDlg.GetPtr(PropertyNames::kConfirmButton)) {
        Control cb = m_ui->FromHandle(ch);
        if (cb.IsValid()) {
            UIRect r = cb.GetRect();
            cb.SetRect(r.x - 60.0f, r.y, 140.0f, r.h);
        }
    }
    if (void* ch = m_idDlg.GetPtr(PropertyNames::kCancelButton)) {
        Control cb = m_ui->FromHandle(ch);
        if (cb.IsValid()) {
            UIRect r = cb.GetRect();
            cb.SetRect(r.x - 60.0f, r.y, r.w, r.h);
        }
    }
}

void CanvasPane::processIdApply() {
    if (!m_idApplyPending) return;
    m_idApplyPending = false;
    const std::string oldId = m_idApplyOld;
    const std::string newId = m_idApplyNew;
    const bool replace = m_idApplyReplace;
    m_idApplyOld.clear();
    m_idApplyNew.clear();
    m_idApplyReplace = false;
    if (oldId.empty() || newId.empty()) return;
    if (!renameControlId(oldId, newId)) {
        setStatusHint(u8"id 未修改（空/重复/含空白/保留键）：" + newId);
        rebuildDynamicRows();
        return;
    }
    const int n = replace ? replaceHandlerRefs(oldId, newId) : 0;
    commitUndo("id:rename");   // 改名 + 代码替换为同一撤销步 ✓
    rebuildDynamicRows();
    refreshEventPanel();
    if (replace && n > 0)
        setStatusHint(u8"控件 id 已改为：" + newId + u8"；已替换 " + std::to_string(n) +
                      u8" 处 handler 代码引用（可撤销）");
    else
        setStatusHint(u8"控件 id 已改为：" + newId + u8"（仅改名；代码引用未替换）");
}

void CanvasPane::commitPendingIdRename() {
    if (!m_idRenamePending) return;
    m_idRenamePending = false;
    const std::string target = m_idRenameTarget;
    const std::string text = m_idRenameText;
    m_idRenameTarget.clear();
    m_idRenameText.clear();
    ControlModel* m = findModel(target);
    if (!m || text == m->props.id) return;
    const int refs = countHandlerRefs(target);
    if (refs > 0) {
        // 不在 UpdateViewport 链路内建窗；延迟到 tickInput（首次修改稳定 ✗）
        m_idConfirmPendingOld = target;
        m_idConfirmPendingNew = text;
        m_idConfirmPendingRefs = refs;
        m_idConfirmShowPending = true;
        return;
    }
    if (!renameControlId(target, text)) {
        setStatusHint(u8"id 未修改（空/重复/含空白/保留键）：" + text);
        rebuildDynamicRows();   // 行刷新还原为当前 id
    } else {
        commitUndo("id:rename");   // F2.5：重命名为独立撤销步
    }
}

bool CanvasPane::renameControlId(const std::string& oldId, std::string newId) {
    if (newId == oldId) return true;
    const auto b = newId.find_first_not_of(" \t");
    const auto e2 = newId.find_last_not_of(" \t");
    newId = (b == std::string::npos) ? std::string() : newId.substr(b, e2 - b + 1);
    if (newId.empty()) return false;
    if (newId == kBenchTreeNode) return false;   // 树根节点内部键保留
    for (char c : newId)
        if (std::isspace((unsigned char)c)) return false;   // 含内部空白不允许（代码引用友好）
    ControlModel* m = findModel(oldId);
    PlacedControl* pc = placedById(oldId);
    if (!m || !pc) return false;
    for (auto& it : m_items)
        if (it.model && it.model->props.id == newId) return false;   // 重复
    // 锚定/底拉伸父容器：child-id 若指向旧 id → 换新（需在改 id 前判断）
    Control anchorPar = anchorParentOf(*pc);
    const bool anchorWas = anchorPar.IsValid() &&
        anchorPar.GetString(PropertyNames::kChildTargetId) == oldId;
    // 1) 模型 id + 引用（子 parentId / tabs page-id）
    m->props.id = newId;
    for (auto& it : m_items) {
        if (it.parentId == oldId) it.parentId = newId;
        auto& ex = it.model->props.extended;
        if (ex.contains("tabs") && ex["tabs"].is_array())
            for (auto& t : ex["tabs"])
                if (t.is_object() && t.value("page-id", "") == oldId) t["page-id"] = newId;
    }
    if (m_placeTargetId == oldId) m_placeTargetId = newId;
    for (auto& [menuId, targetId] : m_contextMenuTargets)
        if (targetId == oldId) targetId = newId;
    if (m_selectedId == oldId) m_selectedId = newId;
    for (auto& s : m_selIds) if (s == oldId) s = newId;
    // 2) 引擎 id 注册（清旧 + 注册新；子视口实例表——与放置注册同一通道）
    if (m_viewport && pc->ctl.IsValid()) {
        m_viewport->SetControlId(pc->ctl, "");
        m_viewport->SetControlId(pc->ctl, newId);
    }
    // 3) 锚定父 child-id 同步
    if (anchorWas) anchorPar.SetString(PropertyNames::kChildTargetId, newId);
    // 4) 控件树：节点 id 即控件 id——移除根节点（连带子树）→ 按原顺序重建
    if (m_canvasTree.IsValid() && m_ui) {
        const std::string rootParent = pc->parentId;
        std::vector<const PlacedControl*> sub;
        sub.push_back(pc);
        std::function<void(const std::string&)> collect = [&](const std::string& pid) {
            for (auto& it : m_items)
                if (it.parentId == pid) {
                    sub.push_back(&it);
                    collect(it.model->props.id);
                }
        };
        collect(newId);
        m_treeSync = true;
        m_ui->TreeViewRemoveNode(m_canvasTree, oldId);
        for (const PlacedControl* sp : sub) {
            const std::string cap = sp->model->props.extended.value("caption", std::string());
            const std::string par = sp == pc ? rootParent : sp->parentId;
            m_ui->TreeViewAddNode(m_canvasTree, par.empty() ? kBenchTreeNode : par,
                                  sp->model->props.id, cap + " " + sp->model->props.id);
        }
        m_treeSync = false;
        syncTreeSelection();
    }
    // 5) 序号防撞：新 id 形如 "xxx_N" 时抬高生成序号（避免后续放置再撞）
    {
        const auto us = newId.find_last_of('_');
        if (us != std::string::npos && us + 1 < newId.size()) {
            try {
                const int n = std::stoi(newId.substr(us + 1));
                if (n > m_seq) m_seq = n;
            } catch (...) {}
        }
    }
    refreshEventPanel();   // 事件栏显示新 id
    int codeRefs = 0;
    for (const auto& [h, body] : m_handlerBodies) {
        size_t pos = 0;
        while ((pos = body.find(oldId, pos)) != std::string::npos) {
            ++codeRefs;
            pos += oldId.size();
        }
    }
    if (m_handlerIncludes.find(oldId) != std::string::npos) ++codeRefs;
    for (const auto& it : m_items) {
        if (!it.model) continue;
        const auto& ev = it.model->props.extended.value("events", nlohmann::json::object());
        if (!ev.is_object()) continue;
        for (auto e = ev.begin(); e != ev.end(); ++e)
            if (e.value().is_string() &&
                e.value().get<std::string>().find(oldId) != std::string::npos)
                ++codeRefs;
    }
    if (codeRefs > 0)
        setStatusHint(u8"控件 id 已改为：" + newId + u8"；handler 代码/事件名中仍有 " +
                      std::to_string(codeRefs) + u8" 处旧 id 引用，请手动同步");
    else
        setStatusHint(u8"控件 id 已改为：" + newId);
    return true;
}

// ─────────────────────────── 事件面板（F4） ───────────────────────────
bool CanvasPane::isValidIdentifier(const std::string& name) const {
    if (name.empty()) return false;
    if (!(std::isalpha((unsigned char)name[0]) || name[0] == '_')) return false;
    for (char c : name)
        if (!(std::isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

static bool parseMenuPath(const std::string& path, int& menuIndex, std::vector<int>& idx) {
    if (path.rfind("menu:", 0) != 0) return false;
    const char* p = path.c_str() + 5;
    char* e = nullptr;
    long menu = std::strtol(p, &e, 10);
    if (e == p || menu < 0) return false;
    menuIndex = (int)menu;
    idx.clear();
    p = e;
    while (*p) {
        if (*p != '/') return false;
        ++p;
        e = nullptr;
        long v = std::strtol(p, &e, 10);
        if (e == p || v < 0) return false;
        idx.push_back((int)v);
        p = e;
    }
    return true;
}

static const nlohmann::json* menuItemAtPath(const nlohmann::json& menus, const std::string& path) {
    int mi = 0;
    std::vector<int> idx;
    if (!parseMenuPath(path, mi, idx) || idx.empty()) return nullptr;
    if (!menus.is_array() || mi < 0 || mi >= (int)menus.size()) return nullptr;
    const nlohmann::json* cur = &menus[(size_t)mi];
    if (!cur->is_object() || !cur->contains("items") || !(*cur)["items"].is_array()) return nullptr;
    for (size_t k = 0; k < idx.size(); ++k) {
        const auto& items = (*cur)["items"];
        if (!items.is_array() || idx[k] < 0 || idx[k] >= (int)items.size()) return nullptr;
        cur = &items[(size_t)idx[k]];
        if (!cur->is_object()) return nullptr;
        if (k + 1 < idx.size()) {
            if (!cur->contains("items") || !(*cur)["items"].is_array()) return nullptr;
        }
    }
    return cur;
}

bool CanvasPane::isHandlerNameUnique(const std::string& name,
                                     const std::string& excludeMenuPath) const {
    for (const auto& it : m_items) {
        const auto& ev = it.model->props.extended.value("events", nlohmann::json::object());
        if (ev.is_object()) {
            for (auto e = ev.begin(); e != ev.end(); ++e)
                if (e.value().is_string() && e.value().get<std::string>() == name) return false;
        }
        if (isFlatItemType(it.model->props.type)) {
            const auto& items = it.model->props.extended.value("items", nlohmann::json::array());
            if (items.is_array()) {
                for (int i = 0; i < (int)items.size(); ++i) {
                    if (!items[(size_t)i].is_object() || items[(size_t)i].value("type", "") == "separator") continue;
                    const std::string path = std::string(it.model->props.type == "status-bar" ? "status" : "ctx") + ":" + std::to_string(i);
                    if (path == excludeMenuPath) continue;
                    if (items[(size_t)i].contains("events") && items[(size_t)i]["events"].is_object()) {
                        const auto& ie = items[(size_t)i]["events"];
                        if (ie.value("onClick", std::string()) == name) return false;
                    }
                }
            }
        }
        const auto& menus = it.model->props.extended.value("menus", nlohmann::json::object());
        if (!menus.is_array()) continue;
        std::function<bool(const nlohmann::json&, const std::string&)> has =
            [&](const nlohmann::json& items, const std::string& base) -> bool {
                if (!items.is_array()) return false;
                for (size_t i = 0; i < items.size(); ++i) {
                    const auto& item = items[i];
                    if (!item.is_object()) continue;
                    const std::string path = base + "/" + std::to_string(i);
                    if (path != excludeMenuPath && item.contains("events") && item["events"].is_object()) {
                        const auto& ie = item["events"];
                        for (auto e = ie.begin(); e != ie.end(); ++e)
                            if (e.value().is_string() && e.value().get<std::string>() == name) return true;
                    }
                    if (item.contains("items") && has(item["items"], path)) return true;
                }
                return false;
            };
        for (size_t mi = 0; mi < menus.size(); ++mi) {
            const auto& mn = menus[mi];
            if (mn.is_object() && mn.contains("items") &&
                has(mn["items"], "menu:" + std::to_string(mi))) return false;
        }
    }
    // 声明式槽控件 events 也占用 handler 名（导出 events.c 会生成同名函数）
    std::function<bool(const nlohmann::json&)> slotHasName =
        [&](const nlohmann::json& j) -> bool {
        if (j.is_object()) {
            if (j.contains("type") && j["type"].is_string() &&
                j.contains("events") && j["events"].is_object()) {
                for (auto e = j["events"].begin(); e != j["events"].end(); ++e)
                    if (e.value().is_string() && e.value().get<std::string>() == name)
                        return true;
            }
            for (auto e = j.begin(); e != j.end(); ++e) {
                if (e.key() == "events" || e.key() == "page" || e.key() == "children")
                    continue;
                if (slotHasName(e.value())) return true;
            }
        } else if (j.is_array()) {
            for (const auto& v : j)
                if (slotHasName(v)) return true;
        }
        return false;
    };
    for (const auto& it : m_items)
        if (slotHasName(it.model->props.extended)) return false;
    if (m_slotPropEditActive && m_slotPropPlaced.model &&
        slotHasName(m_slotPropPlaced.model->props.extended)) return false;
    return true;
}

std::string CanvasPane::suggestHandlerName(const std::string& ctrlId,
                                           const std::string& jsonEvent) const {
    std::string base = "on";   // on + Capitalize(id) + "_" + 事件后缀（onClick → Click）
    bool up = true;
    for (char c : ctrlId) {
        if (!std::isalnum((unsigned char)c)) { up = true; continue; }
        base += up ? (char)std::toupper((unsigned char)c) : c;
        up = false;
    }
    base += "_";
    base += (jsonEvent.size() > 2) ? jsonEvent.substr(2) : jsonEvent;
    if (isHandlerNameUnique(base)) return base;
    for (int n = 2;; ++n) {
        const std::string cand = base + std::to_string(n);
        if (isHandlerNameUnique(cand)) return cand;
    }
}

std::string CanvasPane::suggestMenuHandlerName(const std::string& ctrlId,
                                               const std::string& menuPath) const {
    std::string caption;
    for (const auto& it : m_items) {
        if (it.model->props.id != ctrlId) continue;
        const auto& menus = it.model->props.extended.value("menus", nlohmann::json::object());
        if (const nlohmann::json* item = menuItemAtPath(menus, menuPath))
            caption = item->value("caption", std::string());
        break;
    }
    std::string base = "on";
    bool up = true;
    for (char c : ctrlId) {
        if (!std::isalnum((unsigned char)c)) { up = true; continue; }
        base += up ? (char)std::toupper((unsigned char)c) : c;
        up = false;
    }
    base += "_";
    std::string cap;
    for (char c : caption) {
        if (!std::isalnum((unsigned char)c)) continue;
        cap += (char)std::tolower((unsigned char)c);
    }
    if (cap.empty()) cap = "item";
    if (!cap.empty()) cap[0] = (char)std::toupper((unsigned char)cap[0]);
    base += cap + "_Click";
    if (isHandlerNameUnique(base, menuPath)) return base;
    for (int n = 2;; ++n) {
        const std::string cand = base + std::to_string(n);
        if (isHandlerNameUnique(cand, menuPath)) return cand;
    }
}

std::string CanvasPane::menuItemHandlerAt(const std::string& path) const {
    for (const auto& it : m_items) {
        if (it.model->props.id != m_selectedId) continue;
        const auto& menus = it.model->props.extended.value("menus", nlohmann::json::object());
        const nlohmann::json* item = menuItemAtPath(menus, path);
        if (!item || !item->is_object() || !item->contains("events") || !(*item)["events"].is_object())
            return std::string();
        const auto& ev = (*item)["events"];
        return ev.value("onClick", std::string());
    }
    return std::string();
}

bool CanvasPane::addEventBinding(const std::string& ctrlId, const std::string& jsonEvent,
                                 const std::string& handlerIn) {
    const EventSpec* spec = findEventSpecByJson(jsonEvent);
    if (!spec) return false;
    // 组件模板内的控件事件 → _comp_<event> 外部事件（引擎 remapEvents 契约 ✗）
    std::string handler = handlerIn;
    if (IsEditingComponent() && handler.rfind("_comp_", 0) != 0)
        handler = "_comp_" + handler;
    if (!isValidIdentifier(handler)) return false;
    if (!isHandlerNameUnique(handler)) return false;
    PlacedControl* pc = placedById(ctrlId);
    if (!pc) return false;
    const std::string typeSet = std::string(",") + spec->types + ",";
    if (typeSet.find("," + pc->model->props.type + ",") == std::string::npos)
        return false;   // 事件不适用于该控件类型
    pc->model->props.extended["events"][jsonEvent] = handler;
    // 引擎实演：桥接回调（设计期打点；导出后由宿主 RegisterAction 接管）
    if (pc->ctl.IsValid()) {
        const EventSpec* sp = spec;
        const std::string cid = ctrlId;
        pc->ctl.SetCallback(sp->bind, [cid, handler](const Event&) {
            std::printf("[Events] %s: %s\n", cid.c_str(), handler.c_str());
        });
    }
    commitUndo();   // F2.5：事件绑定为独立撤销步
    return true;
}

bool CanvasPane::removeEventBinding(const std::string& ctrlId, const std::string& jsonEvent) {
    PlacedControl* pc = placedById(ctrlId);
    if (!pc) return false;
    auto& ev = pc->model->props.extended["events"];
    if (!ev.is_object() || !ev.contains(jsonEvent)) return false;
    ev.erase(jsonEvent);
    if (ev.empty()) pc->model->props.extended.erase("events");
    if (pc->ctl.IsValid()) {
        if (const EventSpec* sp = findEventSpecByJson(jsonEvent))
            pc->ctl.SetCallback(sp->bind, nullptr);   // P0-86 落地：空回调=解绑（binding 直传 nullptr→引擎 erase）
    }
    commitUndo();   // F2.5：事件解绑为独立撤销步
    return true;
}

std::vector<CanvasPane::EventBinding> CanvasPane::collectEventBindings() const {
    std::vector<EventBinding> out;
    for (const auto& it : m_items) {
        const auto& ev = it.model->props.extended.value("events", nlohmann::json::object());
        if (ev.is_object()) {
            for (auto e = ev.begin(); e != ev.end(); ++e)
                if (e.value().is_string()) {
                    const std::string h = e.value().get<std::string>();
                    if (h.rfind("_comp_", 0) == 0) continue;   // 模板占位，不生成宿主 handler ✗
                    out.push_back({ it.model->props.id, e.key(), h, std::string() });
                }
        }
        if (isFlatItemType(it.model->props.type)) {
            const auto& items = it.model->props.extended.value("items", nlohmann::json::array());
            if (items.is_array()) {
                for (int i = 0; i < (int)items.size(); ++i) {
                    if (!items[(size_t)i].is_object() || items[(size_t)i].value("type", "") == "separator") continue;
                    const std::string h = items[(size_t)i].contains("events") && items[(size_t)i]["events"].is_object()
                        ? items[(size_t)i]["events"].value("onClick", std::string()) : std::string();
                    if (!h.empty()) {
                        const std::string label = it.model->props.type == "status-bar"
                            ? items[(size_t)i].value("text", "#" + std::to_string(i))
                            : items[(size_t)i].value("caption", "#" + std::to_string(i));
                        out.push_back({ it.model->props.id, "onClick", h,
                                        (it.model->props.type == "status-bar" ? u8"状态栏/" : u8"右键菜单/") + label });
                    }
                }
            }
        }
        // 声明式槽控件的 events（leading/editor/cell/menu/tab/status 等嵌套控件）
        std::function<void(const nlohmann::json&)> walkSlots =
            [&](const nlohmann::json& j) {
            if (j.is_object()) {
                if (j.contains("type") && j["type"].is_string() &&
                    j.contains("events") && j["events"].is_object()) {
                    const std::string cid = j.value("id", it.model->props.id + u8":slot");
                    for (auto e = j["events"].begin(); e != j["events"].end(); ++e) {
                        if (!e.value().is_string()) continue;
                        const std::string h = e.value().get<std::string>();
                        if (h.empty() || h.rfind("_comp_", 0) == 0) continue;
                        out.push_back({ cid, e.key(), h, u8"槽控件" });
                    }
                }
                for (auto e = j.begin(); e != j.end(); ++e) {
                    if (e.key() == "events" || e.key() == "page" || e.key() == "children")
                        continue;
                    walkSlots(e.value());
                }
            } else if (j.is_array()) {
                for (const auto& v : j) walkSlots(v);
            }
        };
        walkSlots(it.model->props.extended);
        const auto& menus = it.model->props.extended.value("menus", nlohmann::json::object());
        if (!menus.is_array()) continue;
        std::function<void(const nlohmann::json&, const std::string&)> walk =
            [&](const nlohmann::json& items, const std::string& base) {
                if (!items.is_array()) return;
                for (size_t i = 0; i < items.size(); ++i) {
                    const auto& item = items[i];
                    if (!item.is_object()) continue;
                    if (item.value("type", "") == "separator") continue;
                    std::string label = item.value("caption", "");
                    if (label.empty()) label = "#" + std::to_string(i);
                    const std::string path = base + "/" + label;
                    if (item.contains("events") && item["events"].is_object()) {
                        const std::string h = item["events"].value("onClick", std::string());
                        if (!h.empty())
                            out.push_back({ it.model->props.id, "onClick", h, path });
                    }
                    if (item.contains("items")) walk(item["items"], path);
                }
            };
        for (size_t mi = 0; mi < menus.size(); ++mi) {
            const auto& mn = menus[mi];
            if (!mn.is_object()) continue;
            const std::string base = mn.value("caption", "#" + std::to_string(mi));
            if (mn.contains("items")) walk(mn["items"], base);
        }
    }
    return out;
}

// C3：组件实例 _comp_ 事件 → 宿主 handler（实例节点 events 顶层键；引擎展开时替换）
bool CanvasPane::addInstanceEventBinding(const std::string& instanceId,
                                         const std::string& eventKey,
                                         const std::string& handler) {
    PlacedControl* pc = placedById(instanceId);
    if (!pc || !isComponentType(pc->model->props.type)) return false;
    if (eventKey.empty() || !isValidIdentifier(eventKey)) return false;
    if (!isValidIdentifier(handler) || !isHandlerNameUnique(handler)) return false;
    pc->model->props.extended["events"][eventKey] = handler;
    commitUndo();   // F2.5：事件绑定为独立撤销步
    return true;
}

// 事件页可见时才创建 ListView：避免隐藏 ListView 的 setVisible(false) 重置全局 EW 光标
void CanvasPane::SetEventPanelVisible(bool visible) {
    if (m_evTabActive == visible) return;
    m_evTabActive = visible;
    if (!visible) {
        if (m_evList.IsValid()) {
            m_evList.Destroy();
            m_evList = Control();
        }
        if (m_evMenuTree.IsValid()) m_evMenuTree.SetBool(PropertyNames::kVisible, false);
        if (m_evHost.IsValid()) { const UIRect r = m_evHost.GetRect(); m_evHost.SetRect(r.x, r.y, r.w, r.h); }
        m_evListRows = 0;
        m_selectedMenuPath.clear();
        if (m_evCode.IsValid()) m_evCode.SetBool(PropertyNames::kVisible, false);
        if (m_evDel.IsValid()) m_evDel.SetBool(PropertyNames::kVisible, false);
        return;
    }
    refreshEventPanel();
}

void CanvasPane::ensureEventList() {
    if (m_evList.IsValid() || !m_evTabActive || !m_ui || !m_evHost.IsValid()) return;
    m_evList = m_ui->CreateListView(0, 0, 464, 320);
    if (!m_evList.IsValid()) return;
    m_evList.SetEnum(PropertyNames::kMode, PropertyNames::kModeMulti);
    m_evList.SetFloat(PropertyNames::kRowHeight, 32.0f);
    m_evList.SetFloat(PropertyNames::kHeaderHeight, 28.0f);
    m_evList.SetBool(PropertyNames::kGridlines, true);
    m_evList.SetBool(PropertyNames::kCellEditing, true);
    m_evList.SetString(PropertyNames::kReadOnlyColumns, "0,1,2,3");
    m_evList.SetString(PropertyNames::kFont, "HarmonyOS_Sans_SC_Regular");
    m_evList.SetInt(PropertyNames::kFontSize, 18);
    m_ui->ListViewAddColumn(m_evList, u8"控件", 100);
    m_ui->ListViewAddColumn(m_evList, u8"事件", 100);
    m_ui->ListViewAddColumn(m_evList, u8"handler", 160);
    m_ui->ListViewAddColumn(m_evList, u8"操作", 100);
    m_evHost.AddChild(m_evList);
}

// 菜单事件树：menu-bar 选中时懒创建；节点 id=menu:<原始下标路径>，separator 不建节点
void CanvasPane::ensureMenuEventTree() {
    if (!m_evTabActive || !m_ui) return;
    if (!m_evMenuTree.IsValid()) m_evMenuTree = m_ui->FindControl("evMenuTree");
    if (m_evMenuTree.IsValid()) {
        // 静态树已在 tabEvent 的 v-flow 中，位置稳定；每次菜单模式重设回调即可。
        m_evMenuTree.SetFloat(PropertyNames::kRowHeight, 28.0f);
        m_evMenuTree.SetString(PropertyNames::kFont, "HarmonyOS_Sans_SC_Regular");
        m_evMenuTree.SetInt(PropertyNames::kFontSize, 18);
        m_evMenuTree.SetCallback(PropertyNames::kEventSelect, [this](const Event& e) {
            if (m_evMenuSync) return;
            const std::string id = e.GetNodeId();
            int flatIdx = 0;
            if (parseFlatItemPath(id, "status", flatIdx) || parseFlatItemPath(id, "ctx", flatIdx)) {
                m_selectedMenuPath = id;
                syncFlatItemEventSelection();
                return;
            }
            int mi = 0;
            std::vector<int> idx;
            if (!parseMenuPath(id, mi, idx) || idx.empty()) {
                m_selectedMenuPath.clear();
                return;
            }
            m_selectedMenuPath = id;
            syncMenuEventSelection();
        });
        return;
    }
    if (!m_evHost.IsValid()) return;
    m_evMenuTree = m_ui->CreateTreeView(0, 0, 464, 320);
    if (!m_evMenuTree.IsValid()) return;
    m_evMenuTree.SetFloat(PropertyNames::kRowHeight, 28.0f);
    m_evHost.AddChild(m_evMenuTree);
    m_evMenuTree.SetCallback(PropertyNames::kEventSelect, [this](const Event& e) {
        if (m_evMenuSync) return;
        const std::string id = e.GetNodeId();
        int mi = 0;
        std::vector<int> idx;
        if (!parseMenuPath(id, mi, idx) || idx.empty()) {
            m_selectedMenuPath.clear();
            return;
        }
        m_selectedMenuPath = id;
        syncMenuEventSelection();
    });
}

void CanvasPane::syncMenuEventSelection() {
    if (!m_evMenuTree.IsValid()) return;
    const ControlModel* m = findModel(m_selectedId);
    if (!m || m->props.type != "menu-bar") return;
    const auto& menus = m->props.extended.value("menus", nlohmann::json::array());
    const nlohmann::json* item = menuItemAtPath(menus, m_selectedMenuPath);
    const bool hasItem = item && item->is_object() && item->value("type", "") != "separator";
    if (m_evType.IsValid()) m_evType.SetBool(PropertyNames::kEnabled, false);
    if (m_evHandler.IsValid()) {
        m_evHandler.SetBool(PropertyNames::kEnabled, hasItem);
        m_evHandler.SetString(PropertyNames::kTextContent,
                              hasItem ? menuItemHandlerAt(m_selectedMenuPath) : "");
    }
    if (m_evSuggest.IsValid()) m_evSuggest.SetBool(PropertyNames::kEnabled, hasItem);
    if (m_evAdd.IsValid()) {
        m_evAdd.SetBool(PropertyNames::kEnabled, hasItem);
        m_evAdd.SetString(PropertyNames::kCaption, u8"绑定/更新");
    }
    const std::string curHandler = hasItem ? menuItemHandlerAt(m_selectedMenuPath) : std::string();
    if (m_evCode.IsValid()) {
        m_evCode.SetBool(PropertyNames::kEnabled, hasItem && !curHandler.empty());
        m_evCode.SetBool(PropertyNames::kVisible, true);
    }
    if (m_evDel.IsValid()) {
        m_evDel.SetBool(PropertyNames::kEnabled, hasItem && !curHandler.empty());
        m_evDel.SetBool(PropertyNames::kVisible, true);
    }
    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
    if (auto note = m_ui->FindControl("evtNote"); note.IsValid())
        note.SetBool(PropertyNames::kVisible, !hasItem);
}

void CanvasPane::refreshMenuEventPanel() {
    if (!m_ui || !m_evType.IsValid()) return;
    ensureMenuEventTree();
    const ControlModel* m = findModel(m_selectedId);
    if (!m || m->props.type != "menu-bar") return;
    if (m_evList.IsValid()) m_evList.SetBool(PropertyNames::kVisible, false);
    if (m_evMenuTree.IsValid()) {
        m_evMenuTree.SetBool(PropertyNames::kVisible, true);
        // 显隐变化不会自动触发父 v-flow 重排：强制 reflow，避免按钮/注释按“树隐藏”时的位置压住树。
        if (m_evHost.IsValid()) { const UIRect r = m_evHost.GetRect(); m_evHost.SetRect(r.x, r.y, r.w, r.h); }
    }
    if (m_evType.IsValid()) {
        m_ui->ComboBoxClearItems(m_evType);
        m_ui->ComboBoxAddItem(m_evType, "onClick", "onClick");   // 菜单项固定事件
        m_evType.SetInt(PropertyNames::kSelectedIndex, 0);
        m_evType.SetBool(PropertyNames::kEnabled, false);        // 仅展示，不允许切换
    }
    m_evTypeItems.clear();
    if (!m_evMenuTree.IsValid()) return;
    const auto& menus = m->props.extended.value("menus", nlohmann::json::array());
    m_evMenuSync = true;
    m_ui->TreeViewClearItems(m_evMenuTree);
    std::function<void(const nlohmann::json&, const std::string&)> addNodes =
        [&](const nlohmann::json& items, const std::string& parent) {
            if (!items.is_array()) return;
            for (size_t i = 0; i < items.size(); ++i) {
                const auto& it = items[i];
                if (!it.is_object() || it.value("type", "") == "separator") continue;
                const std::string path = parent + "/" + std::to_string(i);
                std::string label = it.value("caption", "");
                const std::string h = it.contains("events") && it["events"].is_object()
                    ? it["events"].value("onClick", std::string()) : std::string();
                if (!h.empty()) label += "  → " + h;
                m_ui->TreeViewAddNode(m_evMenuTree, parent, path, label);
                if (it.contains("items")) addNodes(it["items"], path);
            }
        };
    for (size_t i = 0; i < menus.size(); ++i) {
        const auto& mn = menus[i];
        if (!mn.is_object()) continue;
        const std::string path = "menu:" + std::to_string(i);
        m_ui->TreeViewAddNode(m_evMenuTree, "", path, mn.value("caption", ""));
        if (mn.contains("items")) addNodes(mn["items"], path);
    }
    // 保留仍存在的选中路径；否则清空。
    int mi = 0; std::vector<int> idx;
    if (!m_selectedMenuPath.empty() && parseMenuPath(m_selectedMenuPath, mi, idx) && !idx.empty()) {
        const nlohmann::json* item = menuItemAtPath(menus, m_selectedMenuPath);
        if (item && item->is_object() && item->value("type", "") != "separator")
            m_ui->TreeViewSelectNode(m_evMenuTree, m_selectedMenuPath);
        else
            m_selectedMenuPath.clear();
    } else {
        m_selectedMenuPath.clear();
    }
    m_ui->TreeViewExpandAll(m_evMenuTree);
    m_evMenuSync = false;
    syncMenuEventSelection();
}

static bool parseFlatItemPath(const std::string& path, const char* prefix, int& idx) {
    const std::string pfx = std::string(prefix) + ":";
    if (path.rfind(pfx, 0) != 0) return false;
    const char* p = path.c_str() + pfx.size();
    char* e = nullptr;
    long v = std::strtol(p, &e, 10);
    if (e == p || *e != '\0' || v < 0) return false;
    idx = (int)v;
    return true;
}

static bool isFlatItemType(const std::string& type) {
    return type == "status-bar" || type == "context-menu";
}

std::string CanvasPane::flatItemHandlerAt(const std::string& path) const {
    int idx = 0;
    const char* prefix = path.rfind("status:", 0) == 0 ? "status" : "ctx";
    if (!parseFlatItemPath(path, prefix, idx)) return {};
    for (const auto& it : m_items) {
        if (it.model->props.id != m_selectedId) continue;
        if (!isFlatItemType(it.model->props.type)) return {};
        const auto& items = it.model->props.extended.value("items", nlohmann::json::array());
        if (!items.is_array() || idx >= (int)items.size() || !items[(size_t)idx].is_object()) return {};
        const auto& item = items[(size_t)idx];
        if (!item.contains("events") || !item["events"].is_object()) return {};
        return item["events"].value("onClick", std::string());
    }
    return {};
}

std::string CanvasPane::suggestFlatItemHandlerName(const std::string& ctrlId,
                                                    const std::string& path) const {
    std::string caption;
    int idx = 0;
    const char* prefix = path.rfind("status:", 0) == 0 ? "status" : "ctx";
    if (parseFlatItemPath(path, prefix, idx)) {
        for (const auto& it : m_items) {
            if (it.model->props.id != ctrlId) continue;
            const auto& items = it.model->props.extended.value("items", nlohmann::json::array());
            if (items.is_array() && idx < (int)items.size() && items[(size_t)idx].is_object())
                caption = items[(size_t)idx].value(
                    std::string(prefix) == "status" ? "text" : "caption", std::string());
            break;
        }
    }
    std::string base = "on";
    bool up = true;
    for (char c : ctrlId) {
        if (!std::isalnum((unsigned char)c)) { up = true; continue; }
        base += up ? (char)std::toupper((unsigned char)c) : c;
        up = false;
    }
    base += "_";
    std::string cap;
    for (char c : caption) {
        if (!std::isalnum((unsigned char)c)) continue;
        cap += (char)std::tolower((unsigned char)c);
    }
    if (cap.empty()) cap = "item";
    if (!cap.empty()) cap[0] = (char)std::toupper((unsigned char)cap[0]);
    base += cap + "_Click";
    if (isHandlerNameUnique(base, path)) return base;
    for (int n = 2;; ++n) {
        const std::string cand = base + std::to_string(n);
        if (isHandlerNameUnique(cand, path)) return cand;
    }
}

void CanvasPane::syncFlatItemEventSelection() {
    if (!m_evMenuTree.IsValid()) return;
    const ControlModel* m = findModel(m_selectedId);
    if (!m || !isFlatItemType(m->props.type)) return;
    int idx = 0;
    const char* prefix = m->props.type == "status-bar" ? "status" : "ctx";
    const auto& items = m->props.extended.value("items", nlohmann::json::array());
    const bool hasItem = parseFlatItemPath(m_selectedMenuPath, prefix, idx) &&
        items.is_array() && idx < (int)items.size() && items[(size_t)idx].is_object() &&
        items[(size_t)idx].value("type", "") != "separator";
    if (m_evHandler.IsValid()) {
        m_evHandler.SetBool(PropertyNames::kEnabled, hasItem);
        m_evHandler.SetString(PropertyNames::kTextContent,
                              hasItem ? flatItemHandlerAt(m_selectedMenuPath) : "");
    }
    if (m_evSuggest.IsValid()) m_evSuggest.SetBool(PropertyNames::kEnabled, hasItem);
    if (m_evAdd.IsValid()) {
        m_evAdd.SetBool(PropertyNames::kEnabled, hasItem);
        m_evAdd.SetString(PropertyNames::kCaption, u8"绑定/更新");
    }
    const std::string h = hasItem ? flatItemHandlerAt(m_selectedMenuPath) : std::string();
    if (m_evCode.IsValid()) {
        m_evCode.SetBool(PropertyNames::kEnabled, hasItem && !h.empty());
        m_evCode.SetBool(PropertyNames::kVisible, true);
    }
    if (m_evDel.IsValid()) {
        m_evDel.SetBool(PropertyNames::kEnabled, hasItem && !h.empty());
        m_evDel.SetBool(PropertyNames::kVisible, true);
    }
    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
    if (auto note = m_ui->FindControl("evtNote"); note.IsValid())
        note.SetBool(PropertyNames::kVisible, !hasItem);
}

void CanvasPane::refreshFlatItemEventPanel() {
    if (!m_ui || !m_evType.IsValid()) return;
    ensureMenuEventTree();
    const ControlModel* m = findModel(m_selectedId);
    if (!m || !isFlatItemType(m->props.type)) return;
    if (m_evList.IsValid()) m_evList.SetBool(PropertyNames::kVisible, false);
    if (m_evMenuTree.IsValid()) {
        m_evMenuTree.SetBool(PropertyNames::kVisible, true);
        if (m_evHost.IsValid()) { const UIRect r = m_evHost.GetRect(); m_evHost.SetRect(r.x, r.y, r.w, r.h); }
    }
    if (m_evType.IsValid()) {
        m_ui->ComboBoxClearItems(m_evType);
        m_ui->ComboBoxAddItem(m_evType, "onClick", "onClick");
        m_evType.SetInt(PropertyNames::kSelectedIndex, 0);
        m_evType.SetBool(PropertyNames::kEnabled, false);
    }
    m_evTypeItems.clear();
    if (!m_evMenuTree.IsValid()) return;
    const char* prefix = m->props.type == "status-bar" ? "status" : "ctx";
    const auto& items = m->props.extended.value("items", nlohmann::json::array());
    m_evMenuSync = true;
    m_ui->TreeViewClearItems(m_evMenuTree);
    if (items.is_array()) {
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& it = items[i];
            if (!it.is_object() || it.value("type", "") == "separator") continue;
            const std::string path = std::string(prefix) + ":" + std::to_string(i);
            const std::string label = m->props.type == "status-bar"
                ? it.value("text", it.value("id", std::string()))
                : it.value("caption", std::string());
            const std::string h = it.contains("events") && it["events"].is_object()
                ? it["events"].value("onClick", std::string()) : std::string();
            m_ui->TreeViewAddNode(m_evMenuTree, "", path, h.empty() ? label : label + "  → " + h);
        }
    }
    int idx = 0;
    if (parseFlatItemPath(m_selectedMenuPath, prefix, idx) && items.is_array() &&
        idx < (int)items.size() && items[(size_t)idx].is_object() &&
        items[(size_t)idx].value("type", "") != "separator")
        m_ui->TreeViewSelectNode(m_evMenuTree, m_selectedMenuPath);
    else
        m_selectedMenuPath.clear();
    m_ui->TreeViewExpandAll(m_evMenuTree);
    m_evMenuSync = false;
    syncFlatItemEventSelection();
}

bool CanvasPane::addOrUpdateFlatItemEventBinding(const std::string& path,
                                                  const std::string& handler) {
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || !isFlatItemType(pc->model->props.type) || path.empty()) return false;
    int idx = 0;
    const char* prefix = pc->model->props.type == "status-bar" ? "status" : "ctx";
    if (!parseFlatItemPath(path, prefix, idx)) return false;
    auto& items = pc->model->props.extended["items"];
    if (!items.is_array() || idx >= (int)items.size() || !items[(size_t)idx].is_object()) return false;
    auto& item = items[(size_t)idx];
    if (item.value("type", "") == "separator") return false;
    if (!isValidIdentifier(handler) || !isHandlerNameUnique(handler, path)) return false;
    const std::string old = item.contains("events") && item["events"].is_object()
        ? item["events"].value("onClick", std::string()) : std::string();
    if (old == handler) return true;
    const nlohmann::json oldItems = items;
    item["events"]["onClick"] = handler;
    if (pc->model->props.type == "status-bar") syncStatusBarItems(*pc->model, oldItems);
    else syncContextMenuItems(*pc->model, oldItems);
    commitUndo("item-event:" + path);
    setStatusHint(u8"已绑定 item 事件：" + path + u8" → " + handler);
    return true;
}

bool CanvasPane::removeFlatItemEventBinding(const std::string& path) {
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || !isFlatItemType(pc->model->props.type) || path.empty()) return false;
    int idx = 0;
    const char* prefix = pc->model->props.type == "status-bar" ? "status" : "ctx";
    if (!parseFlatItemPath(path, prefix, idx)) return false;
    auto& items = pc->model->props.extended["items"];
    if (!items.is_array() || idx >= (int)items.size() || !items[(size_t)idx].is_object()) return false;
    auto& item = items[(size_t)idx];
    if (!item.contains("events") || !item["events"].is_object() ||
        !item["events"].contains("onClick")) return false;
    const nlohmann::json oldItems = items;
    item["events"].erase("onClick");
    if (item["events"].empty()) item.erase("events");
    if (pc->model->props.type == "status-bar") syncStatusBarItems(*pc->model, oldItems);
    else syncContextMenuItems(*pc->model, oldItems);
    commitUndo("item-event-del:" + path);
    setStatusHint(u8"已删除 item 事件：" + path);
    return true;
}

bool CanvasPane::addOrUpdateMenuEventBinding(const std::string& path,
                                              const std::string& handler) {
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || pc->model->props.type != "menu-bar" || path.empty()) return false;
    nlohmann::json& menus = pc->model->props.extended["menus"];
    nlohmann::json* item = const_cast<nlohmann::json*>(menuItemAtPath(menus, path));
    if (!item || !item->is_object() || item->value("type", "") == "separator") return false;
    if (!isValidIdentifier(handler)) return false;
    if (!isHandlerNameUnique(handler, path)) return false;
    const std::string oldHandler = item->contains("events") && (*item)["events"].is_object()
        ? (*item)["events"].value("onClick", std::string()) : std::string();
    if (oldHandler == handler) return true;
    const nlohmann::json oldMenus = menus;
    (*item)["events"]["onClick"] = handler;
    syncMenus(*pc->model, oldMenus);
    commitUndo("menu-event:" + path);
    setStatusHint(u8"已绑定菜单事件：" + path + u8" → " + handler);
    return true;
}

bool CanvasPane::removeMenuEventBinding(const std::string& path) {
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || pc->model->props.type != "menu-bar" || path.empty()) return false;
    nlohmann::json& menus = pc->model->props.extended["menus"];
    nlohmann::json* item = const_cast<nlohmann::json*>(menuItemAtPath(menus, path));
    if (!item || !item->is_object() || item->value("type", "") == "separator") return false;
    if (!item->contains("events") || !(*item)["events"].is_object() ||
        !(*item)["events"].contains("onClick")) return false;
    const nlohmann::json oldMenus = menus;
    (*item)["events"].erase("onClick");
    if ((*item)["events"].empty()) item->erase("events");
    syncMenus(*pc->model, oldMenus);
    commitUndo("menu-event-del:" + path);
    setStatusHint(u8"已删除菜单事件：" + path);
    return true;
}

// 事件面板接线：存句柄 + 隐藏样例行 + 绑定交互（下拉/建议/添加/实时校验）
void CanvasPane::SetEventPanel(Control typeCombo, Control handlerEdit, Control suggestBtn,
                               Control addBtn, Control errLabel, Control listHost) {
    if (!m_ui) return;
    m_evType = typeCombo;
    m_evHandler = handlerEdit;
    m_evSuggest = suggestBtn;
    m_evAdd = addBtn;
    m_evErr = errLabel;
    m_evHost = listHost;
    m_evMenuTree = m_ui->FindControl("evMenuTree");   // 静态树：v-flow 固定顺序，避免 resize 跳动
    if (m_evMenuTree.IsValid()) m_evMenuTree.SetBool(PropertyNames::kVisible, false);
    m_evCode = m_ui->FindControl("ev_code");
    if (m_evCode.IsValid()) m_evCode.SetBool(PropertyNames::kVisible, false);
    m_evDel = m_ui->FindControl("ev_del");
    if (m_evDel.IsValid()) m_evDel.SetBool(PropertyNames::kVisible, false);
    ensureIdConfirmDialog();   // 预创建：首次改名不再临时建窗 ✗
    if (auto row = m_ui->FindControl("bd_row"); row.IsValid())
        row.SetBool(PropertyNames::kVisible, false);   // 旧样例行隐藏
    if (auto c = m_ui->FindControl("grpBound"); c.IsValid())
        c.SetBool(PropertyNames::kVisible, false);
    if (auto c = m_ui->FindControl("evtNote"); c.IsValid())
        c.SetBool(PropertyNames::kVisible, false);
    if (auto c = m_ui->FindControl("evHeader"); c.IsValid())
        c.SetBool(PropertyNames::kVisible, false);
    // 事件类型下拉：选择即预填建议命名
    if (m_evType.IsValid())
        m_evType.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event&) {
            if (!m_evHandler.IsValid() || m_selectedId.empty()) return;
            const int idx = m_evType.GetInt(PropertyNames::kSelectedIndex);
            if (idx < 0 || idx >= (int)m_evTypeItems.size()) return;
            if (m_evHandler.GetString(PropertyNames::kTextContent).empty())
                m_evHandler.SetString(PropertyNames::kTextContent,
                                      suggestHandlerName(m_selectedId, m_evTypeItems[(size_t)idx]));
        });
    // handler 实时校验
    if (m_evHandler.IsValid())
        m_evHandler.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
            if (!m_evErr.IsValid()) return;
            const ControlModel* sel = findModel(m_selectedId);
            const std::string v = sanitizePropValue("caption", e.GetTextChanged());
            if (v.empty()) { m_evErr.SetString(PropertyNames::kCaption, ""); return; }
            if (!isValidIdentifier(v))
                m_evErr.SetString(PropertyNames::kCaption, u8"handler 非 C 标识符（A-Za-z_ 开头）");
            else if (!isHandlerNameUnique(v, (sel && (sel->props.type == "menu-bar" || isFlatItemType(sel->props.type))) ? m_selectedMenuPath : std::string()))
                m_evErr.SetString(PropertyNames::kCaption, u8"handler 已存在（须唯一）");
            else
                m_evErr.SetString(PropertyNames::kCaption, "");
        });
    if (m_evSuggest.IsValid())
        m_evSuggest.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            if (m_selectedId.empty() || !m_evHandler.IsValid()) return;
            const ControlModel* sel = findModel(m_selectedId);
            if (sel && sel->props.type == "menu-bar") {
                if (m_selectedMenuPath.empty()) return;
                m_evHandler.SetString(PropertyNames::kTextContent,
                                      suggestMenuHandlerName(m_selectedId, m_selectedMenuPath));
                if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
                return;
            }
            if (sel && isFlatItemType(sel->props.type)) {
                if (m_selectedMenuPath.empty()) return;
                m_evHandler.SetString(PropertyNames::kTextContent,
                                      suggestFlatItemHandlerName(m_selectedId, m_selectedMenuPath));
                if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
                return;
            }
            const int idx = m_evType.GetInt(PropertyNames::kSelectedIndex);
            const std::string json = (idx >= 0 && idx < (int)m_evTypeItems.size())
                                         ? m_evTypeItems[(size_t)idx] : std::string();
            if (json.empty()) return;
            m_evHandler.SetString(PropertyNames::kTextContent,
                                  suggestHandlerName(m_selectedId, json));
            if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
        });
    if (m_evAdd.IsValid())
        m_evAdd.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            if (m_selectedId.empty()) {
                setStatusHint(u8"请先选中一个控件再绑定事件");
                return;
            }
            const ControlModel* sel = findModel(m_selectedId);
            if (sel && sel->props.type == "menu-bar") {
                if (m_selectedMenuPath.empty()) {
                    setStatusHint(u8"请先选择菜单项");
                    return;
                }
                const std::string h = m_evHandler.IsValid()
                    ? sanitizePropValue("caption", m_evHandler.GetString(PropertyNames::kTextContent))
                    : std::string();
                if (!isValidIdentifier(h)) {
                    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption,
                                                             u8"handler 非 C 标识符（A-Za-z_ 开头）");
                    setStatusHint(u8"菜单事件绑定失败：handler 名不合法");
                    return;
                }
                if (!addOrUpdateMenuEventBinding(m_selectedMenuPath, h)) {
                    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption,
                                                             u8"handler 已存在（须唯一）");
                    setStatusHint(u8"菜单事件绑定失败：handler 重名");
                    return;
                }
                refreshEventPanel();
                return;
            }
            if (sel && isFlatItemType(sel->props.type)) {
                if (m_selectedMenuPath.empty()) { setStatusHint(u8"请先选择事件项"); return; }
                const std::string h = m_evHandler.IsValid()
                    ? sanitizePropValue("caption", m_evHandler.GetString(PropertyNames::kTextContent))
                    : std::string();
                if (!isValidIdentifier(h) || !addOrUpdateFlatItemEventBinding(m_selectedMenuPath, h)) {
                    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption,
                                                             u8"handler 非法或已存在（须唯一）");
                    setStatusHint(u8"item 事件绑定失败");
                    return;
                }
                refreshEventPanel();
                return;
            }
            const int idx = m_evType.GetInt(PropertyNames::kSelectedIndex);
            const std::string json = (idx >= 0 && idx < (int)m_evTypeItems.size())
                                         ? m_evTypeItems[(size_t)idx] : std::string();
            const std::string handler = m_evHandler.IsValid()
                ? sanitizePropValue("caption", m_evHandler.GetString(PropertyNames::kTextContent))
                : std::string();
            if (json.empty()) { setStatusHint(u8"无可用事件类型（该控件已全部绑定）"); return; }
            if (!isValidIdentifier(handler)) {
                if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption,
                                                         u8"handler 非 C 标识符（A-Za-z_ 开头）");
                setStatusHint(u8"事件绑定失败：handler 名不合法");
                return;
            }
            if (!isHandlerNameUnique(handler)) {
                if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption,
                                                         u8"handler 已存在（须唯一）");
                setStatusHint(u8"事件绑定失败：handler 重名");
                return;
            }
            const ControlModel* selM = findModel(m_selectedId);
            const bool isComp = selM && isComponentType(selM->props.type);
            const bool ok = isComp
                ? addInstanceEventBinding(m_selectedId, json, handler)
                : addEventBinding(m_selectedId, json, handler);
            if (ok) {
                setStatusHint(u8"已绑定：" + m_selectedId + " " + json + " → " + handler);
                refreshEventPanel();
            }
        });
    if (m_evCode.IsValid())
        m_evCode.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            const ControlModel* sel = findModel(m_selectedId);
            if (!sel || m_selectedMenuPath.empty()) return;
            std::string h;
            if (sel->props.type == "menu-bar") h = menuItemHandlerAt(m_selectedMenuPath);
            else if (isFlatItemType(sel->props.type)) h = flatItemHandlerAt(m_selectedMenuPath);
            if (!h.empty()) ShowHandlerCodeDialog(h);
        });
    if (m_evDel.IsValid())
        m_evDel.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            const ControlModel* sel = findModel(m_selectedId);
            if (!sel || m_selectedMenuPath.empty()) return;
            if (isFlatItemType(sel->props.type)) {
                if (removeFlatItemEventBinding(m_selectedMenuPath)) refreshEventPanel();
            } else if (sel->props.type == "menu-bar" && removeMenuEventBinding(m_selectedMenuPath)) {
                refreshEventPanel();
            }
        });
}

// 刷新事件面板：事件下拉（按类型过滤、扣除已绑定）+ 建议命名预填 + 已绑定动态行
void CanvasPane::refreshEventPanel() {
    if (!m_ui || !m_evType.IsValid()) return;
    const ControlModel* selModel = findModel(m_selectedId);
    // 选中上下文变化（槽临时对象 ↔ 普通控件 ↔ 菜单项）时清空旧 handler，
    // 避免把上一个对象的事件名带入新对象；同对象内绑定/解绑刷新保持用户输入。
    std::string evCtx = m_selectedId;
    if (selModel && (selModel->props.type == "menu-bar" || isFlatItemType(selModel->props.type)))
        evCtx += "|" + m_selectedMenuPath;
    if (evCtx != m_evHandlerCtx) {
        m_evHandlerCtx = evCtx;
        if (m_evHandler.IsValid()) m_evHandler.SetString(PropertyNames::kTextContent, "");
    }
    if (m_evTabActive && selModel && selModel->props.type == "menu-bar") {
        refreshMenuEventPanel();
        return;
    }
    if (m_evTabActive && selModel && isFlatItemType(selModel->props.type)) {
        refreshFlatItemEventPanel();
        return;
    }
    // 隐藏菜单树不强制重排：普通选中/打开工程避免整页 SetRect 触发重绘（P0-104 闪动回归）。
    if (m_evMenuTree.IsValid()) m_evMenuTree.SetBool(PropertyNames::kVisible, false);
    if (m_evList.IsValid()) m_evList.SetBool(PropertyNames::kVisible, true);
    if (m_evCode.IsValid()) m_evCode.SetBool(PropertyNames::kVisible, false);
    if (m_evDel.IsValid()) m_evDel.SetBool(PropertyNames::kVisible, false);
    m_selectedMenuPath.clear();
    if (m_evTabActive) ensureEventList();
    for (auto& r : m_evRows)
        if (r.IsValid()) r.Destroy();
    m_evRows.clear();
    m_seenEvW = 0.0f;
    m_evTypeItems.clear();
    m_ui->ComboBoxClearItems(m_evType);
    const ControlModel* m = findModel(m_selectedId);
    const bool hasSel = (m != nullptr);
    m_evType.SetBool(PropertyNames::kEnabled, hasSel);
    if (m_evHandler.IsValid()) {
        m_evHandler.SetBool(PropertyNames::kEnabled, hasSel);
        if (!hasSel) m_evHandler.SetString(PropertyNames::kTextContent, "");
    }
    if (m_evSuggest.IsValid()) m_evSuggest.SetBool(PropertyNames::kEnabled, hasSel);
    if (m_evAdd.IsValid()) {
        m_evAdd.SetBool(PropertyNames::kEnabled, hasSel);
        m_evAdd.SetString(PropertyNames::kCaption, u8"添加绑定");
    }
    if (m_evErr.IsValid()) m_evErr.SetString(PropertyNames::kCaption, "");
    if (auto note = m_ui->FindControl("evtNote"); note.IsValid())
        note.SetBool(PropertyNames::kVisible, true);
    if (!hasSel) return;
    const std::string& tp2 = m->props.type;
    const auto& ev = m->props.extended.value("events", nlohmann::json::object());
    const bool isCompInst = isComponentType(tp2);
    if (isCompInst) {
        // 实例：模板中 _comp_<key> → 暴露 key（宿主绑定；引擎 remapEvents ✗）
        struct CompEv { std::string key, cid, json; };
        std::vector<CompEv> ces;
        std::set<std::string> seen;
        const nlohmann::json tpl = m_components.contains(tp2)
            ? m_components[tp2].value("template", nlohmann::json::object())
            : nlohmann::json::object();
        std::function<void(const nlohmann::json&)> scan = [&](const nlohmann::json& n) {
            if (!n.is_object()) return;
            if (n.contains("events") && n["events"].is_object()) {
                for (auto e = n["events"].begin(); e != n["events"].end(); ++e) {
                    if (!e.value().is_string()) continue;
                    const std::string h = e.value().get<std::string>();
                    if (h.rfind("_comp_", 0) != 0) continue;
                    const std::string key = h.substr(6);
                    if (!isValidIdentifier(key) || !seen.insert(key).second) continue;
                    ces.push_back({ key, n.value("id", std::string()), e.key() });
                }
            }
            if (n.contains("children") && n["children"].is_array())
                for (auto& c : n["children"]) scan(c);
        };
        scan(tpl);
        for (const auto& ce : ces) {
            if (ev.is_object() && ev.contains(ce.key)) continue;
            std::string label = ce.key;
            if (!ce.cid.empty()) label += "  (" + ce.cid + ":" + ce.json + ")";
            m_ui->ComboBoxAddItem(m_evType, label, ce.key);
            m_evTypeItems.push_back(ce.key);
        }
    } else {
        for (const auto& sp : kEventSpecs) {
            const std::string types = std::string(",") + sp.types + ",";
            if (types.find("," + tp2 + ",") == std::string::npos) continue;
            if (ev.is_object() && ev.contains(sp.json)) continue;   // 一事件一绑定
            m_ui->ComboBoxAddItem(m_evType, sp.json, sp.json);
            m_evTypeItems.push_back(sp.json);
        }
    }
    if (!m_evTypeItems.empty()) {
        m_evType.SetInt(PropertyNames::kSelectedIndex, 0);
        if (m_evHandler.IsValid() && m_evHandler.GetString(PropertyNames::kTextContent).empty())
            m_evHandler.SetString(PropertyNames::kTextContent,
                                  suggestHandlerName(m->props.id, m_evTypeItems[0]));
    }
    // 已绑定列表：ListView（控件/事件/handler/操作）；操作列用 cell-control Panel
    if (auto note = m_ui->FindControl("evtNote"); note.IsValid())
        note.SetBool(PropertyNames::kVisible, false);
    for (auto& r : m_evRows)
        if (r.IsValid()) r.Destroy();
    m_evRows.clear();
    if (m_evList.IsValid()) {
        while (m_evListRows > 0) {
            --m_evListRows;
            m_ui->ListViewRemoveRow(m_evList, m_evListRows);
        }
    }
    if (ev.is_object() && !ev.empty() && m_evList.IsValid()) {
        for (auto e = ev.begin(); e != ev.end(); ++e) {
            if (!e.value().is_string()) continue;
            const std::string json = e.key();
            const std::string handler = e.value().get<std::string>();
            const std::string cid = m->props.id;
            const std::string hname = handler;
            if (!m_ui->ListViewAddRow(m_evList, "ev_" + std::to_string(m_evListRows),
                                      { cid, json, handler, "" }))
                continue;
            const bool hasCode = hname.rfind("_comp_", 0) != 0;
            const float btnW = 44.0f, gap = 4.0f;
            const float panelW = hasCode ? (btnW * 2.0f + gap) : btnW;
            Control panel = m_ui->CreatePanel(0, 0, panelW, 30);
            if (panel.IsValid()) {
                panel.SetBool(PropertyNames::kBorderVisible, false);
                panel.SetBool(PropertyNames::kTransparent, true);
                if (hasCode) {
                    Control code = m_ui->CreateButton(u8"代码", 0, 1, btnW, 28);
                    if (code.IsValid()) {
                        code.SetCallback(PropertyNames::kEventClick, [this, hname](const Event&) {
                            ShowHandlerCodeDialog(hname);
                        });
                        panel.AddChild(code);
                    }
                }
                Control del = m_ui->CreateButton(u8"删除", hasCode ? (btnW + gap) : 0, 1, btnW, 28);
                if (del.IsValid()) {
                    del.SetCallback(PropertyNames::kEventClick, [this, cid, json](const Event&) {
                        if (removeEventBinding(cid, json)) {
                            refreshEventPanel();
                        }
                    });
                    panel.AddChild(del);
                }
                m_ui->RemoveChild(m_ui->Root(), panel);
                m_ui->ListViewSetCellControl(m_evList, m_evListRows, 3, panel,
                                             UI_LIST_CELL_LAYOUT_FILL);
            }
            ++m_evListRows;
        }
    }
    if (m_evHost.IsValid()) m_seenEvW = m_evHost.GetRect().w;
}

void CanvasPane::syncTreeSelection() {
    if (!m_canvasTree.IsValid() || !m_ui) return;
    if (m_slotPropEditActive) return;   // 槽属性编辑：临时对象不在控件树中
    m_treeSync = true;
    if (m_selectedId.empty()) m_ui->TreeViewClearSelection(m_canvasTree);
    else {
        // 展开祖先链：父节点收起时选中节点不可见（用户实测"点两次才在控件树中选中"）
        for (PlacedControl* p = placedById(m_selectedId); p && !p->parentId.empty();) {
            m_ui->TreeViewExpandNode(m_canvasTree, p->parentId);
            p = placedById(p->parentId);
        }
        m_ui->TreeViewSelectNode(m_canvasTree, m_selectedId);
    }
    m_treeSync = false;
}

// 删除选中控件：销毁视口控件 + 移除模型 + 取消选中（清空属性面板/隐藏选中框）。
void CanvasPane::deleteSelected() {
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    if (m_selIds.empty()) return;
    // 收集后代 id（含自身）——容器删除连带子树（P1-a 层级）；P2 多选：全部选中项
    std::vector<std::string> toRemove;
    std::function<void(const std::string&)> collect = [&](const std::string& pid) {
        if (std::find(toRemove.begin(), toRemove.end(), pid) != toRemove.end()) return;
        toRemove.push_back(pid);
        for (auto& it : m_items)
            if (it.parentId == pid) collect(it.model->props.id);
    };
    for (const auto& id : m_selIds) collect(id);
    // 画布直显槽：宿主销毁前先解绑（借用语义）
    for (const auto& id : toRemove) clearSlotGhosts(id);
    // 反向（后代先删）：控件销毁（视口内）+ 模型条目移除 + 树节点移除
    for (auto rit = toRemove.rbegin(); rit != toRemove.rend(); ++rit) {
        if (PlacedControl* pc = placedById(*rit)) {
            if (pc->ctl.IsValid()) pc->ctl.Destroy();
        }
        for (auto it = m_items.begin(); it != m_items.end(); ++it)
            if (it->model->props.id == *rit) { m_items.erase(it); break; }
        m_statePreviewById.erase(*rit);
        m_ghostFallback.erase(*rit);   // C4：随实例面板销毁（勿再 Destroy ✗）
        m_ghostSig.erase(*rit);
        syncTreeRemove(*rit);
    }
    for (auto it = m_contextMenuTargets.begin(); it != m_contextMenuTargets.end();) {
        if (std::find(toRemove.begin(), toRemove.end(), it->first) != toRemove.end() ||
            std::find(toRemove.begin(), toRemove.end(), it->second) != toRemove.end())
            it = m_contextMenuTargets.erase(it);
        else ++it;
    }
    if (m_dragId == m_selectedId || !m_dragParentId.empty()) {   // 拖动状态清理
        m_dragId.clear();
        m_dragParentId.clear();
        m_dragCtl = Control();
    }
    selectItem("");   // 取消选中 → 属性面板清零 + 选中框隐藏
    refreshPlaceTargetHint();   // P1-b：目标容器被删 → 提示回画布根
    refreshStatusRight();       // 状态栏控件数同步
    commitUndo();               // F2.5：删除为独立撤销步
}

void CanvasPane::SetToolboxTree(Control tree) {
    m_toolboxTree = tree;
    if (!m_toolboxTree.IsValid()) return;
    m_toolboxTree.SetCallback(PropertyNames::kEventSelect, [this](const Event& e) {
        if (m_toolboxSearchSelecting) return;   // F1.3：搜索定位高亮不布防放置候选 ✗
        const std::string id = e.GetNodeId();
        if (id.rfind("grp", 0) == 0) return;    // 组节点（grpBasic/grpComponents…）不布防 ✗
        if (id.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        if (id == m_lastToolId) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - m_lastToolTime).count();
            m_lastToolId.clear();
            if (ms < 500) {
                // 双击：画布中央放置（逻辑坐标）；清放置待定（双击流程第一击已设 pending）
                placeControl(id, m_vpW / (2 * m_zoom), m_vpH / (2 * m_zoom));
                m_pendingPlaceTool.clear();
                return;
            }
        }
        // 拖放候选：按下工具项即候选（松开在画布→放置；在工具箱内松开→单击不动作）；
        // 双击：画布中央放置（既有习惯，清候选防松开误放置）
        m_pendingPlaceTool = id;
        m_lastToolId = id;
        m_lastToolTime = now;
    });
    m_ui->TreeViewExpandAll(m_toolboxTree);   // 工具箱默认全展开（组内工具直接可见 ✗）
    syncToolboxComponents();
    // F1.3：工具箱搜索（按名称定位：展开组 + 选中 + 滚动可见 ✗）
    m_toolboxSearch = m_ui ? m_ui->FindControl("edToolSearch") : Control();
    if (m_toolboxSearch.IsValid()) {
        m_toolboxSearch.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
            locateToolboxNode(e.GetTextChanged());
        });
    }
}

void CanvasPane::syncToolboxComponents() {
    if (!m_toolboxTree.IsValid() || !m_ui) return;
    m_ui->TreeViewRemoveNode(m_toolboxTree, "grpComponents");
    if (m_components.empty()) return;
    m_ui->TreeViewAddNode(m_toolboxTree, "", "grpComponents", u8"组件", true);
    for (auto it = m_components.begin(); it != m_components.end(); ++it)
        m_ui->TreeViewAddNode(m_toolboxTree, "grpComponents", it.key(), it.key(), false);
}

void CanvasPane::locateToolboxNode(const std::string& query) {
    if (!m_toolboxTree.IsValid() || !m_ui || query.empty()) return;
    auto lower = [](std::string v) {
        for (auto& ch : v)
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        return v;
    };
    const std::string q = lower(query);
    for (auto it = m_components.begin(); it != m_components.end(); ++it) {
        if (lower(it.key()).find(q) == std::string::npos) continue;
        m_toolboxSearchSelecting = true;
        m_ui->TreeViewExpandAll(m_toolboxTree);
        m_ui->TreeViewSelectNode(m_toolboxTree, it.key());
        m_toolboxSearchSelecting = false;
        return;
    }
    for (const auto& e : kToolboxCatalog) {
        const std::string hay = lower(std::string(e.id) + " " + e.label);
        if (hay.find(q) == std::string::npos) continue;
        m_toolboxSearchSelecting = true;
        m_ui->TreeViewExpandAll(m_toolboxTree);            // 组全展开，保证命中行可见
        m_ui->TreeViewSelectNode(m_toolboxTree, e.id);     // 选中 + ensureSelectedVisible 滚动 ✓
        m_toolboxSearchSelecting = false;
        return;
    }
}

// F3.5/F4.6：共享文本编辑窗（等宽字体 + 字号滑条 + 放大/还原 + 回车保护 ✗）========
std::string TextEditorDialog::ReadLong(UIInstance inst, Control& ctl, const char* prop) {
    (void)inst;
    return ctl.IsValid() ? ctl.GetString(prop) : std::string();   // P0-108：binding 原生长文本
}

void TextEditorDialog::ApplyFontSize(int px) {
    m_fontSize = std::max(10, std::min(28, px));
    if (m_body.IsValid()) m_body.SetInt(PropertyNames::kFontSize, m_fontSize);
    if (m_top.IsValid())
        m_top.SetInt(PropertyNames::kFontSize, std::max(10, m_fontSize - 3));
    if (m_label.IsValid())
        m_label.SetString(PropertyNames::kCaption, u8"字号 " + std::to_string(m_fontSize));
    if (m_slider.IsValid() &&
        (int)std::lround(m_slider.GetFloat(PropertyNames::kValue)) != m_fontSize)
        m_slider.SetFloat(PropertyNames::kValue, (float)m_fontSize);
}

// ==================== 主题变量编辑器 ====================
void ThemeVariablesDialog::EnsureCreated() {
    if (m_dlg.IsValid() || !m_ui) return;
    m_dlg = m_ui->CreateDialog(u8"应用", u8"取消", 0, 0, 640, 480);
    if (!m_dlg.IsValid()) return;
    m_dlg.SetBool(PropertyNames::kConfirmVisible, 0);
    m_list = m_ui->CreateListView(12, 12, 300, 390);
    if (m_list.IsValid()) {
        m_list.SetEnum(PropertyNames::kMode, PropertyNames::kModeMulti);
        m_list.SetFloat(PropertyNames::kRowHeight, 30.0f);
        m_list.SetFloat(PropertyNames::kHeaderHeight, 30.0f);
        m_list.SetInt(PropertyNames::kFontSize, 18);
        m_ui->ListViewAddColumn(m_list, u8"变量 / 值", 280);
        m_dlg.AddChild(m_list);
        auto pick = [this]() {
            if (m_loading) return;
            const int idx = m_list.GetInt(PropertyNames::kSelectedIndex);
            if (idx == m_selected) return;
            StoreVar();
            m_selected = idx;
            LoadVar();
        };
        m_list.SetCallback(PropertyNames::kEventListSelectionChanged, [pick](const Event&) { pick(); });
        m_list.SetCallback(PropertyNames::kEventItemClick, [this, pick](const Event& e) {
            const int idx = e.GetGridRow();
            if (idx == m_selected) return;
            StoreVar();
            m_selected = idx;
            m_loading = true;
            m_list.SetInt(PropertyNames::kSelectedIndex, idx);
            m_loading = false;
            LoadVar();
        });
    }
    auto label = [&](const std::string& text, float x, float y, float w) {
        Control c = m_ui->CreateLabel(text, 18.0f, x, y, w, 24);
        if (c.IsValid()) m_dlg.AddChild(c);
        return c;
    };
    auto edit = [&](float x, float y, float w) {
        Control c = m_ui->CreateEditBox(x, y, w, 30);
        if (c.IsValid()) { c.SetInt(PropertyNames::kFontSize, 18); m_dlg.AddChild(c); }
        return c;
    };
    label(u8"变量名", 330, 12, 290);
    m_name = edit(330, 40, 290);
    label(u8"值", 330, 84, 290);
    m_value = edit(330, 112, 290);
    m_add = m_ui->CreateButton(u8"新增变量", 330, 158, 100, 30);
    m_del = m_ui->CreateButton(u8"删除变量", 440, 158, 100, 30);
    m_apply = m_ui->CreateButton(u8"应用", 0, 0, 80, 30);
    m_cancel = m_ui->CreateButton(u8"取消", 0, 0, 80, 30);
    if (m_add.IsValid()) {
        m_dlg.AddChild(m_add);
        m_add.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            StoreVar();
            int n = 1;
            std::string name;
            do { name = "--var" + std::to_string(n++); } while (m_vars.contains(name));
            m_vars[name] = "";
            m_selected = static_cast<int>(m_vars.size()) - 1;
            Refresh();
            if (m_selected >= 0) LoadVar();
        });
    }
    if (m_del.IsValid()) {
        m_dlg.AddChild(m_del);
        m_del.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            if (m_loadedName.empty() || !m_vars.contains(m_loadedName)) return;
            m_vars.erase(m_loadedName);
            m_loadedName.clear();
            m_selected = std::min(m_selected, static_cast<int>(m_vars.size()) - 1);
            Refresh();
            LoadVar();
        });
    }
    if (m_apply.IsValid()) {
        m_dlg.AddChild(m_apply);
        m_apply.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            StoreVar();
            std::string err;
            if (m_onApply && m_onApply(m_vars, err)) Close();
            else if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, err.empty() ? u8"应用失败" : err);
        });
    }
    if (m_cancel.IsValid()) {
        m_dlg.AddChild(m_cancel);
        m_cancel.SetCallback(PropertyNames::kEventClick, [this](const Event&) { Close(); });
    }
    for (Control* c : { &m_add, &m_del, &m_apply, &m_cancel })
        if (c->IsValid()) c->SetInt(PropertyNames::kFontSize, 18);
    m_status = m_ui->CreateLabel(u8"", 18.0f, 0, 0, 280, 24);
    if (m_status.IsValid()) {
        m_dlg.AddChild(m_status);
        m_status.SetColor(PropertyNames::kText, UIColor{ 0xFF, 0x90, 0x90, 0xFF });
    }
    label(u8"变量值用于 var(--name)，可以是颜色/数字/长度/字符串", 330, 200, 290);
}

void ThemeVariablesDialog::Layout() {
    if (!m_dlg.IsValid() || !m_ui) return;
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    const float W = 640.0f, H = 480.0f;
    const float vw = rr.w > 100.0f ? rr.w : 1280.0f;
    const float vh = rr.h > 100.0f ? rr.h : 800.0f;
    m_dlg.SetRect(std::floor((vw - W) * 0.5f), std::floor((vh - H) * 0.5f), W, H);
    if (m_apply.IsValid()) m_apply.SetRect(W - 188, H - 40, 80, 30);
    if (m_cancel.IsValid()) m_cancel.SetRect(W - 100, H - 40, 80, 30);
    if (m_status.IsValid()) m_status.SetRect(330, H - 40, 160, 24);
}

void ThemeVariablesDialog::Refresh() {
    if (!m_ui || !m_list.IsValid()) return;
    for (int i = m_rows - 1; i >= 0; --i) m_ui->ListViewRemoveRow(m_list, i);
    m_rows = 0;
    for (auto it = m_vars.begin(); it != m_vars.end(); ++it) {
        std::string v = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
        m_ui->ListViewAddRow(m_list, "var_" + std::to_string(m_rows),
                             { it.key() + " = " + v });
        ++m_rows;
    }
    if (m_selected < 0 && m_rows > 0) m_selected = 0;
    if (m_selected >= m_rows) m_selected = m_rows - 1;
    m_loading = true;
    m_list.SetInt(PropertyNames::kSelectedIndex, m_selected);
    m_loading = false;
    LoadVar();
}

void ThemeVariablesDialog::LoadVar() {
    if (!m_ui || !m_name.IsValid() || !m_value.IsValid()) return;
    if (m_selected < 0 || m_selected >= m_rows) {
        m_loadedName.clear();
        m_name.SetString(PropertyNames::kTextContent, "");
        m_value.SetString(PropertyNames::kTextContent, "");
        return;
    }
    auto it = m_vars.begin();
    std::advance(it, m_selected);
    m_loadedName = it.key();
    m_name.SetString(PropertyNames::kTextContent, it.key());
    m_value.SetString(PropertyNames::kTextContent,
                      it.value().is_string() ? it.value().get<std::string>() : it.value().dump());
}

void ThemeVariablesDialog::StoreVar() {
    if (!m_ui || !m_name.IsValid() || !m_value.IsValid()) return;
    std::string name = m_name.GetString(PropertyNames::kTextContent);
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
    if (name.empty()) return;
    if (name.rfind("--", 0) != 0) name = "--" + name;
    const std::string value = m_value.GetString(PropertyNames::kTextContent);
    if (!m_loadedName.empty() && m_loadedName != name && m_vars.contains(m_loadedName))
        m_vars.erase(m_loadedName);
    m_vars[name] = value;
    m_loadedName = name;
}

void ThemeVariablesDialog::Open(UICornerstone::UICornerstone* ui, const nlohmann::json& vars,
                                ApplyFn onApply) {
    m_ui = ui;
    m_vars = vars.is_object() ? vars : nlohmann::json::object();
    m_onApply = std::move(onApply);
    EnsureCreated();
    if (!m_dlg.IsValid()) return;
    Layout();
    m_selected = -1;
    Refresh();
    m_dlg.SetBool(PropertyNames::kVisible, 0);
    m_dlg.SetBool(PropertyNames::kVisible, 1);
}

bool ThemeVariablesDialog::IsOpen() const {
    return m_dlg.IsValid() && m_dlg.GetBool(PropertyNames::kPopupVisible);
}

void ThemeVariablesDialog::Close() {
    if (m_dlg.IsValid()) m_dlg.SetBool(PropertyNames::kVisible, 0);
}


// ==================== 可视化主题管理器 ====================
namespace {

std::string themeTrim(const std::string& in) {
    size_t a = 0, b = in.size();
    while (a < b && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

bool themeIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool themeSelector(const std::string& input, bool allowState, std::string& err) {
    const std::string s = themeTrim(input);
    if (s.empty()) { err = u8"选择器不能为空"; return false; }
    if (s == "*") return true;
    size_t i = 0;
    if (s[0] != '.' && s[0] != '#' && s[0] != ':') {
        const size_t begin = i;
        while (i < s.size() && themeIdentChar(s[i])) ++i;
        if (i == begin) { err = u8"选择器类型名不合法"; return false; }
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        const size_t begin = i;
        while (i < s.size() && themeIdentChar(s[i])) ++i;
        if (i == begin) { err = u8"类名不能为空"; return false; }
    }
    if (i < s.size() && s[i] == '#') {
        ++i;
        const size_t begin = i;
        while (i < s.size() && themeIdentChar(s[i])) ++i;
        if (i == begin) { err = u8"ID 不能为空"; return false; }
    }
    if (allowState && i < s.size() && s[i] == ':') {
        ++i;
        const size_t begin = i;
        while (i < s.size() && themeIdentChar(s[i])) ++i;
        const std::string state = s.substr(begin, i - begin);
        if (state != "hover" && state != "pressed" && state != "disabled" && state != "selected") {
            err = u8"状态只能是 hover/pressed/disabled/selected";
            return false;
        }
    }
    if (i != s.size()) { err = u8"选择器含不支持的字符（空格/逗号/组合选择器）"; return false; }
    if (i == 0) { err = u8"选择器不合法"; return false; }
    return true;
}

bool themeQueryKey(const std::string& k) {
    return k == "min-width" || k == "max-width" || k == "min-height" || k == "max-height" ||
           k == "orientation" || k == "min-scale" || k == "max-scale";
}

bool themeNumberText(const std::string& input) {
    const std::string s = themeTrim(input);
    if (s.empty()) return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    if (!end || end == s.c_str()) return false;
    while (std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (*end == 'p' && *(end + 1) == 'x') end += 2;
    while (std::isspace(static_cast<unsigned char>(*end))) ++end;
    return *end == 0;
}

bool themeQuery(const std::string& input, std::string& err) {
    const std::string s = themeTrim(input);
    if (s.empty()) { err = u8"查询不能为空"; return false; }
    if (s[0] == '{') {
        const nlohmann::json j = nlohmann::json::parse(s, nullptr, false);
        if (j.is_discarded() || !j.is_object()) { err = u8"查询对象不是合法 JSON 对象"; return false; }
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!themeQueryKey(it.key())) { err = u8"查询不支持键 " + it.key(); return false; }
            if (it.key() == "orientation") {
                if (!it.value().is_string() ||
                    (it.value().get<std::string>() != "portrait" &&
                     it.value().get<std::string>() != "landscape")) {
                    err = u8"orientation 只能是 portrait/landscape";
                    return false;
                }
            } else if (it.value().is_number()) {
                continue;
            } else if (!it.value().is_string() || !themeNumberText(it.value().get<std::string>())) {
                err = u8"查询键 " + it.key() + u8" 需要数值";
                return false;
            }
        }
        return true;
    }
    if (s.size() < 3 || s.front() != '(' || s.back() != ')') {
        err = u8"查询格式应为 (键: 值) 或 JSON 对象";
        return false;
    }
    const std::string body = themeTrim(s.substr(1, s.size() - 2));
    const size_t colon = body.find(':');
    if (colon == std::string::npos) { err = u8"查询缺少冒号"; return false; }
    const std::string key = themeTrim(body.substr(0, colon));
    const std::string value = themeTrim(body.substr(colon + 1));
    if (!themeQueryKey(key)) { err = u8"查询不支持键 " + key; return false; }
    if (key == "orientation") {
        if (value != "portrait" && value != "landscape") {
            err = u8"orientation 只能是 portrait/landscape";
            return false;
        }
    } else if (!themeNumberText(value)) {
        err = u8"查询值需要数字（可带 px）";
        return false;
    }
    return true;
}

bool themeBoxShadowText(const std::string& input, std::string& err) {
    const std::string s = themeTrim(input);
    if (s.empty()) return true;
    const nlohmann::json j = nlohmann::json::parse(s, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { err = u8"box-shadow 需要 JSON 对象"; return false; }
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string& k = it.key();
        if (k != "color" && k != "offset-x" && k != "offset-y" && k != "blur" && k != "spread") {
            err = u8"box-shadow 不支持键 " + k;
            return false;
        }
        if (k == "color") {
            if (!it.value().is_string()) { err = u8"box-shadow.color 需要颜色字符串"; return false; }
        } else if (!it.value().is_number()) {
            err = u8"box-shadow." + k + u8" 需要数值";
            return false;
        }
    }
    return true;
}

}  // namespace

Control ThemeManagerDialog::MakeLabel(const std::string& text, float x, float y, float w) {
    Control c = m_ui->CreateLabel(text, 18.0f, x, y, w, 24);
    if (c.IsValid()) m_dlg.AddChild(c);
    return c;
}

Control ThemeManagerDialog::MakeEdit(float x, float y, float w, const std::string& value) {
    Control c = m_ui->CreateEditBox(x, y, w, 30);
    if (c.IsValid()) {
        c.SetInt(PropertyNames::kFontSize, 18);
        c.SetString(PropertyNames::kTextContent, value);
        m_dlg.AddChild(c);
    }
    return c;
}

Control ThemeManagerDialog::MakeCombo(
    float x, float y, float w,
    const std::vector<std::pair<std::string, std::string>>& items) {
    Control c = m_ui->CreateComboBox(x, y, w, 30);
    if (c.IsValid()) {
        c.SetBool(PropertyNames::kEditable, true);
        c.SetInt(PropertyNames::kFontSize, 18);
        for (const auto& it : items) m_ui->ComboBoxAddItem(c, it.first, it.second);
        m_dlg.AddChild(c);
    }
    return c;
}

void ThemeManagerDialog::EnsureCreated() {
    if (m_dlg.IsValid() || !m_ui) return;
    m_dlg = m_ui->CreateDialog(u8"应用", u8"取消", 0, 0, 900, 800);
    if (!m_dlg.IsValid()) return;
    m_dlg.SetBool(PropertyNames::kConfirmVisible, 0);
    m_ruleList = m_ui->CreateListView(12, 342, 876, 350);
    if (m_ruleList.IsValid()) {
        m_ruleList.SetEnum(PropertyNames::kMode, PropertyNames::kModeMulti);
        m_ruleList.SetFloat(PropertyNames::kRowHeight, 30.0f);
        m_ruleList.SetFloat(PropertyNames::kHeaderHeight, 30.0f);
        m_ruleList.SetBool(PropertyNames::kCellEditing, false);
        m_ruleList.SetInt(PropertyNames::kFontSize, 18);
        m_ui->ListViewAddColumn(m_ruleList, u8"选择器", 420);
        m_ui->ListViewAddColumn(m_ruleList, u8"声明", 120);
        m_dlg.AddChild(m_ruleList);
        m_ruleList.SetCallback(PropertyNames::kEventListSelectionChanged, [this](const Event&) {
            if (m_loading) return;
            const int idx = m_ruleList.GetInt(PropertyNames::kSelectedIndex);
            if (idx == m_selected) return;
            StoreRule();
            m_selected = idx;
            LoadRule();
        });
        m_ruleList.SetCallback(PropertyNames::kEventItemClick, [this](const Event& e) {
            const int idx = e.GetGridRow();
            if (m_loading || idx < 0 || idx == m_selected) return;
            StoreRule();
            m_selected = idx;
            m_loading = true;
            m_ruleList.SetInt(PropertyNames::kSelectedIndex, idx);
            m_loading = false;
            LoadRule();
        });
    }
    auto addInput = [&](Control& c) {
        if (c.IsValid()) { c.SetInt(PropertyNames::kFontSize, 18); m_dlg.AddChild(c); }
    };
    auto colorInput = [&](float x, float y, float w, const char* def, int flag) -> Control {
        Control c = m_ui->CreateColorPicker(x, y, w, 30, def);
        if (c.IsValid()) {
            c.SetInt(PropertyNames::kFontSize, 18);
            c.SetCallback(PropertyNames::kEventColorChanged, [this, flag](const Event&) { m_colorSet[flag] = true; });
            m_dlg.AddChild(c);
        }
        return c;
    };
    MakeLabel(u8"作用域", 12, 12, 60);
    m_variantCombo = m_ui->CreateComboBox(70, 12, 160, 30);
    if (m_variantCombo.IsValid()) {
        addInput(m_variantCombo);
        m_variantCombo.SetCallback(PropertyNames::kEventSelectionChanged, [this](const Event&) {
            if (m_loading) return;
            const int idx = m_variantCombo.GetInt(PropertyNames::kSelectedIndex);
            if (idx < 0 || idx >= static_cast<int>(m_scopeKeys.size())) return;
            const std::string next = m_scopeKeys[idx];
            if (next == m_variant) return;
            StoreRule();
            m_variant = next;
            RefreshRules();
        });
    }
    m_variantName = MakeEdit(240, 12, 160);
    m_variantAdd = m_ui->CreateButton(u8"新增变体", 410, 12, 100, 30);
    m_variantDel = m_ui->CreateButton(u8"删除作用域", 520, 12, 100, 30);
    m_scopeAddMedia = m_ui->CreateButton(u8"+媒体", 630, 12, 80, 30);
    m_scopeAddContainer = m_ui->CreateButton(u8"+容器", 720, 12, 80, 30);
    if (m_variantAdd.IsValid()) {
        m_dlg.AddChild(m_variantAdd);
        m_variantAdd.SetInt(PropertyNames::kFontSize, 18);
        m_variantAdd.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            std::string name = m_variantName.IsValid()
                ? m_variantName.GetString(PropertyNames::kTextContent) : std::string();
            while (!name.empty() && (name.front() == ' ' || name.front() == '	')) name.erase(name.begin());
            while (!name.empty() && (name.back() == ' ' || name.back() == '	')) name.pop_back();
            if (name.empty()) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"变体名为空");
                return;
            }
            if (!m_draft.contains("variants") || !m_draft["variants"].is_object())
                m_draft["variants"] = nlohmann::json::object();
            StoreRule();
            if (m_draft["variants"].contains(name)) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"变体已存在");
                return;
            }
            m_draft["variants"][name] = { { "variables", nlohmann::json::object() },
                                          { "styles", nlohmann::json::array() } };
            m_variant = "v:" + name;
            if (m_variantName.IsValid()) m_variantName.SetString(PropertyNames::kTextContent, "");
            RefreshVariants();
            RefreshRules();
        });
    }
    if (m_variantDel.IsValid()) {
        m_dlg.AddChild(m_variantDel);
        m_variantDel.SetInt(PropertyNames::kFontSize, 18);
        m_variantDel.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            if (m_variant.empty()) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"不能删除基主题");
                return;
            }
            StoreRule();
            if (m_variant.rfind("v:", 0) == 0) {
                if (m_draft.contains("variants") && m_draft["variants"].is_object())
                    m_draft["variants"].erase(m_variant.substr(2));
            } else if (m_variant.rfind("m:", 0) == 0) {
                const int idx = std::atoi(m_variant.c_str() + 2);
                if (m_draft.contains("media") && m_draft["media"].is_array() &&
                    idx >= 0 && idx < static_cast<int>(m_draft["media"].size()))
                    m_draft["media"].erase(m_draft["media"].begin() + idx);
            } else if (m_variant.rfind("c:", 0) == 0) {
                const int idx = std::atoi(m_variant.c_str() + 2);
                if (m_draft.contains("containerQueries") && m_draft["containerQueries"].is_array() &&
                    idx >= 0 && idx < static_cast<int>(m_draft["containerQueries"].size()))
                    m_draft["containerQueries"].erase(m_draft["containerQueries"].begin() + idx);
            }
            m_variant.clear();
            RefreshVariants();
            RefreshRules();
        });
    }
    MakeLabel(u8"条件ID", 12, 48, 60);
    m_condId = MakeEdit(75, 48, 120);
    MakeLabel(u8"查询", 205, 48, 50);
    m_condQuery = MakeCombo(255, 48, 380, {
        { u8"(max-width: 800px)", u8"(max-width: 800px)" },
        { u8"(min-width: 1200px)", u8"(min-width: 1200px)" },
        { u8"(orientation: portrait)", u8"(orientation: portrait)" },
        { u8"{\"max-width\": 800, \"orientation\": \"portrait\"}", u8"{\"max-width\": 800, \"orientation\": \"portrait\"}" }
    });
    MakeLabel(u8"容器", 645, 48, 50);
    m_condContainer = MakeCombo(695, 48, 193, {
        { u8"panel", u8"panel" },
        { u8".sidebar", u8".sidebar" },
        { u8"panel.sidebar", u8"panel.sidebar" },
        { u8"#sidePanel", u8"#sidePanel" }
    });
    if (m_condId.IsValid()) m_condId.SetBool(PropertyNames::kEnabled, false);
    if (m_condQuery.IsValid()) m_condQuery.SetBool(PropertyNames::kEnabled, false);
    if (m_condContainer.IsValid()) m_condContainer.SetBool(PropertyNames::kEnabled, false);
    MakeLabel(u8"选择器", 12, 84, 80);
    m_selector = MakeCombo(100, 84, 788, {
        { u8"button", u8"button" },
        { u8"label", u8"label" },
        { u8"panel", u8"panel" },
        { u8".primary", u8".primary" },
        { u8"button.primary", u8"button.primary" },
        { u8"button.secondary", u8"button.secondary" },
        { u8"button.danger", u8"button.danger" },
        { u8"button.primary:hover", u8"button.primary:hover" },
        { u8"panel.card", u8"panel.card" },
        { u8"edit-box", u8"edit-box" },
        { u8"*", u8"*" }
    });
    MakeLabel(u8"背景色", 12, 120, 80);
    m_bg = colorInput(100, 120, 300, "#00000000", 0);
    MakeLabel(u8"文字色", 430, 120, 80);
    m_text = colorInput(510, 120, 378, "#FFFFFFFF", 1);
    MakeLabel(u8"边框色", 12, 156, 80);
    m_border = colorInput(100, 156, 300, "#00000000", 2);
    MakeLabel(u8"文字阴影", 430, 156, 80);
    m_textShadow = colorInput(510, 156, 378, "#00000000", 3);
    MakeLabel(u8"字体", 12, 192, 80);
    m_font = m_ui->CreateComboBox(100, 192, 300, 30);
    if (m_font.IsValid()) {
        m_fonts = UICornerstone::UICornerstone::GetFontNames();
        for (const auto& f : m_fonts) m_ui->ComboBoxAddItem(m_font, f, f);
        addInput(m_font);
    }
    MakeLabel(u8"字号", 430, 192, 60);
    m_fontSize = m_ui->CreateNumericUpDown(500, 192, 130, 30);
    if (m_fontSize.IsValid()) {
        m_fontSize.SetFloat(PropertyNames::kRangeMin, 0.0f);
        m_fontSize.SetFloat(PropertyNames::kRangeMax, 200.0f);
        addInput(m_fontSize);
    }
    MakeLabel(u8"圆角", 650, 192, 60);
    m_radius = m_ui->CreateNumericUpDown(710, 192, 178, 30);
    if (m_radius.IsValid()) {
        m_radius.SetFloat(PropertyNames::kRangeMin, 0.0f);
        m_radius.SetFloat(PropertyNames::kRangeMax, 200.0f);
        addInput(m_radius);
    }
    MakeLabel(u8"内边距(上/右/下/左)", 12, 228, 180);
    m_padT = m_ui->CreateNumericUpDown(200, 228, 100, 30);
    m_padR = m_ui->CreateNumericUpDown(310, 228, 100, 30);
    m_padB = m_ui->CreateNumericUpDown(420, 228, 100, 30);
    m_padL = m_ui->CreateNumericUpDown(530, 228, 100, 30);
    for (Control* c : { &m_padT, &m_padR, &m_padB, &m_padL }) {
        if (c->IsValid()) {
            c->SetFloat(PropertyNames::kRangeMin, 0.0f);
            c->SetFloat(PropertyNames::kRangeMax, 200.0f);
            addInput(*c);
        }
    }
    MakeLabel(u8"box-shadow", 12, 264, 100);
    m_boxShadow = MakeCombo(120, 264, 768, {
        { u8"{\"color\":\"#00000033\",\"offset-x\":0,\"offset-y\":4,\"blur\":12,\"spread\":0}",
          u8"{\"color\":\"#00000033\",\"offset-x\":0,\"offset-y\":4,\"blur\":12,\"spread\":0}" },
        { u8"{\"color\":\"#00000066\",\"offset-x\":0,\"offset-y\":6,\"blur\":16,\"spread\":0}",
          u8"{\"color\":\"#00000066\",\"offset-x\":0,\"offset-y\":6,\"blur\":16,\"spread\":0}" },
        { u8"{\"color\":\"#00000080\",\"offset-x\":0,\"offset-y\":10,\"blur\":24,\"spread\":0}",
          u8"{\"color\":\"#00000080\",\"offset-x\":0,\"offset-y\":10,\"blur\":24,\"spread\":0}" }
    });
    m_add = m_ui->CreateButton(u8"新增规则", 12, 300, 100, 30);
    m_del = m_ui->CreateButton(u8"删除规则", 122, 300, 100, 30);
    m_assign = m_ui->CreateButton(u8"类应用到选中", 232, 300, 130, 30);
    m_varsBtn = m_ui->CreateButton(u8"变量…", 372, 300, 90, 30);
    if (m_add.IsValid()) {
        m_dlg.AddChild(m_add);
        m_add.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            StoreRule();
            if (!StoreCondition()) return;
            std::string err;
            std::string selector = m_selector.IsValid()
                ? themeTrim(m_selector.GetString(PropertyNames::kTextContent)) : std::string();
            if (selector.empty()) selector = ".new-rule";
            if (!themeSelector(selector, true, err)) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"选择器：" + err);
                return;
            }
            auto& styles = (*scope())["styles"];
            if (!styles.is_array()) styles = nlohmann::json::array();
            styles.push_back({ { "selector", selector }, { "declarations", nlohmann::json::object() } });
            m_selected = static_cast<int>(styles.size()) - 1;
            RefreshRules();
            SelectRule(m_selected);
        });
    }
    if (m_del.IsValid()) {
        m_dlg.AddChild(m_del);
        m_del.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            auto& styles = (*scope())["styles"];
            if (!styles.is_array() || m_selected < 0 || m_selected >= static_cast<int>(styles.size())) return;
            styles.erase(styles.begin() + m_selected);
            m_selected = std::min(m_selected, static_cast<int>(styles.size()) - 1);
            RefreshRules();
            if (m_selected >= 0) SelectRule(m_selected);
        });
    }
    if (m_assign.IsValid()) {
        m_dlg.AddChild(m_assign);
        m_assign.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            const std::string sel = m_selector.IsValid()
                ? m_selector.GetString(PropertyNames::kTextContent) : std::string();
            const size_t p = sel.find('.');
            if (p == std::string::npos || p + 1 >= sel.size()) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"当前选择器没有类名");
                return;
            }
            std::string cls;
            for (size_t i = p + 1; i < sel.size(); ++i) {
                const char c = sel[i];
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-') cls.push_back(c);
                else break;
            }
            if (cls.empty()) {
                if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"类名为空");
                return;
            }
            if (m_onAssignClass && m_status.IsValid())
                m_status.SetString(PropertyNames::kCaption, m_onAssignClass(cls));
        });
    }
    if (m_varsBtn.IsValid()) {
        m_dlg.AddChild(m_varsBtn);
        m_varsBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            nlohmann::json* sc = scope();
            const nlohmann::json vars = sc->contains("variables") && (*sc)["variables"].is_object()
                ? (*sc)["variables"] : nlohmann::json::object();
            m_varsDlg.Open(m_ui, vars, [this](const nlohmann::json& v, std::string&) {
                (*scope())["variables"] = v;
                return true;
            });
        });
    }
    m_apply = m_ui->CreateButton(u8"应用", 0, 0, 80, 30);
    m_cancel = m_ui->CreateButton(u8"取消", 0, 0, 80, 30);
    if (m_scopeAddMedia.IsValid()) {
        m_dlg.AddChild(m_scopeAddMedia);
        m_scopeAddMedia.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            StoreRule();
            auto& media = m_draft["media"];
            if (!media.is_array()) media = nlohmann::json::array();
            int n = static_cast<int>(media.size()) + 1;
            std::string newId;
            bool clash = true;
            while (clash) {
                newId = "media" + std::to_string(n++);
                clash = false;
                for (const auto* key : { "media", "containerQueries" }) {
                    if (!m_draft.contains(key) || !m_draft[key].is_array()) continue;
                    for (const auto& item : m_draft[key])
                        if (item.is_object() && item.value("id", std::string()) == newId) clash = true;
                }
            }
            media.push_back({ { "id", newId },
                              { "query", "(min-width: 800px)" },
                              { "variables", nlohmann::json::object() },
                              { "styles", nlohmann::json::array() } });
            m_variant = "m:" + std::to_string(media.size() - 1);
            RefreshVariants();
            RefreshRules();
        });
    }
    if (m_scopeAddContainer.IsValid()) {
        m_dlg.AddChild(m_scopeAddContainer);
        m_scopeAddContainer.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            StoreRule();
            auto& cq = m_draft["containerQueries"];
            if (!cq.is_array()) cq = nlohmann::json::array();
            int n = static_cast<int>(cq.size()) + 1;
            std::string newId;
            bool clash = true;
            while (clash) {
                newId = "container" + std::to_string(n++);
                clash = false;
                for (const auto* key : { "media", "containerQueries" }) {
                    if (!m_draft.contains(key) || !m_draft[key].is_array()) continue;
                    for (const auto& item : m_draft[key])
                        if (item.is_object() && item.value("id", std::string()) == newId) clash = true;
                }
            }
            cq.push_back({ { "id", newId },
                           { "container", ".panel" },
                           { "query", "(max-width: 599px)" },
                           { "variables", nlohmann::json::object() },
                           { "styles", nlohmann::json::array() } });
            m_variant = "c:" + std::to_string(cq.size() - 1);
            RefreshVariants();
            RefreshRules();
        });
    }
    if (m_apply.IsValid()) {
        m_dlg.AddChild(m_apply);
        m_apply.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            std::string err;
            if (m_selected >= 0) {
                const std::string selector = m_selector.IsValid()
                    ? themeTrim(m_selector.GetString(PropertyNames::kTextContent)) : std::string();
                if (!themeSelector(selector, true, err)) {
                    if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"选择器：" + err);
                    return;
                }
                if (m_boxShadow.IsValid() &&
                    !themeBoxShadowText(m_boxShadow.GetString(PropertyNames::kTextContent), err)) {
                    if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, err);
                    return;
                }
            }
            if (!StoreCondition()) return;
            StoreRule();
            if (m_onApply && m_onApply(m_draft, err)) {
                Close();
            } else if (m_status.IsValid()) {
                m_status.SetString(PropertyNames::kCaption, err.empty() ? u8"应用失败" : err);
            }
        });
    }
    if (m_cancel.IsValid()) {
        m_dlg.AddChild(m_cancel);
        m_cancel.SetCallback(PropertyNames::kEventClick, [this](const Event&) { Close(); });
    }
    m_status = m_ui->CreateLabel(u8"", 18.0f, 0, 0, 460, 24);
    if (m_status.IsValid()) {
        m_dlg.AddChild(m_status);
        m_status.SetColor(PropertyNames::kText, UIColor{ 0xFF, 0x90, 0x90, 0xFF });
    }
    for (Control* c : { &m_add, &m_del, &m_assign, &m_varsBtn, &m_scopeAddMedia, &m_scopeAddContainer, &m_apply, &m_cancel })
        if (c->IsValid()) c->SetInt(PropertyNames::kFontSize, 18);
}

void ThemeManagerDialog::Layout() {
    if (!m_dlg.IsValid() || !m_ui) return;
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    const float W = 900.0f, H = 800.0f;
    const float vw = rr.w > 100.0f ? rr.w : 1280.0f;
    const float vh = rr.h > 100.0f ? rr.h : 800.0f;
    m_dlg.SetRect(std::floor((vw - W) * 0.5f), std::floor((vh - H) * 0.5f), W, H);
    if (m_apply.IsValid()) m_apply.SetRect(W - 188, H - 40, 80, 30);
    if (m_cancel.IsValid()) m_cancel.SetRect(W - 100, H - 40, 80, 30);
    if (m_status.IsValid()) m_status.SetRect(310, H - 40, 390, 24);
}

bool ThemeManagerDialog::StoreCondition() {
    if (!m_ui) return false;
    if (m_variant.rfind("m:", 0) != 0 && m_variant.rfind("c:", 0) != 0) return true;
    auto fail = [this](const std::string& message) {
        if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, message);
        return false;
    };
    const bool isContainer = m_variant.rfind("c:", 0) == 0;
    const std::string id = m_condId.IsValid()
        ? themeTrim(m_condId.GetString(PropertyNames::kTextContent)) : std::string();
    if (id.empty()) return fail(u8"条件 ID 不能为空");
    // 条件 ID 在 media + containerQueries 中必须唯一；否则 GetActiveMedia
    // 返回的逗号分隔 ID 无法区分条件。
    const std::string currentKey = m_variant;
    auto duplicateIn = [&](const char* key) {
        if (!m_draft.contains(key) || !m_draft[key].is_array()) return false;
        const auto& arr = m_draft[key];
        for (int i = 0; i < static_cast<int>(arr.size()); ++i) {
            if (currentKey == std::string(key == std::string("media") ? "m:" : "c:") +
                std::to_string(i)) continue;
            if (arr[i].is_object() && arr[i].value("id", std::string()) == id) return true;
        }
        return false;
    };
    if (duplicateIn("media") || duplicateIn("containerQueries"))
        return fail(u8"条件 ID 已存在：" + id);
    const std::string query = m_condQuery.IsValid()
        ? m_condQuery.GetString(PropertyNames::kTextContent) : std::string();
    std::string err;
    if (!themeQuery(query, err)) return fail(err);
    std::string container;
    if (isContainer) {
        container = m_condContainer.IsValid()
            ? themeTrim(m_condContainer.GetString(PropertyNames::kTextContent)) : std::string();
        if (!themeSelector(container, false, err)) return fail(u8"容器选择器：" + err);
    }
    nlohmann::json* sc = scope();
    (*sc)["id"] = id;
    const nlohmann::json parsed = nlohmann::json::parse(query, nullptr, false);
    (*sc)["query"] = parsed.is_object() ? parsed : nlohmann::json(query);
    if (isContainer) (*sc)["container"] = container;
    return true;
}

void ThemeManagerDialog::LoadCondition() {
    if (!m_ui) return;
    const bool media = m_variant.rfind("m:", 0) == 0;
    const bool container = m_variant.rfind("c:", 0) == 0;
    const bool cond = media || container;
    if (m_condId.IsValid()) m_condId.SetBool(PropertyNames::kEnabled, cond);
    if (m_condQuery.IsValid()) m_condQuery.SetBool(PropertyNames::kEnabled, cond);
    if (m_condContainer.IsValid()) m_condContainer.SetBool(PropertyNames::kEnabled, container);
    if (!cond) {
        if (m_condId.IsValid()) m_condId.SetString(PropertyNames::kTextContent, "");
        if (m_condQuery.IsValid()) m_condQuery.SetString(PropertyNames::kTextContent, "");
        if (m_condContainer.IsValid()) m_condContainer.SetString(PropertyNames::kTextContent, "");
        return;
    }
    nlohmann::json* sc = scope();
    if (m_condId.IsValid()) m_condId.SetString(PropertyNames::kTextContent, sc->value("id", ""));
    if (m_condQuery.IsValid()) {
        std::string query;
        if (sc->contains("query")) {
            const auto& q = (*sc)["query"];
            query = q.is_string() ? q.get<std::string>() : q.dump();
        }
        m_condQuery.SetString(PropertyNames::kTextContent, query);
    }
    if (m_condContainer.IsValid()) m_condContainer.SetString(PropertyNames::kTextContent, sc->value("container", ""));
}

nlohmann::json* ThemeManagerDialog::scope() {
    if (m_variant.rfind("v:", 0) == 0) {
        const std::string name = m_variant.substr(2);
        if (!m_draft.contains("variants") || !m_draft["variants"].is_object())
            m_draft["variants"] = nlohmann::json::object();
        return &m_draft["variants"][name];
    }
    if (m_variant.rfind("m:", 0) == 0) {
        const int idx = std::atoi(m_variant.c_str() + 2);
        if (m_draft.contains("media") && m_draft["media"].is_array() &&
            idx >= 0 && idx < static_cast<int>(m_draft["media"].size()))
            return &m_draft["media"][idx];
        return &m_draft;
    }
    if (m_variant.rfind("c:", 0) == 0) {
        const int idx = std::atoi(m_variant.c_str() + 2);
        if (m_draft.contains("containerQueries") && m_draft["containerQueries"].is_array() &&
            idx >= 0 && idx < static_cast<int>(m_draft["containerQueries"].size()))
            return &m_draft["containerQueries"][idx];
        return &m_draft;
    }
    return &m_draft;
}

void ThemeManagerDialog::RefreshVariants() {
    if (!m_ui || !m_variantCombo.IsValid()) return;
    m_loading = true;
    m_ui->ComboBoxClearItems(m_variantCombo);
    m_scopeKeys.clear();
    m_scopeKeys.push_back("");
    m_ui->ComboBoxAddItem(m_variantCombo, u8"基主题", "");
    if (m_draft.contains("variants") && m_draft["variants"].is_object()) {
        for (auto it = m_draft["variants"].begin(); it != m_draft["variants"].end(); ++it) {
            const std::string key = "v:" + it.key();
            m_scopeKeys.push_back(key);
            m_ui->ComboBoxAddItem(m_variantCombo, u8"变体: " + it.key(), key);
        }
    }
    auto addCond = [&](const char* arrayKey, const char* prefix) {
        if (!m_draft.contains(arrayKey) || !m_draft[arrayKey].is_array()) return;
        const auto& arr = m_draft[arrayKey];
        for (int i = 0; i < static_cast<int>(arr.size()); ++i) {
            const std::string id = arr[i].value("id", std::to_string(i));
            std::string query;
            if (arr[i].contains("query")) {
                const auto& q = arr[i]["query"];
                query = q.is_string() ? q.get<std::string>() : q.dump();
            }
            const std::string key = std::string(prefix) + std::to_string(i);
            m_scopeKeys.push_back(key);
            m_ui->ComboBoxAddItem(m_variantCombo,
                std::string(prefix[0] == 'm' ? u8"媒体: " : u8"容器: ") + id + " " + query, key);
        }
    };
    addCond("media", "m:");
    addCond("containerQueries", "c:");
    int idx = 0;
    for (int i = 0; i < static_cast<int>(m_scopeKeys.size()); ++i)
        if (m_scopeKeys[i] == m_variant) { idx = i; break; }
    if (idx == 0) m_variant.clear();
    m_variantCombo.SetInt(PropertyNames::kSelectedIndex, idx);
    m_loading = false;
}

void ThemeManagerDialog::RefreshRules() {
    if (!m_ui || !m_ruleList.IsValid()) return;
    for (int i = m_ruleRows - 1; i >= 0; --i) m_ui->ListViewRemoveRow(m_ruleList, i);
    m_ruleRows = 0;
    nlohmann::json* sc = scope();
    const auto& styles = sc->contains("styles") ? (*sc)["styles"] : nlohmann::json();
    const int n = styles.is_array() ? static_cast<int>(styles.size()) : 0;
    for (int i = 0; i < n; ++i) {
        const auto& r = styles[i];
        const int decls = (r.contains("declarations") && r["declarations"].is_object())
                              ? static_cast<int>(r["declarations"].size()) : 0;
        m_ui->ListViewAddRow(m_ruleList, "theme_rule_" + std::to_string(i),
                             { r.value("selector", ""), std::to_string(decls) });
        ++m_ruleRows;
    }
    if (m_selected < 0 && n > 0) m_selected = 0;
    if (m_selected >= n) m_selected = n - 1;
    m_loading = true;
    m_ruleList.SetInt(PropertyNames::kSelectedIndex, m_selected);
    m_loading = false;
    LoadRule();
    LoadCondition();
}

void ThemeManagerDialog::SelectRule(int index) {
    if (index < 0) return;
    m_loading = true;
    m_ruleList.SetInt(PropertyNames::kSelectedIndex, index);
    m_loading = false;
    m_selected = index;
    LoadRule();
}

void ThemeManagerDialog::StoreRule() {
    if (!StoreCondition()) return;
    nlohmann::json* sc = scope();
    if (!m_ui || m_selected < 0 || !sc->contains("styles") ||
        !(*sc)["styles"].is_array() || m_selected >= static_cast<int>((*sc)["styles"].size()))
        return;
    std::string err;
    const std::string selector = m_selector.IsValid()
        ? themeTrim(m_selector.GetString(PropertyNames::kTextContent)) : std::string();
    if (!themeSelector(selector, true, err)) {
        if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"选择器：" + err);
        return;
    }
    if (m_boxShadow.IsValid() &&
        !themeBoxShadowText(m_boxShadow.GetString(PropertyNames::kTextContent), err)) {
        if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, err);
        return;
    }
    auto& rule = (*sc)["styles"][m_selected];
    if (!selector.empty()) rule["selector"] = selector;
    if (!rule.contains("declarations") || !rule["declarations"].is_object())
        rule["declarations"] = nlohmann::json::object();
    auto& d = rule["declarations"];
    auto putColor = [&](const char* key, Control& ctl, int flag) {
        if (!ctl.IsValid() || !m_colorSet[flag]) { d.erase(key); return; }
        const std::string v = ctl.GetString(PropertyNames::kColor);
        if (v.empty()) d.erase(key); else d[key] = v;
    };
    putColor("background", m_bg, 0);
    putColor("text-color", m_text, 1);
    putColor("border-color", m_border, 2);
    putColor("text-shadow", m_textShadow, 3);
    if (m_font.IsValid()) {
        const int fi = m_font.GetInt(PropertyNames::kSelectedIndex);
        if (fi >= 0 && fi < static_cast<int>(m_fonts.size())) d["font-family"] = m_fonts[fi];
        else d.erase("font-family");
    }
    if (m_fontSize.IsValid()) {
        const float v = m_fontSize.GetFloat(PropertyNames::kValue);
        if (v > 0.0f) d["font-size"] = v; else d.erase("font-size");
    }
    if (m_radius.IsValid()) {
        const float v = m_radius.GetFloat(PropertyNames::kValue);
        if (v > 0.0f) d["border-radius"] = v; else d.erase("border-radius");
    }
    {
        const float t = m_padT.IsValid() ? m_padT.GetFloat(PropertyNames::kValue) : 0.0f;
        const float r = m_padR.IsValid() ? m_padR.GetFloat(PropertyNames::kValue) : 0.0f;
        const float b = m_padB.IsValid() ? m_padB.GetFloat(PropertyNames::kValue) : 0.0f;
        const float l = m_padL.IsValid() ? m_padL.GetFloat(PropertyNames::kValue) : 0.0f;
        if (t == 0.0f && r == 0.0f && b == 0.0f && l == 0.0f) {
            d.erase("content-padding");
        } else {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%.0f %.0f %.0f %.0f", t, r, b, l);
            d["content-padding"] = buf;
        }
    }
    if (m_boxShadow.IsValid()) {
        const std::string v = m_boxShadow.GetString(PropertyNames::kTextContent);
        if (v.empty()) {
            d.erase("box-shadow");
        } else {
            nlohmann::json b = nlohmann::json::parse(v, nullptr, false);
            if (b.is_object()) d["box-shadow"] = b;
            else if (m_status.IsValid()) m_status.SetString(PropertyNames::kCaption, u8"box-shadow 需要 JSON 对象");
        }
    }
}

void ThemeManagerDialog::LoadRule() {
    if (!m_ui) return;
    auto set = [](Control& c, const std::string& v) {
        if (c.IsValid()) c.SetString(PropertyNames::kTextContent, v);
    };
    nlohmann::json* sc = scope();
    const auto& styles = sc->contains("styles") ? (*sc)["styles"] : nlohmann::json();
    if (!styles.is_array() || m_selected < 0 || m_selected >= static_cast<int>(styles.size())) {
        set(m_selector, "");
        set(m_boxShadow, "");
        if (m_padT.IsValid()) m_padT.SetFloat(PropertyNames::kValue, 0.0f);
        if (m_padR.IsValid()) m_padR.SetFloat(PropertyNames::kValue, 0.0f);
        if (m_padB.IsValid()) m_padB.SetFloat(PropertyNames::kValue, 0.0f);
        if (m_padL.IsValid()) m_padL.SetFloat(PropertyNames::kValue, 0.0f);
        for (int i = 0; i < 4; ++i) m_colorSet[i] = false;
        if (m_bg.IsValid()) m_bg.SetString(PropertyNames::kColor, "#00000000");
        if (m_text.IsValid()) m_text.SetString(PropertyNames::kColor, "#FFFFFFFF");
        if (m_border.IsValid()) m_border.SetString(PropertyNames::kColor, "#00000000");
        if (m_textShadow.IsValid()) m_textShadow.SetString(PropertyNames::kColor, "#00000000");
        if (m_font.IsValid()) m_font.SetInt(PropertyNames::kSelectedIndex, -1);
        if (m_fontSize.IsValid()) m_fontSize.SetFloat(PropertyNames::kValue, 0.0f);
        if (m_radius.IsValid()) m_radius.SetFloat(PropertyNames::kValue, 0.0f);
        return;
    }
    const auto& r = styles[m_selected];
    set(m_selector, r.value("selector", ""));
    const nlohmann::json d = (r.contains("declarations") && r["declarations"].is_object())
                                 ? r["declarations"] : nlohmann::json::object();
    auto getStr = [&](const char* key) -> std::string {
        auto it = d.find(key);
        if (it == d.end()) return "";
        if (it->is_string()) return it->get<std::string>();
        return it->dump();
    };
    auto setColor = [&](Control& c, const char* key, int flag, const char* fallback) {
        const std::string v = getStr(key);
        m_colorSet[flag] = !v.empty();
        if (c.IsValid()) c.SetString(PropertyNames::kColor, v.empty() ? fallback : v);
    };
    setColor(m_bg, "background", 0, "#00000000");
    setColor(m_text, "text-color", 1, "#FFFFFFFF");
    setColor(m_border, "border-color", 2, "#00000000");
    setColor(m_textShadow, "text-shadow", 3, "#00000000");
    if (m_font.IsValid()) {
        const std::string f = getStr("font-family");
        int fi = -1;
        for (int i = 0; i < static_cast<int>(m_fonts.size()); ++i)
            if (m_fonts[i] == f) { fi = i; break; }
        m_font.SetInt(PropertyNames::kSelectedIndex, fi);
    }
    if (m_fontSize.IsValid()) m_fontSize.SetFloat(PropertyNames::kValue,
        std::strtof(getStr("font-size").c_str(), nullptr));
    if (m_radius.IsValid()) m_radius.SetFloat(PropertyNames::kValue,
        std::strtof(getStr("border-radius").c_str(), nullptr));
    {
        const std::string cp = getStr("content-padding");
        float vals[4] = { 0, 0, 0, 0 };
        int n = 0;
        const char* p = cp.c_str();
        while (*p && n < 4) {
            while (*p == ' ' || *p == '	') ++p;
            if (!*p) break;
            char* e = nullptr;
            const float v = std::strtof(p, &e);
            if (e == p) break;
            vals[n++] = v;
            p = e;
        }
        if (n == 1) { vals[1] = vals[2] = vals[3] = vals[0]; }
        else if (n == 2) { vals[2] = vals[0]; vals[3] = vals[1]; }
        if (m_padT.IsValid()) m_padT.SetFloat(PropertyNames::kValue, vals[0]);
        if (m_padR.IsValid()) m_padR.SetFloat(PropertyNames::kValue, vals[1]);
        if (m_padB.IsValid()) m_padB.SetFloat(PropertyNames::kValue, vals[2]);
        if (m_padL.IsValid()) m_padL.SetFloat(PropertyNames::kValue, vals[3]);
    }
    set(m_boxShadow, getStr("box-shadow"));
}

void ThemeManagerDialog::Open(UICornerstone::UICornerstone* ui, const nlohmann::json& theme,
                              ApplyFn onApply, AssignClassFn onAssignClass) {
    m_ui = ui;
    m_draft = theme.is_object() ? theme : nlohmann::json::object();
    m_onApply = std::move(onApply);
    m_onAssignClass = std::move(onAssignClass);
    m_selected = -1;
    m_variant.clear();
    EnsureCreated();
    if (!m_dlg.IsValid()) return;
    if (m_variantName.IsValid()) m_variantName.SetString(PropertyNames::kTextContent, "");
    Layout();
    RefreshVariants();
    RefreshRules();
    m_dlg.SetBool(PropertyNames::kVisible, 0);
    m_dlg.SetBool(PropertyNames::kVisible, 1);
}

bool ThemeManagerDialog::IsOpen() const {
    return m_dlg.IsValid() && m_dlg.GetBool(PropertyNames::kPopupVisible);
}

void ThemeManagerDialog::Close() {
    if (m_dlg.IsValid()) m_dlg.SetBool(PropertyNames::kVisible, 0);
}


void TextEditorDialog::EnsureCreated() {
    if (m_dlg.IsValid() || !m_ui) return;
    m_dlg = m_ui->CreateDialog(u8"应用", u8"取消", 0, 0, 760, 560);
    if (!m_dlg.IsValid()) return;
    // 回车保护 + 隐藏内置确认按钮：改用自定义“应用”（校验失败不关闭 ✗）
    m_dlg.SetBool(PropertyNames::kConfirmVisible, 0);
    m_confirmBtn = m_ui->FromHandle(m_dlg.GetPtr(PropertyNames::kConfirmButton));
    if (m_confirmBtn.IsValid()) m_confirmBtn.SetBool(PropertyNames::kVisible, 0);
    m_applyBtn = m_ui->CreateButton(u8"应用", 0, 0, 80, 28);
    if (m_applyBtn.IsValid()) {
        m_dlg.AddChild(m_applyBtn);
        m_applyBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            if (!ApplyFromBody()) return;   // 校验失败：保持窗口/输入
            m_dlg.SetBool(PropertyNames::kVisible, 0);   // 成功才关闭
        });
    }
    if (m_showTop) {
        m_top = m_ui->CreateTextArea(12, 12, 736, 64);
        if (m_top.IsValid()) {
            m_top.SetString(PropertyNames::kFont, "maplemono-nf-cn-regular");
            m_dlg.AddChild(m_top);
        }
    }
    m_sig = m_ui->CreateLabel("", 14.0f, 12, m_showTop ? 84 : 12, 736, 28);
    if (m_sig.IsValid()) {
        m_sig.SetString(PropertyNames::kFont, "maplemono-nf-cn-regular");
        m_sig.SetColor(PropertyNames::kText, UIColor{0x9A, 0xA7, 0xB8, 0xFF});
        m_sig.SetBool(PropertyNames::kVisible, 0);
        m_dlg.AddChild(m_sig);
    }
    m_body = m_ui->CreateTextArea(12, m_showTop ? 84 : 12, 736, 424);
    if (!m_body.IsValid()) return;
    m_body.SetString(PropertyNames::kFont, "maplemono-nf-cn-regular");
    m_body.SetBool(PropertyNames::kWordWrap, 1);   // 自动换行（长行不横向丢光标 ✗）
    // 光标跟随（引擎 ensureCursorVisible 之外的兜底）：末尾追加/退格输入 → 滚到底；
    // 中间编辑不打扰。scroll-y 由引擎钳制到最大滚动量 ✓。
    m_body.SetCallback(PropertyNames::kEventTextChanged, [this](const Event& e) {
        const std::string t = e.GetTextChanged();
        const bool tailEdit =
            (t.size() >= m_lastBody.size() && t.compare(0, m_lastBody.size(), m_lastBody) == 0) ||
            (t.size() <= m_lastBody.size() && m_lastBody.compare(0, t.size(), t) == 0);
        if (tailEdit) m_body.SetInt(PropertyNames::kScrollY, 1 << 20);
        m_lastBody = t;
    });
    m_dlg.AddChild(m_body);
    m_zoom = m_ui->CreateButton(u8"放大", 12, 512, 96, 28);
    if (m_zoom.IsValid()) {
        m_dlg.AddChild(m_zoom);
        m_zoom.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            ToggleExpanded();
        });
    }
    m_slider = m_ui->CreateSlider(120, 512, 170, 22, 10.0f, 28.0f, (float)m_fontSize);
    if (m_slider.IsValid()) {
        m_dlg.AddChild(m_slider);
        m_slider.SetCallback(PropertyNames::kEventValueChanged, [this](const Event& e) {
            ApplyFontSize((int)std::lround(e.GetValueChanged()));
        });
    }
    m_label = m_ui->CreateLabel(u8"字号", 13.0f, 298, 512, 90, 22);
    if (m_label.IsValid()) m_dlg.AddChild(m_label);
    m_statusLabel = m_ui->CreateLabel(u8"", 12.0f, 400, 512, 170, 22);
    if (m_statusLabel.IsValid()) {
        m_statusLabel.SetColor(PropertyNames::kText, UIColor{ 0xFF, 0x90, 0x90, 0xFF });
        m_statusLabel.SetBool(PropertyNames::kVisible, 0);
        m_dlg.AddChild(m_statusLabel);
    }
    ApplyFontSize(m_fontSize);
}

bool TextEditorDialog::ApplyFromBody() {
    std::string topText = m_top.IsValid()
        ? ReadLong(m_ui ? m_ui->Handle() : nullptr, m_top, PropertyNames::kTextContent)
        : std::string();
    std::string bodyText = m_body.IsValid()
        ? ReadLong(m_ui ? m_ui->Handle() : nullptr, m_body, PropertyNames::kTextContent)
        : std::string();
    const bool ok = m_onApply ? m_onApply(topText, bodyText) : true;
    if (m_statusLabel.IsValid()) {
        if (!ok) {
            m_statusLabel.SetString(PropertyNames::kCaption, u8"应用失败：请检查输入");
            m_statusLabel.SetBool(PropertyNames::kVisible, 1);
        } else {
            m_statusLabel.SetBool(PropertyNames::kVisible, 0);
        }
    }
    return ok;
}

void TextEditorDialog::Layout() {
    if (!m_dlg.IsValid() || !m_ui) return;
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    const float vw = rr.w > 100.0f ? rr.w : 1280.0f;
    const float vh = rr.h > 100.0f ? rr.h : 800.0f;
    const float W = m_expanded ? std::floor(vw * 0.92f) : 760.0f;
    const float H = m_expanded ? std::floor(vh * 0.92f) : 560.0f;
    m_dlg.SetRect(std::floor((vw - W) * 0.5f), std::floor((vh - H) * 0.5f), W, H);
    m_dlg.SetBool(PropertyNames::kVisible, 0);   // 重开触发 Dialog 按钮重排 ✓
    m_dlg.SetBool(PropertyNames::kVisible, 1);
    if (m_top.IsValid()) m_top.SetRect(12, 12, W - 24, 64);
    const bool hasSig = m_sig.IsValid() && !m_sig.GetString(PropertyNames::kCaption).empty();
    if (m_sig.IsValid()) {
        m_sig.SetRect(12, m_showTop ? 84 : 12, W - 24, 28);
        m_sig.SetBool(PropertyNames::kVisible, hasSig);
    }
    const float bodyY = hasSig ? ((m_showTop ? 84 : 12) + 32) : (m_showTop ? 84 : 12);
    if (m_body.IsValid())
        m_body.SetRect(12, bodyY, W - 24, H - bodyY - 64);
    if (m_zoom.IsValid()) {
        m_zoom.SetRect(12, H - 40, 96, 28);
        m_zoom.SetString(PropertyNames::kCaption, m_expanded ? u8"还原" : u8"放大");
    }
    if (m_slider.IsValid()) m_slider.SetRect(120, H - 38, 170, 22);
    if (m_label.IsValid()) m_label.SetRect(298, H - 38, 90, 22);
    if (m_statusLabel.IsValid()) m_statusLabel.SetRect(400, H - 38, 170, 22);
    if (m_applyBtn.IsValid()) {
        UIRect cr = m_confirmBtn.IsValid() ? m_confirmBtn.GetRect() : UIRect{ 0, 0, 0, 0 };
        if (cr.w <= 1.0f) cr = { W - 12 - 80, H - 40, 80, 28 };
        m_applyBtn.SetRect(cr.x, cr.y, cr.w, cr.h);
    }
}

void TextEditorDialog::Open(
    UICornerstone::UICornerstone* ui, bool showTop, const std::string& topText,
    const std::string& bodyText,
    std::function<bool(const std::string&, const std::string&)> onApply,
    const std::string& signature) {
    m_ui = ui;
    m_showTop = showTop;
    m_onApply = std::move(onApply);
    EnsureCreated();
    if (!m_dlg.IsValid()) return;
    if (m_top.IsValid()) m_top.SetString(PropertyNames::kTextContent, topText);
    if (m_body.IsValid()) {
        m_body.SetString(PropertyNames::kTextContent, bodyText);
        // 重开复位滚动（否则沿用上次滚到底 → 看起来像"JSON 被截断" ✗）
        m_body.SetInt(PropertyNames::kScrollX, 0);
        m_body.SetInt(PropertyNames::kScrollY, 0);
    }
    m_lastBody = bodyText;
    if (m_sig.IsValid()) {
        m_sig.SetString(PropertyNames::kCaption, signature);
        m_sig.SetBool(PropertyNames::kVisible, !signature.empty());
    }
    if (m_statusLabel.IsValid()) m_statusLabel.SetBool(PropertyNames::kVisible, 0);
    ApplyFontSize(m_fontSize);
    Layout();
    if (m_body.IsValid()) {
        m_body.SetInt(PropertyNames::kScrollX, 0);
        m_body.SetInt(PropertyNames::kScrollY, 0);
    }
}

bool TextEditorDialog::IsOpen() const {
    return m_dlg.IsValid() && m_dlg.GetBool(PropertyNames::kPopupVisible);
}

void TextEditorDialog::Close() {
    if (m_dlg.IsValid()) m_dlg.SetBool(PropertyNames::kVisible, 0);
}

void TextEditorDialog::Drag(float x, float y, bool down) {
    if (!m_dlg.IsValid() || !m_dlg.GetBool(PropertyNames::kPopupVisible)) return;
    const UIRect r = m_dlg.GetRect();
    auto contains = [](const Control& c, float px, float py) {
        if (!c.IsValid()) return false;
        const UIRect cr = c.GetRect();
        return px >= cr.x && px < cr.x + cr.w && py >= cr.y && py < cr.y + cr.h;
    };
    if (!down) { m_dragging = false; return; }
    if (!m_dragging) {
        if (x < r.x || x > r.x + r.w || y < r.y || y > r.y + r.h) return;
        // 文本区/按钮是可交互区，其余空白区都可拖动（含标题与边距）。
        if (contains(m_body, x, y) || contains(m_top, x, y) ||
            contains(m_zoom, x, y) || contains(m_slider, x, y) ||
            contains(m_applyBtn, x, y) || contains(m_confirmBtn, x, y) ||
            contains(m_statusLabel, x, y))
            return;
        m_dragging = true;
        m_dragOffX = x - r.x;
        m_dragOffY = y - r.y;
        return;
    }
    m_dlg.SetRect(x - m_dragOffX, y - m_dragOffY, r.w, r.h);
}

bool CanvasPane::pointInAnyVisiblePopup(float x, float y) {
    if (m_ui && m_ui->IsPointInVisiblePopup(x, y)) return true;
    if (m_viewport && m_viewport->IsPointInVisiblePopup(x, y)) return true;
    return false;
}

void CanvasPane::DragSlotDialog(float x, float y, bool down) {
    if (!m_slotDlg.IsValid() || !m_slotDlg.GetBool(PropertyNames::kVisible)) {
        m_slotDlgDragging = false;
        return;
    }
    const UIRect r = m_slotDlg.GetRect();
    if (!down) {
        m_slotDlgDragging = false;
        return;
    }
    if (!m_slotDlgDragging) {
        if (x < r.x || x > r.x + r.w || y < r.y || y > r.y + r.h) return;
        // ComboBox 下拉列表的滚动条是独立浮层：其拖动不得带动槽配置窗。
        // 注：引擎 IsPointInVisiblePopup 对槽配置窗自身也返回 1，无法区分“内部下拉”
        // 与“槽窗自身”；此处按滚动条几何做窄排除，画布侧已改用引擎查询。
        // 下拉宽度=ComboBox 宽、滚动条贴右缘，出现在控件上方/下方（按空间翻转）。
        auto onComboScrollbar = [&](Control& combo) {
            if (!combo.IsValid()) return false;
            const int count = m_ui->ComboBoxGetItemCount(combo);
            int maxVis = combo.GetInt(PropertyNames::kMaxVisibleItems);
            if (maxVis <= 0) maxVis = 6;
            if (count <= maxVis) return false;
            float itemH = combo.GetFloat(PropertyNames::kItemHeight);
            if (itemH <= 0.0f) itemH = 24.0f;
            const float popH = maxVis * itemH + 8.0f;
            const UIRect cr = combo.GetRect();   // 弹窗内局部坐标
            const float sx1 = r.x + cr.x + cr.w - 18.0f;
            const float sx2 = r.x + cr.x + cr.w + 2.0f;
            const float below1 = r.y + cr.y + cr.h;
            const float below2 = below1 + popH;
            const float above1 = r.y + cr.y - popH;
            const float above2 = r.y + cr.y;
            return x >= sx1 && x <= sx2 &&
                   ((y >= below1 && y <= below2) || (y >= above1 && y <= above2));
        };
        if (onComboScrollbar(m_slotTargetCombo) || onComboScrollbar(m_slotKindCombo) ||
            onComboScrollbar(m_slotTypeCombo))
            return;
        // 空白区域均可拖动；仅排除可交互控件，避免抢走点击
        auto over = [&r](const Control& c, float px, float py) {
            if (!c.IsValid()) return false;
            const UIRect cr = c.GetRect();   // Popup 子控件为弹窗内局部坐标
            return px >= r.x + cr.x && px < r.x + cr.x + cr.w &&
                   py >= r.y + cr.y && py < r.y + cr.y + cr.h;
        };
        const Control kInteractive[] = {
            m_slotTargetCombo, m_slotEditBtn, m_slotPropBtn, m_slotClearBtn,
            m_slotTypeCombo, m_slotAddBtn, m_slotCellRow, m_slotCellCol,
            m_slotCloseBtn};
        for (const Control& c : kInteractive)
            if (over(c, x, y)) return;
        m_slotDlgDragging = true;
        m_slotDlgDragOffX = x - r.x;
        m_slotDlgDragOffY = y - r.y;
        return;
    }
    float nx = x - m_slotDlgDragOffX;
    float ny = y - m_slotDlgDragOffY;
    // 限制在窗口客户区内，避免拖出后无法找回
    float winW = 0.0f, winH = 0.0f;
    if (m_ui->GetWindowSize(winW, winH) && winW > 0.0f && winH > 0.0f) {
        const float maxX = (std::max)(8.0f, winW - r.w - 8.0f);
        const float maxY = (std::max)(8.0f, winH - r.h - 8.0f);
        nx = std::clamp(nx, 8.0f, maxX);
        ny = std::clamp(ny, 8.0f, maxY);
    }
    m_slotDlg.SetRect(nx, ny, r.w, r.h);
}

// F3.5：原始 JSON 视图——展示所选控件节点（无选中=整布局），应用时替换并重建 ✓
static nlohmann::json* findLayoutNodeById(nlohmann::json& node, const std::string& id) {
    if (node.is_object() && node.value("id", std::string()) == id) return &node;
    if (node.contains("children") && node["children"].is_array())
        for (auto& ch : node["children"])
            if (auto* hit = findLayoutNodeById(ch, id)) return hit;
    return nullptr;
}

// C4：JSON 视图/载入剥离幽灵（旧版泄漏或异常路径兜底——不展示 _compGhost ✗）
static void stripGhostJson(nlohmann::json& j) {
    if (j.is_object()) {
        j.erase("_compGhost");
        if (j.contains("children") && j["children"].is_array()) {
            auto& arr = j["children"];
            for (auto it = arr.begin(); it != arr.end();) {
                if (it->is_object() && it->contains("_compGhost")) it = arr.erase(it);
                else { stripGhostJson(*it); ++it; }
            }
        }
        for (auto& el : j.items())
            if (el.key() != "children") stripGhostJson(el.value());
    } else if (j.is_array()) {
        for (auto& v : j) stripGhostJson(v);
    }
}

bool CanvasPane::ApplyThemeFile(const std::string& path) {
    if (!m_ui || m_previewMode || IsEditingComponent()) {
        setStatusHint(u8"当前模式不能应用主题：请退出预览/组件编辑");
        return false;
    }
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) {
        setStatusHint(u8"主题文件不存在：" + path);
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        setStatusHint(u8"主题文件不是合法 JSON 对象");
        return false;
    }
    // 允许直接给主题对象，也允许从布局 JSON 的 theme 字段加载。
    if (j.contains("theme") && j["theme"].is_object()) j = j["theme"];
    m_theme = std::move(j);
    commitUndo("theme");
    setStatusHint(u8"主题已加载：" + path + u8"（预览/导出生效）");
    return true;
}

void CanvasPane::ShowThemeDialog() {
    if (!m_ui || IsEditingComponent()) return;
    const std::string body = m_theme.empty() ? std::string(R"({"fonts":{},"colors":{}})") : m_theme.dump(2);
    m_themeEditor.Open(m_ui, false, "", body, [this](const std::string&, const std::string& text) {
        nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            setStatusHint(u8"主题应用失败：需要 JSON 对象");
            return false;
        }
        m_theme = std::move(j);
        commitUndo("theme");
        setStatusHint(u8"主题已应用：预览/导出生效");
        return true;
    });
}

void CanvasPane::ShowThemeManagerDialog() {
    if (!m_ui || m_previewMode || IsEditingComponent()) return;
    m_themeMgr.Open(m_ui, m_theme,
        [this](const nlohmann::json& j, std::string& err) {
            if (!j.is_object()) { err = u8"主题必须是 JSON 对象"; return false; }
            m_theme = j;
            commitUndo("theme");
            setStatusHint(u8"主题已应用：预览/导出生效");
            return true;
        },
        [this](const std::string& cls) { return assignStyleClassToSelection(cls); });
}



std::string CanvasPane::assignStyleClassToSelection(const std::string& cls) {
    if (cls.empty()) return u8"类名为空";
    std::vector<std::string> ids = m_selIds;
    if (ids.empty() && !m_selectedId.empty()) ids.push_back(m_selectedId);
    if (ids.empty()) return u8"请先选中控件";
    int changed = 0;
    for (const auto& id : ids) {
        ControlModel* m = findModel(id);
        if (!m) continue;
        auto& v = m->props.extended["classes"];
        std::vector<std::string> classes;
        if (v.is_array()) {
            for (const auto& x : v) if (x.is_string()) classes.push_back(x.get<std::string>());
        } else if (v.is_string()) {
            std::string s = v.get<std::string>();
            size_t p = 0;
            while (p < s.size()) {
                size_t q = s.find(' ', p);
                std::string t = s.substr(p, q == std::string::npos ? std::string::npos : q - p);
                if (!t.empty()) classes.push_back(t);
                if (q == std::string::npos) break;
                p = q + 1;
            }
        }
        if (std::find(classes.begin(), classes.end(), cls) != classes.end()) continue;
        classes.push_back(cls);
        v = nlohmann::json::array();
        std::string joined;
        for (const auto& c : classes) {
            v.push_back(c);
            if (!joined.empty()) joined += ' ';
            joined += c;
        }
        if (PlacedControl* pc = placedById(id); pc && pc->ctl.IsValid())
            pc->ctl.SetString(PropertyNames::kClasses, joined);
        ++changed;
    }
    if (changed > 0) {
        commitUndo("classes:" + m_selectedId);
        return u8"已为 " + std::to_string(changed) + u8" 个控件添加类 ." + cls;
    }
    return u8"选中控件已包含类 ." + cls;
}

// CR20261121001：声明式槽控件管理（目标/槽位枚举 + JSON 编辑）
static nlohmann::json* resolveExtendedPath(nlohmann::json& root,
                                           const std::vector<std::string>& path) {
    nlohmann::json* cur = &root;
    for (const auto& tok : path) {
        if (cur->is_array()) {
            int idx = -1;
            try { idx = std::stoi(tok); } catch (...) { return nullptr; }
            if (idx < 0 || idx >= (int)cur->size()) return nullptr;
            cur = &(*cur)[(size_t)idx];
        } else if (cur->is_object()) {
            if (!cur->contains(tok)) return nullptr;
            cur = &(*cur)[tok];
        } else {
            return nullptr;
        }
    }
    return cur;
}

// 新建槽控件可选类型（槽 JSON type；不含嵌套宿主/组件实例）
static const char* const kSlotNewTypes[] = {
    "check-box", "label", "button", "edit-box", "image",
    "progress-bar", "combo-box", "text-area", "slider",
    "color-picker", "numeric-up-down", "scroll-bar", "shape"
};

// CR20261126001：槽目标稳定键——属性面板临时编辑需要从缓存定位对应 ghost。
static std::string slotTargetMatchKey(const std::vector<std::string>& path,
                                      const std::string& slotKey,
                                      bool cellEntry, int cellCol) {
    std::string k;
    for (const auto& p : path) { k += "/"; k += p; }
    k += "|";
    k += cellEntry ? ("cell:" + std::to_string(cellCol)) : slotKey;
    return k;
}
static std::string menuItemMatchKey(const std::string& itemPath) {
    // itemPath 形如 "menu:0/1/2"（菜单索引/条目索引/子条目索引）
    if (itemPath.rfind("menu:", 0) != 0) return itemPath;
    std::vector<std::string> toks;
    std::string rest = itemPath.substr(5);
    size_t start = 0;
    while (true) {
        const size_t slash = rest.find('/', start);
        toks.push_back(rest.substr(start, slash == std::string::npos
                                              ? std::string::npos : slash - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (toks.empty()) return itemPath;
    std::vector<std::string> path{ "menus", toks[0] };
    for (size_t i = 1; i < toks.size(); ++i) {
        path.push_back("items");
        path.push_back(toks[i]);
    }
    return slotTargetMatchKey(path, PropertyNames::kJsonLeadingControl, false, -1);
}

// CR20261121001 第三批：槽控件 JSON → 设计画布 ghost 属性。
// 槽 JSON 语义与引擎 LayoutParser 对齐（caption/colors/checked/alignment 等），
// 但不写模型、不记录撤销——模型仍是唯一数据源，ghost 只做视觉回放。
void CanvasPane::applyCaptionLabelProps(Control ctl, const std::string& type,
                                        const nlohmann::json& cl) {
    if (!ctl.IsValid() || !m_viewport || cl.is_object() == false ||
        (type != "button" && type != "check-box"))
        return;
    // Engine CR20261127003：空 caption 时 GetPtr 懒创建 caption-label。
    void* h = ctl.GetPtr(PropertyNames::kCaptionLabel);
    Control inner = h ? m_viewport->FromHandle(h) : Control();
    if (!inner.IsValid()) return;
    if (cl.contains("caption") && cl["caption"].is_string())
        inner.SetString(PropertyNames::kCaption, cl["caption"].get<std::string>());
    if (cl.contains("font") && cl["font"].is_object()) {
        const auto& f = cl["font"];
        if (f.contains("name") && f["name"].is_string())
            inner.SetString(PropertyNames::kFont, f["name"].get<std::string>());
        if (f.contains("size") && f["size"].is_number())
            inner.SetInt(PropertyNames::kFontSize, f["size"].get<int>());
        if (f.contains("style") && f["style"].is_string())
            inner.SetEnum(PropertyNames::kFontStyle, f["style"].get<std::string>());
    }
    if (cl.contains("alignment") && cl["alignment"].is_string())
        inner.SetEnum(PropertyNames::kAlign, cl["alignment"].get<std::string>());
    if (cl.contains("line-height") && cl["line-height"].is_number())
        inner.SetInt(PropertyNames::kLineHeight, cl["line-height"].get<int>());
    if (cl.contains("line-spacing-ratio") && cl["line-spacing-ratio"].is_number())
        inner.SetFloat(PropertyNames::kLineSpacingRatio,
                       cl["line-spacing-ratio"].get<float>());
    if (cl.contains("shadow") && cl["shadow"].is_object()) {
        const auto& sh = cl["shadow"];
        if (sh.contains("enabled") && sh["enabled"].is_boolean())
            inner.SetBool(PropertyNames::kShadow, sh["enabled"].get<bool>());
        if (sh.contains("blur") && sh["blur"].is_number())
            inner.SetFloat(PropertyNames::kTextShadowBlur, sh["blur"].get<float>());
        if (sh.contains("offset") && sh["offset"].is_object()) {
            inner.SetFloat(PropertyNames::kShadowOffsetX, sh["offset"].value("x", 1.0f));
            inner.SetFloat(PropertyNames::kShadowOffsetY, sh["offset"].value("y", 1.0f));
        }
    }
    if (cl.contains("colors") && cl["colors"].is_object()) {
        const auto& cs = cl["colors"];
        auto applyInnerColor = [&](const char* key, const nlohmann::json& cv) {
            if (cv.is_string())
                inner.SetColor(key, hexToColor(cv.get<std::string>()));
            else if (cv.is_object() && cv.contains("normal") && cv["normal"].is_string())
                inner.SetColor(key, hexToColor(cv["normal"].get<std::string>()));
        };
        if (cs.contains("text")) applyInnerColor(PropertyNames::kText, cs["text"]);
        if (cs.contains("text-shadow"))
            applyInnerColor(PropertyNames::kTextShadow, cs["text-shadow"]);
    }
}

void CanvasPane::applySlotGhostProps(Control ctl, const std::string& type,
                                     const nlohmann::json& props) {
    if (!ctl.IsValid() || !props.is_object()) return;
    auto applyColorValue = [&](const std::string& key, const nlohmann::json& v) {
        if (v.is_string()) {
            const std::string s = v.get<std::string>();
            if (s.find("{{") == std::string::npos)
                ctl.SetColor(key.c_str(), hexToColor(s));
        } else if (v.is_object()) {
            for (auto it = v.begin(); it != v.end(); ++it) {
                if (!it.value().is_string()) continue;
                const std::string s = it.value().get<std::string>();
                if (s.find("{{") != std::string::npos) continue;
                const std::string p = key + (it.key() == "normal" ? "" : "." + it.key());
                ctl.SetColor(p.c_str(), hexToColor(s));
            }
        }
    };

    if (props.contains("visible") && props["visible"].is_boolean())
        ctl.SetBool(PropertyNames::kVisible, props["visible"].get<bool>());
    if (props.contains("enabled") && props["enabled"].is_boolean())
        ctl.SetBool(PropertyNames::kEnabled, props["enabled"].get<bool>());
    if (props.contains("caption") && props["caption"].is_string())
        ctl.SetString(PropertyNames::kCaption, props["caption"].get<std::string>());
    if (props.contains("font") && props["font"].is_string())
        ctl.SetString(PropertyNames::kFont, props["font"].get<std::string>());
    if (props.contains("font-size") && props["font-size"].is_number())
        ctl.SetInt(PropertyNames::kFontSize, props["font-size"].get<int>());
    if (props.contains("colors") && props["colors"].is_object()) {
        for (auto g = props["colors"].begin(); g != props["colors"].end(); ++g) {
            if (!g.value().is_object()) continue;
            for (auto s = g.value().begin(); s != g.value().end(); ++s) {
                if (!s.value().is_string()) continue;
                const std::string hex = s.value().get<std::string>();
                if (hex.find("{{") != std::string::npos) continue;
                const std::string p = g.key() + (s.key() == "normal" ? "" : "." + s.key());
                ctl.SetColor(p.c_str(), hexToColor(hex));
            }
        }
    }
    // 内嵌阴影对象（Label 文本阴影；槽控件常用子集）
    if (props.contains("shadow") && props["shadow"].is_object()) {
        const auto& sh = props["shadow"];
        if (sh.contains("enabled") && sh["enabled"].is_boolean())
            ctl.SetBool(PropertyNames::kShadow, sh["enabled"].get<bool>());
        if (sh.contains("blur") && sh["blur"].is_number())
            ctl.SetFloat(PropertyNames::kTextShadowBlur, sh["blur"].get<float>());
        if (sh.contains("offset") && sh["offset"].is_object()) {
            ctl.SetFloat(PropertyNames::kShadowOffsetX, sh["offset"].value("x", 1.0f));
            ctl.SetFloat(PropertyNames::kShadowOffsetY, sh["offset"].value("y", 1.0f));
        }
    }

    // CR20261127003：槽 ghost 的内嵌 caption-label 嵌套字段回放（空 caption 由 GetPtr 懒创建）
    if (props.contains("caption-label") && props["caption-label"].is_object())
        applyCaptionLabelProps(ctl, type, props["caption-label"]);

    static const std::set<std::string> kStructural = {
        "type", "id", "rect", "events", "children", "items", "menus", "tabs",
        "columns", "rows", "cellControls", "leadingControl", "editorControl",
        "page", "layout", "anchor", "anchor-offset-x", "anchor-offset-y",
        "editorWidth", "editorGap", "editorAlign", "rowHeight",
        "visible", "enabled", "caption", "font", "font-size", "colors", "shadow",
        "caption-label",
    };
    static const nlohmann::json kEmptyDefs = nlohmann::json::object();
    const auto& defs = m_schema ? (*m_schema)["$defs"] : kEmptyDefs;
    for (auto it = props.begin(); it != props.end(); ++it) {
        const std::string& k = it.key();
        const nlohmann::json& v = it.value();
        if (kStructural.count(k)) continue;
        // 引擎 JSON 属性名 → 运行时属性名（schema propertyMap 常用项）
        if ((k == "alignment" || k == "align") && v.is_string()) {
            ctl.SetEnum("align", v.get<std::string>());
            continue;
        }
        const nlohmann::json* spec = nullptr;
        if (defs.contains(type) && defs[type].contains("properties") &&
            defs[type]["properties"].contains(k))
            spec = &defs[type]["properties"][k];
        else if (defs.contains("common") && defs["common"].contains("properties") &&
                 defs["common"]["properties"].contains(k))
            spec = &defs["common"]["properties"][k];
        bool isColor = (k == "color" || k == "background" || k == "border" ||
                        k == "text-shadow");
        if (!isColor && k.size() > 6 && k.compare(k.size() - 6, 6, "-color") == 0)
            isColor = true;
        if (spec) {
            if (spec->value("x-color", false)) isColor = true;
            else if (spec->contains("$ref") && (*spec)["$ref"].is_string()) {
                const std::string ref = (*spec)["$ref"].get<std::string>();
                const std::string dn = ref.substr(ref.find_last_of('/') + 1);
                if (defs.contains(dn) && defs[dn].value("x-color", false)) isColor = true;
            }
        }
        if (isColor) {
            applyColorValue(k, v);
        } else if (spec && spec->contains("enum") && v.is_string()) {
            ctl.SetEnum(k.c_str(), v.get<std::string>());
        } else if (spec && spec->value("type", "") == "boolean") {
            if (v.is_boolean()) ctl.SetBool(k.c_str(), v.get<bool>());
        } else if (spec && spec->value("type", "") == "integer") {
            if (v.is_number()) ctl.SetInt(k.c_str(), v.get<int>());
        } else if (spec && spec->value("type", "") == "number") {
            if (v.is_number()) ctl.SetFloat(k.c_str(), v.get<float>());
        } else if (v.is_boolean()) {
            ctl.SetBool(k.c_str(), v.get<bool>());
        } else if (v.is_number_integer()) {
            ctl.SetInt(k.c_str(), v.get<int>());
        } else if (v.is_number()) {
            ctl.SetFloat(k.c_str(), v.get<float>());
        } else if (v.is_string()) {
            ctl.SetString(k.c_str(), v.get<std::string>());
        }
    }
}

// 创建画布 ghost 槽控件：复用设计器普通创建路径 → 从 bench 根摘除（避免双挂载）
// → 应用槽 JSON 属性；随后由宿主槽 API 挂到宿主。控件不入 m_items / 不导出。
Control CanvasPane::createSlotGhost(const nlohmann::json& slot, const std::string& ownerDesc) {
    if (!m_viewport || !slot.is_object()) return Control();
    const std::string type = slot.value("type", "");
    const char* tb = toolboxIdOfControlType(type);
    if (!tb) {
        std::printf("[Slots] %s: unsupported ghost type \"%s\"\n",
                    ownerDesc.c_str(), type.c_str());
        return Control();
    }
    float x = 0, y = 0, w = 0, h = 0;
    if (slot.contains("rect") && slot["rect"].is_object()) {
        const auto& r = slot["rect"];
        x = r.value("x", 0.0f); y = r.value("y", 0.0f);
        w = r.value("w", 0.0f); h = r.value("h", 0.0f);
    }
    ControlModel model;
    model.props.type = type;
    model.props.id = "__slot_ghost_" + std::to_string(++m_slotGhostSeq);
    model.props.rect = SRect{ x, y, w, h };
    model.props.extended = slot;   // 创建期 caption/image 等读取
    Control ctl = createViewportControl(tb, x, y, w, h, model);
    if (!ctl.IsValid()) return ctl;
    // C ABI 创建会把控件挂到 bench 根；先摘除，保证只由宿主绘制/布局。
    Control root = m_viewport->Root();
    if (root.IsValid()) m_viewport->RemoveChild(root, ctl);
    applySlotGhostProps(ctl, type, slot);
    return ctl;
}

void CanvasPane::clearSlotGhosts(const std::string& hostId) {
    if (m_slotPropEditActive && !m_slotPropEditClosing && hostId == m_slotPropHostId)
        endSlotPropEdit(false);   // 正在属性面板编辑的 ghost 即将销毁
    auto it = m_slotGhosts.find(hostId);
    if (it == m_slotGhosts.end()) return;
    for (auto& g : it->second) {
        if (!g.ctl.IsValid()) continue;
        // 借用语义：先解绑宿主，再销毁（否则宿主仍持有无删除器 shared_ptr）。
        switch (g.kind) {
            case SlotGhostKind::TreeLeading:
            case SlotGhostKind::MenuLeading:
                if (g.host.IsValid() && !g.targetId.empty()) {
                    g.host.SetString(PropertyNames::kTreeItemId, g.targetId);
                    g.host.SetPtr(PropertyNames::kTreeItemLeadingControl, nullptr);
                }
                break;
            case SlotGhostKind::TreeEditor:
                if (g.host.IsValid() && !g.targetId.empty() && m_viewport)
                    m_viewport->TreeViewSetNodeEditorControl(g.host, g.targetId, nullptr);
                break;
            case SlotGhostKind::ContextItem:
                // CR20261126001：MenuItem 借用槽，ContextMenu 销毁前先解除
                if (g.host.IsValid() && m_viewport)
                    m_viewport->MenuItemSetLeadingControl(g.host, nullptr);
                break;
            case SlotGhostKind::HostOwned:
                break;   // 宿主持有 shared_ptr；随后宿主 sync 替换/删除，这里只清保活池引用
        }
        g.ctl.Destroy();
    }
    m_slotGhosts.erase(it);
}

void CanvasPane::clearAllSlotGhosts() {
    std::vector<std::string> ids;
    ids.reserve(m_slotGhosts.size());
    for (const auto& kv : m_slotGhosts) ids.push_back(kv.first);
    for (const auto& id : ids) clearSlotGhosts(id);
}

Control CanvasPane::slotGhostForTarget(const std::string& hostId,
                                       const SlotTargetInfo& t) {
    const std::string key =
        slotTargetMatchKey(t.path, t.slotKey, t.cellEntry, t.cellCol);
    auto it = m_slotGhosts.find(hostId);
    if (it == m_slotGhosts.end()) return Control();
    for (auto& g : it->second)
        if (g.matchKey == key && g.ctl.IsValid()) return g.ctl;
    return Control();
}

// 按宿主模型 JSON 重建画布 ghost 槽：tree/list/tab/status。menu-bar 由
// bindMenuEvents 在创建面板时挂载（面板句柄只在 syncMenus 内可见）。
void CanvasPane::syncSlotGhosts(ControlModel& m) {
    clearSlotGhosts(m.props.id);
    PlacedControl* hostPc = placedById(m.props.id);
    if (!hostPc || !hostPc->ctl.IsValid() || !m_viewport) return;
    const std::string hostId = m.props.id;
    Control host = hostPc->ctl;
    buildSlotTargets(m);
    auto remember = [&](SlotGhostKind kind, Control ghost, Control ghostHost,
                        std::string targetId, const SlotTargetInfo& t) {
        SlotGhost g;
        g.ctl = std::move(ghost);
        g.host = std::move(ghostHost);
        g.targetId = std::move(targetId);
        g.matchKey = slotTargetMatchKey(t.path, t.slotKey, t.cellEntry, t.cellCol);
        g.kind = kind;
        m_slotGhosts[hostId].push_back(std::move(g));
    };
    auto pathIndex = [](const std::vector<std::string>& path, size_t i, int& out) {
        if (i >= path.size()) return false;
        try { out = std::stoi(path[i]); } catch (...) { return false; }
        return true;
    };
    // 先清空宿主上所有已知槽挂载：模型删除槽后引擎侧也必须摘除（否则旧 ghost 仍被
    // 宿主持有）。nullCtl 句柄为空，Tab/Status/List 的 C ABI 会按 NULL 解除。
    Control nullCtl;
    for (const auto& t : m_slotTargets) {
        nlohmann::json* target = resolveSlotTarget(m, t);
        if (!target || !target->is_object()) continue;
        if (t.kind == "tree") {
            const std::string nodeId = target->value("id", "");
            if (nodeId.empty()) continue;
            host.SetString(PropertyNames::kTreeItemId, nodeId);
            if (t.slotKey == "leadingControl") {
                host.SetPtr(PropertyNames::kTreeItemLeadingControl, nullptr);
            } else if (t.slotKey == "editorControl") {
                m_viewport->TreeViewSetNodeEditorControl(host, nodeId, nullptr);
            }
        } else if (t.kind == "list-column") {
            int ci = -1;
            if (pathIndex(t.path, 1, ci))
                m_viewport->ListViewSetColumnIcon(host, ci, nullCtl);
        } else if (t.kind == "list-row") {
            int ri = -1;
            if (pathIndex(t.path, 1, ri))
                m_viewport->ListViewSetRowLeadingControl(host, ri, nullCtl);
        } else if (t.kind == "list-cell") {
            int ri = -1;
            if (pathIndex(t.path, 1, ri) && t.cellCol >= 0)
                m_viewport->ListViewClearCellControl(host, ri, t.cellCol);
        } else if (t.kind == "tab") {
            int ti = -1;
            if (pathIndex(t.path, 1, ti))
                m_viewport->TabSetTabLeadingControl(host, ti, nullCtl);
        } else if (t.kind == "status") {
            const std::string itemId = target->value("id", "");
            if (!itemId.empty())
                m_viewport->StatusBarSetItemIcon(host, itemId, nullCtl);
        }
    }
    for (const auto& t : m_slotTargets) {
        nlohmann::json* target = resolveSlotTarget(m, t);
        if (!target || !target->is_object()) continue;
        const nlohmann::json* slot = nullptr;
        if (t.cellEntry) {
            if (target->contains("control") && (*target)["control"].is_object())
                slot = &(*target)["control"];
        } else {
            slot = getSlotControl(*target, t.slotKey.c_str());
        }
        if (!slot || !slot->is_object()) continue;
        Control ghost = createSlotGhost(*slot, t.label);
        if (!ghost.IsValid()) continue;

        if (t.kind == "tree") {
            const std::string nodeId = target->value("id", "");
            if (nodeId.empty()) { ghost.Destroy(); continue; }
            if (t.slotKey == "leadingControl") {
                host.SetString(PropertyNames::kTreeItemId, nodeId);
                host.SetPtr(PropertyNames::kTreeItemLeadingControl, ghost.Handle());
                remember(SlotGhostKind::TreeLeading, ghost, host, nodeId, t);
            } else if (t.slotKey == "editorControl") {
                if (!m_viewport->TreeViewSetNodeEditorControl(host, nodeId, &ghost)) {
                    ghost.Destroy();
                    continue;
                }
                const float ew = target->value("editorWidth", 0.0f);
                const float eg = target->value("editorGap", 0.0f);
                if (ew > 0.0f || eg > 0.0f)
                    m_viewport->TreeViewSetNodeEditorLayout(host, nodeId, ew, eg);
                const std::string ea = target->value("editorAlign", "");
                if (!ea.empty()) m_viewport->TreeViewSetNodeEditorAlign(host, nodeId, ea);
                const float rh = target->value("rowHeight", 0.0f);
                if (rh > 0.0f) m_viewport->TreeViewSetNodeRowHeight(host, nodeId, rh);
                remember(SlotGhostKind::TreeEditor, ghost, host, nodeId, t);
            } else {
                ghost.Destroy();
            }
        } else if (t.kind == "list-column") {
            int ci = -1;
            if (!pathIndex(t.path, 1, ci) ||
                !m_viewport->ListViewSetColumnIcon(host, ci, ghost)) {
                ghost.Destroy();
                continue;
            }
            remember(SlotGhostKind::HostOwned, ghost, Control(), std::string(), t);
        } else if (t.kind == "list-row") {
            int ri = -1;
            if (!pathIndex(t.path, 1, ri) ||
                !m_viewport->ListViewSetRowLeadingControl(host, ri, ghost)) {
                ghost.Destroy();
                continue;
            }
            remember(SlotGhostKind::HostOwned, ghost, Control(), std::string(), t);
        } else if (t.kind == "list-cell") {
            int ri = -1, ci = t.cellCol;
            if (!pathIndex(t.path, 1, ri) || ci < 0) { ghost.Destroy(); continue; }
            const std::string layout = target->value("layout", "leading");
            const bool fill = (layout == "fill");
            const bool ok = fill
                ? m_viewport->ListViewSetCellControl(host, ri, ci, ghost, UI_LIST_CELL_LAYOUT_FILL)
                : m_viewport->ListViewSetCellLeadingControl(host, ri, ci, ghost);
            if (!ok) { ghost.Destroy(); continue; }
            remember(SlotGhostKind::HostOwned, ghost, Control(), std::string(), t);
        } else if (t.kind == "tab") {
            int ti = -1;
            if (!pathIndex(t.path, 1, ti) ||
                !m_viewport->TabSetTabLeadingControl(host, ti, ghost)) {
                ghost.Destroy();
                continue;
            }
            remember(SlotGhostKind::HostOwned, ghost, Control(), std::string(), t);
        } else if (t.kind == "status") {
            const std::string itemId = target->value("id", "");
            if (itemId.empty() ||
                !m_viewport->StatusBarSetItemIcon(host, itemId, ghost)) {
                ghost.Destroy();
                continue;
            }
            remember(SlotGhostKind::HostOwned, ghost, Control(), std::string(), t);
        } else {
            // menu-bar 由 syncMenus 挂载；context-menu 等引擎 C ABI 缺失 → 预览查看
            ghost.Destroy();
        }
    }
    if (auto it = m_slotGhosts.find(hostId);
        it != m_slotGhosts.end() && !it->second.empty())
        std::printf("[Slots] canvas ghosts: %s x%zu\n", hostId.c_str(), it->second.size());
}

// 槽 JSON 编辑/清空后即时刷新画布直显（菜单需重建面板才能挂载条目槽）。
void CanvasPane::refreshSlotGhosts(const std::string& hostId) {
    if (m_slotPropEditActive && hostId == m_slotPropHostId)
        endSlotPropEdit(false);   // 宿主 ghost 将重建，临时属性对象失效
    ControlModel* m = findModel(hostId);
    if (!m) return;
    if (m->props.type == "menu-bar") {
        const nlohmann::json oldMenus = m->props.extended.value("menus", nlohmann::json::array());
        syncMenus(*m, oldMenus);
    } else if (m->props.type == "context-menu") {
        // CR20261126001：条目结构/槽 JSON 变化时重建 ContextMenu（item 句柄随面板重建）
        const nlohmann::json oldItems =
            m->props.extended.value("items", nlohmann::json::array());
        syncContextMenuItems(*m, oldItems);
    } else {
        syncSlotGhosts(*m);
    }
}

// 槽控件属性面板：临时对象只存在于属性面板/引擎 ghost，不进入 m_items/导出。
void CanvasPane::syncSlotPropToHost() {
    if (!m_slotPropEditActive || !m_slotPropPlaced.model) return;
    ControlModel* host = findModel(m_slotPropHostId);
    if (!host) return;
    nlohmann::json* target = resolveSlotTarget(*host, m_slotPropTarget);
    if (!target || !target->is_object()) return;
    nlohmann::json j = m_slotPropPlaced.model->props.extended;
    if (!j.is_object()) j = nlohmann::json::object();
    j["type"] = m_slotPropPlaced.model->props.type;
    // fixed 可见/启用行写 model.visible / extended.enabled；默认 true 时省略
    if (!m_slotPropPlaced.model->props.visible) j["visible"] = false;
    else if (j.contains("visible") && j["visible"].is_boolean()) j.erase("visible");
    if (j.contains("enabled") && j["enabled"].is_boolean() &&
        j["enabled"].get<bool>())
        j.erase("enabled");
    if (m_slotPropTarget.cellEntry) {
        (*target)["control"] = std::move(j);
    } else if (!m_slotPropTarget.slotKey.empty()) {
        (*target)[m_slotPropTarget.slotKey] = std::move(j);
    }
}

Control CanvasPane::rebindSlotPropGhost() {
    if (!m_slotPropEditActive) return Control();
    Control ghost = slotGhostForTarget(m_slotPropHostId, m_slotPropTarget);
    if (ghost.IsValid()) {
        m_slotPropPlaced.ctl = ghost;
        m_schemaTarget = ghost;
    }
    return ghost;
}

void CanvasPane::refreshSlotPropUi() {
    if (!m_slotPropEditActive) {
        if (m_slotPropBtn.IsValid()) m_slotPropBtn.SetString(PropertyNames::kCaption, u8"修改属性…");
        if (m_slotTargetCombo.IsValid()) m_slotTargetCombo.SetBool(PropertyNames::kEnabled, true);
        if (m_slotKindCombo.IsValid()) m_slotKindCombo.SetBool(PropertyNames::kEnabled, true);
        if (m_slotTypeCombo.IsValid()) m_slotTypeCombo.SetBool(PropertyNames::kEnabled, true);
        if (m_slotEditBtn.IsValid()) m_slotEditBtn.SetBool(PropertyNames::kEnabled, true);
        if (m_slotAddBtn.IsValid()) m_slotAddBtn.SetBool(PropertyNames::kEnabled, true);
        if (m_slotCellRow.IsValid()) m_slotCellRow.SetBool(PropertyNames::kEnabled, true);
        if (m_slotCellCol.IsValid()) m_slotCellCol.SetBool(PropertyNames::kEnabled, true);
        if (m_slotClearBtn.IsValid()) m_slotClearBtn.SetBool(PropertyNames::kEnabled, true);
        return;
    }
    if (m_slotPropBtn.IsValid()) m_slotPropBtn.SetString(PropertyNames::kCaption, u8"结束属性编辑");
    if (m_slotTargetCombo.IsValid()) m_slotTargetCombo.SetBool(PropertyNames::kEnabled, false);
    if (m_slotKindCombo.IsValid()) m_slotKindCombo.SetBool(PropertyNames::kEnabled, false);
    if (m_slotTypeCombo.IsValid()) m_slotTypeCombo.SetBool(PropertyNames::kEnabled, false);
    if (m_slotEditBtn.IsValid()) m_slotEditBtn.SetBool(PropertyNames::kEnabled, false);
    if (m_slotAddBtn.IsValid()) m_slotAddBtn.SetBool(PropertyNames::kEnabled, false);
    if (m_slotCellRow.IsValid()) m_slotCellRow.SetBool(PropertyNames::kEnabled, false);
    if (m_slotCellCol.IsValid()) m_slotCellCol.SetBool(PropertyNames::kEnabled, false);
    if (m_slotClearBtn.IsValid()) m_slotClearBtn.SetBool(PropertyNames::kEnabled, false);
    if (m_slotHint.IsValid())
        m_slotHint.SetString(PropertyNames::kCaption,
            u8"正在右侧属性面板编辑槽控件；点“结束属性编辑”或关闭对话框完成");
}

bool CanvasPane::beginSlotPropEdit(const std::string& hostId, const SlotTargetInfo& t) {
    if (!m_ui || !m_viewport) return false;
    if (m_slotPropEditActive) endSlotPropEdit(false);
    ControlModel* host = findModel(hostId);
    if (!host) { setStatusHint(u8"槽控件：宿主不存在"); return false; }
    nlohmann::json* target = resolveSlotTarget(*host, t);
    if (!target || !target->is_object()) {
        setStatusHint(u8"槽控件：目标已被删除，请重新打开");
        return false;
    }
    nlohmann::json slot = nlohmann::json::object();
    if (t.cellEntry) {
        if (target->contains("control") && (*target)["control"].is_object())
            slot = (*target)["control"];
    } else if (!t.slotKey.empty()) {
        if (const nlohmann::json* s = getSlotControl(*target, t.slotKey.c_str());
            s && s->is_object())
            slot = *s;
    }
    if (slot.empty()) {   // 空槽：先落模板（进入撤销链），再定位新 ghost
        slot = slotTargetTemplate(t);
        if (!applySlotTargetJson(hostId, t, slot.dump())) return false;
        host = findModel(hostId);
        target = host ? resolveSlotTarget(*host, t) : nullptr;
        if (t.cellEntry) {
            if (target && target->contains("control") && (*target)["control"].is_object())
                slot = (*target)["control"];
        } else if (target && !t.slotKey.empty()) {
            if (const nlohmann::json* s = getSlotControl(*target, t.slotKey.c_str());
                s && s->is_object())
                slot = *s;
        }
    }
    Control ghost = slotGhostForTarget(hostId, t);
    if (!ghost.IsValid()) {
        refreshSlotGhosts(hostId);
        ghost = slotGhostForTarget(hostId, t);
    }
    if (!ghost.IsValid()) {
        setStatusHint(u8"槽控件：未找到画布 ghost，请用“预览”检查");
        return false;
    }
    m_slotPropEditActive = true;
    m_suppressCanvasClick = true;    // 吞掉起始点击；tickInput 的 suppress 分支会清掉
    if (m_ui) {   // 确保右侧切到“属性”页，否则动态行/槽位参数不可见
        Control tabs = m_ui->FindControl("propertyTabs");
        if (tabs.IsValid()) tabs.SetInt(PropertyNames::kTabCurrentIndex, 0);
    }
    if (m_mouseSource) {
        float mx = 0, my = 0;
        m_mouseWasDown = m_mouseSource(mx, my);
    }
    m_slotPropHostId = hostId;
    m_slotPropTarget = t;
    m_slotPropTempId = "__slot_prop_" + std::to_string(++m_slotPropSeq);
    m_slotPropPlaced.model = std::make_unique<ControlModel>();
    m_slotPropPlaced.model->props.type = slot.value("type", std::string("check-box"));
    m_slotPropPlaced.model->props.id = m_slotPropTempId;
    m_slotPropPlaced.model->props.extended = slot;
    m_slotPropPlaced.model->props.visible =
        slot.contains("visible") && slot["visible"].is_boolean()
            ? slot["visible"].get<bool>() : true;
    const UIRect gr = ghost.GetRect();
    m_slotPropPlaced.model->props.rect = SRect{ gr.x, gr.y, gr.w, gr.h };
    m_slotPropPlaced.ctl = ghost;
    m_slotPropPlaced.parentId.clear();
    m_selectedId = m_slotPropTempId;
    m_selIds = { m_slotPropTempId };
    m_benchSelected = false;
    if (m_alignCombo.IsValid()) m_alignCombo.SetBool(PropertyNames::kEnabled, false);
    detachSelHandle();
    for (auto& o : m_selOutlines)
        if (o.IsValid()) o.SetBool(PropertyNames::kVisible, 0);
    m_rowsBuiltSig.clear();   // 槽位参数/自定义行随目标变化必须重建
    fillPropertyPanel();
    rebuildDynamicRows();
    refreshEventPanel();
    refreshSlotPropUi();
    if (m_slotDlg.IsValid()) {
        m_slotDlgPropHide = true;
        m_slotDlg.SetBool(PropertyNames::kVisible, 0);   // Popup::close 会发 close 回调
        m_slotDlgPropHide = false;
    }
    setStatusHint(u8"正在属性面板编辑槽控件：" + t.label + u8"；点击画布/控件树结束");
    return true;
}

void CanvasPane::endSlotPropEdit(bool restoreHostSelection) {
    if (!m_slotPropEditActive || m_slotPropEditClosing) return;
    m_slotPropEditClosing = true;
    syncSlotPropToHost();
    m_suppressCanvasClick = false;   // 结束编辑不残留抑制，避免吞下一次画布点击
    const std::string hostId = m_slotPropHostId;
    const std::string tempId = m_slotPropTempId;
    m_slotPropEditActive = false;
    m_slotPropHostId.clear();
    m_slotPropTarget = SlotTargetInfo{};
    m_slotPropTempId.clear();
    m_slotPropPlaced.model.reset();
    m_slotPropPlaced.ctl = Control();
    m_slotPropPlaced.parentId.clear();
    if (m_selectedId == tempId) {
        m_selectedId.clear();
        m_selIds.clear();
    }
    m_slotPropEditClosing = false;
    if (restoreHostSelection) {
        if (findModel(hostId)) setSelection({ hostId });
        else setSelection({});
    } else {
        detachSelHandle();
        fillPropertyPanel();
        rebuildDynamicRows();
        refreshEventPanel();
    }
    if (m_slotTargetCombo.IsValid()) refreshSlotTargetCombo();
    else refreshSlotPropUi();
}

void CanvasPane::buildSlotTargets(ControlModel& m) {
    m_slotTargets.clear();
    auto& ex = m.props.extended;
    auto add = [&](std::string label, std::string kind, std::vector<std::string> path,
                   std::string slotKey, bool cellEntry = false, int cellCol = -1) {
        SlotTargetInfo t;
        t.label = std::move(label);
        t.kind = std::move(kind);
        t.path = std::move(path);
        t.slotKey = std::move(slotKey);
        t.cellEntry = cellEntry;
        t.cellCol = cellCol;
        m_slotTargets.push_back(std::move(t));
    };

    if (m.props.type == "tree-view" && ex.contains("items") && ex["items"].is_array()) {
        std::function<void(nlohmann::json&, std::vector<std::string>)> walk =
            [&](nlohmann::json& arr, std::vector<std::string> base) {
            for (size_t i = 0; i < arr.size(); ++i) {
                if (!arr[i].is_object()) continue;
                auto path = base;
                path.push_back(std::to_string(i));
                const std::string id = arr[i].value("id", std::to_string(i));
                const std::string label = arr[i].value("label", id);
                add(u8"[树] " + label + u8" · leadingControl", "tree", path, "leadingControl");
                add(u8"[树] " + label + u8" · editorControl", "tree", path, "editorControl");
                if (arr[i].contains("children") && arr[i]["children"].is_array()) {
                    auto childPath = path;
                    childPath.push_back("children");
                    walk(arr[i]["children"], std::move(childPath));
                }
            }
        };
        walk(ex["items"], { "items" });   // 路径根：extended.items（与 list/tab/status 一致）
    } else if (m.props.type == "list-view") {
        if (ex.contains("columns") && ex["columns"].is_array()) {
            for (size_t i = 0; i < ex["columns"].size(); ++i) {
                if (!ex["columns"][i].is_object()) continue;
                add(u8"[列] c" + std::to_string(i) + u8" · leadingControl",
                    "list-column", { "columns", std::to_string(i) }, "leadingControl");
            }
        }
        if (ex.contains("rows") && ex["rows"].is_array()) {
            for (size_t i = 0; i < ex["rows"].size(); ++i) {
                if (!ex["rows"][i].is_object()) continue;
                // 标签统一按 0 起行/列下标显示（宿主行 id 不参与定位标签）
                add(u8"[行] r" + std::to_string(i) + u8" · leadingControl", "list-row",
                    { "rows", std::to_string(i) }, "leadingControl");
                if (ex["rows"][i].contains("cellControls") &&
                    ex["rows"][i]["cellControls"].is_array()) {
                    for (size_t j = 0; j < ex["rows"][i]["cellControls"].size(); ++j) {
                        const auto& cc = ex["rows"][i]["cellControls"][j];
                        if (!cc.is_object()) continue;
                        const int col = cc.value("col", -1);
                        add(u8"[单元格] r" + std::to_string(i) + u8"/c" + std::to_string(col) +
                                u8" · cellControls", "list-cell",
                            { "rows", std::to_string(i), "cellControls", std::to_string(j) },
                            std::string(), true, col);
                    }
                }
            }
        }
    } else if (m.props.type == "menu-bar" && ex.contains("menus") && ex["menus"].is_array()) {
        std::function<void(nlohmann::json&, std::vector<std::string>, const std::string&)> walk =
            [&](nlohmann::json& items, std::vector<std::string> base, const std::string& prefix) {
            for (size_t i = 0; i < items.size(); ++i) {
                if (!items[i].is_object()) continue;
                if (items[i].value("type", std::string()) == "separator") continue;
                auto path = base;
                path.push_back(std::to_string(i));
                const std::string cap = items[i].value("caption", std::to_string(i));
                add(u8"[菜单] " + prefix + cap + u8" · leadingControl", "menu",
                    path, "leadingControl");
                if (items[i].contains("items") && items[i]["items"].is_array()) {
                    auto childPath = path;
                    childPath.push_back("items");
                    walk(items[i]["items"], std::move(childPath), prefix + cap + u8" / ");
                }
            }
        };
        for (size_t i = 0; i < ex["menus"].size(); ++i) {
            if (!ex["menus"][i].is_object() || !ex["menus"][i].contains("items") ||
                !ex["menus"][i]["items"].is_array()) continue;
            const std::string cap = ex["menus"][i].value("caption", std::to_string(i));
            walk(ex["menus"][i]["items"], { "menus", std::to_string(i), "items" }, cap + u8" / ");
        }
    } else if (m.props.type == "context-menu" && ex.contains("items") && ex["items"].is_array()) {
        for (size_t i = 0; i < ex["items"].size(); ++i) {
            if (!ex["items"][i].is_object()) continue;
            if (ex["items"][i].value("type", std::string()) == "separator") continue;
            const std::string cap = ex["items"][i].value("caption", std::to_string(i));
            add(u8"[右键菜单] " + cap + u8" · leadingControl", "context-menu",
                { "items", std::to_string(i) }, "leadingControl");
        }
    } else if (m.props.type == "tab-control" && ex.contains("tabs") && ex["tabs"].is_array()) {
        for (size_t i = 0; i < ex["tabs"].size(); ++i) {
            if (!ex["tabs"][i].is_object()) continue;
            const std::string title = ex["tabs"][i].value("title", std::to_string(i));
            add(u8"[页签] " + title + u8" · leadingControl", "tab",
                { "tabs", std::to_string(i) }, "leadingControl");
        }
    } else if (m.props.type == "status-bar" && ex.contains("items") && ex["items"].is_array()) {
        for (size_t i = 0; i < ex["items"].size(); ++i) {
            if (!ex["items"][i].is_object()) continue;
            const std::string text = ex["items"][i].value("text", std::to_string(i));
            add(u8"[段] " + text + u8" · leadingControl", "status",
                { "items", std::to_string(i) }, "leadingControl");
        }
    }
}

nlohmann::json* CanvasPane::resolveSlotTarget(ControlModel& m, const SlotTargetInfo& t) {
    return resolveExtendedPath(m.props.extended, t.path);
}

nlohmann::json CanvasPane::slotTargetTemplate(const SlotTargetInfo& t) {
    if (t.cellEntry) {
        nlohmann::json control = { { "type", "button" }, { "caption", u8"单元格" } };
        nlohmann::json entry = {
            { "col", t.cellCol >= 0 ? t.cellCol : 0 },
            { "layout", "leading" },
            { "control", std::move(control) }
        };
        return entry;
    }
    if (t.slotKey == "editorControl")
        return { { "type", "edit-box" }, { "caption", u8"编辑" } };
    if (t.kind == "list-column" || t.kind == "menu" || t.kind == "context-menu")
        return { { "type", "label" }, { "caption", u8"C" } };
    return { { "type", "check-box" }, { "checked", true } };
}

bool CanvasPane::applySlotTargetJson(const std::string& hostId, const SlotTargetInfo& t,
                                     const std::string& body) {
    ControlModel* m = findModel(hostId);
    if (!m) { setStatusHint(u8"槽控件：宿主不存在"); return false; }
    nlohmann::json obj = nlohmann::json::parse(body, nullptr, false);
    if (obj.is_discarded() || !obj.is_object()) {
        setStatusHint(u8"槽控件：JSON 必须是对象");
        return false;
    }
    nlohmann::json* target = resolveSlotTarget(*m, t);
    if (!target) { setStatusHint(u8"槽控件：目标已被删除，请重新打开"); return false; }
    if (t.cellEntry) {
        if (!obj.contains("col")) obj["col"] = t.cellCol;
        if (!obj.contains("layout") || !obj["layout"].is_string()) obj["layout"] = "leading";
        if (!obj.contains("control") || !obj["control"].is_object()) {
            setStatusHint(u8"槽控件：cellControls 需要 control 对象");
            return false;
        }
        *target = std::move(obj);
    } else {
        if (t.slotKey.empty()) { setStatusHint(u8"槽控件：未知槽位"); return false; }
        (*target)[t.slotKey] = std::move(obj);
    }
    commitUndo("slot:" + hostId);
    if (m->props.type == "list-view" && t.cellEntry) {
        // cellControls 增删/改列需要重建行，确保引擎侧旧单元格控件被摘除
        const auto rows = m->props.extended.value("rows", nlohmann::json::array());
        syncListRows(*m, rows.is_array() ? (int)rows.size() : 0);
    } else {
        refreshSlotGhosts(hostId);   // 第三批：画布直显即时刷新（含 ContextMenu 重建）
    }
    setStatusHint(u8"槽控件已更新：" + t.label + u8"（画布已刷新）");
    return true;
}

bool CanvasPane::upsertSlotCell(const std::string& hostId, int row, int col,
                                const std::string& type) {
    ControlModel* host = findModel(hostId);
    if (!host || host->props.type != "list-view") return false;
    auto& ex = host->props.extended;
    if (!ex.contains("rows") || !ex["rows"].is_array() || ex["rows"].empty()) {
        setStatusHint(u8"槽控件：ListView 还没有行");
        return false;
    }
    auto& rows = ex["rows"];
    const int rowCount = (int)rows.size();
    int colCount = 1;
    if (ex.contains("columns") && ex["columns"].is_array())
        colCount = (std::max)(1, (int)ex["columns"].size());
    row = std::clamp(row, 0, rowCount - 1);
    col = std::clamp(col, 0, colCount - 1);
    if (!rows[(size_t)row].is_object()) rows[(size_t)row] = nlohmann::json::object();
    auto& ccs = rows[(size_t)row]["cellControls"];
    if (!ccs.is_array()) ccs = nlohmann::json::array();
    nlohmann::json ctl = { { "type", type } };
    if (type == "check-box") ctl["checked"] = true;
    else if (type == "image") ctl["image"] = "assets/images/bitmap1.bmp";
    else if (type == "label" || type == "button" || type == "edit-box")
        ctl["caption"] = u8"槽";
    int existing = -1;
    for (size_t k = 0; k < ccs.size(); ++k)
        if (ccs[k].is_object() && ccs[k].value("col", -1) == col) {
            existing = (int)k;
            break;
        }
    if (existing >= 0) {
        ccs[(size_t)existing]["control"] = std::move(ctl);
    } else {
        ccs.push_back({ { "col", col }, { "layout", "leading" },
                        { "control", std::move(ctl) } });
    }
    commitUndo("slot:cell-add");
    syncListRows(*host, rowCount);
    return true;
}

bool CanvasPane::clearSlotTarget(const std::string& hostId, const SlotTargetInfo& t) {
    ControlModel* m = findModel(hostId);
    if (!m) return false;
    nlohmann::json* target = resolveSlotTarget(*m, t);
    if (!target) return false;
    if (t.cellEntry) {
        if (t.path.empty()) return false;
        auto parentPath = t.path;
        const std::string last = parentPath.back();
        parentPath.pop_back();
        nlohmann::json* parent = resolveExtendedPath(m->props.extended, parentPath);
        if (!parent || !parent->is_array()) return false;
        int idx = -1;
        try { idx = std::stoi(last); } catch (...) { return false; }
        if (idx < 0 || idx >= (int)parent->size()) return false;
        parent->erase((size_t)idx);
    } else {
        if (t.slotKey.empty()) return false;
        target->erase(t.slotKey);
    }
    commitUndo("slot:" + hostId);
    if (m->props.type == "list-view" && t.cellEntry) {
        const auto rows = m->props.extended.value("rows", nlohmann::json::array());
        syncListRows(*m, rows.is_array() ? (int)rows.size() : 0);
    } else {
        refreshSlotGhosts(hostId);   // 第三批：画布直显即时刷新
    }
    setStatusHint(u8"槽控件已清空：" + t.label);
    return true;
}

std::string CanvasPane::selectedSlotKind() const {
    if (!m_slotKindCombo.IsValid()) return "leadingControl";
    const int idx = m_slotKindCombo.GetInt(PropertyNames::kSelectedIndex);
    if (idx >= 0 && idx < (int)m_slotKindValues.size())
        return m_slotKindValues[(size_t)idx];
    return "leadingControl";
}

void CanvasPane::setSlotKindValue(const std::string& value) {
    if (!m_slotKindCombo.IsValid()) return;
    for (size_t i = 0; i < m_slotKindValues.size(); ++i)
        if (m_slotKindValues[i] == value) {
            m_slotKindCombo.SetInt(PropertyNames::kSelectedIndex, (int)i);
            break;
        }
    refreshSlotCellAddUi();
}

bool CanvasPane::currentSlotActionTarget(SlotTargetInfo& out) const {
    const std::string kind = selectedSlotKind();
    if (kind == "cellControls") {
        const int row = m_slotCellRow.IsValid()
            ? (int)std::lround(m_slotCellRow.GetFloat(PropertyNames::kValue)) : 0;
        const int col = m_slotCellCol.IsValid()
            ? (int)std::lround(m_slotCellCol.GetFloat(PropertyNames::kValue)) : 0;
        for (const auto& t : m_slotTargets) {
            if (t.kind != "list-cell" || t.cellCol != col || t.path.size() < 2)
                continue;
            int ri = -1;
            try { ri = std::stoi(t.path[1]); } catch (...) {}
            if (ri != row) continue;
            out = t;
            return true;
        }
        return false;
    }
    if (!m_slotTargetCombo.IsValid()) return false;
    const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
    if (idx < 0 || idx >= (int)m_slotTargets.size()) return false;
    out = m_slotTargets[(size_t)idx];
    // 槽位类型是权威：手动切换 leading/editor 时按同一目标路径改写槽键
    if (kind == "editorControl") {
        out.slotKey = "editorControl";
        out.kind = "tree";
    } else if (kind == "leadingControl") {
        if (out.cellEntry) {
            if (out.path.size() >= 4) out.path = { out.path[0], out.path[1] };
            out.cellEntry = false;
            out.cellCol = -1;
            out.kind = "list-row";
        }
        out.slotKey = "leadingControl";
    }
    return !out.path.empty();
}

void CanvasPane::refreshSlotKindCombo() {
    if (!m_slotKindCombo.IsValid()) return;
    const std::string prev = selectedSlotKind();
    m_ui->ComboBoxClearItems(m_slotKindCombo);
    m_slotKindValues.clear();
    auto addKind = [&](const char* value) {
        m_ui->ComboBoxAddItem(m_slotKindCombo, value, value);
        m_slotKindValues.push_back(value);
    };
    ControlModel* host = findModel(m_slotHostId);
    if (host && host->props.type == "tree-view") {
        addKind("leadingControl");
        addKind("editorControl");
    } else if (host && host->props.type == "list-view") {
        addKind("leadingControl");
        addKind("cellControls");
    } else {
        addKind("leadingControl");
    }
    int sel = 0;
    for (size_t i = 0; i < m_slotKindValues.size(); ++i)
        if (m_slotKindValues[i] == prev) { sel = (int)i; break; }
    m_slotKindCombo.SetInt(PropertyNames::kSelectedIndex, sel);
    m_slotKindCombo.SetInt(PropertyNames::kFontSize, 18);
    refreshSlotCellAddUi();
}

void CanvasPane::refreshSlotCellAddUi() {
    if (!m_slotCellRow.IsValid() || !m_slotCellCol.IsValid()) return;
    ControlModel* host = findModel(m_slotHostId);
    const bool list = host && host->props.type == "list-view";
    const bool cell = list && selectedSlotKind() == "cellControls";
    if (m_slotCellHint.IsValid()) {
        m_slotCellHint.SetBool(PropertyNames::kVisible, cell);
        m_slotCellHint.SetString(PropertyNames::kCaption, u8"行/列(0起)");
    }
    m_slotCellRow.SetBool(PropertyNames::kVisible, cell);
    m_slotCellCol.SetBool(PropertyNames::kVisible, cell);
    // cellControls 需行/列输入时，统一创建按钮下移一行；其余槽位类型上移
    if (m_slotAddBtn.IsValid())
        m_slotAddBtn.SetRect(112, cell ? 194.0f : 146.0f, 200, 36);
    if (!cell) {
        if (m_slotHint.IsValid() && m_slotTargetCombo.IsValid()) {
            const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
            if (idx >= 0 && idx < (int)m_slotTargets.size())
                m_slotHint.SetString(PropertyNames::kCaption,
                                     u8"目标：" + m_slotTargets[(size_t)idx].label);
        }
        return;
    }
    int rows = 0, cols = 1;
    if (host->props.extended.contains("rows") && host->props.extended["rows"].is_array())
        rows = (int)host->props.extended["rows"].size();
    if (host->props.extended.contains("columns") && host->props.extended["columns"].is_array())
        cols = (std::max)(1, (int)host->props.extended["columns"].size());
    m_slotCellRow.SetFloat(PropertyNames::kRangeMin, 0.0f);
    m_slotCellRow.SetFloat(PropertyNames::kRangeMax, rows > 0 ? (float)(rows - 1) : 0.0f);
    m_slotCellCol.SetFloat(PropertyNames::kRangeMin, 0.0f);
    m_slotCellCol.SetFloat(PropertyNames::kRangeMax, (float)(cols - 1));
    const float rv = m_slotCellRow.GetFloat(PropertyNames::kValue);
    if (rv < 0.0f || rv > (float)(std::max)(0, rows - 1))
        m_slotCellRow.SetFloat(PropertyNames::kValue, 0.0f);
    const float cv = m_slotCellCol.GetFloat(PropertyNames::kValue);
    if (cv < 0.0f || cv > (float)(cols - 1))
        m_slotCellCol.SetFloat(PropertyNames::kValue, 0.0f);
    if (m_slotHint.IsValid()) {
        const int row = (int)std::lround(m_slotCellRow.GetFloat(PropertyNames::kValue));
        const int col = (int)std::lround(m_slotCellCol.GetFloat(PropertyNames::kValue));
        bool has = false;
        for (const auto& t : m_slotTargets) {
            if (t.kind != "list-cell" || t.cellCol != col || t.path.size() < 2) continue;
            int ri = -1;
            try { ri = std::stoi(t.path[1]); } catch (...) {}
            if (ri == row) { has = true; break; }
        }
        m_slotHint.SetString(PropertyNames::kCaption,
            u8"目标：[单元格] r" + std::to_string(row) + u8"/c" + std::to_string(col) +
            u8" · cellControls" + (has ? u8"" : u8"（空，使用新建/替换槽）"));
    }
}

void CanvasPane::refreshSlotTypeCombo() {
    if (!m_slotTypeCombo.IsValid()) return;
    std::string type;
    ControlModel* host = findModel(m_slotHostId);
    const std::string kind = selectedSlotKind();
    if (host && host->props.type == "list-view" && kind == "cellControls") {
        const int row = m_slotCellRow.IsValid()
            ? (int)std::lround(m_slotCellRow.GetFloat(PropertyNames::kValue)) : 0;
        const int col = m_slotCellCol.IsValid()
            ? (int)std::lround(m_slotCellCol.GetFloat(PropertyNames::kValue)) : 0;
        const auto& rows = host->props.extended.value("rows", nlohmann::json::array());
        if (rows.is_array() && row >= 0 && row < (int)rows.size() &&
            rows[(size_t)row].is_object() &&
            rows[(size_t)row].contains("cellControls") &&
            rows[(size_t)row]["cellControls"].is_array()) {
            for (const auto& cc : rows[(size_t)row]["cellControls"])
                if (cc.is_object() && cc.value("col", -1) == col &&
                    cc.contains("control") && cc["control"].is_object() &&
                    cc["control"].contains("type") && cc["control"]["type"].is_string()) {
                    type = cc["control"]["type"].get<std::string>();
                    break;
                }
        }
    } else if (host) {
        SlotTargetInfo t;
        if (m_slotTargetCombo.IsValid()) {
            const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
            if (idx >= 0 && idx < (int)m_slotTargets.size()) t = m_slotTargets[(size_t)idx];
        }
        if (!t.path.empty()) {
            if (t.cellEntry) {
                if (t.path.size() >= 4) t.path = { t.path[0], t.path[1] };
                t.cellEntry = false;
                t.cellCol = -1;
                t.kind = "list-row";
            }
            t.slotKey = kind;
            if (kind == "editorControl") t.kind = "tree";
            if (nlohmann::json* target = resolveSlotTarget(*host, t)) {
                if (const nlohmann::json* s = getSlotControl(*target, t.slotKey.c_str());
                    s && s->is_object() && s->contains("type") &&
                    (*s)["type"].is_string())
                    type = (*s)["type"].get<std::string>();
            }
            if (type.empty()) type = slotTargetTemplate(t).value("type", std::string("check-box"));
        }
    }
    if (type.empty()) type = "check-box";
    const int n = (int)(sizeof(kSlotNewTypes) / sizeof(kSlotNewTypes[0]));
    for (int i = 0; i < n; ++i)
        if (type == kSlotNewTypes[i]) {
            m_slotTypeCombo.SetInt(PropertyNames::kSelectedIndex, i);
            return;
        }
    m_slotTypeCombo.SetInt(PropertyNames::kSelectedIndex, 0);
}

void CanvasPane::refreshSlotTargetCombo() {
    if (!m_slotTargetCombo.IsValid()) return;
    const int old = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
    m_ui->ComboBoxClearItems(m_slotTargetCombo);
    for (size_t i = 0; i < m_slotTargets.size(); ++i)
        m_ui->ComboBoxAddItem(m_slotTargetCombo, m_slotTargets[i].label, std::to_string(i));
    const int sel = m_slotTargets.empty() ? -1
        : std::min(std::max(old, 0), (int)m_slotTargets.size() - 1);
    if (sel >= 0) m_slotTargetCombo.SetInt(PropertyNames::kSelectedIndex, sel);
    m_slotTargetCombo.SetInt(PropertyNames::kFontSize, 18);   // ComboBox 加项后重设，避免内部编辑框回退
    if (m_slotPropEditActive) {
        refreshSlotPropUi();
        return;
    }
    refreshSlotTypeCombo();
    if (m_slotHint.IsValid())
        m_slotHint.SetString(PropertyNames::kCaption,
            m_slotTargets.empty() ? u8"该宿主没有可编辑的槽目标"
                                  : u8"选择槽位类型/目标 → 新建/替换槽；已有槽用“修改属性”；画布即时刷新");
    refreshSlotPropUi();
}

void CanvasPane::ShowSlotManagerDialog() {
    if (!m_ui || m_previewMode) return;
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(true);
    if (m_selIds.size() != 1) {
        setStatusHint(u8"槽控件：请先选中一个宿主控件");
        return;
    }
    ControlModel* m = findModel(m_selectedId);
    if (!m || !isSlotHost(m->props.type)) {
        setStatusHint(u8"槽控件：当前控件不是槽宿主（Tree/List/Menu/Tab/Status/ContextMenu）");
        return;
    }
    m_slotHostId = m->props.id;
    buildSlotTargets(*m);
    if (m_slotTargets.empty()) {
        setStatusHint(u8"槽控件：该宿主没有可编辑目标");
        return;
    }
    if (!m_slotDlg.IsValid()) {
        // Popup（无内建按钮）：只保留自定义“关闭”，避免 Dialog 确认/取消按钮重复
        m_slotDlg = m_ui->CreatePopup(0, 0, 760, 300);
        if (!m_slotDlg.IsValid()) return;
        // 属性面板编辑时需要点击右侧面板：禁止点外关闭/ESC 关闭，只走“关闭”按钮
        m_slotDlg.SetBool(PropertyNames::kCloseOnClickOutside, 0);
        m_slotDlg.SetBool(PropertyNames::kCloseOnEsc, 0);
        // 统一 18 号字、36px 行高；左列标签 88px，字段从 x=112 起对齐
        auto label = m_ui->CreateLabel(u8"槽目标", 18.0f, 16, 16, 88, 36);
        m_slotTargetCombo = m_ui->CreateComboBox(112, 16, 632, 36);
        m_slotHint = m_ui->CreateLabel(u8"", 18.0f, 112, 60, 632, 26);
        auto kindLabel = m_ui->CreateLabel(u8"槽位类型", 18.0f, 16, 98, 88, 36);
        m_slotKindCombo = m_ui->CreateComboBox(112, 98, 200, 36);
        auto typeLabel = m_ui->CreateLabel(u8"新建类型", 18.0f, 324, 98, 88, 36);
        m_slotTypeCombo = m_ui->CreateComboBox(420, 98, 200, 36);
        m_slotCellHint = m_ui->CreateLabel(u8"行/列(0起)", 18.0f, 16, 146, 88, 36);
        m_slotCellRow = m_ui->CreateNumericUpDown(112, 146, 200, 36);
        m_slotCellCol = m_ui->CreateNumericUpDown(324, 146, 200, 36);
        m_slotAddBtn = m_ui->CreateButton(u8"新建/替换槽…", 112, 194, 200, 36);
        m_slotEditBtn = m_ui->CreateButton(u8"编辑 JSON…", 16, 248, 120, 36);
        m_slotPropBtn = m_ui->CreateButton(u8"修改属性…", 148, 248, 120, 36);
        m_slotClearBtn = m_ui->CreateButton(u8"清空槽", 280, 248, 120, 36);
        m_slotCloseBtn = m_ui->CreateButton(u8"关闭", 624, 248, 120, 36);
        Control slotFontCtrls[] = {
            label, m_slotTargetCombo, m_slotHint, kindLabel, m_slotKindCombo,
            typeLabel, m_slotTypeCombo, m_slotEditBtn, m_slotPropBtn,
            m_slotClearBtn, m_slotCloseBtn,
            m_slotAddBtn, m_slotCellHint, m_slotCellRow, m_slotCellCol};
        for (Control& sc : slotFontCtrls)
            if (sc.IsValid()) sc.SetInt(PropertyNames::kFontSize, 18);
        if (label.IsValid()) m_slotDlg.AddChild(label);
        if (kindLabel.IsValid()) m_slotDlg.AddChild(kindLabel);
        if (m_slotKindCombo.IsValid()) m_slotDlg.AddChild(m_slotKindCombo);
        if (typeLabel.IsValid()) m_slotDlg.AddChild(typeLabel);
        if (m_slotTypeCombo.IsValid()) {
            m_slotDlg.AddChild(m_slotTypeCombo);
            for (const char* tp : kSlotNewTypes)
                m_ui->ComboBoxAddItem(m_slotTypeCombo, tp, tp);
            m_slotTypeCombo.SetInt(PropertyNames::kSelectedIndex, 0);
        }
        if (m_slotAddBtn.IsValid()) m_slotDlg.AddChild(m_slotAddBtn);
        if (m_slotCellHint.IsValid()) m_slotDlg.AddChild(m_slotCellHint);
        if (m_slotCellRow.IsValid()) {
            m_slotDlg.AddChild(m_slotCellRow);
            m_slotCellRow.SetInt(PropertyNames::kDecimals, 0);
            m_slotCellRow.SetFloat(PropertyNames::kStep, 1.0f);
            m_slotCellRow.SetFloat(PropertyNames::kRangeMin, 0.0f);
            m_slotCellRow.SetFloat(PropertyNames::kValue, 0.0f);
            m_slotCellRow.SetCallback(PropertyNames::kEventValueChanged,
                [this](const Event&) { refreshSlotTypeCombo(); refreshSlotCellAddUi(); });
        }
        if (m_slotCellCol.IsValid()) {
            m_slotDlg.AddChild(m_slotCellCol);
            m_slotCellCol.SetInt(PropertyNames::kDecimals, 0);
            m_slotCellCol.SetFloat(PropertyNames::kStep, 1.0f);
            m_slotCellCol.SetFloat(PropertyNames::kRangeMin, 0.0f);
            m_slotCellCol.SetFloat(PropertyNames::kValue, 0.0f);
            m_slotCellCol.SetCallback(PropertyNames::kEventValueChanged,
                [this](const Event&) { refreshSlotTypeCombo(); refreshSlotCellAddUi(); });
        }
        // 槽对话框按钮显式样式（边框/悬停/按下），避免扁平主题下看不出按钮
        auto styleSlotButton = [](Control b) {
            if (!b.IsValid()) return;
            b.SetStateColor(PropertyNames::kBackground,
                            UIStateColor{ UIColor{0x3A, 0x3A, 0x3A, 255},
                                          UIColor{0x4A, 0x90, 0xD9, 255},
                                          UIColor{0x2F, 0x6F, 0xB0, 255},
                                          UIColor{0x32, 0x32, 0x32, 255} });
            b.SetStateColor(PropertyNames::kBorder,
                            UIStateColor{ UIColor{0x6A, 0x6A, 0x6A, 255},
                                          UIColor{0x8A, 0xC0, 0xF0, 255},
                                          UIColor{0x8A, 0xC0, 0xF0, 255},
                                          UIColor{0x4A, 0x4A, 0x4A, 255} });
            b.SetStateColor(PropertyNames::kText,
                            UIStateColor{ UIColor{0xE8, 0xE8, 0xE8, 255},
                                          UIColor{0xFF, 0xFF, 0xFF, 255},
                                          UIColor{0xFF, 0xFF, 0xFF, 255},
                                          UIColor{0x90, 0x90, 0x90, 255} });
            b.SetBool(PropertyNames::kBorderVisible, 1);
            b.SetBool(PropertyNames::kTransparent, 0);
        };
        styleSlotButton(m_slotEditBtn);
        styleSlotButton(m_slotPropBtn);
        styleSlotButton(m_slotAddBtn);
        styleSlotButton(m_slotClearBtn);
        styleSlotButton(m_slotCloseBtn);
        if (m_slotTargetCombo.IsValid()) m_slotDlg.AddChild(m_slotTargetCombo);
        if (m_slotHint.IsValid()) m_slotDlg.AddChild(m_slotHint);
        if (m_slotEditBtn.IsValid()) m_slotDlg.AddChild(m_slotEditBtn);
        if (m_slotPropBtn.IsValid()) m_slotDlg.AddChild(m_slotPropBtn);
        if (m_slotClearBtn.IsValid()) m_slotDlg.AddChild(m_slotClearBtn);
        auto closeDialog = [this](const Event&) {
            if (m_slotDlgPropHide) return;   // 属性编辑主动隐藏（Popup::close 会触发 close 回调）
            if (m_slotPropEditActive && !m_slotPropEditClosing)
                endSlotPropEdit(true);
            if (m_slotDlg.IsValid()) m_slotDlg.SetBool(PropertyNames::kVisible, 0);
        };
        if (m_slotCloseBtn.IsValid()) {
            m_slotDlg.AddChild(m_slotCloseBtn);
            m_slotCloseBtn.SetCallback(PropertyNames::kEventClick, closeDialog);
        }
        m_slotDlg.SetCallback(PropertyNames::kEventClose, closeDialog);
        if (m_slotTargetCombo.IsValid())
            m_slotTargetCombo.SetCallback(PropertyNames::kEventSelectionChanged,
                [this](const Event&) {
                    if (!m_slotTargetCombo.IsValid()) return;
                    const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
                    if (idx >= 0 && idx < (int)m_slotTargets.size()) {
                        const SlotTargetInfo& t = m_slotTargets[(size_t)idx];
                        if (m_slotHint.IsValid())
                            m_slotHint.SetString(PropertyNames::kCaption, u8"目标：" + t.label);
                        if (t.cellEntry) {
                            int ri = -1;
                            if (t.path.size() > 1) {
                                try { ri = std::stoi(t.path[1]); } catch (...) {}
                            }
                            if (ri >= 0 && m_slotCellRow.IsValid())
                                m_slotCellRow.SetFloat(PropertyNames::kValue, (float)ri);
                            if (t.cellCol >= 0 && m_slotCellCol.IsValid())
                                m_slotCellCol.SetFloat(PropertyNames::kValue, (float)t.cellCol);
                        }
                        setSlotKindValue(t.cellEntry ? "cellControls"
                                        : (t.slotKey == "editorControl" ? "editorControl"
                                                                        : "leadingControl"));
                    }
                    refreshSlotTypeCombo();
                });
        if (m_slotKindCombo.IsValid())
            m_slotKindCombo.SetCallback(PropertyNames::kEventSelectionChanged,
                [this](const Event&) { refreshSlotCellAddUi(); refreshSlotTypeCombo(); });
        if (m_slotPropBtn.IsValid())
            m_slotPropBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                if (m_slotPropEditActive) {
                    endSlotPropEdit(true);
                    refreshSlotTargetCombo();
                    return;
                }
                SlotTargetInfo t;
                if (!currentSlotActionTarget(t)) {
                    setStatusHint(selectedSlotKind() == "cellControls"
                        ? u8"槽控件：该单元格没有 cellControls，请先用“新建/替换槽…”"
                        : u8"槽控件：请先选择目标");
                    return;
                }
                if (beginSlotPropEdit(m_slotHostId, t))
                    refreshSlotTargetCombo();
            });
        if (m_slotAddBtn.IsValid())
            m_slotAddBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                if (m_slotPropEditActive && !m_slotPropEditClosing)
                    endSlotPropEdit(true);
                if (!m_slotTypeCombo.IsValid()) return;
                const int typeIdx = m_slotTypeCombo.GetInt(PropertyNames::kSelectedIndex);
                const int typeCount = (int)(sizeof(kSlotNewTypes) / sizeof(kSlotNewTypes[0]));
                if (typeIdx < 0 || typeIdx >= typeCount) return;
                const std::string type = kSlotNewTypes[typeIdx];
                nlohmann::json ctl = { { "type", type } };
                if (type == "check-box") ctl["checked"] = true;
                else if (type == "image") ctl["image"] = "assets/images/bitmap1.bmp";
                else if (type == "label" || type == "button" || type == "edit-box")
                    ctl["caption"] = u8"槽";

                const std::string kind = selectedSlotKind();
                if (kind == "cellControls") {
                    int row = m_slotCellRow.IsValid()
                        ? (int)std::lround(m_slotCellRow.GetFloat(PropertyNames::kValue)) : 0;
                    int col = m_slotCellCol.IsValid()
                        ? (int)std::lround(m_slotCellCol.GetFloat(PropertyNames::kValue)) : 0;
                    if (!upsertSlotCell(m_slotHostId, row, col, type)) return;
                    ControlModel* host = findModel(m_slotHostId);
                    if (!host) return;
                    buildSlotTargets(*host);
                    SlotTargetInfo ct;
                    int ctIdx = -1;
                    for (size_t i = 0; i < m_slotTargets.size(); ++i) {
                        const auto& t = m_slotTargets[i];
                        if (t.kind != "list-cell" || t.cellCol != col) continue;
                        if (t.path.size() > 1 && t.path[1] == std::to_string(row)) {
                            ct = t;
                            ctIdx = (int)i;
                            break;
                        }
                    }
                    if (ctIdx >= 0 && m_slotTargetCombo.IsValid())
                        m_slotTargetCombo.SetInt(PropertyNames::kSelectedIndex, ctIdx);
                    if (!ct.path.empty() && beginSlotPropEdit(m_slotHostId, ct))
                        refreshSlotTargetCombo();
                    else
                        setStatusHint(u8"槽控件：已写入 cellControls，属性面板未能定位目标");
                    return;
                }

                if (!m_slotTargetCombo.IsValid()) return;
                const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
                if (idx < 0 || idx >= (int)m_slotTargets.size()) return;
                SlotTargetInfo t = m_slotTargets[(size_t)idx];
                if (t.cellEntry) {
                    // 当前选中的是单元格：按所选槽位类型写回其所在行/列
                    if (t.path.size() >= 4) t.path = { t.path[0], t.path[1] };
                    t.cellEntry = false;
                    t.cellCol = -1;
                    t.kind = "list-row";
                }
                t.slotKey = kind;
                if (kind == "editorControl") t.kind = "tree";
                if (t.slotKey.empty()) return;
                if (!applySlotTargetJson(m_slotHostId, t, ctl.dump())) return;
                if (beginSlotPropEdit(m_slotHostId, t))
                    refreshSlotTargetCombo();
            });
        if (m_slotEditBtn.IsValid())
            m_slotEditBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                if (m_slotPropEditActive && !m_slotPropEditClosing)
                    endSlotPropEdit(true);
                SlotTargetInfo t;
                if (!currentSlotActionTarget(t)) {
                    setStatusHint(selectedSlotKind() == "cellControls"
                        ? u8"槽控件：该单元格没有 cellControls，请先用“新建/替换槽…”"
                        : u8"槽控件：请先选择目标");
                    return;
                }
                const std::string hostId = m_slotHostId;
                ControlModel* host = findModel(hostId);
                nlohmann::json body = slotTargetTemplate(t);
                if (host) {
                    if (nlohmann::json* target = resolveSlotTarget(*host, t)) {
                        if (t.cellEntry) body = *target;
                        else if (target->contains(t.slotKey) && (*target)[t.slotKey].is_object())
                            body = (*target)[t.slotKey];
                    }
                }
                m_slotJsonEditor.Open(m_ui, true, t.label, body.dump(2),
                    [this, hostId, t](const std::string&, const std::string& text) {
                        return applySlotTargetJson(hostId, t, text);
                    }, "slot:" + hostId);
            });
        if (m_slotClearBtn.IsValid())
            m_slotClearBtn.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
                if (m_slotPropEditActive && !m_slotPropEditClosing)
                    endSlotPropEdit(true);
                SlotTargetInfo t;
                if (!currentSlotActionTarget(t)) {
                    setStatusHint(selectedSlotKind() == "cellControls"
                        ? u8"槽控件：该单元格没有 cellControls，请先用“新建/替换槽…”"
                        : u8"槽控件：请先选择目标");
                    return;
                }
                if (clearSlotTarget(m_slotHostId, t)) {
                    ControlModel* host = findModel(m_slotHostId);
                    if (host) buildSlotTargets(*host);
                    refreshSlotTargetCombo();
                }
            });
    }
    refreshSlotCellAddUi();
    refreshSlotTargetCombo();
    refreshSlotKindCombo();
    if (m_slotTargetCombo.IsValid()) {
        const int idx = m_slotTargetCombo.GetInt(PropertyNames::kSelectedIndex);
        if (idx >= 0 && idx < (int)m_slotTargets.size()) {
            const SlotTargetInfo& t = m_slotTargets[(size_t)idx];
            setSlotKindValue(t.cellEntry ? "cellControls"
                            : (t.slotKey == "editorControl" ? "editorControl"
                                                            : "leadingControl"));
        }
    }
    if (m_slotTypeCombo.IsValid()) m_slotTypeCombo.SetInt(PropertyNames::kFontSize, 18);
    m_slotDlg.SetBool(PropertyNames::kVisible, 1);
}

void CanvasPane::ShowRawJsonDialog() {
    if (!m_ui || m_previewMode) return;
    if (m_slotPropEditActive && !m_slotPropEditClosing)
        endSlotPropEdit(false);
    const bool whole = m_selectedId.empty() || !findModel(m_selectedId);
    std::string text;
    if (whole) {
        nlohmann::json lay = serializeLayoutJson();
        stripGhostJson(lay);
        text = lay.dump(2);
    } else {
        nlohmann::json layout = serializeLayoutJson();
        nlohmann::json* node = nullptr;
        if (layout.contains("controls") && layout["controls"].is_array())
            for (auto& c : layout["controls"])
                if ((node = findLayoutNodeById(c, m_selectedId)) != nullptr) break;
        if (!node) {
            setStatusHint(u8"原始 JSON：未找到所选控件");
            return;
        }
        nlohmann::json clean = *node;
        stripGhostJson(clean);
        text = clean.dump(2);
    }
    const std::string target = whole ? std::string() : m_selectedId;
    m_jsonEditor.Open(m_ui, /*showTop=*/false, std::string(), text,
                      [this, target](const std::string&, const std::string& body) {
                          return applyRawJsonText(body, target, target.empty());
                      });
}

bool CanvasPane::applyRawJsonText(const std::string& text, const std::string& targetId,
                                  bool whole) {
    (void)whole;
    if (targetId.empty()) {
        // 整布局应用（无选中入口）：要求 controls 数组；复用载入路径，入撤销 ✓
        nlohmann::json layout = nlohmann::json::parse(text, nullptr, false);
        if (layout.is_discarded() || !layout.is_object() ||
            !layout.contains("controls") || !layout["controls"].is_array()) {
            setStatusHint(u8"原始 JSON：整布局需为含 controls 数组的对象");
            return false;
        }
        {
            UndoSuspendGuard undoSuspend(m_undoSuspended);
            if (!buildFromLayoutJson(layout, true)) {
                setStatusHint(u8"原始 JSON：应用失败");
                return false;
            }
        }
        commitUndo("json:edit-all");
        setStatusHint(u8"已应用原始 JSON（整布局）");
        return true;
    }
    nlohmann::json edited = nlohmann::json::parse(text, nullptr, false);
    if (edited.is_discarded() || !edited.is_object()) {
        setStatusHint(u8"原始 JSON：解析失败（需为对象）");
        return false;
    }
    if (edited.value("id", std::string()) != targetId) {
        setStatusHint(u8"原始 JSON：id 不可修改（请用属性面板改名）");
        return false;
    }
    const std::string type = edited.value("type", std::string());
    if (toolboxIdOf(type).empty()) {
        setStatusHint(u8"原始 JSON：未知控件类型 " + type);
        return false;
    }
    if (!edited.contains("rect") || !edited["rect"].is_object()) {
        setStatusHint(u8"原始 JSON：缺少 rect");
        return false;
    }
    nlohmann::json layout = serializeLayoutJson();
    nlohmann::json* node = nullptr;
    if (layout.contains("controls") && layout["controls"].is_array())
        for (auto& c : layout["controls"])
            if ((node = findLayoutNodeById(c, targetId)) != nullptr) break;
    if (!node) {
        setStatusHint(u8"原始 JSON：未找到控件");
        return false;
    }
    // 未提供 children 时保留原子树（防止误删子树 ✗）
    if (!edited.contains("children") && node->contains("children"))
        edited["children"] = (*node)["children"];
    *node = edited;
    {
        UndoSuspendGuard undoSuspend(m_undoSuspended);
        if (!buildFromLayoutJson(layout, true)) {
            setStatusHint(u8"原始 JSON：应用失败");
            return false;
        }
    }
    selectItem(targetId);
    commitUndo("json:edit");
    setStatusHint(u8"已应用原始 JSON：" + targetId);
    return true;
}

// F4.6：事件生成代码编辑——函数体 + 头文件包含（随工程保存/导出/撤销 ✓）
void CanvasPane::ShowHandlerCodeDialog(const std::string& handler) {
    if (!m_ui || m_previewMode || handler.empty()) return;
    const std::string includes =
        m_handlerIncludes.empty() ? std::string("#include <stdio.h>") : m_handlerIncludes;
    std::string body;
    auto it = m_handlerBodies.find(handler);
    if (it != m_handlerBodies.end() && !it->second.empty()) body = it->second;
    else body = "    // TODO: 实现 " + handler + "\n    (void)ctl;\n    (void)user;\n";
    m_codeEditor.Open(m_ui, /*showTop=*/true, includes, body,
                      [this, handler](const std::string& top, const std::string& b) {
                          applyHandlerCodeText(handler, top, b);
                          return true;
                      },
                      "void " + handler + "(UIControlHandle ctl, void* user)");
    setStatusHint(u8"编辑事件代码（函数体）：" + handler);
}

void CanvasPane::applyHandlerCodeText(const std::string& handler, const std::string& includes,
                                      const std::string& bodyIn) {
    if (handler.empty()) return;
    std::string inc = includes;
    while (!inc.empty() && (inc.back() == '\n' || inc.back() == ' ' || inc.back() == '\r'))
        inc.pop_back();
    m_handlerIncludes = inc;
    std::string body = bodyIn;
    while (!body.empty() &&
           (body.back() == ' ' || body.back() == '\t' || body.back() == '\r' || body.back() == '\n'))
        body.pop_back();
    if (body.empty()) m_handlerBodies.erase(handler);
    else m_handlerBodies[handler] = body;
    commitUndo();
    setStatusHint(u8"已保存事件代码：" + handler);
}

// ── 组件系统（C1）：选中子树 → 模板定义 + 原位实例化 ─────────────────────
// ===== C4：组件实例画布内可视化（模板展开为幽灵控件 ✗）=====
static void normalizeGhostColor(nlohmann::json& v) {
    if (!v.is_string()) return;
    std::string sv = v.get<std::string>();
    const size_t a = sv.find_first_not_of(" \t\r\n");
    const size_t b = sv.find_last_not_of(" \t\r\n");
    if (a == std::string::npos) return;
    sv = sv.substr(a, b - a + 1);
    if (sv.find("{{") != std::string::npos) { v = sv; return; }
    const size_t i = (!sv.empty() && sv[0] == '#') ? 1 : 0;
    bool hex = (sv.size() - i == 6 || sv.size() - i == 8);
    for (size_t k = i; hex && k < sv.size(); ++k)
        if (!std::isxdigit((unsigned char)sv[k])) hex = false;
    if (hex && i == 0) sv = "#" + sv;
    v = sv;
}

static void substituteGhostJson(nlohmann::json& j, const nlohmann::json& props,
                                bool colorCtx = false) {
    if (j.is_string()) {
        const std::string sv = j.get<std::string>();
        // P0-109 对齐：整串判定先 trim（" {{ size }} " 等价），null 视为未提供 ✗
        const size_t sa = sv.find_first_not_of(" \t\r\n");
        const size_t sb = sv.find_last_not_of(" \t\r\n");
        const std::string trimmed = (sa == std::string::npos)
            ? std::string() : sv.substr(sa, sb - sa + 1);
        if (trimmed.size() >= 4 && trimmed.compare(0, 2, "{{") == 0 &&
            trimmed.compare(trimmed.size() - 2, 2, "}}") == 0) {
            std::string key = trimmed.substr(2, trimmed.size() - 4);
            const size_t a = key.find_first_not_of(" \t\r\n");
            const size_t b = key.find_last_not_of(" \t\r\n");
            key = (a == std::string::npos) ? std::string() : key.substr(a, b - a + 1);
            if (props.contains(key) && !props[key].is_null()) {
                j = props[key];
                if (colorCtx) normalizeGhostColor(j);
                return;
            }
        }
        std::string out;
        size_t pos = 0;
        while (pos < sv.size()) {
            const size_t p = sv.find("{{", pos);
            if (p == std::string::npos) { out += sv.substr(pos); break; }
            const size_t q = sv.find("}}", p + 2);
            if (q == std::string::npos) { out += sv.substr(pos); break; }
            out += sv.substr(pos, p - pos);
            std::string key = sv.substr(p + 2, q - p - 2);
            const size_t a = key.find_first_not_of(" \t\r\n");
            const size_t b = key.find_last_not_of(" \t\r\n");
            key = (a == std::string::npos) ? std::string() : key.substr(a, b - a + 1);
            if (props.contains(key) && !props[key].is_null()) {
                const auto& v = props[key];
                if (v.is_string()) out += v.get<std::string>();
                else if (v.is_boolean()) out += v.get<bool>() ? "true" : "false";
                else if (v.is_number_integer()) out += std::to_string(v.get<long long>());
                else if (v.is_number_unsigned()) out += std::to_string(v.get<unsigned long long>());
                else if (v.is_number_float()) { std::ostringstream os; os << v.get<double>(); out += os.str(); }
                else out += v.dump();
            } else {
                out += sv.substr(p, q + 2 - p);
            }
            pos = q + 2;
        }
        j = out;
        if (colorCtx) normalizeGhostColor(j);
        return;
    }
    if (j.is_object()) {
        for (auto& el : j.items()) {
            const std::string& k = el.key();
            const bool childColor = colorCtx || k == "colors" ||
                k.find("color") != std::string::npos ||
                k.find("background") != std::string::npos ||
                k.find("border") != std::string::npos;
            substituteGhostJson(el.value(), props, childColor);
        }
        return;
    }
    if (j.is_array())
        for (auto& v : j) substituteGhostJson(v, props, colorCtx);
}

std::string CanvasPane::buildGhostNode(const nlohmann::json& raw, const std::string& parentId,
                                       const std::string& owner, const nlohmann::json& props,
                                       int depth, bool rootOverride, float rootW, float rootH,
                                       std::set<std::string>& stack) {
    if (!m_viewport || !raw.is_object() || depth > 8) return std::string();
    nlohmann::json j = raw;
    substituteGhostJson(j, props);
    j.erase("events");
    const std::string type = j.value("type", std::string("panel"));
    auto rectOf = [&](float& x, float& y, float& w, float& h) {
        if (rootOverride) { x = 0.0f; y = 0.0f; w = rootW; h = rootH; return; }
        const auto r = j.value("rect", nlohmann::json::object());
        x = r.value("x", 0.0f); y = r.value("y", 0.0f);
        w = r.value("w", 0.0f); h = r.value("h", 0.0f);
        if (w <= 0) w = 120.0f;
        if (h <= 0) h = 32.0f;
    };
    auto uniqueId = [&](const std::string& src) {
        std::string base = parentId + "_" + (src.empty() ? std::string("c") : src);
        for (char& c : base)
            if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-')) c = '_';
        std::string id = base;
        for (int n = 2; findModel(id); ++n) id = base + "_" + std::to_string(n);
        return id;
    };
    if (isComponentType(type)) {
        if (stack.count(type)) return std::string();
        float x, y, w, h;
        rectOf(x, y, w, h);
        const std::string nid = uniqueId(j.value("id", std::string("comp")));
        auto model = std::make_unique<ControlModel>();
        model->props.type = "panel";
        model->props.id = nid;
        model->props.rect = { x, y, w, h };
        model->props.extended["_compGhost"] = owner;
        Control ctl = m_viewport->CreatePanel(x, y, w, h);
        if (!ctl.IsValid()) return std::string();
        ctl.SetBool(PropertyNames::kTransparent, 1);
        if (!parentId.empty())
            if (PlacedControl* par = placedById(parentId); par && par->ctl.IsValid())
                m_viewport->AddChild(par->ctl, ctl);
        ctl.SetRect(x, y, w, h);
        m_items.push_back({ std::move(model), ctl, parentId });
        m_viewport->SetControlId(ctl, nid);
        nlohmann::json np = nlohmann::json::object();
        const auto& decl = m_components[type].value("props", nlohmann::json::object());
        if (decl.is_object()) {
            for (auto it = decl.begin(); it != decl.end(); ++it)
                if (it.value().is_object() && it.value().contains("default") &&
                    !it.value()["default"].is_null())
                    np[it.key()] = it.value()["default"];
            for (auto it = decl.begin(); it != decl.end(); ++it)
                if (j.contains(it.key()) && !j[it.key()].is_null())
                    np[it.key()] = j[it.key()];
        }
        stack.insert(type);
        const nlohmann::json tmpl = m_components[type].value("template", nlohmann::json::object());
        if (tmpl.is_object())
            buildGhostNode(tmpl, nid, owner, np, depth + 1, true, w, h, stack);
        stack.erase(type);
        return nid;
    }
    const std::string tb = toolboxIdOf(type);
    if (tb.empty()) return std::string();
    float x, y, w, h;
    rectOf(x, y, w, h);
    const std::string nid = uniqueId(j.value("id", std::string("c")));
    j["id"] = nid;
    if (rootOverride) j["rect"] = { { "x", 0.0f }, { "y", 0.0f }, { "w", w }, { "h", h } };
    auto model = ControlModel::fromJson(j);
    if (!model) return std::string();
    model->props.id = nid;
    model->props.rect = { x, y, w, h };
    model->props.extended["_compGhost"] = owner;
    Control ctl = createViewportControl(tb, x, y, w, h, *model);
    if (!ctl.IsValid()) return std::string();
    if (!parentId.empty())
        if (PlacedControl* par = placedById(parentId); par && par->ctl.IsValid())
            m_viewport->AddChild(par->ctl, ctl);
    ctl.SetRect(x, y, w, h);
    m_items.push_back({ std::move(model), ctl, parentId });
    m_viewport->SetControlId(ctl, nid);
    const size_t selfIdx = m_items.size() - 1;
    if (type == "tab-control") {
        nlohmann::json tabs = m_items[selfIdx].model->props.extended.value(
            "tabs", nlohmann::json::array());
        nlohmann::json out = nlohmann::json::array();
        if (tabs.is_array())
            for (auto& t : tabs) {
                if (!t.is_object()) continue;
                nlohmann::json pj = t.value("page", nlohmann::json::object());
                if (!pj.is_object()) pj = nlohmann::json::object();
                pj["type"] = "panel";
                const std::string pid = buildGhostNode(pj, nid, owner, props, depth + 1,
                                                       false, 0.0f, 0.0f, stack);
                nlohmann::json e = { { "title", t.value("title", std::string()) } };
                if (!pid.empty()) e["page-id"] = pid;
                out.push_back(std::move(e));
            }
        if (!out.empty()) m_items[selfIdx].model->props.extended["tabs"] = out;
        applyModelToEngine(m_items[selfIdx]);
        return nid;
    }
    applyModelToEngine(m_items[selfIdx]);
    if (j.contains("children") && j["children"].is_array())
        for (const auto& ch : j["children"])
            buildGhostNode(ch, nid, owner, props, depth + 1, false, 0.0f, 0.0f, stack);
    return nid;
}

void CanvasPane::clearComponentGhosts(const std::string& instanceId) {
    PlacedControl* inst = placedById(instanceId);
    Control panel = (inst && inst->ctl.IsValid()) ? inst->ctl : Control();
    if (auto it = m_ghostFallback.find(instanceId); it != m_ghostFallback.end()) {
        if (it->second.IsValid()) {
            if (panel.IsValid()) panel.RemoveChild(it->second);
            it->second.Destroy();
        }
        m_ghostFallback.erase(it);
    }
    // 组件模板内的槽宿主：先清理画布 ghost，避免随模板控件销毁后残留缓存
    for (auto& it : m_items)
        if (it.model &&
            it.model->props.extended.value("_compGhost", std::string()) == instanceId)
            clearSlotGhosts(it.model->props.id);
    std::vector<Control> roots;
    for (auto& it : m_items)
        if (it.parentId == instanceId && it.model &&
            it.model->props.extended.contains("_compGhost") && it.ctl.IsValid())
            roots.push_back(it.ctl);
    for (auto& c : roots) {
        if (panel.IsValid()) panel.RemoveChild(c);
        c.Destroy();
    }
    m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
        [&](const PlacedControl& it) {
            return it.model &&
                   it.model->props.extended.value("_compGhost", std::string()) == instanceId;
        }), m_items.end());
}

void CanvasPane::expandComponentGhosts(const std::string& instanceId) {
    clearComponentGhosts(instanceId);
    PlacedControl* inst = placedById(instanceId);
    if (!inst || !inst->ctl.IsValid() || !isComponentType(inst->model->props.type)) return;
    const std::string name = inst->model->props.type;
    const float iw = inst->model->props.rect.w;
    const float ih = inst->model->props.rect.h;
    nlohmann::json tmpl = m_components.contains(name)
        ? m_components[name].value("template", nlohmann::json::object())
        : nlohmann::json::object();
    nlohmann::json props = nlohmann::json::object();
    if (m_components.contains(name)) {
        const auto& decl = m_components[name].value("props", nlohmann::json::object());
        if (decl.is_object())
            for (auto it = decl.begin(); it != decl.end(); ++it)
                if (it.value().is_object() && it.value().contains("default") &&
                    !it.value()["default"].is_null())
                    props[it.key()] = it.value()["default"];
    }
    const auto pv = inst->model->props.extended.value("props", nlohmann::json::object());
    if (pv.is_object())
        for (auto it = pv.begin(); it != pv.end(); ++it)
            if (!it.value().is_null()) props[it.key()] = it.value();   // null=未提供 → default ✗
    bool built = false;
    if (tmpl.is_object() && !tmpl.empty()) {
        UndoSuspendGuard undoSuspend(m_undoSuspended);
        m_ghostBuilding = true;
        std::set<std::string> stack;
        stack.insert(name);
        built = !buildGhostNode(tmpl, instanceId, instanceId, props, 0, true, iw, ih, stack).empty();
        m_ghostBuilding = false;
    }
    PlacedControl* pi = placedById(instanceId);
    if (!pi || !pi->ctl.IsValid()) return;
    if (built) {
        pi->ctl.SetBool(PropertyNames::kTransparent, 1);
    } else {
        pi->ctl.SetBool(PropertyNames::kTransparent, 0);
        pi->ctl.SetColor("background", UIColor{ 0x33, 0x41, 0x5C, 0xFF });
        pi->ctl.SetColor("border", UIColor{ 0x4A, 0x90, 0xD9, 0xFF });
        Control lb = m_viewport->CreateLabel(u8"[组件] " + name, 13.0f, 10, 10,
                                             std::max(40.0f, iw - 20), 22);
        if (lb.IsValid()) {
            lb.SetBool(PropertyNames::kVisible, 1);
            lb.SetBool(PropertyNames::kTransparent, 1);
            lb.SetColor(PropertyNames::kText, UIColor{ 0xCF, 0xE3, 0xFF, 0xFF });
            pi->ctl.AddChild(lb);
            m_ghostFallback[instanceId] = lb;
        }
    }
    m_ghostSig[instanceId] = std::hash<std::string>{}(m_components.dump()) ^
        (std::hash<std::string>{}(name) << 1) ^
        (std::hash<std::string>{}(pv.dump()) << 2) ^
        (std::hash<std::string>{}(std::to_string((int)iw) + "x" + std::to_string((int)ih)) << 3);
}

void CanvasPane::expandAllComponentGhosts() {
    std::vector<std::string> ids;
    for (auto& it : m_items)
        if (it.model && isComponentType(it.model->props.type) &&
            !it.model->props.extended.contains("_compGhost"))
            ids.push_back(it.model->props.id);
    m_ghostSig.clear();
    for (const auto& id : ids) expandComponentGhosts(id);
}

void CanvasPane::tickComponentGhosts() {
    if (!m_viewport || m_previewMode) return;
    const size_t compHash = std::hash<std::string>{}(m_components.dump());
    std::unordered_set<std::string> alive;
    std::vector<std::pair<std::string, size_t>> want;
    for (auto& it : m_items) {
        if (!it.model || !isComponentType(it.model->props.type) ||
            it.model->props.extended.contains("_compGhost"))
            continue;
        const std::string id = it.model->props.id;
        alive.insert(id);
        const auto pv = it.model->props.extended.value("props", nlohmann::json::object());
        const size_t sig = compHash ^ (std::hash<std::string>{}(it.model->props.type) << 1) ^
            (std::hash<std::string>{}(pv.dump()) << 2) ^
            (std::hash<std::string>{}(std::to_string((int)it.model->props.rect.w) + "x" +
                                      std::to_string((int)it.model->props.rect.h)) << 3);
        bool have = false;
        for (auto& g : m_items)
            if (g.parentId == id && g.model && g.model->props.extended.contains("_compGhost")) {
                have = true;
                break;
            }
        auto sit = m_ghostSig.find(id);
        if (!have || sit == m_ghostSig.end() || sit->second != sig) {
            want.emplace_back(id, sig);
            continue;
        }
        for (auto& g : m_items)
            if (g.parentId == id && g.model && g.model->props.extended.contains("_compGhost")) {
                auto& r = g.model->props.rect;
                const float w = it.model->props.rect.w, h = it.model->props.rect.h;
                if (r.x != 0 || r.y != 0 || r.w != w || r.h != h) {
                    r = { 0, 0, w, h };
                    if (g.ctl.IsValid()) g.ctl.SetRect(0, 0, w, h);
                }
                break;
            }
    }
    for (auto sit = m_ghostSig.begin(); sit != m_ghostSig.end();) {
        if (!alive.count(sit->first)) {
            clearComponentGhosts(sit->first);
            sit = m_ghostSig.erase(sit);
        } else {
            ++sit;
        }
    }
    for (auto& w : want) {
        expandComponentGhosts(w.first);
        m_ghostSig[w.first] = w.second;
    }
}

Control CanvasPane::createComponentPlaceholder(const std::string& name, float x, float y,
                                               float w, float h) {
    Control panel = m_viewport ? m_viewport->CreatePanel(x, y, w, h) : Control();
    if (!panel.IsValid()) return panel;
    (void)name;
    // C4：透明承载面板——模板幽灵控件直接绘制出实例可视化 ✓
    panel.SetBool(PropertyNames::kTransparent, 1);
    panel.SetColor("border", UIColor{ 0, 0, 0, 0 });
    return panel;
}

bool CanvasPane::createComponentFromSelection(const std::string& name,
                                              const std::string& sourceId) {
    const std::string id = sourceId.empty() ? m_selectedId : sourceId;
    if (name.empty() || m_components.contains(name) || id.empty()) return false;
    PlacedControl* pc = placedById(id);
    if (!pc || !pc->ctl.IsValid()) return false;
    // 模板 = 选中控件的布局节点（含子树副本 ✗）——**画布保持不变**（非破坏式 ✓）
    nlohmann::json layout = serializeLayoutJson();
    nlohmann::json tmpl;
    std::function<bool(nlohmann::json&)> findNode = [&](nlohmann::json& node) -> bool {
        if (node.is_object() && node.value("id", std::string()) == id) { tmpl = node; return true; }
        if (node.contains("children") && node["children"].is_array())
            for (auto& ch : node["children"])
                if (findNode(ch)) return true;
        return false;
    };
    bool found = false;
    if (layout.contains("controls") && layout["controls"].is_array())
        for (auto& c : layout["controls"])
            if ((found = findNode(c))) break;
    if (!found) return false;
    // 非容器根 → 包一层透明 Panel（组件模板根统一为容器，内部可继续放置控件 ✗）
    const std::string ttype = tmpl.value("type", std::string());
    if (!isContainerType(ttype)) {
        const nlohmann::json tr = tmpl.value("rect", nlohmann::json::object());
        const float tw = tr.value("w", 120.0f);
        const float th = tr.value("h", 32.0f);
        nlohmann::json child = tmpl;
        child["rect"] = { { "x", 0.0f }, { "y", 0.0f }, { "w", tw }, { "h", th } };
        tmpl = {
            { "type", "panel" }, { "id", "$comp_root" }, { "caption", u8"组件根（自动）" },
            { "rect", { { "x", 0.0f }, { "y", 0.0f }, { "w", tw }, { "h", th } } },
            { "transparent", true }, { "border-visible", false },
            { "children", nlohmann::json::array({ child }) }
        };
    }
    m_components[name] = { { "props", nlohmann::json::object() }, { "template", tmpl } };
    syncToolboxComponents();
    if (m_toolboxTree.IsValid() && m_ui)
        m_ui->TreeViewSelectNode(m_toolboxTree, "grpComponents");   // 滚动展示新分组 ✓
    setStatusHint(u8"已创建组件：" + name + u8"（已加入工具箱\"组件\"组，画布保持不变）");
    commitUndo("component:create");
    return true;
}

// ── C2：组件编辑模式（模板编辑 + props 声明 + 返回画布）────────────────────
// 组件管理：删除组件定义及其全部实例（确认 + 嵌入检查 + 延迟执行 ✗）
bool CanvasPane::componentEmbeddedIn(const std::string& name, std::string* by) const {
    for (auto it = m_components.begin(); it != m_components.end(); ++it) {
        if (it.key() == name) continue;
        std::function<bool(const nlohmann::json&)> scan = [&](const nlohmann::json& n) -> bool {
            if (n.is_object()) {
                if (n.value("type", std::string()) == name) return true;
                for (auto i = n.begin(); i != n.end(); ++i)
                    if (scan(i.value())) return true;
            } else if (n.is_array()) {
                for (auto& v : n)
                    if (scan(v)) return true;
            }
            return false;
        };
        const nlohmann::json tpl = it.value().value("template", nlohmann::json::object());
        if (scan(tpl)) {
            if (by) *by = it.key();
            return true;
        }
    }
    return false;
}

void CanvasPane::ConfirmDeleteComponent(const std::string& name) {
    if (name.empty() || !m_components.contains(name)) return;
    std::string embedder;
    if (componentEmbeddedIn(name, &embedder)) {
        const std::string msg = u8"无法删除组件 " + name + u8"：被组件模板 " + embedder +
                                u8" 嵌入。请先修改 " + embedder + u8" 的模板。";
        setStatusHint(msg);
        ShowMessageDialog(msg);
        return;
    }
    if (!m_confirmDlg.IsValid()) {
        m_confirmDlg = m_ui->CreateDialog(u8"删除", u8"取消", 0, 0, 480, 170);
        if (!m_confirmDlg.IsValid()) return;
        m_confirmLabel = m_ui->CreateLabel(u8"", 15.0f, 20, 30, 440, 100);
        if (m_confirmLabel.IsValid()) m_confirmDlg.AddChild(m_confirmLabel);
        m_confirmDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            if (e.GetCloseResult() != 1) return;
            m_pendingComponentDelete = m_compDeleteName;   // 延迟消费 ✗
        });
    }
    m_compDeleteName = name;
    if (m_confirmLabel.IsValid())
        m_confirmLabel.SetString(PropertyNames::kCaption,
                                 u8"删除组件 " + name + u8" 及其全部实例？\n此操作可撤销。");
    m_confirmDlg.SetBool(PropertyNames::kVisible, 1);
}

void CanvasPane::DeleteSelectedComponent() {
    if (IsEditingComponent()) {
        setStatusHint(u8"组件编辑中：请先返回画布");
        return;
    }
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || !isComponentType(pc->model->props.type)) {
        setStatusHint(u8"请选中一个组件实例（或从工具箱右键删除 ✗）");
        return;
    }
    ConfirmDeleteComponent(pc->model->props.type);
}

void CanvasPane::DeleteComponentByName(const std::string& name) {
    if (IsEditingComponent()) {
        setStatusHint(u8"组件编辑中：请先返回画布");
        return;
    }
    ConfirmDeleteComponent(name);
}

void CanvasPane::EditComponentByName(const std::string& name) {
    if (name.empty() || !m_components.contains(name)) {
        setStatusHint(u8"组件不存在：" + name);
        return;
    }
    if (IsEditingComponent()) {
        setStatusHint(u8"已在组件编辑中：请先返回画布");
        return;
    }
    m_pendingEnterComponent = name;   // 延迟到 tick（菜单回调内重建画布吞事件 ✗）
    setStatusHint(u8"正在进入组件编辑：" + name);
}

bool CanvasPane::applyComponentDelete(const std::string& name) {
    if (name.empty() || !m_components.contains(name)) return false;
    std::string embedder;
    if (componentEmbeddedIn(name, &embedder)) {
        const std::string msg = u8"无法删除组件 " + name + u8"：被组件模板 " + embedder +
                                u8" 嵌入。";
        setStatusHint(msg);
        ShowMessageDialog(msg);
        return false;
    }
    std::vector<std::string> ids;
    for (auto& it : m_items)
        if (it.model->props.type == name) ids.push_back(it.model->props.id);
    for (const auto& id : ids) {
        m_ghostFallback.erase(id);   // 占位标签随实例面板销毁——勿再显式 Destroy ✗
        m_ghostSig.erase(id);
        removePlacedSubtree(id);     // 连带幽灵子树（子先父后 ✗）
        m_statePreviewById.erase(id);
    }
    m_components.erase(name);
    syncToolboxComponents();
    selectItem("");
    commitUndo("component:delete");
    setStatusHint(u8"已删除组件及其实例：" + name);
    return true;
}

// C3：组件实例 props 传值（声明来自组件定义；值为 JSON，导出置实例节点顶层 ✗）
void CanvasPane::ShowInstancePropsDialog() {
    if (!IsEditingComponent()) {
        PlacedControl* pc = placedById(m_selectedId);
        if (!pc || !isComponentType(pc->model->props.type)) {
            setStatusHint(u8"请选中一个组件实例");
            return;
        }
        const std::string type = pc->model->props.type;
        nlohmann::json vals = nlohmann::json::object();
        const auto& decl = m_components[type].value("props", nlohmann::json::object());
        if (decl.is_object())
            for (auto it = decl.begin(); it != decl.end(); ++it)
                if (it.value().is_object() && it.value().contains("default"))
                    vals[it.key()] = it.value()["default"];
        const auto& cur = pc->model->props.extended.value("props", nlohmann::json::object());
        if (cur.is_object())
            for (auto it = cur.begin(); it != cur.end(); ++it) vals[it.key()] = it.value();
        const std::string id = pc->model->props.id;
        m_compPropsEditor.Open(m_ui, false, std::string(), vals.dump(2),
                               [this, id](const std::string&, const std::string& body) {
            PlacedControl* p = placedById(id);
            if (!p) return false;
            nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                setStatusHint(u8"实例属性：需为 JSON 对象（如 { \"label\": \"文本\" }）");
                return false;
            }
            p->model->props.extended["props"] = j;
            commitUndo("comp:instance-props");
            expandComponentGhosts(id);   // C4：props JSON 应用即见 ✓
            setStatusHint(u8"已更新组件实例属性：" + id);
            return true;
        });
        setStatusHint(u8"组件实例属性（值为 JSON；模板中用 {{属性名}} 占位 ✗）：" + id);
        return;
    }
    setStatusHint(u8"组件编辑中：请用\"组件属性…\"编辑声明");
}

// C2：阻断性提示（状态栏易被忽略 → 模态对话框 ✗）
// 通知对话框：按字符宽度自动换行 + 动态高度（中文按 1 字符计 ✗）
static std::string wrapDialogText(const std::string& text, size_t width) {
    std::string out;
    size_t col = 0;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            out += '\n';
            col = 0;
            ++i;
            continue;
        }
        size_t len = 1;
        if ((c >> 5) == 0x6) len = 2;
        else if ((c >> 4) == 0xE) len = 3;
        else if ((c >> 3) == 0x1E) len = 4;
        if (col >= width) {
            out += '\n';
            col = 0;
        }
        out.append(text, i, len);
        i += len;
        ++col;
    }
    return out;
}

void CanvasPane::ShowMessageDialog(const std::string& msg) {
    if (!m_ui) return;
    const std::string wrapped = wrapDialogText(msg, 38);
    int lines = 1;
    for (char c : wrapped)
        if (c == '\n') ++lines;
    const float W = 560.0f;
    const float H = (std::max)(170.0f, 96.0f + lines * 24.0f);
    if (!m_msgDlg.IsValid()) {
        m_msgDlg = m_ui->CreateDialog(u8"知道了", u8"关闭", 0, 0, W, H);
        if (!m_msgDlg.IsValid()) return;
        m_msgLabel = m_ui->CreateLabel(u8"", 15.0f, 20, 28, W - 40, H - 60);
        if (m_msgLabel.IsValid()) m_msgDlg.AddChild(m_msgLabel);
        if (void* ch = m_msgDlg.GetPtr(PropertyNames::kCancelButton)) {
            Control cb = m_ui->FromHandle(ch);
            if (cb.IsValid()) cb.SetBool(PropertyNames::kVisible, 0);   // 通知型：仅一个按钮 ✗
        }
    }
    m_msgDlg.SetRect(0, 0, W, H);
    // 通知/提示弹窗统一居中（Popup::setRect 会切回 Absolute，须在 SetRect 后再设）
    m_msgDlg.SetEnum(PropertyNames::kCenteredMode, PropertyNames::kCentered);
    if (m_msgLabel.IsValid()) {
        m_msgLabel.SetRect(20, 28, W - 40, H - 60);
        m_msgLabel.SetString(PropertyNames::kCaption, wrapped);
    }
    m_msgDlg.SetBool(PropertyNames::kVisible, 0);
    m_msgDlg.SetBool(PropertyNames::kVisible, 1);   // 重开触发按钮/内容重排 ✗
}

void CanvasPane::ShowAboutPopup(const std::string& msg) {
    if (!m_ui) return;
    // 关于弹层由 main_layout.json 的 aboutPopup/aboutLabel 声明（居中、外部点击/Esc 关闭）。
    if (!m_aboutPopup.IsValid()) {
        m_aboutPopup = m_ui->FindControl("aboutPopup");
        m_aboutLabel = m_ui->FindControl("aboutLabel");
    }
    if (!m_aboutPopup.IsValid() || !m_aboutLabel.IsValid()) return;
    m_aboutLabel.SetString(PropertyNames::kCaption, msg);
    m_aboutPopup.SetBool(PropertyNames::kVisible, 0);
    m_aboutPopup.SetBool(PropertyNames::kVisible, 1);
}

// C2：组件编辑条——独占工具栏下方第二行（不遮挡设计项；视口下移 36px ✓）
void CanvasPane::ensureCompBar() {
    if (m_compBar.IsValid() || !m_ui) return;
    m_compBar = m_ui->CreatePanel(0, 0, 100, 36);
    if (!m_compBar.IsValid()) return;
    m_compBar.SetColor(PropertyNames::kBackground, UIColor{ 0x22, 0x26, 0x2E, 0xFF });
    m_compBarLabel = m_ui->CreateLabel(u8"", 15.0f, 8, 6, 300, 24);
    m_compBarProps = m_ui->CreateButton(u8"组件属性…", 316, 4, 110, 28);
    m_compBarExit = m_ui->CreateButton(u8"返回画布", 434, 4, 110, 28);
    if (m_compBarLabel.IsValid()) {
        m_compBarLabel.SetBool(PropertyNames::kVisible, 1);
        m_compBarLabel.SetColor(PropertyNames::kText, UIColor{ 0x8F, 0xC8, 0xFF, 0xFF });
        m_compBar.AddChild(m_compBarLabel);
    }
    if (m_compBarProps.IsValid()) {
        m_compBarProps.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            ShowComponentPropsDialog();
        });
        m_compBar.AddChild(m_compBarProps);
    }
    if (m_compBarExit.IsValid()) {
        m_compBarExit.SetCallback(PropertyNames::kEventClick, [this](const Event&) {
            m_pendingExitComponent = 1;   // 延迟到 tick（按钮回调内重建画布 ✗）
        });
        m_compBar.AddChild(m_compBarExit);
    }
    m_compBar.SetBool(PropertyNames::kVisible, 0);
}

void CanvasPane::setCompBarVisible(bool on, const std::string& name) {
    ensureCompBar();
    m_compBarH = on ? 36.0f : 0.0f;
    if (m_compBar.IsValid()) m_compBar.SetBool(PropertyNames::kVisible, on ? 1 : 0);
    if (m_compBarLabel.IsValid())
        m_compBarLabel.SetString(PropertyNames::kCaption,
                                 on ? (u8"组件编辑：" + name) : std::string());
    refreshLayout();   // 视口下移/复位（含平移重放 ✓）
}

void CanvasPane::EditSelectedComponent() {
    if (IsEditingComponent()) { setStatusHint(u8"已在组件编辑中：请先返回画布"); return; }
    PlacedControl* pc = placedById(m_selectedId);
    if (!pc || !isComponentType(pc->model->props.type)) {
        setStatusHint(u8"请选中一个组件实例");
        return;
    }
    m_pendingEnterComponent = pc->model->props.type;   // 延迟到 tick ✗
    setStatusHint(u8"正在进入组件编辑：" + m_pendingEnterComponent);
}

bool CanvasPane::EnterComponentEdit(const std::string& nameIn) {
    const std::string name = nameIn;   // 复制：载入模板会重建画布，原引用可能悬垂 ✗
    if (!m_ui) return false;
    if (m_previewMode) return false;   // 调用方先退出预览（EditComponentByName/Selected ✗）
    if (IsEditingComponent()) { setStatusHint(u8"已在组件编辑中：请先返回画布"); return false; }
    if (!m_components.contains(name)) return false;
    nlohmann::json tmpl = m_components[name].value("template", nlohmann::json::object());
    if (!tmpl.is_object()) { setStatusHint(u8"组件模板无效：" + name); return false; }
    m_compEditSaved = serializeLayoutJson().dump();
    nlohmann::json lay = nlohmann::json::parse(m_compEditSaved, nullptr, false);
    if (lay.is_discarded() || !lay.is_object()) return false;
    lay["controls"] = nlohmann::json::array({ tmpl });
    m_editingComponent = name;
    {
        UndoSuspendGuard g(m_undoSuspended);
        if (!buildFromLayoutJson(lay, false)) {
            m_editingComponent.clear();
            setStatusHint(u8"组件编辑加载失败");
            return false;
        }
    }
    resetUndo();
    selectItem("");
    setCompBarVisible(true, name);
    setStatusHint(u8"组件编辑：" + name + u8"（编辑模板控件；点击\"返回画布\"应用 ✓）");
    return true;
}

void CanvasPane::ExitComponentEdit(bool apply) {
    if (!IsEditingComponent()) return;
    const std::string name = m_editingComponent;
    nlohmann::json saved = nlohmann::json::parse(m_compEditSaved, nullptr, false);
    if (apply) {
        nlohmann::json lay = serializeLayoutJson();
        const size_t nroot = lay.contains("controls") && lay["controls"].is_array()
                                 ? lay["controls"].size() : 0;
        if (nroot != 1) {
            const std::string msg = u8"组件模板只能有一个根控件（当前 " +
                                    std::to_string(nroot) + u8" 个）\n请删除多余的根级控件后再返回。";
            setStatusHint(msg);
            ShowMessageDialog(msg);
            return;
        }
        m_components[name]["template"] = lay["controls"][0];
        if (saved.is_object()) saved["components"] = m_components;
    } else if (saved.is_object()) {
        m_components = saved.value("components", nlohmann::json::object());
    }
    m_editingComponent.clear();
    if (saved.is_object()) {
        UndoSuspendGuard g(m_undoSuspended);
        buildFromLayoutJson(saved, true);
    }
    resetUndo();
    selectItem("");
    setCompBarVisible(false, std::string());
    syncToolboxComponents();
    setStatusHint(apply ? (u8"已应用组件模板：" + name) : (u8"已取消组件编辑：" + name));
}

// C4：颜色槽表达式（组件编辑 fx）——引擎 P0-110 交付前绑定 {{prop}} 的入口 ✗
void CanvasPane::ShowColorExprDialog(const std::string& id, const std::string& prop,
                                     const std::string& grp, const std::string& state) {
    if (!m_ui || id.empty()) return;
    m_exprTarget = id;
    m_exprProp = prop;
    m_exprGrp = grp;
    m_exprState = state;
    if (m_exprLabel.IsValid())
        m_exprLabel.SetString(PropertyNames::kCaption,
                              u8"颜色表达式（如 {{bgColor}}；留空恢复取色）");
    if (!m_exprDlg.IsValid()) {
        m_exprDlg = m_ui->CreateDialog(u8"确定", u8"取消", 0, 0, 440, 152);
        if (!m_exprDlg.IsValid()) return;
        m_exprLabel = m_ui->CreateLabel(u8"颜色表达式（如 {{bgColor}}；留空恢复取色）",
                                        15.0f, 20, 26, 400, 24);
        if (m_exprLabel.IsValid()) {
            m_exprLabel.SetBool(PropertyNames::kVisible, 1);
            m_exprDlg.AddChild(m_exprLabel);
        }
        m_exprEdit = m_ui->CreateEditBox(20, 62, 400, 28);
        if (m_exprEdit.IsValid()) m_exprDlg.AddChild(m_exprEdit);
        m_exprDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            if (e.GetCloseResult() != 1) return;
            ControlModel* mm = findModel(m_exprTarget);
            if (!mm || !m_exprEdit.IsValid()) return;
            const std::string v = m_exprEdit.GetString(PropertyNames::kTextContent);
            if (m_exprGrp.empty()) {
                // P109：普通属性表达式（font-size/visible 等）——字符串占位原样存模型
                if (v.empty()) mm->props.extended.erase(m_exprProp);
                else mm->props.extended[m_exprProp] = v;
            } else if (v.empty()) {
                mm->props.extended["colors"][m_exprGrp].erase(m_exprState);
            } else {
                mm->props.extended["colors"][m_exprGrp][m_exprState] = v;
            }
            commitUndo("c:expr");
            rebuildDynamicRows();
            setStatusHint(v.empty() ? u8"已恢复默认值"
                                    : (u8"属性表达式：" + v + u8"（组件实例/预览替换）"));
        });
    }
    std::string cur;
    if (ControlModel* mm = findModel(id); mm && mm->props.extended.contains("colors")) {
        const auto& cs = mm->props.extended["colors"];
        if (cs.contains(grp) && cs[grp].is_object() && cs[grp].contains(state) &&
            cs[grp][state].is_string())
            cur = cs[grp][state].get<std::string>();
    }
    m_exprEdit.SetString(PropertyNames::kTextContent, cur);
    m_exprEdit.SetString(PropertyNames::kPlaceholder, "{{bgColor}}");
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    m_exprDlg.SetRect(std::floor((rr.w - 440.0f) * 0.5f), std::floor((rr.h - 152.0f) * 0.5f),
                      440.0f, 152.0f);
    m_exprDlg.SetBool(PropertyNames::kVisible, 1);
    setStatusHint(u8"颜色表达式：" + (cur.empty() ? std::string("（空）") : cur));
}

// P109：普通属性表达式（数值/布尔占位）——组件模板中使用，模型保留字符串
void CanvasPane::ShowPropExprDialog(const std::string& id, const std::string& key,
                                    const std::string& title) {
    if (!m_ui || id.empty() || key.empty()) return;
    if (!m_exprDlg.IsValid()) {
        // 触发懒建（复用颜色表达式对话框的创建路径）
        ShowColorExprDialog(id, key, std::string(), std::string());
        if (!m_exprDlg.IsValid()) return;
    }
    m_exprTarget = id;
    m_exprProp = key;
    m_exprGrp.clear();
    m_exprState.clear();
    if (m_exprLabel.IsValid())
        m_exprLabel.SetString(PropertyNames::kCaption,
                              title + u8"表达式（如 {{fontSize}}；留空恢复数值）");
    std::string cur;
    if (ControlModel* mm = findModel(id); mm && mm->props.extended.contains(key) &&
        mm->props.extended[key].is_string())
        cur = mm->props.extended[key].get<std::string>();
    m_exprEdit.SetString(PropertyNames::kTextContent, cur);
    m_exprEdit.SetString(PropertyNames::kPlaceholder, "{{fontSize}}");
    Control root = m_ui->Root();
    const UIRect rr = root.IsValid() ? root.GetRect() : UIRect{ 0, 0, 1280, 800 };
    m_exprDlg.SetRect(std::floor((rr.w - 440.0f) * 0.5f),
                      std::floor((rr.h - 152.0f) * 0.5f), 440.0f, 152.0f);
    m_exprDlg.SetBool(PropertyNames::kVisible, 1);
    setStatusHint(u8"属性表达式：" + (cur.empty() ? std::string("（空）") : cur));
}

void CanvasPane::ShowComponentPropsDialog() {
    if (!IsEditingComponent()) {
        setStatusHint(u8"请先进入组件编辑（双击实例或 编辑 → 编辑组件…）");
        return;
    }
    const nlohmann::json props = m_components[m_editingComponent].value("props", nlohmann::json::object());
    const std::string body = (props.is_object() && props.empty())
        ? std::string("{\n  \"label\": {\n    \"type\": \"string\",\n    \"default\": \"文本\"\n  }\n}")
        : props.dump(2);
    m_compPropsEditor.Open(m_ui, false, std::string(), body,
                           [this](const std::string&, const std::string& body) {
        return applyComponentPropsText(body);
    });
    setStatusHint(u8"组件属性声明（JSON）：" + m_editingComponent);
}

bool CanvasPane::applyComponentPropsText(const std::string& text) {
    if (!IsEditingComponent()) return false;
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        setStatusHint(u8"组件属性：需为 JSON 对象（如 { \"label\": { \"type\": \"string\" } }）");
        return false;   // 编辑器窗口内红字提示，不弹模态（防连带关闭 ✗）
    }
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (!it.value().is_object() || !it.value().contains("type") ||
            !it.value()["type"].is_string()) {
            setStatusHint(u8"组件属性“" + it.key() + u8"”缺 type（string/number/bool）");
            return false;
        }
        const std::string t = it.value()["type"].get<std::string>();
        if (t != "string" && t != "number" && t != "bool") {
            setStatusHint(u8"组件属性“" + it.key() + u8"”type 非法（string/number/bool）");
            return false;
        }
    }
    m_components[m_editingComponent]["props"] = j;
    setStatusHint(u8"已更新组件属性声明：" + m_editingComponent);
    return true;
}

void CanvasPane::ShowCreateComponentDialog() {
    if (!m_ui || m_previewMode) return;
    if (IsEditingComponent()) {
        setStatusHint(u8"组件编辑中：请先返回画布");
        return;
    }
    if (m_selIds.size() != 1) {
        setStatusHint(u8"请选中一个控件作为组件模板根");
        return;
    }
    m_compSrcId = m_selectedId;   // 以打开对话框时的选择为源（弹窗内点击不得改源 ✗）
    if (!m_compDlg.IsValid()) {
        m_compDlg = m_ui->CreateDialog(u8"创建", u8"取消", 0, 0, 460, 170);
        if (!m_compDlg.IsValid()) return;
        auto lb = m_ui->CreateLabel(u8"组件名", 16.0f, 20, 30, 90, 26);
        m_compDlgName = m_ui->CreateEditBox(120, 30, 320, 26);
        if (!m_compDlgName.IsValid()) return;
        m_compDlg.AddChild(lb);
        m_compDlg.AddChild(m_compDlgName);
        m_compDlg.SetCallback(PropertyNames::kEventClose, [this](const Event& e) {
            if (e.GetCloseResult() != 1) return;
            std::string n = m_compDlgName.IsValid()
                ? m_compDlgName.GetString(PropertyNames::kTextContent) : std::string();
            while (!n.empty() && std::isspace((unsigned char)n.front())) n.erase(n.begin());
            while (!n.empty() && std::isspace((unsigned char)n.back())) n.pop_back();
            if (n.empty() || n.find_first_of(" \t\r\n\"/\\") != std::string::npos) {
                setStatusHint(u8"组件名不合法（不能含空白/引号/斜杠）");
                return;
            }
            if (m_components.contains(n)) {
                setStatusHint(u8"组件名已存在：" + n);
                return;
            }
            // 延迟到 TickInput：对话框关闭回调内销毁/重建控件会打断引擎事件分发（选择/预览异常 ✗）
            m_pendingComponentName = n;
        });
    }
    if (m_compDlgName.IsValid()) m_compDlgName.SetString(PropertyNames::kTextContent, "");
    m_compDlg.SetBool(PropertyNames::kVisible, 1);
}

void CanvasPane::TickInput() {
    // 组件创建延迟消费（对话框回调内不销毁控件 ✗）
    if (!m_pendingComponentDelete.empty()) {
        const std::string n = m_pendingComponentDelete;
        m_pendingComponentDelete.clear();
        applyComponentDelete(n);
    }
    if (!m_pendingComponentName.empty()) {
        const std::string n = m_pendingComponentName;
        const std::string src = m_compSrcId;
        m_pendingComponentName.clear();
        m_compSrcId.clear();
        if (createComponentFromSelection(n, src)) setStatusHint(u8"已创建组件：" + n);
        else setStatusHint(u8"创建组件失败");
    }
    // P0-105：延迟应用控件树重排（避免在引擎拖拽分发泵内重入改树 ✗）
    if (m_treeReorderPending && !m_treeSync) {
        m_treeReorderPending = false;
        applyTreeReorder(m_treeReorderSrc, m_treeReorderHintKind, m_treeReorderHintTarget);
    }
    tickInput();
}

}  // namespace Designer
