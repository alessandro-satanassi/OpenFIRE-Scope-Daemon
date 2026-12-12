#include "dongle/DongleLink.h"

#include <QElapsedTimer>
#include <QMutexLocker>
#include <QtMath>

#include "OpenFIRE_Scope_Protocol.h"
#include "app/Log.h"
#include "dongle/UsbFrame.h"

namespace {
constexpr int kWhoamiEveryMs = 200;
constexpr int kWhoamiTries = 3;
constexpr int kBootWhoamiEveryMs = 1000;   // EN: during BOOT the dongle does not announce itself / IT: durante BOOT il dongle non si annuncia da solo
constexpr int kTestContent = 1400;     // EN: 'T' + 1399 bytes / IT: 'T' + 1399 byte
constexpr int kTestBatchPackets = 8; // EN: one USB write comparable to a video frame / IT: una scrittura USB simile a un fotogramma video
constexpr int kTestDeadlineMs = 3000;
constexpr qint64 kTestMinSpanMs = 700;   // EN: 2nd -> 4th OF_STAT, nominal 1000 ms / IT: 2° -> 4° OF_STAT, nominale 1000 ms
constexpr int kIdleWaitMs = 250;
constexpr int kReadBuffer = 8192;
constexpr double kCreditShare = 0.8;       // EN: credit grows by 0.8 * C per second / IT: il credito cresce di 0,8 * C al secondo
constexpr double kCreditCapBytes = 30000;  // EN: 2 frames of the 30 fps profile / IT: 2 frame del profilo a 30 fps
constexpr int kResendAfterMs = 100;
constexpr int kPauseEveryMs = 200;
constexpr double kMinCapacityKBs = 50.0;   // EN: allow slow periods even after a fast USB test / IT: consente periodi lenti anche dopo una prova USB veloce
constexpr int kRadioBoostHoldMs = 2000;    // EN: keep the base video rate after radio queue pressure / IT: resta alla frequenza base dopo uno scarto o una coda radio piena
// EN: C follows the measured USB speed, down and up. Every second R = video bytes written / time spent writing them
//     (KB/s = bytes/ms): the speed of the USB while it writes, not how much was sent. C = 1.15 * R keeps the USB busy 92%
//     of the time with frames that fill their budget (0.8 * C): kRateToC = kTargetBusy / kCreditShare.
//     - Down: USB busy at least 95% (saturated): C = 1.15 * R at once, in one step.
//     - Hold: busy between 85% and 95% (hysteresis).
//     - Up: busy under 85%, frames that fill their budget (new frames, not resends) and 1 s without congestion:
//       C goes towards 1.15 * R, at most x1.5 per second and at most as far as the busy time allows (0.92 / busy).
//       Up to the highest C that held in the last 30 s the rise is free (e.g. back up after a dip to 70 KB/s).
//       Above it the rise is free too, until a rise fails: it ends in saturation within 2 s with the USB at the
//       speed it had before (the rise was too much, not a dip of the USB). Then rises above it go by x1.2, one every
//       m_probeWaitMs, which doubles at every failed rise (2, 4 ... 15 s); a rise that holds 2 s, or 30 s without
//       failed rises, bring back the free rise.
//     - For 30 s after a saturation the rises stop at 1.05 * 1.15 * the speed measured then, the real one: with the
//       USB less busy R reads up to 10-15% higher (e.g. 330 against 290) and C would go back into saturation at the next
//       heavy scene. Not when R is at least 25% higher: then the USB really got faster (e.g. back up after a dip).
// IT: C segue la velocita' USB misurata, in discesa e in salita. Ogni secondo R = byte video scritti / tempo passato a
//     scriverli (KB/s = byte/ms): la velocita' della USB mentre scrive, non quanto si e' inviato. C = 1,15 * R tiene la USB
//     occupata il 92% del tempo con frame che riempiono il loro budget (0,8 * C): kRateToC = kTargetBusy / kCreditShare.
//     - Discesa: USB occupata almeno il 95% (satura): C = 1,15 * R subito, in un passo.
//     - Fermo: occupazione tra 85% e 95% (isteresi).
//     - Salita: occupazione sotto l'85%, frame che riempiono il loro budget (frame nuovi, non reinvii) e 1 s senza
//       congestione: C va verso 1,15 * R, al massimo x1,5 al secondo e al massimo quanto permette l'occupazione (0,92 / busy).
//       Fino al C piu' alto che ha tenuto negli ultimi 30 s la salita e' libera (es. risalita dopo un calo a 70 KB/s).
//       Anche sopra la salita e' libera, finche' una salita non fallisce: finisce in saturazione entro 2 s con la USB
//       alla velocita' di prima (salita eccessiva, non un calo della USB). Da li' sopra si sale di x1,2, uno ogni
//       m_probeWaitMs, che raddoppia a ogni salita fallita (2, 4 ... 15 s); una salita che tiene 2 s, o 30 s senza
//       salite fallite, riportano la salita libera.
//     - Per 30 s dopo una saturazione le salite si fermano a 1,05 * 1,15 * la velocita' misurata allora, quella reale: con
//       la USB meno occupata R risulta fino al 10-15% piu' alta (es. 330 contro 290) e C tornerebbe in saturazione alla
//       scena pesante successiva. Non se R e' almeno il 25% piu' alta: allora la USB e' davvero piu' veloce (es. risalita dopo un calo).
constexpr double kMaxCapacityKBs = 1000.0;  // EN: USB Full Speed / IT: USB Full Speed
constexpr double kSaturatedBusy = 0.95;
constexpr double kRiseBusyBelow = 0.85;
constexpr double kTargetBusy = 0.92;
constexpr double kRateToC = kTargetBusy / kCreditShare;   // EN: 1.15 / IT: 1,15
constexpr double kMaxRiseStep = 1.5;        // EN: per window, up to m_heldC / IT: per finestra, fino a m_heldC
constexpr double kProbeStep = 1.2;          // EN: per rise above m_heldC / IT: per salita sopra m_heldC
constexpr double kMinRise = 1.02;           // EN: smaller rises are not worth it / IT: salite minori non valgono la pena
constexpr double kMinWindowBusyMs = 50.0;   // EN: less writing time: R is not measured / IT: meno tempo di scrittura: R non si misura
constexpr int kRiseQuietMs = 1000;          // EN: after a congestion / IT: dopo una congestione
constexpr int kHeldMemoryMs = 30000;
constexpr int kRiseCheckMs = 2000;          // EN: saturation this soon after a rise: the rise is judged / IT: saturazione cosi' presto dopo una salita: si giudica la salita
constexpr double kSameSpeed = 0.9;          // EN: R at saturation at least 90% of the speed before the rise / IT: R in saturazione almeno il 90% della velocita' prima della salita
constexpr int kProbeWaitMinMs = 1000;
constexpr int kProbeWaitMaxMs = 15000;
constexpr int kProbeForgetMs = 30000;
constexpr int kSatMemoryMs = 30000;        // EN: how long the speed of the last saturation limits the rises / IT: per quanto la velocita' dell'ultima saturazione limita le salite
constexpr double kClearlyFaster = 1.25;     // EN: R this much above it: the USB really got faster / IT: R tanto sopra: la USB e' davvero piu' veloce
constexpr double kSatHeadroom = 1.05;
constexpr int kDecreaseEveryMs = 500;      // EN: a slow write cuts C at most once every 500 ms / IT: una scrittura lenta taglia C al massimo una volta ogni 500 ms
constexpr double kFullFrame = 0.85;        // EN: share of the USB budget of its frame / IT: quota del budget USB del suo frame
constexpr int kBusyWindowMs = 1000;
constexpr int kBusyWindowFrames = 5;       // EN: fewer frames in the window: no judgement / IT: meno frame nella finestra: nessun giudizio
} // namespace

