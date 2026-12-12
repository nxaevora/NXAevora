// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The C2 crash page (crash_view.h): a full MD3 dark page, error and title on the left, the ERROR, WHAT YOU CAN DO and
// LOG cards and the Share log, Copy path and Close buttons on the right. It is ImGui and MD3 only: the second context,
// the SDL renderer and the events are the host's (runtime/platform/backend/crash_screen.cpp), and the content is only
// the model that fatal_screen filled.

#include "nx/gpu/vk/crash_view.h"

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdio>

#include "imgui.h"
#include "imgui_internal.h"
#include "nx/gpu/vk/engine_menu.h"
#include "nx/gpu/vk/imgui_glue.h"
#include "nx/gpu/vk/md3/md3_layout.h"
#include "nx/gpu/vk/md3/md3_motion.h"
#include "nx/gpu/vk/md3/md3_scale.h"
#include "nx/gpu/vk/md3/md3_theme.h"
#include "nx/gpu/vk/md3/md3_widgets.h"

extern "C" char g_datadir[1024];
/* the copies compiled into the program (cmake/menu_fonts.cmake and cmake/shared_fonts.cmake), as imgui.c names them */
extern "C" const unsigned char snx_font_latin[], snx_font_japanese[], snx_font_icons[];
extern "C" const size_t snx_font_latin_size, snx_font_japanese_size, snx_font_icons_size;

namespace {

constexpr float kPagePaddingPx = 40.0f;
constexpr float kLeftShare = 0.40f;
constexpr float kIconSizePx = 38.0f;
constexpr float kBlockGapPx = 10.0f;
// The MD3 label-small size at 1080p and the mockup's letter spacing for the card titles and the game name line.
constexpr float kLabelSmallPx = 11.0f;
constexpr float kSectionLetterPx = 0.8f;
constexpr float kNameLetterPx = 1.0f;
// md3_palette.h has no error_container roles: these are the mockup's --erc and --onerc, the scheme's error tone 30 and
// 90 (SchemeFromSeed's error palette).
constexpr uint32_t kErrorContainer = 0xFF93000Au;
constexpr uint32_t kOnErrorContainer = 0xFFFFDAD6u;
// The page keeps a small visible alpha at 0 (the first frame's elapsed_ms is 0): a zero style alpha makes ImGui::Begin
// skip its items, so Close would miss its first focus (md3_widgets.cpp:51's kDialogMinAlpha has the same value).
constexpr float kPageMinAlpha = 1.0e-4f;

// The right column's measured content height, from the frame before (the page centres it only after it knows it).
float g_right_content_height = 0.0f;
// The bold font, when the data folder has one (no bold is part of the engine's font set).
ImFont* g_bold_font = nullptr;

const char kTitle[] = "The game stopped";
const char kErrorTitle[] = "ERROR";
const char kHowTitle[] = "WHAT YOU CAN DO";
const char kLogTitle[] = "LOG";
const char kShareLabel[] = "Share log";
const char kCopyLabel[] = "Copy path";
const char kCloseLabel[] = "Close";
const char kNoLog[] = "(no log)";

// The engine's font files, as imgui.c names them (the data folder's); its constants are file-local, so the names are
// repeated here and the font setup itself is shared.
const char kLatinFont[] = "fonts/Roboto-Variable.ttf";
const char kLatinBoldFont[] = "fonts/Roboto-Bold.ttf";
const char kJapaneseFont[] = "fonts/NotoSansJP-Regular.otf";
const char kIconFont[] = "fonts/MaterialSymbolsRounded-Subset.ttf";
constexpr float kFontPx = 18.0f;

bool FileExists(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    std::fclose(file);
    return true;
}

void TextAt(const char* text, ImVec2 pos, float size, ImU32 color, float wrap_width = 0.0f) {
    if (text == nullptr || text[0] == 0) return;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr) return;
    draw->AddText(font, size, pos, md3::FadeColor(color), text, nullptr, wrap_width);
}

