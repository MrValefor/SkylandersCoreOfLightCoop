#include "toy_store/toy_store.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>

namespace coreoflight::toy_store {

namespace {

bool ReadFile(const std::filesystem::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

int EraIndex(const std::string& era) {
  for (size_t i = 0; i < kEras.size(); ++i) {
    if (era == kEras[i]) return int(i);
  }
  return -1;
}

std::string PackSource(Pack pack) {
  return "pack_t" + std::to_string(int(pack) + 1);
}

// Picks `count` different entries at random.
std::vector<const RosterFigure*> Sample(std::vector<const RosterFigure*> pool, size_t count, std::mt19937& rng) {
  std::shuffle(pool.begin(), pool.end(), rng);
  if (pool.size() > count) pool.resize(count);
  return pool;
}

bool CanPay(const Wallet& w, const Price& p) { return w.gold >= p.gold && w.tokens >= p.tokens; }

void PayFrom(Wallet& w, const Price& p) {
  w.gold -= p.gold;
  w.tokens -= p.tokens;
}

std::string PriceText(const Price& p) {
  std::string text;
  if (p.gold) text = std::to_string(p.gold) + " gold";
  if (p.tokens) {
    if (!text.empty()) text += " + ";
    text += std::to_string(p.tokens) + (p.tokens == 1 ? " token" : " tokens");
  }
  return text.empty() ? "free" : text;
}

bool IsReposeClass(const std::string& klass) {
  return klass.find("Series") != std::string::npos || klass == "LightCore";
}

// Soul-Links `key` to `player`; for a Series or LightCore version of a character the player
// already has, queues the move of the base figure's progress onto it (Series Repose Evolution).
void Unlock(const Roster& roster, Campaign& campaign, Player player, const std::string& key, const std::string& source) {
  OwnedFigure owned;
  owned.owner = player;
  owned.source = source;
  campaign.owned[key] = owned;

  const RosterFigure* fig = roster.Find(key);
  if (!fig || fig->is_relic() || !IsReposeClass(fig->klass)) return;
  const RosterFigure* base = nullptr;
  for (const auto& [other_key, other] : campaign.owned) {
    if (other_key == key || other.owner != player) continue;
    const RosterFigure* candidate = roster.Find(other_key);
    if (!candidate || candidate->is_relic() || candidate->character_id != fig->character_id) continue;
    // The plain figure first; else any earlier version of it.
    if (!base || (IsReposeClass(base->klass) && !IsReposeClass(candidate->klass))) base = candidate;
  }
  if (base) campaign.evolutions.push_back({base->key, key, player});
}

}  // namespace

const char* PlayerName(Player p) { return p == Player::kP1 ? "P1" : "P2"; }

std::optional<Player> ParsePlayer(const std::string& name) {
  if (name == "P1") return Player::kP1;
  if (name == "P2") return Player::kP2;
  return std::nullopt;
}

// ---- Roster ---------------------------------------------------------------------------------

std::optional<Roster> Roster::FromJson(const Json& json, std::string* error) {
  if (json.Get("format").AsInt() != 1) {
    if (error) *error = "roster: unknown format";
    return std::nullopt;
  }
  Roster roster;
  for (const Json& f : json.Get("figures").AsArray()) {
    RosterFigure fig;
    fig.key = f.Get("key").AsString();
    fig.character_id = uint16_t(f.Get("character_id").AsInt());
    fig.variant_id = uint16_t(f.Get("variant_id").AsInt());
    fig.name = f.Get("name").AsString();
    fig.catalog_name = f.Get("catalog_name").AsString();
    fig.tier = f.Get("tier").AsString();
    fig.element = f.Get("element").AsString();
    fig.game = f.Get("game").AsString();
    fig.era = f.Get("era").AsString();
    fig.category = f.Get("category").AsString();
    fig.klass = f.Get("class").AsString();
    fig.needs_dump = f.Get("needs_dump").AsBool();
    for (const Json& p : f.Get("parts").AsArray()) {
      fig.parts.push_back({uint16_t(p.Get("character_id").AsInt()), uint16_t(p.Get("variant_id").AsInt()),
                           p.Get("catalog_name").AsString()});
    }
    if (fig.key.empty() || fig.tier.empty() || fig.parts.empty() || roster.by_key_.count(fig.key)) {
      if (error) *error = "roster: bad or repeated figure \"" + fig.key + "\"";
      return std::nullopt;
    }
    roster.by_key_[fig.key] = roster.figures_.size();
    roster.figures_.push_back(std::move(fig));
  }
  return roster;
}

std::optional<Roster> Roster::Load(const std::filesystem::path& path, std::string* error) {
  std::string text;
  if (!ReadFile(path, text)) {
    if (error) *error = "can't read " + path.string();
    return std::nullopt;
  }
  std::optional<Json> json = Json::Parse(text, error);
  if (!json) return std::nullopt;
  return FromJson(*json, error);
}

const RosterFigure* Roster::Find(const std::string& key) const {
  auto it = by_key_.find(key);
  return it == by_key_.end() ? nullptr : &figures_[it->second];
}

// ---- Campaign -------------------------------------------------------------------------------

std::optional<Player> Campaign::OwnerOf(const std::string& key) const {
  auto it = owned.find(key);
  if (it == owned.end()) return std::nullopt;
  return it->second.owner;
}

std::vector<std::string> Campaign::OwnedBy(Player p) const {
  std::vector<std::string> keys;
  for (const auto& [key, fig] : owned) {
    if (fig.owner == p) keys.push_back(key);
  }
  return keys;
}

Json Campaign::ToJson() const {
  Json root;
  root["format"] = 1;
  Json& players = root["players"];
  for (Player p : {Player::kP1, Player::kP2}) {
    Json& w = players[PlayerName(p)];
    w["gold"] = wallet(p).gold;
    w["tokens"] = wallet(p).tokens;
    w["level_progress"] = wallet(p).level_progress;
  }
  Json& figs = root["figures"];
  figs.MutableObject();
  for (const auto& [key, fig] : owned) {
    Json& f = figs[key];
    f["owner"] = PlayerName(fig.owner);
    f["source"] = fig.source;
    f["seen_gold"] = fig.seen_gold;
    f["seen_level"] = fig.seen_level;
    Json::Array files;
    for (const std::string& file : fig.files) files.emplace_back(file);
    f["files"] = std::move(files);
  }
  Json& flags = root["completed"];
  for (const char* era : kEras) flags[era] = completed.count(era) != 0;
  Json::Array done;
  for (const std::string& era : sequel_drafts_done) done.emplace_back(era);
  root["sequel_drafts_done"] = std::move(done);
  if (draft) {
    Json& d = root["draft"];
    d["kind"] = draft->kind;
    Json::Array choices, pickers;
    for (const std::string& c : draft->choices) choices.emplace_back(c);
    for (Player p : draft->pickers) pickers.emplace_back(PlayerName(p));
    d["choices"] = std::move(choices);
    d["pickers"] = std::move(pickers);
    d["bonus"] = draft->bonus;
  } else {
    root["draft"] = Json();
  }
  Json::Array evos;
  for (const Evolution& e : evolutions) {
    Json j;
    j["from"] = e.from;
    j["to"] = e.to;
    j["owner"] = PlayerName(e.owner);
    evos.push_back(std::move(j));
  }
  root["pending_evolutions"] = std::move(evos);
  Json::Array bons;
  for (const PendingBonus& b : bonuses) {
    Json j;
    j["player"] = PlayerName(b.player);
    j["kind"] = b.kind;
    bons.push_back(std::move(j));
  }
  root["pending_bonuses"] = std::move(bons);
  return root;
}

std::optional<Campaign> Campaign::FromJson(const Json& json, std::string* error) {
  if (json.Get("format").AsInt() != 1) {
    if (error) *error = "campaign_save.json: unknown format";
    return std::nullopt;
  }
  Campaign c;
  for (Player p : {Player::kP1, Player::kP2}) {
    const Json& w = json.Get("players").Get(PlayerName(p));
    c.wallet(p).gold = std::max(0LL, w.Get("gold").AsInt());
    c.wallet(p).tokens = int(std::max(0LL, w.Get("tokens").AsInt()));
    c.wallet(p).level_progress = int(std::clamp(w.Get("level_progress").AsInt(), 0LL, 2LL));
  }
  for (const auto& [key, f] : json.Get("figures").AsObject()) {
    std::optional<Player> owner = ParsePlayer(f.Get("owner").AsString());
    if (!owner) {
      if (error) *error = "campaign_save.json: figure \"" + key + "\" has no owner";
      return std::nullopt;
    }
    OwnedFigure fig;
    fig.owner = *owner;
    fig.source = f.Get("source").AsString();
    fig.seen_gold = f.Get("seen_gold").AsInt(-1);
    fig.seen_level = int(f.Get("seen_level").AsInt(-1));
    for (const Json& file : f.Get("files").AsArray()) fig.files.push_back(file.AsString());
    c.owned[key] = fig;
  }
  for (const char* era : kEras) {
    if (json.Get("completed").Get(era).AsBool()) c.completed.insert(era);
  }
  for (const Json& era : json.Get("sequel_drafts_done").AsArray()) c.sequel_drafts_done.insert(era.AsString());
  const Json& d = json.Get("draft");
  if (d.is_object()) {
    Draft draft;
    draft.kind = d.Get("kind").AsString();
    for (const Json& k : d.Get("choices").AsArray()) draft.choices.push_back(k.AsString());
    for (const Json& p : d.Get("pickers").AsArray()) {
      if (std::optional<Player> player = ParsePlayer(p.AsString())) draft.pickers.push_back(*player);
    }
    draft.bonus = d.Get("bonus").AsString();
    if (!draft.choices.empty() && !draft.pickers.empty()) c.draft = std::move(draft);
  }
  for (const Json& e : json.Get("pending_evolutions").AsArray()) {
    std::optional<Player> owner = ParsePlayer(e.Get("owner").AsString());
    if (owner) c.evolutions.push_back({e.Get("from").AsString(), e.Get("to").AsString(), *owner});
  }
  for (const Json& b : json.Get("pending_bonuses").AsArray()) {
    std::optional<Player> player = ParsePlayer(b.Get("player").AsString());
    if (player) c.bonuses.push_back({*player, b.Get("kind").AsString()});
  }
  return c;
}

std::optional<Campaign> Campaign::Load(const std::filesystem::path& path, std::string* error) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return Campaign{};
  std::string text;
  if (!ReadFile(path, text)) {
    if (error) *error = "can't read " + path.string();
    return std::nullopt;
  }
  std::optional<Json> json = Json::Parse(text, error);
  if (!json) return std::nullopt;
  return FromJson(*json, error);
}

bool Campaign::Save(const std::filesystem::path& path, std::string* error) const {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::filesystem::path tmp = path;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    const std::string text = ToJson().Dump();
    out.write(text.data(), std::streamsize(text.size()));
    if (!out) {
      if (error) *error = "can't write " + tmp.string();
      return false;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    if (error) *error = "can't replace " + path.string() + ": " + ec.message();
    std::filesystem::remove(tmp, ec);
    return false;
  }
  return true;
}

// ---- Shop -----------------------------------------------------------------------------------

const std::vector<PackInfo>& Packs() {
  static const std::vector<PackInfo> packs = {
      {Pack::kTier1, "Tier 1 Core Pack", "1", {5000, 0}, std::nullopt},
      {Pack::kTier2, "Tier 2 Core / LightCore Pack", "2", {10000, 0}, std::nullopt},
      {Pack::kTier3, "Tier 3 Gimmick Pack", "3", {18000, 0}, Price{0, 2}},
      {Pack::kTier4, "Tier 4 Powerhouse / Visual Variant", "4", {25000, 0}, Price{0, 3}},
      {Pack::kTier5, "Tier 5 Eon's Elite Trophy Pack", "5", {40000, 0}, Price{0, 5}},
  };
  return packs;
}

const PackInfo& InfoOf(Pack pack) { return Packs()[size_t(pack)]; }

Price RelicPrice(const RosterFigure& relic) {
  if (relic.category == "adventure_key") return {8000, 0};
  if (relic.category == "trophy") return {12000, 0};
  return {4000, 0};
}

std::vector<const RosterFigure*> LockedInTier(const Roster& roster, const Campaign& campaign, const std::string& tier) {
  std::vector<const RosterFigure*> out;
  for (const RosterFigure& f : roster.figures()) {
    if (f.tier == tier && Offered(roster, campaign, f)) out.push_back(&f);
  }
  return out;
}

bool PlayableIn(const Roster& roster, const RosterFigure& figure, const std::string& era) {
  const int running = EraIndex(era);
  if (running < 0) return false;
  const int game = EraIndex(figure.era);
  if (game >= 0 && game <= running) return true;
  if (figure.is_relic() || figure.category == "swapper") return false;
  for (const RosterFigure& other : roster.figures()) {
    if (!other.is_relic() && other.character_id == figure.character_id && EraIndex(other.era) >= 0 &&
        EraIndex(other.era) <= running) {
      return true;
    }
  }
  return false;
}

bool Offered(const Roster& roster, const Campaign& campaign, const RosterFigure& figure) {
  return campaign.Available(figure.key) && (campaign.era.empty() || PlayableIn(roster, figure, campaign.era));
}

Result StartStarterDraft(const Roster& roster, Campaign& campaign, const std::string& era, std::mt19937& rng) {
  if (campaign.started()) return {false, "The campaign has already started."};
  std::vector<const RosterFigure*> pool;
  for (const RosterFigure* f : LockedInTier(roster, campaign, "starter")) {
    if (PlayableIn(roster, *f, era)) pool.push_back(f);
  }
  pool = Sample(std::move(pool), 3, rng);
  if (pool.size() < 2) return {false, "Too few Starter Tier figures for this game's draft."};
  Draft d;
  d.kind = "starter";
  for (const RosterFigure* f : pool) d.choices.push_back(f->key);
  d.pickers = {Player::kP1, Player::kP2};
  campaign.draft = std::move(d);
  return {true, "Starter draft: P1 picks first, then P2."};
}

Result StartSequelDraft(const Roster& roster, Campaign& campaign, const std::string& era, std::mt19937& rng) {
  const int index = EraIndex(era);
  if (index <= 0) return {false, "No sequel draft for this game."};
  if (campaign.sequel_drafts_done.count(era)) return {false, "This game's draft already ran."};
  if (!campaign.completed.count(kEras[size_t(index - 1)])) return {false, "Clear the game before it first."};
  if (campaign.draft) return {false, "Finish the draft that is open first."};

  std::string category, bonus, klass;
  std::string tier = "3";
  if (era == "giants") category = "giant";
  else if (era == "swap_force") category = "swapper";
  else if (era == "trap_team") category = "trap_master", bonus = "basic_trap";
  else if (era == "superchargers") category = "supercharger", bonus = "land_vehicle";
  else category = "sensei", klass = "Sensei", tier = "4";  // imaginators: the roster has no Creation Crystals

  std::vector<const RosterFigure*> pool;
  for (const RosterFigure* f : LockedInTier(roster, campaign, tier)) {
    if (f->category == category && f->era == era && (klass.empty() || f->klass == klass)) pool.push_back(f);
  }
  pool = Sample(std::move(pool), 3, rng);
  if (pool.size() < 2) return {false, "Too few locked figures left for this game's draft."};
  Draft d;
  d.kind = "sequel:" + era;
  for (const RosterFigure* f : pool) d.choices.push_back(f->key);
  d.pickers = {Player::kP1, Player::kP2};
  d.bonus = bonus;
  campaign.draft = std::move(d);
  campaign.sequel_drafts_done.insert(era);
  return {true, "Sequel draft: P1 picks first, then P2."};
}

Result StartElementalDraft(const Roster& roster, Campaign& campaign, Player player, const std::string& element,
                           std::mt19937& rng) {
  if (campaign.draft) return {false, "Finish the draft that is open first."};
  Wallet& w = campaign.wallet(player);
  if (!CanPay(w, kElementalDraftPrice)) return {false, "Needs " + PriceText(kElementalDraftPrice) + "."};
  std::vector<const RosterFigure*> pool;
  for (const RosterFigure& f : roster.figures()) {
    if (!f.is_relic() && f.element == element && Offered(roster, campaign, f)) pool.push_back(&f);
  }
  if (pool.empty()) return {false, "No locked " + element + " figures left."};
  pool = Sample(std::move(pool), 3, rng);
  PayFrom(w, kElementalDraftPrice);
  Draft d;
  d.kind = "elemental:" + element;
  for (const RosterFigure* f : pool) d.choices.push_back(f->key);
  d.pickers = {player};
  campaign.draft = std::move(d);
  return {true, std::string(PlayerName(player)) + " picks one of " + std::to_string(pool.size()) + "."};
}

Result PickDraft(const Roster& roster, Campaign& campaign, Player player, const std::string& choice) {
  const std::string key = choice;  // `choice` may be one of the draft's own strings, erased below
  if (!campaign.draft) return {false, "No draft is open."};
  Draft& d = *campaign.draft;
  if (d.pickers.empty() || d.pickers.front() != player) return {false, "It isn't this player's pick."};
  auto it = std::find(d.choices.begin(), d.choices.end(), key);
  if (it == d.choices.end()) return {false, "Not one of the choices."};
  const std::string source = d.kind.rfind("elemental:", 0) == 0 ? "elemental_draft"
                             : d.kind == "starter"              ? "starter_draft"
                                                                : "sequel_draft";
  Unlock(roster, campaign, player, key, source);
  if (!d.bonus.empty()) campaign.bonuses.push_back({player, d.bonus});
  d.choices.erase(it);
  d.pickers.erase(d.pickers.begin());
  if (d.pickers.empty() || d.choices.empty()) campaign.draft.reset();
  const RosterFigure* fig = roster.Find(key);
  return {true, std::string(PlayerName(player)) + " Soul-Linked " + (fig ? fig->name : key) + ".", {key}};
}

Result BuyPack(const Roster& roster, Campaign& campaign, Player player, Pack pack, Pay pay, std::mt19937& rng) {
  const PackInfo& info = InfoOf(pack);
  if (pay == Pay::kTokens && !info.token_price) return {false, "This pack is sold for gold only."};
  const Price price = pay == Pay::kTokens ? *info.token_price : info.gold_price;
  Wallet& w = campaign.wallet(player);
  if (!CanPay(w, price)) return {false, "Needs " + PriceText(price) + "."};
  std::vector<const RosterFigure*> pool = LockedInTier(roster, campaign, info.tier);
  if (pool.empty()) return {false, "Every figure of this tier is unlocked."};
  std::uniform_int_distribution<size_t> pick(0, pool.size() - 1);
  const RosterFigure* fig = pool[pick(rng)];
  PayFrom(w, price);
  Unlock(roster, campaign, player, fig->key, PackSource(pack));
  return {true, std::string(PlayerName(player)) + " pulled " + fig->name + ".", {fig->key}};
}

Result BuyRelic(const Roster& roster, Campaign& campaign, Player player, const std::string& key) {
  const RosterFigure* fig = roster.Find(key);
  if (!fig || !fig->is_relic()) return {false, "Not in the relic section."};
  if (campaign.IsUnlocked(key)) return {false, fig->name + " is already owned."};
  if (campaign.out_of_stock.count(key)) return {false, fig->name + " needs a dump of the real toy in the stock folder."};
  if (!Offered(roster, campaign, *fig)) return {false, fig->name + " doesn't work in this game."};
  const Price price = RelicPrice(*fig);
  Wallet& w = campaign.wallet(player);
  if (!CanPay(w, price)) return {false, "Needs " + PriceText(price) + "."};
  PayFrom(w, price);
  Unlock(roster, campaign, player, key, "relic_shop");
  return {true, std::string(PlayerName(player)) + " bought " + fig->name + ".", {key}};
}

Result Trade(Campaign& campaign, const std::string& key_a, const std::string& key_b) {
  auto a = campaign.owned.find(key_a), b = campaign.owned.find(key_b);
  if (a == campaign.owned.end() || b == campaign.owned.end()) return {false, "Both figures must be owned."};
  if (a->second.owner == b->second.owner) return {false, "A trade needs one figure from each player."};
  std::swap(a->second.owner, b->second.owner);
  a->second.source = b->second.source = "trade";
  return {true, "Traded.", {key_a, key_b}};
}

Result Give(Campaign& campaign, const std::string& key) {
  auto it = campaign.owned.find(key);
  if (it == campaign.owned.end()) return {false, "Not owned."};
  it->second.owner = Other(it->second.owner);
  it->second.source = "trade";
  return {true, std::string("Given to ") + PlayerName(it->second.owner) + ".", {key}};
}

void ObserveFigure(Campaign& campaign, const std::string& key, long long gold, int level) {
  auto it = campaign.owned.find(key);
  if (it == campaign.owned.end()) return;
  OwnedFigure& fig = it->second;
  Wallet& w = campaign.wallet(fig.owner);
  // The first look only notes where the figure stands: gold and levels it came with aren't earned.
  if (fig.seen_gold >= 0 && gold > fig.seen_gold) w.gold += gold - fig.seen_gold;
  if (fig.seen_level >= 0 && level > fig.seen_level) {
    w.level_progress += level - fig.seen_level;
    w.tokens += w.level_progress / 3;
    w.level_progress %= 3;
  }
  // Gold spent in the game (upgrades, hats) lowers the mark, so only new gold counts later.
  fig.seen_gold = gold;
  fig.seen_level = std::max(fig.seen_level, level);
}

std::optional<Player> OwnerOfFile(const Campaign& campaign, const std::string& relative_path) {
  auto fold = [](std::string s) {
    for (char& c : s) {
      if (c == '\\') c = '/';
      if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return s;
  };
  const std::string want = fold(relative_path);
  for (const auto& [key, fig] : campaign.owned) {
    for (const std::string& file : fig.files) {
      if (fold(file) == want) return fig.owner;
    }
  }
  return std::nullopt;
}

void CompleteEra(Campaign& campaign, const std::string& era) {
  if (EraIndex(era) >= 0) campaign.completed.insert(era);
}

int LevelCap(const Roster& roster, const Campaign& campaign, const std::string& era, const RosterFigure& figure) {
  if (era == "ssa") return 10;
  if (era == "giants") return figure.category == "giant" ? 17 : 15;
  if (era == "imaginators" && figure.category == "creation_crystal") {
    int senseis = 0;
    for (const auto& [key, owned] : campaign.owned) {
      const RosterFigure* f = roster.Find(key);
      if (f && f->tier == "4" && f->category == "sensei") ++senseis;
    }
    return 20 + senseis;
  }
  return 20;
}

}  // namespace coreoflight::toy_store
