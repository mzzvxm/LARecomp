"""The axle clocks are counted in the game's car updates, not in drawn frames, so a pause does not start them again."""
import re
import unittest
from pathlib import Path

HOOKS = Path(__file__).resolve().parent


def body(file, signature):
    source = (HOOKS / file).read_text(encoding='utf-8')
    at = source.index(signature)
    return source[at:source.index('\n}', at)]


class AxleClockWiring(unittest.TestCase):
    def test_the_axles_count_updates(self):
        step = body('vehicle.cpp', 'void MCLAAxleStep(')
        self.assertRegex(step, r'axles\.Apply\(drive\.u32, car, mc::axle::g_updates\.load\(\),')
        self.assertNotIn('g_frame_heartbeat', step)

    def test_updates_are_counted_where_the_game_does_not_go_while_paused(self):
        # sub_822623E8, the replay manager's update: called once in each unpaused game update.
        self.assertIn('mc::axle::g_updates.fetch_add(1', body('replay_check.cpp', 'extern "C" REX_FUNC(rex_sub_822623E8)'))
        counted = sum(len(re.findall(r'g_updates\.fetch_add', f.read_text(encoding='utf-8')))
                      for f in HOOKS.glob('*.cpp'))
        self.assertEqual(counted, 1)


if __name__ == '__main__':
    unittest.main()
