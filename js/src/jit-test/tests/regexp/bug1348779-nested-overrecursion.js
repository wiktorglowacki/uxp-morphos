// Bug 1348779: a deeply nested pattern must throw (or compile) instead of
// exhausting the native stack while the regexp is compiled.
function test(open, close, depth) {
    try {
        new RegExp(open.repeat(depth) + "a" + close.repeat(depth)).test("a");
    } catch (e) {
        // "too much recursion", "regexp too big" or a parser error are all fine.
    }
}

for (var depth of [1000, 20000, 200000]) {
    test("(", ")", depth);
    test("(?:", ")", depth);
    test("(?=", ")", depth);
    test("(?:", ")*", depth);
}