// A text drawn one character at a time, with extra space between the characters. Returns its width.
float TextSpacedAt(const char* text, ImVec2 pos, float size, ImU32 color, float spacing) {
    if (text == nullptr || text[0] == 0) return 0.0f;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    if (draw == nullptr || font == nullptr) return 0.0f;
    const ImU32 faded = md3::FadeColor(color);
    float x = pos.x;
    bool first = true;
    for (const char* p = text; *p;) {
        const unsigned char c = (unsigned char)*p;
        int len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        char glyph[5] = {0, 0, 0, 0, 0};
        int got = 0;
        for (; got < len && p[got]; ++got) glyph[got] = p[got];
        if (got == 0) break;
        len = got;
        if (!first) x += spacing;
        draw->AddText(font, size, ImVec2(x, pos.y), faded, glyph);
        x += font->CalcTextSizeA(size, FLT_MAX, 0.0f, glyph).x;
        first = false;
        p += len;
    }
    return x - pos.x;
}

// The card titles: MD3 label small, letter spaced, in on_surface_variant (the mockup's 9 px and 0.8 px spacing).
void SectionTitleSmall(const char* text) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float size = kLabelSmallPx * theme.scale;
    const float width = TextSpacedAt(text, ImGui::GetCursorScreenPos(), size,
                                     md3::ToImU32(theme.scheme.on_surface_variant), kSectionLetterPx * theme.scale);
    ImGui::Dummy(ImVec2(width > 0.0f ? width : 1.0f, size));
}

float ButtonWidth(const char* label) {
    const md3::Theme& theme = md3::CurrentTheme();
    ImFont* font = ImGui::GetFont();
    const float text = font != nullptr ? font->CalcTextSizeA(theme.label_large, FLT_MAX, 0.0f, label).x : 0.0f;
    const float width = text + 2.0f * md3::kButtonPaddingPx * theme.scale;
    return width < md3::kButtonMinWidthPx * theme.scale ? md3::kButtonMinWidthPx * theme.scale : width;
}

// The left column: the error icon, the title and the game's name, centred on the page height.
void DrawLeft(const SnxCrashModel& model, ImVec2 origin, float width, float height) {
    const md3::Theme& theme = md3::CurrentTheme();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (draw == nullptr) return;
    const float scale = theme.scale;
    const float pad = kPagePaddingPx * scale;
    const float icon = kIconSizePx * scale;
    const float gap = kBlockGapPx * scale;
    const float inner = width - 2.0f * pad;
    ImFont* font = ImGui::GetFont();
    ImVec2 title_size = font != nullptr
                            ? font->CalcTextSizeA(theme.title_large, FLT_MAX, inner, kTitle)
                            : ImVec2(0.0f, theme.title_large);
    const float name_height = kLabelSmallPx * scale;
    const float block = icon + 2.0f * gap + title_size.y + (model.game_name[0] ? gap + name_height : 0.0f);
    const float x = origin.x + pad;
    float y = origin.y + (height - block) * 0.5f;

    const ImU32 icon_fill = md3::ToImU32(kErrorContainer);
    const ImU32 icon_text = md3::ToImU32(kOnErrorContainer);
    const ImVec2 center(x + icon * 0.5f, y + icon * 0.5f);
    draw->AddCircleFilled(center, icon * 0.5f, md3::FadeColor(icon_fill), 32);
    ImVec2 bang = font != nullptr ? font->CalcTextSizeA(theme.title_large, FLT_MAX, 0.0f, "!") : ImVec2(0.0f, 0.0f);
    if (g_bold_font != nullptr) {
        ImGui::PushFont(g_bold_font, theme.title_large);
        TextAt("!", ImVec2(center.x - bang.x * 0.5f, center.y - bang.y * 0.5f), theme.title_large, icon_text);
        ImGui::PopFont();
    } else {
        TextAt("!", ImVec2(center.x - bang.x * 0.5f, center.y - bang.y * 0.5f), theme.title_large, icon_text);
    }
    y += icon + 2.0f * gap;

    TextAt(kTitle, ImVec2(x, y), theme.title_large, md3::ToImU32(theme.scheme.on_surface), inner);
    y += title_size.y;
    if (model.game_name[0]) {
        y += gap;
        TextSpacedAt(model.game_name, ImVec2(x, y), kLabelSmallPx * scale,
                     md3::ToImU32(theme.scheme.on_surface_variant), kNameLetterPx * scale);
    }
}

