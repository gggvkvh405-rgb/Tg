#include "extera/maw_onboarding.h"

#include "base/event_filter.h"
#include "base/timer.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "crl/crl_time.h"
#include "data/data_wall_paper.h"
#include "extera/exd_md3.h"
#include "extera/extera_app_icon.h"
#include "extera/extera_config.h"
#include "extera/extera_update.h"
#include "extera/maw_bass_sounds.h"
#include "extera/maw_glass.h"
#include "extera/maw_live_wallpapers.h"
#include "extera/maw_quick_chats_bar.h"
#include "extera/maw_side_rail.h"
#include "extera/maw_typing_anim.h"
#include "extera/maw_video_bg.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "storage/localstorage.h"
#include "ui/effects/animation_value.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_scale.h"
#include "window/themes/window_theme.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtGui/QKeyEvent>
#include <QtGui/QLinearGradient>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPixmap>
#include <QtGui/QPolygonF>
#include <QtGui/QRadialGradient>
#include <QtGui/QTransform>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QColorDialog>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <vector>

namespace Maw::Onboarding {
namespace {

constexpr int kTotalSteps = 15;

struct StepInfo {
	const char *title;
	const char *subtitle;
	const char *badge;
};

constexpr std::array<StepInfo, kTotalSteps> kSteps = {{
	{ "Добро пожаловать в MawGram", "Настройте клиент под себя за минуту",      "Старт" },
	{ "Стиль интерфейса",           "Выберите визуальный режим клиента",        "1 / 14" },
	{ "Живые видео-обои",           "21 реальных MP4-видеообоев или своё видео","2 / 14" },
	{ "Акцентный цвет",             "Основной цвет кнопок и подсветки",         "3 / 14" },
	{ "Размер интерфейса",          "Комфортный масштаб текста и элементов",    "4 / 14" },
	{ "Форма аватарок",             "По умолчанию — скруглённые квадраты",      "5 / 14" },
	{ "Иконка приложения",          "Выберите значок MawGram в системе",        "6 / 14" },
	{ "Анимация ввода",             "Эффекты курсора и частиц при печати",      "7 / 14" },
	{ "Анимации интерфейса",        "Пружины, наведение, скорость и запуск",    "8 / 14" },
	{ "FPS и прозрачность",         "Частота кадров (до 240 FPS) и стекло",     "9 / 14" },
	{ "Звуки интерфейса",           "Тактильные басовые звуки при действиях",   "10 / 14" },
	{ "Боковая панель",             "Расположение, компактность и элементы",    "11 / 14" },
	{ "Быстрые чаты",               "Плавающая нижняя панель любимых чатов",    "12 / 14" },
	{ "Обновления",                 "Канал обновлений и автопроверка",          "13 / 14" },
	{ "Смешнявки",                  "Комару на поле ввода и Комару-почтальон",  "Финал" },
}};

[[nodiscard]] QImage MawLogoImage() {
	static const auto img = QImage(u":/gui/art/logo_256.png"_q);
	return img;
}

[[nodiscard]] QImage KomaruImage() {
	static const auto img = QImage(u":/gui/art/cats/cat_round.png"_q);
	return img;
}

void RepaintAllWindows() {
	for (const auto top : QApplication::topLevelWidgets()) {
		if (top && top->isVisible()) {
			top->update();
		}
	}
}

class OnboardingOverlay final : public Ui::RpWidget {
public:
	OnboardingOverlay(
		QWidget *parent,
		not_null<Window::SessionController*> controller)
	: RpWidget(parent)
	, _controller(controller)
	, _tickTimer([=] { onTick(); })
	, _skipTimer([=] { onSkipTick(); })
	, _resumeTimer([=] { onResumeCheck(); }) {
		setAttribute(Qt::WA_OpaquePaintEvent, true);
		setFocusPolicy(Qt::StrongFocus);
		setMouseTracking(true);
		_startTime = crl::now();
		_initialScale = cConfigScale();

		if (parent) {
			setGeometry(parent->rect());
			const auto guard = QPointer<OnboardingOverlay>(this);
			base::install_event_filter(this, parent, [=](not_null<QEvent*> e) {
				if (!guard) {
					return base::EventFilterResult::Continue;
				}
				if (e->type() == QEvent::Resize) {
					guard->setGeometry(parent->rect());
					if (guard->isVisible()) {
						guard->update();
					}
				} else if (e->type() == QEvent::ChildAdded || e->type() == QEvent::ChildPolished) {
					if (guard->isVisible()) {
						guard->raise();
					}
				}
				return base::EventFilterResult::Continue;
			});
		}

		ensureAnimating();
		show();
		raise();
		setFocus();
	}

private:
	struct HitRect {
		QRectF rect;
		Fn<void()> onClick;
	};

	void ensureAnimating() {
		if (!_tickTimer.isActive()) {
			_tickTimer.callEach(16);
		}
	}

	void openSubDialog(Fn<void()> opener) {
		hide();
		_tickTimer.cancel();
		if (opener) {
			opener();
		}
		// Poll until the modal layer closes, then restore carousel right on the same step
		_waitingForLayer = true;
		_resumeTimer.callEach(150);
	}

	void onResumeCheck() {
		if (!_waitingForLayer) {
			_resumeTimer.cancel();
			return;
		}
		if (!_controller->isLayerShown()) {
			_waitingForLayer = false;
			_resumeTimer.cancel();
			show();
			raise();
			setFocus();
			update();
		}
	}

	void rebuildAppIcons() {
		const auto &variants = Extera::AppIcon::Variants();
		const auto square = Extera::Bool(u"app_icon_square"_q);
		const auto ratio = style::DevicePixelRatio();
		_appIconSquareCache = square;
		_appIcons.clear();
		_appIcons.reserve(variants.size());
		for (const auto &v : variants) {
			auto img = Extera::AppIcon::Render(44 * ratio, v.id, square);
			img.setDevicePixelRatio(ratio);
			_appIcons.push_back(std::move(img));
		}
	}

	void finishAndClose() {
		if (_closing) {
			return;
		}
		_closing = true;
		Extera::Config::Instance().setBool(u"maw_onboarding_done"_q, true);
		Extera::Config::Instance().saveNow();
		_skipTimer.cancel();
		_resumeTimer.cancel();
		ensureAnimating();
	}

	void goTo(int step) {
		const auto clamped = std::clamp(step, 0, kTotalSteps - 1);
		if (_targetStep != clamped) {
			_targetStep = clamped;
			_skipWarnOpen = false;
			_skipTimer.cancel();
			_wallScrollY = 0.;
			_iconScrollY = 0.;
			ensureAnimating();
			update();
		}
	}

	void startSkipWarning() {
		_skipWarnOpen = true;
		_skipCountdown = 3;
		_skipTimer.callEach(1000);
		update();
	}

	void onSkipTick() {
		if (_skipCountdown > 0) {
			--_skipCountdown;
			if (_skipCountdown <= 0) {
				_skipTimer.cancel();
			}
			update();
		}
	}

	void onTick() {
		const auto dt = 0.016;
		auto stillMoving = false;

		const auto diff = double(_targetStep) - _pos;
		if (std::abs(diff) > 0.002 || std::abs(_vel) > 0.002) {
			_vel = (_vel + diff * 155. * dt) * std::exp(-17. * dt);
			_pos += _vel * dt;
			stillMoving = true;
		} else {
			_pos = double(_targetStep);
			_vel = 0.;
		}

		if (_closing) {
			_opacity = std::max(0., _opacity - 0.10);
			if (_opacity <= 0.01) {
				_tickTimer.cancel();
				deleteLater();
				return;
			}
			stillMoving = true;
		} else if (_opacity < 1.) {
			_opacity = std::min(1., _opacity + 0.09);
			stillMoving = true;
		}

		// Only keep ticking while idle on step 7 (typing demo) if typing anim enabled
		const auto liveStep = (_targetStep == 7 && Maw::TypingAnim::Enabled());
		if (!stillMoving && !liveStep) {
			_tickTimer.cancel();
		}
		update();
	}

	[[nodiscard]] QRectF centerCardRect() const {
		const auto cw = std::clamp(width() * 0.50, 450., 600.);
		const auto ch = std::clamp(height() * 0.74, 460., 560.);
		return QRectF(
			(width() - cw) / 2.,
			(height() - ch) / 2. - 14.,
			cw,
			ch);
	}

	void paintSideCard(
			QPainter &p,
			const QRectF &base,
			int stepIdx,
			double relOffset,
			const QColor &accent) {
		const auto absOff = std::abs(relOffset);
		if (absOff > 2.35) {
			return;
		}
		const auto scale = std::max(0.64, 1.0 - absOff * 0.155);
		const auto shiftX = relOffset * (base.width() * 0.44)
			- (relOffset > 0 ? 1. : -1.) * (absOff > 1. ? (absOff - 1.) * base.width() * 0.10 : 0.);
		const auto alpha = std::clamp(1.0 - absOff * 0.36, 0.14, 0.88);

		const auto w = base.width() * scale;
		const auto h = base.height() * scale;
		const auto cx = base.center().x() + shiftX;
		const auto cy = base.center().y() + absOff * 12.;
		const auto cardR = QRectF(cx - w / 2., cy - h / 2., w, h);

		// Pure affine rendering (no projective quadToQuad software rasterizer bottleneck!)
		p.save();
		p.setOpacity(_opacity);
		p.translate(cardR.topLeft());

		const auto local = QRectF(0, 0, w, h);
		const auto bgCol = QColor(
			int(14 + (28 - 14) * alpha),
			int(13 + (26 - 13) * alpha),
			int(19 + (35 - 19) * alpha),
			255);
		p.setPen(QPen(QColor(255, 255, 255, int(28 * alpha)), 1.0));
		p.setBrush(bgCol);
		p.drawRoundedRect(local, 22., 22.);

		const auto &info = kSteps[stepIdx];
		QFont bf = p.font();
		bf.setPixelSize(11);
		bf.setBold(true);
		p.setFont(bf);
		auto badgeC = accent;
		badgeC.setAlpha(int(68 * alpha));
		const auto badgeR = QRectF(22., 22., 76., 22.);
		p.setPen(Qt::NoPen);
		p.setBrush(badgeC);
		p.drawRoundedRect(badgeR, 11., 11.);
		p.setPen(QColor(255, 255, 255, int(220 * alpha)));
		p.drawText(badgeR, Qt::AlignCenter, QString::fromUtf8(info.badge));

		QFont tf = p.font();
		tf.setPixelSize(18);
		tf.setBold(true);
		p.setFont(tf);
		p.setPen(QColor(255, 255, 255, int(210 * alpha)));
		p.drawText(
			QRectF(22., 58., w - 44., 54.),
			Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			QString::fromUtf8(info.title));

		QFont sf = p.font();
		sf.setPixelSize(12);
		sf.setBold(false);
		p.setFont(sf);
		p.setPen(QColor(210, 210, 220, int(150 * alpha)));
		p.drawText(
			QRectF(22., 116., w - 44., 60.),
			Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			QString::fromUtf8(info.subtitle));

		p.restore();

		_hits.push_back({ cardR, [=] { goTo(stepIdx); } });
	}

