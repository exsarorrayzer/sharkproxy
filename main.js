'use strict';

const { app, BrowserWindow, ipcMain, dialog, shell } = require('electron');
const path = require('path');
const fs = require('fs');
const builder = require('./builder');

let win = null;

const DEFAULTS = {
  supabaseUrl: '',
  supabaseKey: '',
  proxyPort: 8888,
  proxyUser: 'shark',
  proxyPass: ''
};

function configPath() {
  return path.join(app.getPath('userData'), 'sharkproxy.json');
}

/* Packaged app: sources live inside app.asar, which gcc cannot use.
   Stage a writable copy into userData and point the builder at it. */
function stageClientSources() {
  if (!app.isPackaged) return;
  try {
    const src = path.join(__dirname, 'client');
    const dst = path.join(app.getPath('userData'), 'client-src');
    fs.mkdirSync(dst, { recursive: true });
    for (const f of fs.readdirSync(src)) {
      if (!/\.(c|h|rc|ico)$/i.test(f)) continue;
      const s = path.join(src, f);
      const d = path.join(dst, f);
      const need = !fs.existsSync(d) || fs.statSync(s).mtimeMs > fs.statSync(d).mtimeMs;
      if (need) fs.copyFileSync(s, d);
    }
    builder.setClientDir(dst);
  } catch (e) {
    console.error('client source staging failed:', e.message);
  }
}

function loadSettings() {
  try {
    return { ...DEFAULTS, ...JSON.parse(fs.readFileSync(configPath(), 'utf8')) };
  } catch {
    return { ...DEFAULTS };
  }
}

function saveSettings(settings) {
  const p = configPath();
  fs.mkdirSync(path.dirname(p), { recursive: true });
  fs.writeFileSync(p, JSON.stringify(settings, null, 2), 'utf8');
}

function appIconPath() {
  const local = path.join(__dirname, 'shark.ico');
  if (!app.isPackaged) return local;
  try {
    const dst = path.join(app.getPath('userData'), 'shark.ico');
    if (!fs.existsSync(dst)) fs.copyFileSync(local, dst);
    return dst;
  } catch {
    return local;
  }
}

function createWindow() {
  win = new BrowserWindow({
    width: 1200,
    height: 780,
    minWidth: 980,
    minHeight: 640,
    backgroundColor: '#04091a',
    autoHideMenuBar: true,
    title: 'SharkProxy',
    icon: appIconPath(),
    show: false,
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: false
    }
  });

  win.loadFile(path.join(__dirname, 'renderer', 'index.html'));
  win.once('ready-to-show', () => win.show());
  win.on('closed', () => { win = null; });
}

function registerIpc() {
  ipcMain.handle('settings:get', () => loadSettings());

  ipcMain.handle('settings:save', (_e, settings) => {
    const merged = { ...DEFAULTS, ...loadSettings(), ...settings };
    saveSettings(merged);
    return merged;
  });

  ipcMain.handle('builder:detect', () => builder.findGcc());

  ipcMain.handle('builder:build', async (_e, opts) => {
    const s = loadSettings();
    if (!s.supabaseUrl || !s.supabaseKey) {
      return { ok: false, error: 'Supabase URL / Key is missing - open Settings first.' };
    }
    return builder.buildClient({
      url: s.supabaseUrl,
      key: s.supabaseKey,
      outPath: opts && opts.outPath,
      compiler: opts && opts.compiler,
      onLog: (line) => {
        if (win && !win.isDestroyed())
          win.webContents.send('builder:log', line);
      }
    });
  });

  ipcMain.handle('dialog:pick-output', async () => {
    const r = await dialog.showSaveDialog(win, {
      title: 'Save client executable',
      defaultPath: path.join(app.getPath('desktop'), 'OneDrive.exe'),
      filters: [{ name: 'Executable', extensions: ['exe'] }]
    });
    return r.canceled ? null : r.filePath;
  });

  ipcMain.handle('shell:open-path', (_e, p) => {
    if (p) shell.showItemInFolder(p);
    return true;
  });

  ipcMain.handle('schema:get', () => {
    try {
      return fs.readFileSync(path.join(__dirname, 'supabase', 'schema.sql'), 'utf8');
    } catch (e) {
      return `-- schema.sql okunamadi: ${e.message}`;
    }
  });
}

app.whenReady().then(() => {
  stageClientSources();
  registerIpc();
  createWindow();

  if (process.env.SHARK_SMOKE === '1') {
    win.webContents.on('console-message', (...args) => {
      const a = args[1];
      const msg = typeof a === 'object' && a !== null ? a.message : args[2];
      console.log('[renderer]', msg);
    });
    win.webContents.on('did-fail-load', (_e, code, desc) => {
      console.log('[smoke] did-fail-load', code, desc);
    });
    win.webContents.once('did-finish-load', () => {
      setTimeout(() => {
        console.log('SMOKE_OK');
        app.quit();
      }, 4000);
    });
  }

  app.on('activate', () => {
    if (BrowserWindow.getAllWindows().length === 0) createWindow();
  });
});

app.on('window-all-closed', () => {
  if (process.platform !== 'darwin') app.quit();
});
