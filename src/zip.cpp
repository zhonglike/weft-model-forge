#include "wmf/zip.hpp"
#include "wmf/hash.hpp"
#include <cstring>
#include <fstream>

namespace wmf {
namespace {

void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); }
void put32(std::vector<uint8_t>& v, uint32_t x) { put16(v, uint16_t(x)); put16(v, uint16_t(x >> 16)); }
uint16_t get16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
uint32_t get32(const uint8_t* p) { return uint32_t(get16(p)) | (uint32_t(get16(p + 2)) << 16); }

std::vector<uint8_t> read_file(const std::string& path, bool& ok) {
  ok = false;
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (f.bad()) return {};
  ok = true;
  return data;
}

}  // namespace

Error zip_write(const std::string& path, const std::map<std::string, std::vector<uint8_t>>& entries) {
  std::vector<uint8_t> out;
  struct Central { std::string name; uint32_t crc, size, offset; };
  std::vector<Central> centrals;
  for (const auto& [name, data] : entries) {
    Central c{name, crc32(data.data(), data.size()), uint32_t(data.size()), uint32_t(out.size())};
    put32(out, 0x04034b50);
    put16(out, 20); put16(out, 0); put16(out, 0);  // version, flags, method=stored
    put16(out, 0); put16(out, 0x21);               // fixed time/date 1980-01-01
    put32(out, c.crc); put32(out, c.size); put32(out, c.size);
    put16(out, uint16_t(name.size())); put16(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), data.begin(), data.end());
    centrals.push_back(c);
  }
  uint32_t cd_offset = uint32_t(out.size());
  for (const auto& c : centrals) {
    put32(out, 0x02014b50);
    put16(out, 20); put16(out, 20); put16(out, 0); put16(out, 0);
    put16(out, 0); put16(out, 0x21);
    put32(out, c.crc); put32(out, c.size); put32(out, c.size);
    put16(out, uint16_t(c.name.size()));
    put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0);
    put32(out, 0); put32(out, c.offset);
    out.insert(out.end(), c.name.begin(), c.name.end());
  }
  uint32_t cd_size = uint32_t(out.size()) - cd_offset;
  put32(out, 0x06054b50);
  put16(out, 0); put16(out, 0);
  put16(out, uint16_t(centrals.size())); put16(out, uint16_t(centrals.size()));
  put32(out, cd_size); put32(out, cd_offset); put16(out, 0);

  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return {ErrorCode::IoError, "cannot open for write: " + path};
  f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
  f.flush();
  if (!f) return {ErrorCode::IoError, "short write: " + path};
  return {};
}

Result<std::map<std::string, std::vector<uint8_t>>> zip_read(const std::string& path) {
  Result<std::map<std::string, std::vector<uint8_t>>> r;
  bool ok = false;
  auto data = read_file(path, ok);
  if (!ok) { r.error = {ErrorCode::IoError, "cannot open: " + path}; return r; }
  if (data.size() < 22) { r.error = {ErrorCode::CorruptData, "zip too small"}; return r; }
  // Find EOCD
  size_t eocd = SIZE_MAX;
  for (size_t i = data.size() - 22 + 1; i-- > 0;) {
    if (get32(&data[i]) == 0x06054b50) { eocd = i; break; }
  }
  if (eocd == SIZE_MAX) { r.error = {ErrorCode::CorruptData, "zip EOCD not found"}; return r; }
  uint16_t count = get16(&data[eocd + 10]);
  uint32_t cd_offset = get32(&data[eocd + 16]);
  std::map<std::string, std::vector<uint8_t>> entries;
  size_t p = cd_offset;
  for (uint16_t i = 0; i < count; ++i) {
    if (p + 46 > data.size() || get32(&data[p]) != 0x02014b50) {
      r.error = {ErrorCode::CorruptData, "zip central directory corrupt"}; return r;
    }
    uint16_t method = get16(&data[p + 10]);
    uint32_t crc = get32(&data[p + 16]);
    uint32_t size = get32(&data[p + 20]);
    uint16_t name_len = get16(&data[p + 28]);
    uint16_t extra_len = get16(&data[p + 30]);
    uint16_t comment_len = get16(&data[p + 32]);
    uint32_t offset = get32(&data[p + 42]);
    if (p + 46 + name_len > data.size()) { r.error = {ErrorCode::CorruptData, "zip name overflow"}; return r; }
    std::string name(reinterpret_cast<const char*>(&data[p + 46]), name_len);
    if (method != 0) { r.error = {ErrorCode::CorruptData, "unsupported zip method for " + name}; return r; }
    if (offset + 30 > data.size() || get32(&data[offset]) != 0x04034b50) {
      r.error = {ErrorCode::CorruptData, "zip local header corrupt for " + name}; return r;
    }
    uint16_t ln = get16(&data[offset + 26]);
    uint16_t le = get16(&data[offset + 28]);
    size_t start = offset + 30 + ln + le;
    if (start + size > data.size()) { r.error = {ErrorCode::CorruptData, "zip entry overflow: " + name}; return r; }
    std::vector<uint8_t> entry(data.begin() + start, data.begin() + start + size);
    if (crc32(entry.data(), entry.size()) != crc) {
      r.error = {ErrorCode::CorruptData, "zip CRC mismatch: " + name}; return r;
    }
    entries[name] = std::move(entry);
    p += 46 + name_len + extra_len + comment_len;
  }
  r.value = std::move(entries);
  return r;
}

}  // namespace wmf
