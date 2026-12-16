#!/usr/bin/env bash
# Packages MawGram-linux-x64.tar.gz inside the tdesktop centos_env container.
#
# Layout of the archive (MawGram/ is the top-level directory):
#   MawGram                      main binary, DT_RUNPATH = $ORIGIN/python311/lib:$ORIGIN/lib
#   MawGram.png                  icon
#   lib/                         extra shared libs the binary needs (libpcre, ...)
#   python/extera, python/tgws   MawGram plugin host + tg-ws-proxy sources
#   python/site-packages         symlink -> python311/lib/python3.11/site-packages
#   python311/bin/python3        bundled interpreter (used by tg-ws-proxy)
#   python311/lib/               REAL libpython3.11.so.1.0 + every non-glibc dependency of
#                                libpython and of all lib-dynload modules (libssl, libffi, ...)
#   python311/lib/python3.11/    stdlib, lib-dynload and site-packages (pip wheels for cp311)
#   python311/lib64              symlink -> lib (RHEL builds use platlibdir=lib64)
set -euo pipefail

SRC="${SRC:-/usr/src/tdesktop}"
OUT="$SRC/out"
STAGE_ROOT="$OUT/linux_stage"
STAGE="$STAGE_ROOT/MawGram"
PYROOT="$STAGE/python311"
PYLIB="$PYROOT/lib"
TARBALL="$OUT/MawGram-linux-x64.tar.gz"

log() { echo "==> $*"; }
die() { echo "ERROR: $*" >&2; exit 1; }

# --- locate the freshly built binary -------------------------------------
BIN=""
for candidate in "$OUT/Release/MawGram" "$OUT/MawGram" "$OUT/Release/Telegram" "$OUT/Telegram"; do
	if [ -f "$candidate" ] && [ -x "$candidate" ]; then
		BIN="$candidate"
		break
	fi
done
if [ -z "$BIN" ]; then
	BIN="$(find "$OUT" -maxdepth 3 -type f \( -name MawGram -o -name Telegram \) -perm -u+x | head -n 1)"
fi
[ -n "$BIN" ] || die "built MawGram binary not found under $OUT"
log "Binary: $BIN"

# --- patchelf (from PyPI, no system package needed) ----------------------
python3 -m pip install --quiet --no-cache-dir --disable-pip-version-check \
	--target /tmp/patchelf_pkg patchelf
export PATH="/tmp/patchelf_pkg/bin:$PATH"
chmod +x /tmp/patchelf_pkg/bin/patchelf 2>/dev/null || true
command -v patchelf >/dev/null || die "patchelf is not available"

# --- staging tree ---------------------------------------------------------
rm -rf "$STAGE_ROOT"
mkdir -p "$STAGE/python/extera" "$STAGE/python/tgws" "$STAGE/lib" \
	"$PYROOT/bin" "$PYLIB"

cp "$BIN" "$STAGE/MawGram"
strip --strip-unneeded "$STAGE/MawGram" || true
chmod 755 "$STAGE/MawGram"

cp "$SRC/Telegram/Resources/art/logo_256.png" "$STAGE/MawGram.png"
cp -a "$SRC/Telegram/SourceFiles/extera/python/." "$STAGE/python/extera/"
rm -rf "$STAGE/python/extera/tgws_lib"   # Windows-only .pyd files
cp -a "$SRC/Telegram/SourceFiles/extera/tgws/." "$STAGE/python/tgws/"
find "$STAGE/python" -name '__pycache__' -type d -prune -exec rm -rf {} +

# --- the REAL libpython (not a symlink, named exactly like the NEEDED entry)
NEEDED_PY="$(readelf -d "$BIN" | sed -n 's/.*(NEEDED).*\[\(libpython[^]]*\)\].*/\1/p' | head -n 1)"
[ -n "$NEEDED_PY" ] || die "binary has no libpython NEEDED entry"
PY_PATH="$(ldd "$BIN" | awk -v n="$NEEDED_PY" '$1 == n && $3 ~ /^\// { print $3 }' | head -n 1)"
[ -n "$PY_PATH" ] || die "$NEEDED_PY is not resolvable inside the build container"
log "libpython: $NEEDED_PY <- $PY_PATH"
cp -L "$PY_PATH" "$PYLIB/$NEEDED_PY"
chmod 755 "$PYLIB/$NEEDED_PY"

# --- stdlib (pure + platform parts, RHEL splits them) --------------------
read -r PY_STD PY_PLAT <<<"$(python3 -c 'import sysconfig as s; print(s.get_path("stdlib"), s.get_path("platstdlib"))')"
PYVER="$(python3 -c 'import sys; print("%d.%d" % sys.version_info[:2])')"
DST="$PYLIB/python$PYVER"
mkdir -p "$DST"
cp -a "$PY_STD/." "$DST/"
if [ "$PY_PLAT" != "$PY_STD" ]; then
	cp -a "$PY_PLAT/." "$DST/"
fi
[ -d "$DST/lib-dynload" ] || die "lib-dynload not found in $PY_STD / $PY_PLAT"
rm -rf "$DST"/site-packages "$DST"/idlelib "$DST"/tkinter "$DST"/turtledemo \
	"$DST"/ensurepip "$DST"/lib2to3 "$DST"/turtle.py "$DST"/config-*
