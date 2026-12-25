# LightDataDiff: especificación

Estado: **aprobada**. Fases 1 (núcleo, CSV y modo automático), 2 (XLSX), 3 (ventana) y 4 (CI y ZIP) construidas.

Parte de un brief inicial que no está en el repositorio. Donde este documento
cambia algo del brief, lo dice en la sección 1 y prevalece este documento.

Principio general: **ante la duda, se informa un cambio de más y nunca se oculta uno.**

---

## 1. Decisiones

### Cambios respecto del brief

| # | El brief dice | Propuesta | Motivo |
|---|---|---|---|
| D1 | Referencias: LightMusic, LightCleaner y LightAPO | Solo el fork `j0KZ/LightAPO`, rama `redesign/15-resize` | Indicación tuya. `main` del fork está en la 1.2.8, 140 commits atrás |
| D2 | MinGW-w64 | **MSVC**, C++17 | Es lo que usa tu fork, ya está instalado y ofrece AddressSanitizer y fuzzing. No encontré MinGW en este equipo |
| D3 | Conservar `vector` y verificar toda reserva | Búfer propio en todo el programa; `vector` solo en las pruebas | Medido: un `vector` sin memoria cierra la app (`0xC0000409`); `VirtualAlloc` devuelve un error que se puede manejar |
| D4 | Códigos de salida 0, 1 y 2 | Agregar **3**: sin diferencias, pero comparación incompleta | Si no, un script leería "iguales" cuando hubo filas sin comparar |

### Vacíos del brief

| # | Tema | Propuesta |
|---|---|---|
| D5 | ¿`1` y `1,0` son iguales? | Sí, por valor (sección 6.3). Se informa cuántas celdas cambiaron solo de formato |
| D6 | ¿`0.3` y `0.30000000000000004` son iguales? | Sí, si al menos un lado es XLSX: 15 dígitos, como Excel, salvo números con más de 15 cifras enteras (6.3). Entre dos CSV se compara el decimal exacto |
| D7 | Encabezado que no está en la fila 1 | Se detecta, se muestra y se puede editar. En automático, `--old-header-row` y `--new-header-row` |
| D8 | Fechas de XLSX contra texto de CSV | Se comparan por valor; si día y mes son ambiguos, se pregunta una vez por columna |
| D9 | Claves duplicadas | Primero se pide otra clave. Se puede continuar, y esas filas quedan como "sin comparar" |
| D10 | Ambigüedad en modo automático | Error 2, con la opción que falta indicar. Nunca se adivina |
| D11 | Consola | Un solo `.exe` de ventana. Medido: PowerShell no lo espera; `Start-Process -Wait` y los `.bat` sí |

---

## 2. Alcance

**Incluye:** comparar dos archivos XLSX o CSV, en cualquier combinación, por una o
más columnas clave; ver, buscar, copiar y exportar las diferencias; modo automático.

**No incluye:** editar o fusionar archivos, comparar fórmulas, formatos, gráficos o
macros, más de dos archivos, carpetas, `.xls`, `.xlsb`, `.ods`, red ni actualizaciones.

Sistema: Windows 10 22H2 y Windows 11, x64.

---

## 3. Qué se toma del fork

Revisado en `ff470fb`. Licencia MIT: se conserva su aviso en `LICENSE`.

| Pieza | Archivo | Uso |
|---|---|---|
| Per-Monitor V2 y `WM_DPICHANGED` | `eq_gui.cpp` | Se adapta. Con Windows 10 22H2 como mínimo sobran las rutas para versiones viejas |
| Barra de título oscura | `apply_title_bar` | Se adapta, cargando `dwmapi` solo desde System32 |
| Contraste de color | `contrast_ratio` | Se adapta para verificar la paleta en las pruebas |
| DirectWrite sobre GDI | `ui_text.cpp` | Solo la inicialización. **No sirve para la tabla:** crea un formato y un layout, y hace dos `BitBlt`, por cada texto. Tampoco dibuja el tachado |
| Accesibilidad | `accessibility.cpp` | La idea: se carga solo si un lector de pantalla la pide y responde en el hilo de la ventana. La tabla necesita proveedores propios |
| Firma opcional, SHA-256 y procedencia | `release.yml` | Adaptado. Aquí deja un borrador, y la firma solo la ve el paso que empaqueta |

No está en el fork y se escribe desde cero: detección del tema claro u oscuro de
Windows y alto contraste.

La estructura `src\core`, `src\platform`, `src\ui` viene del brief; el fork usa otra.
No se copian diseño, menús, medidas ni colores.

---

## 4. Compilación

| Objetivo | Opciones de MSVC |
|---|---|
| Tamaño | `/O1 /Ob1 /GL /Gy`, `/LTCG /OPT:REF /OPT:ICF` |
| Núcleo | `/O2` en `src\core`: con las opciones de tamaño es entre 20 % y 25 % más lento |
| Sin excepciones ni RTTI | `/EHs-c- /GR- /D_HAS_EXCEPTIONS=0` |
| Biblioteca de C | Estática, salvo el UCRT, que se toma de Windows |
| Protección | `/guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800` (DLL solo desde System32) |
| Avisos | `/W4 /WX` |

Programa mínimo, medido con MSVC 14.52:

| Variante | Tamaño | DLL importadas |
|---|---|---|
| Todo estático | 104 KB | `KERNEL32` |
| **UCRT de Windows (elegida)** | **24 KB** | `KERNEL32` y `api-ms-win-crt-*`, parte de Windows 10 y 11 |

