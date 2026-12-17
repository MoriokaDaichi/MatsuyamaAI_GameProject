#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace {

struct Parser {
  const std::string& s;
  size_t p = 0;
  std::string src;

  Parser(const std::string& text, std::string source) : s(text), src(std::move(source)) {}

  [[noreturn]] void err(const std::string& msg) const {
    size_t line = 1, col = 1;
    for (size_t i = 0; i < p && i < s.size(); ++i) {
      if (s[i] == '\n') { line++; col = 1; } else { col++; }
    }
    throw std::runtime_error("JSON parse error in " + (src.empty() ? std::string("<input>") : src) +
                             " at line " + std::to_string(line) + ", col " + std::to_string(col) + ": " + msg);
  }

  void ws() {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) p++;
  }

  char peek() {
    ws();
    if (p >= s.size()) err("unexpected end of input");
    return s[p];
  }

  void expect(const char* lit) {
    size_t n = std::strlen(lit);
    if (s.compare(p, n, lit) != 0) err(std::string("expected '") + lit + "'");
    p += n;
  }

  static void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out.push_back((char)cp);
    } else if (cp < 0x800) {
      out.push_back((char)(0xC0 | (cp >> 6)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back((char)(0xE0 | (cp >> 12)));
      out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
      out.push_back((char)(0xF0 | (cp >> 18)));
      out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    }
  }

  unsigned parseHex4() {
    if (p + 4 > s.size()) err("incomplete \\u escape");
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
      char c = s[p++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
      else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
      else err("invalid hex digit in \\u escape");
    }
    return v;
  }

  std::string parseString() {
    // Caller verified s[p] == '"'.
    p++;
    std::string out;
    while (true) {
      if (p >= s.size()) err("unterminated string");
      char c = s[p++];
      if (c == '"') break;
      if (c == '\\') {
        if (p >= s.size()) err("unterminated escape");
        char e = s[p++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            unsigned cp = parseHex4();
            if (cp >= 0xD800 && cp <= 0xDBFF && p + 1 < s.size() && s[p] == '\\' && s[p + 1] == 'u') {
              p += 2;
              unsigned lo = parseHex4();
              if (lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            appendUtf8(out, cp);
            break;
          }
          default: err("invalid escape character");
        }
      } else if ((unsigned char)c < 0x20) {
        err("control character in string");
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  Json parseNumber() {
    const char* start = s.c_str() + p;
    char* end = nullptr;
    double v = std::strtod(start, &end);
    if (end == start) err("invalid number");
    p = (size_t)(end - s.c_str());
    return Json::makeNumber(v);
  }

  Json parseArray() {
    p++;  // '['
    Json arr = Json::makeArray();
    ws();
    if (p < s.size() && s[p] == ']') { p++; return arr; }
    while (true) {
      arr.push(parseValue());
      ws();
      if (p >= s.size()) err("unterminated array");
      if (s[p] == ',') { p++; continue; }
      if (s[p] == ']') { p++; break; }
      err("expected ',' or ']' in array");
    }
    return arr;
  }

  Json parseObject() {
    p++;  // '{'
    Json obj = Json::makeObject();
    ws();
    if (p < s.size() && s[p] == '}') { p++; return obj; }
    while (true) {
      ws();
      if (p >= s.size()) err("unterminated object");
      if (s[p] != '"') err("expected string key in object");
      std::string key = parseString();
      ws();
      if (p >= s.size() || s[p] != ':') err("expected ':' after object key");
      p++;
      obj.set(key, parseValue());
      ws();
      if (p >= s.size()) err("unterminated object");
      if (s[p] == ',') { p++; continue; }
      if (s[p] == '}') { p++; break; }
      err("expected ',' or '}' in object");
    }
    return obj;
  }

  Json parseValue() {
    char c = peek();
    if (c == '{') return parseObject();
    if (c == '[') return parseArray();
    if (c == '"') return Json::makeString(parseString());
    if (c == 't') { expect("true"); return Json::makeBool(true); }
    if (c == 'f') { expect("false"); return Json::makeBool(false); }
    if (c == 'n') { expect("null"); return Json(); }
    return parseNumber();
  }
};

void dumpString(std::string& out, const std::string& s) {
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
          out += buf;
        } else {
          out.push_back((char)c);
        }
    }
  }
  out.push_back('"');
}

bool isFlatArray(const std::vector<Json>& arr) {
  for (const Json& v : arr) {
    if (v.isArray() || v.isObject()) return false;
  }
  return true;
}

}  // namespace

Json Json::makeObject() {
  Json j;
  j.type = Type::Object;
  return j;
}

Json Json::makeArray() {
  Json j;
  j.type = Type::Array;
  return j;
}

Json Json::makeString(const std::string& v) {
  Json j;
  j.type = Type::String;
  j.stringValue = v;
  return j;
}

