#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace mt {

// Pure standard zlib/DEFLATE (stored blocks) + PNG chunk encoder. Zero external deps.
inline uint32_t crc32Png(const uint8_t* p, size_t n, uint32_t crc = 0xffffffffu) {
  static uint32_t tab[256] = {0};
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
      tab[i] = c;
    }
    init = true;
  }
  for (size_t i = 0; i < n; i++) crc = tab[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
  return crc;
}

inline void appendU32BE(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back((uint8_t)(v >> 24));
  out.push_back((uint8_t)(v >> 16));
  out.push_back((uint8_t)(v >> 8));
  out.push_back((uint8_t)v);
}

inline void appendChunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
  appendU32BE(out, (uint32_t)data.size());
  size_t start = out.size();
  for (int i = 0; i < 4; i++) out.push_back((uint8_t)type[i]);
  out.insert(out.end(), data.begin(), data.end());
  uint32_t crc = crc32Png(out.data() + start, 4 + data.size()) ^ 0xffffffffu;
  appendU32BE(out, crc);
}

inline std::vector<uint8_t> encodePngRgba(int w, int h, const uint8_t* rgba) {
  std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
  std::vector<uint8_t> ihdr;
  appendU32BE(ihdr, (uint32_t)w);
  appendU32BE(ihdr, (uint32_t)h);
  ihdr.push_back(8);  // bit depth
  ihdr.push_back(6);  // RGBA
  ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
  appendChunk(out, "IHDR", ihdr);

  // raw scanlines: filter byte 0 per row
  size_t stride = (size_t)w * 4 + 1;
  size_t rawSize = stride * (size_t)h;
  // zlib header (0x78 0x01) + stored blocks (<=65535 each) + adler32
  std::vector<uint8_t> z;
  z.reserve(rawSize + rawSize / 65535 * 5 + 16);
  z.push_back(0x78); z.push_back(0x01);
  uint32_t s1 = 1, s2 = 0;
  const uint8_t* rawBuf = rgba; // compute adler over filtered raw rows separately
  std::vector<uint8_t> filtered(rawSize);
  for (int y = 0; y < h; y++) {
    size_t off = (size_t)y * stride;
    filtered[off] = 0;
    memcpy(filtered.data() + off + 1, rgba + (size_t)y * w * 4, (size_t)w * 4);
  }
  (void)rawBuf;
  for (size_t i = 0; i < rawSize; i++) {
    s1 = (s1 + filtered[i]) % 65521;
    s2 = (s2 + s1) % 65521;
  }
  size_t pos = 0;
  bool first = true;
  while (pos < rawSize || first) {
    first = false;
    size_t chunk = rawSize - pos;
    if (chunk > 65535) chunk = 65535;
    bool last = (pos + chunk >= rawSize);
    z.push_back(last ? 1 : 0); // BFINAL, BTYPE=00
    uint16_t len = (uint16_t)chunk, nlen = (uint16_t)~len;
    z.push_back((uint8_t)(len & 0xff)); z.push_back((uint8_t)(len >> 8));
    z.push_back((uint8_t)(nlen & 0xff)); z.push_back((uint8_t)(nlen >> 8));
    z.insert(z.end(), filtered.begin() + pos, filtered.begin() + pos + chunk);
    pos += chunk;
  }
  uint32_t adler = (s2 << 16) | s1;
  appendU32BE(z, adler);
  appendChunk(out, "IDAT", z);
  appendChunk(out, "IEND", {});
  return out;
}

} // namespace mt
