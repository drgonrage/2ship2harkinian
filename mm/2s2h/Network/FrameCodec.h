#ifndef MM_NETWORK_FRAME_CODEC_H
#define MM_NETWORK_FRAME_CODEC_H

#include <cstdint>
#include <string>

#include <zlib.h>

// The frames of one connection, used by the game and by the server.
//
// A frame is a 4 byte little endian length, then that many bytes. When the top
// bit of the length is set, the bytes are compressed: a piece of one raw deflate
// stream that runs for the whole connection, so a message is compressed against
// the messages before it. Every update repeats most of the one before, so this
// is much smaller than compressing each message alone. Each piece ends with a
// sync flush, without its last 4 bytes (00 00 FF FF), as in WebSocket
// compression. Without the top bit the bytes are plain JSON text.
//
// The handshake is always plain, so a game or server of an older version can
// still read it and give the version error. Both sides accept both kinds.
class FrameCodec {
  public:
    static constexpr uint32_t COMPRESSED_BIT = 0x80000000u;
    static constexpr uint32_t MAX_FRAME = 4 * 1024 * 1024;

    FrameCodec();
    ~FrameCodec();
    FrameCodec(const FrameCodec&) = delete;
    FrameCodec& operator=(const FrameCodec&) = delete;

    // Starts both streams again. Call it for every new connection.
    void Reset();

    // Appends one frame with this text to out.
    void AppendFrame(std::string& out, const std::string& text, bool compress);

    enum class Result { Incomplete, Frame, Error };
    // Takes the next whole frame off the front of buffer and gives its text.
    // After Error the connection cannot go on.
    Result TakeFrame(std::string& buffer, std::string& text, std::string& error);

  private:
    z_stream m_deflate{};
    z_stream m_inflate{};
    bool m_deflateReady = false;
    bool m_inflateReady = false;
    bool m_failed = false;
};

#endif // MM_NETWORK_FRAME_CODEC_H
