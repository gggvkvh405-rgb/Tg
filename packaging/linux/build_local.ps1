param(
    [string]$ReleaseTag = "",
    [string]$Image = "ghcr.io/telegramdesktop/tdesktop/centos_env:latest"
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
    Write-Host "Docker не найден. Для локальной сборки Linux на Windows установите WSL2 и Docker Desktop (от имени администратора):" -ForegroundColor Yellow
    Write-Host "  wsl --install --no-distribution" -ForegroundColor Cyan
    Write-Host "  winget install --id Docker.DockerDesktop -e" -ForegroundColor Cyan
    Write-Host "Затем перезагрузите ПК, запустите Docker Desktop и повторно выполните:" -ForegroundColor Yellow
    Write-Host "  .\packaging\linux\build_local.ps1 -ReleaseTag $ReleaseTag" -ForegroundColor Cyan
    exit 1
}

docker info 2>&1 | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "Docker daemon не запущен. Запустите Docker Desktop и повторите попытку."
}

$OutLinux = Join-Path $RepoRoot "out_linux"
$CcacheDir = Join-Path $RepoRoot ".ccache_linux"
$LibsDummy = Join-Path $RepoRoot ".libs_dummy_linux"
$TgOwtCompat = Join-Path $RepoRoot ".tg_owt_compat_linux"

New-Item -ItemType Directory -Force -Path $OutLinux, $CcacheDir, $LibsDummy, $TgOwtCompat | Out-Null

Write-Host "[1/3] Pulling Linux build container ($Image)..." -ForegroundColor Cyan
docker pull $Image
if ($LASTEXITCODE -ne 0) { throw "docker pull failed" }

Write-Host "[2/3] Configuring & building MawGram Linux x64 (Release)..." -ForegroundColor Cyan
$BuildScript = @'
set -euxo pipefail
if [ ! -f /usr/local/include/tg_owt/system_wrappers/include/field_trial.h ]; then
  if [ ! -f /opt/tg_owt_compat/usr/local/include/tg_owt/system_wrappers/include/field_trial.h ]; then
    if ! pkg-config --exists libpipewire-0.3; then
      git clone -b 0.3.62 --depth=1 https://github.com/PipeWire/pipewire.git /tmp/pipewire
      meson setup /tmp/pipewire/build /tmp/pipewire \
        --buildtype=plain -Dtests=disabled -Dexamples=disabled -Dspa-plugins=disabled -Dsession-managers=
      meson compile -C /tmp/pipewire/build
      meson install -C /tmp/pipewire/build
      rm -rf /tmp/pipewire
    fi
    mkdir -p /tmp/tg_owt && cd /tmp/tg_owt
    git init
    git remote add origin https://github.com/desktop-app/tg_owt.git
    git fetch --depth=1 origin 020feec5c040fdae2cf752c2c2be62ddde7c236d
    git reset --hard FETCH_HEAD
    git submodule update --init --recursive --depth=1
    cmake -B build . -DTG_OWT_DLOPEN_PIPEWIRE=ON
    cmake --build build -j$(nproc)
    rm -rf /opt/tg_owt_compat/*
    DESTDIR=/opt/tg_owt_compat cmake --install build
    cd / && rm -rf /tmp/tg_owt
  fi
  rm -rf /usr/local/include/tg_owt /usr/local/lib/libtg_owt.a /usr/local/lib/cmake/tg_owt
  cp -a /opt/tg_owt_compat/usr/local/. /usr/local/
fi
if [ ! -f /usr/local/lib/libada.a ] && [ ! -f /usr/local/lib64/libada.a ]; then
  git clone -b v3.2.9 --depth=1 https://github.com/ada-url/ada.git /tmp/ada
  cmake -B /tmp/ada/build /tmp/ada \
    -DADA_TESTING=OFF -DADA_TOOLS=OFF -DADA_INCLUDE_URL_PATTERN=OFF \
    -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX=/usr/local
  cmake --build /tmp/ada/build -j$(nproc)
  cmake --install /tmp/ada/build
  rm -rf /tmp/ada
fi
cd /usr/src/tdesktop/Telegram
./configure.sh \
  -DDESKTOP_APP_USE_PACKAGED=OFF \
  -DTDESKTOP_API_TEST=ON \
  -DDESKTOP_APP_DISABLE_CRASH_REPORTS=ON \
  -DDESKTOP_APP_DISABLE_AUTOUPDATE=ON
cmake --build /usr/src/tdesktop/out --config Release --target Telegram -- -j$(nproc)
'@ -replace "`r`n", "`n"

docker run --rm --user root `
    -v "${RepoRoot}:/usr/src/tdesktop" `
    -v "${OutLinux}:/usr/src/tdesktop/out" `
    -v "${CcacheDir}:/var/cache/ccache" `
    -v "${LibsDummy}:/usr/src/Libraries" `
    -v "${TgOwtCompat}:/opt/tg_owt_compat" `
    -e CONFIG=Release `
    -e CCACHE_MAXSIZE=5G `
    $Image `
    /bin/bash -lc $BuildScript
if ($LASTEXITCODE -ne 0) { throw "Linux build failed" }

Write-Host "[3/3] Packaging MawGram-linux-x64.tar.gz..." -ForegroundColor Cyan
docker run --rm --user root `
    -v "${RepoRoot}:/usr/src/tdesktop" `
    -v "${OutLinux}:/usr/src/tdesktop/out" `
    $Image `
    /bin/bash /usr/src/tdesktop/packaging/linux/package.sh
if ($LASTEXITCODE -ne 0) { throw "Linux packaging failed" }

$TarPath = Join-Path $OutLinux "MawGram-linux-x64.tar.gz"
if (-not (Test-Path $TarPath)) {
    throw "Archive not found: $TarPath"
}

$Hash = (Get-FileHash -Path $TarPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "Built: $TarPath (SHA-256: $Hash)" -ForegroundColor Green

if ($ReleaseTag) {
    Write-Host "Uploading $TarPath to GitHub release $ReleaseTag..." -ForegroundColor Cyan
    gh release upload $ReleaseTag $TarPath --clobber
    if ($LASTEXITCODE -ne 0) { throw "gh release upload failed" }
    Write-Host "Uploaded to $ReleaseTag!" -ForegroundColor Green
}
