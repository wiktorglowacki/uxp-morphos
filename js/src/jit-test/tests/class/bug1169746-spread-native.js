// Bug 1169746 (ICCall_Native part): a spread construct call of a native in
// Baseline must read the callee from below newTarget.
class X extends Array {
    constructor(...args) { super(...args); }
}
function f() {
    var r = 0;
    for (var i = 0; i < 200; i++) {
        var a = [1, 2, 3];
        r += new X(...a).length;
        r += new Array(...a).length;
        r += new Map(...[[[1, 2]]]).size;
    }
    return r;
}
assertEq(f(), 200 * 7);
