# MdReader

Windows 下的轻量 Markdown 阅读与编辑器。单个 `1.4 MiB` 原生可执行文件，基于 Win32、Direct2D、DirectWrite 与 md4c，冷启动约 30 ms，无需任何运行库，解压即用。

![MdReader 浅色阅读界面](docs/screenshot.png)

## 特点

- **读的时候干净，改的时候顺手**：默认隐藏多余控件，把文件拖进窗口就能看；在预览里直接点进任意段落即可行内编辑，按 `Esc` 或点开别处恢复排版。
- **双模式编辑**：按 `Ctrl+E` 或点击顶栏图标在预览与源码模式间切换。源码模式采用等宽纯文本排版、行号标注与自动换行，与预览共享撤销记录。
- **克制的黑白灰界面**：浅色 / 深色主题一键切换，支持单行多标签与溢出列表；格式工具栏按需点击 `Aa` 呼出；大纲面板支持左右拖拽调节宽度。
- **自动同步外部改动**：文件被其他工具修改并保存后约 1 秒内自动刷新，尽量保持当前阅读位置；本地存在未保存修改时会保留当前内容。
- **完整的日常 Markdown**：支持标题、列表、任务复选框、引用、表格、代码块高亮、页内锚点与相对链接跳转；支持本地与网络图片显示，粘贴、拖入或点选的本地图片自动归档到同级 `<文档名>.assets/` 目录（未保存文档会先暂存，保存时自动迁移）。

| 悬浮格式栏、行内编辑与大纲 | 源码模式（等宽 + 自动换行） |
| :---: | :---: |
| ![悬浮格式栏与大纲](docs/outline.png) | ![源码模式](docs/source.png) |

![深色模式](docs/dark.png)

## 下载与使用

前往 [GitHub Releases](https://github.com/cjbbt001/mdReader/releases) 下载压缩包，解压后直接运行 `MdReader.exe`。

常用命令行参数：

```powershell
MdReader.exe path\to\file.md     # 直接打开指定文件
MdReader.exe --dark / --light    # 指定深色或浅色主题
MdReader.exe --register          # 注册为 .md 可选打开方式（--unregister 移除）
```

## 快捷键

| 快捷键 | 功能 | 快捷键 | 功能 |
| --- | --- | --- | --- |
| `Ctrl+N` / `Ctrl+W` | 新建 / 关闭标签 | `Ctrl+Tab` | 切换标签 |
| `Ctrl+O` / `Ctrl+S` | 打开 / 保存 | `Ctrl+E` | 预览 / 源码切换 |
| `Ctrl+J` | 打开 / 收起大纲 | `Ctrl+F` | 页内查找（`F3` / `Shift+F3` 跳转） |
| `Ctrl+B` / `Ctrl+I` | 加粗 / 斜体 | `Ctrl+K` | 插入链接 |
| `Ctrl+Z` / `Ctrl+Y` | 撤销 / 重做 | `Esc` | 退出行内编辑或查找 |

## 从源码构建

使用 MinGW-w64（或便携版 `w64devkit`）：

```sh
sh build.sh
```

或使用 Visual Studio 2022 + CMake：

```powershell
cmake -S . -B build/msvc -G "Visual Studio 17 2022" -A x64
cmake --build build/msvc --config Release
```

说明：网络图片仅在文档包含远程图片链接时按需加载；Markdown 解析基于 [md4c](https://github.com/mity/md4c)（MIT 许可）。