`scripts\build.bat` compila la app y las pruebas, las ejecuta e imprime `TEST_OK` y
`BUILD_OK`. Falla si el `.exe` supera 400 KB o importa una DLL fuera de la lista permitida: `KERNEL32`,
`USER32`, `SHELL32`, `GDI32`, `ADVAPI32` y `api-ms-win-crt-*`. Las demás se cargan solo si hacen falta:
DirectWrite, DWM, temas, los diálogos de archivo y UI Automation.

### CI y publicación

- `ci.yml`, en cada cambio de `main` y en cada propuesta: `build.bat`, AddressSanitizer, un minuto de
  archivos al azar, el benchmark, la ventana de medición y el ZIP, que queda como descarga de la ejecución.
- `release.yml`, al subir una etiqueta `v*`: repite todo lo de `ci.yml`, compila, firma si hay certificado, crea
  el ZIP, registra su procedencia y deja un **borrador**. Publicarlo es un paso manual.
- `package.ps1` crea `LightDataDiff-v<versión>-win64.zip`, con el `.exe` y la licencia, y su SHA-256. La versión
  sale del propio `.exe` y debe ser la de la etiqueta. Prueba el programa que quedó dentro del ZIP y, si lo
  firmó, vuelve a revisar los 400 KB.
- **Imagen `windows-2022`**, con Visual Studio 2022. `windows-latest` está pasando a Visual Studio 2027, que
  no se ha probado, y de ese compilador depende el tamaño.
- Las acciones de terceros van fijadas por su commit.

---

## 5. Arquitectura

```
src\
  app_version.h        única fuente de la versión
  main.cpp             argumentos; ventana o modo automático
  core\                sin llamadas a Windows
    buffer.*           búfer que crece y avisa si falla
    text.*             codificación y números como texto
    value.*            número, fecha y booleano de una celda, y cómo se comparan
    table.*            tabla en memoria, común a CSV y XLSX
    csv.*  zip.*  xml.*  xlsx.*
    compare.*          columnas, claves y resultado
    json.*  xlsx_write.*
  platform\            memoria, archivos, carga en paralelo, argumentos, idiomas, modo automático
  ui\
    window.*  paint.cpp  estado, menús, teclado y acciones; dibujo de lo que rodea la tabla
    document.*         la comparación lista para mostrarse: filas, columnas y filtros
    table.*  canvas.*  la tabla, y el texto con DirectWrite sobre GDI
    search.*  export.*  summary.*  buscar, exportar y avisos
    access.*           UI Automation
    settings.*  theme.*
  tests\               casos, comparador ingenuo, generador, fuzzing, benchmark
resources\           manifiesto, versión e ícono
scripts\             build.bat, test-exe.ps1 (prueba el programa real), package.ps1 (ZIP) e icon.py (dibuja el ícono)
docs\screenshots\    capturas del README, con datos inventados
.github\             CI, publicación y plantilla de errores
AGENTS.md  README.md  SECURITY.md
```

`core` recibe de `platform` las funciones de memoria y lectura, así se puede probar
sin ventana y simular fallos.

### Flujo

```
archivo A ─ hilo A: leer → codificación → filas ┐
                                                ├→ columnas → claves → comparar → vista
archivo B ─ hilo B: leer → codificación → filas ┘
```

- La ventana solo recibe mensajes (`PostMessage`) con progreso o resultado. Cada
  comparación lleva un número; los mensajes de una anterior se descartan.
- Cancelar: se revisa por bloque leído y cada pocos miles de filas. Una lectura
  detenida por la red se corta con `CancelIoEx`.
- Terminada la comparación, los hilos terminan. En reposo no hay temporizadores.

### Memoria

`buffer.*` reserva direcciones con `VirtualAlloc` y confirma páginas a medida que
crece: no copia al crecer y cada paso puede fallar de forma controlada.

Costo por fila de CSV, además del archivo:

| Dato | Archivo A | Archivo B |
|---|---|---|
| Posición de la fila | 4 | 4 |
| Hash de la clave | 4 | – |
| Tabla hash (ocupación de 37 % a 75 %) | 5,3 a 10,7 | – |
| Estado y fila correspondiente | 1 | 4 |
| Solo si la fila es agregada: hash de su clave | – | 4 |

El promedio es de 11,2 a 13,9 bytes por fila, y hasta 15,9 si ninguna clave coincide.
El límite de 1,3 veces se cumple con filas de unos **47 bytes o más** (53 si ninguna
clave coincide). Con filas más cortas no se cumple: con 11 bytes por fila son 2,2 veces.

Las posiciones de 4 bytes limitan cada CSV a 4 GB.

---

## 6. Reglas de comparación

### 6.1 Columnas

- Se emparejan por encabezado exacto, sin contar espacios en los extremos.
- Encabezados repetidos: por orden de aparición, con aviso. Vacíos: "Columna N".
- Columna sin nombre y sin ningún dato, que existe en un solo archivo: se ignora, con
  aviso. Son las que Excel deja al final.
- Columnas agregadas o eliminadas: se informan y cuentan como diferencia.
- Cambio de orden: se informa, pero no cuenta como diferencia.
- Filas con menos celdas que el encabezado: las que faltan valen como vacías, con
  aviso. Con más celdas: las sobrantes se comparan por posición, con aviso.

