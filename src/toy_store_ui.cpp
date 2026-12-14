#include "toy_store_ui.h"

#include <algorithm>
#include <cstdio>
#include <system_error>

#include "imgui.h"
#include "portal/figure_file.h"
#include "portal/figure_stats.h"

namespace coreoflight {

namespace fs = std::filesystem;
namespace sp = skylanders::portal;
using namespace toy_store;

namespace {

constexpr const char* kElements[] = {"fire", "water", "earth", "air", "life", "undead", "magic", "tech", "light", "dark"};

constexpr const char* kEraNames[] = {"Spyro's Adventure", "Giants", "Swap Force", "Trap Team", "SuperChargers",
                                     "Imaginators"};

const ImVec4 kGoldText{1.0f, 0.8f, 0.25f, 1.0f};
const ImVec4 kDimText{0.7f, 0.75f, 0.85f, 1.0f};
const ImVec4 kBadText{1.0f, 0.45f, 0.4f, 1.0f};

fs::path Utf8Path(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

std::string PathUtf8(const fs::path& path) {
  const std::u8string u8 = path.generic_u8string();
  return std::string(u8.begin(), u8.end());
}

int EraIndexOf(const std::string& era) {
  for (size_t i = 0; i < kEras.size(); ++i) {
    if (era == kEras[i]) return int(i);
  }
  return 0;
}

std::string Money(long long gold) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%lld", gold);
  std::string s = buf, out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (i && (s.size() - i) % 3 == 0 && s[i - 1] != '-') out += ',';
    out += s[i];
  }
  return out;
}

std::string PriceLabel(const Price& p) {
  std::string text;
  if (p.gold) text = Money(p.gold) + " gold";
  if (p.tokens) text += (text.empty() ? "" : " + ") + std::to_string(p.tokens) + (p.tokens == 1 ? " token" : " tokens");
  return text;
}

std::string TierLabel(const std::string& tier) {
  if (tier == "starter") return "Starter";
  if (tier == "relics") return "Relic";
  return "Tier " + tier;
}

// The two buy buttons of a row; returns the player whose button was pressed.
std::optional<Player> BuyButtons(const char* id, bool enabled_p1, bool enabled_p2) {
  std::optional<Player> pressed;
  ImGui::PushID(id);
  ImGui::BeginDisabled(!enabled_p1);
  if (ImGui::SmallButton("[P1]")) pressed = Player::kP1;
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!enabled_p2);
  if (ImGui::SmallButton("[P2]")) pressed = Player::kP2;
  ImGui::EndDisabled();
  ImGui::PopID();
  return pressed;
}

}  // namespace

fs::path ToyStoreScreen::CampaignFile(const fs::path& figures_dir) { return figures_dir / "campaign_save.json"; }

fs::path ToyStoreScreen::StockDir(const fs::path& figures_dir) { return figures_dir.parent_path() / "Toy Store Stock"; }

void ToyStoreScreen::ScanStock() {
  stock_.clear();
  std::error_code ec;
  for (fs::recursive_directory_iterator it(StockDir(figures_dir_), ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec) || !sp::IsFigureFileName(it->path())) continue;
    std::optional<sp::FigureData> data = sp::LoadFigureFile(it->path());
    if (!data) continue;
    stock_[std::to_string(sp::ReadFigureId(*data)) + "-" + std::to_string(sp::ReadFigureVariant(*data))].push_back(it->path());
  }
  for (auto& [key, paths] : stock_) std::sort(paths.begin(), paths.end());
  campaign_->out_of_stock.clear();
  for (const RosterFigure& f : roster_->figures()) {
    if (!f.needs_dump) continue;
    for (const FigurePart& part : f.parts) {
      if (!stock_.count(std::to_string(part.character_id) + "-" + std::to_string(part.variant_id))) {
        campaign_->out_of_stock.insert(f.key);
      }
    }
  }
}

void ToyStoreScreen::Init(ImFont* regular, ImFont* bold, const fs::path& launcher_dir) {
  regular_ = regular;
  bold_ = bold;
  launcher_dir_ = launcher_dir;
}

void ToyStoreScreen::Open(const fs::path& figures_dir, const std::string& era) {
  figures_dir_ = figures_dir;
  era_ = era;
  error_.clear();
  message_.clear();
  trade_[0].clear();
  trade_[1].clear();
  roster_ = Roster::Load(launcher_dir_ / "toy_store" / "roster_tiers.json", &error_);
  if (roster_) Reload();
  if (!roster_ || !campaign_) campaign_.reset();
  open_ = true;
}

