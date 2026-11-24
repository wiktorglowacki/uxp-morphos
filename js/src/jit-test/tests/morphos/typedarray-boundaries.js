// Private MorphOS/PPC native-endian boundary matrix; strict browser tiers.
(function(){
  var tier=typeof MORPHOS_EXPECT_JIT_TIER==='undefined'?null:MORPHOS_EXPECT_JIT_TIER;
  // Only the host harness sets this true. Native MorphOS always defaults BE.
  var little=typeof MORPHOS_MATRIX_HOST_LITTLE_ENDIAN!=='undefined' && MORPHOS_MATRIX_HOST_LITTLE_ENDIAN;
  var cases=[],count=0,failures=0,skipped=[];
  function emit(r){var s='MORPHOS_TYPED_MATRIX '+JSON.stringify(r);if(typeof print==='function')print(s);else dump(s+'\n');}
  function same(a,b){return b!==b?a!==a:a===b&&(b!==0||1/a===1/b);}
  function show(v){return typeof v==='bigint'?String(v)+'n':v!==v?'NaN':v===Infinity?'Infinity':v===-Infinity?'-Infinity':v===0&&1/v<0?'-0':v;}
  function byteArray(view){var a=[],b=new Uint8Array(view.buffer,view.byteOffset,view.byteLength);for(var i=0;i<b.length;++i)a.push(b[i]);return a;}
  function byteOrder(be,width,fixed){var a=be.slice();if(little&&!fixed)for(var i=0;i<a.length;i+=width)a.splice.apply(a,[i,width].concat(a.slice(i,i+width).reverse()));return a;}
  function listSame(a,b){if(a.length!==b.length)return false;for(var i=0;i<a.length;++i)if(!same(a[i],b[i]))return false;return true;}
  function add(name,make,body,value,answer,extra,recoveryAnswer){cases.push({name:name,make:make,body:body,value:value,answer:answer,extra:extra,recoveryAnswer:arguments.length>=7?recoveryAnswer:answer,strictTier:true});}
  function store(type,value,answer,be,name){
    add(name||type,function(){return new globalThisCompat[type](1);},'x[0]=v;return x[0];',value,answer,
      function(x){return {pass:listSame(byteArray(x),byteOrder(be,x.BYTES_PER_ELEMENT)),bytes:byteArray(x),expectedBytes:byteOrder(be,x.BYTES_PER_ELEMENT)};});
  }
  var globalThisCompat=Function('return this')();
  store('Int8Array',-17,-17,[239]);store('Uint8Array',165,165,[165]);store('Uint8ClampedArray',300,255,[255]);
  store('Int16Array',-12345,-12345,[207,199]);store('Uint16Array',43981,43981,[171,205]);
  store('Int32Array',305419896,305419896,[18,52,86,120]);store('Uint32Array',3735928559,3735928559,[222,173,190,239]);
  store('Float32Array',.25,.25,[62,128,0,0]);store('Float64Array',.25,.25,[63,208,0,0,0,0,0,0]);
  store('Float32Array',-0,-0,[128,0,0,0],'Float32-negative-zero');
  store('Float32Array',Infinity,Infinity,[127,128,0,0],'Float32-infinity');
  store('Float32Array',1.401298464324817e-45,1.401298464324817e-45,[0,0,0,1],'Float32-subnormal');
  store('Float64Array',-0,-0,[128,0,0,0,0,0,0,0],'Float64-negative-zero');
  store('Float64Array',Infinity,Infinity,[127,240,0,0,0,0,0,0],'Float64-infinity');
  store('Float64Array',5e-324,5e-324,[0,0,0,0,0,0,0,1],'Float64-subnormal');
  var bigintAvailable=typeof BigInt==='function'&&typeof BigInt64Array==='function'&&typeof BigUint64Array==='function';
  if(bigintAvailable){
    store('BigInt64Array',BigInt('-81985529216486895'),BigInt('-81985529216486895'),[254,220,186,152,118,84,50,17]);cases[cases.length-1].strictTier=false;
    store('BigUint64Array',BigInt('81985529216486895'),BigInt('81985529216486895'),[1,35,69,103,137,171,205,239]);cases[cases.length-1].strictTier=false;
  }else skipped.push('BigInt64/BigUint64 unavailable');
  function cross(){var b=new ArrayBuffer(4);return {u:new Uint32Array(b),f:new Float32Array(b)};}
  add('Uint32-to-Float32-crossview',cross,'x.u[0]=v;return x.f[0];',1056964608,.5);
  add('Float32-to-Uint32-crossview',cross,'x.f[0]=v;return x.u[0];',.25,1048576000);
  function cross64(){var b=new ArrayBuffer(8);return {u:new Uint32Array(b),f:new Float64Array(b),hi:little?1:0,lo:little?0:1};}
  function bytes64(x){var actual=byteArray(x.f),want=byteOrder([63,208,0,0,0,0,0,0],8);return {pass:listSame(actual,want),bytes:actual,expectedBytes:want};}
  add('Float64-to-Uint32-crossview',cross64,'x.f[0]=v;return x.u[x.hi];',.25,1070596096,bytes64);
  add('Uint32-to-Float64-crossview',cross64,'x.u[x.hi]=v;x.u[x.lo]=0;return x.f[0];',1070596096,.25,bytes64);
  function data(bytes){return function(){var b=new ArrayBuffer(bytes.length),a=new Uint8Array(b);a.set(bytes);return new DataView(b);};}
  add('DataView-Uint32-BE',data([18,52,86,120]),'return x.getUint32(0,false);',0,305419896);
  add('DataView-Uint32-LE',data([18,52,86,120]),'return x.getUint32(0,true);',0,2018915346);
  add('DataView-Float32-BE',data([62,128,0,0]),'return x.getFloat32(0,false);',0,.25);
  add('DataView-Float32-LE',data([62,128,0,0]),'return x.getFloat32(0,true);',0,4.600462858378374e-41);
  add('DataView-Float64-BE',data([63,208,0,0,0,0,0,0]),'return x.getFloat64(0,false);',0,.25);
  function dvStore(name,bytes,body,value,answer,want){add(name,data(bytes),body,value,answer,function(x){var actual=byteArray(x);return {pass:listSame(actual,want),bytes:actual,expectedBytes:want};});}
  dvStore('DataView-store-Float32-BE',[0,0,0,0],'x.setFloat32(0,v,false);return x.getFloat32(0,false);',.25,.25,[62,128,0,0]);
  dvStore('DataView-store-Float32-LE',[0,0,0,0],'x.setFloat32(0,v,true);return x.getFloat32(0,true);',.25,.25,[0,0,128,62]);
  dvStore('DataView-store-Float64-BE',[0,0,0,0,0,0,0,0],'x.setFloat64(0,v,false);return x.getFloat64(0,false);',.25,.25,[63,208,0,0,0,0,0,0]);
  function overlap(type,values,want){
    add(type+'-overlapping-set',function(warm){var a=new globalThisCompat[type](4);a.set(warm?[1,1,1,1]:values);return a;},
      'x.set(x.subarray(0,3),1);return x[0];',0,values[0],function(x){var a=[];for(var i=0;i<x.length;++i)a.push(x[i]);return {pass:listSame(a,want),values:a.map(show)};},1);
  }
  overlap('Int32Array',[17,34,51,68],[17,17,34,51]);overlap('Float32Array',[.25,.5,-.5,1],[.25,.25,.5,-.5]);overlap('Float64Array',[.25,.5,-.5,1],[.25,.25,.5,-.5]);
  add('Uint16-to-Uint32-mixed-overlap',function(warm){var b=new ArrayBuffer(24),d=new Uint32Array(b),s=new Uint16Array(b,0,3);if(!warm)d.set([287454020,1432778632,2578103244,0,0,0]);return {d:d,s:s};},
    'x.d.set(x.s,1);return x.d[1];',0,little?13124:4386,function(x){var a=[],want=little?[287454020,13124,4386,30600]:[287454020,4386,13124,21862];for(var i=0;i<4;++i)a.push(x.d[i]);return {pass:listSame(a,want),values:a,expectedValues:want};},0);
  add('Uint32-to-Float32-mixed-overlap',function(warm){var b=new ArrayBuffer(24),d=new Float32Array(b),s=new Uint32Array(b,0,3);if(!warm)s.set([1,2,3]);return {d:d,s:s};},
    'x.d.set(x.s,1);return x.d[3];',0,3,function(x){var a=[x.d[1],x.d[2],x.d[3]];return {pass:listSame(a,[1,2,3]),values:a};},0);
  function sort(type,values,want){add(type+'-numeric-sort',function(warm){var a=new globalThisCompat[type](values.length);a.set(warm?values.map(function(){return 1;}):values);return a;},
    'x.sort();return x[0];',0,want[0],function(x){var a=[];for(var i=0;i<x.length;++i)a.push(x[i]);return {pass:listSame(a,want),values:a.map(show)};},1);}
  sort('Uint16Array',[256,1,4660,2],[1,2,256,4660]);sort('Float32Array',[3,-0,NaN,1,0,-1],[-1,-0,0,1,3,NaN]);
  var atomicAvailable=typeof SharedArrayBuffer==='function'&&typeof Atomics==='object';
  if(atomicAvailable){try{new SharedArrayBuffer(4);}catch(e){atomicAvailable=false;skipped.push('SharedArrayBuffer unavailable: '+String(e));}}
  if(atomicAvailable){['Int16Array','Int32Array','Uint32Array'].forEach(function(type){
    function make(){return new globalThisCompat[type](new SharedArrayBuffer(4));}
    add(type+'-ordinary-store-atomic-load',make,'x[0]=v;return Atomics.load(x,0);',4660,4660);
    add(type+'-atomic-store-add-ordinary-load',make,'Atomics.store(x,0,v);Atomics.add(x,0,1);return x[0];',4660,4661);
  });}else skipped.push('Atomics/SharedArrayBuffer tests unavailable');
  for(var ci=0;ci<cases.length;++ci){
    var c=cases[ci],state={beforeJit:false,beforeIon:false,afterJit:false,afterIon:false};
    var body=c.body.replace(/return ([^;]+);/g,'var result=$1;');
    var op=new Function('x','v','s',"s.beforeJit=typeof inJit==='function'&&inJit()===true;s.beforeIon=typeof inIon==='function'&&inIon()===true;"+body+
      ";s.afterJit=typeof inJit==='function'&&inJit()===true;s.afterIon=typeof inIon==='function'&&inIon()===true;return result;");
    var warm=c.make(true),warmValue=c.value,warmResult;
    // Warm the same operation/type/value, restoring the edge fixture afterward.
    for(var j=0;j<4000;++j)warmResult=op(warm,warmValue,state);
    var warmIon=state.afterIon,warmJit=state.afterJit,x=c.make(false),value=op(x,c.value,state);
    var edge={beforeIon:state.beforeIon,beforeJit:state.beforeJit,afterIon:state.afterIon,afterJit:state.afterJit};
    var detail=c.extra?c.extra(x):{pass:true};
    var recovery=op(c.make(true),warmValue,state);
    var expectedRecovery=c.recoveryAnswer;
    var warmPass=same(warmResult,expectedRecovery);
    var tierPass=!c.strictTier||tier===null||warmIon===(tier===2)&&warmJit===(tier>=1)&&edge.beforeIon===(tier===2)&&edge.beforeJit===(tier>=1);
    var pass=same(value,c.answer)&&detail.pass&&same(recovery,expectedRecovery)&&warmPass&&tierPass;
    ++count;if(!pass)++failures;
    emit({name:c.name,expected:show(c.answer),actual:show(value),pass:pass,tierPass:tierPass,tierRequired:c.strictTier,warmPass:warmPass,warmIon:warmIon,warmJit:warmJit,
      beforeIon:edge.beforeIon,beforeJit:edge.beforeJit,afterIon:edge.afterIon,afterJit:edge.afterJit,recovery:same(recovery,expectedRecovery),detail:detail});
  }
  var options=typeof getJitCompilerOptions==='function'?getJitCompilerOptions():null;
  var optionPass=tier===null||options&&options['baseline.enable']===(tier>=1?1:0)&&options['ion.enable']===(tier===2?1:0);
  if(!optionPass)++failures;
  emit({summary:true,cases:count,declaredCases:cases.length,failures:failures,tier:tier,optionPass:!!optionPass,atomics:atomicAvailable,bigint:bigintAvailable,skipped:skipped,hostLittleEndian:!!little});
  if(failures)throw new Error('typed matrix failures: '+failures);
})();
