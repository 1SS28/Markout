// splits a day of the nasdaq itch 5.0 feed into one file per stock
//   gzip -dc data/07302019.NASDAQ_ITCH50.gz | ./extract data AAPL MSFT ...
// an output keeps the feed's framing and also gets the system events, so it replays on its own
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

#include "itch.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: extract <dir> <symbol>... < itch50 stream\n");
        return 1;
    }
    std::string dir = argv[1];
    std::vector<std::string> want(argv + 2, argv + argc);
    std::vector<FILE*> out;
    for (const std::string& s : want) {
        std::string path = dir + "/" + s + ".itch";
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::perror(path.c_str());
            return 1;
        }
        std::setvbuf(f, nullptr, _IOFBF, 1 << 20);
        out.push_back(f);
    }

    std::vector<int> route(65536, -1);
    std::vector<uint64_t> count(65536, 0);
    std::vector<std::string> name(65536);
    uint64_t total = 0, bad = 0;
    std::vector<uint8_t> buf(1 << 24);
    size_t have = 0;
    for (;;) {
        size_t got = std::fread(buf.data() + have, 1, buf.size() - have, stdin);
        have += got;
        itch::Reader r{buf.data(), buf.data() + have};
        size_t n;
        while (const uint8_t* m = r.next(n)) {
            if (n < 3) {
                ++bad;
                continue;
            }
            char t = char(m[0]);
            uint16_t loc = itch::u16(m + 1);
            if (size_t want_n = itch::length(t); want_n && want_n != n) ++bad;
            ++total;
            ++count[loc];
            if (t == 'R' && n >= 19) {
                name[loc] = itch::stock(m + 11);
                for (size_t i = 0; i < want.size(); ++i)
                    if (want[i] == name[loc]) route[loc] = int(i);
            }
            const uint8_t* frame = m - 2;
            if (t == 'S')
                for (FILE* f : out) std::fwrite(frame, 1, 2 + n, f);
            else if (route[loc] >= 0)
                std::fwrite(frame, 1, 2 + n, out[size_t(route[loc])]);
        }
        size_t used = size_t(r.p - buf.data());
        std::memmove(buf.data(), buf.data() + used, have - used);
        have -= used;
        if (got == 0) break;
    }
    for (FILE* f : out) std::fclose(f);

    std::fprintf(stderr, "%llu messages, %llu with a bad length, %zu bytes left over\n", (unsigned long long)total,
                 (unsigned long long)bad, have);
    std::vector<int> order(65536);
    std::iota(order.begin(), order.end(), 0);
    std::partial_sort(order.begin(), order.begin() + 30, order.end(), [&](int a, int b) { return count[a] > count[b]; });
    std::fprintf(stderr, "busiest stocks:\n");
    for (int i = 0; i < 30; ++i)
        if (order[i] != 0)
            std::fprintf(stderr, "  %-8s %llu\n", name[order[i]].c_str(), (unsigned long long)count[order[i]]);
    for (size_t i = 0; i < want.size(); ++i) {
        auto it = std::find(route.begin(), route.end(), int(i));
        std::fprintf(stderr, "%s: %llu messages\n", want[i].c_str(),
                     it == route.end() ? 0ull : (unsigned long long)count[size_t(it - route.begin())]);
    }
    return 0;
}
