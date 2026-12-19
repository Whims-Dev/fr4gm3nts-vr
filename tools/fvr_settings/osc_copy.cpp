#include "osc_copy.h"
#include "netutil.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

struct Value
{
    std::string path;
    char type = 0; // 'T' / 'F', 'i', 'f' or 's'
    double number = 0;
    std::string text;
};

// OSCQuery's JSON, only as far as it's needed: every node with a FULL_PATH, a TYPE and a first VALUE.
class Reader
{
public:
    explicit Reader(const std::string& s) : m_p(s.data()), m_end(s.data() + s.size()) {}
    bool Read(std::vector<Value>& out) { return Node(out, 0); }

private:
    void Space()
    {
        while (m_p < m_end && (*m_p == ' ' || *m_p == '\t' || *m_p == '\r' || *m_p == '\n'))
            ++m_p;
    }
    bool Eat(char c)
    {
        Space();
        if (m_p >= m_end || *m_p != c)
            return false;
        ++m_p;
        return true;
    }
    bool Peek(char c)
    {
        Space();
        return m_p < m_end && *m_p == c;
    }
    bool Word(const char* word)
    {
        Space();
        const size_t n = std::strlen(word);
        if (static_cast<size_t>(m_end - m_p) < n || std::memcmp(m_p, word, n) != 0)
            return false;
        m_p += n;
        return true;
    }
    static void Utf8(std::string& s, uint32_t c)
    {
        if (c < 0x80) {
            s += static_cast<char>(c);
        } else if (c < 0x800) {
            s += static_cast<char>(0xC0 | c >> 6);
            s += static_cast<char>(0x80 | (c & 63));
        } else if (c < 0x10000) {
            s += static_cast<char>(0xE0 | c >> 12);
            s += static_cast<char>(0x80 | (c >> 6 & 63));
            s += static_cast<char>(0x80 | (c & 63));
        } else {
            s += static_cast<char>(0xF0 | c >> 18);
            s += static_cast<char>(0x80 | (c >> 12 & 63));
            s += static_cast<char>(0x80 | (c >> 6 & 63));
            s += static_cast<char>(0x80 | (c & 63));
        }
    }
    bool Hex4(uint32_t& c)
    {
        if (m_end - m_p < 4)
            return false;
        c = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = *m_p++;
            const int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
            if (d < 0)
                return false;
            c = c << 4 | static_cast<uint32_t>(d);
        }
        return true;
    }
    bool String(std::string& s)
    {
        s.clear();
        if (!Eat('"'))
            return false;
        while (m_p < m_end && *m_p != '"') {
            char c = *m_p++;
            if (c != '\\') {
                s += c;
                continue;
            }
            if (m_p >= m_end)
                return false;
            c = *m_p++;
            if (c == 'u') {
                uint32_t u = 0, low = 0;
                if (!Hex4(u))
                    return false;
                if (u >= 0xD800 && u < 0xDC00) {
                    if (m_end - m_p < 2 || m_p[0] != '\\' || m_p[1] != 'u')
                        return false;
                    m_p += 2;
                    if (!Hex4(low) || low < 0xDC00 || low > 0xDFFF)
                        return false;
                    u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
                }
                Utf8(s, u);
            } else {
                s += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            }
        }
        return Eat('"');
    }
    bool Number(double& n)
    {
        Space();
        std::string s;
        while (m_p < m_end && s.size() < 64 && std::strchr("+-.0123456789eE", *m_p) && *m_p)
            s += *m_p++;
        char* stop = nullptr;
        n = std::strtod(s.c_str(), &stop);
        return !s.empty() && *stop == 0;
    }
    bool Skip(int depth)
    {
        if (depth > kDepth)
            return false;
        std::string s;
        if (Peek('"'))
            return String(s);
        if (Eat('{')) {
            if (Eat('}'))
                return true;
            do {
                if (!String(s) || !Eat(':') || !Skip(depth + 1))
                    return false;
            } while (Eat(','));
            return Eat('}');
        }
        if (Eat('[')) {
            if (Eat(']'))
                return true;
            do {
                if (!Skip(depth + 1))
                    return false;
            } while (Eat(','));
            return Eat(']');
        }
        double n = 0;
        return Word("true") || Word("false") || Word("null") || Number(n);
    }
    bool First(Value& v, bool& has, int depth) // the first entry of VALUE's list
    {
        if (!Peek('['))
            return Skip(depth);
        Eat('[');
        if (Eat(']'))
            return true;
        if (Peek('"')) {
            if (!String(v.text))
                return false;
            has = true;
        } else if (Word("true")) {
            v.number = 1;
            has = true;
        } else if (Word("false")) {
            has = true;
        } else if (Peek('{') || Peek('[') || Peek('n')) {
            if (!Skip(depth + 1))
                return false;
        } else {
            if (!Number(v.number))
                return false;
            has = true;
        }
        while (Eat(','))
            if (!Skip(depth + 1))
                return false;
        return Eat(']');
    }
    bool Node(std::vector<Value>& out, int depth)
    {
        if (depth > kDepth || !Eat('{'))
            return false;
        if (Eat('}'))
            return true;
        Value v;
        bool has = false;
        std::string key, type;
        do {
            if (!String(key) || !Eat(':'))
                return false;
            bool ok = false;
            if (key == "FULL_PATH" && Peek('"')) {
                ok = String(v.path);
            } else if (key == "TYPE" && Peek('"')) {
                ok = String(type);
            } else if (key == "VALUE") {
                ok = First(v, has, depth);
            } else if (key == "CONTENTS" && Peek('{')) {
                Eat('{');
                ok = Eat('}');
                if (!ok) {
                    std::string name;
                    do {
                        if (!String(name) || !Eat(':') || !Node(out, depth + 1))
                            return false;
                    } while (Eat(','));
                    ok = Eat('}');
                }
            } else {
                ok = Skip(depth);
            }
            if (!ok)
                return false;
        } while (Eat(','));
        v.type = type.size() == 1 ? type[0] : 0; // (only single values)
        if (has && v.path.size() > 1 && v.path[0] == '/' && v.type && std::strchr("TFifs", v.type))
            out.push_back(std::move(v));
        return Eat('}');
    }

    static constexpr int kDepth = 48;
    const char* m_p;
    const char* m_end;
};

