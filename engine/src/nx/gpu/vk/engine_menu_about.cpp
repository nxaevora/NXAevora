// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
// The About page of the engine menu (engine_menu_about.h). The clipboard text, the log folder's URI and the third-party
// notices' table have no ImGui, so the pure test links this file with ENGINE_MENU_PURE_TEST. The page follows the A2
// mockup: a header band with the logo, the two cards, the notices' card and the two buttons.

#include "nx/gpu/vk/engine_menu_about.h"

#include <cstdio>
#include <cstring>

namespace {

const char* const kUnknown = "Unknown";

// The third-party notices, made from docs/CREDITS.md at the worktree and engine/docs/CREDITS.md: the component's name
// and its license only.
struct Notice {
    const char* name;
    const char* license;
};

constexpr Notice kNotices[] = {
    {"ScarletNX", "GPL-3.0-or-later"},
    {"Dear ImGui", "MIT"},
    {"Roboto", "SIL OFL 1.1"},
    {"Noto Sans JP", "SIL OFL 1.1"},
    {"SMAA", "MIT"},
    {"Ryujinx", "MIT"},
    {"FidelityFX SDK API headers", "MIT"},
    {"XeSS SDK headers", "MIT"},
    {"XeGTAO", "MIT"},
    {"material-color-utilities", "Apache 2.0"},
    {"Material Symbols", "Apache 2.0"},
    {"FFmpeg", "LGPL-2.1-or-later"},
    {"libvpx's VP9 test vectors", "BSD-3-Clause"},
    {"cJSON", "MIT"},
    {"OpenSSL", "Apache 2.0"},
    {"yuzu's controller button glyphs", "GPL-2.0-or-later"},
    {"LZ4", "BSD-2-Clause"},
    {"xxHash 0.8.3", "BSD-2-Clause"},
    {"Vulkan-Headers", "Apache 2.0"},
    {"volk / Vulkan Memory Allocator", "MIT"},
    {"SDL3", "zlib"},
    {"The AppImage's runtime and launcher", "MIT"},
    {"Tracy", "BSD-3-Clause"},
    {"ENet / zstd", "MIT / BSD-3-Clause"},
    {"miniz 3.1.2", "MIT"},
    {"lunasvg / plutovg", "MIT / MIT"},
    {"VGA BIOS font", "Public domain"},
};

constexpr int kNoticeCount = static_cast<int>(sizeof kNotices / sizeof kNotices[0]);

const char* TextOrUnknown(const char* text) { return text != nullptr && text[0] != '\0' ? text : kUnknown; }

// 1 for the bytes that a file URI keeps as they are, as fatal_log_url does (fatal_screen.c).
int UriBytePlain(unsigned char c, int drive, size_t index) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return 1;
    if (std::strchr("-._~/", c) != nullptr) return 1;
    return drive && index == 1 && c == ':';
}

} // namespace

size_t EngineMenuAboutBuildInfo(const char* build, const char* title, const char* version, const char* title_id,
                                char* out, size_t size) {
    int written;
    if (out == nullptr || size == 0) return 0;
    out[0] = '\0';
    written = std::snprintf(out, size, "%s\nTitle: %s\nVersion: %s\nTitle ID: %s", TextOrUnknown(build),
                            TextOrUnknown(title), TextOrUnknown(version), TextOrUnknown(title_id));
    if (written < 0) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(written) < size ? static_cast<size_t>(written) : size - 1;
}

