// Mozilla bug 1050755, revision f1c729ad876267a6785eb6475771e3751a557470.
// Omitting month defaults to January; explicitly passing undefined does not.
for (var year of [0, 1, 99, 100, 1970, 2017, -1]) {
    assertEq(Date.UTC(year), Date.UTC(year, 0));
}
assertEq(Date.UTC("2017"), Date.UTC(2017, 0));
assertEq(Number.isNaN(Date.UTC()), true);
assertEq(Number.isNaN(Date.UTC(undefined)), true);
assertEq(Number.isNaN(Date.UTC(2017, undefined)), true);
assertEq(Date.UTC.length, 7);
var conversions = 0;
assertEq(Date.UTC({valueOf() { ++conversions; return 2017; }}), Date.UTC(2017, 0));
assertEq(conversions, 1);
if (typeof reportCompare === "function") reportCompare(true, true);
