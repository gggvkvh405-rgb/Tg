#pragma once

#include "storage/storage_shared_media.h"

#include <optional>

namespace Maw::Media {

inline std::optional<Storage::SharedMediaType> &PendingSharedMediaType() {
	static std::optional<Storage::SharedMediaType> value;
	return value;
}

inline void SetPendingSharedMediaType(
		std::optional<Storage::SharedMediaType> type) {
	PendingSharedMediaType() = type;
}

inline std::optional<Storage::SharedMediaType> TakePendingSharedMediaType() {
	auto result = PendingSharedMediaType();
	PendingSharedMediaType().reset();
	return result;
}

} // namespace Maw::Media
