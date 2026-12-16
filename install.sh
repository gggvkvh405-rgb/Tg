#!/bin/sh
# MawGram installer for Linux (x86_64) and macOS.
#
#   curl -fsSL https://raw.githubusercontent.com/mawwki/MawGram/main/install.sh | sh
#   curl -fsSL https://raw.githubusercontent.com/mawwki/MawGram/main/install.sh | sh -s -- --yes
#
# Non-interactive runs (no controlling terminal, --yes) silently use the defaults.
set -eu

REPO="mawwki/MawGram"
ASSUME_YES=0
OPT_MENU=""
OPT_TGWS=""
OPT_AYU=""
PREFIX=""

for arg in "$@"; do
	case "$arg" in
		-y|--yes) ASSUME_YES=1 ;;
		--menu) OPT_MENU=1 ;;
		--no-menu) OPT_MENU=0 ;;
		--tgws) OPT_TGWS=1 ;;
		--no-tgws) OPT_TGWS=0 ;;
		--ayu) OPT_AYU=1 ;;
		--no-ayu) OPT_AYU=0 ;;
		--prefix=*) PREFIX="${arg#--prefix=}" ;;
		-h|--help)
			echo "Usage: install.sh [--yes] [--prefix=DIR] [--menu|--no-menu] [--tgws|--no-tgws] [--ayu|--no-ayu]"
			exit 0 ;;
		*) echo "Unknown option: $arg" >&2; exit 1 ;;
	esac
done

case "${LANG:-}${LC_ALL:-}" in
	*ru*) RU=1 ;;
	*) RU=0 ;;
esac

say() {
	if [ "$RU" = 1 ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi
}

fail() {
	say "Error: $1" "Ошибка: $2" >&2
	exit 1
}

# A readable /dev/tty is NOT enough: under "curl | sh" in a service, CI, cron or
# a container the node exists but cannot be opened ("No such device or address").
# Actually try to open it once, silently.
HAVE_TTY=0
if [ "$ASSUME_YES" != 1 ] && ( : </dev/tty ) 2>/dev/null; then
	HAVE_TTY=1
fi

# ask <preset 1|0|""> <english prompt> <russian prompt> <default 1|0>
ask() {
	current="$1"
	if [ -n "$current" ]; then
		[ "$current" = 1 ]
		return
	fi
	if [ "$HAVE_TTY" != 1 ]; then
		[ "$4" = 1 ]
		return
	fi
	if [ "$RU" = 1 ]; then prompt="$3"; else prompt="$2"; fi
	if [ "$4" = 1 ]; then hint="[Y/n]"; else hint="[y/N]"; fi
	printf '%s %s ' "$prompt" "$hint" > /dev/tty
	read -r answer < /dev/tty || answer=""
	case "$answer" in
		[YyДд]*) return 0 ;;
		[NnНн]*) return 1 ;;
		*) [ "$4" = 1 ] ;;
	esac
}

fetch() {
	if command -v curl >/dev/null 2>&1; then
		curl -fsSL --retry 3 --connect-timeout 15 "$1" -o "$2"
	elif command -v wget >/dev/null 2>&1; then
		wget -qO "$2" "$1"
	else
		fail "curl or wget is required" "нужен curl или wget"
	fi
}

OS="$(uname -s)"
ARCH="$(uname -m)"
case "$OS" in
	Linux)
		[ "$ARCH" = "x86_64" ] || fail "only x86_64 builds are published for Linux" "для Linux публикуются только сборки x86_64"
		PATTERN='MawGram-linux-x64[^"]*\.tar\.gz'
		[ -n "$PREFIX" ] || PREFIX="${XDG_DATA_HOME:-$HOME/.local/share}/MawGram/app"
		DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/MawGram"
		;;
	Darwin)
		if [ "$ARCH" = "arm64" ] || [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = "1" ]; then
			PATTERN='MawGram-macos-arm64[^"]*\.zip'
		else
			PATTERN='MawGram-macos-x64[^"]*\.zip'
		fi
		[ -n "$PREFIX" ] || PREFIX="/Applications"
		DATA_DIR="$HOME/Library/Application Support/MawGram"
		;;
	*)
		fail "unsupported system $OS, use the Windows installer from the releases page" "система $OS не поддерживается, для Windows используйте установщик со страницы релизов"
		;;
esac

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM

say "Looking for the latest release..." "Поиск последнего релиза..."
fetch "https://api.github.com/repos/$REPO/releases/latest" "$TMP/release.json"

