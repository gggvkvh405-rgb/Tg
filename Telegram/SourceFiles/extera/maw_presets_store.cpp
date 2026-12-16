#include "extera/maw_presets_store.h"

#include "core/file_utilities.h"
#include "extera/extera_config.h"
#include "extera/maw_glass.h"
#include "extera/maw_optimization.h"
#include "extera/maw_video_bg.h"
#include "lang/lang_keys.h"
#include "settings.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/text/text_utilities.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtGui/QLinearGradient>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

#include <map>

namespace Maw::Presets {
namespace {

constexpr auto kMaxPresetBytes = 128 * 1024;
const auto kCatalogUrl = QString::fromLatin1(
	"https://raw.githubusercontent.com/mawwki/MawGram/main/presets/catalog.json");

enum class ValueKind {
	Bool,
	Int,
	HexColor,
	TokenList,
};

struct KeyRule {
	ValueKind kind = ValueKind::Bool;
	int minVal = 0;
	int maxVal = 0;
};

[[nodiscard]] const std::map<QString, KeyRule> &AllowedRules() {
	static const auto kRules = std::map<QString, KeyRule>{
		// Visual style & Glass / MD3E
		{ u"maw_glass"_q, { ValueKind::Bool } },
		{ u"md3"_q, { ValueKind::Bool } },
		{ u"maw_base_md3"_q, { ValueKind::Bool } },
		{ u"maw_frameless"_q, { ValueKind::Bool } },
		{ u"maw_glass_blur"_q, { ValueKind::Int, 0, 100 } },
		{ u"maw_glass_opacity"_q, { ValueKind::Int, 10, 95 } },
		{ u"maw_glass_bubble_opacity"_q, { ValueKind::Int, 15, 100 } },
		{ u"maw_glass_border"_q, { ValueKind::Bool } },
		{ u"maw_glass_unified_bg"_q, { ValueKind::Bool } },
		{ u"maw_glass_radius"_q, { ValueKind::Int, 0, 32 } },
		{ u"maw_accent_color"_q, { ValueKind::HexColor } },
		{ u"maw_anim_intensity"_q, { ValueKind::Int, 0, 3 } },
		{ u"maw_avatar_shape"_q, { ValueKind::Int, 0, 6 } },
		{ u"maw_avatar_rotate"_q, { ValueKind::Bool } },
		{ u"maw_live_wallpaper"_q, { ValueKind::Int, 0, 30 } },
		{ u"maw_anim_fps"_q, { ValueKind::Int, 30, 240 } },
		{ u"maw_motion_blur"_q, { ValueKind::Bool } },

		// MD3 controls & typography
		{ u"md3_switches"_q, { ValueKind::Bool } },
		{ u"md3_switches_muted"_q, { ValueKind::Bool } },
		{ u"md3_sliders"_q, { ValueKind::Bool } },
		{ u"material_design"_q, { ValueKind::Bool } },
		{ u"md3_google_sans"_q, { ValueKind::Bool } },
		{ u"md3_grouped"_q, { ValueKind::Bool } },
		{ u"md3_icons"_q, { ValueKind::Bool } },
		{ u"md3_rounded_selection"_q, { ValueKind::Bool } },
		{ u"md3_floating_field"_q, { ValueKind::Bool } },
		{ u"md3_drawer_corners"_q, { ValueKind::Bool } },
		{ u"md3_expressive"_q, { ValueKind::Bool } },

		// Typing animations
		{ u"maw_typing_anim"_q, { ValueKind::Bool } },
		{ u"maw_typing_erase_anim"_q, { ValueKind::Bool } },
		{ u"maw_typing_style"_q, { ValueKind::Int, 0, 10 } },
		{ u"maw_typing_color_mode"_q, { ValueKind::Int, 0, 5 } },
		{ u"maw_typing_smooth_caret"_q, { ValueKind::Bool } },
		{ u"maw_typing_speed"_q, { ValueKind::Int, 25, 250 } },
		{ u"maw_typing_intensity"_q, { ValueKind::Int, 25, 250 } },
		{ u"maw_typing_size"_q, { ValueKind::Int, 50, 200 } },

		// Side rail & Quick bar (no local paths)
		{ u"maw_rail_items"_q, { ValueKind::TokenList } },
		{ u"maw_rail_nav_pos"_q, { ValueKind::Int, 0, 2 } },
		{ u"maw_rail_show_menu"_q, { ValueKind::Bool } },
		{ u"maw_rail_show_theme"_q, { ValueKind::Bool } },
		{ u"maw_rail_show_edit"_q, { ValueKind::Bool } },
		{ u"maw_rail_compact"_q, { ValueKind::Bool } },
		{ u"maw_quick_bar_enabled"_q, { ValueKind::Bool } },
		{ u"maw_quick_bar_show_names"_q, { ValueKind::Bool } },

		// LiteGram UI declutter
		{ u"maw_lite_hide_wallet"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_stars"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_gifts"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_premium"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_business"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_calls"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_contacts"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_create"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_emoji_btn"_q, { ValueKind::Bool } },
		{ u"maw_lite_hide_attach_btn"_q, { ValueKind::Bool } },

		// Chats, dialogs, messages & media UX
		{ u"smooth_scroll"_q, { ValueKind::Bool } },
		{ u"smooth_scroll_speed"_q, { ValueKind::Int, 0, 3 } },
		{ u"avatar_corners"_q, { ValueKind::Int, 0, 50 } },
		{ u"single_corner_radius"_q, { ValueKind::Bool } },
		{ u"hide_status"_q, { ValueKind::Bool } },
		{ u"hide_stories"_q, { ValueKind::Bool } },
		{ u"sender_mini_avatars"_q, { ValueKind::Bool } },
		{ u"folder_title_style"_q, { ValueKind::Int, 0, 3 } },
		{ u"folder_counter"_q, { ValueKind::Int, 0, 3 } },
		{ u"hide_all_chats"_q, { ValueKind::Bool } },
		{ u"hide_archive"_q, { ValueKind::Bool } },
		{ u"show_id_dc"_q, { ValueKind::Int, 0, 3 } },
		{ u"disable_number_rounding"_q, { ValueKind::Bool } },
		{ u"time_with_seconds"_q, { ValueKind::Bool } },
		{ u"filter_zalgo"_q, { ValueKind::Bool } },
		{ u"relative_last_seen"_q, { ValueKind::Bool } },
		{ u"hide_phone"_q, { ValueKind::Bool } },
		{ u"hide_phone_mode"_q, { ValueKind::Int, 0, 2 } },
		{ u"sticker_size"_q, { ValueKind::Int, 8, 24 } },
		{ u"sticker_time"_q, { ValueKind::Int, 0, 2 } },
		{ u"unlimited_recent_stickers"_q, { ValueKind::Bool } },
		{ u"hide_reactions_private"_q, { ValueKind::Bool } },
		{ u"hide_reactions_groups"_q, { ValueKind::Bool } },
		{ u"hide_reactions_channels"_q, { ValueKind::Bool } },
		{ u"double_click_incoming"_q, { ValueKind::Int, 0, 6 } },
		{ u"double_click_outgoing"_q, { ValueKind::Int, 0, 6 } },
		{ u"right_click_incoming"_q, { ValueKind::Int, 0, 6 } },
		{ u"right_click_outgoing"_q, { ValueKind::Int, 0, 6 } },
		{ u"disable_notification_delay"_q, { ValueKind::Bool } },
		{ u"disable_telegram_ai"_q, { ValueKind::Bool } },
		{ u"disable_greeting_sticker"_q, { ValueKind::Bool } },
		{ u"comma_after_mention"_q, { ValueKind::Bool } },
		{ u"hide_copy_toast"_q, { ValueKind::Bool } },
		{ u"profile_music_cover"_q, { ValueKind::Bool } },
		{ u"exd_profile_music_card"_q, { ValueKind::Bool } },
		{ u"chars_counter"_q, { ValueKind::Bool } },
		{ u"select_service"_q, { ValueKind::Bool } },
		{ u"quote_reply"_q, { ValueKind::Bool } },
		{ u"name_accent"_q, { ValueKind::Bool } },
		{ u"inline_math"_q, { ValueKind::Bool } },
		{ u"hide_send_as"_q, { ValueKind::Bool } },
		{ u"remove_message_tail"_q, { ValueKind::Bool } },
		{ u"edited_icon"_q, { ValueKind::Bool } },
		{ u"online_indicator"_q, { ValueKind::Bool } },
		{ u"forward_count"_q, { ValueKind::Bool } },
		{ u"hide_share_button"_q, { ValueKind::Bool } },
		{ u"always_send_hd"_q, { ValueKind::Bool } },
		{ u"video_seek_step"_q, { ValueKind::Int, 1, 60 } },
		{ u"prefer_original_quality"_q, { ValueKind::Bool } },
		{ u"pause_on_minimize_video"_q, { ValueKind::Bool } },
		{ u"pause_on_minimize_voice"_q, { ValueKind::Bool } },
		{ u"pause_on_minimize_round"_q, { ValueKind::Bool } },
		{ u"custom_chat_themes"_q, { ValueKind::Bool } },
		{ u"wide_posts"_q, { ValueKind::Bool } },
		{ u"feed_in_menu"_q, { ValueKind::Bool } },
		{ u"feed_wide_posts"_q, { ValueKind::Bool } },
		{ u"wide_posts_group"_q, { ValueKind::Bool } },
		{ u"feed_unread_counter"_q, { ValueKind::Bool } },
		{ u"system_emoji"_q, { ValueKind::Bool } },
		{ u"disable_colorful_replies"_q, { ValueKind::Bool } },
		{ u"exd_text_preview"_q, { ValueKind::Bool } },
		{ u"poll_results_before_voting"_q, { ValueKind::Bool } },
		{ u"download_boost"_q, { ValueKind::Int, 0, 2 } },
		{ u"upload_boost"_q, { ValueKind::Bool } },

		// Privacy / Ayu / Ghost
		{ u"ayu_features"_q, { ValueKind::Bool } },
		{ u"ayu_keep_deleted"_q, { ValueKind::Bool } },
		{ u"ayu_edit_history"_q, { ValueKind::Bool } },
		{ u"deleted_mark"_q, { ValueKind::Int, 0, 3 } },
		{ u"translucent_deleted"_q, { ValueKind::Bool } },
		{ u"ghost_read"_q, { ValueKind::Bool } },
		{ u"ghost_stories"_q, { ValueKind::Bool } },
		{ u"ghost_online"_q, { ValueKind::Bool } },
		{ u"ghost_typing"_q, { ValueKind::Bool } },
		{ u"ghost_offline"_q, { ValueKind::Bool } },
		{ u"ayu_ghost_read_after"_q, { ValueKind::Bool } },
		{ u"exd_paste_guard"_q, { ValueKind::Bool } },
		{ u"exd_link_hint"_q, { ValueKind::Bool } },

		// Video background tuning (safe numeric/bool params only, no arbitrary paths)
		{ u"maw_video_bg_enabled"_q, { ValueKind::Bool } },
		{ u"maw_video_bg_dim"_q, { ValueKind::Int, 0, 90 } },
		{ u"maw_video_bg_blur"_q, { ValueKind::Int, 0, 100 } },
		{ u"maw_video_bg_speed"_q, { ValueKind::Int, 25, 250 } },
		{ u"maw_video_bg_fps"_q, { ValueKind::Int, 15, 120 } },
		{ u"maw_video_bg_fit"_q, { ValueKind::Int, 0, 2 } },
		{ u"maw_video_bg_zoom"_q, { ValueKind::Int, 80, 200 } },
		{ u"maw_video_bg_tint"_q, { ValueKind::Int, 0, 80 } },
		{ u"maw_video_bg_saturation"_q, { ValueKind::Int, 0, 200 } },
		{ u"maw_video_bg_flip"_q, { ValueKind::Bool } },
		{ u"maw_video_bg_pause_inactive"_q, { ValueKind::Bool } },

		// Streamer mode
		{ u"streamer_mode"_q, { ValueKind::Bool } },
		{ u"streamer_full"_q, { ValueKind::Bool } },
		{ u"streamer_name"_q, { ValueKind::Bool } },
		{ u"streamer_avatar"_q, { ValueKind::Bool } },
		{ u"streamer_profile"_q, { ValueKind::Bool } },
		{ u"streamer_notifications_off"_q, { ValueKind::Bool } },

		// Cats on composer
		{ u"cats_enabled"_q, { ValueKind::Bool } },
		{ u"cats_skin"_q, { ValueKind::Int, 0, 10 } },
		{ u"cats_count"_q, { ValueKind::Int, 1, 15 } },
		{ u"cats_size"_q, { ValueKind::Int, 60, 260 } },
		{ u"cats_speed"_q, { ValueKind::Int, 25, 250 } },
		{ u"cats_opacity"_q, { ValueKind::Int, 10, 100 } },
	};
	return kRules;
}

[[nodiscard]] bool IsRussianUi() {
	const auto lang = tr::lng_menu_settings(tr::now);
	return lang.contains(QChar(0x041D)) || lang.contains(QChar(0x043D));
}

[[nodiscard]] QString Tr(const QString &ru, const QString &en) {
	return IsRussianUi() ? ru : en;
}

[[nodiscard]] QString BackupPath() {
	return cWorkingDir() + u"tdata/maw_preset_backup.json"_q;
}

[[nodiscard]] QString CatalogCachePath() {
	return cWorkingDir() + u"tdata/maw_presets_catalog.json"_q;
}

void RepaintAllWindows() {
	for (const auto widget : QApplication::topLevelWidgets()) {
		if (widget && widget->isVisible()) {
			widget->update();
			for (const auto child : widget->findChildren<QWidget*>()) {
				if (child && child->isVisible()) {
					child->update();
				}
			}
		}
	}
}

struct PresetEntry {
	QString id;
	QString name;
	QString author;
	QString description;
	QString accentHex;
	QStringList tags;
	bool official = false;
	QJsonObject settings;
};

[[nodiscard]] std::vector<PresetEntry> BuiltinPresets() {
	return {
		{
			.id = u"maw_glass_default"_q,
			.name = Tr(u"MawGram Glass + MD3E (Фирменный)"_q, u"MawGram Glass + MD3E (Signature)"_q),
			.author = u"MawGram Team"_q,
			.description = Tr(
				u"Сбалансированное стекло, динамическая палитра MD3 Expressive, плавные анимации и котики."_q,
				u"Balanced glassmorphism, dynamic MD3 Expressive palette, smooth animations and cats."_q),
			.accentHex = u"#A6979C"_q,
			.tags = { u"Glass"_q, u"MD3E"_q, u"Official"_q },
			.official = true,
			.settings = QJsonObject{
				{ u"maw_glass"_q, true },
				{ u"md3"_q, true },
				{ u"maw_base_md3"_q, false },
				{ u"maw_glass_blur"_q, 30 },
				{ u"maw_glass_opacity"_q, 42 },
				{ u"maw_glass_bubble_opacity"_q, 54 },
				{ u"maw_glass_border"_q, false },
				{ u"maw_glass_radius"_q, 18 },
				{ u"maw_accent_color"_q, u"#A6979C"_q },
				{ u"maw_anim_intensity"_q, 1 },
				{ u"smooth_scroll"_q, true },
				{ u"maw_typing_anim"_q, true },
				{ u"cats_enabled"_q, true },
			},
		},
		{
			.id = u"maw_md3e_violet"_q,
			.name = Tr(u"Чистый MD3 Expressive • Лаванда"_q, u"Pure MD3 Expressive • Lavender"_q),
			.author = u"MawGram Team"_q,
			.description = Tr(
				u"Современный Material 3 Expressive без размытия стекла: тональные поверхности, мягкий фиолетовый акцент и максимальная чёткость."_q,
				u"Clean Material 3 Expressive without glass blur: tonal surfaces, soft violet accent and crisp readability."_q),
			.accentHex = u"#8B7CF6"_q,
			.tags = { u"MD3E"_q, u"Clean"_q, u"Official"_q },
			.official = true,
			.settings = QJsonObject{
				{ u"maw_glass"_q, false },
				{ u"md3"_q, true },
				{ u"maw_base_md3"_q, false },
				{ u"md3_expressive"_q, true },
				{ u"md3_grouped"_q, true },
				{ u"md3_switches"_q, true },
				{ u"md3_sliders"_q, true },
				{ u"maw_accent_color"_q, u"#8B7CF6"_q },
				{ u"maw_anim_intensity"_q, 1 },
				{ u"smooth_scroll"_q, true },
				{ u"cats_enabled"_q, false },
			},
		},
		{
			.id = u"maw_minimal_lite"_q,
			.name = Tr(u"Минимализм & Lite"_q, u"Minimalist & Lite"_q),
			.author = u"MawGram Team"_q,
			.description = Tr(
				u"Убирает всё лишнее: сторис, кошелёк, звёзды, подарки, премиум-баннеры и котиков. Только чаты и скорость."_q,
				u"Hides clutter: stories, wallet, stars, gifts, premium banners and cats. Pure messaging focus."_q),
			.accentHex = u"#6EA8FE"_q,
			.tags = { u"Minimal"_q, u"Lite"_q, u"Official"_q },
			.official = true,
			.settings = QJsonObject{
				{ u"maw_glass"_q, false },
				{ u"md3"_q, true },
				{ u"maw_base_md3"_q, false },
				{ u"maw_accent_color"_q, u"#6EA8FE"_q },
				{ u"hide_stories"_q, true },
				{ u"hide_status"_q, true },
				{ u"maw_lite_hide_wallet"_q, true },
				{ u"maw_lite_hide_stars"_q, true },
				{ u"maw_lite_hide_gifts"_q, true },
				{ u"maw_lite_hide_premium"_q, true },
				{ u"maw_lite_hide_business"_q, true },
				{ u"disable_telegram_ai"_q, true },
				{ u"disable_greeting_sticker"_q, true },
				{ u"cats_enabled"_q, false },
				{ u"maw_rail_compact"_q, true },
			},
		},
		{
			.id = u"maw_privacy_ghost"_q,
			.name = Tr(u"Приватность & Призрак"_q, u"Privacy & Ghost"_q),
			.author = u"MawGram Team"_q,
			.description = Tr(
				u"Скрывает номер телефона, включает сохранение удалённых и истории правок, защиту от вставки и подсказки ссылок."_q,
				u"Hides phone number, keeps deleted messages & edit history, enables paste guard and link hints."_q),
			.accentHex = u"#4ECDC4"_q,
			.tags = { u"Privacy"_q, u"Ayu"_q, u"Official"_q },
			.official = true,
			.settings = QJsonObject{
				{ u"hide_phone"_q, true },
				{ u"ayu_features"_q, true },
				{ u"ayu_keep_deleted"_q, true },
				{ u"ayu_edit_history"_q, true },
				{ u"translucent_deleted"_q, true },
				{ u"exd_paste_guard"_q, true },
				{ u"exd_link_hint"_q, true },
				{ u"disable_telegram_ai"_q, true },
				{ u"maw_accent_color"_q, u"#4ECDC4"_q },
			},
		},
		{
			.id = u"maw_240fps_perf"_q,
			.name = Tr(u"Киберспорт • 240 FPS"_q, u"Performance • 240 FPS"_q),
			.author = u"MawGram Team"_q,
			.description = Tr(
				u"Максимум плавности на высокогерцовых мониторах: 240 FPS, быстрая прокрутка, без тяжёлого размытия и лишних задержек."_q,
				u"Maximum smoothness for high-refresh monitors: 240 FPS, fast scrolling, low blur overhead."_q),
			.accentHex = u"#FF6B6B"_q,
			.tags = { u"240 FPS"_q, u"Fast"_q, u"Official"_q },
			.official = true,
			.settings = QJsonObject{
				{ u"maw_glass"_q, false },
				{ u"md3"_q, true },
				{ u"maw_base_md3"_q, false },
				{ u"maw_anim_fps"_q, 240 },
				{ u"maw_motion_blur"_q, false },
				{ u"maw_anim_intensity"_q, 2 },
				{ u"smooth_scroll"_q, true },
				{ u"smooth_scroll_speed"_q, 2 },
				{ u"disable_notification_delay"_q, true },
				{ u"download_boost"_q, 2 },
				{ u"upload_boost"_q, true },
				{ u"maw_accent_color"_q, u"#FF6B6B"_q },
				{ u"cats_enabled"_q, false },
			},
		},
	};
}

[[nodiscard]] std::vector<PresetEntry> ParseCatalogJson(const QByteArray &data) {
	auto result = std::vector<PresetEntry>();
	const auto doc = QJsonDocument::fromJson(data);
	if (!doc.isObject()) {
		return result;
	}
	const auto arr = doc.object().value(u"presets"_q).toArray();
	for (const auto &v : arr) {
		if (!v.isObject()) {
			continue;
		}
		const auto obj = v.toObject();
		const auto settings = obj.value(u"settings"_q).toObject();
		const auto sanitized = Sanitize(settings);
		if (sanitized.safe.isEmpty()) {
			continue;
		}
		auto entry = PresetEntry();
		entry.id = obj.value(u"id"_q).toString().left(48);
		entry.name = obj.value(u"name"_q).toString().trimmed().left(64);
		entry.author = obj.value(u"author"_q).toString().trimmed().left(48);
		entry.description = obj.value(u"description"_q).toString().trimmed().left(220);
		entry.official = obj.value(u"official"_q).toBool(false);
		entry.settings = sanitized.safe;
		if (entry.name.isEmpty()) {
			continue;
		}
		const auto accent = sanitized.safe.value(u"maw_accent_color"_q).toString();
		entry.accentHex = !accent.isEmpty()
			? accent
			: obj.value(u"accent"_q).toString(u"#A6979C"_q);
		for (const auto &tag : obj.value(u"tags"_q).toArray()) {
			const auto s = tag.toString().trimmed().left(20);
			if (!s.isEmpty() && entry.tags.size() < 4) {
				entry.tags.push_back(s);
			}
		}
		result.push_back(std::move(entry));
	}
	return result;
}

[[nodiscard]] std::vector<PresetEntry> LoadCachedCommunityPresets() {
	auto file = QFile(CatalogCachePath());
	if (!file.open(QIODevice::ReadOnly)) {
		return {};
	}
	return ParseCatalogJson(file.read(kMaxPresetBytes * 4));
}

void ShowPresetPreviewBox(
		not_null<Window::SessionController*> controller,
		const PresetEntry &entry,
		const SanitizeResult &sanitized,
		Fn<void()> onApplied = nullptr) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(entry.name));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		if (!entry.author.isEmpty()) {
			content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					Tr(u"Автор: "_q, u"Author: "_q) + entry.author,
					st::boxDividerLabel),
				st::boxRowPadding);
		}
		if (!entry.description.isEmpty()) {
			content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					entry.description,
					st::boxLabel),
				QMargins(
					st::boxRowPadding.left(),
					st::boxLittleSkip,
					st::boxRowPadding.right(),
					st::boxMediumSkip));
		}

		// Security verification summary
		const auto securityText = (sanitized.blockedKeys.isEmpty() && sanitized.invalidKeys.isEmpty())
			? Tr(
				u"Безопасность: проверено. Содержит только разрешённые настройки интерфейса (%1 шт.). Никаких скриптов, плагинов, прокси или ключей."_q,
				u"Security: verified. Contains only safe UI/UX settings (%1 keys). No scripts, plugins, proxies, or keys."_q)
				.arg(sanitized.safe.size())
			: Tr(
				u"Защита сработала: разрешено %1 безопасных настроек, автоматически заблокировано %2 неизвестных/небезопасных полей."_q,
				u"Protection active: %1 safe settings allowed, %2 unknown/unsafe fields automatically blocked."_q)
				.arg(sanitized.safe.size())
				.arg(sanitized.blockedKeys.size() + sanitized.invalidKeys.size());

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				securityText,
				st::boxDividerLabel),
			QMargins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				st::boxMediumSkip));

		const auto changes = DescribeChanges(sanitized.safe);
		auto previewText = QString();
		if (changes.isEmpty()) {
			previewText = Tr(
				u"Все параметры этого пресета уже совпадают с вашими текущими настройками."_q,
				u"All settings in this preset already match your current configuration."_q);
		} else {
			previewText = Tr(u"Что изменится:\n"_q, u"Changes to apply:\n"_q);
			const auto limit = std::min<int>(changes.size(), 14);
			for (auto i = 0; i < limit; ++i) {
				previewText += QString::fromUtf8("• ") + changes[i] + u"\n"_q;
			}
			if (changes.size() > limit) {
				previewText += Tr(u"... и ещё %1 настроек"_q, u"... and %1 more settings"_q)
					.arg(changes.size() - limit);
			}
		}

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				previewText.trimmed(),
				st::boxLabel),
			QMargins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				st::boxMediumSkip));

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr(
					u"Перед применением будет создан авто-бэкап — вы сможете откатить изменения в один клик."_q,
					u"An automatic backup will be saved so you can undo in one click."_q),
				st::boxDividerLabel),
			QMargins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				st::boxLittleSkip));

		box->addButton(
			rpl::single(Tr(u"Применить"_q, u"Apply"_q)),
			[=] {
				ApplySafe(sanitized.safe, true);
				box->closeBox();
				controller->showToast(Tr(
					u"Пресет «%1» применён"_q,
					u"Preset \"%1\" applied"_q).arg(entry.name));
				if (onApplied) {
					onApplied();
				}
			});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

