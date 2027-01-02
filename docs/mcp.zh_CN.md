# 在 Aegisub 中使用 MCP

## 连接 Codex

1. 打开 **首选项 → MCP**。MCP 是「高级」下方的独立页面。
2. 勾选 **在本机启用 MCP**。新配置默认选择 **stdio**，并勾选 **无头模式（无需打开编辑器）**。要操作当前窗口，取消勾选无头模式。首次启用会自动生成令牌。
3. 按需勾选 **允许编辑字幕、调整选区和控制播放** 和 **允许打开、关闭、保存和导出文件**，点击 **应用**。例如，要在后台打开字幕、校时并另存为 ASS，请勾选这两项。
4. 点击 **复制 Codex 配置**，然后点击 **确定** 关闭首选项。将复制的内容粘贴到 `%USERPROFILE%\.codex\config.toml`。已有 `[mcp_servers.aegisub]` 时，替换该段。
5. 重新连接客户端或重启 Codex。使用无头模式时可以关闭编辑器。连接当前窗口或使用 HTTP 时，请保持编辑器运行。

## 连接方式

传输方式有 **stdio** 和 **Streamable HTTP** 两种。切换传输方式、勾选或取消无头模式、更改端口或重新生成令牌后，请重新复制配置并连接。复制出的配置包含令牌，请勿公开。权限变更后，重新连接可刷新工具列表。

### stdio

客户端通过标准输入输出收发 UTF-8 JSON-RPC 消息，每行一条，无需 TCP 端口。**复制 Codex 配置** 会根据复选框状态填入启动参数。

- **勾选无头模式** 时，客户端通过 `--mcp-headless` 启动后台进程。每个进程有独立的空白项目。请提供本机绝对路径，例如「打开 `D:\字幕\样本.ass`，检查时轴重叠，按行号列出问题」。后台进程跳过自动化脚本和关联媒体，保存时保留原有的 ASS 媒体链接。
- **取消勾选** 时，客户端通过 `--mcp-stdio` 启动子进程，经 Windows 命名管道或 Unix 域套接字访问编辑器。多个客户端可以访问同一窗口中尚未保存的修改。断开后，当前项目可以继续编辑。

**无头模式断开后，未保存的修改会丢失。** 请在断开连接、切换模式、禁用 MCP 或更换令牌前调用 `save_subtitles`。多个进程同时工作时，请分别另存为新的 ASS 文件。各后台进程会在下个请求前重新核对令牌、连接方式和权限。

升级时，已启用的旧版 stdio 配置继续连接编辑器。原先单独选择无头模式的配置会在编辑器启动时自动迁移到 stdio 并勾选无头模式。

手动配置无头模式时可使用下面的示例。使用自定义用户目录时，客户端进程也需使用相同的 `AEGISUB_USER_DIR` 或 `AEGISUB_CONFIG`。

```toml
[mcp_servers.aegisub]
command = 'D:\Aegisub smzase\aegisub smzase.exe'
args = ["--mcp-headless"]
env = { AEGISUB_MCP_TOKEN = "替换为首选项中的访问令牌" }
```

### Streamable HTTP

默认地址为 `http://127.0.0.1:42062/mcp`，请求头为 `Authorization: Bearer <令牌>`。服务器仅监听本机 IPv4 回环地址。若端口已被占用，在 MCP 页面更换端口并应用。

## 权限和用法

MCP 服务默认关闭。Windows 版首次启用时提供 22 个只读工具。编辑和文件权限可以独立开启。开启全部权限后，桌面和无头模式均提供 56 个工具和 84 条内置命令。

| 权限 | 能做什么 | 可以发给客户端的指令 |
| --- | --- | --- |
| 只读 | 浏览项目、字幕、样式、字体、附件、折叠和历史记录。检查时轴和标签，读取画面、字幕边界、波形和静音区间。 | 读取第 10 到 20 行，逐行对照带字幕画面和原始画面，列出遮挡问题。 |
| 允许编辑 | 批量修改字幕，校时，编辑标签和音节，管理样式、附件、选区和折叠，重采样分辨率，控制播放、定位、撤销和重做。 | 将第 3 到 8 行向后平移两帧，先预览每行的新旧时间。 |
| 允许文件操作 | 列出轨道，打开或关闭字幕和媒体，保存字幕，提取附件，导出字幕、时间码、关键帧、PNG 画面和 WAV 片段。 | 把当前字幕导出到 `D:\字幕\校对版.srt`。 |

编辑权限下还可通过 `run_command` 调用内置命令，例如按时间排序、合并字幕、按卡拉 OK 音节拆行、吸附到场景或关键帧跳转。`list_commands` 返回命令名称、说明和当前可用状态。

