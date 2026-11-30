// Byte-level BPE regression tests that need no model: a tiny vocabulary is written to a temp dir.

#include "../src/engine.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

using cactus::engine::BPETokenizer;

namespace {

int failures = 0;

void check(bool ok, const std::string& name) {
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
    if (!ok) failures++;
}

std::string hex(const std::string& s) {
    std::string out;
    char buf[4];
    for (unsigned char c : s) { snprintf(buf, sizeof buf, "%02X ", c); out += buf; }
    return out;
}

}  // namespace

int main() {
    char dir_template[] = "/tmp/cactus_test_bpe_XXXXXX";
    const char* dir = mkdtemp(dir_template);
    if (!dir) { std::cerr << "mkdtemp failed\n"; return 1; }
    const std::string vocab_path = std::string(dir) + "/vocab.txt";
    const std::string merges_path = std::string(dir) + "/merges.txt";

    // GPT-2 byte-level forms: E4 -> U+00E4 "ä", B8 -> U+00B8 "¸", AD -> U+0143 "Ń" (0xAD is one of
    // the remapped bytes, not printed as itself). U+4E2D "中" is E4 B8 AD.
    {
        std::ofstream vocab(vocab_path);
        vocab << "a\n"                     // 0
              << "\xC3\xA4\n"              // 1  ä  (byte E4)
              << "\xC2\xB8\n"              // 2  ¸  (byte B8)
              << "\xC5\x83\n"              // 3  Ń  (byte AD)
              << "\xC3\xA4\xC2\xB8\n"      // 4  ä¸
              << "\xC3\xA4\xC2\xB8\xC5\x83\n";  // 5  ä¸Ń = 中
        std::ofstream merges(merges_path);
        merges << "#version: 0.2\n"
               << "\xC3\xA4 \xC2\xB8\n"
               << "\xC3\xA4\xC2\xB8 \xC5\x83\n";
    }

    BPETokenizer tok;
    check(tok.load_vocabulary_mmap(vocab_path, merges_path), "load tiny vocabulary");

    const std::string zhong = "\xE4\xB8\xAD";
    std::vector<uint32_t> ids = tok.encode(zhong);
    check(ids == std::vector<uint32_t>{5}, "encode U+4E2D to one token");

    std::string decoded = tok.decode({5});
    check(decoded == zhong, "decode U+4E2D (got " + hex(decoded) + ")");

    std::string soft_hyphen = tok.decode({3});
    check(soft_hyphen == "\xAD", "decode byte 0xAD alone (got " + hex(soft_hyphen) + ")");

    check(tok.decode({1, 2, 3}) == zhong, "decode U+4E2D byte by byte");
    check(tok.decode(tok.encode("a" + zhong + "a")) == "a" + zhong + "a", "round trip a中a");

    std::remove(vocab_path.c_str());
    std::remove(merges_path.c_str());
    rmdir(dir);

    std::cout << (failures ? "FAILED\n" : "all passed\n");
    return failures ? 1 : 0;
}