DongleLink::DongleLink(const QString &location, QThread::Priority priority, QObject *parent)
    : QThread(parent)
    , m_location(location)
    , m_priority(priority)
{
    m_testFrame = UsbFrame::test(kTestContent).repeated(kTestBatchPackets);
}

DongleLink::~DongleLink()
{
    requestStop();
    wait();
}

EncodedFramePtr DongleLink::shownFrame() const
{
    QMutexLocker lock(&m_shownMutex);
    return m_shown;
}

void DongleLink::clearShown()
{
    // EN: another player or no pairing: the preview must not show the frame of the previous one.
    // IT: un altro giocatore o nessun abbinamento: l'anteprima non deve mostrare il frame del precedente.
    QMutexLocker lock(&m_shownMutex);
    m_shown.reset();
}

void DongleLink::requestStop()
{
    m_stop.store(true);
    m_serial.wake();
}

void DongleLink::requestRescan(const QByteArray &skipList)
{
    {
        QMutexLocker lock(&m_cmdMutex);
        m_cmdTexts.append(QByteArray(OF_CMD_RESCAN) + ";SKIP=" + skipList);
    }
    m_serial.wake();
}

void DongleLink::setVideoEnabled(bool on)
{
    {
        QMutexLocker lock(&m_cmdMutex);
        m_cmdVideoEnabled = on;
        m_cmdVideoChanged = true;
    }
    m_serial.wake();
}

void DongleLink::setSource(Source source, quint32 generation, int player)
{
    {
        QMutexLocker lock(&m_cmdMutex);
        m_cmdSource = source;
        m_cmdGeneration = generation;
        m_cmdPlayer = player;
        m_cmdSourceChanged = true;
    }
    m_serial.wake();
}

void DongleLink::submitFrame(const EncodedFramePtr &frame)
{
    {
        QMutexLocker lock(&m_cmdMutex);
        m_cmdFrame = frame;   // EN: an older frame not yet taken is replaced / IT: un frame piu' vecchio non ancora preso si sostituisce
    }
    m_serial.wake();
}

