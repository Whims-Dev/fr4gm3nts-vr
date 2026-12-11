#include "app_log.h"

#include "common.h"
#include <fvr_protocol.h>

#include <android/log.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

namespace fvr {
namespace {

constexpr size_t kKeepLines = 200;          // in memory, for sending (enough for a long disconnect)
constexpr size_t kPrevRunLines = 40;        // sent from a run that didn't end cleanly
constexpr off_t kMaxFileBytes = 2 << 20;    // log.txt stops growing here (the clean-exit mark still goes in)
constexpr const char kCleanMark[] = "=== clean exit";

std::mutex g_mutex; // guards g_lines, g_nextSeq, g_fileBytes
std::deque<LogEntry> g_lines;
uint64_t g_nextSeq = 1;
std::atomic<uint64_t> g_lastSeq{ 0 };
std::atomic<int> g_fd{ -1 };
off_t g_fileBytes = 0;

const int kCrashSignals[] = { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };
struct sigaction g_oldActions[sizeof(kCrashSignals) / sizeof(kCrashSignals[0])];

void AddLine(uint8_t level, uint8_t flags, uint64_t timeUs, const char* text, size_t len) // g_mutex held
{
    LogEntry e;
    e.seq = g_nextSeq++;
    e.timeUs = timeUs;
    e.level = level;
    e.flags = flags;
    e.text.assign(text, len);
    g_lines.push_back(std::move(e));
    while (g_lines.size() > kKeepLines)
        g_lines.pop_front();
    g_lastSeq.store(g_nextSeq - 1, std::memory_order_release);
}

// Async-signal-safe: only write() and sigaction.
void OnCrashSignal(int sig, siginfo_t* info, void* ctx)
{
    const int fd = g_fd.load(std::memory_order_relaxed);
    if (fd >= 0) {
        char line[64] = "E crash: signal ";
        size_t n = strlen(line);
        char digits[12];
        int d = 0;
        for (unsigned v = static_cast<unsigned>(sig); v || d == 0; v /= 10)
            digits[d++] = static_cast<char>('0' + v % 10);
        while (d)
            line[n++] = digits[--d];
        line[n++] = '\n';
        (void)!write(fd, line, n);
    }
    // Hand over to what was there before (Android's crash reporter); the fault happens again
    // (or abort() raises again) with it in place.
    for (size_t i = 0; i < sizeof(kCrashSignals) / sizeof(kCrashSignals[0]); ++i)
        if (kCrashSignals[i] == sig)
            sigaction(sig, &g_oldActions[i], nullptr);
    if (info && info->si_code <= 0) // sent (abort(), kill): send it again, it arrives once we return
        raise(sig);
    (void)ctx;
}

uint8_t LevelOf(int prio)
{
    return prio >= ANDROID_LOG_ERROR ? 3 : prio >= ANDROID_LOG_WARN ? 2 : 1;
}

} // namespace

void LogLine(int prio, const char* fmt, ...)
{
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n < 0)
        return;
    size_t len = std::min(static_cast<size_t>(n), sizeof(buf) - 1);
    __android_log_write(prio, "FragmentsVR", buf);
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        --len;

    const uint8_t level = LevelOf(prio);
    std::lock_guard l(g_mutex);
    AddLine(level, 0, NowUs(), buf, len);
    const int fd = g_fd.load(std::memory_order_relaxed);
    if (fd >= 0 && g_fileBytes < kMaxFileBytes) {
        char line[sizeof(buf) + 4];
        line[0] = "?IWE"[level];
        line[1] = ' ';
        std::memcpy(line + 2, buf, len);
        line[2 + len] = '\n';
        if (write(fd, line, len + 3) > 0)
            g_fileBytes += static_cast<off_t>(len + 3);
    }
}

void LogInit(const char* dir)
{
    if (!dir || g_fd.load() >= 0)
        return;
    const std::string cur = std::string(dir) + "/log.txt";
    const std::string prev = std::string(dir) + "/log.prev.txt";
    rename(cur.c_str(), prev.c_str());

    // The last run's tail, if it didn't end with the clean-exit mark.
    std::vector<std::string> tail;
    bool clean = true;
    if (FILE* f = fopen(prev.c_str(), "rb")) {
        clean = false;
        bool any = false;
        char line[600];
        std::deque<std::string> last;
        while (fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
                line[--n] = 0;
            any = true;
            if (strcmp(line, kCleanMark) == 0) {
                clean = true; // (a line or two from a thread still stopping may follow it)
            } else {
                if (strncmp(line, "E crash:", 8) == 0)
                    clean = false;
                last.emplace_back(line, n);
                if (last.size() > kPrevRunLines)
                    last.pop_front();
            }
        }
        fclose(f);
        clean = clean || !any;
        tail.assign(last.begin(), last.end());
    }

    const int fd = open(cur.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0600);
    {
        std::lock_guard l(g_mutex);
        if (!clean) {
            const char head[] = "(the app's previous run stopped without a normal exit: a crash, or the headset closed it; its last lines follow)";
            AddLine(2, proto::HeadsetLogPreviousRun, 0, head, sizeof(head) - 1);
            for (const std::string& t : tail) {
                // "<I|W|E> text" as written by LogLine.
                uint8_t level = 1;
                const char* text = t.c_str();
                if (t.size() >= 2 && t[1] == ' ') {
                    level = t[0] == 'E' ? 3 : t[0] == 'W' ? 2 : 1;
                    text += 2;
                }
                AddLine(level, proto::HeadsetLogPreviousRun, 0, text, strlen(text));
            }
        }
        g_fileBytes = 0;
        g_fd.store(fd);
    }

    if (fd >= 0) {
        struct sigaction sa{};
        sa.sa_sigaction = OnCrashSignal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        for (size_t i = 0; i < sizeof(kCrashSignals) / sizeof(kCrashSignals[0]); ++i)
            sigaction(kCrashSignals[i], &sa, &g_oldActions[i]);
    }
}

void LogCleanExit(const char* why)
{
    LOGI("leaving: %s", why);
    std::lock_guard l(g_mutex);
    const int fd = g_fd.load();
    if (fd >= 0) {
        char mark[sizeof(kCleanMark) + 1];
        std::memcpy(mark, kCleanMark, sizeof(kCleanMark) - 1);
        mark[sizeof(kCleanMark) - 1] = '\n';
        (void)!write(fd, mark, sizeof(kCleanMark));
    }
}

uint64_t LogLastSeq()
{
    return g_lastSeq.load(std::memory_order_acquire);
}

void LogTake(uint64_t afterSeq, size_t max, std::vector<LogEntry>* out)
{
    std::lock_guard l(g_mutex);
    for (const LogEntry& e : g_lines) {
        if (e.seq <= afterSeq)
            continue;
        if (max-- == 0)
            break;
        out->push_back(e);
    }
}

} // namespace fvr
