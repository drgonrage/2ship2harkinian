"""Tests the comparison of scene_drift.py without a game."""

import unittest

import scene_drift


def state(ms, x, variant=0, events="00", switches=(0,), trade=(0,)):
    actors = [] if x is None else [[5, variant, scene_drift.NPC, [x, 0, 0, 0], True]]
    return {"ms": ms, "scene": 1, "room": 0, "actors": actors, "events": events, "switches": list(switches),
            "trade": list(trade)}


def texts(first, second, own=()):
    return scene_drift.compare_texts(*(scene_drift.find_pages(marks, 0, 99999) for marks in (first, second)), own)


class SceneDriftTest(unittest.TestCase):
    MARKS = [[1000, 7, -1, 1], [2000, 7, 40, 1], [4000, 7, -1, 1], [5000, 7, 80, 1], [6000, 0, -1, 1]]

    def test_the_pages_of_a_text(self):
        self.assertEqual(scene_drift.find_pages(self.MARKS, 0, 99999),
                         [[7, 0, 1, 1000], [7, 0, 2, 4000], [7, 0, "end", 6000]])

    def test_who_types_faster_does_not_matter(self):
        other = [row[:] for row in self.MARKS]
        other[1][0] = 3900
        self.assertEqual(texts(self.MARKS, other), [])

    def test_a_page_that_one_player_turns_alone(self):
        other = [row[:] for row in self.MARKS]
        other[2][0], other[3][0] = 2100, 2200
        self.assertEqual(texts(self.MARKS, other), ["page 2 of text 7 is 1.9 s apart"])

    def test_a_text_that_closes_early(self):
        self.assertEqual(texts([[0, 7, -1, 1], [9000, 0, -1, 1]], [[0, 7, -1, 1], [1000, 0, -1, 1]]),
                         ["the end of text 7 is 8.0 s apart"])

    def test_a_text_that_one_player_never_sees(self):
        self.assertEqual(texts(self.MARKS, []), ["%s of text 7 only for the first player" % what if "p" in what else
                                                 "the end of text 7 only for the first player"
                                                 for what in ("page 1", "page 2", "end")])

    def test_an_own_text_lets_the_next_one_be_late(self):
        first = [[0, 9, -1, 1], [5000, 0, -1, 1], [5100, 7, -1, 1], [8000, 0, -1, 1]]
        second = [[0, 9, -1, 1], [1000, 0, -1, 1], [1100, 7, -1, 1], [8000, 0, -1, 1]]
        self.assertEqual(texts(first, second, own=(9,)), [])
        self.assertEqual(len(texts(first, second)), 2)

    def test_a_character_at_another_place(self):
        times = range(0, 8000, 500)
        here = [state(ms, 0) for ms in times]
        self.assertEqual(scene_drift.compare_characters(here, [state(ms, 90) for ms in times], 0, 9999), ([], []))
        # One second late is a game that catches up.
        late = [state(ms, 300 if ms in (2000, 2500) else 0) for ms in times]
        self.assertEqual(scene_drift.compare_characters(here, late, 0, 9999), ([], []))
        self.assertEqual(scene_drift.compare_characters(here, [state(ms, 300) for ms in times], 0, 9999),
                         (["character 5:0 is 300 apart for 7.5 s"], []))
        self.assertEqual(scene_drift.compare_characters(here, [state(ms, None) for ms in times], 0, 9999),
                         (["character 5:0 is in one game only for 7.5 s"], []))
        self.assertEqual(scene_drift.compare_characters(here, [state(ms, None) for ms in times], 0, 9999, (5,))[0], [])

    def test_a_flag_that_one_player_misses(self):
        before = state(0, 0, events="0001")
        after = state(9, 0, events="0401", switches=(2,), trade=(48,))
        self.assertEqual(scene_drift.compare_flags((before, after), (before, after)), [])
        self.assertEqual(scene_drift.compare_flags((before, after), (before, before)), [
            "flag 0 0x04 only for the first player", "switch 1 only for the first player",
            "trade item 0 only for the first player"])


if __name__ == "__main__":
    unittest.main()
