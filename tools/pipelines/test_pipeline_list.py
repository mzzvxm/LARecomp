"""Run the pipeline list's pack and record fixtures through unittest discovery."""

import unittest

import pipeline_list


class PipelineListTest(unittest.TestCase):
    def test_fixtures(self):
        self.assertEqual(pipeline_list.selftest(), 0)


if __name__ == "__main__":
    unittest.main()
