#include "toy_store/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace coreoflight::toy_store {

namespace {

const Json kNull;
const Json::Array kEmptyArray;
const Json::Object kEmptyObject;

class Parser {
 public:
  explicit Parser(std::string_view text) : s_(text) {}

  std::optional<Json> Run(std::string* error) {
    SkipSpace();
    std::optional<Json> value = Value(0);
    SkipSpace();
    if (value && pos_ != s_.size()) Fail("trailing characters");
    if (!error_.empty()) {
      if (error) *error = error_ + " at byte " + std::to_string(pos_);
      return std::nullopt;
    }
    return value;
  }

 private:
  void Fail(const char* what) {
    if (error_.empty()) error_ = what;
  }
  void SkipSpace() {
    while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
  }
  bool Eat(char c) {
    SkipSpace();
    if (pos_ < s_.size() && s_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }
  bool Word(std::string_view w) {
    if (s_.substr(pos_, w.size()) == w) {
      pos_ += w.size();
      return true;
    }
    return false;
  }

  std::optional<Json> Value(int depth) {
    if (depth > 64) {
      Fail("nested too deeply");
      return std::nullopt;
    }
    SkipSpace();
    if (pos_ >= s_.size()) {
      Fail("unexpected end");
      return std::nullopt;
    }
    const char c = s_[pos_];
    if (c == '{') return ObjectValue(depth);
    if (c == '[') return ArrayValue(depth);
    if (c == '"') {
      std::optional<std::string> str = String();
      if (!str) return std::nullopt;
      return Json(std::move(*str));
    }
    if (Word("true")) return Json(true);
    if (Word("false")) return Json(false);
    if (Word("null")) return Json();
    if (c == '-' || (c >= '0' && c <= '9')) return Number();
    Fail("unexpected character");
    return std::nullopt;
  }

  std::optional<Json> Number() {
    const size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    auto digits = [&] {
      const size_t from = pos_;
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
      return pos_ > from;
    };
    if (!digits()) {
      Fail("bad number");
      return std::nullopt;
    }
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      if (!digits()) {
        Fail("bad number");
        return std::nullopt;
      }
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (!digits()) {
        Fail("bad number");
        return std::nullopt;
      }
    }
    const std::string text(s_.substr(start, pos_ - start));
    return Json(std::strtod(text.c_str(), nullptr));
  }

  static void AppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }

  std::optional<unsigned> Hex4() {
    if (pos_ + 4 > s_.size()) return std::nullopt;
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = s_[pos_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
      else return std::nullopt;
    }
    return v;
  }

  std::optional<std::string> String() {
    ++pos_;  // the opening quote
    std::string out;
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return out;
      if (static_cast<unsigned char>(c) < 0x20) break;
      if (c != '\\') {
        out += c;
        continue;
      }
      if (pos_ >= s_.size()) break;
      const char e = s_[pos_++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          std::optional<unsigned> cp = Hex4();
          if (!cp) {
            Fail("bad \\u escape");
            return std::nullopt;
          }
          if (*cp >= 0xD800 && *cp < 0xDC00 && Word("\\u")) {
            std::optional<unsigned> low = Hex4();
            if (!low || *low < 0xDC00 || *low >= 0xE000) {
              Fail("bad surrogate pair");
              return std::nullopt;
            }
            *cp = 0x10000 + ((*cp - 0xD800) << 10) + (*low - 0xDC00);
          }
          AppendUtf8(out, *cp);
          break;
        }
        default:
          Fail("bad escape");
          return std::nullopt;
      }
    }
    Fail("unterminated string");
    return std::nullopt;
  }

  std::optional<Json> ArrayValue(int depth) {
    ++pos_;
    Json::Array items;
    if (Eat(']')) return Json(std::move(items));
    for (;;) {
      std::optional<Json> item = Value(depth + 1);
      if (!item) return std::nullopt;
      items.push_back(std::move(*item));
      if (Eat(']')) return Json(std::move(items));
      if (!Eat(',')) {
        Fail("expected , or ]");
        return std::nullopt;
      }
    }
  }

  std::optional<Json> ObjectValue(int depth) {
    ++pos_;
    Json::Object members;
    if (Eat('}')) return Json(std::move(members));
    for (;;) {
      SkipSpace();
      if (pos_ >= s_.size() || s_[pos_] != '"') {
        Fail("expected a key");
        return std::nullopt;
      }
      std::optional<std::string> key = String();
      if (!key) return std::nullopt;
      if (!Eat(':')) {
        Fail("expected :");
        return std::nullopt;
      }
      std::optional<Json> value = Value(depth + 1);
      if (!value) return std::nullopt;
      members[std::move(*key)] = std::move(*value);
      if (Eat('}')) return Json(std::move(members));
      if (!Eat(',')) {
        Fail("expected , or }");
        return std::nullopt;
      }
    }
  }

  std::string_view s_;
  size_t pos_ = 0;
  std::string error_;
};

