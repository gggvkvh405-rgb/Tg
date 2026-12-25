from __future__ import annotations

import contextlib
import io
import json
import os
import tempfile
import unittest
from pathlib import Path
from subprocess import CompletedProcess
from unittest.mock import patch

from scripts.android import prepare_byazen_source as prepare


class PrepareByAzenSourceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        self.source = Path(self.temp_dir.name) / "telegram-android"
        self.source.mkdir()
        self._make_upstream_fixture()

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

    def _write(self, relative: str, content: str) -> None:
        path = self.source / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")

    def _make_upstream_fixture(self) -> None:
        self._write(".git/config", "[remote \"origin\"]\nurl = https://github.com/DrKLO/Telegram.git\n")
        self._write(
            "gradle.properties",
            "APP_VERSION_CODE=7421\nAPP_VERSION_NAME=13.4.6\nAPP_PACKAGE=org.telegram.messenger\n",
        )
        self._write(
            "TMessagesProj/src/main/java/org/telegram/messenger/BuildVars.java",
            """package org.telegram.messenger;
public class BuildVars {
    public static int APP_ID = 111111;
    public static String APP_HASH = "oldhash";
    public static String PLAYSTORE_APP_URL = "https://official.invalid";
    public static String SAFETYNET_KEY = "official-safetynet-key";
    public static String HUAWEI_STORE_URL = "https://official.invalid";
    public static String HUAWEI_APP_ID = "official-id";
    public static boolean SUPPORTS_PASSKEYS = true;
    public static boolean SUPPORTS_FPNV = true;
    public static boolean IS_BILLING_UNAVAILABLE = false;
    public static String GOOGLE_AUTH_CLIENT_ID = "official-client";
}
""",
        )
        self._write(
            "TMessagesProj_AppStandalone/build.gradle",
            """android {
    productFlavors {
        standalone {
            applicationIdSuffix ".web"
        }
        standaloneAlt {
            applicationIdSuffix ".web"
        }
    }
    defaultConfig {
        ndk {
            abiFilters "armeabi-v7a", "arm64-v8a", "x86", "x86_64"
        }
    }
}
""",
        )
        self._write(
            "TMessagesProj/config/release/AndroidManifest_standalone.xml",
            """<manifest>
    <application android:label="@string/AppName" />
    <meta-data android:name="com.google.android.maps.v2.API_KEY" android:value="official-maps-key" />
</manifest>
""",
        )
        self._write(
            "TMessagesProj/config/release/AndroidManifest.xml",
            '<manifest><application android:label="@string/AppName" /></manifest>\n',
        )
        self._write(
            "TMessagesProj/config/release/AndroidManifest_Huawei.xml",
            '<manifest><application android:label="@string/AppName" /></manifest>\n',
        )
        self._write("TMessagesProj/src/main/res/values/strings.xml", '<resources><string name="AppName">Telegram</string></resources>\n')
        self._write("TMessagesProj_AppStandalone/src/main/res/values/strings.xml", '<resources><string name="AppName">Telegram</string></resources>\n')
        self._write("TMessagesProj_AppStandalone/src/main/res/values-v31/strings.xml", '<resources><string name="AppName">Telegram</string></resources>\n')
        self._write("TMessagesProj_AppStandalone/src/main/res/mipmap-hdpi/ic_launcher_sa.png", "fixture")
        self._write("TMessagesProj_AppStandalone/src/main/res/mipmap-mdpi/ic_launcher_sa.png", "fixture")

    def test_prepare_rebrands_and_sanitizes_pinned_source(self) -> None:
        google_services = {
            "project_info": {"project_id": "private-byazen"},
            "client": [
                {
                    "client_info": {
                        "android_client_info": {
                            "package_name": prepare.APP_PACKAGE,
                        }
                    }
                }
            ],
        }
        environment = {
            "BYAZEN_API_ID": "123456",
            "BYAZEN_API_HASH": "0123456789abcdef0123456789abcdef",
            "BYAZEN_GOOGLE_SERVICES_JSON": json.dumps(google_services),
        }
        completed = CompletedProcess(
            args=["git"],
            returncode=0,
            stdout=prepare.UPSTREAM_REVISION + "\n",
            stderr="",
        )
        output = io.StringIO()
        with (
            patch.dict(os.environ, environment, clear=False),
            patch.object(prepare.subprocess, "run", return_value=completed),
            contextlib.redirect_stdout(output),
        ):
            prepare.prepare(self.source)

        build_vars = (
            self.source
            / "TMessagesProj/src/main/java/org/telegram/messenger/BuildVars.java"
        ).read_text(encoding="utf-8")
        self.assertIn("APP_ID = 123456", build_vars)
        self.assertIn("APP_HASH = \"0123456789abcdef0123456789abcdef\"", build_vars)
        self.assertIn("SUPPORTS_PASSKEYS = false", build_vars)
        self.assertIn("SUPPORTS_FPNV = false", build_vars)
        self.assertIn("IS_BILLING_UNAVAILABLE = true", build_vars)
        self.assertNotIn("old", build_vars)

        properties = (self.source / "gradle.properties").read_text(encoding="utf-8")
        self.assertIn("APP_PACKAGE=org.byazen.messenger", properties)
        self.assertIn("APP_VERSION_NAME=0.1.0", properties)

        standalone = (
            self.source / "TMessagesProj_AppStandalone/build.gradle"
        ).read_text(encoding="utf-8")
        self.assertNotIn('applicationIdSuffix ".web"', standalone)
        self.assertIn('abiFilters "armeabi-v7a", "arm64-v8a"', standalone)
        self.assertNotIn('"x86"', standalone)

        app_resources = self.source / "TMessagesProj_AppStandalone/src/main/res"
        self.assertIn(
            "ByAzen",
            (app_resources / "values/byazen.xml").read_text(encoding="utf-8"),
        )
        self.assertTrue((app_resources / "mipmap-anydpi/ic_launcher_sa.xml").is_file())
        self.assertTrue((app_resources / "mipmap-anydpi-v26/ic_launcher_sa.xml").is_file())
        self.assertTrue((app_resources / "drawable/byazen_launcher_foreground.xml").is_file())
        self.assertFalse((app_resources / "mipmap-hdpi/ic_launcher_sa.png").exists())
        self.assertFalse((app_resources / "mipmap-mdpi/ic_launcher_sa.png").exists())

        manifest = (
            self.source
            / "TMessagesProj/config/release/AndroidManifest_standalone.xml"
        ).read_text(encoding="utf-8")
        self.assertNotIn("maps.v2.API_KEY", manifest)
        self.assertIn('android:label="ByAzen"', manifest)
        for relative in (
            "TMessagesProj/google-services.json",
            "TMessagesProj_AppStandalone/google-services.json",
        ):
            self.assertEqual(
                json.loads((self.source / relative).read_text(encoding="utf-8")),
                google_services,
            )
        for xml in app_resources.rglob("*.xml"):
            import xml.etree.ElementTree as ET

            ET.parse(xml)
        self.assertNotIn(environment["BYAZEN_API_HASH"], output.getvalue())

    def test_google_services_requires_the_byazen_package(self) -> None:
        with self.assertRaises(SystemExit):
            prepare.validate_google_services('{"client": []}')


if __name__ == "__main__":
    unittest.main()
