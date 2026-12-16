#include "extera/extera_ai_chat.h"
#include "extera/exd_plugin_porter.h"

#include "extera/extera_config.h"
#include "extera/maw_optimization.h"
#include "extera/maw_presets_store.h"
#include "extera/maw_glass.h"
#include "extera/maw_live_wallpapers.h"
#include "extera/maw_video_bg.h"
#include "data/data_folder.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "dialogs/dialogs_main_list.h"
#include "history/history.h"
#include "main/main_session.h"
#include "window/themes/window_theme.h"
#include "window/window_controller.h"
#include "apiwrap.h"
#include "api/api_sending.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "extera/extera_feed.h"
#include "extera/extera_plugins_ui.h"
#include "extera/maw_quick_chats_bar.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_chat_section.h"
#include "window/window_adaptive.h"
#include "window/window_columns.h"
#include "ui/boxes/confirm_box.h"
#include <algorithm>
#include <set>
#include <QtCore/QDir>
#include <QtCore/QPointer>
#include <QtCore/QSaveFile>
#include <QtCore/QFileInfo>
#include <QtCore/QProcess>
#include <QtCore/QTimer>
#include <QtCore/QRegularExpression>
#include <QtCore/QStandardPaths>
#include "base/unixtime.h"
#include "base/timer.h"
#include "extera/exd_ai_chat_section.h"
#include "settings.h"
#include <QtCore/QFile>
#include "lang/lang_keys.h"
#include "ui/layers/generic_box.h"
#include "ui/boxes/single_choice_box.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QDateTime>
#include <QtGui/QGuiApplication>
#include <QtGui/QClipboard>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Extera {
namespace {

const auto kModels = std::array{
	u"gemini-2.5-flash"_q,
	u"gemini-2.5-pro"_q,
	u"gemini-2.5-flash-lite"_q,
};
constexpr auto kMaxHistoryEntries = 200;

struct Message {
	bool user = false;
	bool error = false;
	QString text;
	TimeId date = 0;
};

[[nodiscard]] QString ErrorFrom(const QByteArray &data) {
	const auto document = QJsonDocument::fromJson(data);
	const auto object = (document.isArray() && !document.array().isEmpty())
		? document.array().first().toObject()
		: document.object();
	const auto message = object.value(u"error"_q).toObject()
		.value(u"message"_q).toString();
	if (!message.isEmpty()) {
		return message;
	}
	const auto blocked = object.value(u"promptFeedback"_q).toObject()
		.value(u"blockReason"_q).toString();
	if (!blocked.isEmpty()) {
		return u"Blocked: "_q + blocked;
	}
	const auto candidates = object.value(u"candidates"_q).toArray();
	if (!candidates.isEmpty()) {
		const auto reason = candidates[0].toObject()
			.value(u"finishReason"_q).toString();
		if (!reason.isEmpty() && reason != u"STOP"_q) {
			return u"Finish reason: "_q + reason;
		}
	}
	return QString();
}

struct State {
	std::vector<Message> history;
	// Number of trailing in-memory messages still mirrored on disk.
	int diskBacked = 0;
	QString partial;
	bool waiting = false;
	QString liveContext;
	crl::time lastPartialUpdate = 0;
};

State &Chat() {
	static auto result = State();
	return result;
}

void BoundHistoryTo(size_t keep) {
	auto &chat = Chat();
	while (chat.history.size() > keep) {
		chat.history.erase(chat.history.begin());
		if (chat.diskBacked > 0) {
			--chat.diskBacked;
		}
	}
}

void BoundHistory() {
	BoundHistoryTo(kMaxHistoryEntries);
}


[[nodiscard]] QString ModelName() {
	const auto custom = String(u"ai_chat_gemini_model"_q).trimmed();
	if (!custom.isEmpty()) {
		return custom;
	}
	const auto index = std::clamp(
		Int(u"ai_chat_model"_q),
		0,
		int(kModels.size()) - 1);
	return kModels[index];
}

constexpr auto kOpenCodeProvider = 12;

[[nodiscard]] bool IsOpenCodeProvider() {
	return (Int(u"ai_chat_llm_provider"_q) == kOpenCodeProvider);
}

[[nodiscard]] QString StripAnsi(QString s) {
	static const auto kAnsi = QRegularExpression(u"\x1B\\[[0-9;]*[A-Za-z]"_q);
	return s.remove(kAnsi);
}

[[nodiscard]] QString FindOpenCodeBinary() {
	const auto custom = String(u"ai_chat_llm_endpoint"_q).trimmed();
	if (!custom.isEmpty() && QFileInfo::exists(custom)) {
		return custom;
	}
	for (const auto &name : { u"opencode"_q, u"opencode.exe"_q, u"opencode.cmd"_q }) {
		const auto found = QStandardPaths::findExecutable(name);
		if (!found.isEmpty()) {
			return found;
		}
	}
#ifdef Q_OS_WIN
	const auto home = QDir::homePath();
	const auto appData = qEnvironmentVariable("APPDATA");
	const auto localAppData = qEnvironmentVariable("LOCALAPPDATA");
	const auto candidates = QStringList{
		home + u"/.opencode/bin/opencode.exe"_q,
		home + u"/.bun/bin/opencode.exe"_q,
		appData + u"/npm/opencode.cmd"_q,
		localAppData + u"/Programs/opencode/opencode.exe"_q,
	};
	for (const auto &path : candidates) {
		if (!path.isEmpty() && QFileInfo::exists(path)) {
			return path;
		}
	}
#endif
	return QString();
}

[[nodiscard]] int TryApplyConfigFromAi(const QString &answer) {
	static const auto kBlock = QRegularExpression(
		u"```mawconfig\\s*([\\s\\S]*?)```"_q,
		QRegularExpression::CaseInsensitiveOption);
	const auto match = kBlock.match(answer);
	if (!match.hasMatch()) {
		return 0;
	}
	const auto doc = QJsonDocument::fromJson(match.captured(1).trimmed().toUtf8());
	if (!doc.isObject()) {
		return 0;
	}
	const auto sanitized = Maw::Presets::Sanitize(doc.object());
	if (sanitized.safe.isEmpty()) {
		return 0;
	}
	return Maw::Presets::ApplySafe(sanitized.safe, true)
		? int(sanitized.safe.size())
		: 0;
}

[[nodiscard]] QString LiveWallpapersCatalogForAi() {
	auto lines = QStringList();
	const auto count = Maw::LiveWallpapers::Count();
	for (auto i = 1; i <= count; ++i) {
		lines.push_back(QString::number(i) + u": "_q
			+ Maw::LiveWallpapers::Name(i)
			+ u" ["_q + Maw::LiveWallpapers::Tag(i) + u"]"_q);
	}
	return lines.join(u", "_q);
}

[[nodiscard]] PeerData *FindPeerByQuery(
		not_null<Window::SessionController*> controller,
		const QString &rawQuery) {
	const auto q = rawQuery.trimmed();
	if (q.isEmpty()) {
		return nullptr;
	}
	const auto lower = q.toLower();
	auto &session = controller->session();
	auto &owner = session.data();

	if (lower == u"saved"_q || lower == u"избранное"_q || lower == u"me"_q || lower == u"self"_q) {
		return session.user();
	}
	if (lower == u"active"_q || lower == u"current"_q || lower == u"текущий"_q) {
		return controller->activeChatCurrent().peer();
	}

	// Direct numeric peerId
	bool ok = false;
	const auto numId = q.toULongLong(&ok);
	if (ok && numId != 0) {
		if (const auto peer = owner.peerLoaded(PeerId(numId))) {
			return peer;
		}
	}

	// Username lookup
	auto uname = lower;
	if (uname.startsWith('@')) {
		uname = uname.mid(1);
	}
	if (!uname.isEmpty() && !uname.contains(' ')) {
		if (const auto peer = owner.peerByUsername(uname)) {
			return peer;
		}
	}

	// Exact or substring match across main list and archive
	PeerData *partialMatch = nullptr;
	const auto scan = [&](not_null<Dialogs::MainList*> list) -> PeerData* {
		for (const auto &row : list->indexed()->all()) {
			if (const auto history = row->history()) {
				const auto peer = history->peer;
				const auto nameLower = peer->name().toLower();
				const auto userLower = peer->username().toLower();
				if (nameLower == lower || (!uname.isEmpty() && userLower == uname)) {
					return peer;
				}
				if (!partialMatch
					&& (nameLower.contains(lower)
						|| (!uname.isEmpty() && !userLower.isEmpty() && userLower.contains(uname)))) {
					partialMatch = peer;
				}
			}
		}
		return nullptr;
	};
	if (const auto exact = scan(owner.chatsList())) {
		return exact;
	}
	if (const auto archive = owner.folderLoaded(Data::Folder::kId)) {
		if (const auto exact = scan(owner.chatsList(archive))) {
			return exact;
		}
	}
	return partialMatch;
}

[[nodiscard]] QString BuildDialogsContext(
		not_null<Window::SessionController*> controller) {
	auto lines = QStringList();
	auto &owner = controller->session().data();
	if (const auto active = controller->activeChatCurrent().peer()) {
		lines.push_back(u"Currently open chat: "_q + active->name()
			+ u" (id="_q + QString::number(active->id.value) + u")"_q);
	}
	lines.push_back(u"User's recent chats (top 25):"_q);
	auto count = 0;
	for (const auto &row : owner.chatsList()->indexed()->all()) {
		if (const auto history = row->history()) {
			const auto peer = history->peer;
			auto line = u"- "_q + peer->name()
				+ u" [id="_q + QString::number(peer->id.value) + u"]"_q;
			if (!peer->username().isEmpty()) {
				line += u" @"_q + peer->username();
			}
			if (history->unreadCount() > 0) {
				line += u" (unread: "_q + QString::number(history->unreadCount()) + u")"_q;
			}
			lines.push_back(line);
			if (++count >= 25) {
				break;
			}
		}
	}
	return lines.join('\n');
}

[[nodiscard]] QString ReadChatHistoryText(
		not_null<History*> history,
		int limit) {
	limit = std::clamp(limit, 1, 40);
	auto collected = QStringList();
	for (auto bit = history->blocks.rbegin(); bit != history->blocks.rend(); ++bit) {
		const auto &msgs = (*bit)->messages;
		for (auto mit = msgs.rbegin(); mit != msgs.rend(); ++mit) {
			const auto item = (*mit)->data();
			auto txt = item->originalText().text.trimmed();
			if (txt.isEmpty()) {
				if (item->media()) {
					txt = u"[media]"_q;
				} else {
					continue;
				}
			}
			const auto from = item->from() ? item->from()->name() : u"?"_q;
			const auto time = base::unixtime::parse(item->date()).toString(u"dd.MM HH:mm"_q);
			collected.push_back(u"["_q + time + u"] "_q + from + u": "_q + txt.left(320));
			if (int(collected.size()) >= limit) {
				break;
			}
		}
		if (int(collected.size()) >= limit) {
			break;
		}
	}
	std::reverse(collected.begin(), collected.end());
	if (collected.isEmpty()) {
		return u"(В локальном кеше этого чата пока нет загруженных сообщений — сначала откройте чат)"_q;
	}
	return collected.join('\n');
}

[[nodiscard]] QStringList TryExecuteAiActions(
		not_null<Window::SessionController*> controller,
		const QString &answer,
		QString *followUpContext = nullptr) {
	static const auto kActionBlock = QRegularExpression(
		u"```mawaction\\s*([\\s\\S]*?)```"_q,
		QRegularExpression::CaseInsensitiveOption);
	auto results = QStringList();
	auto it = kActionBlock.globalMatch(answer);
	while (it.hasNext()) {
		const auto match = it.next();
		const auto doc = QJsonDocument::fromJson(match.captured(1).trimmed().toUtf8());
		if (!doc.isObject()) {
			continue;
		}
		const auto obj = doc.object();
		const auto action = obj.value(u"action"_q).toString().trimmed().toLower();

		if (action == u"set_live_wallpaper"_q) {
			auto idx = obj.value(u"index"_q).toInt(0);
			if (idx < 1 || idx > Maw::LiveWallpapers::Count()) {
				const auto q = obj.value(u"query"_q).toString().trimmed().toLower();
				if (!q.isEmpty()) {
					for (auto i = 1; i <= Maw::LiveWallpapers::Count(); ++i) {
						const auto name = Maw::LiveWallpapers::Name(i).toLower();
						const auto tag = Maw::LiveWallpapers::Tag(i).toLower();
						if (name.contains(q) || tag.contains(q)) {
							idx = i;
							break;
						}
					}
				}
			}
			if (idx >= 1 && idx <= Maw::LiveWallpapers::Count()) {
				const auto wpName = Maw::LiveWallpapers::Name(idx);
				controller->showToast(u"Скачиваю живые обои: "_q + wpName + u"..."_q);
				Maw::LiveWallpapers::DownloadVideo(idx, [=](QString localPath) {
					if (localPath.isEmpty()) {
						controller->showToast(u"Не удалось скачать обои: "_q + wpName);
						return;
					}
					Config::Instance().setInt(u"maw_live_wallpaper"_q, idx);
					Config::Instance().setString(u"maw_video_bg_path"_q, localPath);
					Config::Instance().setBool(u"maw_video_bg_enabled"_q, true);
					Config::Instance().saveNow();
					Maw::VideoBg::Reload();
					Maw::Glass::InvalidateCache();
					controller->showToast(u"Живые обои установлены: "_q + wpName);
				});
				results.push_back(u"Устанавливаю живые обои: "_q + wpName);
			}
		} else if (action == u"download_video_wallpaper"_q) {
			const auto urlStr = obj.value(u"url"_q).toString().trimmed();
			const auto url = QUrl(urlStr);
			if (url.isValid() && (url.scheme() == u"https"_q || url.scheme() == u"http"_q)) {
				const auto lower = urlStr.toLower();
				const auto isDirectFile = lower.endsWith(u".mp4"_q)
					|| lower.endsWith(u".webm"_q)
					|| lower.endsWith(u".gif"_q)
					|| lower.endsWith(u".mov"_q)
					|| lower.endsWith(u".mkv"_q)
					|| lower.contains(u".mp4?"_q)
					|| lower.contains(u".webm?"_q);
				const auto dir = cWorkingDir() + u"tdata/maw_ai_wallpapers"_q;
				QDir().mkpath(dir);
				const auto applyDownloadedPath = [=](const QString &path) {
					Config::Instance().setString(u"maw_video_bg_path"_q, path);
					Config::Instance().setBool(u"maw_video_bg_enabled"_q, true);
					Config::Instance().saveNow();
					Maw::VideoBg::Reload();
					Maw::Glass::InvalidateCache();
					controller->showToast(u"Живые видеообои установлены!"_q);
				};
				if (isDirectFile) {
					controller->showToast(u"Скачиваю видеообои..."_q);
					auto req = QNetworkRequest(url);
					req.setTransferTimeout(45000);
					req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
					const auto reply = Extera::SharedNetworkManager()->get(req);
					QObject::connect(reply, &QNetworkReply::finished, [=] {
						reply->deleteLater();
						if (reply->error() != QNetworkReply::NoError) {
							controller->showToast(u"Ошибка загрузки видео: "_q + reply->errorString());
							return;
						}
						const auto data = reply->read(32 * 1024 * 1024);
						if (data.size() < 4096) {
							controller->showToast(u"Скачанный файл слишком мал или не является видео"_q);
							return;
						}
						auto ext = u".mp4"_q;
						if (lower.contains(u".webm"_q)) ext = u".webm"_q;
						else if (lower.contains(u".gif"_q)) ext = u".gif"_q;
						const auto path = dir + u"/ai_bg_"_q
							+ QString::number(base::unixtime::now()) + ext;
						auto f = QFile(path);
						if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
							f.write(data);
							f.close();
							applyDownloadedPath(path);
						}
					});
					results.push_back(u"Скачиваю и устанавливаю видеообои по прямой ссылке"_q);
				} else {
					// YouTube / TikTok / Vimeo / any site via yt-dlp!
					const auto winGuard = QPointer<QWidget>(controller->window().widget());
					const auto runYtDlp = [=](const QString &ytBin) {
						const auto prefix = u"yt_bg_"_q + QString::number(base::unixtime::now());
						const auto outTpl = dir + u"/"_q + prefix + u".%(ext)s"_q;
						if (winGuard) {
							controller->showToast(u"Скачиваю видео с YouTube/сайта..."_q);
						}
						const auto proc = new QProcess(qApp);
						proc->setProcessChannelMode(QProcess::SeparateChannels);
						auto ffmpegBin = QStandardPaths::findExecutable(u"ffmpeg"_q);
						if (ffmpegBin.isEmpty()) {
							ffmpegBin = QStandardPaths::findExecutable(u"ffmpeg.exe"_q);
						}
						const auto bundledFfmpeg = cWorkingDir() + u"tdata/tools/ffmpeg.exe"_q;
						if (ffmpegBin.isEmpty() && QFileInfo::exists(bundledFfmpeg)) {
							ffmpegBin = bundledFfmpeg;
						}
						auto args = QStringList{
							u"-f"_q,
							u"bestvideo[height<=720][vcodec^=avc1][ext=mp4]/bestvideo[height<=720][ext=mp4]/best[height<=720][ext=mp4]/best[ext=mp4]/best"_q,
							u"--no-playlist"_q,
							u"--force-overwrites"_q,
							u"--no-part"_q,
							u"--extractor-args"_q,
							u"youtube:player_client=android_vr,tv,web"_q,
						};
						if (!ffmpegBin.isEmpty()) {
							args << u"--ffmpeg-location"_q << QFileInfo(ffmpegBin).absolutePath()
								 << u"--download-sections"_q << u"*0:00-0:20"_q;
						}
						args << u"-o"_q << outTpl << urlStr;
						QObject::connect(
							proc,
							&QProcess::errorOccurred,
							[=](QProcess::ProcessError) {
								if (proc->state() == QProcess::NotRunning) {
									proc->deleteLater();
									if (winGuard) {
										controller->showToast(u"Не удалось запустить yt-dlp"_q);
									}
								}
							});
						QObject::connect(
							proc,
							QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
							[=](int code, QProcess::ExitStatus status) {
								proc->deleteLater();
								QString found;
								for (const auto &fi : QDir(dir).entryInfoList(QStringList{ prefix + u".*"_q }, QDir::Files)) {
									if (fi.size() > 4096) {
										found = fi.absoluteFilePath();
										break;
									}
								}
								if (status == QProcess::NormalExit && code == 0 && !found.isEmpty()) {
									applyDownloadedPath(found);
								} else if (winGuard) {
									controller->showToast(u"Не удалось скачать видео с YouTube"_q);
								}
							});
						proc->start(ytBin, args);
						proc->closeWriteChannel();
					};
					auto ytBin = QStandardPaths::findExecutable(u"yt-dlp"_q);
					if (ytBin.isEmpty()) {
						ytBin = QStandardPaths::findExecutable(u"yt-dlp.exe"_q);
					}
					const auto toolsDir = cWorkingDir() + u"tdata/tools"_q;
					const auto bundledYt = toolsDir + u"/yt-dlp.exe"_q;
					if (ytBin.isEmpty() && QFileInfo::exists(bundledYt)) {
						ytBin = bundledYt;
					}
					if (!ytBin.isEmpty()) {
						runYtDlp(ytBin);
					} else {
						QDir().mkpath(toolsDir);
						controller->showToast(u"Загружаю yt-dlp для скачивания с YouTube..."_q);
						auto req = QNetworkRequest(QUrl(
							u"https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe"_q));
						req.setTransferTimeout(60000);
						req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
						const auto reply = Extera::SharedNetworkManager()->get(req);
						QObject::connect(reply, &QNetworkReply::finished, [=] {
							reply->deleteLater();
							if (reply->error() == QNetworkReply::NoError) {
								auto f = QFile(bundledYt);
								if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
									f.write(reply->readAll());
									f.close();
									runYtDlp(bundledYt);
									return;
								}
							}
							controller->showToast(u"Не удалось загрузить yt-dlp"_q);
						});
					}
					results.push_back(u"Скачиваю видеообои с YouTube/сайта (720p фрагмент) и ставлю на фон"_q);
				}
			}
		} else if (action == u"disable_video_wallpaper"_q) {
			Config::Instance().setBool(u"maw_video_bg_enabled"_q, false);
			Config::Instance().setInt(u"maw_live_wallpaper"_q, 0);
			Config::Instance().saveNow();
			Maw::VideoBg::Reload();
			Maw::Glass::InvalidateCache();
			results.push_back(u"Живые видеообои выключены"_q);
		} else if (action == u"set_theme_mode"_q) {
			const auto wantDark = obj.value(u"dark"_q).toBool(true);
			if (Window::Theme::IsNightMode() != wantDark) {
				Window::Theme::ToggleNightMode();
			}
			results.push_back(wantDark ? u"Включена тёмная тема"_q : u"Включена светлая тема"_q);
		} else if (action == u"set_ghost_mode"_q) {
			const auto enabled = obj.value(u"enabled"_q).toBool(true);
			Extera::SetGhostAll(enabled);
			results.push_back(enabled ? u"Режим призрака включён"_q : u"Режим призрака выключен"_q);
		} else if (action == u"set_streamer_mode"_q) {
			const auto enabled = obj.value(u"enabled"_q).toBool(true);
			Config::Instance().setBool(u"streamer_mode"_q, enabled);
			Config::Instance().saveNow();
			results.push_back(enabled ? u"Режим стримера включён"_q : u"Режим стримера выключен"_q);
		} else if (action == u"undo_config"_q) {
			if (Maw::Presets::RestoreBackup()) {
				results.push_back(u"Предыдущие настройки восстановлены"_q);
			}
		} else if (action == u"read_all_chats"_q) {
			const auto owner = &controller->session().data();
			auto count = 0;
			const auto readList = [&](not_null<Dialogs::MainList*> list) {
				for (const auto &row : list->indexed()->all()) {
					if (const auto history = row->history()) {
						if (history->unreadCount() > 0) {
							Extera::AllowGhostRead(history->peer->id.value);
							owner->histories().readInbox(history);
							++count;
						}
						if (history->unreadMark()) {
							owner->histories().changeDialogUnreadMark(history, false);
						}
					}
				}
			};
			readList(owner->chatsList());
			if (const auto archive = owner->folderLoaded(Data::Folder::kId)) {
				readList(owner->chatsList(archive));
			}
			results.push_back(u"Прочитано чатов на сервере: %1"_q.arg(count));
		} else if (action == u"read_chat"_q) {
			const auto peerQuery = obj.value(u"peer"_q).toString();
			if (const auto peer = FindPeerByQuery(controller, peerQuery)) {
				const auto history = controller->session().data().history(peer);
				Extera::AllowGhostRead(peer->id.value);
				controller->session().data().histories().readInbox(history);
				if (history->unreadMark()) {
					controller->session().data().histories().changeDialogUnreadMark(history, false);
				}
				results.push_back(u"Чат прочитан: "_q + peer->name());
			}
		} else if (action == u"open_chat"_q) {
			const auto peerQuery = obj.value(u"peer"_q).toString();
			if (const auto peer = FindPeerByQuery(controller, peerQuery)) {
				controller->showPeerHistory(peer);
				results.push_back(u"Открыт чат: "_q + peer->name());
			} else {
				results.push_back(u"Чат не найден: "_q + peerQuery);
			}
		} else if (action == u"split_chat"_q) {
			const auto peerQuery = obj.value(u"peer"_q).toString();
			if (const auto peer = FindPeerByQuery(controller, peerQuery)) {
				const auto history = controller->session().data().history(peer);
				controller->columns().setThirdSectionInfoEnabled(true);
				if (!controller->adaptive().isThreeColumn()) {
					controller->resizeForThirdSection();
				}
				controller->updateColumnLayout();
				if (!controller->adaptive().isThreeColumn()) {
					controller->showToast(u"Разверните окно шире для разделения экрана"_q);
				} else {
					auto memento = std::make_shared<HistoryView::ChatMemento>(
						HistoryView::ChatViewId{ .history = history });
					memento->setAllowThirdColumn(true);
					auto params = Window::SectionShow(
						Window::SectionShow::Way::ClearStack,
						anim::type::normal,
						anim::activation::normal);
					controller->showSection(std::move(memento), params.withThirdColumn());
					controller->updateColumnLayout();
					results.push_back(u"Экран разделён с чатом: "_q + peer->name());
				}
			}
		} else if (action == u"close_split_chat"_q) {
			controller->closeThirdSection();
			results.push_back(u"Разделение чатов закрыто"_q);
		} else if (action == u"send_message"_q) {
			const auto peerQuery = obj.value(u"peer"_q).toString();
			const auto msgText = obj.value(u"text"_q).toString().trimmed();
			if (const auto peer = FindPeerByQuery(controller, peerQuery); peer && !msgText.isEmpty()) {
				const auto peerName = peer->name();
				const auto history = controller->session().data().history(peer);
				controller->show(Ui::MakeConfirmBox({
					.text = rpl::single(
						u"MawGram AI предлагает отправить сообщение в чат «%1»:\n\n%2"_q
							.arg(peerName, msgText)),
					.confirmed = [=](Fn<void()> close) {
						auto msg = Api::MessageToSend(Api::SendAction(history));
						msg.textWithTags = TextWithTags{ msgText };
						controller->session().api().sendMessage(std::move(msg));
						close();
						controller->showToast(u"Отправлено в «%1»"_q.arg(peerName));
					},
					.confirmText = rpl::single(u"Отправить"_q),
				}));
				results.push_back(u"Подготовлена отправка в «%1» (подтвердите в окне)"_q.arg(peerName));
			} else if (!peerQuery.isEmpty()) {
				results.push_back(u"Чат для отправки не найден: "_q + peerQuery);
			}
		} else if (action == u"read_chat_history"_q) {
			const auto peerQuery = obj.value(u"peer"_q).toString();
			const auto limit = obj.value(u"limit"_q).toInt(15);
			if (const auto peer = FindPeerByQuery(controller, peerQuery)) {
				const auto history = controller->session().data().history(peer);
				const auto dump = ReadChatHistoryText(history, limit);
				if (followUpContext) {
					*followUpContext += u"\n\n=== Messages from chat \""_q
						+ peer->name() + u"\" ===\n"_q + dump;
				}
				results.push_back(u"Прочитана история чата «%1»"_q.arg(peer->name()));
			} else {
				results.push_back(u"Чат для чтения не найден: "_q + peerQuery);
			}
		} else if (action == u"quick_bar_add"_q) {
			if (const auto peer = FindPeerByQuery(controller, obj.value(u"peer"_q).toString())) {
				Maw::QuickChatsBar::AddPeer(peer->id);
				results.push_back(u"Добавлен на панель быстрого доступа: "_q + peer->name());
			}
		} else if (action == u"quick_bar_remove"_q) {
			if (const auto peer = FindPeerByQuery(controller, obj.value(u"peer"_q).toString())) {
				Maw::QuickChatsBar::RemovePeer(peer->id);
				results.push_back(u"Убран с панели быстрого доступа: "_q + peer->name());
			}
		} else if (action == u"open_store"_q) {
			Maw::Presets::ShowStore(controller);
			results.push_back(u"Открыт Магазин настроек"_q);
		} else if (action == u"open_settings"_q) {
			controller->showSettings();
			results.push_back(u"Открыты Настройки"_q);
		} else if (action == u"open_plugins"_q) {
			Extera::Plugins::ShowPluginsWindow(controller);
			results.push_back(u"Открыты Плагины"_q);
		} else if (action == u"open_feed"_q) {
			Extera::ShowChannelFeed(controller);
			results.push_back(u"Открыта Лента каналов"_q);
		}
	}
	return results;
}