constexpr auto kStoreWidth = 640;

class StorePillButton final : public Ui::RippleButton {
public:
	StorePillButton(
		QWidget *parent,
		const QString &text,
		bool primary = false,
		QColor accent = QColor())
	: Ui::RippleButton(parent, st::defaultRippleAnimation)
	, _text(text)
	, _primary(primary)
	, _accent(accent.isValid() ? accent : Maw::Glass::AccentColor()) {
		const auto w = st::semiboldFont->width(_text) + 28;
		resize(std::max(84, w), 34);
	}

	void setActive(bool active) {
		if (_primary != active) {
			_primary = active;
			update();
		}
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		const auto radius = r.height() / 2.;
		auto bg = _primary ? _accent : st::windowBgOver->c;
		if (_primary) {
			bg.setAlpha(isOver() ? 235 : 210);
		} else {
			bg.setAlpha(isOver() ? 210 : 125);
		}
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(r, radius, radius);
		paintRipple(p, 0, 0);

		p.setFont(_primary ? st::semiboldFont : st::normalFont);
		if (_primary) {
			const auto luma = 0.299 * _accent.red() + 0.587 * _accent.green() + 0.114 * _accent.blue();
			p.setPen(luma > 155 ? QColor(20, 20, 24) : QColor(255, 255, 255));
		} else {
			p.setPen(st::windowFg->c);
		}
		p.drawText(rect(), Qt::AlignCenter, _text);
	}

private:
	QString _text;
	bool _primary = false;
	QColor _accent;
};

