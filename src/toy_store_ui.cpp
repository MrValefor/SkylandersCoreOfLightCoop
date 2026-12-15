#include "toy_store_ui.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <system_error>

#include "games.h"
#include "hints.h"
#include "imgui.h"
#include "textures.h"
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

ImU32 Rgba(int r, int g, int b, int a = 255) { return IM_COL32(r, g, b, a); }
ImVec4 V(ImU32 col) { return ImGui::ColorConvertU32ToFloat4(col); }
// `a` towards `b` by `t` (0: a, 1: b), alpha too.
ImU32 Mix(ImU32 a, ImU32 b, float t) {
  const ImVec4 x = V(a), y = V(b);
  return ImGui::ColorConvertFloat4ToU32({x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t,
                                         x.w + (y.w - x.w) * t});
}

const ImU32 kGold = Rgba(255, 204, 64);
const ImU32 kWhite = Rgba(255, 255, 255);
const ImU32 kDim = Rgba(176, 188, 214);
const ImU32 kBad = Rgba(255, 115, 100);
const ImU32 kGreen = Rgba(80, 180, 80);
const ImU32 kEdge = Rgba(92, 108, 156);
const ImU32 kBronze = Rgba(132, 112, 72);
// The two players' colours everywhere on the screen: P1 blue, P2 orange (the owner's mockups).
const ImU32 kP1 = Rgba(90, 170, 255);
const ImU32 kP2 = Rgba(255, 150, 50);

ImU32 PlayerColour(Player p) { return p == Player::kP1 ? kP1 : kP2; }

// The figure library's element colours (figures_ui.cpp ElementColor), by the roster's names.
ImU32 ElementColour(const std::string& e) {
  if (e == "magic") return Rgba(160, 80, 220);
  if (e == "earth") return Rgba(150, 100, 50);
  if (e == "water") return Rgba(40, 110, 220);
  if (e == "fire") return Rgba(220, 70, 40);
  if (e == "tech") return Rgba(240, 150, 30);
  if (e == "undead") return Rgba(110, 120, 130);
  if (e == "life") return Rgba(70, 170, 60);
  if (e == "air") return Rgba(120, 200, 240);
  if (e == "light") return Rgba(250, 220, 90);
  if (e == "dark") return Rgba(80, 50, 110);
  if (e == "kaos") return Rgba(204, 56, 128);
  return Rgba(90, 95, 120);
}

std::string Capital(std::string s) {
  if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
  return s;
}

std::string Upper(std::string s) {
  for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

// What a figure is, in the games' own words.
std::string KindLabel(const RosterFigure& f) {
  if (f.category == "skylander") return f.klass.find("LightCore") != std::string::npos ? "LightCore" : "Core";
  if (f.category == "giant") return "Giant";
  if (f.category == "swapper") return "Swapper";
  if (f.category == "trap_master") return "Trap Master";
  if (f.category == "supercharger") return "SuperCharger";
  if (f.category == "sensei") return "Sensei";
  if (f.category == "adventure_key") return "Adventure pack";
  if (f.category == "trophy") return "Trophy";
  return "Magic item";
}

float TextWidth(ImFont* font, float size, const std::string& text) {
  return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x;
}

void Text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, const std::string& text, float wrap = 0) {
  dl->AddText(font, size, pos, col, text.c_str(), nullptr, wrap);
}

// Shortens `text` with "..." to fit `width`.
std::string Fit(ImFont* font, float size, std::string text, float width) {
  if (TextWidth(font, size, text) <= width) return text;
  while (!text.empty() && TextWidth(font, size, text + "...") > width) {
    text.pop_back();
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
  }
  return text + "...";
}

// The launcher's own backdrop (morpheus284's, built into the exe, no game art), darkened so the
// panels read over it; the plain deep blue without it.
void DrawBackdrop(ImDrawList* dl, float width, float height) {
  dl->AddRectFilled({0, 0}, {width, height}, Rgba(8, 14, 36));
  if (const ImTextureID art = LoadUiTexture(kUiBackground)) {
    const float scale = std::max(width / 1920.0f, height / 1080.0f), bw = 1920 * scale, bh = 1080 * scale;
    dl->AddImage(art, {(width - bw) * 0.5f, (height - bh) * 0.5f}, {(width + bw) * 0.5f, (height + bh) * 0.5f});
    dl->AddRectFilled({0, 0}, {width, height}, Rgba(6, 12, 32, 170));
  }
}

// A framed box: dark glass, a bronze rim with gold studs at the corners.
void Frame(ImDrawList* dl, ImVec2 a, ImVec2 b, float u) {
  dl->AddRectFilled(a, b, Rgba(12, 20, 46, 236), 10 * u);
  dl->AddRect(a, b, kBronze, 10 * u, 0, 3 * u);
  dl->AddRect({a.x + 4 * u, a.y + 4 * u}, {b.x - 4 * u, b.y - 4 * u}, Rgba(70, 84, 128, 160), 7 * u, 0, 1 * u);
  for (const ImVec2 c : {ImVec2{a.x + 7 * u, a.y + 7 * u}, ImVec2{b.x - 7 * u, a.y + 7 * u},
                         ImVec2{a.x + 7 * u, b.y - 7 * u}, ImVec2{b.x - 7 * u, b.y - 7 * u}}) {
    dl->AddQuadFilled({c.x, c.y - 4 * u}, {c.x + 4 * u, c.y}, {c.x, c.y + 4 * u}, {c.x - 4 * u, c.y}, kGold);
  }
}

