#pragma once

// A small JSON value for the Toy Store mod's two files (roster_tiers.json, campaign_save.json):
// parse, build, write. Objects keep their keys sorted (std::map), so a written file is stable.
// Numbers are doubles; the mod's numbers are whole and well inside 2^53.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace coreoflight::toy_store {

class Json {
 public:
  using Array = std::vector<Json>;
  using Object = std::map<std::string, Json>;

  Json() = default;  // null
  Json(std::nullptr_t) {}
  Json(bool b) : value_(b) {}
  Json(int n) : value_(double(n)) {}
  Json(long long n) : value_(double(n)) {}
  Json(double n) : value_(n) {}
  Json(const char* s) : value_(std::string(s)) {}
  Json(std::string s) : value_(std::move(s)) {}
  Json(Array a) : value_(std::move(a)) {}
  Json(Object o) : value_(std::move(o)) {}

  bool is_null() const { return std::holds_alternative<std::monostate>(value_); }
  bool is_bool() const { return std::holds_alternative<bool>(value_); }
  bool is_number() const { return std::holds_alternative<double>(value_); }
  bool is_string() const { return std::holds_alternative<std::string>(value_); }
  bool is_array() const { return std::holds_alternative<Array>(value_); }
  bool is_object() const { return std::holds_alternative<Object>(value_); }

  // Typed reads with a fallback when the value is of another type (or missing, through Get).
  bool AsBool(bool fallback = false) const;
  long long AsInt(long long fallback = 0) const;
  std::string AsString(std::string fallback = {}) const;
  const Array& AsArray() const;    // empty when not an array
  const Object& AsObject() const;  // empty when not an object

  // An object's member, or a null value.
  const Json& Get(std::string_view key) const;
  Array& MutableArray();    // makes the value an array if it isn't one
  Object& MutableObject();  // makes the value an object if it isn't one
  Json& operator[](const std::string& key) { return MutableObject()[key]; }

  // Strict JSON (RFC 8259); nullopt with `error` set on bad input.
  static std::optional<Json> Parse(std::string_view text, std::string* error = nullptr);
  // Two-space indentation, keys sorted, UTF-8 passed through.
  std::string Dump(int indent = 2) const;

 private:
  void DumpTo(std::string& out, int indent, int depth) const;
  std::variant<std::monostate, bool, double, std::string, Array, Object> value_;
};

}  // namespace coreoflight::toy_store
