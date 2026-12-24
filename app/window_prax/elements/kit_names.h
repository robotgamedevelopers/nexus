// The kit's own choices by the names the game writes them with, shared by the elements.
#pragma once

#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_image.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"

#include <string_view>
#include <utility>

namespace nexus::app::window_prax {

inline constexpr std::pair<std::string_view, PrKitTextRole> kRoles[] = {
    {"body", PrKitTextRole_Body}, {"body_small", PrKitTextRole_BodySmall}, {"strong", PrKitTextRole_Strong},
    {"body_italic", PrKitTextRole_BodyItalic}, {"heading", PrKitTextRole_Heading}, {"title", PrKitTextRole_Title},
    {"display", PrKitTextRole_Display}, {"caption", PrKitTextRole_Caption}, {"meta", PrKitTextRole_Meta},
    {"mono", PrKitTextRole_Mono}, {"mono_strong", PrKitTextRole_MonoStrong}, {"mono_num", PrKitTextRole_MonoNum},
};
inline constexpr std::pair<std::string_view, PrKitTone> kTones[] = {
    {"auto", PrKitTone_Auto}, {"primary", PrKitTone_Primary}, {"secondary", PrKitTone_Secondary},
    {"muted", PrKitTone_Muted}, {"faint", PrKitTone_Faint}, {"accent", PrKitTone_Accent},
    {"success", PrKitTone_Success}, {"warning", PrKitTone_Warning}, {"danger", PrKitTone_Danger},
    {"inverse", PrKitTone_Inverse}, {"axis_x", PrKitTone_AxisX}, {"axis_y", PrKitTone_AxisY},
    {"axis_z", PrKitTone_AxisZ}, {"axis_w", PrKitTone_AxisW},
};
inline constexpr std::pair<std::string_view, PrKitWrap> kWraps[] = {
    {"auto", PrKitWrap_Auto}, {"wrap", PrKitWrap_Wrap}, {"nowrap", PrKitWrap_Nowrap}, {"clip", PrKitWrap_Clip},
};
inline constexpr std::pair<std::string_view, PrKitTextAlign> kTextAligns[] = {
    {"start", PrKitTextAlign_Start}, {"center", PrKitTextAlign_Center}, {"end", PrKitTextAlign_End},
};
inline constexpr std::pair<std::string_view, PrKitAlign> kAligns[] = {
    {"auto", PrKitAlign_Auto}, {"stretch", PrKitAlign_Stretch}, {"start", PrKitAlign_Start},
    {"end", PrKitAlign_End}, {"center", PrKitAlign_Center}, {"baseline", PrKitAlign_Baseline},
};
inline constexpr std::pair<std::string_view, PrKitBackground> kBackgrounds[] = {
    {"none", PrKitBackground_None}, {"app", PrKitBackground_App}, {"panel", PrKitBackground_Panel},
    {"header", PrKitBackground_Header}, {"raised", PrKitBackground_Raised}, {"select", PrKitBackground_Select},
    {"viewport", PrKitBackground_Viewport}, {"hud", PrKitBackground_Hud},
};
inline constexpr std::pair<std::string_view, PrKitOverflow> kOverflows[] = {
    {"visible", PrKitOverflow_Visible}, {"clip", PrKitOverflow_Clip}, {"scroll", PrKitOverflow_Scroll},
    {"scroll_y", PrKitOverflow_ScrollY},
};
inline constexpr std::pair<std::string_view, PrKitControlSize> kSizes[] = {
    {"xs", PrKitControlSize_Xs}, {"sm", PrKitControlSize_Sm}, {"md", PrKitControlSize_Md}, {"lg", PrKitControlSize_Lg},
};
inline constexpr std::pair<std::string_view, PrKitDirection> kDirections[] = {
    {"row", PrKitDirection_Row}, {"column", PrKitDirection_Column},
};
inline constexpr std::pair<std::string_view, PrKitFlex> kFlexes[] = {
    {"own", PrKitFlex_Own}, {"auto", PrKitFlex_Auto}, {"fixed", PrKitFlex_Fixed}, {"fill", PrKitFlex_Fill},
    {"grow", PrKitFlex_Grow},
};
inline constexpr std::pair<std::string_view, PrKitThemeVariant> kVariants[] = {
    {"dark", PrKitThemeVariant_Dark}, {"light", PrKitThemeVariant_Light},
};
inline constexpr std::pair<std::string_view, PrFontGeneric> kGenerics[] = {
    {"serif", PrFontGeneric_Serif}, {"sans-serif", PrFontGeneric_SansSerif}, {"monospace", PrFontGeneric_Monospace},
    {"system-ui", PrFontGeneric_SystemUi}, {"ui-monospace", PrFontGeneric_UiMonospace},
    {"ui-sans-serif", PrFontGeneric_UiSansSerif}, {"emoji", PrFontGeneric_Emoji},
};

inline constexpr std::pair<std::string_view, PrKitJustify> kJustifies[] = {
    {"start", PrKitJustify_Start}, {"end", PrKitJustify_End}, {"center", PrKitJustify_Center},
    {"space_between", PrKitJustify_SpaceBetween}, {"space_around", PrKitJustify_SpaceAround},
    {"space_evenly", PrKitJustify_SpaceEvenly},
};
inline constexpr std::pair<std::string_view, PrKitButtonVariant> kButtonVariants[] = {
    {"default", PrKitButtonVariant_Default}, {"primary", PrKitButtonVariant_Primary},
    {"ghost", PrKitButtonVariant_Ghost}, {"danger", PrKitButtonVariant_Danger},
};
inline constexpr std::pair<std::string_view, PrKitImageFit> kImageFits[] = {
    {"fill", PrKitImageFit_Fill}, {"contain", PrKitImageFit_Contain}, {"cover", PrKitImageFit_Cover},
    {"none", PrKitImageFit_None}, {"scale_down", PrKitImageFit_ScaleDown},
};

}  // namespace nexus::app::window_prax
