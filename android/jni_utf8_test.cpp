// Host test for jni_utf8.h. Built as test_jni_utf8 by cactus-engine/tests/CMakeLists.txt and run in CI
// (.github/workflows/cpp.yml); standalone: c++ -std=c++20 -Wall -Wextra -o /tmp/t android/jni_utf8_test.cpp && /tmp/t

#include "jni_utf8.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace cactus_jni_utf8;

static int failures = 0;

static std::string hex(const std::u16string& s) {
    std::string out;
    char buf[8];
    for (char16_t c : s) { snprintf(buf, sizeof buf, "%04X ", static_cast<unsigned>(c)); out += buf; }
    return out;
}

static void expect(const char* name, const std::u16string& got, const std::u16string& want) {
    if (got != want) {
        failures++;
        printf("FAIL %s\n  got:  %s\n  want: %s\n", name, hex(got).c_str(), hex(want).c_str());
    }
}

static void expect_bytes(const char* name, const std::string& got, const std::string& want) {
    if (got != want) {
        failures++;
        printf("FAIL %s\n", name);
    }
}

// Feeds the chunks one by one, as the token callback does, and joins what comes out.
static std::u16string stream(const std::vector<std::string>& chunks, std::vector<std::u16string>* pieces = nullptr) {
    StreamDecoder d;
    std::u16string all;
    for (const auto& c : chunks) {
        std::u16string p = d.push(c.c_str());
        if (pieces) pieces->push_back(p);
        all += p;
    }
    std::u16string tail = d.finish();
    if (pieces) pieces->push_back(tail);
    return all + tail;
}

int main() {
    // Whole strings.
    expect("ascii", utf8_to_utf16(std::string("H2O")), u"H2O");
    expect("subscript", utf8_to_utf16(std::string("CO\xE2\x82\x82")), u"CO₂");
    expect("romanian", utf8_to_utf16(std::string("\xC4\x83\xC8\x99\xC8\x9B")), u"ășț");
    expect("chinese", utf8_to_utf16(std::string("\xE4\xBD\xA0\xE5\xA5\xBD")), u"你好");
    expect("emoji", utf8_to_utf16(std::string("\xF0\x9F\x8C\xB1")), u"\U0001F331");

    // Invalid input becomes U+FFFD, one per maximal subpart, and never stops decoding.
    expect("stray continuation", utf8_to_utf16(std::string("a\x82" "b")), u"a�b");
    expect("truncated then ascii", utf8_to_utf16(std::string("\xE2\x82" "A")), u"�A");
    expect("truncated at end", utf8_to_utf16(std::string("x\xE2\x82")), u"x�");
    expect("overlong", utf8_to_utf16(std::string("\xC0\xAF")), u"��");
    expect("overlong 3-byte", utf8_to_utf16(std::string("\xE0\x80\xAF")), u"���");
    expect("surrogate", utf8_to_utf16(std::string("\xED\xA0\x80")), u"���");
    expect("above U+10FFFF", utf8_to_utf16(std::string("\xF4\x90\x80\x80")), u"����");
    expect("invalid lead", utf8_to_utf16(std::string("\xFF" "a")), u"�a");
    expect("CESU-8 pair", utf8_to_utf16(std::string("\xED\xA0\xBD\xED\xBC\xB1")),
           u"������");

    // Streaming: characters split across tokens come out whole with the completing token.
    {
        std::vector<std::u16string> pieces;
        expect("split subscript", stream({"CO", "\xE2\x82", "\x82", " is"}, &pieces), u"CO₂ is");
        expect("held piece empty", pieces[1], u"");
        expect("completing piece", pieces[2], u"₂");
    }
    expect("split byte by byte", stream({"\xF0", "\x9F", "\x8C", "\xB1"}), u"\U0001F331");
    expect("split emoji 2+2", stream({"a\xF0\x9F", "\x8C\xB1" "b"}), u"a\U0001F331b");
    expect("split romanian", stream({"\xC8", "\x99" "i \xC8", "\x9B"}), u"și ț");
    expect("split chinese", stream({"\xE4\xBD", "\xA0\xE5", "\xA5\xBD"}), u"你好");
    expect("tail left at end", stream({"ok", "\xE2\x82"}), u"ok�");
    expect("broken split", stream({"\xE2\x82", "A"}), u"�A");
    expect("empty tokens", stream({"", "a", ""}), u"a");
    {
        StreamDecoder d;
        expect("null token", d.push(nullptr), u"");
    }

    // UTF-16 to UTF-8 (Java strings going into the engine).
    expect_bytes("to utf8 emoji", utf16_to_utf8(u"\U0001F331", 2), "\xF0\x9F\x8C\xB1");
    expect_bytes("to utf8 mixed", utf16_to_utf8(u"H₂O ă 你", 7), "H\xE2\x82\x82O \xC4\x83 \xE4\xBD\xA0");
    expect_bytes("to utf8 lone high", utf16_to_utf8(u"a\xD83C" "b", 3), "a\xEF\xBF\xBD" "b");
    expect_bytes("to utf8 lone low", utf16_to_utf8(u"\xDF31", 1), "\xEF\xBF\xBD");
    expect_bytes("to utf8 nul", utf16_to_utf8(u"a\0b", 3), std::string("a\0b", 3));

    // Round trip of every scalar value.
    for (uint32_t cp = 1; cp <= 0x10FFFF; cp++) {
        if (cp >= 0xD800 && cp <= 0xDFFF) continue;
        std::u16string u;
        append_code_point(u, cp);
        std::string b = utf16_to_utf8(u.data(), u.size());
        if (utf8_to_utf16(b) != u) { failures++; printf("FAIL round trip U+%X\n", cp); break; }
    }

    printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
