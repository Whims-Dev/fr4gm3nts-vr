// The keyboard card's typing (see keys.h). Drawing is in hud.cpp (DrawKeysBody), with the other cards.

#include "keys.h"
#include "text.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace keys {

namespace {

using text::Utf8;
using text::Wide;

bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; } // a UTF-8 continuation byte
bool IsWordChar(char c) { return static_cast<unsigned char>(c) >= 0x80 || std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

} // namespace

// ---------------------------------------------------------------- Field

void Field::Push(bool typing)
{
    if (!(typing && m_typing))
        m_undo.push_back({ m_text, m_caret, m_anchor });
    if (m_undo.size() > 100)
        m_undo.erase(m_undo.begin());
    m_redo.clear();
    m_typing = typing;
}

void Field::Replace(int from, int to, const std::string& s)
{
    std::string add = s;
    const size_t room = maxLength > m_text.size() - (to - from) ? maxLength - (m_text.size() - (to - from)) : 0;
    if (add.size() > room) { // (cut on a character boundary: back off only a character the cut would split)
        size_t cut = room;
        while (cut > 0 && IsCont(add[cut]))
            --cut;
        add.resize(cut);
    }
    m_text.replace(from, to - from, add);
    m_caret = m_anchor = from + static_cast<int>(add.size());
    Changed();
}

int Field::Prev(int at, bool word) const
{
    if (at <= 0)
        return 0;
    if (!word) {
        --at;
        while (at > 0 && IsCont(m_text[at]))
            --at;
        return at;
    }
    while (at > 0 && !IsWordChar(m_text[at - 1])) // spaces / punctuation first, then the word
        --at;
    while (at > 0 && IsWordChar(m_text[at - 1]))
        --at;
    return at;
}

int Field::Next(int at, bool word) const
{
    const int n = static_cast<int>(m_text.size());
    if (at >= n)
        return n;
    if (!word) {
        ++at;
        while (at < n && IsCont(m_text[at]))
            ++at;
        return at;
    }
    while (at < n && IsWordChar(m_text[at]))
        ++at;
    while (at < n && !IsWordChar(m_text[at]))
        ++at;
    return at;
}

void Field::Set(std::string text)
{
    if (text == m_text)
        return;
    Push(false);
    m_text.clear();
    Replace(0, 0, text);
}

void Field::Insert(const std::string& s)
{
    if (s.empty())
        return;
    Push(s.size() <= 4 && s != " "); // (a space ends the typing step, so undo goes a word at a time)
    Replace(SelStart(), SelEnd(), s);
}

void Field::Erase(bool forward, bool word)
{
    if (HasSelection()) {
        Push(false);
        Replace(SelStart(), SelEnd(), "");
        return;
    }
    const int from = forward ? m_caret : Prev(m_caret, word), to = forward ? Next(m_caret, word) : m_caret;
    if (from == to)
        return;
    Push(false);
    Replace(from, to, "");
}

void Field::Move(int dir, bool word, bool select)
{
    int to;
    if (!select && HasSelection() && !word)
        to = dir < 0 ? SelStart() : SelEnd(); // (an arrow on a selection lands at its edge)
    else
        to = dir < 0 ? Prev(m_caret, word) : Next(m_caret, word);
    m_caret = to;
    if (!select)
        m_anchor = to;
    m_typing = false;
    Changed();
}

void Field::Home(bool select)
{
    m_caret = 0;
    if (!select)
        m_anchor = 0;
    m_typing = false;
    Changed();
}

void Field::End(bool select)
{
    m_caret = static_cast<int>(m_text.size());
    if (!select)
        m_anchor = m_caret;
    m_typing = false;
    Changed();
}

void Field::SelectAll()
{
    m_anchor = 0;
    m_caret = static_cast<int>(m_text.size());
    m_typing = false;
    Changed();
}

void Field::Copy() const
{
    if (!HasSelection() || !OpenClipboard(nullptr))
        return;
    const std::wstring w = Wide(m_text.substr(SelStart(), SelEnd() - SelStart()));
    EmptyClipboard();
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t))) {
        std::memcpy(GlobalLock(mem), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem))
            GlobalFree(mem);
    }
    CloseClipboard();
}

void Field::Cut()
{
    if (!HasSelection())
        return;
    Copy();
    Push(false);
    Replace(SelStart(), SelEnd(), "");
}

