#pragma once

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::LiteGram {

[[nodiscard]] bool HideWallet();
[[nodiscard]] bool HideStars();
[[nodiscard]] bool HideGifts();
[[nodiscard]] bool HidePremium();
[[nodiscard]] bool HideBusiness();
[[nodiscard]] bool HideCalls();
[[nodiscard]] bool HideContacts();
[[nodiscard]] bool HideCreate();
[[nodiscard]] bool HideEmojiBtn();
[[nodiscard]] bool HideAttachBtn();

void ShowSettingsBox(not_null<Window::SessionController*> controller);

} // namespace Maw::LiteGram
