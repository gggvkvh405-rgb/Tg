#include "extera/maw_glass.h"
#include "extera/maw_motion.h"
#include "extera/maw_video_bg.h"

#include "core/file_utilities.h"
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>

#include "extera/exd_md3.h"
#include "extera/extera_config.h"
#include "base/event_filter.h"
#include "base/timer.h"
#include "crl/crl.h"
#include "ui/style/style_core.h"
#include <QtGui/QConicalGradient>
#include <QtGui/QMouseEvent>
#include <QtGui/QScreen>
#include <QtWidgets/QColorDialog>
#include "lang/lang_keys.h"
#include "ui/boxes/single_choice_box.h"
#include "ui/image/image_prepare.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/userpic_view.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtGui/QLinearGradient>
#include <QtGui/QPainterPath>
#include <QtGui/QRadialGradient>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>
#include <algorithm>
#include <cmath>
#include <QtGui/QTransform>

namespace Maw::Glass {
namespace {

struct BlurCache {
	QSize windowSize;
	QSize sourceSize;
	qint64 cacheKey = 0;
	int blurStrength = -1;
	bool nightMode = false;
	bool md3eMode = false;
	QColor accent;
	QImage crisp;
	QImage blurred;
};

[[nodiscard]] bool IsPhotoWallpaper(const QImage &img) {
	if (img.isNull() || img.width() < 16 || img.height() < 16) {
		return false;
	}
	const auto c1 = img.pixelColor(img.width() / 4, img.height() / 4);
	const auto c2 = img.pixelColor(img.width() * 3 / 4, img.height() * 3 / 4);
	const auto c3 = img.pixelColor(img.width() / 2, img.height() / 2);
	const auto diff = std::abs(c1.red() - c2.red())
		+ std::abs(c1.green() - c2.green())
		+ std::abs(c1.blue() - c2.blue())
		+ std::abs(c1.red() - c3.red())
		+ std::abs(c1.green() - c3.green())
		+ std::abs(c1.blue() - c3.blue());
	return diff > 36;
}

[[nodiscard]] QImage GenerateAtmosphericBase(
		const QSize &windowSize,
		const QColor &accent,
		bool dark) {
	QImage img(windowSize, QImage::Format_ARGB32_Premultiplied);
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);

	QLinearGradient bg(0, 0, windowSize.width(), windowSize.height());
	if (dark) {
		bg.setColorAt(0.0, BlendColors(QColor(28, 24, 36), accent, 0.25));
		bg.setColorAt(0.5, BlendColors(QColor(48, 38, 52), accent, 0.42));
		bg.setColorAt(1.0, BlendColors(QColor(24, 22, 32), accent, 0.22));
	} else {
		bg.setColorAt(0.0, BlendColors(QColor(235, 228, 232), accent, 0.25));
		bg.setColorAt(0.5, BlendColors(QColor(245, 235, 240), accent, 0.35));
		bg.setColorAt(1.0, BlendColors(QColor(225, 218, 228), accent, 0.22));
	}
	p.fillRect(QRect(QPoint(), windowSize), bg);

	const auto maxDim = qreal(std::max(windowSize.width(), windowSize.height()));
	{
		QRadialGradient g1(windowSize.width() * 0.68, windowSize.height() * 0.28, maxDim * 0.55);
		auto c = BlendColors(accent, QColor(232, 174, 192), 0.45);
		c.setAlpha(dark ? 115 : 140);
		g1.setColorAt(0.0, c);
		g1.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
		p.fillRect(QRect(QPoint(), windowSize), g1);
	}
	{
		QRadialGradient g2(windowSize.width() * 0.25, windowSize.height() * 0.72, maxDim * 0.50);
		auto c = BlendColors(accent, QColor(148, 134, 186), 0.5);
		c.setAlpha(dark ? 95 : 120);
		g2.setColorAt(0.0, c);
		g2.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
		p.fillRect(QRect(QPoint(), windowSize), g2);
	}
	{
		QRadialGradient g3(windowSize.width() * 0.85, windowSize.height() * 0.82, maxDim * 0.42);
		auto c = BlendColors(accent, QColor(210, 155, 165), 0.4);
		c.setAlpha(dark ? 80 : 100);
		g3.setColorAt(0.0, c);
		g3.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
		p.fillRect(QRect(QPoint(), windowSize), g3);
	}
	return img;
}

[[nodiscard]] QImage GenerateMd3eWallpaper(
		const QSize &windowSize,
		const QColor &accent,
		bool dark) {
	QImage img(windowSize, QImage::Format_ARGB32_Premultiplied);
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);

	const auto pal = style::ComputeMd3Palette(accent, dark);
	const auto w = qreal(windowSize.width());
	const auto h = qreal(windowSize.height());
	const auto maxDim = std::max(w, h);

	// Calm, refined tonal MD3E surface gradient base.
	QLinearGradient bg(0, 0, w, h);
	bg.setColorAt(0.0, pal.surface);
	bg.setColorAt(0.55, BlendColors(pal.surface, pal.surfaceContainerLow, 0.72));
	bg.setColorAt(1.0, BlendColors(pal.surface, pal.primaryContainer, dark ? 0.16 : 0.14));
	p.fillRect(QRect(QPoint(), windowSize), bg);

	// Soft ambient tonal glow.
	{
		QRadialGradient glow(w * 0.80, h * 0.24, maxDim * 0.48);
		auto c = pal.primaryContainer;
		c.setAlpha(dark ? 64 : 82);
		glow.setColorAt(0.0, c);
		glow.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
		p.fillRect(QRect(QPoint(), windowSize), glow);
	}
	{
		QRadialGradient glow2(w * 0.44, h * 0.78, maxDim * 0.44);
		auto c = pal.secondaryContainer;
		c.setAlpha(dark ? 54 : 70);
		glow2.setColorAt(0.0, c);
		glow2.setColorAt(1.0, QColor(c.red(), c.green(), c.blue(), 0));
		p.fillRect(QRect(QPoint(), windowSize), glow2);
	}
	return img;
}

struct Md3eTargetEntry {
	QPointer<QWidget> widget;
	crl::time lastSeen = 0;
};

[[nodiscard]] std::vector<Md3eTargetEntry> &Md3eTargets() {
	static auto targets = std::vector<Md3eTargetEntry>();
	return targets;
}

void RegisterMd3eTarget(const QWidget *widget) {
	if (!widget) {
		return;
	}
	auto *mut = const_cast<QWidget*>(widget);
	const auto now = crl::now();
	auto &targets = Md3eTargets();
	for (auto &entry : targets) {
		if (entry.widget == mut) {
			entry.lastSeen = now;
			return;
		}
	}
	targets.push_back({ QPointer<QWidget>(mut), now });
}

[[nodiscard]] int AnimationTickMs(int fps) {
	const auto window = QApplication::activeWindow();
	const auto screen = (window && window->screen())
		? window->screen()
		: QGuiApplication::primaryScreen();
	const auto refresh = (screen && screen->refreshRate() > 1.)
		? screen->refreshRate()
		: 60.;
	const auto refreshCap = std::clamp(int(std::floor(refresh)), 30, 120);
	const auto capped = std::min(fps, refreshCap);
	return std::max(8, int(std::ceil(1000. / capped)));
}

void SyncMd3eWallpaperTimer() {
	static base::Timer bgTimer([] {
		if (!Md3ExpressiveMode()
			|| !Extera::Md3::Expressive()
			|| AnimIntensity() <= 0
			|| Extera::Bool(u"maw_opt_static_md3e"_q)) {
			return;
		}
		if (Extera::Bool(u"maw_opt_pause_bg"_q)
			&& QApplication::applicationState() != Qt::ApplicationActive) {
			return;
		}
		auto &targets = Md3eTargets();
		const auto now = crl::now();
		auto writeIdx = size_t(0);
		for (auto i = size_t(0); i < targets.size(); ++i) {
			auto &entry = targets[i];
			const auto w = entry.widget.data();
			if (!w || (now - entry.lastSeen) > crl::time(4000)) {
				continue;
			}
			targets[writeIdx++] = entry;
			if (w->isVisible() && !w->size().isEmpty()) {
				const auto top = w->window();
				if (top && top->isVisible() && !top->isMinimized()) {
					w->update();
				}
			}
		}
		targets.resize(writeIdx);
	});
	const auto need = Md3ExpressiveMode()
		&& Extera::Md3::Expressive()
		&& AnimIntensity() > 0
		&& !Extera::Bool(u"maw_opt_static_md3e"_q);
	if (need && !bgTimer.isActive()) {
		bgTimer.callEach(50);
	} else if (!need && bgTimer.isActive()) {
		bgTimer.cancel();
	}
}

