# 隐私政策 · Privacy policy

MdReader 在本机读取和编辑文档，不需要账号，无使用情况遥测。下面列出程序何时联网、哪些信息可能离开电脑。

| 功能 | 涉及的信息与选择 |
| --- | --- |
| 远程图片 | 打开或恢复包含网络图片的文档时，可能自动请求图片地址。图片服务器可收到 IP、请求路径、查询参数等信息，具体政策由图片来源决定。处理不可信文档时，可先离线或移除外链。 |
| 划词翻译与发音 | 触发翻译时，程序向 `dict.youdao.com` 请求所选文本的释义或译文。单词可能自动发音，发音请求也包含单词。可在状态栏「译」菜单中关闭。请避免发送敏感内容。 |
| 检查更新 | 仅手动检查时请求项目的 GitHub Releases 更新清单，确认下载后请求对应版本的 EXE。GitHub 及其分发服务器可收到 IP、请求路径和客户端标识。更新请求不携带文档内容、文件路径或选中文本。 |
| 外部链接 | 主动打开链接时，系统会将目标地址交给关联的浏览器或应用。 |

偏好、最近文件路径、阅读位置和更新重启时的标签路径保存在 `%APPDATA%\MDReader\state.txt`，退出后删除此文件可清除这些记录。草稿图片、发音文件和更新数据可能暂存到本地，异常退出可能留下临时文件。保存时可能在原目录临时创建恢复备份，保存后的附件在文档旁的 `.assets` 目录中。只有主动使用 `--register` 才会注册当前用户的 Markdown 打开方式，可用 `--unregister` 移除。

## English

MdReader reads and edits documents locally, with no account or usage analytics.

- Opening or restoring a document may automatically fetch remote images. Image hosts receive the URL path, query and network information such as the IP address. Each host sets its own policy. Work offline or remove image links before opening untrusted content.
- When you request a translation, Youdao receives the selected text. Automatic and manual pronunciation requests contain the word. Disable translation from the **译** menu in the status bar. Avoid submitting sensitive text.
- Checking for updates manually requests a release manifest from GitHub. Downloading the new EXE requires confirmation. GitHub and its distribution hosts receive network details, the URL path and a client identifier. The updater sends no document contents, local paths or selections.
- Opening external links passes the target to the associated browser or app.

Preferences, recent paths, reading positions and paths used to restore tabs after updates are stored in `%APPDATA%\MDReader\state.txt`. Delete that file while the app is closed to clear them. Draft images, audio and update files may be stored temporarily on disk and can remain after an interrupted session. Saving can create a temporary recovery copy beside the original. Saved attachments live beside their document in a `.assets` folder. Running `--register` adds a per-user Markdown file association, removable with `--unregister`.

[有道词典隐私政策 · Youdao](https://c.youdao.com/dict/law/youdao_dict_privacy.html) · [GitHub Privacy Statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement)
