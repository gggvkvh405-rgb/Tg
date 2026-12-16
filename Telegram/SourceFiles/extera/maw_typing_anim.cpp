#include "extera/maw_typing_anim.h"
#include "lang/lang_keys.h"

#include "extera/extera_config.h"
#include "extera/maw_glass.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QLinearGradient>
#include <QtGui/QMouseEvent>
#include <QtGui/QRadialGradient>
#include <QtGui/QTextCursor>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

namespace Maw::TypingAnim {
namespace {

constexpr auto kStylePulse = 0;
constexpr auto kStyleBounce = 1;
constexpr auto kStyleGlow = 2;
constexpr auto kStyleSparks = 3;
constexpr auto kStyleRipple = 4;
constexpr auto kStyleTypewriter = 5;
constexpr auto kStyleCount = 6;

constexpr auto kColorAccent = 0;
constexpr auto kColorRainbow = 1;
constexpr auto kColorCyan = 2;
constexpr auto kColorRose = 3;
constexpr auto kColorMono = 4;
constexpr auto kColorCount = 5;

[[nodiscard]] QColor ResolveColor(int mode, float huePhase, bool erase) {
	QColor base;
	switch (mode) {
	case kColorRainbow:
		base = QColor::fromHslF(std::fmod(huePhase, 1.f), 0.78, 0.62);
		break;
	case kColorCyan:
		base = QColor(56, 189, 248);
		break;
	case kColorRose:
		base = QColor(251, 113, 133);
		break;
	case kColorMono:
		base = Window::Theme::IsNightMode()
			? QColor(245, 245, 250)
			: QColor(32, 34, 42);
		break;
	case kColorAccent:
	default:
		base = Maw::Glass::AccentColor();
		break;
	}
	if (erase && mode == kColorAccent) {
		// Subtle warm shift on erase so typing & erasing feel distinct.
		return Maw::Glass::BlendColors(base, QColor(244, 114, 146), 0.38);
	}
	return base;
}

class TypingOverlay final : public Ui::RpWidget {
public:
	TypingOverlay(QWidget *parent, not_null<Ui::InputField*> field)
	: RpWidget(parent)
	, _field(field)
	, _edit(field->rawTextEdit())
	, _rng(std::random_device{}()) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_TranslucentBackground);

		const auto vp = _edit->viewport();
		setGeometry(vp->rect());
		raise();
		show();

		vp->installEventFilter(this);
		_edit->installEventFilter(this);

