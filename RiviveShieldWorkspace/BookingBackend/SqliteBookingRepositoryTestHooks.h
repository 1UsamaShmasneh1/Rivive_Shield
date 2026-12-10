#pragma once

#include <atomic>

namespace rivive::p3_draft::sqlite_booking_test {
inline std::atomic<bool> failAfterInsert{false};
inline std::atomic<bool> uncertainAfterCommit{false};
inline std::atomic<bool> failInitializeAfterOpen{false};

inline bool consumeFailAfterInsert() {
	return failAfterInsert.exchange(false);
}

inline bool consumeUncertainAfterCommit() {
	return uncertainAfterCommit.exchange(false);
}

inline bool consumeFailInitializeAfterOpen() {
	return failInitializeAfterOpen.exchange(false);
}
}
