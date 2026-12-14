// toy_store.h: the Toy Store mod's rules on the real roster (assets/toy_store/roster_tiers.json)
// and a scratch campaign_save.json, no game or user data.

#include <cstdio>
#include <filesystem>
#include <random>
#include <set>
#include <string>

#include "toy_store/toy_store.h"

using namespace coreoflight::toy_store;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

static OwnedFigure MakeOwned(Player owner, const char* source) {
  OwnedFigure fig;
  fig.owner = owner;
  fig.source = source;
  return fig;
}

static void TestJson() {
  std::string error;
  auto j = Json::Parse(R"({"a": [1, 2.5, "xé\n"], "b": {"c": null, "d": true}})", &error);
  CHECK(j.has_value());
  CHECK(j->Get("a").AsArray().size() == 3);
  CHECK(j->Get("a").AsArray()[2].AsString() == "x\xC3\xA9\n");
  CHECK(j->Get("b").Get("d").AsBool());
  auto again = Json::Parse(j->Dump());
  CHECK(again && again->Dump() == j->Dump());
  CHECK(!Json::Parse("{\"a\": 1,}"));
  CHECK(!Json::Parse("[1 2]"));
  CHECK(!Json::Parse("\"open"));
}

static void TestRoster(const Roster& roster) {
  CHECK(roster.figures().size() > 300);
  const RosterFigure* blast = roster.Find("2004-8192");
  CHECK(blast && blast->category == "swapper" && blast->parts.size() == 2);
  const RosterFigure* eye = roster.Find("114-4614");
  CHECK(eye && eye->category == "giant" && eye->tier == "3");
  const RosterFigure* pirate = roster.Find("302-0");
  CHECK(pirate && pirate->is_relic() && pirate->category == "adventure_key");
  for (const RosterFigure& f : roster.figures()) {
    CHECK(f.is_relic() || !f.element.empty());
  }
}

static void TestStarterDraft(const Roster& roster) {
  std::mt19937 rng(1);
  Campaign c;
  CHECK(StartStarterDraft(roster, c, "ssa", rng).ok);
  CHECK(c.draft && c.draft->choices.size() == 3);
  CHECK(!StartStarterDraft(roster, c, "ssa", rng).ok);  // once only
  const std::string first = c.draft->choices[0], second = c.draft->choices[1];
  CHECK(!PickDraft(roster, c, Player::kP2, first).ok);  // P1 picks first
  CHECK(PickDraft(roster, c, Player::kP1, first).ok);
  CHECK(!PickDraft(roster, c, Player::kP2, first).ok);  // taken
  CHECK(PickDraft(roster, c, Player::kP2, second).ok);
  CHECK(!c.draft);
  CHECK(c.OwnerOf(first) == Player::kP1 && c.OwnerOf(second) == Player::kP2);
  CHECK(roster.Find(first)->tier == "starter");
  // Spyro's Adventure can't play later games' characters: its starters are its own.
  for (int seed = 0; seed < 50; ++seed) {
    std::mt19937 r(seed);
    Campaign fresh;
    CHECK(StartStarterDraft(roster, fresh, "ssa", r).ok);
    for (const std::string& k : fresh.draft->choices) CHECK(roster.Find(k)->era == "ssa");
  }
  Campaign later;
  CHECK(StartStarterDraft(roster, later, "trap_team", rng).ok);
  for (const std::string& k : later.draft->choices) CHECK(PlayableIn(roster, *roster.Find(k), "trap_team"));
}

