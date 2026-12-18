#include "extera/maw_side_rail.h"

#include "boxes/contacts_box.h"
#include "calls/calls_box_controller.h"
#include "data/data_folder.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "extera/extera_ai_chat.h"
#include "extera/extera_config.h"
#include "extera/extera_plugins_ui.h"
#include "extera/maw_glass.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtGui/QMouseEvent>

#include <algorithm>
#include <array>

namespace Maw::SideRail {
namespace {

constexpr auto kKeyItems = "maw_rail_items";
constexpr auto kKeyBottomItems = "maw_rail_bottom_items";
constexpr auto kKeyNavPos = "maw_rail_nav_pos";
constexpr auto kKeyShowMenu = "maw_rail_show_menu";
constexpr auto kKeyShowTheme = "maw_rail_show_theme";
constexpr auto kKeyShowEdit = "maw_rail_show_edit";
constexpr auto kKeyCompact = "maw_rail_compact";

void SaveActiveIds(const QStringList &ids) {
	Extera::Config::Instance().setString(
		QString::fromLatin1(kKeyItems),
		ids.join(','));
}

void SaveBottomIds(const QStringList &ids) {
	Extera::Config::Instance().setString(
		QString::fromLatin1(kKeyBottomItems),
		ids.join(','));
}

void ToggleId(const QString &id, bool enabled) {
	auto ids = ActiveIds();
	const auto idx = ids.indexOf(id);
	if (enabled && idx < 0) {
		ids.push_back(id);
		SaveActiveIds(ids);
	} else if (!enabled && idx >= 0) {
		ids.removeAt(idx);
		SaveActiveIds(ids);
	}
}

void MoveId(const QString &id, int delta) {
	auto ids = ActiveIds();
	const auto idx = ids.indexOf(id);
	if (idx < 0) {
		return;
	}
	const auto target = std::clamp(int(idx) + delta, 0, int(ids.size()) - 1);
	if (target != idx) {
		ids.swapItemsAt(idx, target);
		SaveActiveIds(ids);
	}
}

} // namespace

const std::vector<ItemDef> &AllItems() {
	static const auto items = std::vector<ItemDef>{
		{ u"chats"_q, u"Все чаты"_q, &st::menuIconChats },
		{ u"contacts"_q, u"Контакты"_q, &st::menuIconGroups },
		{ u"calls"_q, u"Звонки"_q, &st::menuIconPhone },
		{ u"saved"_q, u"Избранное"_q, &st::menuIconSavedMessages },
		{ u"settings"_q, u"Настройки"_q, &st::menuIconSettings },
		{ u"search"_q, u"Поиск"_q, &st::menuIconSearch },
		{ u"archive"_q, u"Архив"_q, &st::menuIconArchive },
		{ u"plugins"_q, u"Плагины"_q, &st::exteraIconPlugins },
		{ u"ghost"_q, u"Режим призрака"_q, &st::menuIconStealth },
		{ u"ai"_q, u"Чат с ИИ"_q, &st::exdMenuIconAi },
		{ u"night"_q, u"Ночной режим"_q, &st::menuIconNightMode },
	};
	return items;
}

const ItemDef *FindItem(const QString &id) {
	for (const auto &item : AllItems()) {
		if (item.id == id) {
			return &item;
		}
	}
	return nullptr;
}

QStringList ActiveIds() {
	const auto raw = Extera::String(QString::fromLatin1(kKeyItems));
	const auto parts = raw.split(',', Qt::SkipEmptyParts);
	QStringList result;
	for (const auto &part : parts) {
		const auto id = part.trimmed();
		if (FindItem(id) && !result.contains(id)) {
			result.push_back(id);
		}
	}
	return result;
}

QStringList BottomIds() {
	const auto raw = Extera::String(QString::fromLatin1(kKeyBottomItems));
	const auto parts = raw.split(',', Qt::SkipEmptyParts);
	QStringList result;
	for (const auto &part : parts) {
		const auto id = part.trimmed();
		if (FindItem(id) && !result.contains(id)) {
			result.push_back(id);
		}
	}
	return result;
}

int NavPosition() {
	return std::clamp(Extera::Int(QString::fromLatin1(kKeyNavPos)), 0, 2);
}

bool ShowMenuButton() {
	return Extera::Bool(QString::fromLatin1(kKeyShowMenu));
}

bool ShowThemeToggle() {
	return Extera::Bool(QString::fromLatin1(kKeyShowTheme));
}

bool ShowEditButton() {
	return Extera::Bool(QString::fromLatin1(kKeyShowEdit));
}

bool Compact() {
	return Extera::Bool(QString::fromLatin1(kKeyCompact));
}

int ItemHeight() {
	return Compact() ? 42 : 52;
}

void TriggerItem(
		not_null<Window::SessionController*> controller,
		const QString &id) {
	if (id == u"chats"_q) {
		controller->setActiveChatsFilter(FilterId(0));
	} else if (id == u"contacts"_q) {
		controller->show(PrepareContactsBox(controller));
	} else if (id == u"calls"_q) {
		::Calls::ShowCallsBox(controller);
	} else if (id == u"saved"_q) {
		controller->showPeerHistory(controller->session().user());
	} else if (id == u"settings"_q) {
		controller->showSettings();
	} else if (id == u"search"_q) {
		controller->searchMessages(QString(), Dialogs::Key());
	} else if (id == u"archive"_q) {
		if (const auto folder = controller->session().data().folderLoaded(Data::Folder::kId)) {
			controller->openFolder(folder);
		}
	} else if (id == u"plugins"_q) {
		Extera::Plugins::ShowPluginsWindow(controller);
	} else if (id == u"ghost"_q) {
		Extera::Config::Instance().setBool(
			u"ayu_ghost_mode"_q,
			!Extera::Bool(u"ayu_ghost_mode"_q));
	} else if (id == u"ai"_q) {
		Extera::ShowAiChat(controller);
	} else if (id == u"night"_q) {
		Window::Theme::ToggleNightMode();
	}
}

void MoveItem(const QString &id, int delta) {
	MoveId(id, delta);
}

void MoveBottomItem(const QString &id, int delta) {
	auto ids = BottomIds();
	const auto idx = ids.indexOf(id);
	if (idx < 0) {
		return;
	}
	const auto target = std::clamp(int(idx) + delta, 0, int(ids.size()) - 1);
	if (target != idx) {
		ids.swapItemsAt(idx, target);
		SaveBottomIds(ids);
	}
}

void MoveToBottom(const QString &id, int targetIndex) {
	if (!FindItem(id)) {
		return;
	}
	auto top = ActiveIds();
	if (top.removeAll(id) > 0) {
		SaveActiveIds(top);
	}
	auto bottom = BottomIds();
	bottom.removeAll(id);
	const auto pos = (targetIndex < 0)
		? int(bottom.size())
		: std::clamp(targetIndex, 0, int(bottom.size()));
	bottom.insert(pos, id);
	SaveBottomIds(bottom);
}

void MoveToTop(const QString &id, int targetIndex) {
	if (!FindItem(id)) {
		return;
	}
	auto bottom = BottomIds();
	if (bottom.removeAll(id) > 0) {
		SaveBottomIds(bottom);
	}
	auto top = ActiveIds();
	top.removeAll(id);
	const auto pos = (targetIndex < 0)
		? int(top.size())
		: std::clamp(targetIndex, 0, int(top.size()));
	top.insert(pos, id);
	SaveActiveIds(top);
}

void ToggleBottomItem(const QString &id, bool enabled) {
	if (enabled) {
		MoveToBottom(id);
	} else {
		auto bottom = BottomIds();
		if (bottom.removeAll(id) > 0) {
			SaveBottomIds(bottom);
		}
	}
}

void ShowQuickAddMenu(
		not_null<Window::SessionController*> controller,
		not_null<QWidget*> anchor) {
	static base::unique_qptr<Ui::PopupMenu> sQuickMenu;
	sQuickMenu = base::make_unique_q<Ui::PopupMenu>(
		anchor,
		st::popupMenuWithIcons);
	const auto menu = sQuickMenu.get();
	const auto bottom = BottomIds();
	for (const auto &def : AllItems()) {
		if (def.id == u"ai"_q) {
			continue;
		}
		const auto id = def.id;
		const auto onBottom = bottom.contains(id);
		menu->addAction(
			def.title,
			[=] { ToggleBottomItem(id, !onBottom); },
			onBottom ? &st::menuIconSelect : def.icon);
	}
	menu->addSeparator();
	menu->addAction(
		u"Настроить всю панель..."_q,
		[=] { ShowSettingsBox(controller); },
		&st::menuIconSettings);
	menu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomLeft);
	menu->popup(anchor->mapToGlobal(QPoint(anchor->width() + 4, anchor->height())));
}

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Настройка боковой панели"_q));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		const auto addToggle = [&](const QString &title, const QString &key) {
			const auto btn = content->add(object_ptr<Ui::SettingsButton>(
				content,
				rpl::single(title),
				st::settingsButtonNoIcon));
			btn->toggleOn(
				Extera::Config::Instance().boolChanges(key));
			btn->toggledChanges() | rpl::on_next([=](bool value) {
				if (Extera::Bool(key) != value) {
					Extera::Config::Instance().setBool(key, value);
				}
			}, btn->lifetime());
		};

		Ui::AddSubsectionTitle(content, rpl::single(u"Расположение панели навигации"_q));

		const auto posStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		posStrip->resize(posStrip->width(), 42);
		posStrip->setCursor(style::cur_pointer);

		const auto posLabels = std::array<QString, 3>{
			u"Сверху"_q,
			u"Снизу"_q,
			u"Скрыть"_q,
		};

		posStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(posStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto cur = NavPosition();
			const auto accent = Maw::Glass::AccentColor();
			const auto gap = 6.;
			const auto cellW = (posStrip->width() - 2. - gap * 2.) / 3.;
			for (auto i = 0; i < 3; ++i) {
				const auto r = QRectF(1. + i * (cellW + gap), 2., cellW, posStrip->height() - 4.);
				const auto active = (i == cur);
				auto bg = active ? accent : st::windowBgOver->c;
				if (active) {
					bg.setAlphaF(0.22);
				}
				p.setPen(active ? QPen(accent, 1.5) : Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(r, 11., 11.);

				p.setPen(st::windowFg->c);
				p.setFont(st::semiboldFont);
				p.drawText(r, Qt::AlignCenter, posLabels[i]);
			}
		}, posStrip->lifetime());

		posStrip->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto gap = 6.;
				const auto cellW = (posStrip->width() - gap * 2.) / 3.;
				const auto idx = std::clamp(int(me->position().x() / (cellW + gap)), 0, 2);
				Extera::Config::Instance().setInt(QString::fromLatin1(kKeyNavPos), idx);
				posStrip->update();
			}
		}, posStrip->lifetime());

		Ui::AddSubsectionTitle(content, rpl::single(u"Системные кнопки панели"_q));
		addToggle(u"Кнопка меню / логотип сверху"_q, QString::fromLatin1(kKeyShowMenu));
		addToggle(u"Кнопка смены темы (луна) снизу"_q, QString::fromLatin1(kKeyShowTheme));
		addToggle(u"Кнопка «Ред.» под папками"_q, QString::fromLatin1(kKeyShowEdit));
		addToggle(u"Компактная высота иконок навигации"_q, QString::fromLatin1(kKeyCompact));

		Ui::AddSubsectionTitle(content, rpl::single(u"Элементы и порядок навигации"_q));

		const auto listWrap = content->add(object_ptr<Ui::VerticalLayout>(content));
		const auto rebuildList = box->lifetime().make_state<Fn<void()>>();
		*rebuildList = [=] {
			while (listWrap->count() > 0) {
				delete listWrap->widgetAt(0);
			}
			const auto active = ActiveIds();
			std::vector<ItemDef> ordered;
			for (const auto &id : active) {
				if (const auto def = FindItem(id)) {
					ordered.push_back(*def);
				}
			}
			for (const auto &def : AllItems()) {
				if (!active.contains(def.id)) {
					ordered.push_back(def);
				}
			}

			for (const auto &def : ordered) {
				const auto id = def.id;
				const auto isOn = active.contains(id);
				const auto activeIdx = active.indexOf(id);

				const auto row = listWrap->add(object_ptr<Ui::RpWidget>(listWrap));
				row->resize(row->width(), 44);
				row->show();

				const auto btn = Ui::CreateChild<Ui::SettingsButton>(
					row,
					rpl::single(def.title),
					st::settingsButtonNoIcon);
				btn->show();
				btn->toggleOn(rpl::single(isOn));
				btn->toggledChanges(
				) | rpl::filter([=](bool on) {
					return (on != isOn);
				}) | rpl::on_next([=](bool on) {
					ToggleId(id, on);
					crl::on_main(row, *rebuildList);
				}, btn->lifetime());

				Ui::IconButton *upBtn = nullptr;
				Ui::IconButton *downBtn = nullptr;
				if (isOn) {
					upBtn = Ui::CreateChild<Ui::IconButton>(row, st::defaultIconButton);
					upBtn->setAccessibleName(u"Вверх"_q);
					upBtn->setClickedCallback([=] {
						MoveId(id, -1);
						crl::on_main(row, *rebuildList);
					});
					upBtn->setVisible(activeIdx > 0);
					upBtn->paintRequest() | rpl::on_next([=](QRect) {
						QPainter p(upBtn);
						p.setPen(QPen(st::windowSubTextFg->c, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
						const auto c = upBtn->rect().center();
						p.drawLine(QPoint(c.x() - 4, c.y() + 2), QPoint(c.x(), c.y() - 2));
						p.drawLine(QPoint(c.x(), c.y() - 2), QPoint(c.x() + 4, c.y() + 2));
					}, upBtn->lifetime());

					downBtn = Ui::CreateChild<Ui::IconButton>(row, st::defaultIconButton);
					downBtn->setAccessibleName(u"Вниз"_q);
					downBtn->setClickedCallback([=] {
						MoveId(id, 1);
						crl::on_main(row, *rebuildList);
					});
					downBtn->setVisible(activeIdx + 1 < int(active.size()));
					downBtn->paintRequest() | rpl::on_next([=](QRect) {
						QPainter p(downBtn);
						p.setPen(QPen(st::windowSubTextFg->c, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
						const auto c = downBtn->rect().center();
						p.drawLine(QPoint(c.x() - 4, c.y() - 2), QPoint(c.x(), c.y() + 2));
						p.drawLine(QPoint(c.x(), c.y() + 2), QPoint(c.x() + 4, c.y() - 2));
					}, downBtn->lifetime());
				}

				row->sizeValue() | rpl::on_next([=](QSize s) {
					const auto rightPad = 64;
					btn->setGeometry(0, 0, std::max(0, s.width() - rightPad), s.height());
					if (upBtn) {
						upBtn->setGeometry(s.width() - 62, (s.height() - 30) / 2, 28, 30);
					}
					if (downBtn) {
						downBtn->setGeometry(s.width() - 32, (s.height() - 30) / 2, 28, 30);
					}
				}, row->lifetime());
			}
			listWrap->resizeToWidth(box->width());
			content->resizeToWidth(box->width());
		};
		(*rebuildList)();

		const auto resetBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			rpl::single(u"Сбросить боковую панель по умолчанию"_q),
			st::settingsButtonNoIcon));
		resetBtn->setClickedCallback([=] {
			auto &cfg = Extera::Config::Instance();
			cfg.setString(QString::fromLatin1(kKeyItems), u"chats,contacts,calls,saved,settings"_q);
			cfg.setInt(QString::fromLatin1(kKeyNavPos), 0);
			cfg.setBool(QString::fromLatin1(kKeyShowMenu), true);
			cfg.setBool(QString::fromLatin1(kKeyShowTheme), true);
			cfg.setBool(QString::fromLatin1(kKeyShowEdit), true);
			cfg.setBool(QString::fromLatin1(kKeyCompact), false);
			posStrip->update();
			(*rebuildList)();
		});

		Ui::AddDividerText(
			content,
			rpl::single(u"Вы также можете открыть эти настройки правым кликом по боковой панели. Порядок папок можно менять перетаскиванием."_q));

		box->addButton(rpl::single(u"Готово"_q), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Maw::SideRail
