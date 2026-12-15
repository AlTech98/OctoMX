# Glosario español de OctoMX

Este glosario fija las palabras que la interfaz en español usa siempre de la misma manera. Quien traduce
o revisa `octomx_es.ts` lo sigue; una palabra nueva se añade aquí antes de usarla. Las instrucciones
generales para traductores están en [docs/TRANSLATING.md](../docs/TRANSLATING.md).

## Tono

- Español neutro internacional, que se lea con naturalidad en España y en América Latina: sin
  regionalismos ni voseo. "equipo" (no "ordenador" ni "computadora"), "archivo" (no "fichero"),
  "agregar" (no "añadir"), "enlace" (no "link" ni "vínculo").
- Se tutea al usuario ("tus descargas", "pulsa Conectar"), con frases claras y completas.
- Botones, entradas de menú y opciones en infinitivo o con un sustantivo: "Guardar", "Buscar",
  "Abrir carpeta", "Quitar completados". Las órdenes en las frases van en imperativo de tú: "elige",
  "pulsa", "abre".
- Mayúscula solo en la primera palabra (uso español), no en cada palabra como en inglés: "Abrir carpeta",
  no "Abrir Carpeta". Salvo los nombres propios (OctoMX, Hotlist, BitTorrent).
- Signos de apertura ¿ y ¡ siempre. Comillas rectas "..." donde el inglés las pone.
- Tres puntos ASCII "..." donde el inglés los tiene (la entrada abre una ventana); nada de rayas largas,
  se usa una coma o los dos puntos.
- Decimales con coma: "2,5 MB". Las versiones y las direcciones conservan el punto ("Gnutella 0.6",
  "127.0.0.1").
- Las unidades se quedan como en inglés (B, KB, MB, GB, KB/s, ms, min); las cifras las escribe el
  programa según la configuración regional del sistema.
- Los estados (columna Estado, textos de CoreText) van en masculino, referidos al archivo o al
  elemento: "Completado", "En pausa", "Detenido", "En cola". Si una frase lleva un hueco (%1) con un
  nombre o un número, se construye de forma que valga para cualquier valor (sin concordancia de género
  con lo que se inserta: "Usuarios: %1", "Fuentes de %1").

## Palabras fijas

