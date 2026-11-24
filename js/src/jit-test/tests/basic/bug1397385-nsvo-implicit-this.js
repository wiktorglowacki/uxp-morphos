// BlueFox (bug 1397385 follow-up): a strict top-level function of a script run
// on a NonSyntacticVariablesObject (frame scripts) gets the global as implicit
// |this| when called by bare name (Firefox 56; Firefox 57 gives undefined via
// bug 1394490). evalReturningScope runs its script on an NSVO.
evalReturningScope('"use strict"; function f() { return this; } assertEq(f(), this);');
// Baseline (GIMPLICITTHIS -> ImplicitThisOperation):
evalReturningScope('"use strict"; function f() { return this; }' +
                   'for (var i = 0; i < 100; i++) assertEq(f(), this);');
