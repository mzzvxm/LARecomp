#pragma once

#include <cstddef>
#include <string_view>

namespace rex::filesystem {
class IXDBFTitleData;
}
namespace rex::xam {
class IAchievementManager;
}

namespace larecomp {

// Merges the [[achievements]] entries of a TOML document into the manager.
//
// This is the game-side copy of what the forked SDK did in
// AchievementManager::LoadMetadataString. rexglue 0.11 has IAchievementManager::LoadMetadataFile, which replaces the
// entries instead of layering them and knows no language sub-tables, so this stays.
// Entries layer onto whatever is already registered (normally the title's XDBF
// table) instead of replacing it, so a file carrying only translated text does
// not blank out gamerscore, flags or image ids. Optional per-language
// sub-tables keyed by the user's language ([achievements.Portuguese]) override
// the base text.
//
// `keep_title_texts`: an entry the title's own table has filled keeps its label and descriptions; the document's are for the rest.
//
// Returns the number of entries applied.
size_t LoadAchievementMetadata(rex::xam::IAchievementManager& manager, std::string_view toml_text, bool keep_title_texts,
                               std::string_view source_name = "<memory>");

// Whether the title's own table has its texts in the player's language. The game comes with proper translations into a few languages; the
// document's are for the others.
bool TitleHasPlayersLanguage(const rex::filesystem::IXDBFTitleData* table);

}  // namespace larecomp