TAG="$(grep -o '"tag_name": *"[^"]*"' "$TMP/release.json" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')"
URL="$(grep -o "\"browser_download_url\": *\"[^\"]*$PATTERN\"" "$TMP/release.json" | head -n 1 | sed 's/.*"\(https[^"]*\)"$/\1/')"
[ -n "$URL" ] || fail "release ${TAG:-latest} has no file for this system yet" "в релизе ${TAG:-latest} пока нет файла для этой системы"
VERSION="${TAG#v}"
[ -n "$VERSION" ] || VERSION="unknown"
say "Version: $VERSION" "Версия: $VERSION"

if [ "$OS" = "Linux" ]; then
	ask "$OPT_MENU" "Add MawGram to the application menu?" "Добавить MawGram в меню приложений?" 1 && OPT_MENU=1 || OPT_MENU=0
fi
ask "$OPT_AYU" "Enable AyuGram features (ghost mode, saving deleted messages)?" "Включить функции AyuGram (режим призрака, сохранение удалённых сообщений)?" 0 && OPT_AYU=1 || OPT_AYU=0
if [ "$OS" = "Darwin" ]; then
	ask "$OPT_TGWS" "Install TG WS Proxy dependencies (python3 and pip required)?" "Установить зависимости TG WS Proxy (нужны python3 и pip)?" 1 && OPT_TGWS=1 || OPT_TGWS=0
else
	# The Linux archive ships its own Python 3.11 with cryptography, h2, httpx and
	# certifi, so nothing is installed with the system pip (a different ABI).
	OPT_TGWS=1
fi

say "Downloading $URL" "Загрузка $URL"
FILE="$TMP/package"
fetch "$URL" "$FILE"

DIGEST="$(tr ',' '
' < "$TMP/release.json" | awk -v url="$URL" '
	/"digest"/ { d = $0; sub(/.*"sha256:/, "", d); sub(/".*/, "", d) }
	index($0, url) { print d; exit }')"
[ -n "$DIGEST" ] || fail "release checksum was not found" "контрольная сумма релиза не найдена"
if command -v sha256sum >/dev/null 2>&1; then
	ACTUAL="$(sha256sum "$FILE" | cut -d ' ' -f 1)"
else
	ACTUAL="$(shasum -a 256 "$FILE" | cut -d ' ' -f 1)"
fi
[ "$ACTUAL" = "$DIGEST" ] || fail "checksum mismatch, the download is damaged or replaced" "контрольная сумма не совпадает, файл повреждён или подменён"

# Files that belong to the user and must survive a reinstall of a portable layout.
KEEP_ITEMS="tdata extera_config.json log.txt DebugLogs exd_crashes plugins"

if [ "$OS" = "Linux" ]; then
	case "$PREFIX" in
		""|"/"|"$HOME"|"$HOME/") fail "refusing to install into '$PREFIX'" "не устанавливаю в '$PREFIX'" ;;
	esac
	case "$PREFIX" in
		*'"'*|*'$'*|*'`'*|*'\'*) fail "the install path contains unsupported characters (\" \$ \` \\)" "путь установки содержит неподдерживаемые символы (\" \$ \` \\)" ;;
	esac

	mkdir -p "$TMP/unpack"
	tar -xzf "$FILE" -C "$TMP/unpack" || fail "archive is damaged" "архив повреждён"
	SRC="$TMP/unpack/MawGram"
	[ -x "$SRC/MawGram" ] || fail "archive is damaged (MawGram binary is missing)" "архив повреждён (нет исполняемого файла MawGram)"
	found_py=0
	for lib in "$SRC"/python311/lib/libpython3*.so*; do
		[ -e "$lib" ] || [ -L "$lib" ] || continue
		found_py=1
		if [ ! -f "$lib" ] || [ -L "$lib" ]; then
			fail "this release is broken: ${lib##*/} is not a regular file. Use a newer release." "этот релиз повреждён: ${lib##*/} не является обычным файлом. Используйте более новый релиз."
		fi
	done
	[ "$found_py" = 1 ] || fail "this release is broken: the bundled libpython is missing. Use a newer release." "этот релиз повреждён: нет встроенной libpython. Используйте более новый релиз."

	# Never touch a directory that is not a previous MawGram install.
	if [ -e "$PREFIX" ] && [ ! -f "$PREFIX/MawGram" ]; then
		if [ -n "$(ls -A "$PREFIX" 2>/dev/null)" ]; then
			fail "'$PREFIX' exists and is not a MawGram installation, choose another --prefix" "'$PREFIX' уже существует и не является установкой MawGram, укажите другой --prefix"
		fi
	fi

	mkdir -p "$(dirname "$PREFIX")"
	NEW="$PREFIX.new.$$"
	rm -rf "$NEW"
	mv "$SRC" "$NEW"
	BACKUP=""
	if [ -e "$PREFIX" ]; then
		BACKUP="$PREFIX.old.$$"
		mv "$PREFIX" "$BACKUP"
	fi
	if mv "$NEW" "$PREFIX"; then
		if [ -n "$BACKUP" ]; then
			for item in $KEEP_ITEMS; do
				if [ -e "$BACKUP/$item" ]; then
					rm -rf "${PREFIX:?}/$item"
					cp -a "$BACKUP/$item" "$PREFIX/$item"
				fi
			done
			rm -rf "$BACKUP"
		fi
	else
		[ -z "$BACKUP" ] || mv "$BACKUP" "$PREFIX"
		fail "could not install into $PREFIX" "не удалось установить в $PREFIX"
	fi
	chmod +x "$PREFIX/MawGram"

	mkdir -p "$HOME/.local/bin"
	ln -sf "$PREFIX/MawGram" "$HOME/.local/bin/mawgram"
	if [ "$OPT_MENU" = 1 ]; then
		DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
		APPS="$DATA_HOME/applications"
		ICONS="$DATA_HOME/icons/hicolor/256x256/apps"
		MIME="$DATA_HOME/mime/packages"
		mkdir -p "$APPS" "$ICONS" "$MIME"
		[ -f "$PREFIX/MawGram.png" ] && cp "$PREFIX/MawGram.png" "$ICONS/mawgram.png"
		EXEC_PATH="$(printf '%s' "$PREFIX/MawGram" | sed 's/%/%%/g')"
		# RUNPATH ($ORIGIN/python311/lib) makes the binary self-contained, so the menu
		# entry can start it directly, with any prefix and with spaces in the path.
		cat > "$APPS/mawgram.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=MawGram