// The LOG card's path: a link (primary and underlined) when the file is there, else plain text.
int DrawLog(SnxCrashModel* model) {
    const md3::Theme& theme = md3::CurrentTheme();
    const char* text = model->log_path[0] ? model->log_path : kNoLog;
    if (!model->log_is_link) {
        md3::BodyText(text);
        return SNX_CRASH_ACTION_NONE;
    }
    ImFont* font = ImGui::GetFont();
    if (font == nullptr) {
        md3::BodyText(text);
        return SNX_CRASH_ACTION_NONE;
    }
    const float wrap = ImGui::GetContentRegionAvail().x;
    ImVec2 size = font->CalcTextSizeA(theme.body_medium, FLT_MAX, wrap, text);
    if (size.x < 1.0f) size.x = 1.0f;
    if (size.y < theme.body_medium) size.y = theme.body_medium;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##crash_log_link", size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (draw != nullptr) {
        const ImU32 color = md3::FadeColor(md3::ToImU32(theme.scheme.primary));
        draw->AddText(font, theme.body_medium, pos, color, text, nullptr, wrap);
        draw->AddLine(ImVec2(pos.x, pos.y + size.y - theme.scale), ImVec2(pos.x + size.x, pos.y + size.y - theme.scale),
                      color, theme.scale);
    }
    return pressed ? SNX_CRASH_ACTION_OPEN_LOG : SNX_CRASH_ACTION_NONE;
}

int DrawRight(SnxCrashModel* model, bool first_frame) {
    const md3::Theme& theme = md3::CurrentTheme();
    const float gap = kBlockGapPx * theme.scale;
    const float top = ImGui::GetCursorScreenPos().y;
    int action = SNX_CRASH_ACTION_NONE;

    md3::CardBegin("##crash_error_card");
    SectionTitleSmall(kErrorTitle);
    md3::BodyText(model->message);
    if (model->hint[0]) {
        ImGui::Dummy(ImVec2(0.0f, gap));
        SectionTitleSmall(kHowTitle);
        md3::BodyText(model->hint);
    }
    md3::CardEnd();

    ImGui::Dummy(ImVec2(0.0f, gap));

    md3::CardBegin("##crash_log_card");
    SectionTitleSmall(kLogTitle);
    action |= DrawLog(model);
    if (model->said[0]) {
        ImGui::Dummy(ImVec2(0.0f, gap * 0.5f));
        md3::BodyText(model->said);
    }
    md3::CardEnd();

    ImGui::Dummy(ImVec2(0.0f, gap));

    const float available = ImGui::GetContentRegionAvail().x;
    const float row_x = ImGui::GetCursorPosX();
    const float close_width = ButtonWidth(kCloseLabel);
    if (md3::Button("##crash_share", kShareLabel, md3::ButtonKind::Tonal)) action |= SNX_CRASH_ACTION_SHARE;
    ImGui::SameLine();
    if (md3::Button("##crash_copy", kCopyLabel, md3::ButtonKind::Outlined)) action |= SNX_CRASH_ACTION_COPY;
    ImGui::SameLine(row_x + available - close_width);
    if (first_frame) ImGui::SetKeyboardFocusHere();
    if (md3::Button("##crash_close", kCloseLabel, md3::ButtonKind::Filled)) action |= SNX_CRASH_ACTION_CLOSE;
    /* The md3 button draws its own ring only when the nav cursor shows (a mouse click hides it); Close keeps the focus
       from the first frame, so draw the same ring while it has the focus and the nav cursor is hidden */
    if (ImGui::IsItemFocused() && !ImGui::GetCurrentContext()->NavCursorVisible) {
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                            md3::FadeColor(md3::ToImU32(theme.scheme.secondary)),
                                            md3::kButtonHeightPx * theme.scale * 0.5f, md3::kFocusRingPx * theme.scale, 0);
    }
    g_right_content_height = ImGui::GetCursorScreenPos().y - top;
    return action;
}

} // namespace

