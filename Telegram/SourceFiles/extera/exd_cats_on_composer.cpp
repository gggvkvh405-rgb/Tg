#include "extera/exd_cats_on_composer.h"

#include "data/data_peer.h"
#include "extera/extera_config.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "ui/boxes/single_choice_box.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "styles/style_window.h"
#include "ui/effects/animations.h"
#include "ui/platform/ui_platform_utility.h"
#include <QtCore/QRandomGenerator>
#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#ifdef Q_OS_WIN
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif

#include <QtCore/QDateTime>
#include <QtWidgets/QApplication>
#include <QtGui/QMouseEvent>
#include <QtGui/QPaintEvent>
#include <QtGui/QPainter>
#include <algorithm>
#include <array>
#include <cmath>

namespace Extera {
namespace {

constexpr auto kPi = 3.14159265358979323846f;
constexpr auto kFrameMs = 33;
constexpr auto kMaxScaledCacheEntries = 16;
constexpr auto kRawSpriteReleaseDelayMs = 3000;

struct SharedCachedPixmap {
	int skin = -1;
	int heightPx = 0;
	qreal dpr = 1.;
	uint64 lastUsed = 0;
	QPixmap pixmap;
};

struct SharedCatState {
	std::array<QPixmap, 3> rawSprites;
	std::array<float, 3> aspects = { 0.f, 0.f, 0.f };
	std::vector<SharedCachedPixmap> scaledCache;
	QPointer<QTimer> rawReleaseTimer;
	QPointer<QWidget> popup;
	Fn<void()> clearPopupSprite;
	uint64 tick = 0;
	int activeComposers = 0;
};

[[nodiscard]] SharedCatState &Shared() {
	static auto state = SharedCatState();
	static bool quitConnected = false;
	if (!quitConnected) {
		if (const auto app = QCoreApplication::instance()) {
			quitConnected = true;
			QObject::connect(app, &QCoreApplication::aboutToQuit, app, [] {
				Cats::TrimMemory();
				auto &shared = Shared();
				if (shared.popup) {
					shared.popup->deleteLater();
				}
			});
		}
	}
	return state;
}

[[nodiscard]] const QPixmap &EnsureRawSprite(int skinIndex) {
	const auto idx = std::clamp(skinIndex, 0, 2);
	auto &shared = Shared();
	if (shared.rawSprites[idx].isNull()) {
		static const auto kPaths = std::array<QString, 3>{
			u":/gui/art/cats/cat_fat.png"_q,
			u":/gui/art/cats/cat_round.png"_q,
			u":/gui/art/cats/cat_sit.png"_q,
		};
		shared.rawSprites[idx] = QPixmap(kPaths[idx]);
		if (!shared.rawSprites[idx].isNull()
			&& shared.rawSprites[idx].height() > 0
			&& shared.aspects[idx] <= 0.f) {
			shared.aspects[idx] = float(shared.rawSprites[idx].width())
				/ float(shared.rawSprites[idx].height());
		}
	}
	if (!shared.rawSprites[idx].isNull() && QApplication::instance()) {
		if (!shared.rawReleaseTimer) {
			shared.rawReleaseTimer = new QTimer(QApplication::instance());
			shared.rawReleaseTimer->setSingleShot(true);
			QObject::connect(
				shared.rawReleaseTimer.data(),
				&QTimer::timeout,
				QApplication::instance(),
				[] {
					Shared().rawSprites = {};
				});
		}
		shared.rawReleaseTimer->start(kRawSpriteReleaseDelayMs);
	}
	return shared.rawSprites[idx];
}

[[nodiscard]] float SharedAspect(int skinIndex) {
	const auto idx = std::clamp(skinIndex, 0, 2);
	auto &shared = Shared();
	if (shared.aspects[idx] <= 0.f) {
		(void)EnsureRawSprite(idx);
	}
	return (shared.aspects[idx] > 0.f) ? shared.aspects[idx] : 1.f;
}

[[nodiscard]] QPixmap SharedPixmapFor(int skinIndex, float heightPx, qreal dpr) {
	const auto idx = std::clamp(skinIndex, 0, 2);
	const auto targetH = std::max(12, int(std::round(heightPx)));
	auto &shared = Shared();
	for (auto &entry : shared.scaledCache) {
		if (entry.skin == idx
			&& entry.heightPx == targetH
			&& std::abs(entry.dpr - dpr) < 0.01) {
			entry.lastUsed = ++shared.tick;
			return entry.pixmap;
		}
	}
	const auto &raw = EnsureRawSprite(idx);
	if (raw.isNull()) {
		return QPixmap();
	}
	const auto physH = std::max(12, int(std::round(targetH * dpr)));
	const auto physW = std::max(12, int(std::round(physH * SharedAspect(idx))));
	auto scaled = raw.scaled(physW, physH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	scaled.setDevicePixelRatio(dpr);
	if (int(shared.scaledCache.size()) >= kMaxScaledCacheEntries) {
		auto victim = std::min_element(
			shared.scaledCache.begin(),
			shared.scaledCache.end(),
			[](const SharedCachedPixmap &a, const SharedCachedPixmap &b) {
				return a.lastUsed < b.lastUsed;
			});
		if (victim != shared.scaledCache.end()) {
			shared.scaledCache.erase(victim);
		}
	}
	shared.scaledCache.push_back({ idx, targetH, dpr, ++shared.tick, scaled });
	return scaled;
}

[[nodiscard]] float Smooth(float v) {
	const auto k = std::clamp(v, 0.f, 1.f);
	return k * k * (3.f - 2.f * k);
}

[[nodiscard]] float Rand01(std::mt19937 &rng) {
	return std::uniform_real_distribution<float>(0.f, 1.f)(rng);
}

[[nodiscard]] QColor SparkColor(int index) {
	static const auto kSparks = std::array<QColor, 5>{
		QColor(0xA6, 0x97, 0x9C),
		QColor(0xFF, 0x7E, 0xB6),
		QColor(0xFF, 0xC8, 0x57),
		QColor(0x8B, 0x7C, 0xFF),
		QColor(0xFF, 0xFF, 0xFF),
	};
	return kSparks[index % int(kSparks.size())];
}

} // namespace

bool CatsOnComposer::Enabled() {
	return Extera::Bool(u"cats_enabled"_q);
}

bool CatsOnComposer::ShouldShowFor(History *history) {
	if (!Enabled() || !history) {
		return false;
	}
	const auto scope = std::clamp(Extera::Int(u"cats_scope"_q), 0, 2);
	if (scope == 1) {
		return history->peer->isUser();
	}
	if (scope == 2) {
		return history->peer->isChat() || history->peer->isChannel();
	}
	return true;
}

CatsOnComposer::CatsOnComposer(not_null<QWidget*> parent, QWidget *field)
: Ui::RpWidget(parent)
, _field(field)
, _rng(std::random_device{}()) {
	++Shared().activeComposers;
	setAttribute(Qt::WA_NoSystemBackground, true);
	setAttribute(Qt::WA_TransparentForMouseEvents, true);
	setFocusPolicy(Qt::NoFocus);

	_heartPath.moveTo(0., 0.9);
	_heartPath.cubicTo(-1.5, -0.2, -0.7, -1.3, 0., -0.45);
	_heartPath.cubicTo(0.7, -1.3, 1.5, -0.2, 0., 0.9);
	_heartPath.closeSubpath();

	_fishPath.moveTo(0.5, 0.);
	_fishPath.cubicTo(0.3, -0.32, -0.2, -0.3, -0.28, 0.);
	_fishPath.lineTo(-0.5, -0.22);
	_fishPath.lineTo(-0.45, 0.);
	_fishPath.lineTo(-0.5, 0.22);
	_fishPath.lineTo(-0.28, 0.);
	_fishPath.cubicTo(-0.2, 0.3, 0.3, 0.32, 0.5, 0.);
	_fishPath.closeSubpath();

	reloadConfig();

	if (parent) {
		parent->installEventFilter(this);
	}
	if (_field) {
		_field->installEventFilter(this);
	}
	// A dragged cat can leave the input field, so mouse moves have to be
	// watched application-wide instead of only on the field and its parent.
	if (const auto app = QApplication::instance()) {
		app->installEventFilter(this);
	}

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &key) {
		if (key.startsWith(u"cats_"_q)) {
			reloadConfig();
		}
	}, lifetime());

