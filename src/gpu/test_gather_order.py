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


def check_sampler_publication_order(source: str, arrays: str) -> bool:
    write_start = source.find('void GuestCapture::WriteDraw(')
    write_end = source.find('void GuestCapture::CountRecord(', write_start + 1)
    if write_start < 0 or write_end < 0:
        return False
    write = source[write_start:write_end]
    if write.count('CopyDrawSamplerAndStrides(*r, samplers, strides);') != 1:
        return False

    helper_start = arrays.find('inline void CopyDrawSamplerAndStrides(')
    helper_end = arrays.find('\n}', helper_start + 1)
    if helper_start < 0 or helper_end < 0:
        return False
    helper = arrays[helper_start:helper_end]
    sampler = helper.find('CopyDrawBeWords(record.sampler_textures, samplers, guest::kSamplerCount);')
    stride = helper.find('std::memcpy(record.stream_strides, strides, sizeof(record.stream_strides));')
    if sampler < 0 or stride <= sampler:
        return False

    after_draw = source[source.find('void GuestCapture::AfterDraw('):
                        source.find('void GuestCapture::AfterBeginVertices(')]
    write_at = after_draw.find('WriteDraw(base, device, c, layout, payload);')
    commit_at = after_draw.find('writer.Commit(Publication::kBatched);')
    if write_at < 0 or commit_at <= write_at:
        return False

    inline_draw = source[source.find('void GuestCapture::AfterBeginVertices('):
                         source.find('void GuestCapture::AfterEndVertices(')]
    inline_write = inline_draw.find('WriteDraw(base, device, c, layout, pending_.payload.data());')
    publish_pending = inline_draw.find('pending_.active = true;')
    if inline_write < 0 or publish_pending <= inline_write:
        return False

    flush = source[source.find('void GuestCapture::FlushPendingInline('):
                   source.find('// ---------------------------------------------------------------------------\n// clear, resolve, tiling')]
    copied = flush.find('std::memcpy(payload, pending_.payload.data(), pending_.payload.size());')
    commit_pending = flush.find('writer.Commit(Publication::kBatched);')
    return copied >= 0 and commit_pending > copied


class GatherOrderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = Path(__file__).with_name('guest_capture.cpp').read_text(encoding='utf-8')
        cls.header = Path(__file__).with_name('guest_capture.h').read_text(encoding='utf-8')
        cls.arrays = Path(__file__).with_name('draw_record_arrays.h').read_text(encoding='utf-8')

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

    def test_sampler_and_stride_bytes_precede_publication(self):
        self.assertTrue(check_sampler_publication_order(self.source, self.arrays))

    def test_write_draw_moved_after_publish_is_detected(self):
        write = 'WriteDraw(base, device, c, layout, payload);'
        publish = 'writer.Commit(Publication::kBatched);'
        self.assertEqual(self.source.count(write), 1)
        start = self.source.find('void GuestCapture::AfterDraw(')
        end = self.source.find('void GuestCapture::AfterBeginVertices(', start + 1)
        self.assertGreaterEqual(start, 0)
        self.assertGreater(end, start)
        body = self.source[start:end]
        self.assertEqual(body.count(write), 1)
        self.assertEqual(body.count(publish), 1)
        broken_body = body.replace(write, '', 1)
        publish_at = broken_body.find(publish)
        self.assertGreaterEqual(publish_at, 0)
        insert_at = publish_at + len(publish)
        broken_body = broken_body[:insert_at] + '\n                     ' + write + broken_body[insert_at:]
        broken = self.source[:start] + broken_body + self.source[end:]
        self.assertEqual(broken.count(write), 1)
        self.assertFalse(check_sampler_publication_order(broken, self.arrays))

    def test_stride_copy_omitted_from_array_fill_is_detected(self):
        broken = self.arrays.replace(
            '  std::memcpy(record.stream_strides, strides, sizeof(record.stream_strides));\n', '', 1)
        self.assertFalse(check_sampler_publication_order(self.source, broken))


if __name__ == '__main__':
    unittest.main()
