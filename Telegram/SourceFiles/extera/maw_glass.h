#pragma once

#include <QtCore/QRect>
#include <QtCore/QRectF>
#include <QtGui/QColor>
#include <QtGui/QPainterPath>

class QPainter;
class QWidget;

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::Glass {

[[nodiscard]] bool Enabled();
[[nodiscard]] bool Md3ExpressiveMode();
[[nodiscard]] bool BaseMd3Mode();
void SyncMd3Palette();
[[nodiscard]] bool Frameless();
[[nodiscard]] int BlurStrength();
[[nodiscard]] int PanelOpacity();
[[nodiscard]] int BubbleOpacity();
[[nodiscard]] bool BorderEnabled();
[[nodiscard]] bool UnifiedBackground();
[[nodiscard]] bool ShouldUseAtmosphericWallpaper();
[[nodiscard]] int CornerRadius();
[[nodiscard]] QColor AccentColor();
[[nodiscard]] int AnimIntensity();
[[nodiscard]] int AvatarShape();
[[nodiscard]] bool AvatarRotate();
[[nodiscard]] QPainterPath AvatarShapePath(
	const QRectF &rect,
	int shape,
	bool rotate);
[[nodiscard]] QPainterPath ScallopedCookiePath(
	const QRectF &rect,
	int lobes,
	qreal amplitude = 0.085,
	qreal rotationDeg = 0.);
[[nodiscard]] QPainterPath OrganicBlobPath(
	const QRectF &rect,
	int lobes = 5,
	qreal amp1 = 0.14,
	qreal amp2 = 0.06,
	qreal phaseDeg = 0.);

void PaintMd3eDecorations(
	QPainter &p,
	const QRect &rect,
	bool subtle = true);

void InvalidateCache();
void TrimMemory(bool aggressive);

void PaintWallpaperSlice(
	QPainter &p,
	const QWidget *widget,
	const QRect &rect,
	bool blurred = true);

void PaintGlassPanel(
	QPainter &p,
	const QWidget *widget,
	const QRectF &rect,
	qreal radius,
	qreal tintOpacity = -1.,
	const QColor &tintOverride = QColor(),
	bool withBorder = true);

void PaintGlassPill(
	QPainter &p,
	const QRectF &rect,
	qreal radius,
	const QColor &tintColor,
	qreal opacity,
	bool active,
	bool withBorder = true);

void PaintGlassBubble(
	QPainter &p,
	const QRectF &rect,
	qreal topLeftR,
	qreal topRightR,
	qreal bottomLeftR,
	qreal bottomRightR,
	bool outbg,
	bool selected,
	const QColor &baseColor);

[[nodiscard]] QColor BlendColors(QColor a, QColor b, float64 t);

void BuildSettingsContent(
	Window::SessionController *controller,
	not_null<Ui::VerticalLayout*> content);
void ShowSettingsBox(not_null<Window::SessionController*> controller);

} // namespace Maw::Glass
