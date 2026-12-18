// Text between Windows (UTF-16) and the rest of the panel (UTF-8). Any length.
#pragma once
#include <windows.h>

#include <string>

namespace text {

inline std::string Utf8(const wchar_t* w, int length)
{
    const int n = length ? WideCharToMultiByte(CP_UTF8, 0, w, length, nullptr, 0, nullptr, nullptr) : 0;
    std::string s(static_cast<size_t>(n), '\0');
    if (n)
        WideCharToMultiByte(CP_UTF8, 0, w, length, s.data(), n, nullptr, nullptr);
    return s;
}
inline std::string Utf8(const std::wstring& w) { return Utf8(w.data(), static_cast<int>(w.size())); }
inline std::string Utf8(const wchar_t* w) { return w ? Utf8(w, static_cast<int>(wcslen(w))) : std::string(); }

inline std::wstring Wide(const std::string& s)
{
    const int size = static_cast<int>(s.size());
    const int n = size ? MultiByteToWideChar(CP_UTF8, 0, s.data(), size, nullptr, 0) : 0;
    std::wstring w(static_cast<size_t>(n), L'\0');
    if (n)
        MultiByteToWideChar(CP_UTF8, 0, s.data(), size, w.data(), n);
    return w;
}

} // namespace text
