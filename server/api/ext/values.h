#pragma once

// Small conversions between JSON and optional values, shared by the /ext handlers.

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "api/ext/router.h"

namespace eos::api::ext {

// Reading JSON leniently: a value of another type (null included) counts as absent.
inline std::optional<std::string> string_or_none(const nlohmann::json& v) {
  return v.is_string() ? std::optional(v.get<std::string>()) : std::nullopt;
}
inline std::optional<int64_t> int_or_none(const nlohmann::json& v) {
  return v.is_number_integer() ? std::optional(v.get<int64_t>()) : std::nullopt;
}
// The same for a key of an object; a missing key is absent too.
inline std::optional<std::string> string_or_none(const nlohmann::json& obj, const char* key) {
  auto it = obj.find(key);
  return it == obj.end() ? std::nullopt : string_or_none(*it);
}
inline std::optional<int64_t> int_or_none(const nlohmann::json& obj, const char* key) {
  auto it = obj.find(key);
  return it == obj.end() ? std::nullopt : int_or_none(*it);
}

// Reading a request body strictly: a missing key or null is absent, anything else but a
// string is a bad request.
inline std::optional<std::string> opt_str(const nlohmann::json& obj, const char* key) {
  auto it = obj.find(key);
  if (it == obj.end() || it->is_null()) return std::nullopt;
  if (!it->is_string()) throw bad_request(std::string(key) + " must be a string");
  return it->get<std::string>();
}

// The strings of a JSON array, in order. Throws when an element is not a string.
inline std::vector<std::string> strings_in(const nlohmann::json& array) {
  std::vector<std::string> out;
  for (const auto& v : array) out.push_back(v.get<std::string>());
  return out;
}

// Writing replies: null when there is no value.
inline json nullable(const std::optional<std::string>& v) { return v ? json(*v) : json(nullptr); }
inline json nullable(const std::optional<int64_t>& v) { return v ? json(*v) : json(nullptr); }

}  // namespace eos::api::ext
