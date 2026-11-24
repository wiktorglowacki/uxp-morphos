// Numeric CacheIR stores retain coercion, buffer and TypedObject fallbacks.
var constructors=[Int8Array,Uint8Array,Uint8ClampedArray,Int16Array,Uint16Array,Int32Array,Uint32Array,Float32Array,Float64Array];
var inputs=[257,-1,2.5,65537,-1,4294967297,-1,1.5,1.25];
var outputs=[1,255,2,1,65535,1,4294967295,1.5,1.25];
for(var c=0;c<constructors.length;c++) {
    var array=new constructors[c](4);
    var store=Function('o','k','v','return o[k]=v;');
    for(var i=0;i<1200;i++) {
        assertEq(store(array,i&3,inputs[c]),inputs[c]);
        assertEq(array[i&3],outputs[c]);
    }
    // Failed RHS number guards must fall through to observable coercion.
    var calls=0, boxed={valueOf:function(){calls++;return 7;}};
    assertEq(store(array,0,boxed),boxed);assertEq(array[0],7);assertEq(calls,1);
    assertEq(store(array,0,'9'),'9');assertEq(array[0],9);
    for(i=0;i<600;i++) assertEq(store(array,99,17),17);
    assertEq(array[99],undefined);
    assertEq(store(array,-1,19),19);assertEq(array[-1],undefined);
}
var clamped=new Uint8ClampedArray(1);
function clampStore(o,k,v){return o[k]=v;}
for(var i=0;i<600;i++){clampStore(clamped,0,3.5);assertEq(clamped[0],4);clampStore(clamped,0,NaN);assertEq(clamped[0],0);}
function fallbackStore(o,k,v){return o[k]=v;}
var rab=new ArrayBuffer(16,{maxByteLength:32}), tracking=new Int32Array(rab);
for(i=0;i<600;i++){fallbackStore(tracking,1,i);assertEq(tracking[1],i);}
rab.resize(4);assertEq(fallbackStore(tracking,1,23),23);assertEq(tracking[1],undefined);
rab.resize(32);assertEq(fallbackStore(tracking,6,29),29);assertEq(tracking[6],29);
var gsab=new SharedArrayBuffer(16,{maxByteLength:32}), shared=new Int32Array(gsab);
for(i=0;i<600;i++){fallbackStore(shared,1,i);assertEq(shared[1],i);}
gsab.grow(32);assertEq(fallbackStore(shared,6,31),31);assertEq(shared[6],31);
for(var C of [BigInt64Array,BigUint64Array]) {
    var big=new C(2), bigint=BigInt(37);
    for(i=0;i<600;i++){assertEq(fallbackStore(big,0,bigint),bigint);assertEq(big[0],bigint);}
}
if(typeof TypedObject!=='undefined') {
    for(var T of [TypedObject.int32,TypedObject.float32,TypedObject.float64]) {
        var A=T.array(4), typed=new A(), typedStore=Function('o','k','v','return o[k]=v;');
        for(i=0;i<1000;i++){assertEq(typedStore(typed,i&3,3),3);assertEq(typed[i&3],3);}
        var threw=false;try{typedStore(typed,7,3);}catch(e){threw=true;}assertEq(threw,true);
    }
}
