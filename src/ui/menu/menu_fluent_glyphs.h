#pragma once

namespace snowdesktop::menu_fluent_glyphs
{

// Shared semantic glyphs keep widget controls and context menus visually
// consistent. All code points come from FluentSystemIcons-Regular.ttf.
inline constexpr wchar_t kCollection[] = L"\uF122";       // app_folder
inline constexpr wchar_t kDesktopFiles[] = L"\uF418";     // folder
inline constexpr wchar_t kFolderMapping[] = L"\uF425";    // folder_link
inline constexpr wchar_t kFolderPreview[] = L"\U000F07AE"; // folder_open_down_20_regular
inline constexpr wchar_t kFolderOpen[] = L"\uF42E";      // folder_open_20_regular
inline constexpr wchar_t kCollectionGroup[] = L"\U000F0829"; // collections_empty
inline constexpr auto kFanExpansion = kCollectionGroup; // overlapping collection cards
inline constexpr wchar_t kFileGroup[] = L"\U000F0ADE";    // folder_multiple
inline constexpr wchar_t kPages[] = L"\U000F0A68";        // table_multiple_24_regular
inline constexpr wchar_t kCollectItems[] = L"\uF159";     // arrow_import
inline constexpr wchar_t kAutoCollect[] = L"\uF190";      // arrow_sync
inline constexpr wchar_t kContentLayout[] = L"\uE064";    // apps_list_detail
inline constexpr wchar_t kCategoryBar[] = L"\uEC7E";      // tag_multiple
inline constexpr wchar_t kDateHeader[] = L"\uF22A";
inline constexpr wchar_t kNewItem[] = L"\uF10C";
inline constexpr wchar_t kMoreOptions[] = L"\uF582";
inline constexpr wchar_t kIconPersonalization[] = L"\uE5B2"; // edit_28_regular
inline constexpr wchar_t kWindowsDisplaySettings[] = L"\uF35A"; // desktop_24_regular
inline constexpr wchar_t kWindowsPersonalization[] = L"\uE8D8"; // pen_24_regular
inline constexpr wchar_t kIconBorder[] = L"\uE1AA"; // square_20_regular
inline constexpr wchar_t kChevronRight[] = L"\uF2AF"; // chevron_right_16_regular
inline constexpr wchar_t kCopy[] = L"\uF32B";       // copy_20
inline constexpr wchar_t kPasteAsFile[] = L"\uE345"; // clipboard_arrow_right_20_regular
inline constexpr wchar_t kSelectAll[] = L"\uEA86";  // select_all_on_20
inline constexpr wchar_t kShield[] = L"\uF6BE";     // shield_20
inline constexpr wchar_t kInfo[] = L"\uF4A3";       // info_20
inline constexpr wchar_t kComputerManage[] = L"\uE4AA"; // desktop_toolbox_20
inline constexpr wchar_t kWidgetGlobalSettings[] = L"\U000F059D"; // apps_settings_20_regular
inline constexpr wchar_t kNetworkConnect[] = L"\uE999"; // plug_connected_20
inline constexpr wchar_t kNetworkDisconnect[] = L"\uF609"; // plug_disconnected_20
inline constexpr wchar_t kPin[] = L"\uF601";        // pin_20
inline constexpr wchar_t kLinkAdd[] = L"\U000F0406"; // link_add_20
inline constexpr wchar_t kShowFrequent[] = L"\uF70F";
inline constexpr wchar_t kHideFrequent[] = L"\uF71A";
inline constexpr wchar_t kCompactGrid[] = L"\uF462"; // grid_20
inline constexpr wchar_t kKeepWhenDesktopHidden[] = L"\U000F05EB";
inline constexpr wchar_t kWidgetHoverOnly[] = L"\uE5F2";
inline constexpr wchar_t kWidgetKeepWhenHidden[] = L"\uF359";
inline constexpr wchar_t kWidgetPrivacyOn[] = L"\uE78F";
inline constexpr wchar_t kWidgetPrivacyOff[] = L"\uE795";
inline constexpr wchar_t kWorkshop[] = L"\uE6B2"; // globe

inline constexpr wchar_t kDockBar[] = L"\uE4D1"; // dock_row_20_regular
inline constexpr wchar_t kStatusBar[] = L"\U000F0312"; // panel_top_gallery_20_regular
inline constexpr wchar_t kMergedBar[] = L"\uE5EF"; // extended_dock_20_regular
inline constexpr wchar_t kBarPosition[] = L"\uF8E5"; // arrow_move_20_regular
inline constexpr wchar_t kBarDisplayScope[] = L"\uE59C"; // dual_screen_desktop_20_regular
inline constexpr wchar_t kBarEdgeGesture[] = L"\U000F0588"; // hand_point_20_regular
inline constexpr wchar_t kBarHover[] = L"\uE448"; // cursor_hover_20_regular

inline constexpr wchar_t kQuickNavigationTileView[] = L"\uF462";    // grid_20
inline constexpr wchar_t kQuickNavigationSourceView[] = L"\uE6CA";  // group_list_20
inline constexpr wchar_t kQuickNavigationInitialView[] = L"\uF802"; // text_sort_ascending_20

inline constexpr wchar_t kSort[] = L"\uF18A";
inline constexpr wchar_t kSortName[] = L"\uF802";
inline constexpr wchar_t kSortNameAscending[] = L"\uF802";
inline constexpr wchar_t kSortNameDescending[] = L"\uF803";
inline constexpr wchar_t kSortType[] = L"\uF402";
inline constexpr wchar_t kSortTypeAscending[] = L"\U000F0557";
inline constexpr wchar_t kSortTypeDescending[] = L"\uE0F1";
inline constexpr wchar_t kSortDate[] = L"\uF21D";
inline constexpr wchar_t kSortDateAscending[] = L"\uF812";
inline constexpr wchar_t kSortDateDescending[] = L"\uF805";

} // namespace snowdesktop::menu_fluent_glyphs
