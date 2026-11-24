// Mozilla bug 1317382, revision 5a394ec7d209c5edd03760d056fe5fa8dcb9125d.
var buffer = new ArrayBuffer(8);
for (var value of [undefined, NaN, -0.5, 0.9, null]) {
    assertEq(new DataView(buffer, value).byteOffset, 0);
    assertEq(new DataView(buffer, 0, value).byteLength,
             value === undefined ? 8 : 0);
}
assertEq(new DataView(buffer, 1.9, 2.9).byteOffset, 1);
assertEq(new DataView(buffer, 1.9, 2.9).byteLength, 2);
for (var value of [-1, -Infinity, Infinity, 0x100000000, Math.pow(2, 53)]) {
    assertThrowsInstanceOf(() => new DataView(buffer, value), RangeError);
    assertThrowsInstanceOf(() => new DataView(buffer, 0, value), RangeError);
}
var calls = [];
var offset = {valueOf() { calls.push("offset"); return 1; }};
var length = {valueOf() { calls.push("length"); return 2; }};
assertEq(new DataView(buffer, offset, length).byteLength, 2);
assertEq(calls.join(), "offset,length");
// Use the native detachment operation available in each tested environment.
function detach(buffer) {
    if (typeof detachArrayBuffer === "function")
        detachArrayBuffer(buffer);
    else if (typeof buffer.transfer === "function")
        buffer.transfer();
    else
        structuredClone(buffer, {transfer: [buffer]});
}
var detached = new ArrayBuffer(8);
detach(detached);
for (var value of [Math.pow(2, 31), Math.pow(2, 32), Math.pow(2, 53) - 1])
    assertThrowsInstanceOf(() => new DataView(detached, value), TypeError);
for (var value of [-1, Math.pow(2, 53)])
    assertThrowsInstanceOf(() => new DataView(detached, value), RangeError);
var offsetBuffer = new ArrayBuffer(8);
var detachingOffset = {valueOf() { detach(offsetBuffer); return 0; }};
assertThrowsInstanceOf(() => new DataView(offsetBuffer, detachingOffset), TypeError);
for (var length of [1, 99]) {
    var lengthBuffer = new ArrayBuffer(8);
    var detachingLength = {valueOf() { detach(lengthBuffer); return length; }};
    assertThrowsInstanceOf(() => new DataView(lengthBuffer, 0, detachingLength),
                           length == 1 ? TypeError : RangeError);
}

// Keep the fork's later resizable-buffer bounds rechecks in create().
if (typeof ArrayBuffer.prototype.resize === "function") {
    var growing = new ArrayBuffer(4, {maxByteLength: 8});
    var growingOffset = {valueOf() { growing.resize(8); return 6; }};
    var grownView = new DataView(growing, growingOffset);
    assertEq(grownView.byteOffset, 6);
    assertEq(grownView.byteLength, 2);

    var shrinking = new ArrayBuffer(8, {maxByteLength: 8});
    var shrinkingLength = {valueOf() { shrinking.resize(4); return 6; }};
    assertThrowsInstanceOf(() => new DataView(shrinking, 0, shrinkingLength), RangeError);

    var lengthGrowing = new ArrayBuffer(4, {maxByteLength: 8});
    var growingLength = {valueOf() { lengthGrowing.resize(8); return 6; }};
    assertThrowsInstanceOf(() => new DataView(lengthGrowing, 0, growingLength), RangeError);
}
if (typeof reportCompare === "function") reportCompare(true, true);
