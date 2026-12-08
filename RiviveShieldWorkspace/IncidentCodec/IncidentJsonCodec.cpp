#include "IncidentJsonCodecInternal.h"

#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace rivive::rs24::incident_codec_detail {
namespace {

namespace p3 = ::rivive::p3_draft;

struct CodecError final : std::runtime_error {
	using std::runtime_error::runtime_error;
};

struct Number {
	std::string text;
};
struct Json;
using Array = std::vector<Json>;
using Object = std::vector<std::pair<std::string, Json>>;
struct Json {
	using Value = std::variant<std::nullptr_t, bool, Number, std::string, Array, Object>;
	Value value;
};

Json ToJson(const std::string& value);
Json ToJson(bool value);
Json ToJson(std::uint64_t value);
Json ToJson(unsigned value);
Json ToJson(std::uint16_t value);
Json ToJson(std::int64_t value);
Json ToJson(std::chrono::microseconds value);
Json ToJson(p3::UtcTime value);
Json ToJson(const p3::Error& value);
Json ToJson(const p3::ProcessIdentity& value);
Json ToJson(const p3::ProcessObservation& value);
Json ToJson(const p3::FlowKey& value);
Json ToJson(const p3::ConnectionSnapshot& value);
Json ToJson(const p3::HttpObservation& value);
Json ToJson(const p3::DatabaseCheck& value);
Json ToJson(const p3::Evidence& value);
Json ToJson(const p3::RuleAudit& value);
Json ToJson(const p3::RepairPlan& value);
Json ToJson(const p3::Approval& value);
Json ToJson(const p3::Incident& value);
Json ToJson(const p3::RepairAttempt& value);
Json ToJson(const p3::PreparedAttemptTermination& value);
Json ToJson(const p3::ExecutionResult& value);
Json ToJson(const p3::VerificationBatch& value);
Json ToJson(const p3::IncidentRecord& value);

Json Null() { return Json{nullptr}; }
Json Boolean(bool value) { return Json{value}; }
Json String(std::string value);
Json Numeric(std::string value) { return Json{Number{std::move(value)}}; }
Json Unsigned(std::uint64_t value) { return Numeric(std::to_string(value)); }
Json Signed(std::int64_t value) { return Numeric(std::to_string(value)); }
Json ObjectValue(std::initializer_list<std::pair<std::string, Json>> fields) {
	return Json{Object(fields)};
}

bool IsValidUtf8(std::string_view text) {
	std::size_t i = 0;
	while (i < text.size()) {
		const auto first = static_cast<unsigned char>(text[i]);
		if (first <= 0x7f) {
			++i;
			continue;
		}
		std::uint32_t codepoint = 0;
		std::size_t continuationCount = 0;
		if (first >= 0xc2 && first <= 0xdf) {
			codepoint = first & 0x1f;
			continuationCount = 1;
		} else if (first >= 0xe0 && first <= 0xef) {
			codepoint = first & 0x0f;
			continuationCount = 2;
		} else if (first >= 0xf0 && first <= 0xf4) {
			codepoint = first & 0x07;
			continuationCount = 3;
		} else {
			return false;
		}
		if (i + continuationCount >= text.size()) {
			return false;
		}
		for (std::size_t offset = 1; offset <= continuationCount; ++offset) {
			const auto next = static_cast<unsigned char>(text[i + offset]);
			if ((next & 0xc0) != 0x80) {
				return false;
			}
			codepoint = (codepoint << 6) | (next & 0x3f);
		}
		if ((continuationCount == 1 && codepoint < 0x80) ||
			(continuationCount == 2 && codepoint < 0x800) ||
			(continuationCount == 3 && codepoint < 0x10000) ||
			(codepoint >= 0xd800 && codepoint <= 0xdfff) || codepoint > 0x10ffff) {
			return false;
		}
		i += continuationCount + 1;
	}
	return true;
}

Json String(std::string value) {
	if (!IsValidUtf8(value)) {
		throw CodecError("string is not valid UTF-8");
	}
	return Json{std::move(value)};
}

void AppendCodepoint(std::string& output, std::uint32_t codepoint) {
	if (codepoint <= 0x7f) {
		output.push_back(static_cast<char>(codepoint));
	} else if (codepoint <= 0x7ff) {
		output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
		output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
	} else if (codepoint <= 0xffff) {
		output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
		output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
	} else {
		output.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
		output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
		output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
	}
}

class Parser {
public:
	explicit Parser(std::string_view input) : input_(input) {}

	Json Parse() {
		SkipWhitespace();
		Json value = ParseValue(0);
		SkipWhitespace();
		if (position_ != input_.size()) {
			Fail("trailing data");
		}
		return value;
	}

private:
	[[noreturn]] void Fail(const char* message) const {
		throw CodecError(std::string(message) + " at byte " + std::to_string(position_));
	}

	char Peek() const { return position_ < input_.size() ? input_[position_] : '\0'; }
	char Take() {
		if (position_ >= input_.size()) {
			Fail("unexpected end of JSON");
		}
		return input_[position_++];
	}

	void SkipWhitespace() {
		while (position_ < input_.size()) {
			const char ch = input_[position_];
			if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
				break;
			}
			++position_;
		}
	}

	bool Consume(char ch) {
		if (Peek() == ch) {
			++position_;
			return true;
		}
		return false;
	}

	void Expect(char ch) {
		if (!Consume(ch)) {
			Fail("unexpected JSON token");
		}
	}

	int ReadHexQuad() {
		int result = 0;
		for (int i = 0; i < 4; ++i) {
			const char ch = Take();
			result <<= 4;
			if (ch >= '0' && ch <= '9') result |= ch - '0';
			else if (ch >= 'a' && ch <= 'f') result |= ch - 'a' + 10;
			else if (ch >= 'A' && ch <= 'F') result |= ch - 'A' + 10;
			else Fail("invalid Unicode escape");
		}
		return result;
	}

