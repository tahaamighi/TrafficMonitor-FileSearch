# TrafficMonitor File Search Plugin

A lightweight Windows file search plugin for TrafficMonitor.

## Current implementation

- Direct filesystem scanning; no index and no database.
- Global `Ctrl + Space` hotkey (registered through Windows).
- Search window with live filename matching.
- Double-click a result to open it.
- Plugin menu commands for opening search and settings.
- Settings store search roots in `FileSearch.ini`.
- x64 DLL built by GitHub Actions.

## Build

GitHub Actions checks out the official TrafficMonitor repository to obtain
`include/PluginInterface.h`, then builds this plugin with MSVC on Windows.

After a successful workflow, download the `FileSearchPlugin-x64` artifact.
Copy `FileSearchPlugin.dll` into the `plugins` folder beside `TrafficMonitor.exe`.

## Notes

- The default search root is `%USERPROFILE%`.
- Recursive scans can take time on large drives because there is deliberately
  no index. The UI remains responsive while scanning.
- `Ctrl + Space` may conflict with Windows input-language/IME shortcuts or
  another application. If registration fails, use the plugin menu to open search.
- This is an initial implementation; test it with the TrafficMonitor version
  you use before relying on it.
