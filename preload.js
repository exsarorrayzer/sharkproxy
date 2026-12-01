'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('shark', {
  getSettings: () => ipcRenderer.invoke('settings:get'),
  saveSettings: (settings) => ipcRenderer.invoke('settings:save', settings),

  detectCompiler: () => ipcRenderer.invoke('builder:detect'),
  build: (opts) => ipcRenderer.invoke('builder:build', opts),
  pickOutput: () => ipcRenderer.invoke('dialog:pick-output'),
  openFolder: (p) => ipcRenderer.invoke('shell:open-path', p),

  getSchema: () => ipcRenderer.invoke('schema:get'),

  onBuildLog: (cb) => {
    const handler = (_e, line) => cb(line);
    ipcRenderer.on('builder:log', handler);
    return () => ipcRenderer.removeListener('builder:log', handler);
  }
});
