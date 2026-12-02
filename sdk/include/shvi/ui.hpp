// ScriptHook VI - header-only mod-menu toolkit (C++17). Game-independent.
//
//   Menu      pages of items (button, toggle, int/float slider, choice, submenu),
//             cursor with wrap-around, a scrolling window, open/close/back.
//   Layout    Menu::Layout(style) -> DrawList: rectangles and text in normalised
//             screen space (0..1, origin top-left). Pure, so it is unit-tested.
//   Backend   draws a DrawList. GTA VI: shvi::vi::EngineBackend (vi_ui.hpp)
//             calls three engine functions by name; menus don't change when
//             the drawing route behind those names does.
//   Input     InputQueue: pass InputQueue::OnKey to api->keyboard_register. Keys
//             arrive on the window thread; drain them with Pop() in your script.
//
// Typical script loop:
//   for (;;) {
//       for (ui::Action a; (a = input.Pop()) != ui::Action::None;) menu.Handle(a);
//       ui::Submit(backend, menu.Layout(style));
//       shvi::wait(0);
//   }
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace shvi::ui {

struct Color {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;
    friend bool operator==(const Color& x, const Color& y) {
        return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
    }
    friend bool operator!=(const Color& x, const Color& y) { return !(x == y); }
};

enum class Align { Left, Center, Right };

// x/y: top-left for rectangles; for text, the anchor (left edge, centre or
// right edge, per align) and the top of the line.
struct DrawCmd {
    enum Kind { Rect, Text } kind = Rect;
    float x = 0, y = 0, w = 0, h = 0;
    Color color{};
    std::string text;
    float scale = 0.35f;
    int font = 0;
    Align align = Align::Left;
    // Rect extras, drawn by backends that can (the GTA VI overlay); others draw a plain rect in `color`.
    // `gradient` fades from `color` (left, or top when `vertical`) to `color2`; `radius` rounds the
    // corners and `thickness` > 0 draws only the outline (both in screen heights); `skew` shifts the top
    // edge right by that many screen widths (a slanted tab).
    Color color2{};
    bool gradient = false, vertical = false;
    float radius = 0, thickness = 0, skew = 0;
    bool Plain() const { return !gradient && radius <= 0 && thickness <= 0 && skew == 0; }
};
using DrawList = std::vector<DrawCmd>;

class Backend {
public:
    virtual ~Backend() = default;
    virtual void Draw(const DrawCmd& cmd) = 0;
};

inline void Submit(Backend& b, const DrawList& list) {
    for (const auto& c : list) b.Draw(c);
}

// Faces the GTA VI overlay draws with (UI_DRAW_TEXT's font argument): Segoe UI, Segoe UI Bold,
// Bahnschrift, Arial Narrow Bold. Any other value draws with the regular face.
namespace font {
inline constexpr int Regular = 0, Bold = 1, Display = 2, Condensed = 3;
}

// Text width without a renderer: advance widths of printable ASCII for the three faces, in thousandths of
// the face's line height (the unit the overlay sizes text by). Other bytes count as an average glyph.
namespace detail {
inline constexpr std::uint16_t kAdvance[4][95] = {
    {206,214,295,444,405,615,602,173,227,227,314,514,163,301,163,293,405,405,405,405,405,405,405,405,405,405,163,163,514,514,514,337,718,485,431,465,527,380,367,516,534,200,268,436,354,675,562,567,421,567,450,399,394,517,467,702,443,416,429,227,285,227,514,312,202,383,442,347,443,393,235,443,425,182,182,374,182,648,425,441,442,443,261,319,255,425,360,543,345,364,340,227,180,227,514},
    {207,246,371,445,432,652,639,220,278,278,342,532,204,304,204,333,432,432,432,432,432,432,432,432,432,432,204,204,532,532,532,329,717,529,482,469,554,400,391,535,576,238,335,488,384,720,594,570,462,570,491,421,441,544,501,756,493,456,456,278,328,278,532,312,236,405,466,361,465,407,288,465,453,214,214,420,214,689,455,460,466,465,299,331,293,455,407,599,415,405,360,278,245,278,532},
    {269,271,378,624,577,687,652,178,339,339,430,528,227,479,227,378,552,333,517,529,569,544,513,503,562,513,227,227,424,459,429,432,890,647,646,619,656,598,559,646,679,275,505,642,573,779,700,646,623,657,652,616,481,655,587,847,567,503,544,294,378,294,503,436,294,532,544,498,539,536,317,539,559,251,268,529,290,856,559,545,544,539,427,519,326,556,500,773,517,483,495,360,275,360,514},
    {199,238,339,397,397,635,516,170,238,238,278,417,199,238,199,199,397,397,397,397,397,397,397,397,397,397,238,238,417,417,417,437,697,516,516,516,516,477,437,556,516,199,397,516,437,595,516,556,477,556,516,477,437,516,477,674,477,477,437,238,199,238,417,397,238,397,437,397,437,397,238,437,437,199,199,397,199,635,437,437,437,437,278,397,238,437,397,556,397,397,357,278,200,278,417},
};
}  // namespace detail

struct Style {
    float x = 0.715f, y = 0.085f, width = 0.255f;
    float headerHeight = 0.068f, subHeight = 0.030f, itemHeight = 0.033f, footerHeight = 0.032f;
    float accentHeight = 0.004f;  // the stripe under the header
    float padX = 0.009f;
    int maxVisible = 12;
    int font = font::Regular, boldFont = font::Bold, titleFont = font::Display;
    float titleScale = 0.62f, subScale = 0.25f, itemScale = 0.31f, tagScale = 0.20f, hintScale = 0.24f;
    // How the backend sizes text and the screen's shape, for fitting labels: a line of `scale` is
    // scale * textHeight of the screen height tall (the overlay's kTextScale), and `aspect` is width / height.
    float textHeight = 0.06f, aspect = 16.0f / 9.0f;
    std::string rootCaption = "MAIN MENU";  // the sub-header on the root page (deeper pages show the path)
    Color accent{236, 72, 153, 255};
    Color header{14, 14, 20, 240}, sub{0, 0, 0, 225}, background{8, 8, 12, 200}, highlight{236, 72, 153, 235};
    Color section{0, 0, 0, 215}, footer{0, 0, 0, 230}, scrollTrack{255, 255, 255, 28};
    Color text{240, 240, 245, 255}, textDim{125, 125, 135, 255}, textSelected{255, 255, 255, 255}, title{255, 255, 255, 255};
    Color subText{190, 190, 200, 255}, sectionText{236, 72, 153, 255}, hint{165, 165, 175, 255};
    Color switchOn{52, 211, 153, 255}, switchOff{70, 70, 82, 255}, knob{245, 245, 245, 255};

    // Banner look (BannerStyle below). With bannerName set the header shows that name centred on a
    // vertical gradient from `header` to `bannerBottom`, with `bannerTag` under it and an accent edge on
    // the left; the sub-header then names the page in capitals and the footer carries
    // "name  -  k / n", the selected item's hint going to a box under the menu.
    std::string bannerName, bannerTag;
    Color bannerBottom{14, 14, 20, 240};
    float bannerEdge = 0.0f;                    // width of the accent edge on the banner's left
    float selectedEdge = 0.0022f;               // width of the edge on the selected row's left
    Color selectedEdgeColor{255, 255, 255, 255};
    Color counterText{190, 190, 200, 255};      // "k / n" in the sub-header
    float separatorHeight = 0.0f;               // a thin line above and below the rows
    Color separator{42, 42, 42, 255};
    bool toggleText = false;                    // ON / OFF in words instead of a switch
    Color toggleOnSelected{19, 128, 58, 255}, toggleOffSelected{102, 102, 102, 255};
    bool dimValues = false;                     // values of unselected rows in textDim

    // Vi look (ViStyle below): GTA VI's settings screen. x / width are the rows' left edge and width,
    // y the top of the page title, headerHeight from there to the first row.
    enum class Look { Classic, Vi } look = Look::Classic;
    float panelWidth = 0.53f, panelFade = 0.06f;           // the full-height panel behind the menu
    Color panel{112, 66, 118, 238}, panel2{70, 40, 80, 238};  // its top and bottom colours
    float tabY = 0.07f, tabHeight = 0.0315f, tabPad = 0.0083f, tabGap = 0.002f, tabSkew = 0.0026f, tabScale = 0.52f;
    Color tabFill{255, 255, 255, 22}, tabEdge{255, 255, 255, 60}, tabSelected{255, 255, 255, 255};
    float sectionScale = 0.62f;
    Color highlight2{255, 255, 255, 50}, highlightEdge{255, 255, 255, 110};
    float valueInset = 0.0167f;                             // from the rows' right edge to the values'
    float switchW = 0.0318f, switchH = 0.0278f, switchGap = 0.015f;
    float sliderW = 0.094f, sliderH = 0.0139f, numberW = 0.043f;
    float arrowGap = 0.019f, countGap = 0.045f;
    float scrollGap = 0.0046f, scrollWidth = 0.0031f;
    float counterGap = 0.045f, counterScale = 0.55f;
};

// GTA VI's own settings screen (Pause > Settings), measured on a 3840x2160 capture: a full-height purple
// panel, the page name in narrow capitals, the sibling pages as slanted tabs, rows split by thin lines,
// the selected row white fading to the right, pink switches and sliders, "k / n" under the list.
inline Style ViStyle() {
    Style s;
    s.look = Style::Look::Vi;
    s.x = 64.0f / 3840.0f;
    s.y = 46.0f / 2160.0f;
    s.width = 1848.0f / 3840.0f;
    s.headerHeight = 385.0f / 2160.0f - s.y;
    s.itemHeight = 135.0f / 2160.0f;
    s.padX = 33.0f / 3840.0f;
    s.maxVisible = 9;
    s.titleFont = font::Condensed;
    s.titleScale = 0.75f;
    s.itemScale = 0.52f;
    s.tagScale = 0.36f;
    s.hintScale = 0.40f;
    s.separatorHeight = 2.0f / 2160.0f;
    s.separator = {255, 255, 255, 26};
    s.accent = {242, 122, 168, 255};
    s.toggleOnSelected = {196, 80, 128, 255};  // slider handle
    s.highlight = {248, 248, 248, 255};
    s.text = {240, 232, 242, 255};
    s.textDim = {170, 155, 175, 255};
    s.textSelected = {30, 24, 34, 255};
    s.title = {245, 245, 245, 255};
    s.sectionText = {190, 178, 196, 255};
    s.hint = {220, 205, 225, 255};
    s.knob = {250, 250, 250, 255};
    return s;
}

// The Z-ROX mod menu's look (GPL-3.0-or-later, crates/zrox/menu/Menu.hx): its 1920x1080 sizes at its
// 1.5 scale, as screen fractions, and its colours. `name` goes on the banner; `accent` replaces Z-ROX's
// green and `accentDark` is the ON of a selected (light) row.
inline Style BannerStyle(std::string name, Color accent = {47, 212, 107, 255}, Color accentDark = {19, 128, 58, 255}) {
    Style s;
    s.x = 72.0f / 1920.0f;
    s.y = 72.0f / 1080.0f;
    s.width = 690.0f / 1920.0f;
    s.headerHeight = 144.0f / 1080.0f;
    s.accentHeight = 6.0f / 1080.0f;
    s.subHeight = 54.0f / 1080.0f;
    s.itemHeight = 54.0f / 1080.0f;
    s.footerHeight = 39.0f / 1080.0f;
    s.padX = 21.0f / 1920.0f;
    s.maxVisible = 10;
    s.titleFont = font::Bold;
    s.titleScale = 0.95f;
    s.subScale = 0.34f;
    s.itemScale = 0.40f;
    s.tagScale = 0.25f;
    s.hintScale = 0.34f;
    s.rootCaption = "MAIN MENU";
    s.bannerName = std::move(name);
    s.bannerTag = "MOD MENU";
    s.bannerEdge = 6.0f / 1920.0f;
    s.selectedEdge = 6.0f / 1920.0f;
    s.accent = accent;
    s.toggleOnSelected = accentDark;
    s.header = {22, 22, 22, 255};
    s.bannerBottom = {5, 5, 5, 255};
    s.sub = {0, 0, 0, 242};
    s.background = {0, 0, 0, 209};
    s.highlight = {242, 242, 242, 255};
    s.section = {0, 0, 0, 242};
    s.footer = {0, 0, 0, 242};
    s.text = {242, 242, 242, 255};
    s.textDim = {154, 154, 154, 255};
    s.textSelected = {12, 12, 12, 255};
    s.title = {242, 242, 242, 255};
    s.subText = accent;
    s.counterText = {154, 154, 154, 255};
    s.sectionText = accent;
    s.hint = {242, 242, 242, 255};
    s.selectedEdgeColor = accent;
    s.separatorHeight = 1.5f / 1080.0f;
    s.toggleText = true;
    s.switchOn = accent;
    s.switchOff = {154, 154, 154, 255};
    s.dimValues = true;
    return s;
}

// `s` drawn `k` times as large (0.5 to 2; FRO Trainer's Settings > Menu size). Every size, gap and text
// scale grows by `k` from the menu's top corner: the left one, or the right one for a menu on the right
// half (the classic look), so the menu stays where it was. Larger, it shows fewer rows to stay on screen.
inline Style Scaled(Style s, float k) {
    if (!(k > 0.0f)) k = 1.0f;  // NaN, zero or negative
    k = std::clamp(k, 0.5f, 2.0f);
    if (k > 1.0f) {
        // The rows that still fit above 98% of the screen's height. Besides the rows the menu has its
        // header, then the Vi look one line of "k / n" and hint, the others a stripe, a sub-header, a
        // footer and about two rows' height for the hint box under the list.
        const float fixed = s.look == Style::Look::Vi
                                ? s.headerHeight + s.itemHeight
                                : s.headerHeight + s.accentHeight + s.subHeight + s.footerHeight + 2.0f * s.itemHeight;
        const float room = (0.98f - s.y) / k - fixed;
        const int fit = s.itemHeight > 0.0f ? static_cast<int>(room / s.itemHeight) : s.maxVisible;
        s.maxVisible = std::clamp(fit, 3, std::max(3, s.maxVisible));
    }
    const float x0 = s.x, right = s.x + s.width;
    const bool rightSide = s.x + s.width * 0.5f > 0.5f;
    for (float* v : {&s.width, &s.headerHeight, &s.subHeight, &s.itemHeight, &s.footerHeight, &s.accentHeight, &s.padX,
                     &s.titleScale, &s.subScale, &s.itemScale, &s.tagScale, &s.hintScale, &s.bannerEdge, &s.selectedEdge,
                     &s.separatorHeight, &s.panelFade, &s.tabHeight, &s.tabPad, &s.tabGap, &s.tabSkew, &s.tabScale,
                     &s.sectionScale, &s.valueInset, &s.switchW, &s.switchH, &s.switchGap, &s.sliderW, &s.sliderH, &s.numberW,
                     &s.arrowGap, &s.countGap, &s.scrollGap, &s.scrollWidth, &s.counterGap, &s.counterScale})
        *v *= k;
    if (rightSide) s.x = right - s.width;
    s.tabY = s.y + (s.tabY - s.y) * k;                   // the tabs keep their place under the title
    s.panelWidth = x0 + (s.panelWidth - x0) * k;         // the Vi panel still covers the rows
    return s;
}

// Width of `s` at `scale` in face `font`, in screen widths (0..1).
inline float TextWidth(const std::string& s, float scale, int face, const Style& st) {
    const auto& adv = detail::kAdvance[face >= 0 && face <= 3 ? face : 0];
    std::uint32_t sum = 0;
    for (unsigned char ch : s) {
        if (ch >= 32 && ch <= 126) sum += adv[ch - 32];
        else if (ch >= 0xC0 || ch < 0x80) sum += 450;  // a UTF-8 lead byte or control: about one glyph
    }
    return static_cast<float>(sum) / 1000.0f * scale * st.textHeight / st.aspect;
}
// `s` cut to fit `maxW` (screen widths), ending in "..." when cut. Cuts on UTF-8 boundaries.
inline std::string FitText(const std::string& s, float maxW, float scale, int face, const Style& st) {
    if (maxW <= 0.0f) return {};
    if (TextWidth(s, scale, face, st) <= maxW) return s;
    const float dots = TextWidth("...", scale, face, st);
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        std::size_t len = 1;
        unsigned char ch = static_cast<unsigned char>(s[i]);
        if (ch >= 0xF0) len = 4;
        else if (ch >= 0xE0) len = 3;
        else if (ch >= 0xC0) len = 2;
        std::string next = out + s.substr(i, len);
        if (TextWidth(next, scale, face, st) + dots > maxW) break;
        out = std::move(next);
        i += len;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out + "...";
}

enum class Action { None, Open, Up, Down, Left, Right, Select, Back };

class Page;

struct Item {
    enum Kind { Button, Toggle, Int, Float, Choice, Submenu, Section } kind = Button;
    std::string label;
    std::function<void()> onSelect;  // Button; called after a value change for the others
    bool* flag = nullptr;
    int* ival = nullptr;
    int imin = 0, imax = 0, istep = 1;
    float* fval = nullptr;
    float fmin = 0, fmax = 0, fstep = 0.1f;
    int precision = 2;
    std::vector<std::string> options;
    Page* page = nullptr;
    // Presentation, set with Page::Tag / Hint / Dim right after adding the item.
    std::string tag;          // a short badge drawn before the value ("EXP", "12/40")
    Color tagColor{90, 90, 100, 230};
    std::string hint;         // shown in the footer while the item is selected
    std::string detail;       // a button's text on the right (a vehicle's make)
    bool dim = false;         // drawn greyed out (still selectable)
    std::function<void(int)> onSide;       // a button's Left (-1) / Right (+1), e.g. mark as favourite
    std::function<std::string()> tagFn;    // a badge worked out when drawn (overrides `tag`); empty = none
    bool tagIcon = false;                  // the badge is a symbol (a heart) in the accent colour, without a pill
    std::string Badge() const { return tagFn ? tagFn() : tag; }
    bool Selectable() const { return kind != Section; }
};

class Page {
public:
    explicit Page(std::string title) : title_(std::move(title)) {}
    const std::string& Title() const { return title_; }
    const std::vector<Item>& Items() const { return items_; }

    // A heading row between items: drawn, never selected.
    Page& Section(std::string title) {
        Item i;
        i.kind = Item::Section;
        i.label = std::move(title);
        items_.push_back(std::move(i));
        return *this;
    }
    // Presentation of the item added last.
    Page& Tag(std::string text, Color c) {
        if (!items_.empty()) { items_.back().tag = std::move(text); items_.back().tagColor = c; }
        return *this;
    }
    Page& Hint(std::string text) {
        if (!items_.empty()) items_.back().hint = std::move(text);
        return *this;
    }
    Page& Dim(bool d = true) {
        if (!items_.empty()) items_.back().dim = d;
        return *this;
    }
    Page& Detail(std::string text) {
        if (!items_.empty()) items_.back().detail = std::move(text);
        return *this;
    }
    Page& OnSide(std::function<void(int)> fn) {
        if (!items_.empty()) items_.back().onSide = std::move(fn);
        return *this;
    }
    Page& TagFn(std::function<std::string()> fn, bool icon = false) {
        if (!items_.empty()) {
            items_.back().tagFn = std::move(fn);
            items_.back().tagIcon = icon;
        }
        return *this;
    }
    // Empties the page so its owner can fill it again (the search text is kept: call Refilter after).
    // Never from a callback of one of its own items: that item is destroyed here.
    void Clear() {
        items_.clear();
        all_.clear();
        filtered_ = false;
    }
    void Refilter() {
        if (searchable_ && !filter_.empty()) SetFilter(filter_);
    }

    // A page the user narrows by typing (Menu::Type): it then shows the rows whose label or detail
    // holds every typed word (case ignored), each under its section heading.
    Page& Searchable(bool on = true) {
        searchable_ = on;
        return *this;
    }
    bool IsSearchable() const { return searchable_; }
    const std::string& Filter() const { return filter_; }
    void SetFilter(std::string f) {
        if (!searchable_) return;
        if (!filtered_) {
            all_ = items_;
            filtered_ = true;
        }
        filter_ = std::move(f);
        items_.clear();
        const Item* section = nullptr;
        for (const Item& it : all_) {
            if (it.kind == Item::Section) {
                section = &it;
                continue;
            }
            if (!Matches(it, filter_)) continue;
            if (section) {
                items_.push_back(*section);
                section = nullptr;
            }
            items_.push_back(it);
        }
    }

    Page& Button(std::string label, std::function<void()> fn) {
        Item i;
        i.kind = Item::Button;
        i.label = std::move(label);
        i.onSelect = std::move(fn);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Toggle(std::string label, bool* v, std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Toggle;
        i.label = std::move(label);
        i.flag = v;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Int(std::string label, int* v, int mn, int mx, int step = 1, std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Int;
        i.label = std::move(label);
        i.ival = v;
        i.imin = mn;
        i.imax = mx;
        i.istep = step;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Float(std::string label, float* v, float mn, float mx, float step = 0.1f, int precision = 2,
                std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Float;
        i.label = std::move(label);
        i.fval = v;
        i.fmin = mn;
        i.fmax = mx;
        i.fstep = step;
        i.precision = precision;
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Choice(std::string label, int* index, std::vector<std::string> options,
                 std::function<void()> changed = nullptr) {
        Item i;
        i.kind = Item::Choice;
        i.label = std::move(label);
        i.ival = index;
        i.options = std::move(options);
        i.onSelect = std::move(changed);
        items_.push_back(std::move(i));
        return *this;
    }
    Page& Submenu(std::string label, Page& target) {
        Item i;
        i.kind = Item::Submenu;
        i.label = std::move(label);
        i.page = &target;
        items_.push_back(std::move(i));
        return *this;
    }

private:
    static std::string Lower(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return s;
    }
    static bool Matches(const Item& it, const std::string& filter) {
        const std::string hay = Lower(it.label + " " + it.detail);
        std::size_t i = 0;
        const std::string f = Lower(filter);
        while (i < f.size()) {
            while (i < f.size() && f[i] == ' ') ++i;
            std::size_t j = f.find(' ', i);
            if (j == std::string::npos) j = f.size();
            if (j > i && hay.find(f.substr(i, j - i)) == std::string::npos) return false;
            i = j;
        }
        return true;
    }
    std::string title_;
    std::vector<Item> items_;
    bool searchable_ = false, filtered_ = false;
    std::string filter_;
    std::vector<Item> all_;  // every row of a searchable page, once a filter was set
};

// The value an item shows on the right. Toggles show ON/OFF (drawn as a switch by Layout); sliders and
// choices get arrows when `selected`, since only then do Left/Right change them.
inline std::string ValueText(const Item& i, bool selected = false) {
    char buf[64];
    std::string v;
    switch (i.kind) {
    case Item::Toggle: return i.flag && *i.flag ? "ON" : "OFF";
    case Item::Int:
        std::snprintf(buf, sizeof(buf), "%d", i.ival ? *i.ival : 0);
        v = buf;
        break;
    case Item::Float:
        std::snprintf(buf, sizeof(buf), "%.*f", i.precision, i.fval ? static_cast<double>(*i.fval) : 0.0);
        v = buf;
        break;
    case Item::Choice:
        if (!i.ival || i.options.empty()) return "";
        v = i.options[static_cast<std::size_t>(std::clamp(*i.ival, 0, int(i.options.size()) - 1))];
        break;
    case Item::Submenu: return ">";
    case Item::Button: return i.detail;
    default: return "";
    }
    return selected ? "<  " + v + "  >" : v;
}

class Menu {
public:
    explicit Menu(std::string title) {
        pages_.push_back(std::make_unique<Page>(std::move(title)));
        stack_.push_back({pages_.front().get(), 0});
    }
    Page& Root() { return *pages_.front(); }
    Page& AddPage(std::string title) {
        pages_.push_back(std::make_unique<Page>(std::move(title)));
        return *pages_.back();
    }

    bool IsOpen() const { return open_; }
    void SetOpen(bool open) { open_ = open; }
    const Page& Current() const { return *stack_.back().page; }
    int Cursor() const { return stack_.back().cursor; }
    // First row shown. The window moves only as far as needed to keep the cursor in view (and the
    // section heading right above it, when there is one).
    int ScrollTop(const Style& st) const {
        const Frame& f = stack_.back();
        int n = static_cast<int>(f.page->Items().size());
        int vis = std::max(1, st.maxVisible);
        int top = std::clamp(f.top, 0, std::max(0, n - vis));
        int want = f.cursor;
        if (want > 0 && !f.page->Items()[static_cast<std::size_t>(want - 1)].Selectable()) --want;
        if (want < top) top = want;
        if (f.cursor >= top + vis) top = f.cursor - vis + 1;
        f.top = top;
        return top;
    }
    // "k / n" over selectable items: position of the cursor and how many there are.
    std::pair<int, int> Position() const {
        const auto& items = Current().Items();
        int k = 0, n = 0;
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            if (!items[static_cast<std::size_t>(i)].Selectable()) continue;
            ++n;
            if (i <= Cursor()) k = n;
        }
        return {n ? k : 0, n};
    }
    // Where the user is: the cursor on each page from the root down. RestorePath re-enters the same submenus
    // in a menu built the same way, so a plugin can rebuild its menu without losing the user's place.
    std::vector<int> Path() const {
        std::vector<int> p;
        for (const Frame& f : stack_) p.push_back(f.cursor);
        return p;
    }
    void RestorePath(const std::vector<int>& p) {
        stack_.resize(1);
        for (std::size_t i = 0; i < p.size(); ++i) {
            Frame& f = stack_.back();
            const auto& items = f.page->Items();
            if (items.empty()) break;
            f.cursor = Settle(*f.page, std::clamp(p[i], 0, static_cast<int>(items.size()) - 1), +1);
            const Item& it = items[static_cast<std::size_t>(f.cursor)];
            if (i + 1 < p.size() && it.kind == Item::Submenu && it.page) stack_.push_back({it.page, 0});
            else break;
        }
    }
    // Page titles from the root to the current page.
    std::string Breadcrumb(const char* sep = "  /  ") const {
        std::string s;
        for (const Frame& f : stack_) s += (s.empty() ? "" : sep) + f.page->Title();
        return s;
    }

    // A typed character (letter, digit, space) for a searchable page; ignored elsewhere.
    void Type(char c) {
        if (!open_) return;
        Frame& f = stack_.back();
        auto* p = const_cast<Page*>(f.page);  // pages are owned (non-const) by this menu
        if (!p->IsSearchable() || p->Filter().size() >= 30) return;
        if (c == ' ' && (p->Filter().empty() || p->Filter().back() == ' ')) return;
        p->SetFilter(p->Filter() + c);
        f.cursor = Settle(*p, 0, +1);
        f.top = 0;
    }
    // True while a searchable page is open: typed keys belong to the menu, not the game.
    bool Searching() const { return open_ && Current().IsSearchable(); }

    void Handle(Action a) {
        if (a == Action::Open) {
            open_ = !open_;
            return;
        }
        if (!open_ || a == Action::None) return;
        Frame& f = stack_.back();
        if (a == Action::Back && f.page->IsSearchable() && !f.page->Filter().empty()) {  // Backspace erases first
            auto* p = const_cast<Page*>(f.page);
            std::string s = p->Filter();
            s.pop_back();
            p->SetFilter(std::move(s));
            f.cursor = Settle(*p, 0, +1);
            f.top = 0;
            return;
        }
        const auto& items = f.page->Items();
        int n = static_cast<int>(items.size());
        if (a == Action::Back) {
            if (stack_.size() > 1) stack_.pop_back();
            else open_ = false;
            return;
        }
        if (n == 0) return;
        f.cursor = Settle(*f.page, std::clamp(f.cursor, 0, n - 1), +1);
        const Item& it = items[static_cast<std::size_t>(f.cursor)];
        switch (a) {
        case Action::Up: f.cursor = Settle(*f.page, (f.cursor + n - 1) % n, -1); break;
        case Action::Down: f.cursor = Settle(*f.page, (f.cursor + 1) % n, +1); break;
        case Action::Left: Adjust(it, -1); break;
        case Action::Right: Adjust(it, +1); break;
        case Action::Select: Activate(it); break;
        default: break;
        }
    }

    // Style::Look::Vi (ViStyle). Tabs are the root's submenus, shown once inside one of them.
    DrawList LayoutVi(const Style& st) const {
        DrawList out;
        if (!open_) return out;
        const Page& p = Current();
        const auto& items = p.Items();
        const int n = static_cast<int>(items.size());
        const int vis = std::max(1, st.maxVisible);
        const int top = ScrollTop(st);
        const int shown = std::max(0, std::min(vis, n - top));

        auto rect = [&](float x, float y, float w, float h, Color c) -> DrawCmd& {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = c;
            out.push_back(std::move(d));
            return out.back();
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };
        auto fade = [](Color c, float k) {
            c.a = static_cast<std::uint8_t>(static_cast<float>(c.a) * k + 0.5f);
            return c;
        };
        auto upper = [](std::string s) {
            for (char& c : s)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            return s;
        };
        auto width = [&](const std::string& s, float scale, int face) { return TextWidth(s, scale, face, st); };

        // the panel: a vertical gradient, then a soft right edge
        {
            DrawCmd& d = rect(0.0f, 0.0f, st.panelWidth, 1.0f, st.panel);
            d.gradient = true;
            d.vertical = true;
            d.color2 = st.panel2;
        }
        {
            Color m{static_cast<std::uint8_t>((st.panel.r + st.panel2.r) / 2), static_cast<std::uint8_t>((st.panel.g + st.panel2.g) / 2),
                    static_cast<std::uint8_t>((st.panel.b + st.panel2.b) / 2), static_cast<std::uint8_t>((st.panel.a + st.panel2.a) / 2)};
            DrawCmd& d = rect(st.panelWidth, 0.0f, st.panelFade, 1.0f, m);
            d.gradient = true;
            d.color2 = fade(m, 0.0f);
        }

        const float x0 = st.x, w = st.width, rowR = x0 + w, vr = rowR - st.valueInset;
        text(upper(p.Title()), x0, st.y, st.titleScale, st.titleFont, st.title, Align::Left);

        // tabs: the root's submenus, the current one white
        if (stack_.size() > 1) {
            const Page* cur = stack_[1].page;
            std::vector<std::pair<std::string, bool>> tabs;
            for (const Item& it : pages_.front()->Items())
                if (it.kind == Item::Submenu && it.page) tabs.push_back({upper(it.label), it.page == cur});
            std::vector<float> tw;
            int selTab = 0;
            for (std::size_t i = 0; i < tabs.size(); ++i) {
                tw.push_back(width(tabs[i].first, st.tabScale, font::Condensed) + 2 * st.tabPad);
                if (tabs[i].second) selTab = static_cast<int>(i);
            }
            const float right = rowR + st.scrollGap + st.scrollWidth;
            std::size_t first = 0;  // scroll the strip until the current tab fits
            auto endOf = [&](std::size_t from, std::size_t to) {
                float e = x0;
                for (std::size_t i = from; i <= to && i < tw.size(); ++i) e += tw[i] + st.tabGap;
                return e;
            };
            while (first < static_cast<std::size_t>(selTab) && endOf(first, static_cast<std::size_t>(selTab)) > right) ++first;
            float tx = x0;
            for (std::size_t i = first; i < tabs.size() && tx < right; ++i) {
                const bool sel = tabs[i].second, cut = tx + tw[i] > right;
                const float dw = cut ? right - tx : tw[i];
                {
                    DrawCmd& b = rect(tx, st.tabY, dw, st.tabHeight, sel ? st.tabSelected : st.tabFill);
                    b.skew = st.tabSkew;
                }
                if (!sel) {
                    DrawCmd& o = rect(tx, st.tabY, dw, st.tabHeight, st.tabEdge);
                    o.skew = st.tabSkew;
                    o.thickness = 0.0012f;
                }
                std::string label = cut ? FitText(tabs[i].first, dw - 2 * st.tabPad, st.tabScale, font::Condensed, st) : tabs[i].first;
                text(label, tx + st.tabPad + st.tabSkew * 0.5f, mid(st.tabY, st.tabHeight, st.tabScale), st.tabScale, font::Condensed,
                     sel ? st.textSelected : st.text, Align::Left);
                tx += tw[i] + st.tabGap;
            }
        }

        // the search field of a searchable page, between the tabs and the rows
        if (p.IsSearchable()) {
            const float bh = 0.040f, by = st.y + st.headerHeight - bh - 0.022f, bw = w * 0.55f;
            rect(x0, by, bw, bh, Color{0, 0, 0, 45}).radius = bh * 0.25f;
            {
                DrawCmd& o = rect(x0, by, bw, bh, Color{255, 255, 255, 90});
                o.radius = bh * 0.25f;
                o.thickness = 0.0011f;
            }
            const float ss = st.itemScale * 0.85f;
            text("SEARCH", x0 + st.padX, mid(by, bh, ss), ss, font::Condensed, st.textDim, Align::Left);
            const float tx = x0 + st.padX * 2.0f + width("SEARCH", ss, font::Condensed);
            if (p.Filter().empty())
                text("Type a name or a make", tx, mid(by, bh, ss), ss, st.font, st.textDim, Align::Left);
            else
                text(FitText(p.Filter() + "_", x0 + bw - st.padX - tx, ss, st.font, st), tx, mid(by, bh, ss), ss, st.font, st.text,
                     Align::Left);
        }

        // rows
        const float listTop = st.y + st.headerHeight, pitch = st.itemHeight;
        if (n == 0 && p.IsSearchable())
            text("No match", x0 + st.padX, mid(listTop, pitch, st.itemScale), st.itemScale, st.font, st.textDim, Align::Left);
        const float lineW = w * 0.94f;
        if (shown > 0) rect(x0, listTop - st.separatorHeight, lineW, st.separatorHeight, st.separator);
        for (int row = 0; row < shown; ++row) {
            const int idx = top + row;
            const Item& it = items[static_cast<std::size_t>(idx)];
            const float ry = listTop + static_cast<float>(row) * pitch;
            // rows at a scrolled edge fade, as the game's list does
            float k = 1.0f;
            if ((row == 0 && top > 0) || (row == shown - 1 && top + shown < n)) k = 0.55f;
            if (it.kind == Item::Section) {
                text(upper(it.label), x0, mid(ry, pitch, st.sectionScale) + pitch * 0.12f, st.sectionScale, font::Condensed,
                     fade(st.sectionText, k), Align::Left);
                continue;
            }
            const bool sel = idx == Cursor();
            if (sel) k = 1.0f;  // the selected row never fades
            if (sel) {
                rect(x0, ry, w * 0.5f, pitch, st.highlight);
                {
                    DrawCmd& g = rect(x0 + w * 0.5f, ry, w * 0.5f, pitch, st.highlight);
                    g.gradient = true;
                    g.color2 = st.highlight2;
                }
                {
                    DrawCmd& e = rect(x0, ry, w, pitch, st.highlightEdge);
                    e.thickness = 0.0009f;
                }
            } else {
                rect(x0, ry + pitch - st.separatorHeight, lineW, st.separatorHeight, fade(st.separator, k));
            }
            const Color tc = fade(sel ? st.textSelected : (it.dim ? st.textDim : st.text), k);
            const Color dimc = fade(sel ? Color{110, 100, 115, 255} : st.textDim, k);
            const float ty = mid(ry, pitch, st.itemScale), cy = ry + pitch * 0.5f;

            float right = vr;
            switch (it.kind) {
            case Item::Toggle: {
                const bool on = it.flag && *it.flag;
                const float sw = st.switchW, sh = st.switchH, sx = vr - sw, sy = cy - sh * 0.5f;
                const float kh = sh * 0.74f, kw = kh / st.aspect, kpad = (sh - kh) * 0.5f;
                if (on) {
                    rect(sx, sy, sw, sh, fade(st.accent, k)).radius = sh * 0.5f;
                } else {
                    rect(sx, sy, sw, sh, fade(sel ? Color{0, 0, 0, 18} : Color{255, 255, 255, 38}, k)).radius = sh * 0.5f;
                    DrawCmd& o = rect(sx, sy, sw, sh, fade(sel ? Color{60, 50, 66, 255} : Color{242, 242, 242, 220}, k));
                    o.radius = sh * 0.5f;
                    o.thickness = 0.0016f;
                }
                const float kx = on ? sx + sw - kw - kpad / st.aspect : sx + kpad / st.aspect;
                rect(kx, sy + kpad, kw, kh, fade(st.knob, k)).radius = kh * 0.5f;
                if (!on && sel) {
                    DrawCmd& ko = rect(kx, sy + kpad, kw, kh, Color{60, 50, 66, 255});
                    ko.radius = kh * 0.5f;
                    ko.thickness = 0.0012f;
                }
                const std::string word = on ? "On" : "Off";
                text(word, sx - st.switchGap, ty, st.itemScale, st.font, tc, Align::Right);
                right = sx - st.switchGap - width(word, st.itemScale, st.font);
                break;
            }
            case Item::Int:
            case Item::Float: {
                const bool isInt = it.kind == Item::Int;
                const float v = isInt ? (it.ival ? static_cast<float>(*it.ival) : 0.0f) : (it.fval ? *it.fval : 0.0f);
                const float lo = isInt ? static_cast<float>(it.imin) : it.fmin, hi = isInt ? static_cast<float>(it.imax) : it.fmax;
                const float f = hi > lo ? std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
                const float bx = vr - st.numberW - st.sliderW, by = cy - st.sliderH * 0.5f;
                rect(bx, by, st.sliderW, st.sliderH, fade(sel ? Color{0, 0, 0, 30} : Color{255, 255, 255, 60}, k));
                if (f > 0.0f) rect(bx, by, st.sliderW * f, st.sliderH, fade(st.accent, k));
                {
                    DrawCmd& o = rect(bx, by, st.sliderW, st.sliderH, fade(Color{60, 35, 66, 200}, k));
                    o.thickness = 0.0009f;
                }
                const float hw = 0.0018f, hh = st.sliderH * 1.45f;
                rect(bx + st.sliderW * f - hw * 0.5f, cy - hh * 0.5f, hw, hh, fade(st.toggleOnSelected, k));
                std::string num = ValueText(it, false);
                text(num, vr - st.numberW * 0.25f, ty, st.itemScale, st.font, tc, Align::Right);
                right = bx - st.padX;
                break;
            }
            case Item::Choice: {
                text(">", vr, ty, st.itemScale, st.font, tc, Align::Right);
                text("<", vr - st.arrowGap, ty, st.itemScale, st.font, tc, Align::Right);
                const int cnt = static_cast<int>(it.options.size());
                const int at = it.ival && cnt ? std::clamp(*it.ival, 0, cnt - 1) : 0;
                float cx = vr - st.countGap;
                const std::string total = std::to_string(cnt), here = std::to_string(cnt ? at + 1 : 0);
                text(total, cx, ty, st.itemScale, st.font, tc, Align::Right);
                cx -= width(total, st.itemScale, st.font) + st.padX * 0.6f;
                text("/", cx, ty, st.itemScale, st.font, dimc, Align::Right);
                cx -= width("/", st.itemScale, st.font) + st.padX * 0.6f;
                text(here, cx, ty, st.itemScale, st.font, tc, Align::Right);
                cx -= width(here, st.itemScale, st.font) + st.padX * 1.4f;
                std::string v = cnt ? it.options[static_cast<std::size_t>(at)] : std::string();
                v = FitText(v, w * 0.32f, st.itemScale, st.font, st);
                text(v, cx, ty, st.itemScale, st.font, tc, Align::Right);
                right = cx - width(v, st.itemScale, st.font) - st.padX;
                break;
            }
            case Item::Submenu:
                text(">", vr, ty, st.itemScale, st.font, tc, Align::Right);
                right = vr - width(">", st.itemScale, st.font) - st.padX;
                break;
            case Item::Button:
                if (!it.detail.empty()) {
                    const std::string d = FitText(it.detail, w * 0.3f, st.itemScale, st.font, st);
                    text(d, vr, ty, st.itemScale, st.font, dimc, Align::Right);
                    right = vr - width(d, st.itemScale, st.font) - st.padX;
                }
                break;
            default: break;
            }
            if (const std::string badge = it.Badge(); !badge.empty() && it.tagIcon) {  // a symbol, no pill
                const float tws = width(badge, st.itemScale, font::Condensed);
                text(badge, right - tws, ty, st.itemScale, font::Condensed, fade(st.accent, k), Align::Left);
                right -= tws + st.padX * 0.6f;
            } else if (!badge.empty()) {  // a small rounded badge before the value
                const float tws = width(badge, st.tagScale, font::Condensed), padx = 0.004f, th = pitch * 0.42f;
                const float bx = right - tws - 2 * padx;
                rect(bx, cy - th * 0.5f, tws + 2 * padx, th, fade(sel ? Color{30, 24, 34, 40} : Color{255, 255, 255, 40}, k)).radius = th * 0.3f;
                text(badge, bx + padx, mid(cy - th * 0.5f, th, st.tagScale), st.tagScale, font::Condensed, tc, Align::Left);
                right = bx - st.padX * 0.6f;
            }
            const float labelX = x0 + st.padX;
            text(FitText(it.label, right - labelX, st.itemScale, st.font, st), labelX, ty, st.itemScale, st.font, tc, Align::Left);
        }

        // scroll bar right of the rows
        if (n > vis && shown > 0) {
            const float trackH = static_cast<float>(shown) * pitch, sx = rowR + st.scrollGap;
            rect(sx, listTop, st.scrollWidth, trackH, Color{255, 255, 255, 30}).radius = st.scrollWidth;
            const float thumbH = std::max(trackH * static_cast<float>(vis) / static_cast<float>(n), pitch * 0.6f);
            const float thumbY = listTop + (trackH - thumbH) * static_cast<float>(top) / static_cast<float>(std::max(1, n - vis));
            rect(sx, thumbY, st.scrollWidth, thumbH, Color{255, 255, 255, 110}).radius = st.scrollWidth;
        }

        // "k / n" under the list, then what the selected row does
        auto [k, total] = Position();
        const float cyTop = listTop + static_cast<float>(vis) * pitch + st.counterGap;
        const float cs = st.counterScale;
        float cx = x0;
        const std::string ks = std::to_string(k), ns = std::to_string(total);
        text(ks, cx, cyTop, cs, font::Condensed, st.title, Align::Left);
        cx += width(ks, cs, font::Condensed) + st.padX;
        text("/", cx, cyTop, cs, font::Condensed, st.textDim, Align::Left);
        cx += width("/", cs, font::Condensed) + st.padX;
        text(ns, cx, cyTop, cs, font::Condensed, st.textDim, Align::Left);
        cx += width(ns, cs, font::Condensed) + st.padX * 3.0f;
        if (Cursor() >= 0 && Cursor() < n && !items[static_cast<std::size_t>(Cursor())].hint.empty())
            text(FitText(items[static_cast<std::size_t>(Cursor())].hint, rowR - cx, st.hintScale, st.font, st), cx,
                 cyTop + (cs - st.hintScale) * st.textHeight * 0.5f, st.hintScale, st.font, st.hint, Align::Left);
        return out;
    }

    DrawList Layout(const Style& st) const {
        if (st.look == Style::Look::Vi) return LayoutVi(st);
        DrawList out;
        if (!open_) return out;
        const Page& p = Current();
        const auto& items = p.Items();
        int n = static_cast<int>(items.size());
        int vis = std::max(1, st.maxVisible);
        int top = ScrollTop(st);
        int shown = std::min(vis, n - top);
        const float xr = st.x + st.width - st.padX;  // inner right edge

        auto rect = [&](float x, float y, float w, float h, Color c) {
            DrawCmd d;
            d.kind = DrawCmd::Rect;
            d.x = x; d.y = y; d.w = w; d.h = h; d.color = c;
            out.push_back(std::move(d));
        };
        auto text = [&](std::string s, float x, float y, float scale, int face, Color c, Align al) {
            DrawCmd d;
            d.kind = DrawCmd::Text;
            d.text = std::move(s);
            d.x = x; d.y = y; d.scale = scale; d.font = face; d.color = c; d.align = al;
            out.push_back(std::move(d));
        };
        // top of a text line of `scale` centred in a row at y of height h
        auto mid = [&](float y, float h, float scale) { return y + (h - scale * st.textHeight) * 0.5f; };

        const bool banner = !st.bannerName.empty();
        if (banner) {
            // banner: the menu's name on a dark vertical gradient, an accent edge on the left
            constexpr int kBands = 12;
            const float bh = st.headerHeight / kBands;
            for (int b = 0; b < kBands; ++b) {
                const float t = (static_cast<float>(b) + 0.5f) / kBands;
                auto mix = [t](std::uint8_t a, std::uint8_t c) {
                    return static_cast<std::uint8_t>(static_cast<float>(a) + (static_cast<float>(c) - static_cast<float>(a)) * t + 0.5f);
                };
                rect(st.x, st.y + bh * static_cast<float>(b), st.width, bh + 0.0005f,
                     {mix(st.header.r, st.bannerBottom.r), mix(st.header.g, st.bannerBottom.g),
                      mix(st.header.b, st.bannerBottom.b), mix(st.header.a, st.bannerBottom.a)});
            }
            if (st.bannerEdge > 0.0f) rect(st.x, st.y, st.bannerEdge, st.headerHeight, st.accent);
            const float cx = st.x + st.width * 0.5f;
            text(FitText(st.bannerName, st.width - 2 * st.padX, st.titleScale, st.titleFont, st), cx,
                 st.y + st.headerHeight * 0.42f - st.titleScale * st.textHeight * 0.5f, st.titleScale, st.titleFont, st.title,
                 Align::Center);
            if (!st.bannerTag.empty())
                text(st.bannerTag, cx, st.y + st.headerHeight * 0.82f - st.tagScale * st.textHeight * 0.5f, st.tagScale, st.font,
                     st.accent, Align::Center);
        } else {
            // header: title on a dark band, accent stripe below
            rect(st.x, st.y, st.width, st.headerHeight, st.header);
            text(FitText(p.Title(), st.width - 2 * st.padX, st.titleScale, st.titleFont, st), st.x + st.padX * 1.5f,
                 mid(st.y, st.headerHeight, st.titleScale), st.titleScale, st.titleFont, st.title, Align::Left);
        }
        float y = st.y + st.headerHeight;
        rect(st.x, y, st.width, st.accentHeight, st.accent);
        y += st.accentHeight;

        // sub-header: where we are, and the position in the page
        rect(st.x, y, st.width, st.subHeight, st.sub);
        auto [k, total] = Position();
        std::string count = std::to_string(k) + " / " + std::to_string(total);
        float countW = TextWidth(count, st.subScale, st.font, st);
        text(count, xr, mid(y, st.subHeight, st.subScale), st.subScale, st.font, st.counterText, Align::Right);
        std::string where = stack_.size() > 1 || st.rootCaption.empty() ? Breadcrumb() : st.rootCaption;
        if (banner)
            for (char& c : where)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        text(FitText(where, st.width - 3 * st.padX - countW, st.subScale, st.boldFont, st), st.x + st.padX,
             mid(y, st.subHeight, st.subScale), st.subScale, st.boldFont, st.subText, Align::Left);
        y += st.subHeight;
        if (st.separatorHeight > 0.0f) {
            rect(st.x, y, st.width, st.separatorHeight, st.separator);
            y += st.separatorHeight;
        }

        const float listTop = y;
        const bool scroll = n > vis;
        const float scrollW = scroll ? 0.0025f : 0.0f;
        const float rowW = st.width - scrollW;
        const float xv = st.x + rowW - st.padX;  // right edge of values (left of the scroll bar)
        for (int row = 0; row < shown; ++row) {
            int idx = top + row;
            const Item& it = items[static_cast<std::size_t>(idx)];
            float ry = listTop + static_cast<float>(row) * st.itemHeight;
            if (it.kind == Item::Section) {
                rect(st.x, ry, rowW, st.itemHeight, st.section);
                text(FitText(it.label, rowW - 2 * st.padX, st.subScale, st.boldFont, st), st.x + st.padX,
                     mid(ry, st.itemHeight, st.subScale) + st.itemHeight * 0.08f, st.subScale, st.boldFont, st.sectionText,
                     Align::Left);
                continue;
            }
            bool sel = idx == Cursor();
            rect(st.x, ry, rowW, st.itemHeight, sel ? st.highlight : st.background);
            if (sel && st.selectedEdge > 0.0f)  // a bright edge on the selected row
                rect(st.x, ry, st.selectedEdge, st.itemHeight, st.selectedEdgeColor);
            Color tc = sel ? st.textSelected : (it.dim ? st.textDim : st.text);
            float ty = mid(ry, st.itemHeight, st.itemScale);

            // right side, from the edge inwards: value (or switch), then the tag
            float right = xv;
            if (it.kind == Item::Toggle && st.toggleText) {
                const bool on = it.flag && *it.flag;
                const std::string v = on ? "ON" : "OFF";
                Color vc = on ? (sel ? st.toggleOnSelected : st.switchOn) : (sel ? st.toggleOffSelected : st.switchOff);
                text(v, right, ty, st.itemScale, st.boldFont, vc, Align::Right);
                right -= TextWidth(v, st.itemScale, st.boldFont, st) + st.padX;
            } else if (it.kind == Item::Toggle) {
                const float th = st.itemHeight * 0.46f, tw = th * 2.0f / st.aspect, kh = th * 0.70f, kw = kh / st.aspect;
                const bool on = it.flag && *it.flag;
                const float tx = right - tw, tyy = ry + (st.itemHeight - th) * 0.5f;
                rect(tx, tyy, tw, th, on ? st.switchOn : st.switchOff);
                const float kx = on ? tx + tw - kw - (th - kh) * 0.5f / st.aspect : tx + (th - kh) * 0.5f / st.aspect;
                rect(kx, tyy + (th - kh) * 0.5f, kw, kh, st.knob);
                right = tx - st.padX;
            } else {
                std::string v = ValueText(it, sel);
                if (!v.empty()) {
                    v = FitText(v, rowW * 0.45f, st.itemScale, st.font, st);
                    float vw = TextWidth(v, st.itemScale, st.font, st);
                    Color vc = sel ? st.textSelected : (it.kind == Item::Submenu || st.dimValues ? st.textDim : tc);
                    text(v, right, ty, st.itemScale, st.font, vc, Align::Right);
                    right -= vw + st.padX;
                }
            }
            if (const std::string badge = it.Badge(); !badge.empty() && it.tagIcon) {  // a symbol, no pill
                const float tw = TextWidth(badge, st.itemScale, st.boldFont, st);
                text(badge, right - tw, ty, st.itemScale, st.boldFont, sel ? st.textSelected : st.accent, Align::Left);
                right -= tw + st.padX * 0.6f;
            } else if (!badge.empty()) {
                const float tw = TextWidth(badge, st.tagScale, st.boldFont, st), padx = 0.0035f;
                const float th = st.itemHeight * 0.56f, tyy = ry + (st.itemHeight - th) * 0.5f;
                const float bx = right - tw - 2 * padx;
                rect(bx, tyy, tw + 2 * padx, th, it.tagColor);
                text(badge, bx + padx, mid(tyy, th, st.tagScale), st.tagScale, st.boldFont, st.textSelected, Align::Left);
                right = bx - st.padX * 0.6f;
            }
            const float labelX = st.x + st.padX + (sel ? 0.002f : 0.0f);
            text(FitText(it.label, right - labelX, st.itemScale, sel ? st.boldFont : st.font, st), labelX, ty, st.itemScale,
                 sel ? st.boldFont : st.font, tc, Align::Left);
        }
        float fy = listTop + static_cast<float>(shown) * st.itemHeight;
        if (scroll) {  // track and thumb beside the rows
            float trackH = fy - listTop;
            rect(st.x + rowW, listTop, scrollW, trackH, st.scrollTrack);
            float thumbH = std::max(trackH * static_cast<float>(vis) / static_cast<float>(n), st.itemHeight * 0.5f);
            float thumbY = listTop + (trackH - thumbH) * static_cast<float>(top) / static_cast<float>(std::max(1, n - vis));
            rect(st.x + rowW, thumbY, scrollW, thumbH, st.accent);
        }

        if (st.separatorHeight > 0.0f) {
            rect(st.x, fy, st.width, st.separatorHeight, st.separator);
            fy += st.separatorHeight;
        }
        // footer: what the selected item does, or the keys
        rect(st.x, fy, st.width, st.footerHeight, st.footer);
        std::string hint;
        if (Cursor() >= 0 && Cursor() < n) {
            const Item& it = items[static_cast<std::size_t>(Cursor())];
            hint = it.hint;
            if (hint.empty()) {
                switch (it.kind) {
                case Item::Toggle: hint = "Enter  switch on / off"; break;
                case Item::Int: case Item::Float: case Item::Choice: hint = "Left / Right  change"; break;
                case Item::Submenu: hint = "Enter  open      Backspace  back"; break;
                case Item::Button: hint = "Enter  run"; break;
                default: break;
                }
            }
        }
        if (banner) {
            // the footer names the menu and the position; the hint goes to a box below, under an accent line
            const float fs = st.hintScale * 0.8f;
            text(st.bannerName + "  -  " + count, st.x + st.width * 0.5f, mid(fy, st.footerHeight, fs), fs, st.font, st.textDim,
                 Align::Center);
            if (!hint.empty()) {
                float by = fy + st.footerHeight + st.accentHeight * 1.5f;
                rect(st.x, by, st.width, st.accentHeight, st.accent);
                by += st.accentHeight;
                const float bh = st.subHeight * 1.2f;
                rect(st.x, by, st.width, bh, st.background);
                text(FitText(hint, st.width - 2 * st.padX, st.hintScale, st.font, st), st.x + st.padX, mid(by, bh, st.hintScale),
                     st.hintScale, st.font, st.hint, Align::Left);
            }
        } else if (!hint.empty()) {
            text(FitText(hint, st.width - 2 * st.padX, st.hintScale, st.font, st), st.x + st.padX, mid(fy, st.footerHeight, st.hintScale),
                 st.hintScale, st.font, st.hint, Align::Left);
        }
        return out;
    }

private:
    struct Frame {
        const Page* page;
        int cursor;
        mutable int top = 0;  // scroll position, kept by ScrollTop
    };
    // The nearest selectable index from i in direction dir (wrapping), or i when the page has none.
    static int Settle(const Page& p, int i, int dir) {
        const auto& items = p.Items();
        int n = static_cast<int>(items.size());
        for (int k = 0; k < n; ++k) {
            int j = ((i + dir * k) % n + n) % n;
            if (items[static_cast<std::size_t>(j)].Selectable()) return j;
        }
        return i;
    }

    static void Changed(const Item& it) {
        if (it.onSelect) it.onSelect();
    }
    void Adjust(const Item& it, int dir) {
        switch (it.kind) {
        case Item::Toggle:
            if (it.flag) { *it.flag = !*it.flag; Changed(it); }
            break;
        case Item::Int:
            if (it.ival) { *it.ival = std::clamp(*it.ival + dir * it.istep, it.imin, it.imax); Changed(it); }
            break;
        case Item::Float:
            if (it.fval) { *it.fval = std::clamp(*it.fval + static_cast<float>(dir) * it.fstep, it.fmin, it.fmax); Changed(it); }
            break;
        case Item::Choice:
            if (it.ival && !it.options.empty()) {
                int m = static_cast<int>(it.options.size());
                *it.ival = ((*it.ival + dir) % m + m) % m;
                Changed(it);
            }
            break;
        case Item::Button:
            if (it.onSide) it.onSide(dir);
            break;
        default: break;
        }
    }
    void Activate(const Item& it) {
        switch (it.kind) {
        case Item::Button: Changed(it); break;
        case Item::Toggle: Adjust(it, +1); break;
        case Item::Submenu:
            if (it.page) stack_.push_back({it.page, it.page->Items().empty() ? 0 : Settle(*it.page, 0, +1)});
            break;
        default: break;  // sliders/choices change with Left/Right
        }
    }

    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<Frame> stack_;
    bool open_ = false;
};

// Virtual-key codes (winuser.h values; spelled out so this header needs no <windows.h>).
// Every platform delivers keys as these codes: on PS5 the runtime maps the pad to them
// (R3+L1 -> F4, d-pad -> arrows, Cross -> Return, Circle -> Back, see platforms/ps5/README.md).
namespace vk {
inline constexpr std::uint32_t Back = 0x08, Return = 0x0D, Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28;
inline constexpr std::uint32_t Numpad0 = 0x60, Numpad2 = 0x62, Numpad3 = 0x63, Numpad4 = 0x64, Numpad5 = 0x65,
                               Numpad6 = 0x66, Numpad8 = 0x68, Numpad9 = 0x69, F4 = 0x73;
}  // namespace vk

struct KeyMap {
    std::vector<std::uint32_t> open{vk::F4};
    std::vector<std::uint32_t> up{vk::Numpad8, vk::Up}, down{vk::Numpad2, vk::Down};
    std::vector<std::uint32_t> left{vk::Numpad4, vk::Left}, right{vk::Numpad6, vk::Right};
    std::vector<std::uint32_t> select{vk::Numpad5, vk::Return}, back{vk::Numpad0, vk::Back};

    Action Map(std::uint32_t key) const {
        auto has = [key](const std::vector<std::uint32_t>& v) { return std::find(v.begin(), v.end(), key) != v.end(); };
        if (has(open)) return Action::Open;
        if (has(up)) return Action::Up;
        if (has(down)) return Action::Down;
        if (has(left)) return Action::Left;
        if (has(right)) return Action::Right;
        if (has(select)) return Action::Select;
        if (has(back)) return Action::Back;
        return Action::None;
    }
};

// Thread-safe: OnKey runs on the game window's thread, Pop on the script fiber.
// Controller buttons (XInput's bit layout) to menu actions. RB + D-pad left opens and closes the menu;
// while it is open the D-pad moves (held, it repeats), A selects and B goes back.
namespace pad {
inline constexpr std::uint16_t Up = 0x0001, Down = 0x0002, Left = 0x0004, Right = 0x0008, LB = 0x0100, RB = 0x0200,
                               A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
}
class PadInput {
public:
    static constexpr std::uint32_t kDelayMs = 350, kRepeatMs = 90;
    // One poll: the buttons held now. Appends what they mean to `out`.
    void Update(std::uint16_t buttons, std::uint32_t nowMs, bool menuOpen, std::vector<Action>& out) {
        const std::uint16_t pressed = static_cast<std::uint16_t>(buttons & ~prev_);
        prev_ = buttons;
        const std::uint16_t dirs = static_cast<std::uint16_t>(buttons & (pad::Up | pad::Down | pad::Left | pad::Right));
        if ((buttons & pad::RB) && (pressed & pad::Left)) {
            out.push_back(Action::Open);
            held_ = dirs;  // the D-pad still down after the combo does nothing until released
            next_ = UINT32_MAX;
            return;
        }
        if (!menuOpen || (buttons & pad::RB)) {
            held_ = dirs;
            next_ = UINT32_MAX;
            return;
        }
        if (pressed & pad::A) out.push_back(Action::Select);
        if (pressed & pad::B) out.push_back(Action::Back);
        if (dirs != held_) {
            held_ = dirs;
            if (dirs) {
                out.push_back(Dir(dirs));
                next_ = nowMs + kDelayMs;
            }
        } else if (dirs && nowMs >= next_) {
            out.push_back(Dir(dirs));
            next_ = nowMs + kRepeatMs;
        }
    }
    bool AnyHeld() const { return prev_ != 0; }

private:
    static Action Dir(std::uint16_t d) {
        if (d & pad::Up) return Action::Up;
        if (d & pad::Down) return Action::Down;
        if (d & pad::Left) return Action::Left;
        return Action::Right;
    }
    std::uint16_t prev_ = 0, held_ = 0;
    std::uint32_t next_ = UINT32_MAX;
};

class InputQueue {
public:
    explicit InputQueue(KeyMap map = {}) : map_(std::move(map)) {}

    // Signature matches shvi_keyboard_fn: api->keyboard_register(&InputQueue::OnKey, &queue).
    static void OnKey(std::uint32_t key, int isDown, void* user) {
        auto* q = static_cast<InputQueue*>(user);
        if (!q || !isDown) return;
        // letters, top-row digits and space also go to the typed-text queue (Menu::Type)
        char ch = 0;
        if (key >= 'A' && key <= 'Z') ch = static_cast<char>(key - 'A' + 'a');
        else if (key >= '0' && key <= '9') ch = static_cast<char>(key);
        else if (key == 0x20) ch = ' ';
        Action a = q->map_.Map(key);
        // on a page with a search, the numpad's digits type digits instead of moving (arrows, Enter and
        // Backspace still move): typing "1800" there used to toggle favourites and spawn cars
        if (key >= 0x60 && key <= 0x69 && q->typing_.load(std::memory_order_relaxed)) {
            ch = static_cast<char>('0' + (key - 0x60));
            a = Action::None;
        }
        std::lock_guard lock(q->mu_);
        if (ch && q->chars_.size() < 64) q->chars_.push_back(ch);
        if (a != Action::None && q->pending_.size() < 64) q->pending_.push_back(a);  // bounded: a stalled script can't grow it
    }
    // Set each frame by the script: true while the open page has a search (Menu::Searching).
    void SetTyping(bool on) { typing_.store(on, std::memory_order_relaxed); }
    // The next typed character, or 0.
    char PopChar() {
        std::lock_guard lock(mu_);
        if (chars_.empty()) return 0;
        char c = chars_.front();
        chars_.pop_front();
        return c;
    }

    Action Pop() {
        std::lock_guard lock(mu_);
        if (pending_.empty()) return Action::None;
        Action a = pending_.front();
        pending_.pop_front();
        return a;
    }

private:
    KeyMap map_;
    std::mutex mu_;
    std::deque<Action> pending_;
    std::deque<char> chars_;
    std::atomic<bool> typing_{false};
};

}  // namespace shvi::ui
