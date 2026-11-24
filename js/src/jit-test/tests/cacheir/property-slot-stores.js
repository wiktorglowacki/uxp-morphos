function store(object, value) { return object.x = value; }
function storeDynamic(object, value) { return object.last = value; }
function makeDynamic() {
    var object = {};
    for (var i = 0; i < 40; i++) object['field' + i] = i;
    object.last = 0;
    return object;
}
var fixed = {x: 0}, dynamic = makeDynamic();
gc();
var symbol = Symbol('stored');
var values = [1, 2.5, '', true, null, undefined, symbol, BigInt(37), {nested: 41}];
for (var i = 0; i < 3000; i++) {
    var value = values[i % values.length];
    assertEq(store(fixed, value), value);
    assertEq(storeDynamic(dynamic, value), value);
    assertEq(fixed.x, value);
    assertEq(dynamic.last, value);
}
for (var i = 0; i < 100; i++) {
    store(fixed, {nested: i});
    storeDynamic(dynamic, {nested: i + 1});
    if (typeof minorgc === 'function') minorgc(); else gc();
    assertEq(fixed.x.nested, i);
    assertEq(dynamic.last.nested, i + 1);
}
var objects = [];
for (var i = 0; i < 200; i++) objects.push({field: i});
function expandoStore(object, value) { object.expando = value; }
for (var i = 0; i < 1000; i++) {
    var value = values[i % values.length];
    expandoStore(objects[195], value);
    assertEq(objects[195].expando, value);
}