[[nodiscard]] QString RolePrompt() {
	switch (Int(u"ai_chat_role"_q)) {
	case 1: return u"You are a translator. Translate the user's text into Russian if it is in another language, otherwise into English. Reply with the translation only."_q;
	case 2: return u"You are an editor. Fix spelling, grammar and style of the user's text and reply with the corrected text only."_q;
	case 3: return u"You summarize the user's text in a few short sentences."_q;
	}
	auto base = u"You are MawGram AI — the full-powered built-in agent inside MawGram (Telegram Desktop client). "
		"You CAN directly control ALL MawGram settings, themes, live video wallpapers, open chats, read chat message history, send messages, manage quick chats bar, and open client sections! "
		"NEVER refuse by saying you don't have access — use ```mawaction and ```mawconfig blocks!\n"
		"Be concise and friendly. Always reply in the user's language.\n\n"
		"Available ```mawaction JSON commands (you can output multiple blocks):\n"
		"- Read recent messages from any chat (will automatically feed messages back to you!): {\"action\":\"read_chat_history\",\"peer\":\"name/@user/id/saved/active\",\"limit\":20}\n"
		"- Send a message to any chat (shows 1-click confirmation to user): {\"action\":\"send_message\",\"peer\":\"name/@user/id/saved/active\",\"text\":\"Hello!\"}\n"
		"- Open any chat: {\"action\":\"open_chat\",\"peer\":\"name/@user/id/saved\"}\n"
		"- Mark one chat read on server: {\"action\":\"read_chat\",\"peer\":\"name/@user/id\"}\n"
		"- Mark ALL chats read on server: {\"action\":\"read_all_chats\"}\n"
		"- Add/remove chat on bottom Quick Chats Bar: {\"action\":\"quick_bar_add\",\"peer\":\"...\"} / {\"action\":\"quick_bar_remove\",\"peer\":\"...\"}\n"
		"- Set built-in 720p MP4 live wallpaper (1..21): {\"action\":\"set_live_wallpaper\",\"index\":N}\n"
		"- Download & set live video wallpaper from ANY URL (YouTube, youtu.be, TikTok, Vimeo, or direct MP4/WebM/GIF — client downloads a 20s 720p loop automatically via yt-dlp!): {\"action\":\"download_video_wallpaper\",\"url\":\"https://...\"}\n"
		"- Open a second chat side-by-side (Split Chat): {\"action\":\"split_chat\",\"peer\":\"name/@user/id/saved\"} / Close split: {\"action\":\"close_split_chat\"}\n"
		"- Disable video wallpaper: {\"action\":\"disable_video_wallpaper\"}\n"
		"- Switch dark/light theme: {\"action\":\"set_theme_mode\",\"dark\":true}\n"
		"- Toggle Ghost Mode / Streamer Mode: {\"action\":\"set_ghost_mode\",\"enabled\":true} / {\"action\":\"set_streamer_mode\",\"enabled\":true}\n"
		"- Undo last settings change: {\"action\":\"undo_config\"}\n"
		"- Open UI sections: {\"action\":\"open_store\"} | {\"action\":\"open_settings\"} | {\"action\":\"open_plugins\"} | {\"action\":\"open_feed\"}\n\n"
		"Built-in live video wallpapers catalog (1..21): "_q
		+ LiveWallpapersCatalogForAi()
		+ u"\n\nTo change ANY MawGram setting, include a ```mawconfig JSON block:\n"_q
		+ Maw::Presets::AllowedKeysSchemaForAi();
	if (!Chat().liveContext.isEmpty()) {
		base += u"\n\n=== Live MawGram Session Context ===\n"_q + Chat().liveContext;
	}
	return base;
}
[[nodiscard]] int HistoryLimit() {
	switch (Int(u"ai_chat_history"_q)) {
	case 0: return 1;
	case 1: return 10;
	case 2: return 30;
	}
	return 1000;
}

