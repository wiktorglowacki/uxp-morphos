// Bug 1385112 / 1383951: a \u{...} escape longer than 255 characters must be
// skipped completely (the skip count was a uint8_t).
var zeros = "0".repeat(300);
assertEq(eval("var \\u{" + zeros + "41} = 7; A"), 7);
assertEq(eval("var b\\u{" + zeros + "42} = 8; bB"), 8);
