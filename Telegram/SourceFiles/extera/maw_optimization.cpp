#include "extera/maw_optimization.h"

#include "base/event_filter.h"
#include "core/memory_trimmer.h"
#include "extera/exd_cats_on_composer.h"
#include "extera/exd_md3.h"
#include "extera/extera_config.h"
#include "extera/maw_glass.h"
#include "extera/maw_motion.h"
#include "extera/maw_video_bg.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/style/style_core.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtGui/QFontMetrics>
#include <QtGui/QMouseEvent>
#include <QtNetwork/QNetworkAccessManager>
#include <QtWidgets/QApplication>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace Maw::Optimization {
namespace {

struct LoadFactor {
	QString id;
	QString title;
	QString detail;
	int weight = 0;       // current active load points (0 = off)
	int maxWeight = 10;   // potential weight when enabled
	bool active = false;
	Fn<void()> toggle;
};

void RepaintAllWindows() {
	for (const auto top : QApplication::topLevelWidgets()) {
		if (!top || !top->isVisible() || top->isMinimized()) {
			continue;
		}
		top->update();
		for (const auto child : top->findChildren<QWidget*>()) {
			if (child && child->isVisible() && !child->size().isEmpty()) {
				child->update();
			}
		}
	}
}

void SyncVisualSystems() {
	const auto md3On = Extera::Bool(u"md3"_q);
	const auto animOn = Extera::Bool(u"maw_anim_enabled"_q)
		&& (Maw::Glass::AnimIntensity() > 0);
	anim::SetExpressive(md3On && animOn);
	style::SetMd3Floating(md3On);
	style::SetMd3Grouped(md3On && Extera::Bool(u"md3_grouped"_q));
	Maw::Glass::SyncMd3Palette();
	Maw::Glass::InvalidateCache();
	Maw::VideoBg::Reload();
	if (AggressiveGcEnabled()) {
		Maw::Glass::TrimMemory(true);
		Maw::VideoBg::TrimMemory(true);
		Extera::Cats::TrimMemory();
	}
	RepaintAllWindows();
}

struct ProcessTelemetry {
	double cpuPercent = 0.;
	double ramMb = 0.;
	int activeDecoders = 0;
};

#ifdef Q_OS_WIN
class WinCpuSampler final {
public:
	ProcessTelemetry sample() {
		ProcessTelemetry out;
		out.activeDecoders = Maw::VideoBg::ActiveVideoSlotCount();

		const auto proc = GetCurrentProcess();
		out.ramMb = Core::GetRamLimiterStats().currentMb;

		FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
		FILETIME ftSysIdle{}, ftSysKernel{}, ftSysUser{};
		if (GetProcessTimes(proc, &ftCreate, &ftExit, &ftKernel, &ftUser)
			&& GetSystemTimes(&ftSysIdle, &ftSysKernel, &ftSysUser)) {
			const auto toU64 = [](const FILETIME &ft) -> uint64_t {
				return (uint64_t(ft.dwHighDateTime) << 32) | uint64_t(ft.dwLowDateTime);
			};
			const auto procNow = toU64(ftKernel) + toU64(ftUser);
			const auto sysNow = toU64(ftSysKernel) + toU64(ftSysUser);
			if (_hasPrev && sysNow > _prevSys) {
				const auto dProc = double(procNow - _prevProc);
				const auto dSys = double(sysNow - _prevSys);
				out.cpuPercent = std::clamp((dProc / dSys) * 100.0, 0.0, 100.0);
			}
			_prevProc = procNow;
			_prevSys = sysNow;
			_hasPrev = true;
		}
		return out;
	}

private:
	bool _hasPrev = false;
	uint64_t _prevProc = 0;
	uint64_t _prevSys = 0;
};
#else
class WinCpuSampler final {
public:
	ProcessTelemetry sample() {
		ProcessTelemetry out;
		out.activeDecoders = Maw::VideoBg::ActiveVideoSlotCount();
		return out;
	}
};
#endif

[[nodiscard]] std::vector<LoadFactor> CollectLoadFactors() {
	auto &cfg = Extera::Config::Instance();
	std::vector<LoadFactor> list;
	list.reserve(11);

	// 1. Live Video Wallpapers
	{
		const auto enabled = Maw::VideoBg::Enabled()
			|| (Maw::VideoBg::PerChatWallpaperCount() > 0);
		const auto lite = Extera::Bool(u"maw_opt_video_lite"_q);
		const auto fps = Maw::VideoBg::TargetFps();
		const auto blur = Maw::VideoBg::BlurStrength();
		int w = 0;
		if (enabled) {
			w = lite ? 12 : 24;
			if (fps > 30 && !lite) w += 5;
			if (blur > 0) w += 4;
		}
		const auto detail = !enabled
			? u"Выключено"_q
			: lite
			? u"Лёгкий режим (540p, до 20 FPS)"_q
			: (QString::number(fps) + u" FPS, декодер FFmpeg"_q
				+ (blur > 0 ? (u", размытие "_q + QString::number(blur) + u" px"_q) : QString()));
		list.push_back({
			u"video_bg"_q,
			u"Свои и живые видео-обои"_q,
			detail,
			w,
			33,
			enabled,
			[&cfg, enabled] {
				cfg.setBool(u"maw_video_bg_enabled"_q, !enabled);
				Maw::VideoBg::Reload();
				Maw::Glass::InvalidateCache();
				RepaintAllWindows();
			},
		});
	}

	// 2. Glassmorphism + Unified Background Blur
	{
		const auto glassOn = Maw::Glass::Enabled();
		const auto unified = Maw::Glass::UnifiedBackground();
		const auto liteGlass = Extera::Bool(u"maw_opt_lite_glass"_q);
		const auto blur = Maw::Glass::BlurStrength();
		int w = 0;
		if (glassOn) {
			w = liteGlass ? 5 : (unified ? 16 : 9);
			if (!liteGlass && blur >= 24) w += 4;
		}
		const auto detail = !glassOn
			? u"Выключено"_q
			: liteGlass
			? u"Облегчённое стекло (быстрый скролл)"_q
			: (unified
				? (u"Единый фон + размытие "_q + QString::number(blur) + u" px"_q)
				: u"Локальное стекло"_q);
		list.push_back({
			u"glass"_q,
			u"Стекло и размытие панелей"_q,
			detail,
			w,
			20,
			glassOn && !liteGlass,
			[&cfg, glassOn, liteGlass] {
				if (glassOn && !liteGlass) {
					cfg.setBool(u"maw_opt_lite_glass"_q, true);
				} else {
					cfg.setBool(u"maw_opt_lite_glass"_q, false);
					cfg.setBool(u"maw_glass"_q, true);
				}
				SyncVisualSystems();
			},
		});
	}

	// 3. Cats on Composer
	{
		const auto on = Extera::Bool(u"cats_enabled"_q);
		const auto count = std::clamp(Extera::Int(u"cats_count"_q), 1, 10);
		const auto w = on ? std::min(18, 9 + count) : 0;
		list.push_back({
			u"cats"_q,
			u"Коты на поле ввода"_q,
			on ? (u"Активно · "_q + QString::number(count) + u" шт. (30 FPS)"_q) : u"Выключено"_q,
			w,
			18,
			on,
			[&cfg, on] {
				cfg.setBool(u"cats_enabled"_q, !on);
				RepaintAllWindows();
			},
		});
	}

	// 4. Animated MD3E Wallpaper Shapes
	{
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto staticBg = Extera::Bool(u"maw_opt_static_md3e"_q);
		const auto animOn = Maw::Glass::AnimIntensity() > 0 && Extera::Md3::Expressive();
		const auto active = md3e && animOn && !staticBg;
		const auto w = active ? 13 : 0;
		list.push_back({
			u"md3e_shapes"_q,
			u"Анимация фигур фона MD3E"_q,
			active
				? u"Живые фигуры (20 FPS)"_q
				: (md3e ? u"Статичный фон (экономия CPU)"_q : u"Не используется в этом режиме"_q),
			w,
			13,
			active,
			[&cfg, staticBg] {
				cfg.setBool(u"maw_opt_static_md3e"_q, !staticBg);
				SyncVisualSystems();
			},
		});
	}

	// 5. Rotating Avatars
	{
		const auto on = Maw::Glass::AvatarRotate() && (Maw::Glass::AvatarShape() > 0);
		const auto w = on ? 16 : 0;
		list.push_back({
			u"avatar_rotate"_q,
			u"Вращение аватарок"_q,
			on ? u"Перерисовка масок аватарок (20 FPS)"_q : u"Выключено"_q,
			w,
			16,
			on,
			[&cfg, on] {
				cfg.setBool(u"maw_avatar_rotate"_q, !on);
				SyncVisualSystems();
			},
		});
	}

	// 6. UI Animations & FPS
	{
		const auto on = Extera::Bool(u"maw_anim_enabled"_q)
			&& (Maw::Glass::AnimIntensity() > 0);
		const auto fps = std::clamp(Extera::Int(u"maw_anim_fps"_q), 30, 240);
		const auto expressive = (Maw::Glass::AnimIntensity() >= 2);
		int w = 0;
		if (on) {
			w = expressive ? 7 : 4;
			if (fps > 60) w += 5;
			if (fps > 120) w += 4;
		}
		const auto detail = !on
			? u"Выключено"_q
			: ((expressive ? u"Expressive · "_q : u"Плавно · "_q)
				+ QString::number(fps) + u" FPS"_q);
		list.push_back({
			u"ui_anim"_q,
			u"Анимации интерфейса и FPS"_q,
			detail,
			w,
			16,
			on,
			[&cfg, on] {
				cfg.setBool(u"maw_anim_enabled"_q, !on);
				if (!on && Extera::Int(u"maw_anim_intensity"_q) <= 0) {
					cfg.setInt(u"maw_anim_intensity"_q, 1);
				}
				SyncVisualSystems();
			},
		});
	}

	// 7. Typing Animations & Smooth Caret
	{
		const auto on = Extera::Bool(u"maw_typing_anim"_q);
		const auto caret = on && Extera::Bool(u"maw_typing_smooth_caret"_q);
		const auto w = on ? (caret ? 7 : 4) : 0;
		list.push_back({
			u"typing_anim"_q,
			u"Эффекты ввода и плавный курсор"_q,
			!on ? u"Выключено"_q : (caret ? u"Частицы + плавный курсор"_q : u"Только при вводе"_q),
			w,
			7,
			on,
			[&cfg, on] {
				cfg.setBool(u"maw_typing_anim"_q, !on);
				RepaintAllWindows();
			},
		});
	}

	// 8. Hover & Message Entrance Animations
	{
		const auto hover = Extera::Bool(u"maw_anim_hover"_q);
		const auto msgs = Extera::Bool(u"maw_anim_messages"_q);
		const auto active = Extera::Bool(u"maw_anim_enabled"_q) && (hover || msgs);
		const auto w = active ? ((hover ? 4 : 0) + (msgs ? 4 : 0)) : 0;
		list.push_back({
			u"hover_msgs"_q,
			u"Наведение и появление сообщений"_q,
			!active
				? u"Выключено"_q
				: (hover && msgs
					? u"Наведение + появление сообщений"_q
					: (hover ? u"Только наведение"_q : u"Только появление сообщений"_q)),
			w,
			8,
			active,
			[&cfg, active] {
				cfg.setBool(u"maw_anim_hover"_q, !active);
				cfg.setBool(u"maw_anim_messages"_q, !active);
				SyncVisualSystems();
			},
		});
	}

	// 9. Python Plugins Engine
	{
		const auto on = Extera::Bool(u"plugins_enabled"_q);
		const auto w = on ? 6 : 0;
		list.push_back({
			u"plugins"_q,
			u"Движок Python-плагинов"_q,
			on ? u"Активен (потребляет RAM в фоне)"_q : u"Выключено"_q,
			w,
			6,
			on,
			[&cfg, on] {
				cfg.setBool(u"plugins_enabled"_q, !on);
			},
		});
	}

	// 10. UI Bass Sounds
	{
		const auto on = Extera::Bool(u"maw_bass_sounds"_q);
		const auto w = on ? 3 : 0;
		list.push_back({
			u"bass"_q,
			u"Звуки интерфейса (Bass)"_q,
			on ? u"Аудио-эффекты при кликах и скролле"_q : u"Выключено"_q,
			w,
			3,
			on,
			[&cfg, on] {
				cfg.setBool(u"maw_bass_sounds"_q, !on);
			},
		});
	}

	// Sort: active heavy loads first, then inactive
	std::stable_sort(list.begin(), list.end(), [](const LoadFactor &a, const LoadFactor &b) {
		if (a.weight != b.weight) {
			return a.weight > b.weight;
		}
		return a.maxWeight > b.maxWeight;
	});
	return list;
}

[[nodiscard]] QColor LevelColor(int score) {
	if (score < 25) return QColor(62, 186, 114);
	if (score < 55) return Maw::Glass::AccentColor();
	if (score < 80) return QColor(242, 166, 46);
	return QColor(232, 74, 82);
}

[[nodiscard]] int DetectCurrentProfile() {
	const auto animOn = Extera::Bool(u"maw_anim_enabled"_q);
	const auto glassOn = Extera::Bool(u"maw_glass"_q);
	const auto videoOn = Extera::Bool(u"maw_video_bg_enabled"_q);
	const auto typingOn = Extera::Bool(u"maw_typing_anim"_q);
	const auto staticMd3e = Extera::Bool(u"maw_opt_static_md3e"_q);
	const auto liteGlass = Extera::Bool(u"maw_opt_lite_glass"_q);
	const auto videoLite = Extera::Bool(u"maw_opt_video_lite"_q);
	const auto catsOn = Extera::Bool(u"cats_enabled"_q);
	const auto hoverOn = Extera::Bool(u"maw_anim_hover"_q);

	if (!animOn && !glassOn && !videoOn && !typingOn && !catsOn) {
		return 3; // Turbo
	}
	if (staticMd3e && liteGlass && videoLite && !catsOn && !hoverOn) {
		return 2; // Weak PC
	}
	if (glassOn && !liteGlass && !staticMd3e && !videoLite
		&& animOn && Extera::Int(u"maw_anim_intensity"_q) >= 2) {
		return 0; // Ultra
	}
	return 1; // Balance
}

} // namespace