[[nodiscard]] bool CustomProvider() {
	return (Int(u"ai_chat_llm_provider"_q) > 0);
}

void Request(
		Fn<void(QString answer, bool ok)> done,
		Fn<void(QString partial)> progress) {
	auto &chat = Chat();
	if (IsOpenCodeProvider()) {
		const auto bin = FindOpenCodeBinary();
		const auto selectedModel = String(u"ai_chat_llm_model"_q).trimmed().isEmpty()
			? u"opencode/deepseek-v4.1-flash-free"_q
			: String(u"ai_chat_llm_model"_q).trimmed();
		if (bin.isEmpty()) {
			// Fallback to OpenCode Zen API when local CLI is not installed.
			auto zenModel = selectedModel;
			if (zenModel.startsWith(u"opencode/"_q)) {
				zenModel = zenModel.mid(9);
			}
			if (zenModel.isEmpty() || zenModel == u"opencode"_q) {
				zenModel = u"deepseek-v4.1-flash-free"_q;
			}
			auto allMessages = QJsonArray{ QJsonObject{
				{ u"role"_q, u"system"_q },
				{ u"content"_q, RolePrompt() },
			} };
			auto msgs = std::vector<Message>();
			for (const auto &message : chat.history) {
				if (!message.error) {
					msgs.push_back(message);
				}
			}
			const auto limit = HistoryLimit();
			auto skip = std::max(int(msgs.size()) - limit, 0);
			while (skip < int(msgs.size()) && !msgs[skip].user) {
				++skip;
			}
			for (auto i = skip; i < int(msgs.size()); ++i) {
				allMessages.push_back(QJsonObject{
					{ u"role"_q, msgs[i].user ? u"user"_q : u"assistant"_q },
					{ u"content"_q, msgs[i].text },
				});
			}
			auto req = QNetworkRequest(QUrl(u"https://opencode.ai/zen/v1/chat/completions"_q));
			req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);
			req.setTransferTimeout(30000);
			const auto apiKey = String(u"ai_chat_llm_key"_q).trimmed();
			req.setRawHeader(
				"Authorization",
				"Bearer " + (apiKey.isEmpty() ? QByteArray("public") : apiKey.toUtf8()));
			req.setRawHeader("User-Agent", "opencode/1.2.0");
			req.setRawHeader("x-opencode-client", "cli");
			const auto body = QJsonDocument(QJsonObject{
				{ u"model"_q, zenModel },
				{ u"messages"_q, allMessages },
				{ u"temperature"_q, Int(u"ai_chat_temperature"_q) / 10. },
			}).toJson(QJsonDocument::Compact);
			const auto reply = Extera::SharedNetworkManager()->post(req, body);
			QObject::connect(reply, &QNetworkReply::finished, [=] {
				reply->deleteLater();
				const auto bytes = reply->readAll();
				const auto obj = QJsonDocument::fromJson(bytes).object();
				const auto content = obj.value(u"choices"_q).toArray()
					.at(0).toObject()
					.value(u"message"_q).toObject()
					.value(u"content"_q).toString().trimmed();
				if (!content.isEmpty()) {
					done(content, true);
					return;
				}
				const auto errMsg = obj.value(u"error"_q).toObject()
					.value(u"message"_q).toString();
				const auto fallbackErr = errMsg.isEmpty()
					? reply->errorString()
					: errMsg;
				const auto status = reply->attribute(
					QNetworkRequest::HttpStatusCodeAttribute).toInt();
				auto hint = QString();
				if (status == 429) {
					hint = u"\n\nПубличный бесплатный лимит OpenCode Zen сейчас занят. "
						"Чтобы работало стабильно без лимитов: получите бесплатный ключ на opencode.ai/auth и вставьте в Настройки ИИ → Ключ API, "
						"или выберите другого провайдера (DeepSeek / Gemini / OpenRouter)."_q;
				} else if (status == 401 || status == 403) {
					hint = u"\n\nЭта модель требует API-ключ OpenCode Zen (Настройки ИИ → Ключ API) — либо выберите модель с пометкой [FREE]."_q;
				}
				done(
					u"OpenCode Zen ("_q + zenModel + u"): "_q + fallbackErr + hint,
					false);
			});
			return;
		}
		const auto sandboxDir = cWorkingDir() + u"tdata/opencode_sandbox"_q;
		QDir().mkpath(sandboxDir);
		const auto configFile = sandboxDir + u"/mawgram_config.json"_q;
		const auto beforeConfig = Maw::Presets::ExportCurrentSafe();
		{
			auto f = QFile(configFile);
			if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				f.write(QJsonDocument(beforeConfig).toJson(QJsonDocument::Indented));
			}
		}
		auto dialogLines = QStringList();
		auto validMsgs = std::vector<Message>();
		for (const auto &m : chat.history) {
			if (!m.error) {
				validMsgs.push_back(m);
			}
		}
		const auto ocLimit = std::min(HistoryLimit(), 16);
		const auto ocSkip = std::max(int(validMsgs.size()) - ocLimit, 0);
		for (auto i = ocSkip; i < int(validMsgs.size()); ++i) {
			dialogLines.push_back(
				(validMsgs[i].user ? u"User: "_q : u"Assistant: "_q)
				+ validMsgs[i].text);
		}
		const auto fullPrompt = RolePrompt()
			+ u"\n\nSandboxed MawGram config file in current directory: mawgram_config.json. "
			"You may output ```mawconfig and/or ```mawaction blocks (preferred) or edit mawgram_config.json. "
			"Do not touch any files outside this directory.\n\n=== Conversation History ===\n"_q
			+ dialogLines.join(u"\n"_q)
			+ u"\n\nRespond to the latest User message:"_q;

		auto args = QStringList{ u"run"_q };
		const auto model = String(u"ai_chat_llm_model"_q).trimmed();
		if (!model.isEmpty() && model != u"opencode"_q) {
			args << u"-m"_q << model;
		}
		args << fullPrompt;

		const auto proc = new QProcess(qApp);
		proc->setWorkingDirectory(sandboxDir);
		proc->setProcessChannelMode(QProcess::SeparateChannels);
		const auto output = std::make_shared<QString>();
		const auto errOut = std::make_shared<QString>();
		const auto finishedFlag = std::make_shared<bool>(false);
		QObject::connect(proc, &QProcess::readyReadStandardOutput, [=] {
			const auto chunk = StripAnsi(QString::fromUtf8(proc->readAllStandardOutput()));
			if (!chunk.isEmpty()) {
				*output += chunk;
				progress(output->trimmed());
			}
		});
		QObject::connect(proc, &QProcess::readyReadStandardError, [=] {
			const auto chunk = StripAnsi(QString::fromUtf8(proc->readAllStandardError()));
			if (!chunk.isEmpty()) {
				*errOut += chunk;
			}
		});
		QObject::connect(
			proc,
			QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
			[=](int code, QProcess::ExitStatus status) {
				if (std::exchange(*finishedFlag, true)) {
					proc->deleteLater();
					return;
				}
				const auto tail = StripAnsi(QString::fromUtf8(proc->readAllStandardOutput()));
				if (!tail.isEmpty()) {
					*output += tail;
				}
				const auto errTail = StripAnsi(QString::fromUtf8(proc->readAllStandardError()));
				if (!errTail.isEmpty()) {
					*errOut += errTail;
				}
				proc->deleteLater();

				// Check if OpenCode edited sandboxed mawgram_config.json
				auto appliedFromFile = 0;
				auto f = QFile(configFile);
				if (f.open(QIODevice::ReadOnly)) {
					const auto afterObj = QJsonDocument::fromJson(f.readAll()).object();
					auto diff = QJsonObject();
					for (auto i = afterObj.begin(); i != afterObj.end(); ++i) {
						if (beforeConfig.value(i.key()) != i.value()) {
							diff.insert(i.key(), i.value());
						}
					}
					if (!diff.isEmpty()) {
						const auto sanitized = Maw::Presets::Sanitize(diff);
						if (!sanitized.safe.isEmpty()
							&& Maw::Presets::ApplySafe(sanitized.safe, true)) {
							appliedFromFile = int(sanitized.safe.size());
						}
					}
				}
				auto text = output->trimmed();
				if (appliedFromFile > 0) {
					text += u"\n\n✓ Применено настроек MawGram: %1 (откат доступен в Магазине настроек)"_q
						.arg(appliedFromFile);
				}
				if (status == QProcess::NormalExit && code == 0) {
					done(text.isEmpty() ? u"Готово."_q : text, true);
				} else {
					const auto errText = errOut->trimmed();
					done(!text.isEmpty()
						? text
						: !errText.isEmpty()
						? errText
						: u"OpenCode завершился с кодом %1"_q.arg(code), false);
				}
			});
		QObject::connect(proc, &QProcess::errorOccurred, [=](QProcess::ProcessError) {
			if (proc->state() == QProcess::NotRunning && !std::exchange(*finishedFlag, true)) {
				const auto err = proc->errorString();
				proc->deleteLater();
				done(u"Ошибка запуска OpenCode: "_q + err, false);
			}
		});
		QTimer::singleShot(90000, proc, [=] {
			if (!std::exchange(*finishedFlag, true)) {
				proc->kill();
				proc->deleteLater();
				done(u"OpenCode не ответил за 90 секунд. Попробуйте другую модель в шапке чата."_q, false);
			}
		});
		proc->start(bin, args);
		proc->closeWriteChannel();
		return;
	}
	if (CustomProvider()) {
		auto list = QJsonArray();
		auto messages = std::vector<Message>();
		for (const auto &message : chat.history) {
			if (!message.error) {
				messages.push_back(message);
			}
		}
		const auto limit = HistoryLimit();
		auto skip = std::max(int(messages.size()) - limit, 0);
		while (skip < int(messages.size()) && !messages[skip].user) {
			++skip;
		}
		for (auto i = skip; i < int(messages.size()); ++i) {
			list.push_back(QJsonObject{
				{ u"role"_q, messages[i].user ? u"user"_q : u"assistant"_q },
				{ u"content"_q, messages[i].text },
			});
		}
		Exd::PluginPorter::Complete(
			u"ai_chat_llm"_q,
			RolePrompt(),
			list,
			std::move(done));
		return;
	}
	auto contents = QJsonArray();
	auto messages = std::vector<Message>();
	for (const auto &message : chat.history) {
		if (!message.error) {
			messages.push_back(message);
		}
	}
	const auto limit = HistoryLimit();
	auto skip = std::max(int(messages.size()) - limit, 0);
	while (skip < int(messages.size()) && !messages[skip].user) {
		++skip;
	}
	auto index = 0;
	for (const auto &message : messages) {
		if (index++ < skip) {
			continue;
		}
		contents.push_back(QJsonObject{
			{ u"role"_q, message.user ? u"user"_q : u"model"_q },
			{ u"parts"_q, QJsonArray{ QJsonObject{
				{ u"text"_q, message.text },
			} } },
		});
	}
	const auto streaming = Bool(u"ai_chat_streaming"_q);
	auto request = QNetworkRequest(QUrl(
		u"https://generativelanguage.googleapis.com/v1beta/models/"_q
		+ ModelName()
		+ (streaming
			? u":streamGenerateContent?alt=sse"_q
			: u":generateContent"_q)));
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	request.setRawHeader(
		"x-goog-api-key",
		String(u"ai_chat_key"_q).trimmed().toUtf8());
	const auto body = QJsonDocument(QJsonObject{
		{ u"contents"_q, contents },
		{ u"systemInstruction"_q, QJsonObject{
			{ u"parts"_q, QJsonArray{ QJsonObject{
				{ u"text"_q, RolePrompt() },
			} } },
		} },
		{ u"generationConfig"_q, QJsonObject{
			{ u"temperature"_q, Int(u"ai_chat_temperature"_q) / 10. },
		} },
	}).toJson(QJsonDocument::Compact);
	const auto reply = Extera::SharedNetworkManager()->post(request, body);
	if (streaming) {
		const auto buffer = std::make_shared<QByteArray>();
		const auto text = std::make_shared<QString>();
		const auto error = std::make_shared<QString>();
		const auto parse = [=] {
			while (true) {
				const auto end = buffer->indexOf('\n');
				if (end < 0) {
					break;
				}
				const auto line = buffer->left(end).trimmed();
				buffer->remove(0, end + 1);
				if (!line.startsWith("data:")) {
					continue;
				}
				const auto object = QJsonDocument::fromJson(
					line.mid(5).trimmed()).object();
				const auto message = ErrorFrom(line.mid(5).trimmed());
				if (!message.isEmpty()) {
					*error = message;
				}
				const auto candidates = object.value(
					u"candidates"_q).toArray();
				if (candidates.isEmpty()) {
					continue;
				}
				const auto parts = candidates[0].toObject()
					.value(u"content"_q).toObject()
					.value(u"parts"_q).toArray();
				for (const auto &part : parts) {
					*text += part.toObject().value(u"text"_q).toString();
				}
				progress(*text);
			}
		};
		QObject::connect(reply, &QNetworkReply::readyRead, [=] {
			buffer->append(reply->readAll());
			parse();
		});
		QObject::connect(reply, &QNetworkReply::finished, [=] {
			reply->deleteLater();
			buffer->append(reply->readAll());
			buffer->append('\n');
			parse();
			if (!text->isEmpty()) {
				done(text->trimmed(), true);
			} else if (!error->isEmpty()) {
				done(*error, false);
			} else {
				const auto message = ErrorFrom(*buffer);
				done(message.isEmpty() ? reply->errorString() : message, false);
			}
		});
		return;
	}
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto data = reply->readAll();
		const auto object = QJsonDocument::fromJson(data).object();
		const auto candidates = object.value(u"candidates"_q).toArray();
		auto text = QString();
		if (!candidates.isEmpty()) {
			const auto parts = candidates[0].toObject()
				.value(u"content"_q).toObject()
				.value(u"parts"_q).toArray();
			for (const auto &part : parts) {
				text += part.toObject().value(u"text"_q).toString();
			}
		}
		if (!text.isEmpty()) {
			done(text.trimmed(), true);
			return;
		}
		const auto error = ErrorFrom(data);
		done(error.isEmpty() ? reply->errorString() : error, false);
	});
}

