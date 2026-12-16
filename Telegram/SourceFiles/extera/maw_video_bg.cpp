#include "extera/maw_video_bg.h"

#include "base/event_filter.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "mtproto/mtproto_proxy_data.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "extera/extera_config.h"
#include "extera/maw_glass.h"
#include "extera/maw_live_wallpapers.h"
#include "extera/maw_motion.h"
#include "extera/maw_optimization.h"
#include "history/history.h"
#include "main/main_session.h"
#include "settings.h"
#include "ui/effects/animations.h"
#include "ui/image/image_prepare.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/style/style_core.h"
#include "ui/userpic_view.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtGui/QClipboard>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QFontMetrics>
#include <QtGui/QImageReader>
#include <QtGui/QMouseEvent>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QWidget>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
} // extern "C"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <thread>
#include <vector>

namespace Maw::VideoBg {
namespace {

constexpr auto kMaxVideoDecodeDim = 1280;
constexpr auto kMaxImageDecodeDim = 1920;
constexpr auto kThumbW = 320;
constexpr auto kThumbH = 200;
constexpr auto kFitCover = 0;
constexpr auto kFitContain = 1;
constexpr auto kFitStretch = 2;
constexpr auto kTargetStaleFrames = uint64_t(90);
constexpr auto kSlotKeepAlive = crl::time(2000);
constexpr auto kVideoIdleTimeout = crl::time(7000);
constexpr auto kMaxConcurrentVideoSlots = size_t(2);
constexpr auto kMaxImageCacheEntries = size_t(2);
constexpr auto kMaxProcessedImageEntries = size_t(2);
constexpr auto kMaxThumbCacheEntries = size_t(24);
constexpr auto kDownloadChunkBytes = qint64(64) * 1024;
constexpr auto kMaxDirectDownloadBytes = qint64(80) * 1024 * 1024;
constexpr auto kMaxYtDlpBytes = qint64(64) * 1024 * 1024;

const auto kKeyLibrary = u"maw_wallpapers_library"_q;
const auto kKeyActiveId = u"maw_wallpapers_active_id"_q;
const auto kKeyChatMap = u"maw_chat_wallpapers"_q;
const auto kOverrideNoneId = u"__none__"_q;

thread_local uint64 tScopedPeerId = 0;
thread_local const QWidget *tScopedAnchor = nullptr;

enum class MediaKind {
	Image,
	Video,
	YouTube,
	Preset,
};

struct WallpaperItem {
	QString id;
	QString title;
	MediaKind kind = MediaKind::Video;
	QString path;
	QString sourceUrl;
	QString thumbPath;
	int startSec = 0;
	int durationSec = 0;
};

struct DownloadStatus {
	bool active = false;
	QString title;
	QString statusText;
	float64 progress = -1.; // < 0 = indeterminate, 0..1 = determinate
	QString error;
	uint64 targetPeerId = 0;
};

[[nodiscard]] QString KindToString(MediaKind kind) {
	switch (kind) {
	case MediaKind::Image: return u"image"_q;
	case MediaKind::Video: return u"video"_q;
	case MediaKind::YouTube: return u"youtube"_q;
	case MediaKind::Preset: return u"preset"_q;
	}
	return u"video"_q;
}

[[nodiscard]] MediaKind KindFromString(const QString &s) {
	if (s == u"image"_q) return MediaKind::Image;
	if (s == u"youtube"_q) return MediaKind::YouTube;
	if (s == u"preset"_q) return MediaKind::Preset;
	return MediaKind::Video;
}

[[nodiscard]] QString KindBadgeText(MediaKind kind) {
	switch (kind) {
	case MediaKind::Image: return u"ФОТО"_q;
	case MediaKind::Video: return u"ВИДЕО"_q;
	case MediaKind::YouTube: return u"YT"_q;
	case MediaKind::Preset: return u"LIVE"_q;
	}
	return u"ВИДЕО"_q;
}

[[nodiscard]] QString WallpapersDir() {
	const auto base = cWorkingDir().isEmpty()
		? QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
		: (cWorkingDir() + u"tdata"_q);
	const auto dir = base + u"/maw_wallpapers"_q;
	QDir().mkpath(dir);
	return dir;
}

[[nodiscard]] QString ThumbsDir() {
	const auto dir = WallpapersDir() + u"/thumbs"_q;
	QDir().mkpath(dir);
	return dir;
}

[[nodiscard]] QString ToolsDir() {
	const auto base = cWorkingDir().isEmpty()
		? QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
		: (cWorkingDir() + u"tdata"_q);
	const auto dir = base + u"/tools"_q;
	QDir().mkpath(dir);
	return dir;
}

[[nodiscard]] bool IsStaticImageFile(const QString &path) {
	const auto ext = QFileInfo(path).suffix().toLower();
	if (ext == u"jpg"_q
		|| ext == u"jpeg"_q
		|| ext == u"png"_q
		|| ext == u"bmp"_q
		|| ext == u"tif"_q
		|| ext == u"tiff"_q) {
		return true;
	}
	if (ext == u"webp"_q || ext == u"gif"_q) {
		QImageReader reader(path);
		if (reader.supportsAnimation() && reader.imageCount() > 1) {
			return false;
		}
		return reader.canRead();
	}
	return false;
}

[[nodiscard]] QString MakeUniqueId(const QString &prefix = u"wp"_q) {
	static std::atomic<uint64_t> counter{ 1 };
	return prefix
		+ u"_"_q
		+ QString::number(QDateTime::currentMSecsSinceEpoch())
		+ u"_"_q
		+ QString::number(counter.fetch_add(1));
}

[[nodiscard]] QString ExtractYouTubeVideoId(const QString &urlStr) {
	const auto trimmed = urlStr.trimmed();
	const auto url = QUrl::fromUserInput(trimmed);
	const auto host = url.host().toLower();
	const auto path = url.path();

	if (host == u"youtu.be"_q || host.endsWith(u".youtu.be"_q)) {
		const auto seg = path.mid(1).section('/', 0, 0);
		if (seg.size() >= 8 && seg.size() <= 16) {
			return seg;
		}
	}
	if (host.contains(u"youtube.com"_q) || host.contains(u"youtube-nocookie.com"_q)) {
		const auto query = QUrlQuery(url);
		if (query.hasQueryItem(u"v"_q)) {
			const auto v = query.queryItemValue(u"v"_q);
			if (v.size() >= 8 && v.size() <= 16) {
				return v;
			}
		}
		static const QRegularExpression re(
			uR"(^/(?:shorts|embed|live|v)/([A-Za-z0-9_-]{8,16}))"_q);
		const auto m = re.match(path);
		if (m.hasMatch()) {
			return m.captured(1);
		}
	}
	return QString();
}

[[nodiscard]] int ParseTimestampSeconds(const QString &raw) {
	const auto s = raw.trimmed().toLower();
	if (s.isEmpty()) {
		return 0;
	}
	bool ok = false;
	const auto plain = s.toInt(&ok);
	if (ok && plain >= 0) {
		return plain;
	}
	// mm:ss or hh:mm:ss
	if (s.contains(':')) {
		const auto parts = s.split(':');
		int total = 0;
		for (const auto &part : parts) {
			bool pOk = false;
			const auto v = part.toInt(&pOk);
			if (!pOk || v < 0) {
				return 0;
			}
			total = total * 60 + v;
		}
		return total;
	}
	// 1h2m30s / 45s
	static const QRegularExpression re(
		uR"((?:(\d+)h)?(?:(\d+)m)?(?:(\d+)s?)?)"_q);
	const auto m = re.match(s);
	if (m.hasMatch()) {
		const auto h = m.captured(1).toInt();
		const auto min = m.captured(2).toInt();
		const auto sec = m.captured(3).toInt();
		return h * 3600 + min * 60 + sec;
	}
	return 0;
}

[[nodiscard]] int ExtractStartSecondsFromUrl(const QString &urlStr) {
	const auto url = QUrl::fromUserInput(urlStr.trimmed());
	const auto query = QUrlQuery(url);
	if (query.hasQueryItem(u"t"_q)) {
		return ParseTimestampSeconds(query.queryItemValue(u"t"_q));
	}
	if (query.hasQueryItem(u"start"_q)) {
		return ParseTimestampSeconds(query.queryItemValue(u"start"_q));
	}
	const auto frag = url.fragment();
	if (frag.startsWith(u"t="_q)) {
		return ParseTimestampSeconds(frag.mid(2));
	}
	return 0;
}

[[nodiscard]] QString FormatSeconds(int totalSec) {
	totalSec = std::max(0, totalSec);
	const auto m = totalSec / 60;
	const auto s = totalSec % 60;
	return QString::number(m) + u":"_q + QString::number(s).rightJustified(2, '0');
}

[[nodiscard]] bool LooksLikeDirectMediaUrl(const QString &urlStr) {
	const auto url = QUrl::fromUserInput(urlStr.trimmed());
	const auto path = url.path().toLower();
	static const std::array<QString, 12> kExts = {
		u".jpg"_q, u".jpeg"_q, u".png"_q, u".webp"_q, u".bmp"_q,
		u".gif"_q, u".mp4"_q, u".webm"_q, u".mov"_q, u".mkv"_q,
		u".avi"_q, u".m4v"_q,
	};
	for (const auto &ext : kExts) {
		if (path.endsWith(ext)) {
			return true;
		}
	}
	return false;
}

void ApplySaturationAndFlip(QImage &img, int satPercent, bool flipH) {
	if (flipH) {
		img = img.mirrored(true, false);
	}
	if (satPercent == 100 || img.isNull()) {
		return;
	}
	const auto sFixed = int(std::round(std::clamp(satPercent, 0, 150) * 2.56));
	const auto invFixed = 256 - sFixed;
	const auto w = img.width();
	const auto h = img.height();
	for (auto y = 0; y < h; ++y) {
		auto *line = reinterpret_cast<QRgb*>(img.scanLine(y));
		for (auto x = 0; x < w; ++x) {
			const auto px = line[x];
			const auto r = qRed(px);
			const auto g = qGreen(px);
			const auto b = qBlue(px);
			const auto lum = (77 * r + 150 * g + 29 * b) >> 8;
			const auto nr = std::clamp((lum * invFixed + r * sFixed) >> 8, 0, 255);
			const auto ng = std::clamp((lum * invFixed + g * sFixed) >> 8, 0, 255);
			const auto nb = std::clamp((lum * invFixed + b * sFixed) >> 8, 0, 255);
			line[x] = qRgba(nr, ng, nb, qAlpha(px));
		}
	}
}

[[nodiscard]] QImage ProcessFrame(
		const QImage &raw,
		int blurPx,
		int satPercent,
		bool flipH) {
	if (raw.isNull()) {
		return QImage();
	}
	if (blurPx > 0) {
		const auto scaleDiv = std::clamp(2 + blurPx / 6, 2, 6);
		const auto smallSize = QSize(
			std::max(32, raw.width() / scaleDiv),
			std::max(32, raw.height() / scaleDiv));
		auto small = raw.scaled(
			smallSize,
			Qt::IgnoreAspectRatio,
			Qt::FastTransformation);
		if (small.format() != QImage::Format_ARGB32_Premultiplied) {
			small = small.convertToFormat(QImage::Format_ARGB32_Premultiplied);
		}
		ApplySaturationAndFlip(small, satPercent, flipH);
		const auto passes = std::clamp(1 + blurPx / 8, 1, 3);
		for (auto i = 0; i < passes; ++i) {
			small = Images::Blur(std::move(small), true);
		}
		return small;
	}
	if (flipH && satPercent == 100) {
		return raw.mirrored(true, false);
	}
	auto copy = flipH ? raw.mirrored(true, false) : raw.copy();
	ApplySaturationAndFlip(copy, satPercent, false);
	return copy;
}

[[nodiscard]] QImage MakeCoverThumbnail(const QImage &src) {
	if (src.isNull()) {
		return QImage();
	}
	auto scaled = src.scaled(
		QSize(kThumbW, kThumbH),
		Qt::KeepAspectRatioByExpanding,
		Qt::SmoothTransformation);
	const auto x = std::max(0, (scaled.width() - kThumbW) / 2);
	const auto y = std::max(0, (scaled.height() - kThumbH) / 2);
	return scaled.copy(x, y, std::min(kThumbW, scaled.width()), std::min(kThumbH, scaled.height()));
}

[[nodiscard]] QImage ExtractFirstVideoFrame(const QString &path, int seekSec = 0) {
	const auto utf8Path = path.toUtf8();
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, utf8Path.constData(), nullptr, nullptr) < 0 || !fmt) {
		return QImage();
	}
	struct Cleanup {
		AVFormatContext *fmt = nullptr;
		AVCodecContext *codec = nullptr;
		SwsContext *sws = nullptr;
		AVFrame *frame = nullptr;
		AVPacket *pkt = nullptr;
		~Cleanup() {
			if (pkt) av_packet_free(&pkt);
			if (frame) av_frame_free(&frame);
			if (sws) sws_freeContext(sws);
			if (codec) avcodec_free_context(&codec);
			if (fmt) avformat_close_input(&fmt);
		}
	} res;
	res.fmt = fmt;

	if (avformat_find_stream_info(fmt, nullptr) < 0) {
		return QImage();
	}
	const AVCodec *decoder = nullptr;
	const auto streamIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
	if (streamIdx < 0 || !decoder) {
		return QImage();
	}
	res.codec = avcodec_alloc_context3(decoder);
	if (!res.codec
		|| avcodec_parameters_to_context(res.codec, fmt->streams[streamIdx]->codecpar) < 0
		|| avcodec_open2(res.codec, decoder, nullptr) < 0) {
		return QImage();
	}
	res.frame = av_frame_alloc();
	res.pkt = av_packet_alloc();
	if (!res.frame || !res.pkt) {
		return QImage();
	}

	if (seekSec > 0) {
		const auto tb = fmt->streams[streamIdx]->time_base;
		const auto ts = av_rescale_q(
			int64_t(seekSec) * AV_TIME_BASE,
			AVRational{ 1, AV_TIME_BASE },
			tb);
		av_seek_frame(fmt, streamIdx, ts, AVSEEK_FLAG_BACKWARD);
	}

	for (auto tries = 0; tries < 90; ++tries) {
		if (av_read_frame(fmt, res.pkt) < 0) {
			break;
		}
		if (res.pkt->stream_index != streamIdx) {
			av_packet_unref(res.pkt);
			continue;
		}
		const auto sendRes = avcodec_send_packet(res.codec, res.pkt);
		av_packet_unref(res.pkt);
		if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) {
			continue;
		}
		if (avcodec_receive_frame(res.codec, res.frame) == 0) {
			const auto fw = res.frame->width;
			const auto fh = res.frame->height;
			const auto ffmt = AVPixelFormat(res.frame->format);
			if (fw <= 0 || fh <= 0 || ffmt == AV_PIX_FMT_NONE) {
				continue;
			}
			auto outW = fw;
			auto outH = fh;
			if (outW > 640 || outH > 640) {
				const auto factor = 640.0 / std::max(outW, outH);
				outW = std::max(2, int(std::round(outW * factor)) & ~1);
				outH = std::max(2, int(std::round(outH * factor)) & ~1);
			}
			res.sws = sws_getCachedContext(
				res.sws, fw, fh, ffmt, outW, outH, AV_PIX_FMT_BGRA,
				SWS_BILINEAR, nullptr, nullptr, nullptr);
			if (!res.sws) {
				break;
			}
			QImage img(outW, outH, QImage::Format_ARGB32_Premultiplied);
			uint8_t *dstData[4] = { img.bits(), nullptr, nullptr, nullptr };
			int dstLinesize[4] = { int(img.bytesPerLine()), 0, 0, 0 };
			sws_scale(res.sws, res.frame->data, res.frame->linesize, 0, fh, dstData, dstLinesize);
			return img;
		}
	}
	return QImage();
}

[[nodiscard]] QImage LoadScaledImage(const QString &path, int maxDim) {
	QImageReader reader(path);
	reader.setAutoTransform(true);
	const auto origSize = reader.size();
	if (origSize.isValid() && (origSize.width() > maxDim || origSize.height() > maxDim)) {
		reader.setScaledSize(origSize.scaled(maxDim, maxDim, Qt::KeepAspectRatio));
	}
	auto img = reader.read();
	if (img.isNull()) {
		return QImage();
	}
	if (img.width() > maxDim || img.height() > maxDim) {
		img = img.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	}
	if (img.format() != QImage::Format_ARGB32_Premultiplied) {
		img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	}
	return img;
}

[[nodiscard]] QString GenerateThumbnailFile(
		const QString &id,
		const QString &mediaPath,
		bool isImage,
		int seekSec = 0) {
	QImage frame = isImage
		? LoadScaledImage(mediaPath, 640)
		: ExtractFirstVideoFrame(mediaPath, seekSec);
	if (frame.isNull()) {
		return QString();
	}
	const auto thumb = MakeCoverThumbnail(frame);
	const auto thumbPath = ThumbsDir() + u"/"_q + id + u".jpg"_q;
	if (thumb.save(thumbPath, "JPG", 86)) {
		return thumbPath;
	}
	return QString();
}

void DrawCoverImage(QPainter &p, const QRectF &target, const QImage &img) {
	if (img.isNull() || target.isEmpty()) {
		return;
	}
	const auto imgW = qreal(img.width());
	const auto imgH = qreal(img.height());
	const auto scale = std::max(target.width() / imgW, target.height() / imgH);
	const auto drawW = imgW * scale;
	const auto drawH = imgH * scale;
	const auto drawRect = QRectF(
		target.center().x() - drawW * 0.5,
		target.center().y() - drawH * 0.5,
		drawW,
		drawH);
	p.save();
	p.setClipRect(target, Qt::IntersectClip);
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);
	p.drawImage(drawRect, img);
	p.restore();
}

