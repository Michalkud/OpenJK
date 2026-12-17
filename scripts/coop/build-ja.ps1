# Builds the Jedi Academy co-op on Windows (Visual Studio 2022, x64) and packages dist\JACoop:
#   powershell -ExecutionPolicy Bypass -File scripts/coop/build-ja.ps1
# Copy the contents of dist\JACoop into your Jedi Academy GameData folder (next to base\).
# $env:JA_GAMEDATA = "<your Jedi Academy GameData>" also builds base\zz_coop.pk3 (the COOP button and menu) with python
# from your game's own menus; without it there is no button (co-op still starts from the console).
param([string]$Config = "Release")
$ErrorActionPreference = "Stop"
$root  = Resolve-Path "$PSScriptRoot\..\.."
$build = Join-Path $root "build-ja"
$flags = @(
  "-DBuildSPEngine=ON","-DBuildSPGame=ON","-DBuildSPRdVanilla=ON","-DBuildSPRdVulkan=OFF",
  "-DBuildJK2SPEngine=OFF","-DBuildJK2SPGame=OFF","-DBuildJK2SPRdVanilla=OFF","-DBuildJK2SPRdVulkan=OFF",
  "-DBuildMPEngine=OFF","-DBuildMPRdVanilla=OFF","-DBuildMPDed=OFF","-DBuildMPGame=OFF",
  "-DBuildMPCGame=OFF","-DBuildMPUI=OFF","-DBuildMPRend2=OFF","-DBuildTests=OFF","-DBuildCoopTests=OFF",
  "-DCMAKE_INSTALL_PREFIX=$root\install-ja"
)
cmake -S $root -B $build -G "Visual Studio 17 2022" -A x64 @flags
if ($LASTEXITCODE) { exit $LASTEXITCODE }
cmake --build $build --config $Config --parallel -- /nologo /v:minimal
if ($LASTEXITCODE) { exit $LASTEXITCODE }
cmake --install $build --config $Config | Out-Null
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$out = Join-Path $root "dist\JACoop"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
Copy-Item -Recurse "$root\install-ja\JediAcademy" $out
Copy-Item "$PSScriptRoot\ja\*.bat", "$PSScriptRoot\ja\*.txt" $out
if ($env:JA_GAMEDATA -and (Test-Path "$root\tools\ja\make_zz_coop.py")) {
  New-Item -ItemType Directory -Force "$out\base" | Out-Null
  python "$root\tools\ja\make_zz_coop.py" "$env:JA_GAMEDATA\base" "$out\base\zz_coop.pk3"
  if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
Write-Host "Done: $out (copy its contents into your Jedi Academy GameData folder)"