class PresetCard final : public Ui::RippleButton {
public:
	PresetCard(
		QWidget *parent,
		const PresetEntry &entry)
	: Ui::RippleButton(parent, st::defaultRippleAnimation)
	, _entry(entry)
	, _accent(QColor::isValidColorName(entry.accentHex)
		? QColor(entry.accentHex)
		: Maw::Glass::AccentColor())
	, _isGlass(entry.settings.value(u"maw_glass"_q).toBool(false))
	, _isMd3(entry.settings.value(u"md3"_q).toBool(true)) {
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(rect()).adjusted(1, 1, -1, -1);
		constexpr auto kRadius = 16.0;

		auto clipPath = QPainterPath();
		clipPath.addRoundedRect(r, kRadius, kRadius);
		p.setClipPath(clipPath);

		// Card surface
		auto cardBg = st::windowBgOver->c;
		cardBg.setAlpha(isOver() ? 215 : 145);
		p.setPen(Qt::NoPen);
		p.setBrush(cardBg);
		p.drawRect(r);

		// Visual preview banner at top
		const auto heroH = 68.0;
		const auto heroRect = QRectF(r.left(), r.top(), r.width(), heroH);
		auto grad = QLinearGradient(heroRect.topLeft(), heroRect.bottomRight());
		auto c1 = _accent;
		c1.setAlpha(155);
		auto c2 = _accent.darker(155);
		c2.setAlpha(210);
		grad.setColorAt(0.0, c1);
		grad.setColorAt(1.0, c2);
		p.setBrush(grad);
		p.drawRect(heroRect);

		// Decorative mini chat bubbles inside preview
		auto inBubble = QColor(255, 255, 255, _isGlass ? 52 : 76);
		p.setBrush(inBubble);
		p.drawRoundedRect(QRectF(heroRect.left() + 14, heroRect.bottom() - 36, 94, 14), 7, 7);

		auto outBubble = _accent.lighter(135);
		outBubble.setAlpha(_isGlass ? 150 : 215);
		p.setBrush(outBubble);
		p.drawRoundedRect(QRectF(heroRect.right() - 102, heroRect.bottom() - 20, 88, 13), 6.5, 6.5);

		// Top-left style pill (Glass / MD3E / Classic)
		const auto modeText = (_isGlass && _isMd3)
			? u"Glass + MD3E"_q
			: _isMd3
			? u"MD3E"_q
			: u"Classic"_q;
		auto smallFont = st::normalFont;
		p.setFont(smallFont);
		const auto mw = smallFont->width(modeText) + 14;
		const auto modeRect = QRectF(heroRect.left() + 10, heroRect.top() + 9, mw, 20);
		p.setBrush(QColor(0, 0, 0, 88));
		p.drawRoundedRect(modeRect, 10, 10);
		p.setPen(QColor(255, 255, 255, 235));
		p.drawText(modeRect, Qt::AlignCenter, modeText);

		// Top-right Official / Community pill (never overlaps title!)
		const auto badgeText = _entry.official
			? Tr(u"Офиц."_q, u"Official"_q)
			: Tr(u"Сообщество"_q, u"Community"_q);
		const auto bw = smallFont->width(badgeText) + 14;
		const auto badgeRect = QRectF(heroRect.right() - bw - 10, heroRect.top() + 9, bw, 20);
		p.setBrush(_entry.official ? QColor(255, 255, 255, 215) : QColor(0, 0, 0, 88));
		p.drawRoundedRect(badgeRect, 10, 10);
		p.setPen(_entry.official ? QColor(22, 22, 26) : QColor(255, 255, 255, 235));
		p.drawText(badgeRect, Qt::AlignCenter, badgeText);

		// Card body
		const auto padX = 14;
		const auto textW = int(r.width()) - padX * 2;
		const auto bodyTop = int(heroRect.bottom()) + 10;

		p.setPen(st::windowFg->c);
		p.setFont(st::semiboldFont);
		const auto titleElided = st::semiboldFont->elided(_entry.name, std::max(40, textW));
		p.drawText(
			QRect(int(r.left()) + padX, bodyTop, textW, 20),
			Qt::AlignLeft | Qt::AlignVCenter,
			titleElided);

		// Author + settings count
		p.setPen(st::windowActiveTextFg->c);
		p.setFont(smallFont);
		const auto meta = (!_entry.author.isEmpty() ? _entry.author : u"MawGram"_q)
			+ QString::fromUtf8(" • ")
			+ Tr(u"%1 настроек"_q, u"%1 settings"_q).arg(_entry.settings.size());
		p.drawText(
			QRect(int(r.left()) + padX, bodyTop + 21, textW, 18),
			Qt::AlignLeft | Qt::AlignVCenter,
			smallFont->elided(meta, std::max(40, textW)));

		// 2-line description
		p.setPen(st::windowSubTextFg->c);
		const auto descRect = QRect(
			int(r.left()) + padX,
			bodyTop + 42,
			textW,
			38);
		p.drawText(
			descRect,
			Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			_entry.description);

		paintRipple(p, 0, 0);
	}

private:
	PresetEntry _entry;
	QColor _accent;
	bool _isGlass = false;
	bool _isMd3 = true;
};

