#include "export/step_writer.hpp"

#include <windows.h>

#include <cmath>
#include <format>

namespace mcc::exporter {

Id StepWriter::add(std::string_view entity, std::string_view args) {
  Id id = next_++;
  data_ += std::format("#{}={}({});\n", id, entity, args);
  return id;
}

std::string StepWriter::str(std::string_view s) {
  std::string out = "'";
  std::wstring w;
  if (!s.empty()) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    w.resize(n);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  }
  std::string ext;  // pending non-ASCII run, encoded as \X2\HHHH...\X0\ (UTF-16)
  auto flush = [&] {
    if (!ext.empty()) out += "\\X2\\" + ext + "\\X0\\";
    ext.clear();
  };
  for (wchar_t c : w) {
    if (c >= 0x20 && c < 0x7F) {
      flush();
      if (c == L'\'') out += "''";
      else if (c == L'\\') out += "\\\\";
      else out += char(c);
    } else if (c == L'\n' || c == L'\r' || c == L'\t') {
      flush();
      out += ' ';
    } else {
      ext += std::format("{:04X}", unsigned(c));
    }
  }
  flush();
  return out + "'";
}

std::string StepWriter::real(double v) {
  if (std::abs(v) < 1e-9) return "0.";
  std::string s = std::format("{:.6f}", v);
  while (!s.empty() && s.back() == '0') s.pop_back();  // keep the '.'
  if (s == "-0.") s = "0.";
  if (s == "0." || s == "-0.") s = std::format("{:.6E}", v);  // tiny but non-zero: keep it
  return s;
}

std::string StepWriter::list(const std::vector<std::string>& items) {
  std::string out = "(";
  for (std::size_t i = 0; i < items.size(); ++i) out += (i ? "," : "") + items[i];
  return out + ")";
}

std::string StepWriter::refs(const std::vector<Id>& ids) {
  std::vector<std::string> s;
  for (Id id : ids) s.push_back(ref(id));
  return list(s);
}

std::string StepWriter::reals(std::initializer_list<double> v) {
  std::vector<std::string> s;
  for (double d : v) s.push_back(real(d));
  return list(s);
}

std::string step_file(const std::string& data, const std::string& file_name, const std::string& timestamp,
                      const std::string& app_version) {
  return std::format(
      "ISO-10303-21;\n"
      "HEADER;\n"
      "FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');\n"
      "FILE_NAME({},{},(''),(''),{},{},'');\n"
      "FILE_SCHEMA(('IFC4'));\n"
      "ENDSEC;\n"
      "DATA;\n"
      "{}"
      "ENDSEC;\n"
      "END-ISO-10303-21;\n",
      StepWriter::str(file_name), StepWriter::str(timestamp), StepWriter::str("MCC BIM Studio " + app_version),
      StepWriter::str("MCC BIM Studio"), data);
}

std::string ifc_guid(std::string_view seed) {
  // 128 bits from two FNV-1a 64-bit hashes with different offsets.
  auto fnv = [&](std::uint64_t h) {
    for (unsigned char c : seed) {
      h ^= c;
      h *= 0x100000001b3ULL;
    }
    // final avalanche (splitmix64)
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27; h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return h;
  };
  std::uint64_t hi = fnv(0xcbf29ce484222325ULL), lo = fnv(0x84222325cbf29ce4ULL);
  static constexpr char kChars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$";
  // 22 chars: first holds 2 bits, the remaining 21 hold 6 bits each (2 + 126 = 128).
  std::string out(22, '0');
  auto bit = [&](int i) -> unsigned {  // i = 0 is the most significant bit
    return i < 64 ? unsigned(hi >> (63 - i)) & 1u : unsigned(lo >> (127 - i)) & 1u;
  };
  out[0] = kChars[(bit(0) << 1) | bit(1)];
  for (int c = 1; c < 22; ++c) {
    unsigned v = 0;
    for (int b = 0; b < 6; ++b) v = (v << 1) | bit(2 + (c - 1) * 6 + b);
    out[c] = kChars[v];
  }
  return out;
}

}  // namespace mcc::exporter