void Field::Paste()
{
    if (!OpenClipboard(nullptr))
        return;
    std::string s;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* w = static_cast<const wchar_t*>(GlobalLock(h))) {
            s = Utf8(w);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    for (char& c : s) // one line: line breaks and tabs become spaces
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
    if (s.empty())
        return;
    Push(false);
    Replace(SelStart(), SelEnd(), s);
    m_typing = false;
}

void Field::Undo()
{
    if (m_undo.empty())
        return;
    m_redo.push_back({ m_text, m_caret, m_anchor });
    const Snap s = m_undo.back();
    m_undo.pop_back();
    m_text = s.text;
    m_caret = s.caret;
    m_anchor = s.anchor;
    m_typing = false;
    Changed();
}

void Field::Redo()
{
    if (m_redo.empty())
        return;
    m_undo.push_back({ m_text, m_caret, m_anchor });
    const Snap s = m_redo.back();
    m_redo.pop_back();
    m_text = s.text;
    m_caret = s.caret;
    m_anchor = s.anchor;
    m_typing = false;
    Changed();
}

// ---------------------------------------------------------------- layout

const std::vector<std::vector<Key>>& Layout()
{
    // The 65% ANSI layout: the usual main block, with Del / PgUp / PgDn / End down the right
    // and the arrows tucked into the bottom right (right Shift shortened to make room).
    static const std::vector<std::vector<Key>> rows = {
        { { Kind::Char, "`", "~", 1 }, { Kind::Char, "1", "!", 1 }, { Kind::Char, "2", "@", 1 }, { Kind::Char, "3", "#", 1 },
            { Kind::Char, "4", "$", 1 }, { Kind::Char, "5", "%", 1 }, { Kind::Char, "6", "^", 1 }, { Kind::Char, "7", "&", 1 },
            { Kind::Char, "8", "*", 1 }, { Kind::Char, "9", "(", 1 }, { Kind::Char, "0", ")", 1 }, { Kind::Char, "-", "_", 1 },
            { Kind::Char, "=", "+", 1 }, { Kind::Backspace, "Backspace", "", 2 }, { Kind::Delete, "Del", "", 1 } },
        { { Kind::Tab, "Tab", "", 1.5f }, { Kind::Char, "q", "", 1 }, { Kind::Char, "w", "", 1 }, { Kind::Char, "e", "", 1 },
            { Kind::Char, "r", "", 1 }, { Kind::Char, "t", "", 1 }, { Kind::Char, "y", "", 1 }, { Kind::Char, "u", "", 1 },
            { Kind::Char, "i", "", 1 }, { Kind::Char, "o", "", 1 }, { Kind::Char, "p", "", 1 }, { Kind::Char, "[", "{", 1 },
            { Kind::Char, "]", "}", 1 }, { Kind::Char, "\\", "|", 1.5f }, { Kind::PageUp, "PU", "", 1 } },
        { { Kind::Caps, "Caps Lock", "", 1.75f }, { Kind::Char, "a", "", 1 }, { Kind::Char, "s", "", 1 }, { Kind::Char, "d", "", 1 },
            { Kind::Char, "f", "", 1 }, { Kind::Char, "g", "", 1 }, { Kind::Char, "h", "", 1 }, { Kind::Char, "j", "", 1 },
            { Kind::Char, "k", "", 1 }, { Kind::Char, "l", "", 1 }, { Kind::Char, ";", ":", 1 }, { Kind::Char, "'", "\"", 1 },
            { Kind::Enter, "Enter", "", 2.25f }, { Kind::PageDown, "PD", "", 1 } },
        { { Kind::Shift, "Shift", "", 2.25f }, { Kind::Char, "z", "", 1 }, { Kind::Char, "x", "", 1 }, { Kind::Char, "c", "", 1 },
            { Kind::Char, "v", "", 1 }, { Kind::Char, "b", "", 1 }, { Kind::Char, "n", "", 1 }, { Kind::Char, "m", "", 1 },
            { Kind::Char, ",", "<", 1 }, { Kind::Char, ".", ">", 1 }, { Kind::Char, "/", "?", 1 }, { Kind::Shift, "Shift", "", 1.75f },
            { Kind::Up, "\xE2\x86\x91", "", 1 }, { Kind::End, "End", "", 1 } },
        { { Kind::Ctrl, "Ctrl", "", 1.25f }, { Kind::Win, "Win", "", 1.25f }, { Kind::Alt, "Alt", "", 1.25f }, { Kind::Space, "", "", 6.25f },
            { Kind::Alt, "Alt", "", 1.5f }, { Kind::Ctrl, "Ctrl", "", 1.5f }, { Kind::Left, "\xE2\x86\x90", "", 1 },
            { Kind::Down, "\xE2\x86\x93", "", 1 }, { Kind::Right, "\xE2\x86\x92", "", 1 } },
    };
    return rows;
}

