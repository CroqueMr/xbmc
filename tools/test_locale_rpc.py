# SPDX-License-Identifier: GPL-2.0-or-later
"""Run inside a disposable Kodi VM on Home, with British English and French installed.

Set KODI_LOCALE_TEST_LOG to the current kodi.log. Kodi must log INFO and use
British English as its default. This changes the GUI language during the test.
"""

import json
import os
import re
import socket
import time
import unittest


def rpc(method, **params):
    request = dict(jsonrpc="2.0", id=1, method=method, params=params)
    with socket.create_connection(("127.0.0.1", 9090), timeout=12) as client:
        client.sendall(json.dumps(request).encode())
        data = b""
        while chunk := client.recv(65536):
            data += chunk
            while data:
                try:
                    text = data.decode().lstrip()
                    reply, end = json.JSONDecoder().raw_decode(text)
                except ValueError:
                    break
                if reply.get("id") == 1:
                    if "error" in reply:
                        raise AssertionError(reply["error"])
                    return reply["result"]
                data = text[end:].encode()
    raise ConnectionError("Kodi disconnected before replying")


@unittest.skipUnless(os.getenv("KODI_LOCALE_TEST_LOG"), "requires a disposable Kodi instance")
class LocaleRpc(unittest.TestCase):
    def test_write_and_reset_load_locale_on_the_gui_thread(self):
        key = "locale.language"
        region = "locale.country"
        for setting in (region, key):
            original = rpc("Settings.GetSettingValue", setting=setting)["value"]
            self.addCleanup(rpc, "Settings.SetSettingValue", setting=setting, value=original)

        # Each language reload gives us a GUI thread ID from the same process, even
        # on a VM where a memory race isn't enough to trigger a crash every time.
        with open(os.environ["KODI_LOCALE_TEST_LOG"], errors="replace") as log:
            log.seek(0, 2)
            gui = None
            for lang in ("en_gb", "fr_fr", None):
                expected = "resource.language." + (lang or "en_gb")
                if rpc("Settings.GetSettingValue", setting=key)["value"] == expected:
                    continue
                with self.subTest(operation=lang or "reset"):
                    if lang:
                        self.assertIs(rpc("Settings.SetSettingValue", setting=key, value=expected), True)
                    else:
                        self.assertEqual(rpc("Settings.ResetSettingValue", setting=key), "OK")
                    self.assertEqual(rpc("Settings.GetSettingValue", setting=key)["value"], expected)
                    worker = self.wait_thread(log, "CLangInfo: loading " + expected + " language information")
                    locale_thread = self.wait_thread(log, "global locale set to")
                    gui = self.wait_thread(log, "Loading skin file: Home.xml")
                    self.assertEqual((worker, locale_thread), (gui, gui))

            # Changing just the region also replaces the locale, without a skin reload.
            self.assertIsNotNone(gui)
            for country in ("UK (24h)", "Canada", None):
                if rpc("Settings.GetSettingValue", setting=region)["value"] == country:
                    continue
                with self.subTest(country=country or "reset"):
                    if country:
                        self.assertIs(rpc("Settings.SetSettingValue", setting=region, value=country), True)
                    else:
                        self.assertEqual(rpc("Settings.ResetSettingValue", setting=region), "OK")
                    self.assertEqual(self.wait_thread(log, "global locale set to"), gui)

    def wait_thread(self, log, message):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            line = log.readline()
            if not line:
                time.sleep(.05)
            elif message in line:
                return re.search(r"T:\s*(\d+)", line)[1]
        self.fail("Missing Kodi log entry for " + message)


if __name__ == "__main__":
    unittest.main()
