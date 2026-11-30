#pragma once

// Conversions between standard UTF-8 (what the engine reads and writes) and UTF-16 (what Java
// strings hold). JNI's NewStringUTF / GetStringUTFChars use *modified* UTF-8 instead: NewStringUTF
// rejects 4-byte sequences (emoji and other non-BMP characters) and incomplete sequences (a
// character whose bytes are split across two streamed tokens), and CheckJNI aborts the process on
// either. GetStringUTFChars hands out surrogate pairs as two 3-byte sequences, which is not valid
// UTF-8 for the engine. These helpers have no JNI dependency so they can be tested on the host.

#include <cstddef>
#include <cstdint>
#include <string>

namespace cactus_jni_utf8 {

constexpr char16_t kReplacement = 0xFFFD;

inline void append_code_point(std::u16string& out, uint32_t cp) {
    if (cp >= 0x10000) {
        cp -= 0x10000;
        out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    } else {
        out.push_back(static_cast<char16_t>(cp));
    }
}

// Decodes UTF-8 bytes from `data` into `out` and returns how many bytes it consumed.
// Each maximal invalid subpart becomes one U+FFFD (the WHATWG / Unicode "best practice" rule).
// When `final` is false, a sequence that is valid so far but cut off by the end of the input is
// not consumed: the caller keeps those bytes (at most 3) and prepends them to the next chunk.
// When `final` is true, such a tail becomes U+FFFD and everything is consumed.
inline size_t utf8_to_utf16(const char* data, size_t len, bool final, std::u16string& out) {
    const auto* s = reinterpret_cast<const unsigned char*>(data);
    size_t i = 0;
    while (i < len) {
        unsigned char b = s[i];
        if (b < 0x80) {
            out.push_back(b);
            i++;
            continue;
        }

        int needed;
        uint32_t cp;
        unsigned char lower = 0x80, upper = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            needed = 1; cp = b & 0x1F;
        } else if (b >= 0xE0 && b <= 0xEF) {
            needed = 2; cp = b & 0x0F;
            if (b == 0xE0) lower = 0xA0;       // no overlong 3-byte forms
            if (b == 0xED) upper = 0x9F;       // no UTF-16 surrogates
        } else if (b >= 0xF0 && b <= 0xF4) {
            needed = 3; cp = b & 0x07;
            if (b == 0xF0) lower = 0x90;       // no overlong 4-byte forms
            if (b == 0xF4) upper = 0x8F;       // nothing above U+10FFFF
        } else {
            out.push_back(kReplacement);       // stray continuation byte or invalid lead byte
            i++;
            continue;
        }

        size_t j = i + 1;
        int seen = 0;
        bool bad = false;
        while (seen < needed) {
            if (j >= len) break;               // ran out of input mid-sequence
            unsigned char c = s[j];
            if (c < lower || c > upper) { bad = true; break; }
            lower = 0x80; upper = 0xBF;
            cp = (cp << 6) | (c & 0x3F);
            j++;
            seen++;
        }

        if (seen == needed) {
            append_code_point(out, cp);
            i = j;
        } else if (!bad && !final) {
            return i;                          // incomplete tail: leave it for the next chunk
        } else {
            out.push_back(kReplacement);       // the bytes so far are one invalid subpart
            i = j;                             // resume at the byte that broke the sequence
        }
    }
    return i;
}

inline std::u16string utf8_to_utf16(const std::string& s) {
    std::u16string out;
    utf8_to_utf16(s.data(), s.size(), true, out);
    return out;
}

// Encodes UTF-16 as standard UTF-8. An unpaired surrogate becomes U+FFFD.
inline std::string utf16_to_utf8(const char16_t* data, size_t len) {
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; i++) {
        uint32_t cp = data[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len && data[i + 1] >= 0xDC00 && data[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (data[i + 1] - 0xDC00);
            i++;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = kReplacement;
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

// Streams UTF-8 chunks (one per generated token) into UTF-16 pieces. A character split across
// chunks comes out whole with the chunk that completes it; `finish` flushes what is left.
class StreamDecoder {
public:
    std::u16string push(const char* chunk) {
        if (chunk) pending_.append(chunk);
        std::u16string out;
        size_t used = utf8_to_utf16(pending_.data(), pending_.size(), false, out);
        pending_.erase(0, used);
        return out;
    }

    std::u16string finish() {
        std::u16string out;
        utf8_to_utf16(pending_.data(), pending_.size(), true, out);
        pending_.clear();
        return out;
    }

    bool has_pending() const { return !pending_.empty(); }

private:
    std::string pending_;
};

}  // namespace cactus_jni_utf8