	_elapsed.start();
	_timer.setInterval(kFrameMs);
	_timer.setTimerType(Qt::CoarseTimer);
	QObject::connect(&_timer, &QTimer::timeout, this, [=] {
		onTick();
	});
	if (const auto guiApp = qobject_cast<QGuiApplication*>(QApplication::instance())) {
		QObject::connect(
			guiApp,
			&QGuiApplication::applicationStateChanged,
			this,
			[=](Qt::ApplicationState state) {
				if (state == Qt::ApplicationActive) {
					const auto win = window();
					if (isVisible() && (!win || !win->isMinimized()) && !_timer.isActive()) {
						_lastNs = 0;
						_timer.start();
					}
				} else if (Extera::Bool(u"maw_opt_pause_bg"_q)) {
					_timer.stop();
					_lastNs = 0;
				}
			});
	}
	paintRequest(
	) | rpl::on_next([=](QRect) {
		paintOverlay();
	}, lifetime());
	if (isVisible()) {
		_timer.start();
	}
}

CatsOnComposer::~CatsOnComposer() {
	_timer.stop();
	if (const auto app = QApplication::instance()) {
		app->removeEventFilter(this);
	}
	if (parentWidget()) {
		parentWidget()->removeEventFilter(this);
	}
	if (_field) {
		_field->removeEventFilter(this);
	}
	auto &shared = Shared();
	shared.activeComposers = std::max(0, shared.activeComposers - 1);
	if (shared.activeComposers <= 0 || !Enabled()) {
		Cats::TrimMemory();
	}
}

void CatsOnComposer::reloadConfig() {
	if (!Enabled()) {
		_timer.stop();
		_lastNs = 0;
		_cats.clear();
		_parts.clear();
		_treats.clear();
		_scene = SceneState{};
		_grabbed = -1;
		_lastDirty = QRect();
		hide();
		Cats::TrimMemory();
		return;
	}
	_skinMode = std::clamp(Extera::Int(u"cats_skin"_q), 0, 3);
	_count = std::clamp(Extera::Int(u"cats_count"_q), 1, 12);
	_sizeMul = std::clamp(Extera::Int(u"cats_size"_q), 40, 160) / 100.f;
	_speedMul = std::clamp(Extera::Int(u"cats_speed"_q), 20, 300) / 100.f;
	_jumpHeightMul = std::clamp(Extera::Int(u"cats_jump_height"_q), 30, 200) / 100.f;
	_jumpChanceMul = std::clamp(Extera::Int(u"cats_jump_chance"_q), 0, 200) / 100.f;
	_waveAmpMul = std::clamp(Extera::Int(u"cats_wave_amp"_q), 0, 200) / 100.f;
	_opacity = std::clamp(Extera::Int(u"cats_opacity"_q), 20, 100) / 100.f;
	_direction = std::clamp(Extera::Int(u"cats_direction"_q), 0, 2);
	_scenesEnabled = Extera::Bool(u"cats_scenes"_q);
	_interactionsEnabled = Extera::Bool(u"cats_interactions"_q);
	_amp = 3.5f * _waveAmpMul;

	if (int(_cats.size()) != _count) {
		rebuildCats();
	} else {
		for (auto i = 0; i < int(_cats.size()); ++i) {
			auto &cat = _cats[i];
			cat.h = cat.baseH * _sizeMul;
			cat.speed = (52.f + (i % 3) * 18.f) * _speedMul;
			cat.skinIndex = (_skinMode == 3) ? (i % 3) : _skinMode;
			if (_direction == 1) {
				cat.dir = -1;
			} else if (_direction == 2) {
				cat.dir = 1;
			}
		}
	}
	if (!_scenesEnabled && _scene.kind != SceneKind::None) {
		releaseAll();
		_scene = SceneState{};
	}
	update();
}

void CatsOnComposer::rebuildCats() {
	_cats.clear();
	_scene = SceneState{};
	_treats.clear();
	_grabbed = -1;
	const auto baseHeights = std::array<float, 3>{ 34.f, 28.f, 24.f };
	const auto baseSpeeds = std::array<float, 3>{ 56.f, 84.f, 48.f };
	const auto w = std::max(120, width());
	for (auto i = 0; i < _count; ++i) {
		Cat cat;
		cat.baseH = baseHeights[i % 3];
		cat.h = cat.baseH * _sizeMul;
		cat.speedMul = baseSpeeds[i % 3];
		cat.speed = cat.speedMul * _speedMul;
		cat.skinIndex = (_skinMode == 3) ? (i % 3) : _skinMode;
		cat.dir = (_direction == 1) ? -1 : (_direction == 2) ? 1 : ((i % 2 == 0) ? 1 : -1);
		cat.phase = Rand01(_rng);
		cat.x = w * (0.15f + 0.7f * ((i + 0.5f) / std::max(1, _count)));
		_cats.push_back(std::move(cat));
	}
}

void CatsOnComposer::syncWithField(QWidget *field) {
	if (_field != field) {
		if (_field) {
			_field->removeEventFilter(this);
		}
		_field = field;
		if (_field) {
			_field->installEventFilter(this);
		}
	}
	if (!_field || !parentWidget()) {
		return;
	}
	const auto fieldTop = _field->mapTo(parentWidget(), QPoint(0, 0));
	const auto fg = QRect(fieldTop, _field->size());
	if (fg.isEmpty() || _field->isHidden()) {
		hide();
		return;
	}
	// The layer covers the whole chat, so a cat can be dragged up to the very
	// top of the window. Only the running line is tied to the input field.
	const auto target = parentWidget()->rect();
	if (geometry() != target) {
		setGeometry(target);
	}
	_groundBase = float(fg.top()) + 8.f;
	if (_cats.empty()) {
		rebuildCats();
	} else {
		for (auto &cat : _cats) {
			const auto margin = cat.h * 0.5f;
			cat.x = std::clamp(cat.x, margin, std::max(margin, float(width()) - margin));
		}
	}
	if (!isVisible()) {
		show();
	}
	if (!_timer.isActive()) {
		_timer.start();
	}
	raise();
	update();
}

QPixmap CatsOnComposer::pixmapFor(int skinIndex, float heightPx, qreal dpr) {
	return SharedPixmapFor(skinIndex, heightPx, dpr);
}

float CatsOnComposer::catAspect(int skinIndex) const {
	return SharedAspect(skinIndex);
}

float CatsOnComposer::baseY() const {
	return _groundBase;
}

float CatsOnComposer::groundY(float x) const {
	return baseY() + _amp * std::sin(x / _wave * 2.f * kPi - _clock * 1.2f);
}

float CatsOnComposer::slope(float x) const {
	return _amp * 2.f * kPi / _wave * std::cos(x / _wave * 2.f * kPi - _clock * 1.2f);
}

float CatsOnComposer::lift(const Cat &cat) const {
	const auto laugh = (cat.laugh > 0.f)
		? std::abs(std::sin(cat.laugh * 18.f)) * cat.h * 0.06f
		: 0.f;
	if (cat.air >= 0.f) {
		const auto u = cat.air / std::max(0.01f, cat.airDur);
		return 4.f * cat.airH * u * (1.f - u) + laugh;
	}
	if (cat.still || cat.rest > 0.f) {
		return cat.lifted + laugh;
	}
	return std::abs(std::sin(cat.phase * kPi)) * cat.h * 0.12f + cat.lifted + laugh;
}

float CatsOnComposer::centreY(const Cat &cat) const {
	return cat.free()
		? cat.fy
		: (groundY(cat.x) - lift(cat) - cat.h / 2.f);
}

int CatsOnComposer::hit(QPointF pos) const {
	std::vector<int> order(_cats.size());
	for (auto i = 0; i < int(order.size()); ++i) {
		order[i] = i;
	}
	std::sort(order.begin(), order.end(), [&](int a, int b) {
		return _cats[a].h < _cats[b].h;
	});
	int found = -1;
	for (const auto idx : order) {
		const auto &cat = _cats[idx];
		const auto halfW = cat.h * catAspect(cat.skinIndex) / 2.f + 8.f;
		const auto halfH = cat.h / 2.f + 8.f;
		if (std::abs(pos.x() - cat.x) <= halfW
			&& std::abs(pos.y() - centreY(cat)) <= halfH) {
			found = idx;
		}
	}
	return found;
}