const char* ShortcutLabel(Shortcut s)
{
    switch (s) {
    case Shortcut::SelectAll: return "Select all";
    case Shortcut::Cut: return "Cut";
    case Shortcut::Copy: return "Copy";
    case Shortcut::Paste: return "Paste";
    case Shortcut::Undo: return "Undo";
    case Shortcut::Redo: return "Redo";
    default: return "";
    }
}

// ---------------------------------------------------------------- Keyboard

void Keyboard::Open(Request request)
{
    if (m_open && m_req.field != request.field && m_req.closed)
        m_req.closed();
    m_req = std::move(request);
    m_open = true;
    shift = ctrl = alt = win = false;
    Bump();
}

void Keyboard::Close()
{
    if (!m_open)
        return;
    m_open = false;
    Request was = std::move(m_req);
    m_req = Request();
    if (was.closed)
        was.closed();
    Bump();
}

bool Keyboard::Repeats(int target) const
{
    if (target < 0 || target >= static_cast<int>(targets.size()) || targets[target].row < 0)
        return false;
    const Kind k = Layout()[targets[target].row][targets[target].col].kind;
    return k == Kind::Backspace || k == Kind::Delete || k == Kind::Left || k == Kind::Right || k == Kind::Char || k == Kind::Space;
}

void Keyboard::Press(int target)
{
    if (!m_open || target < 0 || target >= static_cast<int>(targets.size()))
        return;
    const Target t = targets[target];
    Field* f = m_req.field;
    if (m_req.raw) {
        const std::function<void(int, wchar_t, bool, bool, bool, bool)> raw = m_req.raw;
        if (t.row < 0) {
            const Shortcut s = static_cast<Shortcut>(t.col);
            if (s == Shortcut::Close) {
                Close();
                return;
            }
            raw(0, L"axcvzy"[t.col], false, true, false, false); // (in the row's order: select all, cut, copy, paste, undo, redo)
            Bump();
            return;
        }
        const Key& k = Layout()[t.row][t.col];
        int code = 0;
        switch (k.kind) {
        case Kind::Shift: shift = !shift; Bump(); return;
        case Kind::Ctrl: ctrl = !ctrl; Bump(); return;
        case Kind::Alt: alt = !alt; Bump(); return;
        case Kind::Win: win = !win; Bump(); return;
        case Kind::Caps: caps = !caps; Bump(); return;
        case Kind::Enter: code = VK_RETURN; break;
        case Kind::Tab: code = VK_TAB; break;
        case Kind::Space: code = VK_SPACE; break;
        case Kind::Backspace: code = VK_BACK; break;
        case Kind::Delete: code = VK_DELETE; break;
        case Kind::Left: code = VK_LEFT; break;
        case Kind::Right: code = VK_RIGHT; break;
        case Kind::Up: code = VK_UP; break;
        case Kind::Down: code = VK_DOWN; break;
        case Kind::PageUp: code = VK_PRIOR; break;
        case Kind::PageDown: code = VK_NEXT; break;
        case Kind::End: code = VK_END; break;
        case Kind::Char: break;
        }
        if (code) {
            raw(code, 0, shift, ctrl, alt, win);
        } else {
            const char c = k.label[0];
            const bool letter = c >= 'a' && c <= 'z';
            if (ctrl || alt || win) // a shortcut: the key, with them held
                raw(0, static_cast<wchar_t>(c), shift, ctrl, alt, win);
            else if (letter)
                raw(0, static_cast<wchar_t>(shift != caps ? c - 'a' + 'A' : c), false, false, false, false);
            else
                raw(0, static_cast<wchar_t>(shift && k.shifted[0] ? k.shifted[0] : c), false, false, false, false);
        }
        shift = ctrl = alt = win = false;
        Bump();
        return;
    }
    if (t.row < 0) { // the shortcut row
        const Shortcut s = static_cast<Shortcut>(t.col);
        if (s == Shortcut::Close) {
            Close();
            return;
        }
        if (f) {
            switch (s) {
            case Shortcut::SelectAll: f->SelectAll(); break;
            case Shortcut::Cut: f->Cut(); break;
            case Shortcut::Copy: f->Copy(); break;
            case Shortcut::Paste: f->Paste(); break;
            case Shortcut::Undo: f->Undo(); break;
            case Shortcut::Redo: f->Redo(); break;
            default: break;
            }
        }
        Bump();
        return;
    }
    const Key& k = Layout()[t.row][t.col];
    const bool sel = shift, word = ctrl;
    bool used = true; // a key that isn't a modifier lets go of the latched ones
    switch (k.kind) {
    case Kind::Shift: shift = !shift; used = false; break;
    case Kind::Ctrl: ctrl = !ctrl; used = false; break;
    case Kind::Alt: alt = !alt; used = false; break;
    case Kind::Win: win = !win; used = false; break;
    case Kind::Caps: caps = !caps; used = false; break;
    case Kind::Enter:
        if (m_req.enter) {
            const std::function<void()> enter = m_req.enter; // (it may close the keyboard, letting go of m_req)
            enter();
        }
        break;
    case Kind::Tab: break; // (one line of text: nothing to move to)
    case Kind::Space:
        if (f)
            f->Insert(" ");
        break;
    case Kind::Backspace:
    case Kind::Delete:
        if (f)
            f->Erase(k.kind == Kind::Delete, word);
        break;
    case Kind::Left:
    case Kind::Right:
        if (f)
            f->Move(k.kind == Kind::Left ? -1 : 1, word, sel);
        used = !sel; // (Shift stays while selecting with the arrows)
        if (!sel)
            break;
        ctrl = alt = win = false;
        Bump();
        return;
    case Kind::Up:
    case Kind::PageUp:
        if (f)
            f->Home(sel);
        break;
    case Kind::Down:
    case Kind::PageDown:
    case Kind::End:
        if (f)
            f->End(sel);
        break;
    case Kind::Char:
        if (f) {
            const char c = k.label[0];
            const bool letter = c >= 'a' && c <= 'z';
            if (ctrl && letter) { // the usual shortcuts
                switch (c) {
                case 'a': f->SelectAll(); break;
                case 'c': f->Copy(); break;
                case 'x': f->Cut(); break;
                case 'v': f->Paste(); break;
                case 'z': f->Undo(); break;
                case 'y': f->Redo(); break;
                default: break;
                }
            } else if (letter) {
                const bool upper = shift != caps;
                f->Insert(std::string(1, upper ? static_cast<char>(c - 'a' + 'A') : c));
            } else {
                f->Insert(shift && k.shifted[0] ? k.shifted : k.label);
            }
        }
        break;
    }
    if (used)
        shift = ctrl = alt = win = false;
    Bump();
}