int EngineMenuAboutLogFolderUri(const char* log_path, char* out, size_t size) {
    static const char hex[] = "0123456789ABCDEF";
    const char* prefix;
    size_t n, i, cut;
    int drive, unc;
    if (out == nullptr || size == 0) return 0;
    out[0] = '\0';
    if (log_path == nullptr || log_path[0] == '\0') return 0;
    drive = ((log_path[0] >= 'A' && log_path[0] <= 'Z') || (log_path[0] >= 'a' && log_path[0] <= 'z')) &&
            log_path[1] == ':' && (log_path[2] == '/' || log_path[2] == '\\');
    unc = log_path[0] == '\\' && log_path[1] == '\\';
    if (!drive && !unc && log_path[0] != '/') return 0;
    cut = 0;
    for (i = 0; log_path[i] != '\0'; ++i)
        if (log_path[i] == '/' || log_path[i] == '\\') cut = i + 1;
    if (cut == 0) return 0;
    prefix = drive ? "file:///" : unc ? "file:" : "file://";
    n = std::strlen(prefix);
    if (n >= size) return 0;
    std::memcpy(out, prefix, n);
    for (i = 0; i < cut; ++i) {
        unsigned char c = static_cast<unsigned char>(log_path[i]);
        int plain;
        if ((drive || unc) && c == '\\') c = '/';
        plain = UriBytePlain(c, drive, i);
        if (size - n <= (plain ? 1u : 3u)) {
            out[0] = '\0';
            return 0;
        }
        if (plain) {
            out[n++] = static_cast<char>(c);
        } else {
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        }
    }
    out[n] = '\0';
    return 1;
}

int EngineMenuAboutNoticeCount(void) { return kNoticeCount; }

int EngineMenuAboutNotice(int row, const char** name, const char** license) {
    if (row < 0 || row >= kNoticeCount) return 0;
    if (name != nullptr) *name = kNotices[row].name;
    if (license != nullptr) *license = kNotices[row].license;
    return 1;
}

#ifndef ENGINE_MENU_PURE_TEST

#include "common/utilities/common.h"
#include "imgui.h"
#include "nx/gpu/vk/engine_menu_game.h"
#include "nx/gpu/vk/md3/md3_theme.h"
#include "nx/gpu/vk/md3/md3_widgets.h"
// build_info.h, log.h and overlay.h hold C functions and have no extern "C" guard: a C++ unit needs the block.
extern "C" {
#include "common/utilities/build_info.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/overlay.h"
}