bool CatsOnComposer::eventFilter(QObject *watched, QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::WindowStateChange) {
		if (const auto win = window(); win && watched == win) {
			if (win->isMinimized()) {
				_timer.stop();
				_lastNs = 0;
				Cats::TrimMemory();
			} else if (isVisible()
				&& QApplication::applicationState() == Qt::ApplicationActive
				&& !_timer.isActive()) {
				_lastNs = 0;
				_timer.start();
			}
		}
	}
	if (watched == _field
		&& (type == QEvent::Resize
			|| type == QEvent::Move
			|| type == QEvent::Show)) {
		syncWithField(_field);
		return false;
	}
	if (!isVisible() || !_interactionsEnabled || !parentWidget()) {
		return Ui::RpWidget::eventFilter(watched, event);
	}
	if (type != QEvent::MouseButtonPress
		&& type != QEvent::MouseButtonDblClick
		&& type != QEvent::MouseMove
		&& type != QEvent::MouseButtonRelease) {
		return Ui::RpWidget::eventFilter(watched, event);
	}
	if (_grabbed < 0 && type != QEvent::MouseButtonPress) {
		return false;
	}
	const auto me = static_cast<QMouseEvent*>(event);
	const auto localPos = QPointF(mapFromGlobal(me->globalPosition().toPoint()));

	if (type == QEvent::MouseButtonPress && me->button() == Qt::LeftButton) {
		const auto idx = hit(localPos);
		if (idx < 0) {
			return false;
		}
		grab(idx, localPos);
		return true;
	}
	if (_grabbed < 0) {
		return false;
	}
	if (type == QEvent::MouseMove) {
		moveGrab(localPos);
		return true;
	}
	if (type == QEvent::MouseButtonRelease && me->button() == Qt::LeftButton) {
		letGo();
		return true;
	}
	return false;
}

void CatsOnComposer::grab(int idx, QPointF pos) {
	if (idx < 0 || idx >= int(_cats.size())) {
		return;
	}
	if (_scene.kind != SceneKind::None
		&& std::find(_scene.indices.begin(), _scene.indices.end(), idx) != _scene.indices.end()) {
		releaseAll();
		_scene = SceneState{};
		_nextScene = 8.f;
	}
	_grabbed = idx;
	auto &cat = _cats[idx];
	cat.fy = centreY(cat);
	cat.busy = true;
	cat.air = -1.f;
	cat.rest = 0.f;
	_dragging = false;
	_stroking = false;
	_downPos = _lastPos = pos;
	_downMs = _lastMoveMs = _elapsed.elapsed();
	_velX = _velY = 0.f;
	_nextHeart = 0.f;
	update();
}

void CatsOnComposer::moveGrab(QPointF pos) {
	if (_grabbed < 0 || _grabbed >= int(_cats.size())) {
		return;
	}
	auto &cat = _cats[_grabbed];
	const auto dx = pos.x() - _downPos.x();
	const auto dy = pos.y() - _downPos.y();
	if (!_dragging && std::hypot(dx, dy) > 8.0) {
		_dragging = true;
		_stroking = false;
		cat.held = true;
		cat.flying = false;
		cat.angle = 0.f;
		say(cat, u"!"_q, 0.6f);
	}
	const auto now = _elapsed.elapsed();
	if (_dragging) {
		const auto dt = std::max(1.f, float(now - _lastMoveMs)) / 1000.f;
		_velX = _velX * 0.5f + float(pos.x() - _lastPos.x()) / dt * 0.5f;
		_velY = _velY * 0.5f + float(pos.y() - _lastPos.y()) / dt * 0.5f;
		const auto halfW = cat.h * catAspect(cat.skinIndex) / 2.f;
		cat.x = std::clamp(float(pos.x()), halfW, std::max(halfW, float(width()) - halfW));
		cat.fy = std::clamp(float(pos.y()), cat.h / 2.f, std::max(cat.h / 2.f, groundY(cat.x) - cat.h / 2.f));
	}
	_lastPos = pos;
	_lastMoveMs = now;
}

void CatsOnComposer::letGo() {
	if (_grabbed < 0 || _grabbed >= int(_cats.size())) {
		_grabbed = -1;
		return;
	}
	const auto idx = _grabbed;
	auto &cat = _cats[idx];
	_grabbed = -1;
	if (_dragging) {
		const auto now = _elapsed.elapsed();
		const auto seconds = std::max<qint64>(1, now - _downMs) / 1000.f;
		// The last two move events can be almost identical when the cursor
		// stops for a frame; fall back to the average speed of the whole drag.
		const auto avgX = float(_lastPos.x() - _downPos.x()) / seconds;
		const auto avgY = float(_lastPos.y() - _downPos.y()) / seconds;
		if (std::hypot(_velX, _velY) < std::hypot(avgX, avgY)) {
			_velX = avgX;
			_velY = avgY;
		}
		const auto most = 1800.f;
		cat.held = false;
		cat.flying = true;
		cat.vx = std::clamp(_velX, -most, most);
		cat.vy = std::clamp(_velY, -most, most);
		cat.turn = cat.vx * 0.28f;
		if (std::hypot(cat.vx, cat.vy) > 380.f) {
			say(cat, tr::lng_exd_cats_whee(tr::now), 1.1f);
		}
		return;
	}
	cat.busy = false;
	if (_stroking) {
		say(cat, tr::lng_exd_cats_purr(tr::now), 1.2f);
		return;
	}
	const auto now = _elapsed.elapsed();
	const auto twice = (idx == _lastTapped) && (now - _lastTapMs < 320);
	_taps = (idx == _lastTapped && now - _lastTapMs < 600) ? (_taps + 1) : 1;
	_lastTapped = idx;
	_lastTapMs = now;
	if (_taps >= 4) {
		cat.laugh = 2.2f;
		cat.blush = std::min(1.f, cat.blush + 0.5f);
		say(cat, tr::lng_exd_cats_hehe(tr::now), 1.6f);
		_taps = 0;
	} else if (twice) {
		feed(idx);
	} else {
		cat.blush = std::min(1.f, cat.blush + 0.6f);
		heartAt(cat.x, centreY(cat) - cat.h * 0.7f, false);
		say(cat, tr::lng_exd_cats_purr(tr::now), 1.f);
		if (cat.air < 0.f) {
			cat.air = 0.f;
			cat.airDur = 0.35f;
			cat.airH = 8.f * _jumpHeightMul;
			cat.spin = false;
		}
	}
}

void CatsOnComposer::dropGrab() {
	if (_grabbed < 0 || _grabbed >= int(_cats.size())) {
		_grabbed = -1;
		return;
	}
	auto &cat = _cats[_grabbed];
	_grabbed = -1;
	cat.busy = false;
	if (cat.held) {
		cat.held = false;
		cat.flying = true;
		cat.vx = 0.f;
		cat.vy = 0.f;
		cat.turn = 0.f;
	}
}

void CatsOnComposer::say(Cat &cat, const QString &text, float seconds) {
	cat.say = text;
	cat.sayLeft = seconds;
}

void CatsOnComposer::feed(int idx) {
	if (idx < 0 || idx >= int(_cats.size())) {
		return;
	}
	auto &cat = _cats[idx];
	const auto from = std::max(6.f, groundY(cat.x) - cat.h - 56.f);
	_treats.push_back({
		cat.x + cat.dir * cat.h * catAspect(cat.skinIndex) * 0.3f,
		from,
		0.f,
		0.f,
		idx,
	});
	cat.rest = 2.5f;
}

void CatsOnComposer::strokeStep(float dt) {
	if (_grabbed < 0 || _grabbed >= int(_cats.size()) || _dragging) {
		return;
	}
	auto &cat = _cats[_grabbed];
	if (!_stroking && (_elapsed.elapsed() - _downMs > 420)) {
		_stroking = true;
		say(cat, tr::lng_exd_cats_purr(tr::now), 30.f);
	}
	if (!_stroking) {
		return;
	}
	cat.blush = std::min(1.f, cat.blush + dt * 0.8f);
	cat.phase += dt * 0.5f;
	_nextHeart -= dt;
	if (_nextHeart <= 0.f) {
		_nextHeart = 0.35f;
		heartAt(
			cat.x + (Rand01(_rng) - 0.5f) * cat.h * 0.6f,
			centreY(cat) - cat.h * 0.6f,
			Rand01(_rng) < 0.3f);
	}
}

void CatsOnComposer::fly(Cat &cat, float dt) {
	const auto g = 1250.f;
	const auto w = cat.h * catAspect(cat.skinIndex) / 2.f;
	cat.vy += g * dt;
	cat.x += cat.vx * dt;
	cat.fy += cat.vy * dt;
	cat.angle += cat.turn * dt;
	cat.turn *= 0.995f;
	if (cat.x < w) {
		cat.x = w;
		cat.vx = -cat.vx * 0.55f;
		cat.turn = -cat.turn * 0.6f;
	}
	if (cat.x > width() - w) {
		cat.x = std::max(w, float(width()) - w);
		cat.vx = -cat.vx * 0.55f;
		cat.turn = -cat.turn * 0.6f;
	}
	if (cat.fy < cat.h / 2.f) {
		cat.fy = cat.h / 2.f;
		cat.vy = std::abs(cat.vy) * 0.35f;
		cat.vx *= 0.9f;
	}
	const auto floorY = groundY(cat.x) - cat.h / 2.f;
	if (cat.fy >= floorY && cat.vy > 0.f) {
		cat.fy = floorY;
		if (cat.vy > 320.f) {
			cat.vy = -cat.vy * 0.45f;
			cat.vx *= 0.82f;
			dustAt(cat.x, groundY(cat.x));
		} else {
			cat.flying = false;
			cat.busy = false;
			cat.vx = cat.vy = 0.f;
			cat.angle = 0.f;
			cat.air = -1.f;
			cat.rest = 0.6f;
			dustAt(cat.x, groundY(cat.x));
			cat.laugh = 1.6f;
			cat.blush = std::min(1.f, cat.blush + 0.3f);
			say(cat, tr::lng_exd_cats_hehe(tr::now), 1.4f);
		}
	}
}

