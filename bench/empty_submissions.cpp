// SPDX-License-Identifier: GPL-3.0-or-later
#include <array>
#include <chrono>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto marker = "\033]777;ISOCMD-TEST-INPUT\007";
constexpr auto frameEnd = "\033[?2026l";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void put(const fs::path& path, const std::string& data) {
    std::ofstream out(path);
    out << data;
    out.close();
    require(bool(out), "fixture write failed");
}
std::string get(const fs::path& path) {
    std::ifstream in(path);
    require(bool(in), "fixture read failed");
    return {std::istreambuf_iterator<char>(in), {}};
}
class Terminal {
    int fd = -1;
    pid_t pid = -1;
    std::string buffer;
public:
    Terminal(const fs::path& binary, const fs::path& home, const fs::path& sandbox) {
        winsize size{24, 120, 0, 0};
        pid = forkpty(&fd, nullptr, nullptr, &size);
        require(pid >= 0, "forkpty failed");
        if (pid == 0) {
            setenv("HOME", home.c_str(), 1);
            setenv("ISOCMD_TEST_SANDBOX", sandbox.c_str(), 1);
            setenv("TERM", "xterm", 1);
            execl(binary.c_str(), binary.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
    }
    Terminal(const Terminal&) = delete;
    ~Terminal() { finish(); }
    long finish() noexcept {
        if (pid < 0) return 0;
        kill(pid, SIGKILL);
        close(fd);
        rusage usage{};
        pid_t result;
        do { result = wait4(pid, nullptr, 0, &usage); } while (result < 0 && errno == EINTR);
        pid = -1;
        return result < 0 ? 0 : usage.ru_maxrss;
    }
    void send(std::string_view input) {
        while (!input.empty()) {
            auto n = write(fd, input.data(), input.size());
            if (n < 0 && errno == EINTR) continue;
            require(n > 0, "terminal write failed");
            input.remove_prefix(n);
        }
    }
    std::string until(std::string_view token, Clock::time_point deadline = Clock::now() + 30s) {
        for (;;) {
            auto pos = buffer.find(token);
            if (pos != std::string::npos) {
                auto end = pos + token.size();
                auto result = buffer.substr(0, end);
                buffer.erase(0, end);
                return result;
            }
            auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            require(remaining > 0, "terminal timeout");
            pollfd p{fd, POLLIN, 0};
            auto ready = poll(&p, 1, static_cast<int>(remaining));
            if (ready < 0 && errno == EINTR) continue;
            require(ready > 0, "terminal poll failed or timed out");
            char chunk[65536];
            auto n = read(fd, chunk, sizeof chunk);
            if (n < 0 && errno == EINTR) continue;
            require(n > 0, "unexpected terminal EOF");
            buffer.append(chunk, n);
        }
    }
    std::string prompt() {
        auto result = until(marker);
        result += until("\033[K\r");
        result += until(frameEnd);
        return result;
    }
};
std::string plain(const std::string& frame) {
    static const std::regex csi("\033\\[[0-?]*[ -/]*[@-~]");
    return std::regex_replace(frame, csi, "");
}
bool has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }
// Read complete page frames through the PTY and check their contents after timing.
long long renderPages(Terminal& terminal, const std::string& pages) {
    std::array<std::string, 16> frames;
    const auto start = Clock::now();
    for (std::size_t i = 0; i < frames.size(); ++i) {
        terminal.send(i % 2 ? "\033[5~" : "\033[6~");
        frames[i] = terminal.prompt();
    }
    const auto elapsed = Clock::now() - start;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto text = plain(frames[i]);
        const int first = i % 2 ? 0 : 25;
        require(has(text, (i % 2 ? "Page 1/" : "Page 2/") + pages), "rendered page mismatch");
        for (int n = first; n < first + 25; ++n) {
            require(has(text, "disc" + std::to_string(n) + ".iso"), "rendered row missing");
        }
    }
    return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() * 1000;
}

// Complete only the last component of a semicolon list using the real import prompt.
long long completePath(Terminal& terminal) {
    terminal.send("3\n");
    terminal.prompt();
    terminal.send("./i/;./i/Uni");
    const auto deadline = Clock::now() + 30s;
    while (!has(plain(terminal.until(frameEnd, deadline)), "./i/;./i/Uni")) {}
    const auto start = Clock::now();
    terminal.send("\t");
    const auto frame = terminal.prompt();
    const auto elapsed = Clock::now() - start;
    require(has(plain(frame), "./i/;./i/UniqueDirectory/"), "directory completion mismatch");
    return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() * 1000;
}

struct SelectionFixture {
    std::string seed;
    std::string pages;
};

