"""Run with python -B tests/test_python_sdk.py; no native DLL loading."""
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))
from player_plugin import bootstrap, lifecycle, logging, _native, _package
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


if __name__ == "__main__":
    unittest.main()