### 6.2 Claves

- Texto exacto: distingue mayúsculas, espacios y ceros iniciales. En XLSX, un número
  usa su valor guardado en forma decimal, sin exponente ni ceros finales: `123`,
  aunque Excel muestre `00123`. Una fecha usa `aaaa-mm-dd`.
- Con varias columnas se comparan una por una, nunca unidas: (`a`, `bc`) no es (`ab`, `c`).
- Un hash igual nunca basta: siempre se comparan los textos.
- Vacía: todas sus columnas están vacías. Queda "sin comparar".
- Fila sin ningún dato: se omite como una línea vacía, con aviso.
- Duplicadas: se buscan en ambos archivos, también entre filas que solo existen en uno.
- Si coincide menos del 5 % y hay al menos 20 filas, se calcula cuántas coincidirían
  sin ceros iniciales o sin espacios, y se ofrece con ese número. No se aplica solo.

**Clave propuesta:** columna común a ambos archivos, sin vacíos ni repetidos en las
primeras 10.000 filas. Se prefieren nombres como `id`, `sku` o `código` y luego la de
más a la izquierda. Se confirma con todas las filas al comparar. Si ninguna cumple, la ventana parte con
la que dejaría menos filas sin comparar, y lo dice; el modo automático pide indicarla. De una clave repetida
cuentan todas sus copias, también la primera.

### 6.3 Celdas

En orden; se detiene en la primera que decide:

1. Mismo texto: iguales.
2. Ambas son números válidos: se compara el valor.
3. Ambas son fechas y al menos una viene de XLSX: se compara el valor.
4. Un booleano de XLSX equivale a `TRUE`/`FALSE` y `VERDADERO`/`FALSO` en CSV.
5. En otro caso: distintas.

**No se tratan como número**, para no ocultar cambios:

- Con ceros iniciales (`007`): puede ser un código.
- Enteros de más de 15 dígitos: tarjetas, códigos de barra.
- Notación científica en CSV (`1E5`): puede ser un código. En XLSX sí es un número.
- Texto de una celda de XLSX, aunque parezca un número: Excel ya decidió que es texto. Se compara
  como el de un CSV.

Un número de XLSX se redondea a 15 dígitos significativos, y el del otro lado también al
compararlos. Con más de 15 cifras enteras conserva todas las guardadas, también en las claves:
puede ser un código, y redondear uniría dos distintos. Un booleano o una fecha nunca es igual a
un número.

Los números se comparan como texto decimal normalizado, sin pasar por coma flotante.
Solo el porcentaje usa coma flotante. Si el valor anterior es 0, no hay porcentaje. Tampoco si
depende del signo decimal y la columna no lo aclara.

**Números ambiguos.** Primero se busca en la columna un valor que aclare el formato
(`1.234,50`, `0.5`, `1.234.567`). Si no hay ninguno, se pregunta una vez por columna, y
solo si la respuesta cambia el resultado: `1.234` frente a `1234` sí; `1.234` frente a
`1.234` no. Además:

- El signo de la columna solo desempata: un valor que se lee de una sola forma se
  compara así, aunque la columna use el otro signo.
- Si la columna mezcla ambos signos en un mismo archivo, el valor dudoso cuenta como cambio.
- Mismo texto, pero en esa columna un archivo usa solo `.` decimal y el otro solo `,`:
  `1.234` frente a `1.234` son números distintos y cuentan como cambio.
- El signo de una columna sale de todas sus filas, también las agregadas y eliminadas.

**Fechas ambiguas.** Solo entre una fecha de XLSX y un texto de CSV. Se admite
`dd/mm/aaaa`, `mm/dd/aaaa` y `aaaa/mm/dd`, con `/`, `-` o `.`, año de dos cifras (00 a 29 es
2000) y hora con o sin a. m./p. m. El orden sale de toda la columna: un `24/12/2026` lo aclara.
Si nada lo aclara, se pregunta una vez por columna, y solo si cambia el resultado. Si la columna
mezcla órdenes, la fecha dudosa cuenta como cambio. Entre dos CSV una fecha es texto.

**Comparación rápida de filas.** Si ambos son CSV con las mismas columnas, orden y separador,
las filas de bytes idénticos se dan por iguales sin separar celdas.

### 6.4 Avisos y advertencias

| Nivel | Ejemplos | ¿Permite decir "sin cambios"? |
|---|---|---|
| Aviso | Otro orden de columnas, solo formato distinto, líneas vacías omitidas, filas con celdas de más o de menos, el mismo archivo en ambos lados, mismo texto sobre el encabezado, filas o columnas ocultas, otras hojas en el libro | Sí |
| **Advertencia** | Claves duplicadas o vacías, fórmula sin valor guardado o con un valor antiguo, celda con una imagen, comilla sin cerrar, texto con bytes inválidos, texto distinto sobre el encabezado | **No** |

---

## 7. Lectores

El tipo se decide por el contenido, no por la extensión.

### 7.1 CSV

- **Codificación:** BOM si existe; si no, UTF-16 por patrón de ceros; si no, UTF-8 si
  todo el archivo es válido; si no, Windows-1252. Un archivo con más caracteres UTF-8
  válidos que dañados sigue siendo UTF-8, con advertencia. En la ventana se podrá cambiar.
- Todo queda en UTF-8. UTF-16 se convierte por bloques al leer y Windows-1252 se
  expande en el mismo búfer, así nunca hay dos copias completas.
