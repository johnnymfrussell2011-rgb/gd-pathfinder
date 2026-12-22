#pragma once
// Minimal writer for the newer binary replay format, .gdr2
// (layout: https://github.com/maxnut/GDReplayFormat). Whole numbers are
// varints, float/double are big endian, inputs are packed frame deltas.

#include <bit>
#include <cstdint>
#include <string>
#include <vector>
#include "gdr.hpp"

namespace pf::gdr {

inline std::vector<uint8_t> toGdr2(Replay const& r, int botVersion) {
    std::vector<uint8_t> o;
    auto num = [&](uint64_t v) {
        while (v > 0x7f) { o.push_back(static_cast<uint8_t>(v & 0x7f) | 0x80); v >>= 7; }
        o.push_back(static_cast<uint8_t>(v));
    };
    auto str = [&](std::string const& s) { num(s.size()); o.insert(o.end(), s.begin(), s.end()); };

    for (char c : {'G', 'D', 'R'}) o.push_back(static_cast<uint8_t>(c));
    num(2);          // format version
    str("");         // no input extension
    str(r.author);
    str(r.description);
    detail::be(o, std::bit_cast<uint32_t>(r.duration), 4);
    num(22091);      // game version
    detail::be(o, std::bit_cast<uint64_t>(static_cast<double>(r.framerate)), 8);
    num(static_cast<uint32_t>(r.seed));
    num(static_cast<uint32_t>(r.coins));
    num(r.ldm);
    num(0);          // platformer
    str(r.botName);
    num(static_cast<uint32_t>(botVersion));
    num(r.levelID);
    str(r.levelName);
    num(0);          // replay extension size
    num(0);          // deaths
    num(r.inputs.size());
    size_t p1 = 0;
    for (auto const& i : r.inputs) p1 += !i.player2;
    num(p1);
    for (bool second : {false, true}) {
        uint64_t prev = 0;
        for (auto const& i : r.inputs) {
            if (i.player2 != second) continue;
            uint64_t frame = static_cast<uint64_t>(i.frame);
            num((frame - prev) << 1 | static_cast<uint64_t>(i.down));
            prev = frame;
        }
    }
    return o;
}

} // namespace pf::gdr
