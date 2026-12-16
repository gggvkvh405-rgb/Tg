#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>

class QNetworkAccessManager;

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::Optimization {

[[nodiscard]] int ComputeLoadScore();
[[nodiscard]] QString LoadLevelLabel(int score);
[[nodiscard]] QString StatusSummary();
[[nodiscard]] bool AggressiveGcEnabled();

void ApplyProfile(int profileIndex); // 0=Ultra, 1=Balance, 2=WeakPC, 3=Turbo
void ClearAllCaches(Window::SessionController *controller = nullptr);

void BuildSectionContent(
	Window::SessionController *controller,
	not_null<Ui::VerticalLayout*> content);

} // namespace Maw::Optimization

namespace Extera {

[[nodiscard]] QNetworkAccessManager *SharedNetworkManager();

} // namespace Extera
