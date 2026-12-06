# Windows (zum Testen)

## Release / RecompLauncher (ohne WSL, ohne Adminrechte)

Die Nightly-Releases enthalten `thermic64-recomp-<Datum>-windows-x64.zip`:
entpacken und `Thermic64.exe` starten, oder in RecompLauncher installieren.
Die Einrichtung baut aus der eigenen EU-ROM und fragt vor den Downloads
(RecompFrontend; C-Laufzeit und Windows SDK von Microsoft). Mehrere GB frei
halten. **Noch nicht mit echter ROM geprüft.**

Das Zip ist klein gehalten: Quellen und Werkzeuge liegen gepackt darin
(`tools.tar.xz`, `source.tar.xz`), die Quellen bereits gepatcht. Compiler ist
Zig; Git und eine Shell braucht die Einrichtung nicht. Die Einrichtung entpackt sie in den
Datenordner und löscht sie nach erfolgreichem Build wieder.

Daten und Logs: `%LOCALAPPDATA%\thermic64-recomp` (RecompLauncher: Datenordner
des Spiels), darin `build.log` und `build\thermic64.log`.

## Entwickler-Build (mit WSL)

Gebaut wird auf dem eigenen Rechner aus der eigenen EU-ROM. Alles, was aus der
ROM erzeugt wird, entsteht in WSL; das Programm selbst baut Windows.
**Noch nicht mit ROM unter Windows gebaut oder gespielt.**

### Einmalig einrichten (PowerShell)

```powershell
winget install --id Git.Git
winget install --id Kitware.CMake
winget install --id Ninja-build.Ninja
winget install --id LLVM.LLVM
winget install --id Python.Python.3.12
winget install --id Microsoft.VisualStudio.2022.BuildTools `
    --override "--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
wsl --install -d Ubuntu-24.04
```

Danach PowerShell neu öffnen. In Ubuntu:

```bash
sudo apt update && sudo apt install -y build-essential cmake ninja-build git rsync \
    binutils-mips-linux-gnu python3 python3-venv python3-pip clang lld
```

### Holen und bauen

In einen Pfad ohne Leerzeichen klonen:

```powershell
git clone --recurse-submodules -c core.autocrlf=false -b nightly https://github.com/retrobyte-labs/thermic64-recomp
cd thermic64-recomp
powershell -ExecutionPolicy Bypass -File eu\tools\build_windows_eu.ps1 -Rom "C:\Pfad\europe-rom.z64"
.\eu\build-windows\Thermic64Recomp.exe
```

- Im Launcher die EU-ROM wählen.
- Einstellungen, Spielstände und Log: `%LOCALAPPDATA%\Thermic64Recomp`.
- Eigenes Relay: Tab `Online` oder Umgebungsvariable `THERMIC64_ONLINE_RELAY`.
- Nach Code-Änderungen reicht der Aufruf ohne `-Rom`. Nach Änderungen an
  `eu\patches` oder `eu\recomp` wieder mit `-Rom`.
- Wird der Build wegen Speichermangel abgebrochen: `-Jobs 4` anhängen.

Die `.exe` enthält rekompilierten Spielcode: nur selbst nutzen, nicht
weitergeben.
