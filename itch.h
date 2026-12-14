// nasdaq totalview-itch 5.0: decoding the messages that build a book
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace itch {

// every field is big endian
inline uint16_t u16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t u32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}
inline uint64_t u48(const uint8_t* p) { return uint64_t(u16(p)) << 32 | u32(p + 2); }
inline uint64_t u64(const uint8_t* p) { return uint64_t(u32(p)) << 32 | u32(p + 4); }

// stock symbols are 8 bytes, padded with spaces
inline std::string stock(const uint8_t* p) {
    std::string s(reinterpret_cast<const char*>(p), 8);
    s.erase(s.find_last_not_of(' ') + 1);
    return s;
}

// message length by type from the 5.0 spec, 0 for a type it doesn't list
inline size_t length(char type) {
    switch (type) {
    case 'S': return 12;
    case 'R': return 39;
    case 'H': return 25;
    case 'Y': return 20;
    case 'L': return 26;
    case 'V': return 35;
    case 'W': return 12;
    case 'K': return 28;
    case 'J': return 35;
    case 'h': return 21;
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    case 'P': return 44;
    case 'Q': return 40;
    case 'B': return 19;
    case 'I': return 50;
    case 'N': return 20;
    case 'O': return 48;
    default: return 0;
    }
}

struct Msg {
    char type = 0;
    uint16_t locate = 0;
    uint64_t ns = 0;       // since midnight, eastern time
    uint64_t ref = 0;      // order reference number; for U the order being replaced
    uint64_t new_ref = 0;  // U
    uint64_t shares = 0;
    uint32_t price = 0;    // dollars * 10,000
    char side = 0;         // A, F, P: 'B' or 'S'
    char code = 0;         // S: event code; C: printable 'Y' or 'N'; H: trading state
};

// one message without its 2 byte frame; false if it is shorter than its type needs
inline bool decode(const uint8_t* p, size_t n, Msg& m) {
    if (n < 11) return false;
    m = Msg{};
    m.type = char(p[0]);
    if (size_t want = length(m.type); want && n < want) return false;
    m.locate = u16(p + 1);
    m.ns = u48(p + 5);
    switch (m.type) {
    case 'S': m.code = char(p[11]); break;
    case 'H': m.code = char(p[19]); break;
    case 'A':
    case 'F':
    case 'P':
        m.ref = u64(p + 11);
        m.side = char(p[19]);
        m.shares = u32(p + 20);
        m.price = u32(p + 32);
        break;
    case 'E':
    case 'X':
        m.ref = u64(p + 11);
        m.shares = u32(p + 19);
        break;
    case 'C':
        m.ref = u64(p + 11);
        m.shares = u32(p + 19);
        m.code = char(p[31]);
        m.price = u32(p + 32);
        break;
    case 'D': m.ref = u64(p + 11); break;
    case 'U':
        m.ref = u64(p + 11);
        m.new_ref = u64(p + 19);
        m.shares = u32(p + 27);
        m.price = u32(p + 31);
        break;
    case 'Q':
        m.shares = u64(p + 11);
        m.price = u32(p + 27);
        break;
    default: break;
    }
    return true;
}

// walks a buffer of framed messages: a 2 byte length, then the message
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    // the next message's bytes, or nullptr at the end or on a truncated frame
    const uint8_t* next(size_t& n) {
        if (end - p < 2) return nullptr;
        n = u16(p);
        if (size_t(end - p) < 2 + n) return nullptr;
        const uint8_t* m = p + 2;
        p += 2 + n;
        return m;
    }
};

}  // namespace itch