int ComputeLoadScore() {
	const auto factors = CollectLoadFactors();
	int sum = 0;
	for (const auto &f : factors) {
		sum += f.weight;
	}
	return std::clamp(sum, 0, 100);
}

QString LoadLevelLabel(int score) {
	if (score < 25) return u"Низкая"_q;
	if (score < 55) return u"Умеренная"_q;
	if (score < 80) return u"Высокая"_q;
	return u"Тяжёлая"_q;
}

QString StatusSummary() {
	const auto score = ComputeLoadScore();
	return LoadLevelLabel(score) + u" · "_q + QString::number(score) + u"/100"_q;
}

bool AggressiveGcEnabled() {
	return Extera::Bool(u"maw_opt_aggressive_gc"_q);
}

void ApplyProfile(int profileIndex) {
	auto &cfg = Extera::Config::Instance();
	switch (profileIndex) {
	case 0: // Ультра
		cfg.setBool(u"maw_glass"_q, true);
		cfg.setBool(u"maw_base_md3"_q, false);
		cfg.setBool(u"md3"_q, true);
		cfg.setBool(u"md3_expressive"_q, true);
		cfg.setBool(u"maw_glass_unified_bg"_q, true);
		cfg.setInt(u"maw_glass_blur"_q, 24);
		cfg.setBool(u"maw_opt_static_md3e"_q, false);
		cfg.setBool(u"maw_opt_lite_glass"_q, false);
		cfg.setBool(u"maw_opt_video_lite"_q, false);
		cfg.setBool(u"maw_opt_pause_bg"_q, true);
		cfg.setBool(u"maw_opt_aggressive_gc"_q, false);
		cfg.setBool(u"maw_anim_enabled"_q, true);
		cfg.setInt(u"maw_anim_intensity"_q, 2);
		cfg.setInt(u"maw_anim_fps"_q, 60);
		cfg.setBool(u"maw_anim_hover"_q, true);
		cfg.setBool(u"maw_anim_messages"_q, true);
		cfg.setBool(u"maw_typing_anim"_q, true);
		cfg.setBool(u"maw_typing_smooth_caret"_q, true);
		cfg.setInt(u"maw_video_bg_fps"_q, 30);
		break;
	case 1: // Баланс
		cfg.setBool(u"maw_opt_static_md3e"_q, false);
		cfg.setBool(u"maw_opt_lite_glass"_q, false);
		cfg.setBool(u"maw_opt_video_lite"_q, false);
		cfg.setBool(u"maw_opt_pause_bg"_q, true);
		cfg.setBool(u"maw_opt_aggressive_gc"_q, false);
		cfg.setBool(u"maw_glass_unified_bg"_q, true);
		cfg.setInt(u"maw_glass_blur"_q, 16);
		cfg.setBool(u"maw_anim_enabled"_q, true);
		cfg.setInt(u"maw_anim_intensity"_q, 1);
		cfg.setInt(u"maw_anim_fps"_q, 60);
		cfg.setBool(u"maw_anim_hover"_q, true);
		cfg.setBool(u"maw_anim_messages"_q, true);
		cfg.setBool(u"maw_typing_anim"_q, true);
		cfg.setBool(u"maw_typing_smooth_caret"_q, false);
		cfg.setBool(u"maw_avatar_rotate"_q, false);
		cfg.setBool(u"cats_enabled"_q, false);
		cfg.setInt(u"maw_video_bg_fps"_q, 24);
		break;
	case 2: // Слабый ПК
		cfg.setBool(u"maw_opt_static_md3e"_q, true);
		cfg.setBool(u"maw_opt_lite_glass"_q, true);
		cfg.setBool(u"maw_opt_video_lite"_q, true);
		cfg.setBool(u"maw_opt_pause_bg"_q, true);
		cfg.setBool(u"maw_opt_aggressive_gc"_q, true);
		cfg.setInt(u"maw_glass_blur"_q, 8);
		cfg.setBool(u"maw_anim_enabled"_q, true);
		cfg.setInt(u"maw_anim_intensity"_q, 1);
		cfg.setInt(u"maw_anim_fps"_q, 30);
		cfg.setBool(u"maw_anim_hover"_q, false);
		cfg.setBool(u"maw_anim_messages"_q, false);
		cfg.setBool(u"maw_typing_anim"_q, true);
		cfg.setBool(u"maw_typing_smooth_caret"_q, false);
		cfg.setBool(u"maw_avatar_rotate"_q, false);
		cfg.setBool(u"cats_enabled"_q, false);
		cfg.setBool(u"maw_bass_sounds"_q, false);
		cfg.setInt(u"maw_video_bg_fps"_q, 20);
		break;
	case 3: // Турбо
	default:
		cfg.setBool(u"maw_glass"_q, false);
		cfg.setBool(u"maw_glass_unified_bg"_q, false);
		cfg.setBool(u"maw_opt_static_md3e"_q, true);
		cfg.setBool(u"maw_opt_lite_glass"_q, true);
		cfg.setBool(u"maw_opt_video_lite"_q, true);
		cfg.setBool(u"maw_opt_pause_bg"_q, true);
		cfg.setBool(u"maw_opt_aggressive_gc"_q, true);
		cfg.setBool(u"maw_video_bg_enabled"_q, false);
		cfg.setBool(u"maw_anim_enabled"_q, false);
		cfg.setInt(u"maw_anim_intensity"_q, 0);
		cfg.setInt(u"maw_anim_fps"_q, 30);
		cfg.setBool(u"maw_anim_hover"_q, false);
		cfg.setBool(u"maw_anim_messages"_q, false);
		cfg.setBool(u"maw_anim_splash"_q, false);
		cfg.setBool(u"maw_typing_anim"_q, false);
		cfg.setBool(u"maw_typing_smooth_caret"_q, false);
		cfg.setBool(u"maw_avatar_rotate"_q, false);
		cfg.setBool(u"cats_enabled"_q, false);
		cfg.setBool(u"maw_bass_sounds"_q, false);
		cfg.setBool(u"plugins_enabled"_q, false);
		break;
	}
	SyncVisualSystems();
}

