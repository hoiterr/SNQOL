// SPDX-License-Identifier: MIT
#include "board_nav.h"

#include "hud_state.h"
#include "ui_art.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using ui_art::ChamferSpec;
using ui_art::DrawChamferedPanel;
using ui_art::DrawSkewedRibbon;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;

struct SettingsPalette {
    ImU32 bgRecessed = IM_COL32(10, 11, 14, 224);
    ImU32 bgCard = IM_COL32(18, 20, 24, 220);
    ImU32 bgRowFocus = IM_COL32(36, 32, 22, 232);
    ImU32 bgPill = IM_COL32(25, 27, 32, 228);
    ImU32 border = IM_COL32(238, 236, 228, 34);
    ImU32 borderStrong = IM_COL32(238, 236, 228, 72);
    ImU32 divider = IM_COL32(238, 236, 228, 20);
    ImU32 textPrimary = IM_COL32(244, 242, 236, 255);
    ImU32 textSecondary = IM_COL32(190, 188, 180, 244);
    ImU32 textMuted = IM_COL32(138, 137, 132, 232);
    ImU32 accent = IM_COL32(236, 184, 52, 255);     // Mission Amber
    ImU32 positive = IM_COL32(104, 204, 144, 255);   // Tactical Sage / ON
    ImU32 info = IM_COL32(124, 190, 224, 255);       // Industrial Cyan
    ImU32 warn = IM_COL32(235, 132, 46, 255);        // Steam conflict
    ImU32 danger = IM_COL32(228, 76, 68, 255);       // Duplicate binding
};

SettingsPalette PaletteForTheme(int colorTheme) noexcept {
    SettingsPalette p;
    if (colorTheme == 1) {
        // Colorblind-Safe (Okabe-Ito inspired: sky blue, amber gold, vermilion)
        p.accent = IM_COL32(230, 159, 0, 255);
        p.positive = IM_COL32(86, 180, 233, 255);
        p.info = IM_COL32(0, 158, 115, 255);
        p.warn = IM_COL32(240, 228, 66, 255);
        p.danger = IM_COL32(213, 94, 0, 255);
        p.bgRowFocus = IM_COL32(22, 34, 46, 235);
    } else if (colorTheme == 2) {
        // High-Contrast Snow (darker opaque chassis + sharper bone/amber contrast)
        p.bgRecessed = IM_COL32(6, 7, 10, 246);
        p.bgCard = IM_COL32(12, 14, 18, 244);
        p.bgRowFocus = IM_COL32(46, 38, 16, 248);
        p.bgPill = IM_COL32(20, 22, 28, 246);
        p.border = IM_COL32(255, 255, 255, 76);
        p.borderStrong = IM_COL32(255, 255, 255, 138);
        p.divider = IM_COL32(255, 255, 255, 42);
        p.textPrimary = IM_COL32(255, 255, 255, 255);
        p.textSecondary = IM_COL32(224, 224, 220, 255);
        p.textMuted = IM_COL32(174, 174, 170, 245);
        p.accent = IM_COL32(255, 204, 48, 255);
        p.positive = IM_COL32(82, 232, 146, 255);
        p.info = IM_COL32(110, 212, 255, 255);
    }
    return p;
}

std::string FitTextUtf8(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (text.empty() || maxWidth <= 4.0f || !font) return {};
    if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, text.c_str()).x <= maxWidth) return text;
    const char* ell = "...";
    const float ellW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, ell).x;
    if (ellW >= maxWidth) return {};

    std::vector<size_t> bounds;
    bounds.reserve(text.size() + 1);
    bounds.push_back(0);
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t next = Utf8SafePrefixBytes(text, pos + 1);
        if (next > pos) {
            pos = next;
        } else {
            const unsigned char c = static_cast<unsigned char>(text[pos]);
            size_t step = 1;
            if ((c & 0xE0) == 0xC0) step = 2;
            else if ((c & 0xF0) == 0xE0) step = 3;
            else if ((c & 0xF8) == 0xF0) step = 4;
            if (pos + step > text.size()) break;
            const size_t verified = Utf8SafePrefixBytes(text, pos + step);
            if (verified <= pos) break;
            pos = verified;
        }
        bounds.push_back(pos);
    }

    size_t lo = 0;
    size_t hi = bounds.size() - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        const std::string cand = text.substr(0, bounds[mid]);
        if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, cand.c_str()).x + ellW <= maxWidth) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return bounds[lo] == 0 ? std::string{} : (text.substr(0, bounds[lo]) + ell);
}

void SyncSettingsScroll(SettingsNavState& st, int totalRows, int visibleRows) noexcept {
    if (totalRows <= 0) {
        st.rowIndex = 0;
        st.scrollOffset = 0;
        return;
    }
    st.rowIndex = std::clamp(st.rowIndex, 0, totalRows - 1);
    const int vis = std::max(1, visibleRows);
    const int maxScroll = std::max(0, totalRows - vis);
    st.scrollOffset = std::clamp(st.scrollOffset, 0, maxScroll);
    if (st.rowIndex < st.scrollOffset) {
        st.scrollOffset = st.rowIndex;
    } else if (st.rowIndex >= st.scrollOffset + vis) {
        st.scrollOffset = st.rowIndex - vis + 1;
    }
    st.scrollOffset = std::clamp(st.scrollOffset, 0, maxScroll);
}

int ComputeDisplayScroll(int rowIndex, int storedScroll, int totalRows, int visibleRows) noexcept {
    if (totalRows <= 0) return 0;
    const int vis = std::max(1, visibleRows);
    const int maxScroll = std::max(0, totalRows - vis);
    int scroll = std::clamp(storedScroll, 0, maxScroll);
    const int row = std::clamp(rowIndex, 0, totalRows - 1);
    if (row < scroll) scroll = row;
    else if (row >= scroll + vis) scroll = row - vis + 1;
    return std::clamp(scroll, 0, maxScroll);
}

float NormalizedFieldProgress(const Config& cfg, const ConfigFieldDesc& field) noexcept {
    const float span = field.maxVal - field.minVal;
    if (span <= 1e-6f) return 0.0f;
    float cur = field.minVal;
    if (field.kind == ConfigFieldKind::Int && field.getInt) {
        cur = static_cast<float>(field.getInt(cfg));
    } else if (field.kind == ConfigFieldKind::Float && field.getFloat) {
        cur = field.getFloat(cfg);
    }
    return std::clamp((cur - field.minVal) / span, 0.0f, 1.0f);
}

}  // namespace

