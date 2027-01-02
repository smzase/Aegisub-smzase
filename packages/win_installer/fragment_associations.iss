[Files]
DestDir: {commontemplates}; Source: template.ass; DestName: "{#APP_NAME}.ass"

[Registry]
; File type registration
; Application registration for Open With dialogue
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "{#APP_NAME}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}"; ValueType: string; ValueName: "ApplicationCompany"; ValueData: "Aegisub Team"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\shell"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\Applications\{#APP_EXE}\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "{#APP_NAME}"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\Applications\{#APP_EXE}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%1"""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".ass"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".ssa"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".srt"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".sub"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".ttxt"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".txt"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".mkv"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".mka"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".mks"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".avi"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".mp3"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".mp4"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".aac"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".m4a"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".wav"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".ogg"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".avs"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".opus"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".h264"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".hevc"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".eac3"; ValueData: ""; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\Applications\{#APP_EXE}\SupportedTypes"; ValueType: string; ValueName: ".webm"; ValueData: ""; Flags: uninsdeletekey
; Class for general subtitle formats
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} subtitle file"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10101"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Subtitle.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .ass files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} Advanced SSA subtitles"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10102"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.ASSA.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .ssa files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} SubStation Alpha subtitles"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10103"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SSA.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.SSA.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.SSA.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .srt files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} SubRip text subtitles"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10104"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.SRT.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.SRT.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.SRT.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .ttxt files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} MPEG-4 timed text"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10105"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.TTXT.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .mks files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} Matroska subtitles"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10106"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.MKS.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.MKS.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.MKS.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for .txt files
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} raw text file"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10107"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.TXT.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.TXT.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.TXT.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for undecideable media file types
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} media file"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10108"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Media.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Media.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Media.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for audio file types
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} audio file"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10109"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Audio.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Audio.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Audio.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Class for video file types
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1"; ValueType: string; ValueName: ""; ValueData: "{#APP_NAME} video file"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1"; ValueType: dword; ValueName: "EditFlags"; ValueData: $af0; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "@{app}\{#APP_EXE},-10110"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\AegisubSmzase.Video.1\shell"; ValueType: string; ValueName: ""; ValueData: "open"; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Video.1\shell\open"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; SubKey: "SOFTWARE\Classes\AegisubSmzase.Video.1\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#APP_EXE}"" ""%L"""; Flags: uninsdeletekey
; Default Programs registration
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#APP_NAME}"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "@{app}\{#APP_EXE},-10001"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: none
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: string; ValueName: ".ass"; ValueData: "AegisubSmzase.ASSA.1"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: string; ValueName: ".ssa"; ValueData: "AegisubSmzase.SSA.1"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: string; ValueName: ".srt"; ValueData: "AegisubSmzase.SRT.1"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: string; ValueName: ".ttxt"; ValueData: "AegisubSmzase.TTXT.1"
Root: HKLM; Subkey: "SOFTWARE\AegisubSmzase\Capabilities\FileAssociations"; ValueType: string; ValueName: ".mks"; ValueData: "AegisubSmzase.MKS.1"
Root: HKLM; Subkey: "SOFTWARE\RegisteredApplications"; ValueType: string; ValueName: "{#APP_NAME}"; ValueData: "SOFTWARE\AegisubSmzase\Capabilities"; Flags: uninsdeletevalue
; Add Open With entries without assigning default applications.
Root: HKLM; Subkey: "SOFTWARE\Classes\.ass\AegisubSmzase.ASSA.1"; ValueType: none; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\.ass\AegisubSmzase.ASSA.1\ShellNew"; ValueType: string; ValueName: "FileName"; ValueData: "{commontemplates}\{#APP_NAME}.ass"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\.ass\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.ASSA.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.ssa\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.SSA.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.srt\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.SRT.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.ttxt\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.TTXT.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.mks\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.MKS.1"; Flags: uninsdeletevalue
; Support opening a bunch more types
Root: HKLM; Subkey: "SOFTWARE\Classes\.sub\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Subtitle.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.txt\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.TXT.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.mkv\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Video.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.mka\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.avi\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Video.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.mp3\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.mp4\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Media.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.aac\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.m4a\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.wav\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.ogg\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Media.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.avs\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Video.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.opus\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.h264\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Video.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.hevc\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Video.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.eac3\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Audio.1"; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SOFTWARE\Classes\.webm\OpenWithProgids"; ValueType: string; ValueName: "AegisubSmzase.Media.1"; Flags: uninsdeletevalue
