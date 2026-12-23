"""Runs the dessen app on dessen's desktop runner, against small made-up catalogs.

Skipped unless DESSEN_RUNNER names the runner; `make test` in dessen/ sets it.
"""
import json
import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
PAYLOAD = ROOT / "wallpapers.crosspoint-plugin"
RUNNER = os.environ.get("DESSEN_RUNNER")
RAW = "https://raw.githubusercontent.com/jadehawk/wallpapers.crosspoint-plugin/main/catalogs/"


class PayloadTests(unittest.TestCase):
    def test_app_is_listed_and_fits_every_dessen_board(self) -> None:
        self.assertIn("app.bin", json.loads((PAYLOAD / "manifest.json").read_text(encoding="utf-8"))["files"])
        image = (PAYLOAD / "app.bin").read_bytes()
        self.assertLessEqual(struct.unpack("<I", image[4:8])[0], 64 * 1024)


def bmp(width: int, height: int, bpp: int, dark: bool = False, top_down: bool = False) -> bytes:
    """A picture whose upper half is black, or white when `dark` is false."""
    stride = (width * bpp + 31) // 32 * 4
    colours = 1 << bpp if bpp <= 8 else 0
    palette = b"".join(bytes([v, v, v, 0]) for v in (i * 255 // max(colours - 1, 1) for i in range(colours)))
    upper, lower = (b"\0", b"\xff") if dark else (b"\xff", b"\0")
    rows = [upper * stride] * (height // 2) + [lower * stride] * (height - height // 2)
    data = b"".join(rows if top_down else rows[::-1])
    offset = 54 + len(palette)
    return (b"BM" + struct.pack("<IHHI", offset + len(data), 0, 0, offset)
            + struct.pack("<IiiHHIIiiII", 40, width, -height if top_down else height, 1, bpp, 0, len(data), 0, 0, colours, 0)
            + palette + data)


@unittest.skipUnless(RUNNER, "DESSEN_RUNNER is not set")
class DessenAppTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.net, self.card = Path(temporary.name, "net"), Path(temporary.name, "card")
        self.net.mkdir()
        (self.card / "app").mkdir(parents=True)
        (self.card / ".sleep").mkdir()
        self.items = [self.item(i) for i in range(20)]
        self.serve(RAW + "index.json", json.dumps({"catalogs": [
            {"key": "latest", "title": "Latest \u00b7 All", "items": 20, "pages": 2, "url": RAW + "latest/{page}.json"},
            {"key": "dark", "title": "Dark", "items": 0, "pages": 1, "url": RAW + "dark/{page}.json"}]}).encode())
        self.serve_pages()
        for item in self.items:
            self.serve(item["thumbnail"], bmp(200, 333, 1, top_down=True))
            self.serve(item["url"], bmp(480, 800, 8))

    def item(self, i: int) -> dict[str, object]:
        return {"id": f"id-{i}", "title": f"Title {i}", "author": "A", "url": f"https://www.readme.club/{i}?format=original",
                "width": 480, "height": 800, "thumbnail": f"https://raw.githubusercontent.com/t/{i}.bmp"}

    def serve_pages(self) -> None:
        self.serve(RAW + "latest/1.json", json.dumps({"items": self.items[:17]}, ensure_ascii=False).encode())
        self.serve(RAW + "latest/2.json", json.dumps({"items": self.items[16:]}).encode())

    def fixture(self, url: str) -> Path:
        return self.net / url.split("://")[1].replace("?", "%3F")

    def serve(self, url: str, body: bytes) -> None:
        path = self.fixture(url)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(body)

    def run_app(self, keys: str, board: str = "buttons", size: str = "474x788", net: bool = True, whole: bool = False) -> str:
        """What is on the screen after the keys, or all that was drawn."""
        env = dict(os.environ, DESSEN_FS_ROOT=str(self.card), DESSEN_BOARD=board, DESSEN_SCREEN=size, DESSEN_TRACE="detail")
        env.pop("DESSEN_HINTS", None)
        if board == "buttons":
            env["DESSEN_HINTS"] = "1"
        if net:
            env["DESSEN_NET_ROOT"] = str(self.net)
        done = subprocess.run([RUNNER, str(PAYLOAD / "app.bin")], input=keys, env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stdout[-500:] + done.stderr)
        return done.stdout if whole else done.stdout.rsplit(f"\nfill 0,0 {size} c1", 1)[-1]  # dsn_clear, as the runner logs it

    def sleep(self) -> list[str]:
        return sorted(p.name for p in (self.card / ".sleep").iterdir())

    def test_lists_come_from_the_live_index(self) -> None:
        self.assertIn("Dark", self.run_app(""))

    def test_offline_uses_the_last_index_then_the_shipped_lists(self) -> None:
        (self.card / "app/device.json").write_bytes((PAYLOAD / "device.json").read_bytes())
        self.assertIn("Popular", self.run_app("", net=False))
        self.run_app("")
        self.assertNotIn("Popular", self.run_app("", net=False))

    def test_a_list_is_text_and_fetches_no_pictures(self) -> None:
        screen = self.run_app("c" + "n" * 15)
        self.assertIn("Page 1 of 2", screen)
        self.assertIn("Title 15", screen)
        self.assertNotIn("bitmap", screen)
        self.assertEqual(list((self.card / "app").glob("cache-thumb-*")), [])
        self.assertIn("bitmap", self.run_app("cc"))
        self.assertEqual(len(list((self.card / "app").glob("cache-thumb-*"))), 1)

    def test_a_missing_picture_can_still_be_saved(self) -> None:
        self.fixture(self.items[0]["thumbnail"]).unlink()
        self.assertIn("No preview. It can still be saved.", self.run_app("cc"))
        self.run_app("ccc")
        self.assertEqual(self.sleep(), ["id-0.bmp"])
        self.assertIn("Saved", self.run_app("cc"))

    def test_a_saved_wallpaper_can_be_removed(self) -> None:
        (self.card / "sleep").mkdir()
        for folder in (".sleep", "sleep"):
            with self.subTest(folder=folder):
                kept, gone = self.card / folder / "mine.bmp", self.card / folder / "id-0.bmp"
                kept.write_bytes(b"BM")
                gone.write_bytes(b"BM")
                self.assertIn("Remove this wallpaper?", self.run_app("ccc"))
                self.run_app("cccb")
                self.run_app("cccn")
                self.assertTrue(gone.exists())  # only a second press removes it
                screen = self.run_app("cccc")
                self.assertIn("Removed", screen)
                self.assertFalse(gone.exists())
                self.assertTrue(kept.exists())
                self.assertNotIn("Saved", self.run_app("c"))
        self.run_app("ccccc")  # save, remove
        self.assertNotIn("id-0.bmp", self.sleep())
        self.run_app("cccccc")  # and save again
        self.assertIn("id-0.bmp", self.sleep())

    def test_selection_crosses_pages_both_ways(self) -> None:
        screen = self.run_app("c" + "n" * 16)
        self.assertIn("Title 16", screen)
        self.assertIn("Page 2 of 2", screen)
        self.assertIn("Title 15", self.run_app("c" + "n" * 16 + "p"))
        self.assertIn("Title 19", self.run_app("c" + "n" * 30))  # stops at the end
        self.assertIn("Title 0", self.run_app("cp"))

    def test_nothing_is_saved_before_save(self) -> None:
        self.run_app("cc")
        self.assertEqual(self.sleep(), [])
        self.assertIn("Saved. Set Sleep Screen", self.run_app("ccc"))
        self.assertEqual(self.sleep(), ["id-0.bmp"])
        self.assertEqual((self.card / ".sleep/id-0.bmp").read_bytes(), self.fixture(self.items[0]["url"]).read_bytes())
        self.assertIn("Saved", self.run_app("c"))
        self.assertIn("Remove", self.run_app("cc"))

    def test_preview_moves_to_the_next_wallpaper(self) -> None:
        self.run_app("ccnc")
        self.assertEqual(self.sleep(), ["id-1.bmp"])

    def test_browsing_never_downloads_a_wallpaper(self) -> None:
        for item in self.items:
            self.fixture(item["url"]).unlink()
        self.assertIn("bitmap", self.run_app("ccnnn"))
        self.assertIn("The download failed", self.run_app("ccc"))
        self.assertEqual(self.sleep(), [])

    def test_pages_and_pictures_seen_before_need_no_network(self) -> None:
        self.run_app("cc")
        self.fixture(RAW + "latest/1.json").unlink()
        for item in self.items:
            self.fixture(item["thumbnail"]).unlink()
        self.assertIn("bitmap", self.run_app("cc"))
        index = json.loads(self.fixture(RAW + "index.json").read_text())
        self.serve(RAW + "index.json", json.dumps({"generated_at": "later", **index}).encode())
        self.assertIn("Couldn't Load the Catalog", self.run_app("c"))  # a new catalog is fetched

    def test_pictures_either_way_up_and_damaged(self) -> None:
        for body in (bmp(200, 333, 1), bmp(240, 300, 1, top_down=True), bmp(200, 333, 8), b"BM", b"<html>"):
            with self.subTest(size=len(body)):
                for path in (self.card / "app").glob("cache-*"):
                    path.unlink()
                self.serve(self.items[0]["thumbnail"], body)
                self.run_app("cc")

    def test_night_mode_leaves_the_picture_as_it_is(self) -> None:
        from PIL import Image, ImageOps

        (self.card / ".crosspoint").mkdir()
        shots = {}
        for value in (None, 0, 1):
            if value is not None:
                (self.card / ".crosspoint/settings.json").write_text(json.dumps({"a": 1, "screenInverted": value, "b": 2}))
            shot = self.card / "shot.png"
            with mock.patch.dict(os.environ, DESSEN_SNAPSHOT=str(shot)):
                self.run_app("cc")
            with Image.open(shot) as image:
                shots[value] = image.convert("L").crop((60, 100, 414, 700))
        self.assertEqual(len(shots[0].getcolors()), 2)
        self.assertEqual(shots[None].tobytes(), shots[0].tobytes())
        self.assertEqual(ImageOps.invert(shots[1]).tobytes(), shots[0].tobytes())  # as the screen will

    def test_a_jpeg_is_saved_as_a_bmp(self) -> None:
        from io import BytesIO

        from PIL import Image

        for kind in ("JPEG", "PNG"):
            with self.subTest(kind=kind):
                out = BytesIO()
                Image.new("RGB", (612, 1024), "white").save(out, kind)
                self.serve(self.items[0]["url"], out.getvalue())
                self.run_app("ccc")
                self.assertEqual((self.card / ".sleep/id-0.bmp").read_bytes()[:2], b"BM")
                self.assertEqual([p for p in (self.card / "app").iterdir() if p.suffix in (".jpg", ".png")], [])
                (self.card / ".sleep/id-0.bmp").unlink()

    def test_without_a_sleep_folder_an_existing_picture_is_not_replaced_unasked(self) -> None:
        (self.card / ".sleep").rmdir()
        single = self.card / "sleep.bmp"
        self.run_app("ccc")
        self.assertTrue(single.exists())
        single.write_bytes(b"mine")
        self.assertIn("Replace /sleep.bmp?", self.run_app("ccc"))
        self.assertEqual(single.read_bytes(), b"mine")
        self.run_app("cccc")
        self.assertEqual(single.read_bytes()[:2], b"BM")
        self.run_app("cccccc")  # replace, then remove
        self.assertFalse(single.exists())
        self.run_app("cccncc")  # the second takes the first one's place
        self.assertNotIn("Saved", self.run_app("cccnccp").split("Title 0", 1)[1])

    def test_failures_are_explained_and_can_be_left(self) -> None:
        self.assertIn("Couldn't Load the Catalog", self.run_app("nc"))
        self.assertIn("Dark", self.run_app("ncb"))
        self.serve(self.items[0]["url"], b"<html>busy</html>")
        self.assertIn("wasn't one this app can read", self.run_app("ccc"))
        self.assertEqual(self.sleep(), [])
        for path in (self.card / "app").glob("cache-page*"):
            path.unlink()
        self.serve(RAW + "latest/1.json", b"not json")
        self.assertIn("Couldn't Load the Catalog", self.run_app("c"))

    def test_a_failed_next_page_keeps_this_one(self) -> None:
        self.fixture(RAW + "latest/2.json").unlink()
        self.assertIn("Title 15", self.run_app("c" + "n" * 16 + "b"))

    def test_back_stops_a_stalled_download(self) -> None:
        stall = self.fixture(self.items[0]["url"])
        stall.with_name(stall.name + ".stall").touch()
        self.assertIn("Stopped. Nothing was saved.", self.run_app("cccb"))
        for keys, board, size in (("cccb", "buttons", "474x788"), ("t100,60;t150,60;t240,780;t60,780;", "touch", "480x800")):
            with self.subTest(board=board):
                screens = self.run_app(keys, board, size, whole=True).split(f"\nfill 0,0 {size} c1")
                waiting = [screen for screen in screens if "Downloading" in screen]
                self.assertEqual(len(waiting), 1)
                self.assertIn("Cancel", waiting[0])
                self.assertIn("Stopped. Nothing was saved.", screens[-1])
        self.assertEqual(self.sleep(), [])

    def test_an_id_cannot_name_another_file(self) -> None:
        self.items[0]["id"] = "../app/x"
        self.serve_pages()
        self.assertIn("Title 1", self.run_app("c"))

    def test_long_and_unusual_titles(self) -> None:
        self.items[0]["title"] = "\\\"\U0001f494 " + "\u6708" * 80
        self.serve_pages()
        self.run_app("cc")

    def test_touch(self) -> None:
        for size in ("480x800", "528x792", "800x480", "1072x1448", "1448x1072"):
            with self.subTest(size=size):
                width, height = (int(v) for v in size.split("x"))
                self.assertIn("Page 1 of 2", self.run_app("t100,60;", "touch", size))
                foot = f"t{width // 2},{height - 20};"
                self.run_app("t100,60;t150,150;" + foot, "touch", size)
                self.assertEqual(len(self.sleep()), 1)
                (self.card / ".sleep" / self.sleep()[0]).unlink()
                self.assertIn("Latest", self.run_app("t100,60;t10,10;", "touch", size))
                self.assertIn("Page 2 of 2", self.run_app("t100,60;" + "^" * 8, "touch", size))


if __name__ == "__main__":
    unittest.main()