	std::string ParseString() {
		Expect('"');
		std::string output;
		while (true) {
			const unsigned char ch = static_cast<unsigned char>(Take());
			if (ch == '"') {
				if (!IsValidUtf8(output)) Fail("decoded string is not valid UTF-8");
				return output;
			}
			if (ch < 0x20) Fail("unescaped control character");
			if (ch != '\\') {
				output.push_back(static_cast<char>(ch));
				continue;
			}
			switch (Take()) {
			case '"': output.push_back('"'); break;
			case '\\': output.push_back('\\'); break;
			case '/': output.push_back('/'); break;
			case 'b': output.push_back('\b'); break;
			case 'f': output.push_back('\f'); break;
			case 'n': output.push_back('\n'); break;
			case 'r': output.push_back('\r'); break;
			case 't': output.push_back('\t'); break;
			case 'u': {
				const auto first = static_cast<std::uint32_t>(ReadHexQuad());
				std::uint32_t codepoint = first;
				if (first >= 0xd800 && first <= 0xdbff) {
					if (Take() != '\\' || Take() != 'u') Fail("unpaired high surrogate");
					const auto second = static_cast<std::uint32_t>(ReadHexQuad());
					if (second < 0xdc00 || second > 0xdfff) Fail("invalid surrogate pair");
					codepoint = 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
				} else if (first >= 0xdc00 && first <= 0xdfff) {
					Fail("unpaired low surrogate");
				}
				AppendCodepoint(output, codepoint);
				break;
			}
			default: Fail("invalid string escape");
			}
		}
	}

	Json ParseNumber() {
		const auto start = position_;
		Consume('-');
		if (Consume('0')) {
			if (Peek() >= '0' && Peek() <= '9') Fail("leading zero in number");
		} else {
			if (Peek() < '1' || Peek() > '9') Fail("invalid number");
			while (Peek() >= '0' && Peek() <= '9') ++position_;
		}
		if (Peek() == '.' || Peek() == 'e' || Peek() == 'E') {
			Fail("non-integer JSON numbers are not supported");
		}
		return Numeric(std::string(input_.substr(start, position_ - start)));
	}

	Json ParseArray(int depth) {
		if (depth > kMaxJsonDepth) Fail("JSON nesting depth exceeds limit");
		Expect('[');
		SkipWhitespace();
		Array values;
		if (Consume(']')) return Json{std::move(values)};
		while (true) {
			SkipWhitespace();
			values.push_back(ParseValue(depth));
			SkipWhitespace();
			if (Consume(']')) break;
			Expect(',');
			SkipWhitespace();
		}
		return Json{std::move(values)};
	}

	Json ParseObject(int depth) {
		if (depth > kMaxJsonDepth) Fail("JSON nesting depth exceeds limit");
		Expect('{');
		SkipWhitespace();
		Object fields;
		std::unordered_set<std::string> keys;
		if (Consume('}')) return Json{std::move(fields)};
		while (true) {
			if (Peek() != '"') Fail("object key must be a string");
			std::string key = ParseString();
			if (!keys.insert(key).second) Fail("duplicate object key");
			SkipWhitespace();
			Expect(':');
			SkipWhitespace();
			fields.emplace_back(std::move(key), ParseValue(depth));
			SkipWhitespace();
			if (Consume('}')) break;
			Expect(',');
			SkipWhitespace();
		}
		return Json{std::move(fields)};
	}

	Json ParseValue(int parentDepth) {
		switch (Peek()) {
		case '{': return ParseObject(parentDepth + 1);
		case '[': return ParseArray(parentDepth + 1);
		case '"': return Json{ParseString()};
		case 't':
			if (input_.substr(position_, 4) != "true") Fail("invalid literal");
			position_ += 4;
			return Boolean(true);
		case 'f':
			if (input_.substr(position_, 5) != "false") Fail("invalid literal");
			position_ += 5;
			return Boolean(false);
		case 'n':
			if (input_.substr(position_, 4) != "null") Fail("invalid literal");
			position_ += 4;
			return Null();
		default:
			if (Peek() == '-' || (Peek() >= '0' && Peek() <= '9')) return ParseNumber();
			Fail("invalid JSON value");
		}
	}

	std::string_view input_;
	std::size_t position_ = 0;
};

void AppendEscaped(std::string& output, std::string_view text) {
	if (!IsValidUtf8(text)) throw CodecError("string is not valid UTF-8");
	if (output.size() > kMaxRecordBytes || text.size() > kMaxRecordBytes - output.size()) throw CodecError("serialized IncidentRecord exceeds byte limit");
	static constexpr char hex[] = "0123456789abcdef";
	output.push_back('"');
	for (unsigned char ch : text) {
		switch (ch) {
		case '"': output += "\\\""; break;
		case '\\': output += "\\\\"; break;
		case '\b': output += "\\b"; break;
		case '\f': output += "\\f"; break;
		case '\n': output += "\\n"; break;
		case '\r': output += "\\r"; break;
		case '\t': output += "\\t"; break;
		default:
			if (ch < 0x20) {
				output += "\\u00";
				output.push_back(hex[(ch >> 4) & 0x0f]);
				output.push_back(hex[ch & 0x0f]);
			} else {
				output.push_back(static_cast<char>(ch));
			}
		}
		if (output.size() > kMaxRecordBytes) throw CodecError("serialized IncidentRecord exceeds byte limit");
	}
	output.push_back('"');
	if (output.size() > kMaxRecordBytes) throw CodecError("serialized IncidentRecord exceeds byte limit");
}