| Inglés | Español | Notas |
|---|---|---|
| download (sustantivo) | descarga | "Descargas", "descarga completada" |
| to download | descargar | botón "Descargar" |
| upload (sustantivo) | subida | "Subidas", "slots de subida" |
| to upload | subir | "subido", "%1 subidos"; en frases sobre lo que otros descargan de ti también "enviar" |
| downloaded / uploaded | descargado / subido | barra de estado "Descargado %1", "Subido %1" |
| Down / Up (barra de estado) | Bajada / Subida | |
| share, to share | compartir | "Compartir carpeta...", "archivos compartidos" |
| shared files | archivos compartidos | la página "Shared Files" se llama "Archivos compartidos" |
| unshare | dejar de compartir | botón "Dejar de compartir", menú "Dejar de compartir carpeta" |
| library | biblioteca | los archivos que compartes |
| file | archivo | |
| folder | carpeta | |
| computer | equipo | |
| tunnel (I2P) | túnel, túneles | la página "I2P Tunnels" se llama "Túneles I2P" |
| hop (I2P) | salto, saltos | "3 saltos"; "hops (0 to 7)" es "saltos (de 0 a 7)" |
| inbound / outbound | de entrada / de salida | "Túneles de entrada", "Longitud de salida" |
| incoming / outgoing | entrante / saliente | "conexiones entrantes" |
| None yet / Not shared (columna Red) | Ninguna aún / No compartido | los nombres de las redes (BT, I2P, eD2k, Kad) se quedan |
| source | fuente | "fuentes", "buscar fuentes ahora", "fuente completa" |
| peer | par, pares | como qBittorrent en español: "12 pares", columna "Pares" |
| seed (sustantivo) | semilla | "semillas", como qBittorrent |
| to seed, seeding | sembrar, siembra | estado "Sembrando"; la página "Torrent Seeding" se llama "Siembra de torrents" |
| swarm | enjambre | "enjambre BitTorrent" |
| queue | cola | "en cola", "cola remota", "Entrar en cola" |
| locally / remotely queued | en cola local / en cola remota | |
| transfer | transferencia | la página "Transfers" se llama "Transferencias" |
| search | búsqueda / buscar | sustantivo "búsqueda"; botón y página "Buscar" |
| result | resultado | |
| user | usuario | |
| Hotlist | Hotlist | nombre de la lista de amigos, sin cambios como en el original (la Hotlist) |
| Browse (ver los archivos de un usuario) | Explorar | "Explorar archivos", la orden del menú de usuario |
| Browse... (elegir un archivo o una carpeta) | Examinar... | como en Windows |
| Whois | Whois | sin cambios |
| chat | chat | |
| chat room | sala | "sala de chat", "Entrar" en una sala, "Salir" de ella |
| channel | canal | donde el inglés dice channel |
| topic (de una sala) | tema | "Tema: %1"; el contexto lo distingue del tema del aspecto |
| theme, themes, skin | tema, temas | "Temas" (página y ventana), "carpeta de temas", "archivo de tema"; color scheme: esquema de colores |
| private message | mensaje privado | |
| screen name | nombre de usuario | el nombre que ven los demás |
| connection type | tipo de conexión | |
| bandwidth | ancho de banda | la página "Bandwidth" se llama "Ancho de banda" |
| speed limit | límite de velocidad | |
| firewall, firewalled | firewall, detrás de un firewall | "estás detrás de un firewall" |
| port | puerto | "puerto TCP" |
| port forwarding | reenvío de puertos | |
| port mapping | asignación de puertos | |
| router | router | |
| default gateway | puerta de enlace predeterminada | como en Windows |
| network adapter | adaptador de red | |
| proxy | proxy | |
| server | servidor | |
| network | red | "red OctoMX", "otras redes"; la página "Networks" se llama "Redes" |
| connect / disconnect | conectar / desconectar | botones "Conectar", "Desconectar" |
| connecting... | conectando... | |
| online / offline | en línea / desconectado | "%1 está en línea"; barra de estado "Desconectado" |
| tracker | tracker | el tracker, los trackers |
| torrent | torrent | el torrent, los torrents |
| magnet link, link | enlace magnet, enlace | |
| hash, hashing | hash, cálculo de hash | los hashes; "Calculando hash 12 de 340" |
| hash set | conjunto de hashes | |
| piece, block, part | pieza, bloque, parte | |
| verify, check | verificar, comprobar | "verificado" para hashes, "comprobar" para pruebas y opciones |
| damaged | dañado | |
| incomplete | incompleto | "archivos incompletos", "Cargar incompletos" |
| pause / resume | pausar / reanudar | "Pausar todo", "Reanudar todo"; estado "En pausa" |
| stop | detener | estado "Detenido" |
| cancel | cancelar | estado "Cancelado" |
| retry | reintentar | |
| remove (de una lista) | quitar | "Quitar", "Quitar descarga" |
| delete (del disco) | eliminar | "Eliminar archivos" |
| clear (una lista, un campo) | quitar / borrar | "Quitar completados" (transferencias), "Borrar" un campo o un historial |
| preview | vista previa | |
| player | reproductor | "reproductor de vista previa" |
| settings | configuración | la ventana "Settings" se llama "Configuración"; "Configuración, Transferencia de archivos" |
| appearance | apariencia | |
| language, system language | idioma, idioma del sistema | |
| interface size | tamaño de la interfaz | |
| setup wizard | asistente de configuración | |
| tray | área de notificación | |
| restart | reiniciar | "Reiniciar ahora", "Más tarde" |
| connection test | prueba de conexión | |
| ignore / unignore | ignorar / dejar de ignorar | "Lista de ignorados" |
| auto responder | respuesta automática | |
| log | registro | |
| problem report | informe de problemas | menú "Informar de un problema..." |
| update | actualización / actualizar | "Buscar actualizaciones..." |
| encryption, obfuscation, plain | cifrado, ofuscación, sin cifrar | |
| timeout, timed out | tiempo de espera, tiempo de espera agotado | en listas cortas "sin respuesta a tiempo" |
| handshake | negociación | "negociación TLS" |
| slot | slot | el slot, los slots (como eMule en español) |
| bootstrap | arranque | "nodos de arranque" |
| index (web) | índice | "índices web" |

