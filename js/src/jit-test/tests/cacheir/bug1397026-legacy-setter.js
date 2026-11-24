// |jit-test| --no-ion; --baseline-eager
// Bug 1397026 (BlueFox, follow-up review F3): an object-literal JSOP_INITPROP
// must define an own property even when a scripted setter with Baseline code
// sits on the proto chain; the pre-CacheIR Baseline accessor stub
// (TryAttachSetAccessorPropStub) must not be attached for init ops. The setter
// is on Object.prototype and the literal has a computed key (NEWINIT, no
// template shape, no __proto__ mutation that would make the chain uncacheable).
var calls = 0;
Object.defineProperty(Object.prototype, "x", { set: function(v) { calls++; }, configurable: true });
var t = {};
for (var j = 0; j < 20; j++) t.x = j;      // the scripted setter gets Baseline code
calls = 0;
for (var i = 0; i < 50; i++) {
    var o = { ["y"]: 0, x: i };            // NEWINIT, no own x before the INITPROP
    var d = Object.getOwnPropertyDescriptor(o, "x");
    assertEq(d !== undefined && d.value === i, true);
}
assertEq(calls, 0);
