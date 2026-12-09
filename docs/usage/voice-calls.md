# Voice calls and audio settings

## Join a call

Select a voice channel and press **Enter**, or click it, to join its call.
Your current text conversation and draft stay open. You can keep talking while
reading other channels or switching servers. Only one call is active at a time;
joining another first leaves the previous call. **Sair da chamada** (Leave call)
below the channel list disconnects or cancels a connection in progress.
Connection or session loss ends the call; join again after reconnecting. The
call also ends, with a notice in the footer, when you lose the permission to
join voice calls in that channel (**Chamada encerrada: permissão de voz
removida.**, Call ended: voice permission removed) or when the channel is
deleted (**Chamada encerrada: o canal de voz foi excluído.**, Call ended: the
voice channel was deleted).

## Members in a call

Connected members appear below their voice channel. Names are white while idle
and green while that person speaks. Your own entry in the member list also turns
green from your local microphone level while you are transmitting, because
servers may leave the publisher out of their speaker ranking. A **🎤** marker at
the right of the name means the member's microphone is open; **🎤×** in red means
the server reports that member muted. Light, Ultralight and text terminals use
**●** and **●×** instead. No marker is shown until the server reports that
member's microphone state, so a freshly listed member may stay without one
until their first state update. A red **💻** to the left of the microphone
marker means that member is sharing their screen in the call; Light, Ultralight
and text terminals show **▶** instead. On narrow channel lists the screen marker
is left out so the name and the microphone marker still fit. Recent servers
include membership in their initial presence snapshot. Older servers may only
provide the member list after you join. A server's speaker ranking can limit how
many simultaneous speakers are highlighted.

## Call audio and microphone

The **🔊** and **🎤** buttons beside the gear toggle playback and microphone
independently. Disabled controls show a cross or a muted speaker. Light,
Ultralight and text terminals use **♪** for playback and **●** for microphone.
You can reach the buttons with Tab and activate them with Enter or Space.
While one of them is focused, ← and → move between playback, microphone and
the gear, in the order they appear on screen.
The microphone starts enabled; push-to-talk starts disabled.

## Call view

A voice channel's history area can show its call instead of its messages, as a
grid with a tile for each member in the call. Open it in any of these ways:

- Select the voice channel of the call you are in, with Enter, → or a click.
  Joining a call keeps your text conversation open; selecting that channel again
  shows its call.
- Press **F6** with a voice channel open, or click **[Chamada]** (Call) at the
  right of its header. **F6** in another conversation shows the call you are in
  on that server.

The title then ends in **· Chamada** (Call). Members sharing their screen come
first; the other tiles show the member's picture, or the first letter of the
name when pictures are not available. Under each picture are the name, with
**(você)** (you) on your own tile, and the microphone marker. The selected tile
has a thick border and its name row filled, both in the selection colours;
speaking members get a green border. When the call has more members than fit,
the grid scrolls by rows and its bottom right corner shows the position, such
as **1/3**.