// A column: the frame with its title on a strip at the top, between two arrows. Gives the area
// inside for the column's own window.
void Panel(ImDrawList* dl, ImFont* bold, ImVec2 a, ImVec2 b, const char* title, float u, ImVec2* ca, ImVec2* cb) {
  Frame(dl, a, b, u);
  const ImVec2 sa{a.x + 16 * u, a.y + 12 * u}, sb{b.x - 16 * u, a.y + 52 * u};
  dl->AddRectFilled(sa, sb, Rgba(26, 42, 86, 245), 6 * u);
  dl->AddRect(sa, sb, kEdge, 6 * u, 0, 1.5f * u);
  const float size = 24 * u, my = (sa.y + sb.y) * 0.5f;
  const std::string t = Fit(bold, size, title, sb.x - sa.x - 80 * u);
  dl->AddText(bold, size, {(sa.x + sb.x - TextWidth(bold, size, t)) * 0.5f, my - size * 0.55f}, kWhite, t.c_str());
  const ImU32 arrow = Rgba(90, 200, 255, 220);
  dl->AddTriangleFilled({sa.x + 12 * u, my}, {sa.x + 24 * u, my - 8 * u}, {sa.x + 24 * u, my + 8 * u}, arrow);
  dl->AddTriangleFilled({sb.x - 12 * u, my}, {sb.x - 24 * u, my - 8 * u}, {sb.x - 24 * u, my + 8 * u}, arrow);
  *ca = {a.x + 6 * u, sb.y + 8 * u};
  *cb = {b.x - 6 * u, b.y - 8 * u};
}

constexpr int kStyleVars = 7, kStyleColours = 12;
void PushStoreStyle(float u) {
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5 * u);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {10 * u, 4 * u});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8 * u, 5 * u});
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10 * u);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6 * u);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7 * u);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, V(Rgba(24, 36, 74)));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, V(Rgba(36, 52, 100)));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, V(Rgba(44, 62, 116)));
  ImGui::PushStyleColor(ImGuiCol_Border, V(kEdge));
  ImGui::PushStyleColor(ImGuiCol_CheckMark, V(kGold));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, V(Rgba(16, 24, 54, 250)));
  ImGui::PushStyleColor(ImGuiCol_Header, V(Rgba(40, 60, 110)));
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, V(Rgba(52, 76, 136)));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, V(Rgba(0, 0, 0, 0)));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, V(Rgba(70, 86, 130)));
  ImGui::PushStyleColor(ImGuiCol_Text, V(kWhite));
  ImGui::PushStyleColor(ImGuiCol_NavCursor, V(kGold));
}
void PopStoreStyle() {
  ImGui::PopStyleColor(kStyleColours);
  ImGui::PopStyleVar(kStyleVars);
}

// A box in a column with its "[Title]" on top (the mockups' sections); EndSection closes it.
void BeginSection(const char* id, const std::string& title, float u, ImFont* bold = nullptr);
ImFont* g_section_font = nullptr;
void BeginSection(const char* id, const std::string& title, float u, ImFont* bold) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, V(Rgba(20, 32, 68, 215)));
  ImGui::PushStyleColor(ImGuiCol_Border, V(Rgba(70, 88, 140)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {12 * u, 8 * u});
  ImGui::BeginChild(id, {0, 0},
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding |
                        ImGuiChildFlags_NavFlattened);
  ImGui::PushFont(bold ? bold : g_section_font, 20 * u);
  ImGui::TextUnformatted(title.c_str());
  ImGui::PopFont();
}
void EndSection(float u) {
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(2);
  ImGui::Dummy({0, 4 * u});
}

// A shop row's first line: its name, then " - Cost: <price>" in gold.
void RowTitle(ImFont* bold, const std::string& name, const std::string& price, float u) {
  ImGui::PushFont(bold, 18 * u);
  ImGui::TextUnformatted(name.c_str());
  ImGui::PopFont();
  ImGui::SameLine(0, 0);
  ImGui::TextColored(V(kGold), " - %s", price.c_str());
}

// A button in `col` (darker until pointed at).
bool ColourButton(const char* label, ImU32 col, bool enabled, float u) {
  ImGui::PushStyleColor(ImGuiCol_Button, V(Mix(col, Rgba(10, 14, 30), 0.55f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, V(Mix(col, Rgba(10, 14, 30), 0.25f)));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, V(col));
  ImGui::PushStyleColor(ImGuiCol_Border, V(col));
  ImGui::BeginDisabled(!enabled);
  const bool pressed = ImGui::Button(label);
  ImGui::EndDisabled();
  ImGui::PopStyleColor(4);
  return pressed;
}

// Moves the next item(s) `w` wide to the right edge of the line just drawn, or of the next line
// when they don't fit after what is on it.
void AlignRight(float w) {
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < w + ImGui::GetStyle().ItemSpacing.x) ImGui::NewLine();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));
}

