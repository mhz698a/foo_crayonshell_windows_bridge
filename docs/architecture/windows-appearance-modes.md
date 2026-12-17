# Windows Appearance Engine — contrato de arquitectura

## Estado

**Etapas 0 y 3 completadas — especificación e implementación nativa.** El motor Appearance, el Accent Engine, sus journals, el protocolo IPC, los endpoints HTTP autenticados y la recuperación del Agent están implementados. El controlador de CrayonShell ya invoca la suspensión temporal del color de Inicio/barra antes de aplicar Windows Light; la compilación y las pruebas de esta ampliación siguen pendientes.

Repositorio: `mhz698a/foo_crayonshell_windows_bridge`.

Documento funcional principal: [Windows Appearance Modes — CrayonShell](https://github.com/mhz698a/fb2k-CrayonShell/blob/feature/windows-appearance-modes-stage0/docs/windows-color-auto-presets/windows-appearance-modes-plan.md).

## Responsabilidad

Añadir un motor nativo independiente que permita administrar el modo claro/oscuro de Windows para el usuario actual y recuperar exactamente el estado anterior al finalizar la sesión de CrayonShell.

El motor no controla colores Accent ni superficies XAML. Esa responsabilidad permanece en los motores existentes.

## Propiedad de los valores

El motor administrará exclusivamente estos valores:

- Key: `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize`
- `AppsUseLightTheme` — REG_DWORD: `0` oscuro, `1` claro.
- `SystemUsesLightTheme` — REG_DWORD: `0` oscuro, `1` claro.

Ambos se establecen al mismo valor para cada modalidad. Se conservan como entradas separadas porque el usuario puede tener valores originales distintos.

El motor debe soportar valores ausentes. La instantánea original conserva existencia, tipo y bytes; restaurar una entrada originalmente ausente significa eliminar el valor creado por CrayonShell, no escribir un DWORD supuesto.

Las claves y nombres de valor son constantes nativas allowlisted. El protocolo no recibe rutas ni nombres arbitrarios desde CrayonShell.

## Modalidades

### Dark

- Escribe `AppsUseLightTheme=0`.
- Escribe `SystemUsesLightTheme=0`.
- Notifica al shell/aplicaciones mediante el mecanismo validado para Windows.
- Verifica lectura posterior y resultado efectivo cuando exista una señal fiable.

### Light

- Escribe `AppsUseLightTheme=1`.
- Escribe `SystemUsesLightTheme=1`.
- Notifica al shell/aplicaciones mediante el mecanismo validado para Windows.
- Verifica lectura posterior y resultado efectivo cuando exista una señal fiable.

Appearance no aplica color Accent ni modifica la preferencia de colorización de Inicio/barra de tareas. Antes de aplicar Light, CrayonShell invoca la operación del Accent Engine: fija todos los valores internos RGB y AccentPalette al azul clásico `#0078D7`, establece y verifica `REG_DWORD 0` en `Personalize\\ColorPrevalence`, notifica a Windows y conserva activo el journal original de Accent. Así se elimina el RGB personalizado anterior, mientras Inicio y la barra de tareas siguen sin mostrar el azul. No se pinta un Brush ni se envía el color de la regla.

## No solapamiento con Windows Accent Engine

El Accent Engine existente conserva la propiedad de los valores relacionados con color Accent, incluyendo:

`HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize\ColorPrevalence`

Este valor controla el uso del Accent en Inicio/barra de tareas y ya forma parte del journal de Accent.

Para la modalidad Windows Light, el Accent Engine reemplaza primero todos los valores RGB administrados y las ocho entradas de AccentPalette por el azul clásico de Windows `#0078D7` (RGB 0,120,215), y establece `Personalize\\ColorPrevalence` en `REG_DWORD 0`. El tono clásico está documentado por Microsoft para `WindowColor=Automatic` como `0xff0078d7`: https://learn.microsoft.com/en-us/windows-hardware/customize/desktop/unattend/microsoft-windows-shell-setup-themes-windowcolor. De este modo, los valores internos ya no conservan el color personalizado del tema anterior, pero Inicio y la barra de tareas no lo muestran mientras ColorPrevalence siga en cero. La operación no restaura ni elimina el journal: conserva la instantánea original exacta y cambia únicamente los valores esperados administrados por Accent. Antes de escribir comprueba que ningún valor haya sido modificado externamente durante la sesión; tras escribir verifica lectura posterior de todos los valores y envía la notificación de configuración de Windows. Un conflicto externo o una lectura/escritura no verificable bloquea la transición a Light. Al salir de la sesión administrada, la restauración ownership-aware devuelve los datos originales o elimina los valores que estaban ausentes.

La evidencia de la interfaz de Windows 11 está en Configuración → Personalización → Colores: **Mostrar color de énfasis en Inicio y la barra de tareas** solo está disponible con modo oscuro o personalizado. Microsoft Support: https://support.microsoft.com/en-us/windows/experience/personalization/personalize-your-colors-in-windows.

El valor:

`HKCU\Software\Microsoft\Windows\DWM\ColorPrevalence`

controla la preferencia independiente de color Accent en barras de título/bordes. Está expresamente excluido. Appearance y Accent no deben escribirlo.

No crear un segundo journal ni un segundo mecanismo de propiedad para `ColorPrevalence`.

## Journal y restauración

Archivo previsto: `appearance-recovery.bin`, ubicado en el directorio protegido del perfil del Bridge.

El journal debe ser:
- Versionado, acotado y validado estrictamente.
- Escrito atómicamente y protegido con ACL del usuario actual y LocalSystem.
- Capaz de guardar el valor original exacto y el último dato aplicado para las dos entradas.
- Repetible tras fallos parciales.
- Conservado hasta que restauración y verificación concluyan.

La restauración compara el valor actual con el último valor escrito por CrayonShell. Solo si coinciden devuelve el dato original o elimina el valor cuando originalmente no existía. Si no coinciden, conserva la modificación externa, reporta conflicto y mantiene suficiente información para reconciliar la sesión sin sobrescribir al usuario.

Durante una sesión activa, cambiar de Dark a Light o de Light a Dark actualiza el estado esperado, pero conserva la primera instantánea original. No se captura como original un valor que CrayonShell ya haya escrito.

## Contrato de transición con Accent

CrayonShell coordina los dos motores en serie:

- **Custom color:** Appearance aplica Dark y, después de confirmarlo, Accent aplica el color y activa su preferencia de Inicio/barra.
- **Windows light:** Accent aplica el azul clásico `#0078D7` a los valores RGB y a `AccentPalette`, mantiene `Personalize\\ColorPrevalence=0`, confirma lectura posterior de todo el conjunto y notificación, y conserva su journal. Después Appearance aplica Light. La barra y el menú Inicio no muestran ese azul mientras la preferencia siga desactivada.
- **Light → Custom color:** Appearance aplica Dark y, después de confirmarlo, Accent reutiliza el mismo journal, vuelve a activar la preferencia y aplica el color sin reemplazar la instantánea original.
- **Default / sin regla / opt-out:** Accent restaura primero su journal (incluido el valor original de ColorPrevalence); Appearance restaura después.
- **Cambio de modalidad:** se conservan las instantáneas originales de Appearance y Accent durante toda la sesión.

No se permite una aplicación nueva mientras exista una restauración anterior sin confirmar. Si una fase falla, se devuelve un estado explícito y los journals permanecen disponibles para recuperación.

## IPC y HTTP

Añadir operaciones tipadas al protocolo existente, con versión compatible y tamaños fijos/validados:

- Consultar capacidades de Appearance.
- Consultar estado actual y estado de recuperación.
- Aplicar `Dark` o `Light`.
- Restaurar Appearance.
- Suspender el color de énfasis de Inicio/barra mediante Accent Engine, conservando su journal original.

La API HTTP autenticada debe exponer rutas acotadas bajo `/api/v1/appearance`. El payload de aplicación solo admite una enumeración cerrada (`dark` o `light`); no admite rutas, claves, nombres de valor ni comandos. El Accent Engine expone además `POST /api/v1/accent/disable-start-taskbar`, una operación sin parámetros que aplica el azul clásico `#0078D7` al conjunto de valores Accent y mantiene `Personalize\\ColorPrevalence=0` usando el journal de Accent ya existente.

La operación debe diferenciar:
- Aplicación confirmada.
- Restauración completada.
- Operación pendiente.
- Conflicto de propiedad.
- Entorno no compatible.
- Fallo de lectura/escritura/notificación/verificación.
- Journal dañado o recuperación pendiente.

Las tareas de Registro y notificación se ejecutan en Windows Agent, nunca en el hilo de interfaz de foobar2000.

## Ciclo de vida del helper

La recuperación de Appearance se ejecuta durante el arranque del Agent, antes de completar el handshake que habilita nuevas peticiones.

En Shutdown ordenado:
1. Restaurar Wallpaper mediante su motor.
2. Detener/restaurar Taskbar Tint legacy si existiera una sesión activa.
3. Restaurar Accent.
4. Restaurar Appearance.
5. Confirmar Shutdown únicamente después de procesar las restauraciones; si alguna falla, dejar su journal y reportar el error.

Ante desconexión inesperada del canal o terminación del host, el helper ejecuta la misma reconciliación de Accent y Appearance. En el siguiente inicio vuelve a revisar journals antes de aceptar aplicaciones.

## Seguridad y compatibilidad

- HKCU únicamente; sin elevación.
- Allowlist fija de dos valores.
- No aceptar rutas de Registro ni parámetros arbitrarios del frontend.
- Mantener la API loopback autenticada, Named Pipe protegido y límites de workers/colas.
- No bloquear el hilo de foobar2000.
- Mantener el comportamiento del Bridge de archivos completamente independiente.
- No asumir que la escritura del Registro por sí sola actualiza toda la interfaz; la etapa de implementación debe validar la notificación de Windows y el refresco real en las versiones objetivo.

## Criterios de aceptación del motor

1. Dark establece ambas preferencias en 0 y Light ambas en 1.
2. Cada valor recupera su tipo, bytes y existencia originales.
3. Una edición posterior del usuario no se sobrescribe durante Restore.
4. Transiciones Dark/Light conservan la instantánea original de la sesión.
5. Restore repetido no causa daños ni pierde el journal ante un fallo parcial.
6. El Agent recupera antes de aceptar nuevas aplicaciones.
7. Shutdown ordenado y desconexión del host restauran Appearance y Accent.
8. No se modifica DWM ColorPrevalence.
9. El motor no invoca Taskbar Tint ni introduce RGB.
10. Todas las operaciones quedan aisladas del hilo de interfaz.

## Estado y siguiente integración

- [x] Etapa 0 — Contrato de Appearance Engine y separación de propiedad documentados.
- [x] Etapa 1 — CrayonShell ya guarda la selección de modalidad por tema y conserva las reglas existentes como `custom-color`.
- [x] Etapa 2 — Migración del proveedor de ajustes de CrayonShell de versión 4 a 5, incluido Settings Backup/Restore.
- [x] Etapa 3 — Implementación del motor nativo, journal independiente, IPC 1.4, endpoints HTTP, recuperación previa al HELLO y restauración en Shutdown/desconexión.
- [x] Integración de suspensión temporal de Start/taskbar Accent para Windows Light mediante el journal Accent existente, con restauración del valor original exacto.

La compilación y las pruebas de esta modificación de suspensión todavía no se han ejecutado. La operación nueva está expuesta mediante POST /api/v1/accent/disable-start-taskbar y la invoca el controlador CrayonShell antes de aplicar Appearance Light.
