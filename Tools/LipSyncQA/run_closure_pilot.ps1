[CmdletBinding(DefaultParameterSetName = 'Local')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Local')][string]$WavDir,
    [Parameter(Mandatory, ParameterSetName = 'Local')][string]$Manifest,
    [Parameter(Mandatory, ParameterSetName = 'Fleurs')][switch]$Fleurs,
    [Parameter(ParameterSetName = 'Fleurs')][string]$ReserveAfter,
    [Parameter(Mandatory, ParameterSetName = 'Reuse')][string]$ReuseAligned,
    [Parameter(ParameterSetName = 'Reuse')][string]$ReviewLabels,
    [string]$Model,
    [string]$Engine = 'C:/Program Files/Epic Games/UE_5.5',
    [string]$Python = 'python',
    [string]$Mfa = 'mfa',
    [ValidatePattern('^[A-Za-z0-9_]{1,48}$')][string]$RunId
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Project = Join-Path $ProjectRoot 'AILipSync.uproject'
$Editor = Join-Path $Engine 'Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
if (!(Test-Path -LiteralPath $Editor -PathType Leaf)) {
    throw "UE editor not found: $Editor"
}
if (!$ReuseAligned -and !(Get-Command $Mfa -CommandType Application -ErrorAction SilentlyContinue)) {
    throw 'MFA not found. Activate the QA environment first or set -Mfa.'
}
if ($ReviewLabels -and !$Model) {
    throw '-ReviewLabels is for evaluation only; specify trained weights with -Model.'
}
if (!$RunId) {
    $RunId = 'run_' + [Guid]::NewGuid().ToString('N').Substring(0, 12)
}
$Work = Join-Path $ProjectRoot "Saved/AILipSync/ClosurePilot/$RunId"
$Pilot = Join-Path $PSScriptRoot 'closure_pilot.py'
$Qa = Join-Path $PSScriptRoot 'lipsync_qa.py'

function Invoke-ClosurePython([string[]]$Arguments, [switch]$AllowPartialFailure) {
    # Allow QA align to continue after individual Claire/MFA failures.
    $PSNativeCommandUseErrorActionPreference = $false
    & $Python @Arguments
    if ($LASTEXITCODE -and !$AllowPartialFailure) {
        throw "Python stage failed (exit $LASTEXITCODE). Work folder: $Work"
    }
    if ($LASTEXITCODE -and $AllowPartialFailure) {
        Write-Warning 'Claire/MFA reported a failure. See the skipped clips and alignment.log.'
    }
}

function Invoke-ClosureUnreal([string]$Mode) {
    $JobsPath = Join-Path $Work "closure_$Mode.json"
    $Jobs = Get-Content -LiteralPath $JobsPath -Raw | ConvertFrom-Json
    if (!$Jobs.sample_ids.Count) { return }
    $Log = Join-Path $Work "$Mode.log"
    # Use only local DDC; no shared or cloud cache for imported studio audio.
    $Command = (
        '"{0}" /Game/AILipSync/Demo/L_LipSyncDemo -AILipSyncClosureJobs="{1}" ' +
        '-ExecCmds="Automation RunTests AILipSync.Integration.ClosurePilot" ' +
        '-TestExit="Automation Test Queue Empty" -abslog="{2}" ' +
        '-Unattended -NullRHI -NoSplash -NoCrashDialog -NoP4 -NoAnalytics -DDC=AILipSyncClosureLocal -NoZenAutoLaunch'
    ) -f $Project, $JobsPath, $Log
    $Process = Start-Process -FilePath $Editor -ArgumentList $Command -WorkingDirectory $ProjectRoot -WindowStyle Hidden -PassThru -Wait
    $Result = Join-Path $Work "closure_$($Mode)_result.json"
    if ($Process.ExitCode -ne 0 -or !(Test-Path -LiteralPath $Result -PathType Leaf)) {
        throw "UE $Mode failed (exit $($Process.ExitCode)); see $Log."
    }
}

Write-Output "Closure pilot work folder: $Work"
Invoke-ClosurePython -Arguments @('-c', 'import numpy')
if ($ReuseAligned) {
    $PrepareArguments = @($Pilot, 'reuse-aligned', '--work', $Work, '--from-work', $ReuseAligned)
    if ($ReviewLabels) { $PrepareArguments += @('--review-labels', $ReviewLabels) }
    Invoke-ClosurePython -Arguments $PrepareArguments
} elseif ($Fleurs) {
    $PrepareArguments = @($Pilot, 'prepare-fleurs', '--work', $Work)
    if ($ReserveAfter) { $PrepareArguments += @('--reserve-after', $ReserveAfter) }
    Invoke-ClosurePython -Arguments $PrepareArguments
} else {
    Invoke-ClosurePython -Arguments @($Pilot, 'prepare', '--manifest', $Manifest, '--wav-dir', $WavDir, '--work', $Work)
}
if (!$ReuseAligned) {
    Invoke-ClosurePython -Arguments @($Qa, 'run', '--work', $Work, '--mfa', $Mfa) -AllowPartialFailure
}
Invoke-ClosurePython -Arguments @($Pilot, 'export-jobs', '--work', $Work)
Invoke-ClosureUnreal -Mode export
if ($Model) {
    Invoke-ClosurePython -Arguments @($Pilot, 'apply-model', '--work', $Work, '--model', $Model)
    $Report = 'closure_apply_summary.json'
} else {
    Invoke-ClosurePython -Arguments @($Pilot, 'fit', '--work', $Work)
    $Report = 'closure_summary.json'
}
if (Test-Path -LiteralPath (Join-Path $Work 'closure_preview.json') -PathType Leaf) {
    Invoke-ClosureUnreal -Mode preview
}
Write-Output "Report: $(Join-Path $Work $Report)"
