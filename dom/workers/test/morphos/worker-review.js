var round = 0;
var print = function(text) { postMessage(text); };
onmessage = function(event) {
  try {
    importScripts("abi-regressions.js");
    postMessage("DONE " + event.data);
  } catch (error) { postMessage("FAIL " + error + " " + error.stack); }
};
