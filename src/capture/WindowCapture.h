/*  OpenFIRE Scope Daemon: video from the PC to the OpenFIRE scopes.
    Copyright (C) 2026  Alessandro Satanassi, Team OpenFIRE

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#ifndef OFD_WINDOWCAPTURE_H
#define OFD_WINDOWCAPTURE_H

#include <QString>
#include <cstdint>
#include <memory>

// EN: Capture of one window (Windows only), used by the ScreenCapture thread when the "window" mode is
//     chosen, for games that draw the view of the scope in a window of their own (Silent Scope: "Silent
//     Scope - scope"). Windows Graphics Capture: the window is captured even when other windows cover it
//     (not when it is minimized or hidden). The window is found by its exact title. Of every new image only
//     the client area is used, its centre square, reduced or enlarged to 240x240 RGB. Everything WinRT is
//     loaded at run time: on systems without it (before Windows 10 1903) open() fails and nothing else
//     changes. Not thread safe: open, grab and close only from the capture thread.
// IT: Cattura di una finestra (solo Windows), usata dal thread di ScreenCapture quando si sceglie la modalita'
//     "finestra", per i giochi che disegnano la vista del mirino in una finestra loro (Silent Scope: "Silent
//     Scope - scope"). Windows Graphics Capture: la finestra si cattura anche se altre finestre la coprono (non
//     se e' ridotta a icona o nascosta). La finestra si trova dal titolo esatto. Di ogni immagine nuova si usa
//     solo l'area client, il suo quadrato centrale, ridotto o ingrandito a 240x240 RGB. Tutto WinRT si carica a
//     run time: sui sistemi che non lo hanno (prima di Windows 10 1903) open() fallisce e nient'altro cambia.
//     Non thread safe: open, grab e close solo dal thread della cattura.
class WindowGrabber
{
public:
    enum class Result {
        None,    // EN: no new image / IT: nessuna immagine nuova
        Frame,   // EN: dst holds a new 240x240 image / IT: dst contiene una nuova immagine 240x240
        Lost     // EN: capture lost (window closed, error): close() and open() again / IT: cattura persa (finestra chiusa, errore): close() e di nuovo open()
    };

    WindowGrabber();
    ~WindowGrabber();
    WindowGrabber(const WindowGrabber &) = delete;
    WindowGrabber &operator=(const WindowGrabber &) = delete;

    // EN: false: error says why (window not found, hidden or minimized, capture not started).
    // IT: false: error dice perche' (finestra non trovata, nascosta o ridotta a icona, cattura non avviata).
    bool open(const QString &title, QString *error);
    void close();
    bool isOpen() const;

    // EN: newest image of the window, if any, as RGB888 240x240 (rows of 720 bytes) in dst.
    // IT: immagine piu' recente della finestra, se c'e', come RGB888 240x240 (righe da 720 byte) in dst.
    Result grab(uint8_t *dst, QString *error);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

#endif // OFD_WINDOWCAPTURE_H
