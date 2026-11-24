// The Firefox54 Latin1 case fix must preserve later backwards matching.
for (var flags of ["i", "iu"]) {
    assertEq(new RegExp("(?<=\\u039C)x", flags).test("\xB5x"), true);
    assertEq(new RegExp("(?<=\\u039C)x", flags).test("yx"), false);
    assertEq(new RegExp("(?<=(\\u039C)+)x", flags).test("\xB5\xB5x"), true);
    assertEq(new RegExp("(?<=x)(\\u039C)+", flags).test("x\xB5"), true);
}
assertEq(/(?<=\u017F)x/iu.test("sx"), true);
assertEq(/(?<=\u017F)x/i.test("sx"), false);
assertEq(/(?<=\u212A)x/iu.test("kx"), true);
assertEq(/(?<=\u212A)x/i.test("kx"), false);

if (typeof reportCompare === "function")
    reportCompare(0, 0);
