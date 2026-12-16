#include "extera/extera_app_icon.h"

#include "extera/extera_config.h"
#include "core/application.h"
#include "lang/lang_keys.h"
#include "main/main_domain.h"
#include "tray.h"
#include "ui/painter.h"
#include "window/main_window.h"

#include <QtCore/QBuffer>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtGui/QPainterPath>

#ifdef Q_OS_WIN
#include <shlobj.h>
#include <shobjidl.h>
#endif

namespace Extera::AppIcon {
namespace {

[[nodiscard]] const QImage &Glyph() {
	static const auto result = QImage(u":/gui/art/app_icon_glyph.png"_q)
		.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	return result;
}

[[nodiscard]] QString IconPath() {
	return QStandardPaths::writableLocation(
		QStandardPaths::AppDataLocation) + u"/ByAzen.ico"_q;
}

[[nodiscard]] QByteArray IconFile(const QString &id, bool square) {
	const auto sizes = std::vector<int>{ 16, 24, 32, 48, 64, 128, 256 };
	auto images = std::vector<QByteArray>();
	for (const auto size : sizes) {
		auto bytes = QByteArray();
		auto buffer = QBuffer(&bytes);
		buffer.open(QIODevice::WriteOnly);
		Render(size, id, square).save(&buffer, "PNG");
		images.push_back(bytes);
	}
	auto result = QByteArray();
	const auto push16 = [&](int value) {
		result.append(char(value & 0xFF));
		result.append(char((value >> 8) & 0xFF));
	};
	const auto push32 = [&](int value) {
		push16(value & 0xFFFF);
		push16((value >> 16) & 0xFFFF);
	};
	push16(0);
	push16(1);
	push16(int(sizes.size()));
	auto offset = 6 + 16 * int(sizes.size());
	for (auto i = 0; i != int(sizes.size()); ++i) {
		const auto size = sizes[i];
		result.append(char(size >= 256 ? 0 : size));
		result.append(char(size >= 256 ? 0 : size));
		result.append(char(0));
		result.append(char(0));
		push16(1);
		push16(32);
		push32(int(images[i].size()));
		push32(offset);
		offset += int(images[i].size());
	}
	for (const auto &image : images) {
		result.append(image);
	}
	return result;
}

#ifdef Q_OS_WIN
void SetShortcutIcon(const QString &link, const QString &icon) {
	if (!QFile::exists(link)) {
		return;
	}
	auto shellLink = (IShellLinkW*)nullptr;
	if (FAILED(CoCreateInstance(
			CLSID_ShellLink,
			nullptr,
			CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&shellLink)))) {
		return;
	}
	auto file = (IPersistFile*)nullptr;
	if (SUCCEEDED(shellLink->QueryInterface(IID_PPV_ARGS(&file)))) {
		const auto path = QDir::toNativeSeparators(link).toStdWString();
		if (SUCCEEDED(file->Load(path.c_str(), STGM_READWRITE))) {
			const auto location = QDir::toNativeSeparators(icon)
				.toStdWString();
			shellLink->SetIconLocation(location.c_str(), 0);
			file->Save(path.c_str(), TRUE);
		}
		file->Release();
	}
	shellLink->Release();
}
void UpdatePinned(const QString &icon) {
	const auto folder = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"))
		+ u"/Microsoft/Internet Explorer/Quick Launch/User Pinned/TaskBar"_q;
	const auto exe = QDir::toNativeSeparators(
		QCoreApplication::applicationFilePath()).toLower();
	const auto files = QDir(folder).entryInfoList(
		{ u"*.lnk"_q },
		QDir::Files);
	for (const auto &info : files) {
		auto shellLink = (IShellLinkW*)nullptr;
		if (FAILED(CoCreateInstance(
				CLSID_ShellLink,
				nullptr,
				CLSCTX_INPROC_SERVER,
				IID_PPV_ARGS(&shellLink)))) {
			continue;
		}
		auto file = (IPersistFile*)nullptr;
		auto matches = false;
		if (SUCCEEDED(shellLink->QueryInterface(IID_PPV_ARGS(&file)))) {
			const auto path = QDir::toNativeSeparators(
				info.absoluteFilePath()).toStdWString();
			if (SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
				WCHAR target[MAX_PATH] = { 0 };
				if (SUCCEEDED(shellLink->GetPath(target, MAX_PATH, nullptr, 0))) {
					matches = (QString::fromWCharArray(target).toLower() == exe);
				}
			}
			file->Release();
		}
		shellLink->Release();
		if (matches) {
			SetShortcutIcon(info.absoluteFilePath(), icon);
		}
	}
}
#endif

} // namespace

std::vector<Variant> Variants() {
	return {
		{ QString(), QColor(233, 89, 51), QColor(251, 123, 119), Qt::white },
		{ u"cat"_q, {}, {}, {}, u":/gui/art/app_icons/cat.png"_q },
		{ u"pixel"_q, {}, {}, {}, u":/gui/art/app_icons/pixel.png"_q },
		{ u"sketch"_q, {}, {}, {}, u":/gui/art/app_icons/sketch.png"_q },
		{ u"gloss"_q, {}, {}, {}, u":/gui/art/app_icons/gloss.png"_q },
		{ u"plush"_q, {}, {}, {}, u":/gui/art/app_icons/plush.png"_q },
		{ u"sage"_q, {}, {}, {}, u":/gui/art/app_icons/sage.png"_q },
		{ u"byazen_black"_q, {}, {}, {}, u":/gui/art/app_icons/byazen_black.png"_q },
		{ u"byazen_white"_q, {}, {}, {}, u":/gui/art/app_icons/byazen_white.png"_q },
	};
}