// ----------------------------------------------------------------- thread / thread
void DongleLink::run()
{
    setPriority(m_priority);

    QString detail;
    const NativeSerial::OpenResult result = m_serial.open(m_location, &detail);
    emit opened(int(result), detail);
    if (result != NativeSerial::OpenResult::Ok) return;

    QElapsedTimer clock;
    clock.start();
    UsbFrame::Parser parser;
    static thread_local uint8_t readBuf[kReadBuffer];

    bool answered = false;
    int whoamiSent = 0;
    qint64 nextWhoami = 0;
    m_credit = kCreditCapBytes;   // EN: the first frame leaves at once / IT: il primo frame parte subito

    while (!m_stop.load()) {
        qint64 now = clock.elapsed();
        takeCommands(now);
        updateCredit(now);
        if (m_radioBoostAfterMs != 0 && now >= m_radioBoostAfterMs) {
            m_radioBoostAfterMs = 0;
            m_radioAllowsBoost.store(true, std::memory_order_relaxed);
        }

        // EN: probing: WHOAMI every 200 ms, 3 times; no answer 200 ms after the third -> "no answer".
        // IT: prova: WHOAMI ogni 200 ms, 3 volte; nessuna risposta 200 ms dopo la terza -> "nessuna risposta".
        if (!answered && now >= nextWhoami) {
            if (whoamiSent >= kWhoamiTries) {
                emit noAnswer();
                break;
            }
            m_control.append(UsbFrame::control(OF_CMD_WHOAMI));
            ++whoamiSent;
            nextWhoami = now + kWhoamiEveryMs;
        }
        // EN: BOOT: WHOAMI every second until the dongle has its channel (the end of the search could be missed).
        // IT: BOOT: WHOAMI ogni secondo finche' il dongle non ha il canale (la fine della ricerca potrebbe sfuggire).
        if (answered && m_inBoot && now >= m_nextBootWhoami) {
            m_control.append(UsbFrame::control(OF_CMD_WHOAMI));
            m_nextBootWhoami = now + kBootWhoamiEveryMs;
        }
        if (m_bwActive && now >= m_bwDeadline) finishBandwidthTest(0.0);
        // EN: slot paused: PAUSE every 200 ms, between two whole frames; the first one waits for the last slice
        //     of the frame in transmission. / IT: slot in pausa: PAUSE ogni 200 ms, tra due trame intere; il primo
        //     aspetta l'ultima fascia del frame in trasmissione.
        // EN: not while the source of the new player is awaited. / IT: non mentre si aspetta la sorgente del nuovo giocatore.
        if (m_paired && m_videoEnabled && !m_waitNewSource && m_source == Source::Paused && now >= m_nextPauseMs && m_txIndex >= m_tx.size()) {
            m_control.append(UsbFrame::control(OF_CMD_PAUSE));
            m_nextPauseMs = now + kPauseEveryMs;
        }

        if (!m_serial.writeBusy()) pumpWrite(now);

        int timeout = kIdleWaitMs;
        if (!m_serial.writeBusy()) timeout = qMin(timeout, nextEventIn(now));
        if (!answered) timeout = int(qMax<qint64>(0, nextWhoami - now));
        if (answered && m_inBoot) timeout = int(qMin<qint64>(timeout, qMax<qint64>(0, m_nextBootWhoami - now)));
        if (m_bwActive) timeout = int(qMin<qint64>(timeout, qMax<qint64>(0, m_bwDeadline - now)));

        const NativeSerial::Events ev = m_serial.wait(timeout, readBuf, kReadBuffer);
        if (ev.error) {
            emit lost(ev.errorText);
            break;
        }
        now = clock.elapsed();
        if (ev.readCount > 0) {
            parser.feed(readBuf, ev.readCount, now, [&](const uint8_t *content, int len) {
                if (content[0] == OF_USB_TYPE_CONTROL) {
                    const QByteArray text(reinterpret_cast<const char *>(content + 1), len - 1);
                    // EN: only a valid state counts as an answer. / IT: vale come risposta solo uno stato valido.
                    if (text.startsWith(OF_MSG_SCOPE) && ScopeMessage::parse(text).kind != ScopeMessage::Invalid) answered = true;
                }
                handleContent(content, len, now);
            });
        } else {
            parser.idle(now);
        }
        if (ev.writeFinished) {
            if (m_writing == Writing::Video) {
                m_winBusyMs += double(now - m_writeStartMs);
                m_winBytes += double(m_txBytes);
                // EN: congestion: the frame written later by more than one frame time than at C (KB/s = bytes/ms):
                //     a frame bigger than usual takes longer without being a congestion.
                // IT: congestione: il frame scritto in ritardo di piu' del tempo di un frame rispetto a C (KB/s = byte/ms):
                //     un frame piu' grande del solito dura di piu' senza essere una congestione.
                const double fps = m_txFrame ? m_txFrame->fps : 30.0;
                const double atCapacityMs = double(m_txBytes) / qMax(1.0, m_capacity.load());
                if (double(now - m_writeStartMs) > atCapacityMs + 1000.0 / qMax(1.0, fps))
                    usbCongestion(now, QStringLiteral("write of %1 bytes took %2 ms").arg(m_txBytes).arg(now - m_writeStartMs));
            }
            if (m_writing == Writing::Video && m_lastSliceWriting) {
                ++m_framesSent;
                m_videoBytesSent += quint64(m_txBytes);
                // EN: frame that fills its USB budget (0.8 * C / fps, as the encoder computes it).
                // IT: frame che riempie il suo budget USB (0,8 * C / fps, come lo calcola l'encoder).
                ++m_winFrames;
                if (m_txFrame != m_lastSent) ++m_winNew;   // EN: a resend is the same frame again / IT: un reinvio e' di nuovo lo stesso frame
                const double frameFps = m_txFrame ? qMax(1.0, m_txFrame->fps) : 30.0;
                if (double(m_txBytes) >= kFullFrame * kCreditShare * m_capacity.load() * 1000.0 / frameFps) ++m_winFull;
                m_qSum += quint64(m_txQSum);
                m_tx.clear();
                m_txIndex = 0;
                // EN: sent whole: it becomes the copy for the resend, only in the current generation.
                // IT: inviato intero: diventa la copia per il reinvio, solo nella generazione corrente.
                if (m_txFrame && m_txGeneration == m_generation) m_lastSent = m_txFrame;
                if (m_txFrame) {
                    QMutexLocker lock(&m_shownMutex);
                    m_shown = m_txFrame;
                }
                m_txFrame.reset();
            }
            m_writing = Writing::None;
            m_lastSliceWriting = false;
        }
    }

    // EN: the frame being written is never cut: wait for it (at most 500 ms) before closing.
    // IT: la trama in scrittura non si tronca mai: la si aspetta (al massimo 500 ms) prima di chiudere.
    QElapsedTimer drain;
    drain.start();
    while (m_serial.writeBusy() && drain.elapsed() < NativeSerial::WriteTimeoutMs) {
        const NativeSerial::Events ev = m_serial.wait(50, readBuf, kReadBuffer);
        if (ev.error) break;
    }
    m_serial.close();
}