void Pad(std::string& out, const std::string& s)
{
    out += s;
    out.append(4 - s.size() % 4, '\0');
}

std::string Packet(const Value& v)
{
    std::string out;
    Pad(out, v.path);
    const auto word = [&](uint32_t u) {
        for (int shift = 24; shift >= 0; shift -= 8)
            out += static_cast<char>(u >> shift);
    };
    switch (v.type) {
    case 'T':
    case 'F':
        Pad(out, v.number != 0 ? ",T" : ",F");
        break;
    case 'i':
        Pad(out, ",i");
        word(static_cast<uint32_t>(static_cast<int32_t>(std::clamp(v.number, -2147483648.0, 2147483647.0))));
        break;
    case 'f': {
        Pad(out, ",f");
        const float f = static_cast<float>(v.number);
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        word(u);
        break;
    }
    default:
        Pad(out, ",s");
        Pad(out, v.text);
    }
    return out;
}

bool Fetch(const std::string& url, std::string& body, std::string& error)
{
    return net::HttpGet(url, [&](const char* d, size_t n, uint64_t) {
        body.append(d, n);
        return body.size() <= (4u << 20);
    }, error, L"FragmentsVR", L"Accept: application/json\r\n", true);
}

bool HomeAddress(const std::string& ip, in_addr& a)
{
    if (inet_pton(AF_INET, ip.c_str(), &a) != 1)
        return false;
    const uint32_t h = ntohl(a.s_addr);
    return h >> 24 == 127 || h >> 24 == 10 || h >> 20 == 0xAC1 || h >> 16 == 0xC0A8;
}

int Copy(uint16_t fromPort, const std::string& path, const std::string& to, in_addr ip, std::string& error)
{
    std::string info, tree;
    if (!Fetch("http://" + to + "/?HOST_INFO", info, error)) {
        error = "Can't reach the app that listens";
        return 0;
    }
    const double port = net::JsonNumber(info, "OSC_PORT");
    if (port < 1 || port > 65535) {
        error = "The app that listens didn't say where";
        return 0;
    }
    if (!Fetch("http://127.0.0.1:" + std::to_string(fromPort) + path, tree, error)) {
        error = "Can't read the values";
        return 0;
    }
    std::vector<Value> values;
    if (!Reader(tree).Read(values)) {
        error = "Couldn't make sense of the values";
        return 0;
    }
    if (values.empty()) {
        error = "No values to send";
        return 0;
    }
    // Shallow ones first: an app's avatar or scene name comes before the values that belong to it.
    const auto depth = [](const Value& v) { return std::count(v.path.begin(), v.path.end(), '/'); };
    std::stable_sort(values.begin(), values.end(), [&](const Value& a, const Value& b) { return depth(a) < depth(b); });

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error = "Windows' networking didn't start";
        return 0;
    }
    int sent = 0;
    if (const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); s != INVALID_SOCKET) {
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr = ip;
        at.sin_port = htons(static_cast<uint16_t>(port));
        const auto first = depth(values.front());
        bool paused = false;
        for (const Value& v : values) {
            if (!paused && depth(v) != first) {
                Sleep(300); // (the listener may reload for a new avatar)
                paused = true;
            }
            const std::string p = Packet(v);
            if (p.size() <= 1400 && sendto(s, p.data(), static_cast<int>(p.size()), 0, reinterpret_cast<sockaddr*>(&at), sizeof at) > 0)
                ++sent;
            Sleep(1);
        }
        closesocket(s);
    }
    WSACleanup();
    if (!sent)
        error = "Nothing could be sent";
    return sent;
}

} // namespace

OscCopy::~OscCopy()
{
    if (m_thread.joinable())
        m_thread.join();
}

bool OscCopy::Start(const std::string& owner, uint16_t fromPort, const std::string& path, const std::string& to, std::string& error)
{
    if (m_busy)
        return false;
    const size_t colon = to.find(':');
    in_addr ip{};
    const std::string port = colon == std::string::npos ? "" : to.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos || std::atoi(port.c_str()) < 1 ||
        std::atoi(port.c_str()) > 65535 || !HomeAddress(to.substr(0, colon), ip)) {
        error = "`to` must be an address on this PC or the home network, like \"192.168.1.20:9001\"";
        return false;
    }
    if (m_thread.joinable())
        m_thread.join();
    m_busy = true;
    m_thread = std::thread([=, this] {
        Result r;
        r.owner = owner;
        r.sent = Copy(fromPort, path, to, ip, r.error);
        m_result = std::move(r);
        m_done = true;
    });
    return true;
}

bool OscCopy::Take(Result& out)
{
    if (!m_done)
        return false;
    m_thread.join();
    out = std::move(m_result);
    m_done = false;
    m_busy = false;
    return true;
}
