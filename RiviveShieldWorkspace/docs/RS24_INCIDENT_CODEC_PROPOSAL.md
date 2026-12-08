# RS-24 Incident codec proposal

**Status: NOT YET APPROVED.** This is a documentation proposal only. No Incident persistence or codec behavior is implemented or authorized here. No schema migration is approved.

## Source scope and provenance

The declarations below are transcribed from revision `64de5872cf3b97319e60c0d2f0c08e20ac8f2990`:

- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/docs/TERMINATION_REPOSITORY_MAPPING.md`
- `docs/design-proposals/Rivive_Shield_UML_Proposal_P3/schemas/incident_proposed.sql`

Important provenance conflict: the exact header says at `p3_draft.hpp:2-3` that this is a review candidate and not the frozen P3-R2 contract. The mapping says at lines 1-3 that it is a candidate delta from frozen P3-R2 revision `406ab2d`, not an implementation or approved migration; the schema says at line 1 it is not an approved schema or migration. The user-requested termination behavior is recorded below as review requirements, but these source banners still require resolution by the contract owners.

## JSON v1 shape — PROPOSED, NOT YET APPROVED

The proposed wire/storage root has `formatVersion: 1` followed by the seven C++ `IncidentRecord` fields: `recordVersion`, `incident`, `attempts`, `preparedTerminations`, `executions`, `verifications`, and `acceptedEventIds`. `formatVersion` is codec metadata only; it is not a C++ member and does not change `IncidentRecord` (`p3_draft.hpp:580-588`). Its placement/versioning in `record_history.canonical_record_json` still requires approval because schema-version policy is open (`incident_proposed.sql:235-236`). No other root fields are proposed.

Proposed root key order is exactly the order above. For every object, use the field declaration order shown in the C++ schema inventory below; the variant wrapper, if approved, has its sole alternative name as its only key. Emit compact JSON with no insignificant whitespace. Empty C++ collections encode as `[]`; absent `std::optional` values encode as `null`; all required fields are present. Preserve every vector's original order; never sort arrays. Reject duplicate and unknown fields. `Approval::matches` is a method, not a data field, and is not serialized.

The proposed `Evidence::observation` representation in the fixture is a one-key object whose key is the exact alternative type name (`ProcessObservation`, `HttpObservation`, `DatabaseCheck`, or `Error`) and whose value is that alternative's object. This discriminator shape is **PENDING APPROVAL**; it is not declared by C++ (`p3_draft.hpp:259-264`). Enum names and all other JSON choices remain proposals, not approved codec behavior.

### Exact field inventory from C++ declarations

“Required” means the C++ field is not an `std::optional`; it does not claim that every possible nested alternative is present. `[]` is the encoding for an empty required collection. The `std::variant` field is required and has one active alternative; its JSON representation is unresolved below.

| C++ value | Field | Exact declared C++ type | Presence | Proposed absent/JSON encoding |
|---|---|---|---|---|
| `IncidentRecord` | `recordVersion` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `IncidentRecord` | `incident` | `Incident` | Required | Nested object |
| `IncidentRecord` | `attempts` | `std::vector<RepairAttempt>` | Required collection | Array; empty is `[]`; preserve order |
| `IncidentRecord` | `preparedTerminations` | `std::vector<PreparedAttemptTermination>` | Required collection | Array; empty is `[]`; preserve order |
| `IncidentRecord` | `executions` | `std::vector<ExecutionResult>` | Required collection | Array; empty is `[]`; preserve order |
| `IncidentRecord` | `verifications` | `std::vector<VerificationBatch>` | Required collection | Array; empty is `[]`; preserve order |
| `IncidentRecord` | `acceptedEventIds` | `std::vector<EventId>` (`std::string`) | Required collection | Array; empty is `[]`; preserve order |
| `Incident` | `id` | `IncidentId` (`std::string`) | Required | UTF-8 string |
| `Incident` | `revision` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `Incident` | `status` | `IncidentStatus` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `Incident` | `kind` | `IncidentKind` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `Incident` | `detectedAt` | `UtcTime` (`std::chrono::time_point<std::chrono::system_clock,std::chrono::milliseconds>`) | Required | Integer UTC epoch milliseconds; no double conversion |
| `Incident` | `evidence` | `std::vector<Evidence>` | Required collection | Array; empty is `[]`; preserve order |
| `Incident` | `plans` | `std::vector<RepairPlan>` | Required collection | Array; empty is `[]`; preserve order |
| `Incident` | `approvals` | `std::vector<Approval>` | Required collection | Array; empty is `[]`; preserve order |
| `Incident` | `ruleAudits` | `std::vector<RuleAudit>` | Required collection | Array; empty is `[]`; preserve order |
| `Evidence` | `id` | `EvidenceId` (`std::string`) | Required | UTF-8 string |
| `Evidence` | `observedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `Evidence` | `kind` | `EvidenceKind` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `Evidence` | `observation` | `std::variant<ProcessObservation,HttpObservation,DatabaseCheck,Error>` | Required active alternative | Proposed one-key alternative-name wrapper; no absent value; representation PENDING APPROVAL |
| `ProcessObservation` | `identity` | `ProcessIdentity` | Required | Nested object |
| `ProcessObservation` | `state` | `ProcessState` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `ProcessObservation` | `observedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `ProcessObservation` | `exitCode` | `std::optional<std::uint32_t>` | Optional | Integer decimal or `null` |
| `ProcessObservation` | `controllerRequestedStop` | `bool` | Required | JSON boolean |
| `ProcessIdentity` | `controllerSessionId` | `SessionId` (`std::string`) | Required | UTF-8 string |
| `ProcessIdentity` | `generation` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `ProcessIdentity` | `processId` | `std::uint64_t` | Required | Integer decimal; never via floating-point/double |
| `ProcessIdentity` | `creationToken` | `std::string` | Required | UTF-8 string |
| `HttpObservation` | `flow` | `FlowKey` | Required | Nested object |
| `HttpObservation` | `requestOrdinal` | `std::uint64_t` | Required | Integer decimal; never via floating-point/double |
| `HttpObservation` | `method` | `HttpMethod` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `HttpObservation` | `outcome` | `HttpOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `HttpObservation` | `statusCode` | `std::optional<unsigned>` | Optional | Integer decimal or `null` |
| `HttpObservation` | `observedInterval` | `std::optional<std::chrono::microseconds>` | Optional | Integer microseconds or `null`; no floating-point conversion |
| `HttpObservation` | `observedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `HttpObservation` | `captureUncertain` | `bool` | Required | JSON boolean |
| `HttpObservation` | `ownerSnapshot` | `std::optional<ConnectionSnapshot>` | Optional | Nested object or `null` |
| `FlowKey` | `clientAddress` | `std::string` | Required | UTF-8 string |
| `FlowKey` | `clientPort` | `std::uint16_t` | Required | Integer decimal |
| `FlowKey` | `serverAddress` | `std::string` | Required | UTF-8 string |
| `FlowKey` | `serverPort` | `std::uint16_t` | Required | Integer decimal |
| `ConnectionSnapshot` | `flow` | `FlowKey` | Required | Nested object |
| `ConnectionSnapshot` | `queryStartedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `ConnectionSnapshot` | `queryFinishedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `ConnectionSnapshot` | `expectedTarget` | `std::optional<ProcessIdentity>` | Optional | Nested object or `null` |
| `ConnectionSnapshot` | `attribution` | `Attribution` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `DatabaseCheck` | `integrity` | `CheckOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `DatabaseCheck` | `foreignKeys` | `CheckOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `DatabaseCheck` | `writersConfirmedStopped` | `bool` | Required | JSON boolean |
| `DatabaseCheck` | `checkedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `DatabaseCheck` | `sanitizedDetail` | `std::string` | Required | UTF-8 string |
| `DatabaseCheck` | `checkedGeneration` | `ProcessIdentity` | Required | Nested object |
| `DatabaseCheck` | `configuredDatabaseKey` | `std::string` | Required | UTF-8 string |
| `Error` | `code` | `ErrorCode` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `Error` | `sanitizedMessage` | `std::string` | Required | UTF-8 string |
| `RepairPlan` | `id` | `PlanId` (`std::string`) | Required | UTF-8 string |
| `RepairPlan` | `incidentId` | `IncidentId` (`std::string`) | Required | UTF-8 string |
| `RepairPlan` | `revision` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `RepairPlan` | `action` | `ActionId` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `RepairPlan` | `expectedProcess` | `ProcessIdentity` | Required | Nested object |
| `RepairPlan` | `evidenceRefs` | `std::vector<EvidenceId>` | Required collection | Array; empty is `[]`; preserve order |
| `RepairPlan` | `createdAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `RepairPlan` | `expiresAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `RepairPlan` | `explanation` | `std::string` | Required | UTF-8 string |
| `Approval` | `id` | `ApprovalId` (`std::string`) | Required | UTF-8 string |
| `Approval` | `planId` | `PlanId` (`std::string`) | Required | UTF-8 string |
| `Approval` | `planRevision` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `Approval` | `incidentId` | `IncidentId` (`std::string`) | Required | UTF-8 string |
| `Approval` | `incidentRevision` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `Approval` | `decision` | `ApprovalDecision` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `Approval` | `decidedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `Approval` | `operatorLabel` | `std::string` | Required | UTF-8 string |
| `RuleAudit` | `rulesetVersion` | `std::string` | Required | UTF-8 string |
| `RuleAudit` | `matchedRuleId` | `std::optional<std::string>` | Optional | UTF-8 string or `null` |
| `RuleAudit` | `evidenceRefs` | `std::vector<EvidenceId>` | Required collection | Array; empty is `[]`; preserve order |
| `RuleAudit` | `evaluatedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `RepairAttempt` | `id` | `AttemptId` (`std::string`) | Required | UTF-8 string |
| `RepairAttempt` | `incidentId` | `IncidentId` (`std::string`) | Required | UTF-8 string |
| `RepairAttempt` | `planId` | `PlanId` (`std::string`) | Required | UTF-8 string |
| `RepairAttempt` | `planRevision` | `Version` (`std::uint64_t`) | Required | Integer decimal; never via floating-point/double |
| `RepairAttempt` | `approvalId` | `ApprovalId` (`std::string`) | Required | UTF-8 string |
| `RepairAttempt` | `status` | `AttemptStatus` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `RepairAttempt` | `preparedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `RepairAttempt` | `dispatchClaimedAt` | `std::optional<UtcTime>` | Optional | Integer UTC epoch milliseconds or `null` |
| `PreparedAttemptTermination` | `attemptId` | `AttemptId` (`std::string`) | Required | UTF-8 string |
| `PreparedAttemptTermination` | `terminatedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `PreparedAttemptTermination` | `reasonCode` | `std::string` | Required | UTF-8 string; proposed accepted values are listed below |
| `ExecutionResult` | `attemptId` | `AttemptId` (`std::string`) | Required | UTF-8 string |
| `ExecutionResult` | `outcome` | `ExecutionOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `ExecutionResult` | `resultingProcess` | `std::optional<ProcessObservation>` | Optional | Nested object or `null` |
| `ExecutionResult` | `failure` | `std::optional<Error>` | Optional | Nested object or `null` |
| `ExecutionResult` | `finishedAt` | `UtcTime` | Required | Integer UTC epoch milliseconds; no double conversion |
| `VerificationBatch` | `attemptId` | `AttemptId` (`std::string`) | Required | UTF-8 string |
| `VerificationBatch` | `processCheck` | `CheckOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `VerificationBatch` | `databaseCheck` | `CheckOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `VerificationBatch` | `functionalCheck` | `CheckOutcome` | Required | Proposed exact textual enum name; enum wire policy not approved |
| `VerificationBatch` | `evidence` | `std::vector<Evidence>` | Required collection | Array; empty is `[]`; preserve order |

Source line ranges for the inventory: aliases/enums `p3_draft.hpp:23-46`; `Error` 57-60; `ProcessIdentity` 188-193; `ProcessObservation` 196-202; `FlowKey` 217-223; `ConnectionSnapshot` 226-232; `HttpObservation` 235-245; `DatabaseCheck` 248-256; `Evidence` 259-264; `RuleAudit` 481-486; `RepairPlan` 489-499; `Approval` 502-512; `Incident` 515-525; `RepairAttempt` 536-545; `ExecutionResult` 556-562; `VerificationBatch` 565-571; `PreparedAttemptTermination` 574-578; `IncidentRecord` 580-588.

### Field-specific bounds and representations

The inventory above is the field-by-field schema: its declared type determines the bound below, and each row already states required/optional and absent/empty representation. Bounds not stated in the declarations are explicitly unspecified by the contract; the proposed aggregate JSON byte/depth limits are not per-field limits.

| Exact field path(s) | Declared type / proposed JSON | Valid bound stated by C++ type or source |
|---|---|---|
| `IncidentRecord.recordVersion`, `Incident.revision`, `ProcessIdentity.generation`, `RepairPlan.revision`, `Approval.planRevision`, `Approval.incidentRevision`, `RepairAttempt.planRevision`, `HttpObservation.requestOrdinal`, `ProcessIdentity.processId` | `Version`/`std::uint64_t`; integer token | `0..18,446,744,073,709,551,615`; no floating point. Any stricter positive/range invariant must come from an approved contract/schema rule. |
| `ProcessObservation.exitCode` | `std::optional<std::uint32_t>`; integer or `null` | Present: `0..4,294,967,295`; absent: `null`. |
| `FlowKey.clientPort`, `FlowKey.serverPort` | `std::uint16_t`; integer token | `0..65,535`; no additional contract range is stated. |
| `HttpObservation.statusCode` | `std::optional<unsigned>`; integer or `null` | `0..UINT_MAX` for the implementation ABI; the source does not establish a portable width or HTTP-specific range. |
| `HttpObservation.observedInterval` | `std::optional<std::chrono::microseconds>`; exact integer microseconds or `null` | Range of `std::chrono::microseconds::rep`; exact implementation range must be recorded, and no double conversion is allowed. |
| `Incident.detectedAt`, `Evidence.observedAt`, `ProcessObservation.observedAt`, `HttpObservation.observedAt`, `ConnectionSnapshot.queryStartedAt`, `ConnectionSnapshot.queryFinishedAt`, `DatabaseCheck.checkedAt`, `RepairPlan.createdAt`, `RepairPlan.expiresAt`, `Approval.decidedAt`, `RuleAudit.evaluatedAt`, `RepairAttempt.preparedAt`, `RepairAttempt.dispatchClaimedAt`, `PreparedAttemptTermination.terminatedAt`, `ExecutionResult.finishedAt` | `UtcTime` / optional `UtcTime`; signed integer epoch milliseconds / `null` when optional is absent | Exact `std::chrono::milliseconds::rep` range; the pinned declaration does not spell out a portable numeric bound. Preserve exact integer milliseconds; never convert through `double`. |
| `ProcessObservation.controllerRequestedStop`, `HttpObservation.captureUncertain`, `DatabaseCheck.writersConfirmedStopped` | `bool`; JSON boolean | Exactly `true` or `false`. |
| Every enum field in the inventory | Declared enum; proposed exact case-sensitive string | Only enumerators listed in the enum table below; reject numeric ordinals and unknown spellings. Wire choice remains PENDING APPROVAL. |
| Every `std::string` field in the inventory, including identifiers, addresses, labels, explanations, sanitized text, keys, `reasonCode`, `rulesetVersion`, `matchedRuleId`, `creationToken`, `controllerSessionId`, and event IDs | UTF-8 JSON string; optional `matchedRuleId` is string or `null` | No per-field length, character set, normalization, or semantic bound is declared. Apply only the separately proposed new-ID rule to a proven-compatible generated-ID type; do not apply it to general text or external values. |
| Every vector field in the inventory | JSON array; preserve order; empty is `[]` | No element-count bound is declared; entire serialized record and nesting are subject to the proposed aggregate limits below. |
| `Evidence.observation`, nested value fields, and non-optional object fields | JSON object (variant uses the pending wrapper described above) | Required. Alternative/type consistency and all references must validate; no additional field bound is declared. |

All optional fields in the inventory use `null` only for absence; an empty string, zero, false, and empty collection are values, not absence. The source does not specify string lengths or semantic numeric bounds for many fields; do not infer them from SQL column affinity. No fields are declared on `ProcessIdentity` beyond those listed; no `audit_id` or `verification_id` field exists on `RuleAudit` or `VerificationBatch`.

## Limits, Unicode, identifiers and enums — ALL NOT YET APPROVED

- **Serialized size:** propose a maximum of **1,048,576 UTF-8 bytes** for each complete JSON record, including `formatVersion` and all syntax. Count encoded bytes, not Unicode code points or UTF-16 units.
- **Depth:** propose a maximum JSON container depth of **32**, with the root object at depth **1**. Each nested object or array adds one; scalars do not. Accept depth 32; reject depth 33 before unbounded parsing/allocation.
- **At-limit/over-limit behavior:** accept an otherwise valid complete record whose UTF-8 serialization is exactly 1,048,576 bytes; reject 1,048,577 bytes. Never truncate, delete history/evidence, or discard recorded attempt outcomes. A failed append leaves all existing rows and snapshots unchanged, inserts neither a partial event nor history, returns no success receipt, and fails closed.
- **Authorized-result capacity:** before granting durable dispatch authority, the repository must validate and reserve enough capacity for the *largest permitted result* of that authorized attempt, including the resulting full aggregate snapshot and history append. If sufficient capacity cannot be proved and durably reserved in the same transaction as the claim, do not grant dispatch authority. The reservation must survive process restart and cannot rely only on volatile memory. The sources define no maximum per-field/result size, reservation representation, or reservation lifecycle; the concrete bound/storage mechanism and what to do if a real result exceeds its reservation are **PENDING APPROVAL**. No termination or execution result may be silently dropped to recover space.
- **UTF-8:** propose valid UTF-8 only, no BOM, no implicit normalization, case conversion, or whitespace trimming. Invalid byte sequences, malformed escapes, and lone surrogate escapes are rejected without writes.
- **New IDs only:** propose **1–128 bytes**, ASCII `A-Z`, `a-z`, `0-9`, period (`.`), underscore (`_`), or hyphen (`-`) for newly generated `IncidentId`, `EvidenceId`, `PlanId`, `ApprovalId`, `AttemptId`, and `EventId` only after compatibility with each existing generator/reference is demonstrated and approved. The source provides no generator evidence, so this is not yet enforceable. It does not apply to `SessionId`, external values, general strings, addresses, explanations, labels, tokens, `rulesetVersion`, or `matchedRuleId`. Do not rewrite or reject incompatible existing IDs silently; their handling remains pending.
- **Enums:** propose exact, case-sensitive textual enumerator names from the table below, never numeric ordinals; reject unknown values and wrong JSON types. Encoding remains PENDING APPROVAL. `PreparedAttemptTermination.reasonCode` is declared as `std::string` (`p3_draft.hpp:574-578`); the reviewed mapping lists only `PlanCancelled`, `PlanInvalidated`, `PlanExpired`, and `ControllerRestart` (`TERMINATION_REPOSITORY_MAPPING.md:5`), subject to the source-authority conflict below.
- **Canonical form:** proposed deterministic field/key order and compact JSON; preserve every order-sensitive array. Encode `UtcTime` as an exact signed integer UTC epoch-millisecond count and integer values as base-10 JSON integer tokens, never through `double`. The precise serializer/parser and platform bounds remain pending approval.

### Enum spellings present in the nested C++ types — wire encoding NOT YET APPROVED

If textual enum encoding is approved, use only these exact case-sensitive declared spellings; never serialize numeric ordinals. This table reports declarations, not a decision that each value is semantically valid in every persisted context.

| Enum type | Declared enumerators |
|---|---|
| `ErrorCode` | `InvalidArgument`, `NotFound`, `Conflict`, `OverlapRejected`, `Busy`, `Unsupported`, `NotOwner`, `Stale`, `Expired`, `ApprovalRequired`, `StorageUnavailable`, `OutcomeUncertain`, `LimitExceeded`, `InternalError` |
| `ProcessState` | `NotStarted`, `Running`, `Exited`, `Unknown` |
| `Attribution` | `Unknown`, `SnapshotCandidate` |
| `HttpMethod` | `Get`, `Post`, `Unsupported` |
| `HttpOutcome` | `Completed`, `Incomplete`, `ObservationLimitExceeded`, `Unsupported`, `CaptureUncertain` |
| `CheckOutcome` | `Passed`, `Failed`, `Inconclusive`, `NotRun` |
| `EvidenceKind` | `Process`, `Http`, `Database`, `Failure` |
| `IncidentKind` | `ProcessExited`, `HttpErrorResponse`, `ResponseIncomplete`, `ObservationLimitExceeded`, `DatabaseCheckFailed`, `Unknown` |
| `IncidentStatus` | `Detected`, `Diagnosing`, `AwaitingApproval`, `Executing`, `Verifying`, `Recovered`, `Declined`, `Unresolved`, `NeedsReview` |
| `ActionId` | `StartStoppedOwnedTarget`, `ForceStopOwnedTarget` |
| `ApprovalDecision` | `Approve`, `Reject` |
| `AttemptStatus` | `Prepared`, `Dispatching`, `Succeeded`, `Failed`, `Uncertain` |
| `ExecutionOutcome` | `Applied`, `KnownFailure`, `Uncertain` |

Declared at `p3_draft.hpp:31-46`. The termination reason is a `std::string`, not a C++ enum (`p3_draft.hpp:574-578`); the four reason strings are given in the mapping at line 5.
- **Malformed or inconsistent records:** propose rejection for duplicate/unknown fields, missing required fields, wrong types, malformed UTF-8/JSON, trailing data, unknown enum values, invalid integer ranges, dangling or duplicate references, and disagreement between snapshot and relational rows. Rejection must not modify stored data, delete history, repair or partially load a record, or grant dispatch authority. `record_history` is archival evidence, never authority to execute an action.

## Internal SQL mapping proposals — NOT YET APPROVED

No storage-only metadata is added to `IncidentRecord` or any nested C++ type. The following are candidate internal rules for review, not implementation instructions:

| SQL identity/column | Proposed stable derivation, storage identity and validation | Unresolved decision |
|---|---|---|
| `incidents.target_key` (`incident_proposed.sql:6-18`) | SQL-only key, never serialized or accepted from a record. Candidate: derive a versioned SHA-256 key from a canonical, length-delimited representation of the immutable configured target identity plus its controller-session lineage; validate every loaded row against that same expected identity. | Exact source values, canonicalization, domain/version prefix, hash/key format and who supplies the target/session identity are unspecified. `SqliteConfiguration` contains only path, timeout and open mode (`p3_draft.hpp:105-109`); repository input presently lacks the required identity. Do not derive it from arbitrary evidence or invent a public C++ field/API. |
| `rule_audits.audit_id` (`incident_proposed.sql:110-115`) | SQL-only ID. Candidate: deterministic, domain-separated SHA-256 over incident identity, stable vector occurrence ordinal, and canonical `RuleAudit` bytes; keep `metadata_json` equal to that occurrence's fields. On reopen, verify row-to-aggregate association and exact bytes; a collision or mismatch is a hard error, never overwrite. | Hash algorithm/encoding, occurrence-order immutability and collision policy are PENDING APPROVAL. `RuleAudit` has no ID (`p3_draft.hpp:481-486`). |
| `verification_batches.verification_id` (`incident_proposed.sql:101-109`) | SQL-only ID. Candidate: deterministic, domain-separated SHA-256 over incident identity, attempt ID, occurrence ordinal, and canonical `VerificationBatch` bytes; persist its attempt association and exact metadata. On reopen, verify all fields/references and collision-fail without overwrite. | Hash algorithm/encoding, occurrence-order immutability and collision policy are PENDING APPROVAL. `VerificationBatch` has no ID (`p3_draft.hpp:565-571`). |
| `incidents.closed_at_ms` (`incident_proposed.sql:14`) | Remains SQL-only; never add a closure-time member to C++. | No C++ field records closure time (`p3_draft.hpp:515-525,580-588`); approved transition/time and reconstruction rule are unspecified. |
| `incidents.unresolved_effects` (`incident_proposed.sql:15`) | Remains SQL-only; derive only from an approved, validated aggregate/effect rule, never caller input. | No C++ member or exhaustive derivation/update rule is supplied (`p3_draft.hpp:515-525,580-588`). |

The schema explicitly delegates `target_key`, `verification_id`, and `audit_id` canonicalization/allocation to the repository codec (`incident_proposed.sql:205-211`); the candidate derivations above are **PENDING APPROVAL** and do not resolve missing inputs. No lossy mapping, arbitrary ID synthesis, row replacement, or public C++ field is authorized.

## Reference record and canonical byte fixture — PROPOSED, NOT YET APPROVED

The following synthetic value populates every root collection and every nested value type, including every `Evidence::observation` alternative and optional values (either a value or the appropriate `null`). It is an illustration of the proposed shape, not proof that state transitions, ID generators, or SQL mappings are approved. The one-key variant wrapper and `formatVersion` remain pending review.

Canonical fixture rules: UTF-8 without BOM; no trailing newline in the fixture bytes; compact JSON with no insignificant whitespace; root key order `formatVersion`, then C++ `IncidentRecord` declaration order; every nested object's key order follows its declaration order; array order is significant and is exactly as shown. The exact one-line JSON below is **4,372 UTF-8 bytes** and SHA-256 `7c155156906037b7776b0f67285807cecdcffa04fa01f79938bbc68937b03fdb` (hash the bytes inside the code fence, excluding the fence and any Markdown line ending). Reproduce by UTF-8 encoding that line exactly, then computing byte length and SHA-256; do not parse/reserialize it using a different key order.

```json
{"formatVersion":1,"recordVersion":8,"incident":{"id":"inc-01","revision":5,"status":"NeedsReview","kind":"DatabaseCheckFailed","detectedAt":1735689600000,"evidence":[{"id":"ev-process","observedAt":1735689600100,"kind":"Process","observation":{"ProcessObservation":{"identity":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"state":"Exited","observedAt":1735689600100,"exitCode":0,"controllerRequestedStop":false}}},{"id":"ev-http","observedAt":1735689600200,"kind":"Http","observation":{"HttpObservation":{"flow":{"clientAddress":"127.0.0.1","clientPort":49152,"serverAddress":"127.0.0.1","serverPort":8080},"requestOrdinal":1,"method":"Get","outcome":"Completed","statusCode":200,"observedInterval":1200,"observedAt":1735689600200,"captureUncertain":false,"ownerSnapshot":{"flow":{"clientAddress":"127.0.0.1","clientPort":49152,"serverAddress":"127.0.0.1","serverPort":8080},"queryStartedAt":1735689600150,"queryFinishedAt":1735689600200,"expectedTarget":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"attribution":"SnapshotCandidate"}}}},{"id":"ev-database","observedAt":1735689600300,"kind":"Database","observation":{"DatabaseCheck":{"integrity":"Failed","foreignKeys":"Passed","writersConfirmedStopped":true,"checkedAt":1735689600300,"sanitizedDetail":"integrity check failed","checkedGeneration":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"configuredDatabaseKey":"db-key-01"}}},{"id":"ev-failure","observedAt":1735689600400,"kind":"Failure","observation":{"Error":{"code":"StorageUnavailable","sanitizedMessage":"synthetic failure"}}}],"plans":[{"id":"plan-start","incidentId":"inc-01","revision":1,"action":"StartStoppedOwnedTarget","expectedProcess":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"evidenceRefs":["ev-process","ev-http"],"createdAt":1735689600500,"expiresAt":1735689900500,"explanation":"Synthetic start plan"},{"id":"plan-stop","incidentId":"inc-01","revision":2,"action":"ForceStopOwnedTarget","expectedProcess":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"evidenceRefs":["ev-process","ev-database"],"createdAt":1735689600600,"expiresAt":1735689900600,"explanation":"Synthetic reviewed stop plan"}],"approvals":[{"id":"approval-start","planId":"plan-start","planRevision":1,"incidentId":"inc-01","incidentRevision":3,"decision":"Approve","decidedAt":1735689600700,"operatorLabel":"Operator A"},{"id":"approval-stop","planId":"plan-stop","planRevision":2,"incidentId":"inc-01","incidentRevision":4,"decision":"Approve","decidedAt":1735689600800,"operatorLabel":"Operator B"}],"ruleAudits":[{"rulesetVersion":"rules-v1","matchedRuleId":"RULE-1","evidenceRefs":["ev-process","ev-http"],"evaluatedAt":1735689600450}]},"attempts":[{"id":"attempt-retired","incidentId":"inc-01","planId":"plan-start","planRevision":1,"approvalId":"approval-start","status":"Prepared","preparedAt":1735689600900,"dispatchClaimedAt":null},{"id":"attempt-run","incidentId":"inc-01","planId":"plan-stop","planRevision":2,"approvalId":"approval-stop","status":"Failed","preparedAt":1735689601000,"dispatchClaimedAt":1735689601100}],"preparedTerminations":[{"attemptId":"attempt-retired","terminatedAt":1735689601200,"reasonCode":"ControllerRestart"}],"executions":[{"attemptId":"attempt-run","outcome":"KnownFailure","resultingProcess":{"identity":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"state":"Exited","observedAt":1735689601300,"exitCode":1,"controllerRequestedStop":true},"failure":{"code":"StorageUnavailable","sanitizedMessage":"synthetic execution failure"},"finishedAt":1735689601400}],"verifications":[{"attemptId":"attempt-run","processCheck":"Inconclusive","databaseCheck":"Failed","functionalCheck":"NotRun","evidence":[{"id":"ev-database","observedAt":1735689600300,"kind":"Database","observation":{"DatabaseCheck":{"integrity":"Failed","foreignKeys":"Passed","writersConfirmedStopped":true,"checkedAt":1735689600300,"sanitizedDetail":"integrity check failed","checkedGeneration":{"controllerSessionId":"session-01","generation":1,"processId":42,"creationToken":"proc-token"},"configuredDatabaseKey":"db-key-01"}}}]}],"acceptedEventIds":["event-01"]}
```

## Immutable history and fail-closed readback — PROPOSED

`record_history.canonical_record_json` is an immutable full snapshot of the exact committed `IncidentRecord` version, not a delta (`incident_proposed.sql:122-128,206-208`). On reading a history row keyed by `(incident_id, record_version)`, parse and validate the snapshot, then require `incident.id == incident_id` and `recordVersion == record_version`. A snapshot at an earlier version contains only terminations committed by that version; never graft a later termination onto an older snapshot. Malformed/mismatched history is rejected without repair, rewrite, deletion, or dispatch authorization. History is archival evidence, never authority to execute.

## Test matrix — NOT RUN

No Incident codec/repository tests have been implemented or executed. Every case below remains **NOT RUN**; expected outcomes are acceptance criteria only.

| Test ID | Expected assertion | Status |
|---|---|---|
| C01 root/version | `formatVersion:1` plus exactly the seven C++ fields; reject missing/unsupported version and any unknown root member | NOT RUN |
| C02 schema completeness | Required fields present; optionals absent as `null`; empty vectors as `[]`; reject unknown/duplicate keys | NOT RUN |
| C03 integer precision | Every UTC time round-trips exact integer milliseconds; reject float, overflow, and wrong integer type | NOT RUN |
| C04 arrays/order | Repeated canonical serialization preserves input order for evidence, plans, attempts, outcomes, terminations, verifications and event IDs | NOT RUN |
| C05 at byte limit | A valid UTF-8 record of exactly **1,048,576 bytes** is accepted | NOT RUN |
| C06 over byte limit | **1,048,577 bytes** is rejected before write; no partial mutation, history row, receipt or dispatch authority | NOT RUN |
| C07 dense synthetic record | Populate every nested type and many ordered array members; measure the entire canonical bytes and enforce limits without dropping/truncating any member | NOT RUN |
| C08 depth boundary | Root is level 1; valid nesting at level **32** accepted, level **33** rejected | NOT RUN |
| C09 UTF-8/BOM | Valid UTF-8 without BOM accepted; invalid sequences, malformed escapes and lone surrogates rejected; no normalization/trim | NOT RUN |
| C10 IDs | Only after generator compatibility approval: validate new generated IDs at 1 and 128 ASCII bytes; reject 0/129 and disallowed characters; preserve existing incompatible IDs pending approved handling | NOT RUN |
| C11 enums/variant | Exact textual enum accepted; numeric/unknown enum, wrong variant wrapper or mismatched alternative rejected | NOT RUN |
| C12 corruption/references | Reject dangling/duplicate references, inconsistent attempt/termination and malformed JSON without modifying stored data | NOT RUN |
| C13 deterministic fixture | Serialize the reference aggregate to the exact 4,372-byte line and SHA-256 listed above; second serialization is byte-identical | NOT RUN |
| C14 history readback | Close/reopen, read full snapshot, verify row keys equal `incident.id` and `recordVersion`; an older snapshot excludes later terminations | NOT RUN |
| C15 corrupt history | Mismatched keys or malformed snapshot rejected; no repair/delete and no dispatch authorization | NOT RUN |
| C16 result capacity | Before claim, prove durable capacity for the largest permitted authorized result plus full next snapshot; if it cannot be reserved, reject claim with no authority | NOT RUN |
| C17 SQL identity | target/audit/verification mapping stable across retry/reopen, exact and collision-safe, without adding C++ fields or replacing rows | NOT RUN |

## Exact unresolved contract conflicts and reviewer decisions

1. **Source authority:** `contracts/p3_draft.hpp:2-3` labels the header a review candidate, not frozen P3-R2; `docs/TERMINATION_REPOSITORY_MAPPING.md:1-3` calls itself a candidate delta from frozen revision `406ab2d`; `schemas/incident_proposed.sql:1` says it is not an approved schema/migration. Usama's specified termination behavior is recorded as a requested reviewed behavior, but the artifacts themselves do not establish approval provenance. Resolve which source is authoritative before implementation.
2. **Codec version:** C++ `IncidentRecord` has exactly its seven declared fields (`p3_draft.hpp:580-588`) and no `formatVersion`; JSON v1 adds only proposed codec metadata, not a C++ field. The schema stores `canonical_record_json` (`incident_proposed.sql:123-128`) but says schema-version/migration policy is unestablished (`:235-236`). Approve formatVersion placement and forward/backward version handling.
3. **Variant and canonical bytes:** `Evidence::observation` is a `std::variant` with no JSON discriminator (`p3_draft.hpp:259-264`). Approve the one-key wrapper, field order, compact escaping, integer parsing and canonical byte definition used in the fixture.
4. **Bounds and capacity reservation:** the schema leaves JSON limits/codec validation as obligations (`incident_proposed.sql:205-236`), and declarations do not bound text/result fields. Approve size/depth limits, per-field/result bounds, durable reservation representation/lifecycle before dispatch, and failure handling if an authorized result cannot be serialized. Without this, no dispatch authority may be granted based on an unproven capacity check.
5. **IDs and SQL identity:** target/session canonicalization and `target_key`, `audit_id`, `verification_id` allocation are delegated but unresolved (`incident_proposed.sql:4,205-211`); SQL IDs have no C++ members (`p3_draft.hpp:481-486,565-571`; SQL `:101-115`). The candidate hash/ordinal derivations need approval, the missing configured identity input, ordering and collision rules. No generator evidence proves the proposed ID character/length rule compatible.
6. **History validation:** `record_history` stores `(incident_id, record_version, canonical_record_json)` (`incident_proposed.sql:122-128`) and describes full aggregate snapshots (`:206-208`); approve exact versioned serialization while enforcing the stated key/snapshot equality and never incorporating later termination data into earlier history.
7. **SQL-only fields:** `closed_at_ms` and `unresolved_effects` have no matching C++ members (`incident_proposed.sql:14-15`; `p3_draft.hpp:515-525,580-588`); derivation and reconciliation remain unspecified.
8. **Termination reason:** only the four strings at `TERMINATION_REPOSITORY_MAPPING.md:5` are listed, while `PreparedAttemptTermination::reasonCode` is plain `std::string` (`p3_draft.hpp:574-578`). Confirm the mapping's authority given its candidate banner (`TERMINATION_REPOSITORY_MAPPING.md:1-3`); do not invent additional reasons.

## Implementation gate

Every added codec representation, numeric limit, ID rule, and SQL mapping is **PENDING APPROVAL**. Do not implement Incident persistence from this proposal alone. A malformed record/history or unavailable full-snapshot capacity fails closed: leave stored data/history untouched, return no success receipt, and grant no dispatch authority. All listed tests are **NOT RUN** until actually implemented and executed.