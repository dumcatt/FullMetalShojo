@echo off
rem gc-maint-1.cmd - Step 1 of 2 for persisting changes on EWF-protected C:
rem Run this on the cabinet, then restart via Start -> Shut Down -> Restart.

set "LOG=D:\gc-maint.log"
echo [%DATE% %TIME%] gc-maint-1: disabling EWF on C: >> "%LOG%"
ewfmgr c: -disable >> "%LOG%" 2>&1
echo [%DATE% %TIME%] gc-maint-1: ewfmgr exit=%ERRORLEVEL% >> "%LOG%"

echo.
echo EWF on C: has been scheduled to disable on next boot.
echo Restart the cabinet now using Start -^> Shut Down -^> Restart.
echo After it boots back up, run D:\gc-maint-2.cmd.
echo.
pause
