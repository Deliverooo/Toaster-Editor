powershell -NoProfile -Command "Invoke-WebRequest -Uri 'https://cdrdv2.intel.com/v1/dl/getContent/830833' -OutFile '%TEMP%\main_sponza.zip'"
tar -xf "%TEMP%\main_sponza.zip" -C "assets/meshes/main_sponza"
del "%TEMP%\main_sponza.zip"