void RepaintAllTopWindows() {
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

[[nodiscard]] bool HasVisibleTopWindow() {
	for (const auto top : QApplication::topLevelWidgets()) {
		if (top && top->isVisible() && !top->isMinimized()) {
			return true;
		}
	}
	return false;
}

// ============================================================================
// Single Video Decoder Slot (used in a pool of up to 3 active slots)
// ============================================================================

class VideoSlot final {
public:
	VideoSlot(
			const QString &key,
			const QString &path,
			int startSec,
			int durationSec,
			const QImage &placeholder)
	: _key(key)
	, _path(path)
	, _startSec(std::max(0, startSec))
	, _durationSec(std::max(0, durationSec))
	, _liteMode(Extera::Bool(u"maw_opt_video_lite"_q))
	, _aggressiveGc(Extera::Bool(u"maw_opt_aggressive_gc"_q))
	, _lastUsedAt(crl::now()) {
		if (!placeholder.isNull()) {
			_currentFrame = placeholder.convertToFormat(QImage::Format_ARGB32_Premultiplied);
			_frameSeq = 1;
		}
		updatePlaybackParamsOnMain();
		startThread();
	}

	~VideoSlot() {
		_alive->store(false);
		stopThread();
	}

	[[nodiscard]] const QString &key() const { return _key; }
	[[nodiscard]] crl::time lastUsedAt() const { return _lastUsedAt; }
	[[nodiscard]] bool failed() const { return _failed.load(); }
	[[nodiscard]] bool running() const { return _running.load(); }
	[[nodiscard]] bool isPaused() const { return _pausedAtomic.load(); }

	void touch() {
		_lastUsedAt = crl::now();
	}

	void releaseDecoder() {
		stopThread();
		QMutexLocker lock(&_mutex);
		_processedSlots[0].image = QImage();
		_processedSlots[1].image = QImage();
	}

	void invalidateProcessed() {
		{
			QMutexLocker lock(&_mutex);
			_processedSlots[0].image = QImage();
			_processedSlots[1].image = QImage();
		}
		updatePlaybackParamsOnMain();
	}

	[[nodiscard]] QImage acquireFrame(
			int blurPx,
			int sat,
			bool flipH,
			bool forceBlur,
			const QWidget *widget) {
		touch();
		if (!_running.load() && !_failed.load()) {
			updatePlaybackParamsOnMain();
			if (!_pausedAtomic.load()) {
				startThread();
			}
		}
		QImage frame;
		uint64_t seq = 0;
		if (blurPx > 0 || sat != 100 || flipH) {
			frame = ensureProcessed(blurPx, sat, flipH, forceBlur ? 1 : 0);
			QMutexLocker lock(&_mutex);
			seq = _frameSeq;
		} else {
			QMutexLocker lock(&_mutex);
			frame = _currentFrame;
			seq = _frameSeq;
		}
		if (widget && !frame.isNull()) {
			registerTarget(widget, seq);
		}
		return frame;
	}

	void updatePlaybackParamsOnMain() {
		const auto hasVisibleWindow = HasVisibleTopWindow();
		const auto paused = !hasVisibleWindow
			|| ((crl::now() - _lastUsedAt) > crl::time(1600))
			|| ((PauseWhenInactive() || Extera::Bool(u"maw_opt_pause_bg"_q))
				&& QApplication::applicationState() != Qt::ApplicationActive);
		_pausedAtomic.store(paused);
		_speedPercent.store(SpeedPercent());
		const auto cap = Extera::Bool(u"maw_opt_video_lite"_q)
			? std::min(TargetFps(), 20)
			: TargetFps();
		_targetFps.store(cap);
	}

private:
	struct ProcessedSlot {
		QImage image;
		uint64_t frameSeq = 0;
		int blurPx = -1;
		int sat = 100;
		bool flipH = false;
	};

	struct PaintTarget {
		QPointer<QWidget> widget;
		uint64_t lastSeenSeq = 0;
	};

	void stopThread() {
		_generation.fetch_add(1);
		_stopFlag.store(true);
		if (_thread.joinable()) {
			_thread.join();
		}
		_running.store(false);
	}

	void startThread() {
		if (_thread.joinable()) {
			_thread.join();
		}
		_failed.store(false);
		_stopFlag.store(false);
		_running.store(true);
		const auto gen = _generation.load();
		const auto utf8Path = _path.toUtf8();
		const auto startSec = _startSec;
		const auto durationSec = _durationSec;
		_thread = std::thread([this, utf8Path, startSec, durationSec, gen] {
			decodeLoop(utf8Path, startSec, durationSec, gen);
		});
	}

	void decodeLoop(
			const QByteArray &utf8Path,
			int startSec,
			int durationSec,
			uint64_t gen) {
		AVFormatContext *fmt = nullptr;
		if (avformat_open_input(&fmt, utf8Path.constData(), nullptr, nullptr) < 0 || !fmt) {
			_failed.store(true);
			_running.store(false);
			return;
		}

		struct Cleanup {
			AVFormatContext *fmt = nullptr;
			AVCodecContext *codec = nullptr;
			SwsContext *sws = nullptr;
			AVFrame *frame = nullptr;
			AVPacket *pkt = nullptr;
			~Cleanup() {
				if (pkt) av_packet_free(&pkt);
				if (frame) av_frame_free(&frame);
				if (sws) sws_freeContext(sws);
				if (codec) avcodec_free_context(&codec);
				if (fmt) avformat_close_input(&fmt);
			}
		} res;
		res.fmt = fmt;

		if (avformat_find_stream_info(fmt, nullptr) < 0) {
			_failed.store(true);
			_running.store(false);
			return;
		}

		const AVCodec *decoder = nullptr;
		const auto streamIdx = av_find_best_stream(
			fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
		if (streamIdx < 0 || !decoder) {
			_failed.store(true);
			_running.store(false);
			return;
		}

		res.codec = avcodec_alloc_context3(decoder);
		if (!res.codec
			|| avcodec_parameters_to_context(
				res.codec,
				fmt->streams[streamIdx]->codecpar) < 0) {
			_failed.store(true);
			_running.store(false);
			return;
		}
		res.codec->thread_count = _liteMode
			? 1
			: (_aggressiveGc
				? 2
				: std::clamp(int(std::thread::hardware_concurrency()), 2, 4));
		if (avcodec_open2(res.codec, decoder, nullptr) < 0) {
			_failed.store(true);
			_running.store(false);
			return;
		}

		res.frame = av_frame_alloc();
		res.pkt = av_packet_alloc();
		if (!res.frame || !res.pkt) {
			_failed.store(true);
			_running.store(false);
			return;
		}

		const auto srcW = std::max(1, res.codec->width);
		const auto srcH = std::max(1, res.codec->height);
		auto outW = srcW;
		auto outH = srcH;
		const auto maxDim = _liteMode
			? 540
			: (_aggressiveGc ? 960 : kMaxVideoDecodeDim);
		if (outW > maxDim || outH > maxDim) {
			const auto factor = double(maxDim) / std::max(outW, outH);
			outW = std::max(2, int(std::round(outW * factor)) & ~1);
			outH = std::max(2, int(std::round(outH * factor)) & ~1);
		}

		const auto stream = fmt->streams[streamIdx];
		auto sourceFps = 30.0;
		if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
			sourceFps = av_q2d(stream->avg_frame_rate);
		} else if (stream->r_frame_rate.num > 0 && stream->r_frame_rate.den > 0) {
			sourceFps = av_q2d(stream->r_frame_rate);
		}
		sourceFps = std::clamp(sourceFps, 10.0, 120.0);

		const auto tb = stream->time_base;
		const auto seekToStart = [&] {
			if (startSec > 0 && tb.num > 0 && tb.den > 0) {
				const auto ts = av_rescale_q(
					int64_t(startSec) * AV_TIME_BASE,
					AVRational{ 1, AV_TIME_BASE },
					tb);
				av_seek_frame(fmt, streamIdx, ts, AVSEEK_FLAG_BACKWARD);
			} else {
				av_seek_frame(fmt, streamIdx, 0, AVSEEK_FLAG_BACKWARD);
			}
			avcodec_flush_buffers(res.codec);
		};
		if (startSec > 0) {
			seekToStart();
		}
		const auto endLimitSec = (durationSec > 0)
			? double(startSec + durationSec)
			: 0.0;

		auto lastTick = std::chrono::steady_clock::now();
		int eofStreak = 0;
		QImage decodeBuf[2];
		int decodeBufIdx = 0;

		while (!_stopFlag.load()) {
			if (_pausedAtomic.load()) {
				if (!_pauseCheckPending.exchange(true)) {
					const auto alive = _alive;
					crl::on_main([this, alive, gen] {
						if (!alive->load()) {
							return;
						}
						_pauseCheckPending.store(false);
						if (_generation.load() == gen && !_stopFlag.load()) {
							updatePlaybackParamsOnMain();
						}
					});
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				lastTick = std::chrono::steady_clock::now();
				continue;
			}

			const auto readRes = av_read_frame(fmt, res.pkt);
			if (readRes == AVERROR_EOF) {
				if (++eofStreak > 3) {
					_failed.store(true);
					break;
				}
				seekToStart();
				continue;
			} else if (readRes < 0) {
				std::this_thread::sleep_for(std::chrono::milliseconds(16));
				continue;
			}

			if (res.pkt->stream_index != streamIdx) {
				av_packet_unref(res.pkt);
				continue;
			}

			const auto sendRes = avcodec_send_packet(res.codec, res.pkt);
			av_packet_unref(res.pkt);
			if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) {
				continue;
			}

			auto reachedSegmentEnd = false;
			while (!_stopFlag.load()) {
				const auto recvRes = avcodec_receive_frame(res.codec, res.frame);
				if (recvRes == AVERROR(EAGAIN) || recvRes == AVERROR_EOF) {
					break;
				} else if (recvRes < 0) {
					break;
				}
				eofStreak = 0;

				if (endLimitSec > 0.0 && res.frame->best_effort_timestamp != AV_NOPTS_VALUE) {
					const auto ptsSec = res.frame->best_effort_timestamp * av_q2d(tb);
					if (ptsSec >= endLimitSec) {
						reachedSegmentEnd = true;
						break;
					}
					if (startSec > 0 && ptsSec < double(startSec) - 0.25) {
						continue;
					}
				}

				const auto fw = res.frame->width;
				const auto fh = res.frame->height;
				const auto ffmt = AVPixelFormat(res.frame->format);
				if (fw <= 0 || fh <= 0 || ffmt == AV_PIX_FMT_NONE) {
					continue;
				}

				res.sws = sws_getCachedContext(
					res.sws, fw, fh, ffmt, outW, outH, AV_PIX_FMT_BGRA,
					SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
				if (!res.sws) {
					continue;
				}

				auto &buf = decodeBuf[decodeBufIdx];
				decodeBufIdx ^= 1;
				if (buf.width() != outW
					|| buf.height() != outH
					|| buf.format() != QImage::Format_ARGB32_Premultiplied
					|| !buf.isDetached()) {
					buf = QImage(outW, outH, QImage::Format_ARGB32_Premultiplied);
				}
				QImage img = buf;
				uint8_t *dstData[4] = { img.bits(), nullptr, nullptr, nullptr };
				int dstLinesize[4] = { int(img.bytesPerLine()), 0, 0, 0 };
				sws_scale(res.sws, res.frame->data, res.frame->linesize, 0, fh, dstData, dstLinesize);

				ProcessedSlot ready[2];
				const auto slotNow = crl::now();
				for (auto i = 0; i != 2; ++i) {
					const auto stamp = _slotWantedAt[i].load();
					if (!stamp || (slotNow - stamp) > kSlotKeepAlive) {
						continue;
					}
					const auto wantBlur = _slotBlur[i].load();
					const auto wantSat = _slotSat[i].load();
					const auto wantFlip = _slotFlip[i].load();
					if (wantBlur <= 0 && wantSat == 100 && !wantFlip) {
						continue;
					}
					ready[i].image = ProcessFrame(img, wantBlur, wantSat, wantFlip);
					ready[i].blurPx = wantBlur;
					ready[i].sat = wantSat;
					ready[i].flipH = wantFlip;
				}

				{
					QMutexLocker lock(&_mutex);
					_currentFrame = std::move(img);
					++_frameSeq;
					for (auto i = 0; i != 2; ++i) {
						if (!ready[i].image.isNull()) {
							ready[i].frameSeq = _frameSeq;
							_processedSlots[i] = std::move(ready[i]);
						}
					}
				}

				if (!_repaintPending.exchange(true)) {
					const auto alive = _alive;
					crl::on_main([this, alive, gen] {
						if (!alive->load()) {
							return;
						}
						_repaintPending.store(false);
						if (_generation.load() == gen && !_stopFlag.load()) {
							const auto nowMain = crl::now();
							if ((nowMain - _lastParamsCheckAt) >= 400) {
								_lastParamsCheckAt = nowMain;
								updatePlaybackParamsOnMain();
							}
							repaintTargets();
						}
					});
				}

				const auto speedMul = _speedPercent.load() / 100.0;
				const auto capFps = double(_targetFps.load());
				const auto effFps = std::clamp(sourceFps * speedMul, 5.0, capFps);
				const auto frameInterval = std::chrono::microseconds(
					int64_t(1000000.0 / effFps));

				const auto now = std::chrono::steady_clock::now();
				const auto nextDue = lastTick + frameInterval;
				if (nextDue > now) {
					std::this_thread::sleep_until(nextDue);
					lastTick = nextDue;
				} else {
					lastTick = now;
				}
			}

			if (reachedSegmentEnd) {
				seekToStart();
			}
		}
		_running.store(false);
	}

	[[nodiscard]] QImage ensureProcessed(
			int blurPx,
			int satPercent,
			bool flipH,
			int slotIndex) {
		_slotBlur[slotIndex].store(blurPx);
		_slotSat[slotIndex].store(satPercent);
		_slotFlip[slotIndex].store(flipH);
		_slotWantedAt[slotIndex].store(crl::now());

		QImage raw;
		uint64_t seq = 0;
		{
			QMutexLocker lock(&_mutex);
			if (_currentFrame.isNull()) {
				return QImage();
			}
			const auto &slot = _processedSlots[slotIndex];
			if (!slot.image.isNull()
				&& slot.frameSeq == _frameSeq
				&& slot.blurPx == blurPx
				&& slot.sat == satPercent
				&& slot.flipH == flipH) {
				return slot.image;
			}
			raw = _currentFrame;
			seq = _frameSeq;
		}

		auto processed = ProcessFrame(raw, blurPx, satPercent, flipH);
		{
			QMutexLocker lock(&_mutex);
			auto &slot = _processedSlots[slotIndex];
			slot.image = processed;
			slot.frameSeq = seq;
			slot.blurPx = blurPx;
			slot.sat = satPercent;
			slot.flipH = flipH;
		}
		return processed;
	}

	void registerTarget(const QWidget *widget, uint64_t seq) {
		auto *mutableWidget = const_cast<QWidget*>(widget);
		for (auto &entry : _targets) {
			if (entry.widget == mutableWidget) {
				entry.lastSeenSeq = seq;
				return;
			}
		}
		_targets.push_back({ QPointer<QWidget>(mutableWidget), seq });
	}

	void repaintTargets() {
		uint64_t curSeq = 0;
		{
			QMutexLocker lock(&_mutex);
			curSeq = _frameSeq;
		}
		auto writeIdx = size_t(0);
		for (auto i = size_t(0); i < _targets.size(); ++i) {
			auto &entry = _targets[i];
			const auto w = entry.widget.data();
			if (!w) {
				continue;
			}
			if (curSeq > entry.lastSeenSeq
				&& (curSeq - entry.lastSeenSeq) > kTargetStaleFrames) {
				continue;
			}
			_targets[writeIdx++] = entry;
			if (w->isVisible() && !w->size().isEmpty()) {
				const auto top = w->window();
				if (top && top->isVisible() && !top->isMinimized()) {
					w->update();
				}
			}
		}
		_targets.resize(writeIdx);
	}

	QString _key;
	QString _path;
	int _startSec = 0;
	int _durationSec = 0;
	bool _liteMode = false;
	bool _aggressiveGc = false;
	crl::time _lastUsedAt = 0;

	std::thread _thread;
	std::atomic<bool> _stopFlag = false;
	std::atomic<bool> _running = false;
	std::atomic<bool> _failed = false;
	std::atomic<bool> _repaintPending = false;
	std::atomic<bool> _pauseCheckPending = false;
	std::atomic<bool> _pausedAtomic = false;
	std::atomic<int> _speedPercent = 100;
	std::atomic<int> _targetFps = 60;
	std::atomic<uint64_t> _generation = 0;
	crl::time _lastParamsCheckAt = 0;
	std::shared_ptr<std::atomic<bool>> _alive = std::make_shared<std::atomic<bool>>(true);

	std::atomic<int> _slotBlur[2] = { 0, 0 };
	std::atomic<int> _slotSat[2] = { 100, 100 };
	std::atomic<bool> _slotFlip[2] = { false, false };
	std::atomic<crl::time> _slotWantedAt[2] = { 0, 0 };

	std::vector<PaintTarget> _targets;

	QMutex _mutex;
	QImage _currentFrame;
	uint64_t _frameSeq = 0;
	ProcessedSlot _processedSlots[2];
};

// ============================================================================
// Central Wallpaper Engine (Library + Per-Chat Map + Image/Video Pool + DL)
// ============================================================================

class WallpaperEngine final {
public:
	static WallpaperEngine &Instance() {
		static WallpaperEngine engine;
		return engine;
	}

	~WallpaperEngine() {
		cancelDownload();
		_videoSlots.clear();
	}

	void ensureLoaded() {
		if (_loaded) {
			return;
		}
		_loaded = true;
		loadFromConfig();
		syncLegacyPathIntoLibrary();
	}

	void reload() {
		_loaded = false;
		ensureLoaded();
		_videoSlots.clear();
		_imageCache.clear();
		_processedImageCache.clear();
		_libraryChanges.fire({});
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	void clearCaches() {
		_videoSlots.clear();
		_imageCache.clear();
		_processedImageCache.clear();
		_thumbs.clear();
		Maw::LiveWallpapers::ClearThumbCache();
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	void trimMemory(bool aggressive) {
		_processedImageCache.clear();
		_imageCache.clear();
		if (aggressive) {
			_thumbs.clear();
			Maw::LiveWallpapers::ClearThumbCache();
		}
		const auto now = crl::now();
		const auto hasVisibleWindow = HasVisibleTopWindow();
		if (!hasVisibleWindow) {
			_videoSlots.clear();
		} else {
			const auto idleLimit = aggressive
				? crl::time(1600)
				: kVideoIdleTimeout;
			_videoSlots.erase(
				std::remove_if(_videoSlots.begin(), _videoSlots.end(), [&](const auto &slot) {
					return (now - slot->lastUsedAt()) > idleLimit;
				}),
				_videoSlots.end());
			if (aggressive) {
				for (auto &slot : _videoSlots) {
					slot->updatePlaybackParamsOnMain();
					if (slot->isPaused()) {
						slot->releaseDecoder();
					} else {
						slot->invalidateProcessed();
					}
				}
			}
		}
		if (_videoSlots.empty() && _gcTimer.isActive()) {
			_gcTimer.stop();
		}
	}

	[[nodiscard]] int activeVideoSlotCount() const {
		return int(_videoSlots.size());
	}

	void invalidateVisuals() {
		_processedImageCache.clear();
		for (auto &slot : _videoSlots) {
			slot->invalidateProcessed();
		}
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	void setActivePeer(uint64 peerId) {
		_activePeerId = peerId;
	}

	[[nodiscard]] const std::vector<WallpaperItem> &items() {
		ensureLoaded();
		return _items;
	}

	[[nodiscard]] const QString &activeGlobalId() {
		ensureLoaded();
		return _activeGlobalId;
	}

	[[nodiscard]] const std::map<uint64, QString> &chatMap() {
		ensureLoaded();
		return _chatMap;
	}

	[[nodiscard]] const WallpaperItem *findById(const QString &id) {
		ensureLoaded();
		if (id.isEmpty()) {
			return nullptr;
		}
		for (const auto &item : _items) {
			if (item.id == id) {
				return &item;
			}
		}
		return nullptr;
	}

	[[nodiscard]] const WallpaperItem *findByPath(const QString &path) {
		ensureLoaded();
		if (path.isEmpty()) {
			return nullptr;
		}
		const auto norm = QFileInfo(path).absoluteFilePath();
		for (const auto &item : _items) {
			if (QFileInfo(item.path).absoluteFilePath() == norm) {
				return &item;
			}
		}
		return nullptr;
	}

	[[nodiscard]] QString peerOverride(uint64 peerId) {
		ensureLoaded();
		if (!peerId) {
			return QString();
		}
		const auto it = _chatMap.find(peerId);
		return (it != _chatMap.end()) ? it->second : QString();
	}

	[[nodiscard]] bool hasPeerWallpaper(uint64 peerId) {
		ensureLoaded();
		return peerId && _chatMap.contains(peerId);
	}

	[[nodiscard]] int perChatCount() {
		ensureLoaded();
		return int(_chatMap.size());
	}

	[[nodiscard]] QString activeSummary() {
		ensureLoaded();
		QString base = u"Стандарт"_q;
		if (Enabled() && !_activeGlobalId.isEmpty()) {
			if (const auto *it = findById(_activeGlobalId)) {
				base = it->title;
			}
		}
		const auto chats = int(_chatMap.size());
		if (chats > 0) {
			if (base == u"Стандарт"_q) {
				return u"Чатов: "_q + QString::number(chats);
			}
			return base + u" · +"_q + QString::number(chats);
		}
		return base;
	}

	[[nodiscard]] rpl::producer<> libraryChanges() const {
		return _libraryChanges.events();
	}

	[[nodiscard]] const DownloadStatus &downloadStatus() const {
		return _dlStatus;
	}

	[[nodiscard]] rpl::producer<DownloadStatus> downloadChanges() const {
		return _dlChanges.events();
	}

	void cacheThumb(const QString &id, const QImage &img) {
		if (img.isNull()) {
			return;
		}
		const auto cap = Extera::Bool(u"maw_opt_aggressive_gc"_q)
			? size_t(12)
			: kMaxThumbCacheEntries;
		while (_thumbs.size() >= cap && !_thumbs.empty()) {
			_thumbs.erase(_thumbs.begin());
		}
		_thumbs[id] = img;
	}

	[[nodiscard]] QImage thumbnailFor(const QString &itemId) {
		ensureLoaded();
		if (const auto it = _thumbs.find(itemId); it != _thumbs.end()) {
			return it->second;
		}
		const auto *item = findById(itemId);
		if (!item) {
			return QImage();
		}
		if (!item->thumbPath.isEmpty() && QFileInfo::exists(item->thumbPath)) {
			QImage img(item->thumbPath);
			if (!img.isNull()) {
				cacheThumb(itemId, img);
				return img;
			}
		}
		// Lazily generate thumbnail if missing.
		if (QFileInfo::exists(item->path)) {
			const auto isImg = (item->kind == MediaKind::Image) || IsStaticImageFile(item->path);
			const auto generated = GenerateThumbnailFile(
				item->id,
				item->path,
				isImg,
				item->startSec);
			if (!generated.isEmpty()) {
				for (auto &mutItem : _items) {
					if (mutItem.id == itemId) {
						mutItem.thumbPath = generated;
						break;
					}
				}
				saveToConfig();
				QImage img(generated);
				if (!img.isNull()) {
					cacheThumb(itemId, img);
					return img;
				}
			}
		}
		return QImage();
	}

	// Add local image/video/gif to library and return its id.
	QString addLocalFile(
			const QString &filePath,
			const QString &customTitle = QString(),
			MediaKind forcedKind = MediaKind::Video,
			bool inferKind = true,
			const QString &sourceUrl = QString(),
			const QString &existingThumb = QString(),
			int startSec = 0,
			int durationSec = 0) {
		ensureLoaded();
		if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
			return QString();
		}
		// Deduplicate if same file & same segment already exists.
		if (const auto *existing = findByPath(filePath);
			existing
			&& existing->startSec == startSec
			&& existing->durationSec == durationSec) {
			if (!customTitle.trimmed().isEmpty()) {
				renameItem(existing->id, customTitle.trimmed());
			}
			return existing->id;
		}

		const auto isImage = inferKind
			? IsStaticImageFile(filePath)
			: (forcedKind == MediaKind::Image);
		const auto kind = inferKind
			? (isImage ? MediaKind::Image : MediaKind::Video)
			: forcedKind;

		WallpaperItem item;
		item.id = MakeUniqueId(kind == MediaKind::YouTube ? u"yt"_q : u"wp"_q);
		item.title = customTitle.trimmed().isEmpty()
			? QFileInfo(filePath).completeBaseName()
			: customTitle.trimmed();
		item.kind = kind;
		item.path = filePath;
		item.sourceUrl = sourceUrl;
		item.startSec = std::max(0, startSec);
		item.durationSec = std::max(0, durationSec);
		item.thumbPath = (!existingThumb.isEmpty() && QFileInfo::exists(existingThumb))
			? existingThumb
			: GenerateThumbnailFile(item.id, filePath, isImage, item.startSec);

		_items.insert(_items.begin(), item);
		if (!item.thumbPath.isEmpty()) {
			QImage thumb(item.thumbPath);
			if (!thumb.isNull()) {
				cacheThumb(item.id, thumb);
			}
		}
		saveToConfig();
		_libraryChanges.fire({});
		return item.id;
	}

	void setGlobalWallpaper(const QString &id) {
		ensureLoaded();
		if (id.isEmpty()) {
			_activeGlobalId.clear();
			Extera::Config::Instance().setBool(u"maw_video_bg_enabled"_q, false);
			Extera::Config::Instance().setString(u"maw_video_bg_path"_q, QString());
		} else if (const auto *item = findById(id)) {
			_activeGlobalId = item->id;
			Extera::Config::Instance().setString(u"maw_video_bg_path"_q, item->path);
			Extera::Config::Instance().setBool(u"maw_video_bg_enabled"_q, true);
		} else {
			return;
		}
		saveToConfig();
		_libraryChanges.fire({});
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	// id == "" -> inherit global; id == kOverrideNoneId -> force standard theme; else -> item id.
	void setPeerWallpaper(uint64 peerId, const QString &id) {
		ensureLoaded();
		if (!peerId) {
			return;
		}
		if (id.isEmpty()) {
			_chatMap.erase(peerId);
		} else if (id == kOverrideNoneId || findById(id) != nullptr) {
			_chatMap[peerId] = id;
		} else {
			return;
		}
		saveToConfig();
		_libraryChanges.fire({});
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	void clearAllPeerWallpapers() {
		ensureLoaded();
		if (_chatMap.empty()) {
			return;
		}
		_chatMap.clear();
		saveToConfig();
		_libraryChanges.fire({});
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	void renameItem(const QString &id, const QString &newTitle) {
		ensureLoaded();
		const auto trimmed = newTitle.trimmed();
		if (trimmed.isEmpty()) {
			return;
		}
		for (auto &item : _items) {
			if (item.id == id) {
				item.title = trimmed;
				saveToConfig();
				_libraryChanges.fire({});
				return;
			}
		}
	}

	void removeItem(const QString &id) {
		ensureLoaded();
		QString thumbToRemove;
		QString pathToRemove;
		bool removed = false;
		for (auto it = _items.begin(); it != _items.end(); ++it) {
			if (it->id == id) {
				thumbToRemove = it->thumbPath;
				// Only delete downloaded files inside our own WallpapersDir.
				if (QFileInfo(it->path).absolutePath().startsWith(
						QFileInfo(WallpapersDir()).absoluteFilePath())) {
					pathToRemove = it->path;
				}
				_items.erase(it);
				removed = true;
				break;
			}
		}
		if (!removed) {
			return;
		}
		_thumbs.erase(id);
		if (_activeGlobalId == id) {
			_activeGlobalId.clear();
			Extera::Config::Instance().setBool(u"maw_video_bg_enabled"_q, false);
			Extera::Config::Instance().setString(u"maw_video_bg_path"_q, QString());
		}
		for (auto it = _chatMap.begin(); it != _chatMap.end(); ) {
			if (it->second == id) {
				it = _chatMap.erase(it);
			} else {
				++it;
			}
		}
		// Stop any video slot using that item.
		_videoSlots.erase(
			std::remove_if(_videoSlots.begin(), _videoSlots.end(), [&](const auto &slot) {
				return slot->key() == id;
			}),
			_videoSlots.end());
		if (!thumbToRemove.isEmpty()) {
			QFile::remove(thumbToRemove);
		}
		if (!pathToRemove.isEmpty()) {
			QFile::remove(pathToRemove);
		}
		saveToConfig();
		_libraryChanges.fire({});
		Maw::Glass::InvalidateCache();
		RepaintAllTopWindows();
	}

	struct Resolved {
		bool active = false;
		bool isPerChat = false;
		WallpaperItem item;
	};

	[[nodiscard]] Resolved resolve(uint64 peerId) {
		ensureLoaded();
		if (peerId != 0) {
			if (const auto it = _chatMap.find(peerId); it != _chatMap.end()) {
				if (it->second == kOverrideNoneId) {
					return Resolved{ false, true, {} };
				}
				if (const auto *found = findById(it->second)) {
					return Resolved{ true, true, *found };
				}
			}
		}
		if (Enabled()) {
			const auto legacyPath = VideoPath();
			if (!legacyPath.isEmpty()) {
				const auto *activeItem = findById(_activeGlobalId);
				if (!activeItem || activeItem->path != legacyPath) {
					syncLegacyPathIntoLibrary();
				}
			}
			if (const auto *activeItem = findById(_activeGlobalId)) {
				return Resolved{ true, false, *activeItem };
			}
		}
		return Resolved{ false, false, {} };
	}

	[[nodiscard]] bool activeForContext(uint64 peerId) {
		return resolve(peerId).active;
	}

	bool paint(
			QPainter &p,
			const QWidget *widget,
			const QRect &rect,
			bool forceBlur,
			bool localOnly = false,
			uint64 explicitPeerId = 0,
			const QWidget *explicitAnchor = nullptr) {
		if (!widget || rect.isEmpty()) {
			return false;
		}
		const auto peerId = explicitPeerId ? explicitPeerId : tScopedPeerId;
		const auto res = resolve(peerId);
		if (!res.active) {
			return false;
		}
		const auto anchor = localOnly
			? widget
			: (res.isPerChat || !Maw::Glass::UnifiedBackground())
			? (explicitAnchor ? explicitAnchor : (tScopedAnchor ? tScopedAnchor : widget->window()))
			: widget->window();
		return paintItem(p, widget, rect, forceBlur, res.item, anchor);
	}

	bool paintSpecificItem(
			QPainter &p,
			const QWidget *widget,
			const QRect &rect,
			bool forceBlur,
			const WallpaperItem &item) {
		if (!widget || rect.isEmpty() || !QFileInfo::exists(item.path)) {
			return false;
		}
		return paintItem(p, widget, rect, forceBlur, item, widget);
	}

	// ========================================================================
	// URL / YouTube Download Pipeline
	// ========================================================================

	void cancelDownload() {
		++_dlGen;
		if (_cancelSave) {
			const auto cancel = base::take(_cancelSave);
			cancel();
		}
		if (_activeProc) {
			_activeProc->disconnect();
			_activeProc->kill();
			_activeProc->deleteLater();
			_activeProc = nullptr;
		}
		if (_activeReply) {
			_activeReply->disconnect();
			_activeReply->abort();
			_activeReply->deleteLater();
			_activeReply = nullptr;
		}
		if (_dlStatus.active) {
			_dlStatus = DownloadStatus{};
			_dlChanges.fire_copy(_dlStatus);
			_libraryChanges.fire({});
		}
	}

	void startUrlDownload(
			Window::SessionController *controller,
			const QString &rawUrl,
			const QString &customTitle,
			int maxHeight,
			int startSec,
			int durationSec,
			uint64 targetPeerId,
			const QString &targetPeerName) {
		const auto urlStr = rawUrl.trimmed();
		const auto parsedUrl = QUrl::fromUserInput(urlStr);
		if (!parsedUrl.isValid() || parsedUrl.host().isEmpty()) {
			_dlStatus = DownloadStatus{
				.active = false,
				.error = u"Некорректная ссылка. Укажите полный URL (https://...)"_q,
				.targetPeerId = targetPeerId,
			};
			_dlChanges.fire_copy(_dlStatus);
			return;
		}

		cancelDownload();
		const auto gen = ++_dlGen;
		const auto ytId = ExtractYouTubeVideoId(urlStr);
		const auto urlStartSec = (startSec > 0) ? startSec : ExtractStartSecondsFromUrl(urlStr);

		_dlStatus = DownloadStatus{
			.active = true,
			.title = customTitle.trimmed().isEmpty()
				? (ytId.isEmpty() ? parsedUrl.host() : (u"YouTube · "_q + ytId))
				: customTitle.trimmed(),
			.statusText = u"Подготовка загрузки..."_q,
			.progress = -1.,
			.error = QString(),
			.targetPeerId = targetPeerId,
		};
		_dlChanges.fire_copy(_dlStatus);
		_libraryChanges.fire({});

		auto sharedMeta = std::make_shared<std::pair<QString, QString>>(
			customTitle.trimmed(),
			QString());

		// If YouTube, fetch oEmbed title + thumbnail in parallel right away!
		if (!ytId.isEmpty()) {
			if (sharedMeta->first.isEmpty()) {
				QNetworkRequest oeReq(QUrl(
					u"https://www.youtube.com/oembed?url=https://www.youtube.com/watch?v="_q
					+ ytId + u"&format=json"_q));
				oeReq.setTransferTimeout(10000);
				const auto oeReply = Extera::SharedNetworkManager()->get(oeReq);
				QObject::connect(oeReply, &QNetworkReply::finished, oeReply, [=] {
					if (oeReply->error() == QNetworkReply::NoError && _dlGen == gen) {
						const auto doc = QJsonDocument::fromJson(oeReply->readAll());
						const auto t = doc.object().value(u"title"_q).toString().trimmed();
						if (!t.isEmpty() && sharedMeta->first.isEmpty()) {
							sharedMeta->first = t;
							_dlStatus.title = t;
							_dlChanges.fire_copy(_dlStatus);
						}
					}
					oeReply->deleteLater();
				});
			}
			QNetworkRequest thReq(QUrl(
				u"https://i.ytimg.com/vi/"_q + ytId + u"/hqdefault.jpg"_q));
			thReq.setTransferTimeout(12000);
			const auto thReply = Extera::SharedNetworkManager()->get(thReq);
			QObject::connect(thReply, &QNetworkReply::finished, thReply, [=] {
				if (thReply->error() == QNetworkReply::NoError && _dlGen == gen) {
					QImage img;
					if (img.loadFromData(thReply->readAll())) {
						const auto p = ThumbsDir() + u"/yt_pre_"_q + ytId + u".jpg"_q;
						if (MakeCoverThumbnail(img).save(p, "JPG", 86)) {
							sharedMeta->second = p;
						}
					}
				}
				thReply->deleteLater();
			});
		}

		const auto finishSuccess = [=](
				const QString &savedPath,
				MediaKind kind,
				int effStart,
				int effDur) {
			if (_dlGen != gen) {
				return;
			}
			const auto finalTitle = !sharedMeta->first.isEmpty()
				? sharedMeta->first
				: (!ytId.isEmpty() ? (u"YouTube · "_q + ytId) : QFileInfo(savedPath).completeBaseName());
			const auto id = addLocalFile(
				savedPath,
				finalTitle,
				kind,
				false,
				urlStr,
				sharedMeta->second,
				effStart,
				effDur);
			_dlStatus = DownloadStatus{};
			_dlChanges.fire_copy(_dlStatus);
			if (id.isEmpty()) {
				_dlStatus.error = u"Не удалось обработать скачанный файл"_q;
				_dlChanges.fire_copy(_dlStatus);
				return;
			}
			if (targetPeerId != 0) {
				setPeerWallpaper(targetPeerId, id);
				if (controller) {
					controller->showToast(
						u"Обои установлены для «"_q + targetPeerName + u"»"_q);
				}
			} else {
				setGlobalWallpaper(id);
				if (controller) {
					controller->showToast(u"Обои установлены: "_q + finalTitle);
				}
			}
		};

		const auto finishError = [=](const QString &msg) {
			if (_dlGen != gen) {
				return;
			}
			_dlStatus = DownloadStatus{
				.active = false,
				.title = _dlStatus.title,
				.statusText = QString(),
				.progress = -1.,
				.error = msg,
				.targetPeerId = targetPeerId,
			};
			_dlChanges.fire_copy(_dlStatus);
			_libraryChanges.fire({});
			if (controller) {
				controller->showToast(msg);
			}
		};

		// Case 1: Direct image/video URL -> download cleanly with Qt Network.
		if (ytId.isEmpty() && LooksLikeDirectMediaUrl(urlStr)) {
			_dlStatus.statusText = u"Скачивание файла..."_q;
			_dlStatus.progress = 0.;
			_dlChanges.fire_copy(_dlStatus);

			QNetworkRequest req(parsedUrl);
			req.setTransferTimeout(60000);
			req.setAttribute(
				QNetworkRequest::RedirectPolicyAttribute,
				QNetworkRequest::NoLessSafeRedirectPolicy);
			req.setHeader(QNetworkRequest::UserAgentHeader, u"Mozilla/5.0 MawGram"_q);

			const auto reply = Extera::SharedNetworkManager()->get(req);
			_activeReply = reply;

			auto outPath = std::make_shared<QString>();
			auto saveFile = std::make_shared<std::unique_ptr<QSaveFile>>();
			auto totalBytes = std::make_shared<qint64>(0);
			auto writeError = std::make_shared<bool>(false);

			_cancelSave = [saveFile, writeError] {
				*writeError = true;
				if (*saveFile) {
					(*saveFile)->cancelWriting();
					saveFile->reset();
				}
			};

			const auto ensureOpened = [=]() -> bool {
				if (*saveFile) {
					return (*saveFile)->isOpen();
				}
				auto ext = QFileInfo(reply->url().path()).suffix().toLower();
				if (ext.isEmpty()) {
					ext = QFileInfo(parsedUrl.path()).suffix().toLower();
				}
				if (ext.isEmpty()) {
					const auto ct = reply->header(
						QNetworkRequest::ContentTypeHeader).toString().toLower();
					if (ct.contains(u"png"_q)) ext = u"png"_q;
					else if (ct.contains(u"jpeg"_q) || ct.contains(u"jpg"_q)) ext = u"jpg"_q;
					else if (ct.contains(u"webp"_q)) ext = u"webp"_q;
					else if (ct.contains(u"gif"_q)) ext = u"gif"_q;
					else if (ct.contains(u"webm"_q)) ext = u"webm"_q;
					else ext = u"mp4"_q;
				}
				*outPath = WallpapersDir() + u"/"_q + MakeUniqueId(u"url"_q) + u"."_q + ext;
				auto file = std::make_unique<QSaveFile>(*outPath);
				if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
					*writeError = true;
					return false;
				}
				*saveFile = std::move(file);
				return true;
			};

			const auto drainReply = [=] {
				while (reply->bytesAvailable() > 0) {
					const auto chunk = reply->read(kDownloadChunkBytes);
					if (chunk.isEmpty()) {
						break;
					}
					*totalBytes += chunk.size();
					if (*totalBytes > kMaxDirectDownloadBytes
						|| !ensureOpened()
						|| (*saveFile)->write(chunk) != chunk.size()) {
						*writeError = true;
						if (*saveFile) {
							(*saveFile)->cancelWriting();
						}
						if (reply->isRunning()) {
							reply->abort();
						}
						return;
					}
				}
			};

			QObject::connect(reply, &QNetworkReply::readyRead, reply, [=] {
				if (_dlGen != gen || *writeError) return;
				const auto status = reply->attribute(
					QNetworkRequest::HttpStatusCodeAttribute).toInt();
				if (status >= 400) {
					*writeError = true;
					reply->abort();
					return;
				}
				drainReply();
			});

			QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [=](qint64 recv, qint64 total) {
				if (_dlGen != gen) return;
				if (total > 0) {
					_dlStatus.progress = std::clamp(double(recv) / double(total), 0., 1.);
					_dlStatus.statusText = u"Скачивание... "_q
						+ QString::number(int(std::round(_dlStatus.progress * 100.)))
						+ u"%"_q;
				} else {
					_dlStatus.statusText = u"Скачивание... "_q
						+ QString::number(recv / 1024) + u" КБ"_q;
				}
				_dlChanges.fire_copy(_dlStatus);
			});

			QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
				if (_activeReply == reply) {
					_activeReply = nullptr;
					_cancelSave = nullptr;
				}
				const auto err = reply->error();
				const auto errStr = reply->errorString();
				const auto status = reply->attribute(
					QNetworkRequest::HttpStatusCodeAttribute).toInt();
				if (_dlGen == gen && err == QNetworkReply::NoError && !*writeError && status < 400) {
					drainReply();
				}
				reply->deleteLater();

				if (_dlGen != gen) {
					if (*saveFile) {
						(*saveFile)->cancelWriting();
						saveFile->reset();
					}
					return;
				}
				if (err != QNetworkReply::NoError || status >= 400 || *writeError || *totalBytes < 1024 || !*saveFile) {
					if (*saveFile) {
						(*saveFile)->cancelWriting();
						saveFile->reset();
					}
					finishError(u"Ошибка загрузки: "_q + (errStr.isEmpty() ? u"файл недоступен"_q : errStr));
					return;
				}
				if (!(*saveFile)->commit()) {
					(*saveFile)->cancelWriting();
					saveFile->reset();
					finishError(u"Не удалось сохранить файл на диск"_q);
					return;
				}
				saveFile->reset();
				const auto isImg = IsStaticImageFile(*outPath);
				finishSuccess(
					*outPath,
					isImg ? MediaKind::Image : MediaKind::Video,
					0,
					0);
			});
			return;
		}

		// Case 2: YouTube / TikTok / Vimeo / any web video via yt-dlp!
		const auto runYtDlp = std::make_shared<Fn<void(QString, bool)>>();
		*runYtDlp = [=](const QString &ytBin, bool fallbackLowRes) {
			if (_dlGen != gen) return;

			auto ffmpegBin = QStandardPaths::findExecutable(u"ffmpeg"_q);
			if (ffmpegBin.isEmpty()) {
				ffmpegBin = QStandardPaths::findExecutable(u"ffmpeg.exe"_q);
			}
			const auto bundledFfmpeg = ToolsDir() + u"/ffmpeg.exe"_q;
			if (ffmpegBin.isEmpty() && QFileInfo::exists(bundledFfmpeg)) {
				ffmpegBin = bundledFfmpeg;
			}
			const auto hasFfmpeg = !ffmpegBin.isEmpty();

			const auto baseId = MakeUniqueId(u"yt"_q);
			const auto outTemplate = WallpapersDir() + u"/"_q + baseId + u".%(ext)s"_q;
			const auto fmtCap = fallbackLowRes
				? 480
				: std::clamp(maxHeight, 480, 1080);

			// Always pick a single video-only or muxed stream so yt-dlp NEVER needs
			// audio/video merging when ffmpeg is not installed!
			const auto formatSpec = QString(
				u"bestvideo[height<=%1][vcodec^=avc1][ext=mp4]"
				"/bestvideo[height<=%1][ext=mp4]"
				"/best[height<=%1][ext=mp4]"
				"/bestvideo[height<=%1]"
				"/best[height<=%1]"
				"/best[ext=mp4]/best"_q).arg(fmtCap);

			QStringList args;
			args << u"-f"_q << formatSpec
				 << u"--no-playlist"_q
				 << u"--force-overwrites"_q
				 << u"--no-part"_q
				 << u"--newline"_q
				 << u"--progress"_q;
			if (fallbackLowRes) {
				args << u"--extractor-args"_q << u"youtube:player_client=android_vr,tv,web"_q;
			}
			if (Core::IsAppLaunched()) {
				const auto &ps = Core::App().settings().proxy();
				if (ps.isEnabled()) {
					const auto &sel = ps.selected();
					if ((sel.type == MTP::ProxyData::Type::Socks5
						|| sel.type == MTP::ProxyData::Type::Http)
						&& !sel.host.isEmpty() && sel.port > 0) {
						const auto scheme = (sel.type == MTP::ProxyData::Type::Socks5)
							? u"socks5://"_q
							: u"http://"_q;
						const auto auth = sel.user.isEmpty()
							? QString()
							: (sel.user + u":"_q + sel.password + u"@"_q);
						args << u"--proxy"_q
							 << (scheme + auth + sel.host + u":"_q + QString::number(sel.port));
					}
				}
			}

			bool trimmedByYtDlp = false;
			if (hasFfmpeg && durationSec > 0) {
				const auto endSec = urlStartSec + durationSec;
				args << u"--ffmpeg-location"_q << QFileInfo(ffmpegBin).absolutePath()
					 << u"--download-sections"_q
					 << (u"*"_q + FormatSeconds(urlStartSec) + u"-"_q + FormatSeconds(endSec));
				trimmedByYtDlp = true;
			} else if (!fallbackLowRes) {
				args << u"--max-filesize"_q << u"150M"_q;
			}

			args << u"-o"_q << outTemplate << urlStr;

			_dlStatus.statusText = fallbackLowRes
				? u"Видео большое — пробую 480p..."_q
				: (u"Скачивание с YouTube ("_q + QString::number(fmtCap) + u"p)..."_q);
			_dlStatus.progress = 0.;
			_dlChanges.fire_copy(_dlStatus);

			const auto proc = new QProcess(qApp);
			_activeProc = proc;
			proc->setProcessChannelMode(QProcess::SeparateChannels);

			auto stderrBuf = std::make_shared<QString>();
			auto stdoutBuf = std::make_shared<QString>();

			QObject::connect(proc, &QProcess::readyReadStandardOutput, proc, [=] {
				if (_dlGen != gen) return;
				const auto chunk = QString::fromUtf8(proc->readAllStandardOutput());
				*stdoutBuf += chunk;
				static const QRegularExpression pctRe(uR"(\[download\]\s+(\d+(?:\.\d+)?)%)"_q);
				auto it = pctRe.globalMatch(chunk);
				QRegularExpressionMatch last;
				while (it.hasNext()) {
					last = it.next();
				}
				if (last.hasMatch()) {
					const auto pct = last.captured(1).toDouble();
					_dlStatus.progress = std::clamp(pct / 100.0, 0., 1.);
					_dlStatus.statusText = u"Скачивание с YouTube... "_q
						+ QString::number(int(std::round(pct))) + u"%"_q;
					_dlChanges.fire_copy(_dlStatus);
				}
			});

			QObject::connect(proc, &QProcess::readyReadStandardError, proc, [=] {
				*stderrBuf += QString::fromUtf8(proc->readAllStandardError());
			});

			QObject::connect(proc, &QProcess::errorOccurred, proc, [=](QProcess::ProcessError) {
				if (_activeProc == proc && proc->state() == QProcess::NotRunning) {
					_activeProc = nullptr;
					proc->deleteLater();
					finishError(u"Не удалось запустить yt-dlp для загрузки видео"_q);
				}
			});

			QObject::connect(
				proc,
				QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
				proc,
				[=](int code, QProcess::ExitStatus status) {
					if (_activeProc == proc) {
						_activeProc = nullptr;
					}
					proc->deleteLater();
					if (_dlGen != gen) return;

					// Find downloaded file matching baseId.*
					QString foundPath;
					const auto entries = QDir(WallpapersDir()).entryInfoList(
						QStringList{ baseId + u".*"_q },
						QDir::Files);
					for (const auto &fi : entries) {
						if (fi.size() > 4096) {
							foundPath = fi.absoluteFilePath();
							break;
						}
					}

					if (status == QProcess::NormalExit && code == 0 && !foundPath.isEmpty()) {
						// If yt-dlp didn't trim (no ffmpeg), our decoder loops [startSec, startSec+dur]!
						const auto loopStart = trimmedByYtDlp ? 0 : urlStartSec;
						const auto loopDur = trimmedByYtDlp ? 0 : durationSec;
						finishSuccess(
							foundPath,
							ytId.isEmpty() ? MediaKind::Video : MediaKind::YouTube,
							loopStart,
							loopDur);
						return;
					}

					// Clean partial file if any.
					for (const auto &fi : entries) {
						QFile::remove(fi.absoluteFilePath());
					}

					const auto errLower = (*stderrBuf + u"\n"_q + *stdoutBuf).toLower();
					if (!fallbackLowRes
						&& (errLower.contains(u"filesize"_q)
							|| errLower.contains(u"larger than"_q)
							|| errLower.contains(u"requested format"_q)
							|| errLower.contains(u"nsig"_q)
							|| errLower.contains(u"403"_q)
							|| errLower.contains(u"sign in"_q)
							|| errLower.contains(u"bot"_q)
							|| code == 0)) {
						(*runYtDlp)(ytBin, true);
						return;
					}

					QString reason = u"Не удалось скачать видео по ссылке"_q;
					if (errLower.contains(u"private video"_q)) {
						reason = u"Видео приватное или недоступно"_q;
					} else if (errLower.contains(u"unavailable"_q)) {
						reason = u"Видео недоступно на YouTube"_q;
					} else if (errLower.contains(u"sign in"_q) || errLower.contains(u"age"_q)) {
						reason = u"YouTube требует вход или подтверждение возраста"_q;
					} else if (errLower.contains(u"unable to download"_q) || errLower.contains(u"urlopen"_q)) {
						reason = u"Нет доступа к YouTube (проверьте сеть или VPN)"_q;
					}
					finishError(reason);
				});

			proc->start(ytBin, args);
			proc->closeWriteChannel();
		};

		auto ytBin = QStandardPaths::findExecutable(u"yt-dlp"_q);
		if (ytBin.isEmpty()) {
			ytBin = QStandardPaths::findExecutable(u"yt-dlp.exe"_q);
		}
		const auto bundledYt = ToolsDir() + u"/yt-dlp.exe"_q;
		if (ytBin.isEmpty() && QFileInfo::exists(bundledYt) && QFileInfo(bundledYt).size() > 500000) {
			ytBin = bundledYt;
		}
		if (!ytBin.isEmpty()) {
			(*runYtDlp)(ytBin, false);
			return;
		}

		// Auto-download yt-dlp.exe into tdata/tools/
		_dlStatus.statusText = u"Загрузка компонента YouTube (yt-dlp)..."_q;
		_dlStatus.progress = 0.;
		_dlChanges.fire_copy(_dlStatus);

		auto saveFile = std::make_shared<QSaveFile>(bundledYt);
		if (!saveFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			finishError(u"Не удалось создать файл для загрузки yt-dlp"_q);
			return;
		}
		auto totalBytes = std::make_shared<qint64>(0);
		auto writeError = std::make_shared<bool>(false);

		QNetworkRequest req(QUrl(
			u"https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe"_q));
		req.setTransferTimeout(90000);
		req.setAttribute(
			QNetworkRequest::RedirectPolicyAttribute,
			QNetworkRequest::NoLessSafeRedirectPolicy);
		const auto reply = Extera::SharedNetworkManager()->get(req);
		_activeReply = reply;

		_cancelSave = [saveFile, writeError] {
			*writeError = true;
			saveFile->cancelWriting();
		};

		const auto drainYt = [=] {
			while (reply->bytesAvailable() > 0) {
				const auto chunk = reply->read(kDownloadChunkBytes);
				if (chunk.isEmpty()) {
					break;
				}
				*totalBytes += chunk.size();
				if (*totalBytes > kMaxYtDlpBytes
					|| saveFile->write(chunk) != chunk.size()) {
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
			if (_dlGen != gen || *writeError) return;
			const auto status = reply->attribute(
				QNetworkRequest::HttpStatusCodeAttribute).toInt();
			if (status >= 400) {
				*writeError = true;
				reply->abort();
				return;
			}
			drainYt();
		});

		QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [=](qint64 recv, qint64 total) {
			if (_dlGen != gen) return;
			if (total > 0) {
				_dlStatus.progress = std::clamp(double(recv) / double(total), 0., 1.);
				_dlStatus.statusText = u"Загрузка yt-dlp... "_q
					+ QString::number(int(std::round(_dlStatus.progress * 100.))) + u"%"_q;
				_dlChanges.fire_copy(_dlStatus);
			}
		});

		QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
			if (_activeReply == reply) {
				_activeReply = nullptr;
				_cancelSave = nullptr;
			}
			const auto err = reply->error();
			const auto status = reply->attribute(
				QNetworkRequest::HttpStatusCodeAttribute).toInt();
			if (_dlGen == gen && err == QNetworkReply::NoError && !*writeError && status < 400) {
				drainYt();
			}
			reply->deleteLater();
			if (_dlGen != gen) {
				saveFile->cancelWriting();
				return;
			}
			if (err == QNetworkReply::NoError
				&& status < 400
				&& !*writeError
				&& *totalBytes > 500000
				&& saveFile->commit()) {
				(*runYtDlp)(bundledYt, false);
				return;
			}
			saveFile->cancelWriting();
			finishError(u"Не удалось загрузить yt-dlp (проверьте доступ к GitHub)"_q);
		});
	}

private:
	struct ImageEntry {
		QString path;
		qint64 mtime = 0;
		QImage image;
		crl::time lastUsed = 0;
	};

	struct ProcessedImageEntry {
		QString path;
		qint64 mtime = 0;
		int blurPx = 0;
		int sat = 100;
		bool flipH = false;
		QImage image;
		crl::time lastUsed = 0;
	};

	WallpaperEngine() {
		_gcTimer.setInterval(3000);
		QObject::connect(&_gcTimer, &QTimer::timeout, qApp, [this] {
			cleanupIdleVideoSlots();
		});
	}

	void loadFromConfig() {
		_items.clear();
		_chatMap.clear();
		auto &cfg = Extera::Config::Instance();
		const auto arr = cfg.valueOf(kKeyLibrary).toArray();
		for (const auto &v : arr) {
			const auto o = v.toObject();
			WallpaperItem item;
			item.id = o.value(u"id"_q).toString();
			item.title = o.value(u"title"_q).toString();
			item.kind = KindFromString(o.value(u"kind"_q).toString());
			item.path = o.value(u"path"_q).toString();
			item.sourceUrl = o.value(u"sourceUrl"_q).toString();
			item.thumbPath = o.value(u"thumbPath"_q).toString();
			item.startSec = std::max(0, o.value(u"startSec"_q).toInt());
			item.durationSec = std::max(0, o.value(u"durationSec"_q).toInt());
			if (!item.id.isEmpty() && !item.path.isEmpty() && QFileInfo::exists(item.path)) {
				if (item.title.isEmpty()) {
					item.title = QFileInfo(item.path).completeBaseName();
				}
				_items.push_back(std::move(item));
			}
		}
		_activeGlobalId = cfg.stringValue(kKeyActiveId);
		if (!_activeGlobalId.isEmpty() && !findById(_activeGlobalId)) {
			_activeGlobalId.clear();
		}
		const auto mapObj = cfg.valueOf(kKeyChatMap).toObject();
		for (auto it = mapObj.begin(); it != mapObj.end(); ++it) {
			bool ok = false;
			const auto peerId = it.key().toULongLong(&ok);
			const auto wpId = it.value().toString();
			if (ok && peerId != 0 && (wpId == kOverrideNoneId || findById(wpId))) {
				_chatMap[peerId] = wpId;
			}
		}
	}

	void saveToConfig() {
		QJsonArray arr;
		for (const auto &item : _items) {
			arr.append(QJsonObject{
				{ u"id"_q, item.id },
				{ u"title"_q, item.title },
				{ u"kind"_q, KindToString(item.kind) },
				{ u"path"_q, item.path },
				{ u"sourceUrl"_q, item.sourceUrl },
				{ u"thumbPath"_q, item.thumbPath },
				{ u"startSec"_q, item.startSec },
				{ u"durationSec"_q, item.durationSec },
			});
		}
		QJsonObject mapObj;
		for (const auto &[peerId, wpId] : _chatMap) {
			mapObj.insert(QString::number(peerId), wpId);
		}
		auto &cfg = Extera::Config::Instance();
		cfg.setValue(kKeyLibrary, arr);
		cfg.setString(kKeyActiveId, _activeGlobalId);
		cfg.setValue(kKeyChatMap, mapObj);
	}

	void syncLegacyPathIntoLibrary() {
		const auto legacyPath = VideoPath();
		if (legacyPath.isEmpty() || !QFileInfo::exists(legacyPath)) {
			return;
		}
		if (const auto *existing = findByPath(legacyPath)) {
			if (Enabled() && _activeGlobalId != existing->id) {
				_activeGlobalId = existing->id;
				saveToConfig();
			}
			return;
		}
		const auto isImg = IsStaticImageFile(legacyPath);
		WallpaperItem item;
		item.id = MakeUniqueId(u"wp"_q);
		item.title = QFileInfo(legacyPath).completeBaseName();
		item.kind = isImg ? MediaKind::Image : MediaKind::Video;
		item.path = legacyPath;
		item.thumbPath = GenerateThumbnailFile(item.id, legacyPath, isImg, 0);
		_items.insert(_items.begin(), item);
		if (Enabled()) {
			_activeGlobalId = item.id;
		}
		saveToConfig();
	}

	[[nodiscard]] QImage acquireStaticImage(
			const QString &path,
			int blurPx,
			int sat,
			bool flipH) {
		const auto now = crl::now();

		if (blurPx > 0 || sat != 100 || flipH) {
			for (auto &entry : _processedImageCache) {
				if (entry.path == path
					&& entry.blurPx == blurPx
					&& entry.sat == sat
					&& entry.flipH == flipH) {
					entry.lastUsed = now;
					return entry.image;
				}
			}
		}

		QImage base;
		for (auto &entry : _imageCache) {
			if (entry.path == path) {
				entry.lastUsed = now;
				base = entry.image;
				break;
			}
		}
		if (base.isNull()) {
			if (!QFileInfo::exists(path)) {
				return QImage();
			}
			const auto maxImgDim = Extera::Bool(u"maw_opt_aggressive_gc"_q)
				? 1600
				: kMaxImageDecodeDim;
			base = LoadScaledImage(path, maxImgDim);
			if (base.isNull()) {
				return QImage();
			}
			const auto maxEntries = Extera::Bool(u"maw_opt_aggressive_gc"_q)
				? size_t(1)
				: kMaxImageCacheEntries;
			while (_imageCache.size() >= maxEntries) {
				auto oldest = std::min_element(
					_imageCache.begin(),
					_imageCache.end(),
					[](const ImageEntry &a, const ImageEntry &b) {
						return a.lastUsed < b.lastUsed;
					});
				if (oldest != _imageCache.end()) {
					_imageCache.erase(oldest);
				} else {
					break;
				}
			}
			_imageCache.push_back({ path, 0, base, now });
		}

		if (blurPx <= 0 && sat == 100 && !flipH) {
			return base;
		}

		auto processed = ProcessFrame(base, blurPx, sat, flipH);
		// Keep at 2 even under aggressive_gc so (normal chat, forceBlur Glass) pair never thrashes per frame.
		const auto maxProc = kMaxProcessedImageEntries;
		while (_processedImageCache.size() >= maxProc) {
			auto oldest = std::min_element(
				_processedImageCache.begin(),
				_processedImageCache.end(),
				[](const ProcessedImageEntry &a, const ProcessedImageEntry &b) {
					return a.lastUsed < b.lastUsed;
				});
			if (oldest != _processedImageCache.end()) {
				_processedImageCache.erase(oldest);
			} else {
				break;
			}
		}
		_processedImageCache.push_back({ path, 0, blurPx, sat, flipH, processed, now });
		return processed;
	}

	[[nodiscard]] VideoSlot *ensureVideoSlot(const WallpaperItem &item) {
		for (auto &slot : _videoSlots) {
			if (slot->key() == item.id) {
				if (slot->failed()) {
					return nullptr;
				}
				slot->touch();
				return slot.get();
			}
		}
		const auto maxSlots = (Extera::Bool(u"maw_opt_video_lite"_q)
				|| Extera::Bool(u"maw_opt_aggressive_gc"_q))
			? size_t(1)
			: kMaxConcurrentVideoSlots;
		while (_videoSlots.size() >= maxSlots) {
			auto oldest = std::min_element(
				_videoSlots.begin(),
				_videoSlots.end(),
				[](const auto &a, const auto &b) {
					return a->lastUsedAt() < b->lastUsedAt();
				});
			if (oldest != _videoSlots.end()) {
				_videoSlots.erase(oldest);
			} else {
				break;
			}
		}
		const auto thumb = thumbnailFor(item.id);
		auto slot = std::make_unique<VideoSlot>(
			item.id,
			item.path,
			item.startSec,
			item.durationSec,
			thumb);
		auto *raw = slot.get();
		_videoSlots.push_back(std::move(slot));
		if (!_gcTimer.isActive()) {
			_gcTimer.start();
		}
		return raw;
	}

	void cleanupIdleVideoSlots() {
		const auto now = crl::now();
		const auto timeout = Extera::Bool(u"maw_opt_aggressive_gc"_q)
			? crl::time(2500)
			: kVideoIdleTimeout;
		_videoSlots.erase(
			std::remove_if(_videoSlots.begin(), _videoSlots.end(), [&](const auto &slot) {
				return (now - slot->lastUsedAt()) > timeout;
			}),
			_videoSlots.end());
		if (_videoSlots.empty() && _gcTimer.isActive()) {
			_gcTimer.stop();
		}
	}

	bool paintItem(
			QPainter &p,
			const QWidget *widget,
			const QRect &rect,
			bool forceBlur,
			const WallpaperItem &item,
			const QWidget *anchor) {
		const auto blurPx = forceBlur
			? std::max(BlurStrength(), 14)
			: BlurStrength();
		const auto sat = SaturationPercent();
		const auto flipH = FlipHorizontal();

		const auto isImage = (item.kind == MediaKind::Image);
		QImage frame;
		if (isImage) {
			frame = acquireStaticImage(item.path, blurPx, sat, flipH);
		} else {
			if (const auto slot = ensureVideoSlot(item)) {
				frame = slot->acquireFrame(blurPx, sat, flipH, forceBlur, widget);
			}
		}
		if (frame.isNull()) {
			return false;
		}

		const auto refWidget = anchor ? anchor : widget;
		const auto refSize = refWidget->size();
		if (refSize.isEmpty()) {
			return false;
		}
		const auto origin = (refWidget != widget)
			? widget->mapTo(refWidget, rect.topLeft())
			: rect.topLeft();

		const auto imgW = qreal(frame.width());
		const auto imgH = qreal(frame.height());
		const auto areaW = qreal(refSize.width());
		const auto areaH = qreal(refSize.height());
		if (imgW <= 0. || imgH <= 0.) {
			return false;
		}

		const auto fit = FitMode();
		const auto zoom = ZoomPercent() / 100.0;

		p.save();
		p.setRenderHint(QPainter::SmoothPixmapTransform, true);
		p.setClipRect(rect, Qt::IntersectClip);

		if (fit == kFitStretch) {
			const auto scaleX = (areaW / imgW) * zoom;
			const auto scaleY = (areaH / imgH) * zoom;
			const auto drawW = imgW * scaleX;
			const auto drawH = imgH * scaleY;
			const auto offsetX = (areaW - drawW) * 0.5;
			const auto offsetY = (areaH - drawH) * 0.5;
			const auto srcRect = QRectF(
				(origin.x() - offsetX) / scaleX,
				(origin.y() - offsetY) / scaleY,
				rect.width() / scaleX,
				rect.height() / scaleY);
			p.drawImage(QRectF(rect), frame, srcRect);
		} else if (fit == kFitContain) {
			p.fillRect(rect, QColor(14, 14, 18));
			const auto scale = std::min(areaW / imgW, areaH / imgH) * zoom;
			const auto drawW = imgW * scale;
			const auto drawH = imgH * scale;
			const auto offsetX = (areaW - drawW) * 0.5;
			const auto offsetY = (areaH - drawH) * 0.5;
			const auto targetRect = QRectF(
				rect.left() - origin.x() + offsetX,
				rect.top() - origin.y() + offsetY,
				drawW,
				drawH);
			p.drawImage(targetRect, frame);
		} else {
			const auto scale = std::max(areaW / imgW, areaH / imgH) * zoom;
			const auto drawW = imgW * scale;
			const auto drawH = imgH * scale;
			const auto offsetX = (areaW - drawW) * 0.5;
			const auto offsetY = (areaH - drawH) * 0.5;
			const auto srcRect = QRectF(
				(origin.x() - offsetX) / scale,
				(origin.y() - offsetY) / scale,
				rect.width() / scale,
				rect.height() / scale);
			p.drawImage(QRectF(rect), frame, srcRect);
		}

		const auto tint = TintPercent();
		if (tint > 0) {
			auto tc = Maw::Glass::AccentColor();
			tc.setAlphaF(std::clamp(tint / 100.0, 0.0, 0.65));
			p.fillRect(rect, tc);
		}

		const auto dim = DimPercent();
		if (dim > 0) {
			p.fillRect(rect, QColor(0, 0, 0, int(std::round(dim * 2.55))));
		}
		p.restore();
		return true;
	}

	bool _loaded = false;
	uint64 _activePeerId = 0;
	std::vector<WallpaperItem> _items;
	QString _activeGlobalId;
	std::map<uint64, QString> _chatMap;
	std::map<QString, QImage> _thumbs;

	std::vector<ImageEntry> _imageCache;
	std::vector<ProcessedImageEntry> _processedImageCache;
	std::vector<std::unique_ptr<VideoSlot>> _videoSlots;
	QTimer _gcTimer;

	rpl::event_stream<> _libraryChanges;

	uint64_t _dlGen = 0;
	QPointer<QProcess> _activeProc;
	QPointer<QNetworkReply> _activeReply;
	Fn<void()> _cancelSave;
	DownloadStatus _dlStatus;
	rpl::event_stream<DownloadStatus> _dlChanges;
};

// ============================================================================
// Reusable UI Helpers (Zero Visual Bugs across Glass/MD3E/baseMD3/Telegram)
// ============================================================================

void PaintPreviewCard(
		QPainter &p,
		const QWidget *widget,
		const QRect &r,
		uint64 previewPeerId,
		const QString &emptyHint) {
	auto hq = PainterHighQualityEnabler(p);
	const auto accent = Maw::Glass::AccentColor();
	const auto dark = Window::Theme::IsNightMode();
	const auto md3e = Maw::Glass::Md3ExpressiveMode();

	QPainterPath clip;
	clip.addRoundedRect(QRectF(r), 16., 16.);
	p.save();
	p.setClipPath(clip);

	bool painted = false;
	if (WallpaperEngine::Instance().activeForContext(previewPeerId)) {
		painted = WallpaperEngine::Instance().paint(
			p, widget, r, false, true, previewPeerId, widget);
	}
	if (!painted) {
		if (md3e) {
			const auto pal = style::ComputeMd3Palette(accent, dark);
			p.fillRect(r, pal.surfaceContainerLow);
			auto b1 = pal.primaryContainer;
			b1.setAlpha(dark ? 150 : 170);
			p.setPen(Qt::NoPen);
			p.setBrush(b1);
			p.drawPath(Maw::Glass::OrganicBlobPath(
				QRectF(r.right() - 88, r.top() - 24, 114, 114), 5, 0.16, 0.06, 14.));
			auto b2 = pal.tertiaryContainer;
			b2.setAlpha(dark ? 130 : 155);
			p.setBrush(b2);
			p.drawPath(Maw::Glass::ScallopedCookiePath(
				QRectF(r.left() + 18, r.bottom() - 56, 62, 62), 10, 0.09, 10.));
		} else {
			QLinearGradient grad(r.topLeft(), r.bottomRight());
			grad.setColorAt(0., Maw::Glass::BlendColors(st::windowBgOver->c, accent, 0.14));
			grad.setColorAt(1., Maw::Glass::BlendColors(st::windowBg->c, accent, 0.24));
			p.fillRect(r, grad);
		}
	}

	// Sample incoming & outgoing chat bubbles for readability check.
	const auto inB = QRectF(r.left() + 14., r.top() + 14., std::min(190., r.width() * 0.48), 32.);
	const auto outB = QRectF(r.right() - std::min(210., r.width() * 0.52) - 14., r.bottom() - 46., std::min(210., r.width() * 0.52), 32.);
	Maw::Glass::PaintGlassBubble(
		p, inB, 14, 14, 5, 14, false, false,
		dark ? QColor(36, 34, 44) : QColor(255, 255, 255));
	p.setPen(dark ? QColor(245, 245, 250) : QColor(30, 30, 36));
	p.setFont(st::normalFont);
	p.drawText(inB.adjusted(10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft,
		painted ? u"Классные обои!"_q : emptyHint);

	Maw::Glass::PaintGlassBubble(p, outB, 14, 14, 14, 5, true, false, accent);
	p.setPen(Qt::white);
	p.drawText(outB.adjusted(10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft,
		u"Выглядят отлично ✨"_q);

	p.restore();
}

void ShowRenameWallpaperBox(
		not_null<Window::SessionController*> controller,
		const QString &itemId,
		const QString &currentTitle) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Переименовать обои"_q));
		const auto field = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				rpl::single(u"Название обоев"_q),
				currentTitle));
		box->setFocusCallback([=] {
			field->setFocusFast();
		});
		const auto save = [=] {
			const auto text = field->getLastText().trimmed();
			if (!text.isEmpty()) {
				WallpaperEngine::Instance().renameItem(itemId, text);
			}
			box->closeBox();
		};
		field->submits() | rpl::on_next(save, field->lifetime());
		box->addButton(rpl::single(u"Сохранить"_q), save);
		box->addButton(rpl::single(u"Отмена"_q), [=] { box->closeBox(); });
	}));
}