find "$DST" -type d \( -name test -o -name tests \) -prune -exec rm -rf {} +
find "$DST" -name '__pycache__' -type d -prune -exec rm -rf {} +
find "$DST/lib-dynload" \( -name '_tkinter*' -o -name 'nis*' \) -delete
mkdir -p "$DST/site-packages"

# --- bundled interpreter for tg-ws-proxy ---------------------------------
PY_EXE="$(python3 -c 'import os, sys; print(os.path.realpath(sys.executable))')"
cp -L "$PY_EXE" "$PYROOT/bin/python3"
chmod 755 "$PYROOT/bin/python3"
ln -s lib "$PYROOT/lib64"
mkdir -p "$STAGE/python/bin"
ln -s "../../python311/bin/python3" "$STAGE/python/bin/python3"

# --- bundle every non-glibc shared dependency ----------------------------
EXCLUDE_RE='^(linux-vdso|ld-linux|libc\.|libm\.|libdl\.|libpthread\.|librt\.|libutil\.|libresolv\.|libnsl\.|libgcc_s\.|libstdc\+\+\.|libpython)'
bundle_deps() {  # $1 = ELF file, $2 = destination directory
	local file="$1" dest="$2" name path
	while read -r name _ path _; do
		[[ "$path" == /* ]] || continue
		if [[ "$name" =~ $EXCLUDE_RE ]]; then
			continue
		fi
		if [ ! -e "$dest/$name" ]; then
			cp -L "$path" "$dest/$name"
			chmod 755 "$dest/$name"
			echo "    bundled $name"
		fi
	done < <(ldd "$file" 2>/dev/null | grep '=>' || true)
}

log "Bundling Python runtime dependencies"
bundle_deps "$PYLIB/$NEEDED_PY" "$PYLIB"
bundle_deps "$PYROOT/bin/python3" "$PYLIB"
for so in "$DST"/lib-dynload/*.so; do
	bundle_deps "$so" "$PYLIB"
done

log "Bundling extra libraries for the main binary"
for lib in libpcre.so.1 libffi.so.6 libffi.so.7; do
	path="$(ldd "$BIN" | awk -v n="$lib" '$1 == n && $3 ~ /^\// { print $3 }' | head -n 1)"
	if [ -n "$path" ]; then
		cp -L "$path" "$STAGE/lib/$lib"
		chmod 755 "$STAGE/lib/$lib"
		echo "    bundled $lib"
	fi
done

# --- RUNPATH of everything we ship ---------------------------------------
shopt -s nullglob
for so in "$PYLIB"/*.so*; do
	[ -L "$so" ] || patchelf --set-rpath '$ORIGIN' "$so"
done
for so in "$DST"/lib-dynload/*.so; do
	patchelf --set-rpath '$ORIGIN/../..' "$so"
done
for so in "$STAGE"/lib/*.so*; do
	[ -L "$so" ] || patchelf --set-rpath '$ORIGIN' "$so"
done
patchelf --set-rpath '$ORIGIN/../lib' "$PYROOT/bin/python3"
shopt -u nullglob

# --- third-party packages (cp311 wheels) ---------------------------------
log "Installing pip packages into the bundled site-packages"
SP="$DST/site-packages"
python3 -m pip install --quiet --no-cache-dir --disable-pip-version-check \
	--only-binary=:all: --target "$SP" \
	cryptography==44.0.0 h2==4.1.0 httpx==0.28.1 certifi==2024.12.14 pillow requests
rm -rf "$SP/bin"
find "$SP" -name '__pycache__' -type d -prune -exec rm -rf {} +
ln -s "../python311/lib/python$PYVER/site-packages" "$STAGE/python/site-packages"

# --- verification (fail the build instead of shipping a broken archive) ---
log "Verifying"
[ -f "$PYLIB/$NEEDED_PY" ] && [ ! -L "$PYLIB/$NEEDED_PY" ] \
	|| die "$NEEDED_PY must be a regular file"

runpath() { readelf -d "$STAGE/MawGram" | grep -E '\((RUNPATH|RPATH)\)' || true; }
if ! runpath | grep -qF '$ORIGIN/python311/lib'; then
	log "RUNPATH is missing \$ORIGIN/python311/lib, fixing with patchelf"
	patchelf --set-rpath '$ORIGIN/python311/lib:$ORIGIN/lib' "$STAGE/MawGram"
fi
runpath | grep -qF '$ORIGIN/python311/lib' || die "RUNPATH still lacks \$ORIGIN/python311/lib"
runpath | grep -q 'RUNPATH' || die "expected DT_RUNPATH"
runpath

env -i "$PYROOT/bin/python3" -I -c \
	"import ssl, hashlib, ctypes, sqlite3, bz2, lzma, zlib, decimal, uuid, json, asyncio, cryptography, h2, httpx, certifi, PIL, requests; print('python ok:', ssl.OPENSSL_VERSION)" \
	|| die "bundled Python 3.11 failed to import the required modules"

# --- archive ---------------------------------------------------------------
log "Creating $TARBALL"
rm -f "$TARBALL"
tar -czf "$TARBALL" -C "$STAGE_ROOT" MawGram
ls -lh "$TARBALL"
sha256sum "$TARBALL"
