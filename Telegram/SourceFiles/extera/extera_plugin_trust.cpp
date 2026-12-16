#include "extera/extera_plugin_trust.h"

#include "apiwrap.h"
#include "base/timer.h"
#include "extera/extera_badges.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "mtproto/facade.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>

namespace Extera::PluginTrust {
namespace {

constexpr auto kChunk = 512 * 1024;
constexpr auto kMaxSize = int64(8 * 1024 * 1024);
constexpr auto kMaxCandidates = 16;
constexpr auto kVerifyTimeout = 30 * crl::time(1000);
constexpr auto kForwardTimeout = 20 * crl::time(1000);

struct Verification {
	Main::Session *session = nullptr;
	QString hash;
	QString name;
	int64 size = 0;
	int pending = 0;
	bool finished = false;
	Fn<void(bool)> done;
	base::flat_set<DocumentId> checked;
	std::vector<mtpRequestId> requestIds;
	std::unique_ptr<base::Timer> timeout;
};

void CancelRequests(const std::shared_ptr<Verification> &state) {
	if (state->timeout) {
		state->timeout->cancel();
		state->timeout.reset();
	}
	if (const auto session = state->session) {
		auto ids = base::take(state->requestIds);
		for (const auto id : ids) {
			if (id) {
				session->api().request(id).cancel();
			}
		}
	} else {
		state->requestIds.clear();
	}
}

void Finish(const std::shared_ptr<Verification> &state, bool result) {
	if (state->finished) {
		return;
	}
	if (result || state->pending <= 0) {
		state->finished = true;
		CancelRequests(state);
		if (const auto done = base::take(state->done)) {
			done(result);
		}
	}
}

void ForceFinish(const std::shared_ptr<Verification> &state, bool result) {
	if (state->finished) {
		return;
	}
	state->finished = true;
	CancelRequests(state);
	if (const auto done = base::take(state->done)) {
		done(result);
	}
}

void Release(const std::shared_ptr<Verification> &state) {
	if (state->finished) {
		return;
	}
	--state->pending;
	Finish(state, false);
}

void Download(
		not_null<Main::Session*> session,
		const std::shared_ptr<Verification> &state,
		not_null<DocumentData*> document,
		int64 offset,
		QByteArray collected,
		Fn<void(QByteArray)> done) {
	if (state->finished || !state->session) {
		done(QByteArray());
		return;
	}
	auto location = MTPInputFileLocation();
	document->mtpInput().match([&](const MTPDinputDocument &data) {
		location = MTP_inputDocumentFileLocation(
			data.vid(),
			data.vaccess_hash(),
			data.vfile_reference(),
			MTP_string());
	}, [&](const MTPDinputDocumentEmpty &) {
	});
	if (location.type() != mtpc_inputDocumentFileLocation) {
		done(QByteArray());
		return;
	}
	const auto reqId = session->api().request(MTPupload_GetFile(
		MTP_flags(0),
		location,
		MTP_long(offset),
		MTP_int(kChunk)
	)).done([=](const MTPupload_File &result) mutable {
		if (state->finished || !state->session) {
			done(QByteArray());
			return;
		}
		auto part = QByteArray();
		auto cdnRedirect = false;
		result.match([&](const MTPDupload_file &data) {
			part = qba(data.vbytes());
		}, [&](const MTPDupload_fileCdnRedirect &) {
			cdnRedirect = true;
		});
		if (cdnRedirect) {
			done(QByteArray());
			return;
		}
		collected.append(part);
		if (collected.size() > state->size || collected.size() > kMaxSize) {
			done(QByteArray());
			return;
		}
		if (part.size() == kChunk) {
			if (collected.size() >= kMaxSize) {
				done(QByteArray());
				return;
			}
			Download(session, state, document, offset + kChunk, std::move(collected), std::move(done));
		} else {
			done(std::move(collected));
		}
	}).fail([=] {
		done(QByteArray());
	}).toDC(MTP::downloadDcId(document->exdDcId(), 0)).send();
	state->requestIds.push_back(reqId);
}

void CheckCandidate(
		not_null<Main::Session*> session,
		const std::shared_ptr<Verification> &state,
		not_null<DocumentData*> document) {
	if (state->finished
		|| !state->session
		|| int(state->checked.size()) >= kMaxCandidates
		|| state->checked.contains(document->id)
		|| document->size != state->size) {
		return;
	}
	state->checked.emplace(document->id);
	++state->pending;
	Download(session, state, document, 0, QByteArray(), [=](QByteArray bytes) {
		if (state->finished) {
			return;
		}
		const auto hash = QString::fromLatin1(QCryptographicHash::hash(
			bytes,
			QCryptographicHash::Sha256).toHex());
		if (!bytes.isEmpty() && bytes.size() == state->size && hash == state->hash) {
			Finish(state, true);
		} else {
			Release(state);
		}
	});
}

void Search(
		not_null<Main::Session*> session,
		const std::shared_ptr<Verification> &state,
		not_null<ChannelData*> channel,
		const QString &query) {
	if (state->finished || !state->session) {
		return;
	}
	using Flag = MTPmessages_Search::Flag;
	++state->pending;
	const auto reqId = session->api().request(MTPmessages_Search(
		MTP_flags(Flag(0)),
		channel->input(),
		MTP_string(query),
		MTP_inputPeerEmpty(),
		MTPInputPeer(),
		MTPVector<MTPReaction>(),
		MTPint(),
		MTP_inputMessagesFilterDocument(),
		MTP_int(0),
		MTP_int(0),
		MTP_int(0),
		MTP_int(0),
		MTP_int(100),
		MTP_int(0),
		MTP_int(0),
		MTP_long(0)
	)).done([=](const MTPmessages_Messages &result) {
		if (state->finished || !state->session) {
			return;
		}
		const auto owner = &session->data();
		result.match([](const MTPDmessages_messagesNotModified &) {
		}, [&](const auto &data) {
			owner->processUsers(data.vusers());
			owner->processChats(data.vchats());
			for (const auto &message : data.vmessages().v) {
				if (state->finished) {
					break;
				}
				message.match([&](const MTPDmessage &data) {
					const auto media = data.vmedia();
					if (!media) {
						return;
					}
					media->match([&](const MTPDmessageMediaDocument &data) {
						if (const auto document = data.vdocument()) {
							CheckCandidate(
								session,
								state,
								owner->processDocument(*document));
						}
					}, [](const auto &) {
					});
				}, [](const auto &) {
				});
			}
		});
		Release(state);
	}).fail([=] {
		Release(state);
	}).send();
	state->requestIds.push_back(reqId);
}

} // namespace

std::vector<Source> Sources() {
	auto result = std::vector<Source>{
		{ .id = 2189715950ULL, .username = u"exteraPluginsSup"_q },
		{ .id = 3914431400ULL, .username = u"MawGramPlugins"_q },
	};
	if (const auto remote = Extera::TrustedSources()) {
		for (const auto &source : *remote) {
			const auto exists = ranges::contains(
				result,
				source.id,
				&Source::id);
			if (!exists) {
				result.push_back({
					.id = source.id,
					.username = source.username,
				});
			}
		}
	}
	return result;
}

std::vector<uint64> TrustedChannels() {
	auto result = std::vector<uint64>();
	for (const auto &source : Sources()) {
		result.push_back(source.id);
	}
	return result;
}

DocumentId TrustedEmoji() {
	return Extera::BadgeTypeEmoji(u"trusted"_q);
}

bool IsTrustedChannel(not_null<PeerData*> peer) {
	if (!peer->isChannel()) {
		return false;
	}
	const auto bare = uint64(peerToChannel(peer->id).bare);
	return ranges::contains(TrustedChannels(), bare);
}

QString Sha256(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return QString();
	}
	auto hash = QCryptographicHash(QCryptographicHash::Sha256);
	if (!hash.addData(&file)) {
		return QString();
	}
	return QString::fromLatin1(hash.result().toHex());
}