		_timer.setInterval(16);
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
						if (_focused && Enabled() && SmoothCaret() && isVisible()) {
							startTicking();
						}
					} else {
						_timer.stop();
						_lastNs = 0;
					}
				});
		}

		QObject::connect(
			_edit->document(),
			&QTextDocument::contentsChange,
			this,
			[=](int position, int charsRemoved, int charsAdded) {
				if (!Enabled()) {
					return;
				}
				if (charsAdded > 0 && charsAdded <= 6) {
					spawnForInsertion(position, charsAdded);
				} else if (charsRemoved > 0 && charsRemoved <= 12 && EraseEnabled()) {
					spawnForErase(position);
				}
				syncCaretTarget(false);
			});

		_field->focusedChanges(
		) | rpl::on_next([=](bool focused) {
			_focused = focused;
			if (focused) {
				syncCaretTarget(true);
				_blinkClock = 0.f;
				if (Enabled() && SmoothCaret()) {
					startTicking();
				}
			} else {
				update();
			}
		}, lifetime());

		QObject::connect(
			_edit.data(),
			&QTextEdit::cursorPositionChanged,
			this,
			[=] {
				if (Enabled()) {
					syncCaretTarget(false);
				}
			});

		Extera::Config::Instance().changes(
		) | rpl::on_next([=](const QString &key) {
			if (key.startsWith(u"maw_typing_"_q)) {
				if (!Enabled()) {
					_glyphs.clear();
					_sparks.clear();
					_timer.stop();
				} else if (_focused && SmoothCaret()) {
					syncCaretTarget(true);
					startTicking();
				}
				update();
			}
		}, lifetime());
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override {
		if (!_edit) {
			return RpWidget::eventFilter(watched, event);
		}
		if (watched == _edit->viewport()
			&& (event->type() == QEvent::Resize
				|| event->type() == QEvent::Move)) {
			setGeometry(_edit->viewport()->rect());
			raise();
		} else if (watched == _edit
			&& (event->type() == QEvent::KeyPress
				|| event->type() == QEvent::MouseButtonPress)) {
			if (Enabled()) {
				_prevCaretRect = _edit->cursorRect();
				_blinkClock = 0.f;
				syncCaretTarget(false);
			}
		}
		return RpWidget::eventFilter(watched, event);
	}

	void paintEvent(QPaintEvent *e) override {
		if (!Enabled() || !_edit) {
			return;
		}
		QPainter p(this);
		auto hq = PainterHighQualityEnabler(p);

		const auto intensity = Intensity() / 100.f;
		const auto sizeMul = EffectSize() / 100.f;
		const auto caretColor = ResolveColor(ColorMode(), _hueClock, false);

		// 1. Paint glyph / wave / glow effects.
		for (const auto &g : _glyphs) {
			const auto t = std::clamp(g.age / std::max(0.05f, g.duration), 0.f, 1.f);
			const auto easeOut = 1.f - std::pow(1.f - t, 3.f);
			const auto fade = 1.f - t;
			const auto color = g.color;

			if (g.style == kStylePulse) {
				if (!g.erase) {
					// Double concentric wave + soft radial bloom.
					const auto maxR = (15.f * sizeMul) * (0.75f + 0.25f * intensity);
					const auto r1 = 3.f + maxR * easeOut;
					const auto r2 = 2.f + maxR * 0.65f * std::clamp(t * 1.25f, 0.f, 1.f);

					QRadialGradient bloom(g.center, r1);
					auto b0 = color;
					b0.setAlphaF(std::clamp(0.28f * fade * intensity, 0.f, 0.6f));
					auto b1 = color;
					b1.setAlphaF(0.0);
					bloom.setColorAt(0.0, b0);
					bloom.setColorAt(1.0, b1);
					p.setPen(Qt::NoPen);
					p.setBrush(bloom);
					p.drawEllipse(g.center, r1, r1);

					auto ring1 = color;
					ring1.setAlphaF(std::clamp(0.55f * fade * intensity, 0.f, 0.85f));
					p.setPen(QPen(ring1, 1.8f));
					p.setBrush(Qt::NoBrush);
					p.drawEllipse(g.center, r1, r1);

					auto ring2 = color.lighter(125);
					ring2.setAlphaF(std::clamp(0.35f * (1.f - std::clamp(t * 1.2f, 0.f, 1.f)) * intensity, 0.f, 0.7f));
					p.setPen(QPen(ring2, 1.2f));
					p.drawEllipse(g.center, r2, r2);
				} else {
					// Imploding ring + soft fading mist on erase.
					const auto r = std::max(1.5f, (13.f * sizeMul) * (1.f - easeOut));
					auto ring = color;
					ring.setAlphaF(std::clamp(0.52f * fade * intensity, 0.f, 0.8f));
					p.setPen(QPen(ring, 1.6f));
					p.setBrush(Qt::NoBrush);
					p.drawEllipse(g.center, r, r);

					auto mist = color;
					mist.setAlphaF(std::clamp(0.18f * fade * intensity, 0.f, 0.45f));
					p.setPen(Qt::NoPen);
					p.setBrush(mist);
					p.drawEllipse(g.center, r * 0.7f, r * 0.7f);
				}
			} else if (g.style == kStyleBounce) {
				if (!g.erase) {
					const auto spring = std::sin(t * 3.14159f);
					const auto scale = 1.f + 0.36f * spring * intensity * sizeMul;
					const auto liftY = -3.5f * spring * intensity * sizeMul;
					const auto pill = QRectF(
						g.rect.left() - 2.0 * sizeMul,
						g.rect.top() + liftY,
						std::max(10.0, g.rect.width() + 4.0 * sizeMul),
						g.rect.height());

					auto bg = color;
					bg.setAlphaF(std::clamp(0.24f * fade * intensity, 0.f, 0.55f));
					p.setPen(Qt::NoPen);
					p.setBrush(bg);
					p.drawRoundedRect(pill, 6.0, 6.0);

					if (!g.text.isEmpty()) {
						p.save();
						p.translate(g.center.x(), g.center.y() + liftY);
						p.scale(scale, scale);
						auto tc = color;
						tc.setAlphaF(std::clamp(0.75f * fade * intensity, 0.f, 0.95f));
						p.setPen(tc);
						p.setFont(_edit->font());
						p.drawText(QRectF(-18, -18, 36, 36), Qt::AlignCenter, g.text);
						p.restore();
					}
				} else {
					const auto dropY = 7.f * easeOut * intensity * sizeMul;
					const auto scale = std::max(0.35f, 1.f - 0.65f * easeOut);
					const auto w = std::max(6.0, g.rect.width() * scale);
					const auto h = std::max(6.0, g.rect.height() * scale);
					const auto pill = QRectF(
						g.center.x() - w * 0.5,
						g.center.y() - h * 0.5 + dropY,
						w,
						h);
					auto bg = color;
					bg.setAlphaF(std::clamp(0.28f * fade * intensity, 0.f, 0.6f));
					p.setPen(Qt::NoPen);
					p.setBrush(bg);
					p.drawRoundedRect(pill, 5.0, 5.0);
				}
			} else if (g.style == kStyleGlow) {
				const auto radius = (18.f * sizeMul) * (0.65f + 0.5f * easeOut) * (0.7f + 0.3f * intensity);
				QRadialGradient grad(g.center, radius);
				auto c0 = color;
				c0.setAlphaF(std::clamp((g.erase ? 0.42f : 0.52f) * fade * intensity, 0.f, 0.85f));
				auto c1 = color;
				c1.setAlphaF(std::clamp(0.16f * fade * intensity, 0.f, 0.35f));
				auto c2 = color;
				c2.setAlphaF(0.0);
				grad.setColorAt(0.0, c0);
				grad.setColorAt(0.45, c1);
				grad.setColorAt(1.0, c2);
				p.setPen(Qt::NoPen);
				p.setBrush(grad);
				p.drawEllipse(g.center, radius, radius);
			} else if (g.style == kStyleRipple) {
				const auto span = std::max(14.0, g.rect.width() + 14.0 * sizeMul);
				const auto curW = g.erase ? span * (1.f - easeOut) : span * easeOut;
				const auto waveRect = QRectF(
					g.center.x() - curW * 0.5,
					g.rect.top() + 1.0,
					curW,
					g.rect.height() - 2.0);
				QLinearGradient lg(waveRect.topLeft(), waveRect.topRight());
				auto edge = color;
				edge.setAlphaF(0.0);
				auto mid = color;
				mid.setAlphaF(std::clamp(0.32f * fade * intensity, 0.f, 0.65f));
				lg.setColorAt(0.0, edge);
				lg.setColorAt(0.5, mid);
				lg.setColorAt(1.0, edge);
				p.setPen(Qt::NoPen);
				p.setBrush(lg);
				p.drawRoundedRect(waveRect, 5.0, 5.0);

				// Crisp underline accent pulse.
				auto lineC = color;
				lineC.setAlphaF(std::clamp(0.7f * fade * intensity, 0.f, 0.95f));
				p.setPen(QPen(lineC, 2.0, Qt::SolidLine, Qt::RoundCap));
				const auto y = g.rect.bottom() - 1.0;
				p.drawLine(
					QPointF(g.center.x() - curW * 0.4, y),
					QPointF(g.center.x() + curW * 0.4, y));
			} else if (g.style == kStyleTypewriter) {
				if (!g.erase) {
					const auto barH = (g.rect.height() + 4.0) * (0.6f + 0.4f * (1.f - t));
					const auto bar = QRectF(
						g.center.x() - 1.5 * sizeMul,
						g.center.y() - barH * 0.5,
						3.0 * sizeMul,
						barH);
					auto c = color;
					c.setAlphaF(std::clamp(0.75f * fade * intensity, 0.f, 0.95f));
					p.setPen(Qt::NoPen);
					p.setBrush(c);
					p.drawRoundedRect(bar, 1.5, 1.5);
				} else {
					const auto w = std::max(8.0, g.rect.width() + 6.0) * sizeMul * (1.f - 0.35f * easeOut);
					auto c = color;
					c.setAlphaF(std::clamp(0.72f * fade * intensity, 0.f, 0.9f));
					p.setPen(QPen(c, 2.0, Qt::SolidLine, Qt::RoundCap));
					p.drawLine(
						QPointF(g.center.x() - w * 0.5, g.center.y()),
						QPointF(g.center.x() + w * 0.5, g.center.y()));
				}
			}
		}

		// 2. Paint sparks / embers.
		for (const auto &s : _sparks) {
			const auto t = std::clamp(s.age / std::max(0.05f, s.life), 0.f, 1.f);
			const auto alpha = std::clamp((1.f - t) * 0.92f * intensity, 0.f, 1.f);
			auto c = s.color;
			c.setAlphaF(alpha);
			const auto sz = s.size * sizeMul * (1.f - 0.5f * t);

			// Soft halo around spark.
			auto halo = s.color;
			halo.setAlphaF(alpha * 0.32f);
			p.setPen(Qt::NoPen);
			p.setBrush(halo);
			p.drawEllipse(QPointF(s.x, s.y), sz * 1.9f, sz * 1.9f);

			p.setBrush(c);
			p.drawEllipse(QPointF(s.x, s.y), sz, sz);
		}

		// 3. Paint smooth gliding accent caret.
		if (SmoothCaret() && _focused && _hasCaret) {
			const auto moving = (std::hypot(
				_caretTarget.x() - _caretCur.x(),
				_caretTarget.y() - _caretCur.y()) > 0.6f);
			const auto blink = moving
				? 1.f
				: (0.5f + 0.5f * std::cos(_blinkClock * 5.8f));
			const auto alpha = std::clamp(0.28f + 0.72f * blink, 0.f, 1.f);

			const auto caretRect = QRectF(
				_caretCur.x() - 1.0,
				_caretCur.y() + 1.0,
				2.4,
				std::max(12.0, double(_caretH) - 2.0));

			auto glow = caretColor;
			glow.setAlphaF(std::clamp(0.30f * alpha * intensity, 0.f, 0.55f));
			p.setPen(Qt::NoPen);
			p.setBrush(glow);
			p.drawRoundedRect(
				caretRect.adjusted(-2.5, -1.5, 2.5, 1.5),
				3.5,
				3.5);

			auto bar = caretColor;
			bar.setAlphaF(alpha);
			p.setBrush(bar);
			p.drawRoundedRect(caretRect, 1.2, 1.2);
		}
	}

