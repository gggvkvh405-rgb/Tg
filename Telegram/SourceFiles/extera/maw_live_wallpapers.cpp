#include "extera/maw_live_wallpapers.h"

#include "extera/maw_optimization.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <array>
#include <map>
#include <memory>
#include <set>

namespace Maw::LiveWallpapers {
namespace {

struct VideoItem {
	const char *name;
	const char *tag;
	const char *id;
};

// 21 verified real 720p MP4 live video wallpapers from Mixkit CDN (all HTTP 200).
constexpr std::array<VideoItem, kCount> kItems = {{
	{ "Неон I",          "Неон",     "35327" },
	{ "Неон II",         "Неон",     "18151" },
	{ "Неон III",        "Неон",     "35644" },
	{ "Неон IV",         "Неон",     "35338" },
	{ "Космос I",        "Космос",   "18791" },
	{ "Космос II",       "Космос",   "29351" },
	{ "Космос III",      "Космос",   "45020" },
	{ "Космос IV",       "Космос",   "14185" },
	{ "Абстракт I",      "Абстракт", "31497" },
	{ "Абстракт II",     "Абстракт", "31562" },
	{ "Абстракт III",    "Абстракт", "14165" },
	{ "Ночной дождь I",  "Дождь",    "25375" },
	{ "Ночной дождь II", "Дождь",    "6890" },
	{ "Ночной город",    "Ночь",     "30605" },
	{ "Ночные огни",     "Ночь",     "48525" },
	{ "Океан I",         "Океан",    "15209" },
	{ "Океан II",        "Океан",    "15169" },
	{ "Волны",           "Океан",    "44974" },
	{ "Прибой",          "Океан",    "9294" },
	{ "Зимний снег",     "Зима",     "28844" },
	{ "Огонь и искры",   "Огонь",    "45676" },
}};

[[nodiscard]] QString CacheDir() {
	const auto dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
		+ u"/maw_video_wallpapers"_q;
	QDir().mkpath(dir);
	return dir;
}

[[nodiscard]] QString ThumbUrl(int index) {
	const auto id = QString::fromLatin1(kItems[index - 1].id);
	return u"https://assets.mixkit.co/videos/"_q + id + u"/"_q + id + u"-thumb-720-0.jpg"_q;
}

[[nodiscard]] QString VideoUrl(int index) {
	const auto id = QString::fromLatin1(kItems[index - 1].id);
	return u"https://assets.mixkit.co/videos/"_q + id + u"/"_q + id + u"-720.mp4"_q;
}

std::map<int, QImage> gThumbs;
std::set<int> gThumbLoading;

} // namespace

int Count() {
	return kCount;
}

QString Name(int index) {
	if (index <= 0 || index > kCount) {
		return u"Без видео-обоев"_q;
	}
	return QString::fromUtf8(kItems[index - 1].name);
}

QString Tag(int index) {
	if (index <= 0 || index > kCount) {
		return u"Выкл"_q;
	}
	return QString::fromUtf8(kItems[index - 1].tag);
}

QImage Thumbnail(int index, Fn<void()> onReady) {
	if (index <= 0 || index > kCount) {
		return QImage();
	}
	if (const auto it = gThumbs.find(index); it != gThumbs.end()) {
		return it->second;
	}
	const auto id = QString::fromLatin1(kItems[index - 1].id);
	const auto cachePath = CacheDir() + u"/thumb_"_q + id + u".jpg"_q;
	if (QFile::exists(cachePath)) {
		QImage img(cachePath);
		if (!img.isNull()) {
			if (img.width() > 256 || img.height() > 144) {
				img = img.scaled(256, 144, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
			}
			gThumbs[index] = img;
			return img;
		}
	}
	if (gThumbLoading.count(index)) {
		return QImage();
	}
	gThumbLoading.insert(index);
	QNetworkRequest req(QUrl(ThumbUrl(index)));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	req.setHeader(QNetworkRequest::UserAgentHeader, u"Mozilla/5.0 MawGram/0.6.6"_q);
	const auto reply = Extera::SharedNetworkManager()->get(req);
	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		gThumbLoading.erase(index);
		if (reply->error() == QNetworkReply::NoError) {
			const auto data = reply->readAll();
			QImage img;
			if (img.loadFromData(data)) {
				QFile f(cachePath);
				if (f.open(QIODevice::WriteOnly)) {
					f.write(data);
				}
				if (img.width() > 256 || img.height() > 144) {
					img = img.scaled(256, 144, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
				}
				gThumbs[index] = img;
				if (onReady) {
					onReady();
				}
			}
		}
		reply->deleteLater();
	});
	return QImage();
}

void DownloadVideo(int index, Fn<void(QString)> onDone) {
	if (index <= 0 || index > kCount) {
		if (onDone) onDone(QString());
		return;
	}
	const auto id = QString::fromLatin1(kItems[index - 1].id);
	const auto cachePath = CacheDir() + u"/video_"_q + id + u".mp4"_q;
	if (QFile::exists(cachePath) && QFileInfo(cachePath).size() > 50000) {
		if (onDone) onDone(cachePath);
		return;
	}
	static auto inFlight = std::map<int, std::vector<Fn<void(QString)>>>();
	auto &waiters = inFlight[index];
	const auto alreadyRunning = !waiters.empty();
	waiters.push_back(std::move(onDone));
	if (alreadyRunning) {
		return;
	}
	auto saveFile = std::make_shared<QSaveFile>(cachePath);
	if (!saveFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		auto callbacks = std::move(inFlight[index]);
		inFlight.erase(index);
		for (auto &cb : callbacks) {
			if (cb) cb(QString());
		}
		return;
	}
	auto totalBytes = std::make_shared<qint64>(0);
	auto writeError = std::make_shared<bool>(false);
	constexpr auto kChunkBytes = qint64(64) * 1024;
	constexpr auto kMaxVideoBytes = qint64(80) * 1024 * 1024;

	QNetworkRequest req(QUrl(VideoUrl(index)));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	req.setTransferTimeout(60000);
	req.setHeader(QNetworkRequest::UserAgentHeader, u"Mozilla/5.0 MawGram/0.6.9"_q);
	const auto reply = Extera::SharedNetworkManager()->get(req);

	const auto drain = [=] {
		while (reply->bytesAvailable() > 0) {
			const auto chunk = reply->read(kChunkBytes);
			if (chunk.isEmpty()) break;
			*totalBytes += chunk.size();
			if (*totalBytes > kMaxVideoBytes || saveFile->write(chunk) != chunk.size()) {
				*writeError = true;
				saveFile->cancelWriting();
				if (reply->isRunning()) {
					reply->abort();
				}
				return;
			}
		}
	};

	QObject::connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (*writeError) return;
		const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (status >= 400) {
			*writeError = true;
			reply->abort();
			return;
		}
		drain();
	});

	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		const auto err = reply->error();
		const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (err == QNetworkReply::NoError && !*writeError && status < 400) {
			drain();
		}
		QString savedPath;
		if (err == QNetworkReply::NoError
			&& status < 400
			&& !*writeError
			&& *totalBytes > 50000
			&& saveFile->commit()) {
			savedPath = cachePath;
		} else {
			saveFile->cancelWriting();
		}
		reply->deleteLater();
		auto callbacks = std::move(inFlight[index]);
		inFlight.erase(index);
		for (auto &cb : callbacks) {
			if (cb) {
				cb(savedPath);
			}
		}
	});
}

void ClearThumbCache() {
	gThumbs.clear();
}

} // namespace Maw::LiveWallpapers