- **Separador:** tabulación, `;` o `,`: el que separa más filas de la muestra (200), fuera
  de comillas. Si empatan, gana el primero de esa lista, porque la coma también aparece en
  `1,5`. Se respeta la línea `sep=;` de Excel.
- **Encabezado:** la primera de las 50 filas iniciales con al menos el 60 % de las celdas
  llenas de la fila más llena. Así se saltan los títulos de un informe.
- **Sobre el encabezado:** esas filas no se comparan por clave, pero si su texto difiere entre
  los archivos hay advertencia, así nunca se responde "sin cambios" cuando cambió un total.
- **Comillas:** solo abren al inicio de la celda. Saltos de línea y `""` dentro. El búfer
  no se modifica; las comillas se resuelven al comparar o mostrar.
- Fin de línea CRLF, LF o CR. La última línea puede no tenerlo.
- Búsqueda de separadores con SSE2, presente en todo x64.

### 7.2 XLSX

Lector propio de ZIP, *deflate* y XML. Se midió contra `IOpcFactory` más XmlLite de Windows,
con el mismo trabajo (recorrer cada celda y copiar posición, tipo y valor) y los mismos datos:

| Libro de 10 columnas | Propio | Windows | Memoria |
|---|---|---|---|
| 100.000 filas (6 MB) | **101 ms** | 331 ms | 14 y 10 MB |
| 1.000.000 de filas (60 MB) | **1,04 s** | 3,85 s | 123 y 63 MB |
| Tamaño que agrega | 37 KB | menos | límite: 50 KB |

Ambos leyeron los 12 ZIP válidos pero poco comunes que se probaron. El propio usa más memoria
porque tiene el archivo comprimido completo en ella.

- El XML de la hoja se descomprime y procesa por bloques; nunca está completo en memoria.
- Textos compartidos, en línea y con formato. Se ignora la guía fonética.
- Fechas según el formato de la celda. 1904 se convierte a 1900 (1.462 días). El
  29-02-1900 inexistente de Excel se respeta.
- Fórmulas: valor guardado. Si falta, advertencia. También si puede ser antiguo: el libro pide
  recalcular todo al abrirse, Excel lo guardó sin terminar el cálculo manual, o todas las fórmulas
  de la hoja guardan `0.0`. Así las deja Apache POI si no las calcula; Excel escribe `0`.
- Imágenes dentro de una celda y errores nuevos (`#SPILL!`, `#CALC!`): el libro guarda `#VALUE!` y
  el resto en otra parte. Se compara `#VALUE!`, con advertencia.
- Booleano que no es `0`, `1`, `true` ni `false`: queda como texto.
- Una fecha con hora se redondea al milisegundo. Un formato como `[h]:mm` da horas totales.
- Celdas o filas sin posición explícita: se cuentan en orden.
- OOXML estricto y transicional; se verifica el CRC-32 de cada parte. En el estricto, Excel
  guarda horas truncadas al milisegundo y duraciones como `PT1H23M20S`, que quedan como texto:
  contra el transicional se informan cambios de más.
- Etiquetas mal cerradas, filas o celdas fuera de orden, o repetidas: archivo dañado.
- La hoja se elige por nombre, sin distinguir mayúsculas de la A a la Z. Por defecto, la primera
  visible.
- Filas y columnas ocultas o filtradas: se comparan, con aviso.
- Celdas combinadas: el valor está solo en la primera, como en Excel.

### 7.3 Archivos no admitidos

| Contenido | Mensaje |
|---|---|
| `.xls` | Formato antiguo. Guárdalo como `.xlsx` en Excel |
| XLSX con contraseña | Está protegido. Guarda una copia sin contraseña |
| `.xlsb` | Formato binario. Guárdalo como `.xlsx` |
| HTML con extensión `.xls` | Es una página web. Ábrela en Excel y guárdala como `.xlsx` |
| ZIP dañado o que no es un libro | El archivo está dañado o no es un libro de Excel |

---

## 8. Seguridad

- Entrada con `GENERIC_READ` y permisos compartidos de lectura, escritura y borrado.
  `ReadFile`, sin mapeo de memoria.
- Si el tamaño o la fecha cambian durante la lectura, se reintenta una vez y luego se
  informa. Evita comparar un archivo a medio guardar.
- XML sin DTD ni entidades externas; solo las cinco predefinidas y las numéricas.
- DirectWrite, XmlLite y demás DLL opcionales: solo desde System32, con `LoadLibraryExW`.
- Toda reserva se verifica. Si falla, se cancela la comparación con un mensaje.
- El ZIP nunca se extrae a disco. Entradas repetidas o superpuestas: error.
- Hash con semilla aleatoria por ejecución, contra archivos hechos para colisionar.
- Exportar: texto como cadena en línea, nunca como fórmula. Archivo temporal en la
  misma carpeta y reemplazo al final.
- `config.ini` guarda idioma, tema y ventana. Nunca rutas ni datos de los archivos.

| Límite inicial | Valor |
|---|---|
| CSV | 4 GB |
| XLSX comprimido | 512 MB |
| Textos compartidos, descomprimidos | 1 GB |
| Hoja descomprimida | 4 GB |
| Filas y columnas de XLSX | 1.048.576 y 16.384 |
| Columnas de CSV | 16.384 |
| Texto de una hoja, ya separado en celdas | 1 GB, o 16 veces su XML si es más, hasta 4 GB |
| Formatos de número en un libro | 1.048.576; con más se considera dañado |
| Entradas en el ZIP, y hojas | 10.000 |
| Niveles de XML | 64 |

