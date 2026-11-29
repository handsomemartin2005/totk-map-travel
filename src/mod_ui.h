#pragma once

#include <cstdio>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#include "ui/binds_page.h"

extern "C" {
#include "cfg.h"
#include "input.h"
#include "input_map.h"
int mod_ui_visible(void);
unsigned mod_estimated_landing_distance(void);
}

static void mod_ui_glyphs(ImFontGlyphRangesBuilder &builder) {
    builder.AddText("地图 传送到此处 确认 取消 当前地图层没有可用高度 返回 未能落地，已返回出发点 已传送到附近落点 此处高度未知，可能降落在附近 此处无可用高度，传送到米外 标点上空 此处是空中，传送后会下落 空中传送 □ × ○ △ 鼠标左键 鼠标右键 鼠标中键 未绑定");
}
static int mod_overlay_active() { return mod_ui_visible(); }

static const char *travel_pad_label(int pad, int prompts) {
    static const char *labels[] = {nullptr, "A", "B", "X", "Y", "×", "○", "□", "△"};
    const int label = input_pad_label(pad);
    if (label >= PAD_LABEL_CROSS && label <= PAD_LABEL_TRIANGLE) return labels[label];
    if (pad >= PAD_SOUTH && pad <= PAD_NORTH) {
        static const char *face_labels[][4] = {
            {"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}, {"×", "○", "□", "△"}
        };
        if (prompts >= PROMPTS_NINTENDO && prompts <= PROMPTS_PLAYSTATION)
            return face_labels[prompts][pad - PAD_SOUTH];
    }
    if (label > PAD_LABEL_NONE && label < PAD_LABEL_CROSS) return labels[label];
    return binds_pad_label(pad);
}

static const char *travel_button_label(const InputMap &bindings, int layout, int prompts, int action) {
    uint8_t button;
    if (prompts != PROMPTS_PC && input_map_pads_of(&bindings, action, layout, &button, 1))
        return travel_pad_label(button, prompts);
    if (input_map_keys_of(&bindings, action, &button, 1)) {
        if (button == KEY_MOUSE_L) return "鼠标左键";
        if (button == KEY_MOUSE_R) return "鼠标右键";
        if (button == KEY_MOUSE_M) return "鼠标中键";
        if (const char *key = input_key_name(button)) return key;
    }
    if (input_map_pads_of(&bindings, action, layout, &button, 1))
        return travel_pad_label(button, prompts);
    return "未绑定";
}

static void mod_ui_draw(unsigned width, unsigned height, float scale) {
    int state = mod_ui_visible();
    if (state) {
        const bool offer = state == 1 || state == 5;
        const bool recovered = state == 6;
        const bool nearby = state == 7;
        char estimate[128] = "此处高度未知，可能降落在附近";
        if (state == 8) {
            unsigned distance = mod_estimated_landing_distance();
            if (distance) snprintf(estimate, sizeof estimate, "此处无可用高度，传送到 %u 米外？", distance);
        }
        InputMap bindings;
        input_map_snapshot(&bindings);
        const char *layout_setting = cfg_get("TOTK_PAD_LAYOUT");
        int layout = input_pad_layout();
        if (layout < 0) layout = input_pad_layout_pick(layout_setting, false);
        const int prompts = input_prompts_pick(cfg_get("TOTK_PROMPTS"), layout_setting);
        char offer_text[128], controls[256] = {};
        const char *travel = travel_button_label(bindings, layout, prompts, B_Y);
        const char *accept = travel_button_label(bindings, layout, prompts, B_A);
        const char *cancel = travel_button_label(bindings, layout, prompts, B_B);
        snprintf(offer_text, sizeof offer_text, "%s  传送到此处", travel);
        if (state == 8)
            snprintf(controls, sizeof controls, "%s  附近落点    %s  标点上空    %s  取消", accept, travel, cancel);
        else if (state == 2 || state == 4)
            snprintf(controls, sizeof controls, "%s  %s      %s  取消", accept,
                     state == 4 ? "空中传送" : "确认", cancel);
        else if (!offer && !recovered && !nearby)
            snprintf(controls, sizeof controls, "%s  返回", cancel);
        const char *line1 = recovered ? "未能落地，已返回出发点"
                          : nearby ? "已传送到附近落点"
                          : offer ? offer_text
                          : state == 2 ? "传送到此处？"
                          : state == 4 ? "此处是空中，传送后会下落"
                          : state == 8 ? estimate
                                       : "当前地图层没有可用高度";
        const char *line2 = controls;
        ImFont *font = ImGui::GetFont();
        const float size = ImGui::GetFontSize() * 1.28f;
        const float padding = 12 * scale;
        const ImVec2 size1 = font->CalcTextSizeA(size, FLT_MAX, 0, line1);
        const ImVec2 size2 = *line2 ? font->CalcTextSizeA(size, FLT_MAX, 0, line2) : ImVec2(0, 0);
        const float w = fmaxf(size1.x, size2.x) + padding * 2;
        const float h = size1.y + size2.y + padding * 2;
        const float center_y = fminf(height * (offer ? 0.89f : 0.39f), height - h / 2 - padding);
        const ImVec2 center(width * 0.5f, center_y);
        const ImVec2 top(center.x - w / 2, center.y - h / 2);
        const ImVec2 bottom(top.x + w, top.y + h);
        ImDrawList *draw = ImGui::GetForegroundDrawList();
        draw->AddRectFilled(top, bottom, IM_COL32(24, 33, 42, 245), 6 * scale);
        draw->AddRect(top, bottom, IM_COL32(113, 191, 219, 230), 6 * scale);
        draw->AddText(font, size, ImVec2(center.x - size1.x / 2, top.y + padding), IM_COL32_WHITE, line1);
        if (*line2)
            draw->AddText(font, size, ImVec2(center.x - size2.x / 2, top.y + padding + size1.y),
                          IM_COL32(199, 233, 246, 255), line2);
    }
}
