# NanaZip with ZAR support

NanaZip with ZArchive (`.zar`) support, rebuilt weekly from [M2Team/NanaZip](https://github.com/M2Team/NanaZip).

## Install

1. Make sure all files are in the same folder.
2. Run `install.cmd` (double click) and accept the UAC prompt.
3. Enjoy!

Run it from the Windows account you use NanaZip with. The script installs the certificate first, then the app.

## Files

| File | What it is |
|---|---|
| `install.cmd` | Installer. Run this one. |
| `NanaZipZar.cer` | Signing certificate (public key only). Windows must trust it before the app can install. |
| `NanaZipZar.appinstaller` | App Installer file. Installs the app and turns on automatic updates. |
| `NanaZipZar.msixbundle` | The NanaZip ZAR package. Used only if App Installer is not available. |
| `README.md` | This file. |

## Updates

Installing through `NanaZipZar.appinstaller` lets App Installer check for a new version every 12 hours. Installing from the `.msixbundle` alone does not turn this on.

## Uninstall

Settings > Apps > Installed apps > NanaZip ZAR > Uninstall.

The certificate stays in Trusted People. To remove it, open `certlm.msc` as administrator and delete it from Trusted People.

- cuesta4
