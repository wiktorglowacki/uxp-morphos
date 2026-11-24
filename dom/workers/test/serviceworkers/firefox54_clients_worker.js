onactivate = function(event) { event.waitUntil(clients.claim()); };
onmessage = function(event) {
  event.waitUntil((async function() {
    var list = await clients.matchAll({type: "window", includeUncontrolled: event.data.includeUncontrolled});
    var selected = list.filter(function(client) { return client.url.indexOf(event.data.prefix) === 0; });
    var descriptor = Object.getOwnPropertyDescriptor(Client.prototype, "type");
    event.ports[0].postMessage({closeExposed: "close" in self,
      typeGetter: !!descriptor && typeof descriptor.get === "function" && descriptor.set === undefined,
      clients: selected.map(function(client) { return {url: client.url, type: client.type, focused: client.focused}; })});
  })());
};
