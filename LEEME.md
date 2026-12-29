# Consola Virtual (base, fases 1 a 3)

## Compilar en Windows
1. Instala Visual Studio 2022 (carga "Desarrollo para escritorio con C++"), CMake y Git.
2. En esta carpeta:
       cmake -B build
       cmake --build build --config Release
3. El .exe queda en build/ConsolaVirtual_artefacts/Release/

## Usar
1. "Audio / dispositivos": elige tipo (Windows Audio o ASIO), entrada, salida y canales activos.
2. "Escanear VST3": Options > Scan for new or updated VST3 plug-ins.
3. En cada canal: entrada, "+ VST3", fader y salida.
4. Salida virtual: instala VB-CABLE y elige "CABLE Input" como dispositivo de salida.

## Límites de esta versión
- Un dispositivo de entrada y uno de salida a la vez. Para salida física y virtual juntas usa Voicemeeter.
- No guarda canales ni inserts (fase 4). Sí guarda dispositivos y lista de plugins.
