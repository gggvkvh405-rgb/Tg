/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/memory_trimmer.h"

#include "core/application.h"
#include "main/main_domain.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "data/data_session.h"
#include "dialogs/dialogs_inner_widget.h"

#include "extera/maw_glass.h"
#include "extera/maw_video_bg.h"
#include "extera/exd_cats_on_composer.h"
#include "extera/extera_plugins.h"
#include "extera/extera_views.h"
#include "extera/exd_plugin_guard.h"
#include "extera/extera_ai_chat.h"
#include "extera/extera_config.h"

#include "ui/style/style_core_icon.h"
#include "ui/emoji_config.h"
#include "ui/image/image_prepare.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QElapsedTimer>
#include <QtCore/QTimer>
#include <QtGlobal>

#include <algorithm>

#ifdef Q_OS_WIN
#include "platform/win/memory_trim_win.h"
#endif

namespace Core {
namespace {

QTimer &TrimmerTimer() {
	static QTimer timer;
	return timer;
}

bool &TimerConnected() {
	static bool connected = false;
	return connected;
}

bool &PendingAggressive() {
	static bool aggressive = false;
	return aggressive;
}

struct LimiterRuntime {
	QTimer timer;
	QElapsedTimer cooldown;
	rpl::lifetime lifetime;
	bool initialized = false;
	bool inGovernorTick = false;
	int trimCount = 0;
	double totalFreedMb = 0.;
	int lastZone = 0;
	double lastSampleMb = 0.;
};

LimiterRuntime &Limiter() {
	static LimiterRuntime rt;
	return rt;
}

[[nodiscard]] double SampleProcessRamMb() {
#ifdef Q_OS_WIN
	return Platform::CurrentWorkingSetMb();
#else
	return 0.0;
#endif
}

[[nodiscard]] int ClampedLimitMb() {
	const auto raw = Extera::Int(u"maw_ram_limit_mb"_q);
	return std::clamp(raw > 0 ? raw : 512, 200, 2048);
}

void EvaluateRamLimiter(bool ignoreCooldown) {
	if (!QCoreApplication::instance()) {
		return;
	}
	auto &rt = Limiter();
	if (rt.inGovernorTick) {
		return;
	}
	const auto enabled = Extera::Bool(u"maw_ram_limiter_enabled"_q);
	const auto hard = Extera::Bool(u"maw_ram_limiter_hard"_q);
	const auto limitMb = ClampedLimitMb();
	const auto currentMb = SampleProcessRamMb();
	rt.lastSampleMb = currentMb;

	if (!enabled || limitMb <= 0 || currentMb <= 0.0) {
		rt.lastZone = 0;
		return;
	}

	const auto ratio = currentMb / double(limitMb);
	const auto zone = (ratio >= 0.95)
		? 2
		: (ratio >= 0.80)
		? 1
		: 0;
	rt.lastZone = zone;

	if (zone == 0) {
		return;
	}

	const auto cooldownMs = (zone >= 2) ? qint64(10000) : qint64(20000);
	if (!ignoreCooldown && rt.cooldown.isValid() && rt.cooldown.elapsed() < cooldownMs) {
		return;
	}

	rt.inGovernorTick = true;
	const auto aggressive = (zone >= 2);
	RunMemoryTrimNow(aggressive);
#ifdef Q_OS_WIN
	if (aggressive) {
		if (hard && SampleProcessRamMb() >= double(limitMb) * 0.95) {
			Platform::HardTrimWorkingSet();
		} else {
			Platform::SoftTrimWorkingSetToLimit(limitMb);
		}
	}
#endif
	const auto afterMb = SampleProcessRamMb();
	rt.lastSampleMb = afterMb;
	if (afterMb < currentMb) {
		rt.totalFreedMb += (currentMb - afterMb);
	}
	++rt.trimCount;
	rt.cooldown.restart();
	rt.inGovernorTick = false;
}

} // namespace

void ScheduleMemoryTrim(bool aggressive, crl::time delayMs) {
	if (!QCoreApplication::instance()) {
		return;
	}
	PendingAggressive() = aggressive;
	auto &timer = TrimmerTimer();
	if (!TimerConnected()) {
		QObject::connect(&timer, &QTimer::timeout, [] {
			RunMemoryTrimNow(PendingAggressive());
		});
		TimerConnected() = true;
	}
	timer.setSingleShot(true);
	timer.start(int(delayMs));
}

void CancelScheduledMemoryTrim() {
	if (TimerConnected()) {
		TrimmerTimer().stop();
	}
}

void RunMemoryTrimNow(bool aggressive) {
	if (!QCoreApplication::instance()) {
		return;
	}
	CancelScheduledMemoryTrim();

	// M1 hooks: custom UI, wallpapers, network-bound helpers.
	Maw::Glass::TrimMemory(aggressive);
	Maw::VideoBg::TrimMemory(aggressive);
	Extera::Cats::TrimMemory();

	// M2 hooks: plugin host, views, guard model and AI/config caches.
	Extera::Plugins::TrimMemory(aggressive);
	Extera::Views::TrimMemory(aggressive);
	Exd::PluginGuard::InvalidateLoadedModel();
	Extera::TrimAiChatMemory(aggressive);
	Extera::Config::Instance().clearResolvedCache();

	// M3 hooks: bounded lib_ui/icon/emoji/mask caches.
	style::TrimIconCaches(aggressive);
	Ui::Emoji::TrimCache(aggressive);
	Images::TrimMaskCache();

	// M4 hooks: session, custom emoji, history and dialogs caches.
	Dialogs::InnerWidget::TrimAllOffscreenCaches(aggressive);
	if (Core::IsAppLaunched()) {
		for (const auto &[index, account] : Core::App().domain().accounts()) {
			if (const auto session = account->maybeSession()) {
				auto &data = session->data();
				data.trimExteraMemoryCaches(aggressive);
				data.trimMemoryCaches(aggressive);
			}
		}
	}

#ifdef Q_OS_WIN
	// Return freed heap pages to Windows after all caches are released.
	Platform::TrimProcessMemory(aggressive);
#endif
}

void SyncRamLimiterConfig() {
	if (!QCoreApplication::instance()) {
		return;
	}
	auto &rt = Limiter();
	const auto enabled = Extera::Bool(u"maw_ram_limiter_enabled"_q);
	const auto hard = Extera::Bool(u"maw_ram_limiter_hard"_q);
	const auto limitMb = ClampedLimitMb();

#ifdef Q_OS_WIN
	Platform::ApplyWorkingSetLimit(enabled ? limitMb : 0, enabled && hard);
#endif

	if (enabled) {
		const auto justEnabled = !rt.timer.isActive();
		if (justEnabled) {
			rt.timer.start(3000);
		}
		EvaluateRamLimiter(justEnabled);
	} else {
		rt.timer.stop();
		rt.lastZone = 0;
	}
}

void StartRamLimiter() {
	const auto app = QCoreApplication::instance();
	if (!app) {
		return;
	}
	auto &rt = Limiter();
	if (rt.initialized) {
		SyncRamLimiterConfig();
		return;
	}
	rt.initialized = true;
	rt.timer.setSingleShot(false);
	QObject::connect(&rt.timer, &QTimer::timeout, [] {
		EvaluateRamLimiter(false);
	});
	QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
		CancelScheduledMemoryTrim();
		auto &state = Limiter();
		state.timer.stop();
		state.lifetime.destroy();
#ifdef Q_OS_WIN
		Platform::ApplyWorkingSetLimit(0, false);
#endif
	});
	Extera::Config::Instance().changes(
	) | rpl::on_next([](const QString &key) {
		if (key == u"maw_ram_limiter_enabled"_q
			|| key == u"maw_ram_limit_mb"_q
			|| key == u"maw_ram_limiter_hard"_q) {
			SyncRamLimiterConfig();
		}
	}, rt.lifetime);

	SyncRamLimiterConfig();
}

RamLimiterStats GetRamLimiterStats() {
	auto &rt = Limiter();
	RamLimiterStats out;
	out.enabled = Extera::Bool(u"maw_ram_limiter_enabled"_q);
	out.hardMode = Extera::Bool(u"maw_ram_limiter_hard"_q);
	out.limitMb = ClampedLimitMb();
	out.currentMb = SampleProcessRamMb();
	out.trimCount = rt.trimCount;
	out.totalFreedMb = rt.totalFreedMb;
	if (!out.enabled || out.limitMb <= 0) {
		out.zone = 0;
	} else {
		const auto ratio = out.currentMb / double(out.limitMb);
		out.zone = (ratio >= 0.95) ? 2 : (ratio >= 0.80) ? 1 : 0;
	}
	return out;
}

} // namespace Core
