import unittest

from backend.documents.chunking import (
    KIND_TABLE,
    KIND_TEXT,
    MAX_TABLE_CHARS,
    TARGET_CHARS,
    chunk_markdown,
)
from backend.documents.otsl import otsl_to_markdown
from backend.documents.vision import clean_formula


class OtslTests(unittest.TestCase):
    def test_converts_cells_and_rows_to_a_markdown_table(self):
        table = otsl_to_markdown(
            "<fcel>Horizon<fcel>Share (%)<nl><fcel>1<fcel>2.7<nl><fcel>22<fcel>53.9<nl>"
        )

        self.assertEqual(table, "\n".join([
            "| Horizon | Share (%) |",
            "| --- | --- |",
            "| 1 | 2.7 |",
            "| 22 | 53.9 |",
        ]))

    def test_merged_cells_repeat_their_value_so_rows_read_alone(self):
        table = otsl_to_markdown(
            "<fcel>Model<fcel>Validation<lcel><nl>"
            "<fcel>A<fcel>0.1<fcel>0.2<nl>"
            "<ucel><fcel>0.3<ecel><nl>"
        )

        self.assertEqual(table.splitlines()[0], "| Model | Validation | Validation |")
        self.assertEqual(table.splitlines()[3], "| A | 0.3 |  |")

    def test_escapes_pipes_and_pads_short_rows(self):
        table = otsl_to_markdown("<fcel>a|b<fcel>c<nl><fcel>only<nl>")

        self.assertIn("a\\|b", table)
        self.assertEqual(table.splitlines()[2], "| only |  |")

    def test_text_without_cells_is_returned_as_is(self):
        self.assertEqual(otsl_to_markdown("  just text \n"), "just text")


class FormulaTests(unittest.TestCase):
    def test_strips_display_and_array_wrappers(self):
        self.assertEqual(
            clean_formula("\\[\\begin{array}{r}{J_{t,q}=F_{t}.}\\end{array}\\]"),
            "J_{t,q}=F_{t}.",
        )

    def test_joins_spaced_out_upright_letters(self):
        self.assertEqual(
            clean_formula("Y^{\\mathrm{f i x e d}}=\\mathrm{s p r e a d~v i s}"),
            "Y^{\\mathrm{fixed}}=\\mathrm{spread~vis}",
        )


def sentence(index):
    return f"Sentence {index} talks about commodity futures and contract rolls in detail. "


class ChunkingTests(unittest.TestCase):
    def test_long_text_becomes_overlapping_windows_ending_on_sentences(self):
        text = "".join(sentence(i) for i in range(120)).strip()

        chunks = chunk_markdown(text)

        self.assertGreater(len(chunks), 3)
        self.assertTrue(all(chunk.kind == KIND_TEXT for chunk in chunks))
        self.assertTrue(all(len(chunk.text) <= TARGET_CHARS for chunk in chunks))
        self.assertTrue(all(chunk.text.endswith(".") for chunk in chunks))
        for previous, current in zip(chunks, chunks[1:]):
            self.assertLess(current.char_start, previous.char_end)  # overlap
        self.assertEqual([chunk.ordinal for chunk in chunks], list(range(len(chunks))))
        for chunk in chunks:
            self.assertEqual(text[chunk.char_start:chunk.char_end].strip(), chunk.text)

    def test_table_is_one_chunk_with_its_caption_and_maps_to_its_page(self):
        page_one = "Intro paragraph about the data."
        table = "| Horizon | Share |\n| --- | --- |\n| 1 | 2.7 |\n| 22 | 53.9 |"
        page_two = f"Table 1: Coverage by horizon.\n\n{table}\n\nAfter the table."
        text = f"{page_one}\n\n{page_two}"

        chunks = chunk_markdown(text, [0, len(page_one) + 2])

        self.assertEqual([chunk.kind for chunk in chunks], [KIND_TEXT, KIND_TABLE, KIND_TEXT])
        self.assertEqual(chunks[1].text, f"Table 1: Coverage by horizon.\n\n{table}")
        self.assertEqual((chunks[0].page_start, chunks[1].page_start, chunks[2].page_end), (1, 2, 2))
        self.assertNotIn("Table 1", chunks[2].text)  # the caption isn't repeated as text

    def test_big_table_is_split_by_rows_with_the_header_repeated(self):
        header = "| Market | RMSE gain (%) |\n| --- | --- |\n"
        rows = "".join(f"| market number {i:03d} with a long name | {i}.5 |\n" for i in range(150))
        text = f"Tabela 2: Ganhos.\n\n{header}{rows}".strip()

        chunks = chunk_markdown(text)

        self.assertGreater(len(chunks), 1)
        self.assertTrue(all(chunk.kind == KIND_TABLE for chunk in chunks))
        for chunk in chunks:
            self.assertTrue(chunk.text.startswith(f"Tabela 2: Ganhos.\n\n{header}"))
            self.assertLessEqual(len(chunk.text), MAX_TABLE_CHARS)
        all_rows = "".join(chunk.text.split(header, 1)[1] + "\n" for chunk in chunks)
        self.assertEqual(all_rows, rows)

    def test_empty_text_has_no_chunks(self):
        self.assertEqual(chunk_markdown("  \n\n "), [])


if __name__ == "__main__":
    unittest.main()
