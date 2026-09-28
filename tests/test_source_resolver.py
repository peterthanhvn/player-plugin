"""Resolver regression: valid response must emit resolved without removed budgets.
Run with the workspace Python/PySide6; no network, native player or real Config.
"""
import importlib.util
from pathlib import Path
import sys
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[4]
spec = importlib.util.spec_from_file_location(
    "resolver_under_test", ROOT / "src/common/camera/stream_source_resolver.py")
resolver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(resolver)

class ResolverTest(unittest.TestCase):
    def setUp(self):
        config_module = types.ModuleType("src.utils.config")
        config_module.Config = types.SimpleNamespace(
            HARDWARE_DECODE_MODE_MAIN="AUTO",
            HARDWARE_DECODE_MODE_SUB="SOFTWARE_ONLY",
            SOFTWARE_CODEC_THREAD_COUNT=1)
        self.patch = patch.dict(sys.modules, {"src.utils.config": config_module})
        self.patch.start()
        self.addCleanup(self.patch.stop)

    def test_live_response_emits_resolved(self):
        class Controller:
            streaming_token = None
            def get_stream_url_thread(self, **kw):
                self.callback = kw["callback"]
        class Camera:
            def get_property(self, key):
                return {"id": "test-camera", "server_ip": "127.0.0.1"}[key]
            def isPhoneCamera(self):
                return False
            def updateUrls(self, data):
                self.data = data
        controller = Controller()
        source = resolver.StreamSourceResolver(controller_getter=lambda _: controller)
        resolved, failed = [], []
        source.resolved.connect(lambda key, cfg: resolved.append((key, cfg)))
        source.failed.connect(lambda key, err: failed.append((key, err)))
        key = source.resolve_live(Camera(), 0)
        controller.callback(types.SimpleNamespace(json=lambda: [
            {"state": "CONNECTED", "index": 0, "ipAddress": "127.0.0.1", "port": 9003}
        ]), 0)
        self.assertEqual(failed, [])
        self.assertEqual(len(resolved), 1)
        self.assertEqual(resolved[0][0], key)
        self.assertEqual(resolved[0][1]["decodeMode"], "AUTO")
        self.assertEqual(resolved[0][1]["softwareCodecThreadCount"], 1)
        self.assertFalse(any("Budget" in k for k in resolved[0][1]))

    def test_local_and_archive_configs(self):
        local = resolver.local_file_source_config("test.mp4", 3)
        self.assertEqual(local["seekTime"], 3)
        source = resolver.StreamSourceResolver(controller_getter=lambda _: None)
        emitted = []
        source.resolved.connect(lambda key, cfg: emitted.append(cfg))
        source.resolve_archive("test.mp4", 7)
        self.assertEqual(emitted[0]["seekTime"], 7)
        for cfg in [local, emitted[0]]:
            self.assertEqual(cfg["softwareCodecThreadCount"], 1)
            self.assertFalse(any("Budget" in k for k in cfg))

if __name__ == "__main__":
    unittest.main()
