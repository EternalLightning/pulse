; SPDX-License-Identifier: Apache-2.0
#define ArchiveCapabilities "Software\Pulse\Capabilities"
#define ArchiveCommandStore "Software\Microsoft\Windows\CurrentVersion\Explorer\CommandStore\shell\Pulse.Archive."
#define ArchiveSubCommands "Pulse.Archive.Extract;Pulse.Archive.ExtractHere;Pulse.Archive.ExtractFolder;Pulse.Archive.Test"
#define ArchiveExtensions ".zip,.7z,.rar,.tar,.tgz,.gz,.bz2,.xz,.cab,.tbz2,.txz,.zst,"

Root: HKLM; Subkey: "Software\Classes\Pulse.Archive"; ValueType: string; ValueData: "{cm:ArchiveFileType}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Pulse.Archive\DefaultIcon"; ValueType: string; ValueData: "{app}\Pulse.exe,0"
Root: HKLM; Subkey: "Software\Classes\Pulse.Archive\shell\open"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\Pulse.Archive\shell\open\command"; ValueType: string; ValueData: """{app}\Pulse.exe"" ""%1"""
; .001 is also used for unrelated split files. Retain its Open With entry.
Root: HKLM; Subkey: "Software\Classes\.001\OpenWithProgids"; ValueType: string; ValueName: "Pulse.Archive"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "{#ArchiveCapabilities}"; ValueType: string; ValueName: "ApplicationName"; ValueData: "Pulse"; Flags: uninsdeletekey
Root: HKLM; Subkey: "{#ArchiveCapabilities}"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{cm:ArchiveAppDescription}"
Root: HKLM; Subkey: "{#ArchiveCapabilities}"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: "{app}\Pulse.exe,0"
Root: HKLM; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "Pulse"; ValueData: "{#ArchiveCapabilities}"; Flags: uninsdeletevalue

#define ArchiveExtension ""
#define ArchiveRemaining ""
#sub RegisterArchiveExtension
  #expr ArchiveExtension = Copy(ArchiveRemaining, 1, Pos(",", ArchiveRemaining) - 1)
Root: HKLM; Subkey: "Software\Classes\{#ArchiveExtension}\OpenWithProgids"; ValueType: string; ValueName: "Pulse.Archive"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "{#ArchiveCapabilities}\FileAssociations"; ValueType: string; ValueName: "{#ArchiveExtension}"; ValueData: "Pulse.Archive"
Root: HKLM; Subkey: "Software\Classes\SystemFileAssociations\{#ArchiveExtension}\shell\Pulse.Archive"; ValueType: string; ValueName: "MUIVerb"; ValueData: "Pulse"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\SystemFileAssociations\{#ArchiveExtension}\shell\Pulse.Archive"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\Pulse.exe,0"
Root: HKLM; Subkey: "Software\Classes\SystemFileAssociations\{#ArchiveExtension}\shell\Pulse.Archive"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "Software\Classes\SystemFileAssociations\{#ArchiveExtension}\shell\Pulse.Archive"; ValueType: string; ValueName: "SubCommands"; ValueData: "{#ArchiveSubCommands}"
#endsub
#for {ArchiveRemaining = ArchiveExtensions; ArchiveRemaining != ""; ArchiveRemaining = Copy(ArchiveRemaining, Pos(",", ArchiveRemaining) + 1, Len(ArchiveRemaining))} RegisterArchiveExtension

Root: HKLM; Subkey: "{#ArchiveCommandStore}Extract"; ValueType: string; ValueName: "MUIVerb"; ValueData: "{cm:ArchiveExtract}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "{#ArchiveCommandStore}Extract"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "{#ArchiveCommandStore}Extract\command"; ValueType: string; ValueData: """{app}\Pulse.exe"" --archive-shell extract ""%1"""
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractHere"; ValueType: string; ValueName: "MUIVerb"; ValueData: "{cm:ArchiveExtractHere}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractHere"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractHere\command"; ValueType: string; ValueData: """{app}\Pulse.exe"" --archive-shell extract-here ""%1"""
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractFolder"; ValueType: string; ValueName: "MUIVerb"; ValueData: "{cm:ArchiveExtractFolder}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractFolder"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "{#ArchiveCommandStore}ExtractFolder\command"; ValueType: string; ValueData: """{app}\Pulse.exe"" --archive-shell extract-folder ""%1"""
Root: HKLM; Subkey: "{#ArchiveCommandStore}Test"; ValueType: string; ValueName: "MUIVerb"; ValueData: "{cm:ArchiveTest}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "{#ArchiveCommandStore}Test"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Single"
Root: HKLM; Subkey: "{#ArchiveCommandStore}Test\command"; ValueType: string; ValueData: """{app}\Pulse.exe"" --archive-shell test ""%1"""
