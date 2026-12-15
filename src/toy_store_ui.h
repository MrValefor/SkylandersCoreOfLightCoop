#pragma once

// The Toy Store (T on the main screen): the co-op progression mod's shop, drafts and Soul-Linked
// rosters in two framed columns under a header with both wallets (tools/toy_store/spec/
// mod_rules_spec.csv, section 6; the layout after the owner's mockups, 2026-12-15): the economy on the
// left, the draft cards and the rosters on the right. Figure pictures and element symbols are the
// ones the games left in Pictures; without them each shows as its element's colour and initial. The rules are toy_store/toy_store.h; this screen loads the roster, keeps
// campaign_save.json in the figure folder and turns unlocks into figure files there.

#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "hints.h"
#include "imgui.h"
#include "toy_store/toy_store.h"

namespace coreoflight {

class ToyStoreScreen {
 public:
  void Init(ImFont* regular, ImFont* bold, const std::filesystem::path& launcher_dir);
  // Reads the roster and the campaign again and opens the screen. `era` is the chosen game's
  // campaign flag ("ssa", ...), for the header's level cap and the sequel draft.
  void Open(const std::filesystem::path& figures_dir, const std::string& era);
  bool is_open() const { return open_; }
  // A game runs: no figure files are written meanwhile (it could be writing them).
  void set_game_running(bool running) { game_running_ = running; }
  void Draw(float width, float height);

  // The campaign file in a figure folder (the games' portal menu reads it there too).
  static std::filesystem::path CampaignFile(const std::filesystem::path& figures_dir);
  // The owner's own dumps of toys that can't be made blank (Imaginators'): "Toy Store Stock" next to
  // the figure folder, any folders inside. An unlock takes one out of it into the figure folder.
  static std::filesystem::path StockDir(const std::filesystem::path& figures_dir);

 private:
  void DrawHeader(ImVec2 a, ImVec2 b, float u);
  void DrawShop(float u);
  void DrawRight(float u);
  void DrawDraft(float u);
  void DrawRoster(toy_store::Player player, float u);
  void DrawTradingPost(float u);
  void DrawFooter(float width, float height, float u);
  // A figure's picture as a game left it (cached per figure), or none.
  ImTextureID Picture(const toy_store::RosterFigure& f);
  // The figure's picture in a circle at `c`, or its element's colour and initial.
  void DrawPortrait(ImDrawList* dl, const toy_store::RosterFigure& f, ImVec2 c, float r, float u);
  // An element's symbol as the newest game that has one left it, or none.
  ImTextureID ElementPicture(const std::string& element);
  // Saves the campaign; a failure shows in the message line.
  void Save();
  // Makes the figure files of every unlock that has none yet (blank toys, as the portal menu's
  // Create), then saves. Not while a game runs.
  void MakeFiles();
  // Banks what the players earned in the games: each Soul-Linked file's gold and level.
  void Bank();
  void Report(const toy_store::Result& result);
  // Reads the stock folder: which dumps are there, and which needs_dump figures have none.
  void ScanStock();

  ImFont* regular_ = nullptr;
  ImFont* bold_ = nullptr;
  std::filesystem::path launcher_dir_, figures_dir_;
  std::string era_ = "ssa";
  bool open_ = false;
  bool game_running_ = false;

  std::optional<toy_store::Roster> roster_;
  std::optional<toy_store::Campaign> campaign_;
  std::string error_;    // why the roster or the campaign couldn't be read: nothing is written then
  std::string message_;  // the last action's outcome
  // The campaign file's time when this screen last read or wrote it: changed or removed by
  // someone else since (a reset), the screen reads it again instead of writing its old copy.
  std::optional<std::filesystem::file_time_type> file_time_;
  bool ChangedOnDisk() const;
  double last_check_ = 0;
  void Reload();
  std::mt19937 rng_{std::random_device{}()};
  std::map<std::string, std::vector<std::filesystem::path>> stock_;  // "<id>-<variant>" -> dumps

  std::map<std::string, std::filesystem::path> pictures_;  // roster key -> picture (empty: none)
  std::map<std::string, std::filesystem::path> element_pictures_;
  HintRowFit hint_row_;       // the footer, smaller when it doesn't fit

  int element_ = 0;           // the Elemental Draft's element (index into kElements)
  std::string trade_[2];      // the Trading Post's chosen figure of each player
};

}  // namespace coreoflight
