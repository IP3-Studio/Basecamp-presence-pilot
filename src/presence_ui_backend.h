#pragma once

#include "rep_presence_ui_source.h"
#include "logos_ui_plugin_context.h"
#include "presence_core.h"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QTimer>

#include <deque>
#include <functional>
#include <vector>

// The hand-written UI backend (universal authoring model). The *Plugin and
// *Interface classes are generated around it; this class implements the .rep
// slots and feeds the .rep properties, which QtRO pushes to the QML replica.
//
// It owns one identity seed, the contact list, a simulated room (synthetic
// beacons plus the user's own), and the Logos delivery glue that carries the
// same beacon over the network. Every advertisement, simulated or received,
// lands in one observation log, which is what the observer view analyses.
class PresenceUiBackend : public PresenceUiSimpleSource,
                          public LogosUiPluginContext
{
public:
    PresenceUiBackend();
    ~PresenceUiBackend() override;

    // .rep SLOTs
    void applyRadioMode(QString mode) override;
    void applyRoomCode(QString code) override;
    void applyEpochSeconds(int seconds) override;
    void applySimSpeed(int factor) override;
    void applySimPeers(int count) override;
    void applyAddressPolicy(QString policy) override;
    void applyAnonymityLevel(QString level) override;
    void applyPreset(QString preset) override;
    void connectNetwork() override;
    void disconnectNetwork() override;
    void clearObservations() override;
    void createPairingCode() override;
    void addContact(QString name, QString code) override;
    void addSimulatedFriend() override;
    void removeContact(QString name) override;
    void newIdentity() override;

    void onContextReady() override;

private:
    struct StoredContact {
        presence::Contact c;
        bool sim = false;  // a synthetic peer in the simulated room carries the mirror key
    };

    // clock: simulated (accelerated) unless the network is up, then wall time
    bool realTime() const;
    qint64 nowMs() const;
    qint64 nowSeconds() const { return nowMs() / 1000; }
    bool simActive() const;
    bool networkWanted() const;

    void tick();
    void refreshUi();
    void rebuildRoom();
    void ingest(const std::vector<presence::Observation>& obs);
    void resetLog(const QString& why);

    // persistence
    QString dataDir() const;
    void loadIdentity();
    void saveSeed();
    void loadContacts();
    void saveContacts();
    void loadSettings();

    // network (delivery_module)
    QString topic() const;
    void ensureDelivery(std::function<void(bool ok, QString detail)> done);
    void publishBeacon();
    void sendBeacon(const QByteArray& payload, int attemptsLeft);
    void handleNetworkMessage(const QByteArray& payload);
    void setNet(const QString& state, const QString& info);
    void teardownNetwork();
    void startBootstrap();
    void createNode(int bg);
    void checkNodeNetwork(int bg);
    void startNode(int bg);
    void confirmRunning(int bg, const QString& why, int attemptsLeft);
    void finishBootstrap(bool ok, const QString& detail);
    QString networkNote() const;
    enum class SendEvent { Propagated, Sent, NotStored, Failed };
    void sendEvent(const QString& hash, SendEvent kind, const QString& error = QString());
    void rememberSent(const QString& hash);
    void sendFailed(const QString& reason, bool final);
    void subscribeRoom(int attemptsLeft);

    // derived state for the view
    void updateBeacon();
    void updateFriends();
    void updateHeadcount();
    void updateObservations();
    void updateLinkReport();
    void updateStatus();
    QString contactsToJson() const;
    bool contactExists(const QString& name) const;
    std::vector<presence::Contact> plainContacts() const;
    void say(const QString& text);

    presence::Key32 m_seed{};
    std::vector<StoredContact> m_contacts;
    presence::SimRoom m_room;
    std::deque<presence::Observation> m_obs;

    QTimer m_tick;
    QTimer m_refresh;
    QTimer m_heartbeat;
    QElapsedTimer m_elapsed;
    qint64 m_simClockMs = 0;
    qint64 m_lastTickMs = 0;
    qint64 m_lastEpochSeen = -1;
    int m_simFriendCounter = 0;

    // network
    bool m_eventsArmed = false;
    bool m_deliveryReady = false;
    bool m_subscribed = false;
    bool m_nodeOwnedElsewhere = false;
    bool m_nodeCreatedHere = false;      // a createNode from this module succeeded
    bool m_bootstrapping = false;        // createNode/start in flight
    bool m_createAnswered = false;       // this attempt's createNode has answered
    bool m_awaitingNodeStarted = false;  // start dispatched, nodeStarted not yet seen
    bool m_foreignNodeMade = false;      // test hook PRESENCE_TEST_FOREIGN_NODE used
    int m_bootGen = 0;                   // bumps per setup attempt; stale answers are dropped
    QString m_networkNote;               // set when an adopted node is on another network
    QList<std::function<void(bool, QString)>> m_readyWaiters;
    int m_netGen = 0;
    qint64 m_lastPublishedEpoch = -1;
    QSet<QString> m_ownPayloadHashes;
    // delivery message hashes of our own sends (0.4 keys events by these),
    // bounded oldest-first through m_sentOrder
    QSet<QString> m_sentHashes;
    QQueue<QString> m_sentOrder;
    // events for hashes not known yet, replayed when the send reply names them
    struct EarlyEvents { QList<SendEvent> kinds; QString error; };
    QHash<QString, EarlyEvents> m_earlyEvents;
    QQueue<QString> m_earlyOrder;
};
