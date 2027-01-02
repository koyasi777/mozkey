// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_ZENZ_SCORER_COMPLETION_RESPONSE_H_
#define MOZC_ZENZ_SCORER_COMPLETION_RESPONSE_H_

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace mozc::zenz_scorer {

// The worker is standalone on all desktop platforms. Read one bounded,
// non-streaming completion without a DOM or another runtime dependency.
// Unknown values are consumed structurally and cannot supply a result.
struct CompletionResponse {
  std::string content;
  int tokens_evaluated = -1;
  int prompt_n = -1;
  int cache_n = -1;
};

inline bool IsUtf8Continuation(unsigned char c) { return (c & 0xC0) == 0x80; }

// A partial correction must never replace the whole composition. Check the
// complete, cleaned value without manufacturing a shorter valid-looking one.
inline bool IsCompleteUtf8(std::string_view input, size_t max_chars) {
  while (!input.empty()) {
    if (max_chars == 0) return false;
    --max_chars;
    const unsigned char first = input.front();
    if (first == 0) return false;
    size_t length;
    if (first < 0x80) {
      length = 1;
    } else if (first >= 0xC2 && first <= 0xDF) {
      length = 2;
    } else if (first >= 0xE0 && first <= 0xEF) {
      length = 3;
    } else if (first >= 0xF0 && first <= 0xF4) {
      length = 4;
    } else {
      return false;
    }
    if (input.size() < length) return false;
    for (size_t i = 1; i < length; ++i) {
      if (!IsUtf8Continuation(input[i])) return false;
    }
    if (length >= 3) {
      const unsigned char second = input[1];
      if ((first == 0xE0 && second < 0xA0) ||
          (first == 0xED && second >= 0xA0) ||
          (first == 0xF0 && second < 0x90) ||
          (first == 0xF4 && second >= 0x90)) {
        return false;
      }
    }
    input.remove_prefix(length);
  }
  return true;
}

namespace completion_internal {
inline int HexValue(char c) {
  if ('0' <= c && c <= '9') {
    return c - '0';
  }
  if ('a' <= c && c <= 'f') {
    return c - 'a' + 10;
  }
  if ('A' <= c && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

inline bool AppendUtf8(uint32_t codepoint, std::string* output) {
  if (codepoint > 0x10FFFF ||
      (0xD800 <= codepoint && codepoint <= 0xDFFF)) {
    return false;
  }
  if (codepoint <= 0x7F) {
    output->push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FF) {
    output->push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
    output->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else if (codepoint <= 0xFFFF) {
    output->push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
    output->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    output->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else {
    output->push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
    output->push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
    output->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    output->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  }
  return true;
}

inline bool ParseUnicodeEscape(std::string_view json, size_t* position,
                        uint32_t* codepoint) {
  if (*position + 4 > json.size()) {
    return false;
  }
  uint32_t first = 0;
  for (int i = 0; i < 4; ++i) {
    const int digit = HexValue(json[(*position)++]);
    if (digit < 0) {
      return false;
    }
    first = (first << 4) | static_cast<uint32_t>(digit);
  }

  if (first < 0xD800 || first > 0xDBFF) {
    if (0xDC00 <= first && first <= 0xDFFF) {
      return false;
    }
    *codepoint = first;
    return true;
  }

  if (*position + 6 > json.size() || json[*position] != '\\' ||
      json[*position + 1] != 'u') {
    return false;
  }
  *position += 2;
  uint32_t second = 0;
  for (int i = 0; i < 4; ++i) {
    const int digit = HexValue(json[(*position)++]);
    if (digit < 0) {
      return false;
    }
    second = (second << 4) | static_cast<uint32_t>(digit);
  }
  if (second < 0xDC00 || second > 0xDFFF) {
    return false;
  }
  *codepoint = 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00);
  return true;
}

class Reader {
 public:
  explicit Reader(std::string_view json) : json_(json) {}

  std::optional<CompletionResponse> Read(bool prepare) {
    Space();
    if (!Object(1, Scope::kRoot)) return std::nullopt;
    Space();
    if (position_ != json_.size() || !Allowed(error_, "null") ||
        !Allowed(truncated_, "false")) {
      return std::nullopt;
    }
    if (prepare) {
      // A history prime may stop at its token limit. Never publish that token.
      if (truncated_.empty()) return std::nullopt;
    } else if (!content_seen_ || !Allowed(stop_, "true") ||
               !Allowed(limited_, "false") ||
               !(Allowed(stop_type_, "\"eos\"") || stop_type_ == "\"word\"")) {
      return std::nullopt;
    }
    return std::move(result_);
  }

 private:
  enum class Scope { kRoot, kTimings, kSkip };
  static constexpr int kMaxDepth = 32;

  static bool Allowed(std::string_view value, std::string_view expected) {
    return value.empty() || value == expected;
  }

  void Space() {
    while (position_ < json_.size() &&
           std::string_view(" \t\r\n").find(json_[position_]) != json_.npos) {
      ++position_;
    }
  }

  bool Eat(char c) {
    if (position_ == json_.size() || json_[position_] != c) return false;
    ++position_;
    return true;
  }

  bool String(std::string* output) {
    if (!Eat('"')) return false;
    while (position_ < json_.size()) {
      char c = json_[position_++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return false;
      if (c == '\\') {
        if (position_ == json_.size()) return false;
        c = json_[position_++];
        if (c == 'u') {
          uint32_t scalar = 0;
          if (!ParseUnicodeEscape(json_, &position_, &scalar)) return false;
          if (output && !AppendUtf8(scalar, output)) return false;
          continue;
        }
        const auto index = std::string_view("\"\\/bfnrt").find(c);
        if (index == json_.npos) return false;
        c = "\"\\/\b\f\n\r\t"[index];
      }
      if (output) output->push_back(c);
    }
    return false;
  }

  bool Digits() {
    const size_t begin = position_;
    while (position_ < json_.size() && json_[position_] >= '0' &&
           json_[position_] <= '9') ++position_;
    return position_ > begin;
  }

  bool SkipValue(int depth) {
    if (position_ == json_.size() || depth > kMaxDepth) return false;
    switch (json_[position_]) {
      case '"': return String(nullptr);
      case '{': return Object(depth, Scope::kSkip);
      case '[':
        ++position_;
        Space();
        if (Eat(']')) return true;
        do {
          Space();
          if (!SkipValue(depth + 1)) return false;
          Space();
        } while (Eat(','));
        return Eat(']');
    }
    for (std::string_view word : {"false", "true", "null"}) {
      if (json_.substr(position_, word.size()) == word) {
        position_ += word.size();
        return true;
      }
    }
    Eat('-');
    if (!Eat('0') && !Digits()) return false;
    if (Eat('.') && !Digits()) return false;
    if (Eat('e') || Eat('E')) {
      if (!Eat('+')) Eat('-');
      if (!Digits()) return false;
    }
    return true;
  }

  bool Field(Scope scope, std::string_view name, int depth) {
    if (scope == Scope::kRoot && name == "content") {
      if (content_seen_) return false;
      content_seen_ = true;
      return String(&result_.content);
    }
    if (scope == Scope::kRoot && name == "timings") {
      if (timings_seen_) return false;
      timings_seen_ = true;
      if (position_ < json_.size() && json_[position_] == '{') {
        return Object(depth, Scope::kTimings);
      }
    }
    const size_t begin = position_;
    if (!SkipValue(depth)) return false;
    const auto raw = json_.substr(begin, position_ - begin);
    std::string_view* field = nullptr;
    if (scope == Scope::kRoot) {
      if (name == "stop_type") field = &stop_type_;
      if (name == "stop") field = &stop_;
      if (name == "truncated") field = &truncated_;
      if (name == "stopped_limit") field = &limited_;
      if (name == "error") field = &error_;
      if (name == "tokens_evaluated") Counter(raw, result_.tokens_evaluated);
    } else if (scope == Scope::kTimings) {
      if (name == "cache_n") Counter(raw, result_.cache_n);
      if (name == "prompt_n") Counter(raw, result_.prompt_n);
    }
    if (field) {
      if (!field->empty()) return false;
      *field = raw;
    }
    return true;
  }

  // Ambiguous or absent counters disable reuse, never a normal conversion.
  static void Counter(std::string_view raw, int& target) {
    int value = 0;
    const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    target = target == -1 && parsed.ec == std::errc{} &&
                     parsed.ptr == raw.data() + raw.size() && value >= 0
                 ? value : -2;
  }

  bool Object(int depth, Scope scope) {
    if (!Eat('{')) return false;
    Space();
    if (Eat('}')) return true;
    do {
      Space();
      std::string key;
      if (!String(scope == Scope::kSkip ? nullptr : &key)) return false;
      Space();
      if (!Eat(':')) return false;
      Space();
      if (!Field(scope, key, depth + 1)) return false;
      Space();
    } while (Eat(','));
    return Eat('}');
  }

  std::string_view json_;
  size_t position_ = 0;
  bool content_seen_ = false;
  bool timings_seen_ = false;
  std::string_view truncated_, stop_, limited_, stop_type_, error_;
  CompletionResponse result_;
};
}  // namespace completion_internal

inline std::optional<CompletionResponse> ParseCompletion(
    std::string_view json, bool prepare = false) {
  // Validate metadata too, before trimming stop markers from the result.
  if (!IsCompleteUtf8(json, json.size())) return std::nullopt;
  return completion_internal::Reader(json).Read(prepare);
}
}  // namespace mozc::zenz_scorer
#endif  // MOZC_ZENZ_SCORER_COMPLETION_RESPONSE_H_