void DumpString(std::string& out, const std::string& s) {
  out += '"';
  for (const char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(static_cast<unsigned char>(c)));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

}  // namespace

bool Json::AsBool(bool fallback) const { return is_bool() ? std::get<bool>(value_) : fallback; }

long long Json::AsInt(long long fallback) const {
  if (!is_number()) return fallback;
  const double d = std::get<double>(value_);
  if (!std::isfinite(d) || d > 9.0e15 || d < -9.0e15) return fallback;
  return static_cast<long long>(std::llround(d));
}

std::string Json::AsString(std::string fallback) const {
  return is_string() ? std::get<std::string>(value_) : std::move(fallback);
}

const Json::Array& Json::AsArray() const { return is_array() ? std::get<Array>(value_) : kEmptyArray; }
const Json::Object& Json::AsObject() const { return is_object() ? std::get<Object>(value_) : kEmptyObject; }

const Json& Json::Get(std::string_view key) const {
  if (!is_object()) return kNull;
  const Object& o = std::get<Object>(value_);
  auto it = o.find(std::string(key));
  return it == o.end() ? kNull : it->second;
}

Json::Array& Json::MutableArray() {
  if (!is_array()) value_ = Array{};
  return std::get<Array>(value_);
}

Json::Object& Json::MutableObject() {
  if (!is_object()) value_ = Object{};
  return std::get<Object>(value_);
}

std::optional<Json> Json::Parse(std::string_view text, std::string* error) {
  if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);  // a BOM from a Windows editor
  return Parser(text).Run(error);
}

std::string Json::Dump(int indent) const {
  std::string out;
  DumpTo(out, indent, 0);
  out += '\n';
  return out;
}

void Json::DumpTo(std::string& out, int indent, int depth) const {
  auto newline = [&](int d) {
    out += '\n';
    out.append(size_t(indent * d), ' ');
  };
  if (is_null()) {
    out += "null";
  } else if (is_bool()) {
    out += std::get<bool>(value_) ? "true" : "false";
  } else if (is_number()) {
    const double d = std::get<double>(value_);
    char buf[32];
    if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 9.0e15) {
      std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(d));
    } else if (std::isfinite(d)) {
      std::snprintf(buf, sizeof(buf), "%.17g", d);
    } else {
      std::snprintf(buf, sizeof(buf), "null");
    }
    out += buf;
  } else if (is_string()) {
    DumpString(out, std::get<std::string>(value_));
  } else if (is_array()) {
    const Array& a = std::get<Array>(value_);
    if (a.empty()) {
      out += "[]";
      return;
    }
    // Arrays of plain values stay on one line (the roster's keys, a draft's choices).
    bool flat = true;
    for (const Json& v : a) flat = flat && !v.is_array() && !v.is_object();
    out += '[';
    for (size_t i = 0; i < a.size(); ++i) {
      if (i) out += flat ? ", " : ",";
      if (!flat) newline(depth + 1);
      a[i].DumpTo(out, indent, depth + 1);
    }
    if (!flat) newline(depth);
    out += ']';
  } else {
    const Object& o = std::get<Object>(value_);
    if (o.empty()) {
      out += "{}";
      return;
    }
    out += '{';
    bool first = true;
    for (const auto& [key, value] : o) {
      if (!first) out += ',';
      first = false;
      newline(depth + 1);
      DumpString(out, key);
      out += ": ";
      value.DumpTo(out, indent, depth + 1);
    }
    newline(depth);
    out += '}';
  }
}

}  // namespace coreoflight::toy_store