[[nodiscard]] rpl::event_stream<> &Updates() {
	static auto result = rpl::event_stream<>();
	return result;
}

[[nodiscard]] QString HistoryPath() {
	return cWorkingDir() + u"tdata/exd_ai_chat.json"_q;
}

void SaveHistory() {
	auto list = QJsonArray();
	const auto &memory = Chat().history;
	if (!memory.empty()) {
		// Older entries are intentionally kept on disk even though only a
		// bounded tail is held in memory.
		auto file = QFile(HistoryPath());
		if (file.open(QIODevice::ReadOnly)) {
			const auto existing = QJsonDocument::fromJson(file.readAll()).array();
			const auto preserve = std::max<qsizetype>(
				0,
				existing.size() - qsizetype(Chat().diskBacked));
			for (qsizetype i = 0; i < preserve; ++i) {
				list.append(existing.at(i));
			}
		}
	}
	for (const auto &message : memory) {
		list.push_back(QJsonObject{
			{ u"user"_q, message.user },
			{ u"error"_q, message.error },
			{ u"text"_q, message.text },
			{ u"date"_q, qint64(message.date) },
		});
	}
	QDir().mkpath(QFileInfo(HistoryPath()).absolutePath());
	auto file = QSaveFile(HistoryPath());
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		const auto bytes = QJsonDocument(list).toJson(QJsonDocument::Compact);
		if (file.write(bytes) == bytes.size()) {
			file.commit();
			Chat().diskBacked = int(memory.size());
		} else {
			file.cancelWriting();
		}
	}
}