Superar un límite da un mensaje con el límite y, cuando se conoce, el valor encontrado.

Límites conocidos frente a un archivo hostil:

- Uno de pocos KB puede ocupar 1 GB antes del error, y 2 GB si lo son ambos. Un límite más bajo
  rechazaría libros legítimos con textos largos repetidos.
- Uno cercano a 512 MB, hecho de bloques que no contienen nada, puede tardar minutos. La lectura
  se puede cancelar; en modo automático hay que cerrar el proceso.

El tamaño del JSON no tiene límite: crece con las celdas cambiadas y el largo de los nombres
de columna. Recortarlo ocultaría cambios.

---

## 9. Modo automático

```
LightDataDiff.exe anterior.xlsx nuevo.csv --key sku --json salida.json
```

| Opción | Uso |
|---|---|
| `--key <columna>` | Se repite para claves de varias columnas |
| `--json <archivo>` | Compara sin ventana. Sin esta opción, abre la ventana con los archivos |
| `--old-header-row`, `--new-header-row` | Fila del encabezado; `0` si no hay. Sin la opción, se detecta |
| `--decimal <columna>=<. o ,>` | Resuelve un número ambiguo |
| `--key-ignore <zeros o spaces>` | Ignora ceros iniciales o espacios en los extremos de la clave |
| `--old-sheet`, `--new-sheet` | Hoja; por defecto, la primera visible |
| `--date <columna>=<dmy, mdy o ymd>` | Resuelve una fecha ambigua |

| Código | Significado |
|---|---|
| 0 | Iguales; se comparó todo |
| 1 | Hay diferencias. `complete` indica si se comparó todo |
| 2 | Error: no se pudo comparar o falta una opción |
| 3 | No se encontraron diferencias, pero hubo advertencias |

```json
{
  "schema": 1,
  "result": "different",
  "complete": false,
  "old": { "path": "anterior.xlsx", "sheet": "Hoja1", "rows": 1175, "headerRow": 1 },
  "new": { "path": "nuevo.csv", "rows": 1177, "headerRow": 1, "delimiter": ";", "encoding": "utf-8" },
  "key": ["sku"],
  "counts": {
    "matched": 1172, "equal": 1160, "changed": 12, "added": 3, "removed": 1,
    "notComparedOld": 2, "notComparedNew": 2, "formatOnlyCells": 35
  },
  "columns": { "added": ["Descuento"], "removed": [] },
  "changed": [
    { "key": ["00123"], "oldRow": 14, "newRow": 15,
      "cells": [{ "column": "Precio", "old": "1000", "new": "1200", "percent": 20 }] }
  ],
  "added": [{ "key": ["00981"], "newRow": 88 }],
  "removed": [{ "key": ["00077"], "oldRow": 9 }],
  "warnings": [{ "code": "duplicate_key", "key": ["00500"], "oldRows": [40, 41], "newRows": [42, 43] }],
  "notices": [{ "code": "columns_reordered" }]
}
```

El ejemplo está recortado. `warnings` lleva las advertencias y `notices` los avisos (6.4). Los nombres no cambian con el idioma y las filas se numeran
como en Excel. El JSON se escribe en UTF-8, en un temporal que se reemplaza al final.
Si hay error, contiene `"result": "error"` y `error` con `code` y `message`.

---

## 10. Interfaz

Cumple los requisitos del brief (filtros con conteo, mapa lateral, atajos, pie con advertencias, español
e inglés). Además queda fijado:

- **Tabla:** virtual en filas y columnas, clave fija. Un solo búfer de dibujo; al
  desplazarse se mueve lo ya dibujado y se pinta solo lo que aparece.
- **Texto:** glifos y anchos en caché para el texto común; el layout completo de
  DirectWrite solo para escrituras complejas.
- **Inicio:** la pantalla inicial usa texto de GDI. DirectWrite se carga al abrir el
  primer archivo.
- **Orden:** el del archivo nuevo. Las filas eliminadas van donde estaban en el anterior.
- **Señales:** `+` agregada, `−` eliminada, `~` cambiada, siempre junto al color.
- **Cambios invisibles:** si los dos valores se ven iguales, la celda dice por qué: solo espacios,
  signos invisibles, otro código de acento, otro signo decimal o signo decimal dudoso. Los signos que invierten el orden
  del texto se muestran como `�`.
- **Tema:** el de Windows, con cambio en vivo. Alto contraste usa los colores del sistema.
- **Accesibilidad:** la tabla expone filas, columnas, encabezados y valores solo de lo
  que se pide; nunca crea un objeto por fila.
- **Exportar:** hojas Resumen, Cambios (una fila por celda), Agregadas y
  Eliminadas. Si se supera el máximo de filas de Excel, se avisa antes de guardar.

**Prototipo previo:** 1.000.000 de filas × 20 columnas en GDI y DirectWrite. Se mide el
tiempo de cada cuadro con rueda, arrastre y teclado, al 100 % y 150 %. Se pasa a
Direct2D solo si el percentil 99 supera 16,7 ms.

### Resultado del prototipo

