#pragma once

// The Toy Store mod: a two-player co-op progression where the roster is earned, not all there
// from the start. Rules from tools/toy_store/spec/mod_rules_spec.csv; the figures allowed and
// their tiers from assets/toy_store/roster_tiers.json (tools/toy_store/make_roster_tiers.py).
//
// This file is the rules only, without UI, files on disk or figure dumps, so it is unit-tested
// (tests/toy_store_test.cpp). The launcher's Toy Store screen draws it and turns unlocks into
// figure files; the games' portal menu reads campaign_save.json to show each player only the
// figures Soul-Linked to them.

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "toy_store/json.h"

namespace coreoflight::toy_store {

enum class Player { kP1 = 0, kP2 = 1 };
const char* PlayerName(Player p);  // "P1" / "P2"
std::optional<Player> ParsePlayer(const std::string& name);
inline Player Other(Player p) { return p == Player::kP1 ? Player::kP2 : Player::kP1; }

// ---- The roster ----------------------------------------------------------------------------

struct FigurePart {
  uint16_t character_id = 0, variant_id = 0;
  std::string catalog_name;
};

struct RosterFigure {
  std::string key;  // "<character_id>-<variant_id>" of the first part (a swapper's top)
  uint16_t character_id = 0, variant_id = 0;
  std::string name, catalog_name;
  std::string tier;      // "starter", "1".."5", "relics"
  std::string element;   // "fire", ...; empty for relics
  std::string game;      // "Spyro's Adventure", ...
  std::string era;       // the campaign flag of its game: "ssa", "giants", ...
  std::string category;  // skylander, giant, swapper, trap_master, supercharger, sensei, relic, adventure_key, trophy
  std::string klass;     // the spec's own class ("Series 2 Core", "In-Game Variant", ...)
  std::vector<FigurePart> parts;  // a swapper's two halves, else one
  // Can't be made blank (Imaginators' toys): unlocked only from a dump of the real toy in the stock.
  bool needs_dump = false;

  bool is_relic() const { return tier == "relics"; }
};

class Roster {
 public:
  static std::optional<Roster> FromJson(const Json& json, std::string* error = nullptr);
  static std::optional<Roster> Load(const std::filesystem::path& path, std::string* error = nullptr);

  const std::vector<RosterFigure>& figures() const { return figures_; }
  const RosterFigure* Find(const std::string& key) const;

 private:
  std::vector<RosterFigure> figures_;
  std::map<std::string, size_t> by_key_;
};

// ---- The campaign ---------------------------------------------------------------------------

// The six games' campaign flags, in release order.
inline constexpr std::array<const char*, 6> kEras = {"ssa", "giants", "swap_force", "trap_team", "superchargers",
                                                     "imaginators"};

struct Wallet {
  long long gold = 0;
  int tokens = 0;
  int level_progress = 0;  // levels gained toward the next Portal Token (0-2)
};

struct OwnedFigure {
  Player owner = Player::kP1;
  std::string source;      // how it was unlocked: "starter_draft", "pack_t2", "elemental_draft", "trade", ...
  long long seen_gold = -1;  // the figure's gold when last banked; -1 before the first look
  int seen_level = -1;       // its level when last looked at
  // Its figure files, relative to the figure folder with '/' ("Giants/Bouncer.dump"; a swapper's
  // top, then its bottom). Empty until the launcher made them; the games' portal menu offers a file
  // only to the player it lists.
  std::vector<std::string> files;
};

// A draft in progress: shared `choices`, picked one at a time by the players in `pickers`.
struct Draft {
  std::string kind;  // "starter", "sequel:<era>", "elemental:<element>"
  std::vector<std::string> choices;
  std::vector<Player> pickers;  // who picks next is pickers.front()
  std::string bonus;            // a sequel draft's extra for each picker: "basic_trap", "land_vehicle", or empty
};

// Progress to move from a base figure onto a newly unlocked version of it (Series Repose
// Evolution): the screen copies level, XP, gold and hat from `from`'s file into `to`'s.
struct Evolution {
  std::string from, to;
  Player owner = Player::kP1;
};

// An item the rules grant but the roster has no row for (a sequel draft's basic trap or land
// vehicle): the screen lets the player choose it from the catalog.
struct PendingBonus {
  Player player = Player::kP1;
  std::string kind;
};

struct Campaign {
  std::array<Wallet, 2> wallets;
  std::map<std::string, OwnedFigure> owned;  // by roster key
  std::set<std::string> completed;           // campaign flags of the games cleared
  std::set<std::string> sequel_drafts_done;  // eras whose one-time draft has run
  std::optional<Draft> draft;
  std::vector<Evolution> evolutions;
  std::vector<PendingBonus> bonuses;
  // Not saved: the needs_dump figures with no dump in the stock right now. The shop leaves them out.
  std::set<std::string> out_of_stock;
  // Not saved: the game being played ("ssa", ...). The shop then offers only figures it can play
  // (spec: "Only SSA-native figures & relics are eligible"); empty offers everything.
  std::string era;

