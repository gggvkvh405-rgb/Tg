#pragma once

#include "ui/style/style_core_icon.h"

#include <QtCore/QString>
#include <QtCore/QStringList>

#include <vector>

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::SideRail {

struct ItemDef {
	QString id;
	QString title;
	const style::icon *icon = nullptr;
};

[[nodiscard]] const std::vector<ItemDef> &AllItems();
[[nodiscard]] const ItemDef *FindItem(const QString &id);
[[nodiscard]] QStringList ActiveIds();
[[nodiscard]] QStringList BottomIds();

[[nodiscard]] int NavPosition(); // 0 = top (above folders), 1 = bottom (below folders), 2 = hidden
[[nodiscard]] bool ShowMenuButton();
[[nodiscard]] bool ShowThemeToggle();
[[nodiscard]] bool ShowEditButton();
[[nodiscard]] bool Compact();
[[nodiscard]] int ItemHeight();

void TriggerItem(
	not_null<Window::SessionController*> controller,
	const QString &id);
void MoveItem(const QString &id, int delta);
void MoveBottomItem(const QString &id, int delta);
void MoveToBottom(const QString &id, int targetIndex = -1);
void MoveToTop(const QString &id, int targetIndex = -1);
void ToggleBottomItem(const QString &id, bool enabled);

void ShowQuickAddMenu(
	not_null<Window::SessionController*> controller,
	not_null<QWidget*> anchor);
void ShowSettingsBox(not_null<Window::SessionController*> controller);

} // namespace Maw::SideRail
