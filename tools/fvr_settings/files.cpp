// The Files card's browsing: folders, drives, history and what each press does (see files.h).
// Drawing is in hud.cpp (DrawFilesBody), with the other cards.

#include "files.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <map>

namespace files {

namespace {

double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string Utf8(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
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
        // Like Explorer: folders first, then files, each by name.
        std::sort(m_items.begin(), m_items.end(), [](const Item& a, const Item& b) {
            if (a.folder != b.folder)
                return a.folder;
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
    const Target t = targets[target];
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
        } else if (const Item* it = SelectedItem(); it && m_req.pick) {
            const fs::path p = it->path;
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

} // namespace files