void Verify(
		not_null<Main::Session*> session,
		const QString &path,
		Fn<void(bool)> done) {
	const auto info = QFileInfo(path);
	const auto state = std::make_shared<Verification>();
	state->session = session.get();
	state->hash = Sha256(path);
	state->name = info.fileName();
	state->size = info.size();
	state->done = std::move(done);
	if (state->hash.isEmpty() || state->size <= 0 || state->size > kMaxSize) {
		Finish(state, false);
		return;
	}
	if (Extera::IsTrustedHash(state->hash)) {
		Finish(state, true);
		return;
	}
	const auto weakState = std::weak_ptr<Verification>(state);
	session->lifetime().add([weakState] {
		if (const auto locked = weakState.lock()) {
			locked->session = nullptr;
			ForceFinish(locked, false);
		}
	});
	state->timeout = std::make_unique<base::Timer>([weakState] {
		if (const auto locked = weakState.lock()) {
			ForceFinish(locked, false);
		}
	});
	state->timeout->callOnce(kVerifyTimeout);

	++state->pending;
	const auto query = info.completeBaseName();
	for (const auto &source : Sources()) {
		const auto id = ChannelId(source.id);
		if (const auto channel = session->data().channelLoaded(id)) {
			Search(session, state, channel, query);
			Search(session, state, channel, QString());
		} else if (!source.username.isEmpty()) {
			++state->pending;
			const auto reqId = session->api().request(MTPcontacts_ResolveUsername(
				MTP_flags(0),
				MTP_string(source.username),
				MTP_string()
			)).done([=](const MTPcontacts_ResolvedPeer &result) {
				if (state->finished || !state->session) {
					return;
				}
				session->data().processUsers(result.data().vusers());
				session->data().processChats(result.data().vchats());
				if (const auto channel = session->data().channelLoaded(id)) {
					Search(session, state, channel, query);
					Search(session, state, channel, QString());
				}
				Release(state);
			}).fail([=] {
				Release(state);
			}).send();
			state->requestIds.push_back(reqId);
		}
	}
	Release(state);
}

