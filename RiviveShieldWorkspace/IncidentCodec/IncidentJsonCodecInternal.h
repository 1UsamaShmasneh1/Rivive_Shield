#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "p3_draft.hpp"

namespace rivive::rs24::incident_codec_detail {

// Proposal-derived limits; neither is an approved Incident storage policy yet.
inline constexpr std::size_t kMaxRecordBytes = 1'048'576;
inline constexpr int kMaxJsonDepth = 32;

std::string Encode(const p3_draft::IncidentRecord& record);
p3_draft::IncidentRecord Decode(std::string_view bytes);
void ValidateJsonParserInput(std::string_view bytes);

}
