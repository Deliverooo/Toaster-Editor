$ProgressPreference = "SilentlyContinue"
Invoke-WebRequest -Uri "https://cdrdv2.intel.com/v1/dl/getContent/830833" -OutFile "$env:TEMP\main_sponza.zip"
Expand-Archive -Path "$env:TEMP\main_sponza.zip" -DestinationPath "assets/meshes/main_sponza" -Force
Remove-Item "$env:TEMP\main_sponza.zip"