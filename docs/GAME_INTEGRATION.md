<a id="english-version"></a>

<p align="center">
  <a href="#english-version"><img src="img/gb.png" width="20" alt="English"> English Version</a> &nbsp;•&nbsp; <a href="#versione-italiana"><img src="img/it.png" width="20" alt="Italiano"> Versione Italiana</a>
</p>

# OpenFIRE Scope Daemon: game integration guide

How a game sends video to the OpenFIRE scopes, over UDP or TCP.

## Overview

To show an image on a player's OpenFIRE scope, your game sends raw 240 x 240 pixels to the **OpenFIRE Scope Daemon** on the same PC, over UDP or TCP. You never talk to the hardware. The daemon handles compression, bandwidth, the radio link, lost packets and rotation of the image with the gun's roll.

```
your game --127.0.0.1--> OpenFIRE Scope Daemon --USB--> dongle --radio--> scope on the lightgun
```

Your game only has to do three things:

1. **Ask** which players have a scope (discovery, once a second).
2. **Send** a 240 x 240 image, up to 60 times a second, to each of those players.
3. **Say "paused"** while the game is in a menu, so the scope keeps the last image.

Everything is local (`127.0.0.1` only), little-endian, with no handshake and no acknowledgements. There is no library to link: a plain socket is enough.

## Quick start

Use a ready library if one exists for your language. The [examples](../examples/README.md) folder has one for C, C++, C#, Unity, Godot, Unreal, Python, JavaScript and Lua, plus a MAME plugin. All of them use the same function names: `open`, `update`, `has_scope`, `send_frame`, `set_paused`, `close`. Write your own code only if none fits.

**UDP or TCP?** Use UDP unless your environment cannot open UDP sockets. The image and the rules are the same; only the transport changes.

| | UDP (recommended) | TCP (for programs without UDP) |
| --- | --- | --- |
| Typical user | Games, engines, emulators | Scripting hosts with TCP only (e.g. MAME Lua plugins) |
| Discovery | One `WHOAMI` datagram to port 47810, one reply datagram | Connect to port 47810, write `WHOAMI`, read until the daemon closes |
| One image | 15 datagrams of 16 rows each | One write: 16-byte header + all 240 rows |
| Connections | None | One open connection per player |
| Lost data | A lost strip only drops that frame | Not possible; a wrong header closes the connection |

**Test without hardware.** Run `python examples/Tools/fake_daemon.py` (close the real daemon first, both use port 47810). It answers the discovery as if four scopes were paired and checks every packet with the daemon's rules. Once a second it prints the fps it receives, incomplete frames and invalid packets with the reason. `--save frames` writes what each scope would show as a PNG. See [examples/Tools](../examples/Tools/README.md).

## Ports and discovery

There is one discovery port and one video port per player. UDP and TCP use the same port numbers. Every port listens on `127.0.0.1` only.

| Port | Purpose | Notes |
| --- | --- | --- |
| 47810 | Discovery and commands | The user can change it in the daemon settings |
| 47811 to 47814 | Video for players 1 to 4 (defaults) | If one is busy, the daemon picks another (47815 to 47830). **Always use the `PORT` from the discovery reply.** |

**Request.** Send the 6 ASCII bytes `WHOAMI`, with no terminator. Over TCP a trailing `\n` is allowed.

**Reply.** One line per dongle, separated by `\n`, with no newline at the end:

```
OF_SCOPE:P1;PORT=47811;FW=7.2.0;CH=36;SRC=UDP;FPS=42;Q=61;C=520;DROP=0;QFULL=0;CAP=0
OF_SCOPE:P3;PORT=47813;FW=7.2.0;CH=40;SRC=NONE;FPS=0;Q=0;C=450;DROP=0;QFULL=0;CAP=0
OF_SCOPE:UNPAIRED;FW=7.2.0;CH=44
```

| Line starts with | Meaning | What the game does |
| --- | --- | --- |
| `OF_SCOPE:Pn` | Player n (1 to 4) has a scope | Send that player's video to `PORT=` |
| `OF_SCOPE:UNPAIRED` | A dongle with no scope paired yet | Nothing |
| `OF_SCOPE:NONE` | No dongle connected | Nothing |

To parse a line, split it on `;`. The first piece is the kind (above); every other piece is `KEY=VALUE`. **Read only `PORT` and ignore every other key**, including ones added in later versions. The other keys are diagnostics: `SRC` is what the scope shows now (`NONE`, `UDP`, `TCP`, `PAUSE`, `DXGI`, `CLIP`), `FPS` the frames per second to the scope, `Q` the compression quality, `C` the estimated bandwidth in KB/s.