void CatsOnComposer::updateTreats(float dt) {
	for (auto it = _treats.begin(); it != _treats.end();) {
		it->vy += 650.f * dt;
		it->y += it->vy * dt;
		it->turn += dt * 6.f;
		if (it->targetIndex < 0 || it->targetIndex >= int(_cats.size())) {
			it = _treats.erase(it);
			continue;
		}
		auto &cat = _cats[it->targetIndex];
		const auto mouth = centreY(cat) - cat.h * 0.05f;
		const auto isNear = !cat.free()
			&& std::abs(it->x - cat.x) < cat.h * catAspect(cat.skinIndex) * 0.6f;
		if (isNear && cat.air < 0.f && it->y > mouth - cat.h * 1.1f) {
			cat.air = 0.f;
			cat.airDur = 0.45f;
			cat.airH = 14.f * _jumpHeightMul;
			cat.spin = false;
		}
		if (isNear && it->y >= mouth - cat.h * 0.25f) {
			for (auto i = 0; i < 7; ++i) {
				_parts.push_back({
					it->x,
					it->y,
					(Rand01(_rng) - 0.5f) * 90.f,
					-(16.f + Rand01(_rng) * 45.f),
					0.5f,
					0.5f,
					2.2f,
					QColor(0xF2, 0xA6, 0x5A),
					false,
				});
			}
			cat.full = 8.f;
			cat.blush = std::min(1.f, cat.blush + 0.7f);
			cat.rest = 0.8f;
			heartAt(cat.x, centreY(cat) - cat.h * 0.8f, true);
			say(cat, tr::lng_exd_cats_nom(tr::now), 1.3f);
			it = _treats.erase(it);
		} else if (it->y > groundY(it->x)) {
			say(cat, u"?"_q, 0.9f);
			cat.rest = 0.f;
			it = _treats.erase(it);
		} else {
			++it;
		}
	}
}

void CatsOnComposer::jump(Cat &cat, bool bigOne) {
	cat.air = 0.f;
	cat.airDur = 0.55f + Rand01(_rng) * 0.25f;
	cat.airH = (bigOne
		? (36.f + Rand01(_rng) * 16.f)
		: (16.f + Rand01(_rng) * 18.f)) * _jumpHeightMul;
	if (bigOne) {
		cat.airDur += 0.2f;
	}
	cat.spin = Rand01(_rng) < 0.25f;
}

void CatsOnComposer::live(Cat &cat, float dt) {
	const auto margin = cat.h * 0.75f;
	if (cat.rest > 0.f) {
		cat.rest -= dt;
		cat.phase += dt * 0.6f;
		if (cat.air >= 0.f) {
			cat.air += dt;
			if (cat.air >= cat.airDur) {
				cat.air = -1.f;
			}
		}
		return;
	}
	if (_direction == 1) {
		cat.dir = -1;
	} else if (_direction == 2) {
		cat.dir = 1;
	}
	if (cat.air >= 0.f) {
		cat.air += dt;
		cat.x += cat.dir * cat.speed * 0.9f * dt;
		if (cat.air >= cat.airDur) {
			cat.air = -1.f;
		}
	} else {
		cat.x += cat.dir * cat.speed * dt;
		cat.phase += dt * cat.speed / std::max(10.f, cat.h * 1.1f);
		const auto roll = Rand01(_rng);
		if (roll < dt * 0.60f * _jumpChanceMul) {
			jump(cat, Rand01(_rng) < 0.15f);
		} else if (roll < dt * (0.60f * _jumpChanceMul + 0.04f)) {
			cat.rest = 1.f + Rand01(_rng) * 1.4f;
		} else if (_direction == 0 && roll < dt * (0.60f * _jumpChanceMul + 0.10f)) {
			cat.dir = -cat.dir;
		}
	}
	if (_direction == 0) {
		if (cat.x < margin) {
			cat.x = margin;
			cat.dir = 1;
		} else if (cat.x > width() - margin) {
			cat.x = std::max(margin, float(width()) - margin);
			cat.dir = -1;
		}
	} else if (_direction == 1) {
		if (cat.x < -cat.h) {
			cat.x = float(width()) + cat.h;
		}
	} else {
		if (cat.x > width() + cat.h) {
			cat.x = -cat.h;
		}
	}
}

bool CatsOnComposer::walkToTarget(Cat &cat, float dt) {
	const auto d = cat.tx - cat.x;
	if (std::abs(d) < 3.f) {
		cat.x = cat.tx;
		cat.still = true;
		return true;
	}
	cat.still = false;
	cat.dir = (d > 0.f) ? 1 : -1;
	cat.x += cat.dir * std::min(cat.speed * 1.5f * dt, std::abs(d));
	cat.phase += dt * cat.speed / std::max(10.f, cat.h * 1.1f);
	return false;
}

void CatsOnComposer::releaseCat(Cat &cat) {
	cat.busy = false;
	cat.still = false;
	cat.lean = 0.f;
	cat.sx = 1.f;
	cat.sy = 1.f;
	cat.lifted = 0.f;
	cat.sceneRot = 0.f;
}

void CatsOnComposer::releaseAll() {
	for (auto &cat : _cats) {
		if (!cat.free()) {
			releaseCat(cat);
		}
	}
}

void CatsOnComposer::heartAt(float x, float y, bool big) {
	_parts.push_back({
		x,
		y,
		0.f,
		0.f,
		1.5f,
		1.5f,
		big ? 9.f : 5.f,
		QColor(0xFF, 0x5C, 0x8A),
		true,
	});
}

void CatsOnComposer::burstAt(float x, float y, const QColor &color) {
	for (auto i = 0; i < 16; ++i) {
		const auto a = i * 2.f * kPi / 16.f + Rand01(_rng) * 0.3f;
		const auto spd = 45.f + Rand01(_rng) * 75.f;
		_parts.push_back({
			x,
			y,
			std::cos(a) * spd,
			std::sin(a) * spd,
			1.1f,
			1.1f,
			2.6f,
			color,
			false,
		});
	}
}

void CatsOnComposer::dustAt(float x, float y) {
	for (auto i = 0; i < 8; ++i) {
		const auto dir = (i % 2 == 0) ? 1.f : -1.f;
		_parts.push_back({
			x,
			y,
			dir * (16.f + Rand01(_rng) * 38.f),
			-(8.f + Rand01(_rng) * 22.f),
			0.55f,
			0.55f,
			2.4f,
			QColor(0xE6, 0xE0, 0xD4),
			false,
		});
	}
}

void CatsOnComposer::startScene() {
	std::vector<int> free;
	for (auto i = 0; i < int(_cats.size()); ++i) {
		const auto &cat = _cats[i];
		if (!cat.busy && !cat.free() && cat.air < 0.f && cat.rest <= 0.f) {
			free.push_back(i);
		}
	}
	std::shuffle(free.begin(), free.end(), _rng);
	const auto pick = std::uniform_int_distribution<int>(0, 3)(_rng);
	_scene = SceneState{};
	if (pick <= 1 && free.size() >= 2) {
		_scene.kind = SceneKind::Duo;
		_scene.kiss = (Rand01(_rng) < 0.5f);
		const auto a = free[0];
		const auto b = free[1];
		const auto left = (_cats[a].x <= _cats[b].x) ? a : b;
		const auto right = (left == a) ? b : a;
		_scene.indices = { left, right };
		_scene.total = _scene.kiss ? 2.1f : 2.9f;
		const auto gap = (_cats[left].h * catAspect(_cats[left].skinIndex)
			+ _cats[right].h * catAspect(_cats[right].skinIndex))
			* 0.5f * (_scene.kiss ? 0.80f : 0.70f);
		const auto mx = width() * (0.25f + Rand01(_rng) * 0.5f);
		_cats[left].tx = mx - gap / 2.f;
		_cats[right].tx = mx + gap / 2.f;
		_cats[left].busy = true;
		_cats[right].busy = true;
	} else if (pick == 2 && free.size() >= 3) {
		_scene.kind = SceneKind::Salute;
		_scene.indices = { free[0], free[1], free[2] };
		std::sort(_scene.indices.begin(), _scene.indices.end(), [&](int a, int b) {
			return _cats[a].x < _cats[b].x;
		});
		auto spacing = 0.f;
		for (const auto idx : _scene.indices) {
			spacing += _cats[idx].h * catAspect(_cats[idx].skinIndex);
		}
		spacing = spacing / float(_scene.indices.size()) * 0.95f;
		const auto mx = width() * (0.3f + Rand01(_rng) * 0.4f);
		for (auto i = 0; i < int(_scene.indices.size()); ++i) {
			auto &c = _cats[_scene.indices[i]];
			c.tx = mx + (i - 1) * spacing;
			c.busy = true;
		}
	} else if (pick == 3 && free.size() >= 2) {
		_scene.kind = SceneKind::Parade;
		_scene.total = 2.6f;
		_scene.indices = free;
		const auto step = width() / float(free.size() + 1);
		for (auto i = 0; i < int(free.size()); ++i) {
			auto &cat = _cats[free[i]];
			cat.tx = step * float(i + 1);
			cat.busy = true;
		}
	} else if (!free.empty()) {
		_scene.kind = SceneKind::Leap;
		const auto idx = free[0];
		_scene.indices = { idx };
		_scene.peak = std::max(
			_cats[idx].h,
			std::min(72.f * _jumpHeightMul, baseY() - _cats[idx].h * 1.2f));
		_cats[idx].busy = true;
		_cats[idx].still = true;
	}
	_nextScene = (_scene.kind == SceneKind::None)
		? 1.5f
		: (10.f + Rand01(_rng) * 15.f);
}

