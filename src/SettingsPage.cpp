#include "DualWield.h"
#include "UiText.h"

#include "fusionframework/Config.h"
#include "fusionui/FusionUI.h"
#include "fusionui/Keybindings.h"
#include "fusionui/Settings.h"
#include "fusionui/modern/SkinWidgets.h"
#include "fusionui/modern/Theme.h"
#include "fusionui/modern/Widgets.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dw {
namespace {
namespace theme = fusionui::modern::theme;
namespace w = fusionui::modern::w;
namespace icon = fusionui::modern::icon;
using fusionframework::config::Document;

constexpr std::array reloadPercents{ 0, 25, 50, 75, 100 };
constexpr std::array reloadLabels{ "Off", "25%", "50%", "75%", "100%" };
constexpr std::array pistolPercents{ 0, 10, 25, 50, 100 };
constexpr std::array pistolLabels{ "Off", "10%", "25%", "50%", "100%" };
// kKey: Fusion Framework's hotkey of the Keybindings page; the row's key is its id.
enum class Kind { kToggle, kFloat, kPercent, kKey };

struct Row {
    Kind kind;
    const char* table;
    const char* key;
    std::string label, help;
    // kToggle: on; kFloat: fallback, min, max; kPercent: the fallback percent.
    float fallback = 0, min = 0, max = 0;
    std::span<const int> percents{};
    std::span<const char* const> labels{};
};
struct Group {
    std::string title;
    std::vector<Row> rows;
    // Shown with the category's master off: these settings act without it.
    bool independent = false;
};
// A feature page: its master switch first, then its groups, the advanced ones last.
struct Category {
    const char* id;
    std::string title, summary;
    const char* glyph;
    std::vector<Row> masters;
    std::vector<Group> groups;
};

Row Toggle(const char* key, std::string label, std::string help, bool on)
{
    return { Kind::kToggle, "DualWield", key, std::move(label), std::move(help), on ? 1.0F : 0.0F };
}
Row Float(const char* table, const char* key, std::string label, std::string help, float fallback, float min, float max)
{
    return { Kind::kFloat, table, key, std::move(label), std::move(help), fallback, min, max };
}
Row Percent(const char* key, std::string label, std::string help, int fallback, std::span<const int> percents, std::span<const char* const> labels)
{
    return { Kind::kPercent, "DualWield", key, std::move(label), std::move(help), static_cast<float>(fallback), 0, 0, percents, labels };
}

// Built per call, so a language change shows at once.
std::vector<Category> Categories()
{
    return {
        { "@hand", i18n::Text("Left Hand"), i18n::Text("Pip-Boy key and button, messages"), icon::Weapon, {},
          { { i18n::Text("Pip-Boy"),
              { { Kind::kKey, nullptr, "OffhandKey", i18n::Text("Set Offhand key"),
                  i18n::Text("Pip-Boy key: the selected weapon into the left hand, or out of it") },
                { Kind::kKey, nullptr, "OffhandPad", i18n::Text("Set Offhand button"),
                  i18n::Text("Controller button for Set Offhand in the Pip-Boy. On LB, View stands in where the Pip-Boy page uses LB.") } } },
            { i18n::Text("Outside the Pip-Boy"),
              { Toggle("bToggleKey", i18n::Text("Put away key"),
                       i18n::Text("A key that puts the offhand weapon away and draws it again. G at first, no controller button. Change both on the Keybindings page after a restart."),
                       false),
                Toggle("bNotifications", i18n::Text("Left-hand messages"),
                       i18n::Text("Messages in the corner of the screen: the offhand weapon you set or cleared, what went into the hand, or why nothing did."),
                       true) } },
            { i18n::Text("Advanced"),
              { Toggle("bLogInput", i18n::Text("Log attack clicks"),
                       i18n::Text("Writes what became of every attack click to B21_DualWield.log: which button, which hand, why a hand did not fire."),
                       false) } } } },
        { "@combat", i18n::Text("Combat"), i18n::Text("Heavy guns, reloads and fire timing"), icon::Ammo, {},
          { { i18n::Text("Weapons"),
              { Toggle("bHeavyWeapons", i18n::Text("Dual wield heavy guns"),
                       i18n::Text("Missile launcher, Fat Man, minigun, Gatling laser, flamer and other heavy guns in either hand beside another weapon. Off: a heavy gun always takes both hands."),
                       true),
                Percent("iReloadPenalty", i18n::Text("Reload penalty"), i18n::Text("Slower reloads with a weapon in each hand"), 25, reloadPercents,
                        reloadLabels) } },
            { i18n::Text("Advanced"),
              { Float("DualWield", "fSemiAutoSeconds", i18n::Text("Semi-automatic delay"), i18n::Text("Least seconds between semi-automatic left shots"),
                      0.2F, 0.05F, 1),
                Float("DualWield", "fRaiseSeconds", i18n::Text("Raise delay"),
                      i18n::Text("Third person: seconds lowered guns get to come up before the left one fires"), 0.15F, 0, 1) } } } },
        { "@npcs", i18n::Text("NPCs"), i18n::Text("Second pistols for NPCs and companions"), icon::People,
          { Toggle("bNPCs", i18n::Text("NPCs dual wield"), i18n::Text("NPCs fire a second pistol with the left hand"), true) },
          { { i18n::Text("Second Pistol"),
              { Percent("iSecondPistolChance", i18n::Text("Second pistol chance"),
                        i18n::Text("NPCs with a pistol who get a second one like it when they draw. Never companions, named NPCs, settlers or super mutants, and never a legendary gun. It can be looted."),
                        25, pistolPercents, pistolLabels) } },
            { i18n::Text("Companions"),
              { Toggle("bCompanions", i18n::Text("Companions dual wield"),
                       i18n::Text("Companions fire a second pistol you give them with the left hand"), true) },
              true } } },
        { "@pose", i18n::Text("Pose"), i18n::Text("Where the guns sit, reload, melee and spell arms"), icon::Person, {},
          { { i18n::Text("Stance"),
              { Float("Pose", "fSpread", i18n::Text("Spread"), i18n::Text("First person: units each gun sits further out from the centre"), 3, 0, 20),
                Float("Pose", "fGap", i18n::Text("Gap"), i18n::Text("Least units from the centre line to each gun"), 8, 0, 30) } },
            { i18n::Text("Reload"),
              { Float("Pose", "fLowerSeconds", i18n::Text("Lowering time"),
                      i18n::Text("Seconds the guns take to go down for a reload and come back up"), 0.25F, 0.05F, 1),
                Float("Pose", "fLowerDistance", i18n::Text("Lowering distance"), i18n::Text("First person: units the guns drop while reloading"), 45, 0,
                      100),
                Float("Pose", "fLowerDegrees", i18n::Text("Arms forward"),
                      i18n::Text("Third person: degrees in front of straight down the arms hang while reloading"), 20, 0, 90),
                Float("Pose", "fLowerOutDegrees", i18n::Text("Arms out"),
                      i18n::Text("Third person: degrees out to the side the arms hang while reloading"), 15, 0, 90) } },
            { i18n::Text("Melee"),
              { Float("Pose", "fSwingSeconds", i18n::Text("Swing time"), i18n::Text("Seconds a left-hand melee swing takes"), 0.5F, 0.1F, 2),
                Float("Pose", "fSwingDegrees", i18n::Text("Swing angle"),
                      i18n::Text("Degrees the left arm rises before the swing and strikes through after it"), 45, 0, 90),
                Float("Pose", "fSwingReach", i18n::Text("Swing reach"), i18n::Text("Units the left arm reaches forward as it strikes"), 10, 0, 40) } },
            { i18n::Text("Spells"),
              { Float("Pose", "fCastSeconds", i18n::Text("Cast blend time"),
                      i18n::Text("Seconds a left-hand spell arm takes from one cast clip into the next"), 0.1F, 0, 1) } } } },
    };
}

bool On(const Document& d, const Category& category)
{
    return category.masters.empty() ||
           std::ranges::any_of(category.masters, [&](const Row& m) { return d.GetBool(m.table, m.key, m.fallback != 0); });
}

void Segmented(std::span<const char* const> labels, int current, auto&& write)
{
    std::vector<std::string> names;
    for (const auto* english : labels) names.push_back(i18n::Text(english));
    std::vector<const char*> shown;
    for (const auto& name : names) shown.push_back(name.c_str());
    if (const int clicked = w::Segmented("##choice", shown, current); clicked >= 0 && clicked != current) write(clicked);
}

void DrawRow(const Document& d, const Row& row)
{
    ImGui::PushID(row.key);
    switch (row.kind) {
    case Kind::kToggle: {
        const bool fallback = row.fallback != 0, on = d.GetBool(row.table, row.key, fallback);
        w::BeginRow(row.label, on != fallback);
        if (w::Switch("##on", on)) SettingsStore().Update([&](Document& doc) { doc.Set(row.table, row.key, !on); });
        break;
    }
    case Kind::kFloat: {
        auto value = static_cast<float>(d.GetFloat(row.table, row.key, row.fallback));
        w::BeginRow(row.label, std::abs(value - row.fallback) > 1e-4F);
        if (w::SliderFloat("##value", value, row.min, row.max, "%.2f"))
            SettingsStore().Update([&](Document& doc) { doc.Set(row.table, row.key, static_cast<double>(value)); });
        break;
    }
    case Kind::kPercent: {
        const auto fallback = static_cast<int>(row.fallback);
        const auto current = d.GetInt(row.table, row.key, fallback);
        const auto found = std::ranges::find(row.percents, current);
        w::BeginRow(row.label, current != fallback);
        Segmented(row.labels, found == row.percents.end() ? -1 : static_cast<int>(found - row.percents.begin()), [&](int clicked) {
            SettingsStore().Update([&](Document& doc) { doc.Set(row.table, row.key, row.percents[clicked]); });
        });
        break;
    }
    case Kind::kKey:
        w::BeginRow(row.label);
        // One Set Offhand for every mod: Fusion Framework's.
        fusionui::keys::HotkeyEditor("FusionFramework", row.key);
        break;
    }
    w::EndRow(row.help);
    ImGui::PopID();
}

// Vehicles' overview tile.
bool Tile(const Category& category, float width)
{
    namespace skin = w::skin;
    const auto accent = skin::Active() ? skin::P().accent : theme::Accent;
    const auto ink = skin::Active() ? skin::P().text : theme::Text;
    const auto dim = skin::Active() ? skin::P().dim : theme::Muted;
    const float font = ImGui::GetFontSize(), height = std::max(theme::Px(62), font * 2.8F);
    const auto a = ImGui::GetCursorScreenPos();
    const ImVec2 b{ a.x + width, a.y + height };
    const bool pressed = ImGui::InvisibleButton(category.id, { width, height }, ImGuiButtonFlags_EnableNav);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(a, b, theme::Backdrop(skin::Active() ? skin::P().field : theme::Surface));
    draw->AddRect(a, b, hot ? accent : skin::Active() ? skin::P().faint : theme::Border);
    const float mid = (a.y + b.y) * 0.5F, x = a.x + theme::Px(52);
    auto* icons = theme::CurrentFonts().body;
    draw->AddText(icons, font, { a.x + theme::Px(16), mid - font / 2 }, accent, category.glyph);
    draw->PushClipRect(a, { b.x - theme::Px(30), b.y }, true);
    draw->AddText({ x, mid - font - theme::Px(2) }, hot ? accent : ink, category.title.c_str());
    draw->AddText({ x, mid + theme::Px(2) }, dim, category.summary.c_str());
    draw->PopClipRect();
    draw->AddText(icons, font, { b.x - theme::Px(24), mid - font / 2 }, accent, icon::Right);
    return pressed;
}

class Page final : public fusionui::Client
{
public:
    void Index()
    {
        std::vector<fusionui::SettingsEntry> entries;
        for (const auto& category : Categories()) {
            for (const auto& row : category.masters) entries.push_back({ row.label, category.title, row.help, category.id });
            for (const auto& group : category.groups)
                for (const auto& row : group.rows) entries.push_back({ row.label, category.title, row.help, category.id });
        }
        fusionui::SetSettingsIndex(*this, entries);
    }