const char* BoardTabName(int tab) noexcept {
    switch (std::clamp(tab, 0, kBoardTabCount - 1)) {
        case kBoardTabCargoGrid: return "Cargo Grid";
        case kBoardTabMissions: return "Missions";
        case kBoardTabFleet: return "Fleet";
        case kBoardTabLegend: return "Legend & Keys";
        case kBoardTabSettings: return "Settings";
    }
    return "Cargo Grid";
}

const char* MissionFilterLabel(MissionFilter filter) noexcept {
    switch (filter) {
        case MissionFilter::All: return "All";
        case MissionFilter::PickedUp: return "Picked Up";
        case MissionFilter::Ready: return "Ready";
        case MissionFilter::Locked: return "Locked";
    }
    return "All";
}

bool IsBindableHotkeyVk(int vk) noexcept {
    if (vk <= 0 || vk > 0xFF) return false;
    // Reject mouse buttons (VK_LBUTTON..VK_XBUTTON2)
    if (vk >= 0x01 && vk <= 0x06) return false;
    // Reject standalone modifier / system keys (Shift, Ctrl, Alt, Win, Escape)
    switch (vk) {
        case 0x10:  // VK_SHIFT
        case 0x11:  // VK_CONTROL
        case 0x12:  // VK_MENU (Alt)
        case 0x1B:  // VK_ESCAPE
        case 0x5B:  // VK_LWIN
        case 0x5C:  // VK_RWIN
        case 0xA0:  // VK_LSHIFT
        case 0xA1:  // VK_RSHIFT
        case 0xA2:  // VK_LCONTROL
        case 0xA3:  // VK_RCONTROL
        case 0xA4:  // VK_LMENU
        case 0xA5:  // VK_RMENU
            return false;
        default:
            return true;
    }
}

const ConfigFieldDesc* GetSelectedSettingsField(const BoardNavState& nav) {
    const int catIdx = std::clamp(nav.settings.categoryIndex, 0, kConfigCategoryCount - 1);
    const auto fields = GetConfigFieldsForCategory(static_cast<ConfigCategory>(catIdx));
    if (fields.empty()) return nullptr;
    const int rowIdx = std::clamp(nav.settings.rowIndex, 0, static_cast<int>(fields.size()) - 1);
    return fields[static_cast<size_t>(rowIdx)];
}

void OpenSettingsBoardTab(BoardNavState& nav, Config& cfg) {
    cfg.showLogisticsBoard = true;
    cfg.boardTab = kBoardTabSettings;
    nav.settings.capturingHotkey = false;
    nav.settings.categoryIndex =
        std::clamp(nav.settings.categoryIndex, 0, kConfigCategoryCount - 1);
    const auto fields =
        GetConfigFieldsForCategory(static_cast<ConfigCategory>(nav.settings.categoryIndex));
    SyncSettingsScroll(nav.settings, static_cast<int>(fields.size()), 9);
    nav.selectedRow = nav.settings.rowIndex;
}

