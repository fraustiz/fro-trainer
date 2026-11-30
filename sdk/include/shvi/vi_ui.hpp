// ScriptHook VI - GTA VI drawing backend for shvi/ui.hpp.
//
// GTA VI has no public native names, so the backend calls three engine
// functions by name (sdk::EngineHash). The profile binds them to whatever
// draws in that build: the game's own HUD functions once they are found
// (native discovery, docs/SCRIPT_MODDING.md), or the overlay (ARCHITECTURE §F).
// Until a profile binds them the calls do nothing: the invoker logs an
// unknown hash once and returns zeros, so a menu plugin loads and runs blind.
//
// Contract (all coordinates normalised 0..1, origin top-left; colour 0xRRGGBBAA):
//   UI_DRAW_RECT(float x, float y, float w, float h, u32 rgba)
//   UI_DRAW_TEXT(const char* utf8, float x, float y, float scale, i32 font, u32 rgba, i32 align)
//                align 0 left (x = left edge), 1 centre, 2 right (x = right edge)
//   UI_DISABLE_MENU_CONTROLS()   keep menu keys away from the game this frame
// Call these from a script fiber or tick callback (they run on the game thread).
#pragma once
#include "shvi.hpp"
#include "ui.hpp"

#include <cstdint>

namespace shvi::vi {

namespace engine {
inline constexpr std::uint64_t UI_DRAW_RECT = sdk::EngineHash("UI_DRAW_RECT");
inline constexpr std::uint64_t UI_DRAW_TEXT = sdk::EngineHash("UI_DRAW_TEXT");
inline constexpr std::uint64_t UI_DRAW_RECT_EX = sdk::EngineHash("UI_DRAW_RECT_EX");
inline constexpr std::uint64_t UI_DISABLE_MENU_CONTROLS = sdk::EngineHash("UI_DISABLE_MENU_CONTROLS");
inline constexpr std::uint64_t UI_DISABLE_TYPING_CONTROLS = sdk::EngineHash("UI_DISABLE_TYPING_CONTROLS");
}  // namespace engine

constexpr std::uint32_t PackRgba(const ui::Color& c) {
    return (std::uint32_t(c.r) << 24) | (std::uint32_t(c.g) << 16) | (std::uint32_t(c.b) << 8) | std::uint32_t(c.a);
}

class EngineBackend final : public ui::Backend {
public:
    void Draw(const ui::DrawCmd& c) override {
        if (c.kind == ui::DrawCmd::Rect) {
            if (!c.Plain() && HasRectEx()) {
                int flags = (c.gradient ? 1 : 0) | (c.vertical ? 2 : 0);
                invoke<void>(engine::UI_DRAW_RECT_EX, c.x, c.y, c.w, c.h, PackRgba(c.color), PackRgba(c.gradient ? c.color2 : c.color),
                             c.radius, c.thickness, c.skew, flags);
            } else if (c.thickness <= 0) {  // an outline has no plain equivalent
                invoke<void>(engine::UI_DRAW_RECT, c.x, c.y, c.w, c.h, PackRgba(c.color));
            }
            return;
        }
        int align = c.align == ui::Align::Left ? 0 : c.align == ui::Align::Center ? 1 : 2;
        invoke<void>(engine::UI_DRAW_TEXT, c.text.c_str(), c.x, c.y, c.scale, c.font, PackRgba(c.color), align);
    }

private:
    // UI_DRAW_RECT_EX came with ScriptHook VI's rounded / gradient rects; older hosts lack it.
    bool HasRectEx() {
        if (rectEx_ < 0) rectEx_ = native_exists(engine::UI_DRAW_RECT_EX) ? 1 : 0;
        return rectEx_ == 1;
    }
    int rectEx_ = -1;
};

inline void DisableMenuControls() { invoke<void>(engine::UI_DISABLE_MENU_CONTROLS); }
// While the user types into a menu search: letter keys stop moving the player. No-op on older hosts.
inline void DisableTypingControls() {
    static const bool has = native_exists(engine::UI_DISABLE_TYPING_CONTROLS);
    if (has) invoke<void>(engine::UI_DISABLE_TYPING_CONTROLS);
}

}  // namespace shvi::vi
