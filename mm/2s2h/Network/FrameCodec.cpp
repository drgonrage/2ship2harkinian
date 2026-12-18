#include "FrameCodec.h"

namespace {
// The end of a sync flush. It is left out on the wire and added back here.
constexpr unsigned char SYNC_TAIL[4] = { 0x00, 0x00, 0xFF, 0xFF };
constexpr size_t CHUNK = 16 * 1024;

void AppendLength(std::string& out, uint32_t length) {
    out.push_back((char)(length & 0xFF));
    out.push_back((char)((length >> 8) & 0xFF));
    out.push_back((char)((length >> 16) & 0xFF));
    out.push_back((char)((length >> 24) & 0xFF));
}

uint32_t ReadLength(const unsigned char* data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}
} // namespace

FrameCodec::FrameCodec() {
    Reset();
}

FrameCodec::~FrameCodec() {
    if (m_deflateReady) {
        deflateEnd(&m_deflate);
    }
    if (m_inflateReady) {
        inflateEnd(&m_inflate);
    }
}

void FrameCodec::Reset() {
    if (m_deflateReady) {
        deflateEnd(&m_deflate);
    }
    if (m_inflateReady) {
        inflateEnd(&m_inflate);
    }
    m_deflate = z_stream{};
    m_inflate = z_stream{};
    // Negative window bits: raw deflate, without the zlib header and checksum.
    m_deflateReady = deflateInit2(&m_deflate, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK;
    m_inflateReady = inflateInit2(&m_inflate, -15) == Z_OK;
    m_failed = !m_deflateReady;
}

void FrameCodec::AppendFrame(std::string& out, const std::string& text, bool compress) {
    if (compress && !m_failed) {
        std::string packed;
        m_deflate.next_in = (Bytef*)text.data();
        m_deflate.avail_in = (uInt)text.size();
        do {
            size_t used = packed.size();
            packed.resize(used + CHUNK);
            m_deflate.next_out = (Bytef*)&packed[used];
            m_deflate.avail_out = (uInt)CHUNK;
            if (deflate(&m_deflate, Z_SYNC_FLUSH) == Z_STREAM_ERROR) {
                // The stream is broken. Send plain text from now on. The
                // other side only uses its stream for compressed frames.
                m_failed = true;
                break;
            }
            packed.resize(used + CHUNK - m_deflate.avail_out);
        } while (m_deflate.avail_out == 0);

        if (!m_failed && packed.size() >= 4 && packed.compare(packed.size() - 4, 4, (const char*)SYNC_TAIL, 4) == 0) {
            packed.resize(packed.size() - 4);
            AppendLength(out, (uint32_t)packed.size() | COMPRESSED_BIT);
            out += packed;
            return;
        }
        // Without the usual end the frame cannot be sent compressed. Later
        // frames would depend on this one, so stop compressing.
        m_failed = true;
    }

    AppendLength(out, (uint32_t)text.size());
    out += text;
}

FrameCodec::Result FrameCodec::TakeFrame(std::string& buffer, std::string& text, std::string& error) {
    if (buffer.size() < 4) {
        return Result::Incomplete;
    }

    uint32_t header = ReadLength(reinterpret_cast<const unsigned char*>(buffer.data()));
    bool compressed = (header & COMPRESSED_BIT) != 0;
    uint32_t length = header & ~COMPRESSED_BIT;
    if (length > MAX_FRAME || (!compressed && length == 0)) {
        error = "bad frame length";
        return Result::Error;
    }
    if (buffer.size() < (size_t)length + 4) {
        return Result::Incomplete;
    }

    if (!compressed) {
        text = buffer.substr(4, length);
        buffer.erase(0, (size_t)length + 4);
        return Result::Frame;
    }

    if (!m_inflateReady) {
        error = "cannot decompress";
        return Result::Error;
    }

    std::string packed = buffer.substr(4, length);
    buffer.erase(0, (size_t)length + 4);
    packed.append((const char*)SYNC_TAIL, 4);

    text.clear();
    m_inflate.next_in = (Bytef*)packed.data();
    m_inflate.avail_in = (uInt)packed.size();
    do {
        size_t used = text.size();
        if (used > MAX_FRAME) {
            error = "frame too large";
            return Result::Error;
        }
        text.resize(used + CHUNK);
        m_inflate.next_out = (Bytef*)&text[used];
        m_inflate.avail_out = (uInt)CHUNK;
        int status = inflate(&m_inflate, Z_SYNC_FLUSH);
        if (status != Z_OK && status != Z_BUF_ERROR) {
            error = "bad compressed frame";
            return Result::Error;
        }
        bool stuck = status == Z_BUF_ERROR && m_inflate.avail_out > 0;
        text.resize(used + CHUNK - m_inflate.avail_out);
        if (stuck) {
            break; // no more output from this input
        }
    } while (m_inflate.avail_in > 0 || m_inflate.avail_out == 0);

    return Result::Frame;
}
