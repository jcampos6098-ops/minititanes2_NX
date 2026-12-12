<div align="center">

<img src="launcher/icon.jpg" alt="Mini Titanes 2" width="160">

# minititanes2_nx

**Mini Titanes 2 (Teen Titans GO! Figure) para Nintendo Switch**

Cargador nativo en AArch32 para ejecutar la versión de Android de **Mini Titanes 2**  
(Grumpyface Studios / Cartoon Network) directamente en Nintendo Switch.

[![Nintendo Switch](https://img.shields.io/badge/Nintendo_Switch-Homebrew-E60012?style=for-the-badge&logo=nintendoswitch&logoColor=white)](#)
[![Versión](https://img.shields.io/badge/Versión-1.1.0v-4C8BF5?style=for-the-badge)](#)
[![Arquitectura](https://img.shields.io/badge/AArch32-32--bit_Nativo-6A1B9A?style=for-the-badge)](#)
[![Unity](https://img.shields.io/badge/Unity-2018.4_IL2CPP-222222?style=for-the-badge&logo=unity&logoColor=white)](#)
[![Licencia: MIT](https://img.shields.io/badge/Licencia-MIT-green.svg?style=for-the-badge)](LICENSE)

</div>

---

## Acerca del proyecto

`minititanes2_nx` es un cargador nativo (wrapper) que ejecuta el binario ARM de 32 bits (`armeabi-v7a`) de **Mini Titanes 2** (`com.turner.ttgfigures2`, v1.1.10 / Unity 2018.4.27f1 IL2CPP) directamente en el hardware de Nintendo Switch en modo vertical (**TATE**).

El cargador toma las librerías originales desde tu propio APK (`libmain.so`, `libunity.so` y `libil2cpp.so`), emula el entorno Android/JNI necesario (actividad, audio FMOD, pantalla táctil, controles y sistema de archivos) e implementa un puente de *stop-the-world* para el recolector de basura Boehm de IL2CPP sobre Horizon OS.

> [!IMPORTANT]
> **Este repositorio NO incluye ningún archivo del juego (ni `.apk`, ni `.obb`, ni librerías, ni assets).**  
> Debes aportar tu propia copia de **Mini Titanes 2** (`.apk` v1.1.10 y `.obb`).

---

## Características (1.1.0v)

- **Ejecución nativa ARM 32-bit:** Sin emulación de CPU; corre directamente sobre Cortex-A57 en modo AArch32 a 50–60 FPS.
- **Gráficos acelerados por hardware:** OpenGL ES 3.2 mediante `mesa32` (Nouveau) en modo TATE (vertical).
- **Videos y cinemáticas con audio (H.264/AAC):** Reproducción completa de logotipos e intros con voces y sonido mediante `ffmpeg32` (`Handheld.PlayFullScreenMovie` y `VideoPlayer`) mezclados por `audout` sin conflictos con FMOD.
- **Autodetección sin renombrar archivos:** Detecta automáticamente cualquier `.apk` de `com.turner.ttgfigures2` en `sdmc:/switch/minititanes2_nx/` y cualquier archivo `.obb` dentro de `sdmc:/switch/minititanes2_nx/obb/`, sin importar su nombre.
- **Gestión de memoria optimizada (~2 GiB):** Espacio de direcciones `AddressSpace32BitWithoutAlias`, pool separado para mapeos grandes y recuperación automática ante presión de GPU.
- **Caché en RAM para `.apk` y `.obb`:** Cachea bloques de 64 KB (hasta 256 MB) para `open`/`read` y `fopen`/`fread`, manteniendo fijo en RAM el índice ZIP del `.obb` para evitar miles de lecturas en microSD.
- **Logs limpios:** Silencia por defecto el spam de Unity y de rutas I/O en `debug.log` (configurable desde `config.ini`), manteniendo siempre activos `crash.log` y el registro de arranque.
- **Control táctil y físico:** Pantalla táctil directa y soporte completo de Joy-Con / Pro Controller con cursor y gestos.

---

## Requisitos

- Nintendo Switch con **Atmosphère**.
- Un **forwarder (`.nsp`)** en el menú HOME apuntando a `/switch/minititanes2_nx/minititanes2_nx.nro` (creado con **NSP Forwarder Generator** o **Sphaira**).
- Tu propia copia de **Mini Titanes 2**:
  - El `.apk` de Mini Titanes 2 (v1.1.10).
  - El `.obb` de Mini Titanes 2.

---

## Instalación y estructura en la microSD

1. Descarga `minititanes2_nx.nro` desde la pestaña de **Releases** o desde los artefactos de **GitHub Actions**.
2. Crea la carpeta `/switch/minititanes2_nx/` en la raíz de tu microSD y coloca `minititanes2_nx.nro` dentro.
3. Coloca el `.apk` de Mini Titanes 2 dentro de `sdmc:/switch/minititanes2_nx/` y el `.obb` dentro de `sdmc:/switch/minititanes2_nx/obb/`.  
   **No importa el nombre de los archivos**: solo pon el `.apk` en `sdmc:/switch/minititanes2_nx/` y el `.obb` dentro de `sdmc:/switch/minititanes2_nx/obb/`.

Estructura de ejemplo en tu tarjeta microSD:

```text
sdmc:/switch/minititanes2_nx/
├── minititanes2_nx.nro
├── game.apk          (ejemplo: cualquier .apk de Mini Titanes 2)
└── obb/
    └── obb.obb       (ejemplo: cualquier .obb de Mini Titanes 2)
```

---

## Cómo ejecutarlo

> [!WARNING]
> **NO abras `minititanes2_nx.nro` directamente desde el menú Homebrew** (ni desde el álbum ni manteniendo `R`): si lo lanzas desde ahí solo mostrará texto blanco en pantalla y no arrancará el juego.

Es **obligatorio** crear e instalar un **forwarder** (acceso directo `.nsp`) en el menú HOME de tu Switch apuntando a `/switch/minititanes2_nx/minititanes2_nx.nro`:

1. Crea e instala el acceso directo `.nsp` apuntando a `/switch/minititanes2_nx/minititanes2_nx.nro` (por ejemplo usando **NSP Forwarder Generator** o desde **Sphaira** › *Install Forwarder*).
2. Regresa al **menú HOME** de tu Nintendo Switch y abre el juego desde ese ícono.
3. En el primer arranque extraerá los datos necesarios (verás una barra de progreso verde) y cargará **Mini Titanes 2**; los siguientes arranques serán directos.

---

## Controles (Modo TATE / Vertical)

Sostén la consola en vertical (por defecto con el lado derecho arriba; puedes invertirlo en `config.ini`).

| Entrada | Acción |
| :--- | :--- |
| **Pantalla táctil** | Toque directo idéntico a móviles |
| **Stick derecho** | Mostrar y mover el cursor |
| **A / ZR** | Tocar en el cursor (mantener para arrastrar) |
| **Stick izquierdo / Cruceta** | Deslizar |
| **L / R** | Cambiar de página a la izquierda / derecha |
| **B / − (Menos)** | Atrás / Pausa |

---

## Configuración (`config.ini`)

Tras el primer arranque se crea `sdmc:/switch/minititanes2_nx/config.ini`:

| Sección | Opción | Descripción |
| :--- | :--- | :--- |
| `[display]` | `resolution` | `auto` (1080p en dock / 720p portátil), `720` o `1080` |
| `[display]` | `tate_rotation` | `right` (predeterminado) o `left` para girar el modo vertical |
| `[performance]` | `boost_cpu_when_loading` | Sube la CPU a 1785 MHz durante pantallas de carga largas |
| `[audio]` | `mix_at_48khz` | Mezcla de audio FMOD a 48 kHz (`true`) o 24 kHz (`false`) |
| `[debug]` | `log_unity` | `false` por defecto; ponlo en `true` si necesitas guardar logs de Unity en `debug.log` |
| `[debug]` | `log_io` | `false` por defecto; ponlo en `true` si necesitas trazar rutas `[io]` / `[path]` en `debug.log` |
| `[debug]` | `log_gl` | `false` por defecto; ponlo en `true` si necesitas diagnosticar subidas de texturas y errores GL en `debug.log` |
| `[debug]` | `gl_selftest`, `profile_long_frames`, `boot_log_on_screen`, `log_sounds` | Herramientas de diagnóstico (opcionales) |

Si ocurre algún fallo, revisa `debug.log` y `crash.log` dentro de `sdmc:/switch/minititanes2_nx/`.

---

## Compilación desde el código fuente

El proyecto compila automáticamente en la nube mediante **GitHub Actions** (`.github/workflows/build.yml`) con cada `git push`, generando el artefacto descargable `minititanes2_nx-nro`.

Para compilar localmente con Docker (Linux o Windows PowerShell con `git config --global core.autocrlf false`):

```bash
git clone --recursive https://github.com/jcampos6098-ops/minititanes2_NX.git
cd minititanes2_NX
```

El workflow utiliza `ghcr.io/vita2hos/devcontainer/vita2hos:latest` (`libnx32` + `mesa32` + `ffmpeg32` + payload `minititanes2_nx.nsp`) y `devkitpro/devkita64:latest` (lanzador `launcher/minititanes2_nx.nro`).

---

## Créditos y agradecimientos

- **[teenytitans_nx](https://github.com/iqbalriz/teenytitans_nx) (Iqbalriz):** Proyecto base del port de Switch y puente de IL2CPP/GC usado como punto de partida.
- **[android32](https://github.com/aks796/android32) y [`dcr_sea_nx`](https://github.com/aks796/dcr_sea_nx) (aks796):** Runtime compartido de AArch32 para Nintendo Switch, `libnx32`, `mesa32` y `ffmpeg32`.
- **Grumpyface Studios & Cartoon Network:** Creadores originales de *Teen Titans GO! Figure* (*Mini Titanes 2*).
- **Switchbrew, xerpi (`vita2hos`) e ITotalJustice (`Sphaira`):** Herramientas, librerías y ecosistema homebrew en Switch.

---

## Licencia

Distribuido bajo la [Licencia MIT](LICENSE). Este proyecto no incluye material con derechos de autor ni está afiliado con Cartoon Network, Warner Bros., DC Comics o Nintendo.