void PaintMd3eAnimatedShapes(
		QPainter &p,
		const QSize &windowSize,
		const QColor &accent,
		bool dark) {
	if (windowSize.isEmpty()) {
		return;
	}
	SyncMd3eWallpaperTimer();

	const auto pal = style::ComputeMd3Palette(accent, dark);
	const auto w = qreal(windowSize.width());
	const auto h = qreal(windowSize.height());
	const auto minDim = std::min(w, h);
	const auto animated = Extera::Md3::Expressive()
		&& AnimIntensity() > 0
		&& !Extera::Bool(u"maw_opt_static_md3e"_q);
	const auto t = animated
		? (double(crl::now() % 600000) / 1000.0)
		: 0.0;

	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);

	// 1. Top-right organic amoeba blob — slow morph/drift + gentle breathing.
	{
		const auto scale = 1.0 + 0.032 * std::sin(t * 0.65);
		const auto blobR = minDim * 0.56 * scale;
		const auto dx = 10. * std::sin(t * 0.42);
		const auto dy = 8. * std::cos(t * 0.38);
		const auto rect = QRectF(
			w - blobR * 0.64 + dx,
			-blobR * 0.18 + dy,
			blobR,
			blobR);
		auto fill = pal.primaryContainer;
		fill.setAlpha(dark ? 118 : 138);
		p.setBrush(fill);
		p.drawPath(OrganicBlobPath(rect, 5, 0.16, 0.06, 18. + t * 6.5));
	}

	// 2. Lower-left 10-lobe scalloped cookie — smooth clockwise spin + vertical float.
	{
		const auto cookieR = minDim * 0.44 * (1.0 + 0.025 * std::cos(t * 0.55));
		const auto dy = 9. * std::sin(t * 0.48 + 1.2);
		const auto rect = QRectF(
			w * 0.34 - cookieR * 0.22,
			h - cookieR * 0.74 + dy,
			cookieR,
			cookieR);
		auto fill = pal.secondaryContainer;
		fill.setAlpha(dark ? 112 : 132);
		p.setBrush(fill);
		p.drawPath(ScallopedCookiePath(rect, 10, 0.088, 12. + t * 5.2));
	}

	// 3. Upper-center 8-lobe flower — gentle counter-rotation + soft sway.
	{
		const auto starR = minDim * 0.26 * (1.0 + 0.03 * std::sin(t * 0.72 + 2.1));
		const auto dx = 8. * std::cos(t * 0.45);
		const auto dy = 6. * std::sin(t * 0.52);
		const auto rect = QRectF(
			w * 0.44 + dx,
			h * 0.10 + dy,
			starR,
			starR);
		auto fill = pal.tertiaryContainer;
		fill.setAlpha(dark ? 105 : 124);
		p.setBrush(fill);
		p.drawPath(ScallopedCookiePath(rect, 8, 0.095, 22. - t * 6.0));
	}

	// 4. Mid-right soft 4-leaf clover — playful slow spin.
	{
		const auto cloverR = minDim * 0.20 * (1.0 + 0.028 * std::cos(t * 0.68));
		const auto cx = w * 0.68 + 7. * std::sin(t * 0.5);
		const auto cy = h * 0.48 + 7. * std::cos(t * 0.44);
		p.save();
		p.translate(cx, cy);
		p.rotate(t * 7.5);
		auto fill = pal.surfaceContainerHigh;
		fill.setAlpha(dark ? 110 : 128);
		p.setBrush(fill);
		p.drawPath(AvatarShapePath(
			QRectF(-cloverR / 2., -cloverR / 2., cloverR, cloverR),
			4,
			false));
		p.restore();
	}

	// 5. Bottom-right 12-lobe cookie — calm counter-rotation.
	{
		const auto miniR = minDim * 0.24 * (1.0 + 0.024 * std::sin(t * 0.58 + 0.7));
		const auto rect = QRectF(
			w - miniR * 0.86,
			h - miniR * 0.82 + 6. * std::cos(t * 0.46),
			miniR,
			miniR);
		auto fill = pal.tertiaryContainer;
		fill.setAlpha(dark ? 115 : 134);
		p.setBrush(fill);
		p.drawPath(ScallopedCookiePath(rect, 12, 0.09, 7. - t * 4.5));
	}

	p.restore();
}

BlurCache &Cache() {
	static BlurCache instance;
	return instance;
}

void RepaintAllWindows() {
	for (const auto top : QApplication::topLevelWidgets()) {
		if (!top || !top->isVisible()) {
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

void SyncSpinTimer() {
	static base::Timer spinTimer;
	static auto initialized = false;
	if (!initialized) {
		initialized = true;
		spinTimer.setCallback([] {
			if (!AvatarRotate() || AvatarShape() <= 0) {
				spinTimer.cancel();
				return;
			}
			if (QApplication::applicationState() != Qt::ApplicationActive) {
				return;
			}
			for (const auto top : QApplication::topLevelWidgets()) {
				if (top && top->isVisible() && !top->isMinimized()) {
					top->update();
				}
			}
		});
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				spinTimer.cancel();
			});
		}
	}
	const auto need = AvatarRotate() && AvatarShape() > 0;
	if (need && !spinTimer.isActive()) {
		spinTimer.callEach(50);
	} else if (!need && spinTimer.isActive()) {
		spinTimer.cancel();
	}
}

[[nodiscard]] QPainterPath RoundedCornerPath(
		const QRectF &rect,
		qreal tl,
		qreal tr,
		qreal br,
		qreal bl) {
	const auto maxR = std::min(rect.width(), rect.height()) / 2.;
	tl = std::clamp(tl, 0., maxR);
	tr = std::clamp(tr, 0., maxR);
	br = std::clamp(br, 0., maxR);
	bl = std::clamp(bl, 0., maxR);

	QPainterPath path;
	path.moveTo(rect.left() + tl, rect.top());
	path.lineTo(rect.right() - tr, rect.top());
	if (tr > 0.) {
		path.quadTo(rect.right(), rect.top(), rect.right(), rect.top() + tr);
	}
	path.lineTo(rect.right(), rect.bottom() - br);
	if (br > 0.) {
		path.quadTo(rect.right(), rect.bottom(), rect.right() - br, rect.bottom());
	}
	path.lineTo(rect.left() + bl, rect.bottom());
	if (bl > 0.) {
		path.quadTo(rect.left(), rect.bottom(), rect.left(), rect.bottom() - bl);
	}
	path.lineTo(rect.left(), rect.top() + tl);
	if (tl > 0.) {
		path.quadTo(rect.left(), rect.top(), rect.left() + tl, rect.top());
	}
	path.closeSubpath();
	return path;
}

[[nodiscard]] QSize ProceduralSize(const QSize &windowSize) {
	if (windowSize.isEmpty()) {
		return QSize();
	}
	const auto w = std::min(
		windowSize.width(),
		std::max(320, (windowSize.width() + 1) / 2));
	const auto h = std::min(
		windowSize.height(),
		std::max(200, (windowSize.height() + 1) / 2));
	return QSize(std::max(1, w), std::max(1, h));
}

[[nodiscard]] const QImage &EnsureWallpaper(const QSize &windowSize, bool blurred) {
	auto &c = Cache();
	const auto bg = Window::Theme::Background();
	const auto &prepared = bg->prepared();
	if (prepared.isNull() && (c.windowSize == windowSize)) {
		// While the window is being resized the theme may briefly report an
		// empty prepared background. Rebuilding from scratch in that moment
		// paints a flat colour for one frame, which is the black flash seen
		// on resize. A stale wallpaper of the right size looks much better.
		if (!blurred && !c.crisp.isNull()) {
			return c.crisp;
		} else if (blurred && !c.blurred.isNull()) {
			return c.blurred;
		}
	}
	const auto blur = BlurStrength();
	const auto night = Window::Theme::IsNightMode();
	const auto md3e = Md3ExpressiveMode();
	const auto accent = AccentColor();
	const auto key = prepared.isNull() ? qint64(0) : prepared.cacheKey();

	const auto metaMatch = (c.windowSize == windowSize)
		&& (c.sourceSize == prepared.size())
		&& (c.cacheKey == key)
		&& (c.blurStrength == blur)
		&& (c.nightMode == night)
		&& (c.md3eMode == md3e)
		&& (c.accent == accent);
	if (!metaMatch) {
		c.windowSize = windowSize;
		c.sourceSize = prepared.size();
		c.cacheKey = key;
		c.blurStrength = blur;
		c.nightMode = night;
		c.md3eMode = md3e;
		c.accent = accent;
		c.crisp = QImage();
		c.blurred = QImage();
	}
	if (windowSize.isEmpty()) {
		return c.crisp;
	}

	const auto makeCrisp = [&](const QSize &targetSize, bool useProceduralScale) -> QImage {
		if (md3e) {
			return GenerateMd3eWallpaper(
				useProceduralScale ? ProceduralSize(targetSize) : targetSize,
				accent,
				night);
		} else if (IsPhotoWallpaper(prepared)) {
			const auto scaled = prepared.scaled(
				targetSize,
				Qt::KeepAspectRatioByExpanding,
				Qt::SmoothTransformation);
			const auto x = std::max(0, (scaled.width() - targetSize.width()) / 2);
			const auto y = std::max(0, (scaled.height() - targetSize.height()) / 2);
			return scaled.copy(x, y, targetSize.width(), targetSize.height())
				.convertToFormat(QImage::Format_ARGB32_Premultiplied);
		}
		return GenerateAtmosphericBase(
			useProceduralScale ? ProceduralSize(targetSize) : targetSize,
			accent,
			night);
	};

	if (!blurred) {
		if (c.crisp.isNull()) {
			if (blur == 0 && !c.blurred.isNull()
				&& (md3e || !IsPhotoWallpaper(prepared) || c.blurred.size() == windowSize)) {
				c.crisp = c.blurred;
			} else {
				c.crisp = makeCrisp(windowSize, true);
			}
		}
		return c.crisp;
	}

	if (c.blurred.isNull()) {
		if (blur > 0) {
			const auto factor = std::clamp(blur / 8., 1.5, 6.0);
			const auto smallSize = QSize(
				std::max(16, int(windowSize.width() / factor)),
				std::max(16, int(windowSize.height() / factor)));
			auto small = !c.crisp.isNull()
				? c.crisp.scaled(
					smallSize,
					Qt::IgnoreAspectRatio,
					Qt::FastTransformation)
				: makeCrisp(smallSize, false);
			const auto passes = std::clamp((blur + 11) / 12, 1, 4);
			for (auto i = 0; i < passes; ++i) {
				small = Images::Blur(std::move(small), true);
			}
			c.blurred = std::move(small);
		} else {
			c.blurred = !c.crisp.isNull()
				? c.crisp
				: makeCrisp(windowSize, true);
		}
	}
	return c.blurred;
}