  Wallet& wallet(Player p) { return wallets[size_t(p)]; }
  const Wallet& wallet(Player p) const { return wallets[size_t(p)]; }
  bool started() const { return !owned.empty() || draft.has_value(); }
  bool IsUnlocked(const std::string& key) const { return owned.count(key) != 0; }
  // Locked and in stock: what packs, drafts and the relic shop can hand out.
  bool Available(const std::string& key) const { return !IsUnlocked(key) && !out_of_stock.count(key); }
  std::optional<Player> OwnerOf(const std::string& key) const;
  std::vector<std::string> OwnedBy(Player p) const;

  Json ToJson() const;
  static std::optional<Campaign> FromJson(const Json& json, std::string* error = nullptr);
  // A missing file is a new campaign; a damaged one gives nullopt (the screen won't overwrite it).
  static std::optional<Campaign> Load(const std::filesystem::path& path, std::string* error = nullptr);
  // Written to a temporary file next to it, then moved over it.
  bool Save(const std::filesystem::path& path, std::string* error = nullptr) const;
};

// ---- The shop -------------------------------------------------------------------------------

enum class Pack { kTier1, kTier2, kTier3, kTier4, kTier5 };

struct Price {
  long long gold = 0;
  int tokens = 0;
};

struct PackInfo {
  Pack pack;
  const char* name;
  const char* tier;                // the roster tier it pulls from
  Price gold_price;                // what it costs in gold
  std::optional<Price> token_price;  // or in tokens instead, where the spec allows it
};
const std::vector<PackInfo>& Packs();
const PackInfo& InfoOf(Pack pack);

// The Elemental 3-Choice Draft: gold and a token together.
inline constexpr Price kElementalDraftPrice{15000, 1};

// The relic section's prices. The spec sells relics, adventure keys and trophies apart from the
// packs without naming a price, so these are placeholders until the owner sets them.
Price RelicPrice(const RosterFigure& relic);

enum class Pay { kGold, kTokens };

struct Result {
  Result(bool ok_, std::string message_, std::vector<std::string> keys_ = {})
      : ok(ok_), message(std::move(message_)), keys(std::move(keys_)) {}
  bool ok = false;
  std::string message;           // why not, or what happened
  std::vector<std::string> keys;  // the figures unlocked
};

// Figures nobody owns yet in a tier, and in stock (any tier but "relics").
std::vector<const RosterFigure*> LockedInTier(const Roster& roster, const Campaign& campaign, const std::string& tier);

// Starts the campaign's starter draft: 3 random Starter Tier figures that `era`'s game can play
// (from that game or an earlier one: a game doesn't know later games' characters), P1 picks one,
// then P2.
Result StartStarterDraft(const Roster& roster, Campaign& campaign, const std::string& era, std::mt19937& rng);

// Locked, in stock and playable in campaign.era: what packs, drafts and the relic shop hand out.
bool Offered(const Roster& roster, const Campaign& campaign, const RosterFigure& figure);

// Whether `era`'s game can play a figure: it comes from that game or an earlier one, or it is a
// later version of a character an earlier game has (the games go by the character id: Series 2
// Chop Chop plays as Chop Chop in Spyro's Adventure).
bool PlayableIn(const Roster& roster, const RosterFigure& figure, const std::string& era);

// The one-time draft when `era` boots after the game before it was cleared: 3 random locked
// figures of the game's gimmick class (Giants, Swappers, standard Trap Masters, SuperChargers,
// Senseis), each player drafts one. Nothing when it ran before or the earlier game isn't cleared.
Result StartSequelDraft(const Roster& roster, Campaign& campaign, const std::string& era, std::mt19937& rng);

// The Elemental 3-Choice Draft for one player: pays, rolls 3 locked figures of `element`.
Result StartElementalDraft(const Roster& roster, Campaign& campaign, Player player, const std::string& element,
                           std::mt19937& rng);

// The draft's next picker claims `key` (one of its choices). The rest stay locked (back in the pool).
Result PickDraft(const Roster& roster, Campaign& campaign, Player player, const std::string& choice);

// Buys one pack: pays, pulls one random locked figure of the tier, Soul-Links it to `player`.
Result BuyPack(const Roster& roster, Campaign& campaign, Player player, Pack pack, Pay pay, std::mt19937& rng);

// Buys a relic, adventure key or trophy from the relic section.
Result BuyRelic(const Roster& roster, Campaign& campaign, Player player, const std::string& key);

// Trading Post: the two figures change owners (both must be owned, one by each player).
Result Trade(Campaign& campaign, const std::string& key_a, const std::string& key_b);
// Or one figure goes to the other player for nothing.
Result Give(Campaign& campaign, const std::string& key);

// What the launcher sees on a Soul-Linked figure's file: the gold it gained since the last look
// goes into its owner's wallet; every 3 levels it gained give a Portal Token.
void ObserveFigure(Campaign& campaign, const std::string& key, long long gold, int level);

// The owner of a figure file (relative path as in OwnedFigure::files, any case), if the campaign
// lists it.
std::optional<Player> OwnerOfFile(const Campaign& campaign, const std::string& relative_path);

// Marks a game's campaign cleared.
void CompleteEra(Campaign& campaign, const std::string& era);

// The level ceiling of a figure in a game (the spec's "game-aware level caps").
int LevelCap(const Roster& roster, const Campaign& campaign, const std::string& era, const RosterFigure& figure);

}  // namespace coreoflight::toy_store
