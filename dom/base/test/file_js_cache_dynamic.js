window.bytecodeCacheResult = "dynamic import pending";
window.bytecodeCachePromise = import("./file_js_cache_dynamic_module.js")
  .then(function(module) {
    window.bytecodeCacheResult = module.relativeResult;
  }, function(error) {
    window.bytecodeCacheResult = "dynamic import failed: " + error;
  });
