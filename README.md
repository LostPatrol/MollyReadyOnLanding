<!-- Describe the mod, host installation, and source build. -->
# Molly Ready on Landing

Lets players deposit into the original Molly as soon as the starting drop pod finishes unloading her in Deep Rock Galactic. The mod uses the stock deposit interaction and team inventory.

Import the release ZIP into a DRG loader that supports local `InitCave` Blueprints, such as MINT. Enable the Pak on the host.

Build with Unreal Engine 4.27.2, a Windows C++ toolchain, and PowerShell 7.4 or newer.

```powershell
./scripts/Build-Pak.ps1
```

The source is available under the [MIT License](LICENSE). The Pak references the stock assets in your installed copy of Deep Rock Galactic.
