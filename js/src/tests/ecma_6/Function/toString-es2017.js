// Mozilla bug 1317400: Function.prototype.toString preserves the source text.
function /* preserved */ example ( a ) { return a; }
assertEq(example.toString(), "function /* preserved */ example ( a ) { return a; }");
var arrow = ( a ) => /* body */ a;
assertEq(arrow.toString(), "( a ) => /* body */ a");
var object = { method ( a ) { return a; }, get value () { return 1; } };
assertEq(object.method.toString(), "method ( a ) { return a; }");
assertEq(Object.getOwnPropertyDescriptor(object, "value").get.toString(),
         "get value () { return 1; }");
class /* preserved */ Example { method() {} }
assertEq(Example.toString(), "class /* preserved */ Example { method() {} }");
assertEq(new Function("a", "b", "return a+b").toString(),
         "function anonymous(a,b\n) {\nreturn a+b\n}");
assertEq(/\[native code\]/.test(Math.max.toString()), true);
assertThrowsInstanceOf(() => Function.prototype.toString.call({}), TypeError);
if (typeof reportCompare === "function") reportCompare(true, true);
