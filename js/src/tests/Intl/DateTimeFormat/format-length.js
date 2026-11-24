// |reftest| skip-if(!this.hasOwnProperty("Intl"))
// Bug 1346079: the function returned by the format getter and formatToParts
// both take one argument.

var dtf = new Intl.DateTimeFormat("en");
assertEq(dtf.format.length, 1);
assertEq(Intl.DateTimeFormat.prototype.formatToParts.length, 1);
assertEq(typeof dtf.format(), "string");
assertEq(typeof dtf.format(0), "string");

if (typeof reportCompare === "function")
    reportCompare(0, 0, "ok");
