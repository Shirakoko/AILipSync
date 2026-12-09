param(
    [string]$Engine = 'C:/Program Files/Epic Games/UE_5.5',
    [string]$Cuda,
    [string]$TensorRt
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $PSScriptRoot
if (!$Cuda) { $Cuda = Join-Path $ProjectRoot 'ThirdParty/CUDA-12.9' }
if (!$TensorRt) { $TensorRt = Join-Path $ProjectRoot 'ThirdParty/TensorRT-10.13.3.9' }
$Editor = Join-Path $Engine 'Engine/Binaries/Win64/UnrealEditor.exe'
if (!(Test-Path -LiteralPath $Editor -PathType Leaf)) {
    throw "UE 5.5 editor not found: $Editor. Set -Engine to its installation path."
}

$RuntimeDirs = @(
    (Join-Path $Cuda 'bin')
    (Join-Path $TensorRt 'lib')
) | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
$PreviousPath = $env:Path
try {
    $env:Path = (@($RuntimeDirs) + $PreviousPath) -join ';'
    $Project = Join-Path $ProjectRoot 'AILipSync.uproject'
    Start-Process -FilePath $Editor -ArgumentList ('"{0}"' -f $Project) -WorkingDirectory $ProjectRoot
} finally {
    $env:Path = $PreviousPath
}