// Searchable chat picker with real avatars.
void ShowPickChatBox(
		not_null<Window::SessionController*> controller,
		const QString &title,
		Fn<void(not_null<PeerData*>)> onChosen) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(title));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();
		const auto search = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				rpl::single(u"Поиск чата по названию..."_q)),
			st::boxRowPadding);

		box->setFocusCallback([=] {
			search->setFocusFast();
		});

		const auto listWrap = content->add(object_ptr<Ui::VerticalLayout>(content));

		auto peers = std::make_shared<std::vector<not_null<PeerData*>>>();
		for (const auto &row : controller->session().data().chatsList()->indexed()->all()) {
			if (const auto history = row->history()) {
				peers->push_back(history->peer);
				if (peers->size() >= 160) {
					break;
				}
			}
		}

		const auto rebuild = [=](const QString &query) {
			while (listWrap->count() > 0) {
				delete listWrap->widgetAt(0);
			}
			const auto q = query.trimmed().toLower();
			auto shown = 0;
			for (const auto peer : *peers) {
				const auto name = peer->name();
				if (!q.isEmpty() && !name.toLower().contains(q)) {
					continue;
				}
				const auto row = listWrap->add(
					object_ptr<Ui::RpWidget>(listWrap),
					QMargins(12, 3, 12, 3));
				row->resize(std::max(280, box->width() - 24), 52);
				row->setCursor(style::cur_pointer);
				row->setMouseTracking(true);

				struct RowState {
					Ui::PeerUserpicView userpic;
					bool hovered = false;
				};
				const auto st = row->lifetime().make_state<RowState>();
				const auto peerId = peer->id.value;

				row->paintRequest() | rpl::on_next([=](QRect) {
					QPainter p(row);
					auto hq = PainterHighQualityEnabler(p);
					const auto r = QRectF(row->rect());
					const auto accent = Maw::Glass::AccentColor();
					const auto dark = Window::Theme::IsNightMode();
					const auto overrideId = WallpaperEngine::Instance().peerOverride(peerId);
					const auto hasCustom = !overrideId.isEmpty();

					auto bg = st->hovered
						? Maw::Glass::BlendColors(st::windowBgOver->c, accent, 0.14)
						: (hasCustom
							? Maw::Glass::BlendColors(st::windowBgOver->c, accent, 0.06)
							: QColor(0, 0, 0, 0));
					if (bg.alpha() > 0) {
						p.setPen(Qt::NoPen);
						p.setBrush(bg);
						p.drawRoundedRect(r, 12., 12.);
					}

					const auto avSz = 36;
					peer->paintUserpic(p, st->userpic, 10, (row->height() - avSz) / 2, avSz);

					QString subText = u"Общие обои"_q;
					QImage miniThumb;
					if (overrideId == kOverrideNoneId) {
						subText = u"Стандартная тема (без обоев)"_q;
					} else if (!overrideId.isEmpty()) {
						if (const auto *item = WallpaperEngine::Instance().findById(overrideId)) {
							subText = item->title;
							miniThumb = WallpaperEngine::Instance().thumbnailFor(overrideId);
						}
					}

					const auto rightReserve = miniThumb.isNull() ? 14 : 62;
					const auto textX = 10 + avSz + 12;
					const auto textW = std::max(40, row->width() - textX - rightReserve);

					p.setPen(st::windowFg->c);
					p.setFont(st::semiboldFont);
					p.drawText(
						QRect(textX, 7, textW, 20),
						Qt::AlignVCenter | Qt::AlignLeft,
						QFontMetrics(st::semiboldFont).elidedText(name, Qt::ElideRight, textW));

					p.setPen(hasCustom ? accent : st::windowSubTextFg->c);
					QFont sf = st::normalFont;
					sf.setPixelSize(12);
					p.setFont(sf);
					p.drawText(
						QRect(textX, 27, textW, 18),
						Qt::AlignVCenter | Qt::AlignLeft,
						QFontMetrics(sf).elidedText(subText, Qt::ElideRight, textW));

					if (!miniThumb.isNull()) {
						const auto tr = QRectF(row->width() - 52., 10., 42., 32.);
						QPainterPath tp;
						tp.addRoundedRect(tr, 7., 7.);
						p.save();
						p.setClipPath(tp);
						DrawCoverImage(p, tr, miniThumb);
						p.restore();
					}
					(void)dark;
				}, row->lifetime());

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						st->hovered = true;
						row->update();
					} else if (e->type() == QEvent::Leave) {
						st->hovered = false;
						row->update();
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && row->rect().contains(me->pos())) {
							box->closeBox();
							onChosen(peer);
							return base::EventFilterResult::Cancel;
						}
					}
					return base::EventFilterResult::Continue;
				});

				if (++shown >= 60) {
					break;
				}
			}
			if (shown == 0) {
				Ui::AddDividerText(listWrap, rpl::single(u"Чаты не найдены"_q));
			}
			listWrap->resizeToWidth(box->width());
		};

		rebuild(QString());
		search->changes() | rpl::on_next([=] {
			rebuild(search->getLastText());
		}, search->lifetime());

		box->addButton(rpl::single(u"Закрыть"_q), [=] { box->closeBox(); });
	}));
}

