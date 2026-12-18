#include "extera/maw_bass_sounds.h"

#include "extera/extera_config.h"
#include "media/audio/media_audio.h"
#include "media/audio/media_audio_track.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QObject>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <array>
#include <memory>

namespace Maw::Bass {
namespace {

constexpr auto kSoundCount = 6;

constexpr std::array<const char *, kSoundCount> kResourcePaths = {
	":/sounds/maw_bass_scroll.mp3",
	":/sounds/maw_bass_click.mp3",
	":/sounds/maw_bass_send.mp3",
	":/sounds/maw_bass_switch.mp3",
	":/sounds/maw_bass_open.mp3",
	":/sounds/maw_bass_back.mp3",
};

constexpr std::array<crl::time, kSoundCount> kThrottleMs = {
	65,  // Scroll: smooth bass vibration cadence
	45,  // Click: deduplicate bubbling
	120, // Send
	120, // Switch
	120, // Open
	90,  // Back
};

// Relative gain multiplier per sound so scroll/click stay subtle and switch/send feel rich.
constexpr std::array<float64, kSoundCount> kRelativeGain = {
	0.52, // Scroll
	0.75, // Click
	0.95, // Send
	1.00, // Switch
	0.85, // Open
	0.75, // Back
};

class EventFilter final : public QObject {
public:
	explicit EventFilter(QObject *parent = nullptr) : QObject(parent) {
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override {
		if (!Extera::Bool(u"maw_bass_sounds"_q)) {
			return false;
		}
		if (!watched || !watched->isWidgetType()) {
			return QObject::eventFilter(watched, event);
		}
		const auto type = event->type();
		if (type == QEvent::Wheel) {
			const auto *we = static_cast<QWheelEvent *>(event);
			if (!we->angleDelta().isNull() || !we->pixelDelta().isNull()) {
				Play(Sound::Scroll);
			}
		} else if (type == QEvent::MouseButtonPress) {
			const auto *me = static_cast<QMouseEvent *>(event);
			if (me->button() == Qt::LeftButton) {
				const auto *w = static_cast<const QWidget *>(watched);
				if (w->isEnabled()
					&& (w->cursor().shape() == Qt::PointingHandCursor
						|| qobject_cast<const QAbstractButton *>(w))) {
					Play(Sound::Click);
				}
			}
		} else if (type == QEvent::KeyPress) {
			const auto *ke = static_cast<QKeyEvent *>(event);
			if (ke->key() == Qt::Key_Escape && !ke->isAutoRepeat()) {
				Play(Sound::Back);
			}
		}
		return QObject::eventFilter(watched, event);
	}
};

struct State {
	bool initialized = false;
	std::unique_ptr<EventFilter> filter;
	std::array<std::unique_ptr<Media::Audio::Track>, kSoundCount> tracks;
	std::array<crl::time, kSoundCount> lastPlayedAt = {};
};

State &GetState() {
	static State state;
	return state;
}

bool IsEnabled() {
	return Extera::Bool(u"maw_bass_sounds"_q);
}

bool IsSoundEnabled(Sound sound) {
	switch (sound) {
	case Sound::Scroll: return Extera::Bool(u"maw_bass_sound_scroll"_q);
	case Sound::Click: return Extera::Bool(u"maw_bass_sound_click"_q);
	case Sound::Send: return Extera::Bool(u"maw_bass_sound_send"_q);
	case Sound::Switch: return Extera::Bool(u"maw_bass_sound_switch"_q);
	case Sound::Open: return Extera::Bool(u"maw_bass_sound_open"_q);
	case Sound::Back: return Extera::Bool(u"maw_bass_sound_back"_q);
	}
	return true;
}

float64 CurrentVolume(Sound sound) {
	const auto idx = static_cast<size_t>(sound);
	const auto pct = std::clamp(Extera::Int(u"maw_bass_volume"_q), 0, 100);
	if (pct <= 0) {
		return 0.0;
	}
	return std::clamp((pct / 100.0) * kRelativeGain[idx], 0.01, 1.0);
}

} // namespace

void Init() {
	auto &state = GetState();
	if (state.initialized) {
		return;
	}
	state.initialized = true;
	if (const auto app = QCoreApplication::instance()) {
		state.filter = std::make_unique<EventFilter>();
		app->installEventFilter(state.filter.get());
	}
}

void Shutdown() {
	auto &state = GetState();
	if (!state.initialized) {
		return;
	}
	state.initialized = false;
	if (state.filter) {
		if (const auto app = QCoreApplication::instance()) {
			app->removeEventFilter(state.filter.get());
		}
		state.filter.reset();
	}
	for (auto &track : state.tracks) {
		track.reset();
	}
}

void Play(Sound sound) {
	auto &state = GetState();
	if (!state.initialized || !IsEnabled() || !IsSoundEnabled(sound)) {
		return;
	}
	const auto idx = static_cast<size_t>(sound);
	if (idx >= kSoundCount) {
		return;
	}
	const auto vol = CurrentVolume(sound);
	if (vol <= 0.0) {
		return;
	}
	const auto now = crl::now();
	if (state.lastPlayedAt[idx] > 0
		&& (now - state.lastPlayedAt[idx]) < kThrottleMs[idx]) {
		return;
	}
	state.lastPlayedAt[idx] = now;

	auto &track = state.tracks[idx];
	if (!track) {
		track = Media::Audio::Current().createTrack();
		track->fillFromFile(QString::fromLatin1(kResourcePaths[idx]));
	}
	if (!track->failed()) {
		track->playOnce(vol);
	}
}

} // namespace Maw::Bass