QString Title(const Variant &variant) {
	if (variant.id == u"cat"_q) {
		return tr::lng_exd_app_icon_cat(tr::now);
	} else if (variant.id == u"pixel"_q) {
		return tr::lng_exd_app_icon_pixel(tr::now);
	} else if (variant.id == u"sketch"_q) {
		return tr::lng_exd_app_icon_sketch(tr::now);
	} else if (variant.id == u"gloss"_q) {
		return tr::lng_exd_app_icon_gloss(tr::now);
	} else if (variant.id == u"plush"_q) {
		return tr::lng_exd_app_icon_plush(tr::now);
	} else if (variant.id == u"sage"_q) {
		return tr::lng_exd_app_icon_sage(tr::now);
	} else if (variant.id == u"byazen_black"_q) {
		return tr::lng_exd_app_icon_byazen_black(tr::now);
	} else if (variant.id == u"byazen_white"_q) {
		return tr::lng_exd_app_icon_byazen_white(tr::now);
	}
	return tr::lng_extera_app_icon_default(tr::now);
}

QImage Render(int size, const QString &id, bool square) {
	if (id.isEmpty()) {
		static const auto base = QImage(u":/gui/art/logo_256.png"_q)
			.convertToFormat(QImage::Format_ARGB32_Premultiplied);
		if (!base.isNull()) {
			return base.scaled(
				size,
				size,
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
		}
	}
	const auto variants = Variants();
	const auto i = ranges::find(variants, id, &Variant::id);
	const auto &variant = (i != end(variants)) ? *i : variants.front();

	if (!variant.image.isEmpty()) {
		const auto source = QImage(variant.image);
		if (!source.isNull()) {
			auto result = QImage(
				QSize(size, size),
				QImage::Format_ARGB32_Premultiplied);
			result.fill(Qt::transparent);
			auto p = QPainter(&result);
			auto hq = PainterHighQualityEnabler(p);
			const auto rect = QRectF(0, 0, size, size);
			auto path = QPainterPath();
			if (square) {
				const auto radius = size * 0.23;
				path.addRoundedRect(rect, radius, radius);
			} else {
				path.addEllipse(rect);
			}
			p.setClipPath(path);
			const auto scaled = source.scaled(
				QSize(size, size),
				Qt::KeepAspectRatioByExpanding,
				Qt::SmoothTransformation);
			p.drawImage(
				QPoint(
					(size - scaled.width()) / 2,
					(size - scaled.height()) / 2),
				scaled);
			return result;
		}
	}

	auto result = QImage(
		QSize(size, size),
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);

	auto glyph = Glyph().scaled(
		size,
		size,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	{
		auto p = QPainter(&glyph);
		p.setCompositionMode(QPainter::CompositionMode_SourceIn);
		p.fillRect(glyph.rect(), variant.fg);
	}

	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);
	auto gradient = QLinearGradient(0, size, size, 0);
	gradient.setColorAt(0., variant.from);
	gradient.setColorAt(1., variant.to);
	p.setPen(Qt::NoPen);
	p.setBrush(gradient);
	const auto rect = QRectF(0, 0, size, size);
	if (square) {
		const auto radius = size * 0.23;
		p.drawRoundedRect(rect, radius, radius);
	} else {
		p.drawEllipse(rect);
	}
	p.drawImage(0, 0, glyph);
	return result;
}

QImage Current(int size) {
	return Render(
		size,
		Extera::String(u"app_icon"_q),
		Extera::Bool(u"app_icon_square"_q));
}

void ApplyToShortcuts() {
#ifdef Q_OS_WIN
	const auto id = Extera::String(u"app_icon"_q);
	const auto square = Extera::Bool(u"app_icon_square"_q);
	auto icon = QCoreApplication::applicationFilePath();
	if (!id.isEmpty() || square) {
		const auto path = IconPath();
		QDir().mkpath(QFileInfo(path).absolutePath());
		auto file = QFile(path);
		if (file.open(QIODevice::WriteOnly)) {
			file.write(IconFile(id, square));
			file.close();
			icon = path;
		}
	}
	for (const auto location : {
			QStandardPaths::ApplicationsLocation,
			QStandardPaths::DesktopLocation }) {
		for (const auto &folder : QStandardPaths::standardLocations(
				location)) {
			SetShortcutIcon(folder + u"/ByAzen.lnk"_q, icon);
			SetShortcutIcon(folder + u"/ByAzen/ByAzen.lnk"_q, icon);
		}
	}
	UpdatePinned(icon);
	SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

void Apply() {
	ApplyToShortcuts();
	Window::RefreshLogo();
	Window::OverrideApplicationIcon(Window::Logo());
	Core::App().refreshApplicationIcon();
	Core::App().tray().updateIconCounters();
	Core::App().domain().notifyUnreadBadgeChanged();
}

void MakeDefaultClient() {
#ifdef Q_OS_WIN
	for (const auto protocol : { L"tg", L"tonsite", L"ton" }) {
		const auto path = std::wstring(
			L"Software\\Microsoft\\Windows\\Shell\\Associations\\"
			L"UrlAssociations\\") + protocol + L"\\UserChoice";
		RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
		RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
	}
#endif
	Core::Application::RegisterUrlScheme();
#ifdef Q_OS_WIN
	SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
}

} // namespace Extera::AppIcon
