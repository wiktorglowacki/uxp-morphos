function ok(v, msg) {
  client.postMessage({status: "ok", result: !!v, message: msg});
}

var client;
onmessage = function(e) {
  if (e.data.message == "start") {
    self.clients.matchAll().then(function(clients) {
      client = clients[0];
      ok(!("close" in self), "ServiceWorkerGlobalScope does not expose close");
      ok(!Object.prototype.hasOwnProperty.call(WorkerGlobalScope.prototype, "close"),
         "WorkerGlobalScope.prototype does not expose close");
      client.postMessage({status: "done"});
    });
  }
}