[[nodiscard]] QColor GlassBorderColor(bool dark, bool active = false) {
	if (dark) {
		return active
			? QColor(255, 255, 255, 48)
			: QColor(255, 255, 255, 28);
	}
	return active
		? QColor(255, 255, 255, 165)
		: QColor(255, 255, 255, 110);
}

struct AccentPreset {
	QString name;
	QString hex;
};

[[nodiscard]] bool IsRussianUi() {
	const auto s = tr::lng_menu_settings(tr::now);
	return s.contains(QChar(0x041D)) || s.contains(QChar(0x043D));
}

[[nodiscard]] const std::vector<AccentPreset> &AccentPresets() {
	static const auto listRu = std::vector<AccentPreset>{
		{ QString::fromUtf8("\xD0\xA4\xD0\xB8\xD0\xBE\xD0\xBB\xD0\xB5\xD1\x82\xD0\xBE\xD0\xB2\xD1\x8B\xD0\xB9"), u"#9B72F2"_q },
		{ QString::fromUtf8("\xD0\xA2\xD1\x91\xD0\xBF\xD0\xBB\xD1\x8B\xD0\xB9 \xD0\xBF\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD0\xBA"), u"#E89B82"_q },
		{ QString::fromUtf8("\xD0\xAF\xD0\xB3\xD0\xBE\xD0\xB4\xD0\xBD\xD0\xB0\xD1\x8F \xD1\x80\xD0\xBE\xD0\xB7\xD0\xB0"), u"#D48C9E"_q },
		{ QString::fromUtf8("\xD0\x9C\xD1\x8F\xD1\x82\xD0\xBD\xD1\x8B\xD0\xB9 \xD1\x88\xD0\xB0\xD0\xBB\xD1\x84\xD0\xB5\xD0\xB9"), u"#7DAEA3"_q },
		{ QString::fromUtf8("\xD0\x9D\xD0\xB5\xD0\xB1\xD0\xB5\xD1\x81\xD0\xBD\xD1\x8B\xD0\xB9"), u"#6BA3D6"_q },
		{ QString::fromUtf8("\xD0\x9F\xD1\x8B\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xB0\xD1\x8F \xD1\x81\xD0\xB8\xD1\x80\xD0\xB5\xD0\xBD\xD1\x8C"), u"#A6979C"_q },
	};
	static const auto listEn = std::vector<AccentPreset>{
		{ u"Expressive Violet"_q, u"#9B72F2"_q },
		{ u"Warm Peach"_q, u"#E89B82"_q },
		{ u"Berry Rose"_q, u"#D48C9E"_q },
		{ u"Sage Mint"_q, u"#7DAEA3"_q },
		{ u"Ocean Sky"_q, u"#6BA3D6"_q },
		{ u"Dusty Mauve"_q, u"#A6979C"_q },
	};
	return IsRussianUi() ? listRu : listEn;
}

} // namespace

bool Enabled() {
	return Extera::Bool(u"maw_glass"_q);
}

bool BaseMd3Mode() {
	return !Enabled()
		&& Extera::Md3::Enabled()
		&& Extera::Bool(u"maw_base_md3"_q);
}

bool Md3ExpressiveMode() {
	return !Enabled()
		&& Extera::Md3::Enabled()
		&& !Extera::Bool(u"maw_base_md3"_q);
}

void SyncMd3Palette() {
	style::SetMd3Accent(AccentColor());
	style::SetMd3ExpressiveSurface(Md3ExpressiveMode());
	SyncMd3eWallpaperTimer();
	if (const auto app = QCoreApplication::instance()) {
		const auto fps = std::clamp(Extera::Int(u"maw_anim_fps"_q), 30, 240);
		app->setProperty("maw_anim_tick_ms", AnimationTickMs(fps));
	}
	Maw::Motion::SyncAppProperty();
}

bool Frameless() {
	return Extera::Bool(u"maw_frameless"_q);
}

int BlurStrength() {
	return std::clamp(Extera::Int(u"maw_glass_blur"_q), 0, 48);
}

int PanelOpacity() {
	return std::clamp(Extera::Int(u"maw_glass_opacity"_q), 15, 85);
}

int BubbleOpacity() {
	return std::clamp(Extera::Int(u"maw_glass_bubble_opacity"_q), 20, 95);
}

bool BorderEnabled() {
	return Enabled() && Extera::Bool(u"maw_glass_border"_q);
}

bool UnifiedBackground() {
	return Enabled() && Extera::Bool(u"maw_glass_unified_bg"_q);
}

bool ShouldUseAtmosphericWallpaper() {
	if (Md3ExpressiveMode() || UnifiedBackground()) {
		return true;
	}
	return false;
}

int CornerRadius() {
	return std::clamp(Extera::Int(u"maw_glass_radius"_q), 8, 28);
}

QColor AccentColor() {
	const auto hex = Extera::String(u"maw_accent_color"_q);
	const auto parsed = QColor(hex);
	return parsed.isValid() ? parsed : QColor(166, 151, 156);
}

int AnimIntensity() {
	if (!Extera::Bool(u"maw_anim_enabled"_q)) {
		return 0;
	}
	return std::clamp(Extera::Int(u"maw_anim_intensity"_q), 0, 2);
}

int AvatarShape() {
	return std::clamp(Extera::Int(u"maw_avatar_shape"_q), 0, 8);
}

bool AvatarRotate() {
	return Extera::Bool(u"maw_avatar_rotate"_q);
}