// The two buy buttons of a row at its right edge, "VERB (P1)" blue and "VERB (P2)" orange; returns
// the player whose button was pressed.
std::optional<Player> BuyButtons(const char* id, const char* verb, bool enabled_p1, bool enabled_p2, ImFont* bold,
                                 float u) {
  std::optional<Player> pressed;
  ImGui::PushID(id);
  ImGui::PushFont(bold, 14 * u);
  const std::string l1 = std::string(verb) + " (P1)", l2 = std::string(verb) + " (P2)";
  const float pad = ImGui::GetStyle().FramePadding.x * 2;
  AlignRight(ImGui::CalcTextSize(l1.c_str()).x + ImGui::CalcTextSize(l2.c_str()).x + pad * 2 +
             ImGui::GetStyle().ItemSpacing.x);
  if (ColourButton(l1.c_str(), kP1, enabled_p1, u)) pressed = Player::kP1;
  ImGui::SameLine();
  if (ColourButton(l2.c_str(), kP2, enabled_p2, u)) pressed = Player::kP2;
  ImGui::PopFont();
  ImGui::PopID();
  return pressed;
}

// A plain tag at the right edge of the line just drawn (who owns a relic).
void RightTag(const std::string& text, ImU32 col, ImFont* bold, float u) {
  ImGui::PushFont(bold, 15 * u);
  AlignRight(ImGui::CalcTextSize(text.c_str()).x);
  ImGui::TextColored(V(col), "%s", text.c_str());
  ImGui::PopFont();
}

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
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::Begin("Toy Store", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground |
                   ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  const float u = std::max(0.6f, UiScale(width, height));
  ImGui::PushFont(regular_, 18 * u);
  PushStoreStyle(u);
  g_section_font = bold_;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  DrawBackdrop(dl, width, height);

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

  const float m = 20 * u;
  const ImVec2 head_a{m, m}, head_b{width - m, m + 78 * u};
  const float foot_top = height - m - 38 * u;
  if (!roster_ || !campaign_) {
    Frame(dl, head_a, head_b, u);
    Text(dl, bold_, 34 * u, {head_a.x + 24 * u, head_a.y + 18 * u}, kGold, "TOY STORE");
    Text(dl, regular_, 20 * u, {m + 24 * u, head_b.y + 30 * u}, kBad, "The Toy Store can't open: " + error_,
         width - 2 * m - 48 * u);
    Text(dl, regular_, 18 * u, {m + 24 * u, head_b.y + 64 * u}, kDim, "Nothing was changed.");
  } else {
    DrawHeader(head_a, head_b, u);
    const float top = head_b.y + 14 * u, bottom = foot_top - 34 * u, gap = 16 * u;
    const float left_w = std::floor((width - 2 * m - gap) * 0.46f);
    const struct {
      const char* id;
      const char* title;
      ImVec2 a, b;
    } panels[] = {{"economy", "TOY STORE ECONOMY", {m, top}, {m + left_w, bottom}},
                  {"souls", "ACTIVE DRAFT & SOUL-LINKS", {m + left_w + gap, top}, {width - m, bottom}}};
    for (const auto& p : panels) {
      ImVec2 ca, cb;
      Panel(dl, bold_, p.a, p.b, p.title, u, &ca, &cb);
      ImGui::SetCursorScreenPos(ca);
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {12 * u, 6 * u});
      ImGui::BeginChild(p.id, {cb.x - ca.x, cb.y - ca.y},
                        ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                        ImGuiWindowFlags_NoBackground);
      ImGui::PopStyleVar();
      if (p.id == panels[0].id) {
        DrawShop(u);
      } else {
        DrawRight(u);
      }
      ImGui::EndChild();
    }
    if (!message_.empty()) {
      const bool bad = message_.rfind("Not ", 0) == 0 || message_.rfind("Close ", 0) == 0;
      Text(dl, regular_, 18 * u, {m + 6 * u, bottom + 8 * u}, bad ? kBad : kWhite,
           Fit(regular_, 18 * u, message_, width - 2 * m - 12 * u));
    }
  }
  DrawFooter(width, height, u);

  PopStoreStyle();
  ImGui::PopFont();
  ImGui::End();
}

void ToyStoreScreen::DrawFooter(float width, float height, float u) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float m = 20 * u;
  const ImVec2 a{m, height - m - 38 * u}, b{width - m, height - m};
  dl->AddRectFilled(a, b, Rgba(10, 16, 40, 230), 8 * u);
  dl->AddRect(a, b, kEdge, 8 * u, 0, 1.5f * u);
  const float size = hint_row_.Size(19 * u);
  const float y = a.y + (b.y - a.y - size) * 0.5f;
  float x = a.x + 18 * u;
  const float start = x;
  auto sep = [&] {
    Text(dl, regular_, size, {x, y}, kEdge, "|");
    x += TextWidth(regular_, size, "|") + size * 0.8f;
  };
  auto label = [&](const std::string& key, ImU32 key_col, const std::string& text) {
    if (!key.empty()) {
      Text(dl, bold_, size, {x, y}, key_col, key);
      x += TextWidth(bold_, size, key) + size * 0.35f;
    }
    Text(dl, regular_, size, {x, y}, kWhite, text);
    x += TextWidth(regular_, size, text) + size * 0.8f;
  };
  const float back_x = x;
  x += HintGlyph(dl, bold_, size, {x, y}, "B", Rgba(200, 60, 60)) + size * 0.4f;
  Text(dl, regular_, size, {x, y}, kWhite, "Back");
  x += TextWidth(regular_, size, "Back");
  HintClickArea({back_x - size * 0.2f, a.y}, {x + size * 0.3f, b.y}, "B");  // a click goes back
  x += size * 0.8f;
  sep();
  label("[P1]", kP1, "/");
  x -= size * 0.8f - size * 0.35f;
  label("[P2]", kP2, "buy for that player");
  sep();
  label("Roster:", kGold, "click one of each to trade");
  sep();
  label("Tokens:", kGold, "1 per 3 levels gained");
  hint_row_.End(start, x, b.x - 12 * u);
}

