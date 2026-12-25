#include "Terminal.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <conio.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {
constexpr size_t MAX_LINE = 4096;
constexpr size_t MAX_WAITING = 64;
constexpr const char* PROMPT = "command: ";

struct State {
    std::mutex mutex;
    std::deque<std::string> waiting;
    std::string typed;
    bool tooLong = false;
    // Input and output are a terminal. Then this program shows what is typed, because a
    // line of the log would otherwise break it apart.
    bool isTerminal = false;
    bool isRunning = false;
    bool isPromptShown = false;
    // Inside of an arrow or function key: 1 after Escape, 2 until its last letter.
    int keySequence = 0;
#ifndef _WIN32
    bool hasSavedMode = false;
    termios savedMode{};
#endif
};

// Never freed: the thread still waits for input when the server ends.
State& Get() {
    static State* state = new State;
    return *state;
}

size_t TerminalWidth() {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        return (size_t)(info.srWindow.Right - info.srWindow.Left + 1);
    }
#else
    winsize size{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) {
        return size.ws_col;
    }
#endif
    return 80;
}

// A server that a shell runs in the background (&) must leave the terminal alone.
bool IsInForeground() {
#ifdef _WIN32
    return true;
#else
    // -1: a terminal without such groups, which has no background.
    const pid_t group = tcgetpgrp(STDIN_FILENO);
    return group == -1 || group == getpgrp();
#endif
}

bool IsStartOfCharacter(char c) {
    return ((unsigned char)c & 0xC0) != 0x80;
}

void ErasePrompt(State& state) {
    if (state.isPromptShown) {
        state.isPromptShown = false;
        printf("\r%*s\r", (int)TerminalWidth() - 1, "");
    }
}

void DrawPrompt(State& state) {
    if (!state.isTerminal || !state.isRunning || !IsInForeground()) {
        return;
    }
    ErasePrompt(state);
    // The end of a text that is too long for one row.
    const size_t width = TerminalWidth();
    const size_t used = std::string(PROMPT).size() + 1;
    size_t start = state.typed.size();
    for (size_t room = width > used ? width - used : 0; start > 0 && room > 0; room--) {
        do {
            start--;
        } while (start > 0 && !IsStartOfCharacter(state.typed[start]));
    }
    printf("%s%s", PROMPT, state.typed.c_str() + start);
    fflush(stdout);
    state.isPromptShown = true;
}

void EndLine(State& state) {
    if (!state.tooLong && state.waiting.size() < MAX_WAITING) {
        state.waiting.push_back(state.typed);
    }
    state.typed.clear();
    state.tooLong = false;
}

void AddByte(State& state, char byte) {
    if (state.typed.size() < MAX_LINE) {
        state.typed += byte;
    } else {
        state.tooLong = true;
    }
}

// One key, or one byte of a character.
void HandleKey(State& state, char key) {
    const unsigned char byte = (unsigned char)key;
    if (state.keySequence == 2) {
        state.keySequence = byte >= 0x40 && byte < 0x7F ? 0 : 2;
        return;
    }
    if (state.keySequence == 1) {
        state.keySequence = 0;
        if (key == '[' || key == 'O') {
            state.keySequence = 2;
            return;
        }
    }
    if (key == '\r' || key == '\n') {
        // The command stays readable above its reply.
        DrawPrompt(state);
        state.isPromptShown = false;
        printf("\n");
        EndLine(state);
    } else if (byte == 0x7F || byte == '\b') {
        while (!state.typed.empty() && !IsStartOfCharacter(state.typed.back())) {
            state.typed.pop_back();
        }
        if (!state.typed.empty()) {
            state.typed.pop_back();
        }
    } else if (byte == 0x15) { // Ctrl+U
        state.typed.clear();
    } else if (byte == 0x1B) {
        state.keySequence = 1;
    } else if (byte >= 0x20) {
        AddByte(state, key);
    }
}

// The terminal gives each key at once and does not show it itself.
void TakeKeys(State& state) {
#ifndef _WIN32
    if (!state.isTerminal || !IsInForeground()) {
        return;
    }
    termios mode{};
    if (tcgetattr(STDIN_FILENO, &mode) != 0 || !(mode.c_lflag & ICANON)) {
        return;
    }
    if (!state.hasSavedMode) {
        state.savedMode = mode;
        state.hasSavedMode = true;
    }
    mode.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    mode.c_cc[VMIN] = 1;
    mode.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &mode);
#endif
    DrawPrompt(state);
}

// Reads what is there, and waits when nothing is. 0 or less at the end of the input.
// Not through stdio: Windows would wait for a pending fgets when the server stops.
int ReadInput(State& state, char* buffer, size_t size) {
#ifdef _WIN32
    if (state.isTerminal) {
        // Not _getch alone: Ctrl+C does not stop the server while that waits.
        while (!_kbhit()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        int key = _getch();
        if (key == 0 || key == 0xE0) {
            _getch(); // the second half of an arrow or function key
            key = 0;
        }
        buffer[0] = key < 0x7F ? (char)key : 0;
        return 1;
    }
    DWORD got = 0;
    return ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, (DWORD)size, &got, nullptr) ? (int)got : -1;
#else
    while (true) {
        {
            std::lock_guard<std::mutex> lock(state.mutex);
            if (!state.isRunning) {
                return 0;
            }
            TakeKeys(state);
        }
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

void ReadLines() {
    State& state = Get();
    char buffer[512];
    int got;
    while ((got = ReadInput(state, buffer, sizeof(buffer))) > 0) {
        std::lock_guard<std::mutex> lock(state.mutex);
        for (int i = 0; i < got; i++) {
            if (state.isTerminal) {
                HandleKey(state, buffer[i]);
            } else if (buffer[i] == '\n') {
                EndLine(state);
            } else {
                AddByte(state, buffer[i]);
            }
        }
        DrawPrompt(state);
    }
}
} // namespace

namespace MMOnline {

void Log(const char* format, ...) {
    State& state = Get();
    std::lock_guard<std::mutex> lock(state.mutex);
    const bool hadPrompt = state.isPromptShown;
    ErasePrompt(state);
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    if (hadPrompt) {
        DrawPrompt(state);
    }
    fflush(stdout);
}

void Terminal::Start() {
#ifdef SIGTTIN
    // Without this the shell stops a server in the background as soon as it reads.
    std::signal(SIGTTIN, SIG_IGN);
#endif
    State& state = Get();
#ifdef _WIN32
    const bool isTerminal = _isatty(_fileno(stdin)) != 0 && _isatty(_fileno(stdout)) != 0;
#else
    const bool isTerminal = isatty(STDIN_FILENO) != 0 && isatty(STDOUT_FILENO) != 0;
#endif
    if (isTerminal) {
        Log("Type /help and Enter for the commands, Ctrl+C to stop the server.\n");
    }
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.isTerminal = isTerminal;
        state.isRunning = true;
        TakeKeys(state);
    }
    std::thread(ReadLines).detach();
}

void Terminal::Stop() {
    State& state = Get();
    std::lock_guard<std::mutex> lock(state.mutex);
    ErasePrompt(state);
    state.isRunning = false;
#ifndef _WIN32
    if (state.hasSavedMode && IsInForeground()) {
        tcsetattr(STDIN_FILENO, TCSANOW, &state.savedMode);
    }
#endif
}

bool Terminal::TakeLine(std::string& line) {
    State& state = Get();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.waiting.empty()) {
        return false;
    }
    line = std::move(state.waiting.front());
    state.waiting.pop_front();
    return true;
}

} // namespace MMOnline
