#pragma once

#include <deque>
#include <memory>
#include <mutex>
#include <string>

namespace MMOnline {

// The lines that are typed in the terminal of the server. A thread reads them, because
// a Windows console cannot be polled like a socket.
class Terminal {
  public:
    void Start();
    // The next typed line. False when there is none.
    bool TakeLine(std::string& line);

  private:
    // Shared with the thread, which still waits for input when the server stops.
    struct Lines {
        std::mutex mutex;
        std::deque<std::string> waiting;
    };
    static void Read(std::shared_ptr<Lines> lines);

    std::shared_ptr<Lines> m_lines;
};

} // namespace MMOnline