private:
	struct GlyphAnim {
		QRectF rect;
		QPointF center;
		QString text;
		QColor color;
		int style = kStylePulse;
		bool erase = false;
		float age = 0.f;
		float duration = 0.28f;
	};

	struct Spark {
		float x = 0.f;
		float y = 0.f;
		float vx = 0.f;
		float vy = 0.f;
		float gravity = 180.f;
		float size = 2.4f;
		float age = 0.f;
		float life = 0.35f;
		QColor color;
	};

	void startTicking() {
		if (_timer.interval() != 16) {
			_timer.setInterval(16);
		}
		if (!_timer.isActive()) {
			_elapsed.restart();
			_lastNs = 0;
			_timer.start();
		}
	}

	void syncCaretTarget(bool snap) {
		if (!_edit) {
			return;
		}
		const auto cr = _edit->cursorRect();
		_caretTarget = QPointF(cr.left() + 1.0, cr.top());
		_caretH = std::max(14.f, float(cr.height()));
		if (!_hasCaret || snap) {
			_caretCur = _caretTarget;
			_hasCaret = true;
		}
		_prevCaretRect = cr;
		if (SmoothCaret() && _focused) {
			startTicking();
		}
	}

	void emitEffect(
			const QRectF &rect,
			const QString &text,
			bool erase) {
		const auto style = Style();
		const auto speedMul = std::clamp(Speed() / 100.f, 0.5f, 2.0f);
		const auto intensity = std::clamp(Intensity() / 100.f, 0.3f, 1.5f);
		_hueClock += 0.06f;
		const auto color = ResolveColor(ColorMode(), _hueClock, erase);
		const auto center = rect.center();

		if (style == kStyleSparks) {
			const auto lighter = color.lighter(135);
			const auto count = std::clamp(
				int(std::round((erase ? 5 : 7) * intensity)),
				3,
				11);
			std::uniform_real_distribution<float> angDist(
				erase ? 0.4f : -2.75f,
				erase ? 2.7f : -0.40f);
			std::uniform_real_distribution<float> spdDist(
				erase ? 22.f : 42.f,
				erase ? 64.f : 108.f);
			std::uniform_real_distribution<float> szDist(1.6f, 3.1f);
			for (auto i = 0; i < count; ++i) {
				const auto a = angDist(_rng);
				const auto sp = spdDist(_rng) * (0.7f + 0.3f * intensity);
				Spark s;
				s.x = float(center.x());
				s.y = float(center.y());
				s.vx = std::cos(a) * sp;
				s.vy = std::sin(a) * sp;
				s.gravity = erase ? 95.f : 190.f;
				s.size = szDist(_rng);
				s.life = (0.30f + 0.14f * (i % 3)) / speedMul;
				s.color = (i % 2 == 0) ? color : lighter;
				_sparks.push_back(s);
			}
			if (_sparks.size() > 84) {
				_sparks.erase(_sparks.begin(), _sparks.begin() + (_sparks.size() - 84));
			}
		} else {
			GlyphAnim g;
			g.rect = rect;
			g.center = center;
			g.text = text;
			g.color = color;
			g.style = style;
			g.erase = erase;
			g.duration = ((style == kStyleGlow || style == kStylePulse) ? 0.34f : 0.27f) / speedMul;
			_glyphs.push_back(std::move(g));
			if (_glyphs.size() > 28) {
				_glyphs.erase(_glyphs.begin());
			}
		}

		_blinkClock = 0.f;
		startTicking();
	}

	void spawnForInsertion(int pos, int added) {
		if (!_edit || !_field) {
			return;
		}
		const auto doc = _edit->document();
		if (!doc) {
			return;
		}

		QTextCursor c(doc);
		const auto safePos = std::clamp(pos, 0, std::max(0, doc->characterCount() - 1));
		c.setPosition(safePos);
		const auto r1 = _edit->cursorRect(c);

		QTextCursor c2(doc);
		const auto endPos = std::clamp(pos + added, 0, std::max(0, doc->characterCount() - 1));
		c2.setPosition(endPos);
		const auto r2 = _edit->cursorRect(c2);

		const auto sameLine = (std::abs(r1.top() - r2.top()) < 4);
		const auto left = sameLine ? std::min(r1.left(), r2.left()) : std::max(0, r2.left() - 10);
		const auto right = sameLine ? std::max(r1.right(), r2.right()) : r2.right();
		const auto top = r2.top();
		const auto height = std::max(14, r2.height());
		const auto width = std::max(8, right - left);
		const auto rect = QRectF(left, top, width, height);

		QString inserted;
		if (added == 1) {
			QTextCursor sel(doc);
			sel.setPosition(safePos);
			sel.setPosition(endPos, QTextCursor::KeepAnchor);
			inserted = sel.selectedText().trimmed();
		}

		emitEffect(rect, inserted, false);
	}

	void spawnForErase(int pos) {
		if (!_edit || !_field) {
			return;
		}
		const auto doc = _edit->document();
		if (!doc) {
			return;
		}
		QTextCursor c(doc);
		const auto safePos = std::clamp(pos, 0, std::max(0, doc->characterCount() - 1));
		c.setPosition(safePos);
		const auto rNow = _edit->cursorRect(c);

		QRectF rect;
		if (_prevCaretRect.isValid()
			&& std::abs(_prevCaretRect.top() - rNow.top()) < 6
			&& _prevCaretRect.left() > rNow.left()) {
			const auto w = std::clamp(_prevCaretRect.left() - rNow.left(), 8, 44);
			rect = QRectF(rNow.left(), rNow.top(), w, std::max(14, rNow.height()));
		} else {
			rect = QRectF(rNow.left() + 2, rNow.top(), 10, std::max(14, rNow.height()));
		}
		emitEffect(rect, QString(), true);
	}

	void onTick() {
		const auto nowNs = _elapsed.nsecsElapsed();
		const auto dt = (_lastNs > 0)
			? std::clamp(float(nowNs - _lastNs) / 1e9f, 0.001f, 0.05f)
			: 0.016f;
		_lastNs = nowNs;

		for (auto &g : _glyphs) {
			g.age += dt;
		}
		_glyphs.erase(
			std::remove_if(_glyphs.begin(), _glyphs.end(), [](const GlyphAnim &g) {
				return g.age >= g.duration;
			}),
			_glyphs.end());

		for (auto &s : _sparks) {
			s.age += dt;
			s.x += s.vx * dt;
			s.y += s.vy * dt;
			s.vy += s.gravity * dt;
		}
		_sparks.erase(
			std::remove_if(_sparks.begin(), _sparks.end(), [](const Spark &s) {
				return s.age >= s.life;
			}),
			_sparks.end());

		const auto speedMul = std::clamp(Speed() / 100.f, 0.5f, 2.0f);
		const auto follow = 1.f - std::exp(-22.f * speedMul * dt);
		_caretCur.setX(_caretCur.x() + (_caretTarget.x() - _caretCur.x()) * follow);
		_caretCur.setY(_caretCur.y() + (_caretTarget.y() - _caretCur.y()) * follow);
		_blinkClock += dt;

		const auto appActive = (QApplication::applicationState() == Qt::ApplicationActive);
		const auto visible = isVisible() && !size().isEmpty();
		const auto caretMoving = std::abs(_caretCur.x() - _caretTarget.x()) > 0.25f
			|| std::abs(_caretCur.y() - _caretTarget.y()) > 0.25f;
		const auto hasActiveEffects = !_glyphs.empty() || !_sparks.empty() || caretMoving;
		const auto needCaret = SmoothCaret() && _focused && _hasCaret && appActive && visible;
		if (!appActive || !visible || (!hasActiveEffects && !needCaret)) {
			_timer.stop();
			return;
		}
		const auto desiredInterval = hasActiveEffects ? 16 : 80;
		if (_timer.interval() != desiredInterval) {
			_timer.setInterval(desiredInterval);
		}
		if (hasActiveEffects) {
			update();
		} else {
			const auto caretRect = QRect(
				int(std::floor(_caretCur.x())) - 6,
				int(std::floor(_caretCur.y())) - 4,
				14,
				int(std::ceil(_caretH)) + 8);
			update(caretRect.united(_prevCaretRect).intersected(rect()));
			_prevCaretRect = caretRect;
		}
	}

	QPointer<Ui::InputField> _field;
	QPointer<QTextEdit> _edit;
	QTimer _timer;
	QElapsedTimer _elapsed;
	qint64 _lastNs = 0;
	std::mt19937 _rng;

	std::vector<GlyphAnim> _glyphs;
	std::vector<Spark> _sparks;

	QRect _prevCaretRect;
	QPointF _caretCur;
	QPointF _caretTarget;
	float _caretH = 18.f;
	float _blinkClock = 0.f;
	float _hueClock = 0.f;
	bool _hasCaret = false;
	bool _focused = false;
};

} // namespace