void DongleLink::takeCommands(qint64 now)
{
    QList<QByteArray> texts;
    EncodedFramePtr frame;
    bool videoChanged = false;
    bool videoEnabled = false;
    bool sourceChanged = false;
    Source source = Source::None;
    quint32 generation = 0;
    int player = 0;
    {
        QMutexLocker lock(&m_cmdMutex);
        texts.swap(m_cmdTexts);
        frame.swap(m_cmdFrame);
        videoChanged = m_cmdVideoChanged;
        videoEnabled = m_cmdVideoEnabled;
        m_cmdVideoChanged = false;
        sourceChanged = m_cmdSourceChanged;
        source = m_cmdSource;
        generation = m_cmdGeneration;
        player = m_cmdPlayer;
        m_cmdSourceChanged = false;
    }
    for (const QByteArray &t : texts) m_control.append(UsbFrame::control(t));
    if (videoChanged && videoEnabled != m_videoEnabled) {
        m_videoEnabled = videoEnabled;
        if (!m_videoEnabled) {
            dropVideo();
            m_lastSent.reset();
        }
    }
    // EN: the source first, then the frame: a frame of an older generation is dropped.
    // IT: prima la sorgente, poi il frame: un frame di una generazione piu' vecchia si scarta.
    if (sourceChanged) {
        if (generation != m_generation) newGeneration(generation);
        // EN: after a pairing change only the source of the new owner of the slot opens the video: a new
        //     generation from its encoder, or 0 from the test clip.
        // IT: dopo un cambio di abbinamento solo la sorgente del nuovo proprietario dello slot riapre il video:
        //     una generazione nuova dal suo encoder, o 0 dalla clip di prova.
        // EN: the encoder of the player paired before can still make a new generation until the manager stops it.
        // IT: l'encoder del giocatore abbinato prima puo' ancora creare una generazione nuova finche' il gestore non lo ferma.
        if (m_waitNewSource && (generation == 0 || (generation != m_pairingGeneration && player == m_player))) m_waitNewSource = false;
        if (source == Source::Paused && m_source != Source::Paused) m_nextPauseMs = now;   // EN: the first PAUSE at once / IT: il primo PAUSE subito
        m_source = source;
    }
    if (frame && frame->generation == m_generation && !m_waitNewSource) m_pending = frame;
}

void DongleLink::newGeneration(quint32 generation)
{
    // EN: the frame in transmission ends whole; the one waiting and the copy for the resend belong to the old one.
    // IT: il frame in trasmissione finisce intero; quello in attesa e la copia per il reinvio sono della vecchia.
    m_generation = generation;
    m_pending.reset();
    m_lastSent.reset();
}

void DongleLink::dropVideo()
{
    // EN: the slice being written ends by itself; the others and the frame waiting are dropped.
    // IT: la fascia in scrittura finisce da sola; le altre e il frame in attesa si scartano.
    if (m_writing == Writing::Video) {
        while (m_tx.size() > m_txIndex) m_tx.removeLast();
        m_lastSliceWriting = false;
    } else {
        m_tx.clear();
        m_txIndex = 0;
    }
    m_txFrame.reset();
    m_pending.reset();
}

