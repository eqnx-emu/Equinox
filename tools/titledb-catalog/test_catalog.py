"""Tests for catalog.py: run with `python -m unittest discover -s tools/titledb-catalog`."""

import json
import os
import tempfile
import unittest

import catalog


BASE = "01007EF00011E000"      # Breath of the Wild
DLC1 = "01007EF00011F001"     # its DLC packs: base ^ 0x1000, low 12 bits 1..0x7FF
DLC2 = "01007EF00011F002"
UPDATE = "01007EF00011E800"   # base | 0x800


def write_json(directory, name, data):
    path = os.path.join(directory, name)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f)
    return path


class TitleKind(unittest.TestCase):
    def test_base_update_and_dlc(self):
        self.assertEqual(catalog.title_kind(BASE), ("base", BASE))
        self.assertEqual(catalog.title_kind(UPDATE), ("update", BASE))
        self.assertEqual(catalog.title_kind(DLC1), ("dlc", BASE))
        self.assertEqual(catalog.title_kind(DLC2), ("dlc", BASE))

    def test_base_with_bit_12_set_is_still_a_base(self):
        # A base game whose digits have the 0x1000 bit set must not be taken for a DLC.
        self.assertEqual(catalog.title_kind("0100000000011000"), ("base", "0100000000011000"))


class LoadVersions(unittest.TestCase):
    def test_newest_first_and_dates(self):
        with tempfile.TemporaryDirectory() as d:
            path = write_json(d, "versions.json", {
                BASE: {"65536": "2017-10-26", "1114112": "2026-02-17", "196608": "2018-02-22"},
                DLC1: {"196608": None},
                "0200000000000000": {"65536": "2020-01-01"},  # not a 0100 title: ignored
                BASE + "X": "not a map",
            })
            versions = catalog.load_versions(path)
        self.assertEqual(sorted(versions), sorted([BASE, DLC1]))
        self.assertEqual(versions[BASE], [(1114112, "2026-02-17"), (196608, "2018-02-22"), (65536, "2017-10-26")])
        self.assertEqual(versions[DLC1], [(196608, None)])

    def test_bad_date_is_dropped_not_the_version(self):
        with tempfile.TemporaryDirectory() as d:
            path = write_json(d, "versions.json", {BASE: {"65536": "sometime"}})
            self.assertEqual(catalog.load_versions(path)[BASE], [(65536, None)])


class AttachExtras(unittest.TestCase):
    def game(self, tid=BASE):
        return {"title": "Zelda", "title_id": tid}

    def test_updates_and_dlc_nest_under_the_base_game(self):
        games = {BASE: self.game()}
        names = {DLC1: "Pack 1", DLC2: "Pack 2"}
        versions = {BASE: [(393216, "2020-01-01"), (65536, "2017-10-26")], DLC1: [(65536, None)]}
        stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}
        catalog.attach_extras(games, names, versions, stats)
        entry = games[BASE]
        self.assertEqual(entry["latest_version"], 393216)
        self.assertEqual(entry["updates"], [{"version": 393216, "date": "2020-01-01"},
                                             {"version": 65536, "date": "2017-10-26"}])
        self.assertEqual(entry["dlcs"], [
            {"title_id": DLC1, "name": "Pack 1", "version": 65536},
            {"title_id": DLC2, "name": "Pack 2"},
        ])
        self.assertEqual(stats["updates"], 2)
        self.assertEqual(stats["dlcs"], 2)

    def test_dlc_without_base_game_is_left_out(self):
        games = {"0100000000010000": self.game("0100000000010000")}
        stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}
        catalog.attach_extras(games, {DLC1: "Orphan"}, {}, stats)
        self.assertNotIn("dlcs", games["0100000000010000"])
        self.assertEqual(stats["dlc_no_base"], 1)

    def test_no_versions_means_no_update_fields(self):
        games = {BASE: self.game()}
        stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}
        catalog.attach_extras(games, {}, {}, stats)
        self.assertEqual(games[BASE], self.game())

    def test_dlc_list_is_capped(self):
        games = {BASE: self.game()}
        names = {}
        for n in range(1, catalog.MAX_DLCS + 6):
            names["%016X" % (int(BASE, 16) ^ 0x1000 | n)] = "Pack %d" % n
        stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}
        catalog.attach_extras(games, names, {}, stats)
        self.assertEqual(len(games[BASE]["dlcs"]), catalog.MAX_DLCS)
        self.assertEqual(stats["dlc_capped"], 5)

    def test_entry_over_the_limit_loses_dlcs_not_the_game(self):
        games = {BASE: self.game()}
        big = "x" * 2000
        names = {}
        for n in range(1, 200):
            names["%016X" % (int(BASE, 16) ^ 0x1000 | n)] = big
        stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}
        catalog.attach_extras(games, names, {}, stats)
        size = len(json.dumps(games[BASE], ensure_ascii=False).encode("utf-8"))
        self.assertLessEqual(size, catalog.MAX_ENTRY_BYTES)
        self.assertEqual(games[BASE]["title"], "Zelda")
        self.assertGreater(stats["dlc_trimmed"], 0)
        self.assertEqual(stats["dlcs"], len(games[BASE].get("dlcs", [])))


class ConverterEndToEnd(unittest.TestCase):
    def test_sample_file_with_versions(self):
        with tempfile.TemporaryDirectory() as d:
            titles = write_json(d, "US.en.json", {
                "0": {"id": BASE, "name": "Zelda", "releaseDate": 20170303, "category": ["Action"]},
                "1": {"id": DLC1, "name": "Pack 1"},
                "2": {"id": DLC2, "name": "Pack 2", "isDemo": True},
                "3": {"id": UPDATE, "name": "Zelda update"},
                "4": {"id": None, "name": "No id"},
            })
            versions = write_json(d, "versions.json", {BASE: {"65536": "2017-10-26"}})
            out = os.path.join(d, "library.json")
            code = catalog.main([titles, "--versions", versions, "--out", out])
            with open(out, encoding="utf-8") as f:
                entries = json.load(f)
        self.assertEqual(code, 0)
        self.assertEqual(len(entries), 1)
        entry = entries[0]
        self.assertEqual(entry["title_id"], BASE)
        self.assertEqual(entry["latest_version"], 65536)
        self.assertEqual(entry["dlcs"], [{"title_id": DLC1, "name": "Pack 1"}])

    def test_without_versions_the_file_is_as_before(self):
        with tempfile.TemporaryDirectory() as d:
            titles = write_json(d, "US.en.json", {
                "0": {"id": BASE, "name": "Zelda"},
            })
            out = os.path.join(d, "library.json")
            self.assertEqual(catalog.main([titles, "--out", out]), 0)
            with open(out, encoding="utf-8") as f:
                entry = json.load(f)[0]
        self.assertNotIn("latest_version", entry)
        self.assertNotIn("updates", entry)
        self.assertNotIn("dlcs", entry)


if __name__ == "__main__":
    unittest.main()
