function baz() {}
function bar() {}
function foo() { bar() }
foo();

window.bytecodeCacheResult = "compiled script executed";
