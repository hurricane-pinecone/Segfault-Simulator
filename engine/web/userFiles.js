// The game's user files (its saves, see keepUserFiles() in userFolder.h) kept
// in the browser's own storage (IndexedDB), so they're there on the next
// visit. SDL puts every program's user folder under /libsdl; it's loaded from
// storage before the game starts, which waits for it.
Module.preRun = [].concat(Module.preRun || [], function () {
  FS.mkdir("/libsdl");
  FS.mount(IDBFS, { autoPersist: false }, "/libsdl");
  addRunDependency("userFiles");
  FS.syncfs(true, function (error) {
    if (error) console.warn("The game's kept files couldn't be loaded: " + error);
    removeRunDependency("userFiles");
  });
});