**When to ask.** Ask once a second, every second, for the whole game. Scopes can be paired, switched off or moved to another player at any time. If no reply arrives for 3 seconds, treat every scope as gone and keep asking. Never block the game loop waiting for the reply.

**Optional commands** go to the same port, from this PC only, with no reply:

| Command | Effect |
| --- | --- |
| `CAPTURE;ON` / `CAPTURE;OFF` | Turns the daemon's screen capture on or off (Windows), for players the game sends no video to. Ignored if the user has not allowed the capture. |
| `SUSPEND;T=n` / `RESUME` | Releases the dongles' serial ports for n seconds (1 to 600; `SUSPEND` alone is 120 s), for example while flashing firmware. Games do not need this. |

## The image and the 16-byte header

Every video message, UDP or TCP, starts with the same 16-byte header, followed by raw pixels. All numbers are little-endian.

| Offset | Size | Field | Value |
| --- | --- | --- | --- |
| 0 | 2 | magic | ASCII `O`, `F` (0x4F, 0x46) |
| 2 | 1 | version | 1 |
| 3 | 1 | format | 0 = RGB888, 1 = RGB565, 2 = BGRX8888 (table below) |
| 4 | 4 | frame | u32 frame number, +1 for every new image, per player; wrapping is fine |
| 8 | 1 | strip | UDP: 0 to 14. TCP: 0. Pause packet: 0xFF |
| 9 | 1 | strips | Always 15 |
| 10 | 1 | player | 1 to 4; must match the player of the port |
| 11 | 4 | session | u32, random and non-zero, chosen once per game run |
| 15 | 1 | reserved | 0 |

In C, declare it as a struct under `#pragma pack(1)`; in Python it is `struct.pack("<2sBBIBBBIB", b"OF", 1, fmt, frame, strip, 15, player, session, 0)`.

**The image.** It is always 240 x 240 pixels: rows top to bottom, pixels left to right, with no padding between rows. If your read-back is upside down (OpenGL `glReadPixels`, Unity) or has padded rows, fix that before sending.

| Format | Code | Bytes per pixel | Byte order of one pixel | UDP datagram (one strip) | TCP message (one image) |
| --- | --- | --- | --- | --- | --- |
| RGB888 | 0 | 3 | R, G, B | 11,536 bytes | 172,816 bytes |
| RGB565 | 1 | 2 | u16 little-endian: R bits 15-11, G 10-5, B 4-0 | 7,696 bytes | 115,216 bytes |
| BGRX8888 | 2 | 4 | B, G, R, ignored | 15,376 bytes | 230,416 bytes |

The sizes include the 16-byte header. RGB888 or BGRX8888 give the best quality. Of these three formats, send the one you already have in memory. RGBA8888 (Unity `RGBA32`, OpenGL `GL_RGBA`, Godot `FORMAT_RGBA8`) is **not** a protocol format: drop the alpha and send RGB888. The C, C++, C# (and Unity), Python, JavaScript and Lua libraries in [examples](../examples/README.md) accept RGBA8888 and do this for you. The Godot and Unreal clients take only the three protocol formats; their components already deliver one of them (Godot converts with `Image.convert(Image.FORMAT_RGB8)`, Unreal sends `FColor` as BGRX8888). Never mark RGBA as BGRX8888: the length is the same, so the daemon accepts it, but red and blue come out swapped.

**Frame and session rules** (the same for UDP and TCP):

- Keep a separate frame counter for each player, and add 1 for every new image.
- The daemon shows an image only when all of it has arrived. A strip of an older frame is ignored; a strip of a newer frame drops the incomplete one.
- Choose a new random session at every game start. A new session, or 500 ms with no video, resets the counter check, so any frame number is accepted again.
- A packet with a wrong magic, version, format, strips count, player or length is dropped. Over TCP a wrong magic, version, format, strips count or player also closes the connection (see TCP below).

**Pause packet.** It is the 16-byte header alone, with strip = 0xFF, and the same format, player and session as the video. The frame number is not checked. Send it every 200 ms while the game is paused. The scope then keeps the last image instead of showing NO SIGNAL. The next image ends the pause.

## UDP: step by step