// Build the selection database before launching the application.
SelectionFixture prepareSelection(const fs::path& images, const fs::path& db) {
    constexpr std::size_t databaseLimit = 1024 * 1024;
    // Reserve room for the refresh insertion even if it precedes stale-row cleanup.
    const auto reserve = (images / "disc99999.iso").string().size() + 1;
    std::string seed;
    int count = 0;
    for (; count < 10000; ++count) {
        auto path = images / ("disc" + std::to_string(count) + ".iso");
        auto row = path.string() + '\n';
        if (row.size() + reserve > databaseLimit - seed.size()) break;
        seed += row;
    }
    require(count >= 1000, "database fixture cannot fit required filter target");
    if (count < 10000 && std::getenv("BENCH_REPORT_FIXTURE")) {
        std::cerr << "PTY fixture: " << count << " entries (database size limit)\n";
    }
    for (int i = 0; i < count; ++i) {
        put(images / ("disc" + std::to_string(i) + ".iso"), "");
    }
    put(db, seed);
    put(db.parent_path() / "iso_commander_path_database.txt", images.string() + '\n');
    return {std::move(seed), std::to_string((count + 24) / 25)};
}

// Exercise paging, commit a live filter and wait for the refreshed result.
void refreshSelection(Terminal& terminal, const fs::path& images, const std::string& pages) {
    for (int i = 0; i < 8; ++i) {
        terminal.send("\033[6~");
        require(has(plain(terminal.prompt()), "Page 2/" + pages), "next page mismatch");
        terminal.send("\033[5~");
        require(has(plain(terminal.prompt()), "Page 1/" + pages), "previous page mismatch");
    }
    terminal.send("/");
    terminal.prompt();
    terminal.send("disc999");
    auto deadline = Clock::now() + 30s;
    while (!has(plain(terminal.until(frameEnd, deadline)), "disc999.iso")) {}
    terminal.send("\n");
    require(has(plain(terminal.prompt()), "disc999.iso"), "filter commit mismatch");
    fs::remove(images / "disc999.iso");
    put(images / "disc99999.iso", "");
    terminal.send("R");
    deadline = Clock::now() + 30s;
    for (;;) {
        auto frame = plain(terminal.until(frameEnd, deadline));
        if (has(frame, "disc99999.iso")) {
            require(!has(frame, "disc999.iso"), "stale filtered entry");
            break;
        }
    }
}

// Keep fixture setup and database validation outside the timed interval.
long long measureSelection(Terminal& terminal, const fs::path& images, const fs::path& db,
                           const SelectionFixture& fixture, bool refresh) {
    auto start = Clock::now();
    if (refresh) {
        refreshSelection(terminal, images, fixture.pages);
    } else {
        for (int i = 0; i < 32; ++i) { terminal.send("\n"); terminal.prompt(); }
    }
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count() * 1000;
    if (refresh) {
        auto updated = "\n" + get(db);
        require(!has(updated, "\n" + (images / "disc999.iso").string() + '\n') &&
                has(updated, "\n" + (images / "disc99999.iso").string() + '\n'), "refresh database mismatch");
    } else require(get(db) == fixture.seed, "empty submissions changed the database");
    terminal.send("\033");
    if (refresh) { terminal.prompt(); terminal.send("\033"); }
    require(has(terminal.prompt(), "ManageISO"), "selection did not remain active");
    return elapsed;
}

long long run(const fs::path& binary, const fs::path& sandbox, std::string_view mode, long long& peak) {
    auto home = sandbox / "home", images = sandbox / "i";
    auto db = home / ".local/share/isocmd/database/iso_commander_database.txt";
    auto config = home / ".config/isocmd/config";
    fs::create_directories(db.parent_path());
    fs::create_directories(config.parent_path());
    fs::create_directories(images);
    put(config, "pagination = 25\nauto_update = off\nfilenames_only = off\n");
    if (mode == "tab_filesystem_pty") {
        for (int i = 0; i < 2048; ++i) put(images / ("image" + std::to_string(i) + ".txt"), "");
        fs::create_directory(images / "UniqueDirectory");
        fs::current_path(sandbox);
        Terminal terminal(binary, home, sandbox);
        require(has(terminal.prompt(), "Main Menu"), "main menu missing");
        const auto elapsed = completePath(terminal);
        peak = terminal.finish();
        return elapsed;
    }
    const auto fixture = prepareSelection(images, db);
    Terminal terminal(binary, home, sandbox);
    require(has(terminal.prompt(), "Main Menu"), "main menu missing");
    terminal.send("1\n");
    require(has(terminal.prompt(), "ManageISO"), "ManageISO menu missing");
    terminal.send("5\n");
    require(has(terminal.prompt(), "disc0.iso"), "ISO selection missing");
    if (mode == "render_pages_pty") {
        const auto elapsed = renderPages(terminal, fixture.pages);
        require(get(db) == fixture.seed, "page rendering changed database");
        peak = terminal.finish();
        return elapsed;
    }
    const auto elapsed = measureSelection(terminal, images, db, fixture, mode == "pagination_refresh");
    peak = terminal.finish();
    return elapsed;
}
int main(int argc, char** argv) {
    try {
        require(argc == 4 || argc == 5, "usage: bench-pty BINARY SANDBOX MODE");
        std::string_view mode = argv[3];
        require(mode == "empty_submissions" || mode == "pagination_refresh" ||
                mode == "render_pages_pty" || mode == "tab_filesystem_pty", "unknown mode");
        long long peak{};
        auto result = run(fs::absolute(argv[1]), fs::absolute(argv[2]), mode, peak);
        if (argc == 5) put(argv[4], std::to_string(peak) + "\n");
        require(result > 0, "invalid measurement");
        std::cout << result << '\n';
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
