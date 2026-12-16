# ynotbit — why not bit?

[English](README.md) | [Deutsch](README.de.md) | **Español** | [Français](README.fr.md) | [Português (Brasil)](README.pt-BR.md) | [日本語](README.ja.md) | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [Русский](README.ru.md) | [Українська](README.uk.md)

Un cliente de Bitmessage compacto para escritorio, basado en [notbit](https://github.com/bpeel/notbit),
de [yshurik](https://github.com/yshurik). **Versión actual: 0.9.0.**

ynotbit guarda las claves de las identidades en una bóveda protegida con contraseña y la
correspondencia en un documento de buzón aparte y cifrado. Su repetidor sin claves sigue
recogiendo objetos de la red mientras la bóveda está bloqueada. Al desbloquearla, revisa los
objetos conservados y guarda en el buzón las cartas que te corresponden.

![ynotbit leyendo una carta en Markdown de un contacto con nombre](docs/images/es/desktop.png)

| Chats | Suscripciones | Imágenes en una carta | Respuesta |
|---|---|---|---|
| ![Un chat: mensajes en Markdown con marcas de entrega, junto a la lista de chats](docs/images/es/chats.png) | ![Novedades: las publicaciones de todos los remitentes seguidos en un solo flujo, bajo un cuadro para escribir una publicación](docs/images/es/subscriptions.png) | ![Una carta con una imagen](docs/images/es/pictures.png) | ![Una respuesta que cita la carta en el mismo editor](docs/images/es/reply.png) |

| Canales | Contactos | Escribir a un contacto |
|---|---|---|
| ![Un canal con publicaciones de sus miembros](docs/images/es/channels.png) | ![La libreta de direcciones](docs/images/es/contacts.png) | ![El editor de cartas con el nombre del destinatario](docs/images/es/composer.png) |

## Descarga

[**Versión v0.9.0**](https://github.com/yshurik/ynotbit/releases/tag/v0.9.0): descargas ya
compiladas y probadas en CI para Linux (x86_64), macOS (Apple Silicon) y Windows (x86_64).
Consulta [Límites actuales](#límites-actuales) más abajo para saber qué garantiza cada compilación
y qué no.

**macOS:** la app solo tiene una firma ad hoc y no está notarizada, así que macOS mantiene en
cuarentena la copia descargada. Después de mover `ynotbit.app` a `/Applications`, quita la
cuarentena una vez:

```sh
sudo xattr -cr /Applications/ynotbit.app
```

Si el idioma del sistema es el español, la interfaz aparece en español. También puedes elegir el
idioma en **Ajustes → Apariencia** (se aplica al reiniciar).

## Uso de la app

1. Crea o abre un archivo `.bmvault`. **Archivo → Nueva bóveda…** (o **Crear bóveda** en la
   pantalla de bloqueo) abre un único diálogo que crea la bóveda y su primera identidad, con claves
   aleatorias o a partir de una frase secreta, y con una búsqueda opcional de una dirección más
   corta. **Identidad → Crear identidad…** usa el mismo diálogo; también puedes importar `keys.dat`
   o unirte a un canal con su frase compartida y la dirección esperada.
2. Crea o abre un documento `.bmmail` en Documentos o en otra carpeta donde se pueda escribir.
3. Elige **Escribir una carta**, selecciona el remitente y elige un destinatario: escribe el nombre
   de un contacto o una dirección BM, o usa el botón de contactos junto a **Para**.
   Los cambios se guardan solos en el buzón cifrado.
4. Elige **Enviar**. Los borradores existentes tienen un control **Editar / Enviar**.
5. Sigue el progreso en la **Bandeja de salida**. La búsqueda de claves y la prueba de trabajo
   pueden tardar; el acuse del destinatario es asíncrono y no es una confirmación de lectura.
6. Bloquea la bóveda al terminar. La preparación se pausa, el buzón se cierra y el repetidor sigue
   tratando los objetos de red cifrados que ya se entregaron.

Quienes te escriben, con una carta a una de tus identidades o con un chat, entran solos en la
libreta de direcciones cuando llega su correo, cada uno con un nombre sacado de su dirección (un
nombre como Noble Llama of Discourse, que puedes cambiar en **Contactos**). Una difusión o una
publicación de un canal no añade a nadie. Si quitas a alguien de la libreta, se queda fuera por
mucho que escriba; si lo vuelves a añadir a mano, vuelve a añadirse solo. Para poner nombre a
cualquier otra persona, haz clic en el botón de persona con un más junto a su dirección en una
carta o arriba en un chat, o usa **Contactos → Añadir contacto…**. Los nombres aparecen entonces en
la lista de mensajes, el lector y el editor de cartas, siempre junto a la dirección completa.

Para chatear, abre **Chats** en la barra lateral y elige **Nuevo chat**: escribe el nombre de un
contacto o una dirección BM y, si tienes varias identidades, elige con cuál chatear. Los mensajes
son Markdown; Intro envía y Mayús+Intro empieza una línea nueva. Un chat conserva su identidad,
así que la misma persona con dos de tus identidades son dos chats. La marca bajo tu mensaje
muestra hasta dónde ha llegado: en espera, enviado a la red, entregado (el acuse del destinatario,
no una confirmación de lectura). Un mensaje de chat vive 24 horas en la red, y el que no se ha
entregado para entonces aparece como caducado; los chats se quedan en tu buzón y sus copias de
seguridad, fuera de la Bandeja de entrada.

Para seguir las difusiones de un remitente, abre **Suscripciones** y elige **+ Suscribirse…** (o
**Identidad → Suscribirse a difusiones…**), y da su dirección BM o un apodo como `@ben`, que un
nickbot busca por ti (su respuesta tarda unos minutos); sus publicaciones aparecen como novedades.
Los buzones nuevos ya siguen el Resumen de Bitmessage y los avisos de actualización de ynotbit. La
página se abre en **Novedades**: las publicaciones de todos los remitentes seguidos en una sola
lista, las más recientes primero, cada una con su remitente arriba y, junto a la dirección, botones
para copiarla, escribir una carta al remitente y preguntar a un nickbot por su apodo; elige un
remitente para ver solo las suyas (los mismos botones están en la cabecera) y haz clic derecho en
un remitente (o en Novedades) para **Marcar todo como leído**. Una publicación larga muestra sus
primeras líneas, tantas como mide de alto la columna de botones de al lado, con **Mostrar más**
debajo; **Mostrar menos** la vuelve a cerrar.

La estrella al final de la primera línea de una publicación la guarda. **Destacados**, el elemento
bajo Novedades, lista las publicaciones que guardaste, la última que destacaste primero, cada una
con su remitente arriba; quita la estrella y la publicación sale de ahí. Una publicación que
archivas se queda en **Destacados** (su botón Archivar está desactivado), y la que mandas a la
papelera no aparece ahí.

Arriba de **Novedades** hay un cuadro para escribir una publicación propia: haz clic en «¿Qué
estás pensando?» y se abre con la identidad desde la que publicar (no un canal: un canal no tiene
seguidores; escribe en él desde su página), el editor Markdown del editor de cartas con sus
botones de negrita, cursiva, código, enlace e imagen, y **Publicar** (Ctrl+Intro, Cmd+Intro en un
Mac). La primera línea del texto es el asunto de la publicación. Lo que escribes se guarda como
borrador del buzón un momento después de que dejas de escribir, para que salir de la página o
cerrar la app no lo pierda, y el cuadro lo recupera la próxima vez; vaciar el cuadro manda el
borrador a la Papelera. **Abrir en el editor de cartas** lleva el texto allí, como el mismo
borrador. A partir de la mitad del espacio que tiene una carta, el cuadro muestra cuánto ocupa el
texto; por encima del límite el medidor se pone rojo y Publicar se desactiva. Después de Publicar,
una línea bajo el cuadro sigue la publicación: preparando la prueba de trabajo, enviando, enviada,
o por qué no salió. La primera publicación desde una identidad sigue a esa identidad, para que la
publicación vuelva de la red a Novedades, ya leída.

ynotbit también escucha, en silencio, las difusiones de todas las personas con quienes tratas: tus
contactos y quienes reciben tus cartas, chatean contigo o te escriben (salvo los canales). Un
remitente así no aparece en **Suscripciones** hasta que publica algo, o hasta que te suscribes a
propósito; la lista pone arriba al remitente que publicó por último. Un buzón de antes se pone al
día una vez, y también lo que trae una importación de PyBitmessage.

Para añadir una imagen a una carta, usa el botón **+** del editor de cartas, el menú contextual, o
suelta archivos de imagen sobre la carta. Los archivos de cualquier otro tipo se adjuntan igual
(**Adjuntar archivos...** en el menú **+**, el clip del cuadro de publicación de Novedades, o
soltándolos en cualquier parte del editor) y se muestran como una ficha con su nombre y tamaño.
Haz clic en un archivo de una carta para guardarlo, o arrástralo a una carpeta; un archivo
guardado lleva la marca de descarga del sistema, así que el sistema pregunta antes de ejecutar un
programa que alguien te envió.

Cerrar la ventana no termina ynotbit. Sigue en el área de notificación (la barra de menús en
macOS), recibiendo, y el menú del icono tiene **Mostrar ynotbit** u **Ocultar ynotbit**, **Nueva
carta**, **Nuevo chat**, **Ajustes…** y **Salir**. Elige **Salir** para terminar la app (en Windows
y Linux también está en **Archivo**). Donde un escritorio no tiene área de notificación (GNOME sin
su extensión), cerrar la ventana cierra la app, como antes. Volver a abrir ynotbit muestra la
ventana del que ya está en marcha.

**Archivo → Copia de seguridad del buzón y la bóveda** guarda los dos documentos. Conserva ambos:
un buzón solo no puede recuperar su clave de cifrado. Cambiar una contraseña no invalida las copias
antiguas de la bóveda ni las copias de seguridad. La importación conserva el `keys.dat` original
en texto claro.

**Archivo → Importar datos de PyBitmessage…** trae las identidades, canales, libreta de
direcciones, suscripciones y cartas de una instalación de PyBitmessage a la bóveda y el buzón
abiertos. Busca en la carpeta habitual de PyBitmessage (`~/Library/Application Support/PyBitmessage`
en macOS, `%APPDATA%\PyBitmessage` en Windows, `~/.config/PyBitmessage` en Linux) o eliges tú la
carpeta, muestra lo que contiene e importa con una barra de progreso y el tiempo restante. Las
cartas conservan sus fechas y si se leyeron; las cartas que PyBitmessage aún no había enviado se
convierten en borradores, y no se envía nada. Los archivos de PyBitmessage solo se leen, así que
puede seguir abierto, y volver a importar solo añade lo que falta. No se importan los datos de
red, las claves públicas guardadas, la lista negra ni la lista blanca.
Las personas que escribieron las cartas importadas, y aquellas a las que fueron las enviadas,
entran en la libreta de direcciones, cada una con un nombre sacado de su dirección.
Si los datos de PyBitmessage están en el ordenador, a un buzón que no ha pasado por la importación
se le ofrece cada vez que se abre o se crea, hasta que se importa o eliges No volver a preguntar. Al
terminar la importación, ynotbit te recuerda que PyBitmessage guarda sus datos, tus claves privadas
incluidas, sin cifrar, para que, cuando te hayas pasado del todo, consideres eliminar su carpeta;
ynotbit nunca la elimina.

**Apodos.** Un *nickbot* es un servicio que da nombres cortos a las direcciones de Bitmessage:
`@ben` para una persona, `/echobot` para un bot, `#general` para un canal. **Ajustes → Nickbots**
lista hasta cinco (el primero es el predeterminado; cada uno tiene un color, tomado de los niveles
de cita de una carta, y un apodo se muestra en el color del nickbot que lo avala).
**Contactos → Buscar personas…** pregunta a un nickbot por un apodo, un nombre o una dirección y
añade lo que encuentra a la libreta de direcciones, **+ Suscribirse…** acepta un apodo con `@` en
lugar de una dirección, y el diálogo de nueva identidad registra el apodo de la nueva identidad en
el nickbot predeterminado salvo que lo desactives. El botón **?** junto a la dirección de un
contacto sin apodo, en una carta o arriba en un chat, se lo pregunta al nickbot predeterminado.
Las consultas se envían desde un canal que tienen todos los ynotbit, así que el nickbot no puede
saber quién pregunta; tardan unos minutos. El servicio en sí es `nickbot/` (Go): consulta
[docs/nickbot.md](docs/nickbot.md).

**Programas y asistentes de IA.** **Ajustes → API e IA** deja que los programas de este ordenador
usen ynotbit: una API REST con claves que solo hacen lo que permites (solo lectura, acceso total o
cualquiera de ocho ámbitos, como enviar cartas, publicar o gestionar contactos), un flujo de
eventos por WebSocket o Server-Sent Events que avisa de cartas nuevas, chats y cambios de entrega
en cuanto ocurren, y un servidor MCP para que asistentes de IA como Claude puedan leer y, si lo
permites, escribir. Con **Preguntarme** activado, nada de lo que escribe un asistente se envía
antes de que pulses Permitir. **Abrir el explorador de la API** muestra la documentación de la API
REST en tu navegador, donde se puede probar cada solicitud (Swagger UI, incluido en la app). Solo
escucha en 127.0.0.1 y está desactivada hasta que la activas: consulta
[docs/local-api.md](docs/local-api.md).

## Funciones

- Bóveda portátil: Argon2id (64 MiB, 3 pasadas) y XChaCha20-Poly1305; reservas de memoria
  protegidas para las claves; cambios de contraseña; etiquetas de identidad; canales
  deterministas v3/v4. Un solo diálogo crea una bóveda con su primera identidad: claves aleatorias,
  o claves derivadas de una frase secreta como las deriva PyBitmessage, con una búsqueda opcional
  de una dirección más corta.
- Buzón SQLCipher: borradores, cuerpos de mensajes, direcciones, claves públicas, registros de
  entrega, tokens de acuse, suscripciones y puntos de control permanecen cifrados.
  Los buzones v1 existentes migran en una transacción sin perder borradores.
- Envío con las claves públicas de los destinatarios; búsqueda de claves públicas v2/v3/v4 y
  respuestas; prueba de trabajo en segundo plano y cancelable, en todos los núcleos de la CPU
  menos uno y en la GPU (Metal en macOS, OpenCL en los demás); bandeja de salida e historial de
  entrega persistentes.
- Descifrado de mensajes directos y verificación del remitente; acuses; reintentos automáticos
  limitados al caducar; reintento y cancelación manuales; respuesta con la clave autenticada del
  remitente. Cancelar no puede recuperar objetos ya retransmitidos.
- Libreta de direcciones: contactos con nombres locales y privados, guardados en el buzón cifrado
  y nunca enviados. Quienes te escriben se añaden cuando llega su correo, y un clic añade a
  cualquiera desde una carta o un chat; nombres en la lista, el lector y el editor de cartas
  (autocompletado por nombre y un selector de contactos); la dirección completa siempre se ve junto
  al nombre.
- Los canales se llaman `#<nombre>`. El nombre de un canal público es su frase compartida
  (`bitmessage` es `#bitmessage`); uno secreto tiene un nombre propio y una frase que se escribe
  oculta. Los nombres antiguos `[chan] <frase>` pasan a ser `#<frase>` al abrir la bóveda.
  Los canales tienen un selector con nombre, listas de mensajes y búsqueda propias, y la acción
  Escribir en el canal. Una publicación en un canal es una carta al canal, como la envía
  PyBitmessage: **Anónimo** (firmada por el propio canal, la opción predeterminada) o **Personal**
  (firmada por una de tus identidades). La lista de canales se pliega en una columna de identicons
  con puntos de no leídos. Las direcciones BM usan una fuente de ancho fijo; cada dirección tiene un
  identicon al estilo de GitHub.
- El lector enmarca cada carta según su tipo (personal, personal en canal, publicación anónima de
  canal, difusión) y ofrece las vistas sin formato, texto, Markdown y hexadecimal, y detecta solo el
  Markdown y los datos binarios ilegibles. El asunto, los detalles y el cuerpo se desplazan juntos.
- Los detalles del mensaje alinean las direcciones del remitente y del destinatario, colorean un
  acuse recibido y muestran la cronología de entrega registrada: preparado, clave disponible,
  enviado a los pares, confirmado o recibido en el buzón.
- Publicación de difusiones (objetos v4/v5) y **Suscripciones**: los remitentes seguidos en una
  barra como la lista de canales, y las publicaciones de cada remitente como novedades en tarjetas
  con Copiar texto, Abrir en una ventana, Archivar y Mover a la papelera, una estrella para guardar
  una publicación (las guardadas están en **Destacados**) y un botón junto a la dirección del
  remitente para escribirle una carta; un cuadro arriba de Novedades escribe una publicación propia.
  Los buzones nuevos siguen el Resumen de Bitmessage. Canales compartidos, búsqueda en carpetas que
  se ejecuta en segundo plano, estado de lectura, archivo, papelera con restauración y eliminación
  definitiva explícita.
- **Chats**: conversaciones de uno a uno en una página de la ventana principal. La lista muestra la
  imagen y el nombre de cada interlocutor, el mensaje más reciente y su hora, una marca de entrega
  para los tuyos y el número de no leídos, con el total como insignia en el icono de Chats; la
  conversación muestra mensajes en Markdown en burbujas con su hora y su marca. Un chat es entre una
  de tus identidades y un interlocutor, y conserva esa identidad. Intro envía, Mayús+Intro empieza
  una línea; los enlaces preguntan primero y solo abren `https`. Un mensaje de chat es un mensaje de
  Bitmessage normal con el asunto vacío y un pequeño cuerpo JSON, que la red conserva 24 horas; usa
  la prueba de trabajo, la publicación y el acuse de una carta, se queda fuera de la Bandeja de
  entrada y sigue en tu buzón y sus copias de seguridad después de que la red lo descarte.
- **Contadores de no leídos**: los iconos de Bandeja de entrada, Canales, Suscripciones y Chats de
  la columna izquierda llevan insignias con su número de no leídos, y el total aparece en el icono de
  la app en el Dock, la barra de tareas o el lanzador, donde el sistema lo muestre
  (**Ajustes → Notificaciones → Icono de la app** lo desactiva).
- Avisos de actualización: las difusiones firmadas desde la dirección de versiones de ynotbit
  (`BM-2666hf5eAbjCJMaPwC7eG3Um55QJGM`) muestran un aviso cuando sale una versión más nueva, sin
  suscribirse; **Ajustes → Notificaciones** los desactiva.
- Sonidos: **Ajustes → Notificaciones** reproduce un sonido con un chat nuevo o un correo nuevo, a
  partir de un tema de archivos WAV. El tema incluido es retro, y sus dos sonidos los sintetiza
  `scripts/make-default-theme.py`; un tema es un ZIP con `new-chat.wav` y `new-mail.wav`, que se
  añade desde la misma página.
- Un repetidor notbit aparte, en Linux, macOS y Windows, no recibe ninguna clave de la bóveda ni
  del buzón. Se identifica ante los pares como `/ynotbit:<version>/`. Su cola local limitada acepta
  objetos de la red, valida la prueba de trabajo y registra la aceptación, el rechazo y las ofertas
  a los pares conectados. El estado de recepción sobrevive a los reinicios.
  Con los pares que lo ofrecen (PyBitmessage, MiNode), el enlace pasa a TLS después del saludo
  inicial, como hace PyBitmessage: ECDH anónimo, que oculta el tráfico a un observador pasivo pero
  no autentica al par.
- Los objetos de la red están en un único archivo SQLite, `objects.sqlite`, que el repetidor
  escribe y recorta según los límites de retención y que la app lee, así que los objetos nuevos
  llegan al buzón en la siguiente actualización.
- El escritorio usa Qt Widgets, sin QML ni Qt Quick. Una lista dibujada guarda como mucho tres
  páginas de 100 resúmenes de mensajes y solo carga el cuerpo del seleccionado.
- El editor de cartas es un editor Markdown visual. La marca junto a cada párrafo (¶, H1–H6,
  lista, código) abre **Convertir en**, como en MarkText. Las respuestas citan la carta al estilo
  del correo con `>` en el mismo editor: el texto citado se puede editar pero sigue citado, y el
  lector muestra los niveles de cita como barras de colores. Las cartas se pueden reenviar.
- Las imágenes viajan dentro de la carta como URL `data:` estándar de Markdown, reducidas para que
  quepan en una carta, ya que Bitmessage no tiene adjuntos. El lector las muestra, y también las
  imágenes incrustadas de PyBitmessage; solo se cargan PNG, JPEG, GIF y WebP. Los demás archivos
  viajan enteros de la misma manera, como un enlace de referencia cuya URL `data:` nombra el
  archivo (`[report.pdf][file1]` y `[file1]: data:application/pdf;name=report.pdf;base64,...`),
  así que una carta lleva unos 190 KB de archivo. Una respuesta nombra los archivos de la carta a la
  que responde; un reenvío los lleva consigo.
  Los mensajes se muestran con un documento Markdown seguro que no carga archivos locales ni
  imágenes remotas. La apariencia sigue por defecto el esquema de colores del sistema y se puede
  fijar en claro u oscuro.
- Interfaz en inglés, alemán, español, francés, portugués de Brasil, chino simplificado y
  tradicional, japonés, coreano, ruso y ucraniano. Sigue el idioma del sistema, o elige uno en
  **Ajustes → Apariencia** (se aplica al reiniciar). Las fechas siguen el idioma elegido.
- Número de pares, modo sin conexión, reinicio del nodo y una página de **Ajustes** en la ventana
  principal (el engranaje de la barra lateral, o **Archivo → Ajustes…**) con las secciones Red (par
  adicional, proxy SOCKS5, conexiones entrantes, puerto del router), Almacenamiento, Envío,
  Apariencia, Notificaciones, Nickbots, API e IA y Seguridad; retención configurable de la caché de
  red, documentos recientes y copia de seguridad conjunta.

La entrega distingue **en cola → pidiendo la clave → preparando el acuse → prueba de trabajo →
esperando a los pares → esperando confirmación → confirmado**. Las difusiones y los mensajes de
canal pueden terminar como **publicado**, sin acuse de un destinatario.
Ofrecer un objeto a los pares no prueba que cada par ni el destinatario final lo hayan recibido.

## Compilar y probar

Requisitos: CMake 3.22+, C++20, Qt 6.8+ (Core, Gui, Widgets, Network, Multimedia, Test), OpenSSL,
libsodium, SQLCipher, pkg-config, Ninja.
Python 3 ejecuta las pruebas del repetidor en loopback. Autoconf, Automake, make y Tcl hacen falta
para compilar desde el código fuente las dependencias de almacenamiento fijadas.

```sh
scripts/build-dependencies.sh /absolute/scratch /absolute/deps
export PKG_CONFIG_PATH=/absolute/deps/lib/pkgconfig
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/absolute/Qt/6.8.3/macos \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

En Linux, usa el directorio `gcc_64` de tu instalación de Qt. El destino del ejecutable es
`ynotbit`; macOS produce `ynotbit.app`. Las pruebas usan documentos temporales y pares en
loopback, nunca mensajes de la red pública. Los fixtures de protocolo independientes se pueden
regenerar con `tests/generate_wire_fixtures.py` usando Python cryptography 50.0.1; las pruebas
normales no necesitan ese paquete.

En Windows, compila con MSVC y Ninja; obtén OpenSSL, libsodium y SQLCipher con
[vcpkg](https://github.com/microsoft/vcpkg) (manifiesto `vcpkg.json`, triplete `x64-windows`) en
lugar de `build-dependencies.sh`, y pasa
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`. La secuencia exacta, verificada
en CI para las tres plataformas, está en `.github/workflows/release.yml`.

Las traducciones están en `translations/ynotbit_<lang>.ts` y se pueden editar con Qt Linguist o
con cualquier editor de texto. Después de cambiar textos visibles en el código, ejecuta
`cmake --build build --target update_translations` para actualizar los archivos;
`scripts/check-translations.py` (también una prueba) falla si hay entradas sin traducir o marcadores
`%1` rotos. Los mensajes de error de las capas de almacenamiento y de protocolo los recoge
`scripts/update-error-catalog.py`.

Las capturas del README salen de datos de demostración, no de un buzón real. Regenéralas con
`cmake --build build --target readme_screenshots` y
`QT_QPA_PLATFORM=offscreen build/readme_screenshots docs/images`; las de español, con cartas de
demostración en español, con `... docs/images/es es`.

Para empaquetar una compilación y distribuirla, con las bibliotecas de ejecución de Qt incluidas:

```sh
# macOS
scripts/package-macos.sh /absolute/build /absolute/ynotbit-macos-arm64.zip /absolute/Qt/6.8.3/macos
# Linux — un único AppImage autónomo con linuxdeploy
scripts/package-linux.sh /absolute/build /absolute/ynotbit-x86_64.AppImage /absolute/Qt/6.8.3/gcc_64
```
```powershell
# Windows
scripts/package-windows.ps1 -BuildDir C:\absolute\build -OutputZip C:\absolute\ynotbit-windows-x86_64.zip `
  -QtBinDir C:\absolute\Qt\6.8.3\msvc2022_64\bin -VcpkgBinDir C:\absolute\build\vcpkg_installed\x64-windows\bin
```

## Documentos, datos de red y portabilidad

Los documentos de la bóveda y del buzón están donde tú elijas. El directorio del nodo y la caché es
`ynotbit` en la ubicación de datos de aplicación de Qt (`~/.local/share/ynotbit` en Linux). Las
versiones anteriores a 0.7.2 lo guardaban como `NotbitDesktop/Notbit Desktop`; el primer inicio de
una versión más nueva mueve esa carpeta, y los ajustes, a los nombres nuevos.
`--data-dir /absolute/path` cambia la carpeta del nodo. `--portable` usa `./notbit-data/node`
relativo al directorio de inicio. `--offline` arranca sin conexiones de red. El repetidor se detiene
cuando se cierra la aplicación. El repetidor acepta conexiones entrantes en el puerto 8444 (nunca
si hay un proxy) y pide al router que abra ese puerto con UPnP; **Ajustes → Red** desactiva
cualquiera de las dos cosas.

La retención de red predeterminada es de 2 GiB / 90 días, que el repetidor mantiene en
`objects.sqlite` en la carpeta del nodo; cámbiala en **Ajustes → Almacenamiento**.
La retención local puede durar más que la caducidad del protocolo, lo que permite revisar objetos
más tarde, al desbloquear. Descartar un objeto conservado puede impedir recuperarlo después; las
cartas ya guardadas en el buzón no se ven afectadas. La prueba de trabajo se ejecuta en todos los
núcleos de la CPU menos uno, y en la GPU si la hay; `YNOTBIT_NO_GPU=1` la deja a la CPU.

## Límites actuales

Esto sigue siendo software en desarrollo. Las pruebas locales cubren la migración de documentos,
los objetos malformados, los fixtures de protocolo, la prueba de trabajo real, la entrega por el
controlador, el bloqueo y la reapertura, las acciones del escritorio y la publicación real a través
de un repetidor en loopback. Esto no es una auditoría de seguridad independiente ni una
certificación de interoperabilidad con la red pública. Bloquear libera las claves protegidas y
cierra el acceso; no se garantiza que las copias del texto mostrado que hacen Qt o el sistema se
borren de toda la memoria, el swap, los volcados de memoria o las capturas de pantalla.

La compilación empaquetada para macOS es para **Apple Silicon, macOS 15.6+** e incluye sus
dependencias de ejecución. Tiene una firma ad hoc, sin firma Developer ID ni notarización.
Desde 0.5.0, la compilación para Windows también ejecuta el motor notbit, mediante una pequeña capa
de Winsock (`third_party/notbit/src/ntb-win32.c`). Windows no tiene una señal que la app pueda
enviar al nodo para que se detenga limpiamente, así que el nodo se termina al salir; el trabajo
que el almacén tenía en cola pero aún no había escrito se pierde.
La descarga para Linux es un único AppImage. El paralelismo de CPU configurable no está
implementado.

`.github/workflows/release.yml` compila, prueba y empaqueta Linux, macOS y Windows con cada push de
una etiqueta `v*` (o al lanzarlo a mano), y luego adjunta los tres archivos a una versión de GitHub.

Consulta la [verificación](docs/verification.md), la [arquitectura](docs/design.md) y la
[atribución a terceros](THIRD_PARTY.md). El código propio de ynotbit tiene licencia MIT; los
componentes incluidos conservan sus propias licencias.