Comment=Telegram client
Exec="$EXEC_PATH" -- %u
TryExec=$PREFIX/MawGram
Icon=mawgram
Terminal=false
Categories=Network;InstantMessaging;Chat;
MimeType=x-scheme-handler/tg;application/x-mawgram-plugin;
StartupWMClass=MawGram
EOF
		cat > "$MIME/mawgram-plugin.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-mawgram-plugin">
    <comment>MawGram plugin</comment>
    <glob pattern="*.plugin"/>
  </mime-type>
</mime-info>
EOF
		command -v update-mime-database >/dev/null 2>&1 && update-mime-database "$DATA_HOME/mime" >/dev/null 2>&1 || true
		command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS" >/dev/null 2>&1 || true
	fi
else
	command -v ditto >/dev/null 2>&1 || fail "ditto is required" "нужна утилита ditto"
	mkdir -p "$TMP/unpack"
	ditto -x -k "$FILE" "$TMP/unpack"
	[ -d "$TMP/unpack/MawGram.app" ] || fail "archive is damaged" "архив повреждён"
	TARGET="$PREFIX/MawGram.app"
	if [ ! -w "$PREFIX" ]; then
		PREFIX="$HOME/Applications"
		TARGET="$PREFIX/MawGram.app"
		mkdir -p "$PREFIX"
	fi
	rm -rf "$TARGET"
	ditto "$TMP/unpack/MawGram.app" "$TARGET"
	xattr -dr com.apple.quarantine "$TARGET" 2>/dev/null || true
	TGWS_DIR="$DATA_DIR/tgws-lib"
	if [ "$OPT_TGWS" = 1 ]; then
		if command -v python3 >/dev/null 2>&1; then
			say "Installing TG WS Proxy dependencies..." "Установка зависимостей TG WS Proxy..."
			mkdir -p "$TGWS_DIR"
			python3 -m pip install --quiet --disable-pip-version-check --target "$TGWS_DIR" cryptography==44.0.0 h2==4.1.0 httpx==0.28.1 certifi==2024.12.14 \
				|| say "TG WS Proxy dependencies were not installed" "Зависимости TG WS Proxy не установлены"
		else
			say "python3 was not found, TG WS Proxy dependencies were skipped" "python3 не найден, зависимости TG WS Proxy пропущены"
		fi
	fi
fi

mkdir -p "$DATA_DIR"
printf 'ayu=%s\ntgws=%s\n' "$OPT_AYU" "$OPT_TGWS" > "$DATA_DIR/exd_install.conf"

if [ "$OS" = "Linux" ]; then
	say "MawGram $VERSION is installed to $PREFIX. Run: mawgram" "MawGram $VERSION установлен в $PREFIX. Запуск: mawgram"
else
	say "MawGram $VERSION is installed to $TARGET" "MawGram $VERSION установлен в $TARGET"
fi
