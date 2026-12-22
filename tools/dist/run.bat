@echo off
rem Ditto를 QEMU로 켭니다 (윈도우).  run.bat 을 두 번 누르거나 명령 창에서 실행
rem   set CPUS=4      CPU 수 (기본 4)
rem   set MEM=2048M   메모리
rem   set FAST=1      하드웨어 가상화(WHPX)를 씁니다. 아직 시험하지 못한 길입니다.
rem   set TABLET=0    USB 태블릿을 빼고 PS/2 마우스만 씁니다(기본은 태블릿이라 마우스가 잡히지 않음).
rem QEMU는 https://qemu.weilnetz.de/w64/ 에서 받아 설치합니다(기본 폴더면 그대로 찾음).
rem SPDX-License-Identifier: MIT
chcp 65001 >nul
setlocal
cd /d "%~dp0"
set Q=qemu-system-x86_64.exe
where %Q% >nul 2>nul || set Q="C:\Program Files\qemu\qemu-system-x86_64.exe"
if "%CPUS%"=="" set CPUS=4
if "%MEM%"=="" set MEM=2048M
rem Ditto 디스크: 리눅스 프로그램이 든 ditto.qcow2가 있으면 그것(깐 것이 남음), 없으면 ditto.img
set DISK=-drive file=ditto.img,format=raw,if=virtio,snapshot=on
if exist ditto.qcow2 set DISK=-drive file=ditto.qcow2,format=qcow2,if=virtio
rem 디스크, 이 순서로: GLQuake가 /dev/vdb, Quake III가 /dev/vdc
set GAMES=
if exist quake.qcow2 set GAMES=%GAMES% -drive file=quake.qcow2,format=qcow2,if=virtio,snapshot=on
if exist q3.qcow2 set GAMES=%GAMES% -drive file=q3.qcow2,format=qcow2,if=virtio,snapshot=on
set ACCEL=
set TAB=-device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0
if "%TABLET%"=="0" set TAB=
if not "%FAST%"=="" set ACCEL=-accel whpx -accel tcg
%Q% -m %MEM% -smp %CPUS% -no-reboot %DISK% %GAMES% %TAB% ^
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:8080-:8080 -device virtio-net-pci,netdev=n0 ^
  -audiodev dsound,id=snd0 -device AC97,audiodev=snd0 %ACCEL% -serial stdio
if errorlevel 1 pause