static void TestPacksAndWallets(const Roster& roster) {
  std::mt19937 rng(2);
  Campaign c;
  CHECK(!BuyPack(roster, c, Player::kP1, Pack::kTier1, Pay::kGold, rng).ok);  // no gold
  c.wallet(Player::kP1).gold = 5000;
  Result r = BuyPack(roster, c, Player::kP1, Pack::kTier1, Pay::kGold, rng);
  CHECK(r.ok && r.keys.size() == 1 && c.wallet(Player::kP1).gold == 0);
  CHECK(roster.Find(r.keys[0])->tier == "1" && c.OwnerOf(r.keys[0]) == Player::kP1);
  CHECK(!BuyPack(roster, c, Player::kP1, Pack::kTier1, Pay::kTokens, rng).ok);  // gold only
  c.wallet(Player::kP2).tokens = 2;
  r = BuyPack(roster, c, Player::kP2, Pack::kTier3, Pay::kTokens, rng);
  CHECK(r.ok && c.wallet(Player::kP2).tokens == 0 && roster.Find(r.keys[0])->tier == "3");

  // A pack never pulls a figure someone owns: buy out Tier 5 (14 figures).
  c.wallet(Player::kP1).tokens = 5 * 20;
  std::set<std::string> pulled;
  for (int i = 0; i < 14; ++i) {
    r = BuyPack(roster, c, Player::kP1, Pack::kTier5, Pay::kTokens, rng);
    CHECK(r.ok);
    if (r.ok) pulled.insert(r.keys[0]);
  }
  CHECK(pulled.size() == 14);
  CHECK(!BuyPack(roster, c, Player::kP1, Pack::kTier5, Pay::kTokens, rng).ok);
  CHECK(c.wallet(Player::kP1).tokens == 5 * 20 - 5 * 14);  // the failed buy cost nothing
}

static void TestElementalDraft(const Roster& roster) {
  std::mt19937 rng(3);
  Campaign c;
  c.wallet(Player::kP2) = {20000, 1, 0};
  CHECK(StartElementalDraft(roster, c, Player::kP2, "water", rng).ok);
  CHECK(c.wallet(Player::kP2).gold == 5000 && c.wallet(Player::kP2).tokens == 0);
  CHECK(c.draft && c.draft->choices.size() == 3);
  for (const std::string& k : c.draft->choices) CHECK(roster.Find(k)->element == "water");
  const std::string pick = c.draft->choices[1];
  const std::string back = c.draft->choices[0];
  CHECK(!PickDraft(roster, c, Player::kP1, pick).ok);
  CHECK(PickDraft(roster, c, Player::kP2, pick).ok);
  CHECK(!c.draft && c.IsUnlocked(pick) && !c.IsUnlocked(back));  // the other two went back
}

static bool IsSameCharacter(const Roster& roster, const std::string& a, const std::string& b) {
  const RosterFigure* fa = roster.Find(a);
  const RosterFigure* fb = roster.Find(b);
  return fa && fb && fa->character_id == fb->character_id;
}

static void TestReposeEvolution(const Roster& roster) {
  Campaign c;
  std::mt19937 rng(4);
  c.owned["5-0"] = MakeOwned(Player::kP1, "starter_draft");  // Terrafin
  // Buy out Tier 2: Terrafin (Series 2) and Knockout Terrafin (Series 3) take Terrafin's progress.
  c.wallet(Player::kP1).gold = 10000LL * 200;
  while (BuyPack(roster, c, Player::kP1, Pack::kTier2, Pay::kGold, rng).ok) {
  }
  int terrafins = 0;
  for (const Evolution& e : c.evolutions) {
    CHECK(e.owner == Player::kP1);
    CHECK(IsSameCharacter(roster, e.from, e.to));
    if (e.to == "5-6145" || e.to == "5-10245") {
      CHECK(e.from == "5-0");
      ++terrafins;
    }
    CHECK(e.to != "5-0" && e.to != "29-0");  // a plain figure takes nothing
  }
  CHECK(terrafins == 2);
}

static void TestSequelDraft(const Roster& roster) {
  std::mt19937 rng(5);
  Campaign c;
  CHECK(!StartSequelDraft(roster, c, "giants", rng).ok);  // SSA not cleared
  CompleteEra(c, "ssa");
  CHECK(StartSequelDraft(roster, c, "giants", rng).ok);
  for (const std::string& k : c.draft->choices) CHECK(roster.Find(k)->category == "giant");
  CHECK(PickDraft(roster, c, Player::kP1, c.draft->choices[0]).ok);
  CHECK(PickDraft(roster, c, Player::kP2, c.draft->choices[0]).ok);
  CHECK(!StartSequelDraft(roster, c, "giants", rng).ok);  // one time only

  CompleteEra(c, "swap_force");
  CHECK(StartSequelDraft(roster, c, "trap_team", rng).ok);
  CHECK(c.draft->bonus == "basic_trap");
  CHECK(PickDraft(roster, c, Player::kP1, c.draft->choices[0]).ok);
  CHECK(c.bonuses.size() == 1 && c.bonuses[0].player == Player::kP1);
}