bool CatsOnComposer::updateScene(float dt) {
	if (_scene.kind == SceneKind::None) {
		return false;
	}
	for (const auto idx : _scene.indices) {
		if (idx < 0 || idx >= int(_cats.size())) {
			releaseAll();
			return true;
		}
	}
	_scene.t += dt;
	if (_scene.kind == SceneKind::Duo) {
		auto &left = _cats[_scene.indices[0]];
		auto &right = _cats[_scene.indices[1]];
		if (_scene.phase == 0) {
			const auto l = walkToTarget(left, dt);
			const auto r = walkToTarget(right, dt);
			if (l && r) {
				_scene.phase = 1;
				left.dir = 1;
				right.dir = -1;
			} else if (_scene.t > 10.f) {
				releaseCat(left);
				releaseCat(right);
				return true;
			}
			return false;
		}
		_scene.hold += dt;
		const auto ease = Smooth(_scene.hold / 0.45f) * Smooth((_scene.total - _scene.hold) / 0.35f);
		const auto lean = (_scene.kiss ? 11.f : 7.f) * ease;
		left.lean = lean;
		right.lean = -lean;
		const auto top = std::max(left.h, right.h);
		if (_scene.kiss) {
			const auto off = left.h * 0.12f * ease;
			left.x = left.tx + off;
			right.x = right.tx - off;
			left.lifted = left.h * 0.05f * ease;
			right.lifted = right.h * 0.05f * ease;
			left.blush = std::max(left.blush, ease);
			right.blush = std::max(right.blush, ease);
			if (_scene.hold > 0.75f && _scene.nextHeart > 0.f) {
				_scene.nextHeart = -1.f;
				const auto mid = (left.x + right.x) / 2.f;
				heartAt(mid, groundY(mid) - top * 1.25f, true);
				heartAt(mid - 14.f, groundY(mid) - top * 1.0f, false);
				heartAt(mid + 14.f, groundY(mid) - top * 1.05f, false);
			}
		} else {
			const auto sq = 1.f + 0.045f * ease * std::sin(_scene.hold * 8.f);
			left.sx = sq;
			left.sy = 1.f / sq;
			right.sx = 1.f + 0.045f * ease * std::sin(_scene.hold * 8.f + 1.5f);
			right.sy = 1.f / right.sx;
			if (_scene.hold > _scene.nextHeart) {
				_scene.nextHeart += 0.5f;
				const auto mid = (left.x + right.x) / 2.f + (Rand01(_rng) - 0.5f) * 20.f;
				heartAt(mid, groundY(mid) - top * 1.2f, false);
			}
		}
		if (_scene.hold >= _scene.total) {
			releaseCat(left);
			releaseCat(right);
			left.dir = -1;
			right.dir = 1;
			return true;
		}
		return false;
	}
	if (_scene.kind == SceneKind::Salute) {
		if (_scene.phase == 0) {
			auto done = true;
			for (const auto idx : _scene.indices) {
				done &= walkToTarget(_cats[idx], dt);
			}
			if (done) {
				_scene.phase = 1;
				_scene.t = 0.f;
				_cats[_scene.indices[0]].dir = 1;
				_cats[_scene.indices[1]].dir = 1;
				_cats[_scene.indices[2]].dir = -1;
			} else if (_scene.t > 10.f) {
				releaseAll();
				return true;
			}
			return false;
		}
		const auto saluteLift = [&](int i) {
			for (auto r = 0; r <= 1; ++r) {
				const auto start = r * 0.8f + i * 0.12f;
				const auto u = (_scene.t - start) / 0.62f;
				if (u >= 0.f && u <= 1.f) {
					return 4.f * 26.f * _jumpHeightMul * u * (1.f - u);
				}
			}
			const auto u = (_scene.t - 1.75f) / 0.85f;
			return (u >= 0.f && u <= 1.f)
				? (4.f * 46.f * _jumpHeightMul * u * (1.f - u))
				: 0.f;
		};
		for (auto i = 0; i < int(_scene.indices.size()); ++i) {
			_cats[_scene.indices[i]].lifted = saluteLift(i);
		}
		if (!_scene.fired && _scene.t > 1.75f + 0.425f) {
			_scene.fired = true;
			for (auto i = 0; i < int(_scene.indices.size()); ++i) {
				const auto &cat = _cats[_scene.indices[i]];
				burstAt(cat.x, groundY(cat.x) - cat.lifted - cat.h * 1.4f, SparkColor(i * 2));
			}
		}
		if (_scene.t > 3.1f) {
			releaseAll();
			return true;
		}
		return false;
	}
	if (_scene.kind == SceneKind::Leap) {
		auto &cat = _cats[_scene.indices[0]];
		if (_scene.phase == 0) {
			const auto k = Smooth(_scene.t / 0.5f);
			cat.sy = 1.f - 0.3f * k;
			cat.sx = 1.f / cat.sy;
			if (_scene.t >= 0.5f) {
				_scene.phase = 1;
				_scene.t = 0.f;
			}
		} else if (_scene.phase == 1) {
			const auto u = std::clamp(_scene.t / 1.8f, 0.f, 1.f);
			cat.lifted = 4.f * _scene.peak * u * (1.f - u);
			cat.sceneRot = -cat.dir * 720.f * u;
			cat.sy = 1.f + 0.12f * std::sin(u * kPi);
			cat.sx = 1.f / cat.sy;
			if (_scene.t >= 1.8f) {
				_scene.phase = 2;
				_scene.t = 0.f;
				cat.lifted = 0.f;
				cat.sceneRot = 0.f;
				dustAt(cat.x, groundY(cat.x));
			}
		} else {
			const auto k = Smooth(_scene.t / 0.4f);
			cat.sy = 0.7f + 0.3f * k;
			cat.sx = 1.f / cat.sy;
			if (_scene.t >= 0.4f) {
				releaseCat(cat);
				return true;
			}
		}
	}
	if (_scene.kind == SceneKind::Parade) {
		if (_scene.phase == 0) {
			auto done = true;
			for (const auto idx : _scene.indices) {
				done &= walkToTarget(_cats[idx], dt);
			}
			if (done) {
				_scene.phase = 1;
				_scene.t = 0.f;
			} else if (_scene.t > 10.f) {
				releaseAll();
				return true;
			}
			return false;
		}
		for (auto i = 0; i < int(_scene.indices.size()); ++i) {
			auto &cat = _cats[_scene.indices[i]];
			const auto phase = _scene.t * 7.f + float(i) * 1.3f;
			cat.lifted = 28.f * _jumpHeightMul * std::max(0.f, std::sin(phase));
			cat.lean = 8.f * std::sin(phase + 0.4f);
			if (std::sin(phase) > 0.96f && Rand01(_rng) < 0.12f) {
				heartAt(cat.x, groundY(cat.x) - cat.lifted - cat.h * 1.2f, false);
			}
		}
		if (_scene.t >= _scene.total) {
			releaseAll();
			return true;
		}
		return false;
	}
	return false;
}

