load(libdir + "asserts.js");
var Field = new TypedObject.StructType({i: TypedObject.int32, f: TypedObject.float32,
                                       d: TypedObject.float64, any: TypedObject.Any,
                                       ref: TypedObject.Object, text: TypedObject.string});
var target = new Field();
function storeI(o, value) { return o.i = value; }
function storeF(o, value) { return o.f = value; }
function storeD(o, value) { return o.d = value; }
function storeAny(o, value) { return o.any = value; }
function storeRef(o, value) { return o.ref = value; }
function storeText(o, value) { return o.text = value; }
for (var i = 0; i < 1200; i++) {
    assertEq(storeI(target, i), i);
    assertEq(target.i, i);
    assertEq(storeF(target, i + 0.5), i + 0.5);
    assertEq(target.f, i + 0.5);
    assertEq(storeD(target, i + 0.25), i + 0.25);
    assertEq(target.d, i + 0.25);
    var value = [undefined, null, i, "value", {value: i}, BigInt(i)][i % 6];
    assertEq(storeAny(target, value), value);
    assertEq(target.any, value);
    var reference = i % 2 ? null : {value: i};
    assertEq(storeRef(target, reference), reference);
    assertEq(target.ref, reference);
    assertEq(storeText(target, "text" + i), "text" + i);
    assertEq(target.text, "text" + i);
}
storeRef(target, {value: 73});
storeAny(target, {value: 79});
gc();
assertEq(target.ref.value, 73);
assertEq(target.any.value, 79);
var calls = 0;
var converted = {valueOf() { calls++; return 37.5; }};
assertEq(storeD(target, converted), converted);
assertEq(target.d, 37.5);
assertEq(calls, 1);
assertEq(storeD(target, -0), -0);
assertEq(target.d, -0);
assertEq(storeD(target, NaN), NaN);
assertEq(target.d, NaN);
assertThrowsInstanceOf(() => storeI(target, BigInt(1)), TypeError);
assertThrowsInstanceOf(() => storeD(target, Symbol()), TypeError);
var stringValue = {toString() { calls++; return "converted"; }};
assertEq(storeText(target, stringValue), stringValue);
assertEq(target.text, "converted");
assertEq(calls, 2);
