import importlib.util
import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "klina_chunking", ROOT / "tts" / "chunking.py"
)
chunking = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(chunking)


class SplitTextTests(unittest.TestCase):
    def test_splits_chinese_sentences_and_strips(self):
        parts = chunking.split_text("第一句。第二句！第三句？")
        self.assertEqual(parts, ["第一句。", "第二句！", "第三句？"])

    def test_empty_input_returns_one_empty_part(self):
        self.assertEqual(chunking.split_text("   "), [""])

    def test_long_sentence_splits_at_commas_under_limit(self):
        text = "甲" * 70 + "，" + "乙" * 70 + "。"
        parts = chunking.split_text(text, max_chars=80)
        self.assertGreaterEqual(len(parts), 2)
        self.assertTrue(all(len(part) <= 80 for part in parts))

    def test_pause_kinds(self):
        self.assertEqual(chunking.pause_after("结束。"),
                         chunking.SENTENCE_PAUSE)
        self.assertEqual(chunking.pause_after("短暂，"),
                         chunking.CLAUSE_PAUSE)
        self.assertEqual(chunking.pause_after("普通"), chunking.CLAUSE_PAUSE)

    def test_last_part_gets_tail_pause(self):
        parts = chunking.split_with_pauses("第一句。第二句。", tail=0.5)
        self.assertEqual(parts[-1][1], 0.5)
        self.assertEqual(parts[0][1], chunking.SENTENCE_PAUSE)


if __name__ == "__main__":
    unittest.main()
