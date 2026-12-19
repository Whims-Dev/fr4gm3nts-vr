#include "netutil.h"
#include "text.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace net {

// GET a URL. The body goes to `sink` in pieces; `total` is the Content-Length when the server says (else 0).
bool HttpGet(const std::string& url, const std::function<bool(const char*, size_t, uint64_t total)>& sink, std::string& error,
    const wchar_t* agent, const wchar_t* headers, bool local)
{
    std::wstring wurl = text::Wide(url);
    URL_COMPONENTS uc{ sizeof uc };
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        error = "Bad address";
        return false;
    }
    HINTERNET ses = WinHttpOpen(agent, local ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!ses) {
        error = "Could not start the connection";
        return false;
    }
    if (local) {
        WinHttpSetTimeouts(ses, 2000, 2000, 2000, 3000);
        DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(ses, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
    } else {
        WinHttpSetTimeouts(ses, 10000, 10000, 20000, 30000);
    }
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    bool ok = false;
    if (req) {
        if (WinHttpSendRequest(req, headers, (DWORD)-1, nullptr, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
            DWORD status = 0, sz = sizeof status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            if (status != 200) {
                error = "The server answered " + std::to_string(status);
            } else {
                wchar_t len[32]{};
                sz = sizeof len;
                uint64_t total = 0;
                if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, len, &sz, WINHTTP_NO_HEADER_INDEX))
                    total = _wcstoui64(len, nullptr, 10);
                std::vector<char> buf(64 * 1024);
                ok = true;
                for (;;) {
                    DWORD got = 0;
                    if (!WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &got)) {
                        error = "The connection dropped";
                        ok = false;
                        break;
                    }
                    if (got == 0)
                        break;
                    if (!sink(buf.data(), got, total)) {
                        error = "Stopped";
                        ok = false;
                        break;
                    }
                }
            }
        } else {
            error = "Could not reach the server (no internet?)";
        }
    } else {
        error = "Could not open the connection";
    }
    if (req)
        WinHttpCloseHandle(req);
    if (con)
        WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

double JsonNumber(const std::string& json, const std::string& key, double fallback)
{
    const std::string pat = "\"" + key + "\"";
    const size_t p = json.find(pat);
    if (p == std::string::npos)
        return fallback;
    size_t q = p + pat.size();
    while (q < json.size() && (json[q] == ' ' || json[q] == ':'))
        ++q;
    char* end = nullptr;
    const double v = std::strtod(json.c_str() + q, &end);
    return end == json.c_str() + q ? fallback : v;
}

// The string after `"key":` in JSON text, unescaped. Empty when missing.
std::string JsonString(const std::string& json, const std::string& key, size_t from, size_t* end)
{
    const std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat, from);
    while (p != std::string::npos) {
        size_t q = p + pat.size();
        while (q < json.size() && (json[q] == ' ' || json[q] == ':'))
            ++q;
        if (q < json.size() && json[q] == '"') {
            std::string out;
            for (++q; q < json.size() && json[q] != '"'; ++q) {
                if (json[q] == '\\' && q + 1 < json.size()) {
                    char c = json[++q];
                    if (c == 'n') out += '\n';
                    else if (c == 'r') {}
                    else if (c == 't') out += ' ';
                    else if (c == 'u' && q + 4 < json.size()) {
                        unsigned cp = (unsigned)strtoul(json.substr(q + 1, 4).c_str(), nullptr, 16);
                        q += 4;
                        // A surrogate pair (🎵) is one character.
                        if (cp >= 0xD800 && cp < 0xDC00 && q + 6 < json.size() && json[q + 1] == '\\' && json[q + 2] == 'u') {
                            const unsigned lo = (unsigned)strtoul(json.substr(q + 3, 4).c_str(), nullptr, 16);
                            if (lo >= 0xDC00 && lo < 0xE000) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                q += 6;
                            }
                        }
                        if (cp < 0x80) {
                            out += (char)cp;
                        } else if (cp < 0x800) {
                            out += (char)(0xC0 | (cp >> 6));
                            out += (char)(0x80 | (cp & 0x3F));
                        } else if (cp < 0x10000) {
                            out += (char)(0xE0 | (cp >> 12));
                            out += (char)(0x80 | ((cp >> 6) & 0x3F));
                            out += (char)(0x80 | (cp & 0x3F));
                        } else {
                            out += (char)(0xF0 | (cp >> 18));
                            out += (char)(0x80 | ((cp >> 12) & 0x3F));
                            out += (char)(0x80 | ((cp >> 6) & 0x3F));
                            out += (char)(0x80 | (cp & 0x3F));
                        }
                    } else out += c;
                } else {
                    out += json[q];
                }
            }
            if (end)
                *end = q;
            return out;
        }
        p = json.find(pat, p + 1); // the key was there but not as a string; look further
    }
    return {};
}

bool Sha256File(const fs::path& file, std::string& hex)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return false;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    std::ifstream in(file, std::ios::binary);
    std::vector<char> buf(256 * 1024);
    while (ok && in) {
        in.read(buf.data(), buf.size());
        if (in.gcount() > 0)
            ok = BCryptHashData(h, (PUCHAR)buf.data(), (ULONG)in.gcount(), 0) == 0;
    }
    UCHAR digest[32]{};
    if (ok)
        ok = BCryptFinishHash(h, digest, 32, 0) == 0;
    if (h)
        BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok)
        return false;
    hex.clear();
    char two[3];
    for (UCHAR b : digest) {
        snprintf(two, sizeof two, "%02x", b);
        hex += two;
    }
    return true;
}

bool HttpPostForm(const std::string& url, const std::string& body, std::string& answer, int& status, std::string& error)
{
    answer.clear();
    status = 0;
    std::wstring wurl = text::Wide(url);
    URL_COMPONENTS uc{ sizeof uc };
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "Bad address";
        return false;
    }
    HINTERNET ses = WinHttpOpen(L"FragmentsVR", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!ses) {
        error = "Could not start the connection";
        return false;
    }
    WinHttpSetTimeouts(ses, 10000, 10000, 20000, 20000);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if (req) {
        const wchar_t* headers = L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n";
        if (WinHttpSendRequest(req, headers, (DWORD)-1, const_cast<char*>(body.data()), (DWORD)body.size(), (DWORD)body.size(), 0) &&
            WinHttpReceiveResponse(req, nullptr)) {
            DWORD st = 0, sz = sizeof st;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &st, &sz, WINHTTP_NO_HEADER_INDEX);
            status = static_cast<int>(st);
            std::vector<char> buf(16 * 1024);
            ok = true;
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &got)) {
                    error = "The connection dropped";
                    ok = false;
                    break;
                }
                if (got == 0 || answer.size() > 1024 * 1024)
                    break;
                answer.append(buf.data(), got);
            }
        } else {
            error = "Could not reach the server (no internet?)";
        }
    } else {
        error = "Could not open the connection";
    }
    if (req)
        WinHttpCloseHandle(req);
    if (con)
        WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

std::string FormEncode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += static_cast<char>(c);
        else
            out += '%', out += hex[c >> 4], out += hex[c & 15];
    }
    return out;
}
} // namespace net
