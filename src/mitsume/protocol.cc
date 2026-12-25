// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#include "mitsume/protocol.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "base/util.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"

namespace mozc::mitsume {
namespace {
using google::protobuf::Struct;
using google::protobuf::Value;
namespace json = google::protobuf::json;

const Value* Field(const Struct& object, const char* name) {
  const auto it = object.fields().find(name);
  return it == object.fields().end() ? nullptr : &it->second;
}
bool String(const Value* value, std::string* out) {
  if (value == nullptr || value->kind_case() != Value::kStringValue)
    return false;
  *out = value->string_value();
  return Util::IsValidUtf8(*out) && out->find('\0') == std::string::npos;
}
bool Equals(const Struct& object, const char* name, std::string_view expected) {
  std::string value;
  return String(Field(object, name), &value) && value == expected;
}
bool Integer(const Value* value, uint64_t max, uint64_t* out) {
  if (value == nullptr || value->kind_case() != Value::kNumberValue)
    return false;
  const double n = value->number_value();
  if (!std::isfinite(n) || n < 0 || n > static_cast<double>(max) ||
      std::floor(n) != n)
    return false;
  *out = static_cast<uint64_t>(n);
  return true;
}
bool Header(const Struct& object) {
  uint64_t version = 0;
  return Integer(Field(object, "version"), 2, &version) && version == 2;
}
bool Parse(std::string_view frame, Struct* out) {
  return !frame.empty() && frame.size() <= kMaxResponseBytes &&
         Util::IsValidUtf8(frame) && json::JsonStringToMessage(frame, out).ok();
}

}  // namespace

bool ParseReady(std::string_view frame, Model model) {
  Struct object;
  std::string backend;
  return Parse(frame, &object) && object.fields_size() == 4 && Header(object) &&
         Equals(object, "event", "ready") &&
         Equals(object, "model",
                model == Model::kMedium ? "mitsume-v1-medium"
                                        : "mitsume-v1-nano") &&
         String(Field(object, "backend"), &backend) && !backend.empty() &&
         backend.size() <= 1024;
}

// The reading stays in the server. Only the approved context and the
// bounded list of distinct, complete surfaces cross the private pipe.
std::string MakeRequest(uint32_t id, const Query& query) {
  if (!id || !ValidReading(query.reading) || !ValidSurfaces(query.surfaces) ||
      query.left.size() > kMaxLeftContext * 4 ||
      !Util::IsValidUtf8(query.left) ||
      Util::CharsLen(query.left) > kMaxLeftContext ||
      query.left.find('\0') != std::string::npos)
    return {};
  Struct request;
  auto& fields = *request.mutable_fields();
  fields["version"].set_number_value(2);
  fields["id"].set_number_value(id);
  fields["context"].set_string_value(query.left);
  auto* values = fields["surfaces"].mutable_list_value();
  for (const auto& text : query.surfaces)
    values->add_values()->set_string_value(text);
  std::string frame;
  if (!json::MessageToJsonString(request, &frame).ok() ||
      frame.size() >= kMaxResponseBytes)
    return {};
  frame.push_back('\n');
  return frame;
}

namespace {
std::shared_ptr<const Evidence> ParseScores(std::string_view frame, uint32_t id,
                                            const Query& query, bool* more) {
  Struct object;
  uint64_t actual = 0;
  if (!id || !ValidReading(query.reading) || !ValidSurfaces(query.surfaces) ||
      !Parse(frame, &object) || !Header(object) ||
      !Integer(Field(object, "id"), UINT32_MAX, &actual) || actual != id)
    return nullptr;
  if (const auto* flag = Field(object, "more")) {
    if (!more || query.model != Model::kMedium || object.fields_size() != 5 ||
        flag->kind_case() != Value::kBoolValue || !flag->bool_value())
      return nullptr;
    *more = true;
  } else if (object.fields_size() != 4) {
    return nullptr;
  }
  const Value* texts = Field(object, "surfaces");
  const Value* scores = Field(object, "scores");
  const int n = static_cast<int>(query.surfaces.size());
  if (!texts || texts->kind_case() != Value::kListValue || !scores ||
      scores->kind_case() != Value::kListValue ||
      texts->list_value().values_size() != n ||
      scores->list_value().values_size() != n)
    return nullptr;
  auto result = std::make_shared<Evidence>();
  result->reading = query.reading;
  result->surfaces = query.surfaces;
  for (int i = 0; i < n; ++i) {
    const auto& text = texts->list_value().values(i);
    const auto& score = scores->list_value().values(i);
    if (text.kind_case() != Value::kStringValue ||
        text.string_value() != query.surfaces[i] ||
        score.kind_case() != Value::kNumberValue ||
        !std::isfinite(score.number_value()))
      return nullptr;
    result->scores.push_back(score.number_value());
  }
  return result;
}
}  // namespace

std::shared_ptr<const Evidence> ParseEvidence(std::string_view frame,
                                              uint32_t id, const Query& query) {
  return ParseScores(frame, id, query, nullptr);
}

std::shared_ptr<const Evidence> ScoreQuery(uint32_t id, const Query& query,
                                           const PublishForward& publish,
                                           const Exchange& exchange) {
  std::string request = MakeRequest(id, query);
  std::string reply;
  if (request.empty() || !exchange(request, &reply)) return nullptr;
  bool more = false;
  auto first = ParseScores(reply, id, query, &more);
  if (!first || !more) return first;
  const bool reverse = !publish || publish(first);
  request = "{\"version\":2,\"id\":" + std::to_string(id) +
            ",\"reverse\":" + (reverse ? "true}\n" : "false}\n");
  reply.clear();
  if (!exchange(request, reverse ? &reply : nullptr)) return nullptr;
  return reverse ? ParseEvidence(reply, id, query) : first;
}
}  // namespace mozc::mitsume
