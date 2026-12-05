@echo off
rem Fallout co-op SERVER on this PC, with the world it kept last time (<saves>\WRLD01).
rem It opens a small window that says who plays; Q there (or closing it) saves the world and stops it.
rem Friends join this PC's address as usual. It closes by itself 10 minutes after the last player
rem leaves, keeping the world again. While people play it saves every 5 minutes.
pushd "%~dp0"
title Fallout Coop - Server

echo Which game?
echo   1 = Fallout (Original)
echo   2 = Fallout Fixt
choice /c 12 /n /m "Press 1 or 2: "
if errorlevel 2 (set VERSION=-fixt& set SAVES=DATA_FIXT\SAVEGAME) else (set VERSION=& set SAVES=DATA\SAVEGAME)

if not exist "%SAVES%\WRLD01\SAVE.DAT" (
    echo.
    echo There is no server world for this game yet: start one with Server_Start_From_Save.bat,
    echo or in the game press F9 and then V.
    pause
    exit /b
)
start "" fallout-ce.exe %VERSION% --coop-server --server-load=world --coop-debug --coop-name=SERVER
echo.
echo The server is starting in its own small window. Friends can join this PC in about a minute.
echo Its log: coopserver_debug.log
pause