void VerifyForward(
		not_null<Main::Session*> session,
		not_null<ChannelData*> channel,
		MsgId id,
		DocumentId document,
		Fn<void(bool)> done) {
	struct ForwardState {
		Main::Session *session = nullptr;
		bool finished = false;
		mtpRequestId reqId = 0;
		Fn<void(bool)> done;
		std::unique_ptr<base::Timer> timeout;
	};
	const auto state = std::make_shared<ForwardState>();
	state->session = session.get();
	state->done = std::move(done);
	const auto finish = [](const std::shared_ptr<ForwardState> &s, bool found) {
		if (s->finished) {
			return;
		}
		s->finished = true;
		if (s->timeout) {
			s->timeout->cancel();
			s->timeout.reset();
		}
		if (s->session && s->reqId) {
			s->session->api().request(s->reqId).cancel();
			s->reqId = 0;
		}
		if (const auto cb = base::take(s->done)) {
			cb(found);
		}
	};
	const auto weakState = std::weak_ptr<ForwardState>(state);
	session->lifetime().add([weakState, finish] {
		if (const auto locked = weakState.lock()) {
			locked->session = nullptr;
			locked->reqId = 0;
			finish(locked, false);
		}
	});
	state->timeout = std::make_unique<base::Timer>([weakState, finish] {
		if (const auto locked = weakState.lock()) {
			finish(locked, false);
		}
	});
	state->timeout->callOnce(kForwardTimeout);

	state->reqId = session->api().request(MTPchannels_GetMessages(
		channel->inputChannel(),
		MTP_vector<MTPInputMessage>(
			1,
			MTP_inputMessageID(MTP_int(id.bare)))
	)).done([=](const MTPmessages_Messages &result) {
		if (state->finished) {
			return;
		}
		state->reqId = 0;
		auto found = false;
		result.match([](const MTPDmessages_messagesNotModified &) {
		}, [&](const auto &data) {
			for (const auto &message : data.vmessages().v) {
				message.match([&](const MTPDmessage &data) {
					const auto media = data.vmedia();
					if (!media) {
						return;
					}
					media->match([&](const MTPDmessageMediaDocument &data) {
						if (const auto original = data.vdocument()) {
							original->match([&](const MTPDdocument &data) {
								found = (DocumentId(data.vid().v) == document);
							}, [](const auto &) {
							});
						}
					}, [](const auto &) {
					});
				}, [](const auto &) {
				});
			}
		});
		finish(state, found);
	}).fail([=] {
		state->reqId = 0;
		finish(state, false);
	}).send();
}

} // namespace Extera::PluginTrust
