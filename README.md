# esphome-obd

Componente de ESPHome para leer un coche por OBD-II con un lector **ELM327 de Bluetooth clásico**.

- Solo funciona en el **ESP32 original** (WROOM, WROVER). Los S3, C3 y C6 no tienen Bluetooth clásico.
- **Solo lee**: usa los modos OBD 01, 03 y 07. No borra averías ni escribe en el coche.
- No se puede combinar con componentes Bluetooth LE de ESPHome en el mismo dispositivo.

## Uso

Copia los bloques de [`ejemplo.yaml`](ejemplo.yaml) en tu dispositivo.

Al conectar con el lector y poner el contacto, escanea el coche y escribe en el registro un informe con todos los datos que ofrece. A partir de ahí actualiza los valores, que en el ejemplo son internos: no se publican en Home Assistant.

| Sensor | PID |
|---|---|
| `battery_voltage` | lo mide el propio ELM327 |
| `engine_load` | 04 |
| `coolant_temperature` | 05 |
| `manifold_pressure` | 0B |
| `rpm` | 0C |
| `speed` | 0D |
| `intake_temperature` | 0F |
| `mass_air_flow` | 10 |
| `fuel_level` | 2F |
| `distance_since_cleared` | 31 |

## Informes sin WiFi

Cada informe se guarda en la memoria del ESP32 (los 3 últimos) y no se pierde al apagarlo. Se puede escanear el coche sin cobertura, llevar el ESP32 a casa y abrir los registros por WiFi: los informes salen solos a los pocos segundos.

Con `led_pin`, el LED indica en qué punto está: lento, buscando el lector o esperando el contacto; rápido, leyendo el coche; fijo, informe guardado.

Si el coche no ofrece un dato, ese sensor se queda sin valor.

El lector solo admite una conexión a la vez: desconecta de él el móvil y el PC.

## Pruebas

```sh
g++ -std=c++17 -Wall tests/test_parse.cpp -o /tmp/test_parse && /tmp/test_parse
```
