#include "IncidentJsonCodecInternal.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace codec = ::rivive::rs24::incident_codec_detail;
namespace p3 = ::rivive::p3_draft;
namespace {

const std::string kReference = R"JSON({"formatVersion":1,"recordVersion":8,"incident":{"id":"inc-01","revision":5,"status":"NeedsReview","kind":"DatabaseCheckFailed","detectedAt":1735689600000,"evidence":[{"id":"ev-process","observedAt":1735689600100,"kind":"Process","observation":{"ProcessObservation":{"identity":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"state":"Exited","observedAt":1735689600100,"exitCode":0,"controllerRequestedStop":false}}},{"id":"ev-http","observedAt":1735689600200,"kind":"Http","observation":{"HttpObservation":{"flow":{"clientAddress":"127.0.0.1","clientPort":49152,"serverAddress":"127.0.0.1","serverPort":8080},"requestOrdinal":1,"method":"Get","outcome":"Completed","statusCode":200,"observedInterval":1200,"observedAt":1735689600200,"captureUncertain":false,"ownerSnapshot":{"flow":{"clientAddress":"127.0.0.1","clientPort":49152,"serverAddress":"127.0.0.1","serverPort":8080},"queryStartedAt":1735689600150,"queryFinishedAt":1735689600200,"expectedTarget":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"attribution":"SnapshotCandidate"}}}},{"id":"ev-database","observedAt":1735689600300,"kind":"Database","observation":{"DatabaseCheck":{"integrity":"Failed","foreignKeys":"Passed","writersConfirmedStopped":true,"checkedAt":1735689600300,"sanitizedDetail":"integrity check failed","checkedGeneration":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"configuredDatabaseKey":"db-key-01"}}},{"id":"ev-failure","observedAt":1735689600400,"kind":"Failure","observation":{"Error":{"code":"StorageUnavailable","sanitizedMessage":"synthetic failure"}}}],"plans":[{"id":"plan-start","incidentId":"inc-01","revision":1,"action":"StartStoppedOwnedTarget","expectedProcess":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"evidenceRefs":["ev-process","ev-http"],"createdAt":1735689600500,"expiresAt":1735689900500,"explanation":"Synthetic start plan"},{"id":"plan-stop","incidentId":"inc-01","revision":2,"action":"ForceStopOwnedTarget","expectedProcess":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"evidenceRefs":["ev-process","ev-database"],"createdAt":1735689600600,"expiresAt":1735689900600,"explanation":"Synthetic reviewed stop plan"}],"approvals":[{"id":"approval-start","planId":"plan-start","planRevision":1,"incidentId":"inc-01","incidentRevision":3,"decision":"Approve","decidedAt":1735689600700,"operatorLabel":"Operator A"},{"id":"approval-stop","planId":"plan-stop","planRevision":2,"incidentId":"inc-01","incidentRevision":4,"decision":"Approve","decidedAt":1735689600800,"operatorLabel":"Operator B"}],"ruleAudits":[{"rulesetVersion":"rules-v1","matchedRuleId":"RULE-1","evidenceRefs":["ev-process","ev-http"],"evaluatedAt":1735689600450}]},"attempts":[{"id":"attempt-retired","incidentId":"inc-01","planId":"plan-start","planRevision":1,"approvalId":"approval-start","status":"Prepared","preparedAt":1735689600900,"dispatchClaimedAt":null},{"id":"attempt-run","incidentId":"inc-01","planId":"plan-stop","planRevision":2,"approvalId":"approval-stop","status":"Failed","preparedAt":1735689601000,"dispatchClaimedAt":1735689601100}],"preparedTerminations":[{"attemptId":"attempt-retired","terminatedAt":1735689601200,"reasonCode":"ControllerRestart"}],"executions":[{"attemptId":"attempt-run","outcome":"KnownFailure","resultingProcess":{"identity":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"state":"Exited","observedAt":1735689601300,"exitCode":1,"controllerRequestedStop":true},"failure":{"code":"StorageUnavailable","sanitizedMessage":"synthetic execution failure"},"finishedAt":1735689601400}],"verifications":[{"attemptId":"attempt-run","processCheck":"Inconclusive","databaseCheck":"Failed","functionalCheck":"NotRun","evidence":[{"id":"ev-database","observedAt":1735689600300,"kind":"Database","observation":{"DatabaseCheck":{"integrity":"Failed","foreignKeys":"Passed","writersConfirmedStopped":true,"checkedAt":1735689600300,"sanitizedDetail":"integrity check failed","checkedGeneration":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"configuredDatabaseKey":"db-key-01"}}}]}],"acceptedEventIds":["event-01"]})JSON";

void Require(bool condition, const char* message) {
	if (!condition) throw std::runtime_error(message);
}
template<class Action>
void RequireThrows(Action action, const char* message) {
	bool threw = false;
	try { action(); } catch (const std::exception&) { threw = true; }
	Require(threw, message);
}
void ReplaceOnce(std::string& value, std::string_view from, std::string_view to) {
	const auto position = value.find(from);
	if (position == std::string::npos) throw std::runtime_error("test replacement target not found");
	value.replace(position, from.size(), to);
}
p3::IncidentRecord FixtureRecord() { return codec::Decode(kReference); }

void TestFixture() {
	const auto record = FixtureRecord();
	Require(kReference.size() == 4372, "reference fixture byte count changed");
	Require(codec::Encode(record) == kReference, "canonical bytes differ from reviewed reference fixture");
}
void TestRoundTripAndArrayOrder() {
	const auto record = FixtureRecord();
	const auto first = codec::Encode(record);
	const auto reopened = codec::Decode(first);
	const auto second = codec::Encode(reopened);
	Require(first == second, "round-trip bytes changed");
	Require(reopened.incident.evidence.size() == 4 && reopened.incident.evidence[0].id == "ev-process" && reopened.incident.evidence[3].id == "ev-failure", "evidence order changed");
	Require(reopened.attempts.size() == 2 && reopened.attempts[0].id == "attempt-retired", "attempt order changed");
}
void TestMalformedAndDuplicateKeys() {
	auto unknownVersion = kReference;
	ReplaceOnce(unknownVersion, "\"formatVersion\":1", "\"formatVersion\":2");
	RequireThrows([&] { (void)codec::Decode(unknownVersion); }, "unknown format version was accepted");

	auto unknownRoot = kReference;
	unknownRoot.insert(unknownRoot.size() - 1, ",\"unexpected\":0");
	RequireThrows([&] { (void)codec::Decode(unknownRoot); }, "unknown root field was accepted");

	auto duplicateEscaped = kReference;
	ReplaceOnce(duplicateEscaped, "\"formatVersion\":1,", "\"formatVersion\":1,\"\\u0066ormatVersion\":1,");
	RequireThrows([&] { (void)codec::Decode(duplicateEscaped); }, "escaped duplicate key was accepted");

	auto unknownNested = kReference;
	ReplaceOnce(unknownNested, "\"id\":\"inc-01\",\"revision\"", "\"id\":\"inc-01\",\"extra\":0,\"revision\"");
	RequireThrows([&] { (void)codec::Decode(unknownNested); }, "unknown nested field was accepted");
	RequireThrows([] { (void)codec::Decode("{}"); }, "missing fields were accepted");
	RequireThrows([] { (void)codec::Decode(kReference + "x"); }, "trailing data was accepted");
	RequireThrows([] { (void)codec::Decode("{\"a\":1.0}"); }, "fractional number was accepted");
	RequireThrows([] { (void)codec::Decode("{\"a\":\"\\q\"}"); }, "malformed escape was accepted");
}
void TestUtf8AndPreservation() {
	RequireThrows([] { (void)codec::Decode(std::string("\xef\xbb\xbf") + kReference); }, "UTF-8 BOM was accepted");
	auto invalidUtf8 = kReference;
	ReplaceOnce(invalidUtf8, "inc-01", std::string("inc-") + char(0xc0) + "01");
	RequireThrows([&] { (void)codec::Decode(invalidUtf8); }, "invalid UTF-8 was accepted");
	auto loneSurrogate = kReference;
	ReplaceOnce(loneSurrogate, "\"inc-01\"", "\"\\uD800\"");
	RequireThrows([&] { (void)codec::Decode(loneSurrogate); }, "unpaired surrogate was accepted");

	auto decomposed = kReference;
	ReplaceOnce(decomposed, "Operator A", "Cafe\xcc\x81");
	const auto decoded = codec::Decode(decomposed);
	Require(decoded.incident.approvals[0].operatorLabel == std::string("Cafe\xcc\x81"), "Unicode was normalized or altered");
	Require(codec::Encode(decoded) == decomposed, "UTF-8 text bytes changed during round-trip");
	auto badValue = FixtureRecord();
	badValue.incident.approvals[0].operatorLabel = std::string(1, char(0xff));
	RequireThrows([&] { (void)codec::Encode(badValue); }, "invalid UTF-8 in C++ value was serialized");
}
void TestEnumsAndVariantMismatch() {
	auto badEnum = kReference;
	ReplaceOnce(badEnum, "\"NeedsReview\"", "\"needsReview\"");
	RequireThrows([&] { (void)codec::Decode(badEnum); }, "case-insensitive enum was accepted");

	auto mismatch = kReference;
	ReplaceOnce(mismatch, "\"kind\":\"Process\"", "\"kind\":\"Http\"");
	RequireThrows([&] { (void)codec::Decode(mismatch); }, "EvidenceKind/variant mismatch was accepted");
	auto mismatchedRecord = FixtureRecord();
	mismatchedRecord.incident.evidence[0].kind = p3::EvidenceKind::Http;
	RequireThrows([&] { (void)codec::Encode(mismatchedRecord); }, "encoder accepted EvidenceKind/variant mismatch");

	auto numericEnum = kReference;
	ReplaceOnce(numericEnum, "\"status\":\"NeedsReview\"", "\"status\":8");
	RequireThrows([&] { (void)codec::Decode(numericEnum); }, "numeric enum was accepted");
}
void TestIntegerBoundaries() {
	auto maxUnsigned = kReference;
	ReplaceOnce(maxUnsigned, "\"recordVersion\":8", "\"recordVersion\":18446744073709551615");
	const auto decodedMaxUnsigned = codec::Decode(maxUnsigned);
	Require(decodedMaxUnsigned.recordVersion == std::numeric_limits<std::uint64_t>::max(), "uint64 maximum was not preserved");
	Require(codec::Encode(decodedMaxUnsigned).find("\"recordVersion\":18446744073709551615") != std::string::npos, "uint64 maximum was not serialized exactly");
	ReplaceOnce(maxUnsigned, "18446744073709551615", "18446744073709551616");
	RequireThrows([&] { (void)codec::Decode(maxUnsigned); }, "uint64 overflow was accepted");

	auto maxTime = kReference;
	ReplaceOnce(maxTime, "\"detectedAt\":1735689600000", "\"detectedAt\":9223372036854775807");
	const auto decodedMaxTime = codec::Decode(maxTime);
	Require(decodedMaxTime.incident.detectedAt.time_since_epoch().count() == std::numeric_limits<std::int64_t>::max(), "int64 timestamp maximum was not preserved");
	const auto maxTimeBytes = codec::Encode(decodedMaxTime);
	Require(maxTimeBytes.find("\"detectedAt\":9223372036854775807") != std::string::npos, "int64 timestamp maximum was not serialized exactly");
	Require(codec::Decode(maxTimeBytes).incident.detectedAt.time_since_epoch().count() == std::numeric_limits<std::int64_t>::max(), "int64 timestamp maximum did not round-trip");
	ReplaceOnce(maxTime, "9223372036854775807", "9223372036854775808");
	RequireThrows([&] { (void)codec::Decode(maxTime); }, "timestamp overflow was accepted");

	auto maxPort = kReference;
	ReplaceOnce(maxPort, "\"clientPort\":49152", "\"clientPort\":65535");
	Require(codec::Decode(maxPort).incident.evidence.size() == 4, "uint16 maximum port rejected");
	ReplaceOnce(maxPort, "65535", "65536");
	RequireThrows([&] { (void)codec::Decode(maxPort); }, "uint16 overflow was accepted");

	auto maxExitCode = kReference;
	ReplaceOnce(maxExitCode, "\"exitCode\":0", "\"exitCode\":4294967295");
	Require(std::get<p3::ProcessObservation>(codec::Decode(maxExitCode).incident.evidence[0].observation).exitCode == std::numeric_limits<std::uint32_t>::max(), "uint32 maximum was not preserved");
	ReplaceOnce(maxExitCode, "4294967295", "4294967296");
	RequireThrows([&] { (void)codec::Decode(maxExitCode); }, "uint32 overflow was accepted");

	auto minTime = kReference;
	ReplaceOnce(minTime, "\"detectedAt\":1735689600000", "\"detectedAt\":-9223372036854775808");
	const auto decodedMinTime = codec::Decode(minTime);
	Require(decodedMinTime.incident.detectedAt.time_since_epoch().count() == std::numeric_limits<std::int64_t>::min(), "int64 timestamp minimum was not preserved");
	const auto minTimeBytes = codec::Encode(decodedMinTime);
	Require(minTimeBytes.find("\"detectedAt\":-9223372036854775808") != std::string::npos, "int64 timestamp minimum was not serialized exactly");
	Require(codec::Decode(minTimeBytes).incident.detectedAt.time_since_epoch().count() == std::numeric_limits<std::int64_t>::min(), "int64 timestamp minimum did not round-trip");
	ReplaceOnce(minTime, "-9223372036854775808", "-9223372036854775809");
	RequireThrows([&] { (void)codec::Decode(minTime); }, "timestamp underflow was accepted");

	auto maxInterval = FixtureRecord();
	std::get<p3::HttpObservation>(maxInterval.incident.evidence[1].observation).observedInterval = std::chrono::microseconds::max();
	const auto intervalBytes = codec::Encode(maxInterval);
	Require(intervalBytes.find("\"observedInterval\":9223372036854775807") != std::string::npos, "microsecond maximum was not serialized as an exact integer");
	const auto decodedInterval = codec::Decode(intervalBytes);
	Require(std::get<p3::HttpObservation>(decodedInterval.incident.evidence[1].observation).observedInterval == std::chrono::microseconds::max(), "microsecond maximum did not round-trip");

	auto negativeUnsigned = kReference;
	ReplaceOnce(negativeUnsigned, "\"recordVersion\":8", "\"recordVersion\":-1");
	RequireThrows([&] { (void)codec::Decode(negativeUnsigned); }, "negative unsigned value was accepted");
}
void TestSizeLimit() {
	auto record = FixtureRecord();
	const auto baseline = codec::Encode(record).size();
	const auto oldLength = record.incident.ruleAudits[0].rulesetVersion.size();
	record.incident.ruleAudits[0].rulesetVersion.assign(codec::kMaxRecordBytes - baseline + oldLength, 'x');
	const auto atLimit = codec::Encode(record);
	Require(atLimit.size() == codec::kMaxRecordBytes, "exact byte limit was not accepted");
	Require(codec::Decode(atLimit).incident.ruleAudits[0].rulesetVersion == record.incident.ruleAudits[0].rulesetVersion, "exact-limit record did not decode");
	record.incident.ruleAudits[0].rulesetVersion.push_back('x');
	RequireThrows([&] { (void)codec::Encode(record); }, "over-limit serialization was accepted");
	auto overLimitBytes = atLimit;
	ReplaceOnce(overLimitBytes, "\"rulesetVersion\":\"", "\"rulesetVersion\":\"x");
	Require(overLimitBytes.size() == codec::kMaxRecordBytes + 1, "over-limit input construction failed");
	RequireThrows([&] { (void)codec::Decode(overLimitBytes); }, "over-limit input was accepted");
}
void TestParserDepthLimit() {
	auto nested = [](int levels) {
		std::string value(static_cast<std::size_t>(levels), '[');
		value += '0';
		value.append(static_cast<std::size_t>(levels), ']');
		return value;
	};
	codec::ValidateJsonParserInput(nested(codec::kMaxJsonDepth));
	RequireThrows([&] { codec::ValidateJsonParserInput(nested(codec::kMaxJsonDepth + 1)); }, "parser accepted depth 33");
}
void TestEscapingAndEmptyValues() {
	auto record = FixtureRecord();
	record.incident.approvals[0].operatorLabel = "quote\" slash/ line\n tab\t";
	record.attempts.clear();
	record.preparedTerminations.clear();
	record.executions.clear();
	record.verifications.clear();
	record.acceptedEventIds.clear();
	record.incident.approvals[1].operatorLabel.clear();
	std::get<p3::ProcessObservation>(record.incident.evidence[0].observation).exitCode.reset();
	auto serialized = codec::Encode(record);
	Require(serialized.find("quote\\\" slash/ line\\n tab\\t") != std::string::npos, "string escaping or slash policy changed");
	Require(serialized.find("\"attempts\":[]") != std::string::npos && serialized.find("\"acceptedEventIds\":[]") != std::string::npos, "empty vectors did not encode as arrays");
	Require(serialized.find("\"exitCode\":null") != std::string::npos, "absent optional did not encode as null");
	const auto decoded = codec::Decode(serialized);
	Require(codec::Encode(decoded) == serialized, "escaped value did not round-trip");
}

using Test = void (*)();
const std::pair<const char*, Test> kTests[] = {
	{"fixture", TestFixture},
	{"roundtrip", TestRoundTripAndArrayOrder},
	{"malformed", TestMalformedAndDuplicateKeys},
	{"utf8", TestUtf8AndPreservation},
	{"enum_variant", TestEnumsAndVariantMismatch},
	{"integer_boundaries", TestIntegerBoundaries},
	{"size_limit", TestSizeLimit},
	{"parser_depth", TestParserDepthLimit},
	{"escaping_empty", TestEscapingAndEmptyValues},
};

} // namespace

int main(int argc, char** argv) {
	const std::string requested = argc == 3 && std::string_view(argv[1]) == "--case" ? argv[2] : "all";
	int passed = 0;
	for (const auto& test : kTests) {
		if (requested != "all" && requested != test.first) continue;
		try {
			test.second();
			++passed;
			std::cout << "PASS " << test.first << '\n';
		} catch (const std::exception& error) {
			std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
			return 1;
		}
	}
	if (passed == 0) {
		std::cerr << "Unknown test case: " << requested << '\n';
		return 2;
	}
	std::cout << "Passed " << passed << " Incident codec test case(s).\n";
	return 0;
}