1. **Open** one UDP socket for everything; it does not need to bind to a port. Set its send buffer to at least 64 KB (`SO_SNDBUF`; the libraries use 4 MB). Make the receive non-blocking, or give it a short timeout.
2. **Discover.** Once a second, send `WHOAMI` to `127.0.0.1:47810`. The daemon replies to the address and port the request came from, so read the reply on the same socket.
3. **Send each image as 15 datagrams.** Datagram k (k = 0 to 14) is the header with strip = k, followed by rows 16k to 16k+15 of the image. Send them to the `PORT` of that player, all with the same frame number. Their order does not matter.
4. **Pause.** Every 200 ms, send the 16-byte header alone, with strip = 0xFF, to the same port.
5. **Stop.** Close the socket, or just stop sending. After about 500 ms the scope shows the daemon's screen capture (Windows) or NO SIGNAL.

Each datagram must have **exactly** the length in the format table. A longer or shorter one is dropped.

**Platform notes**

- **Windows:** turn off `SIO_UDP_CONNRESET` with `WSAIoctl` on the socket. Otherwise a datagram sent while the daemon is closed makes the next receive fail with an error.
- **macOS:** a datagram over 9,216 bytes fails unless `SO_SNDBUF` is raised (step 1). An RGB888 strip is 11,536 bytes.
- **Linux:** nothing special.

## TCP: step by step

1. **Discover.** Once a second, connect to `127.0.0.1:47810`, write `WHOAMI` (a trailing `\n` is fine), and read until the daemon closes the connection. What you read is the same reply as over UDP.
2. **Connect** to the `PORT` of each player that has a scope. Keep that connection open for the whole game, and turn on `TCP_NODELAY` so the small pause packets are not delayed.
3. **Send each image in one write:** the 16-byte header with strip = 0, then all 240 rows. The total is 172,816 bytes for RGB888 (sizes in the format table). There is no length field: the daemon knows the length from the format byte, so a message must never be shorter or longer.
4. **Pause.** Every 200 ms, write the 16-byte header alone with strip = 0xFF.
5. **Stop.** Close the connection. After about 500 ms the scope shows the screen capture or NO SIGNAL.

**Rules specific to TCP**

- One connection per player at a time. A new connection to the same port replaces the old one.
- A header with a wrong magic, version or format makes the daemon close the connection, because the stream can no longer be followed. Reconnect and start again from a header.
- A header with a wrong `strips` or player also makes the daemon close the connection at once, without reading the image. Check the values, reconnect and start again from a header.
- If the daemon closes or the scope moves to another port (seen in the discovery reply), close and reconnect to the new `PORT`.
- Commands such as `CAPTURE;ON` work over the TCP discovery port too: one command per line or per write.

## What to show, and common mistakes

**What to render**

- **The view through the scope.** Use a second camera along the aim ray with a narrow field of view: 5 to 15 degrees gives about 4x to 10x zoom against a 60-degree game camera. A 2D game can crop a square around the aim point and scale it up.
- **Upright.** Render as if the gun were held level. The scope rotates the image with the gun's roll by itself.
- **Your own reticle.** The scope draws nothing over the image. Draw the crosshair at the centre, pixel (119.5, 119.5).
- **Round.** Only the circle inscribed in the square is visible. The corners are never shown and cost no bandwidth to the scope, but always send the full 240 x 240 square: a shorter message is dropped.
- **Frame rate.** Send on a timer that does not depend on the game's frame rate: at most 60 images per second (no more than one every 16.7 ms), each time the newest rendered image. A game below 60 fps simply sends every frame. The daemon always takes the newest image and adapts the rate to the scope and the radio link.
- **Only players with a scope.** Render and send nothing for the others.

**What the scope shows**

| The game | Sends | The scope shows |
| --- | --- | --- |
| Is playing | One image per frame | The game's images |
| Is in a pause menu | A pause packet every 200 ms | The last image, frozen |
| Resumes | Images again | The game's images |
| Closes, crashes or stops sending | Nothing | After about 0.5 s, the daemon's screen capture (Windows) or NO SIGNAL |

**Common mistakes**

| Symptom | Likely cause |
| --- | --- |
| Nothing arrives | Sending to 47811 instead of the `PORT` from the reply; sending to the LAN address instead of `127.0.0.1`; the player byte does not match the port |
| Every packet invalid | Wrong datagram length (padded rows, wrong format code); `strips` not 15; version not 1 |
| No image for a moment after a quick restart | Same session with a smaller frame number: pick a new random session at every start |
| Red and blue swapped | Format code does not match the pixel order in memory, for example RGBA sent as BGRX8888 |
| Image upside down | GPU read-back with the first row at the bottom: flip the rows |
| NO SIGNAL during the pause menu | No pause packet, or sent less often than every 500 ms |
| Discovery fails on Windows after the daemon restarts | `SIO_UDP_CONNRESET` was not turned off |

