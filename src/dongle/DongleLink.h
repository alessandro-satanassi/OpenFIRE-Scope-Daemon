#ifndef OFD_DONGLELINK_H
#define OFD_DONGLELINK_H

#include <QByteArray>
#include <QList>
#include <QMutex>
#include <QString>
#include <QThread>
#include <atomic>

#include "dongle/EncodedFrame.h"
#include "serial/NativeSerial.h"

// EN: Link to one dongle: one thread per open port, never waiting for other ports. It opens the port, asks
//     WHOAMI, reads the frames of the dongle, measures the USB bandwidth once on opening and
//     writes one at a time: control messages first, then the bandwidth test or the video, every frame with all its
//     slices in one write. START is a barrier: the write in progress ends, the old frames are dropped, then START and
//     the new video.
//     It is also the writer of the slot: it keeps the bandwidth credit (0.8 * C per second, at most 30 KB) and
//     the estimate of C (down at USB congestion, up to the test and then further while the USB has room),
//     sends PAUSE every 200 ms while the slot is paused and sends again the last frame really sent after 100 ms
//     without new frames, only with a live source. A new frame always comes first.
//     The object lives in the main thread; its signals reach the main thread queued.
// IT: Collegamento a un dongle: un thread per porta aperta, che non aspetta mai le altre porte. Apre la porta,
//     chiede WHOAMI, legge le trame del dongle, misura la banda USB una volta all'apertura e
//     scrive una cosa alla volta: prima i messaggi di controllo, poi la prova di banda o il video, ogni frame con tutte
//     le sue fasce in una scrittura. START e' una barriera: la scrittura in corso finisce, i frame vecchi si scartano,
//     poi START e il video nuovo.
//     E' anche lo scrittore dello slot: tiene il credito di banda (0,8 * C al secondo, al massimo 30 KB) e la
//     stima di C (giu' alla congestione USB, su fino alla prova e poi oltre finche' la USB ha spazio), manda
//     PAUSE ogni 200 ms mentre lo slot e' in pausa e rimanda l'ultimo frame davvero inviato dopo 100 ms senza
//     frame nuovi, solo con la sorgente viva. Un frame nuovo passa sempre prima.
//     L'oggetto vive nel thread principale; i suoi segnali arrivano al thread principale accodati.
class DongleLink : public QThread
{
    Q_OBJECT

public:
    enum ScopeKind { ScopeBoot = 1, ScopeUnpaired = 2, ScopePaired = 3 };

    DongleLink(const QString &location, QThread::Priority priority, QObject *parent = nullptr);
    ~DongleLink() override;   // EN: stops and waits for the thread / IT: ferma e aspetta il thread

    void requestStop();

    // EN: thread safe, from the main thread. / IT: sicure tra i thread, dal thread principale.
    // EN: state of the source of the slot, from the encoder (or the test clip). / IT: stato della sorgente dello slot, dall'encoder (o dalla clip di prova).
    enum class Source { None, Live, Paused };

    void requestRescan(const QByteArray &skipList);   // "36,40"
    void setVideoEnabled(bool on);                    // EN: owner of its slot / IT: proprietario del suo slot
    // EN: a new generation ends the frame in transmission and drops the one waiting and the copy for the resend.
    // IT: una generazione nuova finisce il frame in trasmissione e scarta quello in attesa e la copia per il reinvio.
    // EN: player = slot of the encoder (0 for the test clip) / IT: player = slot dell'encoder (0 per la clip di prova)
    void setSource(Source source, quint32 generation, int player = 0);
    void submitFrame(const EncodedFramePtr &frame);   // EN: replaces the frame waiting / IT: sostituisce il frame in attesa

    // EN: estimated USB capacity C in KB/s, read by the encoder. / IT: capacita' USB stimata C in KB/s, letta dall'encoder.
    double capacityKBs() const { return m_capacity.load(); }
    // EN: Initial estimate and fallback when the USB test cannot finish. / IT: Stima iniziale e ripiego se la prova USB non termina.
    static constexpr double DefaultCapacityKBs = 150.0;
    bool radioAllowsBoost() const { return m_radioAllowsBoost.load(std::memory_order_relaxed); }

