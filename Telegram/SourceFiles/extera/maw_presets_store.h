#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QStringList>

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::Presets {

struct SanitizeResult {
	QJsonObject safe;
	QStringList blockedKeys;
	QStringList invalidKeys;
	int changedCount = 0;
};

[[nodiscard]] SanitizeResult Sanitize(const QJsonObject &raw);
[[nodiscard]] QJsonObject ExportCurrentSafe();
[[nodiscard]] QStringList DescribeChanges(const QJsonObject &safe);
[[nodiscard]] QString AllowedKeysSchemaForAi();

bool ApplySafe(const QJsonObject &safe, bool createBackup = true);
[[nodiscard]] bool HasBackup();
bool RestoreBackup();

void ShowStore(not_null<Window::SessionController*> controller);
void ShowImportFileDialog(not_null<Window::SessionController*> controller);
void ShowExportPresetBox(not_null<Window::SessionController*> controller);

} // namespace Maw::Presets
