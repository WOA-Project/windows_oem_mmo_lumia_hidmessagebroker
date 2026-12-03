[CmdletBinding()]
param(
    [string]$EwdkRoot = 'E:\',
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Release',
    [ValidateSet('Build', 'Rebuild', 'Clean')][string]$Target = 'Build'
)

$ErrorActionPreference = 'Stop'
$tools = Join-Path $EwdkRoot 'Program Files\Microsoft Visual Studio\2017\BuildTools'
$vcvars = Join-Path $tools 'VC\Auxiliary\Build\vcvarsall.bat'
$msbuild = Join-Path $tools 'MSBuild\15.0\Bin\MSBuild.exe'
$targets = Join-Path $tools 'Common7\IDE\VC\VCTargets'
$sdk = Join-Path $EwdkRoot 'Program Files\Windows Kits\10'
$solutions = @(Get-ChildItem -LiteralPath $PSScriptRoot -Filter '*.sln' -File)
if ($solutions.Count -ne 1) {
    throw 'Expected exactly one solution in this source depot.'
}
$solution = $solutions[0].FullName
foreach ($path in @($vcvars, $msbuild, $targets, $sdk, $solution)) {
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Missing build input: $path"
    }
}
$command = 'call "{0}" x64_arm64 >nul && set "VCTargetsPath={1}" && "{2}" "{3}" /m:1 /v:minimal /t:{4} /p:Configuration={5} /p:Platform=ARM64 /p:WindowsSdkDir="{6}\\" /p:EwdkRoot="{7}\\"' -f `
    $vcvars, $targets, $msbuild, $solution, $Target, $Configuration, $sdk, $EwdkRoot.TrimEnd('\')
& $env:ComSpec /c $command
if ($LASTEXITCODE -ne 0) {
    throw "Solution build failed with exit code $LASTEXITCODE"
}