namespace {

// The sizes and gaps of the A2 mockup, pixels at 1080p.
constexpr float kLogoSizePx = 96.0f;
constexpr float kLogoCornerPx = 24.0f;
constexpr float kHeroCornerPx = 28.0f;
constexpr float kHeroPaddingXPx = 24.0f;
constexpr float kHeroPaddingYPx = 20.0f;
constexpr float kHeroGapPx = 14.0f;
constexpr float kChipGapPx = 4.0f;
constexpr float kColumnGapPx = 10.0f;
constexpr float kButtonGapPx = 8.0f;
// The vertical padding of md3::Chip around its text, for the header band's vertical centering.
constexpr float kChipPadYPx = 5.0f;

constexpr int kChipMax = 96;
constexpr int kCopyMax = 1024;
// 16 hex digits and the 0 after them.
constexpr int kTitleIdMax = 17;
constexpr size_t kLogPathMax = 1400;
constexpr size_t kLogUriMax = 3608;

const char* const kCopyLabel = "Copy build info";
const char* const kOpenLogLabel = "Open log folder";
const char* const kLicenseTitle = "License";
const char* const kNoticesTitle = "Third-party notices";
const char* const kGameTitle = "Game";
const char* const kLicenseText =
    "GPL-3.0-or-later. Not affiliated with Nintendo, The Pokémon Company or Game Freak. You need your own copy of the "
    "game.";

// The notices' card is closed at the start, and after the engine menu's context is made again.
bool g_notices_open;

void CopyTrimmed(const char* begin, const char* end, char* out, size_t size) {
    size_t len;
    if (out == nullptr || size == 0) return;
    while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
    len = static_cast<size_t>(end - begin);
    if (len >= size) len = size - 1;
    if (len != 0) std::memcpy(out, begin, len);
    out[len] = '\0';
}

// The build line "<program> <branch> <commit> (<compiler>, <OS> <arch>)": the last two words before the parenthesis,
// the compiler, and the OS with the architecture. A missing part is "".
void SplitBuildLine(const char* line, char* branch_commit, size_t branch_size, char* compiler, size_t compiler_size,
                    char* os_arch, size_t os_size) {
    const char* open;
    const char* close;
    const char* end;
    const char* comma;
    if (branch_commit != nullptr && branch_size != 0) branch_commit[0] = '\0';
    if (compiler != nullptr && compiler_size != 0) compiler[0] = '\0';
    if (os_arch != nullptr && os_size != 0) os_arch[0] = '\0';
    if (line == nullptr) return;
    open = std::strchr(line, '(');
    if (open == nullptr) {
        CopyTrimmed(line, line + std::strlen(line), branch_commit, branch_size);
        return;
    }
    end = open;
    while (end > line && end[-1] == ' ') --end;
    {
        const char* commit_start = end;
        const char* branch_start;
        while (commit_start > line && commit_start[-1] != ' ') --commit_start;
        branch_start = commit_start;
        while (branch_start > line && branch_start[-1] == ' ') --branch_start;
        while (branch_start > line && branch_start[-1] != ' ') --branch_start;
        CopyTrimmed(branch_start, end, branch_commit, branch_size);
    }
    close = std::strchr(open, ')');
    if (close == nullptr) close = line + std::strlen(line);
    comma = std::strstr(open + 1, ", ");
    if (comma != nullptr && comma < close) {
        CopyTrimmed(open + 1, comma, compiler, compiler_size);
        CopyTrimmed(comma + 2, close, os_arch, os_size);
    } else {
        CopyTrimmed(open + 1, close, compiler, compiler_size);
    }
}

void CopyTitleId(unsigned long long id, char* out, size_t size) {
    if (id != 0)
        EngineMenuGameTitleId(id, out, size);
    else
        std::snprintf(out, size, "%s", kUnknown);
}

void DrawHero() {
    const md3::Theme& theme = md3::CurrentTheme();
    const float s = theme.scale;
    const float logo = kLogoSizePx * s;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, md3::ToImU32(theme.scheme.secondary_container));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, kHeroCornerPx * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kHeroPaddingXPx * s, kHeroPaddingYPx * s));
    ImGui::BeginChild("##about_hero", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding |
                          ImGuiChildFlags_NavFlattened);
    {
        const ImVec2 logo_min = ImGui::GetCursorScreenPos();
        const unsigned long long texture = imgui_about_logo_texture();
        char branch_commit[kChipMax];
        char compiler[kChipMax];
        char os_arch[kChipMax];
        ImGui::Dummy(ImVec2(logo, logo));
        if (texture != 0) {
            const ImTextureRef ref(static_cast<ImTextureID>(texture));
            ImGui::GetWindowDrawList()->AddImageRounded(
                ref, logo_min, ImVec2(logo_min.x + logo, logo_min.y + logo), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                IM_COL32_WHITE, kLogoCornerPx * s);
        }
        ImGui::SameLine(0.0f, kHeroGapPx * s);
        // Center the name and the chips vertically with the logo.
        const float text_height =
            theme.title_large + ImGui::GetStyle().ItemSpacing.y + theme.body_medium + 2.0f * kChipPadYPx * s;
        if (logo > text_height)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (logo - text_height) * 0.5f);
        ImGui::BeginGroup();
        md3::PushFontSize(md3::kTitleLargePx);
        ImGui::PushStyleColor(ImGuiCol_Text, md3::ToImU32(theme.scheme.on_secondary_container));
        ImGui::TextUnformatted(SNX_PROGRAM_NAME);
        ImGui::PopStyleColor();
        ImGui::PopFont();
        SplitBuildLine(snx_build_info(), branch_commit, sizeof branch_commit, compiler, sizeof compiler, os_arch,
                       sizeof os_arch);
        md3::Chip(TextOrUnknown(branch_commit));
        ImGui::SameLine(0.0f, kChipGapPx * s);
        md3::Chip(TextOrUnknown(compiler));
        ImGui::SameLine(0.0f, kChipGapPx * s);
        md3::Chip(TextOrUnknown(os_arch));
        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void DrawInfoRow(const char* label, const char* value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    md3::BodyText(label);
    ImGui::TableNextColumn();
    md3::BodyText(TextOrUnknown(value));
}

