#include "dock.h"

#include <algorithm>

namespace panel::dock {

static bool Has(const std::vector<std::string>& list, const std::string& key) { return std::find(list.begin(), list.end(), key) != list.end(); }

// (kept to what wrist.ini can hold: one line, '|' between keys)
static std::string AddonKey(const addons::Addon& a, const addons::WatchButton& b)
{
    std::string key = a.fileName + ":" + b.id;
    for (char& c : key)
        if (c == '|' || static_cast<unsigned char>(c) < 32)
            c = '_';
    return key;
}

std::vector<Item> Items(const Ui& ui)
{
    std::vector<Item> items;
    auto own = [&](const char* key, int target, bool there) {
        if (there)
            items.push_back({ key, target });
    };
    own("alerts", kWatchAlerts, ui.alerts != nullptr);
    own("mic", kWatchMic, ui.micAvailable);
    own("sounds", kWatchSound, ui.board != nullptr);
    own("stats", kWatchStats, true);
    if (ui.addons)
        for (const auto& a : ui.addons->List())
            if (a->enabled)
                for (const addons::WatchButton& b : a->buttons)
                    items.push_back({ AddonKey(*a, b), -1, a.get(), &b });
    own("discord", kWatchVoice, ui.discord != nullptr); // (last: the others stay put when you join a call)

    int used = 0;
    for (Item& i : items)
        if (Has(ui.wrist.starred, i.key) && used < kSlots) {
            i.starred = true;
            ++used;
        }
    for (const bool addon : { false, true }) // the undecided ones while there's room, our own first
        for (Item& i : items)
            if ((i.target < 0) == addon && !i.starred && !Has(ui.wrist.starred, i.key) && !Has(ui.wrist.unstarred, i.key) && used < kSlots) {
                i.starred = true;
                ++used;
            }
    // Discord's is on the watch only in a call, and not while the talking list is in view (its chip does this). Its slot stays its own.
    for (Item& i : items)
        i.docked = i.starred && (i.target != kWatchVoice || (ui.voice.kind == discord::Voice::InCall && !ui.voiceInView));
    return items;
}

int Starred(const std::vector<Item>& items)
{
    return static_cast<int>(std::count_if(items.begin(), items.end(), [](const Item& i) { return i.starred; }));
}

bool Toggle(WristSettings& w, const std::vector<Item>& items, const std::string& key)
{
    const auto it = std::find_if(items.begin(), items.end(), [&](const Item& i) { return i.key == key; });
    if (it == items.end() || (!it->starred && Starred(items) >= kSlots))
        return false;
    // Everything here now is settled as it is, so taking one off doesn't let another slip into its place.
    for (const Item& i : items) {
        std::erase(w.starred, i.key);
        std::erase(w.unstarred, i.key);
        (i.starred != (i.key == key) ? w.starred : w.unstarred).push_back(i.key);
    }
    return true;
}

} // namespace panel::dock
