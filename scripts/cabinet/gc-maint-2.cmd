@echo off
rem gc-maint-2.cmd - Step 2 of 2 for persisting changes on EWF-protected C:
rem Run this after rebooting from gc-maint-1.cmd.
rem Opens sndvol32 so you can unmute and set volume, waits, then re-enables EWF.

set "LOG=D:\gc-maint.log"
echo [%DATE% %TIME%] gc-maint-2: started (opening sndvol32) >> "%LOG%"

echo.
echo Opening Volume Control (sndvol32)...
echo Unmute Master/Wave and set your desired cabinet volume levels.
echo Close Volume Control or press any key here after testing audio.
echo.
start "" sndvol32.exe
pause

echo [%DATE% %TIME%] gc-maint-2: re-enabling EWF on C: >> "%LOG%"
ewfmgr c: -enable >> "%LOG%" 2>&1
echo [%DATE% %TIME%] gc-maint-2: ewfmgr exit=%ERRORLEVEL% >> "%LOG%"

echo.
echo EWF on C: has been scheduled to re-enable on next boot.
echo Restart the cabinet now using Start -^> Shut Down -^> Restart.
echo Both your audio levels and user profile are now persisted on C:.
echo.
pause