**Aprobado**, con `GDI32` y `ADVAPI32` en la lista de DLL. Alcanza con GDI y DirectWrite; Direct2D no hace falta. Con
1.000.000 de filas × 20 columnas, todas a la vista, y 300 cuadros por prueba, mientras otros programas
usaban entre 26 % y 60 % del procesador:

| Ventana | Rueda o teclado, p99 | Página o arrastre, p99 | Horizontal, p99 | En pantalla (144 Hz) |
|---|---|---|---|---|
| 1280 × 800, 100 % | 2,1 ms | 3,5 ms | 2,7 ms | 144 por segundo |
| 1920 × 1200, 150 % | 2,7 ms | 5,3 ms | 4,6 ms | 144 por segundo |
| 3840 × 2080, 150 % | 6,9 ms | 12,9 ms | caben todas las columnas | 126 por segundo |

- **Sin margen en 4K:** en mediciones anteriores a la revisión, con el procesador ocupado, alguna
  repetición pasó de 16,7 ms (hasta 31 ms).
- **Otros alfabetos:** con 12 columnas en coreano, japonés, árabe, tailandés, hindi y chino, a
  1920 × 1200 y 150 %, la rueda tarda 4 ms y la página, el arrastre y el horizontal hasta 9 ms (antes 18 y
  25 ms). El programa recuerda qué fuente usa Windows para cada letra y guarda los últimos 1.024 textos
  ya colocados, unos 2,5 MB que solo se reservan si hacen falta.
- **No cumple en 4K con esos alfabetos:** si ningún texto se repite, la página o el arrastre llegan a
  31 ms (antes 67) y el horizontal a 18 ms (antes 88), con el procesador al 94 %. La rueda tarda 10 ms.
  Lo que queda es Windows uniendo y dibujando las letras; bajar más pide repartirlo entre hilos.
- **Celdas enormes:** con textos de 300 KB, diez veces más de lo que admite Excel, el movimiento
  horizontal no es fluido.
- **Simulado:** el 150 %, porque las dos pantallas del equipo están al 100 %. La ventana 4K es más grande
  que la pantalla: se dibuja entera, pero Windows copia solo la parte visible, cerca de la mitad.
- **Cambiar de filtro, con su dibujo:** 4,5, 7,6 y 18,6 ms.
- **8.000.000 de filas, todas cambiadas:** 144 cuadros por segundo; cambiar de filtro, 38 ms.
- **Suavizado del texto:** desde 20 píxeles Windows usa uno cuatro veces más lento. La tabla fija el
  rápido; sin eso, el percentil 99 al 150 % era de 28 ms.
- **Inicio:** 27 ms hasta la ventana dibujada (límite 150). **RAM en reposo:** 6,7 MB (límite 10), 0 % de
  CPU. **RAM al comparar:** 1,11 a 1,27 veces los archivos, según el tamaño de la ventana.
- **Tamaño del prototipo:** 213 KB.

Diseño:

- Los conteos son los filtros. El primero, "cambios", es el de inicio.
- Celda cambiada: fondo amarillo, valor anterior tachado, nuevo en negrita y variación. En una columna
  numérica los valores nuevos quedan en la misma vertical. Si no cabe todo, primero sale la variación y
  después se corta el valor anterior con "…": nunca desaparece sin dejar señal.
- Columnas "con cambios" o "todas". Parte mostrando la clave, la columna siguiente, que suele ser el
  nombre, y las que cambiaron. El título de cada una dice cuántas celdas cambiaron.
- Si el cambio de una fila queda fuera de la vista, una marca en ese borde lo indica.
- Mapa con un carril por tipo de cambio: la posición lo distingue, no solo el color.
- El pie muestra todas las advertencias, y si son varias, cuántas.
- F8 recorre celda por celda. Al soltar dos archivos juntos, el más antiguo queda como anterior.

### Resultado de la interfaz

Medianas con otros programas abiertos. `.exe`: 365 KB (373.248 bytes), con ícono.

| Medida | Resultado | Límite |
|---|---|---|
| Inicio hasta ver la ventana | 23 ms (21 a 28) | 150 ms |
| RAM privada en reposo | 6,9 MB | 10 MB |
| Procesador en reposo, también con un documento abierto | 0 % | 0 % |
| 1.000.000 de filas × 20 columnas (314 MB): comparar | 0,2 s | – |
| La misma tabla a 1920 × 1200 y 150 %: rueda, página y arrastre, p99 | 2,3 a 4,6 ms | 16,7 ms |
| Cambiar de filtro, y F8, p99 | 5,5 y 3,7 ms | – |
| RAM con ella | 355 MB, 1,13 veces los archivos | 1,3 veces |
| Exportar 1.000.000 de filas cambiadas | 2 s | – |

| Comprobación | Resultado |
|---|---|
| Casos y rondas al azar | 1.239 y 3.000, también con AddressSanitizer |
| Fuzzing del núcleo contra el código ingenuo | 62.600 rondas sobre el código final, sin errores |
| Tabla: lo que se dibuja por partes contra lo que se dibuja entero | 56 series al azar, 14 con AddressSanitizer, sin diferencias |
| Ventana: teclas, clics, archivos, tamaño, tema e idioma al azar, también sin memoria | Unos 22.000 eventos con AddressSanitizer, sin cierres |
| Exportación | Excel 16 la abre sin reparar y sin fórmulas; openpyxl lee lo mismo que se comparó |
| UI Automation | Árbol, tabla, celdas, elección y desplazamiento, leídos desde otro programa |
| Revisión de dos agentes Opus 5.6 que no escribieron el código | 28 hallazgos: dos cierres inesperados, un título que callaba filas sin comparar y un libro que Excel no abría, entre otros. Corregidos y repetidos sus casos. Los arreglos no tuvieron otra revisión |