BoardActionResult HandleBoardKeyAction(BoardNavState& nav, Config& cfg, BoardKeyAction action,
                                       int capturedVk, int maxRowsForCurrentTab,
                                       int visibleSettingsRows) {
    BoardActionResult res;
    if (action == BoardKeyAction::None) return res;

    cfg.boardTab = std::clamp(cfg.boardTab, 0, kBoardTabCount - 1);
    nav.settings.categoryIndex =
        std::clamp(nav.settings.categoryIndex, 0, kConfigCategoryCount - 1);

    // -------------------------------------------------------------------------
    // Hotkey capture modal sub-state (Settings tab only)
    // -------------------------------------------------------------------------
    if (nav.settings.capturingHotkey) {
        if (cfg.boardTab != kBoardTabSettings) {
            nav.settings.capturingHotkey = false;
        } else {
            const ConfigFieldDesc* field = GetSelectedSettingsField(nav);
            if (!field || field->kind != ConfigFieldKind::Hotkey || !field->setInt) {
                nav.settings.capturingHotkey = false;
                res.handled = true;
                return res;
            }
            if (action == BoardKeyAction::Escape ||
                (action == BoardKeyAction::CaptureKey && capturedVk == 0x1B)) {
                nav.settings.capturingHotkey = false;
                res.handled = true;
                res.toastText = "Rebind cancelled";
                return res;
            }
            if (action == BoardKeyAction::UnbindHotkey) {
                const int prev = field->getInt ? field->getInt(cfg) : 0;
                field->setInt(cfg, 0);
                nav.settings.capturingHotkey = false;
                res.handled = true;
                if (prev != 0) {
                    nav.settings.dirtyConfig = true;
                    res.configChanged = true;
                }
                res.toastText = std::string(field->label) + ": UNBOUND";
                return res;
            }
            if (action == BoardKeyAction::CaptureKey) {
                res.handled = true;
                if (!IsBindableHotkeyVk(capturedVk)) {
                    // Ignore standalone modifier / invalid key; keep capturing cleanly.
                    return res;
                }
                const int prev = field->getInt ? field->getInt(cfg) : 0;
                field->setInt(cfg, capturedVk);
                nav.settings.capturingHotkey = false;
                if (prev != capturedVk) {
                    nav.settings.dirtyConfig = true;
                    res.configChanged = true;
                }
                res.toastText =
                    std::string(field->label) + ": " + FormatConfigValue(cfg, *field);
                return res;
            }
            // Swallow other navigation keys while waiting for the new hotkey binding.
            res.handled = true;
            return res;
        }
    }

    // -------------------------------------------------------------------------
    // Global board actions (Esc closes, '[' / ']' switch tabs)
    // -------------------------------------------------------------------------
    if (action == BoardKeyAction::Escape) {
        res.handled = true;
        res.closeRequested = true;
        return res;
    }
    if (action == BoardKeyAction::BoardNextTab) {
        cfg.boardTab = (cfg.boardTab + 1) % kBoardTabCount;
        nav.boardPage = 0;
        nav.selectedRow = (cfg.boardTab == kBoardTabSettings) ? nav.settings.rowIndex : 0;
        nav.settings.capturingHotkey = false;
        res.handled = true;
        res.tabChanged = true;
        res.toastText = std::string("Board: ") + BoardTabName(cfg.boardTab);
        return res;
    }
    if (action == BoardKeyAction::BoardPrevTab) {
        cfg.boardTab = (cfg.boardTab + kBoardTabCount - 1) % kBoardTabCount;
        nav.boardPage = 0;
        nav.selectedRow = (cfg.boardTab == kBoardTabSettings) ? nav.settings.rowIndex : 0;
        nav.settings.capturingHotkey = false;
        res.handled = true;
        res.tabChanged = true;
        res.toastText = std::string("Board: ") + BoardTabName(cfg.boardTab);
        return res;
    }

    // -------------------------------------------------------------------------
    // Settings Tab (Tab 4)
    // -------------------------------------------------------------------------
    if (cfg.boardTab == kBoardTabSettings) {
        auto switchCategory = [&](int nextCat) {
            const int clamped = ((nextCat % kConfigCategoryCount) + kConfigCategoryCount) %
                                kConfigCategoryCount;
            nav.settings.categoryIndex = clamped;
            nav.settings.rowIndex = 0;
            nav.settings.scrollOffset = 0;
            nav.selectedRow = 0;
            res.handled = true;
            res.toastText = std::string("Settings: ") +
                            ConfigCategoryName(static_cast<ConfigCategory>(clamped));
        };

        switch (action) {
            case BoardKeyAction::TabNext:
            case BoardKeyAction::CategoryNext:
                switchCategory(nav.settings.categoryIndex + 1);
                return res;
            case BoardKeyAction::TabPrev:
            case BoardKeyAction::CategoryPrev:
                switchCategory(nav.settings.categoryIndex - 1);
                return res;
            case BoardKeyAction::SelectCategory1:
                switchCategory(0);
                return res;
            case BoardKeyAction::SelectCategory2:
                switchCategory(1);
                return res;
            case BoardKeyAction::SelectCategory3:
                switchCategory(2);
                return res;
            case BoardKeyAction::SelectCategory4:
                switchCategory(3);
                return res;
            case BoardKeyAction::SelectCategory5:
                switchCategory(4);
                return res;
            case BoardKeyAction::SelectCategory6:
                switchCategory(5);
                return res;
            default:
                break;
        }

        const auto fields = GetConfigFieldsForCategory(
            static_cast<ConfigCategory>(nav.settings.categoryIndex));
        const int totalRows = static_cast<int>(fields.size());
        if (totalRows <= 0) return res;

        SyncSettingsScroll(nav.settings, totalRows, visibleSettingsRows);
        const ConfigFieldDesc* curField = fields[static_cast<size_t>(nav.settings.rowIndex)];
        const int pageStep = std::max(1, visibleSettingsRows - 1);

        switch (action) {
            case BoardKeyAction::Up:
                nav.settings.rowIndex = (nav.settings.rowIndex + totalRows - 1) % totalRows;
                SyncSettingsScroll(nav.settings, totalRows, visibleSettingsRows);
                nav.selectedRow = nav.settings.rowIndex;
                res.handled = true;
                return res;

            case BoardKeyAction::Down:
                nav.settings.rowIndex = (nav.settings.rowIndex + 1) % totalRows;
                SyncSettingsScroll(nav.settings, totalRows, visibleSettingsRows);
                nav.selectedRow = nav.settings.rowIndex;
                res.handled = true;
                return res;

            case BoardKeyAction::PageUp:
                nav.settings.rowIndex = std::max(0, nav.settings.rowIndex - pageStep);
                SyncSettingsScroll(nav.settings, totalRows, visibleSettingsRows);
                nav.selectedRow = nav.settings.rowIndex;
                res.handled = true;
                return res;

            case BoardKeyAction::PageDown:
                nav.settings.rowIndex = std::min(totalRows - 1, nav.settings.rowIndex + pageStep);
                SyncSettingsScroll(nav.settings, totalRows, visibleSettingsRows);
                nav.selectedRow = nav.settings.rowIndex;
                res.handled = true;
                return res;

            case BoardKeyAction::Left:
            case BoardKeyAction::Right: {
                const int dir = (action == BoardKeyAction::Right) ? 1 : -1;
                res.handled = true;
                if (StepConfigValue(cfg, *curField, dir)) {
                    nav.settings.dirtyConfig = true;
                    res.configChanged = true;
                    res.toastText =
                        std::string(curField->label) + ": " + FormatConfigValue(cfg, *curField);
                }
                return res;
            }

            case BoardKeyAction::Enter: {
                res.handled = true;
                if (curField->kind == ConfigFieldKind::Hotkey) {
                    nav.settings.capturingHotkey = true;
                    res.toastText = "Press key for " + std::string(curField->label) +
                                    " (Esc cancels)";
                } else if (curField->kind == ConfigFieldKind::Bool ||
                           curField->kind == ConfigFieldKind::Enum) {
                    if (StepConfigValue(cfg, *curField, 1)) {
                        nav.settings.dirtyConfig = true;
                        res.configChanged = true;
                        res.toastText = std::string(curField->label) + ": " +
                                        FormatConfigValue(cfg, *curField);
                    }
                } else {
                    if (ResetConfigFieldToDefault(cfg, *curField)) {
                        nav.settings.dirtyConfig = true;
                        res.configChanged = true;
                        res.toastText = std::string(curField->label) + " reset: " +
                                        FormatConfigValue(cfg, *curField);
                    }
                }
                return res;
            }

            case BoardKeyAction::Backspace: {
                res.handled = true;
                if (ResetConfigFieldToDefault(cfg, *curField)) {
                    nav.settings.dirtyConfig = true;
                    res.configChanged = true;
                    res.toastText = std::string(curField->label) + " default: " +
                                    FormatConfigValue(cfg, *curField);
                }
                return res;
            }

            case BoardKeyAction::UnbindHotkey: {
                res.handled = true;
                if (curField->kind == ConfigFieldKind::Hotkey && curField->setInt) {
                    const int prev = curField->getInt ? curField->getInt(cfg) : 0;
                    if (prev != 0) {
                        curField->setInt(cfg, 0);
                        nav.settings.dirtyConfig = true;
                        res.configChanged = true;
                    }
                    res.toastText = std::string(curField->label) + ": UNBOUND";
                }
                return res;
            }

            case BoardKeyAction::ResetCategory: {
                res.handled = true;
                bool anyChanged = false;
                for (const ConfigFieldDesc* f : fields) {
                    if (ResetConfigFieldToDefault(cfg, *f)) anyChanged = true;
                }
                if (anyChanged) {
                    nav.settings.dirtyConfig = true;
                    res.configChanged = true;
                    res.toastText =
                        std::string("Reset ") +
                        ConfigCategoryName(static_cast<ConfigCategory>(nav.settings.categoryIndex));
                }
                return res;
            }

            default:
                return res;
        }
    }

    // -------------------------------------------------------------------------
    // Missions Tab (Tab 1): Mission filter cycling + row selection cursor
    // -------------------------------------------------------------------------
    if (cfg.boardTab == kBoardTabMissions) {
        if (action == BoardKeyAction::CycleFilter || action == BoardKeyAction::TabNext) {
            const int cur = static_cast<int>(nav.missionFilter);
            nav.missionFilter = static_cast<MissionFilter>((cur + 1) % kMissionFilterCount);
            nav.selectedRow = 0;
            nav.boardPage = 0;
            res.handled = true;
            res.filterChanged = true;
            res.toastText = std::string("Missions Filter: ") +
                            MissionFilterLabel(nav.missionFilter);
            return res;
        }
        if (action == BoardKeyAction::TabPrev) {
            const int cur = static_cast<int>(nav.missionFilter);
            nav.missionFilter =
                static_cast<MissionFilter>((cur + kMissionFilterCount - 1) % kMissionFilterCount);
            nav.selectedRow = 0;
            nav.boardPage = 0;
            res.handled = true;
            res.filterChanged = true;
            res.toastText = std::string("Missions Filter: ") +
                            MissionFilterLabel(nav.missionFilter);
            return res;
        }
        if (action == BoardKeyAction::Backspace && nav.missionFilter != MissionFilter::All) {
            nav.missionFilter = MissionFilter::All;
            nav.selectedRow = 0;
            nav.boardPage = 0;
            res.handled = true;
            res.filterChanged = true;
            res.toastText = "Missions Filter: All";
            return res;
        }
    } else {
        // On Cargo Grid / Fleet / Legend, Tab cycles board tabs cleanly.
        if (action == BoardKeyAction::TabNext) {
            return HandleBoardKeyAction(nav, cfg, BoardKeyAction::BoardNextTab, capturedVk,
                                        maxRowsForCurrentTab, visibleSettingsRows);
        }
        if (action == BoardKeyAction::TabPrev) {
            return HandleBoardKeyAction(nav, cfg, BoardKeyAction::BoardPrevTab, capturedVk,
                                        maxRowsForCurrentTab, visibleSettingsRows);
        }
    }

    // -------------------------------------------------------------------------
    // Row & Page cursor for Cargo Grid / Missions / Fleet / Legend tabs
    // -------------------------------------------------------------------------
    switch (action) {
        case BoardKeyAction::Up:
            if (maxRowsForCurrentTab > 0) {
                nav.selectedRow =
                    std::clamp(nav.selectedRow, 0, maxRowsForCurrentTab - 1);
                nav.selectedRow = (nav.selectedRow > 0) ? (nav.selectedRow - 1) : 0;
            } else {
                nav.selectedRow = std::max(0, nav.selectedRow - 1);
            }
            res.handled = true;
            return res;

        case BoardKeyAction::Down:
            if (maxRowsForCurrentTab > 0) {
                nav.selectedRow =
                    std::clamp(nav.selectedRow + 1, 0, maxRowsForCurrentTab - 1);
            } else {
                ++nav.selectedRow;
            }
            res.handled = true;
            return res;

        case BoardKeyAction::PageUp:
        case BoardKeyAction::Left:
            nav.boardPage = std::max(0, nav.boardPage - 1);
            res.handled = true;
            return res;

        case BoardKeyAction::PageDown:
        case BoardKeyAction::Right:
            ++nav.boardPage;
            res.handled = true;
            return res;

        default:
            return res;
    }
}