Json Json::makeNumber(double v) {
  Json j;
  j.type = Type::Number;
  j.numberValue = v;
  return j;
}

Json Json::makeBool(bool v) {
  Json j;
  j.type = Type::Bool;
  j.boolValue = v;
  return j;
}

Json Json::parse(const std::string& text, const std::string& sourceName) {
  // Tolerate a UTF-8 BOM (editors and PowerShell's UTF8 encoding often add one).
  std::string body = text;
  if (body.size() >= 3 && (unsigned char)body[0] == 0xEF && (unsigned char)body[1] == 0xBB &&
      (unsigned char)body[2] == 0xBF) {
    body.erase(0, 3);
  }
  Parser parser(body, sourceName);
  Json v = parser.parseValue();
  parser.ws();
  if (parser.p != body.size()) parser.err("trailing characters after top-level value");
  return v;
}

Json Json::parseFile(const std::string& path) {
  std::ifstream f(std::filesystem::path(path), std::ios::binary);
  if (!f) throw std::runtime_error("cannot open JSON file: " + path);
  std::ostringstream ss;
  ss << f.rdbuf();
  return parse(ss.str(), path);
}

bool Json::has(const std::string& key) const {
  if (type != Type::Object) return false;
  for (const auto& kv : objectValue) {
    if (kv.first == key) return true;
  }
  return false;
}

const Json& Json::at(const std::string& key) const {
  if (type != Type::Object) throw std::runtime_error("JSON: expected an object while reading key '" + key + "'");
  for (const auto& kv : objectValue) {
    if (kv.first == key) return kv.second;
  }
  throw std::runtime_error("JSON: missing required key '" + key + "'");
}

const Json& Json::operator[](size_t index) const {
  if (type != Type::Array) throw std::runtime_error("JSON: expected an array");
  if (index >= arrayValue.size()) throw std::runtime_error("JSON: array index out of range");
  return arrayValue[index];
}

size_t Json::size() const {
  if (type == Type::Array) return arrayValue.size();
  if (type == Type::Object) return objectValue.size();
  return 0;
}

Json& Json::set(const std::string& key, Json value) {
  if (type != Type::Object) throw std::runtime_error("JSON: set() called on non-object");
  for (auto& kv : objectValue) {
    if (kv.first == key) {
      kv.second = std::move(value);
      return *this;
    }
  }
  objectValue.emplace_back(key, std::move(value));
  return *this;
}

Json& Json::push(Json value) {
  if (type != Type::Array) throw std::runtime_error("JSON: push() called on non-array");
  arrayValue.push_back(std::move(value));
  return *this;
}

std::string Json::dump(int indent) const {
  std::string out;
  dumpTo(out, indent, 0);
  return out;
}

void Json::dumpTo(std::string& out, int indent, int level) const {
  switch (type) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += boolValue ? "true" : "false";
      break;
    case Type::Number: {
      if (!std::isfinite(numberValue)) {
        out += "null";
      } else {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.9g", numberValue);
        out += buf;
      }
      break;
    }
    case Type::String:
      dumpString(out, stringValue);
      break;
    case Type::Array: {
      if (arrayValue.empty()) { out += "[]"; break; }
      bool compact = indent < 0 || isFlatArray(arrayValue);
      if (compact) {
        out.push_back('[');
        for (size_t i = 0; i < arrayValue.size(); ++i) {
          if (i) out += indent < 0 ? "," : ", ";
          arrayValue[i].dumpTo(out, -1, 0);
        }
        out.push_back(']');
      } else {
        out += "[\n";
        for (size_t i = 0; i < arrayValue.size(); ++i) {
          out.append((size_t)(level + 1) * (size_t)indent, ' ');
          arrayValue[i].dumpTo(out, indent, level + 1);
          out += (i + 1 == arrayValue.size()) ? "\n" : ",\n";
        }
        out.append((size_t)level * (size_t)indent, ' ');
        out.push_back(']');
      }
      break;
    }
    case Type::Object: {
      if (objectValue.empty()) { out += "{}"; break; }
      if (indent < 0) {
        out.push_back('{');
        bool first = true;
        for (const auto& kv : objectValue) {
          if (!first) out.push_back(',');
          first = false;
          dumpString(out, kv.first);
          out.push_back(':');
          kv.second.dumpTo(out, -1, 0);
        }
        out.push_back('}');
      } else {
        out += "{\n";
        size_t i = 0;
        for (const auto& kv : objectValue) {
          out.append((size_t)(level + 1) * (size_t)indent, ' ');
          dumpString(out, kv.first);
          out += ": ";
          kv.second.dumpTo(out, indent, level + 1);
          out += (++i == objectValue.size()) ? "\n" : ",\n";
        }
        out.append((size_t)level * (size_t)indent, ' ');
        out.push_back('}');
      }
      break;
    }
  }
}
