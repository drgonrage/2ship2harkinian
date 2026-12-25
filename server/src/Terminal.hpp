#pragma once

#include <string>

namespace MMOnline {

// Writes to the output of the server. In a terminal the line goes above the prompt, and
// what was typed so far stays.
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void Log(const char* format, ...);

// The lines that are typed in the terminal of the server, or come through a pipe. A
// thread reads them, because a pipe of Windows cannot be polled like a socket.
class Terminal {
  public:
    void Start();
    // Takes the prompt away and gives the terminal back as it was.
    void Stop();
    // The next typed line. False when there is none.
    bool TakeLine(std::string& line);
};

} // namespace MMOnline
