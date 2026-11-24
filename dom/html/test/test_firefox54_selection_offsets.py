#!/usr/bin/env python3
"""Exercise the real text-control offset helper and its refcount-free path."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'dom/base/nsContentUtils.cpp'
text = source.read_text()
start = text.index('nsContentUtils::GetSelectionInTextControl(')
method = text[start:text.index('\n}', start) + 2]
check = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
int refOps = 0, virtualTypeQueries = 0;
#define MOZ_ASSERT(v) assert(v)
#define NS_ASSERTION(v,msg) assert(v)
struct nsINode {enum {eTEXT = 1};};
struct nsIContent : nsINode {
  bool element;
  uint32_t length;
  nsIContent(bool e, uint32_t l = 0) : element(e), length(l) {}
  void AddRef() { ++refOps; }
  void Release() { ++refOps; }
  bool IsNodeOfType(int) { ++virtualTypeQueries; return !element; }
  bool IsElement() { return element; }
  uint32_t Length() { return length; }
};
struct Element : nsIContent {
  nsIContent* first = nullptr;
  Element() : nsIContent(true) {}
  unsigned GetChildCount() { return first ? 1 : 0; }
  nsIContent* GetFirstChild() { return first; }
};
struct Selection {
  unsigned ranges = 1;
  nsINode* anchor;
  nsINode* focus;
  uint32_t start, end;
  unsigned RangeCount() { return ranges; }
  nsINode* GetAnchorNode() { return anchor; }
  nsINode* GetFocusNode() { return focus; }
  uint32_t AnchorOffset() { return start; }
  uint32_t FocusOffset() { return end; }
};
// Only used when checking the previous source: model observable refcount work.
template<class T> struct nsCOMPtr {
  T* p;
  nsCOMPtr(T* a) : p(a) { if (p) ++refOps; }
  ~nsCOMPtr() { if (p) ++refOps; }
  T* operator->() const { return p; }
  operator T*() const { return p; }
};
struct nsContentUtils {
  static void GetSelectionInTextControl(Selection*, Element*, int32_t&, int32_t&);
};
void
''' + method + r'''
int main() {
  Element root;
  nsIContent text(false, 8), br(true);
  Selection sel;
  int32_t a = -1, b = -1;
  sel.anchor = sel.focus = &root;
  sel.start = 2; sel.end = 5;
  sel.ranges = 0;
  nsContentUtils::GetSelectionInTextControl(&sel, &root, a, b);
  assert(a == 0 && b == 0);
  sel.ranges = 1;
  // Empty and BR-only roots have no selectable text.
  for (nsIContent* first : {static_cast<nsIContent*>(nullptr), &br}) {
    root.first = first;
    nsContentUtils::GetSelectionInTextControl(&sel, &root, a, b);
    assert(a == 0 && b == 0);
  }
  root.first = &text;
  struct Endpoint {nsINode* node; uint32_t offset; int32_t expected;};
  Endpoint points[] = {{&root, 0, 0}, {&root, 1, 8}, {&text, 0, 0},
                       {&text, 3, 3}, {&text, 8, 8}, {&br, 0, 8}};
  for (auto x : points) for (auto y : points) {
    sel.anchor = x.node; sel.start = x.offset;
    sel.focus = y.node; sel.end = y.offset;
    nsContentUtils::GetSelectionInTextControl(&sel, &root, a, b);
    assert(a == std::min(x.expected, y.expected));
    assert(b == std::max(x.expected, y.expected));
  }
  assert(refOps == 0);
  assert(virtualTypeQueries == 0);
}
'''
with tempfile.TemporaryDirectory(prefix='selection-offsets-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text('#include <initializer_list>\n' + check)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-Wall', '-Wextra',
                    '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: actual offset helper handles empty/BR/text, 36 endpoint pairs and zero temporary refs/type queries')