## Minimal examples

These two Python programs use only the standard library, and the same steps work in any language that has sockets. Both were tested against `fake_daemon.py`: no incomplete frames, no invalid packets.

**UDP**

```python
import socket, struct, random, time

DAEMON, DISCOVERY_PORT = "127.0.0.1", 47810
W = H = 240
STRIPS, ROWS = 15, 16
FMT_RGB888 = 0

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 * 1024 * 1024)
sock.settimeout(0.2)   # a real game: non-blocking, read the reply in the next frame

def discover():
    """Returns {player: video_port} for every player that has a scope."""
    sock.sendto(b"WHOAMI", (DAEMON, DISCOVERY_PORT))
    try:
        data, _ = sock.recvfrom(4096)
    except socket.timeout:
        return {}
    scopes = {}
    for line in data.decode().split("\n"):
        if line.startswith("OF_SCOPE:P"):          # skip UNPAIRED / NONE
            fields = dict(f.split("=", 1) for f in line.split(";")[1:] if "=" in f)
            scopes[int(line[10])] = int(fields["PORT"])
    return scopes

def header(fmt, frame, strip, player, session):
    return struct.pack("<2sBBIBBBIB", b"OF", 1, fmt, frame, strip, STRIPS, player, session, 0)

def send_frame(player, port, frame, session, rgb):   # rgb: 240*240*3 bytes, top row first
    row = W * 3
    for s in range(STRIPS):
        pixels = rgb[s * ROWS * row:(s + 1) * ROWS * row]
        sock.sendto(header(FMT_RGB888, frame, s, player, session) + pixels, (DAEMON, port))

def send_pause(player, port, session):                # every 200 ms while paused
    sock.sendto(header(FMT_RGB888, 0, 0xFF, player, session), (DAEMON, port))

session = random.randint(1, 0xFFFFFFFF)
frames, scopes, last_ask = {}, {}, 0.0
while True:                                           # the game loop
    if time.time() - last_ask >= 1.0:
        scopes, last_ask = discover(), time.time()
    for player, port in scopes.items():
        frames[player] = frames.get(player, 0) + 1
        image = bytes([255, 0, 0]) * (W * H)          # your 240x240 scope view here
        send_frame(player, port, frames[player], session, image)
    time.sleep(1 / 60)
```

**TCP**

```python
import socket, struct, random, time

DAEMON, DISCOVERY_PORT = "127.0.0.1", 47810
W = H = 240
FMT_RGB888 = 0

def discover():
    """Returns {player: video_port}. The daemon writes the reply and closes."""
    try:
        with socket.create_connection((DAEMON, DISCOVERY_PORT), timeout=0.5) as c:
            c.sendall(b"WHOAMI\n")
            data = b""
            while chunk := c.recv(4096):
                data += chunk
    except OSError:
        return {}
    scopes = {}
    for line in data.decode().split("\n"):
        if line.startswith("OF_SCOPE:P"):
            fields = dict(f.split("=", 1) for f in line.split(";")[1:] if "=" in f)
            scopes[int(line[10])] = int(fields["PORT"])
    return scopes

def header(fmt, frame, strip, player, session):
    return struct.pack("<2sBBIBBBIB", b"OF", 1, fmt, frame, strip, 15, player, session, 0)

session = random.randint(1, 0xFFFFFFFF)
conns, frames = {}, {}
for player, port in discover().items():               # repeat once a second in a real game
    c = socket.create_connection((DAEMON, port))
    c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    conns[player] = c

while True:                                           # the game loop
    for player, c in conns.items():
        frames[player] = frames.get(player, 0) + 1
        image = bytes([0, 255, 0]) * (W * H)          # 172,800 bytes
        c.sendall(header(FMT_RGB888, frames[player], 0, player, session) + image)
        # paused instead: c.sendall(header(FMT_RGB888, 0, 0xFF, player, session)) every 200 ms
    time.sleep(1 / 60)
```

For production code, start from the library for your language in [examples](../examples/README.md). Each one handles non-blocking discovery, reconnects, stride and vertical flip, and the Windows and macOS socket options.

---

<a id="versione-italiana"></a>

<p align="center">
  <a href="#english-version"><img src="img/gb.png" width="20" alt="English"> English Version</a> &nbsp;•&nbsp; <a href="#versione-italiana"><img src="img/it.png" width="20" alt="Italiano"> Versione Italiana</a>
