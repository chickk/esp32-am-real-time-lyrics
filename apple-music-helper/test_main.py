import importlib.util
import pathlib
import unittest
from unittest import mock


MODULE_PATH = pathlib.Path(__file__).with_name("main.py")
SPEC = importlib.util.spec_from_file_location("apple_music_helper", MODULE_PATH)
HELPER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(HELPER)

STRESS_MODULE_PATH = pathlib.Path(__file__).with_name("stress_test.py")
STRESS_SPEC = importlib.util.spec_from_file_location(
    "stress_test_helper",
    STRESS_MODULE_PATH,
)
STRESS = importlib.util.module_from_spec(STRESS_SPEC)
STRESS_SPEC.loader.exec_module(STRESS)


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

    def test_playback_position_includes_time_spent_preparing_track(self):
        track = {
            "position": 29.8,
            "duration": 214.5,
            "playing": True,
        }

        result = HELPER.estimate_playback_position(
            track,
            observed_at=100.0,
            now=101.1,
        )

        self.assertAlmostEqual(result, 30.9)

    def test_paused_playback_position_does_not_advance(self):
        track = {
            "position": 29.8,
            "duration": 214.5,
            "playing": False,
        }

        result = HELPER.estimate_playback_position(
            track,
            observed_at=100.0,
            now=105.0,
        )

        self.assertAlmostEqual(result, 29.8)


class LyricsImageTest(unittest.TestCase):
    def test_positive_lyrics_offset_advances_the_selected_line(self):
        lines = [
            (10.0, "First line"),
            (20.0, "Second line"),
            (30.0, "Third line"),
        ]

        previous, current, following = HELPER.lyric_window(
            lines,
            19.75,
            offset=0.25,
        )

        self.assertEqual(previous, "First line")
        self.assertEqual(current, "Second line")
        self.assertEqual(following, "Third line")

    def test_negative_lyrics_offset_delays_the_selected_line(self):
        lines = [
            (10.0, "First line"),
            (20.0, "Second line"),
        ]

        _, current, following = HELPER.lyric_window(
            lines,
            20.25,
            offset=-0.5,
        )

        self.assertEqual(current, "First line")
        self.assertEqual(following, "Second line")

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


class LyricsLookupTest(unittest.TestCase):
    @staticmethod
    def not_found_error():
        return HELPER.urllib.error.HTTPError(
            url="https://lrclib.net/api/get",
            code=404,
            msg="Not Found",
            hdrs=None,
            fp=None,
        )

    @mock.patch.object(HELPER, "lrclib_request")
    def test_does_not_use_different_artist_with_similar_duration(
        self,
        request,
    ):
        def response(path, params):
            if path == "/api/get":
                raise self.not_found_error()
            if "artist_name" in params:
                return []
            return [
                {
                    "id": 5661108,
                    "trackName": "Beautiful Lady",
                    "artistName": "Gyptian",
                    "albumName": "My Name Is Gyptian",
                    "duration": 224.0,
                    "syncedLyrics": "[00:01.79]Yeahhhh",
                }
            ]

        request.side_effect = response
        track = {
            "title": "Beautiful Lady",
            "artist": "帝國之子",
            "album": "Beautiful Lady - Single",
            "duration": 223.345,
        }

        self.assertEqual(HELPER.fetch_synced_lyrics(track), [])

    @mock.patch.object(HELPER, "lrclib_request")
    def test_title_only_fallback_accepts_matching_album_and_duration(
        self,
        request,
    ):
        def response(path, params):
            if path == "/api/get":
                raise self.not_found_error()
            if "artist_name" in params:
                return []
            return [
                {
                    "id": 16742169,
                    "trackName": "내 마음에 비친 내 모습",
                    "artistName": "유재하",
                    "albumName": "사랑하기 때문에",
                    "duration": 293.0,
                    "syncedLyrics": "[00:10.36]붙들 수 없는 꿈의 조각들은",
                }
            ]

        request.side_effect = response
        track = {
            "title": "내 마음에 비친 내 모습",
            "artist": "柳在夏",
            "album": "사랑하기 때문에",
            "duration": 293.045,
        }

        self.assertEqual(
            HELPER.fetch_synced_lyrics(track),
            [(10.36, "붙들 수 없는 꿈의 조각들은")],
        )

    @mock.patch.object(HELPER, "lrclib_request")
    def test_search_accepts_same_artist_on_a_different_album(
        self,
        request,
    ):
        def response(path, params):
            if path == "/api/get":
                raise self.not_found_error()
            return [
                {
                    "id": 99,
                    "trackName": "Example Song",
                    "artistName": "Example Artist",
                    "albumName": "Greatest Hits",
                    "duration": 200.0,
                    "syncedLyrics": "[00:01.00]Same recording",
                }
            ]

        request.side_effect = response
        track = {
            "title": "Example Song",
            "artist": "Example Artist",
            "album": "Original Album",
            "duration": 201.0,
        }

        self.assertEqual(
            HELPER.fetch_synced_lyrics(track),
            [(1.0, "Same recording")],
        )

class SerialProtocolTest(unittest.TestCase):
    @mock.patch.object(HELPER.subprocess, "run")
    def test_control_message_runs_whitelisted_music_action(self, run):
        run.return_value = mock.Mock(returncode=0, stdout="", stderr="")

        handled = HELPER.handle_control_message(
            "I (5211) CONTROL:play_pause"
        )

        self.assertTrue(handled)
        run.assert_called_once_with(
            [
                "osascript",
                "-e",
                'tell application "Music" to playpause',
            ],
            capture_output=True,
            text=True,
            check=False,
        )

    @mock.patch.object(HELPER.subprocess, "run")
    def test_unknown_control_message_is_not_executed(self, run):
        self.assertFalse(HELPER.handle_control_message("CONTROL:delete_all"))
        run.assert_not_called()

    @mock.patch.object(HELPER, "handle_control_message")
    def test_control_is_processed_while_waiting_for_ack(self, handle):
        serial_port = mock.Mock()
        serial_port.readline.side_effect = [
            b"CONTROL:next\n",
            b"ACK\n",
        ]
        handle.side_effect = [True, False]

        self.assertTrue(
            HELPER.wait_for_serial_token(serial_port, "ACK", 0.1)
        )
        handle.assert_any_call("CONTROL:next")

    def test_ready_token_can_follow_an_esp32_boot_log(self):
        serial_port = mock.Mock()
        serial_port.readline.side_effect = [
            b"I (170) esp_image: segment sizeREADY\n",
            b"",
        ]

        self.assertTrue(
            HELPER.wait_for_serial_token(serial_port, "READY", 0.01)
        )


class StressTestUtilityTest(unittest.TestCase):
    def test_payload_has_requested_size_and_changes_with_seed(self):
        first = STRESS.make_payload(1000, 1)
        second = STRESS.make_payload(1000, 2)

        self.assertEqual(len(first), 1000)
        self.assertEqual(len(second), 1000)
        self.assertNotEqual(first, second)

    def test_memory_log_parser_reads_esp_idf_log_prefix(self):
        result = STRESS.parse_memory_log(
            "I (1234) STRESS: cycle=10 internal_free=200000 "
            "internal_min=180000 psram_free=7900000 psram_min=7700000"
        )

        self.assertEqual(
            result,
            {
                "cycle": 10,
                "internal_free": 200000,
                "internal_min": 180000,
                "psram_free": 7900000,
                "psram_min": 7700000,
            },
        )


if __name__ == "__main__":
    unittest.main()
