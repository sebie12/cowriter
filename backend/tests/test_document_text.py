import unittest

from backend.documents.chunking import (
    KIND_TABLE,
    KIND_TEXT,
    MAX_TABLE_CHARS,
    TARGET_CHARS,
    chunk_markdown,
)
from backend.documents.otsl import otsl_to_markdown
from backend.documents.tex_text import flatten_math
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


class TexTextTests(unittest.TestCase):
    def test_math_spans_read_as_plain_text(self):
        self.assertEqual(
            flatten_math(r"| Eccentricity, \(e_{b}\) | \(\mathcal{B}(0.867,3.03)\) | \(0.45 \pm 0.01\) |"),
            "| Eccentricity, eb | B(0.867,3.03) | 0.45 ± 0.01 |",
        )
        self.assertEqual(flatten_math(r"$$ \log \mathcal{U}(0.03,80) $$ and \(\varpi\)"), "log U(0.03,80) and ϖ")

    def test_dollar_amounts_and_plain_text_are_left_alone(self):
        for text in ("costs $5 and $6 in total", "no math here_at all"):
            self.assertEqual(flatten_math(text), text)


def sentence(index):
    return f"Sentence {index} talks about commodity futures and contract rolls in detail. "


class ChunkingTests(unittest.TestCase):
    def test_display_formulas_are_never_cut(self):
        sentence = "The model fits every planet pair with a joint likelihood. "
        formula = "$$ " + " + ".join(f"x_{{{i}}}^{{2}}" for i in range(60)) + " $$ (1)"
        text = sentence * 22 + "\n\n" + formula + "\n\n" + sentence * 30

        chunks = chunk_markdown(text)

        self.assertGreater(len(chunks), 2)
        self.assertTrue(all(chunk.text.count("$$") % 2 == 0 for chunk in chunks))
        self.assertTrue(any(formula.split(" (1)")[0] in chunk.text for chunk in chunks))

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

    def test_caption_split_into_label_and_title_lines_stays_with_its_table(self):
        table = "| ITENS | % |\n| --- | --- |\n| Email | 65.2 |"
        for label in ("Tabela 2", "## Tabla 2"):
            text = f"Some prose before.\n\n{label}\n\nAlternativas mais utilizadas\n\n{table}"

            chunks = chunk_markdown(text)

            self.assertEqual([chunk.kind for chunk in chunks], [KIND_TEXT, KIND_TABLE])
            self.assertEqual(chunks[1].text, f"{label}\n\nAlternativas mais utilizadas\n\n{table}")
            self.assertEqual(chunks[0].text, "Some prose before.")

    def test_a_title_line_without_a_label_is_not_a_caption(self):
        table = "| A | B |\n| --- | --- |\n| 1 | 2 |"
        chunks = chunk_markdown(f"Intro.\n\nNot a caption\n\n{table}")

        self.assertEqual(chunks[1].text, table)

    def test_ocr_table_parts_carry_the_tables_text_layer(self):
        header = "| Market | Gain |\n| --- | --- |\n"
        rows = "".join(f"| market number {i:03d} with a long name | {i}.5 |\n" for i in range(150))
        table = f"{header}{rows}".strip()
        text = f"Intro.\n\n{table}\n\nOutro."
        start = text.index("| Market")

        chunks = chunk_markdown(text, None, [(start, start + len(table), "Market Gain glued words")])

        tables = [chunk for chunk in chunks if chunk.kind == KIND_TABLE]
        self.assertGreater(len(tables), 1)
        self.assertTrue(all(chunk.search_text == "Market Gain glued words" for chunk in tables))
        self.assertTrue(all(chunk.search_text is None for chunk in chunks if chunk.kind == KIND_TEXT))

    def test_empty_text_has_no_chunks(self):
        self.assertEqual(chunk_markdown("  \n\n "), [])


if __name__ == "__main__":
    unittest.main()
