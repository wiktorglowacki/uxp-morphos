function store(o,k,v){return o[k]=v;}
var fixed=new Int32Array(new ArrayBuffer(8));
for(var i=0;i<1000;i++)store(fixed,99,17);
var rab=new ArrayBuffer(16,{maxByteLength:32}),tracking=new Int32Array(rab);
assertEq(store(tracking,0,23),23);assertEq(tracking[0],23);
rab.resize(32);assertEq(store(tracking,6,29),29);assertEq(tracking[6],29);
var gsab=new SharedArrayBuffer(16,{maxByteLength:32}),shared=new Int32Array(gsab);
assertEq(store(shared,0,31),31);assertEq(shared[0],31);
gsab.grow(32);assertEq(store(shared,6,37),37);assertEq(shared[6],37);