void DongleLink::writeFrame(const QByteArray &frame, Writing kind, qint64 now)
{
    if (m_serial.startWrite(reinterpret_cast<const uint8_t *>(frame.constData()), int(frame.size()))) {
        m_writing = kind;
        m_writeStartMs = now;
    }
}

void DongleLink::updateCredit(qint64 now)
{
    // EN: every second: USB speed and busy time, and how many frames filled their budget.
    // IT: ogni secondo: velocita' e occupazione della USB, e quanti frame hanno riempito il loro budget.
    if (now - m_winStartMs >= kBusyWindowMs) {
        measureWindow(now, m_winBusyMs / double(now - m_winStartMs));
        m_winStartMs = now;
        m_winBusyMs = 0.0;
        m_winBytes = 0.0;
        m_winFrames = 0;
        m_winNew = 0;
        m_winFull = 0;
    }

    const double c = m_capacity.load();
    const qint64 dt = now - m_creditMs;
    m_creditMs = now;
    if (dt > 0) m_credit = qMin(kCreditCapBytes, m_credit + kCreditShare * c * double(dt));   // EN: KB/s = bytes/ms / IT: KB/s = byte/ms
}

void DongleLink::measureWindow(qint64 now, double busy)
{
    // EN: see kRateToC. / IT: vedi kRateToC.
    if (now - m_lastFailedRiseMs >= kProbeForgetMs) m_probeWaitMs = kProbeWaitMinMs;
    if (m_winFrames < kBusyWindowFrames) return;
    const double c = m_capacity.load();
    // EN: writes too quick to measure R (the driver takes them in its buffer, or the USB is much faster than C): if the
    //     frames fill their budget C may be too low (e.g. after a dip). Prudent rise: x1.2 at most once every
    //     m_probeWaitMs, with the same limits as the measured rise; a rise too high ends in saturation and is cut as usual.
    // IT: scritture troppo rapide per misurare R (il driver le prende nel suo buffer, o la USB e' molto piu' veloce di C): se
    //     i frame riempiono il loro budget C puo' essere troppo basso (es. dopo un calo). Salita prudente: x1,2 al massimo
    //     una volta ogni m_probeWaitMs, con gli stessi limiti della salita misurata; una salita eccessiva finisce in saturazione e si taglia come sempre.
    if (m_winBusyMs < kMinWindowBusyMs) {
        if (m_probing && now - m_lastRiseMs > kRiseCheckMs) {
            m_probing = false;
            m_probeWaitMs = kProbeWaitMinMs;
        }
        if (2 * m_winFull < m_winFrames || m_winNew < kBusyWindowFrames || now - m_lastCongestionMs < kRiseQuietMs
            || now - m_lastRiseMs < m_probeWaitMs) return;
        double target = qMin(kMaxCapacityKBs, c * kProbeStep);
        // EN: R is at least m_winBytes / kMinWindowBusyMs: the limit of kSatMemoryMs only if that is not clearly faster.
        // IT: R e' almeno m_winBytes / kMinWindowBusyMs: il limite di kSatMemoryMs solo se questo non e' chiaramente piu' veloce.
        if (now - m_satMs < kSatMemoryMs && m_winBytes / kMinWindowBusyMs < kClearlyFaster * m_satRate)
            target = qMin(target, qMax(c, kRateToC * m_satRate * kSatHeadroom));
        if (target <= c * kMinRise) return;
        m_probing = target > m_heldC;
        m_beforeRise = c;
        m_lastRiseMs = now;
        setCapacity(target, QStringLiteral("USB not measured (%1 ms writing), full frames").arg(qRound(m_winBusyMs)));
        return;
    }
    const double rate = m_winBytes / m_winBusyMs;   // EN: KB/s = bytes/ms / IT: KB/s = byte/ms
    const double minC = qMin(kMinCapacityKBs, 0.5 * m_capacityTop);

    if (busy >= kSaturatedBusy) {
        QString why = QStringLiteral("USB %1 KB/s, busy %2%").arg(qRound(rate)).arg(qRound(busy * 100.0));
        if (now - m_lastRiseMs <= kRiseCheckMs && rate >= kSameSpeed * m_beforeRise / kRateToC) {
            m_probeWaitMs = qMin<qint64>(kProbeWaitMaxMs, 2 * m_probeWaitMs);
            m_lastFailedRiseMs = now;
            m_heldC = qMin(m_heldC, m_beforeRise);
            why += QStringLiteral(", rise too high: next one above %1 KB/s in %2 s").arg(qRound(m_heldC)).arg(m_probeWaitMs / 1000);
        }
        m_probing = false;
        m_lastCongestionMs = now;
        m_satRate = rate;
        m_satMs = now;
        const double target = qMax(minC, kRateToC * rate);
        if (target < c) setCapacity(target, why);
        if (!m_capacityMeasured) m_capacityTop = qMin(m_capacityTop, m_capacity.load());
        return;
    }

    const bool full = 2 * m_winFull >= m_winFrames;
    // EN: a rise above m_heldC that held 2 s without saturation: the USB has more, the next one can come soon.
    // IT: una salita sopra m_heldC che ha tenuto 2 s senza saturazione: la USB ha di piu', la prossima puo' arrivare presto.
    if (m_probing && now - m_lastRiseMs > kRiseCheckMs) {
        m_probing = false;
        m_probeWaitMs = kProbeWaitMinMs;
    }
    if (full && !m_probing && (c >= m_heldC || now - m_heldMs > kHeldMemoryMs)) {   // EN: a probe counts once it held / IT: una prova conta quando ha tenuto
        m_heldC = c;
        m_heldMs = now;
    }
    if (busy >= kRiseBusyBelow || !full || m_winNew < kBusyWindowFrames || now - m_lastCongestionMs < kRiseQuietMs) return;
    double target = qMin(kMaxCapacityKBs, qMin(kRateToC * rate, c * qMin(kMaxRiseStep, kTargetBusy / busy)));
    // EN: above m_heldC: free while no rise failed lately; after a failed rise, one step of x1.2 every m_probeWaitMs.
    // IT: sopra m_heldC: libera finche' nessuna salita e' fallita di recente; dopo una salita fallita, un passo di x1,2 ogni m_probeWaitMs.
    if (target > m_heldC && m_probeWaitMs > kProbeWaitMinMs)
        target = now - m_lastRiseMs < m_probeWaitMs ? qMax(c, m_heldC) : qMin(target, qMax(c, m_heldC) * kProbeStep);
    // EN: see kSatMemoryMs. / IT: vedi kSatMemoryMs.
    if (now - m_satMs < kSatMemoryMs && rate < kClearlyFaster * m_satRate)
        target = qMin(target, qMax(c, kRateToC * m_satRate * kSatHeadroom));
    if (target <= c * kMinRise) return;
    m_probing = target > m_heldC;
    m_beforeRise = c;
    m_lastRiseMs = now;
    setCapacity(target, QStringLiteral("USB %1 KB/s, busy %2%").arg(qRound(rate)).arg(qRound(busy * 100.0)));
}

