// Keep a getter IC on the stack while enabling debugger instrumentation.
var debuggee = newGlobal();
var debuggerObject = new Debugger();
debuggerObject.onEnterFrame = function() {};
debuggee.enableInstrumentation = function() { debuggerObject.addDebuggee(debuggee); };
debuggee.eval(`
    var armed = false;
    var receiver = {get value() {
        if (armed) {
            armed = false;
            enableInstrumentation();
        }
        return 37;
    }};
    function readValue(object) { return object.value; }
    for (var i = 0; i < 1000; i++) assertEq(readValue(receiver), 37);
    armed = true;
    assertEq(readValue(receiver), 37);
    assertEq(readValue(receiver), 37);
`);
debuggerObject.removeAllDebuggees();
