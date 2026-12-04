#pragma once
// Minimal ISO 10303-21 (STEP physical file) writer for IFC.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mcc::exporter {

using Id = int;

class StepWriter {
 public:
  // Appends "#n=ENTITY(args);" and returns n.
  Id add(std::string_view entity, std::string_view args);
  const std::string& data() const { return data_; }
  int count() const { return next_ - 1; }

  // Attribute value helpers
  static std::string ref(Id id) { return "#" + std::to_string(id); }
  static std::string str(std::string_view utf8);  // 'quoted', with '' / \ and \X2\....\X0\ escapes
  static std::string real(double v);              // always has a '.', e.g. 0., 1.5, -2.25E-05
  static std::string list(const std::vector<std::string>& items);
  static std::string refs(const std::vector<Id>& ids);
  static std::string reals(std::initializer_list<double> v);
  static constexpr const char* null = "$";
  static constexpr const char* derived = "*";

 private:
  std::string data_;
  Id next_ = 1;
};

// Wraps DATA with the ISO-10303-21 header for an IFC4 file.
std::string step_file(const std::string& data, const std::string& file_name, const std::string& timestamp,
                      const std::string& app_version);

// IFC GlobalId: 22 characters, IFC base64 alphabet, derived deterministically from `seed`.
std::string ifc_guid(std::string_view seed);

}  // namespace mcc::exporter
