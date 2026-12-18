#include "extera/extera_update.h"
#include "core/application.h"
#include "extera/extera_config.h"
#include "extera/maw_optimization.h"
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QSaveFile>
#include <QtCore/QCryptographicHash>
#include <QtCore/QUuid>
#include <QtCore/QDateTime>

#include "base/timer.h"
#include "core/version.h"
#include "ui/basic_click_handlers.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Extera::Update {
namespace {

constexpr auto kExteraBase = "0.6.9.16";
constexpr auto kExteraBaseNumber = AppVersion;
constexpr auto kExteraBuild = 0;
constexpr auto kExteraSuffix = " beta";
constexpr auto kCheckInterval = 6 * 60 * 60 * crl::time(1000);
constexpr auto kFirstCheckDelay = 10 * crl::time(1000);
constexpr auto kNetworkTimeoutMs = 60000;
constexpr auto kMaxUpdateBytes = qint64(512) * 1024 * 1024;

struct State {
	QPointer<QNetworkReply> activeReply;
	rpl::variable<bool> available = false;
	QString version;
	QString url;
	QString assetUrl;
	QString assetName;
	QString assetDigest;
	bool assetIsPortable = false;
	QString downloaded;
	QString notes;
	QDateTime published;
	bool prerelease = false;
	bool newer = false;
	rpl::variable<float64> progress = -1.;
	bool downloading = false;
	bool installAfterDownload = false;
	rpl::variable<Stage> stage = Stage::Idle;
	QString lastError;
	std::unique_ptr<base::Timer> timer;
};

State &Instance() {
	static auto result = State();
	return result;
}

void SetStage(Stage stage) {
	auto &state = Instance();
	if (stage != Stage::Failed) {
		state.lastError = QString();
	}
	state.stage = stage;
}

void Fail(const QString &reason) {
	auto &state = Instance();
	state.downloading = false;
	state.installAfterDownload = false;
	state.progress = -1.;
	state.lastError = reason;
	state.stage = Stage::Failed;
}

[[nodiscard]] bool IsValidSha256(const QString &value) {
	if (value.size() != 64) {
		return false;
	}
	for (const auto ch : value) {
		const auto u = ch.unicode();
		const auto isDigit = (u >= '0' && u <= '9');
		const auto isHex = (u >= 'a' && u <= 'f');
		if (!isDigit && !isHex) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] std::vector<int> Parse(QString version) {
	if (version.startsWith('v') || version.startsWith('V')) {
		version = version.mid(1);
	}
	auto result = std::vector<int>();
	for (const auto &part : version.split('.')) {
		auto digits = QString();
		for (const auto ch : part) {
			if (!ch.isDigit()) {
				break;
			}
			digits += ch;
		}
		result.push_back(digits.toInt());
	}
	while (result.size() < 4) {
		result.push_back(0);
	}
	return result;
}

[[nodiscard]] std::vector<int> Current() {
	return Parse(QString::fromLatin1(kExteraBase));
}

[[nodiscard]] QString FileDigest(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return QString();
	}
	auto hash = QCryptographicHash(QCryptographicHash::Sha256);
	if (!hash.addData(&file)) {
		return QString();
	}
	return QString::fromLatin1(hash.result().toHex()).toLower();
}

[[nodiscard]] QString EscapePsSingleQuoted(QString value) {
	return value.replace('\'', u"''"_q);
}

[[nodiscard]] QString AppliedMarkerPath() {
	return QCoreApplication::applicationDirPath() + u"/.maw_update_applied"_q;
}

[[nodiscard]] QString PendingSetupMarkerPath() {
	return QCoreApplication::applicationDirPath() + u"/.maw_update_pending_setup"_q;
}

[[nodiscard]] QString FailedMarkerPath() {
	return QCoreApplication::applicationDirPath() + u"/.maw_update_failed"_q;
}

[[nodiscard]] QJsonObject ReadJsonObjectStrippingBom(QFile &file) {
	auto raw = file.readAll();
	if (raw.startsWith("\xEF\xBB\xBF")) {
		raw.remove(0, 3);
	}
	return QJsonDocument::fromJson(raw).object();
}

void ConsumePendingUpdateMarkers() {
	const auto appliedPath = AppliedMarkerPath();
	if (QFile::exists(appliedPath)) {
		auto file = QFile(appliedPath);
		if (file.open(QIODevice::ReadOnly)) {
			const auto obj = ReadJsonObjectStrippingBom(file);
			file.close();
			const auto tag = obj.value(u"tag"_q).toString().trimmed();
			if (!tag.isEmpty()) {
				Extera::Config::Instance().setString(u"maw_installed_tag"_q, tag);
				Extera::Config::Instance().saveNow();
			}
		}
		QFile::remove(appliedPath);
	}

	const auto pendingSetupPath = PendingSetupMarkerPath();
	if (QFile::exists(pendingSetupPath)) {
		auto file = QFile(pendingSetupPath);
		if (file.open(QIODevice::ReadOnly)) {
			const auto obj = ReadJsonObjectStrippingBom(file);
			file.close();
			const auto tag = obj.value(u"tag"_q).toString().trimmed();
			const auto prevHash = obj.value(u"exe_sha256"_q).toString().trimmed();
			const auto curHash = FileDigest(QCoreApplication::applicationFilePath());
			if (!tag.isEmpty() && !prevHash.isEmpty() && !curHash.isEmpty() && curHash != prevHash) {
				Extera::Config::Instance().setString(u"maw_installed_tag"_q, tag);
				Extera::Config::Instance().saveNow();
			} else if (!tag.isEmpty()) {
				Fail(u"Установщик не обновил ByAzen до %1. Попробуйте установить обновление ещё раз."_q.arg(tag));
			}
		}
		QFile::remove(pendingSetupPath);
	}

	// Written by apply_update.ps1 when the portable update failed and
	// the previous version was restored.
	const auto failedPath = FailedMarkerPath();
	if (QFile::exists(failedPath)) {
		auto file = QFile(failedPath);
		if (file.open(QIODevice::ReadOnly)) {
			const auto obj = ReadJsonObjectStrippingBom(file);
			file.close();
			const auto tag = obj.value(u"tag"_q).toString().trimmed();
			const auto error = obj.value(u"error"_q).toString().trimmed();
			Fail(u"Обновление %1 не установлено, восстановлена предыдущая версия.%2"_q.arg(
					tag,
					error.isEmpty() ? QString() : (u"\n"_q + error.left(300))));
		}
		QFile::remove(failedPath);
	}
}

bool WritePendingSetupMarker(const QString &tag) {
	const auto exeHash = FileDigest(QCoreApplication::applicationFilePath());
	if (exeHash.isEmpty() || tag.isEmpty()) {
		return false;
	}
	QSaveFile file(PendingSetupMarkerPath());
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	const auto payload = QJsonDocument(QJsonObject{
		{ u"tag"_q, tag },
		{ u"exe_sha256"_q, exeHash },
	}).toJson(QJsonDocument::Compact);
	if (file.write(payload) != payload.size()) {
		file.cancelWriting();
		return false;
	}
	return file.commit();
}

bool LaunchPortableUpdater(
		const QString &zipPath,
		const QString &expectedSha256,
		const QString &targetTag) {
	if (!IsValidSha256(expectedSha256) || targetTag.isEmpty()) {
		return false;
	}
#ifdef Q_OS_LINUX
	const auto installDir = QCoreApplication::applicationDirPath();
	if (!QFileInfo(installDir).isWritable()) {
		OpenRelease();
		return false;
	}
	const auto info = QFileInfo(zipPath);
	const auto tempRoot = info.absolutePath();
	const auto extractDir = tempRoot + u"/extracted"_q;
	const auto exePath = QCoreApplication::applicationFilePath();
	const auto markerPath = AppliedMarkerPath();
	const auto failedMarkerPath = FailedMarkerPath();
	const auto pid = QCoreApplication::applicationPid();
	const auto scriptPath = tempRoot + u"/apply_update.sh"_q;
	const auto sq = [](QString v) {
		return v.replace(u"'"_q, u"'\\''"_q);
	};
	const auto script = QString::fromUtf8(
		"#!/bin/sh\n"
		"set -eu\n"
		"APP_PID=%1\n"
		"TAR_PATH='%2'\n"
		"EXTRACT_DIR='%3'\n"
		"INSTALL_DIR='%4'\n"
		"EXE_PATH='%5'\n"
		"EXPECTED_SHA='%6'\n"
		"TARGET_TAG='%7'\n"
		"MARKER_PATH='%8'\n"
		"FAILED_PATH='%9'\n"
		"TEMP_ROOT='%10'\n"
		"i=0\n"
		"while kill -0 \"$APP_PID\" 2>/dev/null && [ $i -lt 120 ]; do\n"
		"  sleep 0.5\n"
		"  i=$((i + 1))\n"
		"done\n"
		"if command -v sha256sum >/dev/null 2>&1; then\n"
		"  ACTUAL_SHA=$(sha256sum \"$TAR_PATH\" | cut -d ' ' -f 1)\n"
		"  if [ \"$ACTUAL_SHA\" != \"$EXPECTED_SHA\" ]; then\n"
		"    printf '{\"tag\":\"%s\",\"error\":\"SHA-256 mismatch\"}' \"$TARGET_TAG\" > \"$FAILED_PATH\"\n"
		"    exit 1\n"
		"  fi\n"
		"fi\n"
		"rm -rf \"$EXTRACT_DIR\"\n"
		"mkdir -p \"$EXTRACT_DIR\"\n"
		"tar -xzf \"$TAR_PATH\" -C \"$EXTRACT_DIR\"\n"
		"SRC=\"$EXTRACT_DIR\"\n"
		"if [ -d \"$EXTRACT_DIR/ByAzen\" ]; then SRC=\"$EXTRACT_DIR/ByAzen\"; fi\n"
		"for item in \"$SRC\"/*; do\n"
		"  base=$(basename \"$item\")\n"
		"  case \"$base\" in\n"
		"    tdata|extera_config.json|log.txt|DebugLogs|exd_crashes|plugins) continue ;;\n"
		"  esac\n"
		"  cp -a \"$item\" \"$INSTALL_DIR/\"\n"
		"done\n"
		"printf '{\"tag\":\"%s\"}' \"$TARGET_TAG\" > \"$MARKER_PATH\"\n"
		"nohup \"$EXE_PATH\" >/dev/null 2>&1 &\n"
		"rm -rf \"$TEMP_ROOT\" || true\n")
		.arg(pid)
		.arg(sq(zipPath))
		.arg(sq(extractDir))
		.arg(sq(installDir))
		.arg(sq(exePath))
		.arg(sq(expectedSha256))
		.arg(sq(targetTag))
		.arg(sq(markerPath))
		.arg(sq(failedMarkerPath))
		.arg(sq(tempRoot));
	QFile f(scriptPath);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	f.write(script.toUtf8());
	f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
	f.close();
	return QProcess::startDetached(u"/bin/sh"_q, { scriptPath });
#else
	const auto info = QFileInfo(zipPath);
	const auto tempRoot = QDir::toNativeSeparators(info.absolutePath());
	const auto extractDir = QDir::toNativeSeparators(
		info.absolutePath() + u"/extracted"_q);
	const auto backupDir = QDir::toNativeSeparators(
		info.absolutePath() + u"/backup"_q);
	const auto installDir = QDir::toNativeSeparators(
		QCoreApplication::applicationDirPath());
	const auto exePath = QDir::toNativeSeparators(
		QCoreApplication::applicationFilePath());
	const auto exeName = QFileInfo(exePath).fileName();
	const auto markerPath = QDir::toNativeSeparators(AppliedMarkerPath());
	const auto failedMarkerPath = QDir::toNativeSeparators(FailedMarkerPath());
	const auto pid = QCoreApplication::applicationPid();

	const auto scriptPath = info.absolutePath() + u"/apply_update.ps1"_q;
	const auto script = QString::fromUtf8(
		"$ErrorActionPreference = 'Stop'\r\n"
		"$AppPid = %1\r\n"
		"$ZipPath = '%2'\r\n"
		"$ExtractDir = '%3'\r\n"
		"$BackupDir = '%4'\r\n"
		"$InstallDir = '%5'\r\n"
		"$ExePath = '%6'\r\n"
		"$ExeName = '%7'\r\n"
		"$TempRoot = '%8'\r\n"
		"$ExpectedSha256 = '%9'\r\n"
		"$TargetTag = '%10'\r\n"
		"$MarkerPath = '%11'\r\n"
		"$FailedMarkerPath = '%12'\r\n"
		"$ErrorLog = Join-Path $TempRoot 'update_error.log'\r\n"
		"\r\n"
		"function Write-Log([string]$Msg) {\r\n"
		"    try { Add-Content -LiteralPath $ErrorLog -Value (\"[$(Get-Date -Format o)] $Msg\") -Encoding UTF8 } catch {}\r\n"
		"}\r\n"
		"\r\n"
		"function Write-FailedMarker([string]$Reason) {\r\n"
		"    try {\r\n"
		"        $json = ConvertTo-Json @{ tag = $TargetTag; error = $Reason; log = $ErrorLog } -Compress\r\n"
		"        [System.IO.File]::WriteAllText($FailedMarkerPath, $json, (New-Object System.Text.UTF8Encoding($false)))\r\n"
		"    } catch { Write-Log \"Failed to write failure marker: $_\" }\r\n"
		"}\r\n"
		"\r\n"
		"function Get-Sha256([string]$Path) {\r\n"
		"    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()\r\n"
		"}\r\n"
		"\r\n"
		"function Copy-WithRetry([string]$Src, [string]$Dst) {\r\n"
		"    $dir = Split-Path -Parent $Dst\r\n"
		"    if ($dir -and -not (Test-Path -LiteralPath $dir)) {\r\n"
		"        New-Item -ItemType Directory -Path $dir -Force | Out-Null\r\n"
		"    }\r\n"
		"    $lastErr = $null\r\n"
		"    for ($attempt = 0; $attempt -lt 8; $attempt++) {\r\n"
		"        try {\r\n"
		"            Copy-Item -LiteralPath $Src -Destination $Dst -Force\r\n"
		"            return\r\n"
		"        } catch {\r\n"
		"            $lastErr = $_\r\n"
		"            Start-Sleep -Milliseconds 350\r\n"
		"        }\r\n"
		"    }\r\n"
		"    throw \"Failed to copy '$Src' to '$Dst' after retries: $lastErr\"\r\n"
		"}\r\n"
		"\r\n"
		"try { Wait-Process -Id $AppPid -Timeout 60 -ErrorAction SilentlyContinue } catch {}\r\n"
		"if (Get-Process -Id $AppPid -ErrorAction SilentlyContinue) {\r\n"
		"    Write-Log 'Application process did not exit in time; aborting update.'\r\n"
		"    Write-FailedMarker 'ByAzen did not close in time, files were not touched.'\r\n"
		"    exit 1\r\n"
		"}\r\n"
		"Start-Sleep -Milliseconds 450\r\n"
		"\r\n"
		"$BackedUp = New-Object System.Collections.Generic.List[object]\r\n"
		"$Created = New-Object System.Collections.Generic.List[string]\r\n"
		"$UpdateSucceeded = $false\r\n"
		"\r\n"
		"function Restore-Backup {\r\n"
		"    for ($i = $BackedUp.Count - 1; $i -ge 0; $i--) {\r\n"
		"        try { Copy-WithRetry $BackedUp[$i].Bak $BackedUp[$i].Dst } catch { Write-Log \"Rollback restore failed for $($BackedUp[$i].Dst): $_\" }\r\n"
		"    }\r\n"
		"    for ($i = $Created.Count - 1; $i -ge 0; $i--) {\r\n"
		"        try { if (Test-Path -LiteralPath $Created[$i]) { Remove-Item -LiteralPath $Created[$i] -Force } } catch {}\r\n"
		"    }\r\n"
		"    try { if (Test-Path -LiteralPath $MarkerPath) { Remove-Item -LiteralPath $MarkerPath -Force } } catch {}\r\n"
		"}\r\n"
		"\r\n"
		"try {\r\n"
		"    if (-not (Test-Path -LiteralPath $ZipPath)) {\r\n"
		"        throw 'Update archive not found.'\r\n"
		"    }\r\n"
		"    $actualZipHash = Get-Sha256 $ZipPath\r\n"
		"    if ($actualZipHash -ne $ExpectedSha256) {\r\n"
		"        throw \"Archive SHA-256 mismatch: expected $ExpectedSha256, got $actualZipHash\"\r\n"
		"    }\r\n"
		"\r\n"
		"    Add-Type -AssemblyName System.IO.Compression.FileSystem\r\n"
		"    if (Test-Path -LiteralPath $ExtractDir) { Remove-Item -Recurse -Force -LiteralPath $ExtractDir }\r\n"
		"    if (Test-Path -LiteralPath $BackupDir) { Remove-Item -Recurse -Force -LiteralPath $BackupDir }\r\n"
		"    New-Item -ItemType Directory -Path $ExtractDir -Force | Out-Null\r\n"
		"    New-Item -ItemType Directory -Path $BackupDir -Force | Out-Null\r\n"
		"\r\n"
		"    $fullExtractRoot = [System.IO.Path]::GetFullPath($ExtractDir).TrimEnd('\\') + '\\'\r\n"
		"    $archive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)\r\n"
		"    try {\r\n"
		"        foreach ($entry in $archive.Entries) {\r\n"
		"            $destPath = [System.IO.Path]::GetFullPath((Join-Path $ExtractDir $entry.FullName))\r\n"
		"            if (-not $destPath.StartsWith($fullExtractRoot, [System.StringComparison]::OrdinalIgnoreCase)) {\r\n"
		"                throw \"Unsafe archive entry path: $($entry.FullName)\"\r\n"
		"            }\r\n"
		"            if ([string]::IsNullOrEmpty($entry.Name)) {\r\n"
		"                New-Item -ItemType Directory -Path $destPath -Force | Out-Null\r\n"
		"            } else {\r\n"
		"                $parentDir = Split-Path -Parent $destPath\r\n"
		"                if ($parentDir -and -not (Test-Path -LiteralPath $parentDir)) {\r\n"
		"                    New-Item -ItemType Directory -Path $parentDir -Force | Out-Null\r\n"
		"                }\r\n"
		"                [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $destPath, $true)\r\n"
		"            }\r\n"
		"        }\r\n"
		"    } finally {\r\n"
		"        $archive.Dispose()\r\n"
		"    }\r\n"
		"\r\n"
		"    $SourceRoot = $ExtractDir\r\n"
		"    $TopItems = @(Get-ChildItem -LiteralPath $ExtractDir)\r\n"
		"    if ($TopItems.Count -eq 1 -and $TopItems[0].PSIsContainer) {\r\n"
		"        $SourceRoot = $TopItems[0].FullName\r\n"
		"    }\r\n"
		"\r\n"
		"    $SkipTop = @('tdata', 'extera_config.json', 'log.txt', 'DebugLogs', 'exd_crashes', 'plugins', 'unins000.exe', 'unins000.dat', '.maw_update_applied', '.maw_update_pending_setup', '.maw_update_failed')\r\n"
		"    $FilesToCopy = @()\r\n"
		"    $FoundExe = $null\r\n"
		"    $fullInstallRoot = [System.IO.Path]::GetFullPath($InstallDir).TrimEnd('\\') + '\\'\r\n"
		"    foreach ($item in (Get-ChildItem -LiteralPath $SourceRoot -Recurse -File)) {\r\n"
		"        $rel = $item.FullName.Substring($SourceRoot.Length).TrimStart('\\', '/')\r\n"
		"        $first = ($rel -split '[\\\\/]')[0]\r\n"
		"        if ($SkipTop -contains $first) { continue }\r\n"
		"        $dest = [System.IO.Path]::GetFullPath((Join-Path $InstallDir $rel))\r\n"
		"        if (-not $dest.StartsWith($fullInstallRoot, [System.StringComparison]::OrdinalIgnoreCase)) {\r\n"
		"            throw \"Destination path escapes install directory: $rel\"\r\n"
		"        }\r\n"
		"        $FilesToCopy += [PSCustomObject]@{ Src = $item.FullName; Dst = $dest; Rel = $rel; Name = $item.Name; Hash = (Get-Sha256 $item.FullName) }\r\n"
		"        if ($item.Name -ieq $ExeName) { $FoundExe = $dest }\r\n"
		"        elseif (-not $FoundExe -and ($item.Name -ieq 'ByAzen.exe' -or $item.Name -ieq 'ByAzen.exe')) { $FoundExe = $dest }\r\n"
		"    }\r\n"
		"    if ($FilesToCopy.Count -eq 0 -or -not $FoundExe) {\r\n"
		"        throw 'Update archive does not contain a valid application executable.'\r\n"
		"    }\r\n"
		"\r\n"
		"    foreach ($entry in $FilesToCopy) {\r\n"
		"        if (Test-Path -LiteralPath $entry.Dst) {\r\n"
		"            $bak = Join-Path $BackupDir $entry.Rel\r\n"
		"            Copy-WithRetry $entry.Dst $bak\r\n"
		"            $BackedUp.Add([PSCustomObject]@{ Bak = $bak; Dst = $entry.Dst })\r\n"
		"        } else {\r\n"
		"            $Created.Add($entry.Dst)\r\n"
		"        }\r\n"
		"        Copy-WithRetry $entry.Src $entry.Dst\r\n"
		"        if ((Get-Sha256 $entry.Dst) -ne $entry.Hash) {\r\n"
		"            throw \"Verification failed after copying $($entry.Rel)\"\r\n"
		"        }\r\n"
		"    }\r\n"
		"\r\n"
		"    if ($FoundExe -and ($FoundExe -ine $ExePath) -and (Test-Path -LiteralPath $FoundExe)) {\r\n"
		"        if (Test-Path -LiteralPath $ExePath) {\r\n"
		"            $bakExe = Join-Path $BackupDir '__orig_exe.bak'\r\n"
		"            Copy-WithRetry $ExePath $bakExe\r\n"
		"            $BackedUp.Add([PSCustomObject]@{ Bak = $bakExe; Dst = $ExePath })\r\n"
		"        } else {\r\n"
		"            $Created.Add($ExePath)\r\n"
		"        }\r\n"
		"        $srcHash = Get-Sha256 $FoundExe\r\n"
		"        Copy-WithRetry $FoundExe $ExePath\r\n"
		"        if ((Get-Sha256 $ExePath) -ne $srcHash) {\r\n"
		"            throw 'Verification failed after copying main executable.'\r\n"
		"        }\r\n"
		"    }\r\n"
		"\r\n"
		"    $markerTmp = $MarkerPath + '.tmp'\r\n"
		"    $markerJson = ConvertTo-Json @{ tag = $TargetTag } -Compress\r\n"
		"    [System.IO.File]::WriteAllText($markerTmp, $markerJson, (New-Object System.Text.UTF8Encoding($false)))\r\n"
		"    Move-Item -LiteralPath $markerTmp -Destination $MarkerPath -Force\r\n"
		"    $UpdateSucceeded = $true\r\n"
		"} catch {\r\n"
		"    Write-Log \"Update failed: $_\"\r\n"
		"    Restore-Backup\r\n"
		"    Write-FailedMarker \"$_\"\r\n"
		"}\r\n"
		"\r\n"
		"if ($UpdateSucceeded) {\r\n"
		"    $LaunchExe = if (Test-Path -LiteralPath $ExePath) { $ExePath } else { $FoundExe }\r\n"
		"    $Healthy = $false\r\n"
		"    try {\r\n"
		"        $proc = Start-Process -FilePath $LaunchExe -WorkingDirectory $InstallDir -PassThru\r\n"
		"        if (-not $proc.WaitForExit(8000)) {\r\n"
		"            $Healthy = $true\r\n"
		"        } elseif ($proc.ExitCode -eq 0) {\r\n"
		"            $Healthy = $true\r\n"
		"        } else {\r\n"
		"            Write-Log \"New version exited early with code $($proc.ExitCode)\"\r\n"
		"        }\r\n"
		"    } catch {\r\n"
		"        Write-Log \"Failed to launch new version: $_\"\r\n"
		"    }\r\n"
		"    if (-not $Healthy) {\r\n"
		"        Write-Log 'Rolling back: new version did not start.'\r\n"
		"        Restore-Backup\r\n"
		"        Write-FailedMarker 'The new version failed to start.'\r\n"
		"        $UpdateSucceeded = $false\r\n"
		"        if (Test-Path -LiteralPath $ExePath) {\r\n"
		"            try { Start-Process -FilePath $ExePath -WorkingDirectory $InstallDir } catch { Write-Log \"Failed to relaunch previous version: $_\" }\r\n"
		"        }\r\n"
		"    }\r\n"
		"} elseif (Test-Path -LiteralPath $ExePath) {\r\n"
		"    try { Start-Process -FilePath $ExePath -WorkingDirectory $InstallDir } catch { Write-Log \"Failed to relaunch previous version: $_\" }\r\n"
		"}\r\n"
		"\r\n"
		"if ($UpdateSucceeded) {\r\n"
		"    Start-Sleep -Milliseconds 600\r\n"
		"    Remove-Item -LiteralPath $TempRoot -Recurse -Force -ErrorAction SilentlyContinue\r\n"
		"} else {\r\n"
		"    exit 1\r\n"
		"}\r\n")
		.arg(pid)
		.arg(EscapePsSingleQuoted(QDir::toNativeSeparators(zipPath)))
		.arg(EscapePsSingleQuoted(extractDir))
		.arg(EscapePsSingleQuoted(backupDir))
		.arg(EscapePsSingleQuoted(installDir))
		.arg(EscapePsSingleQuoted(exePath))
		.arg(EscapePsSingleQuoted(exeName))
		.arg(EscapePsSingleQuoted(tempRoot))
		.arg(EscapePsSingleQuoted(expectedSha256))
		.arg(EscapePsSingleQuoted(targetTag))
		.arg(EscapePsSingleQuoted(markerPath))
		.arg(EscapePsSingleQuoted(failedMarkerPath));

	QSaveFile file(scriptPath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	// UTF-8 BOM: Windows PowerShell 5.1 treats BOM-less scripts as ANSI,
	// which breaks non-ASCII (e.g. Cyrillic) install / temp paths.
	const auto bytes = QByteArray("\xEF\xBB\xBF") + script.toUtf8();
	if (file.write(bytes) != bytes.size() || !file.commit()) {
		file.cancelWriting();
		return false;
	}

	return QProcess::startDetached(u"powershell.exe"_q, {
		u"-NoProfile"_q,
		u"-NonInteractive"_q,
		u"-WindowStyle"_q,
		u"Hidden"_q,
		u"-ExecutionPolicy"_q,
		u"Bypass"_q,
		u"-File"_q,
		QDir::toNativeSeparators(scriptPath),
	});
#endif
}

void RunInstaller(const QString &path) {
	auto &state = Instance();
	SetStage(Stage::Verifying);
	if (!IsValidSha256(state.assetDigest)) {
		QFile::remove(path);
		state.downloaded = QString();
		Fail(u"У релиза нет SHA-256, установка заблокирована."_q);
		return;
	}
	const auto actualDigest = FileDigest(path);
	if (actualDigest.isEmpty() || actualDigest != state.assetDigest) {
		QFile::remove(path);
		state.downloaded = QString();
		Fail(u"Контрольная сумма SHA-256 не совпала, файл удалён."_q);
		return;
	}

	SetStage(Stage::Preparing);
	auto started = false;
	if (state.assetIsPortable) {
		started = LaunchPortableUpdater(path, state.assetDigest, state.version);
	} else {
		WritePendingSetupMarker(state.version);
		const auto installDir = QDir::toNativeSeparators(
			QCoreApplication::applicationDirPath());
		started = QProcess::startDetached(path, {
			u"/SILENT"_q,
			u"/SUPPRESSMSGBOXES"_q,
			u"/NORESTART"_q,
			u"/CLOSEAPPLICATIONS"_q,
			u"/RESTARTAPPLICATIONS"_q,
			u"/DIR="_q + installDir,
		});
		if (!started) {
			QFile::remove(PendingSetupMarkerPath());
		}
	}
	if (started) {
		SetStage(Stage::Closing);
		Core::Quit();
	} else {
		Fail(state.assetIsPortable
			? u"Не удалось запустить скрипт обновления (PowerShell)."_q
			: u"Не удалось запустить установщик."_q);
	}
}

void Download(bool install) {
	auto &state = Instance();
	if (state.assetUrl.isEmpty() || !IsValidSha256(state.assetDigest)) {
		state.installAfterDownload = false;
		return;
	}
	state.installAfterDownload = state.installAfterDownload || install;
	if (!state.downloaded.isEmpty() && QFile::exists(state.downloaded)) {
		if (state.installAfterDownload) {
			RunInstaller(state.downloaded);
		}
		return;
	} else if (state.downloading) {
		return;
	}
	state.downloading = true;
	state.progress = 0.;
	SetStage(Stage::Downloading);

	const auto folder = QDir::tempPath()
		+ u"/ByAzen/update/"_q
		+ QUuid::createUuid().toString(QUuid::WithoutBraces);
	if (!QDir().mkpath(folder)) {
		Fail(u"Не удалось создать временную папку для обновления."_q);
		return;
	}
	const auto finalPath = folder + '/' + state.assetName;
	const auto partPath = finalPath + u".part"_q;
	const auto expectedDigest = state.assetDigest;

	auto outFile = std::make_shared<QFile>(partPath);
	if (!outFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		Fail(u"Не удалось создать файл для скачивания обновления."_q);
		return;
	}
	auto hasher = std::make_shared<QCryptographicHash>(
		QCryptographicHash::Sha256);
	auto writeError = std::make_shared<bool>(false);
	auto totalWritten = std::make_shared<qint64>(0);

	auto request = QNetworkRequest(QUrl(state.assetUrl));
	request.setRawHeader("User-Agent", "ByAzen");
	request.setTransferTimeout(kNetworkTimeoutMs);
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	const auto reply = Extera::SharedNetworkManager()->get(request);
	state.activeReply = reply;
	QObject::connect(reply, &QNetworkReply::readyRead, [=] {
		if (*writeError || !outFile->isOpen()) {
			return;
		}
		const auto chunk = reply->readAll();
		if (chunk.isEmpty()) {
			return;
		}
		*totalWritten += chunk.size();
		if (*totalWritten > kMaxUpdateBytes
			|| outFile->write(chunk) != chunk.size()) {
			*writeError = true;
			reply->abort();
			return;
		}
		hasher->addData(chunk);
	});
	QObject::connect(reply, &QNetworkReply::downloadProgress, [=](
			qint64 received,
			qint64 total) {
		if (total > 0) {
			Instance().progress = std::clamp(
				float64(received) / float64(total),
				0.,
				0.99);
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (outFile->isOpen()) {
			if (!*writeError) {
				const auto tail = reply->readAll();
				if (!tail.isEmpty()) {
					*totalWritten += tail.size();
					if (*totalWritten > kMaxUpdateBytes
						|| outFile->write(tail) != tail.size()) {
						*writeError = true;
					} else {
						hasher->addData(tail);
					}
				}
			}
			if (!*writeError && !outFile->flush()) {
				*writeError = true;
			}
			outFile->close();
		}
		auto &state = Instance();
		const auto superseded = (state.activeReply != reply);
		if (!superseded) {
			state.activeReply = nullptr;
		} else {
			QFile::remove(partPath);
			return;
		}
		state.downloading = false;
		const auto httpStatus = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto statusOk = (httpStatus >= 200 && httpStatus < 300);
		if (reply->error() != QNetworkReply::NoError
			|| !statusOk
			|| *writeError
			|| *totalWritten <= 0) {
			QFile::remove(partPath);
			if (*writeError) {
				Fail((*totalWritten > kMaxUpdateBytes)
					? u"Файл обновления превышает допустимый размер."_q
					: u"Ошибка записи на диск при скачивании обновления."_q);
			} else if (reply->error() == QNetworkReply::TimeoutError
				|| reply->error() == QNetworkReply::OperationCanceledError) {
				Fail(u"Сервер слишком долго не отвечает (таймаут скачивания)."_q);
			} else if (reply->error() != QNetworkReply::NoError) {
				Fail(u"Ошибка сети: "_q + reply->errorString());
			} else {
				Fail(u"Сервер вернул ошибку HTTP %1."_q.arg(httpStatus));
			}
			return;
		}
		SetStage(Stage::Verifying);
		const auto digest = QString::fromLatin1(hasher->result().toHex()).toLower();
		if (!IsValidSha256(expectedDigest) || digest != expectedDigest) {
			QFile::remove(partPath);
			Fail(u"Контрольная сумма SHA-256 не совпала, файл удалён."_q);
			return;
		}
		QFile::remove(finalPath);
		if (!QFile::rename(partPath, finalPath)) {
			QFile::remove(partPath);
			Fail(u"Не удалось сохранить скачанный файл обновления."_q);
			return;
		}
		state.downloaded = finalPath;
		state.progress = 1.;
		if (state.installAfterDownload) {
			RunInstaller(finalPath);
		} else {
			SetStage(Stage::Idle);
		}
	});
}

void Apply(const QJsonObject &object, Fn<void(CheckResult)> done) {
	const auto tag = object.value(u"tag_name"_q).toString();
	if (tag.isEmpty() || object.value(u"draft"_q).toBool()) {
		if (done) {
			done(CheckResult::Failed);
		}
		return;
	}
	auto &state = Instance();
	if (state.version != tag) {
		if (const auto active = state.activeReply.data()) {
			// Reset first so the finished handler sees it as superseded.
			state.activeReply = nullptr;
			active->abort();
		}
		state.downloading = false;
		state.installAfterDownload = false;
		state.downloaded = QString();
		state.progress = -1.;
		if (state.stage.current() != Stage::Failed) {
			SetStage(Stage::Idle);
		}
	}
	state.version = tag;
	state.notes = object.value(u"body"_q).toString();
	state.published = QDateTime::fromString(
		object.value(u"published_at"_q).toString(),
		Qt::ISODate).toLocalTime();
	state.prerelease = object.value(u"prerelease"_q).toBool();
	const auto page = object.value(u"html_url"_q).toString();
	state.url = page.startsWith(
		u"https://github.com/gggvkvh405-rgb/Tg/"_q)
		? page
		: QString();

	QString setupUrl, setupName, setupDigest;
	QString portableUrl, portableName, portableDigest;
	for (const auto &asset : object.value(u"assets"_q).toArray()) {
		const auto info = asset.toObject();
		const auto name = info.value(u"name"_q).toString();
		const auto url = info.value(u"browser_download_url"_q).toString();
		const auto digest = info.value(u"digest"_q).toString();
		if (name.contains('/') || name.contains('\\') || name.contains(u".."_q)
			|| !url.startsWith(
				u"https://github.com/gggvkvh405-rgb/Tg/releases/download/"_q)) {
			continue;
		}
		const auto sha = digest.startsWith(u"sha256:"_q)
			? digest.mid(7).trimmed().toLower()
			: QString();
		if (!IsValidSha256(sha)) {
			continue;
		}
#ifdef Q_OS_LINUX
		if (portableUrl.isEmpty()
			&& name.startsWith(u"ByAzen-linux-x64"_q, Qt::CaseInsensitive)
			&& name.endsWith(u".tar.gz"_q, Qt::CaseInsensitive)) {
			portableName = name;
			portableUrl = url;
			portableDigest = sha;
		}
#else
		if (setupUrl.isEmpty()
			&& name.startsWith(u"ByAzen-setup-x64"_q, Qt::CaseInsensitive)
			&& name.endsWith(u".exe"_q, Qt::CaseInsensitive)) {
			setupName = name;
			setupUrl = url;
			setupDigest = sha;
		} else if (portableUrl.isEmpty()
			&& name.endsWith(u".zip"_q, Qt::CaseInsensitive)
			&& (name.contains(u"portable"_q, Qt::CaseInsensitive)
				|| name.startsWith(u"ByAzen"_q, Qt::CaseInsensitive))) {
			portableName = name;
			portableUrl = url;
			portableDigest = sha;
		}
#endif
	}

	const auto isInstalledSetup = QFile::exists(
		QCoreApplication::applicationDirPath() + u"/unins000.exe"_q);
	if (isInstalledSetup && !setupUrl.isEmpty()) {
		state.assetName = setupName;
		state.assetUrl = setupUrl;
		state.assetDigest = setupDigest;
		state.assetIsPortable = false;
	} else if (!portableUrl.isEmpty()) {
		state.assetName = portableName;
		state.assetUrl = portableUrl;
		state.assetDigest = portableDigest;
		state.assetIsPortable = true;
	} else if (!setupUrl.isEmpty()) {
		state.assetName = setupName;
		state.assetUrl = setupUrl;
		state.assetDigest = setupDigest;
		state.assetIsPortable = false;
	} else {
		state.assetName = QString();
		state.assetUrl = QString();
		state.assetDigest = QString();
		state.assetIsPortable = false;
	}

	const auto installedTag = Extera::String(u"maw_installed_tag"_q);
	const auto current = Current();
	const auto parsedTag = Parse(tag);
	const auto parsedInstalled = installedTag.isEmpty()
		? std::vector<int>()
		: Parse(installedTag);
	const auto ignoreLegacyInstalled = !parsedInstalled.empty()
		&& (current[0] == 0)
		&& (parsedInstalled[0] >= 7);
	if (ignoreLegacyInstalled) {
		Extera::Config::Instance().setString(u"maw_installed_tag"_q, QString());
	}
	state.newer = (installedTag != tag)
		&& (parsedTag > current)
		&& (installedTag.isEmpty()
			|| ignoreLegacyInstalled
			|| parsedTag > parsedInstalled);
	state.available = state.newer
		&& (Extera::String(u"exd_update_skip"_q) != tag);
	if (state.available.current()
		&& !state.assetUrl.isEmpty()
		&& IsValidSha256(state.assetDigest)) {
		const auto mode = Extera::Int(u"auto_update"_q);
		if (mode == 0 || mode == 1) {
			Download(mode == 0);
		}
	}
	if (done) {
		done(state.newer ? CheckResult::Available : CheckResult::Latest);
	}
}

void Check(Fn<void(CheckResult)> done = nullptr) {
	const auto beta = Extera::Bool(u"exd_update_beta"_q);
	auto request = QNetworkRequest(QUrl(beta
		? u"https://api.github.com/repos/gggvkvh405-rgb/Tg/releases?per_page=10"_q
		: u"https://api.github.com/repos/gggvkvh405-rgb/Tg/releases/latest"_q));
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setRawHeader("User-Agent", "ByAzen");
	request.setTransferTimeout(30000);
	const auto reply = Extera::SharedNetworkManager()->get(request);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			if (done) {
				done(CheckResult::Failed);
			}
			return;
		}
		const auto document = QJsonDocument::fromJson(reply->readAll());
		if (!beta) {
			Apply(document.object(), done);
			return;
		}
		for (const auto &item : document.array()) {
			const auto object = item.toObject();
			if (!object.value(u"draft"_q).toBool()) {
				Apply(object, done);
				return;
			}
		}
		if (done) {
			done(CheckResult::Failed);
		}
	});
}

} // namespace