void DongleLink::setCapacity(double kBs, const QString &reason)
{
    const double before = m_capacity.load();
    m_capacity.store(kBs);
    // EN: every decrease, and every rise of at least 5%, goes in the log (at most one per second, none while C holds).
    // IT: ogni calo, e ogni salita di almeno il 5%, va nel registro (al massimo uno al secondo, nessuno mentre C resta fermo).
    if (qRound(kBs) < qRound(before) || kBs >= 1.05 * before)
        Log::info(QStringLiteral("%1: C %2 -> %3 KB/s (%4)").arg(m_location).arg(qRound(before)).arg(qRound(kBs)).arg(reason));
}

void DongleLink::usbCongestion(qint64 now, const QString &reason, double cut)
{
    const double before = m_capacity.load();
    cutCapacity(now, cut);
    // EN: every decrease of C goes in the log with its reason (at most about two every 500 ms, see kDecreaseEveryMs).
    // IT: ogni calo di C va nel registro con il suo motivo (al massimo circa due ogni 500 ms, vedi kDecreaseEveryMs).
    const double after = m_capacity.load();
    if (qRound(after) < qRound(before))
        Log::info(QStringLiteral("%1: C %2 -> %3 KB/s (%4)").arg(m_location).arg(qRound(before)).arg(qRound(after)).arg(reason));
}

void DongleLink::cutCapacity(qint64 now, double cut)
{
    m_lastCongestionMs = now;
    // EN: Within 500 ms, apply only the difference if a slow write calls for a stronger cut than USB occupancy.
    // IT: Entro 500 ms applica solo la differenza se una scrittura lenta richiede un taglio maggiore dell'occupazione USB.
    if (now - m_lastDecreaseMs < kDecreaseEveryMs) {
        if (cut < m_lastCut) {
            m_capacity.store(qMax(qMin(kMinCapacityKBs, 0.5 * m_capacityTop), m_capacity.load() * cut / m_lastCut));
            m_lastCut = cut;
        }
        return;
    }
    m_lastDecreaseMs = now;
    m_lastCut = cut;
    // EN: allow estimates below the startup measurement when USB slows down. / IT: consente stime sotto la misura iniziale quando la USB rallenta.
    m_capacity.store(qMax(qMin(kMinCapacityKBs, 0.5 * m_capacityTop), m_capacity.load() * cut));
}