void WriteJson(std::string& output, const Json& value) {
	if (std::holds_alternative<std::nullptr_t>(value.value)) {
		output += "null";
	} else if (const auto* boolean = std::get_if<bool>(&value.value)) {
		output += *boolean ? "true" : "false";
	} else if (const auto* number = std::get_if<Number>(&value.value)) {
		output += number->text;
	} else if (const auto* string = std::get_if<std::string>(&value.value)) {
		AppendEscaped(output, *string);
	} else if (const auto* array = std::get_if<Array>(&value.value)) {
		output.push_back('[');
		bool first = true;
		for (const auto& item : *array) {
			if (!first) output.push_back(',');
			first = false;
			WriteJson(output, item);
		}
		output.push_back(']');
	} else {
		const auto& object = std::get<Object>(value.value);
		output.push_back('{');
		bool first = true;
		for (const auto& field : object) {
			if (!first) output.push_back(',');
			first = false;
			AppendEscaped(output, field.first);
			output.push_back(':');
			WriteJson(output, field.second);
		}
		output.push_back('}');
	}
	if (output.size() > kMaxRecordBytes) throw CodecError("serialized IncidentRecord exceeds byte limit");
}

const Object& AsObject(const Json& value) {
	const auto* object = std::get_if<Object>(&value.value);
	if (!object) throw CodecError("expected object");
	return *object;
}
const Array& AsArray(const Json& value) {
	const auto* array = std::get_if<Array>(&value.value);
	if (!array) throw CodecError("expected array");
	return *array;
}
const std::string& AsString(const Json& value) {
	const auto* string = std::get_if<std::string>(&value.value);
	if (!string) throw CodecError("expected string");
	return *string;
}
const Number& AsNumber(const Json& value) {
	const auto* number = std::get_if<Number>(&value.value);
	if (!number) throw CodecError("expected integer");
	return *number;
}
bool AsBoolean(const Json& value) {
	const auto* boolean = std::get_if<bool>(&value.value);
	if (!boolean) throw CodecError("expected boolean");
	return *boolean;
}

void RequireKeys(const Json& value, std::initializer_list<std::string_view> expected) {
	const auto& object = AsObject(value);
	if (object.size() != expected.size()) throw CodecError("missing or unknown object field");
	for (const auto& field : object) {
		bool found = false;
		for (const auto key : expected) {
			if (field.first == key) { found = true; break; }
		}
		if (!found) throw CodecError("unknown object field: " + field.first);
	}
}

const Json& Get(const Json& value, std::string_view key) {
	for (const auto& field : AsObject(value)) {
		if (field.first == key) return field.second;
	}
	throw CodecError("missing object field: " + std::string(key));
}

std::uint64_t ReadUInt64(const Json& value) {
	const auto& text = AsNumber(value).text;
	if (text.empty() || text.front() == '-') throw CodecError("expected unsigned integer");
	std::uint64_t result = 0;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
	if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) throw CodecError("unsigned integer overflow");
	return result;
}
std::int64_t ReadInt64(const Json& value) {
	const auto& text = AsNumber(value).text;
	std::int64_t result = 0;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
	if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) throw CodecError("signed integer overflow");
	return result;
}
template<class T>
T ReadUnsigned(const Json& value) {
	static_assert(std::is_unsigned_v<T> && std::is_integral_v<T>);
	const auto number = ReadUInt64(value);
	if (number > static_cast<std::uint64_t>(std::numeric_limits<T>::max())) throw CodecError("integer overflow");
	return static_cast<T>(number);
}
template<class T>
T ReadSigned(const Json& value) {
	static_assert(std::is_signed_v<T> && std::is_integral_v<T> && sizeof(T) <= sizeof(std::int64_t));
	const auto number = ReadInt64(value);
	if (number < static_cast<std::int64_t>(std::numeric_limits<T>::min()) ||
		number > static_cast<std::int64_t>(std::numeric_limits<T>::max())) throw CodecError("integer overflow");
	return static_cast<T>(number);
}

template<class E> const std::vector<std::pair<E, std::string_view>>& EnumValues();
#define RS24_ENUM_VALUES(TYPE, ...) \
	template<> const std::vector<std::pair<TYPE, std::string_view>>& EnumValues<TYPE>() { \
		static const std::vector<std::pair<TYPE, std::string_view>> values{__VA_ARGS__}; \
		return values; \
	}
#define RS24_ENUM_VALUE(TYPE, NAME) std::pair<TYPE, std::string_view>{TYPE::NAME, #NAME}
RS24_ENUM_VALUES(p3::ErrorCode,
	RS24_ENUM_VALUE(p3::ErrorCode, InvalidArgument), RS24_ENUM_VALUE(p3::ErrorCode, NotFound), RS24_ENUM_VALUE(p3::ErrorCode, Conflict),
	RS24_ENUM_VALUE(p3::ErrorCode, OverlapRejected), RS24_ENUM_VALUE(p3::ErrorCode, Busy), RS24_ENUM_VALUE(p3::ErrorCode, Unsupported),
	RS24_ENUM_VALUE(p3::ErrorCode, NotOwner), RS24_ENUM_VALUE(p3::ErrorCode, Stale), RS24_ENUM_VALUE(p3::ErrorCode, Expired),
	RS24_ENUM_VALUE(p3::ErrorCode, ApprovalRequired), RS24_ENUM_VALUE(p3::ErrorCode, StorageUnavailable), RS24_ENUM_VALUE(p3::ErrorCode, OutcomeUncertain),
	RS24_ENUM_VALUE(p3::ErrorCode, LimitExceeded), RS24_ENUM_VALUE(p3::ErrorCode, InternalError))
RS24_ENUM_VALUES(p3::ProcessState,
	RS24_ENUM_VALUE(p3::ProcessState, NotStarted), RS24_ENUM_VALUE(p3::ProcessState, Running), RS24_ENUM_VALUE(p3::ProcessState, Exited), RS24_ENUM_VALUE(p3::ProcessState, Unknown))