static void TestTradingAndBanking() {
  Campaign c;
  c.owned["21-0"] = MakeOwned(Player::kP1, "starter_draft");
  c.owned["27-0"] = MakeOwned(Player::kP2, "starter_draft");
  CHECK(!Trade(c, "21-0", "21-0").ok);
  CHECK(Trade(c, "21-0", "27-0").ok);
  CHECK(c.OwnerOf("21-0") == Player::kP2 && c.OwnerOf("27-0") == Player::kP1);
  CHECK(Give(c, "21-0").ok && c.OwnerOf("21-0") == Player::kP1);

  ObserveFigure(c, "21-0", 300, 4);  // first look: nothing banked
  CHECK(c.wallet(Player::kP1).gold == 0 && c.wallet(Player::kP1).tokens == 0);
  ObserveFigure(c, "21-0", 1300, 6);  // +1000 gold, +2 levels
  CHECK(c.wallet(Player::kP1).gold == 1000 && c.wallet(Player::kP1).tokens == 0);
  ObserveFigure(c, "21-0", 200, 7);  // spent gold in game; 3rd level gives a token
  CHECK(c.wallet(Player::kP1).gold == 1000 && c.wallet(Player::kP1).tokens == 1);
  ObserveFigure(c, "21-0", 700, 7);  // new gold after spending counts
  CHECK(c.wallet(Player::kP1).gold == 1500);
}

static void TestEraFilter(const Roster& roster) {
  // In Spyro's Adventure the shop offers only what it can play: its own figures and relics, and
  // later versions of its characters (Series 2 Chop Chop), not Giants' or Trap Team's characters.
  Campaign c;
  c.era = "ssa";
  CHECK(PlayableIn(roster, *roster.Find("30-6145"), "ssa"));    // Chop Chop (Series 2)
  CHECK(!PlayableIn(roster, *roster.Find("114-4614"), "ssa"));  // Eye-Brawl, a Giant
  CHECK(PlayableIn(roster, *roster.Find("114-4614"), "giants"));
  std::mt19937 rng(8);
  c.wallet(Player::kP1).gold = 10000LL * 100;
  while (BuyPack(roster, c, Player::kP1, Pack::kTier2, Pay::kGold, rng).ok) {
  }
  CHECK(!c.owned.empty());
  for (const auto& [key, owned] : c.owned) CHECK(PlayableIn(roster, *roster.Find(key), "ssa"));
  CHECK(LockedInTier(roster, c, "2").empty());
  c.era = "giants";
  CHECK(!LockedInTier(roster, c, "2").empty());  // Giants' own cores open up with Giants
  c.era = "ssa";
  CHECK(!BuyRelic(roster, c, Player::kP1, "3202-8192").ok);  // Platinum Sheep is Swap Force's
  CHECK(BuyRelic(roster, c, Player::kP1, "302-0").ok);       // Pirate Seas is Spyro's Adventure's
}

static void TestStock(const Roster& roster) {
  // Imaginators' toys need a real dump: without one in stock the shop doesn't offer them.
  Campaign c;
  for (const RosterFigure& f : roster.figures()) {
    if (f.needs_dump) c.out_of_stock.insert(f.key);
  }
  CHECK(c.out_of_stock.size() > 40);
  std::mt19937 rng(7);
  c.wallet(Player::kP1).tokens = 3 * 200;
  while (BuyPack(roster, c, Player::kP1, Pack::kTier4, Pay::kTokens, rng).ok) {
  }
  for (const auto& [key, owned] : c.owned) CHECK(!roster.Find(key)->needs_dump);
  const RosterFigure* sensei = nullptr;
  for (const RosterFigure& f : roster.figures()) {
    if (f.needs_dump && !f.is_relic()) sensei = &f;
  }
  CHECK(sensei && sensei->game == "Imaginators");
  c.out_of_stock.erase(sensei->key);  // a dump of it came into the stock
  CHECK(BuyPack(roster, c, Player::kP1, Pack::kTier4, Pay::kTokens, rng).ok);
  CHECK(c.IsUnlocked(sensei->key));
  c.wallet(Player::kP2).gold = 100000;
  const RosterFigure* chest = roster.Find("235-20481");
  CHECK(chest && chest->needs_dump);
  c.out_of_stock.insert("235-20481");
  CHECK(!BuyRelic(roster, c, Player::kP2, "235-20481").ok);
}