    void DrawSettingsNavigation(const fusionui::FrameContext&) override
    {
        if (w::NavigationItem("##overview", i18n::Text("Overview").c_str(), "\xEF\x80\x95", !searching_ && selected_ == 0)) Select(0);
        std::size_t i = 0;
        for (const auto& category : Categories()) {
            ++i;
            if (w::NavigationItem(category.id, category.title.c_str(), category.glyph, !searching_ && selected_ == i)) Select(i);
        }
    }

    void Draw(const fusionui::FrameContext&) override
    {
        theme::SyncColors();
        const auto categories = Categories();
        if (const auto query = fusionui::SettingsSearch(); query != header_) {
            header_ = query;
            searching_ = !query.empty();
            resetScroll_ = true;
        }
        if (const auto jump = fusionui::TakeSettingsJump(*this)) {
            for (std::size_t i = 0; i < categories.size(); ++i)
                if (jump->page == categories[i].id) Select(i + 1);
        }
        if (!ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            const auto count = categories.size() + 1;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) Select((selected_ + 1) % count);
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) Select((selected_ + count - 1) % count);
        }
        ImGui::SetCursorPos({ theme::Px(24), theme::Px(20) });
        ImGui::BeginChild("dualWieldSettings", { -theme::Px(24), -theme::Px(16) });
        if (std::exchange(resetScroll_, false)) ImGui::SetScrollY(0);
        const auto d = SettingsStore().Load();
        if (searching_) {
            w::Title(i18n::Text("Dual Wield"));
            bool found = false;
            for (const auto& category : categories) {
                bool heading = false;
                const auto hit = [&](const Row& row) {
                    if (!fusionui::SettingsMatches(row.label, row.help)) return;
                    if (!heading) w::Heading(category.title);
                    heading = found = true;
                    DrawRow(d, row);
                };
                std::ranges::for_each(category.masters, hit);
                for (const auto& group : category.groups) std::ranges::for_each(group.rows, hit);
            }
            if (!found) w::Muted(i18n::Text("No matching dual wield settings."));
        } else if (selected_ == 0) {
            Overview();
        } else {
            DrawCategory(d, categories[selected_ - 1]);
        }
        ImGui::EndChild();
    }