// Reusable Action Pill Strip (+ Файл, + YouTube / URL, Для чатов, Студия)
struct ActionPillSpec {
	QString label;
	bool primary = false;
	Fn<void()> onClick;
};

Ui::RpWidget *AddActionPillRow(
		not_null<Ui::VerticalLayout*> container,
		std::vector<ActionPillSpec> actions,
		style::margins padding = st::boxRowPadding) {
	const auto strip = container->add(
		object_ptr<Ui::RpWidget>(container),
		padding);
	strip->resize(strip->width(), 38);
	strip->setCursor(style::cur_pointer);
	strip->setMouseTracking(true);

	struct State {
		std::vector<ActionPillSpec> items;
		int hovered = -1;
	};
	const auto state = strip->lifetime().make_state<State>();
	state->items = std::move(actions);

	const auto cellRect = [=](int idx) -> QRectF {
		const auto n = std::max(1, int(state->items.size()));
		const auto gap = 6.;
		const auto cellW = (strip->width() - gap * (n - 1)) / n;
		return QRectF(idx * (cellW + gap), 1., cellW, strip->height() - 2.);
	};

	strip->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(strip);
		auto hq = PainterHighQualityEnabler(p);
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);
		const auto n = int(state->items.size());

		for (auto i = 0; i < n; ++i) {
			const auto r = cellRect(i);
			const auto hover = (state->hovered == i);
			const auto prim = state->items[i].primary;
			QColor bg;
			QColor fg;
			if (prim) {
				bg = md3e ? pal.primaryContainer : accent;
				if (!md3e) {
					bg.setAlphaF(hover ? 0.34 : 0.24);
				} else if (hover) {
					bg = Maw::Glass::BlendColors(bg, pal.primary, 0.16);
				}
				fg = md3e ? pal.onPrimaryContainer : accent;
			} else {
				bg = md3e
					? (hover ? pal.surfaceContainerHighest : pal.surfaceContainerHigh)
					: Maw::Glass::BlendColors(st::windowBgOver->c, accent, hover ? 0.16 : 0.04);
				fg = hover ? accent : st::windowFg->c;
			}
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawRoundedRect(r, 12., 12.);

			QFont f = st::semiboldFont;
			f.setPixelSize(12);
			p.setFont(f);
			p.setPen(fg);
			const auto text = QFontMetrics(f).elidedText(
				state->items[i].label,
				Qt::ElideRight,
				std::max(10, int(r.width() - 10)));
			p.drawText(r, Qt::AlignCenter, text);
		}
	}, strip->lifetime());

	base::install_event_filter(strip, [=](not_null<QEvent*> e) {
		const auto n = int(state->items.size());
		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			int hit = -1;
			for (auto i = 0; i < n; ++i) {
				if (cellRect(i).contains(me->position())) {
					hit = i;
					break;
				}
			}
			if (hit != state->hovered) {
				state->hovered = hit;
				strip->update();
			}
		} else if (e->type() == QEvent::Leave) {
			if (state->hovered != -1) {
				state->hovered = -1;
				strip->update();
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				for (auto i = 0; i < n; ++i) {
					if (cellRect(i).contains(me->position())) {
						if (state->items[i].onClick) {
							state->items[i].onClick();
						}
						return base::EventFilterResult::Cancel;
					}
				}
			}
		}
		return base::EventFilterResult::Continue;
	});

	return strip;
}

