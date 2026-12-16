#pragma once

#include "config.h"

namespace Maw {

// Telegram's test credentials (17349) are heavily rate-limited by Telegram
// servers and return API_ID_PUBLISHED_FLOOD on login. When built with those
// test credentials, fall back to the official Telegram Desktop credentials.
inline constexpr int EffectiveApiId = (ApiId == 17349) ? 2040 : ApiId;
inline constexpr const char *EffectiveApiHash = (ApiId == 17349)
	? "b18441a1ff607e10a989891a5462e627"
	: ApiHash;

} // namespace Maw
