#!/usr/bin/env python3
"""Apply the ByAzen Android build overlay to a pinned Telegram Android checkout.

Secrets are read from the process environment and are never printed. This script
only rewrites the temporary upstream checkout used by the Android build workflow;
it does not copy upstream sources into this repository.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import NoReturn

UPSTREAM_REVISION = "4a0740dc2a41e53bbb563eee9dafdcf3999bb8d7"
APP_PACKAGE = "org.byazen.messenger"
APP_VERSION_NAME = "0.1.0"
APP_VERSION_CODE = "1000001"
GOOGLE_PLAY_RELEASES = "https://github.com/gggvkvh405-rgb/Tg/releases"


def fail(message: str) -> NoReturn:
    raise SystemExit(f"Android source preparation failed: {message}")


def read_required_secret(name: str) -> str:
    value = os.environ.get(name, "").strip()
    if not value:
        fail(f"GitHub Actions secret {name} is required; do not put it in source control or chat.")
    return value


def replace_once(path: Path, pattern: str, replacement: str, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    updated, count = re.subn(pattern, replacement, text, count=1, flags=re.MULTILINE)
    if count != 1:
        fail(f"expected one {label} in {path}, found {count}")
    path.write_text(updated, encoding="utf-8", newline="\n")


def replace_all_required(path: Path, old: str, new: str, expected: int, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    count = text.count(old)
    if count != expected:
        fail(f"expected {expected} {label} entries in {path}, found {count}")
    path.write_text(text.replace(old, new), encoding="utf-8", newline="\n")


def remove_line_containing(path: Path, marker: str, label: str) -> None:
    lines = path.read_text(encoding="utf-8").splitlines(keepends=True)
    matching = [line for line in lines if marker in line]
    if len(matching) != 1:
        fail(f"expected one {label} in {path}, found {len(matching)}")
    path.write_text(
        "".join(line for line in lines if marker not in line),
        encoding="utf-8",
        newline="\n",
    )


def set_gradle_property(path: Path, key: str, value: str) -> None:
    replace_once(
        path,
        rf"^{re.escape(key)}=.*$",
        f"{key}={value}",
        f"Gradle property {key}",
    )


def validate_google_services(raw: str) -> dict:
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as error:
        fail(f"BYAZEN_GOOGLE_SERVICES_JSON is not valid JSON ({error.msg})")
    clients = data.get("client")
    if not isinstance(clients, list):
        fail("BYAZEN_GOOGLE_SERVICES_JSON has no client list")
    package_names = {
        client.get("client_info", {}).get("android_client_info", {}).get("package_name")
        for client in clients
        if isinstance(client, dict)
    }
    if APP_PACKAGE not in package_names:
        fail(
            "Firebase config must contain an Android app for package "
            f"{APP_PACKAGE}; the app package is fixed by this build."
        )
    return data


def write_launcher_icon(resources: Path) -> None:
    # Keep one vector icon for pre-26 devices and an adaptive icon for Android 8+.
    # A custom monogram avoids distributing Telegram's official launcher icon.
    (resources / "drawable").mkdir(parents=True, exist_ok=True)
    (resources / "values").mkdir(parents=True, exist_ok=True)
    (resources / "mipmap-anydpi").mkdir(parents=True, exist_ok=True)
    (resources / "mipmap-anydpi-v26").mkdir(parents=True, exist_ok=True)

    foreground = '''<?xml version="1.0" encoding="utf-8"?>
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="108dp"
    android:height="108dp"
    android:viewportWidth="108"
    android:viewportHeight="108">
    <path
        android:fillColor="#F4FBFF"
        android:pathData="M30,22H59C75,22 84,30 84,43C84,51 80,57 73,60C82,63 87,70 87,80C87,94 77,102 59,102H30Z" />
    <path android:fillColor="#10283A" android:pathData="M45,35V54H58C65,54 69,51 69,44C69,38 65,35 58,35Z" />
    <path android:fillColor="#10283A" android:pathData="M45,68V89H59C67,89 72,85 72,78C72,71 67,68 59,68Z" />
</vector>
'''
    background = '''<?xml version="1.0" encoding="utf-8"?>
<resources>
    <color name="byazen_launcher_background">#10283A</color>
</resources>
'''
    pre_26 = '''<?xml version="1.0" encoding="utf-8"?>
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="108dp"
    android:height="108dp"
    android:viewportWidth="108"
    android:viewportHeight="108">
    <path android:fillColor="#10283A" android:pathData="M0,0h108v108h-108z" />
    <path
        android:fillColor="#F4FBFF"
        android:pathData="M30,22H59C75,22 84,30 84,43C84,51 80,57 73,60C82,63 87,70 87,80C87,94 77,102 59,102H30Z" />
    <path android:fillColor="#10283A" android:pathData="M45,35V54H58C65,54 69,51 69,44C69,38 65,35 58,35Z" />
    <path android:fillColor="#10283A" android:pathData="M45,68V89H59C67,89 72,85 72,78C72,71 67,68 59,68Z" />
</vector>
'''
    adaptive = '''<?xml version="1.0" encoding="utf-8"?>
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@color/byazen_launcher_background" />
    <foreground android:drawable="@drawable/byazen_launcher_foreground" />
</adaptive-icon>
'''
    (resources / "drawable/byazen_launcher_foreground.xml").write_text(
        foreground, encoding="utf-8", newline="\n"
    )
    (resources / "values/byazen_launcher.xml").write_text(
        background, encoding="utf-8", newline="\n"
    )
    (resources / "mipmap-anydpi/ic_launcher_sa.xml").write_text(
        pre_26, encoding="utf-8", newline="\n"
    )
    (resources / "mipmap-anydpi-v26/ic_launcher_sa.xml").write_text(
        adaptive, encoding="utf-8", newline="\n"
    )
    for icon in resources.glob("mipmap-*/ic_launcher_sa.png"):
        icon.unlink()


def prepare(source: Path) -> None:
    if not source.is_dir():
        fail(f"Android source directory does not exist: {source}")
    try:
        revision = subprocess.run(
            ["git", "-C", str(source), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        fail("source is not a Git checkout")
    if revision != UPSTREAM_REVISION:
        fail(
            "the Telegram Android source revision is not the reviewed pin "
            f"{UPSTREAM_REVISION}"
        )

    api_id = read_required_secret("BYAZEN_API_ID")
    if not api_id.isdigit() or int(api_id) <= 0:
        fail("BYAZEN_API_ID must be a positive integer")
    api_hash = read_required_secret("BYAZEN_API_HASH")
    if not re.fullmatch(r"[0-9a-fA-F]{32}", api_hash):
        fail("BYAZEN_API_HASH must contain exactly 32 hexadecimal characters")
    google_services = validate_google_services(
        read_required_secret("BYAZEN_GOOGLE_SERVICES_JSON")
    )

    root_properties = source / "gradle.properties"
    set_gradle_property(root_properties, "APP_VERSION_CODE", APP_VERSION_CODE)
    set_gradle_property(root_properties, "APP_VERSION_NAME", APP_VERSION_NAME)
    set_gradle_property(root_properties, "APP_PACKAGE", APP_PACKAGE)

    build_vars = source / "TMessagesProj/src/main/java/org/telegram/messenger/BuildVars.java"
    replace_once(
        build_vars,
        r"public static int APP_ID = \d+;",
        f"public static int APP_ID = {api_id};",
        "Telegram API id",
    )
    replace_once(
        build_vars,
        r'public static String APP_HASH = "[^"]*";',
        f'public static String APP_HASH = "{api_hash}";',
        "Telegram API hash",
    )
    replace_once(
        build_vars,
        r"public static boolean SUPPORTS_PASSKEYS = (?:true|false);",
        "public static boolean SUPPORTS_PASSKEYS = false;",
        "official-client passkey flag",
    )
    replace_once(
        build_vars,
        r"public static boolean SUPPORTS_FPNV = (?:true|false);",
        "public static boolean SUPPORTS_FPNV = false;",
        "official-client FPNV flag",
    )
    replace_once(
        build_vars,
        r"public static boolean IS_BILLING_UNAVAILABLE = (?:true|false);",
        "public static boolean IS_BILLING_UNAVAILABLE = true;",
        "fork billing flag",
    )
    replace_once(
        build_vars,
        r'public static String PLAYSTORE_APP_URL = "[^"]*";',
        f'public static String PLAYSTORE_APP_URL = "{GOOGLE_PLAY_RELEASES}";',
        "store URL",
    )
    replace_once(
        build_vars,
        r'public static String SAFETYNET_KEY = "[^"]*";',
        'public static String SAFETYNET_KEY = "";',
        "official SafetyNet key",
    )
    replace_once(
        build_vars,
        r'public static String GOOGLE_AUTH_CLIENT_ID = "[^"]*";',
        'public static String GOOGLE_AUTH_CLIENT_ID = "";',
        "official Google auth client id",
    )
    replace_once(
        build_vars,
        r'public static String HUAWEI_STORE_URL = "[^"]*";',
        'public static String HUAWEI_STORE_URL = "";',
        "official Huawei store URL",
    )
    replace_once(
        build_vars,
        r'public static String HUAWEI_APP_ID = "[^"]*";',
        'public static String HUAWEI_APP_ID = "";',
        "official Huawei app id",
    )
    standalone_manifest = source / "TMessagesProj/config/release/AndroidManifest_standalone.xml"
    remove_line_containing(
        standalone_manifest,
        'android:name="com.google.android.maps.v2.API_KEY"',
        "official Google Maps API key",
    )
    replace_once(
        standalone_manifest,
        r'android:label="@string/AppName"',
        'android:label="ByAzen"',
        "standalone app label",
    )

    standalone = source / "TMessagesProj_AppStandalone/build.gradle"
    replace_all_required(
        standalone,
        '            applicationIdSuffix ".web"\n',
        "",
        2,
        "standalone package suffix",
    )
    replace_all_required(
        standalone,
        'abiFilters "armeabi-v7a", "arm64-v8a", "x86", "x86_64"',
        'abiFilters "armeabi-v7a", "arm64-v8a"',
        1,
        "fat-APK ABI filter",
    )

    app_resources = source / "TMessagesProj_AppStandalone/src/main/res"
    values = app_resources / "values/byazen.xml"
    values.parent.mkdir(parents=True, exist_ok=True)
    values.write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<resources>\n'
        '    <string name="AppName">ByAzen</string>\n'
        '</resources>\n',
        encoding="utf-8",
        newline="\n",
    )
    write_launcher_icon(app_resources)

    firebase_text = json.dumps(google_services, ensure_ascii=False, indent=2) + "\n"
    for firebase_path in (
        source / "TMessagesProj/google-services.json",
        source / "TMessagesProj_AppStandalone/google-services.json",
    ):
        firebase_path.write_text(
            firebase_text,
            encoding="utf-8",
            newline="\n",
        )

    print(
        "Prepared pinned Telegram Android source for ByAzen: package "
        f"{APP_PACKAGE}, API credentials and Firebase config validated (values hidden)."
    )


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: prepare_byazen_source.py ANDROID_SOURCE_DIRECTORY")
    prepare(Path(sys.argv[1]).resolve())


if __name__ == "__main__":
    main()
