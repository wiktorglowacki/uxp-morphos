// Follow-ups to bug 1348779. Deeply nested patterns must end in an error (or
// compile) without any pass walking the parse tree past the stack limit:
//  - RegExpQuantifier::ToNode asks its body for CaptureRegisters(), which used
//    to recurse over the whole subtree with no stack check (now cached per
//    node when the tree is built, O(1));
//  - IsAnchoredAtStart/IsAnchoredAtEnd run only after the "too big" check.
//
// The constructor only parses the pattern (iteratively); compilation happens
// at the first match. So building the RegExp never throws for these patterns,
// and the error, if any, comes from the first exec.
//
// Expected with the default stack quota: every exec below throws
// ("regexp too big" or "too much recursion"). A build with a much larger quota
// may compile some of them; then the match result must be correct. Each case
// is linear in the pattern length.

function check(re, input, expected) {
    try {
        assertEq(re.test(input), expected);
    } catch (e) {
        assertEq(e instanceof Error, true);
    }
}

function repeatWrap(open, close, depth) {
    // open^depth "a" close^depth
    return open.repeat(depth) + "a" + close.repeat(depth);
}

// Worker-size case (1 MiB stack): 60000 nested capture groups under one "*".
// Before the cache this recursed 60000 levels in CaptureRegisters() at once.
check(new RegExp("(?:" + repeatWrap("(", ")", 60000) + ")*"), "a", true);

// Main-thread case: 500000 nested disjunctions under one "*" (3 MB pattern).
var depth = 500000;
check(new RegExp("(?:" + "(?:".repeat(depth) + "a" + "|b)".repeat(depth) + ")*"), "a", true);

// Quantifier inside quantifier, 50000 levels (was also quadratic in time).
check(new RegExp(repeatWrap("(?:", ")*", 50000)), "a", true);

// Lookaheads around captures.
check(new RegExp("(?:" + repeatWrap("(?=(", "))", 30000) + ")*"), "a", true);

// Nested disjunctions with anchors: every level is a RegExpDisjunction whose
// IsAnchoredAtStart() recurses into the level below.
check(new RegExp("(?:".repeat(50000) + "^a|^b" + ")|^b".repeat(50000)), "b", true);

// Sanity: the cached capture intervals still clear inner captures per
// iteration, and cached match lengths of captures are right.
assertEq(/(?:(a)|(b))*/.exec("ab")[1], undefined);
assertEq(/(?:(a)|(b))*/.exec("ab")[2], "b");
assertEq(/((a)|b)*/.exec("ab")[2], undefined);
assertEq(/(a*)*/.exec("b")[1], undefined);
assertEq(/(z)((a+)?(b+)?(c))*/.exec("zaacbbbcac").join(","), "zaacbbbcac,z,ac,a,,c");
assertEq(/(?=(a))\1/.exec("a")[1], "a");