RS24_ENUM_VALUES(p3::Attribution,
	RS24_ENUM_VALUE(p3::Attribution, Unknown), RS24_ENUM_VALUE(p3::Attribution, SnapshotCandidate))
RS24_ENUM_VALUES(p3::HttpMethod,
	RS24_ENUM_VALUE(p3::HttpMethod, Get), RS24_ENUM_VALUE(p3::HttpMethod, Post), RS24_ENUM_VALUE(p3::HttpMethod, Unsupported))
RS24_ENUM_VALUES(p3::HttpOutcome,
	RS24_ENUM_VALUE(p3::HttpOutcome, Completed), RS24_ENUM_VALUE(p3::HttpOutcome, Incomplete), RS24_ENUM_VALUE(p3::HttpOutcome, ObservationLimitExceeded), RS24_ENUM_VALUE(p3::HttpOutcome, Unsupported), RS24_ENUM_VALUE(p3::HttpOutcome, CaptureUncertain))
RS24_ENUM_VALUES(p3::CheckOutcome,
	RS24_ENUM_VALUE(p3::CheckOutcome, Passed), RS24_ENUM_VALUE(p3::CheckOutcome, Failed), RS24_ENUM_VALUE(p3::CheckOutcome, Inconclusive), RS24_ENUM_VALUE(p3::CheckOutcome, NotRun))
RS24_ENUM_VALUES(p3::EvidenceKind,
	RS24_ENUM_VALUE(p3::EvidenceKind, Process), RS24_ENUM_VALUE(p3::EvidenceKind, Http), RS24_ENUM_VALUE(p3::EvidenceKind, Database), RS24_ENUM_VALUE(p3::EvidenceKind, Failure))
RS24_ENUM_VALUES(p3::IncidentKind,
	RS24_ENUM_VALUE(p3::IncidentKind, ProcessExited), RS24_ENUM_VALUE(p3::IncidentKind, HttpErrorResponse), RS24_ENUM_VALUE(p3::IncidentKind, ResponseIncomplete), RS24_ENUM_VALUE(p3::IncidentKind, ObservationLimitExceeded), RS24_ENUM_VALUE(p3::IncidentKind, DatabaseCheckFailed), RS24_ENUM_VALUE(p3::IncidentKind, Unknown))
RS24_ENUM_VALUES(p3::IncidentStatus,
	RS24_ENUM_VALUE(p3::IncidentStatus, Detected), RS24_ENUM_VALUE(p3::IncidentStatus, Diagnosing), RS24_ENUM_VALUE(p3::IncidentStatus, AwaitingApproval), RS24_ENUM_VALUE(p3::IncidentStatus, Executing), RS24_ENUM_VALUE(p3::IncidentStatus, Verifying), RS24_ENUM_VALUE(p3::IncidentStatus, Recovered), RS24_ENUM_VALUE(p3::IncidentStatus, Declined), RS24_ENUM_VALUE(p3::IncidentStatus, Unresolved), RS24_ENUM_VALUE(p3::IncidentStatus, NeedsReview))
RS24_ENUM_VALUES(p3::ActionId,
	RS24_ENUM_VALUE(p3::ActionId, StartStoppedOwnedTarget), RS24_ENUM_VALUE(p3::ActionId, ForceStopOwnedTarget))
RS24_ENUM_VALUES(p3::ApprovalDecision,
	RS24_ENUM_VALUE(p3::ApprovalDecision, Approve), RS24_ENUM_VALUE(p3::ApprovalDecision, Reject))
RS24_ENUM_VALUES(p3::AttemptStatus,
	RS24_ENUM_VALUE(p3::AttemptStatus, Prepared), RS24_ENUM_VALUE(p3::AttemptStatus, Dispatching), RS24_ENUM_VALUE(p3::AttemptStatus, Succeeded), RS24_ENUM_VALUE(p3::AttemptStatus, Failed), RS24_ENUM_VALUE(p3::AttemptStatus, Uncertain))
RS24_ENUM_VALUES(p3::ExecutionOutcome,
	RS24_ENUM_VALUE(p3::ExecutionOutcome, Applied), RS24_ENUM_VALUE(p3::ExecutionOutcome, KnownFailure), RS24_ENUM_VALUE(p3::ExecutionOutcome, Uncertain))
#undef RS24_ENUM_VALUE
#undef RS24_ENUM_VALUES

template<class E>
std::string_view EnumName(E value) {
	for (const auto& item : EnumValues<E>()) if (item.first == value) return item.second;
	throw CodecError("enum value is outside the declared set");
}
template<class E>
E ReadEnum(const Json& value) {
	const auto& text = AsString(value);
	for (const auto& item : EnumValues<E>()) if (item.second == text) return item.first;
	throw CodecError("unknown case-sensitive enum value");
}

template<class T>
Json OptionalJson(const std::optional<T>& value) {
	return value ? ToJson(*value) : Null();
}

template<class T>
std::optional<T> ReadOptional(const Json& value, T (*reader)(const Json&)) {
	if (std::holds_alternative<std::nullptr_t>(value.value)) return std::nullopt;
	return reader(value);
}

template<class T>
Json VectorJson(const std::vector<T>& values) {
	Array array;
	array.reserve(values.size());
	for (const auto& value : values) array.push_back(ToJson(value));
	return Json{std::move(array)};
}
template<class T>
std::vector<T> ReadVector(const Json& value, T (*reader)(const Json&)) {
	std::vector<T> result;
	const auto& array = AsArray(value);
	result.reserve(array.size());
	for (const auto& item : array) result.push_back(reader(item));
	return result;
}