    // EN: counters read by the main thread once a second. / IT: contatori letti dal thread principale una volta al secondo.
    quint64 framesSent() const { return m_framesSent.load(); }
    quint64 videoBytesSent() const { return m_videoBytesSent.load(); }
    quint64 qSum() const { return m_qSum.load(); }
    quint64 resends() const { return m_resends.load(); }

    // EN: last frame sent whole to the scope, for the "Output" view of the preview; null = none yet.
    // IT: ultimo frame inviato intero al mirino, per la vista "Uscita" dell'anteprima; nullo = nessuno ancora.
    EncodedFramePtr shownFrame() const;

signals:
    void opened(int result, const QString &detail);   // NativeSerial::OpenResult
    void noAnswer();
    void scopeState(int kind, int player, const QString &firmware, int channel);
    void stat(quint32 rx, quint32 tx, quint32 drop, quint32 qfull);
    void bandwidthMeasured(double kBps);   // EN: 0 = not measured, keep the default / IT: 0 = non misurata, resta il predefinito
    void lost(const QString &reason);

protected:
    void run() override;

private:
    enum class Writing { None, Control, Test, Video };

    void takeCommands(qint64 now);
    void handleContent(const uint8_t *content, int len, qint64 now);
    void pumpWrite(qint64 now);
    int nextEventIn(qint64 now) const;   // EN: ms until credit, resend or PAUSE need the thread / IT: ms finche' credito, reinvio o PAUSE servono al thread
    void startBandwidthTest(qint64 now);
    void finishBandwidthTest(double kBps);
    void dropVideo();
    void newGeneration(quint32 generation);
    void clearShown();
    bool startFrame(const EncodedFramePtr &frame, qint64 now);
    void writeFrame(const QByteArray &frame, Writing kind, qint64 now);
    void updateCredit(qint64 now);
    void measureWindow(qint64 now, double busy);   // EN: C from the measured USB speed, see kRateToC / IT: C dalla velocita' USB misurata, vedi kRateToC
    void setCapacity(double kBs, const QString &reason);
    void usbCongestion(qint64 now, const QString &reason, double cut = 0.8);   // EN: C * cut, reason in the log / IT: C * cut, motivo nel registro
    void cutCapacity(qint64 now, double cut);

    const QString m_location;
    const QThread::Priority m_priority;
    NativeSerial m_serial;
    std::atomic<bool> m_stop{ false };

    // EN: commands from the main thread / IT: comandi dal thread principale
    QMutex m_cmdMutex;
    QList<QByteArray> m_cmdTexts;
    EncodedFramePtr m_cmdFrame;
    bool m_cmdVideoEnabled = false;
    bool m_cmdVideoChanged = false;
    Source m_cmdSource = Source::None;
    quint32 m_cmdGeneration = 0;
    int m_cmdPlayer = 0;
    bool m_cmdSourceChanged = false;

    // EN: state of the link thread only / IT: stato del solo thread del collegamento
    QList<QByteArray> m_control;      // EN: control frames waiting / IT: trame di controllo in attesa
    QList<QByteArray> m_tx;           // EN: frame in transmission, its slices in one write / IT: frame in trasmissione, le sue fasce in una scrittura
    int m_txIndex = 0;
    int m_txBytes = 0;
    int m_txQSum = 0;
    EncodedFramePtr m_pending;        // EN: next frame (at most one) / IT: prossimo frame (al massimo uno)
    EncodedFramePtr m_txFrame;        // EN: frame in transmission / IT: frame in trasmissione
    quint32 m_txGeneration = 0;
    EncodedFramePtr m_lastSent;       // EN: last frame sent whole in the current generation (resend) / IT: ultimo frame inviato intero nella generazione corrente (reinvio)
    qint64 m_lastFrameStartMs = 0;    // EN: last frame (new or resent) into transmission / IT: ultimo frame (nuovo o rimandato) passato in trasmissione
    bool m_videoEnabled = false;
    Source m_source = Source::None;
    quint32 m_generation = 0;
    bool m_waitNewSource = false;      // EN: pairing changed: frames dropped until the new source / IT: abbinamento cambiato: frame scartati fino alla nuova sorgente
    quint32 m_pairingGeneration = 0;   // EN: generation at the change / IT: generazione al cambio
    qint64 m_nextPauseMs = 0;
    qint64 m_writeStartMs = 0;