## Otras palabras decididas durante la primera traducción

| Inglés | Español |
|---|---|
| Páginas de Configuración: Appearance, Interface, Internet Connection, Connection Options, File Transfers, Queuing, Bandwidth Throttle, File Launching, Links and Files, Search Options, Torrent Seeding, Miscellaneous, Advanced, Other Networks, Web Search, Channels, Search Networks, Launch Options | Apariencia, Interfaz, Conexión a Internet, Opciones de conexión, Transferencia de archivos, Colas, Límite de ancho de banda, Apertura de archivos, Enlaces y archivos, Opciones de búsqueda, Siembra de torrents, Varios, Avanzado, Otras redes, Búsqueda web, Canales, Redes de búsqueda, Opciones de inicio |
| Incoming Files Folder / Incomplete Files Folder | Carpeta de archivos entrantes / Carpeta de archivos incompletos |
| Pause All / Resume All | Pausar todo / Reanudar todo |
| Clear Complete / Clear Incomplete | Quitar completados / Quitar incompletos |
| Purge Users | Reconectar usuarios (el botón vuelve a contactar enseguida las fuentes de las descargas fallidas, caducadas o en cola remota; no "Reintentar", que es Retry, ni "Purgar" o "Eliminar", porque no quita a nadie) |
| Auto Find Sources / Auto Enter Queue | Buscar fuentes automáticamente / Entrar en cola automáticamente; en los botones, por espacio, "Buscar fuentes - 10m" y "Entrar en cola - 100" |
| Find Sources / Enter Queue | Buscar fuentes / Entrar en cola |
| Add To Hotlist | Agregar a Hotlist |
| Time Left (columna) | Restante |
| Ratio (columna) | Ratio |
| Status, Size, Speed, Sources, Peers, Network (columnas) | Estado, Tamaño, Velocidad, Fuentes, Pares, Red |
| Float / Dock (una página) | Desacoplar / Acoplar |
| Join / Host / Leave (una sala) | Entrar / Crear / Salir |
| Favorites | Favoritos |
| Problem Report... | Informar de un problema... |
| About OctoMX... | Acerca de OctoMX... |
| Exit | Salir |
| trash / Recycle Bin / Trash (macOS) | papelera / Papelera de reciclaje / Papelera |
| Unk (velocidad desconocida) | N/D |
| the Next button of the wizard | Siguiente (el nombre que Qt da al botón) |
| topic, timestamp, backscroll | tema, hora, historial |
| release, release notes, What's New | versión, notas de la versión, Novedades |
| Log In, Access token | Iniciar sesión, Token de acceso |
| Terms of Use, I Agree | Condiciones de uso, Acepto |
| On / Off (opciones de un ajuste) | Sí / No; "activado" / "desactivado" para un estado |
| buddy, relay, ultrapeer, leaf, web seed | sin cambios (términos técnicos de las redes) |

## Decisiones de la revisión