void LoadHistory() {
	static auto loaded = false;
	if (std::exchange(loaded, true)) {
		return;
	}
	auto file = QFile(HistoryPath());
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto array = QJsonDocument::fromJson(file.readAll()).array();
	const auto first = std::max<qsizetype>(
		0,
		array.size() - qsizetype(kMaxHistoryEntries));
	Chat().diskBacked = array.size() - first;
	for (auto i = first; i < array.size(); ++i) {
		const auto object = array.at(i).toObject();
		Chat().history.push_back({
			.user = object.value(u"user"_q).toBool(),
			.error = object.value(u"error"_q).toBool(),
			.text = object.value(u"text"_q).toString(),
			.date = TimeId(object.value(u"date"_q).toInteger()),
		});
	}
}

} // namespace

void TrimAiChatMemory(bool aggressive) {
	BoundHistoryTo(size_t(aggressive ? 20 : kMaxHistoryEntries / 2));
	Config::Instance().clearResolvedCache();
}

void ShowKeyBox(not_null<Window::SessionController*> controller) {
	const auto provider = Int(u"ai_chat_llm_provider"_q);
	const auto key = (provider == 0)
		? u"ai_chat_key"_q
		: u"ai_chat_llm_key"_q;
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_extera_ai_key());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_extera_ai_key_about(),
			st::boxLabel));
		const auto field = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			tr::lng_extera_ai_key(),
			String(key)));
		box->setFocusCallback([=] { field->setFocusFast(); });
		box->addButton(tr::lng_settings_save(), [=] {
			Config::Instance().setString(key, field->getLastText().trimmed());
			Config::Instance().saveNow();
			box->closeBox();
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

bool CanTranscribe() {
	return (Int(u"transcribe_provider"_q) == 1)
		&& !String(u"ai_chat_key"_q).trimmed().isEmpty();
}

void Transcribe(
		const QByteArray &data,
		const QString &mime,
		Fn<void(QString text, bool ok)> done) {
	auto request = QNetworkRequest(QUrl(
		u"https://generativelanguage.googleapis.com/v1beta/models/"_q
		+ ModelName()
		+ u":generateContent"_q));
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	request.setRawHeader(
		"x-goog-api-key",
		String(u"ai_chat_key"_q).trimmed().toUtf8());
	const auto body = QJsonDocument(QJsonObject{
		{ u"contents"_q, QJsonArray{ QJsonObject{
			{ u"role"_q, u"user"_q },
			{ u"parts"_q, QJsonArray{
				QJsonObject{
					{ u"inline_data"_q, QJsonObject{
						{ u"mime_type"_q, mime },
						{ u"data"_q, QString::fromLatin1(data.toBase64()) },
					} },
				},
				QJsonObject{
					{ u"text"_q, u"Transcribe the speech in this recording "
						"verbatim in its original language. Return only the "
						"transcription text without comments."_q },
				},
			} },
		} } },
		{ u"generationConfig"_q, QJsonObject{
			{ u"temperature"_q, 0. },
		} },
	}).toJson(QJsonDocument::Compact);
	const auto reply = Extera::SharedNetworkManager()->post(request, body);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto bytes = reply->readAll();
		const auto object = QJsonDocument::fromJson(bytes).object();
		const auto candidates = object.value(u"candidates"_q).toArray();
		auto text = QString();
		if (!candidates.isEmpty()) {
			const auto parts = candidates[0].toObject()
				.value(u"content"_q).toObject()
				.value(u"parts"_q).toArray();
			for (const auto &part : parts) {
				text += part.toObject().value(u"text"_q).toString();
			}
		}
		if (!text.trimmed().isEmpty()) {
			done(text.trimmed(), true);
		} else {
			const auto error = ErrorFrom(bytes);
			done(error.isEmpty() ? reply->errorString() : error, false);
		}
	});
}