private:
    void Select(std::size_t index)
    {
        selected_ = index;
        searching_ = false;
        resetScroll_ = true;
    }

    void Overview()
    {
        w::Title(i18n::Text("Dual Wield"));
        w::Muted(i18n::Text("A weapon in each hand, each with its own trigger and reload."));
        w::Muted(i18n::Text("Changes apply the next time Fallout 4 starts."));
        ImGui::Dummy({ 0, theme::Px(4) });
        const float width = ImGui::GetContentRegionAvail().x, gap = theme::Px(12);
        const int columns = width > theme::Px(760) ? 2 : 1;
        const float tile = columns == 2 ? (width - gap) / 2 : width;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { gap, theme::Px(8) });
        std::size_t i = 0;
        for (const auto& category : Categories()) {
            if (columns == 2 && i % 2) ImGui::SameLine();
            ++i;
            if (Tile(category, tile)) Select(i);
        }
        ImGui::PopStyleVar();
    }

    static void DrawCategory(const Document& d, const Category& category)
    {
        w::Title(category.title);
        w::Muted(i18n::Text("Changes apply the next time Fallout 4 starts."));
        for (const auto& row : category.masters) DrawRow(d, row);
        const bool on = On(d, category);
        bool hidden = false;
        for (const auto& group : category.groups) {
            if (!on && !group.independent) {
                hidden = true;
                continue;
            }
            w::Heading(group.title);
            for (const auto& row : group.rows) DrawRow(d, row);
        }
        if (hidden) w::Callout(i18n::Format("{} is off. Switch it on to see all of its settings.", category.masters.front().label), w::Tone::Neutral);
    }

    std::size_t selected_ = 0;
    bool searching_ = false, resetScroll_ = false;
    std::string header_;
};
Page page;
}

void RegisterSettingsPage()
{
    (void)SettingsStore().Load();  // writes the shipped TOML on first run
    fusionui::Register(page, { .name = "B21_DualWieldSettings", .settings = true, .settingsLabel = "Dual Wield",
                               .settingsIcon = icon::Weapon, .settingsCategory = "B21",
                               .settingsReset = [] { SettingsStore().Reset(); } });
    page.Index();
}
}