Sin probar o sin resolver:

- Contraste alto, solo simulado; la escala de 150 % también. Faltan monitores con escalas distintas, un
  lector de pantalla real y LibreOffice.
- Con AddressSanitizer y teclas al azar dentro del diálogo de abrir de Windows apareció una liberación doble
  en `SHELL32`. No se encontró la causa ni ocurrió con el programa normal. Preparar COM antes, como pide
  Windows, la hizo menos frecuente.
- Una tabla de 16.384 columnas en coreano detiene la ventana 0,3 s al aparecer.

---

## 11. Pruebas

| Tipo | Qué comprueba |
|---|---|
| Casos | Uno por cada regla de las secciones 6, 7 y 8, y por cada fila de la tabla siguiente |
| Contraste | Pares generados con diferencias conocidas: LightDataDiff, el comparador ingenuo y el generador deben coincidir |
| Memoria | Se hace fallar cada reserva, una por una: siempre un mensaje, nunca un cierre |
| Fuzzing | CSV, ZIP, XML y XLSX, con límites verificados en cada acceso y AddressSanitizer |
| Programa real | `test-exe.ps1`: códigos de salida, JSON, errores, archivos en uso y rutas largas |
| Cancelación | En cada etapa, y con lecturas lentas simuladas |
| Ventana | Capturas reales en claro y oscuro, al 100 % y 150 %; teclado y UI Automation |

El comparador ingenuo se escribe sin reutilizar código de `core`.

### Casos borde

| Caso | Resultado esperado |
|---|---|
| Archivo solo con encabezado | Se compara; todo queda agregado o eliminado |
| Archivo de 0 bytes | Error claro: no tiene columnas |
| Archivo sin encabezado | Se elige "sin encabezado" y se compara por posición |
| El mismo archivo en ambos lados | Se compara y se avisa |
| Sin columnas en común | Error claro, con ambas listas de encabezados |
| Celda vacía frente a celda ausente | Iguales |
| `VERDADERO` de XLSX frente a `TRUE` de CSV | Iguales |
| `#N/A` y otros errores de Excel | Se comparan como texto |
| Espacio común frente a espacio duro | Distintos; se indica que es un espacio |
| `é` compuesta frente a `é` en dos partes | Distintos |
| `-0` frente a `0`, `+5` frente a `5` | Iguales |
| `$1.000` o `15%` en CSV | Texto. En XLSX, el valor guardado |
| Comilla sin cerrar | Advertencia con la fila donde se abrió |
| Hoja de gráfico o libro sin hojas de datos | Mensaje claro |
| Archivo en red que se desconecta | Mensaje claro; la app sigue |
| Archivo solo en la nube (OneDrive) | Se descarga al leer; se puede cancelar |

---

## 12. Medición

Los límites son los del brief y no se modifican sin tu aprobación. Cada informe incluye
mediana de 7 repeticiones, equipo, método y archivo usado.

- Con caché, en frío y con Defender activo.
- El tiempo de CSV va desde abrir los archivos hasta tener el resultado, sin dibujar.
  Aparte se informa el proceso completo con `--json`.
- RAM en reposo: memoria privada con la ventana abierta y sin archivos cargados.
- Tamaño: con ícono, manifiesto y versión.

Equipo de referencia: Ryzen 9 9900X, 62 GB de RAM utilizables, Windows 11. Es más rápido que un equipo de
oficina, así que cumplir aquí no garantiza cumplir allá. Conviene medir también en uno.

### Resultado de la fase 1

Medianas de 7 con Defender activo y otros programas usando entre 60 % y 97 % del procesador;
con la máquina libre son menores. `.exe`: 112 KB.

| Archivos de 10 columnas | Tiempo | Límite | RAM / archivos |
|---|---|---|---|
| 100.000 filas | 11 ms (23 en frío) | 50 ms | 1,22 |
| 1.000.000, mismo orden | 176 ms (214 en frío) | 500 ms | 1,18 |
| 1.000.000, filas desordenadas | 433 ms | 500 ms | 1,18 |
| 1.000.000, otro separador y orden de columnas | 291 ms | 500 ms | 1,18 |
| 1.000.000, todo entre comillas en el nuevo | 379 ms | 500 ms | 1,16 |
| 1.000.000, ninguna clave coincide | 439 ms | 500 ms | 1,21 |
| 1.000.000, todos los valores como `1.234` | 371 ms | 500 ms | 1,17 |

Proceso completo con `--json`: 29 ms y 143 ms para los dos primeros.

### Resultado de la fase 2

Medianas de 7 con Defender activo y entre 25 % y 35 % del procesador usado por otros programas. Con el
procesador al 100 %, los tiempos se triplican. `.exe`: 162 KB (165.376 bytes), con las mismas DLL.

| Libros de 10 columnas | Tiempo | En frío | Proceso con `--json` | Límite | RAM / archivos |
|---|---|---|---|---|---|
| 100.000 filas (12 MB los dos) | 118 ms | 123 ms | 146 ms | 1 s | 37 MB, 3,1 |
| 1.000.000 de filas (121 MB los dos) | 1,24 s | 1,24 s | 1,29 s | – | 318 MB, 2,6 |
| 100.000 filas, libro contra CSV | 204 ms | – | – | – | 27 MB, 2,0 |