QPainterPath AvatarShapePath(const QRectF &rect, int shape, bool rotate) {
	QPainterPath path;
	if (rect.isEmpty()) {
		return path;
	}
	const auto cx = rect.center().x();
	const auto cy = rect.center().y();
	const auto r = std::min(rect.width(), rect.height()) / 2.;
	constexpr auto kPi = 3.14159265358979323846;

	if (shape == 1) {
		const auto rad = r * 0.48;
		path.addRoundedRect(rect, rad, rad);
	} else if (shape == 2) {
		const auto rad = r * 0.08;
		path.addRoundedRect(rect, rad, rad);
	} else if (shape == 3 || shape == 5 || shape == 6) {
		// Scalloped / Cookie (3: 10 lobes), Burst (5: 12 points), Sun (6: 8 lobes)
		const auto lobes = (shape == 3) ? 10 : (shape == 5) ? 12 : 8;
		const auto amp = (shape == 3) ? 0.08 : (shape == 5) ? 0.13 : 0.10;
		const auto baseR = r * (1.0 - amp);
		const auto steps = lobes * 8;
		for (auto i = 0; i <= steps; ++i) {
			const auto angle = (2. * kPi * i) / steps;
			const auto wave = std::cos(lobes * angle);
			const auto rad = baseR + r * amp * wave;
			const auto pt = QPointF(cx + rad * std::cos(angle), cy + rad * std::sin(angle));
			if (i == 0) path.moveTo(pt);
			else path.lineTo(pt);
		}
		path.closeSubpath();
	} else if (shape == 4) {
		// 4-leaf Clover
		const auto steps = 96;
		for (auto i = 0; i <= steps; ++i) {
			const auto angle = (2. * kPi * i) / steps;
			const auto wave = std::cos(4. * angle + kPi);
			const auto rad = r * (0.84 + 0.15 * wave);
			const auto pt = QPointF(cx + rad * std::cos(angle), cy + rad * std::sin(angle));
			if (i == 0) path.moveTo(pt);
			else path.lineTo(pt);
		}
		path.closeSubpath();
	} else if (shape == 7 || shape == 8) {
		// Pentagon (7) or Hexagon (8) with smooth rounded vertices
		const auto sides = (shape == 7) ? 5 : 6;
		const auto offset = (sides == 5) ? (-kPi / 2.) : (-kPi / 6.);
		std::vector<QPointF> pts;
		pts.reserve(sides);
		for (auto i = 0; i < sides; ++i) {
			const auto a = offset + (2. * kPi * i) / sides;
			pts.emplace_back(cx + r * 0.96 * std::cos(a), cy + r * 0.96 * std::sin(a));
		}
		const auto blend = 0.22;
		for (auto i = 0; i < sides; ++i) {
			const auto &prev = pts[(i + sides - 1) % sides];
			const auto &curr = pts[i];
			const auto &next = pts[(i + 1) % sides];
			const auto p1 = curr + (prev - curr) * blend;
			const auto p2 = curr + (next - curr) * blend;
			if (i == 0) path.moveTo(p1);
			else path.lineTo(p1);
			path.quadTo(curr, p2);
		}
		path.closeSubpath();
	} else {
		path.addEllipse(rect);
	}

	if (rotate && shape > 0) {
		SyncSpinTimer();
		const auto angle = std::fmod(
			double(crl::now() % 8000) * 360.0 / 8000.0,
			360.0);
		QTransform tr;
		tr.translate(cx, cy);
		tr.rotate(angle);
		tr.translate(-cx, -cy);
		path = tr.map(path);
	}
	return path;
}

QPainterPath ScallopedCookiePath(
		const QRectF &rect,
		int lobes,
		qreal amplitude,
		qreal rotationDeg) {
	QPainterPath path;
	if (rect.isEmpty() || lobes < 3) {
		return path;
	}
	const auto cx = rect.center().x();
	const auto cy = rect.center().y();
	const auto r = std::min(rect.width(), rect.height()) / 2.;
	constexpr auto kPi = 3.14159265358979323846;
	const auto rot = rotationDeg * kPi / 180.;
	const auto baseR = r * (1.0 - amplitude);
	const auto steps = lobes * 12;
	for (auto i = 0; i <= steps; ++i) {
		const auto a = (2. * kPi * i) / steps;
		const auto rad = baseR + r * amplitude * std::cos(lobes * a);
		const auto pt = QPointF(
			cx + rad * std::cos(a + rot),
			cy + rad * std::sin(a + rot));
		if (i == 0) path.moveTo(pt);
		else path.lineTo(pt);
	}
	path.closeSubpath();
	return path;
}

QPainterPath OrganicBlobPath(
		const QRectF &rect,
		int lobes,
		qreal amp1,
		qreal amp2,
		qreal phaseDeg) {
	QPainterPath path;
	if (rect.isEmpty()) {
		return path;
	}
	const auto cx = rect.center().x();
	const auto cy = rect.center().y();
	const auto rx = rect.width() / 2.;
	const auto ry = rect.height() / 2.;
	constexpr auto kPi = 3.14159265358979323846;
	const auto phase = phaseDeg * kPi / 180.;
	const auto steps = 128;
	for (auto i = 0; i <= steps; ++i) {
		const auto a = (2. * kPi * i) / steps;
		const auto wave = 1.0 - amp1 - amp2
			+ amp1 * std::cos(lobes * a + phase)
			+ amp2 * std::sin((lobes - 2) * a - phase * 0.7);
		const auto pt = QPointF(
			cx + rx * wave * std::cos(a),
			cy + ry * wave * std::sin(a));
		if (i == 0) path.moveTo(pt);
		else path.lineTo(pt);
	}
	path.closeSubpath();
	return path;
}

void PaintMd3eDecorations(QPainter &p, const QRect &rect, bool subtle) {
	if (rect.isEmpty()) {
		return;
	}
	const auto dark = Window::Theme::IsNightMode();
	const auto pal = style::ComputeMd3Palette(AccentColor(), dark);
	const auto w = qreal(rect.width());
	const auto h = qreal(rect.height());
	const auto minDim = std::min(w, h);
	const auto alphaMul = subtle ? 0.62 : 0.90;
	const auto t = Extera::Md3::Expressive()
		? (double(crl::now() % 600000) / 1000.0)
		: 0.0;

	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);

	// Top-right organic amoeba blob.
	{
		const auto s = std::clamp(minDim * 0.56, 150., 360.);
		const auto r = QRectF(rect.right() - s * 0.56, rect.top() - s * 0.24, s, s);
		auto c = pal.primaryContainer;
		c.setAlpha(int((dark ? 135 : 155) * alphaMul));
		p.setBrush(c);
		p.drawPath(OrganicBlobPath(r, 5, 0.15, 0.06, 20. + t * 5.0));
	}

	// Bottom-left 10-lobe scalloped cookie.
	{
		const auto s = std::clamp(minDim * 0.44, 120., 280.);
		const auto r = QRectF(rect.left() - s * 0.30, rect.bottom() - s * 0.68, s, s);
		auto c = pal.secondaryContainer;
		c.setAlpha(int((dark ? 128 : 148) * alphaMul));
		p.setBrush(c);
		p.drawPath(ScallopedCookiePath(r, 10, 0.088, 14. + t * 4.5));
	}

	// Small 12-lobe cookie near bottom-right (clean, no outline).
	{
		const auto s = std::clamp(minDim * 0.24, 72., 155.);
		const auto r = QRectF(rect.right() - s * 0.72, rect.bottom() - s * 0.78, s, s);
		auto c = pal.tertiaryContainer;
		c.setAlpha(int((dark ? 125 : 145) * alphaMul));
		p.setBrush(c);
		p.drawPath(ScallopedCookiePath(r, 12, 0.09, 6. - t * 4.0));
	}

	p.restore();
}

void InvalidateCache() {
	Cache() = BlurCache{};
}

void TrimMemory(bool aggressive) {
	const auto agg = aggressive || Extera::Bool(u"maw_opt_aggressive_gc"_q);
	auto &c = Cache();
	if (agg) {
		c = BlurCache{};
	} else {
		if (!ShouldUseAtmosphericWallpaper()) {
			c.crisp = QImage();
		}
		if (Md3ExpressiveMode()
			|| BaseMd3Mode()
			|| !Enabled()
			|| !UnifiedBackground()
			|| Extera::Bool(u"maw_opt_lite_glass"_q)) {
			c.blurred = QImage();
		}
		if (c.crisp.isNull() && c.blurred.isNull()) {
			c = BlurCache{};
		}
	}

	auto &targets = Md3eTargets();
	const auto now = crl::now();
	auto writeIdx = size_t(0);
	for (auto i = size_t(0); i < targets.size(); ++i) {
		const auto &entry = targets[i];
		const auto w = entry.widget.data();
		if (!w || (now - entry.lastSeen) > crl::time(4000) || (agg && !w->isVisible())) {
			continue;
		}
		targets[writeIdx++] = entry;
	}
	targets.resize(writeIdx);
	if (agg || targets.capacity() > 16) {
		targets.shrink_to_fit();
	}
	SyncMd3eWallpaperTimer();
	SyncSpinTimer();
}

QColor BlendColors(QColor a, QColor b, float64 t) {
	t = std::clamp(t, 0., 1.);
	return QColor(
		int(a.red() + (b.red() - a.red()) * t),
		int(a.green() + (b.green() - a.green()) * t),
		int(a.blue() + (b.blue() - a.blue()) * t),
		int(a.alpha() + (b.alpha() - a.alpha()) * t));
}