void CatsOnComposer::updateParts(float dt) {
	for (auto it = _parts.begin(); it != _parts.end();) {
		it->life -= dt;
		if (it->life <= 0.f) {
			it = _parts.erase(it);
			continue;
		}
		if (it->heart) {
			it->y -= 28.f * dt;
			it->x += std::sin(it->life * 5.f) * 9.f * dt;
		} else {
			it->vy += 100.f * dt;
			it->x += it->vx * dt;
			it->y += it->vy * dt;
		}
		++it;
	}
}

void CatsOnComposer::onTick() {
	const auto win = window();
	if (win && win->isMinimized()) {
		_timer.stop();
		_lastNs = 0;
		Cats::TrimMemory();
		return;
	}
	if (!isVisible()
		|| width() <= 0
		|| height() <= 0
		|| !win
		|| !win->isVisible()
		|| QApplication::applicationState() != Qt::ApplicationActive) {
		_lastNs = 0;
		return;
	}
	const auto now = _elapsed.nsecsElapsed();
	const auto dt = (_lastNs == 0)
		? 0.f
		: std::min(0.1f, float(now - _lastNs) / 1e9f);
	_lastNs = now;
	_clock += dt;

	if (_scene.kind != SceneKind::None) {
		if (updateScene(dt)) {
			_scene = SceneState{};
		}
	} else if (_scenesEnabled) {
		_nextScene -= dt;
		if (_nextScene <= 0.f) {
			startScene();
		}
	}

	for (auto &cat : _cats) {
		if (cat.flying) {
			fly(cat, dt);
		} else if (!cat.busy) {
			live(cat, dt);
		}
		cat.blush = std::max(0.f, cat.blush - dt * 0.25f);
		cat.laugh = std::max(0.f, cat.laugh - dt);
		cat.full = std::max(0.f, cat.full - dt);
		if (cat.sayLeft > 0.f) {
			cat.sayLeft -= dt;
		}
	}

	strokeStep(dt);
	updateTreats(dt);
	updateParts(dt);

	QRect dirty(0, int(baseY() - _amp - 4), width(), int(_amp * 2 + 8));
	for (const auto &cat : _cats) {
		const auto w = cat.h * catAspect(cat.skinIndex);
		const auto reach = int(std::max(w, cat.h) * 0.9f) + 28;
		const auto cy = int(centreY(cat));
		dirty = dirty.united(QRect(int(cat.x) - reach, cy - reach - 20, reach * 2, reach * 2 + 24));
	}
	for (const auto &tr : _treats) {
		dirty = dirty.united(QRect(int(tr.x) - 20, int(tr.y) - 20, 40, 40));
	}
	for (const auto &pt : _parts) {
		const auto r = int(pt.size * 2.f + 6.f);
		dirty = dirty.united(QRect(int(pt.x) - r, int(pt.y) - r, r * 2, r * 2));
	}
	dirty = dirty.intersected(rect());
	const auto updateRegion = dirty.united(_lastDirty).intersected(rect());
	_lastDirty = dirty;
	if (!updateRegion.isEmpty()) {
		update(updateRegion);
	}
}

void CatsOnComposer::paintOverlay() {
	if (!isVisible() || width() <= 0 || height() <= 0) {
		return;
	}
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);
	p.setOpacity(_opacity);

	if (_amp > 0.05f) {
		QPainterPath ground;
		for (auto x = 0.f; x <= width(); x += 5.f) {
			const auto y = groundY(x);
			if (x == 0.f) {
				ground.moveTo(x, y);
			} else {
				ground.lineTo(x, y);
			}
		}
		auto lineColor = st::windowActiveTextFg->c;
		lineColor.setAlpha(105);
		p.setPen(QPen(lineColor, 2., Qt::SolidLine, Qt::RoundCap));
		p.setBrush(Qt::NoBrush);
		p.drawPath(ground);
	}

	std::vector<int> order(_cats.size());
	for (auto i = 0; i < int(order.size()); ++i) {
		order[i] = i;
	}
	std::sort(order.begin(), order.end(), [&](int a, int b) {
		return _cats[a].h < _cats[b].h;
	});

	QRect dummy;
	for (const auto idx : order) {
		drawCat(p, _cats[idx], dummy);
	}
	for (const auto &tr : _treats) {
		drawTreat(p, tr, dummy);
	}
	for (const auto &pt : _parts) {
		drawPart(p, pt, dummy);
	}
	for (const auto idx : order) {
		if (_cats[idx].sayLeft > 0.f && !_cats[idx].say.isEmpty()) {
			drawWords(p, _cats[idx], dummy);
		}
	}
}

void CatsOnComposer::drawCat(QPainter &p, const Cat &cat, QRect &) {
	const auto w = cat.h * catAspect(cat.skinIndex);
	const auto breathe = std::sin(cat.phase * 2.f * kPi * (cat.rest > 0.f || cat.still ? 0.5f : 1.f));
	const auto plump = 1.f + 0.12f * Smooth(cat.full / 1.5f);
	const auto sy = (1.f + 0.05f * breathe) * cat.sy;
	const auto sx = cat.sx / (1.f + 0.05f * breathe) * plump;
	float cy = 0.f;
	float rot = 0.f;
	if (cat.free()) {
		cy = cat.fy;
		rot = cat.held ? (std::sin(_clock * 14.f) * 9.f) : cat.angle;
	} else {
		cy = groundY(cat.x) - lift(cat) - cat.h / 2.f;
		rot = cat.lean + cat.sceneRot;
		if (!cat.still) {
			rot += float(std::atan(slope(cat.x)) * 180.0 / kPi) + std::sin(cat.phase * 2.f * kPi) * 3.f;
		}
		if (cat.air >= 0.f && cat.spin) {
			rot += -cat.dir * 360.f * (cat.air / std::max(0.01f, cat.airDur));
		}
	}
	if (cat.laugh > 0.f) {
		rot += std::sin(cat.laugh * 36.f) * 7.f * std::min(1.f, cat.laugh);
	}

	const auto dpr = devicePixelRatioF();
	const auto sprite = pixmapFor(cat.skinIndex, cat.h, dpr);
	if (sprite.isNull()) {
		return;
	}

	p.save();
	p.translate(cat.x, cy);
	p.rotate(rot);
	p.scale(cat.dir * sx, sy);
	const auto targetRect = QRectF(-w / 2.f, -cat.h / 2.f, w, cat.h);
	p.drawPixmap(targetRect, sprite, QRectF(sprite.rect()));

	if (cat.blush > 0.02f) {
		QColor cheek(0xFF, 0x6F, 0x91, int(std::round(150.f * std::min(1.f, cat.blush))));
		p.setPen(Qt::NoPen);
		p.setBrush(cheek);
		const auto r = cat.h * 0.055f;
		const auto cx1 = -w / 2.f + w * 0.34f;
		const auto cx2 = -w / 2.f + w * 0.66f;
		const auto chy = -cat.h / 2.f + cat.h * 0.56f;
		p.drawEllipse(QPointF(cx1, chy), r * 1.4f, r);
		p.drawEllipse(QPointF(cx2, chy), r * 1.4f, r);
	}
	p.restore();
}

void CatsOnComposer::drawTreat(QPainter &p, const Treat &treat, QRect &) {
	if (treat.targetIndex < 0 || treat.targetIndex >= int(_cats.size())) {
		return;
	}
	const auto size = _cats[treat.targetIndex].h * 0.45f;
	p.save();
	p.translate(treat.x, treat.y);
	p.rotate(std::sin(treat.turn) * 25.f);
	p.scale(size, size);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x7E, 0xB8, 0xE8));
	p.drawPath(_fishPath);
	p.setBrush(QColor(0x2B, 0x2B, 0x2B));
	p.drawEllipse(QPointF(0.28, -0.04), 0.045, 0.045);
	p.restore();
}

void CatsOnComposer::drawPart(QPainter &p, const Part &pt, QRect &) {
	const auto a = std::clamp(pt.life / std::max(0.01f, pt.maxLife * 0.45f), 0.f, 1.f);
	auto c = pt.color;
	c.setAlphaF(a);
	p.setPen(Qt::NoPen);
	p.setBrush(c);
	if (pt.heart) {
		p.save();
		p.translate(pt.x, pt.y);
		p.scale(pt.size, pt.size);
		p.drawPath(_heartPath);
		p.restore();
	} else {
		p.drawEllipse(QPointF(pt.x, pt.y), pt.size * (0.5f + 0.5f * a), pt.size * (0.5f + 0.5f * a));
	}
}