La RAM parece alta frente al archivo porque el libro está comprimido.

CSV frente a la fase 1, en 12 y 13 pares alternados: 1 % más, dentro del ruido (82 ms con 1.000.000
de filas en el mismo orden; 227 ms desordenadas). La RAM no cambia.

| Comprobación | Resultado |
|---|---|
| Casos y rondas al azar | 1.013 y 3.000, también con AddressSanitizer |
| Fuzzing contra el código ingenuo | 386.000 rondas, y 34.000 con AddressSanitizer: sin errores. De ellas, 128.000 y 10.000 sobre el código final. Antes encontró un cierre inesperado, ya corregido |
| Revisión de Opus | 10 hallazgos, corregidos |
| Revisión de seguridad de Fable | Ninguna falla de memoria. Archivos que ocupaban el programa o la memoria, corregidos salvo los límites de la sección 8 |

### Resultado de la fase 4

Los dos flujos se ejecutaron en este equipo, paso por paso, en copias limpias y con las mismas consolas y
opciones que usa GitHub. El compilador fue el de Visual Studio 2022, como el de la imagen elegida.

| Medida, con ese compilador | Resultado | Límite |
|---|---|---|
| Tamaño del `.exe` | 383.488 bytes (374 KB); firmado, 386.464 | 409.600 |
| ZIP | 203 KB | – |
| Inicio hasta ver la ventana | 29 ms, frente a 28 ms con el de este equipo en la misma prueba | 150 ms |
| RAM privada en reposo | 6,9 MB | 10 MB |
| CSV de 100.000 y 1.000.000 de filas × 10 columnas | 8 y 101 ms | 50 y 500 ms |
| XLSX de 100.000 × 10 | 161 ms | 1 s |
| 1.000.000 × 20: comparar, y desplazarse a 1920 × 1200 y 150 %, p99 | 0,2 s, y 3,1 a 5,1 ms | –, y 16,7 ms |

| Comprobación | Resultado |
|---|---|
| Copia limpia | 1.239 casos, 3.000 rondas, AddressSanitizer, un minuto de fuzzing y el ZIP: sin errores |
| Copias alteradas | CI falla con una DLL ajena y con más de 400 KB. El ZIP no se crea con otra etiqueta, con más de 400 KB o si el programa falla su prueba |
| Firma | Con un certificado y un servidor de hora de prueba, en este equipo |
| Publicación | Con un `gh` simulado: crea solo un borrador, con el ZIP y su SHA-256, y se detiene si ya había uno |
| Revisión de un agente Opus 5.6 que no escribió los cambios | 9 hallazgos, ninguno impide publicar. El principal: el README no decía que de cada libro se compara una sola hoja. Corregidos 8; queda 1 menor: las pruebas heredan las variables del certificado |
| Primera ejecución en GitHub | Compiló y pasó los casos, pero falló la prueba del programa: `Start-Process` perdió el código de salida de un programa que terminó muy rápido. Era uno de los hallazgos de la revisión. Reproducido en este equipo y corregido en `test-exe.ps1` |

Sin probar todavía: una ejecución completa en GitHub, la descarga que deja CI, la procedencia y un
certificado real. Tampoco se probó en un disco ReFS.

---

## 13. Riesgos

| Riesgo | Respuesta |
|---|---|
| GDI y DirectWrite no llegan a 60 cuadros por segundo | Se sabe con el prototipo, antes de construir la interfaz |
| 1.000.000 de filas en 0,5 s | El costo está en leer, recorrer bytes y buscar claves. Se mide cada etapa por separado |
| RAM de 1,3 veces con filas cortas | Límite conocido (sección 5); se informa |
| `IOpcFactory` rechaza libros que Excel abre | Cuenta como criterio al elegir, no solo la velocidad |
| Un lector propio de ZIP y XML tiene más superficie de ataque | Fuzzing y revisión de seguridad aparte, hechos en la fase 2 (sección 12) |
| Libros de LibreOffice, Google Sheets y Apache POI | Sin probar con archivos reales de esos programas. Sí con Excel, openpyxl y XlsxWriter |
| Preguntar demasiado | Solo se pregunta si la respuesta cambia el resultado |
| Distinta versión de MSVC en CI | El tamaño que decide es el de CI: 374 KB con Visual Studio 2022, frente a 365 KB con el de este equipo |

---

## 14. Fases

| Fase | Entrega | Se cierra cuando |
|---|---|---|
| 1 | Núcleo, CSV y `--json` | Pasan casos, contraste, fallos de memoria y fuzzing de CSV; tiempos y RAM informados |
| 2 | XLSX | Ambas opciones medidas y una elegida; fuzzing y revisión de seguridad |
| 3 | Prototipo y luego interfaz | Prototipo aprobado; capturas, teclado, accesibilidad, inicio y RAM |
| 4 | CI y ZIP portable | Compila, prueba, controla tamaño y DLL; SHA-256 y firma opcional |

Al cerrar cada fase la revisa un agente Opus que no escribió el código; los lectores,
además, Fable. Se informa el modelo usado y se espera tu aprobación. Commits solo locales; sin push ni publicación.

`scripts\build.bat asan` usa AddressSanitizer si alguna versión instalada de Visual Studio lo
trae para x64. En este equipo está en Build Tools 2022.