bool ToyStoreScreen::ChangedOnDisk() const {
  std::error_code ec;
  const fs::file_time_type now = fs::last_write_time(CampaignFile(figures_dir_), ec);
  if (ec) return file_time_.has_value();  // gone since it was read
  return !file_time_ || *file_time_ != now;
}

void ToyStoreScreen::Reload() {
  error_.clear();
  campaign_ = Campaign::Load(CampaignFile(figures_dir_), &error_);
  std::error_code ec;
  const fs::file_time_type t = fs::last_write_time(CampaignFile(figures_dir_), ec);
  file_time_ = ec ? std::nullopt : std::optional<fs::file_time_type>(t);
  if (campaign_) ScanStock();
}

void ToyStoreScreen::Report(const Result& result) {
  message_ = result.message;
  if (result.ok) MakeFiles();  // saves as well
}

void ToyStoreScreen::Save() {
  std::string error;
  if (!campaign_->Save(CampaignFile(figures_dir_), &error)) {
    message_ = "Not saved: " + error;
    return;
  }
  std::error_code ec;
  const fs::file_time_type t = fs::last_write_time(CampaignFile(figures_dir_), ec);
  file_time_ = ec ? std::nullopt : std::optional<fs::file_time_type>(t);
}

void ToyStoreScreen::MakeFiles() {
  if (game_running_) {
    Save();
    message_ += " The figure files are made once the game is closed.";
    return;
  }
  std::vector<std::string> skipped;
  for (auto& [key, owned] : campaign_->owned) {
    if (!owned.files.empty()) continue;
    const RosterFigure* fig = roster_->Find(key);
    if (!fig) continue;
    const fs::path dir = figures_dir_ / Utf8Path(fig->game);
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::vector<std::string> made;
    for (const FigurePart& part : fig->parts) {
      const fs::path path = sp::UniqueFigurePath(dir, part.catalog_name);
      if (fig->needs_dump) {
        // Imaginators' toys can't be made blank (32 bytes in sector 0 the game checks): one of the
        // owner's dumps moves out of the stock, so it is handed out once.
        auto it = stock_.find(std::to_string(part.character_id) + "-" + std::to_string(part.variant_id));
        if (it == stock_.end() || it->second.empty()) {
          skipped.push_back(fig->name);
          break;
        }
        const fs::path from = it->second.front();
        std::optional<sp::FigureData> data = sp::LoadFigureFile(from);
        if (!data || !sp::SaveFigureFileAtomic(path, *data)) {
          message_ += " Couldn't write " + PathUtf8(path) + ".";
          break;
        }
        fs::remove(from, ec);
        it->second.erase(it->second.begin());
      } else if (!sp::SaveFigureFileAtomic(path, sp::CreateBlankFigure(part.character_id, part.variant_id))) {
        message_ += " Couldn't write " + PathUtf8(path) + ".";
        break;
      }
      made.push_back(PathUtf8(fs::relative(path, figures_dir_, ec)));
    }
    if (made.size() == fig->parts.size()) owned.files = std::move(made);
  }
  if (!skipped.empty()) message_ += " " + std::to_string(skipped.size()) + " figure(s) wait for a dump in Toy Store Stock.";
  Save();
  ScanStock();
}

void ToyStoreScreen::Bank() {
  if (game_running_) {
    message_ = "Close the game first: it may still be writing the figures.";
    return;
  }
  const long long before[2] = {campaign_->wallet(Player::kP1).gold, campaign_->wallet(Player::kP2).gold};
  const int tokens_before[2] = {campaign_->wallet(Player::kP1).tokens, campaign_->wallet(Player::kP2).tokens};
  std::vector<std::pair<std::string, std::string>> files;
  for (const auto& [key, owned] : campaign_->owned) {
    if (!owned.files.empty()) files.emplace_back(key, owned.files.front());
  }
  for (const auto& [key, file] : files) {
    std::optional<sp::FigureData> data = sp::LoadFigureFile(figures_dir_ / Utf8Path(file));
    if (!data) continue;
    std::optional<sp::FigureStats> stats = sp::ParseFigureStats(*data);
    if (stats) ObserveFigure(*campaign_, key, stats->gold, stats->level);
  }
  message_ = "Banked: P1 +" + Money(campaign_->wallet(Player::kP1).gold - before[0]) + " gold, +" +
             std::to_string(campaign_->wallet(Player::kP1).tokens - tokens_before[0]) + " tokens; P2 +" +
             Money(campaign_->wallet(Player::kP2).gold - before[1]) + " gold, +" +
             std::to_string(campaign_->wallet(Player::kP2).tokens - tokens_before[1]) + " tokens.";
  Save();
}

