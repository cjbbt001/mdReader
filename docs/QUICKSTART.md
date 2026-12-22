# MdReader · Windows x64

解压到自己可写的文件夹，双击 `MdReader.exe`，按 `Ctrl+O` 打开 Markdown 文件。在顶栏 `Aa` 调整字号，按 `Ctrl+0` 恢复原大小。

- 按 `F1` 或右键标题栏打开「关于与更新」，点击「检查更新」。有新版时，依次点击「下载更新」「重启并更新」。请先保存需要保留的文档。保留程序名 `MdReader.exe`，便于原位升级。
- 无法原位更新时，从 [GitHub Releases](https://github.com/cjbbt001/mdReader/releases) 获取新版，退出后手动替换 EXE。版本低于 1.4.0 时也需手动升级一次。
- 如果曾用 `MdReader.exe --register` 注册当前用户的 Markdown 打开方式，请在移除前执行 `MdReader.exe --unregister`。退出后删除程序文件。要清除偏好和阅读记录，可另删 `%APPDATA%\MDReader\state.txt`。请保留自己的文档和同名 `.assets` 文件夹。

## Quick start

Extract the archive to a writable folder. Run `MdReader.exe`, press `Ctrl+O` to open a document and use `Aa` to adjust font size. `Ctrl+0` resets it.

- Press `F1` or right-click the title bar for About & Updates. Choose **检查更新** to check manually. Save your work before restarting. Keep the filename `MdReader.exe` for in-place updates.
- For older versions or a read-only location, get the new executable from [GitHub Releases](https://github.com/cjbbt001/mdReader/releases) and replace the previous copy after closing the app.
- To remove, first run `MdReader.exe --unregister` if you previously used `--register`. Close the app and delete the program files. Optionally remove `%APPDATA%\MDReader\state.txt` to clear preferences and history. Keep your documents and related `.assets` folders.

[隐私政策 · Privacy policy](PRIVACY.md) · [Code signing policy](https://github.com/cjbbt001/mdReader/blob/main/docs/CODE_SIGNING.md) · [MIT](https://github.com/cjbbt001/mdReader/blob/main/LICENSE) · [md4c](LICENSE-md4c.txt)