class PresetGridWidget final : public Ui::RpWidget {
public:
	explicit PresetGridWidget(QWidget *parent)
	: Ui::RpWidget(parent) {
	}

	void setEntries(
			const std::vector<PresetEntry> &entries,
			Fn<void(const PresetEntry&)> onClick) {
		for (const auto card : _cards) {
			delete card;
		}
		_cards.clear();
		for (const auto &entry : entries) {
			const auto card = Ui::CreateChild<PresetCard>(this, entry);
			card->setClickedCallback([entry, onClick] {
				if (onClick) {
					onClick(entry);
				}
			});
			card->show();
			_cards.push_back(card);
		}
		layoutCards(width() > 0 ? width() : kStoreWidth);
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return layoutCards(newWidth);
	}

private:
	int layoutCards(int totalWidth) {
		constexpr auto kPadX = 16;
		constexpr auto kGap = 12;
		constexpr auto kCardH = 166;
		const auto cols = (totalWidth >= 460) ? 2 : 1;
		const auto cardW = std::max(
			180,
			(totalWidth - kPadX * 2 - kGap * (cols - 1)) / cols);
		for (auto i = 0; i < int(_cards.size()); ++i) {
			const auto col = i % cols;
			const auto row = i / cols;
			const auto x = kPadX + col * (cardW + kGap);
			const auto y = row * (kCardH + kGap);
			_cards[i]->setGeometry(x, y, cardW, kCardH);
		}
		if (_cards.empty()) {
			return 64;
		}
		const auto rows = (int(_cards.size()) + cols - 1) / cols;
		return rows * kCardH + (rows - 1) * kGap + 8;
	}

