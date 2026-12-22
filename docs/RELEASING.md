# MdReader Windows x64 发布流程

## 构建与验收

在仓库根目录操作。同步 `res/version.h` 与 `res/mdreader.manifest` 的版本，三段应用版本如 `1.4.0` 对应 Windows 文件版本 `1.4.0.0` 及 Git 标签 `v1.4.0`。正式包采用 Visual Studio 的 x64 静态运行库。使用 CMake、Python 3 和 PowerShell 7.2 或更高版本。

```powershell
cmake -S . -B build/release -A x64
cmake --build build/release --config Release --parallel
cmake -S . -B build/test -A x64 -DMDREADER_TEST=ON
cmake --build build/test --config Release --parallel
./build/test/Release/save_test.exe
python -B tools/smoke.py build/test/Release/MdReader.exe
python -B tools/update_smoke.py build/test/Release/MdReader.exe
```

更新测试在临时目录中使用独立桌面、本地数据和一次性测试密钥，覆盖清单验签、版本检查、下载损坏、只读程序、取消保存、多标签恢复和新版启动失败回退。MinGW-w64 仍可执行 `sh build.sh`，输出 `build/MdReader.exe`。

测量首帧时用独立构建目录并传入 `-DMDREADER_BENCH=ON`，按 `tools/bench.c` 开头的命令编译工具。运行 `build/bench.exe <基准版路径> samples/sample.md --paint`，比较同机 7 次的窗口可见、首帧和 1 秒后内存中位数。

GitHub Actions 的 [Windows x64 工作流](../.github/workflows/windows.yml) 只构建和测试，不接触发行私钥，不发布。正式程序和测试程序必须分开，测试版及基准测试版带有 PrivateBuild 标记，打包脚本会拒绝。

## 本地打包与复验

在 Windows 上使用 PowerShell 7.2 以上版本的 `pwsh`。检查发行代码和构建结果。若已取得 Windows 发布者签名，先对最终 EXE 完成 Authenticode 签名和时间戳，再给下方命令加上 `-RequireAuthenticode`。没有证书时，应用内更新清单仍可独立签名，Windows 可能继续提示未知发布者。

```powershell
./tools/package.ps1 -CheckOnly -Exe build/release/Release/MdReader.exe
./tools/package.ps1 -Exe build/release/Release/MdReader.exe -Notes '新增手动更新，优化字号面板和文档保存。'
./tools/package.ps1 -Exe dist/v1.4.0/MdReader.exe -Verify dist/v1.4.0/update.txt
```

签名步骤只打开当前 Windows 用户的非导出 CNG 密钥 `MdReader.Release.v1`，通过 `res/update-key.h` 的公钥复验。检查和验证操作仅用公钥。若密钥缺失或不匹配，停止发版。**重装系统或换机前**，应先在旧机器保留原密钥，独立安排密钥轮换。轮换需要调整发布脚本，使过渡版由旧密钥签发并在程序中引入新公钥。必须为跳过过渡版的用户保留可验证的升级路径。失去原密钥后，旧版无法验证新密钥签发的清单，需安排一次可信的手动升级。

打包结果位于新的 `dist/v1.4.0/` 目录，指定 `-OutputDirectory` 可以另选新目录。请勿修改已签发文件。发布时将以下三个资源放到同一正式版，确认标签为 `v1.4.0`，再将其设为最新稳定版。

| 文件 | 用途 |
| --- | --- |
| `MdReader-win64.zip` | 手动下载，含 EXE、两份许可、隐私政策和使用说明 |
| `MdReader.exe` | 与 ZIP 内完全相同的程序，安装更新时从 `releases/download/v1.4.0/MdReader.exe` 下载 |
| `update.txt` | 手动检查时通过 `releases/latest/download/update.txt` 获取 |

更新说明使用不超过 80 个 UTF-16 单元的单行纯文本。清单为 UTF-8 无 BOM，六行均以 LF 结束。前五行依次为 `MdReader-win64-v1`、三段版本号、EXE 字节数、完整文件的 SHA-256 小写十六进制以及说明。第六行是对前五行原始字节做 ECDSA P-256/SHA-256 签名后的固定 64 字节 P1363 签名，以 128 个小写十六进制字符表示。客户端只接受不超过 4096 字节的清单和不超过 16 MiB 的程序。

## SignPath 申请准备

当前没有启用或声称已取得 SignPath 服务。根据 [SignPath Foundation 条件](https://signpath.org/terms) 和 [GitHub 构建要求](https://docs.signpath.io/trusted-build-systems/github)，申请前逐项核对以下内容。

- [ ] 证明项目控制权、持续维护和已有公开发行记录，整理下载页、发布记录和可核实的用户采用情况。审批结果由基金会决定。
- [ ] 核对所有组件的许可与来源，包括 md4c、静态工具链运行库和图标。确认 `samples/sample.md` 引用文字、`bladerunner.jpg` 及含这些素材的截图的授权，或替换为可自由分发的原创素材。目前精简包已排除这些文件，仓库和历史发行版仍须单独审查。
- [ ] 确认有道翻译和发音接口使用条件，核对[隐私政策](PRIVACY.md)及卸载说明，并评估联网功能的告知和关闭选项。
- [ ] 明确作者、外部贡献审核人、每次签名的审批人，确认团队在 GitHub 和 SignPath 均开启多因素认证。将[代码签名政策](CODE_SIGNING.md)中的拟议名单更新为实际成员。
- [ ] 在项目首页和各版本下载说明中保留 [Code signing policy](https://github.com/cjbbt001/mdReader/blob/main/docs/CODE_SIGNING.md) 链接。获得服务后，按官方要求补充署名 “Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/)”。
- [ ] 经维护人确认后再[提交申请](https://signpath.org/apply)。获准后配置 GitHub App、可信构建、产物规则及人工审批。使用 GitHub 托管运行器，按官方流程仅提交正式构建的 EXE，限定产品名 `MdReader` 和版本。下载签名结果，检查实际发布者、签名和时间戳，再执行上面的本地打包。

### 申请资料草稿

确保链接指向已经公开的文件后，再使用以下资料。联系人、邮箱、可核实的用户量、维护记录和角色分工应由维护人按实际情况提供。

| 项目资料 | 内容 |
| --- | --- |
| Project | MdReader |
| Source and license | [cjbbt001/mdReader](https://github.com/cjbbt001/mdReader) · [MIT](https://github.com/cjbbt001/mdReader/blob/main/LICENSE) |
| Downloads | [Windows x64 releases](https://github.com/cjbbt001/mdReader/releases) |
| Policies | [Code signing policy](https://github.com/cjbbt001/mdReader/blob/main/docs/CODE_SIGNING.md) · [Privacy policy](https://github.com/cjbbt001/mdReader/blob/main/docs/PRIVACY.md) |
| Signing target | `MdReader.exe`, Windows x64 PE, product name `MdReader` |
| Build | [GitHub Actions workflow](https://github.com/cjbbt001/mdReader/blob/main/.github/workflows/windows.yml), MinGW-w64 |

> MdReader is a portable, native Markdown reader and editor for Windows. It supports preview and source editing, document outlines, formulas and diagrams. Documents stay local. Remote images can load automatically, selected text can be sent to Youdao on request, and users can manually check GitHub Releases for updates. We seek Authenticode signing for the production Windows x64 executable. The application separately checks the signature of its update manifest before installing a new version.