	void drawPillButton(
			QPainter &p,
			const QRectF &r,
			const QString &text,
			const QColor &accent,
			bool primary,
			bool disabled = false) {
		const auto hovered = !disabled && r.contains(_mousePos);
		p.save();
		if (primary) {
			auto fill = disabled
				? QColor(90, 90, 100, 110)
				: (hovered ? accent.lighter(115) : accent);
			p.setPen(Qt::NoPen);
			p.setBrush(fill);
			p.drawRoundedRect(r, r.height() / 2., r.height() / 2.);
			const auto luma = 0.299 * fill.red() + 0.587 * fill.green() + 0.114 * fill.blue();
			p.setPen(disabled
				? QColor(200, 200, 210, 140)
				: (luma > 155. ? QColor(20, 18, 24) : QColor(255, 255, 255)));
		} else {
			p.setPen(QPen(QColor(255, 255, 255, hovered ? 95 : 48), 1.1));
			p.setBrush(hovered ? QColor(52, 50, 64, 248) : QColor(38, 36, 48, 242));
			p.drawRoundedRect(r, r.height() / 2., r.height() / 2.);
			p.setPen(disabled ? QColor(180, 180, 190, 110) : QColor(242, 242, 250));
		}
		QFont f = p.font();
		f.setPixelSize(13);
		f.setBold(primary);
		p.setFont(f);
		p.drawText(r, Qt::AlignCenter, text);
		p.restore();
	}

	void drawToggleRow(
			QPainter &p,
			const QRectF &r,
			const QString &title,
			const QString &sub,
			bool on,
			const QColor &accent,
			Fn<void()> onClick) {
		const auto hovered = r.contains(_mousePos);
		p.save();
		p.setPen(QPen(QColor(255, 255, 255, hovered ? 58 : 26), 1.0));
		p.setBrush(QColor(255, 255, 255, hovered ? 24 : 12));
		p.drawRoundedRect(r, 14., 14.);

		QFont tf = p.font();
		tf.setPixelSize(13);
		tf.setBold(true);
		p.setFont(tf);
		p.setPen(QColor(246, 246, 252));
		p.drawText(
			QRectF(r.x() + 14., r.y() + (sub.isEmpty() ? 0. : 8.), r.width() - 78., sub.isEmpty() ? r.height() : 20.),
			Qt::AlignLeft | Qt::AlignVCenter,
			title);

		if (!sub.isEmpty()) {
			QFont sf = p.font();
			sf.setPixelSize(11);
			sf.setBold(false);
			p.setFont(sf);
			p.setPen(QColor(200, 200, 215, 175));
			p.drawText(
				QRectF(r.x() + 14., r.y() + 28., r.width() - 78., 16.),
				Qt::AlignLeft | Qt::AlignVCenter,
				sub);
		}

		const auto sw = QRectF(r.right() - 56., r.center().y() - 12., 42., 24.);
		p.setPen(Qt::NoPen);
		p.setBrush(on ? accent : QColor(255, 255, 255, 42));
		p.drawRoundedRect(sw, 12., 12.);
		p.setBrush(QColor(255, 255, 255));
		const auto thumbX = on ? (sw.right() - 12.) : (sw.left() + 12.);
		p.drawEllipse(QPointF(thumbX, sw.center().y()), on ? 8.5 : 7., on ? 8.5 : 7.);
		p.restore();

		_hits.push_back({ r, std::move(onClick) });
	}

