// The Files card's browsing: folders, drives, history and what each press does (see files.h).
// Drawing is in hud.cpp (DrawFilesBody), with the other cards.

#include "files.h"
#include "text.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <map>

namespace files {

namespace {

using text::Utf8;

double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::wstring Lower(std::wstring s)
{
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

fs::path Known(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out;
}

bool IsImage(const std::wstring& ext)
{
    return ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" || ext == L".gif" || ext == L".webp";
}

bool IsAudio(const std::wstring& ext)
{
    static const wchar_t* kAudio[] = { L".mp3", L".wav", L".m4a", L".aac", L".flac", L".wma", L".ogg", L".opus" };
    return std::any_of(std::begin(kAudio), std::end(kAudio), [&](const wchar_t* e) { return ext == e; });
}

// What Explorer calls a file type ("MP3 File"), from the extension alone (no file access).
std::string TypeName(const std::wstring& ext)
{
    static std::map<std::wstring, std::string> cache;
    auto it = cache.find(ext);
    if (it != cache.end())
        return it->second;
    SHFILEINFOW info{};
    std::string name;
    if (!ext.empty() && SHGetFileInfoW(ext.c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES))
        name = Utf8(info.szTypeName);
    if (name.empty()) {
        std::wstring up = ext.size() > 1 ? ext.substr(1) : L"";
        std::transform(up.begin(), up.end(), up.begin(), ::towupper);
        name = up.empty() ? "File" : Utf8(up) + " File";
    }
    return cache[ext] = name;
}

// a is b, or inside it (ignoring case).
bool Inside(const fs::path& a, const fs::path& b)
{
    const std::wstring x = a.wstring(), y = b.wstring();
    if (y.empty() || x.size() < y.size() || _wcsnicmp(x.c_str(), y.c_str(), y.size()) != 0)
        return false;
    return x.size() == y.size() || y.back() == L'\\' || x[y.size()] == L'\\';
}

} // namespace

std::string DriveName(const fs::path& root)
{
    const std::wstring r = root.wstring();
    wchar_t label[MAX_PATH + 1] = {};
    // (no error box for an empty card reader)
    const UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    const bool got = GetVolumeInformationW(r.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0) && label[0];
    SetErrorMode(oldMode);
    std::string name = got ? Utf8(label) : GetDriveTypeW(r.c_str()) == DRIVE_REMOVABLE ? "USB Drive" : "Local Disk";
    return name + " (" + Utf8(r.substr(0, 2)) + ")";
}

void Browser::Open(Request request)
{
    m_req = std::move(request);
    m_open = true;
    m_back.clear();
    m_forward.clear();
    m_message.clear();
    m_armed.clear();
    m_dir = m_req.start.empty() ? Known(FOLDERID_Downloads) : m_req.start;
    m_selected = -1;
    m_relist = true;
    m_listedOnce = false;
    m_placesAt = -100;
    scroll = 0;
    m_source = -1;
    m_results.clear();
    m_resultSel = -1;
    typing = false;
    m_marked.clear();
    m_dragging = false;
    m_menuOpen = false;
    Bump();
}

void Browser::Close()
{
    if (!m_open)
        return;
    m_open = false;
    m_source = -1;
    typing = false;
    if (m_req.closed)
        m_req.closed();
    m_req = Request();
    m_items.clear();
    Bump();
}

void Browser::Say(std::string text)
{
    m_message = std::move(text);
    m_messageAt = Now();
    Bump();
}

void Browser::Select(const fs::path& p)
{
    Update();
    for (int i = 0; i < static_cast<int>(m_items.size()); ++i)
        if (m_items[i].path == p)
            m_selected = i;
    Bump();
}

std::string Browser::Message() const
{
    return Now() - m_messageAt < 5.0 ? m_message : std::string();
}

bool Browser::Armed(const fs::path& p) const
{
    return !m_armed.empty() && m_armed == p && Now() < m_armedUntil;
}

void Browser::ShowSource(int index)
{
    if (index < 0 || index >= static_cast<int>(m_req.online.size()))
        return;
    m_source = index;
    m_sourceSeen = 0; // (its results are picked up in Update)
    m_resultSel = -1;
    scroll = 0;
    m_armed.clear();
    Bump();
}

void Browser::Search()
{
    const Source* src = Src();
    std::string q = query.Text();
    while (!q.empty() && q.back() == ' ')
        q.pop_back();
    while (!q.empty() && q.front() == ' ')
        q.erase(q.begin());
    if (!src || q.empty() || !src->search || (src->setupButton && !src->setupButton().empty()))
        return;
    src->search(q);
    m_resultSel = -1;
    scroll = 0;
    Bump();
}

void Browser::Go(const fs::path& p, bool remember)
{
    if (m_source >= 0) { // leaving the online view, back to the folders
        m_source = -1;
        if (p == m_dir) {
            Bump();
            return;
        }
    }
    if (p == m_dir) {
        m_relist = true;
        return;
    }
    if (remember) {
        m_back.push_back(m_dir);
        m_forward.clear();
    }
    m_marked.clear();
    m_dragging = false;
    m_menuOpen = false;
    m_dir = p;
    m_relist = true;
    Bump();
}

void Browser::Update()
{
    if (!m_open)
        return;
    if (query.Version() != m_querySeen) { // typing: the box redraws
        m_querySeen = query.Version();
        Bump();
    }
    if (const Source* src = Src()) {
        const uint64_t v = src->version ? src->version() : 0;
        if (v != m_sourceSeen || m_sourceSeen == 0) {
            m_sourceSeen = std::max<uint64_t>(v, 1);
            const std::string keep = SelectedResultItem() ? SelectedResultItem()->id : std::string();
            m_results = src->results ? src->results() : std::vector<Result>();
            m_resultSel = -1;
            for (int i = 0; i < static_cast<int>(m_results.size()); ++i)
                if (m_results[i].id == keep)
                    m_resultSel = i;
            Bump();
        }
        return;
    }
    if (m_relist || !m_listedOnce || m_listed != m_dir)
        List();
}

void Browser::List()
{
    const bool sameFolder = m_listedOnce && m_listed == m_dir;
    const fs::path keep = SelectedItem() ? SelectedItem()->path : fs::path();
    m_items.clear();
    m_listed = m_dir;
    m_listedOnce = true;
    m_relist = false;
    if (m_dir.empty()) { // This PC: the drives
        for (const Place& d : Drives()) {
            Item it;
            it.path = d.path;
            it.name = d.label;
            it.folder = true;
            it.icon = Icon::Drive;
            it.type = GetDriveTypeW(d.path.c_str()) == DRIVE_REMOVABLE ? "USB Drive" : "Local Disk";
            m_items.push_back(std::move(it));
        }
    } else {
        WIN32_FIND_DATAW fd;
        const HANDLE h = FindFirstFileExW((m_dir / L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring name = fd.cFileName;
                if (name.empty() || name == L"." || name == L".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
                    continue;
                Item it;
                it.path = m_dir / name;
                it.folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const std::wstring ext = it.folder ? L"" : Lower(it.path.extension().wstring());
                if (!it.folder && !m_req.types.empty() && std::find(m_req.types.begin(), m_req.types.end(), ext) == m_req.types.end())
                    continue;
                it.name = Utf8(name);
                it.icon = it.folder ? Icon::Folder : IsAudio(ext) ? Icon::Audio : IsImage(ext) ? Icon::Image : Icon::File;
                it.type = it.folder ? "File folder" : TypeName(ext);
                it.size = (static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                it.time = (static_cast<unsigned long long>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
                m_items.push_back(std::move(it));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        // Like Explorer: folders first, then files, each by name (pictures: newest first).
        const bool newest = m_req.gallery;
        std::sort(m_items.begin(), m_items.end(), [newest](const Item& a, const Item& b) {
            if (a.folder != b.folder)
                return a.folder;
            if (newest && !a.folder && a.time != b.time)
                return a.time > b.time;
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a.path.filename().c_str(), -1,
                       b.path.filename().c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
        });
    }
    m_selected = -1;
    if (sameFolder) { // (a refresh keeps the selection and where you were)
        for (int i = 0; i < static_cast<int>(m_items.size()); ++i)
            if (m_items[i].path == keep)
                m_selected = i;
    } else {
        scroll = 0;
        m_armed.clear();
    }
    for (auto it = m_marked.begin(); it != m_marked.end();) // (marked files that are gone)
        it = std::any_of(m_items.begin(), m_items.end(), [&](const Item& x) { return x.path == *it; }) ? std::next(it) : m_marked.erase(it);
    Bump();
}

std::vector<Browser::Crumb> Browser::Crumbs() const
{
    std::vector<Crumb> out;
    out.push_back({ "This PC", fs::path() });
    if (m_dir.empty())
        return out;
    const fs::path root = m_dir.root_path();
    out.push_back({ DriveName(root), root });
    fs::path at = root;
    for (const fs::path& part : m_dir.relative_path()) {
        if (part.empty())
            continue;
        at /= part;
        out.push_back({ Utf8(part.wstring()), at });
    }
    return out;
}

const std::vector<Place>& Browser::QuickPlaces()
{
    Drives(); // (refreshes both)
    return m_quick;
}

const std::vector<Place>& Browser::Drives()
{
    if (Now() - m_placesAt > 5.0) { // drives come and go (USB sticks)
        m_placesAt = Now();
        m_quick = m_req.places;
        const struct { const char* name; const KNOWNFOLDERID* id; Icon icon; } known[] = {
            { "Downloads", &FOLDERID_Downloads, Icon::Folder }, { "Desktop", &FOLDERID_Desktop, Icon::Folder },
            { "Music", &FOLDERID_Music, Icon::Music }, { "Documents", &FOLDERID_Documents, Icon::Folder } };
        for (const auto& k : known) {
            fs::path p = Known(*k.id);
            if (!p.empty())
                m_quick.push_back({ k.name, std::move(p), k.icon, "" });
        }
        m_drives.clear();
        wchar_t drives[256] = {};
        const DWORD n = GetLogicalDriveStringsW(255, drives);
        for (const wchar_t* d = drives; n && *d; d += wcslen(d) + 1) {
            const UINT type = GetDriveTypeW(d);
            if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE)
                m_drives.push_back({ DriveName(d), fs::path(d), Icon::Drive, "" });
        }
    }
    return m_drives;
}

int Browser::CurrentPlace()
{
    if (m_source >= 0)
        return -1;
    const std::vector<Place>& q = QuickPlaces();
    const std::vector<Place>& d = Drives();
    int best = -1;
    size_t bestLen = 0;
    for (int i = 0; i < static_cast<int>(q.size() + d.size()); ++i) {
        const fs::path& p = i < static_cast<int>(q.size()) ? q[i].path : d[i - q.size()].path;
        const size_t len = p.wstring().size();
        if (Inside(m_dir, p) && len > bestLen) {
            best = i;
            bestLen = len;
        }
    }
    return best;
}

void Browser::Scroll(float px)
{
    const float before = scroll;
    scroll = std::clamp(scroll + px, 0.0f, scrollMax);
    if (scroll != before)
        Bump();
}

void Browser::Press(int target)
{
    if (target < 0 || target >= static_cast<int>(targets.size()))
        return;
    Target t = targets[target];
    if (t.kind == Spot::Row && !t.path.empty() && (t.index < 0 || t.index >= static_cast<int>(m_items.size()) || m_items[t.index].path != t.path)) {
        // the list was rebuilt since it was drawn: the same file, wherever it is now (or nothing, if it's gone)
        const auto it = std::find_if(m_items.begin(), m_items.end(), [&](const Item& i) { return i.path == t.path; });
        if (it == m_items.end())
            return;
        t.index = static_cast<int>(it - m_items.begin());
    }
    if (m_menuOpen && t.kind != Spot::Menu) {
        CloseMenu();
        return;
    }
    switch (t.kind) {
    case Spot::Back:
        if (m_source >= 0) {
            m_source = -1;
            typing = false;
            Bump();
        } else if (!m_back.empty()) {
            m_forward.push_back(m_dir);
            const fs::path p = m_back.back();
            m_back.pop_back();
            Go(p, false);
        }
        break;
    case Spot::Forward:
        if (!m_forward.empty()) {
            m_back.push_back(m_dir);
            const fs::path p = m_forward.back();
            m_forward.pop_back();
            Go(p, false);
        }
        break;
    case Spot::Up:
        if (!m_dir.empty())
            Go(m_dir == m_dir.root_path() ? fs::path() : m_dir.parent_path());
        break;
    case Spot::Refresh:
        m_placesAt = -100;
        m_relist = true;
        break;
    case Spot::Crumb: {
        const std::vector<Crumb> c = Crumbs();
        if (t.index >= 0 && t.index < static_cast<int>(c.size()))
            Go(c[t.index].path);
        break;
    }
    case Spot::Place: {
        const std::vector<Place>& q = QuickPlaces();
        const std::vector<Place>& d = Drives();
        if (t.index >= 0 && t.index < static_cast<int>(q.size()))
            Go(q[t.index].path);
        else if (t.index >= static_cast<int>(q.size()) && t.index < static_cast<int>(q.size() + d.size()))
            Go(d[t.index - q.size()].path);
        break;
    }
    case Spot::Row:
        if (t.index >= 0 && t.index < static_cast<int>(m_items.size())) {
            if (m_items[t.index].folder) {
                Go(m_items[t.index].path);
            } else {
                m_selected = t.index;
                m_armed.clear();
                m_marked = { m_items[t.index].path };
                if (m_req.gallery && m_req.pick)
                    m_req.pick(m_items[t.index].path);
                Bump();
            }
        }
        break;
    case Spot::Source:
        ShowSource(t.index);
        m_wantKeys = true; // (ready to type)
        break;
    case Spot::SearchBox:
        m_wantKeys = true;
        break;
    case Spot::SearchGo:
        Search();
        break;
    case Spot::Setup:
        if (const Source* src = Src(); src && src->setup)
            src->setup();
        Bump();
        break;
    case Spot::Menu: {
        const std::vector<MenuItem> items = MenuItems();
        if (t.index >= 0 && t.index < static_cast<int>(items.size()))
            RunMenu(items[t.index].cmd);
        break;
    }
    case Spot::Result:
        if (t.index >= 0 && t.index < static_cast<int>(m_results.size())) {
            m_resultSel = t.index;
            m_armed.clear();
            Bump();
        }
        break;
    case Spot::Preview:
        if (const Source* src = Src()) {
            if (const Result* r = SelectedResultItem(); r && src->preview)
                src->preview(*r);
        } else if (const Item* it = SelectedItem(); it && m_req.preview)
            m_req.preview(it->path);
        Bump();
        break;
    case Spot::Action:
        if (const Source* src = Src()) {
            if (const Result* r = SelectedResultItem(); r && src->pick)
                src->pick(*r);
        } else if (const fs::path p = PickPath(); !p.empty() && m_req.pick) {
            if (m_req.confirm && m_req.confirm(p) && !Armed(p)) {
                m_armed = p;
                m_armedUntil = Now() + 3.0;
            } else {
                m_armed.clear();
                m_req.pick(p);
            }
        }
        Bump();
        break;
    }
}

void Browser::ClearMarks()
{
    m_marked.clear();
    m_selected = -1;
    m_armed.clear();
    Bump();
}

void Browser::DragStart(ImVec2 at)
{
    m_menuOpen = false;
    m_dragging = true;
    m_dragFrom = m_dragTo = ImVec2(at.x, at.y + scroll);
    m_marked.clear();
    m_selected = -1;
    m_armed.clear();
    Bump();
}

void Browser::DragMove(ImVec2 at)
{
    if (!m_dragging)
        return;
    // (kept inside the list: past its top or bottom edge counts as the edge, scrolled to)
    at.y = std::clamp(at.y, listRect.y, listRect.w);
    m_dragTo = ImVec2(at.x, at.y + scroll);
    const float x0 = std::min(m_dragFrom.x, m_dragTo.x), x1 = std::max(m_dragFrom.x, m_dragTo.x);
    const float y0 = std::min(m_dragFrom.y, m_dragTo.y), y1 = std::max(m_dragFrom.y, m_dragTo.y);
    std::set<fs::path> marked;
    int last = -1;
    for (int i = 0; i < static_cast<int>(m_items.size()) && i < static_cast<int>(itemRects.size()); ++i) {
        const ImVec4& r = itemRects[i];
        if (m_items[i].folder || r.z < x0 || r.x > x1 || r.w < y0 || r.y > y1)
            continue;
        marked.insert(m_items[i].path);
        last = i;
    }
    if (marked != m_marked) {
        m_marked = std::move(marked);
        m_selected = m_marked.size() == 1 ? last : -1;
        Bump();
    } else {
        Bump(); // (the rectangle itself moved)
    }
}

void Browser::DragEnd()
{
    if (!m_dragging)
        return;
    m_dragging = false;
    Bump();
}

ImVec4 Browser::DragRect() const
{
    const float x0 = std::min(m_dragFrom.x, m_dragTo.x), x1 = std::max(m_dragFrom.x, m_dragTo.x);
    const float y0 = std::min(m_dragFrom.y, m_dragTo.y) - scroll, y1 = std::max(m_dragFrom.y, m_dragTo.y) - scroll;
    return ImVec4(std::max(x0, listRect.x), std::max(y0, listRect.y), std::min(x1, listRect.z), std::min(y1, listRect.w));
}

std::vector<fs::path> Browser::Chosen() const
{
    std::vector<fs::path> out;
    for (const Item& it : m_items) // (in the list's order)
        if (!it.folder && m_marked.count(it.path))
            out.push_back(it.path);
    if (out.empty())
        if (const Item* it = SelectedItem(); it && !it->folder)
            out.push_back(it->path);
    return out;
}

void Browser::OpenMenu(ImVec2 at, int item)
{
    if (m_source >= 0) // (online results have nothing to copy or delete)
        return;
    m_dragging = false;
    m_menuFolder.clear();
    m_deleteArmedUntil = 0;
    if (item >= 0 && item < static_cast<int>(m_items.size())) {
        if (m_items[item].folder) {
            m_menuFolder = m_items[item].path;
        } else if (!m_marked.count(m_items[item].path)) {
            m_marked = { m_items[item].path };
            m_selected = item;
            m_armed.clear();
        }
    }
    m_menuOpen = true;
    m_menuAt = at;
    Bump();
}

std::vector<MenuItem> Browser::MenuItems() const
{
    std::vector<MenuItem> out;
    if (!m_menuFolder.empty()) {
        out.push_back({ MenuCmd::Open, "Open" });
        out.push_back({ MenuCmd::Refresh, "Refresh" });
        return out;
    }
    const std::vector<fs::path> chosen = Chosen();
    const int n = static_cast<int>(chosen.size());
    const bool anyFiles = std::any_of(m_items.begin(), m_items.end(), [](const Item& it) { return !it.folder; });
    if (n == 1 && m_req.action && !m_req.folders) {
        const std::string label = m_req.action(chosen[0]);
        if (!label.empty() && !(label.size() > 3 && label.compare(label.size() - 3, 3, "\xE2\x80\xA6") == 0))
            out.push_back({ MenuCmd::Open, label });
    }
    if (n > 0) {
        const std::string many = n == 1 ? std::string() : " " + std::to_string(n) + " files";
        out.push_back({ MenuCmd::Copy, "Copy" + many });
        const bool armed = Now() < m_deleteArmedUntil;
        out.push_back({ MenuCmd::Delete, armed ? "Press again to delete" + many : "Delete" + many, true });
    }
    if (anyFiles && n < static_cast<int>(std::count_if(m_items.begin(), m_items.end(), [](const Item& it) { return !it.folder; })))
        out.push_back({ MenuCmd::SelectAll, "Select all" });
    if (n > 0)
        out.push_back({ MenuCmd::ClearSelection, "Clear selection" });
    out.push_back({ MenuCmd::Refresh, "Refresh" });
    return out;
}

void Browser::RunMenu(MenuCmd cmd)
{
    const std::vector<fs::path> chosen = Chosen();
    const int n = static_cast<int>(chosen.size());
    const std::string what = n == 1 ? Utf8(chosen[0].filename().wstring()) : std::to_string(n) + " files";
    switch (cmd) {
    case MenuCmd::Open:
        if (!m_menuFolder.empty()) {
            const fs::path p = m_menuFolder;
            m_menuOpen = false;
            Go(p);
            return;
        }
        if (n == 1 && m_req.pick) {
            const fs::path p = chosen[0];
            if (m_req.confirm && m_req.confirm(p) && !Armed(p)) { // (its own second press, on the main button)
                m_armed = p;
                m_armedUntil = Now() + 3.0;
            } else {
                m_armed.clear();
                m_req.pick(p);
            }
        }
        break;
    case MenuCmd::Copy:
        Say(n > 0 && CopyToClipboard(chosen) ? "Copied " + what + ": paste it anywhere on the PC" : "Couldn't copy to the clipboard");
        break;
    case MenuCmd::Delete:
        if (Now() >= m_deleteArmedUntil) { // the first press only asks (the menu stays open)
            m_deleteArmedUntil = Now() + 3.0;
            Bump();
            return;
        }
        m_deleteArmedUntil = 0;
        if (n > 0 && Recycle(chosen)) {
            Say("Moved " + what + " to the Recycle Bin");
            m_marked.clear();
            m_selected = -1;
            m_armed.clear();
        } else {
            Say("Couldn't delete " + what);
        }
        m_relist = true;
        break;
    case MenuCmd::SelectAll:
        m_marked.clear();
        for (const Item& it : m_items)
            if (!it.folder)
                m_marked.insert(it.path);
        m_selected = -1;
        break;
    case MenuCmd::ClearSelection:
        m_marked.clear();
        m_selected = -1;
        m_armed.clear();
        break;
    case MenuCmd::Refresh:
        m_placesAt = -100;
        m_relist = true;
        break;
    }
    m_menuOpen = false;
    Bump();
}

bool CopyToClipboard(const std::vector<fs::path>& paths)
{
    if (paths.empty())
        return false;
    // CF_HDROP: a DROPFILES header, then the paths, each ending in a 0, and one more 0 at the end.
    size_t chars = 1;
    for (const fs::path& p : paths)
        chars += p.wstring().size() + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (!mem)
        return false;
    auto* drop = static_cast<DROPFILES*>(GlobalLock(mem));
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    wchar_t* at = reinterpret_cast<wchar_t*>(drop + 1);
    for (const fs::path& p : paths) {
        const std::wstring w = p.wstring();
        std::copy(w.begin(), w.end(), at);
        at += w.size() + 1;
    }
    GlobalUnlock(mem);
    bool open = false;
    for (int i = 0; i < 10 && !(open = OpenClipboard(nullptr)); ++i)
        Sleep(20); // (someone else may have it for a moment)
    if (!open) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_HDROP, mem) != nullptr;
    if (!ok)
        GlobalFree(mem);
    if (HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) { // (pasting copies, it doesn't move them)
        *static_cast<DWORD*>(GlobalLock(effect)) = DROPEFFECT_COPY;
        GlobalUnlock(effect);
        if (!SetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), effect))
            GlobalFree(effect);
    }
    CloseClipboard();
    return ok;
}

bool Recycle(const std::vector<fs::path>& paths)
{
    if (paths.empty())
        return false;
    std::wstring from;
    for (const fs::path& p : paths) {
        from += p.wstring();
        from.push_back(L'\0');
    }
    from.push_back(L'\0'); // (the list ends with an extra 0)
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

} // namespace files