bool DongleLink::startFrame(const EncodedFramePtr &frame, qint64 now)
{
    // EN: it leaves only if the credit covers it, and consumes it. / IT: parte solo se il credito lo copre, e lo consuma.
    const int need = frame->usbBytes();
    if (m_credit < double(need)) return false;
    m_credit -= double(need);

    // EN: the frame number is written now: dropped frames leave no gaps. / IT: il numero di frame si scrive ora: i frame scartati non lasciano buchi.
    const uint16_t number = m_frameNumber++;
    m_tx.clear();
    m_txIndex = 0;
    m_txBytes = 0;
    m_txQSum = 0;
    int slices = 0;
    // EN: all the slices one after the other in one write: every write has a fixed cost (its end waited, then the next
    //     one started) that with 15 writes per frame took about 25% of the USB on a fast port. The dongle reads a
    //     stream and passes every slice on as soon as it is complete, so the first slice does not arrive later.
    // IT: tutte le fasce una dopo l'altra in una scrittura: ogni scrittura ha un costo fisso (la sua fine attesa, poi
    //     l'avvio della successiva) che con 15 scritture per frame si prendeva circa il 25% della USB su una porta
    //     veloce. Il dongle legge un flusso e passa avanti ogni fascia appena e' completa, quindi la prima non arriva dopo.
    QByteArray all;
    all.reserve(need);
    for (int i = 0; i < OF_SCOPE_STRIPS; ++i) {
        const EncodedSlice &s = frame->slices[i];
        if (s.data.isEmpty()) continue;
        all.append(UsbFrame::video(number, uint8_t(i), s.q, uint8_t(m_player),
                                   reinterpret_cast<const uint8_t *>(s.data.constData()), int(s.data.size())));
        m_txQSum += s.q;
        ++slices;
    }
    m_txBytes = int(all.size());
    if (slices > 0) m_txQSum /= slices;
    m_txFrame = frame;
    m_txGeneration = m_generation;
    m_lastFrameStartMs = now;
    if (!all.isEmpty()) {
        m_tx.append(all);
        m_lastSliceWriting = true;   // EN: the only write of the frame / IT: l'unica scrittura del frame
        writeFrame(m_tx[m_txIndex++], Writing::Video, now);
    }
    return true;
}

void DongleLink::pumpWrite(qint64 now)
{
    // EN: 1. control messages first, always between two whole frames. / IT: 1. prima i messaggi di controllo, sempre tra due trame intere.
    if (!m_control.isEmpty()) {
        writeFrame(m_control.takeFirst(), Writing::Control, now);
        return;
    }
    // EN: 2. USB bandwidth test, one batch at a time. / IT: 2. prova di banda USB, un blocco alla volta.
    if (m_bwActive) {
        writeFrame(m_testFrame, Writing::Test, now);
        return;
    }
    if (!m_paired || !m_videoEnabled) return;
    // EN: 3. next slice of the frame in transmission: it always ends whole. / IT: 3. fascia successiva del frame in trasmissione: finisce sempre intero.
    if (m_txIndex < m_tx.size()) {
        m_lastSliceWriting = (m_txIndex == m_tx.size() - 1);
        writeFrame(m_tx[m_txIndex++], Writing::Video, now);
        return;
    }
    if (m_source != Source::Live) return;
    // EN: 4. a new frame, when the credit covers it. While it waits, no resend can use the credit.
    // IT: 4. un frame nuovo, quando il credito lo copre. Mentre aspetta, nessun reinvio puo' usare il credito.
    if (m_pending) {
        if (startFrame(m_pending, now)) m_pending.reset();
        return;
    }
    // EN: 5. resend of the last frame sent, after 100 ms without new frames, with a new number.
    // IT: 5. reinvio dell'ultimo frame inviato, dopo 100 ms senza frame nuovi, con un numero nuovo.
    if (m_lastSent && now - m_lastFrameStartMs >= kResendAfterMs) {
        if (startFrame(m_lastSent, now)) ++m_resends;
    }
}

int DongleLink::nextEventIn(qint64 now) const
{
    int wait = kIdleWaitMs;
    auto creditIn = [&](const EncodedFramePtr &f) {
        const double missing = double(f->usbBytes()) - m_credit;
        const double rate = kCreditShare * m_capacity.load();
        if (missing <= 0.0 || rate <= 0.0) return 0;
        return int(qCeil(missing / rate));
    };
    // EN: as in run(): nothing to wait for while the source of the new player is awaited. / IT: come in run(): niente da attendere mentre si aspetta la sorgente del nuovo giocatore.
    if (m_paired && m_videoEnabled && !m_waitNewSource) {
        if (m_source == Source::Paused) wait = int(qMin<qint64>(wait, qMax<qint64>(0, m_nextPauseMs - now)));
        if (m_source == Source::Live && m_txIndex >= m_tx.size()) {
            if (m_pending) wait = qMin(wait, creditIn(m_pending));
            else if (m_lastSent) wait = qMin(wait, qMax(int(qMax<qint64>(0, m_lastFrameStartMs + kResendAfterMs - now)), creditIn(m_lastSent)));
        }
    }
    return qMax(0, wait);
}