Json ToJson(const std::string& value) { return String(value); }
Json ToJson(bool value) { return Boolean(value); }
Json ToJson(std::uint64_t value) { return Unsigned(value); }
Json ToJson(unsigned value) { return Unsigned(value); }
Json ToJson(std::uint16_t value) { return Unsigned(value); }
Json ToJson(std::int64_t value) { return Signed(value); }
Json ToJson(std::chrono::microseconds value) {
	using Rep = std::chrono::microseconds::rep;
	static_assert(std::is_integral_v<Rep> && std::is_signed_v<Rep> && sizeof(Rep) <= sizeof(std::int64_t));
	return Signed(static_cast<std::int64_t>(value.count()));
}
Json ToJson(p3::UtcTime value) {
	using Rep = std::chrono::milliseconds::rep;
	static_assert(std::is_integral_v<Rep> && std::is_signed_v<Rep> && sizeof(Rep) <= sizeof(std::int64_t));
	return Signed(static_cast<std::int64_t>(value.time_since_epoch().count()));
}

template<class E>
Json ToJsonEnum(E value) { return String(std::string(EnumName(value))); }

Json ToJson(const p3::Error& value) {
	return ObjectValue({{"code", ToJsonEnum(value.code)}, {"sanitizedMessage", ToJson(value.sanitizedMessage)}});
}
Json ToJson(const p3::ProcessIdentity& value) {
	return ObjectValue({{"controllerSessionId", ToJson(value.controllerSessionId)}, {"generation", ToJson(value.generation)}, {"processId", ToJson(value.processId)}, {"creationToken", ToJson(value.creationToken)}});
}
Json ToJson(const p3::ProcessObservation& value) {
	return ObjectValue({{"identity", ToJson(value.identity)}, {"state", ToJsonEnum(value.state)}, {"observedAt", ToJson(value.observedAt)}, {"exitCode", OptionalJson(value.exitCode)}, {"controllerRequestedStop", ToJson(value.controllerRequestedStop)}});
}
Json ToJson(const p3::FlowKey& value) {
	return ObjectValue({{"clientAddress", ToJson(value.clientAddress)}, {"clientPort", ToJson(value.clientPort)}, {"serverAddress", ToJson(value.serverAddress)}, {"serverPort", ToJson(value.serverPort)}});
}
Json ToJson(const p3::ConnectionSnapshot& value) {
	return ObjectValue({{"flow", ToJson(value.flow)}, {"queryStartedAt", ToJson(value.queryStartedAt)}, {"queryFinishedAt", ToJson(value.queryFinishedAt)}, {"expectedTarget", OptionalJson(value.expectedTarget)}, {"attribution", ToJsonEnum(value.attribution)}});
}
Json ToJson(const p3::HttpObservation& value) {
	return ObjectValue({{"flow", ToJson(value.flow)}, {"requestOrdinal", ToJson(value.requestOrdinal)}, {"method", ToJsonEnum(value.method)}, {"outcome", ToJsonEnum(value.outcome)}, {"statusCode", OptionalJson(value.statusCode)}, {"observedInterval", OptionalJson(value.observedInterval)}, {"observedAt", ToJson(value.observedAt)}, {"captureUncertain", ToJson(value.captureUncertain)}, {"ownerSnapshot", OptionalJson(value.ownerSnapshot)}});
}
Json ToJson(const p3::DatabaseCheck& value) {
	return ObjectValue({{"integrity", ToJsonEnum(value.integrity)}, {"foreignKeys", ToJsonEnum(value.foreignKeys)}, {"writersConfirmedStopped", ToJson(value.writersConfirmedStopped)}, {"checkedAt", ToJson(value.checkedAt)}, {"sanitizedDetail", ToJson(value.sanitizedDetail)}, {"checkedGeneration", ToJson(value.checkedGeneration)}, {"configuredDatabaseKey", ToJson(value.configuredDatabaseKey)}});
}
const char* ObservationName(const p3::ProcessObservation&) { return "ProcessObservation"; }
const char* ObservationName(const p3::HttpObservation&) { return "HttpObservation"; }
const char* ObservationName(const p3::DatabaseCheck&) { return "DatabaseCheck"; }
const char* ObservationName(const p3::Error&) { return "Error"; }
Json ToJson(const p3::Evidence& value) {
	const bool matchesKind = std::visit([&](const auto& item) {
		using Observation = std::decay_t<decltype(item)>;
		if constexpr (std::is_same_v<Observation, p3::ProcessObservation>) return value.kind == p3::EvidenceKind::Process;
		if constexpr (std::is_same_v<Observation, p3::HttpObservation>) return value.kind == p3::EvidenceKind::Http;
		if constexpr (std::is_same_v<Observation, p3::DatabaseCheck>) return value.kind == p3::EvidenceKind::Database;
		if constexpr (std::is_same_v<Observation, p3::Error>) return value.kind == p3::EvidenceKind::Failure;
	}, value.observation);
	if (!matchesKind) throw CodecError("EvidenceKind does not match observation alternative");
	Json observation = std::visit([](const auto& item) {
		return ObjectValue({{ObservationName(item), ToJson(item)}});
	}, value.observation);
	return ObjectValue({{"id", ToJson(value.id)}, {"observedAt", ToJson(value.observedAt)}, {"kind", ToJsonEnum(value.kind)}, {"observation", std::move(observation)}});
}
Json ToJson(const p3::RuleAudit& value) {
	return ObjectValue({{"rulesetVersion", ToJson(value.rulesetVersion)}, {"matchedRuleId", OptionalJson(value.matchedRuleId)}, {"evidenceRefs", VectorJson(value.evidenceRefs)}, {"evaluatedAt", ToJson(value.evaluatedAt)}});
}
Json ToJson(const p3::RepairPlan& value) {
	return ObjectValue({{"id", ToJson(value.id)}, {"incidentId", ToJson(value.incidentId)}, {"revision", ToJson(value.revision)}, {"action", ToJsonEnum(value.action)}, {"expectedProcess", ToJson(value.expectedProcess)}, {"evidenceRefs", VectorJson(value.evidenceRefs)}, {"createdAt", ToJson(value.createdAt)}, {"expiresAt", ToJson(value.expiresAt)}, {"explanation", ToJson(value.explanation)}});
}
Json ToJson(const p3::Approval& value) {
	return ObjectValue({{"id", ToJson(value.id)}, {"planId", ToJson(value.planId)}, {"planRevision", ToJson(value.planRevision)}, {"incidentId", ToJson(value.incidentId)}, {"incidentRevision", ToJson(value.incidentRevision)}, {"decision", ToJsonEnum(value.decision)}, {"decidedAt", ToJson(value.decidedAt)}, {"operatorLabel", ToJson(value.operatorLabel)}});
}
Json ToJson(const p3::Incident& value) {
	return ObjectValue({{"id", ToJson(value.id)}, {"revision", ToJson(value.revision)}, {"status", ToJsonEnum(value.status)}, {"kind", ToJsonEnum(value.kind)}, {"detectedAt", ToJson(value.detectedAt)}, {"evidence", VectorJson(value.evidence)}, {"plans", VectorJson(value.plans)}, {"approvals", VectorJson(value.approvals)}, {"ruleAudits", VectorJson(value.ruleAudits)}});
}
Json ToJson(const p3::RepairAttempt& value) {
	return ObjectValue({{"id", ToJson(value.id)}, {"incidentId", ToJson(value.incidentId)}, {"planId", ToJson(value.planId)}, {"planRevision", ToJson(value.planRevision)}, {"approvalId", ToJson(value.approvalId)}, {"status", ToJsonEnum(value.status)}, {"preparedAt", ToJson(value.preparedAt)}, {"dispatchClaimedAt", OptionalJson(value.dispatchClaimedAt)}});
}
Json ToJson(const p3::PreparedAttemptTermination& value) {
	return ObjectValue({{"attemptId", ToJson(value.attemptId)}, {"terminatedAt", ToJson(value.terminatedAt)}, {"reasonCode", ToJson(value.reasonCode)}});
}
Json ToJson(const p3::ExecutionResult& value) {
	return ObjectValue({{"attemptId", ToJson(value.attemptId)}, {"outcome", ToJsonEnum(value.outcome)}, {"resultingProcess", OptionalJson(value.resultingProcess)}, {"failure", OptionalJson(value.failure)}, {"finishedAt", ToJson(value.finishedAt)}});
}
Json ToJson(const p3::VerificationBatch& value) {
	return ObjectValue({{"attemptId", ToJson(value.attemptId)}, {"processCheck", ToJsonEnum(value.processCheck)}, {"databaseCheck", ToJsonEnum(value.databaseCheck)}, {"functionalCheck", ToJsonEnum(value.functionalCheck)}, {"evidence", VectorJson(value.evidence)}});
}
Json ToJson(const p3::IncidentRecord& value) {
	return ObjectValue({{"formatVersion", Unsigned(1)}, {"recordVersion", ToJson(value.recordVersion)}, {"incident", ToJson(value.incident)}, {"attempts", VectorJson(value.attempts)}, {"preparedTerminations", VectorJson(value.preparedTerminations)}, {"executions", VectorJson(value.executions)}, {"verifications", VectorJson(value.verifications)}, {"acceptedEventIds", VectorJson(value.acceptedEventIds)}});
}

