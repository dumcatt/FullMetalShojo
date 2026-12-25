' create_shortcut.vbs - Create All Users Startup shortcut on Windows XPe
' Usage:
'   cscript //nologo create_shortcut.vbs
'   cscript //nologo create_shortcut.vbs "Z:\GC\boot.exe" "Z:\GC"
'   cscript //nologo create_shortcut.vbs "Z:\GC\boot.exe" "Z:\GC" "--no-server"
'   cscript //nologo create_shortcut.vbs "Z:\GC\boot.exe" "Z:\GC" "--remote-certs"

Option Explicit

Dim sh, target, workdir, args, startupDir, lnkPath, sc

Set sh = CreateObject("WScript.Shell")

target  = "Z:\GC\boot.exe"
workdir = "Z:\GC"
args    = ""

If WScript.Arguments.Count >= 1 Then target = WScript.Arguments(0)
If WScript.Arguments.Count >= 2 Then workdir = WScript.Arguments(1)
If WScript.Arguments.Count >= 3 Then args = WScript.Arguments(2)

startupDir = sh.SpecialFolders("AllUsersStartup")
lnkPath = startupDir & "\Groove Coaster.lnk"

Set sc = sh.CreateShortcut(lnkPath)
sc.TargetPath = target
sc.WorkingDirectory = workdir
If Len(args) > 0 Then sc.Arguments = args
sc.Description = "Groove Coaster Launcher"
sc.Save

WScript.Echo "Created shortcut: " & lnkPath
WScript.Echo "  Target:  " & target
WScript.Echo "  WorkDir: " & workdir
WScript.Echo "  Args:    " & args