// Inline Active Download Progress Banner (auto-collapses to height 0 when idle)
Ui::RpWidget *AddDownloadProgressBanner(
		not_null<Ui::VerticalLayout*> container,
		style::margins padding = st::boxRowPadding) {
	const auto banner = container->add(
		object_ptr<Ui::RpWidget>(container),
		padding);
	banner->setMouseTracking(true);

	struct State {
		DownloadStatus status;
		bool hoverCancel = false;
	};
	const auto st = banner->lifetime().make_state<State>();
	st->status = WallpaperEngine::Instance().downloadStatus();

	const auto cancelRect = [=] {
		return QRectF(banner->width() - 78., 15., 70., 26.);
	};

	const auto syncHeight = [=] {
		const auto show = st->status.active || !st->status.error.isEmpty();
		const auto targetH = show ? (st->status.active ? 60 : 44) : 0;
		if (banner->height() != targetH) {
			banner->resize(banner->width(), targetH);
		}
		banner->setVisible(show);
		banner->update();
	};
	syncHeight();

	WallpaperEngine::Instance().downloadChanges(
	) | rpl::on_next([=](DownloadStatus s) {
		st->status = std::move(s);
		syncHeight();
	}, banner->lifetime());

	banner->paintRequest() | rpl::on_next([=](QRect) {
		if (!st->status.active && st->status.error.isEmpty()) {
			return;
		}
		QPainter p(banner);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(banner->rect()).adjusted(0., 3., 0., -3.);
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);

		if (!st->status.active && !st->status.error.isEmpty()) {
			auto errBg = QColor(220, 68, 76, dark ? 44 : 28);
			p.setPen(Qt::NoPen);
			p.setBrush(errBg);
			p.drawRoundedRect(r, 12., 12.);
			p.setPen(dark ? QColor(255, 138, 142) : QColor(185, 36, 46));
			QFont f = st::normalFont;
			f.setPixelSize(12);
			p.setFont(f);
			p.drawText(
				r.adjusted(12, 0, -12, 0),
				Qt::AlignVCenter | Qt::AlignLeft,
				QFontMetrics(f).elidedText(st->status.error, Qt::ElideRight, std::max(40, int(r.width() - 24))));
			return;
		}

		p.setPen(Qt::NoPen);
		p.setBrush(md3e ? pal.surfaceContainerHigh : st::windowBgOver->c);
		p.drawRoundedRect(r, 12., 12.);

		const auto textW = std::max(40., r.width() - 96.);
		QFont tf = st::semiboldFont;
		tf.setPixelSize(12);
		p.setFont(tf);
		p.setPen(st::windowFg->c);
		p.drawText(
			QRectF(12., r.top() + 7., textW, 18.),
			Qt::AlignVCenter | Qt::AlignLeft,
			QFontMetrics(tf).elidedText(st->status.title, Qt::ElideRight, int(textW)));

		QFont sf = st::normalFont;
		sf.setPixelSize(11);
		p.setFont(sf);
		p.setPen(st::windowSubTextFg->c);
		p.drawText(
			QRectF(12., r.top() + 24., textW, 16.),
			Qt::AlignVCenter | Qt::AlignLeft,
			QFontMetrics(sf).elidedText(st->status.statusText, Qt::ElideRight, int(textW)));

		// Progress track
		const auto track = QRectF(12., r.top() + 43., r.width() - 24., 5.);
		p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 45));
		p.drawRoundedRect(track, 2.5, 2.5);
		const auto fillRatio = (st->status.progress >= 0.)
			? std::clamp(st->status.progress, 0.04, 1.0)
			: 0.35;
		p.setBrush(accent);
		p.drawRoundedRect(
			QRectF(track.x(), track.y(), track.width() * fillRatio, track.height()),
			2.5,
			2.5);

		// Cancel button
		const auto cr = cancelRect();
		p.setBrush(st->hoverCancel
			? QColor(220, 68, 76, 55)
			: QColor(st::windowFg->c.red(), st::windowFg->c.green(), st::windowFg->c.blue(), 22));
		p.drawRoundedRect(cr, 8., 8.);
		p.setPen(st->hoverCancel ? QColor(235, 92, 98) : st::windowFg->c);
		p.setFont(sf);
		p.drawText(cr, Qt::AlignCenter, u"Отмена"_q);
	}, banner->lifetime());

	base::install_event_filter(banner, [=](not_null<QEvent*> e) {
		if (!st->status.active) {
			return base::EventFilterResult::Continue;
		}
		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto h = cancelRect().contains(me->position());
			if (h != st->hoverCancel) {
				st->hoverCancel = h;
				banner->setCursor(h ? style::cur_pointer : style::cur_default);
				banner->update();
			}
		} else if (e->type() == QEvent::Leave) {
			st->hoverCancel = false;
			banner->update();
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton && cancelRect().contains(me->position())) {
				WallpaperEngine::Instance().cancelDownload();
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	});

	return banner;
}

