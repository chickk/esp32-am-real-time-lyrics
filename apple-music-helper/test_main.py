import importlib.util
import pathlib
import unittest
from unittest import mock


MODULE_PATH = pathlib.Path(__file__).with_name("main.py")
SPEC = importlib.util.spec_from_file_location("apple_music_helper", MODULE_PATH)
HELPER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(HELPER)


class GetNowPlayingTest(unittest.TestCase):
    @mock.patch.object(HELPER.subprocess, "run")
    def test_missing_music_numbers_fall_back_to_zero(self, run):
        run.return_value = mock.Mock(
            returncode=0,
            stdout=(
                "Live Station|||Artist|||Album|||missing value|||"
                "missing value|||playing\n"
            ),
            stderr="",
        )

        result = HELPER.get_now_playing()

        self.assertEqual(result["duration"], 0.0)
        self.assertEqual(result["position"], 0.0)
        self.assertTrue(result["playing"])


if __name__ == "__main__":
    unittest.main()