void ToyStoreScreen::DrawHeader(ImVec2 a, ImVec2 b, float u) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  Frame(dl, a, b, u);
  const float mid = (a.y + b.y) * 0.5f;
  // A portal emblem of plain rings (drawn, no game art), then the title.
  const ImVec2 c{a.x + 42 * u, mid};
  dl->AddCircleFilled(c, 26 * u, Rgba(16, 40, 80), 40);
  dl->AddCircle(c, 26 * u, kGold, 40, 3 * u);
  dl->AddCircle(c, 18 * u, Rgba(90, 200, 255, 200), 40, 2.5f * u);
  dl->AddCircleFilled(c, 10 * u, Rgba(150, 230, 255, 230), 32);
  dl->AddCircleFilled(c, 5 * u, Rgba(240, 252, 255), 24);
  float x = a.x + 80 * u;
  Text(dl, bold_, 34 * u, {x, a.y + 10 * u}, kGold, "TOY STORE");
  Text(dl, bold_, 15 * u, {x + 2 * u, a.y + 50 * u}, kDim, "CORE OF LIGHT CO-OP MOD");
  x += std::max(TextWidth(bold_, 34 * u, "TOY STORE"), TextWidth(bold_, 15 * u, "CORE OF LIGHT CO-OP MOD")) + 30 * u;
  dl->AddLine({x, a.y + 14 * u}, {x, b.y - 14 * u}, kEdge, 1.5f * u);
  x += 24 * u;

  // The active game: its level cap, and whose sequel draft the right column offers.
  Text(dl, bold_, 15 * u, {x, a.y + 12 * u}, kDim, "GAME");
  ImGui::SetCursorScreenPos({x + TextWidth(bold_, 15 * u, "GAME") + 10 * u, a.y + 8 * u});
  int era = EraIndexOf(era_);
  ImGui::SetNextItemWidth(200 * u);
  ImGui::PushFont(bold_, 17 * u);
  if (ImGui::Combo("##era", &era, kEraNames, int(kEras.size()))) era_ = kEras[size_t(era)];
  ImGui::PopFont();
  RosterFigure plain, giant;
  giant.category = "giant";
  const int cap = LevelCap(*roster_, *campaign_, era_, plain);
  const int giant_cap = LevelCap(*roster_, *campaign_, era_, giant);
  std::string caps = "LEVEL CAP " + std::to_string(cap);
  if (giant_cap != cap) caps += "  (GIANTS " + std::to_string(giant_cap) + ")";
  Text(dl, bold_, 18 * u, {x, a.y + 46 * u}, kWhite, caps);

  // Both wallets on the right, each in its player's colour.
  for (Player p : {Player::kP1, Player::kP2}) {
    const Wallet& w = campaign_->wallet(p);
    const float y = p == Player::kP1 ? a.y + 12 * u : a.y + 42 * u;
    const ImU32 col = PlayerColour(p);
    const std::string who = std::string(PlayerName(p)) + (p == Player::kP1 ? " [BLUE]" : " [ORANGE]");
    const std::string gold = Money(w.gold) + " GOLD";
    const std::string tokens = std::to_string(w.tokens) + (w.tokens == 1 ? " TOKEN" : " TOKENS");
    const std::string progress = "  (" + std::to_string(w.level_progress) + "/3)";
    const float size = 19 * u;
    float tw = TextWidth(bold_, size, who + ": ") + TextWidth(bold_, size, gold) + TextWidth(bold_, size, "  |  ") +
               TextWidth(bold_, size, tokens) + TextWidth(regular_, 16 * u, progress);
    float tx = b.x - 22 * u - tw;
    auto put = [&](ImFont* f, float s, ImU32 col_, const std::string& t, float dy = 0) {
      Text(dl, f, s, {tx, y + dy}, col_, t);
      tx += TextWidth(f, s, t);
    };
    put(bold_, size, col, who + ": ");
    put(bold_, size, kGold, gold);
    put(bold_, size, kEdge, "  |  ");
    put(bold_, size, col, tokens);
    put(regular_, 16 * u, kDim, progress, 2 * u);
  }
}