| Inglés | Español |
|---|---|
| OctoMX Peer Network | red de pares de OctoMX (con "de"); la página se llama "Red de pares de OctoMX" |
| over I2P / only over I2P | por I2P / solo por I2P ("OctoMX por I2P") |
| primary / secondary connection | conexión primaria / secundaria ("CONEXIÓN PRIMARIA") |
| Act as a relay for other users | Hacer de relay para otros usuarios |
| Bandwidth schedule | Programación del ancho de banda; "la programación" en el texto; la franja de horas es "el horario" |
| Require / Prefer encryption | Exigir cifrado / Preferir cifrado |
| checksum | suma de comprobación |
| stalled | estancado, estancada |
| Follow system (tema, idioma) | Según el sistema |
| Built-in sound | sonido integrado |
| Incoming Message Alert | Aviso de mensaje entrante |
| message flood | ráfaga de mensajes |
| request | solicitud (nunca "petición") |
| user agent | agente de usuario |
| command (del chat) | orden, órdenes ("Las órdenes empiezan por /") |
| host (de una sala) / Host: (de un servidor) | anfitrión / Host: |
| font | fuente |
| OK / Shift / Del | Aceptar / Mayús / Supr |
| kick / ban | Expulsar / Vetar |
| tier (trackers) | nivel |
| Rats Search | Búsqueda Rats |
| video | vídeo (también en el botón de tipo de archivo) |
| bitrate, stream | Bitrate, stream (sin cambios, como en los reproductores en español) |
| porcentajes | con espacio: "85 %", "%1 %" |
| Freq (columna) | Frec. |
| tooltips y descripciones de menú que dicen lo que hace un botón | infinitivo: "Abrir...", "Descargar...", "Mostrar..."; las instrucciones al usuario van con tú: "Elige una carpeta..." |

## Temas y cambio de nombre (6.00)

| Inglés | Español |
|---|---|
| Classic / Classic Light / Modern Dark / Modern Light | Clásico / Clásico claro / Moderno oscuro / Moderno claro (los ids `classic`, `modern-dark` y la opción `--theme classic` no se traducen) |
| Follow system (tema) | Según el sistema, como para el idioma |
| Keep This Theme? / Keep / Go Back | ¿Conservar este tema? / Conservar / Volver atrás |
| built-in / installed / damaged (theme) | integrado / instalado / dañado |
| Install Theme / Install From File... / Install and Use | Instalar tema / Instalar desde archivo... / Instalar y usar |
| Remove (a theme) | Quitar; el archivo se elimina |
| Open Themes Folder | Abrir la carpeta de temas |
| Export Current Look As Theme... / My Look / My Theme | Exportar el aspecto actual como tema... / Mi aspecto / Mi tema |
| Reset To Theme | Restablecer el tema |
| look | aspecto |
| fonts (of a theme) | fuentes |
| run (this run of OctoMX) | sesión ("en esta sesión") |
| Hard to read: %1 (pares de colores) | Difícil de leer: %1; "Texto X sobre Y" |
| theme.ini keys and values (`[theme] name`, `dark`, `light`, `tile`, `bold`, `yes`) | sin traducir, se escriben así en el archivo |
| rename (verbo) | cambiar el nombre de, ponerle otro nombre; "cámbiale el nombre" |
| rename (sustantivo) | cambio de nombre |
| Rename... / Rename (botón, título) | Cambiar nombre... / Cambiar nombre |
| is now called %2 | ahora se llama %2 |
| OK / Cancel (en la ventana Cambiar nombre) | Aceptar / Cancelar |
| it is never overwritten | nunca se sobrescribe |
| archive (zip) | archivo comprimido; "archivo" solo para file |
| picture | imagen |
| system package | paquete del sistema ("se instaló con un paquete del sistema") |
| package manager | gestor de paquetes |
| software updates (del sistema) | actualizaciones de software del sistema |
| in a terminal | en una terminal |

## ed3k (6.02)

| Inglés | Español |
|---|---|
| ed3k | ed3k (nombre de la red, en minúsculas, sin traducir; también `ed3k:node`, `ed3k:nodes`, `ed3k:file`, `.ed3knod`, QUIC) |
| preview (estado de la red) | preliminar en las etiquetas: "ed3k (preliminar)", "Activar ed3k (preliminar)"; "versión preliminar" en las frases. "Vista previa" queda solo para ver un archivo antes de que termine |
| draft / wire version | borrador / versión del protocolo |
| specification | especificación |
| node | nodo, como en Kad ("nodos de arranque") |
| index node | nodo índice (guarda nombres y direcciones publicados y responde a búsquedas, como un servidor eD2k) |
| router (nodo de ed3k) | nodo enrutador: "Hacer de nodo enrutador de ed3k"; "router" sigue siendo el aparato de casa |
| relay | relay, relays (como "Hacer de relay para otros usuarios") |
| node list / node list source | lista de nodos / origen de listas de nodos ("fuente" es la de una descarga); "Usar este origen" |
| first nodes | primeros nodos |
| hash values (de un usuario) | valores hash |

