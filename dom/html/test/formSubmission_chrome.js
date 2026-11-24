var { classes: Cc, interfaces: Ci, utils: Cu } = Components;
Cu.importGlobalProperties(["File"]);

addMessageListener("files.open", function (message) {
  let promises = [];
  for (let path of message) {
    promises.push(File.createFromFileName(path));
  }

  Promise.all(promises).then(list => {
    sendAsyncMessage("files.opened", list);
  });
});
