#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <QtGui/QImage>

namespace Maw::LiveWallpapers {

inline constexpr int kCount = 21;

[[nodiscard]] int Count();
[[nodiscard]] QString Name(int index); // 1..21
[[nodiscard]] QString Tag(int index);  // 1..21

// Returns cached JPEG thumbnail if already downloaded, or null image while loading.
[[nodiscard]] QImage Thumbnail(int index, Fn<void()> onReady);

// Downloads real 720p MP4 video wallpaper to local cache and calls onDone(localMp4Path).
// On error, calls onDone(QString()).
void DownloadVideo(int index, Fn<void(QString)> onDone);
void ClearThumbCache();

} // namespace Maw::LiveWallpapers
