#pragma once
#include <string>
#include <string_view>

namespace mcc::mcp {

inline std::string base64_encode(std::string_view in) {
  static constexpr char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  std::size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    unsigned n = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8 | (unsigned char)in[i + 2];
    out += tbl[n >> 18 & 63]; out += tbl[n >> 12 & 63]; out += tbl[n >> 6 & 63]; out += tbl[n & 63];
  }
  if (i + 1 == in.size()) {
    unsigned n = (unsigned char)in[i] << 16;
    out += tbl[n >> 18 & 63]; out += tbl[n >> 12 & 63]; out += "==";
  } else if (i + 2 == in.size()) {
    unsigned n = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8;
    out += tbl[n >> 18 & 63]; out += tbl[n >> 12 & 63]; out += tbl[n >> 6 & 63]; out += '=';
  }
  return out;
}

}  // namespace mcc::mcp
