# Builds Project Key as a Big System input method engine into build\out: projectkey.pgm and the data it
# reads, as Apps:\ProjectKey\ProjectKey\ holds them. Needs a Big System checkout (-BigSystem, or
# BIGSYSTEM_ROOT) for its C library, C++ runtime and toolchain script, with clang, ld.lld, llvm-ar and
# cargo; the Windows build run once, for McBopomofo at the pinned commit and the dictionary generated
# from it; and the trained models (tools/bigram-trainer/fetch-models.sh).
#
# The dictionary installed is McBopomofo's own (MIT). This project's data.txt takes words from libchewing
# (LGPL) and the Ministry of Education's dictionaries (CC BY-ND), which the system does not ship: users
# download the full models from this project's releases into Models\<date>, and the engine takes the newest.
# So no models-version.txt is installed either: any downloaded release is newer than none.
param([string]$BigSystem = $env:BIGSYSTEM_ROOT)
$ErrorActionPreference = 'Stop'
if (-not $BigSystem -or -not (Test-Path "$BigSystem\tools\New-NativeCImage.ps1")) {
  throw 'a Big System checkout is required: pass -BigSystem or set BIGSYSTEM_ROOT'
}
$BigSystem = (Resolve-Path $BigSystem).Path

$Root = (Resolve-Path "$PSScriptRoot\..\..").Path
$Build = Join-Path $PSScriptRoot 'build'
$Out = Join-Path $Build 'out'
$Core = Join-Path $Root 'core\engine'
$Trained = Join-Path $Root 'tools\bigram-trainer\.cache'
# McBopomofo and its dictionary as the Windows build fetched and generated them.
$Mcb = Join-Path $Root 'platforms\windows\build\mcbopomofo'
$Engine = Join-Path $Mcb 'Source\Engine'
$McbCommit = (Get-Content "$Root\MCBOPOMOFO_COMMIT").Trim()
if ((& git -C $Mcb rev-parse -q --verify HEAD 2>$null) -ne $McbCommit) {
  throw "McBopomofo is not at $McbCommit in $Mcb`: run platforms\windows\build.ps1 first"
}
foreach ($file in 'bigram.bin', 'chars.bin', 'sentence.bin') {
  if (-not (Test-Path "$Trained\$file")) { throw "no $Trained\$file`: run tools/bigram-trainer/fetch-models.sh" }
}
New-Item -ItemType Directory -Force $Build, $Out | Out-Null

# The C library, built as Big System's own build does.
Push-Location "$BigSystem\user\bs-crt"
try {
  & cargo build
  if ($LASTEXITCODE) { throw "cargo build failed with exit code $LASTEXITCODE" }
} finally { Pop-Location }
$CArchive = "$BigSystem\user\bs-crt\target\x86_64-bigsystem-user\debug\libbs_crt.a"
$CxxRuntime = & "$BigSystem\tools\New-NativeCxxRuntime.ps1" -OutputDirectory (Join-Path $Build 'cxx')
if (-not $CxxRuntime) { throw 'the C++ runtime could not be built; see above' }

# McBopomofo's engine without its MemoryMappedFile.cpp, which needs a POSIX mmap: Sources has one for Big System.
$sources = @('AssociatedPhrasesV2', 'ByteBlockBackedDictionary', 'McBopomofoLM', 'ParselessLM', 'ParselessPhraseDB',
  'PhraseReplacementMap', 'UTF8Helper', 'UserOverrideModel', 'UserPhrasesLM') | ForEach-Object { "$Engine\$_.cpp" }
$sources += "$Engine\gramambular2\reading_grid.cpp", "$Engine\Mandarin\Mandarin.cpp"
# The engine shared with the other platforms. speech/ is left out: Big System has no llama.cpp to run it.
$sources += (Get-ChildItem "$Core\common", "$Core\controller", "$Core\engines", "$Core\model" -Recurse -Filter *.cpp).FullName
$sources += (Get-ChildItem "$PSScriptRoot\Sources\*.cpp").FullName

$program = & "$BigSystem\tools\New-NativeCImage.ps1" -SourceFile $sources -Path (Join-Path $Out 'projectkey.pgm') `
  -LinkerScript "$BigSystem\user\bs-power\link.ld" -IncludeDirectory "$BigSystem\sdk\include" -Archive $CArchive `
  -CxxRuntime $CxxRuntime -ExtraIncludeDirectory "$PSScriptRoot\compat", $Engine, $Core, "$PSScriptRoot\Sources"
if (-not $program) { throw 'projectkey.pgm was not built; see above' }

# The models and dictionaries, and the licenses that go with them, as the Windows build lays them out.
Remove-Item "$Out\models-version.txt", "$Out\LICENSE-LGPL-2.1.txt" -ErrorAction SilentlyContinue
Copy-Item "$Mcb\Source\Data\data.txt", "$Trained\bigram.bin", "$Trained\chars.bin", "$Trained\sentence.bin" $Out
& uv run --no-project --python 3.12 "$Root\tools\compile-lexicon.py" "$Out\data.txt" "$Out\data.txt.pklx"
if ($LASTEXITCODE) { throw "compile-lexicon.py failed with exit code $LASTEXITCODE" }
Copy-Item "$Root\core\data\english-words.txt", "$Root\core\data\SCOWL-LICENSE.txt" $Out
Copy-Item "$Mcb\LICENSE.txt" "$Out\McBopomofo-LICENSE.txt"
Copy-Item "$Root\core\data\emoji.txt", "$Root\core\data\EMOJI-NOTICE.txt", "$Root\core\data\TSCharacters.txt",
  "$Root\core\data\OPENCC-LICENSE.txt" $Out
Copy-Item "$Root\core\data\mixed-words" $Out -Recurse -Force
Copy-Item "$Root\LICENSE" "$Out\LICENSE.txt"
Copy-Item "$Root\tools\bigram-trainer\MODELS-NOTICE.txt" $Out
# The description Big System's Settings draws the input method's pages from, out of the rows the other
# settings windows show (settings\Describe.cpp). Built for this machine: it only prints a file.
$Describe = Join-Path $Build 'describe.exe'
& clang++ -std=c++20 -w -I "$PSScriptRoot\settings\host" -I "$Root\platforms\linux" -I "$Root\core" -I $Core `
  -I "$Root\core\data" "$PSScriptRoot\settings\Describe.cpp" "$Core\common\Settings.cpp" -o $Describe
if ($LASTEXITCODE) { throw "building Describe.cpp failed with exit code $LASTEXITCODE" }
& $Describe (Join-Path $Out 'projectkey.settings')
if ($LASTEXITCODE) { throw "Describe failed with exit code $LASTEXITCODE" }
Write-Host "Project Key for Big System is in $Out"
