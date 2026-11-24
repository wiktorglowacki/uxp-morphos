var calls = 0;
var prototype = {set value(value) { calls++; }};
var symbol = Symbol('init');
Object.defineProperty(prototype, symbol, {set: function() { calls++; }});
function literal(value) { return {__proto__: prototype, value: value}; }
function computed(value) { return {__proto__: prototype, ['value']: value, [symbol]: value}; }
for (var i = 0; i < 2000; i++) {
    var first = literal(i), second = computed(i);
    assertEq(first.value, i);
    assertEq(second.value, i);
    assertEq(second[symbol], i);
    assertEq(Object.prototype.hasOwnProperty.call(first, 'value'), true);
    assertEq(Object.prototype.hasOwnProperty.call(second, 'value'), true);
    assertEq(Object.prototype.hasOwnProperty.call(second, symbol), true);
}
assertEq(calls, 0);
function assignment(object, value) { return object.value = value; }
var receiver = Object.create(prototype);
for (var i = 0; i < 1000; i++) assertEq(assignment(receiver, i), i);
assertEq(calls, 1000);