template<class T>
T ReadUnsignedValue(const Json& value) { return ReadUnsigned<T>(value); }
template<class T>
T ReadTime(const Json& value) {
	using Rep = std::chrono::milliseconds::rep;
	static_assert(std::is_integral_v<Rep> && std::is_signed_v<Rep> && sizeof(Rep) <= sizeof(std::int64_t));
	return p3::UtcTime{std::chrono::milliseconds{ReadSigned<Rep>(value)}};
}
template<class Duration>
Duration ReadDuration(const Json& value) {
	using Rep = typename Duration::rep;
	static_assert(std::is_integral_v<Rep> && std::is_signed_v<Rep> && sizeof(Rep) <= sizeof(std::int64_t));
	return Duration{ReadSigned<Rep>(value)};
}
std::string ReadString(const Json& value) { return AsString(value); }
bool ReadBool(const Json& value) { return AsBoolean(value); }

p3::Error ReadError(const Json& value) {
	RequireKeys(value, {"code", "sanitizedMessage"});
	return {ReadEnum<p3::ErrorCode>(Get(value, "code")), ReadString(Get(value, "sanitizedMessage"))};
}
p3::ProcessIdentity ReadProcessIdentity(const Json& value) {
	RequireKeys(value, {"controllerSessionId", "generation", "processId", "creationToken"});
	return {ReadString(Get(value, "controllerSessionId")), ReadUnsigned<p3::Version>(Get(value, "generation")), ReadUInt64(Get(value, "processId")), ReadString(Get(value, "creationToken"))};
}
p3::ProcessObservation ReadProcessObservation(const Json& value) {
	RequireKeys(value, {"identity", "state", "observedAt", "exitCode", "controllerRequestedStop"});
	return {ReadProcessIdentity(Get(value, "identity")), ReadEnum<p3::ProcessState>(Get(value, "state")), ReadTime<p3::UtcTime>(Get(value, "observedAt")), ReadOptional<std::uint32_t>(Get(value, "exitCode"), ReadUnsignedValue<std::uint32_t>), ReadBool(Get(value, "controllerRequestedStop"))};
}
p3::FlowKey ReadFlowKey(const Json& value) {
	RequireKeys(value, {"clientAddress", "clientPort", "serverAddress", "serverPort"});
	return {ReadString(Get(value, "clientAddress")), ReadUnsigned<std::uint16_t>(Get(value, "clientPort")), ReadString(Get(value, "serverAddress")), ReadUnsigned<std::uint16_t>(Get(value, "serverPort"))};
}
p3::ConnectionSnapshot ReadConnectionSnapshot(const Json& value) {
	RequireKeys(value, {"flow", "queryStartedAt", "queryFinishedAt", "expectedTarget", "attribution"});
	return {ReadFlowKey(Get(value, "flow")), ReadTime<p3::UtcTime>(Get(value, "queryStartedAt")), ReadTime<p3::UtcTime>(Get(value, "queryFinishedAt")), ReadOptional<p3::ProcessIdentity>(Get(value, "expectedTarget"), ReadProcessIdentity), ReadEnum<p3::Attribution>(Get(value, "attribution"))};
}
p3::HttpObservation ReadHttpObservation(const Json& value) {
	RequireKeys(value, {"flow", "requestOrdinal", "method", "outcome", "statusCode", "observedInterval", "observedAt", "captureUncertain", "ownerSnapshot"});
	return {ReadFlowKey(Get(value, "flow")), ReadUInt64(Get(value, "requestOrdinal")), ReadEnum<p3::HttpMethod>(Get(value, "method")), ReadEnum<p3::HttpOutcome>(Get(value, "outcome")), ReadOptional<unsigned>(Get(value, "statusCode"), ReadUnsignedValue<unsigned>), ReadOptional<std::chrono::microseconds>(Get(value, "observedInterval"), ReadDuration<std::chrono::microseconds>), ReadTime<p3::UtcTime>(Get(value, "observedAt")), ReadBool(Get(value, "captureUncertain")), ReadOptional<p3::ConnectionSnapshot>(Get(value, "ownerSnapshot"), ReadConnectionSnapshot)};
}
p3::DatabaseCheck ReadDatabaseCheck(const Json& value) {
	RequireKeys(value, {"integrity", "foreignKeys", "writersConfirmedStopped", "checkedAt", "sanitizedDetail", "checkedGeneration", "configuredDatabaseKey"});
	return {ReadEnum<p3::CheckOutcome>(Get(value, "integrity")), ReadEnum<p3::CheckOutcome>(Get(value, "foreignKeys")), ReadBool(Get(value, "writersConfirmedStopped")), ReadTime<p3::UtcTime>(Get(value, "checkedAt")), ReadString(Get(value, "sanitizedDetail")), ReadProcessIdentity(Get(value, "checkedGeneration")), ReadString(Get(value, "configuredDatabaseKey"))};
}
p3::Evidence ReadEvidence(const Json& value) {
	RequireKeys(value, {"id", "observedAt", "kind", "observation"});
	const auto kind = ReadEnum<p3::EvidenceKind>(Get(value, "kind"));
	const auto& observation = Get(value, "observation");
	switch (kind) {
	case p3::EvidenceKind::Process:
		RequireKeys(observation, {"ProcessObservation"});
		return {ReadString(Get(value, "id")), ReadTime<p3::UtcTime>(Get(value, "observedAt")), kind, ReadProcessObservation(Get(observation, "ProcessObservation"))};
	case p3::EvidenceKind::Http:
		RequireKeys(observation, {"HttpObservation"});
		return {ReadString(Get(value, "id")), ReadTime<p3::UtcTime>(Get(value, "observedAt")), kind, ReadHttpObservation(Get(observation, "HttpObservation"))};
	case p3::EvidenceKind::Database:
		RequireKeys(observation, {"DatabaseCheck"});
		return {ReadString(Get(value, "id")), ReadTime<p3::UtcTime>(Get(value, "observedAt")), kind, ReadDatabaseCheck(Get(observation, "DatabaseCheck"))};
	case p3::EvidenceKind::Failure:
		RequireKeys(observation, {"Error"});
		return {ReadString(Get(value, "id")), ReadTime<p3::UtcTime>(Get(value, "observedAt")), kind, ReadError(Get(observation, "Error"))};
	}
	throw CodecError("invalid evidence kind");
}
p3::RuleAudit ReadRuleAudit(const Json& value) {
	RequireKeys(value, {"rulesetVersion", "matchedRuleId", "evidenceRefs", "evaluatedAt"});
	return {ReadString(Get(value, "rulesetVersion")), ReadOptional<std::string>(Get(value, "matchedRuleId"), ReadString), ReadVector<p3::EvidenceId>(Get(value, "evidenceRefs"), ReadString), ReadTime<p3::UtcTime>(Get(value, "evaluatedAt"))};
}
p3::RepairPlan ReadRepairPlan(const Json& value) {
	RequireKeys(value, {"id", "incidentId", "revision", "action", "expectedProcess", "evidenceRefs", "createdAt", "expiresAt", "explanation"});
	return {ReadString(Get(value, "id")), ReadString(Get(value, "incidentId")), ReadUnsigned<p3::Version>(Get(value, "revision")), ReadEnum<p3::ActionId>(Get(value, "action")), ReadProcessIdentity(Get(value, "expectedProcess")), ReadVector<p3::EvidenceId>(Get(value, "evidenceRefs"), ReadString), ReadTime<p3::UtcTime>(Get(value, "createdAt")), ReadTime<p3::UtcTime>(Get(value, "expiresAt")), ReadString(Get(value, "explanation"))};
}
p3::Approval ReadApproval(const Json& value) {
	RequireKeys(value, {"id", "planId", "planRevision", "incidentId", "incidentRevision", "decision", "decidedAt", "operatorLabel"});
	return {ReadString(Get(value, "id")), ReadString(Get(value, "planId")), ReadUnsigned<p3::Version>(Get(value, "planRevision")), ReadString(Get(value, "incidentId")), ReadUnsigned<p3::Version>(Get(value, "incidentRevision")), ReadEnum<p3::ApprovalDecision>(Get(value, "decision")), ReadTime<p3::UtcTime>(Get(value, "decidedAt")), ReadString(Get(value, "operatorLabel"))};
}
p3::Incident ReadIncident(const Json& value) {
	RequireKeys(value, {"id", "revision", "status", "kind", "detectedAt", "evidence", "plans", "approvals", "ruleAudits"});
	return {ReadString(Get(value, "id")), ReadUnsigned<p3::Version>(Get(value, "revision")), ReadEnum<p3::IncidentStatus>(Get(value, "status")), ReadEnum<p3::IncidentKind>(Get(value, "kind")), ReadTime<p3::UtcTime>(Get(value, "detectedAt")), ReadVector<p3::Evidence>(Get(value, "evidence"), ReadEvidence), ReadVector<p3::RepairPlan>(Get(value, "plans"), ReadRepairPlan), ReadVector<p3::Approval>(Get(value, "approvals"), ReadApproval), ReadVector<p3::RuleAudit>(Get(value, "ruleAudits"), ReadRuleAudit)};
}
p3::RepairAttempt ReadRepairAttempt(const Json& value) {
	RequireKeys(value, {"id", "incidentId", "planId", "planRevision", "approvalId", "status", "preparedAt", "dispatchClaimedAt"});
	return {ReadString(Get(value, "id")), ReadString(Get(value, "incidentId")), ReadString(Get(value, "planId")), ReadUnsigned<p3::Version>(Get(value, "planRevision")), ReadString(Get(value, "approvalId")), ReadEnum<p3::AttemptStatus>(Get(value, "status")), ReadTime<p3::UtcTime>(Get(value, "preparedAt")), ReadOptional<p3::UtcTime>(Get(value, "dispatchClaimedAt"), ReadTime<p3::UtcTime>)};
}
p3::PreparedAttemptTermination ReadPreparedAttemptTermination(const Json& value) {
	RequireKeys(value, {"attemptId", "terminatedAt", "reasonCode"});
	return {ReadString(Get(value, "attemptId")), ReadTime<p3::UtcTime>(Get(value, "terminatedAt")), ReadString(Get(value, "reasonCode"))};
}
p3::ExecutionResult ReadExecutionResult(const Json& value) {
	RequireKeys(value, {"attemptId", "outcome", "resultingProcess", "failure", "finishedAt"});
	return {ReadString(Get(value, "attemptId")), ReadEnum<p3::ExecutionOutcome>(Get(value, "outcome")), ReadOptional<p3::ProcessObservation>(Get(value, "resultingProcess"), ReadProcessObservation), ReadOptional<p3::Error>(Get(value, "failure"), ReadError), ReadTime<p3::UtcTime>(Get(value, "finishedAt"))};
}
p3::VerificationBatch ReadVerificationBatch(const Json& value) {
	RequireKeys(value, {"attemptId", "processCheck", "databaseCheck", "functionalCheck", "evidence"});
	return {ReadString(Get(value, "attemptId")), ReadEnum<p3::CheckOutcome>(Get(value, "processCheck")), ReadEnum<p3::CheckOutcome>(Get(value, "databaseCheck")), ReadEnum<p3::CheckOutcome>(Get(value, "functionalCheck")), ReadVector<p3::Evidence>(Get(value, "evidence"), ReadEvidence)};
}
p3::IncidentRecord ReadIncidentRecord(const Json& value) {
	RequireKeys(value, {"formatVersion", "recordVersion", "incident", "attempts", "preparedTerminations", "executions", "verifications", "acceptedEventIds"});
	if (ReadUInt64(Get(value, "formatVersion")) != 1) throw CodecError("unsupported formatVersion");
	return {ReadUnsigned<p3::Version>(Get(value, "recordVersion")), ReadIncident(Get(value, "incident")), ReadVector<p3::RepairAttempt>(Get(value, "attempts"), ReadRepairAttempt), ReadVector<p3::PreparedAttemptTermination>(Get(value, "preparedTerminations"), ReadPreparedAttemptTermination), ReadVector<p3::ExecutionResult>(Get(value, "executions"), ReadExecutionResult), ReadVector<p3::VerificationBatch>(Get(value, "verifications"), ReadVerificationBatch), ReadVector<p3::EventId>(Get(value, "acceptedEventIds"), ReadString)};
}

