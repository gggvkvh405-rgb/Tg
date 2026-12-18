#pragma once

#include "base/basic_types.h"

#include <QtCore/QRect>
#include <QtCore/QString>
#include <rpl/producer.h>

class QPainter;
class QWidget;
class PeerData;

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::VideoBg {

class ScopedPeer final {
public:
	explicit ScopedPeer(uint64 peerId, const QWidget *anchor = nullptr);
	~ScopedPeer();
	ScopedPeer(const ScopedPeer &) = delete;
	ScopedPeer &operator=(const ScopedPeer &) = delete;

private:
	uint64 _prevPeer = 0;
	const QWidget *_prevAnchor = nullptr;
};

[[nodiscard]] bool Enabled();
[[nodiscard]] bool Active();
[[nodiscard]] bool ActiveForPeer(uint64 peerId);
[[nodiscard]] QString VideoPath();
[[nodiscard]] int DimPercent();
[[nodiscard]] int BlurStrength();
[[nodiscard]] int SpeedPercent();
[[nodiscard]] int TargetFps();
[[nodiscard]] int FitMode();
[[nodiscard]] int ZoomPercent();
[[nodiscard]] int TintPercent();
[[nodiscard]] int SaturationPercent();
[[nodiscard]] bool FlipHorizontal();
[[nodiscard]] bool PauseWhenInactive();

void SetActivePeer(uint64 peerId);
[[nodiscard]] bool HasPeerWallpaper(uint64 peerId);
[[nodiscard]] int PerChatWallpaperCount();
[[nodiscard]] QString ActiveSummary();
[[nodiscard]] rpl::producer<> LibraryChanges();

void Reload();
void ClearCaches();
void TrimMemory(bool aggressive);
[[nodiscard]] int ActiveVideoSlotCount();

bool Paint(
	QPainter &p,
	const QWidget *widget,
	const QRect &rect,
	bool forceBlur = false);

void BuildAppearanceSection(
	Window::SessionController *controller,
	not_null<Ui::VerticalLayout*> content);

void ShowSettingsBox(not_null<Window::SessionController*> controller);
void ShowChatWallpaperBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);
void ShowPerChatManagerBox(not_null<Window::SessionController*> controller);
void ShowAddUrlBox(
	not_null<Window::SessionController*> controller,
	PeerData *targetPeer = nullptr);

} // namespace Maw::VideoBg