</p>

# OpenFIRE Scope Daemon: guida all'integrazione nei giochi

Come un gioco invia il video ai mirini OpenFIRE, via UDP o TCP.

## Panoramica

Per mostrare un'immagine sul mirino OpenFIRE di un giocatore, il gioco invia pixel grezzi 240 x 240 all'**OpenFIRE Scope Daemon** sullo stesso PC, via UDP o TCP. Non si parla mai con l'hardware. Il demone si occupa di compressione, banda, collegamento radio, pacchetti persi e rotazione dell'immagine con il roll della pistola.

```
il gioco --127.0.0.1--> OpenFIRE Scope Daemon --USB--> dongle --radio--> mirino sulla lightgun
```

Il gioco deve fare solo tre cose:

1. **Chiedere** quali giocatori hanno un mirino (discovery, una volta al secondo).
2. **Inviare** un'immagine 240 x 240, fino a 60 volte al secondo, a ciascuno di quei giocatori.
3. **Dire "in pausa"** mentre il gioco è in un menu, così il mirino tiene l'ultima immagine.

È tutto locale (solo `127.0.0.1`), little-endian, senza handshake e senza conferme. Non c'è nessuna libreria da collegare: basta un socket normale.

## Per iniziare

Usa una libreria pronta se esiste per il tuo linguaggio. La cartella [examples](../examples/README.md) ne ha una per C, C++, C#, Unity, Godot, Unreal, Python, JavaScript e Lua, più un plugin per MAME. Usano tutte gli stessi nomi di funzione: `open`, `update`, `has_scope`, `send_frame`, `set_paused`, `close`. Scrivi codice tuo solo se nessuna va bene.

**UDP o TCP?** Usa l'UDP, a meno che il tuo ambiente non possa aprire socket UDP. L'immagine e le regole sono le stesse; cambia solo il trasporto.

| | UDP (consigliato) | TCP (per programmi senza UDP) |
| --- | --- | --- |
| Chi lo usa | Giochi, motori, emulatori | Ambienti di scripting con solo TCP (es. plugin Lua di MAME) |
| Discovery | Un datagramma `WHOAMI` alla porta 47810, un datagramma di risposta | Connessione alla porta 47810, si scrive `WHOAMI`, si legge finché il demone chiude |
| Un'immagine | 15 datagrammi da 16 righe | Una scrittura: intestazione di 16 byte + tutte le 240 righe |
| Connessioni | Nessuna | Una connessione aperta per giocatore |
| Dati persi | Una fascia persa fa scartare solo quel frame | Non possibile; un'intestazione sbagliata chiude la connessione |

**Prova senza hardware.** Esegui `python examples/Tools/fake_daemon.py` (prima chiudi il demone vero, usano entrambi la porta 47810). Risponde alla discovery come se quattro mirini fossero abbinati e controlla ogni pacchetto con le regole del demone. Ogni secondo stampa gli fps ricevuti, i frame incompleti e i pacchetti non validi con il motivo. `--save frames` salva in PNG quello che ogni mirino mostrerebbe. Vedi [examples/Tools](../examples/Tools/README.md).

## Porte e discovery

C'è una porta di discovery e una porta video per giocatore. UDP e TCP usano gli stessi numeri di porta. Ogni porta ascolta solo su `127.0.0.1`.

| Porta | Uso | Note |
| --- | --- | --- |
| 47810 | Discovery e comandi | L'utente può cambiarla nelle impostazioni del demone |
| Da 47811 a 47814 | Video dei giocatori da 1 a 4 (predefinite) | Se una è occupata, il demone ne prende un'altra (da 47815 a 47830). **Usa sempre la `PORT` della risposta della discovery.** |

**Richiesta.** Invia i 6 byte ASCII `WHOAMI`, senza terminatore. In TCP è ammesso un `\n` finale.

**Risposta.** Una riga per dongle, separate da `\n`, senza a capo finale:

```
OF_SCOPE:P1;PORT=47811;FW=7.2.0;CH=36;SRC=UDP;FPS=42;Q=61;C=520;DROP=0;QFULL=0;CAP=0
OF_SCOPE:P3;PORT=47813;FW=7.2.0;CH=40;SRC=NONE;FPS=0;Q=0;C=450;DROP=0;QFULL=0;CAP=0
OF_SCOPE:UNPAIRED;FW=7.2.0;CH=44
```