	std::vector<PresetCard*> _cards;
};

class HorizontalWrapRow final : public Ui::RpWidget {
public:
	explicit HorizontalWrapRow(QWidget *parent)
	: Ui::RpWidget(parent) {
	}

	void addWidget(QWidget *w) {
		_items.push_back(w);
		w->setParent(this);
		w->show();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		constexpr auto kPadX = 16;
		constexpr auto kGapX = 8;
		constexpr auto kGapY = 8;
		auto x = kPadX;
		auto y = 0;
		auto rowH = 0;
		const auto maxX = std::max(kPadX + 100, newWidth - kPadX);
		for (const auto w : _items) {
			if (!w || w->isHidden()) {
				continue;
			}
			if (x > kPadX && x + w->width() > maxX) {
				x = kPadX;
				y += rowH + kGapY;
				rowH = 0;
			}
			w->move(x, y);
			x += w->width() + kGapX;
			rowH = std::max(rowH, w->height());
		}
		return y + rowH;
	}

private:
	std::vector<QWidget*> _items;
};

} // namespace

SanitizeResult Sanitize(const QJsonObject &raw) {
	auto result = SanitizeResult();
	const auto &rules = AllowedRules();
	static const auto kHexRegex = QRegularExpression(u"^#[0-9A-Fa-f]{6}$"_q);
	static const auto kTokenListRegex = QRegularExpression(u"^[a-z0-9_,]{0,96}$"_q);

	for (auto i = raw.begin(); i != raw.end(); ++i) {
		const auto key = i.key();
		const auto ruleIt = rules.find(key);
		if (ruleIt == rules.end()) {
			result.blockedKeys.push_back(key);
			continue;
		}
		const auto &rule = ruleIt->second;
		const auto &val = i.value();
		auto accepted = QJsonValue();
		auto valid = false;

		switch (rule.kind) {
		case ValueKind::Bool:
			if (val.isBool()) {
				accepted = val.toBool();
				valid = true;
			}
			break;
		case ValueKind::Int:
			if (val.isDouble()) {
				const auto iv = val.toInt();
				accepted = std::clamp(iv, rule.minVal, rule.maxVal);
				valid = true;
			}
			break;
		case ValueKind::HexColor:
			if (val.isString()) {
				const auto s = val.toString().trimmed();
				if (kHexRegex.match(s).hasMatch()) {
					accepted = s.toUpper();
					valid = true;
				}
			}
			break;
		case ValueKind::TokenList:
			if (val.isString()) {
				const auto s = val.toString().trimmed().toLower();
				if (kTokenListRegex.match(s).hasMatch()) {
					accepted = s;
					valid = true;
				}
			}
			break;
		}

		if (!valid) {
			result.invalidKeys.push_back(key);
			continue;
		}
		result.safe.insert(key, accepted);
		if (Extera::Config::Instance().valueOf(key) != accepted) {
			++result.changedCount;
		}
	}
	return result;
}

