#include "wav.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>

#include <filesystem>

namespace hfc::testing {

bool readWav(const std::string& path, std::vector<float>& out, double& rate, std::string& error) {
  std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
  if (!f) return error = "cannot open", false;
  std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto u32 = [&](std::size_t i) {
    return static_cast<uint32_t>(static_cast<unsigned char>(b[i]) | static_cast<unsigned char>(b[i + 1]) << 8 |
                                 static_cast<unsigned char>(b[i + 2]) << 16 | static_cast<uint32_t>(static_cast<unsigned char>(b[i + 3])) << 24);
  };
  auto u16 = [&](std::size_t i) { return static_cast<uint16_t>(static_cast<unsigned char>(b[i]) | static_cast<unsigned char>(b[i + 1]) << 8); };
  if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0)
    return error = "not a WAV file", false;
  int channels = 0, bits = 0;
  for (std::size_t i = 12; i + 8 <= b.size();) {
    const uint32_t len = u32(i + 4);
    if (std::memcmp(b.data() + i, "fmt ", 4) == 0 && i + 24 <= b.size()) {
      if (u16(i + 8) != 1) return error = "not PCM", false;
      channels = u16(i + 10);
      rate = u32(i + 12);
      bits = u16(i + 22);
    } else if (std::memcmp(b.data() + i, "data", 4) == 0) {
      if (bits != 16 || channels < 1) return error = "not 16-bit PCM", false;
      const std::size_t frames = std::min<std::size_t>(len, b.size() - i - 8) / (2 * static_cast<std::size_t>(channels));
      out.resize(frames);
      for (std::size_t k = 0; k < frames; ++k) {
        float s = 0;
        for (int c = 0; c < channels; ++c)
          s += static_cast<float>(static_cast<int16_t>(u16(i + 8 + 2 * (k * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)))));
        out[k] = s / static_cast<float>(channels) / 32768.0f;
      }
      return true;
    }
    i += 8 + len + (len & 1);
  }
  return error = "no data", false;
}


}  // namespace hfc::testing