| La riga inizia con | Significato | Cosa fa il gioco |
| --- | --- | --- |
| `OF_SCOPE:Pn` | Il giocatore n (da 1 a 4) ha un mirino | Invia il video di quel giocatore a `PORT=` |
| `OF_SCOPE:UNPAIRED` | Un dongle senza mirino abbinato | Niente |
| `OF_SCOPE:NONE` | Nessun dongle collegato | Niente |

Per leggere una riga, dividila su `;`. Il primo pezzo è il tipo (sopra); ogni altro pezzo è `CHIAVE=VALORE`. **Leggi solo `PORT` e ignora tutte le altre chiavi**, comprese quelle aggiunte nelle versioni future. Le altre chiavi sono diagnostica: `SRC` è cosa mostra ora il mirino (`NONE`, `UDP`, `TCP`, `PAUSE`, `DXGI`, `CLIP`), `FPS` i frame al secondo verso il mirino, `Q` la qualità di compressione, `C` la banda stimata in KB/s.

**Quando chiedere.** Una volta al secondo, ogni secondo, per tutta la partita. I mirini si possono abbinare, spegnere o spostare su un altro giocatore in qualsiasi momento. Se non arriva risposta per 3 secondi, considera spariti tutti i mirini e continua a chiedere. Non bloccare mai il ciclo del gioco aspettando la risposta.

**Comandi facoltativi**, alla stessa porta, solo da questo PC, senza risposta:

| Comando | Effetto |
| --- | --- |
| `CAPTURE;ON` / `CAPTURE;OFF` | Accende o spegne la cattura dello schermo del demone (Windows), per i giocatori a cui il gioco non invia video. Ignorato se l'utente non ha permesso la cattura. |
| `SUSPEND;T=n` / `RESUME` | Rilascia le porte seriali dei dongle per n secondi (da 1 a 600; `SUSPEND` da solo vale 120 s), per esempio mentre si aggiorna un firmware. Ai giochi non serve. |

## L'immagine e l'intestazione di 16 byte

Ogni messaggio video, UDP o TCP, inizia con la stessa intestazione di 16 byte, seguita dai pixel grezzi. Tutti i numeri sono little-endian.

| Offset | Dimensione | Campo | Valore |
| --- | --- | --- | --- |
| 0 | 2 | magic | ASCII `O`, `F` (0x4F, 0x46) |
| 2 | 1 | version | 1 |
| 3 | 1 | format | 0 = RGB888, 1 = RGB565, 2 = BGRX8888 (tabella sotto) |
| 4 | 4 | frame | numero del frame u32, +1 a ogni nuova immagine, per giocatore; il giro a zero va bene |
| 8 | 1 | strip | UDP: da 0 a 14. TCP: 0. Pacchetto di pausa: 0xFF |
| 9 | 1 | strips | Sempre 15 |
| 10 | 1 | player | Da 1 a 4; deve corrispondere al giocatore della porta |
| 11 | 4 | session | u32, casuale e diverso da zero, scelto una volta per ogni avvio del gioco |
| 15 | 1 | reserved | 0 |

In C dichiarala come struct sotto `#pragma pack(1)`; in Python è `struct.pack("<2sBBIBBBIB", b"OF", 1, fmt, frame, strip, 15, player, session, 0)`.

**L'immagine.** È sempre di 240 x 240 pixel: righe dall'alto in basso, pixel da sinistra a destra, senza riempimento tra le righe. Se la lettura dalla GPU è capovolta (OpenGL `glReadPixels`, Unity) o ha righe con riempimento, sistemala prima di inviare.

