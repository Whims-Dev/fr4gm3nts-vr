// The watch's buttons (FragmentsVR's own and the add-ons') as one list, and which of them are favorites: those sit in
// the dock on the watch, and the Buttons card (kCardButtons, the dots at the dock's end) shows them all.
#pragma once
#include "panel.h"

namespace panel::dock {

constexpr int kSlots = 7; // favorites that fit on the watch

struct Item
{
    std::string key;                            // saved in wrist.ini: "mic", or "<add-on file>:<button id>"
    int target = -1;                            // FragmentsVR's own: its kWatch* number
    addons::Addon* addon = nullptr;             // an add-on's
    const addons::WatchButton* button = nullptr;
    bool starred = false; // a favorite
    bool docked = false;  // ... and on the watch right now (Discord's only while you're in a call)
};

// Every button there is now, in the dock's order. One nobody has starred or unstarred yet is a favorite while there's room
// (not an add-on's with `more`: that one waits behind the dots).
std::vector<Item> Items(const Ui& ui);
int Starred(const std::vector<Item>& items);
// Stars or unstars one; false when kSlots are starred already.
bool Toggle(WristSettings& w, const std::vector<Item>& items, const std::string& key);

} // namespace panel::dock
