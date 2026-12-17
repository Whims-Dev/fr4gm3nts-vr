// Small helpers shared by the update check and the add-on store: HTTP GET (WinHTTP), SHA-256 (BCrypt), a tiny JSON string reader.
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace net {

std::wstring Widen(const std::string& s);
// GET a URL. The body goes to `sink` in pieces; `total` is the Content-Length when the server says (else 0).
// agent / headers: the User-Agent and extra request headers (default: the updater's, GitHub's JSON).
bool HttpGet(const std::string& url, const std::function<bool(const char*, size_t, uint64_t total)>& sink, std::string& error,
    const wchar_t* agent = L"FragmentsVR-Updater", const wchar_t* headers = L"Accept: application/vnd.github+json\r\n");
// POST `body` (application/x-www-form-urlencoded) to an https URL: the answer's body and HTTP status (any status;
// false only when there was no answer). Up to 1 MB of answer.
bool HttpPostForm(const std::string& url, const std::string& body, std::string& answer, int& status, std::string& error);
// Percent-encoding for a form field.
std::string FormEncode(const std::string& s);
// The string after `"key":` in JSON text, unescaped. Empty when missing.
std::string JsonString(const std::string& json, const std::string& key, size_t from = 0, size_t* end = nullptr);
// The number after `"key":` in JSON text; `fallback` when missing or not a number.
double JsonNumber(const std::string& json, const std::string& key, double fallback = -1);
bool Sha256File(const std::filesystem::path& file, std::string& hex);

} // namespace net
