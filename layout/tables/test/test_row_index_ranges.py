#!/usr/bin/env python3
"""Check the real row-index range methods against an eager deletion oracle.

This checks range arithmetic; the registered browser test covers frame linkage.
"""
from pathlib import Path
import subprocess
import tempfile


def method(source, name):
    start = source.index('nsTableFrame::' + name + '(')
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def main():
    source = (Path(__file__).resolve().parent.parent / 'nsTableFrame.cpp').read_text()
    program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <numeric>
#include <random>
#include <vector>
class nsTableFrame {
public:
  std::map<int32_t, int32_t> mDeletedRowIndexRanges;
  void AddDeletedRowIndex(int32_t);
  int32_t GetAdjustmentForStoredIndex(int32_t);
};
'''
    program += '\nvoid\n' + method(source, 'AddDeletedRowIndex')
    program += '\nint32_t\n' + method(source, 'GetAdjustmentForStoredIndex')
    program += r'''
int main() {
  unsigned checks = 0;
  for (unsigned seed = 0; seed < 32; ++seed) {
    nsTableFrame table;
    std::vector<int> order(128), remaining(128);
    std::iota(order.begin(), order.end(), 0);
    std::iota(remaining.begin(), remaining.end(), 0);
    if (seed == 1) std::reverse(order.begin(), order.end());
    if (seed > 1) {
      std::mt19937 rng(seed);
      std::shuffle(order.begin(), order.end(), rng);
    }
    for (int removed : order) {
      table.AddDeletedRowIndex(removed);
      remaining.erase(std::find(remaining.begin(), remaining.end(), removed));
      int index = 0;
      for (int stored : remaining) {
        assert(stored - table.GetAdjustmentForStoredIndex(stored) == index++);
        ++checks;
      }
      int last = -2;
      for (const auto& range : table.mDeletedRowIndexRanges) {
        assert(range.first <= range.second && last < range.first - 1);
        last = range.second;
      }
    }
    assert(table.mDeletedRowIndexRanges.size() == 1);
    assert(table.mDeletedRowIndexRanges.begin()->first == 0);
    assert(table.mDeletedRowIndexRanges.begin()->second == 127);
    table.mDeletedRowIndexRanges.clear();
    assert(table.GetAdjustmentForStoredIndex(127) == 0);
  }
  std::printf("row-index range checks: %u PASS\n", checks);
}
'''
    with tempfile.TemporaryDirectory(prefix='foxglove-row-index-') as directory:
        cpp = Path(directory) / 'ranges.cpp'
        binary = Path(directory) / 'ranges'
        cpp.write_text(program)
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-D_GLIBCXX_DEBUG', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
