#pragma once

#include "extera/extera_config.h"
#include "ui/effects/animation_value.h"

#include <QtCore/QCoreApplication>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>

namespace Maw::Motion {
namespace details {

[[nodiscard]] inline float64 CubicBezier(
		float64 x1,
		float64 y1,
		float64 x2,
		float64 y2,
		float64 x) {
	if (x <= 0.) {
		return 0.;
	} else if (x >= 1.) {
		return 1.;
	}
	const auto coord = [](float64 a, float64 b, float64 t) {
		const auto u = 1. - t;
		return 3. * u * u * t * a + 3. * u * t * t * b + t * t * t;
	};
	auto lo = 0.;
	auto hi = 1.;
	auto t = x;
	for (auto i = 0; i != 20; ++i) {
		t = (lo + hi) * 0.5;
		if (coord(x1, x2, t) < x) {
			lo = t;
		} else {
			hi = t;
		}
	}
	return coord(y1, y2, t);
}

[[nodiscard]] inline float64 DampedSpring(
		float64 dt,
		float64 zeta,
		float64 omega) {
	if (dt <= 0.) {
		return 0.;
	} else if (dt >= 1.) {
		return 1.;
	}
	const auto damped = omega * std::sqrt(std::max(1e-6, 1. - zeta * zeta));
	const auto decay = std::exp(-zeta * omega * dt);
	const auto value = 1. - decay * (std::cos(damped * dt)
		+ (zeta * omega / damped) * std::sin(damped * dt));
	const auto tail = std::exp(-zeta * omega);
	return value + (1. - value) * tail * dt;
}

} // namespace details

// Checks OS-level "reduce motion / disable animations" preference (cached).
[[nodiscard]] inline bool SystemReducedMotion() {
	static const auto reduced = [] {
#ifdef Q_OS_WIN
		BOOL clientAnim = TRUE;
		if (::SystemParametersInfoW(
				SPI_GETCLIENTAREAANIMATION,
				0,
				&clientAnim,
				0)) {
			return !clientAnim;
		}
#endif
		return false;
	}();
	return reduced;
}

// 0 = Reduced/Off, 1 = Smooth (Standard), 2 = Expressive (Rich springs).
[[nodiscard]] inline int Intensity() {
	if (anim::Disabled() || !Extera::Bool(u"maw_anim_enabled"_q)) {
		return 0;
	}
	const auto raw = std::clamp(Extera::Int(u"maw_anim_intensity"_q), 0, 2);
	if (SystemReducedMotion() && raw > 1) {
		return 1;
	}
	return raw;
}

[[nodiscard]] inline bool Enabled() {
	return Intensity() > 0;
}

[[nodiscard]] inline bool HoverEnabled() {
	return Enabled() && Extera::Bool(u"maw_anim_hover"_q);
}

[[nodiscard]] inline bool MessagesEnabled() {
	return Enabled() && Extera::Bool(u"maw_anim_messages"_q);
}

[[nodiscard]] inline bool SplashEnabled() {
	return Enabled() && Extera::Bool(u"maw_anim_splash"_q);
}

[[nodiscard]] inline int SpeedPercent() {
	return std::clamp(Extera::Int(u"maw_anim_speed"_q), 50, 180);
}

[[nodiscard]] inline bool IsExpressive() {
	return Intensity() >= 2 || (Intensity() >= 1 && anim::Expressive());
}

inline void SyncAppProperty() {
	if (const auto app = QCoreApplication::instance()) {
		app->setProperty("maw_anim_intensity", Intensity());
		app->setProperty("maw_anim_hover", HoverEnabled());
		app->setProperty("maw_anim_speed", SpeedPercent());
	}
}

[[nodiscard]] inline crl::time Duration(crl::time baseMs) {
	const auto level = Intensity();
	if (level <= 0) {
		return crl::time(1);
	}
	const auto speedScale = 100. / std::max(50, SpeedPercent());
	const auto levelScale = (level == 1) ? 1.0 : 1.12;
	return std::max(crl::time(1), crl::time(std::round(baseMs * levelScale * speedScale)));
}

// MD3 Expressive motion curves:
// - Spatial springs: gentle overshoot for physical movement (position, scale, morph).
// - Effects curves: zero overshoot for opacity, color, hover fills, overlays.
[[nodiscard]] inline float64 EmphasizedDecelerate(float64 dt) {
	return details::CubicBezier(0.05, 0.7, 0.1, 1.0, dt);
}

[[nodiscard]] inline float64 EmphasizedAccelerate(float64 dt) {
	return details::CubicBezier(0.3, 0.0, 0.8, 0.15, dt);
}

[[nodiscard]] inline float64 StandardDecelerate(float64 dt) {
	return details::CubicBezier(0.0, 0.0, 0.0, 1.0, dt);
}

[[nodiscard]] inline float64 SilkyOut(float64 dt) {
	return details::CubicBezier(0.16, 1.0, 0.3, 1.0, dt);
}

[[nodiscard]] inline float64 SpringSoft(float64 dt) {
	return details::DampedSpring(dt, 0.80, 9.6);
}

[[nodiscard]] inline float64 SpringFast(float64 dt) {
	return details::DampedSpring(dt, 0.78, 12.2);
}

[[nodiscard]] inline float64 SpringDefault(float64 dt) {
	return details::DampedSpring(dt, 0.74, 10.4);
}

[[nodiscard]] inline float64 SpringBouncy(float64 dt) {
	return details::DampedSpring(dt, 0.70, 10.5);
}

[[nodiscard]] inline anim::transition SpatialFast() {
	return [](float64 delta, float64 dt) {
		return delta * (IsExpressive()
			? SpringFast(dt)
			: EmphasizedDecelerate(dt));
	};
}

[[nodiscard]] inline anim::transition SpatialDefault() {
	return [](float64 delta, float64 dt) {
		return delta * (IsExpressive()
			? SpringDefault(dt)
			: EmphasizedDecelerate(dt));
	};
}

[[nodiscard]] inline anim::transition SpatialBouncy() {
	return [](float64 delta, float64 dt) {
		return delta * (IsExpressive()
			? SpringBouncy(dt)
			: EmphasizedDecelerate(dt));
	};
}

[[nodiscard]] inline anim::transition EffectsIn() {
	return [](float64 delta, float64 dt) {
		return delta * SilkyOut(dt);
	};
}

[[nodiscard]] inline anim::transition EffectsOut() {
	return [](float64 delta, float64 dt) {
		return delta * EmphasizedAccelerate(dt);
	};
}

[[nodiscard]] inline float64 Clamp01(float64 v) {
	return std::clamp(v, 0., 1.);
}

[[nodiscard]] inline QColor LerpColor(
		const QColor &a,
		const QColor &b,
		float64 t) {
	const auto k = Clamp01(t);
	return QColor(
		int(std::round(a.red() + (b.red() - a.red()) * k)),
		int(std::round(a.green() + (b.green() - a.green()) * k)),
		int(std::round(a.blue() + (b.blue() - a.blue()) * k)),
		int(std::round(a.alpha() + (b.alpha() - a.alpha()) * k)));
}

} // namespace Maw::Motion