void OpenLocalFilePicker(
		Window::SessionController *controller,
		QWidget *parent,
		PeerData *targetPeer = nullptr) {
	const auto file = QFileDialog::getOpenFileName(
		parent,
		targetPeer
			? (u"Выберите обои для «"_q + targetPeer->name() + u"»"_q)
			: u"Выберите фото или видео для обоев"_q,
		QString(),
		u"Фото и видео (*.jpg *.jpeg *.png *.webp *.bmp *.mp4 *.webm *.mov *.mkv *.gif *.avi);;Изображения (*.jpg *.jpeg *.png *.webp *.bmp);;Видео и GIF (*.mp4 *.webm *.mov *.mkv *.gif *.avi);;Все файлы (*.*)"_q);
	if (file.isEmpty()) {
		return;
	}
	const auto id = WallpaperEngine::Instance().addLocalFile(file);
	if (id.isEmpty()) {
		if (controller) {
			controller->showToast(u"Не удалось открыть выбранный файл"_q);
		}
		return;
	}
	if (targetPeer) {
		WallpaperEngine::Instance().setPeerWallpaper(targetPeer->id.value, id);
		if (controller) {
			controller->showToast(u"Обои установлены для «"_q + targetPeer->name() + u"»"_q);
		}
	} else {
		WallpaperEngine::Instance().setGlobalWallpaper(id);
		if (controller) {
			controller->showToast(u"Обои установлены"_q);
		}
	}
}

// ============================================================================
// Reusable Visual Wallpaper Gallery / Quick-Switcher Grid
// ============================================================================

Ui::RpWidget *AddWallpaperGrid(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> container,
		PeerData *targetPeer, // nullptr = global mode
		bool compactMode = false,
		style::margins padding = st::boxRowPadding) {
	const auto grid = container->add(
		object_ptr<Ui::RpWidget>(container),
		padding);
	grid->setCursor(style::cur_pointer);
	grid->setMouseTracking(true);

	struct Tile {
		enum class Type {
			GlobalDefault,
			PeerInherit,
			PeerForceTheme,
			Wallpaper,
			QuickAddFile,
			QuickAddYouTube,
		};
		Type type = Type::Wallpaper;
		QString id;
		QString title;
		MediaKind kind = MediaKind::Image;
	};

	struct GridState {
		std::vector<Tile> tiles;
		int hoveredIdx = -1;
		bool hoveredDelete = false;
		base::unique_qptr<Ui::PopupMenu> menu;
	};
	const auto st = grid->lifetime().make_state<GridState>();

	const auto tileH = compactMode ? 76 : 84;
	const auto gap = 8;

	const auto colsFor = [=](int width) {
		if (width < 260) return 2;
		return 3;
	};

	const auto rebuildTiles = [=] {
		st->tiles.clear();
		if (targetPeer) {
			st->tiles.push_back({ Tile::Type::PeerInherit, QString(), u"Как в общих"_q, MediaKind::Image });
			st->tiles.push_back({ Tile::Type::PeerForceTheme, kOverrideNoneId, u"Без обоев"_q, MediaKind::Image });
		} else {
			st->tiles.push_back({ Tile::Type::GlobalDefault, QString(), u"Стандарт"_q, MediaKind::Image });
		}
		const auto &lib = WallpaperEngine::Instance().items();
		for (const auto &item : lib) {
			st->tiles.push_back({ Tile::Type::Wallpaper, item.id, item.title, item.kind });
		}
		if (lib.empty()) {
			st->tiles.push_back({ Tile::Type::QuickAddFile, QString(), u"+ Фото / Видео"_q, MediaKind::Image });
			st->tiles.push_back({ Tile::Type::QuickAddYouTube, QString(), u"+ YouTube"_q, MediaKind::YouTube });
		}
		const auto w = std::max(280, grid->width());
		const auto cols = colsFor(w);
		const auto rows = std::max(1, (int(st->tiles.size()) + cols - 1) / cols);
		const auto h = rows * tileH + std::max(0, rows - 1) * gap + 4;
		if (grid->height() != h) {
			grid->resize(grid->width(), h);
		}
		grid->update();
	};

	const auto tileRectAt = [=](int idx, int width) -> QRectF {
		const auto cols = colsFor(width);
		const auto col = idx % cols;
		const auto row = idx / cols;
		const auto cellW = qreal(std::max(1, width - (cols - 1) * gap)) / cols;
		return QRectF(
			col * (cellW + gap),
			2. + row * (tileH + gap),
			cellW,
			tileH);
	};

	const auto deleteBtnRect = [](const QRectF &tileRect) -> QRectF {
		return QRectF(tileRect.right() - 23., tileRect.top() + 5., 18., 18.);
	};

	const auto isSelected = [=](const Tile &tile) -> bool {
		auto &eng = WallpaperEngine::Instance();
		if (targetPeer) {
			const auto ov = eng.peerOverride(targetPeer->id.value);
			if (tile.type == Tile::Type::PeerInherit) {
				return ov.isEmpty();
			}
			if (tile.type == Tile::Type::PeerForceTheme) {
				return ov == kOverrideNoneId;
			}
			return tile.type == Tile::Type::Wallpaper && ov == tile.id;
		} else {
			if (tile.type == Tile::Type::GlobalDefault) {
				return !Enabled() || eng.activeGlobalId().isEmpty();
			}
			return tile.type == Tile::Type::Wallpaper
				&& Enabled()
				&& eng.activeGlobalId() == tile.id;
		}
	};

	rebuildTiles();

	grid->widthValue() | rpl::on_next([=](int width) {
		if (width > 0) {
			const auto cols = colsFor(width);
			const auto rows = std::max(1, (int(st->tiles.size()) + cols - 1) / cols);
			const auto h = rows * tileH + std::max(0, rows - 1) * gap + 4;
			if (grid->height() != h) {
				grid->resize(width, h);
			}
		}
	}, grid->lifetime());

	WallpaperEngine::Instance().libraryChanges(
	) | rpl::on_next([=] {
		rebuildTiles();
	}, grid->lifetime());

	grid->paintRequest() | rpl::on_next([=](QRect) {
		QPainter p(grid);
		auto hq = PainterHighQualityEnabler(p);
		const auto accent = Maw::Glass::AccentColor();
		const auto dark = Window::Theme::IsNightMode();
		const auto md3e = Maw::Glass::Md3ExpressiveMode();
		const auto pal = style::ComputeMd3Palette(accent, dark);
		const auto w = grid->width();

		for (auto i = 0; i < int(st->tiles.size()); ++i) {
			const auto &tile = st->tiles[i];
			const auto r = tileRectAt(i, w);
			const auto selected = isSelected(tile);
			const auto hovered = (st->hoveredIdx == i);

			QPainterPath clip;
			clip.addRoundedRect(r, 12., 12.);
			p.save();
			p.setClipPath(clip);

			if (tile.type == Tile::Type::Wallpaper) {
				const auto thumb = WallpaperEngine::Instance().thumbnailFor(tile.id);
				if (!thumb.isNull()) {
					DrawCoverImage(p, r, thumb);
				} else {
					QLinearGradient g(r.topLeft(), r.bottomRight());
					g.setColorAt(0., Maw::Glass::BlendColors(QColor(34, 32, 46), accent, 0.25));
					g.setColorAt(1., Maw::Glass::BlendColors(QColor(22, 20, 30), accent, 0.45));
					p.fillRect(r, g);
				}

				// Top-left media badge
				const auto badgeText = KindBadgeText(tile.kind);
				QFont bf = st::semiboldFont;
				bf.setPixelSize(9);
				const auto bw = QFontMetrics(bf).horizontalAdvance(badgeText) + 10;
				const auto br = QRectF(r.left() + 6., r.top() + 6., bw, 16.);
				QColor badgeBg = (tile.kind == MediaKind::YouTube)
					? QColor(215, 38, 46, 220)
					: (tile.kind == MediaKind::Image)
					? QColor(18, 18, 24, 175)
					: QColor(accent.red(), accent.green(), accent.blue(), 215);
				p.setPen(Qt::NoPen);
				p.setBrush(badgeBg);
				p.drawRoundedRect(br, 6., 6.);
				p.setFont(bf);
				p.setPen(Qt::white);
				p.drawText(br, Qt::AlignCenter, badgeText);

				// Bottom readable scrim + title
				QLinearGradient sc(r.left(), r.bottom() - 30., r.left(), r.bottom());
				sc.setColorAt(0., QColor(0, 0, 0, 0));
				sc.setColorAt(1., QColor(0, 0, 0, 205));
				p.fillRect(QRectF(r.left(), r.bottom() - 30., r.width(), 30.), sc);

				QFont tf = st::semiboldFont;
				tf.setPixelSize(11);
				p.setFont(tf);
				p.setPen(QColor(255, 255, 255, 242));
				p.drawText(
					QRectF(r.left() + 7., r.bottom() - 21., r.width() - 14., 16.),
					Qt::AlignLeft | Qt::AlignVCenter,
					QFontMetrics(tf).elidedText(tile.title, Qt::ElideRight, std::max(10, int(r.width() - 14.))));

				// Top-right status: hover delete 'x', or selected checkmark
				if (hovered) {
					const auto dr = deleteBtnRect(r);
					p.setPen(Qt::NoPen);
					p.setBrush(st->hoveredDelete
						? QColor(225, 60, 68, 235)
						: QColor(0, 0, 0, 165));
					p.drawEllipse(dr);
					p.setPen(QPen(Qt::white, 1.6, Qt::SolidLine, Qt::RoundCap));
					const auto cx = dr.center().x();
					const auto cy = dr.center().y();
					p.drawLine(QPointF(cx - 3.2, cy - 3.2), QPointF(cx + 3.2, cy + 3.2));
					p.drawLine(QPointF(cx + 3.2, cy - 3.2), QPointF(cx - 3.2, cy + 3.2));
				} else if (selected) {
					const auto cr = deleteBtnRect(r);
					p.setPen(Qt::NoPen);
					p.setBrush(accent);
					p.drawEllipse(cr);
					p.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
					const auto cx = cr.center().x();
					const auto cy = cr.center().y();
					p.drawLine(QPointF(cx - 3.5, cy + 0.2), QPointF(cx - 0.8, cy + 3.0));
					p.drawLine(QPointF(cx - 0.8, cy + 3.0), QPointF(cx + 4.0, cy - 2.6));
				}
			} else {
				// System / Quick-add tile
				const auto isQuick = (tile.type == Tile::Type::QuickAddFile
					|| tile.type == Tile::Type::QuickAddYouTube);
				auto bg = md3e
					? (hovered ? pal.surfaceContainerHighest : pal.surfaceContainerHigh)
					: Maw::Glass::BlendColors(st::windowBgOver->c, accent, hovered ? 0.16 : 0.05);
				p.fillRect(r, bg);

				if (tile.type == Tile::Type::GlobalDefault || tile.type == Tile::Type::PeerInherit) {
					auto c1 = pal.primaryContainer;
					c1.setAlpha(dark ? 110 : 140);
					p.setPen(Qt::NoPen);
					p.setBrush(c1);
					p.drawEllipse(QPointF(r.center().x(), r.center().y() - 9.), 16., 16.);
					p.setBrush(accent);
					p.drawEllipse(QPointF(r.center().x(), r.center().y() - 9.), 7., 7.);
				} else if (tile.type == Tile::Type::PeerForceTheme) {
					p.setPen(QPen(st::windowSubTextFg->c, 1.8));
					p.setBrush(Qt::NoBrush);
					const auto c = QPointF(r.center().x(), r.center().y() - 9.);
					p.drawEllipse(c, 10., 10.);
					p.drawLine(QPointF(c.x() - 7., c.y() + 7.), QPointF(c.x() + 7., c.y() - 7.));
				} else if (tile.type == Tile::Type::QuickAddYouTube) {
					const auto pr = QRectF(r.center().x() - 16., r.center().y() - 19., 32., 22.);
					p.setPen(Qt::NoPen);
					p.setBrush(QColor(220, 42, 48, 220));
					p.drawRoundedRect(pr, 6., 6.);
					QPainterPath tri;
					tri.moveTo(pr.center().x() - 3.5, pr.center().y() - 4.5);
					tri.lineTo(pr.center().x() - 3.5, pr.center().y() + 4.5);
					tri.lineTo(pr.center().x() + 5.0, pr.center().y());
					tri.closeSubpath();
					p.setBrush(Qt::white);
					p.drawPath(tri);
				} else if (isQuick) {
					const auto c = QPointF(r.center().x(), r.center().y() - 9.);
					p.setPen(Qt::NoPen);
					p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 45));
					p.drawEllipse(c, 14., 14.);
					p.setPen(QPen(accent, 2.0, Qt::SolidLine, Qt::RoundCap));
					p.drawLine(QPointF(c.x() - 5.5, c.y()), QPointF(c.x() + 5.5, c.y()));
					p.drawLine(QPointF(c.x(), c.y() - 5.5), QPointF(c.x(), c.y() + 5.5));
				}

				QFont tf = st::semiboldFont;
				tf.setPixelSize(11);
				p.setFont(tf);
				p.setPen(selected ? accent : st::windowFg->c);
				p.drawText(
					QRectF(r.left() + 6., r.bottom() - 24., r.width() - 12., 18.),
					Qt::AlignCenter,
					QFontMetrics(tf).elidedText(tile.title, Qt::ElideRight, std::max(10, int(r.width() - 12.))));

				if (selected) {
					const auto cr = deleteBtnRect(r);
					p.setPen(Qt::NoPen);
					p.setBrush(accent);
					p.drawEllipse(cr);
					p.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
					const auto cx = cr.center().x();
					const auto cy = cr.center().y();
					p.drawLine(QPointF(cx - 3.5, cy + 0.2), QPointF(cx - 0.8, cy + 3.0));
					p.drawLine(QPointF(cx - 0.8, cy + 3.0), QPointF(cx + 4.0, cy - 2.6));
				}
			}

			p.restore();

			// Crisp selection ring (or subtle hover highlight in non-MD3E mode)
			if (selected) {
				p.setPen(QPen(accent, 2.3));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(r.adjusted(1.2, 1.2, -1.2, -1.2), 11.5, 11.5);
			} else if (hovered && !md3e) {
				p.setPen(QPen(QColor(accent.red(), accent.green(), accent.blue(), 130), 1.2));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(r.adjusted(0.6, 0.6, -0.6, -0.6), 12., 12.);
			}
		}
	}, grid->lifetime());

	base::install_event_filter(grid, [=](not_null<QEvent*> e) {
		const auto hitIndex = [&](QPointF pos) -> int {
			const auto w = grid->width();
			for (auto i = 0; i < int(st->tiles.size()); ++i) {
				if (tileRectAt(i, w).contains(pos)) {
					return i;
				}
			}
			return -1;
		};

		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto idx = hitIndex(me->position());
			auto delHit = false;
			if (idx >= 0 && st->tiles[idx].type == Tile::Type::Wallpaper) {
				delHit = deleteBtnRect(tileRectAt(idx, grid->width())).contains(me->position());
			}
			if (idx != st->hoveredIdx || delHit != st->hoveredDelete) {
				st->hoveredIdx = idx;
				st->hoveredDelete = delHit;
				grid->update();
			}
		} else if (e->type() == QEvent::Leave) {
			if (st->hoveredIdx != -1 || st->hoveredDelete) {
				st->hoveredIdx = -1;
				st->hoveredDelete = false;
				grid->update();
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto idx = hitIndex(me->position());
			if (idx < 0) {
				return base::EventFilterResult::Continue;
			}
			const auto tile = st->tiles[idx];
			if (me->button() == Qt::LeftButton) {
				if (tile.type == Tile::Type::Wallpaper
					&& deleteBtnRect(tileRectAt(idx, grid->width())).contains(me->position())) {
					WallpaperEngine::Instance().removeItem(tile.id);
					return base::EventFilterResult::Cancel;
				}
				switch (tile.type) {
				case Tile::Type::GlobalDefault:
					WallpaperEngine::Instance().setGlobalWallpaper(QString());
					break;
				case Tile::Type::PeerInherit:
					if (targetPeer) {
						WallpaperEngine::Instance().setPeerWallpaper(targetPeer->id.value, QString());
					}
					break;
				case Tile::Type::PeerForceTheme:
					if (targetPeer) {
						WallpaperEngine::Instance().setPeerWallpaper(targetPeer->id.value, kOverrideNoneId);
					}
					break;
				case Tile::Type::Wallpaper:
					if (targetPeer) {
						WallpaperEngine::Instance().setPeerWallpaper(targetPeer->id.value, tile.id);
					} else {
						WallpaperEngine::Instance().setGlobalWallpaper(tile.id);
					}
					break;
				case Tile::Type::QuickAddFile:
					OpenLocalFilePicker(controller, grid, targetPeer);
					break;
				case Tile::Type::QuickAddYouTube:
					if (controller) {
						ShowAddUrlBox(controller, targetPeer);
					}
					break;
				}
				return base::EventFilterResult::Cancel;
			} else if (me->button() == Qt::RightButton
				&& tile.type == Tile::Type::Wallpaper) {
				st->menu = base::make_unique_q<Ui::PopupMenu>(grid, st::popupMenuWithIcons);
				st->menu->addAction(u"Установить для всех чатов"_q, [=] {
					WallpaperEngine::Instance().setGlobalWallpaper(tile.id);
				}, &st::menuIconSelect);
				if (controller) {
					st->menu->addAction(u"Назначить для чата..."_q, [=] {
						ShowPickChatBox(
							controller,
							u"Назначить «"_q + tile.title + u"» чату"_q,
							[=](not_null<PeerData*> peer) {
								WallpaperEngine::Instance().setPeerWallpaper(peer->id.value, tile.id);
								controller->showToast(
									u"Обои установлены для «"_q + peer->name() + u"»"_q);
							});
					}, &st::menuIconChats);
					st->menu->addAction(u"Переименовать..."_q, [=] {
						ShowRenameWallpaperBox(controller, tile.id, tile.title);
					}, &st::menuIconEdit);
				}
				st->menu->addSeparator();
				st->menu->addAction(u"Удалить из коллекции"_q, [=] {
					WallpaperEngine::Instance().removeItem(tile.id);
				}, &st::menuIconDelete);
				st->menu->popup(me->globalPosition().toPoint());
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	});

	return grid;
}

// Per-chat assignments list widget (used in PerChatManagerBox and Studio Tab 2)
void PopulatePerChatList(
		not_null<Window::SessionController*> controller,
		not_null<Ui::VerticalLayout*> listWrap,
		Fn<int()> widthFn) {
	while (listWrap->count() > 0) {
		delete listWrap->widgetAt(0);
	}
	const auto &map = WallpaperEngine::Instance().chatMap();
	if (map.empty()) {
		Ui::AddDividerText(
			listWrap,
			rpl::single(
				u"Пока нет отдельных обоев для чатов. Нажмите «Назначить чату» выше или выберите «Обои этого чата» в меню любого чата."_q));
		listWrap->resizeToWidth(widthFn());
		return;
	}

	auto &owner = controller->session().data();
	for (const auto &[peerIdRaw, wpId] : map) {
		const auto peer = owner.peerLoaded(PeerId(peerIdRaw));
		const auto chatName = peer
			? peer->name()
			: (u"Чат #"_q + QString::number(peerIdRaw));
		QString wpTitle = u"Стандартная тема (без обоев)"_q;
		QImage thumb;
		if (wpId != kOverrideNoneId) {
			if (const auto *item = WallpaperEngine::Instance().findById(wpId)) {
				wpTitle = item->title;
				thumb = WallpaperEngine::Instance().thumbnailFor(wpId);
			}
		}

		const auto row = listWrap->add(
			object_ptr<Ui::RpWidget>(listWrap),
			QMargins(12, 4, 12, 4));
		row->resize(std::max(280, widthFn() - 24), 56);
		row->setCursor(style::cur_pointer);
		row->setMouseTracking(true);

		struct RowState {
			Ui::PeerUserpicView userpic;
			bool hovered = false;
			bool hoverClear = false;
		};
		const auto st = row->lifetime().make_state<RowState>();
		const auto clearBtnRect = [=] {
			return QRectF(row->width() - 34., (row->height() - 26.) * 0.5, 26., 26.);
		};

		row->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(row);
			auto hq = PainterHighQualityEnabler(p);
			const auto r = QRectF(row->rect());
			const auto accent = Maw::Glass::AccentColor();
			const auto dark = Window::Theme::IsNightMode();
			const auto md3e = Maw::Glass::Md3ExpressiveMode();
			const auto pal = style::ComputeMd3Palette(accent, dark);

			p.setPen(Qt::NoPen);
			p.setBrush(md3e
				? (st->hovered ? pal.surfaceContainerHighest : pal.surfaceContainerHigh)
				: Maw::Glass::BlendColors(st::windowBgOver->c, accent, st->hovered ? 0.14 : 0.03));
			p.drawRoundedRect(r, 12., 12.);

			const auto avSz = 38;
			if (peer) {
				peer->paintUserpic(p, st->userpic, 10, (row->height() - avSz) / 2, avSz);
			} else {
				p.setBrush(accent);
				p.drawEllipse(QRectF(10, (row->height() - avSz) / 2., avSz, avSz));
			}

			const auto thumbW = thumb.isNull() ? 0 : 48;
			const auto textX = 10 + avSz + 12;
			const auto textW = std::max(40, row->width() - textX - 44 - (thumbW ? thumbW + 10 : 0));

			p.setPen(st::windowFg->c);
			p.setFont(st::semiboldFont);
			p.drawText(
				QRect(textX, 8, textW, 20),
				Qt::AlignVCenter | Qt::AlignLeft,
				QFontMetrics(st::semiboldFont).elidedText(chatName, Qt::ElideRight, textW));

			p.setPen(accent);
			QFont sf = st::normalFont;
			sf.setPixelSize(12);
			p.setFont(sf);
			p.drawText(
				QRect(textX, 29, textW, 18),
				Qt::AlignVCenter | Qt::AlignLeft,
				QFontMetrics(sf).elidedText(wpTitle, Qt::ElideRight, textW));

			if (!thumb.isNull()) {
				const auto tr = QRectF(row->width() - 42. - thumbW, 11., thumbW, 34.);
				QPainterPath tp;
				tp.addRoundedRect(tr, 8., 8.);
				p.save();
				p.setClipPath(tp);
				DrawCoverImage(p, tr, thumb);
				p.restore();
			}

			const auto cr = clearBtnRect();
			p.setPen(Qt::NoPen);
			p.setBrush(st->hoverClear
				? QColor(225, 65, 72, 65)
				: QColor(st::windowFg->c.red(), st::windowFg->c.green(), st::windowFg->c.blue(), 18));
			p.drawEllipse(cr);
			p.setPen(QPen(st->hoverClear ? QColor(235, 88, 95) : st::windowSubTextFg->c, 1.7, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(QPointF(cr.center().x() - 4., cr.center().y() - 4.), QPointF(cr.center().x() + 4., cr.center().y() + 4.));
			p.drawLine(QPointF(cr.center().x() + 4., cr.center().y() - 4.), QPointF(cr.center().x() - 4., cr.center().y() + 4.));
		}, row->lifetime());

		base::install_event_filter(row, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto hc = clearBtnRect().contains(me->position());
				if (!st->hovered || hc != st->hoverClear) {
					st->hovered = true;
					st->hoverClear = hc;
					row->update();
				}
			} else if (e->type() == QEvent::Leave) {
				st->hovered = false;
				st->hoverClear = false;
				row->update();
			} else if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					if (clearBtnRect().contains(me->position())) {
						WallpaperEngine::Instance().setPeerWallpaper(peerIdRaw, QString());
						return base::EventFilterResult::Cancel;
					}
					if (peer) {
						ShowChatWallpaperBox(controller, peer);
						return base::EventFilterResult::Cancel;
					}
				}
			}
			return base::EventFilterResult::Continue;
		});
	}

	listWrap->resizeToWidth(widthFn());
}

} // namespace