void Start() {
	ConsumePendingUpdateMarkers();
	auto &state = Instance();
	if (state.timer) {
		return;
	}
	state.timer = std::make_unique<base::Timer>([] {
		Check();
		Instance().timer->callOnce(kCheckInterval);
	});
	state.timer->callOnce(kFirstCheckDelay);
}

void CheckNow(Fn<void(CheckResult)> done) {
	Check(std::move(done));
}

int Build() {
	return kExteraBuild;
}

int BaseVersion() {
	return kExteraBaseNumber;
}

QString VersionText() {
	return QString::fromLatin1(kExteraBase)
		+ QString::fromLatin1(kExteraSuffix);
}

rpl::producer<bool> AvailableValue() {
	return Instance().available.value();
}

QString AvailableVersion() {
	return Instance().version;
}

void Install() {
	auto &state = Instance();
	if (!state.assetUrl.isEmpty() && IsValidSha256(state.assetDigest)) {
		Download(true);
	} else {
		OpenRelease();
	}
}

Release LatestRelease() {
	const auto &state = Instance();
	return {
		.version = state.version,
		.notes = state.notes,
		.published = state.published,
		.prerelease = state.prerelease,
		.newer = state.newer,
		.installable = !state.assetUrl.isEmpty() && IsValidSha256(state.assetDigest),
	};
}

