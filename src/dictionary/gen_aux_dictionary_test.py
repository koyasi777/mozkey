# Copyright 2026 Mozkey contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Regression tests for the streaming auxiliary dictionary index."""

from pathlib import Path
import random
import tempfile
import unittest

from dictionary import gen_aux_dictionary as gen


class AuxiliaryIndexTest(unittest.TestCase):

  def setUp(self):
    tmp = tempfile.TemporaryDirectory()
    self.addCleanup(tmp.cleanup)
    self.root = Path(tmp.name)

  def write(self, name, text):
    path = self.root / name
    path.write_text(text, encoding='utf-8')
    return path

  def test_query_pairs_include_source_duplicates_and_manual_destinations(self):
    aux = self.write('aux', '# header\nよみ\t読み\tよむ\t読む\t-1\n')
    words = self.write('manual', '\n# words\nかく\t書く\t一般\n')
    pairs = gen.LookupPairs(aux, [words])
    self.assertEqual(pairs, {('よみ', '読み'), ('よむ', '読む'), ('かく', '書く')})
    index = gen.Dictionary(pairs)
    index.Parse([
        self.write('a', 'よむ\t8\t1\t4\t読む\nよむ\t9\t9\t10\t読む\n'),
        self.write('b', 'よみ\t9\t9\t0\t読み\nかく\t7\t7\t1\t書く\n'),
    ])
    dest = gen.AuxDictionary(index)
    dest.Parse(aux, strict=True)
    self.assertEqual(dest.aux_list, [['よみ', '8', '1', '3', '読み']])
    self.assertTrue(index.Exists('かく', '書く', '7', '7'))

  def test_quantiles_count_unqueried_pairs_with_multiplicity(self):
    index = gen.Dictionary(set())
    index.Parse([self.write('base', 'x\t1\t1\t-1\tA\n' * 3 +
                            'y\t1\t1\t2\tB\nz\t1\t1\t7\tC\n' +
                            'k\t1\t2\t-99\tD\n')])
    self.assertFalse(index.data)
    self.assertFalse(index.entry_set)
    self.assertEqual([index.GetCost('1', r) for r in (-1, .5, .75, 2)],
                     [-1, -1, 2, 7])

  def test_multiple_files_preserve_selection_and_cost_order(self):
    rng = random.Random(22)
    rows = [(str(i % 7), str(i % 4), str(i % 5), rng.randrange(-150, 500),
             str(i % 3)) for i in range(2000)]
    paths = [self.write(str(k), ''.join(
        '\t'.join(map(str, row)) + '\n' for row in rows[k:k + 500]))
             for k in range(0, len(rows), 500)]
    index = gen.Dictionary({('1', '1'), ('6', '0')})
    index.Parse(paths)
    self.assertEqual([e.cost for e in index.GetDataList('6', '0')],
                     [r[3] for r in rows if (r[0], r[4]) == ('6', '0')])
    for pos in ['0', '1', '2', '3']:
      costs = sorted(r[3] for r in rows if r[1] == r[2] == pos)
      for ratio in (0, .1, .5, .9, 1):
        self.assertEqual(index.GetCost(pos, ratio),
                         costs[int((len(costs) - 1) * ratio)])

  def test_unqueried_rows_still_validate_cost(self):
    with self.assertRaises(ValueError):
      gen.Dictionary(set()).Parse([self.write('bad', 'a\t1\t2\tbad\tb\n')])


if __name__ == '__main__':
  unittest.main()