QJsonObject ExportCurrentSafe() {
	auto result = QJsonObject();
	const auto &cfg = Extera::Config::Instance();
	for (const auto &[key, rule] : AllowedRules()) {
		Q_UNUSED(rule);
		const auto val = cfg.valueOf(key);
		if (!val.isUndefined() && !val.isNull()) {
			result.insert(key, val);
		}
	}
	return result;
}

QStringList DescribeChanges(const QJsonObject &safe) {
	auto list = QStringList();
	const auto &cfg = Extera::Config::Instance();

	const auto onOff = [](bool v) {
		return v ? Tr(u"Вкл"_q, u"On"_q) : Tr(u"Выкл"_q, u"Off"_q);
	};

	const auto styleChanged = (safe.contains(u"maw_glass"_q) && cfg.valueOf(u"maw_glass"_q) != safe.value(u"maw_glass"_q))
		|| (safe.contains(u"md3"_q) && cfg.valueOf(u"md3"_q) != safe.value(u"md3"_q))
		|| (safe.contains(u"maw_base_md3"_q) && cfg.valueOf(u"maw_base_md3"_q) != safe.value(u"maw_base_md3"_q));
	if (styleChanged) {
		const auto glass = safe.contains(u"maw_glass"_q)
			? safe.value(u"maw_glass"_q).toBool()
			: cfg.boolValue(u"maw_glass"_q);
		const auto md3 = safe.contains(u"md3"_q)
			? safe.value(u"md3"_q).toBool()
			: cfg.boolValue(u"md3"_q);
		const auto baseMd3 = safe.contains(u"maw_base_md3"_q)
			? safe.value(u"maw_base_md3"_q).toBool()
			: cfg.boolValue(u"maw_base_md3"_q);
		const auto mode = (glass && md3)
			? u"Glass + MD3E"_q
			: (md3 && baseMd3)
			? u"baseMD3"_q
			: md3
			? u"MD3E"_q
			: u"Telegram"_q;
		list.push_back(Tr(u"Режим стиля: "_q, u"Style mode: "_q) + mode);
	}

	const auto addIfChanged = [&](const QString &key, const QString &ruLabel, const QString &enLabel) {
		if (!safe.contains(key)) {
			return;
		}
		const auto next = safe.value(key);
		if (cfg.valueOf(key) == next) {
			return;
		}
		const auto label = Tr(ruLabel, enLabel);
		if (next.isBool()) {
			list.push_back(label + u": "_q + onOff(next.toBool()));
		} else if (next.isDouble()) {
			list.push_back(label + u": "_q + QString::number(next.toInt()));
		} else if (next.isString()) {
			list.push_back(label + u": "_q + next.toString());
		}
	};

	addIfChanged(u"maw_accent_color"_q, u"Акцентный цвет"_q, u"Accent color"_q);
	addIfChanged(u"maw_glass_blur"_q, u"Размытие стекла"_q, u"Glass blur"_q);
	addIfChanged(u"maw_glass_opacity"_q, u"Непрозрачность стекла"_q, u"Glass opacity"_q);
	addIfChanged(u"maw_anim_fps"_q, u"Частота анимаций (FPS)"_q, u"Animation FPS"_q);
	addIfChanged(u"smooth_scroll"_q, u"Плавная прокрутка"_q, u"Smooth scrolling"_q);
	addIfChanged(u"maw_typing_anim"_q, u"Анимация ввода"_q, u"Typing animation"_q);
	addIfChanged(u"cats_enabled"_q, u"Котики на панели"_q, u"Cats on composer"_q);
	addIfChanged(u"hide_stories"_q, u"Скрыть сторис"_q, u"Hide stories"_q);
	addIfChanged(u"hide_phone"_q, u"Скрыть телефон"_q, u"Hide phone"_q);
	addIfChanged(u"ayu_keep_deleted"_q, u"Сохранять удалённые"_q, u"Keep deleted messages"_q);
	addIfChanged(u"ayu_edit_history"_q, u"История правок"_q, u"Edit history"_q);
	addIfChanged(u"maw_lite_hide_wallet"_q, u"Скрыть Кошелёк"_q, u"Hide Wallet"_q);
	addIfChanged(u"maw_lite_hide_stars"_q, u"Скрыть Звёзды"_q, u"Hide Stars"_q);
	addIfChanged(u"maw_lite_hide_premium"_q, u"Скрыть Premium"_q, u"Hide Premium"_q);

	auto otherCount = 0;
	for (auto i = safe.begin(); i != safe.end(); ++i) {
		if (cfg.valueOf(i.key()) != i.value()) {
			++otherCount;
		}
	}
	const auto listed = list.size();
	if (otherCount > listed) {
		list.push_back(Tr(
			u"И ещё %1 параметров интерфейса"_q,
			u"Plus %1 more UI settings"_q).arg(otherCount - listed));
	}
	return list;
}

QString AllowedKeysSchemaForAi() {
	return uR"(Allowed MawGram config keys (JSON object for ```mawconfig):
- Style: maw_glass (bool), md3 (bool), maw_base_md3 (bool), maw_frameless (bool), maw_accent_color ("#RRGGBB")
- Glass: maw_glass_blur (0..100), maw_glass_opacity (10..95), maw_glass_bubble_opacity (15..100), maw_glass_radius (0..32), maw_glass_border (bool), maw_glass_unified_bg (bool)
- Video BG: maw_video_bg_enabled (bool), maw_video_bg_dim (0..90), maw_video_bg_blur (0..100), maw_video_bg_speed (25..250), maw_video_bg_fps (15..120), maw_video_bg_zoom (80..200), maw_video_bg_tint (0..80), maw_video_bg_saturation (0..200), maw_video_bg_flip (bool), maw_video_bg_pause_inactive (bool)
- Performance & Anim: maw_anim_fps (30..240), maw_anim_intensity (0..3), maw_motion_blur (bool), smooth_scroll (bool), smooth_scroll_speed (0..3), download_boost (0..2), upload_boost (bool), disable_notification_delay (bool)
- Typing Anim: maw_typing_anim (bool), maw_typing_erase_anim (bool), maw_typing_style (0..10), maw_typing_color_mode (0..5), maw_typing_smooth_caret (bool), maw_typing_speed (25..250), maw_typing_intensity (25..250)
- Cats: cats_enabled (bool), cats_skin (0..10), cats_count (1..15), cats_size (60..260), cats_speed (25..250), cats_opacity (10..100)
- UI & Declutter: hide_stories (bool), hide_status (bool), hide_phone (bool), hide_archive (bool), hide_all_chats (bool), wide_posts (bool), feed_in_menu (bool), avatar_corners (0..50), maw_avatar_shape (0..6), maw_avatar_rotate (bool), sticker_size (8..24), time_with_seconds (bool), show_id_dc (0..3)
- LiteGram Hide: maw_lite_hide_wallet, maw_lite_hide_stars, maw_lite_hide_gifts, maw_lite_hide_premium, maw_lite_hide_business, maw_lite_hide_calls, maw_lite_hide_contacts, maw_lite_hide_create, maw_lite_hide_emoji_btn, maw_lite_hide_attach_btn (all bool)
- Side Rail & Quick Bar: maw_rail_compact (bool), maw_rail_show_menu (bool), maw_rail_show_theme (bool), maw_rail_show_edit (bool), maw_quick_bar_enabled (bool), maw_quick_bar_show_names (bool)
- Privacy & Ayu: ayu_features (bool), ayu_keep_deleted (bool), ayu_edit_history (bool), translucent_deleted (bool), ghost_read (bool), ghost_stories (bool), ghost_online (bool), ghost_typing (bool), ghost_offline (bool), exd_paste_guard (bool), exd_link_hint (bool)
- Streamer: streamer_mode (bool), streamer_full (bool), streamer_name (bool), streamer_avatar (bool), streamer_notifications_off (bool))"_q;
}