// ----------------------------------------------------------------- messages / messaggi
void DongleLink::handleContent(const uint8_t *content, int len, qint64 now)
{
    if (content[0] != OF_USB_TYPE_CONTROL || len < 2) return;
    const QByteArray text(reinterpret_cast<const char *>(content + 1), len - 1);

    if (text.startsWith(OF_MSG_STAT)) {
        const StatMessage s = StatMessage::parse(text);
        if (!s.valid) return;
        // EN: Radio queue pressure holds the base FPS. USB capacity uses serial write measurements.
        // IT: Gli scarti e la coda radio tengono gli FPS alla base. La capacita' USB usa i tempi di scrittura seriale.
        if (m_haveStat && m_paired && !m_bwActive && (s.drop != m_lastDrop || s.qfull != m_lastQfull)) {
            m_radioBoostAfterMs = now + kRadioBoostHoldMs;
            m_radioAllowsBoost.store(false, std::memory_order_relaxed);
        }
        m_haveStat = true;
        m_lastDrop = s.drop;
        m_lastQfull = s.qfull;
        if (m_bwActive) {
            // EN: the 1st OF_STAT is discarded (maybe computed before the start); C from the 2nd to the 4th.
            //     If the 4th arrives too close to the 2nd (USB jitter) the next one is used, and C stays in the
            //     range of the controller.
            // IT: il 1° OF_STAT si scarta (forse calcolato prima dell'inizio); C dal 2° al 4°.
            //     Se il 4° arriva troppo vicino al 2° (jitter USB) si usa il successivo, e C resta nei limiti
            //     del controllo.
            ++m_bwStats;
            if (m_bwStats == 2) {
                m_bwRx2 = s.rx;
                m_bwT2 = now;
            } else if (m_bwStats >= 4 && now - m_bwT2 >= kTestMinSpanMs) {
                const double bytes = double(quint32(s.rx - m_bwRx2));
                const double kBps = bytes / double(now - m_bwT2);   // EN: bytes/ms = kB/s / IT: byte/ms = kB/s
                finishBandwidthTest(qBound(kMinCapacityKBs, kBps, kMaxCapacityKBs));
            }
        }
        emit stat(s.rx, s.tx, s.drop, s.qfull);
        return;
    }

    if (text.startsWith(OF_MSG_SCOPE)) {
        const ScopeMessage m = ScopeMessage::parse(text);
        if (m.kind == ScopeMessage::Invalid) return;
        if (m.kind == ScopeMessage::Boot) {
            if (!m_inBoot) m_nextBootWhoami = now + kBootWhoamiEveryMs;
            m_inBoot = true;
        } else {
            m_inBoot = false;
        }
        if (m.kind == ScopeMessage::Paired) {
            const bool newPairing = !m_paired || m.player != m_player;
            m_paired = true;
            m_player = m.player;
            if (newPairing) {
                dropVideo();
                m_control.removeAll(UsbFrame::control(OF_CMD_PAUSE));   // EN: PAUSE of the previous player still queued / IT: PAUSE del giocatore precedente ancora in coda
                m_lastSent.reset();   // EN: START starts a new session / IT: START apre una sessione nuova
                clearShown();
                // EN: a frame of the previous player still on its way must not leave as this one.
                // IT: un frame del giocatore precedente ancora in arrivo non deve partire come questo.
                m_waitNewSource = true;
                m_pairingGeneration = m_generation;
                m_control.append(UsbFrame::control(OF_CMD_START));
            }
        } else {
            m_paired = false;
            dropVideo();
            m_control.removeAll(UsbFrame::control(OF_CMD_PAUSE));   // EN: PAUSE of the previous player still queued / IT: PAUSE del giocatore precedente ancora in coda
            m_lastSent.reset();
            clearShown();
            m_waitNewSource = true;
            m_pairingGeneration = m_generation;
        }
        // EN: Test packets are discarded by the dongle even when paired; video starts after the test.
        // IT: Il dongle scarta i pacchetti di prova anche da abbinato; il video parte dopo la misura.
        if (m.kind != ScopeMessage::Boot && !m_bwDone) startBandwidthTest(now);
        const int kind = m.kind == ScopeMessage::Boot ? ScopeBoot : m.kind == ScopeMessage::Unpaired ? ScopeUnpaired : ScopePaired;
        emit scopeState(kind, m.player, m.firmware, m.channel);
    }
}

void DongleLink::startBandwidthTest(qint64 now)
{
    m_bwDone = true;   // EN: once per opening of the port / IT: una volta per apertura della porta
    m_bwActive = true;
    m_bwStats = 0;
    m_bwDeadline = now + kTestDeadlineMs;
}

void DongleLink::finishBandwidthTest(double kBps)
{
    if (!m_bwActive) return;
    m_bwActive = false;   // EN: the frame being written ends by itself / IT: la trama in scrittura finisce da sola
    // EN: C starts from the measured value, or stays at DefaultCapacityKBs. / IT: C parte dal valore misurato, o resta a DefaultCapacityKBs.
    if (kBps > 0.0) {
        m_capacityMeasured = true;
        m_capacityTop = kBps;   // EN: also below 200: it is the measured ceiling / IT: anche sotto 200: e' il tetto misurato
        m_capacity.store(m_capacityTop);
        m_heldC = m_capacityTop;
    }
    emit bandwidthMeasured(kBps);
}
