@echo off
REM ============================================================================
REM  build.bat — 编译 ENS1 MTP Flash Algorithm (.FLM)
REM
REM  前置条件: 需要安装 Keil MDK (ARM Compiler 5 或 6)
REM  默认使用 ARM Compiler 6 (armclang), 如不可用则回退到 armcc
REM ============================================================================

setlocal enabledelayedexpansion

REM --- 查找 Keil 安装路径 ---
set "KEIL_ROOT="

REM 尝试常见安装路径
if exist "C:\Keil_v5\ARM\ARMCC\bin\armcc.exe" (
    set "TOOLCHAIN=ARMCC"
    set "BIN_PATH=C:\Keil_v5\ARM\ARMCC\bin"
)
if exist "C:\Keil_v5\ARM\ARMCLANG\bin\armclang.exe" (
    set "TOOLCHAIN=ARMCLANG"
    set "BIN_PATH=C:\Keil_v5\ARM\ARMCLANG\bin"
)
if exist "D:\Keil_v5\ARM\ARMCLANG\bin\armclang.exe" (
    set "TOOLCHAIN=ARMCLANG"
    set "BIN_PATH=D:\Keil_v5\ARM\ARMCLANG\bin"
)
if exist "D:\Keil_v5\ARM\ARMCC\bin\armcc.exe" (
    set "TOOLCHAIN=ARMCC"
    set "BIN_PATH=D:\Keil_v5\ARM\ARMCC\bin"
)

if "%TOOLCHAIN%"=="" (
    echo [ERROR] 未找到 Keil MDK (ARM Compiler).
    echo         请确认 Keil 已安装, 或手动修改 BIN_PATH.
    exit /b 1
)

echo [INFO] 使用工具链: %TOOLCHAIN% (%BIN_PATH%)
echo [INFO] 编译 Flash Algorithm...

REM --- 清理旧文件 ---
if exist Flash_MTP.FLM del Flash_MTP.FLM
if exist *.o del *.o
if exist *.axf del *.axf

REM ====================================================================
REM  ARM Compiler 6 (armclang) 构建流程
REM ====================================================================
if "%TOOLCHAIN%"=="ARMCLANG" (
    set "CC=%BIN_PATH%\armclang.exe"
    set "LD=%BIN_PATH%\armlink.exe"
    set "FROMELF=%BIN_PATH%\fromelf.exe"

    echo [STEP 1/4] 编译 FlashDev.c ...
    "%CC%" -c --target=arm-arm-none-eabi -mcpu=cortex-m0 -O2 -g -fno-builtin -nostdlib ^
        -o FlashDev.o FlashDev.c
    if errorlevel 1 goto :error

    echo [STEP 2/4] 编译 FlashPrg.c ...
    "%CC%" -c --target=arm-arm-none-eabi -mcpu=cortex-m0 -O2 -g -fno-builtin -nostdlib ^
        -o FlashPrg.o FlashPrg.c
    if errorlevel 1 goto :error

    echo [STEP 3/4] 链接 ...
    "%LD%" --cpu=Cortex-M0 ^
        --scatter=Flash_MTP.sct ^
        --datacompressor=off ^
        FlashDev.o FlashPrg.o ^
        -o Flash_MTP.axf
    if errorlevel 1 goto :error

    echo [STEP 4/4] 生成 .FLM (ELF) ...
    "%FROMELF%" --elf --output=Flash_MTP.FLM Flash_MTP.axf
    if errorlevel 1 goto :error

    goto :success
)

REM ====================================================================
REM  ARM Compiler 5 (armcc) 构建流程 (备用)
REM ====================================================================
if "%TOOLCHAIN%"=="ARMCC" (
    set "CC=%BIN_PATH%\armcc.exe"
    set "LD=%BIN_PATH%\armlink.exe"
    set "FROMELF=%BIN_PATH%\fromelf.exe"

    echo [STEP 1/4] 编译 FlashDev.c ...
    "%CC%" -c --cpu=Cortex-M0 -D__UVISION_VERSION="536" ^
        --apcs=interwork -O2 -Otime ^
        -o FlashDev.o FlashDev.c
    if errorlevel 1 goto :error

    echo [STEP 2/4] 编译 FlashPrg.c ...
    "%CC%" -c --cpu=Cortex-M0 -D__UVISION_VERSION="536" ^
        --apcs=interwork -O2 -Otime ^
        -o FlashPrg.o FlashPrg.c
    if errorlevel 1 goto :error

    echo [STEP 3/4] 链接 ...
    "%LD%" --cpu=Cortex-M0 --ro_base=0x00000000 ^
        --first=FlashDev.o(DevDscr) ^
        --datacompressor=off ^
        --strict ^
        FlashDev.o FlashPrg.o ^
        -o Flash_MTP.axf
    if errorlevel 1 goto :error

    echo [STEP 4/4] 生成 .FLM (ELF) ...
    "%FROMELF%" --elf --output=Flash_MTP.FLM Flash_MTP.axf
    if errorlevel 1 goto :error

    goto :success
)

:error
echo.
echo [ERROR] 构建失败! 请检查错误信息.
exit /b 1

:success
echo.
echo [SUCCESS] Flash Algorithm 构建成功!
echo           输出文件: Flash_MTP.FLM
echo.
echo 下一步:
echo   1. 将 Flash_MTP.FLM 复制到 Keil 的 Flash 目录:
echo      copy Flash_MTP.FLM "C:\Keil_v5\ARM\Flash\"
echo   2. 在 Keil 中: Project ^> Options ^> Debug ^> Flash Download
echo      添加 "ENS1_MTP_32KB" 算法
echo   3. 选中算法, 设置 RAM for Algorithm: Start=0x20000000 Size=0x2000
echo.
exit /b 0
