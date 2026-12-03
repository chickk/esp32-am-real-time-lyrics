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


class LyricsImageTest(unittest.TestCase):
    def test_multilingual_lyrics_render_to_expected_rgb565_size(self):
        pixels = HELPER.render_lyrics_rgb565(
            "上一句歌詞",
            "현재 재생 중인 한국어 가사와 日本語の歌詞",
            "Next lyric line",
        )

        expected_size = (
            HELPER.LYRICS_IMAGE_WIDTH
            * HELPER.LYRICS_IMAGE_HEIGHT
            * 2
        )
        self.assertEqual(len(pixels), expected_size)

        background_pixel = bytes((0x92, 0x10))
        self.assertNotEqual(pixels, background_pixel * (expected_size // 2))

    def test_multilingual_metadata_renders_to_expected_a8_size(self):
        pixels = HELPER.render_metadata_a8(
            "中文歌曲名稱",
            "한국 가수 & 日本の歌手",
            "多國語言 Album",
        )

        expected_size = (
            HELPER.METADATA_IMAGE_WIDTH
            * HELPER.METADATA_IMAGE_HEIGHT
        )
        self.assertEqual(len(pixels), expected_size)
        self.assertNotEqual(pixels, bytes(expected_size))


class SerialProtocolTest(unittest.TestCase):
    def test_ready_token_can_follow_an_esp32_boot_log(self):
        serial_port = mock.Mock()
        serial_port.readline.side_effect = [
            b"I (170) esp_image: segment sizeREADY\n",
            b"",
        ]

        self.assertTrue(
            HELPER.wait_for_serial_token(serial_port, "READY", 0.01)
        )


if __name__ == "__main__":
    unittest.main()