void ToyStoreScreen::DrawShop(float u) {
  // The campaign: where the starter draft is, the earnings to bank, the games cleared.
  {
    std::string state = "NOT DEALT YET";
    ImU32 state_col = kDim;
    if (campaign_->draft && campaign_->draft->kind == "starter") {
      state = "PICKING";
      state_col = kGold;
    } else if (campaign_->started()) {
      state = "COMPLETE";
      state_col = kGreen;
    }
    BeginSection("campaign", "[Starter Draft]", u);
    ImGui::SameLine();
    ImGui::PushFont(bold_, 18 * u);
    ImGui::TextColored(V(state_col), "- %s", state.c_str());
    ImGui::PopFont();
    ImGui::BeginDisabled(game_running_);
    const bool bank = ColourButton("BANK EARNINGS", kGreen, true, u);
    ImGui::EndDisabled();
    if (bank) Bank();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Gold the Soul-Linked figures earned in the games goes to their owner's wallet;\n"
                        "every 3 levels they gained give a Portal Token.");
    }
    ImGui::SameLine(0, 18 * u);
    ImGui::TextColored(V(kDim), "Cleared:");
    constexpr const char* kShort[] = {"SSA", "Giants", "Swap Force", "Trap Team", "SuperChargers", "Imaginators"};
    for (size_t i = 0; i < kEras.size(); ++i) {
      bool done = campaign_->completed.count(kEras[i]) != 0;
      // On the line so far, or the next one when it doesn't fit.
      const float w = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(kShort[i]).x;
      const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + w <= right) ImGui::SameLine();
      if (ImGui::Checkbox(kShort[i], &done)) {
        if (done) campaign_->completed.insert(kEras[i]);
        else campaign_->completed.erase(kEras[i]);
        Save();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s cleared", kEraNames[i]);
    }
    EndSection(u);
  }

  BeginSection("rolls", "[Character Rolls]", u);
  for (const PackInfo& pack : Packs()) {
    const size_t locked = LockedInTier(*roster_, *campaign_, pack.tier).size();
    ImGui::PushID(pack.name);
    ImGui::Bullet();
    RowTitle(bold_, pack.name, PriceLabel(pack.gold_price), u);
    auto affords = [&](Player p, const Price& price) {
      const Wallet& w = campaign_->wallet(p);
      return locked > 0 && w.gold >= price.gold && w.tokens >= price.tokens;
    };
    // What it gives and its buttons on the line below; the token price on its own line.
    ImGui::Indent(ImGui::GetTreeNodeToLabelSpacing());
    std::string about = "1 random " + TierLabel(pack.tier) + " figure, ";
    about += locked ? std::to_string(locked) + " left" : "none left for this game";
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(V(kDim), "%s", about.c_str());
    if (auto p = BuyButtons("gold", "PURCHASE", affords(Player::kP1, pack.gold_price),
                            affords(Player::kP2, pack.gold_price), bold_, u)) {
      Report(BuyPack(*roster_, *campaign_, *p, pack.pack, Pay::kGold, rng_));
    }
    if (pack.token_price) {
      const Price t = *pack.token_price;
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(V(kGold), "or %s instead", PriceLabel(t).c_str());
      if (auto p = BuyButtons("tokens", "TOKENS", affords(Player::kP1, t), affords(Player::kP2, t), bold_, u)) {
        Report(BuyPack(*roster_, *campaign_, *p, pack.pack, Pay::kTokens, rng_));
      }
    }
    ImGui::Unindent(ImGui::GetTreeNodeToLabelSpacing());
    ImGui::PopID();
    ImGui::Spacing();
  }

  // The Elemental 3-Choice Draft: the element as a row of symbols.
  ImGui::Bullet();
  RowTitle(bold_, "Elemental 3-Choice Draft", PriceLabel(kElementalDraftPrice), u);
  ImGui::Indent(ImGui::GetTreeNodeToLabelSpacing());
  {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float s = 30 * u;
    for (int i = 0; i < int(std::size(kElements)); ++i) {
      if (i) ImGui::SameLine(0, 5 * u);
      ImGui::PushID(i);
      if (ImGui::InvisibleButton("element", {s, s})) element_ = i;
      const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
      const ImU32 col = ElementColour(kElements[i]);
      dl->AddRectFilled(a, b, Mix(col, Rgba(10, 14, 30), 0.55f), 6 * u);
      if (const ImTextureID tex = ElementPicture(kElements[i])) {
        dl->AddImage(tex, {a.x + 3 * u, a.y + 3 * u}, {b.x - 3 * u, b.y - 3 * u});
      } else {
        dl->AddCircleFilled({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}, s * 0.3f, col, 24);
        const std::string initial(1, char(std::toupper(static_cast<unsigned char>(kElements[i][0]))));
        Text(dl, bold_, 15 * u,
             {(a.x + b.x - TextWidth(bold_, 15 * u, initial)) * 0.5f, (a.y + b.y) * 0.5f - 8 * u}, kWhite, initial);
      }
      const bool chosen = element_ == i;
      dl->AddRect(a, b, chosen ? kGold : (ImGui::IsItemHovered() ? kWhite : Mix(col, kEdge, 0.5f)), 6 * u, 0,
                  (chosen ? 3.0f : 1.5f) * u);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Capital(kElements[i]).c_str());
      ImGui::PopID();
    }
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(V(kDim), "%s: rolls 3, pick 1 to keep", Capital(kElements[element_]).c_str());
  {
    auto can = [&](Player p) {
      const Wallet& w = campaign_->wallet(p);
      return !campaign_->draft && w.gold >= kElementalDraftPrice.gold && w.tokens >= kElementalDraftPrice.tokens;
    };
    if (auto p = BuyButtons("elemental", "DRAFT", can(Player::kP1), can(Player::kP2), bold_, u)) {
      Report(StartElementalDraft(*roster_, *campaign_, *p, kElements[element_], rng_));
    }
  }
  ImGui::Unindent(ImGui::GetTreeNodeToLabelSpacing());
  EndSection(u);

  BeginSection("relics", "[Adventure Keys & Relics] (Non-Nuke Only)", u);
  // What this game can use and nobody owns yet, then what the players own; the rest is counted.
  size_t later = 0, no_dump = 0, shown = 0;
  for (int owned_pass = 0; owned_pass < 2; ++owned_pass) {
    for (const RosterFigure& f : roster_->figures()) {
      if (!f.is_relic()) continue;
      const std::optional<Player> owner = campaign_->OwnerOf(f.key);
      const bool offered = Offered(*roster_, *campaign_, f);
      if (owned_pass == 0 && !owner && !offered) {
        ++(campaign_->out_of_stock.count(f.key) ? no_dump : later);
      }
      if (owned_pass == 0 ? !offered || owner : !owner) continue;
      ++shown;
      ImGui::PushID(f.key.c_str());
      const Price price = RelicPrice(f);
      ImGui::Bullet();
      RowTitle(bold_, f.name, owner ? std::string("owned") : PriceLabel(price), u);
      ImGui::Indent(ImGui::GetTreeNodeToLabelSpacing());
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(V(kDim), "%s, %s", KindLabel(f).c_str(), f.game.c_str());
      ImGui::Unindent(ImGui::GetTreeNodeToLabelSpacing());
      if (owner) {
        RightTag(std::string(PlayerName(*owner)) + "'S", PlayerColour(*owner), bold_, u);
      } else if (auto p = BuyButtons("buy", f.category == "adventure_key" ? "BUY KEY" : "BUY",
                                     campaign_->wallet(Player::kP1).gold >= price.gold,
                                     campaign_->wallet(Player::kP2).gold >= price.gold, bold_, u)) {
        Report(BuyRelic(*roster_, *campaign_, *p, f.key));
      }
      ImGui::PopID();
    }
  }
  if (!shown) ImGui::TextColored(V(kDim), "Nothing for this game right now.");
  if (later) ImGui::TextColored(V(kDim), "%zu more come with later games.", later);
  if (no_dump) ImGui::TextColored(V(kDim), "%zu wait for a dump in Toy Store Stock.", no_dump);
  EndSection(u);
}