	void paintCenterStepBody(
			QPainter &p,
			const QRectF &body,
			int step,
			double t,
			const QColor &accent) {
		const auto brightAccent = Maw::Glass::BlendColors(accent, QColor(255, 255, 255), 0.30);

		switch (step) {
		case 0: { // Official Welcome with MawGram Logo + Import + Skip (3s countdown)
			const auto logo = MawLogoImage();
			const auto cx = body.center().x();
			const auto cy = body.y() + 72.;
			const auto sz = 92.;

			// Subtle accent glow
			QRadialGradient glow(QPointF(cx, cy), sz * 1.1);
			auto g0 = accent; g0.setAlpha(105);
			auto g1 = accent; g1.setAlpha(0);
			glow.setColorAt(0., g0);
			glow.setColorAt(1., g1);
			p.setPen(Qt::NoPen);
			p.setBrush(glow);
			p.drawEllipse(QPointF(cx, cy), sz * 1.1, sz * 1.1);

			const auto logoR = QRectF(cx - sz / 2., cy - sz / 2., sz, sz);
			p.save();
			QPainterPath clip;
			clip.addRoundedRect(logoR, 24., 24.);
			p.setClipPath(clip);
			if (!logo.isNull()) {
				p.drawImage(logoR, logo);
			}
			p.restore();
			p.setPen(QPen(QColor(255, 255, 255, 65), 1.5));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(logoR, 24., 24.);

			QFont f = p.font();
			f.setPixelSize(13);
			p.setFont(f);
			p.setPen(QColor(224, 224, 236));
			p.drawText(
				QRectF(body.x() + 14., body.y() + 136., body.width() - 28., 56.),
				Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
				u"Быстрая пошаговая настройка стиля, обоев, акцента, иконки, анимаций и панелей MawGram. Перелистывайте шаги стрелками по бокам."_q);

			if (!_skipWarnOpen) {
				const auto startR = QRectF(body.x() + 24., body.bottom() - 134., body.width() - 48., 44.);
				drawPillButton(p, startR, u"Начать настройку"_q, accent, true);
				_hits.push_back({ startR, [=] { goTo(1); } });

				const auto impR = QRectF(body.x() + 24., body.bottom() - 80., body.width() - 48., 40.);
				drawPillButton(p, impR, u"Импортировать свои настройки (.json)"_q, accent, false);
				_hits.push_back({ impR, [=] {
					FileDialog::GetOpenPath(
						this,
						u"Импорт настроек MawGram"_q,
						u"JSON (*.json);;All files (*.*)"_q,
						[=](FileDialog::OpenResult &&res) {
							if (res.paths.isEmpty()) return;
							QFile f(res.paths.front());
							if (f.open(QIODevice::ReadOnly)) {
								if (Extera::Config::Instance().importJson(f.readAll())) {
									Maw::Glass::SyncMd3Palette();
									Maw::Glass::InvalidateCache();
									RepaintAllWindows();
									_controller->showToast(u"Настройки успешно импортированы!"_q);
									finishAndClose();
								} else {
									_controller->showToast(u"Не удалось прочитать файл настроек"_q);
								}
							}
						});
				} });

				const auto skipR = QRectF(body.center().x() - 80., body.bottom() - 30., 160., 28.);
				QFont sf = p.font();
				sf.setPixelSize(12);
				p.setFont(sf);
				p.setPen(skipR.contains(_mousePos) ? QColor(255, 160, 160) : QColor(180, 180, 195, 175));
				p.drawText(skipR, Qt::AlignCenter, u"Пропустить настройку"_q);
				_hits.push_back({ skipR, [=] { startSkipWarning(); } });
			} else {
				const auto warnR = QRectF(body.x() + 10., body.bottom() - 138., body.width() - 20., 130.);
				p.setPen(QPen(QColor(255, 120, 110, 145), 1.2));
				p.setBrush(QColor(72, 26, 30, 190));
				p.drawRoundedRect(warnR, 16., 16.);

				QFont wf = p.font();
				wf.setPixelSize(12);
				wf.setBold(true);
				p.setFont(wf);
				p.setPen(QColor(255, 214, 210));
				p.drawText(
					QRectF(warnR.x() + 14., warnR.y() + 14., warnR.width() - 28., 46.),
					Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
					u"Пропускать настройку нежелательно — клиент останется на базовых параметрах. Вы уверены?"_q);

				const auto halfW = (warnR.width() - 36.) / 2.;
				const auto backR = QRectF(warnR.x() + 14., warnR.bottom() - 48., halfW, 36.);
				drawPillButton(p, backR, u"Настроить"_q, accent, true);
				_hits.push_back({ backR, [=] {
					_skipWarnOpen = false;
					_skipTimer.cancel();
					goTo(1);
				} });

				const auto confR = QRectF(backR.right() + 8., warnR.bottom() - 48., halfW, 36.);
				const auto locked = (_skipCountdown > 0);
				const auto lbl = locked
					? u"Пропустить ("_q + QString::number(_skipCountdown) + u")"_q
					: u"Всё равно пропустить"_q;
				drawPillButton(p, confR, lbl, QColor(210, 76, 76), !locked, locked);
				if (!locked) {
					_hits.push_back({ confR, [=] { finishAndClose(); } });
				}
			}
			break;
		}
		case 1: { // Style Mode (4 clear mini-app cards)
			const auto curMode = Maw::Glass::Enabled()
				? 0
				: Maw::Glass::BaseMd3Mode()
				? 2
				: (Extera::Md3::Enabled() ? 1 : 3);
			struct ModeDef { const char *name; const char *desc; };
			constexpr std::array<ModeDef, 4> modes = {{
				{ "Glass + MD3E", "Полупрозрачное стекло и размытие" },
				{ "MD3E",         "Тональный Material 3 Expressive" },
				{ "baseMD3",      "Классический мягкий Material 3" },
				{ "Telegram",     "Стандартный строгий стиль Telegram" },
			}};
			const auto gap = 12.;
			const auto cw = (body.width() - gap) / 2.;
			const auto ch = (body.height() - gap) / 2.;
			for (auto i = 0; i < 4; ++i) {
				const auto col = i % 2;
				const auto row = i / 2;
				const auto cr = QRectF(body.x() + col * (cw + gap), body.y() + row * (ch + gap), cw, ch);
				const auto sel = (i == curMode);
				const auto hov = cr.contains(_mousePos);
				p.setPen(sel
					? QPen(brightAccent, 2.2)
					: QPen(QColor(255, 255, 255, hov ? 68 : 26), 1.0));
				p.setBrush(sel
					? QColor(accent.red(), accent.green(), accent.blue(), 55)
					: QColor(255, 255, 255, hov ? 22 : 12));
				p.drawRoundedRect(cr, 16., 16.);

				const auto pv = QRectF(cr.x() + 10., cr.y() + 10., cr.width() - 20., cr.height() - 62.);
				QPainterPath pclip;
				pclip.addRoundedRect(pv, 10., 10.);
				p.save();
				p.setClipPath(pclip);
				// Background
				if (i == 0) {
					QLinearGradient g(pv.topLeft(), pv.bottomRight());
					g.setColorAt(0., Maw::Glass::BlendColors(QColor(34, 30, 52), accent, 0.45));
					g.setColorAt(1., QColor(18, 22, 34));
					p.fillRect(pv, g);
				} else if (i == 1) {
					p.fillRect(pv, style::ComputeMd3Palette(accent, true).surface);
				} else if (i == 2) {
					p.fillRect(pv, QColor(24, 23, 30));
				} else {
					p.fillRect(pv, QColor(14, 22, 33));
				}
				// Left chat list column + right bubbles + compose pill
				const auto colW = pv.width() * 0.38;
				p.setPen(i == 0 ? QPen(QColor(255, 255, 255, 42), 1.) : Qt::NoPen);
				p.setBrush(i == 0
					? QColor(255, 255, 255, 24)
					: i == 1
					? style::ComputeMd3Palette(accent, true).surfaceContainerLow
					: i == 2
					? QColor(34, 33, 42)
					: QColor(23, 33, 43));
				p.drawRoundedRect(QRectF(pv.x() + 5., pv.y() + 5., colW, pv.height() - 10.), i == 3 ? 0. : 8., i == 3 ? 0. : 8.);
				// Mini chat rows in left column
				p.setPen(Qt::NoPen);
				for (auto r = 0; r < 3; ++r) {
					const auto ry = pv.y() + 12. + r * 22.;
					p.setBrush(r == 0 ? QColor(accent.red(), accent.green(), accent.blue(), 120) : QColor(255, 255, 255, 28));
					p.drawRoundedRect(QRectF(pv.x() + 9., ry, colW - 8., 16.), i == 3 ? 3. : 6., i == 3 ? 3. : 6.);
				}
				// Right chat bubbles
				const auto rx = pv.x() + colW + 12.;
				const auto rw = pv.right() - rx - 8.;
				p.setBrush(QColor(255, 255, 255, 34));
				p.drawRoundedRect(QRectF(rx, pv.y() + 12., rw * 0.65, 16.), i == 3 ? 4. : 8., i == 3 ? 4. : 8.);
				p.setBrush(i == 3 ? QColor(43, 82, 120) : QColor(accent.red(), accent.green(), accent.blue(), 175));
				p.drawRoundedRect(QRectF(rx + rw * 0.25, pv.y() + 34., rw * 0.75, 18.), i == 3 ? 4. : 9., i == 3 ? 4. : 9.);
				// Bottom compose bar
				p.setBrush(QColor(255, 255, 255, 28));
				p.drawRoundedRect(QRectF(rx, pv.bottom() - 20., rw, 14.), i == 3 ? 2. : 7., i == 3 ? 2. : 7.);
				p.restore();

				QFont tf = p.font();
				tf.setPixelSize(13);
				tf.setBold(true);
				p.setFont(tf);
				p.setPen(sel ? brightAccent : QColor(246, 246, 252));
				p.drawText(QRectF(cr.x() + 10., pv.bottom() + 6., cr.width() - 20., 18.), Qt::AlignLeft | Qt::AlignVCenter, QString::fromUtf8(modes[i].name));

				QFont sf = p.font();
				sf.setPixelSize(10);
				sf.setBold(false);
				p.setFont(sf);
				p.setPen(QColor(195, 195, 210, 180));
				p.drawText(QRectF(cr.x() + 10., pv.bottom() + 25., cr.width() - 20., 26.), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, QString::fromUtf8(modes[i].desc));

				_hits.push_back({ cr, [=] {
					const auto md3On = (i != 3);
					Extera::Config::Instance().setBool(u"maw_glass"_q, i == 0);
					Extera::Config::Instance().setBool(u"maw_base_md3"_q, i == 2);
					Extera::Config::Instance().setBool(u"md3"_q, md3On);
					Extera::Config::Instance().setBool(u"md3_rounded_selection"_q, md3On);
					Extera::Config::Instance().setBool(u"md3_floating_field"_q, md3On);
					Extera::Config::Instance().setBool(u"md3_expressive"_q, md3On);
					anim::SetExpressive(md3On);
					style::SetMd3Floating(md3On);
					style::SetMd3Grouped(md3On && Extera::Bool(u"md3_grouped"_q));
					Maw::Glass::SyncMd3Palette();
					Maw::Glass::InvalidateCache();
					RepaintAllWindows();
					update();
				} });
			}
			break;
		}
		case 2: { // 21 Real MP4 Live Video Wallpapers from Mixkit + Off tile + Custom MP4 button
			const auto gridArea = QRectF(body.x(), body.y(), body.width(), body.height() - 48.);
			const auto total = Maw::LiveWallpapers::Count() + 1; // 0 = Off, 1..21 = real MP4s
			const auto cols = 3;
			const auto gap = 8.;
			const auto cellW = (gridArea.width() - gap * (cols - 1)) / cols;
			const auto cellH = 88.;
			const auto rows = (total + cols - 1) / cols;
			const auto contentH = rows * cellH + std::max(0, rows - 1) * gap;
			_wallMaxScroll = std::max(0., contentH - gridArea.height());
			_wallScrollY = std::clamp(_wallScrollY, 0., _wallMaxScroll);

			const auto videoOn = Maw::VideoBg::Enabled();
			p.save();
			p.setClipRect(gridArea);
			for (auto idx = 0; idx < total; ++idx) {
				const auto col = idx % cols;
				const auto row = idx / cols;
				const auto cr = QRectF(
					gridArea.x() + col * (cellW + gap),
					gridArea.y() + row * (cellH + gap) - _wallScrollY,
					cellW,
					cellH);
				if (cr.bottom() < gridArea.top() - 4. || cr.top() > gridArea.bottom() + 4.) {
					continue;
				}
				const auto sel = (idx == 0) ? !videoOn : (videoOn && _selectedWallpaper == idx);
				const auto loading = (idx > 0 && _downloadingWallpaper == idx);
				QPainterPath clip;
				clip.addRoundedRect(cr, 12., 12.);
				p.save();
				p.setClipPath(clip);

				if (idx == 0) {
					p.fillRect(cr, QColor(30, 28, 38));
					p.setPen(QColor(215, 215, 228));
					QFont nf = p.font();
					nf.setPixelSize(11);
					nf.setBold(true);
					p.setFont(nf);
					p.drawText(cr, Qt::AlignCenter, u"Выключить\nвидео-обои"_q);
				} else {
					const auto guard = QPointer<OnboardingOverlay>(this);
					const auto targetSize = QSize(int(std::ceil(cellW)), int(std::ceil(cellH)));
					if (_thumbCacheSize != targetSize) {
						_thumbCache.clear();
						_thumbCacheSize = targetSize;
					}
					auto it = _thumbCache.find(idx);
					if (it == _thumbCache.end()) {
						const auto thumb = Maw::LiveWallpapers::Thumbnail(idx, [=] {
							if (guard) {
								guard->update();
							}
						});
						if (!thumb.isNull()) {
							const auto ratio = style::DevicePixelRatio();
							auto scaled = thumb.scaled(
								targetSize * ratio,
								Qt::KeepAspectRatioByExpanding,
								Qt::SmoothTransformation);
							const auto cropX = std::max(0, (scaled.width() - targetSize.width() * ratio) / 2);
							const auto cropY = std::max(0, (scaled.height() - targetSize.height() * ratio) / 2);
							scaled = scaled.copy(cropX, cropY, targetSize.width() * ratio, targetSize.height() * ratio);
							scaled.setDevicePixelRatio(ratio);
							it = _thumbCache.emplace(idx, QPixmap::fromImage(std::move(scaled))).first;
						}
					}
					if (it != _thumbCache.end() && !it->second.isNull()) {
						p.drawPixmap(cr.topLeft(), it->second);
					} else {
						p.fillRect(cr, QColor(32, 30, 42));
						p.setPen(QColor(180, 180, 200, 140));
						QFont lf = p.font();
						lf.setPixelSize(10);
						p.setFont(lf);
						p.drawText(cr, Qt::AlignCenter, u"Загрузка..."_q);
					}

					// MP4 badge in top-right corner
					const auto bRect = QRectF(cr.right() - 42., cr.top() + 5., 37., 15.);
					p.setPen(Qt::NoPen);
					p.setBrush(QColor(0, 0, 0, 155));
					p.drawRoundedRect(bRect, 7.5, 7.5);
					QFont bf = p.font();
					bf.setPixelSize(8);
					bf.setBold(true);
					p.setFont(bf);
					p.setPen(QColor(255, 255, 255, 235));
					p.drawText(bRect, Qt::AlignCenter, u"▶ MP4"_q);

					QLinearGradient sc(cr.left(), cr.bottom() - 28., cr.left(), cr.bottom());
					sc.setColorAt(0., QColor(0, 0, 0, 0));
					sc.setColorAt(1., QColor(0, 0, 0, 205));
					p.fillRect(QRectF(cr.x(), cr.bottom() - 28., cr.width(), 28.), sc);

					QFont nf = p.font();
					nf.setPixelSize(10);
					nf.setBold(true);
					p.setFont(nf);
					p.setPen(QColor(255, 255, 255, 240));
					p.drawText(
						QRectF(cr.x() + 6., cr.bottom() - 20., cr.width() - 12., 16.),
						Qt::AlignLeft | Qt::AlignVCenter,
						loading
							? u"Скачивание MP4..."_q
							: QFontMetrics(nf).elidedText(Maw::LiveWallpapers::Name(idx), Qt::ElideRight, int(cr.width() - 12.)));
				}
				p.restore();

				p.setPen(sel
					? QPen(brightAccent, 2.4)
					: QPen(QColor(255, 255, 255, cr.contains(_mousePos) ? 95 : 28), 1.0));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(cr.adjusted(0.5, 0.5, -0.5, -0.5), 12., 12.);

				const auto hitR = cr.intersected(gridArea);
				if (!hitR.isEmpty()) {
					_hits.push_back({ hitR, [=] {
						if (idx == 0) {
							_selectedWallpaper = 0;
							_downloadingWallpaper = 0;
							Extera::Config::Instance().setBool(u"maw_video_bg_enabled"_q, false);
							Maw::VideoBg::Reload();
							Maw::Glass::InvalidateCache();
							RepaintAllWindows();
							update();
							return;
						}
						_downloadingWallpaper = idx;
						update();
						const auto guard = QPointer<OnboardingOverlay>(this);
						Maw::LiveWallpapers::DownloadVideo(idx, [=](QString mp4Path) {
							if (!guard) return;
							guard->_downloadingWallpaper = 0;
							if (!mp4Path.isEmpty()) {
								guard->_selectedWallpaper = idx;
								Extera::Config::Instance().setString(u"maw_video_bg_path"_q, mp4Path);
								Extera::Config::Instance().setBool(u"maw_video_bg_enabled"_q, true);
								Maw::VideoBg::Reload();
								Maw::Glass::InvalidateCache();
								RepaintAllWindows();
								guard->_controller->showToast(u"Живые видео-обои включены: "_q + Maw::LiveWallpapers::Name(idx));
							} else {
								guard->_controller->showToast(u"Не удалось скачать видео-обои"_q);
							}
							guard->update();
						});
					} });
				}
			}
			p.restore();

			if (_wallMaxScroll > 1.) {
				const auto barH = std::max(28., gridArea.height() * (gridArea.height() / contentH));
				const auto barY = gridArea.top() + (_wallScrollY / _wallMaxScroll) * (gridArea.height() - barH);
				p.setPen(Qt::NoPen);
				p.setBrush(QColor(255, 255, 255, 80));
				p.drawRoundedRect(QRectF(gridArea.right() - 4., barY, 3.5, barH), 1.8, 1.8);
			}

			const auto vidR = QRectF(body.x(), body.bottom() - 38., body.width(), 38.);
			drawPillButton(p, vidR, u"Выбрать своё видео (.mp4) / Настройки..."_q, accent, false);
			_hits.push_back({ vidR, [=] {
				openSubDialog([=] { Maw::VideoBg::ShowSettingsBox(_controller); });
			} });
			break;
		}
		case 3: { // Accent Color
			const auto pv = QRectF(body.x(), body.y() + 8., body.width(), 146.);
			p.setPen(QPen(QColor(255, 255, 255, 26), 1.0));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			p.setPen(Qt::NoPen);
			p.setBrush(QColor(44, 42, 54));
			p.drawRoundedRect(QRectF(pv.x() + 16., pv.y() + 18., pv.width() * 0.54, 38.), 15., 15.);
			p.setBrush(QColor(220, 220, 232, 165));
			p.drawRoundedRect(QRectF(pv.x() + 28., pv.y() + 33., pv.width() * 0.36, 7.), 3.5, 3.5);

			p.setBrush(accent);
			p.drawRoundedRect(QRectF(pv.right() - pv.width() * 0.58 - 16., pv.y() + 72., pv.width() * 0.58, 48.), 15., 15.);
			p.setBrush(QColor(255, 255, 255, 225));
			p.drawRoundedRect(QRectF(pv.right() - pv.width() * 0.50 - 16., pv.y() + 88., pv.width() * 0.40, 7.), 3.5, 3.5);
			p.setBrush(QColor(255, 255, 255, 135));
			p.drawRoundedRect(QRectF(pv.right() - pv.width() * 0.34 - 16., pv.y() + 102., pv.width() * 0.24, 5.), 2.5, 2.5);

			static const std::array<QString, 6> presets = {
				u"#9B72CF"_q,
				u"#E08E6D"_q,
				u"#D8839B"_q,
				u"#6FA996"_q,
				u"#6AA3D8"_q,
				u"#A6979C"_q,
			};
			const auto currentHex = Extera::String(u"maw_accent_color"_q).toUpper();
			const auto total = int(presets.size()) + 1;
			const auto swY = pv.bottom() + 56.;
			const auto stepW = body.width() / std::max(1, total);
			auto matched = false;
			for (auto i = 0; i < int(presets.size()); ++i) {
				const auto cx = body.x() + i * stepW + stepW / 2.;
				const auto hex = presets[i];
				const auto sel = (hex.toUpper() == currentHex);
				if (sel) matched = true;
				const auto rad = sel ? 22. : 17.;
				p.setPen(sel ? QPen(QColor(255, 255, 255), 3.) : Qt::NoPen);
				p.setBrush(QColor(hex));
				p.drawEllipse(QPointF(cx, swY), rad, rad);
				_hits.push_back({ QRectF(cx - 24., swY - 24., 48., 48.), [=] {
					Extera::Config::Instance().setString(u"maw_accent_color"_q, hex);
					Maw::Glass::SyncMd3Palette();
					Maw::Glass::InvalidateCache();
					RepaintAllWindows();
					update();
				} });
			}
			{
				const auto cx = body.x() + int(presets.size()) * stepW + stepW / 2.;
				const auto rad = !matched ? 22. : 17.;
				QConicalGradient rb(QPointF(cx, swY), 0.);
				rb.setColorAt(0.0, QColor(255, 90, 95));
				rb.setColorAt(0.2, QColor(255, 195, 80));
				rb.setColorAt(0.4, QColor(115, 225, 145));
				rb.setColorAt(0.6, QColor(90, 185, 255));
				rb.setColorAt(0.8, QColor(185, 120, 255));
				rb.setColorAt(1.0, QColor(255, 90, 95));
				p.setPen(!matched ? QPen(QColor(255, 255, 255), 3.) : Qt::NoPen);
				p.setBrush(rb);
				p.drawEllipse(QPointF(cx, swY), rad, rad);
				p.setPen(QPen(QColor(255, 255, 255), 2., Qt::SolidLine, Qt::RoundCap));
				p.drawLine(QPointF(cx - 5., swY), QPointF(cx + 5., swY));
				p.drawLine(QPointF(cx, swY - 5.), QPointF(cx, swY + 5.));
				_hits.push_back({ QRectF(cx - 24., swY - 24., 48., 48.), [=] {
					const auto chosen = QColorDialog::getColor(accent, this, u"Выбор акцентного цвета"_q);
					if (chosen.isValid()) {
						Extera::Config::Instance().setString(u"maw_accent_color"_q, chosen.name(QColor::HexRgb).toUpper());
						Maw::Glass::SyncMd3Palette();
						Maw::Glass::InvalidateCache();
						RepaintAllWindows();
						update();
					}
				} });
			}

			QFont hf = p.font();
			hf.setPixelSize(13);
			p.setFont(hf);
			p.setPen(QColor(210, 210, 225, 195));
			p.drawText(QRectF(body.x(), swY + 38., body.width(), 24.), Qt::AlignCenter,
				u"Выбранный цвет: "_q + accent.name(QColor::HexRgb).toUpper());
			break;
		}
		case 4: { // Interface Scale (REAL cSetConfigScale + Local::writeSettings + Restart button!)
			const auto curScale = cConfigScale();
			constexpr std::array<int, 7> scales = { style::kScaleAuto, 100, 110, 125, 150, 175, 200 };
			const auto effective = (curScale == style::kScaleAuto) ? 100 : curScale;
			const auto mul = std::clamp(effective / 100., 0.85, 1.65);

			const auto pv = QRectF(body.x(), body.y() + 4., body.width(), 144.);
			p.setPen(QPen(QColor(255, 255, 255, 26), 1.0));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			const auto av = 28. * mul;
			p.setPen(Qt::NoPen);
			p.setBrush(accent);
			p.drawRoundedRect(QRectF(pv.x() + 18., pv.center().y() - av / 2., av, av), av * 0.28, av * 0.28);
			QFont pf = p.font();
			pf.setPixelSize(int(std::round(13 * mul)));
			pf.setBold(true);
			p.setFont(pf);
			p.setPen(QColor(246, 246, 252));
			p.drawText(QRectF(pv.x() + 28. + av, pv.center().y() - 24., pv.width() - av - 42., 28.),
				Qt::AlignLeft | Qt::AlignVCenter,
				u"Пример размера текста"_q);
			QFont psf = p.font();
			psf.setPixelSize(int(std::round(10.5 * mul)));
			psf.setBold(false);
			p.setFont(psf);
			p.setPen(QColor(195, 195, 210, 185));
			p.drawText(QRectF(pv.x() + 28. + av, pv.center().y() + 6., pv.width() - av - 42., 22.),
				Qt::AlignLeft | Qt::AlignVCenter,
				curScale == style::kScaleAuto ? u"Автоматический масштаб"_q : (QString::number(curScale) + u"%"_q));

			const auto gap = 8.;
			const auto chipW = (body.width() - gap * 3.) / 4.;
			for (auto i = 0; i < int(scales.size()); ++i) {
				const auto col = i % 4;
				const auto row = i / 4;
				const auto cr = QRectF(body.x() + col * (chipW + gap), pv.bottom() + 16. + row * 48., chipW, 38.);
				const auto sc = scales[i];
				drawPillButton(p, cr, sc == style::kScaleAuto ? u"Авто"_q : (QString::number(sc) + u"%"_q), accent, curScale == sc);
				_hits.push_back({ cr, [=] {
					cSetConfigScale(sc);
					Local::writeSettings();
					update();
				} });
			}

			if (cEvalScale(curScale) != cEvalScale(_initialScale)) {
				const auto applyR = QRectF(body.x(), body.bottom() - 44., body.width(), 42.);
				drawPillButton(p, applyR, u"Применить масштаб (перезапуск MawGram)"_q, accent, true);
				_hits.push_back({ applyR, [=] {
					Local::writeSettings();
					Extera::Config::Instance().saveNow();
					Core::Restart();
				} });
			} else {
				QFont nf = p.font();
				nf.setPixelSize(11);
				p.setFont(nf);
				p.setPen(QColor(190, 190, 205, 165));
				p.drawText(QRectF(body.x(), body.bottom() - 34., body.width(), 24.), Qt::AlignCenter,
					u"Новый масштаб применится после перезапуска клиента"_q);
			}
			break;
		}
		case 5: { // Avatar Shape (9 shapes with official MawGram logo, rotation OFF by default)
			const auto cur = Maw::Glass::AvatarShape();
			const auto rot = Maw::Glass::AvatarRotate();
			const auto logo = MawLogoImage();
			constexpr std::array<const char*, 9> names = {
				"Круг", "Скругл.", "Квадрат", "Печенье", "Клевер", "Вспышка", "Солнце", "5-угол.", "6-угол."
			};
			const auto cols = 3;
			const auto gap = 8.;
			const auto cellW = (body.width() - gap * 2.) / cols;
			const auto cellH = 82.;
			for (auto i = 0; i < 9; ++i) {
				const auto col = i % cols;
				const auto row = i / cols;
				const auto cr = QRectF(body.x() + col * (cellW + gap), body.y() + row * (cellH + gap), cellW, cellH);
				const auto sel = (i == cur);
				p.setPen(sel ? QPen(brightAccent, 2.2) : QPen(QColor(255, 255, 255, cr.contains(_mousePos) ? 68 : 26), 1.));
				p.setBrush(sel ? QColor(accent.red(), accent.green(), accent.blue(), 55) : QColor(255, 255, 255, 12));
				p.drawRoundedRect(cr, 14., 14.);

				const auto avR = QRectF(cr.center().x() - 22., cr.y() + 8., 44., 44.);
				const auto shapePath = Maw::Glass::AvatarShapePath(avR, i, false);
				p.save();
				p.setClipPath(shapePath);
				p.setBrush(accent);
				p.drawRect(avR);
				if (!logo.isNull()) {
					p.drawImage(avR, logo);
				}
				p.restore();
				p.setPen(QPen(sel ? brightAccent : QColor(255, 255, 255, 65), 1.3));
				p.setBrush(Qt::NoBrush);
				p.drawPath(shapePath);

				QFont nf = p.font();
				nf.setPixelSize(11);
				nf.setBold(sel);
				p.setFont(nf);
				p.setPen(sel ? brightAccent : QColor(228, 228, 238));
				p.drawText(QRectF(cr.x(), avR.bottom() + 4., cr.width(), 18.), Qt::AlignCenter, QString::fromUtf8(names[i]));

				_hits.push_back({ cr, [=] {
					Extera::Config::Instance().setInt(u"maw_avatar_shape"_q, i);
					Ui::SetUserpicShape(i, Maw::Glass::AvatarRotate());
					RepaintAllWindows();
					update();
				} });
			}

			drawToggleRow(
				p,
				QRectF(body.x(), body.bottom() - 48., body.width(), 46.),
				u"Вращение фигурных аватарок"_q,
				QString(),
				rot,
				accent,
				[=] {
					const auto next = !Maw::Glass::AvatarRotate();
					Extera::Config::Instance().setBool(u"maw_avatar_rotate"_q, next);
					Ui::SetUserpicShape(Maw::Glass::AvatarShape(), next);
					RepaintAllWindows();
					update();
				});
			break;
		}
		case 6: { // App Icon Picker
			const auto &variants = Extera::AppIcon::Variants();
			const auto square = Extera::Bool(u"app_icon_square"_q);
			if (_appIcons.empty() || square != _appIconSquareCache) {
				rebuildAppIcons();
			}
			const auto curId = Extera::String(u"app_icon"_q);
			const auto gridArea = QRectF(body.x(), body.y(), body.width(), body.height() - 56.);
			const auto cols = 4;
			const auto gap = 8.;
			const auto cellW = (gridArea.width() - gap * (cols - 1)) / cols;
			const auto cellH = 82.;
			const auto rows = (int(variants.size()) + cols - 1) / cols;
			const auto contentH = rows * cellH + std::max(0, rows - 1) * gap;
			_iconMaxScroll = std::max(0., contentH - gridArea.height());
			_iconScrollY = std::clamp(_iconScrollY, 0., _iconMaxScroll);

			p.save();
			p.setClipRect(gridArea);
			for (auto i = 0; i < int(variants.size()); ++i) {
				const auto col = i % cols;
				const auto row = i / cols;
				const auto cr = QRectF(
					gridArea.x() + col * (cellW + gap),
					gridArea.y() + row * (cellH + gap) - _iconScrollY,
					cellW,
					cellH);
				if (cr.bottom() < gridArea.top() - 4. || cr.top() > gridArea.bottom() + 4.) {
					continue;
				}
				const auto sel = (variants[i].id == curId) || (curId.isEmpty() && i == 0);
				p.setPen(sel ? QPen(brightAccent, 2.2) : QPen(QColor(255, 255, 255, cr.contains(_mousePos) ? 68 : 24), 1.));
				p.setBrush(sel ? QColor(accent.red(), accent.green(), accent.blue(), 50) : QColor(255, 255, 255, 10));
				p.drawRoundedRect(cr, 14., 14.);

				const auto ir = QRectF(cr.center().x() - 22., cr.y() + 8., 44., 44.);
				if (i < int(_appIcons.size())) {
					p.drawImage(ir, _appIcons[i]);
				}
				QFont nf = p.font();
				nf.setPixelSize(10);
				nf.setBold(sel);
				p.setFont(nf);
				p.setPen(sel ? brightAccent : QColor(225, 225, 235));
				p.drawText(QRectF(cr.x() + 4., ir.bottom() + 6., cr.width() - 8., 16.),
					Qt::AlignCenter,
					QFontMetrics(nf).elidedText(Extera::AppIcon::Title(variants[i]), Qt::ElideRight, int(cr.width() - 8.)));

				const auto hitR = cr.intersected(gridArea);
				if (!hitR.isEmpty()) {
					_hits.push_back({ hitR, [=] {
						Extera::Config::Instance().setString(u"app_icon"_q, variants[i].id);
						Extera::AppIcon::Apply();
						update();
					} });
				}
			}
			p.restore();

			drawToggleRow(
				p,
				QRectF(body.x(), body.bottom() - 46., body.width(), 44.),
				u"Квадратная иконка приложения"_q,
				QString(),
				square,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"app_icon_square"_q, !square);
					Extera::AppIcon::Apply();
					rebuildAppIcons();
					update();
				});
			break;
		}
		case 7: { // Typing Animation (REAL keys: maw_typing_anim, maw_typing_style, maw_typing_smooth_caret)
			const auto enabled = Maw::TypingAnim::Enabled();
			const auto styleIdx = Maw::TypingAnim::Style();
			const auto smoothCaret = Maw::TypingAnim::SmoothCaret();

			const auto pv = QRectF(body.x(), body.y(), body.width(), 110.);
			p.setPen(QPen(QColor(255, 255, 255, 28), 1.));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			const auto field = QRectF(pv.x() + 20., pv.center().y() - 20., pv.width() - 40., 40.);
			p.setPen(QPen(QColor(255, 255, 255, 34), 1.));
			p.setBrush(QColor(38, 36, 48));
			p.drawRoundedRect(field, 20., 20.);

			const auto sample = u"Привет, MawGram!"_q;
			const auto chars = enabled ? (1 + int(std::fmod(t * 5.0, int(sample.size()) + 4))) : int(sample.size());
			const auto shown = sample.left(std::min<int>(int(sample.size()), chars));
			QFont tf = p.font();
			tf.setPixelSize(14);
			p.setFont(tf);
			p.setPen(QColor(246, 246, 252));
			p.drawText(QRectF(field.x() + 18., field.y(), field.width() - 36., field.height()), Qt::AlignLeft | Qt::AlignVCenter, shown);

			const auto caretX = field.x() + 18. + QFontMetrics(tf).horizontalAdvance(shown) + 2.;
			p.setPen(Qt::NoPen);
			p.setBrush(brightAccent);
			p.drawRoundedRect(QRectF(caretX, field.y() + 10., 2.5, 20.), 1.2, 1.2);
			if (enabled) {
				for (auto s = 0; s < 6; ++s) {
					const auto phase = std::fmod(t * 2.4 + s * 0.19, 1.0);
					const auto ang = s * 1.15 - 0.8;
					const auto px = caretX + std::cos(ang) * (6. + phase * 24.);
					const auto py = field.center().y() + std::sin(ang) * (6. + phase * 22.);
					auto sc = brightAccent;
					sc.setAlphaF(std::max(0., (1. - phase) * 0.9));
					p.setBrush(sc);
					p.drawEllipse(QPointF(px, py), 2.8 * (1. - phase * 0.4), 2.8 * (1. - phase * 0.4));
				}
			}

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 12., body.width(), 52.),
				u"Анимация при вводе текста"_q,
				u"Частицы и визуальные эффекты при наборе"_q,
				enabled,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_typing_anim"_q, !enabled);
					if (!enabled) ensureAnimating();
					update();
				});

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 72., body.width(), 44.),
				u"Плавный скользящий курсор"_q,
				QString(),
				smoothCaret,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_typing_smooth_caret"_q, !smoothCaret);
					update();
				});

			constexpr std::array<const char*, 4> styles = { "Искры", "Взрыв", "Конфетти", "Неон" };
			const auto gap = 8.;
			const auto sw = (body.width() - gap * 3.) / 4.;
			for (auto i = 0; i < 4; ++i) {
				const auto sr = QRectF(body.x() + i * (sw + gap), pv.bottom() + 126., sw, 38.);
				drawPillButton(p, sr, QString::fromUtf8(styles[i]), accent, styleIdx == i);
				_hits.push_back({ sr, [=] {
					Extera::Config::Instance().setInt(u"maw_typing_style"_q, i);
					update();
				} });
			}

			const auto moreR = QRectF(body.x(), body.bottom() - 40., body.width(), 38.);
			drawPillButton(p, moreR, u"Подробные настройки анимации..."_q, accent, false);
			_hits.push_back({ moreR, [=] {
				openSubDialog([=] { Maw::TypingAnim::ShowSettingsBox(_controller); });
			} });
			break;
		}
		case 8: { // UI Animations (Master toggle, mode, speed, hover, messages & splash)
			const auto animOn = Extera::Bool(u"maw_anim_enabled"_q);
			const auto animIntensity = animOn ? std::clamp(Extera::Int(u"maw_anim_intensity"_q), 0, 2) : 0;
			const auto animSpeed = std::clamp(Extera::Int(u"maw_anim_speed"_q), 50, 180);
			const auto animHover = Extera::Bool(u"maw_anim_hover"_q);
			const auto animMsgs = Extera::Bool(u"maw_anim_messages"_q);
			const auto animSplash = Extera::Bool(u"maw_anim_splash"_q);

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 2., body.width(), 50.),
				u"Анимации интерфейса MawGram"_q,
				u"Плавные переходы, пружины и микро-отклики"_q,
				animOn,
				accent,
				[=] {
					const auto next = !animOn;
					Extera::Config::Instance().setBool(u"maw_anim_enabled"_q, next);
					if (next && Extera::Int(u"maw_anim_intensity"_q) <= 0) {
						Extera::Config::Instance().setInt(u"maw_anim_intensity"_q, 2);
					}
					Maw::Glass::SyncMd3Palette();
					update();
				});

			QFont lf = p.font();
			lf.setPixelSize(12);
			lf.setBold(true);
			p.setFont(lf);
			p.setPen(QColor(215, 215, 230));
			p.drawText(QRectF(body.x(), body.y() + 62., body.width(), 18.), Qt::AlignLeft | Qt::AlignVCenter,
				u"Режим анимаций"_q);

			const auto gap = 8.;
			constexpr std::array<const char*, 3> modes = { "Выкл", "Плавно", "Expressive" };
			const auto mw = (body.width() - gap * 2.) / 3.;
			for (auto i = 0; i < 3; ++i) {
				const auto mr = QRectF(body.x() + i * (mw + gap), body.y() + 84., mw, 36.);
				drawPillButton(p, mr, QString::fromUtf8(modes[i]), accent, animIntensity == i);
				_hits.push_back({ mr, [=] {
					Extera::Config::Instance().setBool(u"maw_anim_enabled"_q, i > 0);
					if (i > 0) {
						Extera::Config::Instance().setInt(u"maw_anim_intensity"_q, i);
					}
					Maw::Glass::SyncMd3Palette();
					update();
				} });
			}

			p.setFont(lf);
			p.setPen(QColor(215, 215, 230));
			p.drawText(QRectF(body.x(), body.y() + 130., body.width(), 18.), Qt::AlignLeft | Qt::AlignVCenter,
				u"Скорость анимаций: "_q + QString::number(animSpeed) + u"%"_q);

			constexpr std::array<int, 4> speedVals = { 75, 100, 130, 160 };
			constexpr std::array<const char*, 4> speedLabels = { "75%", "100%", "130%", "160%" };
			const auto sw = (body.width() - gap * 3.) / 4.;
			for (auto i = 0; i < 4; ++i) {
				const auto sr = QRectF(body.x() + i * (sw + gap), body.y() + 152., sw, 34.);
				drawPillButton(p, sr, QString::fromUtf8(speedLabels[i]), accent, std::abs(animSpeed - speedVals[i]) <= 12);
				_hits.push_back({ sr, [=] {
					Extera::Config::Instance().setInt(u"maw_anim_speed"_q, speedVals[i]);
					Maw::Glass::SyncMd3Palette();
					update();
				} });
			}

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 196., body.width(), 42.),
				u"Анимации при наведении"_q,
				QString(),
				animHover,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_anim_hover"_q, !animHover);
					Maw::Glass::SyncMd3Palette();
					update();
				});

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 244., body.width(), 42.),
				u"Анимация появления сообщений"_q,
				QString(),
				animMsgs,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_anim_messages"_q, !animMsgs);
					Maw::Glass::SyncMd3Palette();
					update();
				});

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 292., body.width(), 42.),
				u"Анимация запуска MawGram"_q,
				QString(),
				animSplash,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_anim_splash"_q, !animSplash);
					Maw::Glass::SyncMd3Palette();
					update();
				});
			break;
		}
		case 9: { // Real 60/120/144/240 FPS + Message Bubble Opacity + Panel Opacity + Smooth Scroll
			const auto animFps = std::clamp(Extera::Int(u"maw_anim_fps"_q), 30, 240);
			const auto bubbleOp = std::clamp(Extera::Int(u"maw_glass_bubble_opacity"_q), 20, 95);
			const auto panelOp = std::clamp(Extera::Int(u"maw_glass_opacity"_q), 15, 85);
			const auto smooth = Extera::Bool(u"smooth_scroll"_q);

			QFont lf = p.font();
			lf.setPixelSize(12);
			lf.setBold(true);
			p.setFont(lf);
			p.setPen(QColor(215, 215, 230));
			p.drawText(QRectF(body.x(), body.y() + 4., body.width(), 18.), Qt::AlignLeft | Qt::AlignVCenter,
				u"Частота кадров анимаций (FPS): "_q + QString::number(animFps) + u" FPS"_q);

			constexpr std::array<int, 4> fpsOpts = { 60, 120, 144, 240 };
			const auto gap = 8.;
			const auto fw = (body.width() - gap * 3.) / 4.;
			for (auto i = 0; i < 4; ++i) {
				const auto fr = QRectF(body.x() + i * (fw + gap), body.y() + 28., fw, 38.);
				drawPillButton(p, fr, QString::number(fpsOpts[i]) + u" FPS"_q, accent, animFps == fpsOpts[i]);
				_hits.push_back({ fr, [=] {
					Extera::Config::Instance().setInt(u"maw_anim_fps"_q, fpsOpts[i]);
					Maw::Glass::SyncMd3Palette();
					update();
				} });
			}

			p.setFont(lf);
			p.setPen(QColor(215, 215, 230));
			p.drawText(QRectF(body.x(), body.y() + 82., body.width(), 18.), Qt::AlignLeft | Qt::AlignVCenter,
				u"Прозрачность сообщений (пузырей): "_q + QString::number(bubbleOp) + u"%"_q);

			constexpr std::array<int, 5> bOpts = { 25, 40, 55, 75, 95 };
			const auto bw5 = (body.width() - gap * 4.) / 5.;
			for (auto i = 0; i < 5; ++i) {
				const auto br = QRectF(body.x() + i * (bw5 + gap), body.y() + 106., bw5, 36.);
				drawPillButton(p, br, QString::number(bOpts[i]) + u"%"_q, accent, std::abs(bubbleOp - bOpts[i]) <= 7);
				_hits.push_back({ br, [=] {
					Extera::Config::Instance().setInt(u"maw_glass_bubble_opacity"_q, bOpts[i]);
					Maw::Glass::InvalidateCache();
					RepaintAllWindows();
					update();
				} });
			}

			p.setFont(lf);
			p.setPen(QColor(215, 215, 230));
			p.drawText(QRectF(body.x(), body.y() + 158., body.width(), 18.), Qt::AlignLeft | Qt::AlignVCenter,
				u"Прозрачность панелей (стекла): "_q + QString::number(panelOp) + u"%"_q);

			constexpr std::array<int, 4> pOpts = { 20, 35, 50, 70 };
			for (auto i = 0; i < 4; ++i) {
				const auto pr = QRectF(body.x() + i * (fw + gap), body.y() + 182., fw, 36.);
				drawPillButton(p, pr, QString::number(pOpts[i]) + u"%"_q, accent, std::abs(panelOp - pOpts[i]) <= 7);
				_hits.push_back({ pr, [=] {
					Extera::Config::Instance().setInt(u"maw_glass_opacity"_q, pOpts[i]);
					Maw::Glass::InvalidateCache();
					RepaintAllWindows();
					update();
				} });
			}

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 236., body.width(), 54.),
				u"Плавная прокрутка чатов"_q,
				u"Мягкий инерционный скролл в списках и сообщениях"_q,
				smooth,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"smooth_scroll"_q, !smooth);
					update();
				});
			break;
		}
		case 10: { // UI Bass Sounds (off by default, per-action toggles + volume)
			const auto enabled = Extera::Bool(u"maw_bass_sounds"_q);
			const auto vol = std::clamp(Extera::Int(u"maw_bass_volume"_q), 0, 100);

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 2., body.width(), 56.),
				u"Звуки интерфейса"_q,
				u"По умолчанию выключены — включите и выберите нужные действия"_q,
				enabled,
				accent,
				[=] {
					const auto next = !enabled;
					Extera::Config::Instance().setBool(u"maw_bass_sounds"_q, next);
					if (next) {
						Maw::Bass::Play(Maw::Bass::Sound::Switch);
					}
					update();
				});

			QFont lf = p.font();
			lf.setPixelSize(12);
			lf.setBold(true);
			p.setFont(lf);
			p.setPen(enabled ? QColor(215, 215, 230) : QColor(145, 145, 165));
			p.drawText(
				QRectF(body.x(), body.y() + 72., body.width(), 18.),
				Qt::AlignLeft | Qt::AlignVCenter,
				u"При каких действиях играть звук:"_q);

			struct SoundOpt {
				const char *key;
				const char *label;
				Maw::Bass::Sound sound;
			};
			constexpr std::array<SoundOpt, 6> soundOpts = {{
				{ "maw_bass_sound_scroll", "Прокрутка",     Maw::Bass::Sound::Scroll },
				{ "maw_bass_sound_click",  "Клики",         Maw::Bass::Sound::Click },
				{ "maw_bass_sound_send",   "Отправка",      Maw::Bass::Sound::Send },
				{ "maw_bass_sound_switch", "Переключатели", Maw::Bass::Sound::Switch },
				{ "maw_bass_sound_open",   "Открытие",      Maw::Bass::Sound::Open },
				{ "maw_bass_sound_back",   "Назад (Esc)",   Maw::Bass::Sound::Back },
			}};
			const auto gap = 8.;
			const auto cw = (body.width() - gap * 2.) / 3.;
			p.save();
			if (!enabled) {
				p.setOpacity(0.5);
			}
			for (auto i = 0; i < 6; ++i) {
				const auto col = i % 3;
				const auto row = i / 3;
				const auto key = QString::fromLatin1(soundOpts[i].key);
				const auto on = Extera::Bool(key);
				const auto sr = QRectF(
					body.x() + col * (cw + gap),
					body.y() + 96. + row * 48.,
					cw,
					40.);
				drawPillButton(
					p,
					sr,
					QString::fromUtf8(soundOpts[i].label),
					accent,
					on);
				const auto snd = soundOpts[i].sound;
				_hits.push_back({ sr, [=] {
					const auto next = !on;
					Extera::Config::Instance().setBool(key, next);
					if (next && Extera::Bool(u"maw_bass_sounds"_q)) {
						Maw::Bass::Play(snd);
					}
					update();
				} });
			}

			p.setFont(lf);
			p.setPen(enabled ? QColor(215, 215, 230) : QColor(145, 145, 165));
			p.drawText(
				QRectF(body.x(), body.y() + 206., body.width(), 18.),
				Qt::AlignLeft | Qt::AlignVCenter,
				u"Громкость звуков: "_q + QString::number(vol) + u"%"_q);

			constexpr std::array<int, 4> volOpts = { 30, 50, 70, 100 };
			const auto vw = (body.width() - gap * 3.) / 4.;
			for (auto i = 0; i < 4; ++i) {
				const auto vr = QRectF(body.x() + i * (vw + gap), body.y() + 230., vw, 38.);
				drawPillButton(
					p,
					vr,
					QString::number(volOpts[i]) + u"%"_q,
					accent,
					std::abs(vol - volOpts[i]) <= 10);
				_hits.push_back({ vr, [=] {
					Extera::Config::Instance().setInt(u"maw_bass_volume"_q, volOpts[i]);
					if (Extera::Bool(u"maw_bass_sounds"_q)) {
						Maw::Bass::Play(Maw::Bass::Sound::Click);
					}
					update();
				} });
			}
			p.restore();
			break;
		}
		case 11: { // Side Rail (with Z-order fix!)
			const auto pos = Maw::SideRail::NavPosition();
			const auto compact = Maw::SideRail::Compact();

			const auto pv = QRectF(body.x(), body.y(), body.width(), 120.);
			p.setPen(QPen(QColor(255, 255, 255, 26), 1.));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			const auto rail = QRectF(pv.x() + 14., pv.y() + 10., 32., pv.height() - 20.);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 255, 255, 20));
			p.drawRoundedRect(rail, 10., 10.);
			if (pos != 2) {
				const auto startY = (pos == 1) ? (rail.bottom() - 44.) : (rail.top() + 8.);
				p.setBrush(accent);
				p.drawRoundedRect(QRectF(rail.x() + 6., startY, 20., 17.), 5., 5.);
				p.setBrush(QColor(255, 255, 255, 70));
				p.drawRoundedRect(QRectF(rail.x() + 6., startY + 21., 20., 17.), 5., 5.);
			}
			for (auto r = 0; r < 3; ++r) {
				const auto ry = pv.y() + 18. + r * 30.;
				p.setBrush(r == 0 ? QColor(accent.red(), accent.green(), accent.blue(), 80) : QColor(255, 255, 255, 24));
				p.drawRoundedRect(QRectF(rail.right() + 14., ry, pv.width() - 74., 22.), 8., 8.);
			}

			constexpr std::array<const char*, 3> posLabels = { "Сверху", "Снизу", "Скрыто" };
			const auto gap = 8.;
			const auto pw = (body.width() - gap * 2.) / 3.;
			for (auto i = 0; i < 3; ++i) {
				const auto pr = QRectF(body.x() + i * (pw + gap), pv.bottom() + 16., pw, 40.);
				drawPillButton(p, pr, QString::fromUtf8(posLabels[i]), accent, pos == i);
				_hits.push_back({ pr, [=] {
					Extera::Config::Instance().setInt(u"maw_rail_nav_pos"_q, i);
					update();
				} });
			}

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 68., body.width(), 48.),
				u"Компактный режим панели"_q,
				QString(),
				compact,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_rail_compact"_q, !compact);
					update();
				});

			const auto editR = QRectF(body.x(), pv.bottom() + 128., body.width(), 40.);
			drawPillButton(p, editR, u"Настроить иконки и порядок..."_q, accent, false);
			_hits.push_back({ editR, [=] {
				openSubDialog([=] { Maw::SideRail::ShowSettingsBox(_controller); });
			} });
			break;
		}
		case 12: { // Quick Chats Bar (REAL key: maw_quick_bar_enabled + Z-order fix!)
			const auto enabled = Maw::QuickChatsBar::Enabled();
			const auto peersCount = int(Maw::QuickChatsBar::PeerIds().size());

			const auto pv = QRectF(body.x(), body.y() + 4., body.width(), 134.);
			p.setPen(QPen(QColor(255, 255, 255, 26), 1.));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			const auto bar = QRectF(pv.center().x() - 100., pv.bottom() - 48., 200., 36.);
			p.setPen(QPen(QColor(255, 255, 255, enabled ? 58 : 22), 1.));
			p.setBrush(QColor(255, 255, 255, enabled ? 28 : 12));
			p.drawRoundedRect(bar, 18., 18.);
			for (auto a = 0; a < 5; ++a) {
				const auto ax = bar.x() + 24. + a * 38.;
				p.setPen(Qt::NoPen);
				p.setBrush(a == 1 && enabled ? brightAccent : QColor(255, 255, 255, enabled ? 70 : 28));
				p.drawEllipse(QPointF(ax, bar.center().y()), 11.5, 11.5);
			}

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 18., body.width(), 54.),
				u"Включить нижнюю панель быстрых чатов"_q,
				u"Мгновенное переключение между любимыми чатами"_q,
				enabled,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"maw_quick_bar_enabled"_q, !enabled);
					update();
				});

			const auto addR = QRectF(body.x(), pv.bottom() + 86., body.width(), 42.);
			const auto lbl = peersCount > 0
				? u"Выбрать контакты (добавлено: "_q + QString::number(peersCount) + u")"_q
				: u"Добавить контакты в панель..."_q;
			drawPillButton(p, addR, lbl, accent, false);
			_hits.push_back({ addR, [=] {
				openSubDialog([=] { Maw::QuickChatsBar::ShowSettingsBox(_controller); });
			} });
			break;
		}
		case 13: { // Updates
			// auto_update: 0 = download & install, 1 = download only, 2 = off.
			const auto autoUpd = (Extera::Int(u"auto_update"_q) != 2);
			const auto beta = Extera::Bool(u"exd_update_beta"_q);

			const auto pv = QRectF(body.x(), body.y() + 4., body.width(), 110.);
			p.setPen(QPen(QColor(255, 255, 255, 26), 1.));
			p.setBrush(QColor(20, 19, 28, 215));
			p.drawRoundedRect(pv, 16., 16.);

			QFont vf = p.font();
			vf.setPixelSize(19);
			vf.setBold(true);
			p.setFont(vf);
			p.setPen(brightAccent);
			p.drawText(QRectF(pv.x(), pv.y() + 20., pv.width(), 28.), Qt::AlignCenter, u"MawGram "_q + Extera::Update::VersionText());

			QFont vsf = p.font();
			vsf.setPixelSize(12);
			vsf.setBold(false);
			p.setFont(vsf);
			p.setPen(QColor(200, 200, 215, 185));
			p.drawText(QRectF(pv.x() + 18., pv.y() + 54., pv.width() - 36., 38.), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
				u"Обновления устанавливаются поверх за пару секунд без потери tdata, настроек и плагинов."_q);

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 18., body.width(), 56.),
				u"Автозагрузка обновлений"_q,
				u"Скачивать новые версии в фоне, установка — по кнопке"_q,
				autoUpd,
				accent,
				[=] {
					Extera::Config::Instance().setInt(u"auto_update"_q, autoUpd ? 2 : 1);
					update();
				});

			drawToggleRow(
				p,
				QRectF(body.x(), pv.bottom() + 86., body.width(), 56.),
				u"Получать бета-версии"_q,
				u"Ранний доступ к новым фичам и улучшениям"_q,
				beta,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"exd_update_beta"_q, !beta);
					update();
				});
			break;
		}
		case 14: // Смешнявки: ТОЛЬКО Комару на поле ввода (cats_enabled) и Комару-почтальон (cat_notify)
		default: {
			const auto catsOn = Extera::Bool(u"cats_enabled"_q);
			const auto postmanOn = Extera::Bool(u"cat_notify"_q);

			const auto komaru = KomaruImage();
			const auto cx = body.center().x();
			const auto cy = body.y() + 50.;
			const auto rad = 40.;
			p.save();
			QPainterPath clip;
			clip.addEllipse(QPointF(cx, cy), rad, rad);
			p.setClipPath(clip);
			if (!komaru.isNull()) {
				p.drawImage(QRectF(cx - rad, cy - rad, rad * 2., rad * 2.), komaru);
			}
			p.restore();
			p.setPen(QPen(brightAccent, 2.));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QPointF(cx, cy), rad, rad);

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 112., body.width(), 58.),
				u"Комару на поле ввода"_q,
				u"Милые котики бегают и прыгают прямо в чате"_q,
				catsOn,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"cats_enabled"_q, !catsOn);
					update();
				});

			drawToggleRow(
				p,
				QRectF(body.x(), body.y() + 182., body.width(), 58.),
				u"Комару-почтальон"_q,
				u"Забавный котик приносит уведомления о сообщениях"_q,
				postmanOn,
				accent,
				[=] {
					Extera::Config::Instance().setBool(u"cat_notify"_q, !postmanOn);
					update();
				});

			const auto doneR = QRectF(body.x() + 12., body.bottom() - 48., body.width() - 24., 46.);
			drawPillButton(p, doneR, u"Готово — открыть MawGram!"_q, accent, true);
			_hits.push_back({ doneR, [=] { finishAndClose(); } });
			break;
		}
		}
	}

	void paintEvent(QPaintEvent *e) override {
		_hits.clear();
		QPainter p(this);
		auto hq = PainterHighQualityEnabler(p);

		const auto t = double(crl::now() - _startTime) / 1000.0;
		const auto accent = Maw::Glass::AccentColor();
		const auto brightAccent = Maw::Glass::BlendColors(accent, QColor(255, 255, 255), 0.32);

		const auto centerR = centerCardRect();
		if (_bgCache.size() != size() * style::DevicePixelRatio()
			|| _bgCacheAccent != accent) {
			const auto ratio = style::DevicePixelRatio();
			_bgCache = QPixmap(size() * ratio);
			_bgCache.setDevicePixelRatio(ratio);
			_bgCacheAccent = accent;
			QPainter bp(&_bgCache);
			bp.fillRect(rect(), QColor(14, 13, 19));
			QRadialGradient bgGlow(centerR.center(), centerR.width() * 0.85);
			auto g0 = accent; g0.setAlpha(62);
			auto g1 = accent; g1.setAlpha(0);
			bgGlow.setColorAt(0., g0);
			bgGlow.setColorAt(1., g1);
			bp.setPen(Qt::NoPen);
			bp.setBrush(bgGlow);
			bp.drawRect(rect());
		}
		p.drawPixmap(0, 0, _bgCache);

		const auto nearest = std::clamp(int(std::round(_pos)), 0, kTotalSteps - 1);
		const std::array<int, 4> sideOffsets = { -2, 2, -1, 1 };
		for (const auto off : sideOffsets) {
			const auto idx = nearest + off;
			if (idx >= 0 && idx < kTotalSteps) {
				paintSideCard(p, centerR, idx, double(idx) - _pos, accent);
			}
		}

		// Center active card (NO bottom Back/Next buttons -> +56px clean room!)
		{
			const auto rel = double(nearest) - _pos;
			const auto shiftX = rel * (centerR.width() * 0.44);
			const auto scale = std::max(0.92, 1.0 - std::abs(rel) * 0.14);
			const auto w = centerR.width() * scale;
			const auto h = centerR.height() * scale;
			const auto card = QRectF(
				centerR.center().x() + shiftX - w / 2.,
				centerR.center().y() - h / 2.,
				w,
				h);

			p.save();
			p.setOpacity(_opacity);

			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 55));
			p.drawRoundedRect(card.translated(0, 4.).adjusted(-2, 0, 2, 4), 27., 27.);

			QLinearGradient cardBg(card.topLeft(), card.bottomRight());
			cardBg.setColorAt(0., QColor(34, 32, 42, 248));
			cardBg.setColorAt(1., QColor(22, 21, 28, 250));
			p.setPen(QPen(QColor(accent.red(), accent.green(), accent.blue(), 135), 1.4));
			p.setBrush(cardBg);
			p.drawRoundedRect(card, 26., 26.);

			const auto &info = kSteps[nearest];
			QFont bf = p.font();
			bf.setPixelSize(11);
			bf.setBold(true);
			p.setFont(bf);
			const auto badgeText = QString::fromUtf8(info.badge);
			const auto bw = QFontMetrics(bf).horizontalAdvance(badgeText) + 22.;
			const auto badgeR = QRectF(card.x() + 24., card.y() + 20., bw, 22.);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 65));
			p.drawRoundedRect(badgeR, 11., 11.);
			p.setPen(brightAccent);
			p.drawText(badgeR, Qt::AlignCenter, badgeText);

			QFont tf = p.font();
			tf.setPixelSize(21);
			tf.setBold(true);
			p.setFont(tf);
			p.setPen(QColor(250, 250, 255));
			p.drawText(QRectF(card.x() + 24., card.y() + 48., card.width() - 48., 28.),
				Qt::AlignLeft | Qt::AlignVCenter,
				QString::fromUtf8(info.title));

			QFont sf = p.font();
			sf.setPixelSize(12);
			sf.setBold(false);
			p.setFont(sf);
			p.setPen(QColor(195, 195, 210, 185));
			p.drawText(QRectF(card.x() + 24., card.y() + 76., card.width() - 48., 20.),
				Qt::AlignLeft | Qt::AlignVCenter,
				QString::fromUtf8(info.subtitle));

			const auto body = QRectF(
				card.x() + 24.,
				card.y() + 104.,
				card.width() - 48.,
				card.height() - 126.);
			paintCenterStepBody(p, body, nearest, t, accent);

			p.restore();
		}

		// Floating carousel arrows < >
		p.save();
		p.setOpacity(_opacity);
		const auto arrowY = centerR.center().y() - 24.;
		if (_targetStep > 0) {
			const auto leftA = QRectF(std::max(18., centerR.left() - 68.), arrowY, 48., 48.);
			const auto hov = leftA.contains(_mousePos);
			p.setPen(QPen(QColor(255, 255, 255, hov ? 120 : 52), 1.3));
			p.setBrush(QColor(28, 26, 36, hov ? 240 : 200));
			p.drawEllipse(leftA);
			p.setPen(QPen(QColor(255, 255, 255), 2.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawLine(QPointF(leftA.center().x() + 4., leftA.center().y() - 7.), QPointF(leftA.center().x() - 4., leftA.center().y()));
			p.drawLine(QPointF(leftA.center().x() - 4., leftA.center().y()), QPointF(leftA.center().x() + 4., leftA.center().y() + 7.));
			_hits.push_back({ leftA, [=] { goTo(_targetStep - 1); } });
		}
		if (_targetStep < kTotalSteps - 1) {
			const auto rightA = QRectF(std::min(width() - 66., centerR.right() + 20.), arrowY, 48., 48.);
			const auto hov = rightA.contains(_mousePos);
			p.setPen(QPen(QColor(255, 255, 255, hov ? 120 : 52), 1.3));
			p.setBrush(QColor(28, 26, 36, hov ? 240 : 200));
			p.drawEllipse(rightA);
			p.setPen(QPen(QColor(255, 255, 255), 2.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawLine(QPointF(rightA.center().x() - 4., rightA.center().y() - 7.), QPointF(rightA.center().x() + 4., rightA.center().y()));
			p.drawLine(QPointF(rightA.center().x() + 4., rightA.center().y()), QPointF(rightA.center().x() - 4., rightA.center().y() + 7.));
			_hits.push_back({ rightA, [=] { goTo(_targetStep + 1); } });
		}

		// Bottom animated progress dots
		const auto dotY = centerR.bottom() + 26.;
		const auto dotGap = 14.;
		const auto dotsW = (kTotalSteps - 1) * dotGap + 24.;
		const auto dotStartX = (width() - dotsW) / 2.;
		for (auto i = 0; i < kTotalSteps; ++i) {
			const auto dist = std::abs(double(i) - _pos);
			const auto activeFrac = std::max(0., 1. - dist);
			const auto dw = 7. + activeFrac * 15.;
			const auto dx = dotStartX + i * dotGap + (i > _pos ? 10. * (1. - activeFrac) : 0.);
			const auto dr = QRectF(dx, dotY, dw, 7.);
			p.setPen(Qt::NoPen);
			p.setBrush(activeFrac > 0.3 ? brightAccent : QColor(255, 255, 255, 65));
			p.drawRoundedRect(dr, 3.5, 3.5);
			_hits.push_back({ dr.adjusted(-4, -6, 4, 6), [=] { goTo(i); } });
		}
		p.restore();
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mousePos = e->pos();
		auto nextHover = -1;
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(_mousePos)) {
				nextHover = i;
				break;
			}
		}
		setCursor(nextHover >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
		if (nextHover != _hoveredHit) {
			_hoveredHit = nextHover;
			update();
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		_mousePos = e->pos();
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(_mousePos)) {
				auto cb = _hits[i].onClick;
				if (cb) {
					cb();
				}
				return;
			}
		}
	}

	void wheelEvent(QWheelEvent *e) override {
		const auto delta = e->angleDelta().y();
		if (delta == 0) {
			return;
		}
		if (_targetStep == 2 && _wallMaxScroll > 0.) {
			_wallScrollY = std::clamp(_wallScrollY - delta * 0.45, 0., _wallMaxScroll);
			update();
			return;
		}
		if (_targetStep == 6 && _iconMaxScroll > 0.) {
			_iconScrollY = std::clamp(_iconScrollY - delta * 0.45, 0., _iconMaxScroll);
			update();
			return;
		}
		goTo(_targetStep + (delta < 0 ? 1 : -1));
	}

	void keyPressEvent(QKeyEvent *e) override {
		if (e->key() == Qt::Key_Right || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
			if (_targetStep < kTotalSteps - 1) {
				goTo(_targetStep + 1);
			} else {
				finishAndClose();
			}
		} else if (e->key() == Qt::Key_Left) {
			if (_targetStep > 0) {
				goTo(_targetStep - 1);
			}
		} else if (e->key() == Qt::Key_Escape) {
			if (_targetStep == 0 && !_skipWarnOpen) {
				startSkipWarning();
			} else if (_targetStep > 0) {
				goTo(0);
				startSkipWarning();
			}
		}
	}

	not_null<Window::SessionController*> _controller;
	base::Timer _tickTimer;
	base::Timer _skipTimer;
	base::Timer _resumeTimer;
	crl::time _startTime = 0;

	int _targetStep = 0;
	double _pos = 0.;
	double _vel = 0.;
	double _opacity = 0.;
	bool _closing = false;
	bool _waitingForLayer = false;

	bool _skipWarnOpen = false;
	int _skipCountdown = 3;

	int _initialScale = 0;
	int _selectedWallpaper = 0;
	int _downloadingWallpaper = 0;

	double _wallScrollY = 0.;
	double _wallMaxScroll = 0.;
	double _iconScrollY = 0.;
	double _iconMaxScroll = 0.;

	bool _appIconSquareCache = false;
	std::vector<QImage> _appIcons;

	QPixmap _bgCache;
	QColor _bgCacheAccent;
	QSize _thumbCacheSize;
	std::map<int, QPixmap> _thumbCache;

	QPointF _mousePos;
	int _hoveredHit = -1;
	std::vector<HitRect> _hits;
};

QPointer<OnboardingOverlay> gActiveOverlay;

} // namespace

void Show(not_null<Window::SessionController*> controller) {
	controller->window().hideSettingsAndLayer(anim::type::instant);
	if (gActiveOverlay) {
		gActiveOverlay->show();
		gActiveOverlay->raise();
		gActiveOverlay->setFocus();
		return;
	}
	const auto host = controller->widget().get();
	if (!host) {
		return;
	}
	gActiveOverlay = new OnboardingOverlay(host, controller);
}

} // namespace Maw::Onboarding
