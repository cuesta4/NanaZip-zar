@echo off
setlocal

set "HERE=%~dp0"
set "CERT=%HERE%NanaZipZar.cer"
set "APPINSTALLER=%HERE%NanaZipZar.appinstaller"
set "BUNDLE=%HERE%NanaZipZar.msixbundle"

if not exist "%CERT%" goto :no_cert

net session >nul 2>&1
if not errorlevel 1 goto :elevated
echo Administrator rights are needed to trust the certificate. Accept the UAC prompt.
powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
exit /b

:elevated
echo [1/2] Trusting the NanaZip ZAR certificate...
certutil -addstore -f TrustedPeople "%CERT%" >nul
if errorlevel 1 goto :fail

echo [2/2] Installing NanaZip ZAR...
if not exist "%APPINSTALLER%" goto :install_bundle
powershell -NoProfile -Command "Add-AppxPackage -AppInstallerFile '%APPINSTALLER%'"
if not errorlevel 1 goto :done
echo App Installer could not install the package. Trying the msixbundle directly. Automatic updates will not be set up.

:install_bundle
if not exist "%BUNDLE%" goto :no_bundle
powershell -NoProfile -Command "Add-AppxPackage -Path '%BUNDLE%'"
if errorlevel 1 goto :fail
goto :done

:no_cert
echo Certificate (.cer) file not found. Make sure this script and the .cer file are on the same folder.
pause
exit /b 1

:no_bundle
echo NanaZipZar.msixbundle was not found. Make sure this script and the .msixbundle file are on the same folder.
goto :fail

:done
echo.
echo Done. NanaZip ZAR is installed. Find it in the Start menu.
pause
exit /b 0

:fail
echo.
echo Installation failed. Read the messages above.
pause
exit /b 1
