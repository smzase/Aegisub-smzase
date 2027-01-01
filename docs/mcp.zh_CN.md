# 在 Aegisub 中使用 MCP

## 连接 Codex

1. 打开 **首选项 → MCP**。MCP 是「高级」下方的独立页面。
2. 勾选 **在本机启用 MCP**，默认使用 **stdio**。如需通过端口连接，可选择 **Streamable HTTP**。首次启用会自动生成令牌。按需勾选编辑权限和文件权限，点击 **应用**，检查页面上的连接状态。
3. 点击 **复制 Codex 配置**，然后点击 **确定** 关闭首选项。将复制的内容粘贴到 `%USERPROFILE%\.codex\config.toml`。已有 `[mcp_servers.aegisub]` 时，替换该段。
4. 保持 Aegisub 运行，重新连接客户端或重启 Codex。试着输入「列出打开的 Aegisub 项目，检查当前选中的字幕有没有时间重叠或阅读速度过快的问题，标出行号」。

## 连接方式

两种方式共用当前打开的项目、工具和权限。一次启用一种方式。切换方式、更改端口或重新生成令牌后，请重新复制配置并连接。复制出的配置包含令牌。权限变更后，重新连接可刷新工具列表。

**stdio（默认）** 通过标准输入输出收发 UTF-8 JSON-RPC 消息，每行一条。先打开 Aegisub 并启用 stdio，再让客户端启动同一个可执行文件，参数为 `--mcp-stdio`，环境变量 `AEGISUB_MCP_TOKEN` 填写访问令牌。子进程通过 Windows 命名管道或 Unix 域套接字访问编辑器，整个过程无需 TCP 端口。断开客户端只会结束子进程，当前项目可以继续编辑。

在 Codex 中可直接使用 **复制 Codex 配置** 生成带实际路径和令牌的配置。手动填写时可参考以下示例。

```toml
[mcp_servers.aegisub]
command = 'D:\Aegisub\aegisub.exe'
args = ["--mcp-stdio"]
env = { AEGISUB_MCP_TOKEN = "替换为首选项中的访问令牌" }
```

**Streamable HTTP** 的默认地址为 `http://127.0.0.1:42062/mcp`，请求头为 `Authorization: Bearer <令牌>`。服务器仅监听本机 IPv4 回环地址。

## 权限和用法

服务器默认关闭。Windows 版首次启用时提供 19 个只读工具，两项权限可独立开启。

| 权限 | 能做什么 | 可以发给客户端的指令 |
| --- | --- | --- |
| 只读 | 浏览窗口、字幕、样式、脚本属性、附件列表、折叠和历史记录。检查时轴、解析 ASS 标签和卡拉 OK 音节、预览文字转绘图。读取关键帧、PNG 画面、音频片段和波形。 | 读取第 10 到 20 行，逐行对照带字幕画面和原始画面，列出遮挡问题。 |
| 允许编辑 | 增删改字幕、批量替换、平移时间、编辑标签和音节、管理样式、重采样分辨率、选区和折叠、播放、定位、撤销和重做。 | 将选中的对白翻译成简体中文，保留所有 ASS 标签和换行，整批写入，方便一次撤销。 |
| 允许文件操作 | 打开或关闭字幕、视频、音频、时间码和关键帧，保存 ASS 或兼容的 SRT，导出字幕、时间码、关键帧和 WAV 片段。 | 把当前字幕导出到 `D:\字幕\校对版.srt`。 |

编辑权限下还可通过 `run_command` 调用 55 条内置命令，例如按时间排序、合并字幕、按卡拉 OK 音节拆行、吸附到场景或关键帧跳转。`list_commands` 返回命令名称、说明和当前可用状态。

## 调用约定

- 多窗口时，`list_projects` 返回各窗口的 `project_id`。省略该参数时使用最近激活的窗口。写入时可传入上次读取的 `revision` 作为 `expected_revision`，`update_lines` 还支持逐行传入 `expected_id`。版本或行号对应的身份变动时，请重新读取后再修改。
- 字幕行从 1 开始，包含折叠行。视频帧从 0 开始。时间以毫秒表示，ASS 精度为 10 毫秒。正文用 `\N` 换行，在 JSON 字符串中写成 `\\N`。
- `list_lines` 和 `check_subtitles` 每页默认检查或读取 50 行，最多 500 行。把返回的 `next_row` 作为下一次的 `start_row`，直到 `next_row` 为 `null`。批量增删改一次最多 1000 行，单次请求上限为 4 MiB。
- `get_video_frame` 可读取合成画面、原始画面或透明字幕层。`get_audio_clip` 返回 WAV 音频块，`export_audio_clip` 可保存为新文件。单次音频读取最多 30 秒或 800 万个采样值，取较小者。
- 文件操作使用本机绝对路径。替换或关闭字幕前请先保存修改。`save_subtitles` 覆盖文件需要显式传入 `overwrite: true`。导出需要新的目标路径。通过 MCP 打开字幕会跳过关联媒体，打开视频后可单独打开同一文件的音轨。引用自动化脚本的字幕需要在界面中打开。
- 关闭首选项等模态对话框后再操作项目。遇到多音轨选择窗口，请在 Aegisub 中选择音轨。若端口已被占用，在 MCP 页面更换端口并应用。

客户端还可读取 `aegisub://project`、`aegisub://selection`、`aegisub://styles`、`aegisub://script-info`、`aegisub://media` 和 `aegisub://history` 六项资源，或使用 `review_subtitles`、`translate_selection`、`review_sync` 提示模板。