## Dónde se comparte (estado de publicación)

| Inglés | Español |
|---|---|
| Where Is This Shared? | ¿Dónde se comparte? |
| Published (columna) | Publicado |
| Confirmed (los nodos de la red lo reconocieron: el único estado "publicado") | Confirmado; recuento "%n confirmado(s)", columna "Confirmados" |
| Sent (entregado a un servidor que no confirma nada) | Enviado; "%n enviado(s)". Nunca "publicado" |
| In your list (está en la lista con la que respondemos) | En tu lista; "%n en tu lista" |
| Waiting | En espera; "%n en espera"; en los detalles, "esperando..." |
| Off | Desactivado; "%n desactivado(s)" |
| Not possible (una regla lo aparta de la red) | Imposible; "%n imposible(s)" |
| Not known | Desconocido; "%n desconocido(s)" |
| Sent or listed / Not there (columnas de recuento) | Enviados o en lista / Ausentes |
| Network, State, Since, Details, Files, Why | Red, Estado, Desde, Detalles, Archivos, Motivo |
| Check Again | Volver a comprobar |
| detalles tras "Red:" | fragmentos en minúscula sin punto final: "no ofrecido: ...", "no publicado: ...", "sin sembrar: ...", "almacenado en %n nodos" |
| not offered / not published / not seeding | no ofrecido / no publicado / sin sembrar |
| store (Kad, ed3k) | almacenar, almacenamiento |
| announce (tracker) / announced to | anuncio / anunciado a |
| search table (QRP) | tabla de búsqueda |
| share list (Soulseek) | lista compartida |
| push proxy | push proxy (sin cambios) |

Nota: las órdenes del chat (`/msg <user> <text>`) se quedan en inglés, como las quiere el servidor; solo
se traduce la explicación. Los nombres de las páginas de Windows y macOS se escriben como los muestra el
sistema en español ("Firewall y protección de red", "Privacidad y seguridad").

## Nombres que no se traducen

OctoMX, WinMX, BitTorrent, eD2k, eMule, Kad, Gnutella, OpenNap, Soulseek, I2P, DHT, UPnP, NAT-PMP,
Big Buck Bunny, Ubuntu, Debian, y los nombres de programas (VLC, Windows Media Player, Finder).

## Plurales

El español tiene dos formas: singular (1) y plural (0, 2, 3 ...). En los mensajes con `%n` se escriben
las dos: "%n archivo" / "%n archivos", "%n fuente" / "%n fuentes".

| Caso | Español |
|---|---|
| "%1 of %n files" (el sustantivo cuenta el total) | "%1 de %n archivo" / "%1 de %n archivos"; el verbo concuerda con el total: "%1 de %n índices responden" |
| "%n of %1 connected" (la forma sigue a la parte) | "%n de %1 conectado" / "%n de %1 conectados" |
| "%1 of %n results shown" | "Mostrando %1 de %n resultado(s)": el gerundio no depende de %1 |
| "%1 tried" con %1 ya contado ("5 direcciones") | "tras probar %1" |
| piezas contadas sin sustantivo ("%n known", "%n failed") | el género de lo que cuentan según el comentario: fuentes, copias, descargas y conexiones en femenino ("conocida(s)", "confirmada(s)", "activa(s)", "rechazada(s)"); pares, intentos de conexión, archivos, paquetes y trackers en masculino |
| singular sin número | "¿Eliminar este elemento del disco?", "... y una nota más." |
| plural igual al inglés ("%n bytes", "%n torrents") | se lista en same_es.txt |

## Teclas de acceso (&)

Cada entrada de un mismo menú o ventana lleva una letra distinta después de "&". Se elige una letra de la
palabra española, preferiblemente la inicial; si ya está ocupada, otra letra de la misma palabra.