extern "C" int snx_crash_view_fonts(void) {
    char latin[1100], japanese[1100], icons[1100];
    ImguiGlueInit in = {};
    g_bold_font = nullptr;
    const bool have_latin = std::snprintf(latin, sizeof latin, "%s%s", g_datadir, kLatinFont) > 0 && FileExists(latin);
    const bool have_japanese =
        std::snprintf(japanese, sizeof japanese, "%s%s", g_datadir, kJapaneseFont) > 0 && FileExists(japanese);
    const bool have_icons =
        std::snprintf(icons, sizeof icons, "%s%s", g_datadir, kIconFont) > 0 && FileExists(icons);
    in.latin_font = snx_menu_font_source(latin, have_latin, snx_font_latin, snx_font_latin_size);
    in.japanese_font = snx_menu_font_source(japanese, have_japanese, snx_font_japanese, snx_font_japanese_size);
    in.icon_font = snx_menu_font_source(icons, have_icons, snx_font_icons, snx_font_icons_size);
    in.font_px = kFontPx;
    if (!imgui_glue_add_fonts(&in)) return 0; /* 0 lets the host make the context again, so the built-in font stays */
    if (have_latin) {
        char bold[1100];
        if (std::snprintf(bold, sizeof bold, "%s%s", g_datadir, kLatinBoldFont) > 0 && FileExists(bold))
            g_bold_font = ImGui::GetIO().Fonts->AddFontFromFileTTF(bold, kFontPx);
    }
    return 1;
}

extern "C" int snx_crash_view_draw(SnxCrashModel* model, int elapsed_ms, int first_frame, float display_scale) {
    if (model == nullptr) return SNX_CRASH_ACTION_NONE;
    md3::SetReduceMotion(engine_menu_reduce_motion());
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    md3::ApplyTheme(md3::SchemeFromSeed(engine_menu_scheme_seed()),
                    md3::UiScale(static_cast<int>(viewport->Size.y), display_scale));
    const float alpha =
        std::max(md3::ToastAlpha(elapsed_ms, md3::kToastFadeOutMs, md3::ReduceMotion()), kPageMinAlpha);
    const md3::Theme& theme = md3::CurrentTheme();
    const float pad = kPagePaddingPx * theme.scale;

    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, md3::ToImU32(theme.scheme.surface));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

    int action = SNX_CRASH_ACTION_NONE;
    if (ImGui::Begin("##crash_page", nullptr, flags)) {
        const float left_width = viewport->Size.x * kLeftShare;
        /* The column is centred on the page height, like the left block, from the height measured a frame before: on
           the first frame there is none yet, and the page is near alpha 0 then */
        if (first_frame) g_right_content_height = 0.0f;
        const float right_top = g_right_content_height > 0.0f
                                    ? std::max(0.0f, (viewport->Size.y - g_right_content_height) * 0.5f)
                                    : 0.0f;
        DrawLeft(*model, viewport->Pos, left_width, viewport->Size.y);
        /* One right-column child: CardEnd ends its card's child and puts the cursor back at that child's left edge, so
           without this the cards and the button row start at the page's left edge and draw over DrawLeft */
        ImGui::SetCursorScreenPos(ImVec2(viewport->Pos.x + left_width, viewport->Pos.y + right_top));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::BeginChild("##crash_right",
                          ImVec2(viewport->Size.x - left_width - pad, viewport->Size.y - right_top - pad),
                          ImGuiChildFlags_NavFlattened);
        action = DrawRight(model, first_frame != 0);
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);
    return action;
}