std::vector<AiChatMessage> AiChatHistory() {
	LoadHistory();
	auto result = std::vector<AiChatMessage>();
	for (const auto &message : Chat().history) {
		result.push_back({
			message.user,
			message.error,
			message.text,
			message.date,
		});
	}
	return result;
}

QString AiChatPartial() {
	return Chat().partial;
}

bool AiChatWaiting() {
	return Chat().waiting;
}

namespace {

struct OpenCodeModelsCache {
	QStringList models;
	bool loading = false;
	bool loadedOnce = false;
	qint64 lastRefresh = 0;
};

OpenCodeModelsCache &OcCache() {
	static auto result = OpenCodeModelsCache{
		.models = {
			u"opencode/deepseek-v4.1-flash-free"_q,
			u"opencode/mimo-v2.6-flash-free"_q,
			u"opencode/nemotron-3.5-super-vl-free"_q,
			u"opencode/nemotron-3.5-lightning-free"_q,
			u"opencode/hy4-flash-free"_q,
			u"opencode/flint-40b-free"_q,
			u"opencode/big-pickle"_q,
		},
	};
	return result;
}

[[nodiscard]] bool IsFreeModelName(const QString &m) {
	const auto lower = m.toLower();
	return lower.endsWith(u"-free"_q)
		|| lower.endsWith(u":free"_q)
		|| lower == u"big-pickle"_q
		|| lower == u"opencode/big-pickle"_q;
}

void MergeOpenCodeModels(const QStringList &incoming) {
	auto &cache = OcCache();
	auto freeList = QStringList();
	auto paidList = QStringList();
	auto seen = std::set<QString>();
	const auto addOne = [&](QString m) {
		m = m.trimmed();
		if (m.isEmpty() || seen.count(m)) {
			return;
		}
		seen.insert(m);
		if (IsFreeModelName(m)) {
			freeList.push_back(m);
		} else {
			paidList.push_back(m);
		}
	};
	for (const auto &m : incoming) {
		addOne(m);
	}
	for (const auto &m : cache.models) {
		addOne(m);
	}
	cache.models = freeList + paidList;
}

} // namespace

