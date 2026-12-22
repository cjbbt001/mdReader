# Code signing policy

MdReader uses a project signing key for its in-app updates. After a manual check, the app verifies the release manifest with its embedded public key. It checks the new EXE against the signed version, length and SHA-256 digest before installation.

**Windows publisher signing is pending.** The project currently makes no claim of SignPath approval or Authenticode coverage. Verify the specific EXE in Windows under Properties → Digital Signatures. Use the [project releases](https://github.com/cjbbt001/mdReader/releases) as the download source.

## Release responsibilities

The proposed author, reviewer of outside contributions and release approver is the repository owner [@cjbbt001](https://github.com/cjbbt001). Confirm role assignments and multi-factor authentication before enabling external signing. Review contributions from other authors, including build scripts and workflow changes. Review the source revision and CI results and approve each signing request individually.

The Windows build workflow checks production and isolated test builds. Only the production executable is eligible for release. If an Authenticode signature is applied, it must be verified before generating the update manifest.

## 中文说明

应用内更新使用项目密钥验证清单，再核对新版程序的版本、大小和 SHA-256。Windows 发布者签名仍在准备中，未声明获得 SignPath 批准。可在 EXE 的「属性 → 数字签名」中核对具体文件。申请前需确认维护人、审核人、发布审批人的名单及多因素认证状态。每次签名前均需审核相关代码、构建记录和待发布文件。

[Privacy policy · 隐私政策](PRIVACY.md) · [Release process · 发布流程](RELEASING.md)