float DrawGameCard() {
    EngineMenuGameCard game{};
    char title_id[kTitleIdMax];
    EngineMenuGameCardLoad(&game);
    CopyTitleId(game.title_id, title_id, sizeof title_id);
    md3::CardBegin("##about_game");
    md3::SectionTitle(kGameTitle);
    const float s = md3::CurrentTheme().scale;
    md3::PushFontSize(md3::kBodyMediumPx);
    const float label_width = ImGui::CalcTextSize("Title ID").x + kColumnGapPx * s;
    ImGui::PopFont();
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::BeginTable("##about_game_rows", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed, label_width);
        ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
        DrawInfoRow("Title", game.title);
        DrawInfoRow("Version", game.version);
        DrawInfoRow("Title ID", title_id);
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    md3::CardEnd();
    return ImGui::GetItemRectSize().y;
}

void DrawLicenseCard(float game_height) {
    const float s = md3::CurrentTheme().scale;
    const float inner = game_height - 2.0f * md3::kCardPaddingPx * s;
    md3::CardBegin("##about_license");
    const float start = ImGui::GetCursorPosY();
    md3::SectionTitle(kLicenseTitle);
    md3::BodyText(kLicenseText);
    const float extra = inner - (ImGui::GetCursorPosY() - start);
    if (extra > 0.0f) ImGui::Dummy(ImVec2(0.0f, extra));
    md3::CardEnd();
}

void DrawColumns() {
    const float s = md3::CurrentTheme().scale;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(kColumnGapPx * 0.5f * s, 0.0f));
    if (ImGui::BeginTable("##about_columns", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        const float game_height = DrawGameCard();
        ImGui::TableNextColumn();
        DrawLicenseCard(game_height);
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
}

void DrawNoticesCard() {
    md3::CardBegin("##about_notices");
    md3::ExpandHeader("##about_notices_header", kNoticesTitle, &g_notices_open);
    if (g_notices_open && ImGui::BeginTable("##about_notice_rows", 2, ImGuiTableFlags_SizingStretchProp)) {
        const md3::Theme& theme = md3::CurrentTheme();
        const int count = EngineMenuAboutNoticeCount();
        for (int i = 0; i < count; ++i) {
            const char* name = nullptr;
            const char* license = nullptr;
            if (!EngineMenuAboutNotice(i, &name, &license)) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            md3::PushFontSize(md3::kBodyMediumPx);
            ImGui::PushStyleColor(ImGuiCol_Text, md3::ToImU32(theme.scheme.on_surface_variant));
            ImGui::Selectable(name, false, ImGuiSelectableFlags_SpanAllColumns);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::TableNextColumn();
            md3::BodyText(license);
        }
        ImGui::EndTable();
    }
    md3::CardEnd();
}

void CopyBuildInfo() {
    EngineMenuGameCard game{};
    char title_id[kTitleIdMax];
    char text[kCopyMax];
    EngineMenuGameCardLoad(&game);
    CopyTitleId(game.title_id, title_id, sizeof title_id);
    EngineMenuAboutBuildInfo(snx_build_info(), game.title, game.version, title_id, text, sizeof text);
    overlay_about_request(OVERLAY_ABOUT_COPY, text);
}

void OpenLogFolder(const char* uri) {
    if (uri == nullptr || uri[0] == '\0') return;
    overlay_about_request(OVERLAY_ABOUT_OPEN, uri);
}

void DrawButtons() {
    const float s = md3::CurrentTheme().scale;
    char path[kLogPathMax];
    char uri[kLogUriMax] = {};
    const bool log_ready = imgui_about_log_path(path, sizeof path) != 0 &&
                           EngineMenuAboutLogFolderUri(path, uri, sizeof uri) != 0;
    if (md3::Button("##about_copy", kCopyLabel, md3::ButtonKind::Filled)) CopyBuildInfo();
    ImGui::SameLine(0.0f, kButtonGapPx * s);
    ImGui::BeginDisabled(!log_ready);
    if (md3::Button("##about_open_log", kOpenLogLabel, md3::ButtonKind::Outlined)) OpenLogFolder(uri);
    ImGui::EndDisabled();
}

} // namespace

void EngineMenuAboutReset(void) { g_notices_open = false; }

void EngineMenuDrawAboutPage(void) {
    DrawHero();
    ImGui::Spacing();
    DrawColumns();
    ImGui::Spacing();
    DrawNoticesCard();
    ImGui::Spacing();
    DrawButtons();
}

#endif // ENGINE_MENU_PURE_TEST
