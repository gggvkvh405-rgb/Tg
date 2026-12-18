#include "extera/extera_config.h"

#include <QtCore/QHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>

#include <set>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSaveFile>
#include <QtCore/QDir>
#ifdef Q_OS_WIN
#include <windows.h>
#include <DbgHelp.h>
#endif
#include <rpl/combine.h>

namespace Extera {
namespace {

constexpr auto kSaveDelay = crl::time(1000);
constexpr auto kResolvedCacheLimit = 512;

[[nodiscard]] const QJsonObject &Defaults() {
	static const auto result = QJsonObject{
		{ u"md3_switches_muted"_q, true },
		{ u"translate_button"_q, true },
		{ u"translate_chats"_q, false },
		{ u"translate_provider"_q, 0 },
		{ u"smooth_scroll_speed"_q, 1 },
		{ u"translate_target"_q, QString() },
		{ u"translate_follow_app"_q, false },
		{ u"translate_skip"_q, QString() },
		{ u"disable_number_rounding"_q, false },
		{ u"time_with_seconds"_q, true },
		{ u"filter_zalgo"_q, true },
		{ u"download_boost"_q, 2 },
		{ u"upload_boost"_q, true },
		{ u"relative_last_seen"_q, false },
		{ u"hide_phone"_q, true },
		{ u"hide_phone_mode"_q, 0 },
		{ u"ayu_features"_q, true },
		{ u"ayu_ghost"_q, false },
		{ u"ayu_ghost_read"_q, true },
		{ u"ayu_ghost_stories"_q, true },
		{ u"ayu_ghost_online"_q, true },
		{ u"ayu_ghost_typing"_q, true },
		{ u"ayu_ghost_offline"_q, true },
		{ u"ayu_ghost_read_after"_q, true },
		{ u"ayu_save_deleted"_q, true },
		{ u"ghost_read"_q, true },
		{ u"ghost_stories"_q, true },
		{ u"ghost_online"_q, true },
		{ u"ghost_typing"_q, true },
		{ u"ghost_offline"_q, true },
		{ u"ayu_keep_deleted"_q, true },
		{ u"plugins_guard"_q, 0 },
		{ u"ai_chat_main"_q, true },
		{ u"ayu_edit_history"_q, true },
		{ u"guard_llm_provider"_q, 0 },
		{ u"guard_llm_key"_q, QString() },
		{ u"guard_llm_model"_q, QString() },
		{ u"port_llm_provider"_q, 0 },
		{ u"port_llm_key"_q, QString() },
		{ u"port_llm_model"_q, QString() },
		{ u"port_llm_endpoint"_q, QString() },
		{ u"port_llm_mode"_q, 0 },
		{ u"guard_model_check"_q, 0 },
		{ u"guard_model_version"_q, QString() },
		{ u"plugins_guard_blocked"_q, QString() },
		{ u"ayu_save_bots"_q, true },
		{ u"ayu_bypass_protection"_q, true },
		{ u"deleted_mark"_q, 2 },
		{ u"translucent_deleted"_q, true },
		{ u"disable_colorful_replies"_q, false },
		{ u"install_conf"_q, u"ayu=0"_q },
		{ u"show_id_dc"_q, 1 },
		{ u"hide_archive"_q, false },

		{ u"avatar_corners"_q, 28 },
		{ u"single_corner_radius"_q, true },
		{ u"hide_status"_q, false },
		{ u"hide_stories"_q, false },
		{ u"sender_mini_avatars"_q, false },
		{ u"folder_title_style"_q, 0 },
		{ u"folder_counter"_q, 0 },
		{ u"hide_all_chats"_q, false },
		{ u"streamer_mode"_q, false },
		{ u"streamer_full"_q, false },
		{ u"streamer_capture"_q, 0 },
		{ u"menu_order"_q, QString() },
		{ u"menu_hidden"_q, QString() },
		{ u"streamer_name"_q, true },
		{ u"streamer_avatar"_q, true },
		{ u"streamer_profile"_q, true },
		{ u"streamer_private"_q, true },
		{ u"streamer_channels"_q, true },
		{ u"streamer_phone"_q, 0 },
		{ u"streamer_username"_q, 0 },
		{ u"streamer_id"_q, 0 },
		{ u"streamer_private_avatar"_q, true },
		{ u"streamer_private_name"_q, true },
		{ u"streamer_private_text"_q, true },
		{ u"streamer_bots_avatar"_q, true },
		{ u"streamer_bots_name"_q, true },
		{ u"streamer_bots_text"_q, true },
		{ u"streamer_groups_avatar"_q, true },
		{ u"streamer_groups_name"_q, true },
		{ u"streamer_groups_text"_q, true },
		{ u"streamer_channels_avatar"_q, false },
		{ u"streamer_channels_name"_q, false },
		{ u"streamer_channels_text"_q, true },
		{ u"streamer_shown"_q, QString() },
		{ u"streamer_hidden"_q, QString() },
		{ u"streamer_notifications_off"_q, true },
		{ u"streamer_everywhere"_q, false },
		{ u"streamer_presets"_q, QString() },
		{ u"streamer_hotkey"_q, QString() },
		{ u"streamer_hotkey_shot"_q, QString() },
		{ u"feed_in_menu"_q, true },
		{ u"feed_wide_posts"_q, true },
		{ u"wide_posts_group"_q, true },
		{ u"feed_unread_counter"_q, true },
		{ u"feed_include_archived"_q, true },
		{ u"feed_hidden"_q, QString() },
		{ u"feed_categories"_q, QString() },
		{ u"feed_category"_q, 0 },
		{ u"system_emoji"_q, false },

		{ u"sticker_size"_q, 14 },
		{ u"sticker_time"_q, 0 },
		{ u"unlimited_recent_stickers"_q, true },
		{ u"hide_reactions_private"_q, false },
		{ u"hide_reactions_groups"_q, false },
		{ u"hide_reactions_channels"_q, false },
		{ u"double_click_incoming"_q, 0 },
		{ u"double_click_outgoing"_q, 0 },
		{ u"right_click_incoming"_q, 5 },
		{ u"right_click_outgoing"_q, 5 },
		{ u"disable_notification_delay"_q, false },
		{ u"disable_telegram_ai"_q, false },
		{ u"disable_greeting_sticker"_q, false },
		{ u"comma_after_mention"_q, false },
		{ u"hide_copy_toast"_q, false },
		{ u"capture_protection"_q, false },
		{ u"sbx_leak_tokens"_q, false },
		{ u"profile_music_cover"_q, true },
		{ u"exd_profile_music_card"_q, true },
		{ u"keep_locally_peers"_q, QString() },
		{ u"chars_counter"_q, true },
		{ u"select_service"_q, true },
		{ u"gif_bot"_q, QString() },
		{ u"favorite_emoji"_q, QString() },
		{ u"auto_update"_q, 1 },
		{ u"plugins_no_auto_safe"_q, false },
		{ u"plugins_dev_server"_q, false },
		{ u"quote_reply"_q, true },
		{ u"name_accent"_q, false },
		{ u"inline_math"_q, true },
		{ u"hide_send_as"_q, false },
		{ u"remove_message_tail"_q, false },
		{ u"edited_icon"_q, true },
		{ u"online_indicator"_q, true },
		{ u"forward_count"_q, true },
		{ u"hide_share_button"_q, false },
		{ u"menu_copy_photo"_q, true },
		{ u"menu_save"_q, true },
		{ u"menu_repeat"_q, false },
		{ u"menu_quick_row"_q, true },
		{ u"menu_quick_items"_q, u"reply,delete,copy,forward,pin"_q },
		{ u"menu_history"_q, true },
		{ u"menu_details"_q, true },
		{ u"always_send_hd"_q, true },
		{ u"video_seek_step"_q, 5 },
		{ u"prefer_original_quality"_q, true },
		{ u"pause_on_minimize_video"_q, false },
		{ u"pause_on_minimize_voice"_q, false },
		{ u"pause_on_minimize_round"_q, false },

		{ u"md3_switches"_q, true },
		{ u"md3_sliders"_q, true },
		{ u"material_design"_q, true },
		{ u"md3"_q, true },
		{ u"md3_google_sans"_q, true },
		{ u"md3_grouped"_q, true },
		{ u"md3_icons"_q, true },
		{ u"smooth_scroll"_q, true },
		{ u"exd_text_preview"_q, true },
		{ u"md3_intro_shown"_q, false },
		{ u"md3_rounded_selection"_q, true },
		{ u"md3_floating_field"_q, true },
		{ u"md3_drawer_corners"_q, true },
		{ u"md3_expressive"_q, true },
		{ u"exd_sync_auto"_q, false },
		{ u"exd_sync_keys"_q, false },
		{ u"exd_sync_date"_q, 0 },
		{ u"exd_presets_changed"_q, 0 },
		{ u"exd_update_beta"_q, false },
		{ u"exd_update_skip"_q, QString() },
		{ u"custom_chat_themes"_q, true },
		{ u"app_icon"_q, QString() },
		{ u"app_icon_square"_q, false },
		{ u"full_members"_q, true },
		{ u"ws_proxy"_q, false },
		{ u"ws_proxy_secret"_q, QString() },
		{ u"ws_proxy_port"_q, 0 },
		{ u"ws_proxy_dc_ip"_q, QString() },
		{ u"ws_proxy_buf_kb"_q, 256 },
		{ u"ws_proxy_pool"_q, 4 },
		{ u"ws_proxy_cf"_q, true },
		{ u"ws_proxy_cf_domain"_q, QString() },
		{ u"ws_proxy_cf_worker"_q, QString() },
		{ u"ws_proxy_h2"_q, true },
		{ u"ws_proxy_secure"_q, true },
		{ u"ws_proxy_fake_tls"_q, QString() },
		{ u"ws_proxy_log"_q, false },
		{ u"welcome_shown"_q, false },
		{ u"wizard_shown"_q, true },
		{ u"changelog_seen"_q, 700400402 },
		{ u"notify_sound"_q, QString() },
		{ u"ringtone_sound"_q, QString() },
		{ u"cats_enabled"_q, true },
		{ u"cats_skin"_q, 1 },
		{ u"cats_count"_q, 5 },
		{ u"cats_size"_q, 160 },
		{ u"cats_speed"_q, 100 },
		{ u"cats_jump_height"_q, 150 },
		{ u"cats_jump_chance"_q, 100 },
		{ u"cats_wave_amp"_q, 100 },
		{ u"cats_opacity"_q, 100 },
		{ u"cats_direction"_q, 0 },
		{ u"cats_scenes"_q, true },
		{ u"cats_interactions"_q, true },
		{ u"cats_scope"_q, 0 },
		{ u"local_premium_emoji"_q, true },
		{ u"local_premium"_q, true },
		{ u"premium_no_ads"_q, true },
		{ u"transcribe_provider"_q, 0 },
		{ u"premium_wizard_shown"_q, false },
		{ u"poll_results_before_voting"_q, true },
		{ u"bottom_button"_q, 0 },
		{ u"exd_round_size"_q, 0 },
		{ u"wide_posts"_q, false },
		{ u"ai_chat_key"_q, QString() },
		{ u"ai_chat_model"_q, 0 },
		{ u"ai_chat_role"_q, 0 },
		{ u"ai_chat_history"_q, 3 },
		{ u"ai_chat_streaming"_q, true },
		{ u"ai_chat_temperature"_q, 10 },
		{ u"plugins_enabled"_q, true },
		{ u"plugins_pinned"_q, QString() },
		{ u"plugins_developer_mode"_q, true },
		{ u"plugins_compact_view"_q, false },
		{ u"plugins_window_sort"_q, 0 },
		{ u"exd_paste_guard"_q, true },
		{ u"exd_link_hint"_q, true },
		{ u"exd_keyword_radar"_q, false },
		{ u"exd_noise_collapse"_q, false },
		{ u"exd_shot_background"_q, true },
		{ u"exd_save_ttl"_q, true },
		{ u"exd_radar_name"_q, true },
		{ u"exd_radar_words"_q, QString() },
		{ u"ai_chat_llm_provider"_q, 12 },
		{ u"ai_chat_llm_key"_q, QString() },
		{ u"ai_chat_llm_model"_q, u"opencode/big-pickle"_q },
		{ u"ai_chat_llm_endpoint"_q, QString() },
		{ u"ai_chat_gemini_model"_q, QString() },
		{ u"plugins_unknown_sources"_q, true },
		{ u"plugins_safe_mode"_q, false },
		{ u"plugins_guard_level"_q, 2 },

		{ u"maw_glass"_q, true },
		{ u"maw_base_md3"_q, false },
		{ u"maw_frameless"_q, true },
		{ u"maw_glass_blur"_q, 30 },
		{ u"maw_glass_opacity"_q, 42 },
		{ u"maw_glass_bubble_opacity"_q, 54 },
		{ u"maw_glass_border"_q, false },
		{ u"maw_glass_unified_bg"_q, true },
		{ u"maw_glass_radius"_q, 18 },
		{ u"maw_accent_color"_q, u"#A6979C"_q },
		{ u"maw_installed_tag"_q, QString() },
		{ u"maw_anim_enabled"_q, true },
		{ u"maw_anim_intensity"_q, 2 },
		{ u"maw_anim_speed"_q, 100 },
		{ u"maw_anim_hover"_q, true },
		{ u"maw_anim_messages"_q, true },
		{ u"maw_anim_splash"_q, true },
		{ u"maw_avatar_shape"_q, 1 },
		{ u"maw_onboarding_done"_q, false },
		{ u"maw_live_wallpaper"_q, 0 },
		{ u"maw_anim_fps"_q, 60 },
		{ u"maw_motion_blur"_q, true },
		{ u"maw_avatar_rotate"_q, false },
		{ u"maw_bass_sounds"_q, false },
		{ u"maw_bass_volume"_q, 70 },
		{ u"maw_bass_sound_scroll"_q, true },
		{ u"maw_bass_sound_click"_q, true },
		{ u"maw_bass_sound_send"_q, true },
		{ u"maw_bass_sound_switch"_q, true },
		{ u"maw_bass_sound_open"_q, true },
		{ u"maw_bass_sound_back"_q, true },

		{ u"maw_typing_anim"_q, true },
		{ u"maw_typing_erase_anim"_q, true },
		{ u"maw_typing_style"_q, 0 },
		{ u"maw_typing_color_mode"_q, 0 },
		{ u"maw_typing_smooth_caret"_q, true },
		{ u"maw_typing_speed"_q, 100 },
		{ u"maw_typing_intensity"_q, 100 },
		{ u"maw_typing_size"_q, 100 },

		{ u"maw_video_bg_enabled"_q, false },
		{ u"maw_video_bg_path"_q, QString() },
		{ u"maw_video_bg_dim"_q, 25 },
		{ u"maw_video_bg_blur"_q, 0 },
		{ u"maw_video_bg_speed"_q, 100 },
		{ u"maw_video_bg_fps"_q, 60 },
		{ u"maw_video_bg_fit"_q, 0 },
		{ u"maw_video_bg_zoom"_q, 100 },
		{ u"maw_video_bg_tint"_q, 15 },
		{ u"maw_video_bg_saturation"_q, 100 },
		{ u"maw_video_bg_flip"_q, false },
		{ u"maw_video_bg_pause_inactive"_q, true },
		{ u"maw_wallpapers_library"_q, QJsonArray() },
		{ u"maw_wallpapers_active_id"_q, QString() },
		{ u"maw_chat_wallpapers"_q, QJsonObject() },

		{ u"maw_quick_bar_enabled"_q, false },
		{ u"maw_quick_bar_show_names"_q, true },
		{ u"maw_quick_bar_peers"_q, QString() },

		{ u"maw_lite_hide_wallet"_q, false },
		{ u"maw_lite_hide_stars"_q, false },
		{ u"maw_lite_hide_gifts"_q, false },
		{ u"maw_lite_hide_premium"_q, false },
		{ u"maw_lite_hide_business"_q, false },
		{ u"maw_lite_hide_calls"_q, false },
		{ u"maw_lite_hide_contacts"_q, false },
		{ u"maw_lite_hide_create"_q, false },
		{ u"maw_lite_hide_emoji_btn"_q, false },
		{ u"maw_lite_hide_attach_btn"_q, false },

		{ u"maw_rail_items"_q, u"chats,contacts,calls,saved,plugins,settings"_q },
		{ u"maw_rail_bottom_items"_q, QString() },
		{ u"maw_rail_nav_pos"_q, 0 },
		{ u"maw_rail_show_menu"_q, true },
		{ u"maw_rail_show_theme"_q, false },
		{ u"maw_rail_show_edit"_q, true },
		{ u"maw_rail_compact"_q, false },

		{ u"maw_opt_static_md3e"_q, false },
		{ u"maw_opt_lite_glass"_q, false },
		{ u"maw_opt_video_lite"_q, false },
		{ u"maw_opt_pause_bg"_q, true },
		{ u"maw_opt_aggressive_gc"_q, false },
		{ u"maw_ram_limiter_enabled"_q, false },
		{ u"maw_ram_limit_mb"_q, 512 },
		{ u"maw_ram_limiter_hard"_q, false },
	};
	return result;
}

[[nodiscard]] QHash<QString, QJsonValue> &ResolvedCache() {
	static auto cache = QHash<QString, QJsonValue>();
	return cache;
}

} // namespace

Config &Config::Instance() {
	static const auto result = new Config();
	return *result;
}

Config::Config()
: _saveTimer([=] { saveNow(); }) {
}

void Config::setWorkingDir(const QString &path) {
	_path = path + u"tdata/extera.json"_q;
	_loaded = false;
	_values = QJsonObject();
	ResolvedCache().clear();
	load();
}

QString Config::path() const {
	return _path;
}

void Config::load() {
	if (_loaded) {
		return;
	}
	if (_path.isEmpty()) {
		return;
	}
	_loaded = true;
	ResolvedCache().clear();
	auto migrated = false;
	auto file = QFile(path());
	if (file.open(QIODevice::ReadOnly)) {
		const auto raw = file.readAll();
		file.close();
		auto parseError = QJsonParseError();
		const auto document = QJsonDocument::fromJson(raw, &parseError);
		if (parseError.error == QJsonParseError::NoError && document.isObject()) {
			_values = document.object();
		} else if (!raw.trimmed().isEmpty()) {
			const auto backupPath = path() + u".corrupt"_q;
			QFile::remove(backupPath);
			QFile::copy(path(), backupPath);
			migrated = true;
		}
	}
	const auto beforeCount = _values.size();
	const auto old = [&](const QString &key, bool fallback) {
		return _values.contains(key)
			? _values.value(key).toBool()
			: fallback;
	};
	if (!_values.contains(u"migrated_local_premium"_q)) {
		_values.insert(u"local_premium"_q, false);
		_values.insert(u"migrated_local_premium"_q, true);
	}
	if (!_values.contains(u"maw_migrated_ws_proxy_06"_q)) {
		_values.insert(u"ws_proxy"_q, false);
		_values.insert(u"maw_migrated_ws_proxy_06"_q, true);
	}
	if (!_values.contains(u"maw_migrated_ai_opencode_068"_q)) {
		const auto hasGeminiKey = !_values.value(u"ai_chat_key"_q).toString().trimmed().isEmpty();
		const auto hasProv = _values.contains(u"ai_chat_llm_provider"_q);
		if (!hasGeminiKey && (!hasProv || _values.value(u"ai_chat_llm_provider"_q).toInt() == 0)) {
			_values.insert(u"ai_chat_llm_provider"_q, 12);
			if (_values.value(u"ai_chat_llm_model"_q).toString().trimmed().isEmpty()) {
				_values.insert(u"ai_chat_llm_model"_q, u"opencode/big-pickle"_q);
			}
		}
		_values.insert(u"maw_migrated_ai_opencode_068"_q, true);
	}
	if (!_values.contains(u"maw_migrated_rail_ai_068"_q)) {
		auto items = _values.contains(u"maw_rail_items"_q) ? _values.value(u"maw_rail_items"_q).toString() : u"chats,contacts,calls,saved,settings"_q;
		if (!items.split(',').contains(u"ai"_q)) {
			if (items.contains(u"settings"_q)) {
				items.replace(u"settings"_q, u"ai,settings"_q);
			} else {
				items += items.isEmpty() ? u"ai"_q : u",ai"_q;
			}
			_values.insert(u"maw_rail_items"_q, items);
		}
		_values.insert(u"maw_migrated_rail_ai_068"_q, true);
	}
	const auto features = old(u"ayu_features"_q, false);
	if (!_values.contains(u"migrated_ayu_keep_deleted"_q)) {
		if (!_values.contains(u"ayu_keep_deleted"_q) && _values.contains(u"ayu_features"_q)) {
			_values.insert(
				u"ayu_keep_deleted"_q,
				features && old(u"ayu_save_deleted"_q, true));
		}
		_values.insert(u"migrated_ayu_keep_deleted"_q, true);
	}
	if (!_values.contains(u"ghost_read"_q)) {
		const auto ghost = features && old(u"ayu_ghost"_q, false);
		for (const auto &key : {
				u"read"_q,
				u"stories"_q,
				u"online"_q,
				u"typing"_q,
				u"offline"_q }) {
			_values.insert(
				u"ghost_"_q + key,
				ghost && old(u"ayu_ghost_"_q + key, true));
		}
	}
	if (migrated || _values.size() != beforeCount) {
		_saveTimer.callOnce(kSaveDelay);
	}
}

void Config::applyInstallChoice(const QStringList &paths) {
	load();
	for (const auto &path : paths) {
		auto file = QFile(path);
		if (!file.open(QIODevice::ReadOnly)) {
			continue;
		}
		const auto content = QString::fromUtf8(file.readAll()).trimmed();
		const auto stored = _values.value(u"install_conf"_q).toString();
		if (content.isEmpty() || stored == content) {
			return;
		} else if (stored.isEmpty() && !_values.isEmpty()) {
			setString(u"install_conf"_q, content);
			return;
		}
		for (const auto &line : content.split('\n')) {
			const auto parts = line.trimmed().split('=');
			if (parts.size() != 2) {
				continue;
			} else if (parts[0] == u"ayu"_q) {
				setBool(u"ayu_features"_q, parts[1] == u"1"_q);
				setBool(u"ayu_keep_deleted"_q, parts[1] == u"1"_q);
			}
		}
		setString(u"install_conf"_q, content);
		return;
	}
}

QJsonValue Config::valueOf(const QString &key) const {
	return value(key);
}

void Config::setValue(const QString &key, QJsonValue value) {
	set(key, std::move(value));
}

QJsonValue Config::value(const QString &key) const {
	if (!_loaded) {
		const_cast<Config*>(this)->load();
	}
	if (_loaded) {
		auto &cache = ResolvedCache();
		if (const auto ci = cache.constFind(key); ci != cache.constEnd()) {
			return *ci;
		}
		const auto i = _values.constFind(key);
		const auto res = (i != _values.constEnd())
			? *i
			: Defaults().value(key);
		cache.insert(key, res);
		if (cache.size() > kResolvedCacheLimit) {
			cache.erase(cache.constBegin());
		}
		return res;
	}
	const auto i = _values.constFind(key);
	if (i != _values.constEnd()) {
		return *i;
	}
	return Defaults().value(key);
}

void Config::set(const QString &key, QJsonValue value) {
	load();
	if (value == Defaults().value(key)) {
		if (!_values.contains(key)) {
			return;
		}
		_values.remove(key);
	} else if (_values.value(key) == value) {
		return;
	} else {
		_values.insert(key, value);
	}
	if (_loaded) {
		ResolvedCache().insert(key, value);
	}
	_saveTimer.callOnce(kSaveDelay);
	_changes.fire_copy(key);
}

bool Config::boolValue(const QString &key) const {
	return value(key).toBool();
}

int Config::intValue(const QString &key) const {
	return value(key).toInt();
}

QString Config::stringValue(const QString &key) const {
	return value(key).toString();
}

void Config::setBool(const QString &key, bool value) {
	set(key, value);
}

void Config::setInt(const QString &key, int value) {
	set(key, value);
}

void Config::setString(const QString &key, const QString &value) {
	set(key, value);
}

rpl::producer<bool> Config::boolChanges(const QString &key) const {
	return rpl::single(
		boolValue(key)
	) | rpl::then(_changes.events(
	) | rpl::filter(
		rpl::mappers::_1 == key
	) | rpl::map([=] {
		return boolValue(key);
	})) | rpl::distinct_until_changed();
}

rpl::producer<QString> Config::stringChanges(const QString &key) const {
	return rpl::single(
		stringValue(key)
	) | rpl::then(_changes.events(
	) | rpl::filter(
		rpl::mappers::_1 == key
	) | rpl::map([=] {
		return stringValue(key);
	})) | rpl::distinct_until_changed();
}

rpl::producer<int> Config::intChanges(const QString &key) const {
	return rpl::single(
		intValue(key)
	) | rpl::then(_changes.events(
	) | rpl::filter(
		rpl::mappers::_1 == key
	) | rpl::map([=] {
		return intValue(key);
	})) | rpl::distinct_until_changed();
}

rpl::producer<QString> Config::changes() const {
	return _changes.events();
}

QByteArray Config::exportJson() const {
	const_cast<Config*>(this)->load();
	return QJsonDocument(_values).toJson(QJsonDocument::Indented);
}

bool Config::importJson(const QByteArray &data) {
	const auto document = QJsonDocument::fromJson(data);
	if (!document.isObject()) {
		return false;
	}
	load();
	const auto imported = document.object();
	for (auto i = imported.begin(); i != imported.end(); ++i) {
		if (Defaults().contains(i.key())) {
			set(i.key(), i.value());
		}
	}
	return true;
}

void Config::reset() {
	load();
	const auto keys = _values.keys();
	for (const auto &key : keys) {
		set(key, Defaults().value(key));
	}
}

void Config::clearResolvedCache() {
	ResolvedCache().clear();
}

void Config::saveNow() {
	_saveTimer.cancel();
	if (_path.isEmpty()) {
		return;
	}
	QDir().mkpath(QFileInfo(_path).absolutePath());
	auto file = QSaveFile(path());
	if (!file.open(QIODevice::WriteOnly)) {
		return;
	}
	const auto bytes = QJsonDocument(_values).toJson(QJsonDocument::Indented);
	if (file.write(bytes) != bytes.size()) {
		file.cancelWriting();
		return;
	}
	file.commit();
}

bool IsBoolKey(const QString &key) {
	return Defaults().value(key).isBool();
}

#ifdef Q_OS_WIN
namespace {

using MiniDumpWriteDumpType = BOOL(WINAPI*)(
	HANDLE,
	DWORD,
	HANDLE,
	MINIDUMP_TYPE,
	PMINIDUMP_EXCEPTION_INFORMATION,
	PMINIDUMP_USER_STREAM_INFORMATION,
	PMINIDUMP_CALLBACK_INFORMATION);

wchar_t DumpFolder[MAX_PATH] = { 0 };
MiniDumpWriteDumpType DumpWriter = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER PreviousFilter = nullptr;

LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS *info) {
	static volatile LONG entered = 0;
	if (DumpWriter && !InterlockedExchange(&entered, 1)) {
		SYSTEMTIME time;
		GetLocalTime(&time);
		wchar_t path[MAX_PATH + 64] = { 0 };
		swprintf_s(
			path,
			L"%sexd-%04d%02d%02d-%02d%02d%02d.dmp",
			DumpFolder,
			time.wYear,
			time.wMonth,
			time.wDay,
			time.wHour,
			time.wMinute,
			time.wSecond);
		const auto file = CreateFileW(
			path,
			GENERIC_WRITE,
			0,
			nullptr,
			CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL,
			nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			auto exception = MINIDUMP_EXCEPTION_INFORMATION();
			exception.ThreadId = GetCurrentThreadId();
			exception.ExceptionPointers = info;
			exception.ClientPointers = FALSE;
			DumpWriter(
				GetCurrentProcess(),
				GetCurrentProcessId(),
				file,
				MINIDUMP_TYPE(MiniDumpWithIndirectlyReferencedMemory
					| MiniDumpWithThreadInfo
					| MiniDumpWithUnloadedModules),
				info ? &exception : nullptr,
				nullptr,
				nullptr);
			CloseHandle(file);
		}
	}
	return PreviousFilter
		? PreviousFilter(info)
		: EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void InstallCrashDumps(const QString &folder) {
	QDir().mkpath(folder);
	const auto native = QDir::toNativeSeparators(folder).toStdWString();
	if (native.size() + 1 >= MAX_PATH) {
		return;
	}
	wcscpy_s(DumpFolder, native.c_str());
	if (const auto library = LoadLibraryW(L"dbghelp.dll")) {
		DumpWriter = reinterpret_cast<MiniDumpWriteDumpType>(
			GetProcAddress(library, "MiniDumpWriteDump"));
	}
	if (DumpWriter) {
		PreviousFilter = SetUnhandledExceptionFilter(WriteCrashDump);
	}
}
#else
void InstallCrashDumps(const QString &folder) {
}
#endif

bool Bool(const QString &key) {
	return Config::Instance().boolValue(key);
}

int Int(const QString &key) {
	return Config::Instance().intValue(key);
}

QString String(const QString &key) {
	return Config::Instance().stringValue(key);
}

bool AyuEnabled(const QString &key) {
	return Bool(key);
}

const QStringList &GhostKeys() {
	static const auto result = QStringList{
		u"ghost_read"_q,
		u"ghost_stories"_q,
		u"ghost_online"_q,
		u"ghost_typing"_q,
		u"ghost_offline"_q,
	};
	return result;
}

void SetGhostAll(bool enabled) {
	for (const auto &key : GhostKeys()) {
		Config::Instance().setBool(key, enabled);
	}
}

rpl::producer<bool> GhostActiveValue() {
	auto list = std::vector<rpl::producer<bool>>();
	for (const auto &key : GhostKeys()) {
		list.push_back(Config::Instance().boolChanges(key));
	}
	return rpl::combine(
		std::move(list)
	) | rpl::map([](const std::vector<bool> &values) {
		return std::any_of(values.begin(), values.end(), [](bool v) { return v; });
	}) | rpl::distinct_until_changed();
}

[[nodiscard]] std::set<uint64> &GhostReadAllowed() {
	static auto result = std::set<uint64>();
	return result;
}

void AllowGhostRead(uint64 peerId) {
	GhostReadAllowed().emplace(peerId);
}

bool ConsumeGhostRead(uint64 peerId) {
	return GhostReadAllowed().erase(peerId) > 0;
}

bool GhostActive() {
	for (const auto &key : GhostKeys()) {
		if (Bool(key)) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] bool GhostOption(const QString &key) {
	return Bool(key);
}

bool GhostRead() {
	return GhostOption(u"ghost_read"_q);
}

bool GhostStories() {
	return GhostOption(u"ghost_stories"_q);
}

bool KeepLocallyFor(uint64 peerId) {
	return String(u"keep_locally_peers"_q).split(
		',',
		Qt::SkipEmptyParts).contains(QString::number(peerId));
}

void SetKeepLocallyFor(uint64 peerId, bool value) {
	auto list = String(u"keep_locally_peers"_q).split(
		',',
		Qt::SkipEmptyParts);
	const auto key = QString::number(peerId);
	if (value == list.contains(key)) {
		return;
	}
	if (value) {
		list.push_back(key);
	} else {
		list.removeAll(key);
	}
	Config::Instance().setString(u"keep_locally_peers"_q, list.join(','));
}

bool GhostOnline() {
	return GhostOption(u"ghost_online"_q);
}

bool GhostTyping() {
	return GhostOption(u"ghost_typing"_q);
}

bool GhostOffline() {
	return GhostOption(u"ghost_offline"_q);
}

bool GhostReadAfterAction() {
	return GhostRead() && Bool(u"ayu_ghost_read_after"_q);
}

bool SaveDeleted() {
	return Bool(u"ayu_keep_deleted"_q);
}

int RecentStickersLimit(int serverLimit) {
	return Bool(u"unlimited_recent_stickers"_q)
		? std::max(serverLimit, 200)
		: serverLimit;
}

} // namespace Extera