void PaintWallpaperSlice(
		QPainter &p,
		const QWidget *widget,
		const QRect &rect,
		bool blurred) {
	if (!widget || rect.isEmpty()) {
		return;
	}
	if (Maw::VideoBg::Paint(p, widget, rect, blurred)) {
		return;
	}
	const auto topLevel = widget->window();
	const auto windowSize = topLevel ? topLevel->size() : widget->size();
	if (windowSize.isEmpty()) {
		return;
	}
	const auto origin = topLevel
		? widget->mapTo(topLevel, rect.topLeft())
		: rect.topLeft();

	const auto &img = EnsureWallpaper(windowSize, blurred);
	if (!img.isNull()) {
		if (img.size() == windowSize) {
			const auto src = QRect(origin, rect.size());
			if (!img.rect().contains(src)) {
				p.fillRect(rect, st::windowBg->c);
			}
			p.drawImage(rect, img, src);
		} else {
			if (!QRect(QPoint(), windowSize).contains(QRect(origin, rect.size()))) {
				p.fillRect(rect, st::windowBg->c);
			}
			const auto sx = qreal(img.width()) / std::max(1, windowSize.width());
			const auto sy = qreal(img.height()) / std::max(1, windowSize.height());
			const auto srcF = QRectF(
				origin.x() * sx,
				origin.y() * sy,
				rect.width() * sx,
				rect.height() * sy);
			p.save();
			p.setRenderHint(QPainter::SmoothPixmapTransform, true);
			p.drawImage(QRectF(rect), img, srcF);
			p.restore();
		}
		if (Md3ExpressiveMode() && !blurred) {
			RegisterMd3eTarget(widget);
			p.save();
			p.setClipRect(rect);
			p.translate(rect.topLeft() - origin);
			PaintMd3eAnimatedShapes(
				p,
				windowSize,
				AccentColor(),
				Window::Theme::IsNightMode());
			p.restore();
		}
		return;
	}
	p.fillRect(rect, st::windowBg->c);
}

void PaintGlassPanel(
		QPainter &p,
		const QWidget *widget,
		const QRectF &rect,
		qreal radius,
		qreal tintOpacity,
		const QColor &tintOverride,
		bool withBorder) {
	if (rect.isEmpty()) {
		return;
	}
	const auto dark = Window::Theme::IsNightMode();
	if (BaseMd3Mode()) {
		const auto base = dark ? QColor(20, 19, 25) : QColor(246, 244, 250);
		const auto surface = BlendColors(base, AccentColor(), dark ? 0.11 : 0.07);
		p.save();
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(surface);
		if (radius > 0.) {
			p.drawRoundedRect(rect, radius, radius);
			if (withBorder) {
				p.setBrush(Qt::NoBrush);
				p.setPen(QPen(BlendColors(surface, AccentColor(), 0.28), 1.));
				p.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
			}
		} else {
			p.drawRect(rect);
		}
		p.restore();
		return;
	}
	if (Md3ExpressiveMode()) {
		const auto pal = style::ComputeMd3Palette(AccentColor(), dark);
		const auto surface = tintOverride.isValid()
			? BlendColors(
				(radius > 0.) ? pal.surfaceContainerHigh : pal.surfaceContainerLow,
				tintOverride,
				0.35)
			: ((radius > 0.) ? pal.surfaceContainerHigh : pal.surfaceContainerLow);
		p.save();
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(surface);
		if (radius > 0.) {
			const auto expressiveR = std::min(
				std::max(radius, 20.),
				std::min(rect.width(), rect.height()) / 2.);
			p.drawRoundedRect(rect, expressiveR, expressiveR);
		} else {
			p.drawRect(rect);
		}
		p.restore();
		return;
	}
	const auto alpha = (tintOpacity >= 0.)
		? std::clamp(tintOpacity, 0., 1.)
		: (PanelOpacity() / 100.);

	QColor tint = tintOverride.isValid()
		? tintOverride
		: (dark ? QColor(24, 22, 28) : QColor(250, 248, 252));
	tint.setAlphaF(alpha);

	p.save();
	auto hq = PainterHighQualityEnabler(p);

	if (radius > 0.) {
		QPainterPath clip;
		clip.addRoundedRect(rect, radius, radius);
		p.setClipPath(clip, Qt::IntersectClip);
	}

	if (UnifiedBackground() && widget && !Extera::Bool(u"maw_opt_lite_glass"_q)) {
		PaintWallpaperSlice(p, widget, rect.toAlignedRect(), true);
	} else if (UnifiedBackground() && Extera::Bool(u"maw_opt_lite_glass"_q)) {
		const auto flatBase = dark ? QColor(20, 19, 26) : QColor(242, 240, 248);
		p.setPen(Qt::NoPen);
		p.setBrush(BlendColors(flatBase, AccentColor(), dark ? 0.08 : 0.05));
		p.drawRect(rect);
	}

	p.setPen(Qt::NoPen);
	p.setBrush(tint);
	p.drawRect(rect);

	if (withBorder && BorderEnabled() && radius > 0.) {
		const auto borderRect = rect.adjusted(0.5, 0.5, -0.5, -0.5);
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(GlassBorderColor(dark, false), 1.));
		p.drawRoundedRect(borderRect, radius, radius);
	}

	p.restore();
}

void PaintGlassPill(
		QPainter &p,
		const QRectF &rect,
		qreal radius,
		const QColor &tintColor,
		qreal opacity,
		bool active,
		bool withBorder) {
	if (rect.isEmpty() || opacity <= 0.) {
		return;
	}
	const auto dark = Window::Theme::IsNightMode();
	const auto accent = tintColor.isValid() ? tintColor : AccentColor();
	const auto md3Only = Md3ExpressiveMode();
	const auto baseMd3 = BaseMd3Mode();

	p.save();
	auto hq = PainterHighQualityEnabler(p);

	QColor fill;
	if (baseMd3) {
		const auto base = dark ? QColor(32, 30, 38) : QColor(235, 232, 242);
		fill = BlendColors(base, accent, active ? 0.36 : 0.14);
		fill.setAlphaF(std::clamp(opacity, 0., 1.) * (active ? 0.95 : 0.7));
	} else if (md3Only) {
		const auto pal = style::ComputeMd3Palette(accent, dark);
		fill = active ? pal.primaryContainer : pal.surfaceContainerHighest;
		fill.setAlphaF(std::clamp(opacity, 0., 1.) * (active ? 0.96 : 0.72));
	} else {
		fill = active
			? BlendColors(accent, QColor(255, 255, 255), dark ? 0.12 : 0.25)
			: QColor(255, 255, 255);
		fill.setAlphaF((active ? 0.26 : 0.11) * std::clamp(opacity, 0., 1.));
	}

	const auto pillR = md3Only
		? std::min(std::max(radius, 18.), std::min(rect.width(), rect.height()) / 2.)
		: radius;
	p.setPen(Qt::NoPen);
	p.setBrush(fill);
	p.drawRoundedRect(rect, pillR, pillR);

	if (!md3Only && withBorder && BorderEnabled()) {
		auto border = active
			? BlendColors(accent, QColor(255, 255, 255), 0.45)
			: GlassBorderColor(dark, false);
		border.setAlphaF((active ? 0.34 : 0.16) * std::clamp(opacity, 0., 1.));
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(border, 1.));
		p.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), pillR, pillR);
	}

	p.restore();
}

void PaintGlassBubble(
		QPainter &p,
		const QRectF &rect,
		qreal topLeftR,
		qreal topRightR,
		qreal bottomLeftR,
		qreal bottomRightR,
		bool outbg,
		bool selected,
		const QColor &baseColor) {
	if (rect.isEmpty()) {
		return;
	}
	const auto dark = Window::Theme::IsNightMode();
	const auto accent = AccentColor();
	const auto md3Only = Md3ExpressiveMode();
	const auto baseMd3 = BaseMd3Mode();
	const auto alpha = (md3Only || baseMd3) ? 1.0 : std::clamp(BubbleOpacity() / 100., 0.2, 0.95);

	QColor fill;
	QColor md3Border;
	if (baseMd3) {
		if (selected) {
			fill = BlendColors(baseColor, accent, 0.45);
		} else if (outbg) {
			fill = BlendColors(dark ? QColor(38, 34, 46) : QColor(234, 228, 242), accent, dark ? 0.38 : 0.30);
		} else {
			fill = BlendColors(dark ? QColor(28, 27, 34) : QColor(248, 247, 252), accent, 0.08);
		}
		fill.setAlpha(255);
	} else if (md3Only) {
		const auto pal = style::ComputeMd3Palette(accent, dark);
		if (selected) {
			fill = BlendColors(pal.primaryContainer, pal.primary, 0.32);
		} else if (outbg) {
			fill = pal.primaryContainer;
		} else {
			fill = pal.surfaceContainerHigh;
		}
		fill.setAlpha(255);
		md3Border = outbg ? pal.primary : pal.outlineVariant;
		md3Border.setAlpha(outbg ? (dark ? 52 : 70) : (dark ? 55 : 80));
	} else if (selected) {
		fill = BlendColors(baseColor, accent, 0.42);
		fill.setAlphaF(std::min(0.88, alpha + 0.18));
	} else if (outbg) {
		fill = BlendColors(
			QColor(255, 255, 255),
			accent,
			dark ? 0.22 : 0.35);
		fill.setAlphaF(std::clamp(alpha * (dark ? 0.42 : 0.72), 0.16, 0.72));
	} else {
		fill = dark
			? BlendColors(QColor(34, 32, 40), baseColor, 0.25)
			: BlendColors(QColor(255, 255, 255), baseColor, 0.25);
		fill.setAlphaF(std::max(0.28, alpha - 0.08));
	}

	const auto path = RoundedCornerPath(
		rect,
		topLeftR,
		topRightR,
		bottomRightR,
		bottomLeftR);

	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.fillPath(path, fill);

	if (!md3Only && BorderEnabled()) {
		auto border = outbg
			? BlendColors(accent, QColor(255, 255, 255), 0.55)
			: GlassBorderColor(dark, selected);
		border.setAlpha(outbg ? (dark ? 70 : 120) : (dark ? 36 : 125));
		p.strokePath(
			RoundedCornerPath(
				rect.adjusted(0.5, 0.5, -0.5, -0.5),
				std::max(0., topLeftR - 0.5),
				std::max(0., topRightR - 0.5),
				std::max(0., bottomRightR - 0.5),
				std::max(0., bottomLeftR - 0.5)),
			QPen(border, 1.));
	}
	p.restore();
}