| Formato | Codice | Byte per pixel | Ordine dei byte di un pixel | Datagramma UDP (una fascia) | Messaggio TCP (un'immagine) |
| --- | --- | --- | --- | --- | --- |
| RGB888 | 0 | 3 | R, G, B | 11.536 byte | 172.816 byte |
| RGB565 | 1 | 2 | u16 little-endian: R bit 15-11, G 10-5, B 4-0 | 7.696 byte | 115.216 byte |
| BGRX8888 | 2 | 4 | B, G, R, ignorato | 15.376 byte | 230.416 byte |

Le dimensioni comprendono l'intestazione di 16 byte. RGB888 o BGRX8888 danno la qualità migliore. Tra questi tre formati, invia quello che hai già in memoria. RGBA8888 (`RGBA32` di Unity, `GL_RGBA` di OpenGL, `FORMAT_RGBA8` di Godot) **non** è un formato del protocollo: togli l'alpha e invia RGB888. Le librerie C, C++, C# (e Unity), Python, JavaScript e Lua in [examples](../examples/README.md) accettano RGBA8888 e lo fanno da sole. I client di Godot e Unreal accettano solo i tre formati del protocollo; i loro componenti forniscono già uno di questi (Godot converte con `Image.convert(Image.FORMAT_RGB8)`, Unreal invia `FColor` come BGRX8888). Non marcare mai RGBA come BGRX8888: la lunghezza è la stessa, quindi il demone lo accetta, ma rosso e blu escono scambiati.

**Regole su frame e sessione** (uguali per UDP e TCP):

- Tieni un contatore di frame separato per ogni giocatore, e aggiungi 1 a ogni nuova immagine.
- Il demone mostra un'immagine solo quando è arrivata tutta. Una fascia di un frame più vecchio si ignora; una fascia di un frame più nuovo fa scartare quello incompleto.
- Scegli una nuova sessione casuale a ogni avvio del gioco. Una sessione nuova, o 500 ms senza video, azzerano il controllo del contatore, quindi si accetta di nuovo qualsiasi numero di frame.
- Un pacchetto con magic, versione, formato, numero di fasce, giocatore o lunghezza sbagliati si scarta. In TCP magic, versione, formato, numero di fasce o giocatore sbagliati chiudono anche la connessione (vedi TCP sotto).

**Pacchetto di pausa.** È la sola intestazione di 16 byte, con strip = 0xFF, e lo stesso formato, giocatore e sessione del video. Il numero di frame non si controlla. Invialo ogni 200 ms mentre il gioco è in pausa. Il mirino allora tiene l'ultima immagine invece di mostrare NO SIGNAL. L'immagine successiva chiude la pausa.

## UDP: passo per passo

1. **Apri** un solo socket UDP per tutto; non serve legarlo a una porta. Porta il buffer di invio ad almeno 64 KB (`SO_SNDBUF`; le librerie usano 4 MB). Rendi la ricezione non bloccante, o dalle un timeout breve.
2. **Discovery.** Una volta al secondo, invia `WHOAMI` a `127.0.0.1:47810`. Il demone risponde all'indirizzo e alla porta da cui è arrivata la richiesta, quindi leggi la risposta sullo stesso socket.
3. **Invia ogni immagine come 15 datagrammi.** Il datagramma k (k da 0 a 14) è l'intestazione con strip = k, seguita dalle righe da 16k a 16k+15 dell'immagine. Inviali alla `PORT` di quel giocatore, tutti con lo stesso numero di frame. L'ordine non conta.
4. **Pausa.** Ogni 200 ms, invia la sola intestazione di 16 byte, con strip = 0xFF, alla stessa porta.
5. **Fine.** Chiudi il socket, o smetti semplicemente di inviare. Dopo circa 500 ms il mirino mostra la cattura dello schermo del demone (Windows) o NO SIGNAL.

Ogni datagramma deve avere **esattamente** la lunghezza della tabella dei formati. Uno più lungo o più corto si scarta.

**Note per sistema**

- **Windows:** disattiva `SIO_UDP_CONNRESET` con `WSAIoctl` sul socket. Altrimenti un datagramma inviato mentre il demone è chiuso fa fallire con un errore la ricezione successiva.
- **macOS:** un datagramma oltre 9.216 byte fallisce se non si alza `SO_SNDBUF` (passo 1). Una fascia RGB888 è di 11.536 byte.
- **Linux:** niente di particolare.

## TCP: passo per passo

1. **Discovery.** Una volta al secondo, connettiti a `127.0.0.1:47810`, scrivi `WHOAMI` (un `\n` finale va bene), e leggi finché il demone chiude la connessione. Quello che leggi è la stessa risposta dell'UDP.
2. **Connettiti** alla `PORT` di ogni giocatore che ha un mirino. Tieni la connessione aperta per tutta la partita, e attiva `TCP_NODELAY` così i piccoli pacchetti di pausa non vengono ritardati.
3. **Invia ogni immagine in una sola scrittura:** l'intestazione di 16 byte con strip = 0, poi tutte le 240 righe. Il totale è 172.816 byte in RGB888 (dimensioni nella tabella dei formati). Non c'è un campo lunghezza: il demone ricava la lunghezza dal byte del formato, quindi un messaggio non deve mai essere più corto o più lungo.
4. **Pausa.** Ogni 200 ms, scrivi la sola intestazione di 16 byte con strip = 0xFF.
5. **Fine.** Chiudi la connessione. Dopo circa 500 ms il mirino mostra la cattura dello schermo o NO SIGNAL.

**Regole proprie del TCP**

- Una connessione per giocatore alla volta. Una nuova connessione alla stessa porta sostituisce la vecchia.
- Un'intestazione con magic, versione o formato sbagliati fa chiudere la connessione al demone, perché il flusso non si può più seguire. Riconnettiti e riparti da un'intestazione.
- Anche un'intestazione con `strips` o giocatore sbagliati fa chiudere subito la connessione al demone, senza leggere l'immagine. Controlla i valori, riconnettiti e riparti da un'intestazione.
- Se il demone chiude o il mirino passa a un'altra porta (lo si vede nella risposta della discovery), chiudi e riconnettiti alla nuova `PORT`.
- Anche i comandi come `CAPTURE;ON` funzionano sulla porta di discovery TCP: un comando per riga o per scrittura.

## Cosa mostrare, ed errori comuni

**Cosa disegnare**

- **La vista nel mirino.** Usa una seconda telecamera lungo la linea di mira con un campo visivo stretto: da 5 a 15 gradi danno circa da 4x a 10x di zoom rispetto a una telecamera di gioco da 60 gradi. Un gioco 2D può ritagliare un quadrato intorno al punto di mira e ingrandirlo.
- **Dritta.** Disegna come se la pistola fosse tenuta in piano. Il mirino ruota da solo l'immagine con il roll della pistola.
- **Il tuo reticolo.** Il mirino non disegna niente sopra l'immagine. Disegna il reticolo al centro, pixel (119,5, 119,5).
- **Rotonda.** Si vede solo il cerchio inscritto nel quadrato. Gli angoli non si mostrano mai e non costano banda verso il mirino, ma invia sempre l'intero quadrato 240 x 240: un messaggio più corto si scarta.
- **Frame rate.** Invia con un timer indipendente dal frame rate del gioco: al massimo 60 immagini al secondo (non più di una ogni 16,7 ms), ogni volta l'ultima immagine disegnata. Un gioco sotto i 60 fps invia semplicemente ogni frame. Il demone prende sempre l'immagine più recente e adatta la frequenza al mirino e al collegamento radio.
- **Solo i giocatori con un mirino.** Per gli altri non disegnare e non inviare niente.

**Cosa mostra il mirino**

| Il gioco | Invia | Il mirino mostra |
| --- | --- | --- |
| Sta giocando | Un'immagine per frame | Le immagini del gioco |
| È in un menu di pausa | Un pacchetto di pausa ogni 200 ms | L'ultima immagine, ferma |
| Riprende | Di nuovo immagini | Le immagini del gioco |
| Si chiude, va in crash o smette di inviare | Niente | Dopo circa 0,5 s, la cattura dello schermo del demone (Windows) o NO SIGNAL |

**Errori comuni**

| Sintomo | Causa probabile |
| --- | --- |
| Non arriva niente | Invio a 47811 invece che alla `PORT` della risposta; invio all'indirizzo di rete invece che a `127.0.0.1`; il byte del giocatore non corrisponde alla porta |
| Tutti i pacchetti non validi | Lunghezza del datagramma sbagliata (righe con riempimento, codice di formato sbagliato); `strips` diverso da 15; versione diversa da 1 |
| Nessuna immagine per un attimo dopo un riavvio veloce | Stessa sessione con un numero di frame più basso: scegli una nuova sessione casuale a ogni avvio |
| Rosso e blu scambiati | Il codice di formato non corrisponde all'ordine dei pixel in memoria, per esempio RGBA inviato come BGRX8888 |
| Immagine capovolta | Lettura dalla GPU con la prima riga in basso: capovolgi le righe |
| NO SIGNAL durante il menu di pausa | Nessun pacchetto di pausa, o inviato meno spesso di ogni 500 ms |
| Su Windows la discovery fallisce dopo un riavvio del demone | `SIO_UDP_CONNRESET` non è stato disattivato |

## Esempi minimi

Gli esempi minimi in Python (UDP e TCP) sono nella [versione inglese](#minimal-examples): il codice è lo stesso, e gli stessi passi valgono in qualsiasi linguaggio con i socket. Sono stati provati con `fake_daemon.py`: nessun frame incompleto, nessun pacchetto non valido.

Per il codice di produzione parti dalla libreria del tuo linguaggio in [examples](../examples/README.md). Ognuna gestisce la discovery non bloccante, le riconnessioni, lo stride e il capovolgimento verticale, e le opzioni dei socket di Windows e macOS.