void CatsOnComposer::drawWords(QPainter &p, const Cat &cat, QRect &) {
	const auto a = std::min(1.f, cat.sayLeft / 0.3f);
	const auto cy = centreY(cat) - cat.h * 0.72f - 8.f;
	QFont f = p.font();
	f.setPixelSize(11);
	f.setBold(true);
	p.setFont(f);
	const QFontMetricsF fm(f);
	const auto tw = fm.horizontalAdvance(cat.say) + 14.f;
	const auto th = 20.f;
	const auto box = QRectF(cat.x - tw / 2.f, cy - th / 2.f, tw, th);

	QColor bg = st::windowBg->c;
	bg.setAlpha(int(std::round(235.f * a)));
	QColor fg = st::windowFg->c;
	fg.setAlpha(int(std::round(255.f * a)));

	p.setPen(Qt::NoPen);
	p.setBrush(bg);
	p.drawRoundedRect(box, th / 2.f, th / 2.f);
	p.setPen(fg);
	p.drawText(box, Qt::AlignCenter, cat.say);
}

void CatsOnComposer::showEvent(QShowEvent *e) {
	Ui::RpWidget::showEvent(e);
	_lastNs = 0;
	if (!_timer.isActive()) {
		_timer.start();
	}
}

void CatsOnComposer::hideEvent(QHideEvent *e) {
	_timer.stop();
	Ui::RpWidget::hideEvent(e);
}

void CatsOnComposer::BuildSettingsContent(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> content) {
	const auto addToggle = [&](rpl::producer<QString> label, const QString &key) {
		const auto btn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			std::move(label),
			st::settingsButtonNoIcon));
		btn->toggleOn(rpl::single(Extera::Bool(key)));
		btn->toggledValue() | rpl::skip(1) | rpl::on_next([=](bool value) {
			Extera::Config::Instance().setBool(key, value);
		}, btn->lifetime());
	};

	const auto addChoice = [&](
			rpl::producer<QString> label,
			const QString &key,
			std::vector<QString> options) {
		const auto btn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			std::move(label),
			st::settingsButtonNoIcon));
		btn->setClickedCallback([=] {
			if (!controller) {
				return;
			}
			const auto current = std::clamp(Extera::Int(key), 0, int(options.size()) - 1);
			controller->show(Box([=](not_null<Ui::GenericBox*> box) {
				SingleChoiceBox(box, {
					.title = tr::lng_exd_cats_title(),
					.options = options,
					.initialSelection = current,
					.callback = [=](int chosen) {
						Extera::Config::Instance().setInt(key, chosen);
					},
				});
			}));
		});
	};

	const auto addSlider = [&](
			rpl::producer<QString> title,
			const QString &key,
			int minVal,
			int maxVal,
			const QString &suffix) {
		Ui::AddSubsectionTitle(
			content,
			rpl::combine(
				std::move(title),
				Extera::Config::Instance().intChanges(key)
			) | rpl::map([=](const QString &t, int v) {
				return t + u": "_q + QString::number(std::clamp(v, minVal, maxVal)) + suffix;
			}));
		const auto slider = content->add(
			object_ptr<Ui::MediaSlider>(content, st::settingsScale),
			st::settingsBigScalePadding);
		slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
		const auto current = std::clamp(Extera::Int(key), minVal, maxVal);
		slider->setValue(float64(current - minVal) / std::max(1, maxVal - minVal));
		slider->setChangeProgressCallback([=](float64 progress) {
			const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
			Extera::Config::Instance().setInt(key, val);
		});
		slider->setChangeFinishedCallback([=](float64 progress) {
			const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
			Extera::Config::Instance().setInt(key, val);
		});
	};

	addToggle(tr::lng_exd_cats_enable(), u"cats_enabled"_q);
	Ui::AddDividerText(content, tr::lng_exd_cats_about());

	addChoice(tr::lng_exd_cats_skin(), u"cats_skin"_q, {
		tr::lng_exd_cats_skin_fat(tr::now),
		tr::lng_exd_cats_skin_round(tr::now),
		tr::lng_exd_cats_skin_sit(tr::now),
		tr::lng_exd_cats_skin_mix(tr::now),
	});
	addChoice(tr::lng_exd_cats_direction(), u"cats_direction"_q, {
		tr::lng_exd_cats_dir_both(tr::now),
		tr::lng_exd_cats_dir_left(tr::now),
		tr::lng_exd_cats_dir_right(tr::now),
	});
	addChoice(tr::lng_exd_cats_scope(), u"cats_scope"_q, {
		tr::lng_exd_cats_scope_all(tr::now),
		tr::lng_exd_cats_scope_private(tr::now),
		tr::lng_exd_cats_scope_groups(tr::now),
	});

	addSlider(tr::lng_exd_cats_count(), u"cats_count"_q, 1, 12, QString());
	addSlider(tr::lng_exd_cats_size(), u"cats_size"_q, 40, 160, u"%"_q);
	addSlider(tr::lng_exd_cats_speed(), u"cats_speed"_q, 20, 300, u"%"_q);
	addSlider(tr::lng_exd_cats_jump_height(), u"cats_jump_height"_q, 30, 200, u"%"_q);
	addSlider(tr::lng_exd_cats_jump_chance(), u"cats_jump_chance"_q, 0, 200, u"%"_q);
	addSlider(tr::lng_exd_cats_wave_amp(), u"cats_wave_amp"_q, 0, 200, u"%"_q);
	addSlider(tr::lng_exd_cats_opacity(), u"cats_opacity"_q, 20, 100, u"%"_q);

	addToggle(tr::lng_exd_cats_scenes(), u"cats_scenes"_q);
	addToggle(tr::lng_exd_cats_interactions(), u"cats_interactions"_q);

	const auto resetBtn = content->add(object_ptr<Ui::SettingsButton>(
		content,
		tr::lng_exd_cats_reset(),
		st::settingsButtonNoIcon));
	resetBtn->setClickedCallback([=] {
		auto &cfg = Extera::Config::Instance();
		cfg.setBool(u"cats_enabled"_q, false);
		cfg.setInt(u"cats_skin"_q, 3);
		cfg.setInt(u"cats_count"_q, 3);
		cfg.setInt(u"cats_size"_q, 100);
		cfg.setInt(u"cats_speed"_q, 100);
		cfg.setInt(u"cats_jump_height"_q, 100);
		cfg.setInt(u"cats_jump_chance"_q, 100);
		cfg.setInt(u"cats_wave_amp"_q, 100);
		cfg.setInt(u"cats_opacity"_q, 100);
		cfg.setInt(u"cats_direction"_q, 0);
		cfg.setBool(u"cats_scenes"_q, true);
		cfg.setBool(u"cats_interactions"_q, true);
		cfg.setInt(u"cats_scope"_q, 0);
		if (controller) {
			ShowSettingsBox(controller);
		}
	});
}

void CatsOnComposer::ShowSettingsBox(
		not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_exd_cats_title());
		box->setWidth(st::boxWideWidth);
		BuildSettingsContent(controller, box->verticalLayout());
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