| Control | Action |
| --- | --- |
| ↑ ↓ ← → / Home / End | Select a member's tile; ← from the first column goes to the channel list, ↑ from the first row to the header and ↓ from the last row to the buttons |
| PageUp / PageDown or mouse wheel | Scroll the grid |
| Enter, Space or a click on a sharing member's tile | Watch that screen live; see [Shared screens](#shared-screens) |
| Enter or Space on another tile, or right-click on any tile | Open the member's profile |
| **[● Microfone]** / **[🎤 Microfone]** or `m` | Turn your microphone on or off |
| **[♪ Áudio]** / **[🔊 Áudio]** or `a` | Turn the call audio on or off |
| **[💻 Compartilhar]** (Share) / **[💻 Parar]** (Stop) or `s` | Share your screen in the call, or stop sharing; see [Sharing your screen](#sharing-your-screen) |
| **[⟳ Miniaturas]** (Thumbnails) or `r` | Capture the shared screens again; see [Shared screens](#shared-screens) |
| **[Sair da chamada]** (Leave call), **[Entrar na chamada]** (Join call) or `x` | Leave the call, or join it when you are not in it |
| **[Chat]** in the bar or in the header, or **F6** | Go back to the channel's messages |

The buttons sit on the last row of the history area; Tab or ↓ from the last row
reaches them, and ← and → move between them. `m`, `a`, `s`, `r`, `o` and `x`
act while the grid or its buttons have focus; you can change them, and **F6**,
in **Ctrl+S → Atalhos** (Shortcuts). On narrow screens the header keeps the
channel's name and leaves out **[Chamada]**/**[Chat]**, and buttons lose their
words one step at a time, keeping their marks: the thumbnails button first,
then microphone and audio. Use **F6** or the **[Chat]** button. The light and text variants
of the buttons follow the channel list's markers. Messages that arrive while
the call is shown are not marked as read until you go back to the chat and see
them.

### Shared screens

While the grid is on screen in a call you are in, the tile of each member
sharing their screen shows a still picture of that screen. Papo TUI captures
one screen at a time and takes a new picture of each every two minutes; a
screen it could not capture is tried again after about 30 seconds.
**[⟳ Miniaturas]** (Thumbnails) or `r` captures them all again. The pictures
are kept in memory only, never saved to disk, and a member's picture goes away
when they stop sharing. Menus and dialogs opened over the grid cover the
pictures under them, and the rest stay visible.

To watch a screen live, press Enter or Space on its tile, or click it. The
screen then fills the history area, with the member's name on the first row
and, when several members share, the screen's position, such as **1/2**.
**Conectando…** (Connecting) shows until the first picture arrives, and
**Sem sinal. Tentando de novo…** (No signal, trying again) when it does not
come; Papo TUI keeps trying while the screen is open.

| Control | Action |
| --- | --- |
| ← / → or **[◀]** / **[▶]** | Watch the previous or next shared screen |
| **[🎧 Áudio da tela]** (Screen audio) or `o` | Silence or play the screen's sound, when it has sound |
| Esc, Enter, Space, right-click on the screen or **[▦ Grade]** (Grid) | Go back to the grid |
| ↓ or Tab | Reach the buttons: **[▦ Grade]**, **[◀]** and **[▶]**, **[🎧 Áudio da tela]**, the microphone and audio buttons and **[Sair da chamada]** |

Kitty terminals draw the screen with as many pixels as its area has, up to
1920×1080, so small text stays readable, and enlarge it themselves in a
window larger than that; they show up to about 20 pictures a second. Sixel and
iTerm2 terminals show a smaller picture, up to 640×360, enlarged to the area,
about 4 times a second, and Chafa about 8, because each picture is sent to the
terminal again. While a menu, popup or dialog is open over it, the screen stops
on its last picture, drawn around that panel, and continues when it closes.
Going back to the grid, switching to the chat or leaving the call stops
watching, and the last picture becomes the screen's thumbnail. When the member
stops sharing, **A transmissão terminou.** (The screen share ended) appears and
the grid returns.

A sharing member's tile shows the screen marker with **Transmitindo a tela**
(Sharing the screen), or **Tela** (Screen) when the tile is small, instead of a
picture when:

- you are not in that call, or it is still connecting;
- the application mode is Ultralight, which shows no pictures, has no
  **[⟳ Miniaturas]** button and opens the member's profile instead of the live
  screen;
- the build lacks the decoder for the format the server sends screens in (VP8,
  VP9 or H.264); the release packages have all three.

When a member shares their screen with sound, the sound plays while you watch
that screen live, mixed into the call audio, on servers that send it; the grid
and its thumbnails are silent. **[🎧 Áudio da tela]** (Screen audio), or `o`,
silences it and plays it again; the button shows only for screens with sound,
and light and text terminals show it as **♫**. The choice lasts until you quit
Papo TUI. Turning the call audio off silences the screen's sound too.

Papo TUI does not show cameras.

### Sharing your screen

In a call you are in, **[💻 Compartilhar]** (Share) among the call's buttons, or
`s`, opens **Compartilhar tela** (Share screen). Light and text terminals show
the button's mark as **▣**.

| In the dialog | Action |
| --- | --- |
| ↑ / ↓, Home / End, the wheel or a click | On X11, Windows and macOS, choose what to share under **O que compartilhar:** (What to share): **Todas as telas** (All screens) or one monitor, with its size; **(principal)** marks the primary monitor, chosen at first. A single monitor shows as **Tela inteira** (Entire screen). Windows and macOS list each monitor, without **Todas as telas**; on macOS the primary one is the display with the menu bar |
| Tab / Shift+Tab, or ↓ past the list | Move between the list, **Qualidade:** (Quality), **Quadros por segundo:** (Frames per second), **Mostrar o cursor** (Show the pointer), **Compartilhar o áudio do computador** (Share the computer's audio), when it is offered, and the buttons |
| ← / → or a click | Choose **720p** or **1080p**, and **5**, **15** or **30** frames per second |
| Space or a click on **Mostrar o cursor** | Include the mouse pointer in what you share, or leave it out |
| Space or a click on **Compartilhar o áudio do computador** | Send the sound of your computer with the screen, or leave it out; shown only where [it is offered](#sharing-the-computers-sound) |
| Enter or **[Compartilhar]** | Start sharing |
| Esc, **[Cancelar]** or a click outside | Close without sharing |

In a Wayland session the dialog has no list: it says **O sistema pergunta qual
tela ou janela compartilhar depois de [Compartilhar].** (The system asks which
screen or window to share after [Share]). Your desktop then shows its own
question, where you pick a screen or a window; the button reads
**[💻 Aguardando…]** (Waiting) meanwhile, and `s` cancels. The desktop asks
every time and usually shows its own sign that the screen is being shared;
it stops capturing as soon as the share ends.

The picture is scaled down to fit the chosen quality and never enlarged. More
quality and more frames use more of your connection and processor; 1080p at 15
frames per second is the default. Your choices are saved on this device for
the next share, including the sound.

While the server takes your screen the button reads **[💻 Iniciando…]**
(Starting). Once others can watch it, **Você está compartilhando a tela.** (You
are sharing your screen) appears, the button becomes **[💻 Parar]** (Stop), your
tile moves to the front with a picture of what you share, renewed about once a
second, and the footer shows **compartilhando a tela** for as long as the share
lasts, also outside the call view. **[💻 Parar]** or `s` stops it; leaving the
call stops it too.

A share also ends by itself, with a notice saying why, when the capture stops
working, when the server refuses or ends it, or when the server does not
confirm it within 15 seconds.

Sharing needs a Linux desktop, Windows or macOS. On Windows and macOS a monitor
is always shared whole. On macOS, the first share asks to allow **Screen
Recording** for your terminal application (Terminal, iTerm2, Ghostty, kitty or
WezTerm): allow it in System Settings → Privacy & Security → Screen & System
Audio Recording, then quit and reopen the terminal. Without it, others see only
the desktop background instead of your windows. On X11 it needs the libX11 and libXrandr
libraries. On Wayland it needs a desktop portal that offers screen sharing
(xdg-desktop-portal with the GNOME, KDE or wlroots backend) and GStreamer's
PipeWire plugin installed on the system: `gst-plugin-pipewire` on Arch,
`gstreamer1.0-pipewire` on Debian and Ubuntu, `pipewire-gstreamer` on Fedora.
Sharing is not available on Termux; `s` then says which of these applies.

#### Sharing the computer's sound

Where Papo TUI can capture it, the dialog has **Compartilhar o áudio do
computador** (Share the computer's audio), below **Mostrar o cursor**, and it
starts checked: the screen is shared with the sound that the other programs on
your computer play, such as a video or a game. The sound of Papo TUI itself, the
call and its notification sounds, is never sent, so nobody hears themselves
back. Uncheck the box to share only the picture. The choice is saved on this
device with the others, and the next share starts from it.

The option is offered on Linux systems whose sound server is PipeWire and on
macOS 13 or later. On macOS it uses the same **Screen Recording** permission as
the picture, and it sends everything your Mac plays except the call and the
notification sounds of Papo TUI; a video or audio attachment that you play in
Papo TUI's player while sharing is sent too. On any other system, such as
Windows or a Linux desktop with another sound server, the box is absent from
the dialog and only the picture is shared.

## Audio settings

Open **Ctrl+S → Áudio** (Audio) to choose input/output devices, change microphone
and call volumes, or configure push-to-talk. Use Tab to focus the options,
↑/↓ to choose one and ←/→ or Enter to adjust it. Device selections follow the
audio devices reported by your system. **Padrão do sistema** uses its default
device. **Atualizar dispositivos** refreshes the list. An unavailable explicitly
selected device stops audio rather than silently selecting another microphone.

**Iniciar teste do microfone** starts a local microphone test. The bar moves
from green through yellow to red as input grows louder, with a peak reading in
dB. The test also plays your microphone back locally, so headphones are useful.
Your microphone is not sent to the call during the test. Stop the test with
**Parar teste do microfone**; leaving the Audio tab or closing settings also
stops it. **Salvar** saves settings; **Cancelar** or Esc restores previous values.

## Push-to-talk

When **Pressionar para falar** (Push-to-talk) is enabled, use the configured
key while talking; the default binding is **Ctrl+Y**. To change it, select
**Tecla para falar** and press Enter, then press the desired combination.
Combinations with Ctrl or Alt are accepted, as are function keys, arrows,
Home/End/Page/Insert/Delete keys on their own, Shift+Tab, and the mouse wheel
buttons **4** and **5**. Letters, numbers, space and symbols need Ctrl or Alt
so ordinary typing is never captured; Shift is folded into the resulting
character. A lone Ctrl, Alt or Shift is ignored while the capture waits for the
rest of the combination. Press Esc to cancel the capture. While a call is
active and push-to-talk is enabled, the configured key is reserved for
push-to-talk; the default Ctrl+Y then does not retry a failed send. When the
captured key also belongs to another conversation command, a warning below the
list names it; the keys of quitting, help and Settings are refused. The same
key can also be changed in **Ctrl+S → Atalhos** (see
[Customize shortcuts](shortcuts.md)).

In terminals that report key presses and releases, hold the key to talk and
release it to stop. Terminals that do not report releases still send the legacy
control byte for Ctrl+letter combinations: there, each press of Ctrl+Y turns
transmission on or off, and the key repeat while it is held is ignored. In those
terminals Ctrl+number combinations cannot be told apart from typing the digit,
so choose a Ctrl+letter combination, use the **Segure para falar** button, or
bind mouse button 4/5. A wheel click toggles transmission on and off because
terminals do not send a wheel release. Releasing the key where the terminal
reports releases, pressing the key again on a terminal without them, pressing
the wheel again, losing terminal focus or opening a dialog stops transmission.
Muting the microphone overrides push-to-talk. This control works only while the
application has focus.

## If a call does not connect

If negotiation fails, check audio permissions, device availability and your
server's STUN/TURN configuration. On macOS, the microphone belongs to your
terminal application: the first call asks to allow it, and System Settings →
Privacy & Security → Microphone lists the terminal with its switch. Others
hear silence while it is off. **Fluxos desta instância** is an advanced
setting: ask the administrator how many audio streams the server allows in a
call (8 by default). It applies when next joining that server, and the server
does not tell the application this number on its own. For a source build, see [BUILD.md](../../BUILD.md) for required
GStreamer components.

## Builds without voice

Builds without the GStreamer WebRTC stack have no voice calls: the call buttons
are absent, the **Áudio** panel reports that the build has no WebRTC support,
and opening a voice channel reports that voice is unavailable.
