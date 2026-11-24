#!/usr/bin/env python3
"""Check the -x baseline guard: run the fixture with node and count the cases.

The stub only supplies print(); every other global comes from the new
context, so the fixture's own check() is the oracle.  baseline/ion are not
reachable under node, so the tier fields stay untested here -- this proves
the answers and the case count, not a native tier.
"""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else here / "arithmetic-boundaries.js"

driver = r"""
const fs = require('fs'), vm = require('vm');
const source = fs.readFileSync(process.argv[2], 'utf8');
const rows = [];
const emit = text => rows.push(JSON.parse(String(text).replace('MORPHOS_ARITHMETIC ', '')));
vm.runInNewContext(source, {print: emit, dump: emit}, {timeout: 120000});
process.stdout.write(JSON.stringify(rows));
"""

with tempfile.TemporaryDirectory() as scratch:
    script = Path(scratch) / "driver.js"
    script.write_text(driver)
    run = subprocess.run(
        ["node", str(script), str(fixture)], capture_output=True, text=True
    )
if run.returncode:
    sys.exit("fixture failed under node:\n" + run.stdout + run.stderr)

rows = json.loads(run.stdout)
cases = [row for row in rows if "operation" in row]
summary = [row for row in rows if row.get("summary")]
assert len(summary) == 1, summary
assert summary[0]["failures"] == 0, summary[0]
assert summary[0]["cases"] == len(cases) == 149, (summary[0], len(cases))

negate = [row for row in cases if row["operation"] == "negate"]
assert len(negate) == 4, negate
by_input = {row["input"]: row for row in negate}
assert set(by_input) == {"+0", "-0", "2147483647", "-2147483648"}, by_input
assert by_input["-2147483648"]["expected"] == "2147483648", by_input["-2147483648"]
assert by_input["-2147483648"]["actual"] == "2147483648", by_input["-2147483648"]
assert all(row["pass"] and row["recovery"] for row in cases), [
    row for row in cases if not (row["pass"] and row["recovery"])
]
print("negate host check PASS: 149 cases, 0 failures, INT32_MIN -> 2147483648")