bool StartsWithBom(std::string_view input) {
	return input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xef && static_cast<unsigned char>(input[1]) == 0xbb && static_cast<unsigned char>(input[2]) == 0xbf;
}

} // namespace

std::string Encode(const p3_draft::IncidentRecord& record) {
	Json document = ToJson(record);
	std::string result;
	WriteJson(result, document);
	if (result.size() > kMaxRecordBytes) throw CodecError("serialized IncidentRecord exceeds byte limit");
	return result;
}

p3_draft::IncidentRecord Decode(std::string_view bytes) {
	if (bytes.size() > kMaxRecordBytes) throw CodecError("IncidentRecord input exceeds byte limit");
	if (StartsWithBom(bytes)) throw CodecError("UTF-8 BOM is not permitted");
	if (!IsValidUtf8(bytes)) throw CodecError("input is not valid UTF-8");
	return ReadIncidentRecord(Parser(bytes).Parse());
}

void ValidateJsonParserInput(std::string_view bytes) {
	if (StartsWithBom(bytes)) throw CodecError("UTF-8 BOM is not permitted");
	if (!IsValidUtf8(bytes)) throw CodecError("input is not valid UTF-8");
	(void)Parser(bytes).Parse();
}

} // namespace rivive::rs24::incident_codec_detail
