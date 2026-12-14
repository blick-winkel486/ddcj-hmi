@echo off
chcp 65001 >nul
cd /d "%~dp0"
set PY=D:\python\python312\python.exe
if not exist "%PY%" set PY=python
echo ============================================================
echo  Modbus TCP Slave Simulator  (GD32 stand-in)
echo  listen: 0.0.0.0:5020   unit=1   FC 0x03/0x06/0x05
echo ------------------------------------------------------------
echo  fault injection examples:
echo    modbus_slave_sim.py --fault timeout
echo    modbus_slave_sim.py --fault exc02
echo    modbus_slave_sim.py --fault close
echo  console commands: help / dump / fault slow / set 0x0107 300
echo ============================================================
"%PY%" modbus_slave_sim.py %*
pause