    // EN: bandwidth credit (bytes) and capacity C (KB/s) / IT: credito di banda (byte) e capacita' C (KB/s)
    double m_credit = 0.0;
    qint64 m_creditMs = 0;
    std::atomic<double> m_capacity{ DefaultCapacityKBs };
    double m_capacityTop = DefaultCapacityKBs;   // EN: value of the test, or DefaultCapacityKBs; sets the lowest C / IT: valore della prova, o DefaultCapacityKBs; fissa il C minimo
    bool m_capacityMeasured = false;  // EN: m_capacityTop comes from the test / IT: m_capacityTop viene dalla prova
    qint64 m_probeWaitMs = 1000;      // EN: between two rises above m_heldC / IT: tra due salite sopra m_heldC
    double m_heldC = DefaultCapacityKBs;   // EN: highest C that held (no saturation, full frames) in the last 30 s / IT: C piu' alto che ha tenuto (senza saturazione, frame pieni) negli ultimi 30 s
    qint64 m_heldMs = 0;
    bool m_probing = false;           // EN: the last rise went above m_heldC / IT: l'ultima salita e' andata sopra m_heldC
    double m_beforeRise = DefaultCapacityKBs;   // EN: C before the last rise / IT: C prima dell'ultima salita
    qint64 m_lastRiseMs = -1000000;
    qint64 m_lastFailedRiseMs = -1000000;
    double m_satRate = 0.0;           // EN: USB speed at the last saturation / IT: velocita' USB all'ultima saturazione
    qint64 m_satMs = -1000000;
    qint64 m_winStartMs = 0;          // EN: window of one second / IT: finestra di un secondo
    double m_winBusyMs = 0.0;         // EN: time spent writing video in the window / IT: tempo passato a scrivere video nella finestra
    double m_winBytes = 0.0;          // EN: video bytes written in that time / IT: byte video scritti in quel tempo
    int m_winFrames = 0;              // EN: frames sent whole in the window / IT: frame inviati interi nella finestra
    int m_winNew = 0;                 // EN: of which new (not resends) / IT: di cui nuovi (non reinvii)
    int m_winFull = 0;                // EN: of which filling their USB budget / IT: di cui che riempiono il loro budget USB
    qint64 m_lastCongestionMs = -1000000;
    qint64 m_lastDecreaseMs = -1000000;
    double m_lastCut = 1.0;           // EN: cut of the last decrease / IT: taglio dell'ultimo calo
    bool m_haveStat = false;
    quint32 m_lastDrop = 0, m_lastQfull = 0;
    qint64 m_radioBoostAfterMs = 0;
    std::atomic<bool> m_radioAllowsBoost{ true };
    bool m_paired = false;
    int m_player = 0;
    bool m_inBoot = false;          // EN: dongle searching its channel / IT: dongle in ricerca del canale
    qint64 m_nextBootWhoami = 0;
    uint16_t m_frameNumber = 0;
    Writing m_writing = Writing::None;
    bool m_lastSliceWriting = false;

    bool m_bwDone = false;
    bool m_bwActive = false;
    int m_bwStats = 0;
    quint32 m_bwRx2 = 0;
    qint64 m_bwT2 = 0;
    qint64 m_bwDeadline = 0;
    QByteArray m_testFrame;

    std::atomic<quint64> m_framesSent{ 0 };
    std::atomic<quint64> m_videoBytesSent{ 0 };
    std::atomic<quint64> m_qSum{ 0 };
    std::atomic<quint64> m_resends{ 0 };

    mutable QMutex m_shownMutex;
    EncodedFramePtr m_shown;
};

#endif // OFD_DONGLELINK_H