static void TestLevelCaps(const Roster& roster) {
  Campaign c;
  const RosterFigure* giant = roster.Find("114-4614");
  const RosterFigure* core = roster.Find("21-0");
  CHECK(LevelCap(roster, c, "ssa", *core) == 10);
  CHECK(LevelCap(roster, c, "giants", *core) == 15);
  CHECK(LevelCap(roster, c, "giants", *giant) == 17);
  CHECK(LevelCap(roster, c, "trap_team", *core) == 20);
}

static void TestSaveLoad(const Roster& roster, const std::filesystem::path& dir) {
  std::mt19937 rng(6);
  Campaign c;
  c.wallet(Player::kP2) = {1234, 3, 2};
  StartStarterDraft(roster, c, "ssa", rng);
  PickDraft(roster, c, Player::kP1, c.draft->choices[0]);
  CompleteEra(c, "ssa");
  c.evolutions.push_back({"5-0", "5-6145", Player::kP2});
  c.owned["2004-8192"] = MakeOwned(Player::kP2, "pack_t3");
  c.owned["2004-8192"].files = {"Swap Force/Blast Zone Top.dump", "Swap Force/Blast Zone Bottom.dump"};
  CHECK(OwnerOfFile(c, "swap force\\blast zone bottom.DUMP") == Player::kP2);
  CHECK(!OwnerOfFile(c, "Swap Force/Wash Buckler Top.dump"));
  const auto path = dir / "campaign_save.json";
  std::string error;
  CHECK(c.Save(path, &error));
  auto back = Campaign::Load(path, &error);
  CHECK(back.has_value());
  if (back) {
    CHECK(back->ToJson().Dump() == c.ToJson().Dump());
    CHECK(back->draft && back->draft->pickers.size() == 1 && back->draft->pickers[0] == Player::kP2);
    CHECK(back->wallet(Player::kP2).gold == 1234 && back->completed.count("ssa"));
  }
  auto fresh = Campaign::Load(dir / "missing.json");
  CHECK(fresh && !fresh->started());
  {
    std::FILE* f = std::fopen((dir / "bad.json").string().c_str(), "wb");
    std::fputs("{\"format\": 1, ", f);
    std::fclose(f);
  }
  CHECK(!Campaign::Load(dir / "bad.json"));  // a damaged file isn't taken for a new campaign
}

int main(int argc, char** argv) {
  const std::filesystem::path roster_path = argc > 1 ? argv[1] : "assets/toy_store/roster_tiers.json";
  std::string error;
  std::optional<Roster> roster = Roster::Load(roster_path, &error);
  if (!roster) {
    std::fprintf(stderr, "FAIL: %s\n", error.c_str());
    return 1;
  }
  const auto dir = std::filesystem::temp_directory_path() / "coreoflight_toy_store_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  TestJson();
  TestRoster(*roster);
  TestStarterDraft(*roster);
  TestPacksAndWallets(*roster);
  TestElementalDraft(*roster);
  TestReposeEvolution(*roster);
  TestSequelDraft(*roster);
  TestTradingAndBanking();
  TestEraFilter(*roster);
  TestStock(*roster);
  TestLevelCaps(*roster);
  TestSaveLoad(*roster, dir);
  std::filesystem::remove_all(dir);
  if (g_failures == 0) std::printf("toy_store: ok\n");
  return g_failures == 0 ? 0 : 1;
}
