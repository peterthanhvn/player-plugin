"""Run with python -B tests/test_python_sdk.py; no native DLL loading."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))
from player_plugin import bootstrap, lifecycle, logging, _native, _package, render_adapter
from player_plugin import RuntimeInfo, PlayerRuntime


class SDKTests(unittest.TestCase):
    def test_compatibility_alias(self):
        self.assertIs(PlayerRuntime, RuntimeInfo)
        runtime = object()
        with patch.object(bootstrap, "prepare", return_value=runtime):
            self.assertIs(bootstrap.install(), runtime)

    def test_engine_import_is_idempotent(self):
        paths = []
        engine = SimpleNamespace(
            addImportPath=paths.append, importPathList=lambda: paths)
        info = SimpleNamespace(qml_import_path=Path("sdk/qml"))
        with patch.object(bootstrap, "install", return_value=info):
            bootstrap.configure_engine(engine)
            bootstrap.configure_engine(engine)
        self.assertEqual(paths, [str(info.qml_import_path)])

    def test_invalid_engine_has_no_loader_side_effect(self):
        with patch.object(bootstrap, "install") as load:
            with self.assertRaises(TypeError):
                bootstrap.configure_engine(object())
            load.assert_not_called()

    def test_missing_symbol_has_actionable_error(self):
        with patch.object(bootstrap, "prepare"), patch.dict(
            _native._LIBRARIES, {"plugin": SimpleNamespace()}, clear=True
        ), patch.dict(_native._FUNCTIONS, {}, clear=True):
            with self.assertRaisesRegex(RuntimeError, "missing player_plugin_request_quit"):
                lifecycle.request_quit()

    def test_binding_is_cached(self):
        function = Mock()
        library = SimpleNamespace(test_function=function)
        with patch.object(bootstrap, "prepare"), patch.dict(
            _native._LIBRARIES, {"plugin": library}, clear=True
        ), patch.dict(_native._FUNCTIONS, {}, clear=True):
            self.assertIs(_native.bind("test_function"), _native.bind("test_function"))
            self.assertEqual(function.argtypes, [])

    def test_invalid_metadata(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "player-plugin.json").write_text("[]", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "metadata must be an object"):
                _package._metadata(root)

    def test_export_uses_native_log_levels(self):
        init, start = Mock(return_value=0), Mock(return_value=0)
        with patch.object(logging, "bind", side_effect=[init, start]):
            logging.start_export("test.log", detailed=True, max_bytes=1024)
        start.assert_called_once_with(b"test.log", 48, 1024)


class RenderAdapterTests(unittest.TestCase):
    """render_adapter with a fake core library: no DLL is loaded. The policy
    itself lives in the core (tests/test_render_adapter.c)."""

    def native(self, status=None, init=0):
        """status: None -> player_render_adapter_status returns -1, else a
        dict of _Status fields."""
        calls = {}
        def status_fn(pointer):
            if status is None:
                return -1
            for key, value in status.items():
                setattr(pointer._obj, key, value)
            return 0
        functions = {
            "player_global_init": lambda: init,
            "player_render_adapter_status": status_fn,
        }
        def bind(name, argtypes=(), restype=None, *, library="plugin"):
            self.assertEqual(library, "core")
            def call(*args):
                calls.setdefault(name, []).append(args)
                return functions[name](*args)
            return call
        return bind, calls

    CHOSEN = {"luid_low": 0xb0cb, "luid_high": 0, "dxgi_index": 1,
              "reason": 4, "in_time": 1, "applied": 1}

    def test_status_maps_fields(self):
        bind, _ = self.native(status=self.CHOSEN)
        with patch.object(render_adapter, "bind", side_effect=bind):
            st = render_adapter.status()
        self.assertEqual(st, render_adapter.RenderAdapterStatus(
            (0xb0cb, 0), 1, "recommended", True, True))

    def test_status_before_init_is_none(self):
        bind, _ = self.native(status=None)
        with patch.object(render_adapter, "bind", side_effect=bind):
            self.assertIsNone(render_adapter.status())

    def test_status_no_luid(self):
        bind, _ = self.native(status={"reason": 5, "dxgi_index": -1})
        with patch.object(render_adapter, "bind", side_effect=bind):
            st = render_adapter.status()
        self.assertIsNone(st.luid)
        self.assertEqual(st.reason, "single-gpu")
        self.assertFalse(st.applied)

    def test_native_failure_never_raises(self):
        for error in (RuntimeError("Qt mismatch"), OSError("no dll"),
                      AttributeError("missing export")):
            with patch.dict(os.environ, {}, clear=True), \
                    patch.object(render_adapter, "bind", side_effect=error):
                with self.assertLogs("player_plugin.render_adapter", "WARNING"):
                    self.assertIsNone(render_adapter.status())
                self.assertNotIn("QT_D3D_ADAPTER_INDEX", os.environ)

    def test_graphics_device_failure_returns_none(self):
        with patch.dict(sys.modules, {"PySide6.QtQuick": None}):
            with self.assertLogs("player_plugin.render_adapter", "WARNING"):
                self.assertIsNone(render_adapter.graphics_device_for((1, 0)))

    def test_status_unknown_in_time_is_none(self):
        # Init reached without the plugin's check (player_create first, or no
        # plugin): the core reports -1, Python None.
        bind, _ = self.native(status=dict(self.CHOSEN, in_time=-1))
        with patch.object(render_adapter, "bind", side_effect=bind):
            st = render_adapter.status()
        self.assertIsNone(st.in_time)
        self.assertTrue(st.applied)

    def graphics_device(self, status, luid):
        device = Mock(name="QQuickGraphicsDevice")
        quick = SimpleNamespace(QQuickGraphicsDevice=SimpleNamespace(
            fromAdapter=Mock(return_value=device)))
        bind, _ = self.native(status=status)
        with patch.dict(sys.modules, {"PySide6.QtQuick": quick}), \
                patch.object(render_adapter, "bind", side_effect=bind):
            return render_adapter.graphics_device_for(luid), device

    def test_graphics_device_warns_when_env_overrides_it(self):
        # QT_D3D_ADAPTER_INDEX takes precedence over fromAdapter's LUID in
        # QRhiD3D11::create: a different LUID would be silently ignored.
        with self.assertLogs("player_plugin.render_adapter", "WARNING") as logs:
            result, device = self.graphics_device(self.CHOSEN, (0x9701, 0))
        self.assertIs(result, device)
        self.assertIn("PLAYER_RENDER_ADAPTER", "\n".join(logs.output))

    def test_graphics_device_same_luid_is_quiet(self):
        for status in (self.CHOSEN, dict(self.CHOSEN, applied=0), None):
            with self.assertNoLogs("player_plugin.render_adapter", "WARNING"):
                result, device = self.graphics_device(status, (0xb0cb, 0) if status
                                                       is self.CHOSEN else (0x9701, 0))
            self.assertIs(result, device)

class ProcessStartupTests(unittest.TestCase):
    """prepare() runs the plugin's process init right after loading it."""

    def test_calls_export(self):
        startup = Mock(return_value=0)
        bootstrap._process_startup(SimpleNamespace(player_plugin_process_startup=startup))
        startup.assert_called_once_with()
        self.assertEqual(startup.argtypes, [])

    def test_older_plugin_without_export(self):
        bootstrap._process_startup(SimpleNamespace())

if __name__ == "__main__":
    unittest.main()