// ============================================================================
// Public API
// ============================================================================

ScopedPeer::ScopedPeer(uint64 peerId, const QWidget *anchor)
: _prevPeer(tScopedPeerId)
, _prevAnchor(tScopedAnchor) {
	tScopedPeerId = peerId;
	tScopedAnchor = anchor;
}

ScopedPeer::~ScopedPeer() {
	tScopedPeerId = _prevPeer;
	tScopedAnchor = _prevAnchor;
}

bool Enabled() {
	return Extera::Bool(u"maw_video_bg_enabled"_q);
}

bool Active() {
	return WallpaperEngine::Instance().activeForContext(tScopedPeerId);
}

bool ActiveForPeer(uint64 peerId) {
	return WallpaperEngine::Instance().activeForContext(peerId);
}

QString VideoPath() {
	return Extera::String(u"maw_video_bg_path"_q);
}

int DimPercent() {
	return std::clamp(Extera::Int(u"maw_video_bg_dim"_q), 0, 85);
}

int BlurStrength() {
	return std::clamp(Extera::Int(u"maw_video_bg_blur"_q), 0, 24);
}

int SpeedPercent() {
	return std::clamp(Extera::Int(u"maw_video_bg_speed"_q), 25, 200);
}

int TargetFps() {
	return std::clamp(Extera::Int(u"maw_video_bg_fps"_q), 15, 120);
}

int FitMode() {
	return std::clamp(Extera::Int(u"maw_video_bg_fit"_q), 0, 2);
}

int ZoomPercent() {
	return std::clamp(Extera::Int(u"maw_video_bg_zoom"_q), 100, 160);
}

int TintPercent() {
	return std::clamp(Extera::Int(u"maw_video_bg_tint"_q), 0, 60);
}

int SaturationPercent() {
	return std::clamp(Extera::Int(u"maw_video_bg_saturation"_q), 0, 150);
}

bool FlipHorizontal() {
	return Extera::Bool(u"maw_video_bg_flip"_q);
}

bool PauseWhenInactive() {
	return Extera::Bool(u"maw_video_bg_pause_inactive"_q);
}

void SetActivePeer(uint64 peerId) {
	WallpaperEngine::Instance().setActivePeer(peerId);
}

bool HasPeerWallpaper(uint64 peerId) {
	return WallpaperEngine::Instance().hasPeerWallpaper(peerId);
}

int PerChatWallpaperCount() {
	return WallpaperEngine::Instance().perChatCount();
}

QString ActiveSummary() {
	return WallpaperEngine::Instance().activeSummary();
}

rpl::producer<> LibraryChanges() {
	return WallpaperEngine::Instance().libraryChanges();
}

void Reload() {
	WallpaperEngine::Instance().reload();
}

void ClearCaches() {
	WallpaperEngine::Instance().clearCaches();
}

void TrimMemory(bool aggressive) {
	WallpaperEngine::Instance().trimMemory(aggressive);
}

int ActiveVideoSlotCount() {
	return WallpaperEngine::Instance().activeVideoSlotCount();
}

bool Paint(
		QPainter &p,
		const QWidget *widget,
		const QRect &rect,
		bool forceBlur) {
	return WallpaperEngine::Instance().paint(p, widget, rect, forceBlur, false);
}

// ============================================================================
// Inline Appearance Section (Settings -> Оформление)
// ============================================================================

void BuildAppearanceSection(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> content) {
	Ui::AddSubsectionTitle(
		content,
		rpl::single(rpl::empty)
		| rpl::then(LibraryChanges())
		| rpl::map([] {
			const auto summary = ActiveSummary();
			return u"Обои чатов · "_q + summary;
		}));

	AddActionPillRow(
		content,
		{
			{
				u"+ Фото / Видео"_q,
				true,
				[=] { OpenLocalFilePicker(controller, content, nullptr); },
			},
			{
				u"+ YouTube / Ссылка"_q,
				false,
				[=] {
					if (controller) {
						ShowAddUrlBox(controller, nullptr);
					}
				},
			},
		},
		QMargins(14, 4, 14, 4));

	AddActionPillRow(
		content,
		{
			{
				u"Обои для чатов"_q,
				false,
				[=] {
					if (controller) {
						ShowPerChatManagerBox(controller);
					}
				},
			},
			{
				u"Студия и эффекты"_q,
				false,
				[=] {
					if (controller) {
						ShowSettingsBox(controller);
					}
				},
			},
		},
		QMargins(14, 2, 14, 6));

	AddDownloadProgressBanner(content, QMargins(14, 0, 14, 0));
	AddWallpaperGrid(controller, content, nullptr, true, QMargins(14, 2, 14, 10));

	if (controller) {
		const auto perChatBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			rpl::single(rpl::empty)
			| rpl::then(LibraryChanges())
			| rpl::map([] {
				const auto n = PerChatWallpaperCount();
				return n > 0
					? (u"Отдельные обои для чатов ("_q + QString::number(n) + u")"_q)
					: u"Назначить разные обои для чатов..."_q;
			}),
			st::settingsButtonNoIcon));
		perChatBtn->setClickedCallback([=] {
			ShowPerChatManagerBox(controller);
		});
	}
}

// ============================================================================
// Add by YouTube / Direct URL Modal
// ============================================================================

void ShowAddUrlBox(
		not_null<Window::SessionController*> controller,
		PeerData *targetPeer) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(
			targetPeer
				? (u"Обои с YouTube для «"_q + targetPeer->name() + u"»"_q)
				: u"Обои по ссылке / YouTube"_q));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		Ui::AddSubsectionTitle(
			content,
			rpl::single(u"Ссылка на YouTube, Shorts, видео или фото"_q));

		const auto urlField = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				rpl::single(u"https://youtube.com/watch?v=... или прямая ссылка"_q)),
			st::boxRowPadding);

		box->setFocusCallback([=] {
			urlField->setFocusFast();
		});

		// Quick paste from clipboard if clipboard looks like a URL
		AddActionPillRow(
			content,
			{
				{
					u"Вставить из буфера"_q,
					false,
					[=] {
						if (const auto cb = QApplication::clipboard()) {
							const auto text = cb->text().trimmed();
							if (!text.isEmpty()) {
								urlField->setText(text);
							}
						}
					},
				},
				{
					u"Очистить"_q,
					false,
					[=] { urlField->setText(QString()); },
				},
			},
			QMargins(st::boxRowPadding.left(), 6, st::boxRowPadding.right(), 4));

		const auto titleField = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				rpl::single(u"Название (необязательно — определится само)"_q)),
			st::boxRowPadding);

		struct UrlOpts {
			int qualityIdx = 0; // 0 = 720p, 1 = 1080p
			int durationIdx = 1; // 0 = 20s, 1 = 40s, 2 = 60s, 3 = full
		};
		const auto opts = content->lifetime().make_state<UrlOpts>();

		const auto addOptionStrip = [&](
				const QString &caption,
				std::vector<QString> labels,
				Fn<int()> getter,
				Fn<void(int)> setter) {
			Ui::AddSubsectionTitle(content, rpl::single(caption));
			const auto strip = content->add(
				object_ptr<Ui::RpWidget>(content),
				st::boxRowPadding);
			strip->resize(strip->width(), 38);
			strip->setCursor(style::cur_pointer);
			const auto count = int(labels.size());

			strip->paintRequest() | rpl::on_next([=](QRect) {
				QPainter p(strip);
				auto hq = PainterHighQualityEnabler(p);
				const auto cur = getter();
				const auto accent = Maw::Glass::AccentColor();
				const auto dark = Window::Theme::IsNightMode();
				const auto md3e = Maw::Glass::Md3ExpressiveMode();
				const auto pal = style::ComputeMd3Palette(accent, dark);
				const auto gap = 6.;
				const auto cellW = (strip->width() - gap * (count - 1)) / std::max(1, count);
				for (auto i = 0; i < count; ++i) {
					const auto r = QRectF(i * (cellW + gap), 1., cellW, strip->height() - 2.);
					const auto active = (i == cur);
					QColor bg = active
						? (md3e ? pal.primaryContainer : QColor(accent.red(), accent.green(), accent.blue(), 56))
						: (md3e ? pal.surfaceContainerHigh : st::windowBgOver->c);
					p.setPen((active && !md3e) ? QPen(accent, 1.4) : Qt::NoPen);
					p.setBrush(bg);
					p.drawRoundedRect(r, 11., 11.);
					p.setPen(active ? (md3e ? pal.onPrimaryContainer : accent) : st::windowFg->c);
					QFont f = st::semiboldFont;
					f.setPixelSize(12);
					p.setFont(f);
					p.drawText(r, Qt::AlignCenter, labels[i]);
				}
			}, strip->lifetime());

			base::install_event_filter(strip, [=](not_null<QEvent*> e) {
				if (e->type() == QEvent::MouseButtonRelease) {
					const auto me = static_cast<QMouseEvent*>(e.get());
					const auto idx = std::clamp(
						int(me->pos().x() * count / std::max(1, strip->width())),
						0,
						count - 1);
					setter(idx);
					strip->update();
					return base::EventFilterResult::Cancel;
				}
				return base::EventFilterResult::Continue;
			});
		};

		addOptionStrip(
			u"Качество видео"_q,
			{ u"720p (быстро)"_q, u"1080p Full HD"_q },
			[=] { return opts->qualityIdx; },
			[=](int v) { opts->qualityIdx = v; });

		addOptionStrip(
			u"Длительность зацикленного фрагмента"_q,
			{ u"20 сек"_q, u"40 сек"_q, u"60 сек"_q, u"Полностью"_q },
			[=] { return opts->durationIdx; },
			[=](int v) { opts->durationIdx = v; });

		Ui::AddSubsectionTitle(content, rpl::single(u"Старт фрагмента (мм:сс, необязательно)"_q));
		const auto startField = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				rpl::single(u"0:00 (или возьмётся из ?t= в ссылке)"_q)),
			st::boxRowPadding);

		AddDownloadProgressBanner(content, QMargins(st::boxRowPadding.left(), 8, st::boxRowPadding.right(), 4));

		Ui::AddDividerText(
			content,
			rpl::single(
				u"Поддерживаются YouTube, Shorts, youtu.be и прямые ссылки на MP4 / WebM / GIF / JPG / PNG. Компонент yt-dlp загружается автоматически при первом запуске."_q));

		const auto peerId = targetPeer ? targetPeer->id.value : 0;
		const auto peerName = targetPeer ? targetPeer->name() : QString();

		const auto startDownload = [=] {
			const auto url = urlField->getLastText().trimmed();
			if (url.isEmpty()) {
				urlField->showError();
				return;
			}
			const auto maxH = (opts->qualityIdx == 1) ? 1080 : 720;
			static constexpr std::array<int, 4> kDurs = { 20, 40, 60, 0 };
			const auto dur = kDurs[std::clamp(opts->durationIdx, 0, 3)];
			const auto startSec = ParseTimestampSeconds(startField->getLastText());
			WallpaperEngine::Instance().startUrlDownload(
				controller,
				url,
				titleField->getLastText().trimmed(),
				maxH,
				startSec,
				dur,
				peerId,
				peerName);
		};

		urlField->submits() | rpl::on_next(startDownload, urlField->lifetime());

		// Auto-close dialog cleanly when download finishes without errors!
		const auto wasActive = std::make_shared<bool>(false);
		WallpaperEngine::Instance().downloadChanges(
		) | rpl::on_next([=](const DownloadStatus &s) {
			if (s.active) {
				*wasActive = true;
			} else if (*wasActive && s.error.isEmpty()) {
				*wasActive = false;
				box->closeBox();
			} else {
				*wasActive = false;
			}
		}, box->lifetime());

		box->addButton(rpl::single(u"Скачать и применить"_q), startDownload);
		box->addButton(rpl::single(u"Свернуть"_q), [=] { box->closeBox(); });
	}));
}

