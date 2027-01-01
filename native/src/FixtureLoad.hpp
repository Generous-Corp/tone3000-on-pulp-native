#pragma once

// Loading the capture fixture. One read of the file gives one byte buffer. That buffer is
// hashed and then decoded, so the digest in the evidence is the digest of exactly the
// samples that were played. The file is never opened twice, and a digest mismatch, a
// rate that differs from the device's, a truncated file or anything but stereo is refused
// before any sample is used.

#include <pulp/runtime/crypto.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace t3k {

struct LoadedFixture {
  std::vector<float> left, right;
  std::string sha256;  // Of the bytes that were decoded.
  std::uint32_t sampleRate = 0;
  std::string error;  // Non-empty: refused.
  bool ok() const noexcept { return error.empty(); }
};

// Decode a RIFF WAVE buffer: stereo, 16/24/32-bit integer or 32-bit float PCM.
inline LoadedFixture decodeFixture(std::span<const std::uint8_t> bytes, std::uint32_t deviceRate,
                                   const std::string& requiredSha256 = {}) {
  LoadedFixture result;
  const auto refuse = [&](std::string message) {
    result.error = std::move(message);
    result.left.clear();
    result.right.clear();
    return result;
  };
  result.sha256 = pulp::runtime::sha256_hex(bytes.data(), bytes.size());
  if (!requiredSha256.empty() && requiredSha256 != result.sha256)
    return refuse("the fixture SHA-256 is " + result.sha256 + ", not the one required");
  const auto le16 = [&](std::size_t at) { return static_cast<std::uint32_t>(bytes[at] | bytes[at + 1] << 8); };
  const auto le32 = [&](std::size_t at) {
    return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8 |
           static_cast<std::uint32_t>(bytes[at + 2]) << 16 | static_cast<std::uint32_t>(bytes[at + 3]) << 24;
  };
  if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) || std::memcmp(bytes.data() + 8, "WAVE", 4))
    return refuse("the fixture is not a RIFF WAVE file");
  std::size_t position = 12;
  bool haveFormat = false;
  std::uint32_t code = 0, channels = 0, rate = 0, bits = 0, align = 0;
  std::size_t dataAt = 0, dataSize = 0;
  bool haveData = false;
  while (position + 8 <= bytes.size()) {
    const auto size = static_cast<std::size_t>(le32(position + 4));
    const auto body = position + 8;
    if (size > bytes.size() - body) return refuse("the fixture is truncated");
    if (!std::memcmp(bytes.data() + position, "fmt ", 4)) {
      if (size < 16) return refuse("the fixture's format chunk is too short");
      code = le16(body);
      channels = le16(body + 2);
      rate = le32(body + 4);
      align = le16(body + 12);
      bits = le16(body + 14);
      if (code == 0xFFFE && size >= 26) code = le16(body + 24);
      haveFormat = true;
    } else if (!std::memcmp(bytes.data() + position, "data", 4)) {
      dataAt = body;
      dataSize = size;
      haveData = true;
    }
    position = body + size + (size & 1);
  }
  if (!haveFormat || !haveData) return refuse("the fixture lacks a format or data chunk");
  if (channels != 2) return refuse("the fixture must be stereo, not " + std::to_string(channels) + " channel(s)");
  if (rate != deviceRate)
    return refuse("the fixture is " + std::to_string(rate) + " Hz but the device runs at " +
                  std::to_string(deviceRate) + " Hz. Convert it first");
  const bool integer = code == 1 && (bits == 16 || bits == 24 || bits == 32);
  const bool floating = code == 3 && bits == 32;
  if (!integer && !floating) return refuse("unsupported sample format");
  const std::size_t width = bits / 8;
  if (align != width * 2 || dataSize % align) return refuse("the fixture's data is not whole stereo frames");
  const std::size_t frames = dataSize / align;
  if (!frames) return refuse("the fixture has no audio");
  result.sampleRate = rate;
  result.left.resize(frames);
  result.right.resize(frames);
  for (std::size_t n = 0; n < frames; ++n)
    for (std::size_t channel = 0; channel < 2; ++channel) {
      const auto at = dataAt + (n * 2 + channel) * width;
      float value;
      if (floating) {
        const auto raw = le32(at);
        std::memcpy(&value, &raw, sizeof value);
      } else if (bits == 16) {
        value = static_cast<float>(static_cast<std::int16_t>(le16(at))) / 32768.0f;
      } else if (bits == 24) {
        auto raw = static_cast<std::int32_t>(le16(at) | static_cast<std::uint32_t>(bytes[at + 2]) << 16);
        if (raw & 0x800000) raw -= 0x1000000;
        value = static_cast<float>(raw) / 8388608.0f;
      } else {
        value = static_cast<float>(static_cast<double>(static_cast<std::int32_t>(le32(at))) / 2147483648.0);
      }
      if (!std::isfinite(value)) return refuse("the fixture holds a non-finite sample");
      (channel ? result.right : result.left)[n] = value;
    }
  return result;
}

// One read into one checked buffer, then hash and decode that buffer.
inline LoadedFixture loadFixtureFile(const std::filesystem::path& path, std::uint32_t deviceRate,
                                     const std::string& requiredSha256 = {}) {
  LoadedFixture refused;
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  constexpr std::uintmax_t limit = 256u << 20;
  if (error || !size || size > limit) {
    refused.error = "cannot read the fixture";
    return refused;
  }
  std::ifstream file(path, std::ios::binary);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  // A complete read of the size we saw, with nothing after it: a file that changed while it was read is refused.
  if (!file || static_cast<std::size_t>(file.gcount()) != bytes.size() || file.peek() != std::ifstream::traits_type::eof()) {
    refused.error = "the fixture could not be read completely, or changed while it was read";
    return refused;
  }
  return decodeFixture(bytes, deviceRate, requiredSha256);
}

}  // namespace t3k