QStringList OpenCodeModels() {
	auto &cache = OcCache();
	if (!cache.loadedOnce && !cache.loading) {
		RefreshOpenCodeModels();
	}
	return cache.models;
}

void RefreshOpenCodeModels(Fn<void()> done) {
	auto &cache = OcCache();
	if (cache.loading) {
		if (done) {
			done();
		}
		return;
	}
	const auto now = QDateTime::currentMSecsSinceEpoch();
	if (cache.loadedOnce && (now - cache.lastRefresh) < 5 * 60 * 1000) {
		if (done) {
			done();
		}
		return;
	}
	cache.lastRefresh = now;
	cache.loadedOnce = true;
	cache.loading = true;
	const auto bin = FindOpenCodeBinary();

	// 1) Fetch online free models from OpenCode Zen API
	auto req = QNetworkRequest(QUrl(u"https://opencode.ai/zen/v1/models"_q));
	req.setTransferTimeout(8000);
	const auto reply = Extera::SharedNetworkManager()->get(req);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (reply->error() == QNetworkReply::NoError) {
			const auto doc = QJsonDocument::fromJson(reply->readAll());
			const auto data = doc.object().value(u"data"_q).toArray();
			auto list = QStringList();
			for (const auto &item : data) {
				const auto id = item.toObject().value(u"id"_q).toString().trimmed();
				if (!id.isEmpty()) {
					list.push_back(id.contains('/') ? id : (u"opencode/"_q + id));
				}
			}
			if (!list.isEmpty()) {
				MergeOpenCodeModels(list);
				Updates().fire({});
			}
		}
		if (bin.isEmpty()) {
			OcCache().loading = false;
			if (done) {
				done();
			}
		}
	});

	// 2) Also query local `opencode models` if installed
	if (!bin.isEmpty()) {
		const auto proc = new QProcess(qApp);
		proc->setProcessChannelMode(QProcess::MergedChannels);
		const auto completed = std::make_shared<bool>(false);
		QObject::connect(
			proc,
			&QProcess::errorOccurred,
			[=](QProcess::ProcessError) {
				if (proc->state() == QProcess::NotRunning && !*completed) {
					*completed = true;
					OcCache().loading = false;
					proc->deleteLater();
					if (done) {
						done();
					}
				}
			});
		QObject::connect(
			proc,
			QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
			[=](int code, QProcess::ExitStatus status) {
				if (*completed) {
					return;
				}
				*completed = true;
				OcCache().loading = false;
				const auto out = StripAnsi(QString::fromUtf8(proc->readAllStandardOutput()));
				proc->deleteLater();
				if (status == QProcess::NormalExit && code == 0) {
					auto list = QStringList();
					for (const auto &line : out.split('\n', Qt::SkipEmptyParts)) {
						const auto trimmed = line.trimmed();
						if (trimmed.contains('/') && !trimmed.contains(' ')) {
							list.push_back(trimmed);
						}
					}
					if (!list.isEmpty()) {
						MergeOpenCodeModels(list);
						Updates().fire({});
					}
				}
				if (done) {
					done();
				}
			});
		proc->start(bin, { u"models"_q });
		proc->closeWriteChannel();
	}
}

