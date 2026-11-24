#!/usr/bin/env python3
"""Compile the actual IDN script-mix check (scriptTable, findScriptIndex,
scriptComboTable, illegalScriptCombo from netwerk/dns/nsIDNService.cpp)
against the real Script enum (intl/unicharutil/util/nsUnicodeScriptCodes.h).
Scripts per character are given by hand (the check takes Script values).
Bug 1353000 missed hunk: with sizeof(scriptTable)/sizeof(int32_t) only the
first 4 entries were searched, so Han, Hiragana, Katakana and Latin fell
into OTHR and a Japanese host such as 例え.テスト was refused as mixed."""
from pathlib import Path
import subprocess, tempfile
p = Path(__file__).resolve().parents[3]
idn = (p / 'netwerk/dns/nsIDNService.cpp').read_text()
codes = (p / 'intl/unicharutil/util/nsUnicodeScriptCodes.h').read_text()
a = codes.index('enum class Script : int16_t {'); enum = codes[a:codes.index('};', a) + 2]
a = idn.index('static const Script scriptTable[] = {')
b = idn.index('#undef BOPO')
table = idn[a:b].replace('bool nsIDNService::illegalScriptCombo(', 'bool IDN::illegalScriptCombo(')
assert 'mozilla::ArrayLength(scriptTable)' in table and 'sizeof(int32_t)' not in table
# Bug 1399939: the shipped default is the Highly Restrictive profile.
import re
alljs = (p / 'modules/libpref/init/all.js').read_text()
default = re.findall(r'^pref\("network\.IDN\.restriction_profile", "(\w+)"\);', alljs, re.M)
assert default == ['high'], default
DEFAULT = {'high': 'eHighlyRestrictiveProfile', 'moderate': 'eModeratelyRestrictiveProfile'}[default[0]]

code = r'''
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <vector>
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
namespace mozilla {
template <typename T, size_t N> constexpr size_t ArrayLength(T (&)[N]) { return N; }
namespace unicode {
''' + enum + r'''
}
}
using mozilla::unicode::Script;
struct IDN {
  enum restrictionProfile { eASCIIOnlyProfile, eHighlyRestrictiveProfile, eModeratelyRestrictiveProfile };
  restrictionProfile mRestrictionProfile;
  bool illegalScriptCombo(Script script, int32_t& savedScript);
};
''' + table + r'''
// The label loop of isLabelSafe, reduced to the script step.
static bool Mixed(IDN::restrictionProfile prof, std::vector<Script> label) {
  IDN idn; idn.mRestrictionProfile = prof;
  int32_t saved = -1;
  for (Script s : label) {
    if (idn.illegalScriptCombo(s, saved)) return true;
  }
  return false;
}
int main() {
  using S = Script;
  const IDN::restrictionProfile profs[] = { IDN::eHighlyRestrictiveProfile, IDN::eModeratelyRestrictiveProfile };
  for (auto prof : profs) {
    // 例え (Han + Hiragana), テスト (Katakana), 例え + Latin, 中国 + Latin,
    // 한국어 + Han, Latin alone: all fine under both profiles.
    CHECK(!Mixed(prof, {S::HAN, S::HIRAGANA}));
    CHECK(!Mixed(prof, {S::KATAKANA, S::KATAKANA, S::KATAKANA}));
    CHECK(!Mixed(prof, {S::HAN, S::HIRAGANA, S::LATIN}));
    CHECK(!Mixed(prof, {S::HAN, S::HAN, S::LATIN}));
    CHECK(!Mixed(prof, {S::HANGUL, S::HAN}));
    CHECK(!Mixed(prof, {S::BOPOMOFO, S::HAN}));
    CHECK(!Mixed(prof, {S::LATIN, S::LATIN}));
    // pаypal (Latin + Cyrillic), Greek + Latin, Cyrillic + Han, Hangul +
    // kana: refused under both.
    CHECK(Mixed(prof, {S::LATIN, S::CYRILLIC, S::LATIN}));
    CHECK(Mixed(prof, {S::GREEK, S::LATIN}));
    CHECK(Mixed(prof, {S::CYRILLIC, S::HAN}));
    CHECK(Mixed(prof, {S::HANGUL, S::HIRAGANA}));
    // Two "other" scripts (Bengali + Thai) are refused under both.
    CHECK(Mixed(prof, {S::BENGALI, S::THAI}));
  }
  // Latin + one other script (super৪.com: Latin + Bengali): only the
  // moderate profile allows it.
  CHECK(Mixed(IDN::eHighlyRestrictiveProfile, {S::LATIN, S::BENGALI}));
  CHECK(!Mixed(IDN::eModeratelyRestrictiveProfile, {S::LATIN, S::BENGALI}));
  // The shipped default (all.js, bug 1399939: "high"): Latin + Cyrillic and
  // Latin + one non-CJK script stay punycode; Han + kana, Han + Hangul and
  // Latin + Han (UTS #39 Highly Restrictive allows Latin with Han, with Han +
  // kana, with Han + Bopomofo, with Han + Hangul) are shown in Unicode.
  const IDN::restrictionProfile def = IDN::''' + DEFAULT + r''';
  CHECK(Mixed(def, {S::LATIN, S::CYRILLIC}));
  CHECK(Mixed(def, {S::LATIN, S::BENGALI}));
  CHECK(Mixed(def, {S::LATIN, S::THAI}));
  CHECK(!Mixed(def, {S::HAN, S::HIRAGANA}));
  CHECK(!Mixed(def, {S::HAN, S::HANGUL}));
  CHECK(!Mixed(def, {S::LATIN, S::HAN}));
  // Every table entry is found at its own index.
  for (size_t i = 0; i < mozilla::ArrayLength(scriptTable); i++) {
    CHECK(findScriptIndex(scriptTable[i]) == int32_t(i));
  }
  CHECK(findScriptIndex(S::THAI) == OTHR);
  printf("PASS IDN script table: all 8 scripts found; Han+kana, Han+Hangul, Latin+Han allowed, Latin+Cyrillic and Greek+Latin refused, Latin+other per profile, default profile high\n");
  return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'probe.cpp'; src.write_text(code)
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Werror', '-Wno-unused-function', '-Wno-unused-macros',
                    # the old sizeof(scriptTable)/sizeof(int32_t) must reach the run-time checks
                    '-Wno-sizeof-array-div',
                    str(src), '-o', str(Path(d) / 'probe')], check=True)
    subprocess.run([str(Path(d) / 'probe')], check=True)