void ClearAllCaches(Window::SessionController *controller) {
	Maw::Glass::TrimMemory(true);
	Maw::VideoBg::TrimMemory(true);
	Extera::Cats::TrimMemory();
	if (controller) {
		controller->showToast(u"Кэши стекла, обоев и декодеров очищены"_q);
	}
}

void BuildSectionContent(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> content) {
	// ========================================================================
	// 1. Live Load & Telemetry Dashboard Card
	// ========================================================================
	const auto dashboard = content->add(
		object_ptr<Ui::RpWidget>(content),
		QMargins(14, 10, 14, 6));
	dashboard->resize(dashboard->width(), 144);

	struct DashState {
		WinCpuSampler sampler;
		ProcessTelemetry telemetry;
		int score = 0;
		QTimer *timer = nullptr;
	};
	const auto dash = dashboard->lifetime().make_state<DashState>();
	dash->score = ComputeLoadScore();
	dash->telemetry = dash->sampler.sample();

	dash->timer = new QTimer(dashboard);
	dash->timer->setInterval(1200);
	dash->timer->setTimerType(Qt::CoarseTimer);
	QObject::connect(dash->timer, &QTimer::timeout, dashboard, [=] {
		if (!dashboard->isVisible()) {
			return;
		}
		dash->telemetry = dash->sampler.sample();
		dash->score = ComputeLoadScore();
		dashboard->update();
	});
	dash->timer->start();

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &) {
		dash->score = ComputeLoadScore();
		dashboard->update();
	}, dashboard->lifetime());

	dashboard->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(dashboard);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(dashboard->rect());
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);
		const auto levelCol = LevelColor(dash->score);

		p.setPen(Qt::NoPen);
		p.setBrush(md3e ? pal.surfaceContainerHigh : st::windowBgOver->c);
		p.drawRoundedRect(r, 16., 16.);

		// Header row: "Степень нагрузки" + Colored level pill
		QFont tf = st::semiboldFont;
		tf.setPixelSize(14);
		p.setFont(tf);
		p.setPen(st::windowFg->c);
		p.drawText(
			QRectF(16., 12., r.width() - 130., 22.),
			Qt::AlignVCenter | Qt::AlignLeft,
			u"Степень нагрузки"_q);

		const auto levelText = LoadLevelLabel(dash->score)
			+ u" · "_q + QString::number(dash->score) + u"%"_q;
		QFont pf = st::semiboldFont;
		pf.setPixelSize(11);
		const auto pillW = std::min(150., double(QFontMetrics(pf).horizontalAdvance(levelText) + 18));
		const auto pillR = QRectF(r.right() - pillW - 14., 12., pillW, 22.);
		auto pillBg = levelCol;
		pillBg.setAlpha(dark ? 52 : 34);
		p.setBrush(pillBg);
		p.drawRoundedRect(pillR, 11., 11.);
		p.setFont(pf);
		p.setPen(levelCol);
		p.drawText(pillR, Qt::AlignCenter, levelText);

		// Horizontal load bar
		const auto barR = QRectF(16., 44., r.width() - 32., 10.);
		p.setBrush(QColor(st::windowFg->c.red(), st::windowFg->c.green(), st::windowFg->c.blue(), dark ? 26 : 18));
		p.drawRoundedRect(barR, 5., 5.);

		const auto fillW = std::max(10., barR.width() * std::clamp(dash->score / 100.0, 0.03, 1.0));
		QLinearGradient grad(barR.left(), barR.top(), barR.left() + fillW, barR.top());
		grad.setColorAt(0., Maw::Glass::BlendColors(levelCol, accent, 0.25));
		grad.setColorAt(1., levelCol);
		p.setBrush(grad);
		p.drawRoundedRect(QRectF(barR.left(), barR.top(), fillW, barR.height()), 5., 5.);

		// 3 Metric boxes: CPU %, RAM MB, Video Decoders
		const auto gap = 8.;
		const auto boxW = (r.width() - 32. - gap * 2.) / 3.;
		const auto boxY = 66.;
		const auto boxH = 64.;
		const auto metrics = std::array<std::pair<QString, QString>, 3>{{
			{
				u"CPU процесса"_q,
				QString::number(dash->telemetry.cpuPercent, 'f', 1) + u"%"_q,
			},
			{
				u"Память (RAM)"_q,
				QString::number(int(std::round(dash->telemetry.ramMb))) + u" МБ"_q,
			},
			{
				u"Видео-потоки"_q,
				QString::number(dash->telemetry.activeDecoders) + u" акт."_q,
			},
		}};

		for (auto i = 0; i < 3; ++i) {
			const auto mr = QRectF(16. + i * (boxW + gap), boxY, boxW, boxH);
			p.setBrush(md3e
				? pal.surfaceContainerLow
				: QColor(st::windowBg->c.red(), st::windowBg->c.green(), st::windowBg->c.blue(), dark ? 140 : 180));
			p.drawRoundedRect(mr, 12., 12.);

			QFont vf = st::semiboldFont;
			vf.setPixelSize(16);
			p.setFont(vf);
			p.setPen(st::windowFg->c);
			p.drawText(
				QRectF(mr.x() + 6., mr.y() + 10., mr.width() - 12., 24.),
				Qt::AlignCenter,
				metrics[i].second);

			QFont lf = st::normalFont;
			lf.setPixelSize(11);
			p.setFont(lf);
			p.setPen(st::windowSubTextFg->c);
			p.drawText(
				QRectF(mr.x() + 4., mr.y() + 36., mr.width() - 8., 18.),
				Qt::AlignCenter,
				QFontMetrics(lf).elidedText(metrics[i].first, Qt::ElideRight, std::max(10, int(mr.width() - 8.))));
		}
	}, dashboard->lifetime());

	// ========================================================================
	// 2. 4-Way Performance Profile Switcher
	// ========================================================================
	Ui::AddSubsectionTitle(content, rpl::single(u"Профиль производительности"_q));
	const auto profStrip = content->add(
		object_ptr<Ui::RpWidget>(content),
		QMargins(14, 2, 14, 6));
	profStrip->resize(profStrip->width(), 42);
	profStrip->setCursor(style::cur_pointer);

	struct ProfState {
		Ui::Animations::Simple slideAnim;
		float64 pos = 1.;
		int lastIdx = 1;
	};
	const auto pState = profStrip->lifetime().make_state<ProfState>();
	pState->lastIdx = DetectCurrentProfile();
	pState->pos = float64(pState->lastIdx);

	profStrip->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(profStrip);
		auto hq = PainterHighQualityEnabler(p);
		const auto idx = DetectCurrentProfile();
		if (pState->lastIdx != idx) {
			const auto from = pState->slideAnim.value(pState->pos);
			pState->lastIdx = idx;
			pState->pos = float64(idx);
			pState->slideAnim.start(
				[=] { profStrip->update(); },
				from,
				float64(idx),
				Maw::Motion::Duration(260),
				Maw::Motion::SpatialDefault());
		}
		const auto animPos = pState->slideAnim.value(pState->pos);
		const auto accent = Maw::Glass::AccentColor();
		const auto cellW = qreal(profStrip->width()) / 4.;
		const auto labels = std::array<QString, 4>{
			u"Ультра"_q,
			u"Баланс"_q,
			u"Слабый ПК"_q,
			u"Турбо"_q,
		};
		for (auto i = 0; i < 4; ++i) {
			const auto cell = QRectF(i * cellW + 2., 2., cellW - 4., profStrip->height() - 4.);
			Maw::Glass::PaintGlassPill(p, cell, 12., accent, 0.28, false, true);
		}
		const auto activeR = QRectF(animPos * cellW + 2., 2., cellW - 4., profStrip->height() - 4.);
		Maw::Glass::PaintGlassPill(p, activeR, 12., accent, 1., true, true);
		for (auto i = 0; i < 4; ++i) {
			const auto cell = QRectF(i * cellW + 2., 2., cellW - 4., profStrip->height() - 4.);
			const auto dist = std::clamp(1. - std::abs(animPos - float64(i)), 0., 1.);
			p.setPen(Maw::Motion::LerpColor(st::windowSubTextFg->c, st::windowFg->c, dist));
			QFont f = st::normalFont;
			f.setPixelSize(12);
			f.setBold(dist > 0.5);
			p.setFont(f);
			p.drawText(
				cell,
				Qt::AlignCenter,
				QFontMetrics(f).elidedText(labels[i], Qt::ElideRight, std::max(10, int(cell.width() - 6.))));
		}
	}, profStrip->lifetime());

	base::install_event_filter(profStrip, [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto idx = std::clamp(
				int(me->pos().x() * 4 / std::max(1, profStrip->width())),
				0,
				3);
			ApplyProfile(idx);
			profStrip->update();
			if (controller) {
				const auto names = std::array<QString, 4>{
					u"Профиль: Ультра"_q,
					u"Профиль: Баланс"_q,
					u"Профиль: Слабый ПК (экономия CPU/GPU)"_q,
					u"Профиль: Турбо (минимум нагрузки)"_q,
				};
				controller->showToast(names[idx]);
			}
			return base::EventFilterResult::Cancel;
		}
		return base::EventFilterResult::Continue;
	});

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &) {
		profStrip->update();
	}, profStrip->lifetime());

	// ========================================================================
	// 2.5. Opera GX-Style Smart RAM Limiter
	// ========================================================================
	Ui::AddDivider(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Ограничитель ОЗУ (RAM Limiter)"_q));

	const auto ramCard = content->add(
		object_ptr<Ui::RpWidget>(content),
		QMargins(14, 2, 14, 6));
	ramCard->resize(ramCard->width(), 108);

	struct RamCardState {
		Core::RamLimiterStats stats;
	};
	const auto rState = ramCard->lifetime().make_state<RamCardState>();
	rState->stats = Core::GetRamLimiterStats();

	QObject::connect(dash->timer, &QTimer::timeout, ramCard, [=] {
		if (!ramCard->isVisible()) {
			return;
		}
		rState->stats = Core::GetRamLimiterStats();
		ramCard->update();
	});

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &key) {
		if (key.startsWith(u"maw_ram_"_q)) {
			rState->stats = Core::GetRamLimiterStats();
			ramCard->update();
		}
	}, ramCard->lifetime());

	ramCard->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(ramCard);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(ramCard->rect());
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);
		const auto &st = rState->stats;

		p.setPen(Qt::NoPen);
		p.setBrush(md3e ? pal.surfaceContainerHigh : st::windowBgOver->c);
		p.drawRoundedRect(r, 16., 16.);

		const auto curMb = int(std::round(st.currentMb));
		const auto limMb = std::max(200, st.limitMb);
		const auto ratio = std::clamp(st.currentMb / double(limMb), 0.0, 1.5);

		QColor statusCol;
		QString statusText;
		if (!st.enabled) {
			statusCol = st::windowSubTextFg->c;
			statusText = u"Выключен"_q;
		} else if (st.zone >= 2) {
			statusCol = QColor(232, 74, 82);
			statusText = st.hardMode ? u"Потолок · Hard"_q : u"Активное сжатие"_q;
		} else if (st.zone == 1) {
			statusCol = QColor(242, 166, 46);
			statusText = u"Мягкая очистка"_q;
		} else {
			statusCol = QColor(62, 186, 114);
			statusText = st.hardMode ? u"Норма · Hard"_q : u"Норма"_q;
		}

		// Top row: RAM usage vs limit + status pill
		QFont tf = st::semiboldFont;
		tf.setPixelSize(14);
		p.setFont(tf);
		p.setPen(st::windowFg->c);
		const auto usageText = st.enabled
			? (QString::number(curMb) + u" МБ / "_q + QString::number(limMb) + u" МБ"_q)
			: (QString::number(curMb) + u" МБ · без лимита"_q);
		p.drawText(
			QRectF(16., 12., r.width() - 150., 22.),
			Qt::AlignVCenter | Qt::AlignLeft,
			usageText);

		QFont pf = st::semiboldFont;
		pf.setPixelSize(11);
		const auto pillW = std::min(148., double(QFontMetrics(pf).horizontalAdvance(statusText) + 18));
		const auto pillR = QRectF(r.right() - pillW - 14., 12., pillW, 22.);
		auto pillBg = statusCol;
		pillBg.setAlpha(st.enabled ? (dark ? 52 : 34) : (dark ? 28 : 18));
		p.setBrush(pillBg);
		p.drawRoundedRect(pillR, 11., 11.);
		p.setFont(pf);
		p.setPen(statusCol);
		p.drawText(pillR, Qt::AlignCenter, statusText);

		// Progress bar with 80% smart-trim marker
		const auto barR = QRectF(16., 46., r.width() - 32., 10.);
		p.setBrush(QColor(st::windowFg->c.red(), st::windowFg->c.green(), st::windowFg->c.blue(), dark ? 26 : 18));
		p.drawRoundedRect(barR, 5., 5.);

		const auto fillFrac = st.enabled
			? std::clamp(ratio, 0.03, 1.0)
			: std::clamp(st.currentMb / 1536.0, 0.03, 1.0);
		const auto fillW = std::max(10., barR.width() * fillFrac);
		const auto barCol = st.enabled ? statusCol : accent;
		QLinearGradient grad(barR.left(), barR.top(), barR.left() + fillW, barR.top());
		grad.setColorAt(0., Maw::Glass::BlendColors(barCol, accent, 0.25));
		grad.setColorAt(1., barCol);
		p.setBrush(grad);
		p.drawRoundedRect(QRectF(barR.left(), barR.top(), fillW, barR.height()), 5., 5.);

		if (st.enabled) {
			const auto tickX = barR.left() + barR.width() * 0.80;
			p.setPen(QPen(QColor(255, 255, 255, dark ? 110 : 160), 1.5));
			p.drawLine(QPointF(tickX, barR.top() + 1.), QPointF(tickX, barR.bottom() - 1.));
			p.setPen(Qt::NoPen);
		}

		// Bottom row: mode & session stats
		QFont sf = st::normalFont;
		sf.setPixelSize(11);
		p.setFont(sf);
		p.setPen(st::windowSubTextFg->c);
		const auto modeLabel = !st.enabled
			? u"Включите, чтобы удерживать память в заданном лимите"_q
			: st.hardMode
			? u"Режим: Жёсткий (кэш + потолок Windows)"_q
			: u"Режим: Мягкий (очистка кэшей при 80% / 95%)"_q;
		const auto rightStat = (st.trimCount > 0)
			? (u"Очисток: "_q + QString::number(st.trimCount)
				+ u" · −"_q + QString::number(int(std::round(st.totalFreedMb))) + u" МБ"_q)
			: QString();
		const auto rightW = rightStat.isEmpty() ? 0. : double(QFontMetrics(sf).horizontalAdvance(rightStat) + 12);
		p.drawText(
			QRectF(16., 68., std::max(40., r.width() - 32. - rightW), 26.),
			Qt::AlignVCenter | Qt::AlignLeft,
			QFontMetrics(sf).elidedText(modeLabel, Qt::ElideRight, std::max(40, int(r.width() - 32. - rightW))));
		if (!rightStat.isEmpty()) {
			p.drawText(
				QRectF(r.right() - rightW - 14., 68., rightW, 26.),
				Qt::AlignVCenter | Qt::AlignRight,
				rightStat);
		}
	}, ramCard->lifetime());

	// Enable toggle
	{
		const auto enableBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			rpl::single(u"Включить ограничитель ОЗУ"_q),
			st::settingsButtonNoIcon));
		enableBtn->toggleOn(Extera::Config::Instance().boolChanges(u"maw_ram_limiter_enabled"_q));
		enableBtn->toggledChanges() | rpl::on_next([=](bool value) {
			if (Extera::Bool(u"maw_ram_limiter_enabled"_q) == value) {
				return;
			}
			Extera::Config::Instance().setBool(u"maw_ram_limiter_enabled"_q, value);
			Core::SyncRamLimiterConfig();
		}, enableBtn->lifetime());
	}

	// Quick preset chips: 256, 384, 512, 768, 1024, 1536 MB
	constexpr auto kRamPresets = std::array<int, 6>{ 256, 384, 512, 768, 1024, 1536 };
	const auto ramPresetsWidget = content->add(
		object_ptr<Ui::RpWidget>(content),
		QMargins(14, 4, 14, 4));
	ramPresetsWidget->resize(ramPresetsWidget->width(), 34);
	ramPresetsWidget->setCursor(style::cur_pointer);

	ramPresetsWidget->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(ramPresetsWidget);
		auto hq = PainterHighQualityEnabler(p);
		const auto accent = Maw::Glass::AccentColor();
		const auto cur = std::clamp(Extera::Int(u"maw_ram_limit_mb"_q), 200, 2048);
		const auto n = int(kRamPresets.size());
		const auto cellW = qreal(ramPresetsWidget->width()) / n;
		for (auto i = 0; i < n; ++i) {
			const auto active = (std::abs(cur - kRamPresets[i]) <= 8);
			const auto cell = QRectF(i * cellW + 2., 2., cellW - 4., ramPresetsWidget->height() - 4.);
			Maw::Glass::PaintGlassPill(p, cell, 10., accent, active ? 1.0 : 0.25, active, true);
			QFont f = st::normalFont;
			f.setPixelSize(11);
			f.setBold(active);
			p.setFont(f);
			p.setPen(active ? st::windowFg->c : st::windowSubTextFg->c);
			const auto label = (kRamPresets[i] >= 1024)
				? (QString::number(kRamPresets[i] / 1024.0, 'g', 2) + u" ГБ"_q)
				: (QString::number(kRamPresets[i]) + u" МБ"_q);
			p.drawText(cell, Qt::AlignCenter, label);
		}
	}, ramPresetsWidget->lifetime());

	base::install_event_filter(ramPresetsWidget, [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto n = int(kRamPresets.size());
			const auto idx = std::clamp(
				int(me->pos().x() * n / std::max(1, ramPresetsWidget->width())),
				0,
				n - 1);
			Extera::Config::Instance().setInt(u"maw_ram_limit_mb"_q, kRamPresets[idx]);
			if (!Extera::Bool(u"maw_ram_limiter_enabled"_q)) {
				Extera::Config::Instance().setBool(u"maw_ram_limiter_enabled"_q, true);
			}
			Core::SyncRamLimiterConfig();
			ramPresetsWidget->update();
			return base::EventFilterResult::Cancel;
		}
		return base::EventFilterResult::Continue;
	});

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &key) {
		if (key == u"maw_ram_limit_mb"_q || key == u"maw_ram_limiter_enabled"_q) {
			ramPresetsWidget->update();
		}
	}, ramPresetsWidget->lifetime());

	// Continuous RAM limit slider (200 - 2048 MB, step 16 MB)
	{
		constexpr auto kMinRam = 200;
		constexpr auto kMaxRam = 2048;
		const auto initVal = std::clamp(
			Extera::Int(u"maw_ram_limit_mb"_q) > 0 ? Extera::Int(u"maw_ram_limit_mb"_q) : 512,
			kMinRam,
			kMaxRam);
		const auto previewVal = content->lifetime().make_state<rpl::variable<int>>(initVal);
		Ui::AddSubsectionTitle(
			content,
			previewVal->value()
			| rpl::map([](int v) {
				const auto clamped = std::clamp(v > 0 ? v : 512, kMinRam, kMaxRam);
				return u"Лимит памяти: "_q + QString::number(clamped) + u" МБ"_q;
			}));
		const auto slider = content->add(
			object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
			st::settingsBigScalePadding);
		slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
		slider->setValue(float64(initVal - kMinRam) / (kMaxRam - kMinRam));

		Extera::Config::Instance().intChanges(u"maw_ram_limit_mb"_q)
		| rpl::on_next([=](int v) {
			const auto clamped = std::clamp(v > 0 ? v : 512, kMinRam, kMaxRam);
			*previewVal = clamped;
			slider->setValue(float64(clamped - kMinRam) / (kMaxRam - kMinRam));
		}, slider->lifetime());

		const auto snapRam = [](float64 progress) {
			const auto raw = kMinRam + int(std::round(progress * (kMaxRam - kMinRam)));
			return std::clamp(((raw + 8) / 16) * 16, kMinRam, kMaxRam);
		};
		slider->setChangeProgressCallback([=](float64 p) {
			*previewVal = snapRam(p);
		});
		slider->setChangeFinishedCallback([=](float64 p) {
			const auto snapped = snapRam(p);
			*previewVal = snapped;
			if (Extera::Int(u"maw_ram_limit_mb"_q) != snapped) {
				Extera::Config::Instance().setInt(u"maw_ram_limit_mb"_q, snapped);
			} else {
				Core::SyncRamLimiterConfig();
			}
		});
	}

	// Hard limit toggle
	{
		const auto hardBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			rpl::single(u"Жёсткий лимит (Hard Limit)"_q),
			st::settingsButtonNoIcon));
		hardBtn->toggleOn(Extera::Config::Instance().boolChanges(u"maw_ram_limiter_hard"_q));
		hardBtn->toggledChanges() | rpl::on_next([=](bool value) {
			if (Extera::Bool(u"maw_ram_limiter_hard"_q) == value) {
				return;
			}
			Extera::Config::Instance().setBool(u"maw_ram_limiter_hard"_q, value);
			Core::SyncRamLimiterConfig();
		}, hardBtn->lifetime());
	}

	Ui::AddDividerText(
		content,
		rpl::single(
			u"Мягкий режим автоматически чистит оффскрин-кэши при 80% лимита и агрессивно сжимает память при 95%. Жёсткий режим дополнительно выставляет потолок физической RAM в Windows (без крашей, лишние страницы уходят в файл подкачки)."_q));

	// ========================================================================
	// 3. Live Ranked "Что нагружает больше всего" Analyzer
	// ========================================================================
	Ui::AddSubsectionTitle(
		content,
		rpl::single(u"Что сейчас нагружает больше всего (нажмите, чтобы вкл/выкл)"_q));

	const auto analyzer = content->add(
		object_ptr<Ui::RpWidget>(content),
		QMargins(14, 2, 14, 8));
	analyzer->setCursor(style::cur_pointer);
	analyzer->setMouseTracking(true);

	struct AnalyzerState {
		std::vector<LoadFactor> factors;
		int hovered = -1;
	};
	const auto aState = analyzer->lifetime().make_state<AnalyzerState>();
	constexpr auto kRowH = 50;
	constexpr auto kRowGap = 5;

	const auto refreshAnalyzer = [=] {
		aState->factors = CollectLoadFactors();
		const auto n = int(aState->factors.size());
		const auto h = n * kRowH + std::max(0, n - 1) * kRowGap + 4;
		if (analyzer->height() != h) {
			analyzer->resize(analyzer->width(), h);
		}
		analyzer->update();
	};
	refreshAnalyzer();

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &) {
		refreshAnalyzer();
	}, analyzer->lifetime());

	const auto rowRectAt = [=](int idx) -> QRectF {
		return QRectF(0., 2. + idx * (kRowH + kRowGap), analyzer->width(), kRowH);
	};

	analyzer->paintRequest() | rpl::on_next([=](QRect clip) {
		QPainter p(analyzer);
		auto hq = PainterHighQualityEnabler(p);
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);

		for (auto i = 0; i < int(aState->factors.size()); ++i) {
			const auto r = rowRectAt(i);
			if (!r.toAlignedRect().intersects(clip)) {
				continue;
			}
			const auto &f = aState->factors[i];
			const auto hover = (aState->hovered == i);

			auto bg = md3e
				? (hover ? pal.surfaceContainerHighest : pal.surfaceContainerHigh)
				: Maw::Glass::BlendColors(st::windowBgOver->c, accent, hover ? 0.12 : 0.02);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawRoundedRect(r, 12., 12.);

			// Impact badge
			QString badgeText;
			QColor badgeColor;
			if (f.weight <= 0) {
				badgeText = u"Выкл"_q;
				badgeColor = st::windowSubTextFg->c;
			} else if (f.weight >= 14) {
				badgeText = u"Высокая · "_q + QString::number(f.weight);
				badgeColor = QColor(232, 74, 82);
			} else if (f.weight >= 7) {
				badgeText = u"Средняя · "_q + QString::number(f.weight);
				badgeColor = QColor(242, 166, 46);
			} else {
				badgeText = u"Низкая · "_q + QString::number(f.weight);
				badgeColor = QColor(62, 186, 114);
			}

			QFont bf = st::semiboldFont;
			bf.setPixelSize(11);
			const auto bw = std::max(54, QFontMetrics(bf).horizontalAdvance(badgeText) + 16);
			const auto br = QRectF(r.right() - bw - 10., r.center().y() - 11., bw, 22.);
			auto bBg = badgeColor;
			bBg.setAlpha(f.weight > 0 ? (dark ? 48 : 30) : (dark ? 28 : 18));
			p.setBrush(bBg);
			p.drawRoundedRect(br, 11., 11.);
			p.setFont(bf);
			p.setPen(badgeColor);
			p.drawText(br, Qt::AlignCenter, badgeText);

			// Left indicator dot
			p.setBrush(f.weight > 0 ? badgeColor : QColor(st::windowSubTextFg->c.red(), st::windowSubTextFg->c.green(), st::windowSubTextFg->c.blue(), 80));
			p.drawEllipse(QPointF(r.left() + 14., r.center().y()), 4.2, 4.2);

			// Title + detail
			const auto textX = r.left() + 26.;
			const auto textW = std::max(40., br.left() - textX - 10.);
			QFont tf = st::semiboldFont;
			tf.setPixelSize(13);
			p.setFont(tf);
			p.setPen(f.weight > 0 ? st::windowFg->c : st::windowSubTextFg->c);
			p.drawText(
				QRectF(textX, r.top() + 7., textW, 18.),
				Qt::AlignVCenter | Qt::AlignLeft,
				QFontMetrics(tf).elidedText(f.title, Qt::ElideRight, int(textW)));

			QFont sf = st::normalFont;
			sf.setPixelSize(11);
			p.setFont(sf);
			p.setPen(st::windowSubTextFg->c);
			p.drawText(
				QRectF(textX, r.top() + 26., textW, 16.),
				Qt::AlignVCenter | Qt::AlignLeft,
				QFontMetrics(sf).elidedText(f.detail, Qt::ElideRight, int(textW)));
		}
	}, analyzer->lifetime());

	base::install_event_filter(analyzer, [=](not_null<QEvent*> e) {
		const auto hit = [&](QPointF pos) -> int {
			for (auto i = 0; i < int(aState->factors.size()); ++i) {
				if (rowRectAt(i).contains(pos)) {
					return i;
				}
			}
			return -1;
		};
		if (e->type() == QEvent::MouseMove) {
			const auto idx = hit(static_cast<QMouseEvent*>(e.get())->position());
			if (idx != aState->hovered) {
				aState->hovered = idx;
				analyzer->update();
			}
		} else if (e->type() == QEvent::Leave) {
			if (aState->hovered != -1) {
				aState->hovered = -1;
				analyzer->update();
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto idx = hit(me->position());
			if (me->button() == Qt::LeftButton && idx >= 0 && idx < int(aState->factors.size())) {
				if (aState->factors[idx].toggle) {
					aState->factors[idx].toggle();
				}
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	});

	// ========================================================================
	// 4. Fine-Grained Controls & Sliders
	// ========================================================================
	const auto addToggle = [&](const QString &title, const QString &key, bool needsSync = true) {
		const auto btn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			rpl::single(title),
			st::settingsButtonNoIcon));
		btn->toggleOn(Extera::Config::Instance().boolChanges(key));
		btn->toggledChanges() | rpl::on_next([=](bool value) {
			if (Extera::Bool(key) == value) {
				return;
			}
			Extera::Config::Instance().setBool(key, value);
			if (needsSync) {
				SyncVisualSystems();
			} else {
				RepaintAllWindows();
			}
		}, btn->lifetime());
	};

	const auto addSlider = [&](
			const QString &title,
			const QString &key,
			int minVal,
			int maxVal,
			const QString &suffix,
			bool invalidateGlass) {
		const auto cur = std::clamp(Extera::Int(key), minVal, maxVal);
		const auto previewVal = content->lifetime().make_state<rpl::variable<int>>(cur);
		Ui::AddSubsectionTitle(
			content,
			previewVal->value()
			| rpl::map([=](int v) {
				return title + u": "_q
					+ QString::number(std::clamp(v, minVal, maxVal))
					+ suffix;
			}));
		const auto slider = content->add(
			object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
			st::settingsBigScalePadding);
		slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
		slider->setValue(float64(cur - minVal) / std::max(1, maxVal - minVal));

		Extera::Config::Instance().intChanges(key)
		| rpl::on_next([=](int v) {
			const auto clamped = std::clamp(v, minVal, maxVal);
			*previewVal = clamped;
			slider->setValue(float64(clamped - minVal) / std::max(1, maxVal - minVal));
		}, slider->lifetime());

		slider->setChangeProgressCallback([=](float64 p) {
			const auto val = minVal + int(std::round(p * (maxVal - minVal)));
			*previewVal = std::clamp(val, minVal, maxVal);
		});
		slider->setChangeFinishedCallback([=](float64 p) {
			const auto val = std::clamp(
				minVal + int(std::round(p * (maxVal - minVal))),
				minVal,
				maxVal);
			*previewVal = val;
			Extera::Config::Instance().setInt(key, val);
			if (invalidateGlass) {
				Maw::Glass::InvalidateCache();
			}
			Maw::Glass::SyncMd3Palette();
			RepaintAllWindows();
		});
	};

	Ui::AddDivider(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Графика и рендеринг"_q));
	addToggle(u"Статичный фон MD3E (без анимации фигур)"_q, u"maw_opt_static_md3e"_q, true);
	addToggle(u"Облегчённое стекло (быстрый скролл чатов)"_q, u"maw_opt_lite_glass"_q, true);
	addToggle(u"Лёгкий режим видео-обоев (540p, 1 поток, 20 FPS)"_q, u"maw_opt_video_lite"_q, true);
	addToggle(u"Стекло (Glass + MD3E)"_q, u"maw_glass"_q, true);
	addToggle(u"Единый размытый фон на всё окно"_q, u"maw_glass_unified_bg"_q, true);
	addSlider(u"Сила размытия стекла"_q, u"maw_glass_blur"_q, 0, 48, u" px"_q, true);

	Ui::AddDivider(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Анимации и эффекты"_q));
	addToggle(u"Анимации интерфейса MawGram"_q, u"maw_anim_enabled"_q, true);
	addToggle(u"Анимации при наведении"_q, u"maw_anim_hover"_q, true);
	addToggle(u"Анимация появления сообщений"_q, u"maw_anim_messages"_q, true);
	addToggle(u"Коты на поле ввода"_q, u"cats_enabled"_q, false);
	addToggle(u"Анимации ввода текста"_q, u"maw_typing_anim"_q, false);
	addToggle(u"Плавное мигание курсора"_q, u"maw_typing_smooth_caret"_q, false);
	addToggle(u"Вращение аватарок"_q, u"maw_avatar_rotate"_q, true);
	addSlider(u"Частота анимаций (FPS)"_q, u"maw_anim_fps"_q, 30, 240, u" FPS"_q, false);

	Ui::AddDivider(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Память, фон и сервисы"_q));
	addToggle(u"Пауза фоновых эффектов при неактивном окне"_q, u"maw_opt_pause_bg"_q, true);
	addToggle(u"Агрессивная очистка кэша обоев (экономия RAM)"_q, u"maw_opt_aggressive_gc"_q, true);
	addToggle(u"Движок Python-плагинов"_q, u"plugins_enabled"_q, false);
	addToggle(u"Звуки интерфейса (Bass)"_q, u"maw_bass_sounds"_q, false);

	const auto clearBtn = content->add(object_ptr<Ui::SettingsButton>(
		content,
		rpl::single(u"Очистить кэши стекла, обоев и декодеров сейчас"_q),
		st::settingsButtonNoIcon));
	clearBtn->setClickedCallback([=] {
		ClearAllCaches(controller);
		dash->telemetry = dash->sampler.sample();
		dash->score = ComputeLoadScore();
		dashboard->update();
	});

	Ui::AddDividerText(
		content,
		rpl::single(
			u"Для слабых ПК и ноутбуков рекомендуется профиль «Слабый ПК» или «Турбо». Изменения применяются сразу (кроме движка Python-плагинов — для полного освобождения памяти нужен перезапуск)."_q));
}

} // namespace Maw::Optimization

namespace Extera {

QNetworkAccessManager *SharedNetworkManager() {
	Q_ASSERT(QThread::currentThread() == qApp->thread());
	static QPointer<QNetworkAccessManager> instance;
	if (!instance) {
		instance = new QNetworkAccessManager(qApp);
	}
	return instance.data();
}

} // namespace Extera