bool Enabled() {
	return Extera::Bool(u"maw_typing_anim"_q);
}

bool EraseEnabled() {
	return Extera::Bool(u"maw_typing_erase_anim"_q);
}

int Style() {
	return std::clamp(Extera::Int(u"maw_typing_style"_q), 0, kStyleCount - 1);
}

int ColorMode() {
	return std::clamp(Extera::Int(u"maw_typing_color_mode"_q), 0, kColorCount - 1);
}

bool SmoothCaret() {
	return Extera::Bool(u"maw_typing_smooth_caret"_q);
}

int Speed() {
	return std::clamp(Extera::Int(u"maw_typing_speed"_q), 50, 200);
}

int Intensity() {
	return std::clamp(Extera::Int(u"maw_typing_intensity"_q), 30, 150);
}

int EffectSize() {
	return std::clamp(Extera::Int(u"maw_typing_size"_q), 60, 160);
}

void Attach(not_null<Ui::InputField*> field) {
	if (field->property("maw_typing_attached").toBool()) {
		return;
	}
	field->setProperty("maw_typing_attached", true);
	Ui::CreateChild<TypingOverlay>(field->rawTextEdit()->viewport(), field);
}

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_exd_typing_title());
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		const auto addToggle = [&](const QString &title, const QString &key) {
			const auto btn = content->add(object_ptr<Ui::SettingsButton>(
				content,
				rpl::single(title),
				st::settingsButtonNoIcon));
			btn->toggleOn(rpl::single(Extera::Bool(key)));
			btn->toggledChanges() | rpl::on_next([=](bool value) {
				Extera::Config::Instance().setBool(key, value);
			}, btn->lifetime());
		};

		addToggle(tr::lng_exd_typing_enable(tr::now), u"maw_typing_anim"_q);
		addToggle(tr::lng_exd_typing_erase(tr::now), u"maw_typing_erase_anim"_q);
		addToggle(tr::lng_exd_typing_smooth_caret(tr::now), u"maw_typing_smooth_caret"_q);

		Ui::AddSubsectionTitle(content, tr::lng_exd_typing_style_section());

		const auto styleStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		styleStrip->resize(styleStrip->width(), 88);
		styleStrip->setCursor(style::cur_pointer);

		const auto labels = std::array<QString, kStyleCount>{
			tr::lng_exd_typing_style_burst(tr::now),
			tr::lng_exd_typing_style_spring(tr::now),
			tr::lng_exd_typing_style_neon(tr::now),
			tr::lng_exd_typing_style_sparks(tr::now),
			tr::lng_exd_typing_style_wave(tr::now),
			tr::lng_exd_typing_style_type(tr::now),
		};

		styleStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(styleStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto cur = Style();
			const auto accent = Maw::Glass::AccentColor();
			const auto gap = 6.;
			const auto cols = 3;
			const auto cellW = (styleStrip->width() - 2. - gap * (cols - 1)) / cols;
			const auto cellH = (styleStrip->height() - 2. - gap) / 2.;
			for (auto i = 0; i < kStyleCount; ++i) {
				const auto col = i % cols;
				const auto row = i / cols;
				const auto r = QRectF(
					1. + col * (cellW + gap),
					1. + row * (cellH + gap),
					cellW,
					cellH);
				const auto active = (i == cur);
				auto bg = active ? accent : st::windowBgOver->c;
				if (active) {
					bg.setAlphaF(0.22);
				}
				p.setPen(active ? QPen(accent, 1.5) : Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(r, 12., 12.);

				p.setPen(active ? accent : st::windowFg->c);
				p.setFont(st::semiboldFont);
				p.drawText(r, Qt::AlignCenter, labels[i]);
			}
		}, styleStrip->lifetime());

		styleStrip->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto gap = 6.;
				const auto cols = 3;
				const auto cellW = (styleStrip->width() - gap * (cols - 1)) / cols;
				const auto cellH = (styleStrip->height() - gap) / 2.;
				const auto col = std::clamp(int(me->position().x() / (cellW + gap)), 0, cols - 1);
				const auto row = std::clamp(int(me->position().y() / (cellH + gap)), 0, 1);
				const auto idx = std::clamp(row * cols + col, 0, kStyleCount - 1);
				Extera::Config::Instance().setInt(u"maw_typing_style"_q, idx);
				styleStrip->update();
			}
		}, styleStrip->lifetime());

		Ui::AddSubsectionTitle(content, tr::lng_exd_typing_color_section());

		const auto colorStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		colorStrip->resize(colorStrip->width(), 84);
		colorStrip->setCursor(style::cur_pointer);

		const auto colorLabels = std::array<QString, kColorCount>{
			tr::lng_exd_typing_color_accent(tr::now),
			tr::lng_exd_typing_color_rainbow(tr::now),
			tr::lng_exd_typing_color_blue(tr::now),
			tr::lng_exd_typing_color_pink(tr::now),
			tr::lng_exd_typing_color_mono(tr::now),
		};

		colorStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(colorStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto cur = ColorMode();
			const auto accent = Maw::Glass::AccentColor();
			const auto gap = 6.;
			const auto cols = 3;
			const auto cellH = (colorStrip->height() - 2. - gap) / 2.;
			for (auto i = 0; i < kColorCount; ++i) {
				const auto row = i / cols;
				const auto rowCols = (row == 0) ? 3 : 2;
				const auto col = i % cols;
				const auto cellW = (colorStrip->width() - 2. - gap * (rowCols - 1)) / rowCols;
				const auto r = QRectF(
					1. + col * (cellW + gap),
					1. + row * (cellH + gap),
					cellW,
					cellH);
				const auto active = (i == cur);
				auto bg = active ? accent : st::windowBgOver->c;
				if (active) {
					bg.setAlphaF(0.22);
				}
				p.setPen(active ? QPen(accent, 1.5) : Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(r, 11., 11.);

				p.setPen(active ? accent : st::windowFg->c);
				p.setFont(st::semiboldFont);
				p.drawText(r, Qt::AlignCenter, colorLabels[i]);
			}
		}, colorStrip->lifetime());

		colorStrip->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto gap = 6.;
				const auto cellH = (colorStrip->height() - 2. - gap) / 2.;
				const auto row = (me->position().y() >= 1. + cellH + gap * 0.5) ? 1 : 0;
				const auto rowCols = (row == 0) ? 3 : 2;
				const auto cellW = (colorStrip->width() - 2. - gap * (rowCols - 1)) / rowCols;
				const auto col = std::clamp(int((me->position().x() - 1.) / (cellW + gap)), 0, rowCols - 1);
				const auto idx = std::clamp(row * 3 + col, 0, kColorCount - 1);
				Extera::Config::Instance().setInt(u"maw_typing_color_mode"_q, idx);
				colorStrip->update();
			}
		}, colorStrip->lifetime());

		const auto addSlider = [&](
				const QString &title,
				const QString &key,
				int minVal,
				int maxVal,
				const QString &suffix) {
			Ui::AddSubsectionTitle(
				content,
				Extera::Config::Instance().intChanges(key)
				| rpl::map([=](int v) {
					return title + u": "_q + QString::number(v) + suffix;
				}));
			const auto slider = content->add(
				object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
				st::settingsBigScalePadding);
			slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
			const auto current = std::clamp(Extera::Int(key), minVal, maxVal);
			slider->setValue(
				float64(current - minVal) / std::max(1, maxVal - minVal));
			const auto apply = [=](float64 progress) {
				const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
				Extera::Config::Instance().setInt(key, val);
			};
			slider->setChangeProgressCallback(apply);
			slider->setChangeFinishedCallback(apply);
		};

		addSlider(tr::lng_exd_typing_speed(tr::now), u"maw_typing_speed"_q, 50, 200, u"%"_q);
		addSlider(tr::lng_exd_typing_intensity(tr::now), u"maw_typing_intensity"_q, 30, 150, u"%"_q);
		addSlider(tr::lng_exd_typing_size(tr::now), u"maw_typing_size"_q, 60, 160, u"%"_q);

		const auto preview = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				tr::lng_exd_typing_test_hint()),
			st::boxRowPadding);
		Attach(preview);

		box->addButton(tr::lng_exd_lite_done(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Maw::TypingAnim
