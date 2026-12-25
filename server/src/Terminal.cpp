#include "Terminal.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
constexpr size_t MAX_LINE = 4096;
constexpr size_t MAX_WAITING = 64;

// Reads what is there, and waits when nothing is. 0 or less at the end of the input.
// Not through stdio: Windows would wait for a pending fgets when the server stops.
int ReadInput(char* buffer, size_t size) {
#ifdef _WIN32
    DWORD got = 0;
    return ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, (DWORD)size, &got, nullptr) ? (int)got : -1;
#else
    while (true) {
        ssize_t got = read(STDIN_FILENO, buffer, size);
        if (got >= 0) {
            return (int)got;
        }
        if (errno == EIO && isatty(STDIN_FILENO)) {
            // The server runs in the background of a shell (&). It gets its input after fg.
            std::this_thread::sleep_for(std::chrono::seconds(1));
        } else if (errno != EINTR) {
            return -1;
        }
    }
#endif
}
} // namespace

namespace MMOnline {

void Terminal::Start() {
#ifdef SIGTTIN
    // Without this the shell stops a server in the background as soon as it reads.
    std::signal(SIGTTIN, SIG_IGN);
#endif
    m_lines = std::make_shared<Lines>();
    std::thread(Read, m_lines).detach();
}

void Terminal::Read(std::shared_ptr<Lines> lines) {
    std::string line;
    bool tooLong = false;
    char buffer[512];
    int got;
    while ((got = ReadInput(buffer, sizeof(buffer))) > 0) {
        for (int i = 0; i < got; i++) {
            if (buffer[i] != '\n') {
                if (line.size() < MAX_LINE) {
                    line += buffer[i];
                } else {
                    tooLong = true;
                }
                continue;
            }
            if (!tooLong) {
                std::lock_guard<std::mutex> lock(lines->mutex);
                if (lines->waiting.size() < MAX_WAITING) {
                    lines->waiting.push_back(line);
                }
            }
            line.clear();
            tooLong = false;
        }
    }
}

bool Terminal::TakeLine(std::string& line) {
    if (m_lines == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_lines->mutex);
    if (m_lines->waiting.empty()) {
        return false;
    }
    line = std::move(m_lines->waiting.front());
    m_lines->waiting.pop_front();
    return true;
}

} // namespace MMOnline
