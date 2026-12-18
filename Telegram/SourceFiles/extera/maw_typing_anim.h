#pragma once

namespace Ui {
class InputField;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::TypingAnim {

[[nodiscard]] bool Enabled();
[[nodiscard]] bool EraseEnabled();
[[nodiscard]] int Style();
[[nodiscard]] int ColorMode();
[[nodiscard]] bool SmoothCaret();
[[nodiscard]] int Speed();
[[nodiscard]] int Intensity();
[[nodiscard]] int EffectSize();

void Attach(not_null<Ui::InputField*> field);

void ShowSettingsBox(not_null<Window::SessionController*> controller);

} // namespace Maw::TypingAnim
