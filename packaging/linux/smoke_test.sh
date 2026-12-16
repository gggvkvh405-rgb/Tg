#!/usr/bin/env bash
# Smoke test of the MawGram Linux release archive.
# Runs inside a CLEAN archlinux container (no python3.11, no libpcre, nothing of ours).
#
#   smoke_test.sh <MawGram-linux-x64.tar.gz | directory containing it>
#
# Checks: regular-file libpython, RUNPATH, no "not found" in ldd (main binary,
# bundled interpreter and every lib-dynload module), the bundled Python imports
# cryptography/h2/httpx/certifi, and the app really starts under Xvfb.
set -uo pipefail

ARCHIVE="${1:?usage: smoke_test.sh <archive.tar.gz|dir>}"
if [ -d "$ARCHIVE" ]; then
	ARCHIVE="$(ls "$ARCHIVE"/MawGram-linux-x64*.tar.gz 2>/dev/null | head -n 1)"
fi
[ -f "$ARCHIVE" ] || { echo "archive not found: $1"; exit 2; }

FAILED=0
fail() { echo "::error::$*"; FAILED=1; }
ok() { echo "OK: $*"; }

echo "==> Installing runtime dependencies (clean Arch)"
pacman -Syu --noconfirm --needed \
	gtk3 libxkbcommon libxkbcommon-x11 xcb-util-cursor xcb-util-image \
	xcb-util-keysyms xcb-util-renderutil xcb-util-wm libx11 libxcb \
	wayland mesa libglvnd fontconfig freetype2 glib2 dbus alsa-lib libpulse \
	lcms2 libwebp pcre2 util-linux-libs \
	xorg-server-xvfb xorg-xauth binutils >/tmp/pacman.log 2>&1 \
	|| { tail -n 30 /tmp/pacman.log; fail "pacman could not install the test dependencies"; exit 1; }

WORK="$(mktemp -d)"
tar -xzf "$ARCHIVE" -C "$WORK" || { fail "archive is not a valid tar.gz"; exit 1; }
APP="$WORK/MawGram"
[ -x "$APP/MawGram" ] || { fail "MawGram/MawGram is missing or not executable"; exit 1; }

echo "==> libpython must be a regular file"
LIBPY="$(readelf -d "$APP/MawGram" | sed -n 's/.*(NEEDED).*\[\(libpython[^]]*\)\].*/\1/p' | head -n 1)"
if [ -z "$LIBPY" ]; then
	fail "binary has no libpython NEEDED entry"
elif [ -f "$APP/python311/lib/$LIBPY" ] && [ ! -L "$APP/python311/lib/$LIBPY" ]; then
	ok "$APP/python311/lib/$LIBPY is a regular file ($(stat -c %s "$APP/python311/lib/$LIBPY") bytes)"
else
	fail "python311/lib/$LIBPY is missing or a symlink"
	ls -la "$APP/python311/lib" 2>&1 | head -n 20
fi

echo "==> RUNPATH"
RP="$(readelf -d "$APP/MawGram" | grep -E '\((RUNPATH|RPATH)\)' || true)"
echo "$RP"
if grep -qF '$ORIGIN/python311/lib' <<<"$RP" && grep -q RUNPATH <<<"$RP"; then
	ok "RUNPATH contains \$ORIGIN/python311/lib"
else
	fail "RUNPATH does not contain \$ORIGIN/python311/lib"
fi

echo "==> ldd: nothing may be 'not found'"
check_ldd() {
	local out
	out="$(ldd "$1" 2>&1 | grep 'not found' || true)"
	if [ -n "$out" ]; then
		fail "unresolved libraries for ${1#"$WORK"/}:"
		echo "$out"
	fi
}
check_ldd "$APP/MawGram"
check_ldd "$APP/python311/bin/python3"
for so in "$APP"/python311/lib/python3.*/lib-dynload/*.so; do
	check_ldd "$so"
done
[ "$FAILED" = 0 ] && ok "ldd reports no missing libraries"

echo "==> Bundled Python 3.11"
if env -i "$APP/python311/bin/python3" -I -c \
	"import ssl, hashlib, ctypes, sqlite3, bz2, lzma, zlib, decimal, uuid, json, asyncio, cryptography, h2, httpx, certifi, PIL, requests; print('python', __import__('sys').version.split()[0], '|', ssl.OPENSSL_VERSION)"; then
	ok "cryptography, h2, httpx, certifi (and ssl/hashlib/ctypes/sqlite3) import fine"
else
	fail "bundled Python cannot import the required modules"
fi

echo "==> Starting MawGram under Xvfb (30 s)"
id tester >/dev/null 2>&1 || useradd -m tester
chown -R tester:tester "$WORK"
mkdir -p "$WORK/data"
chown tester:tester "$WORK/data"
runuser -u tester -- env HOME="$WORK/home" XDG_RUNTIME_DIR="$WORK/run" QT_QPA_PLATFORM=xcb \
	bash -c "mkdir -p \"\$HOME\" \"\$XDG_RUNTIME_DIR\" && chmod 700 \"\$XDG_RUNTIME_DIR\" && \
		xvfb-run -a -s '-screen 0 1280x800x24' timeout 30 '$APP/MawGram' -workdir '$WORK/data'" \
	>"$WORK/run.out" 2>&1
RC=$?
echo "exit code: $RC (124 = still running when the timeout hit = healthy)"
if [ "$RC" != 124 ]; then
	fail "MawGram exited early with code $RC (crash on startup?)"
	echo "---- stdout/stderr ----"; tail -n 40 "$WORK/run.out"
fi

LOG="$(find "$WORK/data" -name log.txt 2>/dev/null | head -n 1)"
if [ -z "$LOG" ]; then
	fail "no log.txt was produced"
else
	echo "---- plugin lines from $LOG ----"
	grep -i "plugin" "$LOG" || true
	grep -q 'Plugins: runtime' "$LOG" && ok "Python plugin runtime was initialised" \
		|| fail "'Plugins: runtime' is missing from the log"
	if grep -q 'Plugins Error' "$LOG"; then
		fail "plugin engine reported an error"
	fi
	grep -q 'Plugins: sandbox: installed' "$LOG" && ok "plugin sandbox installed" \
		|| echo "WARN: 'Plugins: sandbox: installed' not found"
fi

if [ "$FAILED" = 0 ]; then
	echo "==> SMOKE TEST PASSED"
else
	echo "==> SMOKE TEST FAILED"
fi
exit "$FAILED"