void DrawSettingsBoardTab(ImDrawList* dl, const ImVec2& bodyMin, const ImVec2& bodyMax,
                          Config& cfg, const BoardNavState& nav, const UiFonts& fonts,
                          float uiScale, ImTextureID atlasTex) {
    if (!dl || bodyMax.x <= bodyMin.x + 60.0f || bodyMax.y <= bodyMin.y + 60.0f) return;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    if (!fReg || !fBold || !fSmall) return;

    const float s = std::clamp(std::isfinite(uiScale) ? uiScale : 1.0f, 0.70f, 1.75f);
    const float baseReg = (fReg->FontSize > 1.0f) ? fReg->FontSize : 18.0f;
    const float baseBold = (fBold->FontSize > 1.0f) ? fBold->FontSize : baseReg;
    const float baseSmall = (fSmall->FontSize > 1.0f) ? fSmall->FontSize : baseReg * 0.85f;
    const float scaleClamp = std::min(s, 1.25f);
    const float szHead = std::clamp(baseBold * 0.74f * scaleClamp, 13.0f, 22.0f);
    const float szRow = std::clamp(baseReg * 0.78f * scaleClamp, 12.5f, 20.0f);
    const float szSub = std::clamp(baseSmall * 0.76f * scaleClamp, 11.5f, 17.5f);

    const SettingsPalette pal = PaletteForTheme(cfg.colorTheme);
    const ImGuiIO& io = ImGui::GetIO();
    const float totalW = bodyMax.x - bodyMin.x;

    const int activeCatIdx = std::clamp(nav.settings.categoryIndex, 0, kConfigCategoryCount - 1);
    const auto activeCat = static_cast<ConfigCategory>(activeCatIdx);
    const auto fields = GetConfigFieldsForCategory(activeCat);
    const int totalRows = static_cast<int>(fields.size());
    const int focusedRow =
        totalRows > 0 ? std::clamp(nav.settings.rowIndex, 0, totalRows - 1) : 0;
    const ConfigFieldDesc* focusedField =
        totalRows > 0 ? fields[static_cast<size_t>(focusedRow)] : nullptr;

    // -------------------------------------------------------------------------
    // Reserve bottom legend bar and selected-setting description strip
    // -------------------------------------------------------------------------
    const float legendH = std::max(28.0f, szSub + 12.0f);
    const float descH = std::max(40.0f, szSub * 2.0f + 14.0f);
    const float gap = 8.0f;
    const float splitBottom = std::max(bodyMin.y + 80.0f, bodyMax.y - legendH - descH - gap * 2.0f);

    const float leftW = std::clamp(totalW * 0.255f, 185.0f, 265.0f);
    const float colGap = 14.0f;
    const float leftX0 = bodyMin.x;
    const float leftX1 = std::min(bodyMax.x - 160.0f, leftX0 + leftW);
    const float rightX0 = leftX1 + colGap;
    const float rightX1 = bodyMax.x;

    // -------------------------------------------------------------------------
    // Left Column: 6 Settings Categories (1..6 / Tab)
    // -------------------------------------------------------------------------
    {
        float cy = bodyMin.y;
        dl->AddText(fBold, szSub, ImVec2(leftX0 + 2.0f, cy), pal.accent, "CATEGORIES  [1-6 / TAB]");
        cy += szSub + 8.0f;

        const float availCatH = std::max(120.0f, splitBottom - cy);
        const float catH = std::clamp((availCatH - 72.0f) / static_cast<float>(kConfigCategoryCount),
                                      30.0f, 44.0f);

        for (int ci = 0; ci < kConfigCategoryCount; ++ci) {
            if (cy + catH > splitBottom + 2.0f) break;
            const auto cat = static_cast<ConfigCategory>(ci);
            const bool isSel = (ci == activeCatIdx);
            const ImVec2 cmin(leftX0, cy);
            const ImVec2 cmax(leftX1, cy + catH - 4.0f);

            if (isSel) {
                DrawSkewedRibbon(dl, cmin, cmax, 3.5f, ScaleAlpha(pal.accent, 0.24f),
                                 ScaleAlpha(pal.accent, 0.12f), ScaleAlpha(pal.accent, 0.80f),
                                 atlasTex, ScaleAlpha(pal.accent, 0.10f));
                dl->AddRectFilled(ImVec2(cmin.x, cmin.y + 2.0f), ImVec2(cmin.x + 3.2f, cmax.y - 2.0f),
                                  pal.accent, 1.0f);
            } else {
                dl->AddRectFilled(cmin, cmax, pal.bgCard, 3.0f);
                dl->AddRect(cmin, cmax, pal.border, 3.0f, 0, 1.0f);
            }

            // Number keycap [1]..[6]
            char numBuf[4];
            std::snprintf(numBuf, sizeof(numBuf), "%d", ci + 1);
            const float capSide = std::max(18.0f, szSub + 5.0f);
            const ImVec2 k0(cmin.x + 8.0f, (cmin.y + cmax.y - capSide) * 0.5f);
            const ImVec2 k1(k0.x + capSide, k0.y + capSide);
            dl->AddRectFilled(k0, k1, isSel ? pal.accent : pal.bgRecessed, 2.5f);
            dl->AddRect(k0, k1, isSel ? pal.accent : pal.borderStrong, 2.5f, 0, 1.0f);
            const ImVec2 ns = fBold->CalcTextSizeA(szSub, 30.0f, 0.0f, numBuf);
            dl->AddText(fBold, szSub,
                        ImVec2(k0.x + (capSide - ns.x) * 0.5f, k0.y + (capSide - ns.y) * 0.5f),
                        isSel ? IM_COL32(12, 13, 16, 255) : pal.textSecondary, numBuf);

            // Count badge + modified dot on right
            const auto catFields = GetConfigFieldsForCategory(cat);
            const int modCount = CountModifiedFieldsInCategory(cfg, cat);
            char cntBuf[16];
            std::snprintf(cntBuf, sizeof(cntBuf), "%zu", catFields.size());
            const ImVec2 cntSz = fSmall->CalcTextSizeA(szSub - 0.5f, 40.0f, 0.0f, cntBuf);
            const float cntX = cmax.x - 10.0f - cntSz.x;
            dl->AddText(fSmall, szSub - 0.5f,
                        ImVec2(cntX, (cmin.y + cmax.y - cntSz.y) * 0.5f),
                        isSel ? pal.accent : pal.textMuted, cntBuf);
            float labelRight = cntX - 8.0f;
            if (modCount > 0) {
                dl->AddCircleFilled(ImVec2(cntX - 8.0f, (cmin.y + cmax.y) * 0.5f), 3.0f, pal.accent,
                                    10);
                labelRight -= 10.0f;
            }

            // Category label
            const float textX = k1.x + 8.0f;
            const std::string catLabel =
                FitTextUtf8(fBold, szRow - 0.5f, ConfigCategoryName(cat), labelRight - textX);
            const ImVec2 ls = fBold->CalcTextSizeA(szRow - 0.5f, 240.0f, 0.0f, catLabel.c_str());
            dl->AddText(isSel ? fBold : fReg, szRow - 0.5f,
                        ImVec2(textX, (cmin.y + cmax.y - ls.y) * 0.5f),
                        isSel ? pal.textPrimary : pal.textSecondary, catLabel.c_str());

            cy += catH;
        }

        // Compact live profile summary card below category list (when space permits)
        if (splitBottom - cy >= 54.0f) {
            const ImVec2 smin(leftX0, splitBottom - 54.0f);
            const ImVec2 smax(leftX1, splitBottom);
            DrawChamferedPanel(dl, smin, smax, ChamferSpec{3.0f, 10.0f, 3.0f, 6.0f},
                               PanelMaterial::Carbon, 1.0f, pal.info, true, 0, atlasTex,
                               io.DisplaySize, false, true);
            const int modTotal = CountTotalModifiedFields(cfg);
            const ConfigFieldDesc* themeF = FindConfigField("ColorTheme");
            const ConfigFieldDesc* scaleF = FindConfigField("HudScale");
            char line1[96];
            std::snprintf(line1, sizeof(line1), "Scale %s · %d modified",
                          scaleF ? FormatConfigValue(cfg, *scaleF).c_str() : "1.00x", modTotal);
            const std::string line2 =
                themeF ? FormatConfigValue(cfg, *themeF) : std::string("Industrial Default");
            dl->AddText(fBold, szSub, ImVec2(smin.x + 10.0f, smin.y + 8.0f), pal.textPrimary,
                        FitTextUtf8(fBold, szSub, line1, smax.x - smin.x - 18.0f).c_str());
            dl->AddText(fSmall, szSub - 0.5f, ImVec2(smin.x + 10.0f, smin.y + 28.0f), pal.info,
                        FitTextUtf8(fSmall, szSub - 0.5f, line2, smax.x - smin.x - 18.0f).c_str());
        }
    }

    // -------------------------------------------------------------------------
    // Right Column: Scrollable / Paginated Setting Rows
    // -------------------------------------------------------------------------
    {
        float ry = bodyMin.y;
        const std::string catTitle = ConfigCategoryName(activeCat);
        dl->AddText(fBold, szHead, ImVec2(rightX0, ry - 2.0f), pal.textPrimary, catTitle.c_str());

        const float listTop = ry + szHead + 8.0f;
        const float listH = std::max(40.0f, splitBottom - listTop);
        const float rowH = std::clamp(szRow + 17.0f, 33.0f, 44.0f);
        const int visibleRows = std::max(1, static_cast<int>(listH / rowH));
        const int scrollStart =
            ComputeDisplayScroll(focusedRow, nav.settings.scrollOffset, totalRows, visibleRows);
        const int scrollEnd = std::min(totalRows, scrollStart + visibleRows);

        // Right-aligned row & page counter
        char countBuf[64];
        const int totalPages =
            std::max(1, (totalRows + visibleRows - 1) / std::max(1, visibleRows));
        const int curPage = (focusedRow / std::max(1, visibleRows)) + 1;
        std::snprintf(countBuf, sizeof(countBuf), "ROW %d/%d  ·  PG %d/%d",
                      totalRows > 0 ? (focusedRow + 1) : 0, totalRows, curPage, totalPages);
        const ImVec2 csz = fSmall->CalcTextSizeA(szSub, 240.0f, 0.0f, countBuf);
        dl->AddText(fSmall, szSub, ImVec2(rightX1 - csz.x, ry + (szHead - szSub) * 0.5f),
                    pal.textMuted, countBuf);

        dl->AddLine(ImVec2(rightX0, listTop - 4.0f), ImVec2(rightX1, listTop - 4.0f), pal.divider,
                    1.0f);

        const bool hasScroll = totalRows > visibleRows;
        const float scrollBarW = hasScroll ? 8.0f : 0.0f;
        const float rowRightX = rightX1 - (hasScroll ? (scrollBarW + 6.0f) : 0.0f);

        // Clip rows strictly inside right-column viewport
        dl->PushClipRect(ImVec2(rightX0 - 2.0f, listTop - 2.0f),
                         ImVec2(rightX1 + 2.0f, splitBottom + 2.0f), true);

        for (int idx = scrollStart; idx < scrollEnd; ++idx) {
            const ConfigFieldDesc& field = *fields[static_cast<size_t>(idx)];
            const bool isFocused = (idx == focusedRow);
            const bool isDefault = IsConfigFieldDefault(cfg, field);
            const float y0 = listTop + static_cast<float>(idx - scrollStart) * rowH;
            const ImVec2 rmin(rightX0, y0 + 1.0f);
            const ImVec2 rmax(rowRightX, y0 + rowH - 3.0f);
            const float midY = (rmin.y + rmax.y) * 0.5f;

            // Row backdrop & focus highlight bar
            if (isFocused) {
                dl->AddRectFilled(rmin, rmax, pal.bgRowFocus, 3.0f);
                dl->AddRect(rmin, rmax, ScaleAlpha(pal.accent, 0.85f), 3.0f, 0, 1.25f);
                dl->AddRectFilled(ImVec2(rmin.x, rmin.y + 2.0f),
                                  ImVec2(rmin.x + 3.8f, rmax.y - 2.0f), pal.accent, 1.0f);
            } else {
                const ImU32 zebra = ((idx % 2) == 0) ? pal.bgCard : pal.bgRecessed;
                dl->AddRectFilled(rmin, rmax, zebra, 2.5f);
                dl->AddRect(rmin, rmax, pal.border, 2.5f, 0, 1.0f);
            }

            // Control region (right ~44% of row) vs Label region (left ~56%)
            const float rowW = rmax.x - rmin.x;
            const float ctrlW = std::clamp(rowW * 0.44f, 190.0f, 330.0f);
            const float ctrlX0 = rmax.x - ctrlW - 10.0f;
            const float ctrlX1 = rmax.x - 10.0f;

            // Label + modified indicator dot
            float labelX = rmin.x + 12.0f;
            if (!isDefault) {
                dl->AddCircleFilled(ImVec2(labelX + 3.0f, midY), 3.0f, pal.accent, 10);
                labelX += 11.0f;
            }
            const float maxLabelW = std::max(40.0f, ctrlX0 - labelX - 10.0f);
            const std::string labelText =
                FitTextUtf8(isFocused ? fBold : fReg, szRow, field.label, maxLabelW);
            const ImVec2 lsz =
                (isFocused ? fBold : fReg)->CalcTextSizeA(szRow, maxLabelW + 8.0f, 0.0f,
                                                          labelText.c_str());
            dl->AddText(isFocused ? fBold : fReg, szRow, ImVec2(labelX, midY - lsz.y * 0.5f),
                        isFocused ? pal.textPrimary : pal.textSecondary, labelText.c_str());

            // Right-side typed control widget
            switch (field.kind) {
                case ConfigFieldKind::Bool: {
                    const bool on = field.getBool && field.getBool(cfg);
                    const float pillW = std::min(108.0f, ctrlW);
                    const float pillH = std::max(20.0f, szSub + 7.0f);
                    const ImVec2 p0(ctrlX1 - pillW, midY - pillH * 0.5f);
                    const ImVec2 p1(ctrlX1, midY + pillH * 0.5f);
                    const float halfW = pillW * 0.5f;

                    dl->AddRectFilled(p0, p1, pal.bgRecessed, 3.0f);
                    dl->AddRect(p0, p1, isFocused ? pal.accent : pal.borderStrong, 3.0f, 0, 1.0f);

                    const ImVec2 activeMin(on ? (p0.x + halfW + 1.5f) : (p0.x + 1.5f),
                                           p0.y + 1.5f);
                    const ImVec2 activeMax(on ? (p1.x - 1.5f) : (p0.x + halfW - 1.5f),
                                           p1.y - 1.5f);
                    dl->AddRectFilled(activeMin, activeMax,
                                      on ? pal.positive : ScaleAlpha(pal.textMuted, 0.45f), 2.0f);

                    const ImVec2 offSz = fBold->CalcTextSizeA(szSub, 60.0f, 0.0f, "OFF");
                    const ImVec2 onSz = fBold->CalcTextSizeA(szSub, 60.0f, 0.0f, "ON");
                    dl->AddText(fBold, szSub,
                                ImVec2(p0.x + (halfW - offSz.x) * 0.5f,
                                       midY - offSz.y * 0.5f),
                                !on ? pal.textPrimary : pal.textMuted, "OFF");
                    dl->AddText(fBold, szSub,
                                ImVec2(p0.x + halfW + (halfW - onSz.x) * 0.5f,
                                       midY - onSz.y * 0.5f),
                                on ? IM_COL32(10, 14, 14, 255) : pal.textMuted, "ON");
                    break;
                }

                case ConfigFieldKind::Enum: {
                    const std::string valStr = FormatConfigValue(cfg, field);
                    const float pillH = std::max(22.0f, szSub + 8.0f);
                    const ImVec2 p0(ctrlX0, midY - pillH * 0.5f);
                    const ImVec2 p1(ctrlX1, midY + pillH * 0.5f);
                    dl->AddRectFilled(p0, p1, pal.bgPill, 3.0f);
                    dl->AddRect(p0, p1, isFocused ? pal.accent : pal.borderStrong, 3.0f, 0, 1.0f);

                    // Left / Right keyboard chevrons
                    const ImU32 chevCol = isFocused ? pal.accent : pal.textMuted;
                    const ImVec2 lcs = fBold->CalcTextSizeA(szSub, 20.0f, 0.0f, "<");
                    const ImVec2 rcs = fBold->CalcTextSizeA(szSub, 20.0f, 0.0f, ">");
                    dl->AddText(fBold, szSub, ImVec2(p0.x + 7.0f, midY - lcs.y * 0.5f), chevCol,
                                "<");
                    dl->AddText(fBold, szSub, ImVec2(p1.x - 7.0f - rcs.x, midY - rcs.y * 0.5f),
                                chevCol, ">");

                    const float innerW = std::max(24.0f, (p1.x - p0.x) - 34.0f);
                    const std::string fitVal = FitTextUtf8(fBold, szSub, valStr, innerW);
                    const ImVec2 vsz =
                        fBold->CalcTextSizeA(szSub, innerW + 8.0f, 0.0f, fitVal.c_str());
                    dl->AddText(fBold, szSub,
                                ImVec2((p0.x + p1.x - vsz.x) * 0.5f, midY - vsz.y * 0.5f),
                                isFocused ? pal.accent : pal.textPrimary, fitVal.c_str());

                    // Step indicator pips along the bottom edge of the pill
                    const int enumCount = static_cast<int>(field.enumLabels.size());
                    if (enumCount > 1 && enumCount <= 6) {
                        const int curIdx =
                            std::clamp(field.getInt ? field.getInt(cfg) : 0, 0, enumCount - 1);
                        const float pipW = 10.0f;
                        const float pipGap = 3.0f;
                        const float totalPipW =
                            static_cast<float>(enumCount) * pipW +
                            static_cast<float>(enumCount - 1) * pipGap;
                        float px = (p0.x + p1.x - totalPipW) * 0.5f;
                        for (int pi = 0; pi < enumCount; ++pi) {
                            dl->AddRectFilled(
                                ImVec2(px, p1.y - 2.5f), ImVec2(px + pipW, p1.y - 0.5f),
                                (pi == curIdx) ? pal.accent : ScaleAlpha(pal.textMuted, 0.35f),
                                1.0f);
                            px += pipW + pipGap;
                        }
                    }
                    break;
                }

                case ConfigFieldKind::Int:
                case ConfigFieldKind::Float: {
                    const std::string valStr = FormatConfigValue(cfg, field);
                    const float readoutW = std::clamp(ctrlW * 0.36f, 68.0f, 100.0f);
                    const float barX0 = ctrlX0;
                    const float barX1 = ctrlX1 - readoutW - 8.0f;
                    const float barH = 8.0f;
                    const float frac = NormalizedFieldProgress(cfg, field);

                    if (barX1 > barX0 + 24.0f) {
                        const ImVec2 b0(barX0, midY - barH * 0.5f);
                        const ImVec2 b1(barX1, midY + barH * 0.5f);
                        dl->AddRectFilled(b0, b1, pal.bgRecessed, 2.5f);
                        dl->AddRect(b0, b1, pal.borderStrong, 2.5f, 0, 1.0f);

                        const float fillX = barX0 + (barX1 - barX0) * frac;
                        if (fillX > barX0 + 1.0f) {
                            dl->AddRectFilled(ImVec2(barX0 + 1.0f, b0.y + 1.0f),
                                              ImVec2(fillX, b1.y - 1.0f),
                                              isFocused ? pal.accent : pal.info, 2.0f);
                        }
                        // Machined handle tick
                        dl->AddRectFilled(ImVec2(fillX - 2.5f, midY - 6.5f),
                                          ImVec2(fillX + 2.5f, midY + 6.5f),
                                          isFocused ? pal.textPrimary : pal.textSecondary, 1.5f);
                    }

                    const std::string fitVal = FitTextUtf8(fBold, szSub, valStr, readoutW);
                    const ImVec2 vsz =
                        fBold->CalcTextSizeA(szSub, readoutW + 8.0f, 0.0f, fitVal.c_str());
                    dl->AddText(fBold, szSub, ImVec2(ctrlX1 - vsz.x, midY - vsz.y * 0.5f),
                                isFocused ? pal.accent : pal.textPrimary, fitVal.c_str());
                    break;
                }

                case ConfigFieldKind::Hotkey: {
                    const bool capturingThis = (isFocused && nav.settings.capturingHotkey);
                    const int vk = field.getInt ? field.getInt(cfg) : 0;
                    const std::string capText = FormatConfigHotkeyCap(cfg, field);
                    const std::string conflict =
                        HasSteamKeyConflict(vk, &cfg, field.iniKey, field.isAltChord);
                    const float capH = std::max(21.0f, szSub + 7.0f);

                    if (capturingThis) {
                        const char* prompt = "PRESS KEY... (ESC CANCEL)";
                        const ImVec2 ps = fBold->CalcTextSizeA(szSub, ctrlW, 0.0f, prompt);
                        const float pw = std::min(ctrlW, ps.x + 18.0f);
                        const ImVec2 c0(ctrlX1 - pw, midY - capH * 0.5f);
                        const ImVec2 c1(ctrlX1, midY + capH * 0.5f);
                        dl->AddRectFilled(c0, c1, ScaleAlpha(pal.accent, 0.28f), 3.0f);
                        dl->AddRect(c0, c1, pal.accent, 3.0f, 0, 1.5f);
                        dl->AddText(fBold, szSub,
                                    ImVec2(c0.x + (pw - ps.x) * 0.5f, midY - ps.y * 0.5f),
                                    pal.accent, prompt);
                    } else {
                        const ImVec2 ks = fBold->CalcTextSizeA(szSub, 120.0f, 0.0f, capText.c_str());
                        const float capW = std::clamp(ks.x + 18.0f, 58.0f, 118.0f);
                        const ImVec2 c0(ctrlX1 - capW, midY - capH * 0.5f);
                        const ImVec2 c1(ctrlX1, midY + capH * 0.5f);

                        ImU32 capCol = (vk <= 0) ? pal.textMuted : pal.info;
                        if (!conflict.empty()) {
                            capCol = (conflict.find("Duplicate") != std::string::npos ||
                                      conflict.find("duplicate") != std::string::npos)
                                         ? pal.danger
                                         : pal.warn;
                        } else if (isFocused) {
                            capCol = pal.accent;
                        }

                        dl->AddRectFilled(c0, c1, pal.bgRecessed, 3.0f);
                        dl->AddRect(c0, c1, ScaleAlpha(capCol, 0.85f), 3.0f, 0, 1.15f);
                        dl->AddText(fBold, szSub,
                                    ImVec2(c0.x + (capW - ks.x) * 0.5f, midY - ks.y * 0.5f),
                                    capCol, capText.c_str());

                        // Conflict warning badge to the left of the keycap
                        if (!conflict.empty()) {
                            const float maxWarnW = std::max(30.0f, c0.x - ctrlX0 - 8.0f);
                            const std::string wText =
                                FitTextUtf8(fBold, szSub - 1.0f, conflict, maxWarnW);
                            if (!wText.empty()) {
                                const ImVec2 ws = fBold->CalcTextSizeA(
                                    szSub - 1.0f, maxWarnW + 8.0f, 0.0f, wText.c_str());
                                const float bw = ws.x + 12.0f;
                                const float bh = std::max(18.0f, szSub + 4.0f);
                                const ImVec2 w0(c0.x - bw - 6.0f, midY - bh * 0.5f);
                                const ImVec2 w1(c0.x - 6.0f, midY + bh * 0.5f);
                                dl->AddRectFilled(w0, w1, ScaleAlpha(capCol, 0.20f), 2.5f);
                                dl->AddRect(w0, w1, ScaleAlpha(capCol, 0.75f), 2.5f, 0, 1.0f);
                                dl->AddText(fBold, szSub - 1.0f,
                                            ImVec2(w0.x + 6.0f, midY - ws.y * 0.5f), capCol,
                                            wText.c_str());
                            }
                        }
                    }
                    break;
                }
            }
        }

        dl->PopClipRect();

        // Scrollbar track + proportional thumb (visual indicator only)
        if (hasScroll && listH > 20.0f) {
            const ImVec2 t0(rightX1 - scrollBarW, listTop + 2.0f);
            const ImVec2 t1(rightX1 - 2.0f, splitBottom - 2.0f);
            dl->AddRectFilled(t0, t1, pal.bgRecessed, 3.0f);
            const float trackH = t1.y - t0.y;
            const float thumbFrac =
                std::clamp(static_cast<float>(visibleRows) / static_cast<float>(totalRows), 0.14f,
                           1.0f);
            const float thumbH = std::max(18.0f, trackH * thumbFrac);
            const float scrollFrac =
                (totalRows > visibleRows)
                    ? static_cast<float>(scrollStart) /
                          static_cast<float>(totalRows - visibleRows)
                    : 0.0f;
            const float thumbY = t0.y + (trackH - thumbH) * std::clamp(scrollFrac, 0.0f, 1.0f);
            dl->AddRectFilled(ImVec2(t0.x + 1.0f, thumbY), ImVec2(t1.x - 1.0f, thumbY + thumbH),
                              ScaleAlpha(pal.accent, 0.72f), 2.5f);
        }
    }

    // -------------------------------------------------------------------------
    // Selected Setting Detail & Conflict Explanation Strip
    // -------------------------------------------------------------------------
    {
        const ImVec2 dmin(bodyMin.x, splitBottom + gap);
        const ImVec2 dmax(bodyMax.x, splitBottom + gap + descH);
        dl->AddRectFilled(dmin, dmax, pal.bgCard, 3.0f);
        dl->AddRect(dmin, dmax, pal.border, 3.0f, 0, 1.0f);

        if (focusedField) {
            std::string detailTop = focusedField->description;
            std::string detailBot = std::string("INI: ") + focusedField->iniKey +
                                    "   ·   Current: " + FormatConfigValue(cfg, *focusedField);
            ImU32 botCol = pal.textMuted;

            if (focusedField->kind == ConfigFieldKind::Hotkey) {
                const int vk = focusedField->getInt ? focusedField->getInt(cfg) : 0;
                const std::string conflict =
                    HasSteamKeyConflict(vk, &cfg, focusedField->iniKey, focusedField->isAltChord);
                if (!conflict.empty()) {
                    const auto dups = FindDuplicateHotkeyFields(cfg, *focusedField);
                    detailBot = "WARNING: " + conflict;
                    if (!dups.empty()) {
                        detailBot += " with " + std::string(dups[0]->label);
                    }
                    if (vk == 0x7B && !focusedField->isAltChord) {
                        detailBot += " (F12 triggers Steam screenshot; press Enter to rebind)";
                    }
                    botCol = dups.empty() ? pal.warn : pal.danger;
                }
            }

            const float padX = 12.0f;
            const float maxW = std::max(40.0f, (dmax.x - dmin.x) - padX * 2.0f);
            dl->AddText(fReg, szSub, ImVec2(dmin.x + padX, dmin.y + 5.0f), pal.textPrimary,
                        FitTextUtf8(fReg, szSub, detailTop, maxW).c_str());
            dl->AddText(fSmall, szSub - 0.5f, ImVec2(dmin.x + padX, dmin.y + szSub + 9.0f), botCol,
                        FitTextUtf8(fSmall, szSub - 0.5f, detailBot, maxW).c_str());
        }
    }

    // -------------------------------------------------------------------------
    // Bottom Keyboard Legend Bar (100% keyboard-only UX)
    // -------------------------------------------------------------------------
    {
        const ImVec2 lmin(bodyMin.x, bodyMax.y - legendH);
        const ImVec2 lmax(bodyMax.x, bodyMax.y);
        const bool capturing = nav.settings.capturingHotkey;

        dl->AddRectFilled(lmin, lmax,
                          capturing ? ScaleAlpha(pal.accent, 0.22f) : pal.bgRecessed, 3.0f);
        dl->AddRect(lmin, lmax, capturing ? pal.accent : pal.borderStrong, 3.0f, 0, 1.0f);

        const char* statusLabel = nav.settings.dirtyConfig ? "AUTO-SAVING" : "INI SYNCED";
        const ImU32 statusCol = nav.settings.dirtyConfig ? pal.accent : pal.positive;
        const ImVec2 ssz = fBold->CalcTextSizeA(szSub - 1.0f, 160.0f, 0.0f, statusLabel);
        const float badgeW = ssz.x + 14.0f;
        const float badgeH = std::max(18.0f, szSub + 4.0f);
        const ImVec2 sb0(lmax.x - badgeW - 8.0f, (lmin.y + lmax.y - badgeH) * 0.5f);
        const ImVec2 sb1(lmax.x - 8.0f, sb0.y + badgeH);
        dl->AddRectFilled(sb0, sb1, ScaleAlpha(statusCol, 0.16f), 2.5f);
        dl->AddRect(sb0, sb1, ScaleAlpha(statusCol, 0.65f), 2.5f, 0, 1.0f);
        dl->AddText(fBold, szSub - 1.0f,
                    ImVec2(sb0.x + 7.0f, (sb0.y + sb1.y - ssz.y) * 0.5f), statusCol, statusLabel);

        const char* legendText =
            capturing
                ? "PRESS ANY KEY TO ASSIGN BINDING  ·  Esc Cancel Rebind"
                : "Up/Down Select  ·  Left/Right Adjust  ·  Enter Rebind/Reset  ·  Backspace Default  ·  Tab Category  ·  Esc Close";
        const float maxLegendW = std::max(40.0f, sb0.x - lmin.x - 18.0f);
        const std::string fitLegend = FitTextUtf8(fSmall, szSub, legendText, maxLegendW);
        const ImVec2 lsz = fSmall->CalcTextSizeA(szSub, maxLegendW + 8.0f, 0.0f, fitLegend.c_str());
        dl->AddText(capturing ? fBold : fSmall, szSub,
                    ImVec2(lmin.x + 10.0f, (lmin.y + lmax.y - lsz.y) * 0.5f),
                    capturing ? pal.accent : pal.textSecondary, fitLegend.c_str());
    }
}
