Components.utils.importGlobalProperties(['File']);

addMessageListener("create-file-objects", function(message) {
  let promises = [];
  for (fileName of message.fileNames) {
    promises.push(File.createFromFileName(fileName));
  }

  Promise.all(promises).then(function(files) {
    sendAsyncMessage("created-file-objects", files);
  });
});
