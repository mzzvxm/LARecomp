"""Check that every draw writer follows a constant-bank gather."""
import re
import unittest
from pathlib import Path


def check_order(source: str) -> bool:
    # Ignore the function definition. Every call must be in one of the two
    # draw paths, immediately after gathering and computing the layout.
    calls = list(re.finditer(r'(?<!::)\bWriteDraw\s*\(', source))
    if len(calls) != 2:
        return False
    bodies = []
    for name, following in (('AfterDraw', 'AfterBeginVertices'),
                            ('AfterBeginVertices', 'AfterEndVertices')):
        start = source.find('void GuestCapture::' + name + '(')
        end = source.find('void GuestCapture::' + following + '(', start + 1)
        if start < 0 or end < 0:
            return False
        bodies.append(source[start:end])
    pattern = re.compile(
        r'GatherDraw\(token,\s*base,\s*device,\s*c\);\s*'
        r'WithDrawLayout\(c\.decl_count,\s*c\.vs_block_count,\s*c\.ps_block_count,'
        r'(?:(?!GatherDraw\(|WriteDraw\().)*WriteDraw\(base,\s*device,\s*c,',
        re.DOTALL)
    return all(len(pattern.findall(body)) == 1 and
               len(re.findall(r'(?<!::)\bWriteDraw\s*\(', body)) == 1 for body in bodies)


def counts_uninitialized(header: str) -> bool:
    return all(re.search(rf'uint32_t\s+{name}\s*;', header) for name in
               ('vs_block_count', 'ps_block_count'))


class GatherOrderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = Path(__file__).with_name('guest_capture.cpp').read_text(encoding='utf-8')
        cls.header = Path(__file__).with_name('guest_capture.h').read_text(encoding='utf-8')

    def test_counts_are_written_before_both_draws(self):
        self.assertTrue(check_order(self.source))
        self.assertTrue(counts_uninitialized(self.header))

    def test_original_initializers_are_detected(self):
        for name in ('vs_block_count', 'ps_block_count'):
            old = self.header.replace(f'uint32_t {name};', f'uint32_t {name} = 0;')
            self.assertFalse(counts_uninitialized(old))

    def test_missing_gather_is_detected_at_each_call_site(self):
        needle = 'GatherDraw(token, base, device, c);'
        self.assertEqual(self.source.count(needle), 2)
        first = self.source.replace(needle, '/* gather omitted */', 1)
        last = self.source[::-1].replace(needle[::-1], '/* gather omitted */'[::-1], 1)[::-1]
        self.assertFalse(check_order(first))
        self.assertFalse(check_order(last))

    def test_unchecked_extra_writer_is_detected(self):
        self.assertFalse(check_order(self.source + '\nvoid f() { WriteDraw(x); }\n'))


if __name__ == '__main__':
    unittest.main()