bool ApplySafe(const QJsonObject &safe, bool createBackup) {
	const auto sanitized = Sanitize(safe);
	if (sanitized.safe.isEmpty()) {
		return false;
	}
	if (createBackup) {
		QDir().mkpath(QFileInfo(BackupPath()).absolutePath());
		QSaveFile backup(BackupPath());
		if (backup.open(QIODevice::WriteOnly)) {
			backup.write(QJsonDocument(ExportCurrentSafe()).toJson(QJsonDocument::Compact));
			backup.commit();
		}
	}
	auto &cfg = Extera::Config::Instance();
	for (auto i = sanitized.safe.begin(); i != sanitized.safe.end(); ++i) {
		cfg.setValue(i.key(), i.value());
	}
	cfg.saveNow();
	Maw::Glass::SyncMd3Palette();
	Maw::Glass::InvalidateCache();
	Maw::VideoBg::Reload();
	RepaintAllWindows();
	return true;
}

bool HasBackup() {
	return QFileInfo::exists(BackupPath());
}

bool RestoreBackup() {
	auto file = QFile(BackupPath());
	if (!file.open(QIODevice::ReadOnly)) {
		return false;
	}
	const auto obj = QJsonDocument::fromJson(file.read(kMaxPresetBytes)).object();
	if (obj.isEmpty()) {
		return false;
	}
	return ApplySafe(obj, false);
}

void ShowImportFileDialog(not_null<Window::SessionController*> controller) {
	FileDialog::GetOpenPath(
		nullptr,
		Tr(u"Импорт пресета настроек (.mawpreset)"_q, u"Import settings preset (.mawpreset)"_q),
		u"MawGram Presets (*.mawpreset *.json);;All Files (*.*)"_q,
		[=](const FileDialog::OpenResult &result) {
			if (result.paths.isEmpty()) {
				return;
			}
			const auto path = result.paths.front();
			const auto info = QFileInfo(path);
			if (info.size() > kMaxPresetBytes) {
				controller->showToast(Tr(
					u"Файл слишком большой (>128 КБ) — отклонён в целях безопасности"_q,
					u"File too large (>128 KB) — rejected for security"_q));
				return;
			}
			auto file = QFile(path);
			if (!file.open(QIODevice::ReadOnly)) {
				controller->showToast(Tr(u"Не удалось открыть файл"_q, u"Failed to open file"_q));
				return;
			}
			const auto doc = QJsonDocument::fromJson(file.readAll());
			if (!doc.isObject()) {
				controller->showToast(Tr(u"Некорректный JSON-файл пресета"_q, u"Invalid preset JSON file"_q));
				return;
			}
			const auto root = doc.object();
			const auto rawSettings = root.contains(u"settings"_q) && root.value(u"settings"_q).isObject()
				? root.value(u"settings"_q).toObject()
				: root;
			const auto sanitized = Sanitize(rawSettings);
			if (sanitized.safe.isEmpty()) {
				controller->showToast(Tr(
					u"В файле нет безопасных настроек MawGram"_q,
					u"No valid safe MawGram settings found in file"_q));
				return;
			}
			auto entry = PresetEntry();
			entry.name = root.value(u"name"_q).toString().trimmed();
			if (entry.name.isEmpty()) {
				entry.name = info.completeBaseName();
			}
			entry.author = root.value(u"author"_q).toString().trimmed();
			entry.description = root.value(u"description"_q).toString().trimmed();
			entry.settings = sanitized.safe;
			entry.accentHex = sanitized.safe.value(u"maw_accent_color"_q).toString(u"#A6979C"_q);
			ShowPresetPreviewBox(controller, entry, sanitized);
		});
}

void ShowExportPresetBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr(
			u"Поделиться настройками (.mawpreset)"_q,
			u"Share settings (.mawpreset)"_q)));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			Tr(
				u"Экспортируются только безопасные настройки интерфейса и UX. Ваши API-ключи, токены, прокси и локальные пути НЕ попадут в файл."_q,
				u"Only safe UI/UX settings are exported. Your API keys, tokens, proxies, and local file paths are NEVER included."_q),
			st::boxDividerLabel));

		const auto nameField = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(Tr(u"Название пресета"_q, u"Preset name"_q)),
			Tr(u"Мой стиль MawGram"_q, u"My MawGram Style"_q)));
		const auto authorField = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(Tr(u"Автор (ник)"_q, u"Author (handle)"_q)),
			QString()));
		const auto descField = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			rpl::single(Tr(u"Краткое описание"_q, u"Short description"_q)),
			QString()));

		box->setFocusCallback([=] { nameField->setFocusFast(); });

		box->addButton(
			rpl::single(Tr(u"Сохранить .mawpreset"_q, u"Save .mawpreset"_q)),
			[=] {
				const auto name = nameField->getLastText().trimmed().isEmpty()
					? u"MawGram Preset"_q
					: nameField->getLastText().trimmed().left(64);
				const auto author = authorField->getLastText().trimmed().left(48);
				const auto desc = descField->getLastText().trimmed().left(220);
				const auto payload = QJsonObject{
					{ u"format"_q, u"mawgram-preset-v1"_q },
					{ u"name"_q, name },
					{ u"author"_q, author },
					{ u"description"_q, desc },
					{ u"accent"_q, Extera::String(u"maw_accent_color"_q) },
					{ u"settings"_q, ExportCurrentSafe() },
				};
				const auto bytes = QJsonDocument(payload).toJson(QJsonDocument::Indented);
				box->closeBox();
				FileDialog::GetWritePath(
					nullptr,
					Tr(u"Сохранить пресет настроек"_q, u"Save settings preset"_q),
					u"MawGram Preset (*.mawpreset)"_q,
					u"my_settings.mawpreset"_q,
					[=](const QString &path) {
						if (path.isEmpty()) {
							return;
						}
						QSaveFile file(path);
						if (file.open(QIODevice::WriteOnly)) {
							file.write(bytes);
							if (file.commit()) {
								controller->showToast(Tr(
									u"Пресет сохранён! Теперь его можно скинуть другу"_q,
									u"Preset saved! You can now share it with friends"_q));
								return;
							}
						}
						controller->showToast(Tr(u"Ошибка сохранения файла"_q, u"Failed to save file"_q));
					});
			});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowStore(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr(
			u"Магазин настроек"_q,
			u"Settings Store"_q)));
		box->setWidth(kStoreWidth);

		const auto root = box->verticalLayout();

		// Compact pill action toolbar (never truncates!)
		const auto actionsRow = root->add(
			object_ptr<HorizontalWrapRow>(root),
			QMargins(0, 2, 0, 10));
		const auto shareBtn = Ui::CreateChild<StorePillButton>(
			actionsRow,
			Tr(u"Поделиться (.mawpreset)"_q, u"Share (.mawpreset)"_q),
			true);
		shareBtn->setClickedCallback([=] { ShowExportPresetBox(controller); });
		actionsRow->addWidget(shareBtn);

		const auto importBtn = Ui::CreateChild<StorePillButton>(
			actionsRow,
			Tr(u"Импорт файла"_q, u"Import file"_q),
			false);
		importBtn->setClickedCallback([=] { ShowImportFileDialog(controller); });
		actionsRow->addWidget(importBtn);

		if (HasBackup()) {
			const auto undoBtn = Ui::CreateChild<StorePillButton>(
				actionsRow,
				Tr(u"Откатить"_q, u"Undo last"_q),
				false);
			undoBtn->setClickedCallback([=] {
				if (RestoreBackup()) {
					controller->showToast(Tr(
						u"Предыдущие настройки восстановлены"_q,
						u"Previous settings restored"_q));
				}
			});
			actionsRow->addWidget(undoBtn);
		}

		// Search field
		const auto searchField = root->add(
			object_ptr<Ui::InputField>(
				root,
				st::defaultInputField,
				rpl::single(Tr(
					u"Поиск по названию, автору или тегу..."_q,
					u"Search by name, author, or tag..."_q))),
			QMargins(16, 0, 16, 10));

		// Category filter chips
		struct FilterCat {
			QString id;
			QString label;
		};
		const auto categories = std::vector<FilterCat>{
			{ u"all"_q, Tr(u"Все"_q, u"All"_q) },
			{ u"official"_q, Tr(u"Официальные"_q, u"Official"_q) },
			{ u"community"_q, Tr(u"Сообщество"_q, u"Community"_q) },
			{ u"glass"_q, u"Glass"_q },
			{ u"md3e"_q, u"MD3E"_q },
			{ u"minimal"_q, Tr(u"Минимализм"_q, u"Minimal"_q) },
			{ u"privacy"_q, Tr(u"Приватность"_q, u"Privacy"_q) },
		};

		struct StoreState {
			std::vector<PresetEntry> all;
			QString activeFilter = u"all"_q;
			QString query;
			std::vector<std::pair<QString, StorePillButton*>> filterButtons;
		};
		const auto state = std::make_shared<StoreState>();

		const auto filterRow = root->add(
			object_ptr<HorizontalWrapRow>(root),
			QMargins(0, 0, 0, 8));

		const auto statusLabel = root->add(
			object_ptr<Ui::FlatLabel>(
				root,
				Tr(
					u"✓ Безопасный каталог (только проверенные UI/UX настройки)"_q,
					u"✓ Verified catalog (safe UI/UX settings only)"_q),
				st::boxDividerLabel),
			QMargins(16, 0, 16, 10));

		const auto grid = root->add(
			object_ptr<PresetGridWidget>(root),
			QMargins(0, 0, 0, 6));

		const auto applyFilter = [=] {
			auto filtered = std::vector<PresetEntry>();
			const auto q = state->query.trimmed().toLower();
			for (const auto &entry : state->all) {
				if (state->activeFilter == u"official"_q && !entry.official) {
					continue;
				}
				if (state->activeFilter == u"community"_q && entry.official) {
					continue;
				}
				if (state->activeFilter == u"glass"_q
					&& !entry.settings.value(u"maw_glass"_q).toBool(false)) {
					continue;
				}
				if (state->activeFilter == u"md3e"_q
					&& (entry.settings.value(u"maw_glass"_q).toBool(false)
						|| !entry.settings.value(u"md3"_q).toBool(true))) {
					continue;
				}
				if (state->activeFilter == u"minimal"_q) {
					const auto hasLite = entry.settings.value(u"hide_stories"_q).toBool(false)
						|| entry.settings.value(u"maw_lite_hide_wallet"_q).toBool(false)
						|| entry.tags.contains(u"Minimal"_q, Qt::CaseInsensitive)
						|| entry.tags.contains(u"Lite"_q, Qt::CaseInsensitive);
					if (!hasLite) {
						continue;
					}
				}
				if (state->activeFilter == u"privacy"_q) {
					const auto hasPriv = entry.settings.value(u"hide_phone"_q).toBool(false)
						|| entry.settings.value(u"ayu_keep_deleted"_q).toBool(false)
						|| entry.tags.contains(u"Privacy"_q, Qt::CaseInsensitive);
					if (!hasPriv) {
						continue;
					}
				}
				if (!q.isEmpty()) {
					const auto hay = (entry.name + u" "_q + entry.author + u" "_q
						+ entry.description + u" "_q + entry.tags.join(u" "_q)).toLower();
					if (!hay.contains(q)) {
						continue;
					}
				}
				filtered.push_back(entry);
			}
			grid->setEntries(filtered, [=](const PresetEntry &entry) {
				const auto sanitized = Sanitize(entry.settings);
				ShowPresetPreviewBox(controller, entry, sanitized);
			});
			grid->resizeToWidth(kStoreWidth);
			root->resizeToWidth(kStoreWidth);
			statusLabel->setText(Tr(
				u"✓ Проверено • Показано пресетов: %1 из %2"_q,
				u"✓ Verified • Showing %1 of %2 presets"_q)
				.arg(int(filtered.size()))
				.arg(int(state->all.size())));
		};

		for (const auto &cat : categories) {
			const auto chip = Ui::CreateChild<StorePillButton>(
				filterRow,
				cat.label,
				cat.id == u"all"_q);
			state->filterButtons.push_back({ cat.id, chip });
			const auto catId = cat.id;
			chip->setClickedCallback([=] {
				state->activeFilter = catId;
				for (const auto &[id, btn] : state->filterButtons) {
					btn->setActive(id == catId);
				}
				applyFilter();
			});
			filterRow->addWidget(chip);
		}

		searchField->changes() | rpl::on_next([=] {
			state->query = searchField->getLastText();
			applyFilter();
		}, searchField->lifetime());

		const auto setCatalog = [=](const std::vector<PresetEntry> &community) {
			state->all = BuiltinPresets();
			for (const auto &entry : community) {
				auto duplicate = false;
				for (const auto &existing : state->all) {
					if (!entry.id.isEmpty() && existing.id == entry.id) {
						duplicate = true;
						break;
					}
				}
				if (!duplicate) {
					state->all.push_back(entry);
				}
			}
			applyFilter();
		};

		setCatalog(LoadCachedCommunityPresets());

		const auto guard = QPointer<Ui::GenericBox>(box.get());
		auto req = QNetworkRequest(QUrl(kCatalogUrl));
		req.setTransferTimeout(10000);
		req.setRawHeader("User-Agent", "MawGram/0.6.8");
		const auto reply = Extera::SharedNetworkManager()->get(req);
		QObject::connect(reply, &QNetworkReply::finished, [=] {
			reply->deleteLater();
			if (!guard) {
				return;
			}
			if (reply->error() != QNetworkReply::NoError) {
				return;
			}
			const auto bytes = reply->read(kMaxPresetBytes * 4);
			const auto parsed = ParseCatalogJson(bytes);
			if (!parsed.empty()) {
				QDir().mkpath(QFileInfo(CatalogCachePath()).absolutePath());
				QSaveFile cache(CatalogCachePath());
				if (cache.open(QIODevice::WriteOnly)) {
					cache.write(bytes);
					cache.commit();
				}
				setCatalog(parsed);
			}
		});

		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

} // namespace Maw::Presets
