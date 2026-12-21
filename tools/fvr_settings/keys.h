#pragma once

// The keyboard card: a full keyboard (the common 65% ANSI layout) floating under whatever needs
// text, with a row of shortcuts (select all, cut, copy, paste, undo, redo). Whoever opens it owns
// a Field (the text, caret, selection and undo) and draws it in their own card; the keyboard only
// edits that Field and says when Enter is pressed. It knows nothing about files, sounds or searches.

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace keys {

// A line of text being typed into: UTF-8, with the caret and the selection as byte offsets
// (anchor == caret: nothing selected).
class Field
{
public:
    const std::string& Text() const { return m_text; }
    int Caret() const { return m_caret; }
    bool HasSelection() const { return m_caret != m_anchor; }
    int SelStart() const { return m_caret < m_anchor ? m_caret : m_anchor; }
    int SelEnd() const { return m_caret < m_anchor ? m_anchor : m_caret; }
    uint64_t Version() const { return m_version; }
    size_t maxLength = 200; // bytes

    void Set(std::string text); // replaces it all (undoable), caret at the end
    void Insert(const std::string& s); // typed or pasted: replaces the selection
    void Erase(bool forward, bool word); // Backspace / Delete (Ctrl: a word)
    void Move(int dir, bool word, bool select); // left / right
    void Home(bool select);
    void End(bool select);
    void SelectAll();
    void Copy() const;
    void Cut();
    void Paste();
    void Undo();
    void Redo();

private:
    struct Snap { std::string text; int caret, anchor; };
    void Push(bool typing); // remember how it was, before a change
    void Changed() { ++m_version; }
    int Prev(int at, bool word) const;
    int Next(int at, bool word) const;
    void Replace(int from, int to, const std::string& s);

    std::string m_text;
    int m_caret = 0, m_anchor = 0;
    std::vector<Snap> m_undo, m_redo;
    bool m_typing = false; // the last change was typing (more typing joins its undo step)
    uint64_t m_version = 1;
};

// One key of the layout.
enum class Kind { Char, Backspace, Delete, Tab, Caps, Enter, Shift, Ctrl, Win, Alt, Space, Left, Right, Up, Down, PageUp, PageDown, End };
struct Key
{
    Kind kind;
    const char* label;   // what's printed on it ("a", "Backspace", "PU")
    const char* shifted; // the character with Shift, shown in its corner ("" = none)
    float units;         // width, in standard keys (1 = a letter key)
};
const std::vector<std::vector<Key>>& Layout(); // 5 rows, each 16 units wide

enum class Shortcut { SelectAll, Cut, Copy, Paste, Undo, Redo, Close };
constexpr int kShortcuts = 7;
const char* ShortcutLabel(Shortcut s);

struct Request
{
    Field* field = nullptr;
    std::function<void()> enter;   // Enter pressed
    std::function<void()> closed;  // the keyboard was closed
    // Instead of a field: every key goes here, as a Windows key code or (code 0) a character, with the held modifiers.
    std::function<void(int code, wchar_t character, bool shift, bool ctrl, bool alt, bool win)> raw;
};

// What the pointer can press, in the card's pixels (rebuilt every time it's drawn).
struct Target
{
    ImVec4 rect;
    int row = 0, col = 0; // a key: Layout()[row][col]; row -1: shortcut `col`
};

class Keyboard
{
public:
    void Open(Request request);
    void Close();
    bool IsOpen() const { return m_open; }
    bool Raw() const { return m_open && m_req.raw != nullptr; }
    Field* GetField() const { return m_req.field; }
    void Press(int target);
    bool Repeats(int target) const; // held down, it presses again (Backspace, Delete, arrows)
    uint64_t Version() const { return m_version; }

    // Latched modifiers (pressed once, they apply to the next key; Caps Lock stays until pressed again).
    bool shift = false, ctrl = false, alt = false, win = false, caps = false;
    std::vector<Target> targets;

private:
    void Bump() { ++m_version; }
    bool m_open = false;
    Request m_req;
    uint64_t m_version = 1;
};

// Draws a Field's text on one line inside [pos, pos + size]: the selection, the text (scrolled
// sideways so the caret stays in view) and, when `caretOn`, the caret. `placeholder` shows when empty.
void DrawField(ImDrawList* dl, ImFont* font, float px, ImVec2 pos, ImVec2 size, const Field& field, bool caretOn, ImU32 text,
    ImU32 caret, ImU32 selection, const char* placeholder = nullptr, ImU32 placeholderColor = 0);

} // namespace keys