void ToyStoreScreen::Draw(float width, float height) {
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize({width, height});
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.18f, 1.0f));
  ImGui::Begin("Toy Store", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);
  const float u = std::max(0.75f, std::min(width / 1280.0f, height / 720.0f));
  ImGui::PushFont(regular_, 18 * u);  // null: the current font, at this size

  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
    open_ = false;
  }

  // Changed on disk meanwhile (a reset, the other copy of the launcher): read again, never write
  // over it with what this screen still holds. Checked twice a second.
  if (roster_ && ImGui::GetTime() - last_check_ > 0.5) {
    last_check_ = ImGui::GetTime();
    if (ChangedOnDisk()) {
      Reload();
      message_ = "The campaign file changed outside the Toy Store: read again.";
    }
  }
  if (campaign_) campaign_->era = era_;  // the shop offers what the chosen game can play
  if (!roster_ || !campaign_) {
    ImGui::PushFont(bold_, 22 * u);
    ImGui::TextColored(kGoldText, "TOY STORE");
    ImGui::PopFont();
    ImGui::TextColored(kBadText, "The Toy Store can't open: %s", error_.c_str());
    ImGui::TextColored(kDimText, "Nothing was changed. Esc / B goes back.");
  } else {
    DrawHeader(u);
    ImGui::Separator();
    const float bottom = ImGui::GetFrameHeightWithSpacing() * 1.4f;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("left", {avail.x * 0.45f, avail.y - bottom}, ImGuiChildFlags_Borders);
    DrawShop(u);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("right", {0, avail.y - bottom}, ImGuiChildFlags_Borders);
    DrawRight(u);
    ImGui::EndChild();
    ImGui::TextColored(message_.rfind("Not ", 0) == 0 ? kBadText : kDimText, "%s", message_.c_str());
  }

  ImGui::PopFont();
  ImGui::End();
  ImGui::PopStyleColor();
}

void ToyStoreScreen::DrawHeader(float u) {
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "TOY STORE");
  ImGui::PopFont();
  ImGui::SameLine(0, 24 * u);

  // The active game: its level cap, and whose sequel draft the right column offers.
  int era = EraIndexOf(era_);
  ImGui::SetNextItemWidth(180 * u);
  if (ImGui::Combo("##era", &era, kEraNames, int(kEras.size()))) era_ = kEras[size_t(era)];
  ImGui::SameLine();
  RosterFigure plain, giant;
  giant.category = "giant";
  const int cap = LevelCap(*roster_, *campaign_, era_, plain);
  const int giant_cap = LevelCap(*roster_, *campaign_, era_, giant);
  if (giant_cap != cap) {
    ImGui::Text("Level cap %d (Giants %d)", cap, giant_cap);
  } else {
    ImGui::Text("Level cap %d", cap);
  }
  for (Player p : {Player::kP1, Player::kP2}) {
    ImGui::SameLine(0, 28 * u);
    const Wallet& w = campaign_->wallet(p);
    ImGui::TextColored(kGoldText, "%s", PlayerName(p));
    ImGui::SameLine();
    ImGui::Text("%s gold  %d tokens  (%d/3)", Money(w.gold).c_str(), w.tokens, w.level_progress);
  }

  ImGui::BeginDisabled(game_running_);
  if (ImGui::Button("Bank earnings")) Bank();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Gold the Soul-Linked figures earned in the games goes to their owner's wallet;\n"
                      "every 3 levels they gained give a Portal Token.");
  }
  ImGui::SameLine(0, 24 * u);
  ImGui::TextColored(kDimText, "Cleared:");
  for (size_t i = 0; i < kEras.size(); ++i) {
    ImGui::SameLine();
    bool done = campaign_->completed.count(kEras[i]) != 0;
    if (ImGui::Checkbox(kEraNames[i], &done)) {
      if (done) campaign_->completed.insert(kEras[i]);
      else campaign_->completed.erase(kEras[i]);
      Save();
    }
  }
}