void ToyStoreScreen::DrawRight(float u) {
  DrawDraft(u);

  // The two rosters side by side, filling what is left above the Trading Post.
  const float trade_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2 + 6 * u;
  const float h = std::max(120 * u, ImGui::GetContentRegionAvail().y - trade_h);
  const float half = (ImGui::GetContentRegionAvail().x - 10 * u) * 0.5f;
  for (Player p : {Player::kP1, Player::kP2}) {
    if (p == Player::kP2) ImGui::SameLine(0, 10 * u);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, V(Rgba(16, 26, 58, 215)));
    ImGui::PushStyleColor(ImGuiCol_Border, V(Mix(PlayerColour(p), kEdge, 0.55f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {8 * u, 6 * u});
    ImGui::BeginChild(p == Player::kP1 ? "p1" : "p2", {half, h},
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    DrawRoster(p, u);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
  }
  DrawTradingPost(u);
}

void ToyStoreScreen::DrawDraft(float u) {
  const Draft* d = campaign_->draft ? &*campaign_->draft : nullptr;
  std::string title = "[Current Draft]";
  if (d) {
    const std::string kind = d->kind.substr(0, d->kind.find(':'));
    title = "[" + Capital(kind) + " Draft - Pick for " + PlayerName(d->pickers.front()) + "]";
  }
  BeginSection("draft", title, u);

  if (!d) {
    const int index = EraIndexOf(era_);
    const bool sequel = index > 0 && !campaign_->sequel_drafts_done.count(era_) &&
                        campaign_->completed.count(kEras[size_t(index - 1)]);
    if (!campaign_->started()) {
      ImGui::TextWrapped("A new campaign in %s: 3 Starter Tier figures it can play are dealt, P1 picks one, then P2.",
                         kEraNames[index]);
      if (ColourButton("DEAL THE STARTER DRAFT", kGold, true, u)) {
        Report(StartStarterDraft(*roster_, *campaign_, era_, rng_));
      }
    } else if (sequel) {
      ImGui::TextWrapped("%s's one-time sequel draft is ready: 3 of its new kind of figure, one for each player.",
                         kEraNames[index]);
      if (ColourButton("DEAL THE SEQUEL DRAFT", kGold, true, u)) {
        Report(StartSequelDraft(*roster_, *campaign_, era_, rng_));
      }
    } else {
      ImGui::TextColored(V(kDim), "No draft open. An Elemental Draft on the left, or clearing a game, deals one.");
    }
  } else {
    // The three cards: picture, name, tier and element, and the claim button in the picker's colour.
    const Player picker = d->pickers.front();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float gap = 10 * u;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float card_w = (ImGui::GetContentRegionAvail().x - gap * 2) / 3.0f;
    const float r = std::min(card_w * 0.3f, 40 * u);
    const float card_h = 10 * u + r * 2.25f + 3 * (19 * u) + 4 * u + ImGui::GetFrameHeight() + 16 * u;
    std::optional<std::string> picked;
    for (size_t i = 0; i < d->choices.size() && i < 3; ++i) {
      const RosterFigure* f = roster_->Find(d->choices[i]);
      if (!f) continue;
      const ImVec2 a{start.x + i * (card_w + gap), start.y}, b{a.x + card_w, a.y + card_h};
      const ImU32 col = ElementColour(f->element);
      dl->AddRectFilled(a, b, Rgba(20, 30, 62, 240), 8 * u);
      dl->AddRectFilledMultiColor({a.x + 2 * u, a.y + 2 * u}, {b.x - 2 * u, a.y + card_h * 0.55f},
                                  Mix(col, Rgba(20, 30, 62), 0.45f), Mix(col, Rgba(20, 30, 62), 0.45f),
                                  Rgba(20, 30, 62, 0), Rgba(20, 30, 62, 0));
      dl->AddRect(a, b, col, 8 * u, 0, 2.5f * u);
      const ImVec2 c{(a.x + b.x) * 0.5f, a.y + 10 * u + r};
      // A plain pedestal under the picture.
      dl->AddEllipseFilled({c.x, c.y + r * 0.95f}, {r * 1.05f, r * 0.28f}, Rgba(40, 52, 84), 0, 32);
      dl->AddEllipse({c.x, c.y + r * 0.95f}, {r * 1.05f, r * 0.28f}, Mix(col, kWhite, 0.3f), 0, 32, 1.5f * u);
      DrawPortrait(dl, *f, c, r, u);
      float y = c.y + r * 1.25f + 4 * u;
      auto centred = [&](ImFont* font, float size, ImU32 tc, const std::string& t) {
        const std::string s = Fit(font, size, t, card_w - 14 * u);
        Text(dl, font, size, {(a.x + b.x - TextWidth(font, size, s)) * 0.5f, y}, tc, s);
        y += 19 * u;
      };
      centred(bold_, 19 * u, kWhite, Upper(f->name));
      centred(bold_, 15 * u, kGold,
              "(" + TierLabel(f->tier) + (f->element.empty() ? "" : " - " + Capital(f->element)) + ")");
      centred(regular_, 14 * u, kDim, KindLabel(*f) + ", " + f->game);
      ImGui::PushID(int(i));
      ImGui::PushFont(bold_, 15 * u);
      const std::string label = std::string("CLAIM FOR ") + PlayerName(picker);
      const float bw = ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
      ImGui::SetCursorScreenPos({(a.x + b.x - bw) * 0.5f, b.y - ImGui::GetFrameHeight() - 10 * u});
      if (ColourButton(label.c_str(), PlayerColour(picker), true, u)) picked = d->choices[i];
      ImGui::PopFont();
      ImGui::PopID();
    }
    ImGui::SetCursorScreenPos({start.x, start.y + card_h + 4 * u});
    ImGui::Dummy({1, 1});
    if (d->pickers.size() > 1) {
      ImGui::TextColored(V(kDim), "Then %s picks from what is left.", PlayerName(d->pickers[1]));
    }
    if (picked) Report(PickDraft(*roster_, *campaign_, picker, *picked));
  }

  // What the rules granted that needs the owner's hand.
  for (const PendingBonus& b : campaign_->bonuses) {
    ImGui::TextColored(V(PlayerColour(b.player)), "%s gets a %s:", PlayerName(b.player),
                       b.kind == "basic_trap" ? "basic Trap" : "Land Vehicle");
    ImGui::SameLine();
    ImGui::TextWrapped("put the one they choose into the figure folder.");
  }
  for (const Evolution& e : campaign_->evolutions) {
    const RosterFigure* from = roster_->Find(e.from);
    const RosterFigure* to = roster_->Find(e.to);
    if (from && to) {
      ImGui::TextColored(V(kDim), "Repose Evolution waiting: %s's progress onto %s.", from->name.c_str(),
                         to->name.c_str());
    }
  }
  EndSection(u);
}

void ToyStoreScreen::DrawRoster(Player player, float u) {
  const size_t p = size_t(player);
  const std::vector<std::string> keys = campaign_->OwnedBy(player);
  const ImU32 col = PlayerColour(player);
  ImGui::PushFont(bold_, 19 * u);
  ImGui::TextColored(V(col), "%s SOUL-LINKED", PlayerName(player));
  ImGui::SameLine();
  ImGui::TextColored(V(kDim), "(%zu)", keys.size());
  ImGui::PopFont();
  if (keys.empty()) {
    ImGui::TextColored(V(kDim), "Nothing yet.");
    return;
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float avail = ImGui::GetContentRegionAvail().x;
  const int columns = avail > 250 * u ? 2 : 1;
  const float gap = 6 * u;
  const float tile_w = (avail - gap * (columns - 1)) / columns, tile_h = 44 * u;
  int n = 0;
  // Tier by tier, the way the shop sells them.
  for (const char* tier : {"starter", "1", "2", "3", "4", "5", "relics"}) {
    for (const std::string& key : keys) {
      const RosterFigure* f = roster_->Find(key);
      if (!f || f->tier != tier) continue;
      if (n++ % columns) ImGui::SameLine(0, gap);
      const bool chosen = trade_[p] == key;
      const OwnedFigure& owned = campaign_->owned.at(key);
      ImGui::PushID(key.c_str());
      if (ImGui::InvisibleButton("tile", {tile_w, tile_h})) trade_[p] = chosen ? std::string() : key;
      const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
      const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
      dl->AddRectFilled(a, b, chosen ? Mix(col, Rgba(16, 26, 58), 0.6f) : Rgba(26, 38, 76, hovered ? 255 : 200),
                        6 * u);
      if (chosen || hovered) dl->AddRect(a, b, chosen ? col : kEdge, 6 * u, 0, (chosen ? 2.5f : 1.5f) * u);
      const float r = tile_h * 0.5f - 5 * u;
      DrawPortrait(dl, *f, {a.x + 6 * u + r, (a.y + b.y) * 0.5f}, r, u);
      const float tx = a.x + 14 * u + 2 * r, tw = b.x - tx - 6 * u;
      Text(dl, bold_, 16 * u, {tx, a.y + 4 * u}, kWhite, Fit(bold_, 16 * u, f->name, tw));
      std::string sub = TierLabel(f->tier) + ", " + KindLabel(*f);
      Text(dl, regular_, 13 * u, {tx, a.y + 24 * u}, owned.files.empty() ? kBad : kDim,
           Fit(regular_, 14 * u, owned.files.empty() ? "no file yet" : sub, tw));
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s\n%s, %s\nClick to choose it for the Trading Post.", f->name.c_str(), f->game.c_str(),
                          TierLabel(f->tier).c_str());
      }
      ImGui::PopID();
    }
  }
}

void ToyStoreScreen::DrawTradingPost(float u) {
  // The Trading Post: one figure from each roster changes hands, or one is given away.
  ImGui::Dummy({0, 2 * u});
  ImGui::AlignTextToFramePadding();
  ImGui::PushFont(bold_, 18 * u);
  ImGui::TextColored(V(kGold), "TRADING POST");
  ImGui::PopFont();
  ImGui::SameLine(0, 12 * u);
  auto name_of = [&](const std::string& key) {
    const RosterFigure* f = key.empty() ? nullptr : roster_->Find(key);
    return f ? f->name : std::string("-");
  };
  ImGui::TextColored(V(kP1), "%s", name_of(trade_[0]).c_str());
  ImGui::SameLine();
  ImGui::TextColored(V(kDim), "<->");
  ImGui::SameLine();
  ImGui::TextColored(V(kP2), "%s", name_of(trade_[1]).c_str());
  const bool both = !trade_[0].empty() && !trade_[1].empty();
  const bool one = trade_[0].empty() != trade_[1].empty();
  ImGui::PushFont(bold_, 14 * u);
  const std::string give = one ? std::string("GIVE TO ") + (trade_[0].empty() ? "P1" : "P2") : "GIVE";
  const float pad = ImGui::GetStyle().FramePadding.x * 2;
  AlignRight(ImGui::CalcTextSize("SWAP").x + ImGui::CalcTextSize(give.c_str()).x + pad * 2 +
             ImGui::GetStyle().ItemSpacing.x);
  if (ColourButton("SWAP", kGold, both, u)) {
    Result r = Trade(*campaign_, trade_[0], trade_[1]);
    trade_[0].clear();
    trade_[1].clear();
    Report(r);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Choose one figure in each roster, then swap their owners.");
  }
  ImGui::SameLine();
  if (ColourButton((give + "##give").c_str(), kGold, one, u)) {
    Result r = Give(*campaign_, trade_[0].empty() ? trade_[1] : trade_[0]);
    trade_[0].clear();
    trade_[1].clear();
    Report(r);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Choose one figure in one roster: it goes to the other player.");
  }
  ImGui::PopFont();
}

ImTextureID ToyStoreScreen::Picture(const RosterFigure& f) {
  auto it = pictures_.find(f.key);
  if (it == pictures_.end()) it = pictures_.emplace(f.key, FigurePicture(f.character_id, f.variant_id)).first;
  return it->second.empty() ? ImTextureID{} : LoadTexture(it->second);
}

ImTextureID ToyStoreScreen::ElementPicture(const std::string& element) {
  auto it = element_pictures_.find(element);
  if (it == element_pictures_.end()) {
    // The newest game's symbol (Light and Dark only from Trap Team on).
    fs::path found;
    std::error_code ec;
    for (size_t i = std::size(kEraNames); i-- > 0 && found.empty();) {
      const fs::path path = figures_dir_.parent_path() / "Pictures" / Utf8Path(kEraNames[i]) / ("element-" + element + ".png");
      if (fs::exists(path, ec)) found = path;
    }
    it = element_pictures_.emplace(element, found).first;
  }
  return it->second.empty() ? ImTextureID{} : LoadTexture(it->second);
}

void ToyStoreScreen::DrawPortrait(ImDrawList* dl, const RosterFigure& f, ImVec2 c, float r, float u) {
  const ImU32 col = f.element.empty() ? kGold : ElementColour(f.element);
  dl->AddCircleFilled(c, r, Mix(col, Rgba(12, 18, 40), 0.6f), 40);
  if (const ImTextureID tex = Picture(f)) {
    dl->AddImageRounded(tex, {c.x - r, c.y - r}, {c.x + r, c.y + r}, {0, 0}, {1, 1}, kWhite, r);
  } else {
    dl->AddCircleFilled(c, r * 0.82f, col, 40);
    const std::string initial = f.name.empty() ? "?" : f.name.substr(0, 1);
    const float size = r * 1.0f;
    Text(dl, bold_, size, {c.x - TextWidth(bold_, size, initial) * 0.5f, c.y - size * 0.55f}, kWhite, initial);
  }
  dl->AddCircle(c, r, Mix(col, kWhite, 0.25f), 40, 2 * u);
}

}  // namespace coreoflight