// ---------------------------------------------------------------- drawing

void DrawField(ImDrawList* dl, ImFont* font, float px, ImVec2 pos, ImVec2 size, const Field& field, bool caretOn, ImU32 text, ImU32 caret,
    ImU32 selection, const char* placeholder, ImU32 placeholderColor)
{
    const std::string& s = field.Text();
    const float lineH = px * 1.25f, y = pos.y + (size.y - lineH) * 0.5f;
    auto xAt = [&](int i) { return font->CalcTextSizeA(px, FLT_MAX, 0, s.c_str(), s.c_str() + i).x; };
    const float caretX = xAt(field.Caret());
    const float shift = std::max(0.0f, caretX - (size.x - 4)); // keep the caret in view
    dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    if (field.HasSelection()) {
        const float a = xAt(field.SelStart()) - shift, b = xAt(field.SelEnd()) - shift;
        dl->AddRectFilled(ImVec2(pos.x + a, y), ImVec2(pos.x + b, y + lineH), selection, 4);
    }
    if (s.empty() && placeholder)
        dl->AddText(font, px, ImVec2(pos.x, y), placeholderColor, placeholder);
    else
        dl->AddText(font, px, ImVec2(pos.x - shift, y), text, s.c_str());
    if (caretOn)
        dl->AddRectFilled(ImVec2(pos.x + caretX - shift, y + 1), ImVec2(pos.x + caretX - shift + 2.5f, y + lineH - 1), caret);
    dl->PopClipRect();
}

} // namespace keys
