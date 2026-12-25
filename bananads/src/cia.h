// cia.h: the DSi ROM inside a .cia (DSiWare from the 3DS's eShop), found by emu.cpp's ROM loader and its host test.
#pragma once
#include <cstddef>
#include <cstdint>

namespace bananads {

// A .cia is how the 3DS's eShop shipped DSiWare: certificates, a ticket, the title's metadata (TMD) and the content,
// the DSi ROM itself. A content the TMD marks encrypted (type bit 0) needs the 3DS's common key to read: not here.
struct CiaContent {
    size_t off = 0, len = 0;
    bool encrypted = false;
    const uint8_t* tmd = nullptr;  // the TMD's signed part (signature type, signature, header, records)
    size_t tmd_len = 0;
};
// true and the content's place in d[0..n) when d is a .cia whose every offset lies inside it
bool cia_parse(const uint8_t* d, size_t n, CiaContent& c);

}  // namespace bananads