## 选轨和实时播放

1. 调用 `list_media_tracks` 查看轨道的类型、编号、编码、语言和标题。用 `open_file` 分别打开视频和音频，即使它们来自同一个文件。将所选轨道的 `kind` 和 `index` 分别传给 `kind` 和 `track`。无头模式省略 `track` 时选择首条匹配轨道。Matroska 文件还可打开内嵌的 ASS、SSA 或 UTF-8 文本字幕。
2. 使用 `control_playback` 的 `play` 动作从当前位置播放，或用 `play_line` 播放当前字幕行。无头模式按实时时钟推进播放位置，已加载的音频通过本机设备播放。客户端可用 `get_media_info` 查询位置，调用 `get_video_frame` 并省略帧号和时间来拉取当前画面。画面按请求返回，每次一帧。
3. 使用 `seek_video` 按帧或时间定位。只试听一段音频时，调用 `play_audio` 并传入 `start_ms` 和 `end_ms`。调用 `control_playback` 的 `stop` 动作可同时停止视频和音频。

例如，可以向 Codex 发送「列出 `D:\视频\样片.mkv` 的所有轨道，打开视频和日语音轨，试听第 5 到 10 秒，再找出前 30 秒内持续至少 300 毫秒的静音段」。

## 校时、画面和字体

- `shift_times` 可按 `delta_ms` 或 `delta_frames` 平移，二选一。按帧平移使用项目时间码，支持可变帧率。`retime_lines` 根据两对时间点校正偏移和漂移。`process_timing` 可延长行首行尾、消除短间隙或重叠，再吸附到关键帧。这三个工具都支持 `preview: true`，实际应用后可一次撤销整批修改。
- `detect_silence` 按 10 毫秒窗口检测静音，默认阈值为 −45 dBFS，最短持续时间为 150 毫秒。`get_subtitle_bounds` 返回指定时刻所有可见字幕的整体边界和到画面四边的距离，单位为原视频像素。`export_video_frame` 默认按原分辨率导出 PNG。
- `create_style` 可用 `copy_from` 复制已有样式。`list_fonts` 统计样式和行内标签引用的字体及对应行号。字体清单反映字幕中的声明，系统安装情况需另行核对。
- `add_attachment` 嵌入字体或图片，需同时允许编辑和文件操作。`extract_attachment` 需要文件权限，`delete_attachment` 需要编辑权限。嵌入或提取单个附件的上限为 32 MiB。删除后请用 `list_attachments` 刷新编号。

## 调用约定

- 多窗口时，`list_projects` 返回各窗口的 `project_id`。省略该参数时使用最近激活的窗口。写入时可传入上次读取的 `revision` 作为 `expected_revision`，`update_lines` 还支持逐行传入 `expected_id`。版本或行号对应的身份变动时，请重新读取后再修改。
- 字幕行从 1 开始，包含折叠行。视频帧、轨道和附件编号从 0 开始。时间以毫秒表示，ASS 精度为 10 毫秒。正文用 `\N` 换行，在 JSON 字符串中写成 `\\N`。
- `list_lines` 和 `check_subtitles` 每页默认检查或读取 50 行，最多 500 行。把返回的 `next_row` 作为下一次的 `start_row`，直到 `next_row` 为 `null`。批量增删改一次最多 1000 行，单次请求上限为 4 MiB。
- `get_video_frame` 可读取合成画面、原始画面或透明字幕层。`get_audio_clip` 返回 WAV 音频块，`export_audio_clip` 可保存为新文件。单次音频读取最多 30 秒或 800 万个采样值，取较小者。
- 文件操作使用本机绝对路径。通过 MCP 打开字幕会跳过关联媒体。读取 ASS、SSA、SRT 或 TXT 时可用 `encoding` 指定字符集，例如 `GB18030`。引用自动化脚本的字幕需要在界面中打开。
- 替换或关闭字幕前请先保存修改。`save_subtitles` 可保存完整的 ASS 项目或原地保存兼容的 SRT，覆盖已有文件需显式传入 `overwrite: true`。`export_file` 可将字幕导出到新的 ASS、SSA、SRT 或无时间轴的 TXT 文件。
- 桌面模式下，请关闭首选项等模态对话框后再操作项目。遇到多轨选择窗口，请在 Aegisub 中选择轨道。

客户端还可读取 `aegisub://project`、`aegisub://selection`、`aegisub://styles`、`aegisub://fonts`、`aegisub://attachments`、`aegisub://folds`、`aegisub://script-info`、`aegisub://media` 和 `aegisub://history` 九项资源，或使用 `review_subtitles`、`translate_selection`、`review_sync` 提示模板。
