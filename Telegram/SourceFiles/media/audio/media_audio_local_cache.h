/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Media::Audio {

struct LocalSound {
    DocumentId id = 0;
    QByteArray wav;

    explicit operator bool() const {
        return !wav.isEmpty();
    }
};

class LocalCache final {
public:
    [[nodiscard]] LocalSound sound(
        DocumentId id,
        Fn<QByteArray()> resolveOriginalBytes,
        Fn<QByteArray()> fallbackOriginalBytes);

    // M4 (F27): keep the decoded WAV map bounded. Entries are evicted in
    // least-recently-used order, so the currently used ringtone survives.
    void trim();

private:
    static constexpr auto kMaxCacheSize = 24;

    void touch(DocumentId id);

    base::flat_map<DocumentId, QByteArray> _cache;
    std::vector<DocumentId> _recent;

};

class LocalDiskCache final {
public:
    explicit LocalDiskCache(const QString &folder);

    [[nodiscard]] QString name(const LocalSound &sound);
    [[nodiscard]] QString path(const LocalSound &sound);

private:
    const QString _base;
	base::flat_map<DocumentId, QString> _paths;

};

} // namespace Media::Audio