namespace {

void PlayMeowSound() {
#ifdef Q_OS_WIN
	static const auto wav = [] {
		const auto sampleRate = 22050;
		const auto durationSec = 0.28;
		const auto numSamples = int(sampleRate * durationSec);
		const auto dataSize = numSamples * 2;
		auto buf = QByteArray();
		buf.reserve(44 + dataSize);
		const auto put32 = [&](uint32_t v) {
			buf.append(char(v & 0xFF));
			buf.append(char((v >> 8) & 0xFF));
			buf.append(char((v >> 16) & 0xFF));
			buf.append(char((v >> 24) & 0xFF));
		};
		const auto put16 = [&](uint16_t v) {
			buf.append(char(v & 0xFF));
			buf.append(char((v >> 8) & 0xFF));
		};
		buf.append("RIFF", 4);
		put32(36 + dataSize);
		buf.append("WAVE", 4);
		buf.append("fmt ", 4);
		put32(16);
		put16(1);
		put16(1);
		put32(sampleRate);
		put32(sampleRate * 2);
		put16(2);
		put16(16);
		buf.append("data", 4);
		put32(dataSize);

		auto phase = 0.0;
		for (auto i = 0; i < numSamples; ++i) {
			const auto t = i / double(sampleRate);
			const auto p = t / durationSec;
			const auto freq = (p < 0.32)
				? (560.0 + (820.0 - 560.0) * std::sin((p / 0.32) * (kPi * 0.5)))
				: (820.0 - (820.0 - 430.0) * ((p - 0.32) / 0.68));
			phase += 2.0 * kPi * freq / sampleRate;
			const auto env = (p < 0.12)
				? std::sin((p / 0.12) * (kPi * 0.5))
				: std::pow(1.0 - (p - 0.12) / 0.88, 1.35);
			const auto wave = 0.55 * std::sin(phase)
				+ 0.28 * std::sin(2.0 * phase)
				+ 0.12 * std::sin(3.0 * phase);
			const auto sample = std::clamp(wave * env * 0.35, -1.0, 1.0);
			put16(uint16_t(int16_t(sample * 32767.0)));
		}
		return buf;
	}();
	PlaySoundW(
		reinterpret_cast<LPCWSTR>(wav.constData()),
		nullptr,
		SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#endif
}

class CatNotifyPopup final : public Ui::RpWidget {
public:
	CatNotifyPopup();

	void showMessage(const QString &sender, const QString &message);
	void clearCachedSprite();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	void updatePlacement();
	void startHide();
	void prepareSprite();

	QPixmap _scaledSprite;
	int _scaledSkin = -1;
	int _scaledSize = 0;
	qreal _scaledDpr = 0.;
	int _skinIndex = 0;
	QString _sender;
	QString _message;
	Ui::Animations::Simple _a_show;
	QTimer _hideTimer;
	bool _hiding = false;
};

CatNotifyPopup::CatNotifyPopup()
: Ui::RpWidget(nullptr) {
	setWindowFlags(Qt::WindowFlags(Qt::FramelessWindowHint)
		| Qt::WindowStaysOnTopHint
		| Qt::BypassWindowManagerHint
		| Qt::NoDropShadowWindowHint
		| Qt::Tool
		| Qt::WindowDoesNotAcceptFocus);
	setAttribute(Qt::WA_MacAlwaysShowToolWindow);
	setAttribute(Qt::WA_OpaquePaintEvent, false);
	setAttribute(Qt::WA_TranslucentBackground);
	setAttribute(Qt::WA_ShowWithoutActivating);
	Ui::Platform::InitOnTopPanel(this);

	setFixedSize(style::ConvertScale(340), style::ConvertScale(154));
	setCursor(style::cur_pointer);

	_hideTimer.setSingleShot(true);
	connect(&_hideTimer, &QTimer::timeout, this, [=] {
		startHide();
	});
}

void CatNotifyPopup::prepareSprite() {
	const auto idx = std::clamp(_skinIndex, 0, 2);
	const auto catSize = style::ConvertScale(86);
	const auto dpr = style::DevicePixelRatio();
	if (!_scaledSprite.isNull()
		&& _scaledSkin == idx
		&& _scaledSize == catSize
		&& std::abs(_scaledDpr - dpr) < 0.01) {
		return;
	}
	const auto &raw = EnsureRawSprite(idx);
	if (raw.isNull()) {
		clearCachedSprite();
		return;
	}
	_scaledSprite = raw.scaled(
		QSize(catSize, catSize) * dpr,
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);
	_scaledSprite.setDevicePixelRatio(dpr);
	_scaledSkin = idx;
	_scaledSize = catSize;
	_scaledDpr = dpr;
}

void CatNotifyPopup::clearCachedSprite() {
	_scaledSprite = QPixmap();
	_scaledSkin = -1;
	_scaledSize = 0;
	_scaledDpr = 0.;
}

void CatNotifyPopup::updatePlacement() {
	const auto screen = QGuiApplication::primaryScreen();
	if (!screen) {
		return;
	}
	const auto avail = screen->availableGeometry();
	const auto marginRight = style::ConvertScale(14);
	const auto marginBottom = style::ConvertScale(8);
	const auto progress = _a_show.value(_hiding ? 0. : 1.);
	const auto slideY = int(std::round((1. - progress) * style::ConvertScale(56)));
	move(
		avail.right() - width() - marginRight + 1,
		avail.bottom() - height() - marginBottom + 1 + slideY);
}

void CatNotifyPopup::showMessage(
		const QString &sender,
		const QString &message) {
	_sender = sender.trimmed();
	_message = message.trimmed();
	if (_message.isEmpty()) {
		_message = u"Meow!"_q;
	}
	_skinIndex = int(QRandomGenerator::global()->bounded(3));
	_hiding = false;
	_hideTimer.start(3800);
	prepareSprite();

	PlayMeowSound();

	if (!isVisible()) {
		show();
	}
	_a_show.stop();
	_a_show.start([=] {
		setWindowOpacity(std::clamp(_a_show.value(_hiding ? 0. : 1.), 0., 1.));
		updatePlacement();
		update();
		if (!_a_show.animating() && _hiding) {
			hide();
			clearCachedSprite();
		}
	}, 0., 1., 240, anim::easeOutBack);
	updatePlacement();
	update();
}

void CatNotifyPopup::startHide() {
	if (_hiding) {
		return;
	}
	_hiding = true;
	_a_show.stop();
	_a_show.start([=] {
		setWindowOpacity(std::clamp(_a_show.value(0.), 0., 1.));
		updatePlacement();
		update();
		if (!_a_show.animating() && _hiding) {
			hide();
			clearCachedSprite();
		}
	}, 1., 0., 200, anim::easeOutCubic);
}

void CatNotifyPopup::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_hideTimer.stop();
		startHide();
	}
}

void CatNotifyPopup::paintEvent(QPaintEvent *e) {
	Painter p(this);
	PainterHighQualityEnabler hq(p);

	const auto catSize = style::ConvertScale(86);
	const auto catX = width() - catSize - style::ConvertScale(6);
	const auto catY = height() - catSize;

	const auto bubbleLeft = style::ConvertScale(6);
	const auto bubbleTop = style::ConvertScale(8);
	const auto bubbleRight = catX - style::ConvertScale(10);
	const auto bubbleW = std::max(style::ConvertScale(140), bubbleRight - bubbleLeft);
	const auto padH = style::ConvertScale(14);
	const auto padV = style::ConvertScale(10);
	const auto textW = bubbleW - padH * 2;
	const auto titleH = _sender.isEmpty() ? 0 : (st::semiboldFont->height + style::ConvertScale(2));
	const auto msgH = st::normalFont->height * 2;
	const auto bubbleH = std::min(
		height() - style::ConvertScale(22),
		padV * 2 + titleH + msgH);
	const auto bubbleRect = QRectF(bubbleLeft, bubbleTop, bubbleW, bubbleH);
	const auto radius = style::ConvertScale(16);

	QPainterPath bubblePath;
	bubblePath.addRoundedRect(bubbleRect, radius, radius);

	const auto tailY = std::min(
		bubbleRect.bottom() - style::ConvertScale(14),
		double(catY + catSize / 3));
	QPainterPath tailPath;
	tailPath.moveTo(bubbleRect.right() - 2, tailY - style::ConvertScale(7));
	tailPath.lineTo(bubbleRect.right() + style::ConvertScale(11), tailY + style::ConvertScale(4));
	tailPath.lineTo(bubbleRect.right() - 2, tailY + style::ConvertScale(9));
	tailPath.closeSubpath();
	bubblePath = bubblePath.united(tailPath);

	p.setPen(QPen(st::notifyBorder, 1.));
	p.setBrush(st::notificationBg);
	p.drawPath(bubblePath);

	auto y = int(bubbleRect.top()) + padV;
	if (!_sender.isEmpty()) {
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			QRect(bubbleLeft + padH, y, textW, st::semiboldFont->height),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(_sender, textW));
		y += titleH;
	}

	p.setFont(st::normalFont);
	p.setPen(st::windowFg);
	p.drawText(
		QRect(bubbleLeft + padH, y, textW, msgH),
		Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
		_message);

	const auto dpr = style::DevicePixelRatio();
	if (_scaledSprite.isNull()
		|| _scaledSize != catSize
		|| std::abs(_scaledDpr - dpr) >= 0.01) {
		prepareSprite();
	}
	if (!_scaledSprite.isNull()) {
		const auto drawW = int(std::round(_scaledSprite.width() / dpr));
		const auto drawH = int(std::round(_scaledSprite.height() / dpr));
		p.drawPixmap(
			QRect(
				catX + (catSize - drawW) / 2,
				height() - drawH,
				drawW,
				drawH),
			_scaledSprite);
	}
}

} // namespace

void ShowCatNotification(const QString &sender, const QString &message) {
	if (!Extera::Bool(u"cat_notify"_q)) {
		return;
	}
	auto &shared = Shared();
	auto *popup = static_cast<CatNotifyPopup*>(shared.popup.data());
	if (!popup) {
		popup = new CatNotifyPopup();
		shared.popup = popup;
		shared.clearPopupSprite = [p = QPointer<CatNotifyPopup>(popup)] {
			if (p && !p->isVisible()) {
				p->clearCachedSprite();
			}
		};
	}
	popup->showMessage(sender, message);
}

namespace Cats {

void TrimMemory() {
	auto &shared = Shared();
	if (shared.rawReleaseTimer && shared.rawReleaseTimer->isActive()) {
		shared.rawReleaseTimer->stop();
	}
	shared.rawSprites = {};
	shared.scaledCache.clear();
	shared.scaledCache.shrink_to_fit();
	if (shared.clearPopupSprite) {
		shared.clearPopupSprite();
	}
}

} // namespace Cats

} // namespace Extera
