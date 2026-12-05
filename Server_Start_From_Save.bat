@echo off
rem Fallout co-op SERVER on this PC, started from one of your saves (any version, any slot).
rem It opens a small window that says who plays; Q there (or closing it) saves the world and stops it.
rem Your character from that save waits in seat 1 - join with it like a friend (CO-OP > JOIN).
rem The world is saved every 5 minutes while people play, on every map change and when it stops
rem (the copy before each save is kept as WRLD01_PREV). Server_Continue.bat starts it again later.
pushd "%~dp0"
title Fallout Coop - Server

echo Which game?
echo   1 = Fallout (Original)
echo   2 = Fallout Fixt
choice /c 12 /n /m "Press 1 or 2: "
if errorlevel 2 (set VERSION=-fixt& set SAVES=DATA_FIXT\SAVEGAME) else (set VERSION=& set SAVES=DATA\SAVEGAME)

echo.
echo Which save? Its number on the load screen: 1-10 (page 1), 11-20 (page 2) ...
echo or A1-A10 for an autosave.
set /p SLOT="Save number: "
if "%SLOT%"=="" set SLOT=1

start "" fallout-ce.exe %VERSION% --coop-server --server-load=%SLOT% --server-adopt --coop-debug --coop-name=SERVER
echo.
echo The server is starting in its own small window. Friends can join this PC in about a minute.
echo Its log: coopserver_debug.log
pause
