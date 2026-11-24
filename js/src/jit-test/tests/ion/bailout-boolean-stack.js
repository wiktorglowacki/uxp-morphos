// Preserve more runtime booleans than PPC has allocatable GPRs across bailout.
function preserveBooleans(values) {
  var b0=values[0];
  var b1=values[1];
  var b2=values[2];
  var b3=values[3];
  var b4=values[4];
  var b5=values[5];
  var b6=values[6];
  var b7=values[7];
  var b8=values[8];
  var b9=values[9];
  var b10=values[10];
  var b11=values[11];
  var b12=values[12];
  var b13=values[13];
  var b14=values[14];
  var b15=values[15];
  var b16=values[16];
  var b17=values[17];
  var b18=values[18];
  var b19=values[19];
  var b20=values[20];
  var b21=values[21];
  var b22=values[22];
  var b23=values[23];
  var b24=values[24];
  values[0]=false;
  bailout();
  return (b0 ? 1 : 0) | (b1 ? 2 : 0) | (b2 ? 4 : 0) | (b3 ? 8 : 0) | (b4 ? 16 : 0) | (b5 ? 32 : 0) | (b6 ? 64 : 0) | (b7 ? 128 : 0) | (b8 ? 256 : 0) | (b9 ? 512 : 0) | (b10 ? 1024 : 0) | (b11 ? 2048 : 0) | (b12 ? 4096 : 0) | (b13 ? 8192 : 0) | (b14 ? 16384 : 0) | (b15 ? 32768 : 0) | (b16 ? 65536 : 0) | (b17 ? 131072 : 0) | (b18 ? 262144 : 0) | (b19 ? 524288 : 0) | (b20 ? 1048576 : 0) | (b21 ? 2097152 : 0) | (b22 ? 4194304 : 0) | (b23 ? 8388608 : 0) | (b24 ? 16777216 : 0);
}
var expected=[4793490, 19173961, 9586980];
for(var call=0;call<2000;call++) {
  var values=[];
  for(var bit=0;bit<25;bit++)values[bit]=((call+bit)%3)===1;
  var actual=preserveBooleans(values);
  assertEq(actual,expected[call%3]);
  assertEq(values[0],false);
}
print("BOOLEAN-STACK-BAILOUT PASS cases=2000");
