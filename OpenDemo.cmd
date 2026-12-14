@echo off
setlocal
set "ROOT=%~dp0"
if not defined UE55_ROOT set "UE55_ROOT=C:\Program Files\Epic Games\UE_5.5"
set "EDITOR=%UE55_ROOT%\Engine\Binaries\Win64\UnrealEditor.exe"
if not exist "%EDITOR%" (
    echo UE 5.5 was not found at "%EDITOR%".
    echo Set UE55_ROOT to the UE 5.5 install directory and try again.
    pause
    exit /b 1
)
if not exist "%ROOT%AILipSync.uproject" (
    echo Keep OpenDemo.cmd next to AILipSync.uproject.
    pause
    exit /b 1
)
if /I "%~1"=="--check" (
    if not exist "%ROOT%ThirdParty\CUDA-12.9\bin\cudart64_12.dll" exit /b 2
    if not exist "%ROOT%ThirdParty\TensorRT-10.13.3.9\lib\nvinfer_10.dll" exit /b 3
    if not exist "%ROOT%Plugins\AILipSyncPlugin\ThirdParty\Win64\AILipSyncAudio2Face.exe" if not exist "%ROOT%ThirdParty\RunnerBuild\Release\AILipSyncAudio2Face.exe" exit /b 4
    if not exist "%ROOT%ThirdParty\Models\Claire\network.trt" exit /b 5
    echo UE 5.5 and local Audio2Face files found.
    exit /b 0
)
if exist "%ROOT%ThirdParty\CUDA-12.9\bin" set "PATH=%ROOT%ThirdParty\CUDA-12.9\bin;%PATH%"
if exist "%ROOT%ThirdParty\TensorRT-10.13.3.9\lib" set "PATH=%ROOT%ThirdParty\TensorRT-10.13.3.9\lib;%PATH%"
start "" /D "%ROOT%." "%EDITOR%" "%ROOT%AILipSync.uproject"
endlocal