rpl::producer<float64> ProgressValue() {
	return Instance().progress.value();
}

rpl::producer<Stage> StageValue() {
	return Instance().stage.value();
}

Stage CurrentStage() {
	return Instance().stage.current();
}

QString LastError() {
	return Instance().lastError;
}

QString StageText(Stage stage) {
	switch (stage) {
	case Stage::Idle: return QString();
	case Stage::Downloading: return u"Загрузка обновления…"_q;
	case Stage::Verifying: return u"Проверка SHA-256…"_q;
	case Stage::Preparing: return u"Подготовка к установке…"_q;
	case Stage::Closing: return u"Закрытие ByAzen для установки…"_q;
	case Stage::Failed: return u"Ошибка обновления"_q;
	}
	return QString();
}

void Skip() {
	auto &state = Instance();
	Extera::Config::Instance().setString(u"exd_update_skip"_q, state.version);
	state.available = false;
}

void OpenAllReleases() {
	UrlClickHandler::Open(u"https://github.com/gggvkvh405-rgb/Tg/releases"_q);
}

void OpenRelease() {
	const auto &url = Instance().url;
	UrlClickHandler::Open(url.isEmpty()
		? u"https://github.com/gggvkvh405-rgb/Tg/releases/latest"_q
		: url);
}

} // namespace Extera::Update