// ============================================================================
// Per-Chat Wallpaper Picker Box (from Chat Menu / Dialogs List / Manager)
// ============================================================================

void ShowChatWallpaperBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Обои: "_q + peer->name()));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();
		const auto peerId = peer->id.value;

		// Live preview of THIS chat's wallpaper!
		const auto preview = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		preview->resize(preview->width(), 132);
		preview->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(preview);
			PaintPreviewCard(
				p,
				preview,
				preview->rect(),
				peerId,
				u"Стандартный фон чата"_q);
		}, preview->lifetime());

		WallpaperEngine::Instance().libraryChanges(
		) | rpl::on_next([=] {
			preview->update();
		}, preview->lifetime());

		AddActionPillRow(
			content,
			{
				{
					u"+ Файл"_q,
					true,
					[=] { OpenLocalFilePicker(controller, box, peer); },
				},
				{
					u"+ YouTube"_q,
					false,
					[=] { ShowAddUrlBox(controller, peer); },
				},
				{
					u"Эффекты"_q,
					false,
					[=] { ShowSettingsBox(controller); },
				},
			},
			QMargins(st::boxRowPadding.left(), 8, st::boxRowPadding.right(), 4));

		AddDownloadProgressBanner(content, QMargins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 0));

		Ui::AddSubsectionTitle(
			content,
			rpl::single(u"Выберите обои для этого чата"_q));

		AddWallpaperGrid(controller, content, peer, false, st::boxRowPadding);

		Ui::AddDividerText(
			content,
			rpl::single(
				u"«Как в общих» использует глобальные обои. «Без обоев» отключает пользовательские обои только в этом чате. Правый клик по карточке открывает дополнительные действия."_q));

		box->addButton(rpl::single(u"Готово"_q), [=] { box->closeBox(); });
	}));
}

// ============================================================================
// Per-Chat Wallpapers Manager Box
// ============================================================================

void ShowPerChatManagerBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Разные обои для чатов"_q));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		AddActionPillRow(
			content,
			{
				{
					u"+ Назначить чату..."_q,
					true,
					[=] {
						ShowPickChatBox(
							controller,
							u"Выберите чат для настройки обоев"_q,
							[=](not_null<PeerData*> peer) {
								ShowChatWallpaperBox(controller, peer);
							});
					},
				},
				{
					u"Сбросить все"_q,
					false,
					[=] {
						WallpaperEngine::Instance().clearAllPeerWallpapers();
						controller->showToast(u"Обои всех чатов сброшены к общим"_q);
					},
				},
			},
			QMargins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 8));

		const auto listWrap = content->add(object_ptr<Ui::VerticalLayout>(content));
		const auto rebuild = [=] {
			PopulatePerChatList(controller, listWrap, [=] { return box->width(); });
		};
		rebuild();

		WallpaperEngine::Instance().libraryChanges(
		) | rpl::on_next([=] {
			rebuild();
		}, listWrap->lifetime());

		box->addButton(rpl::single(u"Готово"_q), [=] { box->closeBox(); });
	}));
}

// ============================================================================
// Full Wallpaper Studio Box (3 Tabs: Мои обои | Для чатов | Эффекты и каталог)
// ============================================================================

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Студия обоев MawGram"_q));
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		// Live Preview at top
		const auto preview = content->add(
			object_ptr<Ui::RpWidget>(content),
			st::boxRowPadding);
		preview->resize(preview->width(), 132);
		preview->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(preview);
			PaintPreviewCard(
				p,
				preview,
				preview->rect(),
				0,
				u"Выберите фото, видео или YouTube"_q);
		}, preview->lifetime());

		WallpaperEngine::Instance().libraryChanges(
		) | rpl::on_next([=] {
			preview->update();
		}, preview->lifetime());

		// 3-Tab Spring Pill Switcher
		const auto tabStrip = content->add(
			object_ptr<Ui::RpWidget>(content),
			QMargins(st::boxRowPadding.left(), 10, st::boxRowPadding.right(), 6));
		tabStrip->resize(tabStrip->width(), 40);
		tabStrip->setCursor(style::cur_pointer);

		struct TabState {
			int currentTab = 0;
			Ui::Animations::Simple slideAnim;
			float64 pos = 0.;
		};
		const auto tabState = tabStrip->lifetime().make_state<TabState>();
		const auto tabContainer = content->add(object_ptr<Ui::VerticalLayout>(content));

		const auto rebuildTab = [=](int tab) {
			while (tabContainer->count() > 0) {
				delete tabContainer->widgetAt(0);
			}

			if (tab == 0) {
				// TAB 0: Мои обои
				AddActionPillRow(
					tabContainer,
					{
						{
							u"+ Фото / Видео"_q,
							true,
							[=] { OpenLocalFilePicker(controller, box, nullptr); },
						},
						{
							u"+ YouTube / URL"_q,
							false,
							[=] { ShowAddUrlBox(controller, nullptr); },
						},
					},
					QMargins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 6));

				AddDownloadProgressBanner(tabContainer, st::boxRowPadding);
				AddWallpaperGrid(controller, tabContainer, nullptr, false, st::boxRowPadding);

				Ui::AddDividerText(
					tabContainer,
					rpl::single(
						u"Нажмите на карточку для мгновенного переключения. Правый клик — назначить конкретному чату, переименовать или удалить."_q));
			} else if (tab == 1) {
				// TAB 1: Для чатов
				AddActionPillRow(
					tabContainer,
					{
						{
							u"+ Назначить чату..."_q,
							true,
							[=] {
								ShowPickChatBox(
									controller,
									u"Выберите чат для настройки обоев"_q,
									[=](not_null<PeerData*> peer) {
										ShowChatWallpaperBox(controller, peer);
									});
							},
						},
						{
							u"Сбросить все"_q,
							false,
							[=] {
								WallpaperEngine::Instance().clearAllPeerWallpapers();
								controller->showToast(u"Обои всех чатов сброшены к общим"_q);
							},
						},
					},
					QMargins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 8));

				const auto listWrap = tabContainer->add(object_ptr<Ui::VerticalLayout>(tabContainer));
				const auto rebuildList = [=] {
					PopulatePerChatList(controller, listWrap, [=] { return box->width(); });
				};
				rebuildList();
				WallpaperEngine::Instance().libraryChanges(
				) | rpl::on_next([=] {
					rebuildList();
				}, listWrap->lifetime());
			} else {
				// TAB 2: Эффекты и встроенный каталог живых обоев
				const auto pauseBtn = tabContainer->add(object_ptr<Ui::SettingsButton>(
					tabContainer,
					rpl::single(u"Пауза видео, когда окно неактивно"_q),
					st::settingsButtonNoIcon));
				pauseBtn->toggleOn(rpl::single(PauseWhenInactive()));
				pauseBtn->toggledChanges() | rpl::on_next([=](bool value) {
					Extera::Config::Instance().setBool(u"maw_video_bg_pause_inactive"_q, value);
				}, pauseBtn->lifetime());

				const auto flipBtn = tabContainer->add(object_ptr<Ui::SettingsButton>(
					tabContainer,
					rpl::single(u"Отразить обои по горизонтали"_q),
					st::settingsButtonNoIcon));
				flipBtn->toggleOn(rpl::single(FlipHorizontal()));
				flipBtn->toggledChanges() | rpl::on_next([=](bool value) {
					Extera::Config::Instance().setBool(u"maw_video_bg_flip"_q, value);
					WallpaperEngine::Instance().invalidateVisuals();
					preview->update();
				}, flipBtn->lifetime());

				Ui::AddSubsectionTitle(tabContainer, rpl::single(u"Режим заполнения"_q));
				const auto fitStrip = tabContainer->add(
					object_ptr<Ui::RpWidget>(tabContainer),
					st::boxRowPadding);
				fitStrip->resize(fitStrip->width(), 38);
				fitStrip->setCursor(style::cur_pointer);

				const auto fitLabels = std::array<QString, 3>{
					u"Заполнить"_q,
					u"Вместить"_q,
					u"Растянуть"_q,
				};
				fitStrip->paintRequest() | rpl::on_next([=](QRect) {
					QPainter p(fitStrip);
					auto hq = PainterHighQualityEnabler(p);
					const auto cur = FitMode();
					const auto accent = Maw::Glass::AccentColor();
					const auto dark = Window::Theme::IsNightMode();
					const auto md3e = Maw::Glass::Md3ExpressiveMode();
					const auto pal = style::ComputeMd3Palette(accent, dark);
					const auto gap = 6.;
					const auto cellW = (fitStrip->width() - gap * 2.) / 3.;
					for (auto i = 0; i < 3; ++i) {
						const auto r = QRectF(i * (cellW + gap), 1., cellW, fitStrip->height() - 2.);
						const auto active = (i == cur);
						QColor bg = active
							? (md3e ? pal.primaryContainer : QColor(accent.red(), accent.green(), accent.blue(), 56))
							: (md3e ? pal.surfaceContainerHigh : st::windowBgOver->c);
						p.setPen((active && !md3e) ? QPen(accent, 1.4) : Qt::NoPen);
						p.setBrush(bg);
						p.drawRoundedRect(r, 11., 11.);
						p.setPen(active ? (md3e ? pal.onPrimaryContainer : accent) : st::windowFg->c);
						p.setFont(st::semiboldFont);
						p.drawText(r, Qt::AlignCenter, fitLabels[i]);
					}
				}, fitStrip->lifetime());

				base::install_event_filter(fitStrip, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						const auto idx = std::clamp(
							int(me->pos().x() * 3 / std::max(1, fitStrip->width())),
							0,
							2);
						Extera::Config::Instance().setInt(u"maw_video_bg_fit"_q, idx);
						fitStrip->update();
						WallpaperEngine::Instance().invalidateVisuals();
						preview->update();
						return base::EventFilterResult::Cancel;
					}
					return base::EventFilterResult::Continue;
				});

				const auto addSlider = [&](
						const QString &title,
						const QString &key,
						int minVal,
						int maxVal,
						const QString &suffix) {
					Ui::AddSubsectionTitle(
						tabContainer,
						Extera::Config::Instance().intChanges(key)
						| rpl::map([=](int v) {
							return title + u": "_q + QString::number(v) + suffix;
						}));
					const auto slider = tabContainer->add(
						object_ptr<Ui::MediaSlider>(tabContainer, st::defaultContinuousSlider),
						st::settingsBigScalePadding);
					slider->resize(slider->width(), st::defaultContinuousSlider.seekSize.height());
					const auto current = std::clamp(Extera::Int(key), minVal, maxVal);
					slider->setValue(
						float64(current - minVal) / std::max(1, maxVal - minVal));
					const auto apply = [=](float64 progress) {
						const auto val = minVal + int(std::round(progress * (maxVal - minVal)));
						Extera::Config::Instance().setInt(key, val);
						WallpaperEngine::Instance().invalidateVisuals();
						preview->update();
					};
					slider->setChangeProgressCallback(apply);
					slider->setChangeFinishedCallback(apply);
				};

				addSlider(u"Затемнение"_q, u"maw_video_bg_dim"_q, 0, 85, u"%"_q);
				addSlider(u"Размытие"_q, u"maw_video_bg_blur"_q, 0, 24, u" px"_q);
				addSlider(u"Тонирование акцентом темы"_q, u"maw_video_bg_tint"_q, 0, 60, u"%"_q);
				addSlider(u"Насыщенность (0% = Ч/Б)"_q, u"maw_video_bg_saturation"_q, 0, 150, u"%"_q);
				addSlider(u"Масштаб (Зум)"_q, u"maw_video_bg_zoom"_q, 100, 160, u"%"_q);
				addSlider(u"Скорость видео"_q, u"maw_video_bg_speed"_q, 25, 200, u"%"_q);
				addSlider(u"Макс. частота кадров (FPS)"_q, u"maw_video_bg_fps"_q, 15, 120, u" fps"_q);

				// Built-in 21 Live Wallpapers Catalog
				Ui::AddSubsectionTitle(
					tabContainer,
					rpl::single(u"Каталог готовых живых обоев (21)"_q));
				const auto catalog = tabContainer->add(
					object_ptr<Ui::RpWidget>(tabContainer),
					st::boxRowPadding);
				const auto catCount = Maw::LiveWallpapers::Count();
				const auto catRows = (catCount + 2) / 3;
				const auto catTileH = 74;
				const auto catGap = 8;
				catalog->resize(catalog->width(), catRows * catTileH + (catRows - 1) * catGap + 4);
				catalog->setCursor(style::cur_pointer);
				catalog->setMouseTracking(true);

				struct CatState {
					int hovered = -1;
					int loadingIdx = 0;
				};
				const auto cs = catalog->lifetime().make_state<CatState>();

				const auto catRectAt = [=](int zeroIdx) -> QRectF {
					const auto col = zeroIdx % 3;
					const auto row = zeroIdx / 3;
					const auto cw = qreal(std::max(1, catalog->width() - 2 * catGap)) / 3.;
					return QRectF(col * (cw + catGap), 2. + row * (catTileH + catGap), cw, catTileH);
				};

				catalog->paintRequest() | rpl::on_next([=](QRect) {
					QPainter p(catalog);
					auto hq = PainterHighQualityEnabler(p);
					const auto accent = Maw::Glass::AccentColor();
					const auto guard = QPointer<Ui::RpWidget>(catalog);
					for (auto i = 0; i < catCount; ++i) {
						const auto idx = i + 1;
						const auto r = catRectAt(i);
						const auto thumb = Maw::LiveWallpapers::Thumbnail(idx, [=] {
							if (guard) guard->update();
						});
						QPainterPath clip;
						clip.addRoundedRect(r, 11., 11.);
						p.save();
						p.setClipPath(clip);
						if (!thumb.isNull()) {
							DrawCoverImage(p, r, thumb);
						} else {
							p.fillRect(r, st::windowBgOver->c);
						}
						QLinearGradient sc(r.left(), r.bottom() - 28., r.left(), r.bottom());
						sc.setColorAt(0., QColor(0, 0, 0, 0));
						sc.setColorAt(1., QColor(0, 0, 0, 200));
						p.fillRect(QRectF(r.left(), r.bottom() - 28., r.width(), 28.), sc);

						QFont tf = st::semiboldFont;
						tf.setPixelSize(10);
						p.setFont(tf);
						p.setPen(Qt::white);
						const auto label = (cs->loadingIdx == idx)
							? u"Загрузка..."_q
							: Maw::LiveWallpapers::Name(idx);
						p.drawText(
							QRectF(r.left() + 6., r.bottom() - 19., r.width() - 12., 15.),
							Qt::AlignLeft | Qt::AlignVCenter,
							QFontMetrics(tf).elidedText(label, Qt::ElideRight, std::max(10, int(r.width() - 12.))));
						p.restore();

						if (cs->hovered == i) {
							p.setPen(QPen(accent, 1.8));
							p.setBrush(Qt::NoBrush);
							p.drawRoundedRect(r.adjusted(0.9, 0.9, -0.9, -0.9), 11., 11.);
						}
					}
				}, catalog->lifetime());

				base::install_event_filter(catalog, [=](not_null<QEvent*> e) {
					const auto hit = [&](QPointF pos) {
						for (auto i = 0; i < catCount; ++i) {
							if (catRectAt(i).contains(pos)) return i;
						}
						return -1;
					};
					if (e->type() == QEvent::MouseMove) {
						const auto idx = hit(static_cast<QMouseEvent*>(e.get())->position());
						if (idx != cs->hovered) {
							cs->hovered = idx;
							catalog->update();
						}
					} else if (e->type() == QEvent::Leave) {
						cs->hovered = -1;
						catalog->update();
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						const auto i = hit(me->position());
						if (me->button() == Qt::LeftButton && i >= 0) {
							const auto idx = i + 1;
							cs->loadingIdx = idx;
							catalog->update();
							const auto guard = QPointer<Ui::RpWidget>(catalog);
							const auto name = Maw::LiveWallpapers::Name(idx);
							Maw::LiveWallpapers::DownloadVideo(idx, [=](QString mp4Path) {
								if (guard) {
									cs->loadingIdx = 0;
									guard->update();
								}
								if (!mp4Path.isEmpty()) {
									const auto id = WallpaperEngine::Instance().addLocalFile(
										mp4Path,
										name,
										MediaKind::Preset,
										false);
									if (!id.isEmpty()) {
										WallpaperEngine::Instance().setGlobalWallpaper(id);
										controller->showToast(u"Обои установлены: "_q + name);
									}
								} else {
									controller->showToast(u"Не удалось скачать обои"_q);
								}
							});
							return base::EventFilterResult::Cancel;
						}
					}
					return base::EventFilterResult::Continue;
				});
			}

			tabContainer->resizeToWidth(box->width());
		};

		tabStrip->paintRequest() | rpl::on_next([=](QRect) {
			QPainter p(tabStrip);
			auto hq = PainterHighQualityEnabler(p);
			const auto animPos = tabState->slideAnim.value(tabState->pos);
			const auto accent = Maw::Glass::AccentColor();
			const auto cellW = qreal(tabStrip->width()) / 3.;
			const auto perChatN = PerChatWallpaperCount();
			const auto labels = std::array<QString, 3>{
				u"Мои обои"_q,
				perChatN > 0
					? (u"Чаты ("_q + QString::number(perChatN) + u")"_q)
					: u"Для чатов"_q,
				u"Эффекты"_q,
			};
			for (auto i = 0; i < 3; ++i) {
				const auto cell = QRectF(i * cellW + 2., 2., cellW - 4., tabStrip->height() - 4.);
				Maw::Glass::PaintGlassPill(p, cell, 12., accent, 0.28, false, true);
			}
			const auto activeRect = QRectF(
				animPos * cellW + 2., 2., cellW - 4., tabStrip->height() - 4.);
			Maw::Glass::PaintGlassPill(p, activeRect, 12., accent, 1., true, true);
			for (auto i = 0; i < 3; ++i) {
				const auto cell = QRectF(i * cellW + 2., 2., cellW - 4., tabStrip->height() - 4.);
				const auto dist = std::clamp(1. - std::abs(animPos - float64(i)), 0., 1.);
				p.setPen(Maw::Motion::LerpColor(st::windowSubTextFg->c, st::windowFg->c, dist));
				QFont f = st::normalFont;
				f.setPixelSize(12);
				f.setBold(dist > 0.5);
				p.setFont(f);
				p.drawText(
					cell,
					Qt::AlignCenter,
					QFontMetrics(f).elidedText(labels[i], Qt::ElideRight, std::max(10, int(cell.width() - 8.))));
			}
		}, tabStrip->lifetime());

		base::install_event_filter(tabStrip, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto idx = std::clamp(
					int(me->pos().x() * 3 / std::max(1, tabStrip->width())),
					0,
					2);
				if (idx != tabState->currentTab) {
					const auto from = tabState->slideAnim.value(tabState->pos);
					tabState->currentTab = idx;
					tabState->pos = float64(idx);
					tabState->slideAnim.start(
						[=] { tabStrip->update(); },
						from,
						float64(idx),
						Maw::Motion::Duration(260),
						Maw::Motion::SpatialDefault());
					rebuildTab(idx);
				}
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});

		WallpaperEngine::Instance().libraryChanges(
		) | rpl::on_next([=] {
			tabStrip->update();
		}, tabStrip->lifetime());

		rebuildTab(0);

		box->addButton(rpl::single(u"Готово"_q), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Maw::VideoBg