void BuildSettingsContent(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> content) {

		// Live Glassmorphism Preview Card
		const auto preview = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		preview->resize(preview->width(), 168);
		preview->paintRequest() | rpl::on_next([=](QRect clip) {
			QPainter p(preview);
			auto hq = PainterHighQualityEnabler(p);
			const auto r = preview->rect();
			const auto accent = AccentColor();
			const auto dark = Window::Theme::IsNightMode();
			const auto md3e = Md3ExpressiveMode();
			const auto rad = qreal(md3e ? std::max(CornerRadius(), 20) : CornerRadius());

			QPainterPath outerClip;
			outerClip.addRoundedRect(r, rad, rad);
			p.setClipPath(outerClip);

			if (md3e) {
				const auto pal = style::ComputeMd3Palette(accent, dark);
				p.setPen(Qt::NoPen);
				p.setBrush(pal.surface);
				p.drawRect(r);
				// Expressive background shapes inside preview.
				auto blobC = pal.primaryContainer;
				blobC.setAlpha(dark ? 150 : 170);
				p.setBrush(blobC);
				p.drawPath(OrganicBlobPath(QRectF(r.right() - 78, r.top() - 22, 108, 108), 5, 0.16, 0.06, 18.));
				auto cookieC = pal.tertiaryContainer;
				cookieC.setAlpha(dark ? 140 : 165);
				p.setBrush(cookieC);
				p.drawPath(ScallopedCookiePath(QRectF(r.right() - 48, r.bottom() - 46, 54, 54), 10, 0.09, 10.));
			} else {
				// Simulated wallpaper gradient
				QLinearGradient grad(r.topLeft(), r.bottomRight());
				grad.setColorAt(0., BlendColors(QColor(46, 38, 54), accent, 0.35));
				grad.setColorAt(0.55, BlendColors(QColor(82, 66, 78), accent, 0.45));
				grad.setColorAt(1., BlendColors(QColor(34, 30, 42), accent, 0.25));
				p.setPen(Qt::NoPen);
				p.setBrush(grad);
				p.drawRect(r);
			}

			const auto pad = 10;
			const auto listW = r.width() * 38 / 100;
			const auto listR = QRectF(r.x() + pad, r.y() + pad, listW, r.height() - pad * 2);
			const auto chatR = QRectF(listR.right() + pad, r.y() + pad, r.width() - listW - pad * 3, r.height() - pad * 2);

			const auto pal = style::ComputeMd3Palette(accent, dark);
			const auto panelAlpha = PanelOpacity() / 100.;
			QColor glassTint(28, 25, 34);
			glassTint.setAlphaF(panelAlpha);
			p.setBrush(md3e ? pal.surfaceContainerLow : glassTint);
			p.drawRoundedRect(listR, rad * 0.75, rad * 0.75);
			if (!md3e && BorderEnabled()) {
				p.setPen(QPen(QColor(255, 255, 255, 36), 1.));
				p.drawRoundedRect(listR.adjusted(0.5, 0.5, -0.5, -0.5), rad * 0.7, rad * 0.7);
				p.setPen(Qt::NoPen);
			}

			// Active chat pill in preview
			const auto pillR = QRectF(listR.x() + 6, listR.y() + 34, listR.width() - 12, 34);
			PaintGlassPill(p, pillR, md3e ? 17. : (rad * 0.55), accent, 1., true, true);
			const auto avR = QRectF(pillR.x() + 7, pillR.y() + 6, 22, 22);
			if (md3e) {
				auto halo = pal.tertiary;
				halo.setAlpha(155);
				p.setBrush(halo);
				p.drawPath(ScallopedCookiePath(avR.translated(1.5, -1.5), 10, 0.11, 18.));
				p.setBrush(pal.primary);
				p.drawPath(ScallopedCookiePath(avR, 10, 0.09, 0.));
			} else {
				p.setBrush(accent);
				p.drawEllipse(avR);
			}
			p.setBrush(md3e ? pal.onPrimaryContainer : QColor(255, 255, 255, 210));
			p.drawRoundedRect(QRectF(pillR.x() + 35, pillR.y() + 10, pillR.width() - 48, 5), 2.5, 2.5);
			auto subC = md3e ? pal.onPrimaryContainer : QColor(255, 255, 255);
			subC.setAlpha(125);
			p.setBrush(subC);
			p.drawRoundedRect(QRectF(pillR.x() + 35, pillR.y() + 20, pillR.width() - 62, 4), 2., 2.);

			// Incoming & outgoing bubbles
			const auto inB = QRectF(chatR.x() + 4, chatR.y() + 14, chatR.width() * 0.62, 32);
			PaintGlassBubble(p, inB, 16, 16, 5, 16, false, false, QColor(42, 40, 48));
			const auto outB = QRectF(chatR.right() - chatR.width() * 0.65 - 4, chatR.y() + 56, chatR.width() * 0.65, 34);
			PaintGlassBubble(p, outB, 16, 16, 16, 5, true, false, accent);

			// Floating compose pill + expressive squircle FAB send button
			const auto composeR = QRectF(chatR.x() + 4, chatR.bottom() - 32, chatR.width() - 38, 26);
			p.setBrush(md3e ? pal.surfaceContainerHigh : glassTint);
			p.drawRoundedRect(composeR, 13, 13);
			const auto fabR = QRectF(composeR.right() + 6, composeR.y(), 26, 26);
			p.setBrush(md3e ? pal.primary : accent);
			if (md3e) {
				p.drawRoundedRect(fabR, 9., 9.);
			} else {
				p.drawEllipse(fabR);
			}
		}, preview->lifetime());

		const auto addToggle = [&](rpl::producer<QString> label, const QString &key) {
			const auto btn = content->add(object_ptr<Ui::SettingsButton>(
				content,
				std::move(label),
				st::settingsButtonNoIcon));
			btn->toggleOn(rpl::single(Extera::Bool(key)));
			btn->toggledValue() | rpl::skip(1) | rpl::on_next([=](bool value) {
				Extera::Config::Instance().setBool(key, value);
				SyncMd3Palette();
				InvalidateCache();
				preview->update();
				RepaintAllWindows();
			}, btn->lifetime());
		};

		// 4-way Style Mode Switcher (with spring sliding active indicator)
		Ui::AddSubsectionTitle(content, tr::lng_maw_style_mode());
		const auto styleStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		styleStrip->resize(styleStrip->width(), 44);
		styleStrip->setCursor(style::cur_pointer);
		struct StyleStripState {
			Ui::Animations::Simple slideAnim;
			float64 currentPos = 0.;
			int lastMode = -1;
		};
		const auto styleState = styleStrip->lifetime().make_state<StyleStripState>();
		const auto currentStyleMode = [] {
			return Enabled()
				? 0
				: BaseMd3Mode()
				? 2
				: (Extera::Md3::Enabled() ? 1 : 3);
		};
		styleState->lastMode = currentStyleMode();
		styleState->currentPos = float64(styleState->lastMode);
		styleStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(styleStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto mode = currentStyleMode();
			if (styleState->lastMode != mode) {
				const auto from = styleState->slideAnim.value(styleState->currentPos);
				styleState->lastMode = mode;
				styleState->currentPos = float64(mode);
				styleState->slideAnim.start(
					[=] { styleStrip->update(); },
					from,
					float64(mode),
					Maw::Motion::Duration(320),
					Maw::Motion::SpatialDefault());
			}
			const auto animPos = styleState->slideAnim.value(styleState->currentPos);
			const auto accent = AccentColor();
			const auto cellW = qreal(styleStrip->width()) / 4.;
			const auto labels = std::array<QString, 4>{
				u"Glass + MD3E"_q,
				u"MD3E"_q,
				u"baseMD3"_q,
				u"Telegram"_q,
			};
			// Draw subtle base cells first
			for (auto i = 0; i < 4; ++i) {
				const auto cell = QRectF(i * cellW + 2.5, 2., cellW - 5., styleStrip->height() - 4.);
				PaintGlassPill(p, cell, 12., accent, 0.30, false, true);
			}
			// Draw spring-sliding active pill
			const auto activeRect = QRectF(
				animPos * cellW + 2.5,
				2.,
				cellW - 5.,
				styleStrip->height() - 4.);
			PaintGlassPill(p, activeRect, 12., accent, 1., true, true);
			// Draw labels
			for (auto i = 0; i < 4; ++i) {
				const auto cell = QRectF(i * cellW + 2.5, 2., cellW - 5., styleStrip->height() - 4.);
				const auto dist = std::clamp(1. - std::abs(animPos - float64(i)), 0., 1.);
				p.setPen(Maw::Motion::LerpColor(st::windowSubTextFg->c, st::windowFg->c, dist));
				p.setFont((dist > 0.5) ? st::semiboldFont : st::normalFont);
				p.drawText(cell, Qt::AlignCenter, labels[i]);
			}
		}, styleStrip->lifetime());
		base::install_event_filter(styleStrip, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto idx = std::clamp(int(me->pos().x() * 4 / std::max(1, styleStrip->width())), 0, 3);
				const auto md3On = (idx != 3);
				Extera::Config::Instance().setBool(u"maw_glass"_q, idx == 0);
				Extera::Config::Instance().setBool(u"maw_base_md3"_q, idx == 2);
				Extera::Config::Instance().setBool(u"md3"_q, md3On);
				Extera::Config::Instance().setBool(u"md3_rounded_selection"_q, md3On);
				Extera::Config::Instance().setBool(u"md3_floating_field"_q, md3On);
				Extera::Config::Instance().setBool(u"md3_expressive"_q, md3On);
				anim::SetExpressive(md3On && (AnimIntensity() > 0));
				style::SetMd3Floating(md3On);
				style::SetMd3Grouped(md3On && Extera::Bool(u"md3_grouped"_q));
				SyncMd3Palette();
				InvalidateCache();
				styleStrip->update();
				preview->update();
				RepaintAllWindows();
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});

		// Visual Accent Color Swatches
		Ui::AddSubsectionTitle(
			content,
			rpl::combine(
				tr::lng_maw_glass_accent(),
				rpl::single(Extera::String(u"maw_accent_color"_q))
					| rpl::then(Extera::Config::Instance().stringChanges(u"maw_accent_color"_q))
			) | rpl::map([](QString t, QString hex) {
				const auto shown = hex.isEmpty() ? u"#9B72CF"_q : hex.toUpper();
				return t + u" · "_q + shown;
			}));
		const auto swatchStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		swatchStrip->resize(swatchStrip->width(), 42);
		swatchStrip->setCursor(style::cur_pointer);
		swatchStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(swatchStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto &presets = AccentPresets();
			const auto currentHex = Extera::String(u"maw_accent_color"_q).toUpper();
			const auto presetCount = int(presets.size());
			const auto total = presetCount + 1;
			const auto cellW = qreal(swatchStrip->width()) / std::max(1, total);
			auto matchedPreset = false;
			for (auto i = 0; i < presetCount; ++i) {
				const auto cx = i * cellW + cellW / 2.;
				const auto cy = swatchStrip->height() / 2.;
				const auto sel = (presets[i].hex.toUpper() == currentHex);
				if (sel) matchedPreset = true;
				const auto c = QColor(presets[i].hex);
				p.setPen(sel ? QPen(QColor(255, 255, 255, 230), 2.5) : Qt::NoPen);
				p.setBrush(c);
				p.drawEllipse(QPointF(cx, cy), sel ? 14. : 12., sel ? 14. : 12.);
			}
			// 7th swatch: custom color picker (rainbow circle + '+')
			{
				const auto cx = presetCount * cellW + cellW / 2.;
				const auto cy = swatchStrip->height() / 2.;
				const auto sel = !matchedPreset;
				const auto rad = sel ? 14. : 12.;
				QConicalGradient rainbow(QPointF(cx, cy), 0.);
				rainbow.setColorAt(0.00, QColor(255, 90, 95));
				rainbow.setColorAt(0.20, QColor(255, 190, 80));
				rainbow.setColorAt(0.40, QColor(120, 220, 140));
				rainbow.setColorAt(0.60, QColor(90, 180, 255));
				rainbow.setColorAt(0.80, QColor(180, 120, 255));
				rainbow.setColorAt(1.00, QColor(255, 90, 95));
				p.setPen(sel ? QPen(QColor(255, 255, 255, 235), 2.5) : Qt::NoPen);
				p.setBrush(rainbow);
				p.drawEllipse(QPointF(cx, cy), rad, rad);
				if (sel) {
					p.setPen(Qt::NoPen);
					p.setBrush(AccentColor());
					p.drawEllipse(QPointF(cx, cy), 7., 7.);
				}
				p.setPen(QPen(QColor(255, 255, 255, 240), 1.8, Qt::SolidLine, Qt::RoundCap));
				p.drawLine(QPointF(cx - 4., cy), QPointF(cx + 4., cy));
				p.drawLine(QPointF(cx, cy - 4.), QPointF(cx, cy + 4.));
			}
		}, swatchStrip->lifetime());
		base::install_event_filter(swatchStrip, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto &presets = AccentPresets();
				const auto total = int(presets.size()) + 1;
				const auto idx = std::clamp(int(me->pos().x() * total / std::max(1, swatchStrip->width())), 0, total - 1);
				if (idx < int(presets.size())) {
					Extera::Config::Instance().setString(u"maw_accent_color"_q, presets[idx].hex);
					SyncMd3Palette();
					InvalidateCache();
					swatchStrip->update();
					styleStrip->update();
					preview->update();
					RepaintAllWindows();
				} else {
					const auto chosen = QColorDialog::getColor(
						AccentColor(),
						swatchStrip,
						tr::lng_maw_glass_accent(tr::now));
					if (chosen.isValid()) {
						Extera::Config::Instance().setString(
							u"maw_accent_color"_q,
							chosen.name(QColor::HexRgb).toUpper());
						SyncMd3Palette();
						InvalidateCache();
						swatchStrip->update();
						styleStrip->update();
						preview->update();
						RepaintAllWindows();
					}
				}
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});

		addToggle(tr::lng_maw_glass_frameless(), u"maw_frameless"_q);
		addToggle(tr::lng_maw_glass_unified_bg(), u"maw_glass_unified_bg"_q);
		addToggle(tr::lng_maw_glass_border(), u"maw_glass_border"_q);

		// Global Animation settings (master toggle, style, speed, FPS, sub-toggles)
		Ui::AddSubsectionTitle(content, tr::lng_exd_anim_section());
		const auto animMasterBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_anim_enable(),
			st::settingsButtonNoIcon));
		animMasterBtn->toggleOn(
			Extera::Config::Instance().boolChanges(u"maw_anim_enabled"_q));
		animMasterBtn->toggledChanges() | rpl::on_next([=](bool on) {
			Extera::Config::Instance().setBool(u"maw_anim_enabled"_q, on);
			if (on && Extera::Int(u"maw_anim_intensity"_q) <= 0) {
				Extera::Config::Instance().setInt(u"maw_anim_intensity"_q, 2);
			}
			anim::SetExpressive(Extera::Md3::Enabled() && on && (AnimIntensity() > 0));
			SyncMd3Palette();
			RepaintAllWindows();
		}, animMasterBtn->lifetime());

		const auto animStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		animStrip->resize(animStrip->width(), 42);
		animStrip->setCursor(style::cur_pointer);
		struct AnimStripState {
			Ui::Animations::Simple slideAnim;
			float64 pos = 2.;
			int lastIdx = 2;
		};
		const auto animState = animStrip->lifetime().make_state<AnimStripState>();
		animState->lastIdx = AnimIntensity();
		animState->pos = float64(animState->lastIdx);
		animStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(animStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto idx = AnimIntensity();
			if (animState->lastIdx != idx) {
				const auto from = animState->slideAnim.value(animState->pos);
				animState->lastIdx = idx;
				animState->pos = float64(idx);
				animState->slideAnim.start(
					[=] { animStrip->update(); },
					from,
					float64(idx),
					Maw::Motion::Duration(280),
					Maw::Motion::SpatialDefault());
			}
			const auto animPos = animState->slideAnim.value(animState->pos);
			const auto accent = AccentColor();
			const auto cellW = qreal(animStrip->width()) / 3.;
			const auto labels = std::array<QString, 3>{
				tr::lng_exd_anim_off(tr::now),
				tr::lng_exd_anim_smooth(tr::now),
				IsRussianUi() ? QString::fromUtf8("\xD0\xAD\xD0\xBA\xD1\x81\xD0\xBF\xD1\x80\xD0\xB5\xD1\x81\xD1\x81\xD0\xB8\xD0\xB2\xD0\xBD\xD0\xB0\xD1\x8F") : u"Expressive"_q,
			};
			for (auto i = 0; i < 3; ++i) {
				const auto cell = QRectF(i * cellW + 2.5, 2., cellW - 5., animStrip->height() - 4.);
				PaintGlassPill(p, cell, 12., accent, 0.30, false, true);
			}
			const auto activeRect = QRectF(
				animPos * cellW + 2.5,
				2.,
				cellW - 5.,
				animStrip->height() - 4.);
			PaintGlassPill(p, activeRect, 12., accent, 1., true, true);
			for (auto i = 0; i < 3; ++i) {
				const auto cell = QRectF(i * cellW + 2.5, 2., cellW - 5., animStrip->height() - 4.);
				const auto dist = std::clamp(1. - std::abs(animPos - float64(i)), 0., 1.);
				p.setPen(Maw::Motion::LerpColor(st::windowSubTextFg->c, st::windowFg->c, dist));
				p.setFont((dist > 0.5) ? st::semiboldFont : st::normalFont);
				p.drawText(cell, Qt::AlignCenter, labels[i]);
			}
		}, animStrip->lifetime());
		base::install_event_filter(animStrip, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto idx = std::clamp(int(me->pos().x() * 3 / std::max(1, animStrip->width())), 0, 2);
				Extera::Config::Instance().setBool(u"maw_anim_enabled"_q, idx > 0);
				if (idx > 0) {
					Extera::Config::Instance().setInt(u"maw_anim_intensity"_q, idx);
				}
				anim::SetExpressive(Extera::Md3::Enabled() && (idx > 0));
				SyncMd3Palette();
				animStrip->update();
				RepaintAllWindows();
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});
		Extera::Config::Instance().boolChanges(u"maw_anim_enabled"_q) | rpl::on_next([=](bool) {
			animStrip->update();
		}, animStrip->lifetime());

		const auto addAnimSlider = [&](
				const QString &label,
				const QString &key,
				int minVal,
				int maxVal,
				const QString &suffix) {
			Ui::AddSubsectionTitle(
				content,
				Extera::Config::Instance().intChanges(key)
				| rpl::map([=](int v) {
					return label + u": "_q + QString::number(std::clamp(v, minVal, maxVal)) + suffix;
				}));
			const auto slider = content->add(
				object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
				st::settingsBigScalePadding);
			slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
			const auto current = std::clamp(Extera::Int(key), minVal, maxVal);
			slider->setValue(
				float64(current - minVal) / std::max(1, maxVal - minVal));
			const auto applyVal = [=](float64 progress) {
				const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
				Extera::Config::Instance().setInt(key, val);
				SyncMd3Palette();
			};
			slider->setChangeProgressCallback(applyVal);
			slider->setChangeFinishedCallback(applyVal);
		};
		addAnimSlider(tr::lng_exd_anim_speed(tr::now), u"maw_anim_speed"_q, 50, 180, u"%"_q);
		addAnimSlider(tr::lng_exd_anim_fps(tr::now), u"maw_anim_fps"_q, 30, 240, u" FPS"_q);

		const auto addAnimSubToggle = [&](const QString &title, const QString &key) {
			const auto btn = content->add(object_ptr<Ui::SettingsButton>(
				content,
				rpl::single(title),
				st::settingsButtonNoIcon));
			btn->toggleOn(Extera::Config::Instance().boolChanges(key));
			btn->toggledChanges() | rpl::on_next([=](bool v) {
				Extera::Config::Instance().setBool(key, v);
				SyncMd3Palette();
			}, btn->lifetime());
		};
		addAnimSubToggle(tr::lng_exd_anim_hover(tr::now), u"maw_anim_hover"_q);
		addAnimSubToggle(tr::lng_exd_anim_messages(tr::now), u"maw_anim_messages"_q);
		addAnimSubToggle(tr::lng_exd_anim_splash(tr::now), u"maw_anim_splash"_q);

		Ui::AddDividerText(content, tr::lng_maw_glass_about());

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
				) | rpl::map([=](QString t, int v) {
					return t + u": "_q + QString::number(v) + suffix;
				}));
			const auto slider = content->add(
				object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
				st::settingsBigScalePadding);
			slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
			const auto current = std::clamp(Extera::Int(key), minVal, maxVal);
			slider->setValue(
				float64(current - minVal) / std::max(1, maxVal - minVal));
			slider->setChangeProgressCallback([=](float64 progress) {
				const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
				Extera::Config::Instance().setInt(key, val);
				if (key == u"maw_glass_blur"_q) {
					InvalidateCache();
				}
				preview->update();
			});
			slider->setChangeFinishedCallback([=](float64 progress) {
				const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
				Extera::Config::Instance().setInt(key, val);
				if (key == u"maw_glass_blur"_q) {
					InvalidateCache();
				}
				preview->update();
				RepaintAllWindows();
			});
		};

		addSlider(tr::lng_maw_glass_blur(), u"maw_glass_blur"_q, 0, 48, u" px"_q);
		addSlider(tr::lng_maw_glass_opacity(), u"maw_glass_opacity"_q, 15, 85, u"%"_q);
		addSlider(tr::lng_maw_glass_bubble_opacity(), u"maw_glass_bubble_opacity"_q, 20, 95, u"%"_q);
		addSlider(tr::lng_maw_glass_radius(), u"maw_glass_radius"_q, 8, 28, u" px"_q);

		// Avatar shape selector (9 shapes + Rotate toggle)
		Ui::AddSubsectionTitle(content, tr::lng_maw_avatar_shape());
		const auto shapeStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		shapeStrip->resize(shapeStrip->width(), 138);
		shapeStrip->setCursor(style::cur_pointer);
		shapeStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(shapeStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto current = AvatarShape();
			const auto rot = AvatarRotate();
			const auto accent = AccentColor();
			const auto count = 9;
			const auto cols = 5;
			const auto cellW = qreal(shapeStrip->width() - 2.) / cols;
			const auto cellH = qreal(shapeStrip->height() - 2.) / 2.;
			const auto labels = std::array<QString, 9>{
				tr::lng_maw_shape_0(tr::now), tr::lng_maw_shape_1(tr::now), tr::lng_maw_shape_2(tr::now),
				tr::lng_maw_shape_3(tr::now), tr::lng_maw_shape_4(tr::now), tr::lng_maw_shape_5(tr::now),
				tr::lng_maw_shape_6(tr::now), tr::lng_maw_shape_7(tr::now), tr::lng_maw_shape_8(tr::now),
			};
			for (auto i = 0; i < count; ++i) {
				const auto row = i / cols;
				const auto col = i % cols;
				const auto rowCount = (row == 0) ? 5 : 4;
				const auto xOff = 1. + (cols - rowCount) * cellW * 0.5;
				const auto cell = QRectF(xOff + col * cellW, 1. + row * cellH, cellW, cellH);
				const auto selected = (i == current);
				if (selected) {
					PaintGlassPill(p, cell.adjusted(2, 2, -2, -2), 12., accent, 1., true, true);
				}
				const auto iconR = QRectF(cell.center().x() - 15., cell.y() + 8., 30., 30.);
				p.setPen(Qt::NoPen);
				p.setBrush(selected ? accent : st::windowSubTextFg->c);
				p.drawPath(AvatarShapePath(iconR, i, rot));
				p.setPen(selected ? st::windowFg->c : st::windowSubTextFg->c);
				QFont f = st::normalFont;
				f.setPixelSize(11);
				p.setFont(f);
				p.drawText(QRectF(cell.x() + 2., cell.y() + 41., cellW - 4., 22.), Qt::AlignCenter, labels[i]);
			}
		}, shapeStrip->lifetime());
		base::install_event_filter(shapeStrip, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto cellH = qreal(shapeStrip->height() - 2.) / 2.;
				const auto row = (me->pos().y() >= 1. + cellH) ? 1 : 0;
				const auto cellW = qreal(shapeStrip->width() - 2.) / 5.;
				const auto rowCount = (row == 0) ? 5 : 4;
				const auto xOff = 1. + (5 - rowCount) * cellW * 0.5;
				const auto col = std::clamp(int((me->pos().x() - xOff) / std::max(1., cellW)), 0, rowCount - 1);
				const auto idx = std::clamp(row * 5 + col, 0, 8);
				Extera::Config::Instance().setInt(u"maw_avatar_shape"_q, idx);
				SyncSpinTimer();
				shapeStrip->update();
				RepaintAllWindows();
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});
		addToggle(tr::lng_maw_avatar_rotate(), u"maw_avatar_rotate"_q);
		Extera::Config::Instance().boolChanges(u"maw_avatar_rotate"_q) | rpl::on_next([=](bool rot) {
			Ui::SetUserpicShape(AvatarShape(), rot);
			SyncSpinTimer();
			shapeStrip->update();
			RepaintAllWindows();
		}, shapeStrip->lifetime());

	}

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_maw_glass_title());
		box->setWidth(st::boxWideWidth);
		BuildSettingsContent(controller, box->verticalLayout());
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

} // namespace Maw::Glass
