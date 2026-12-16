#include "extera/maw_litegram.h"

#include "extera/extera_config.h"
#include "lang/lang_keys.h"
#include "ui/layers/generic_box.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

namespace Maw::LiteGram {

bool HideWallet() {
	return Extera::Bool(u"maw_lite_hide_wallet"_q);
}

bool HideStars() {
	return Extera::Bool(u"maw_lite_hide_stars"_q);
}

bool HideGifts() {
	return Extera::Bool(u"maw_lite_hide_gifts"_q);
}

bool HidePremium() {
	return Extera::Bool(u"maw_lite_hide_premium"_q);
}

bool HideBusiness() {
	return Extera::Bool(u"maw_lite_hide_business"_q);
}

bool HideCalls() {
	return Extera::Bool(u"maw_lite_hide_calls"_q);
}

bool HideContacts() {
	return Extera::Bool(u"maw_lite_hide_contacts"_q);
}

bool HideCreate() {
	return Extera::Bool(u"maw_lite_hide_create"_q);
}

bool HideEmojiBtn() {
	return Extera::Bool(u"maw_lite_hide_emoji_btn"_q);
}

bool HideAttachBtn() {
	return Extera::Bool(u"maw_lite_hide_attach_btn"_q);
}

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_exd_lite_title());
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		const auto addToggle = [&](const QString &title, const QString &key) {
			const auto btn = content->add(object_ptr<Ui::SettingsButton>(
				content,
				rpl::single(title),
				st::settingsButtonNoIcon));
			btn->toggleOn(Extera::Config::Instance().boolChanges(key));
			btn->toggledChanges() | rpl::on_next([=](bool value) {
				if (Extera::Bool(key) != value) {
					Extera::Config::Instance().setBool(key, value);
				}
			}, btn->lifetime());
		};

		// Quick presets.
		const auto hideMoneyBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_lite_hide_money(),
			st::settingsButtonNoIcon));
		hideMoneyBtn->setClickedCallback([=] {
			auto &cfg = Extera::Config::Instance();
			cfg.setBool(u"maw_lite_hide_wallet"_q, true);
			cfg.setBool(u"maw_lite_hide_stars"_q, true);
			cfg.setBool(u"maw_lite_hide_gifts"_q, true);
			cfg.setBool(u"maw_lite_hide_premium"_q, true);
			cfg.setBool(u"maw_lite_hide_business"_q, true);
		});

		const auto resetBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_lite_show_all(),
			st::settingsButtonNoIcon));
		resetBtn->setClickedCallback([=] {
			auto &cfg = Extera::Config::Instance();
			for (const auto &k : {
				u"maw_lite_hide_wallet"_q,
				u"maw_lite_hide_stars"_q,
				u"maw_lite_hide_gifts"_q,
				u"maw_lite_hide_premium"_q,
				u"maw_lite_hide_business"_q,
				u"maw_lite_hide_calls"_q,
				u"maw_lite_hide_contacts"_q,
				u"maw_lite_hide_create"_q,
				u"maw_lite_hide_emoji_btn"_q,
				u"maw_lite_hide_attach_btn"_q,
			}) {
				cfg.setBool(k, false);
			}
		});

		Ui::AddSubsectionTitle(content, tr::lng_exd_lite_money_section());
		addToggle(tr::lng_exd_lite_hide_wallet(tr::now), u"maw_lite_hide_wallet"_q);
		addToggle(tr::lng_exd_lite_hide_stars(tr::now), u"maw_lite_hide_stars"_q);
		addToggle(tr::lng_exd_lite_hide_gifts(tr::now), u"maw_lite_hide_gifts"_q);
		addToggle(tr::lng_exd_lite_hide_premium(tr::now), u"maw_lite_hide_premium"_q);
		addToggle(tr::lng_exd_lite_hide_business(tr::now), u"maw_lite_hide_business"_q);

		Ui::AddSubsectionTitle(content, tr::lng_exd_lite_sidebar_section());
		addToggle(tr::lng_exd_lite_hide_calls(tr::now), u"maw_lite_hide_calls"_q);
		addToggle(tr::lng_exd_lite_hide_contacts(tr::now), u"maw_lite_hide_contacts"_q);
		addToggle(tr::lng_exd_lite_hide_create(tr::now), u"maw_lite_hide_create"_q);

		Ui::AddSubsectionTitle(content, tr::lng_exd_lite_chats_section());
		addToggle(tr::lng_exd_lite_hide_stories(tr::now), u"hide_stories"_q);
		addToggle(tr::lng_exd_lite_hide_emoji_btn(tr::now), u"maw_lite_hide_emoji_btn"_q);
		addToggle(tr::lng_exd_lite_hide_attach_btn(tr::now), u"maw_lite_hide_attach_btn"_q);

		Ui::AddDividerText(
			content,
			tr::lng_exd_lite_description());

		box->addButton(tr::lng_exd_lite_done(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Maw::LiteGram