void ShowModelPicker(not_null<Window::SessionController*> controller) {
	const auto provider = Int(u"ai_chat_llm_provider"_q);
	const auto modelKey = (provider == 0)
		? u"ai_chat_gemini_model"_q
		: u"ai_chat_llm_model"_q;
	auto current = String(modelKey).trimmed();
	if (current.isEmpty()) {
		if (provider == 0) {
			current = ModelName();
		} else if (provider == kOpenCodeProvider) {
			current = u"opencode/deepseek-v4.1-flash-free"_q;
		} else {
			current = Exd::PluginPorter::DefaultModel(provider);
		}
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_extera_ai_model());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(u"Можно ввести любую модель выбранного провайдера."_q),
			st::boxLabel));
		const auto field = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			tr::lng_exd_guard_llm_model_placeholder(),
			current));
		box->setFocusCallback([=] { field->setFocusFast(); });
		const auto save = [=] {
			Config::Instance().setString(
				modelKey,
				field->getLastText().trimmed());
			Config::Instance().saveNow();
			Updates().fire({});
			box->closeBox();
		};
		field->submits() | rpl::on_next(save, field->lifetime());
		box->addButton(tr::lng_settings_save(), save);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

QString AiChatModel() {
	if (IsOpenCodeProvider()) {
		auto m = String(u"ai_chat_llm_model"_q).trimmed();
		if (m.isEmpty() || m == u"opencode"_q) {
			m = u"opencode/deepseek-v4.1-flash-free"_q;
		}
		auto shortName = m;
		if (shortName.startsWith(u"opencode/"_q)) {
			shortName = shortName.mid(9);
		}
		return u"OpenCode • "_q + shortName;
	}
	return CustomProvider()
		? Exd::PluginPorter::ModelFor(u"ai_chat_llm"_q)
		: ModelName();
}

rpl::producer<> AiChatUpdates() {
	return Updates().events();
}

void AiChatClear() {
	LoadHistory();
	if (Chat().waiting) {
		return;
	}
	Chat().history.clear();
	Chat().diskBacked = 0;
	SaveHistory();
	Updates().fire({});
}

bool AiChatSend(
		not_null<Window::SessionController*> controller,
		const QString &text) {
	LoadHistory();
	if (text.trimmed().isEmpty() || Chat().waiting) {
		return false;
	} else if (IsOpenCodeProvider()) {
		// Local OpenCode CLI runs in sandboxed mode without API key here.
	} else if (CustomProvider()) {
		if (!Exd::PluginPorter::ConfiguredFor(u"ai_chat_llm"_q)) {
			controller->showToast(tr::lng_exd_ai_provider_setup(tr::now));
			return false;
		}
	} else if (String(u"ai_chat_key"_q).trimmed().isEmpty()) {
		ShowKeyBox(controller);
		return false;
	}
	Chat().history.push_back({
		.user = true,
		.text = text.trimmed(),
		.date = base::unixtime::now(),
	});
	Chat().liveContext = BuildDialogsContext(controller);
	Chat().waiting = true;
	Chat().partial = QString();
	Chat().lastPartialUpdate = 0;
	SaveHistory();
	BoundHistory();
	Updates().fire({});

	const auto ctrlAlive = std::make_shared<bool>(true);
	controller->lifetime().add([ctrlAlive] { *ctrlAlive = false; });
	auto runTurn = std::make_shared<Fn<void(int)>>();
	*runTurn = [=](int depth) {
		Request([=](QString answer, bool ok) {
			auto followUp = QString();
			if (ok) {
				auto notes = QStringList();
				if (const auto applied = TryApplyConfigFromAi(answer); applied > 0) {
					notes.push_back(u"✓ Применено настроек MawGram: %1 (можно откатить командой «откати настройки»)"_q.arg(applied));
					if (*ctrlAlive) {
						controller->showToast(u"ИИ применил %1 настроек MawGram"_q.arg(applied));
					}
				}
				if (*ctrlAlive) {
					const auto actions = TryExecuteAiActions(
						controller,
						answer,
						(depth == 0) ? &followUp : nullptr);
					for (const auto &act : actions) {
						notes.push_back(u"✓ "_q + act);
					}
				}
				if (!notes.isEmpty()) {
					answer += u"\n\n"_q + notes.join(u"\n"_q);
				}
			}
			if (ok && depth == 0 && !followUp.isEmpty() && *ctrlAlive) {
				// Auto-feed read chat history back to AI for final answer!
				Chat().liveContext = BuildDialogsContext(controller) + followUp;
				Chat().partial = u"Анализирую сообщения чата..."_q;
				Updates().fire({});
				(*runTurn)(1);
				return;
			}
			*runTurn = nullptr;
			Chat().waiting = false;
			Chat().partial = QString();
			Chat().history.push_back({
				.error = !ok,
				.text = answer,
				.date = base::unixtime::now(),
			});
			SaveHistory();
			BoundHistory();
			Updates().fire({});
		}, [=](QString partial) {
			Chat().partial = partial;
			const auto now = crl::now();
			if (now - Chat().lastPartialUpdate >= 50) {
				Chat().lastPartialUpdate = now;
				Updates().fire({});
			}
		});
	};
	(*runTurn)(0);
	return true;
}

void ShowAiChat(not_null<Window::SessionController*> controller) {
	Exd::ShowAiChatSection(controller);
}

} // namespace Extera