void ToyStoreScreen::DrawShop(float u) {
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "Character Rolls");
  ImGui::PopFont();
  if (ImGui::BeginTable("packs", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    for (const PackInfo& pack : Packs()) {
      const size_t locked = LockedInTier(*roster_, *campaign_, pack.tier).size();
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("%s", pack.name);
      ImGui::TextColored(kDimText, "%zu locked", locked);
      ImGui::TableNextColumn();
      ImGui::Text("%s", PriceLabel(pack.gold_price).c_str());
      if (pack.token_price) ImGui::TextColored(kDimText, "or %s", PriceLabel(*pack.token_price).c_str());
      ImGui::TableNextColumn();
      ImGui::PushID(pack.name);
      auto affords = [&](Player p, const Price& price) {
        const Wallet& w = campaign_->wallet(p);
        return locked > 0 && w.gold >= price.gold && w.tokens >= price.tokens;
      };
      if (auto p = BuyButtons("gold", affords(Player::kP1, pack.gold_price), affords(Player::kP2, pack.gold_price))) {
        Report(BuyPack(*roster_, *campaign_, *p, pack.pack, Pay::kGold, rng_));
      }
      if (pack.token_price) {
        const Price t = *pack.token_price;
        if (auto p = BuyButtons("tokens", affords(Player::kP1, t), affords(Player::kP2, t))) {
          Report(BuyPack(*roster_, *campaign_, *p, pack.pack, Pay::kTokens, rng_));
        }
        ImGui::SameLine();
        ImGui::TextColored(kDimText, "tokens");
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }

  ImGui::Spacing();
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "Elemental 3-Choice Draft");
  ImGui::PopFont();
  ImGui::TextColored(kDimText, "%s: roll 3 locked figures of one element, keep 1.", PriceLabel(kElementalDraftPrice).c_str());
  ImGui::SetNextItemWidth(140 * u);
  ImGui::Combo("##element", &element_, kElements, int(std::size(kElements)));
  ImGui::SameLine();
  {
    auto can = [&](Player p) {
      const Wallet& w = campaign_->wallet(p);
      return !campaign_->draft && w.gold >= kElementalDraftPrice.gold && w.tokens >= kElementalDraftPrice.tokens;
    };
    if (auto p = BuyButtons("elemental", can(Player::kP1), can(Player::kP2))) {
      Report(StartElementalDraft(*roster_, *campaign_, *p, kElements[element_], rng_));
    }
  }

  ImGui::Spacing();
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "Adventure Keys & Relics");
  ImGui::PopFont();
  if (ImGui::BeginTable("relics", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    for (const RosterFigure& f : roster_->figures()) {
      if (!f.is_relic()) continue;
      const std::optional<Player> owner = campaign_->OwnerOf(f.key);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("%s", f.name.c_str());
      ImGui::TableNextColumn();
      ImGui::TextColored(kDimText, "%s", f.game.c_str());
      ImGui::TableNextColumn();
      const Price price = RelicPrice(f);
      ImGui::Text("%s", PriceLabel(price).c_str());
      ImGui::TableNextColumn();
      const bool offered = Offered(*roster_, *campaign_, f);
      if (owner) {
        ImGui::TextColored(kDimText, "%s's", PlayerName(*owner));
      } else if (!offered) {
        ImGui::TextColored(kDimText, campaign_->out_of_stock.count(f.key) ? "no dump" : "later game");
      } else if (auto p = BuyButtons(f.key.c_str(), campaign_->wallet(Player::kP1).gold >= price.gold,
                                     campaign_->wallet(Player::kP2).gold >= price.gold)) {
        Report(BuyRelic(*roster_, *campaign_, *p, f.key));
      }
    }
    ImGui::EndTable();
  }
}

void ToyStoreScreen::DrawRight(float u) {
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "Draft");
  ImGui::PopFont();

  if (!campaign_->started()) {
    ImGui::TextWrapped("A new campaign in %s: 3 Starter Tier figures it can play are dealt, P1 picks one, then P2.",
                       kEraNames[EraIndexOf(era_)]);
    if (ImGui::Button("Deal the starter draft")) Report(StartStarterDraft(*roster_, *campaign_, era_, rng_));
  } else if (!campaign_->draft) {
    const int index = EraIndexOf(era_);
    const bool sequel = index > 0 && !campaign_->sequel_drafts_done.count(era_) &&
                        campaign_->completed.count(kEras[size_t(index - 1)]);
    if (sequel) {
      ImGui::TextWrapped("%s's one-time sequel draft is ready.", kEraNames[index]);
      if (ImGui::Button("Deal the sequel draft")) Report(StartSequelDraft(*roster_, *campaign_, era_, rng_));
    } else {
      ImGui::TextColored(kDimText, "No draft open.");
    }
  }

  if (campaign_->draft) {
    const Draft& d = *campaign_->draft;
    const Player picker = d.pickers.front();
    ImGui::Text("%s picks", PlayerName(picker));
    const float card_w = (ImGui::GetContentRegionAvail().x - 16 * u) / 3.0f;
    std::optional<std::string> picked;
    for (size_t i = 0; i < d.choices.size(); ++i) {
      if (i) ImGui::SameLine();
      const RosterFigure* f = roster_->Find(d.choices[i]);
      ImGui::PushID(int(i));
      ImGui::BeginChild("card", {card_w, 120 * u}, ImGuiChildFlags_Borders);
      if (f) {
        ImGui::TextWrapped("%s", f->name.c_str());
        ImGui::TextColored(kDimText, "%s  %s", TierLabel(f->tier).c_str(), f->element.c_str());
        ImGui::TextColored(kDimText, "%s", f->game.c_str());
      }
      if (ImGui::Button("Soul-Link")) picked = d.choices[i];
      ImGui::EndChild();
      ImGui::PopID();
    }
    if (picked) Report(PickDraft(*roster_, *campaign_, picker, *picked));
  }

  // What the rules granted that needs the owner's hand.
  for (const PendingBonus& b : campaign_->bonuses) {
    ImGui::TextColored(kGoldText, "%s gets a %s: put the one they choose into the figure folder.", PlayerName(b.player),
                       b.kind == "basic_trap" ? "basic Trap" : "Land Vehicle");
  }
  for (const Evolution& e : campaign_->evolutions) {
    const RosterFigure* from = roster_->Find(e.from);
    const RosterFigure* to = roster_->Find(e.to);
    if (from && to) {
      ImGui::TextColored(kDimText, "Repose Evolution waiting: %s's progress onto %s.", from->name.c_str(), to->name.c_str());
    }
  }

  ImGui::Separator();
  const float half = (ImGui::GetContentRegionAvail().x - 8 * u) * 0.5f;
  ImGui::BeginChild("p1", {half, -ImGui::GetFrameHeightWithSpacing() * 2.2f}, ImGuiChildFlags_Borders);
  DrawRoster(Player::kP1, u);
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("p2", {0, -ImGui::GetFrameHeightWithSpacing() * 2.2f}, ImGuiChildFlags_Borders);
  DrawRoster(Player::kP2, u);
  ImGui::EndChild();

  // The Trading Post: one figure from each roster changes hands, or one is given away.
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "Trading Post");
  ImGui::PopFont();
  ImGui::SameLine();
  const bool both = !trade_[0].empty() && !trade_[1].empty();
  const bool one = trade_[0].empty() != trade_[1].empty();
  ImGui::BeginDisabled(!both);
  if (ImGui::Button("Swap the two chosen")) {
    Result r = Trade(*campaign_, trade_[0], trade_[1]);
    trade_[0].clear();
    trade_[1].clear();
    Report(r);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!one);
  if (ImGui::Button("Give the chosen one")) {
    Result r = Give(*campaign_, trade_[0].empty() ? trade_[1] : trade_[0]);
    trade_[0].clear();
    trade_[1].clear();
    Report(r);
  }
  ImGui::EndDisabled();
}

void ToyStoreScreen::DrawRoster(Player player, float u) {
  const size_t p = size_t(player);
  const std::vector<std::string> keys = campaign_->OwnedBy(player);
  ImGui::PushFont(bold_, 22 * u);
  ImGui::TextColored(kGoldText, "%s Soul-Linked (%zu)", PlayerName(player), keys.size());
  ImGui::PopFont();
  // Tier by tier, the way the shop sells them.
  for (const char* tier : {"starter", "1", "2", "3", "4", "5", "relics"}) {
    for (const std::string& key : keys) {
      const RosterFigure* f = roster_->Find(key);
      if (!f || f->tier != tier) continue;
      const bool chosen = trade_[p] == key;
      const OwnedFigure& owned = campaign_->owned.at(key);
      std::string label = f->name + "  (" + TierLabel(f->tier) + ")";
      if (owned.files.empty()) label += "  - no file yet";
      if (ImGui::Selectable((label + "##" + key).c_str(), chosen)) trade_[p] = chosen ? std::string() : key;
    }
  }
  (void)u;
}

}  // namespace coreoflight
