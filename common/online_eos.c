/* Optional EOS implementation. The SDK is supplied separately by its licensee. */
#include "common.h"
#include "online.h"
#ifdef BZ_EOS
#include "online_packet.h"
#include <stdlib.h>
#include <time.h>
#include <eos_sdk.h>
#include <eos_lobby.h>
#include <eos_p2p.h>

#define ONLINE_MAX_GAMES 64
#define ONLINE_ASSEMBLY_TIMEOUT 10000
#define ONLINE_RECEIVE_BUDGET 256
_Static_assert(ONLINE_FRAGMENT_SIZE <= EOS_P2P_MAX_PACKET_SIZE, "EOS packet limit changed");

typedef struct {
    onlineGame_t game;
    EOS_HLobbyDetails details;
} onlineResult_t;

/* A map's CRC as last read from disk, so a search does not read every listed map again (Online_MapState). */
typedef struct {
    PATHSTR path;
    uint32_t crc;
    bool present;
} onlineMapCRC_t;

typedef struct {
    EOS_ProductUserId user;
    EOS_ENetworkConnectionType network_type;
    bool closed;
    bool held; /* host: a player of the running game, admitted after it left the room (Online_HoldPeer) */
    onlineAssembly_t assembly[2];
} onlinePeer_t;

static struct {
    EOS_HPlatform platform;
    EOS_HConnect connect;
    EOS_HLobby lobbies;
    EOS_HP2P p2p;
    EOS_HLobbySearch search;
    EOS_ProductUserId user, owner;
    EOS_NotificationId request_notify, established_notify, closed_notify;
    EOS_NotificationId member_notify, update_notify, expiration_notify, login_notify;
    EOS_P2P_SocketId socket;
    onlineResult_t games[ONLINE_MAX_GAMES];
    onlineMapCRC_t crcs[ONLINE_MAX_GAMES];
    uint32_t num_games, num_crcs, epoch, message_id;
    onlinePeer_t peers[ONLINE_MAX_MEMBERS];
    uint32_t num_peers;
    char status[256], lobby[128], bucket[64];
    onlineGame_t hosted;
    bool initialized, authenticating, ready, enabled, hosting, search_pending, host_dirty;
    bool operation_pending, updating, admission_closed, connecting, published, departure_failed;
    bool searched;    /* the last search request completed and its results are listed */
    bool search_full; /* the next and current searches list rooms without a free slot too (Online_Refresh) */
    bool rejoining;   /* guest: connected to owner without a room, to take its slot back (Online_Rejoin) */
    bool probing;     /* guest: a P2P path to owner without a room, asking whether its game still runs (Online_Probe) */
    uint32_t leave_pending, receive_budget[2];
    uint32_t update_retry;
} online;

static void Online_Login(void);
static void Online_UpdateHost(void);
static void Online_EndProbe(void);

static bool Online_Result(cstring_t operation, EOS_EResult result) {
    if (result == EOS_Success) return true;
    snprintf(online.status, sizeof(online.status), "%s: %s", operation, EOS_EResult_ToString(result));
    fprintf(stderr, "EOS %s\n", online.status);
    return false;
}

static bool Online_Current(void *context) { return (uintptr_t)context == online.epoch; }
static void *Online_Context(void) { return (void *)(uintptr_t)online.epoch; }

static void Online_ClearGames(void) {
    for (uint32_t i = 0; i < online.num_games; i++)
        if (online.games[i].details) EOS_LobbyDetails_Release(online.games[i].details); /* online_fixture has none */
    memset(online.games, 0, sizeof(online.games));
    online.num_games = 0;
}

static void Online_ClearPeers(void) {
    for (uint32_t i = 0; i < online.num_peers; i++)
        for (uint32_t j = 0; j < 2; j++) Online_ClearAssembly(&online.peers[i].assembly[j]);
    memset(online.peers, 0, sizeof(online.peers));
    online.num_peers = 0;
}

static EOS_HLobbyDetails Online_Details(void) {
    EOS_HLobbyDetails details = NULL;
    EOS_Lobby_CopyLobbyDetailsHandleOptions options = {
        .ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLE_API_LATEST,
        .LobbyId = online.lobby, .LocalUserId = online.user
    };
    if (!online.lobby[0] || !Online_Result("read lobby", EOS_Lobby_CopyLobbyDetailsHandle(online.lobbies, &options, &details)))
        return NULL;
    return details;
}

static void Online_UpdateMembers(void) {
    EOS_HLobbyDetails details = Online_Details();
    if (!details) return;
    EOS_LobbyDetails_GetMemberCountOptions count = { .ApiVersion = EOS_LOBBYDETAILS_GETMEMBERCOUNT_API_LATEST };
    uint32_t members = EOS_LobbyDetails_GetMemberCount(details, &count);
    EOS_ProductUserId users[ONLINE_MAX_MEMBERS];
    if (members > ONLINE_MAX_MEMBERS) {
        fprintf(stderr, "EOS lobby exceeds peer capacity: %u\n", members);
        EOS_LobbyDetails_Release(details); Online_Leave(); return;
    }
    for (uint32_t i = 0; i < members; i++) {
        EOS_LobbyDetails_GetMemberByIndexOptions item = {
            .ApiVersion = EOS_LOBBYDETAILS_GETMEMBERBYINDEX_API_LATEST, .MemberIndex = i
        };
        users[i] = EOS_LobbyDetails_GetMemberByIndex(details, &item);
    }
    EOS_LobbyDetails_Release(details);
    /* Preserve partial messages only for identities that remain in this lobby. */
    for (uint32_t i = 0; i < online.num_peers;) {
        bool found = false;
        for (uint32_t j = 0; j < members; j++) if (users[j] == online.peers[i].user) found = true;
        if (found || online.peers[i].held) { i++; continue; } /* a held player may come back without the room */
        EOS_P2P_CloseConnectionOptions close = {
            .ApiVersion = EOS_P2P_CLOSECONNECTION_API_LATEST, .LocalUserId = online.user,
            .RemoteUserId = online.peers[i].user, .SocketId = &online.socket
        };
        Online_Result("close departed peer", EOS_P2P_CloseConnection(online.p2p, &close));
        for (int j = 0; j < 2; j++) Online_ClearAssembly(&online.peers[i].assembly[j]);
        online.peers[i] = online.peers[--online.num_peers];
        memset(&online.peers[online.num_peers], 0, sizeof(online.peers[0]));
    }
    for (uint32_t i = 0; i < members; i++) {
        if (!users[i] || users[i] == online.user) continue;
        bool found = false;
        for (uint32_t j = 0; j < online.num_peers; j++) if (users[i] == online.peers[j].user) found = true;
        if (!found) online.peers[online.num_peers++].user = users[i];
    }
}

static onlinePeer_t *Online_Peer(EOS_ProductUserId user, NETSOURCE source) {
    if ((!online.lobby[0] && !online.rejoining && !online.probing) || !user || user == online.user) return NULL;
    if (source == NS_SERVER && !online.hosting) return NULL;
    if (source == NS_CLIENT && (online.hosting || user != online.owner)) return NULL;
    for (uint32_t i = 0; i < online.num_peers; i++) if (online.peers[i].user == user) return &online.peers[i];
    return NULL;
}

/* A permanent host loss must clear the guest room even before engine sign-on. */
static void EOS_CALL Online_ConnectionClosed(EOS_P2P_OnRemoteConnectionClosedInfo const *info) {
    if (info->LocalUserId != online.user || !info->SocketId ||
        strcmp(info->SocketId->SocketName, online.socket.SocketName) ||
        info->Reason == EOS_CCR_ClosedByLocalUser) return;
    onlinePeer_t *peer = Online_Peer(info->RemoteUserId, online.hosting ? NS_SERVER : NS_CLIENT);
    if (!peer) return;
    fprintf(stderr, "EOS peer connection closed (reason %d)\n", info->Reason);
    for (int i = 0; i < 2; i++) Online_ClearAssembly(&peer->assembly[i]);
    peer->network_type = EOS_NCT_NoConnection;
    peer->closed = true;
    if (online.probing) { /* the kept game's host ended it or holds this player no more: the list stays as it is */
        Online_EndProbe();
        return;
    }
    if (!online.hosting) {
        Online_Leave();
        snprintf(online.status, sizeof(online.status), "Connection to the Internet host has closed.");
    }
}

/* Keep the actual path observable so forcing relays can be verified, not assumed. */
static void EOS_CALL Online_ConnectionEstablished(EOS_P2P_OnPeerConnectionEstablishedInfo const *info) {
    if (info->LocalUserId != online.user || !info->SocketId ||
        strcmp(info->SocketId->SocketName, online.socket.SocketName)) return;
    onlinePeer_t *peer = Online_Peer(info->RemoteUserId, online.hosting ? NS_SERVER : NS_CLIENT);
    if (!peer) return;
    peer->network_type = info->NetworkType;
    peer->closed = false;
    /* A guest's lobby shows Online_Status (game_setup.c): it says how this player reaches the host. */
    if (!online.hosting)
        snprintf(online.status, sizeof(online.status), "Connected to the host (%s connection).",
                 info->NetworkType == EOS_NCT_RelayedConnection ? "relayed" : "direct");
    fprintf(stderr, "EOS peer connection %s: %s\n",
        info->ConnectionType == EOS_CET_Reconnection ? "reestablished" : "established",
        info->NetworkType == EOS_NCT_RelayedConnection ? "relay" :
        info->NetworkType == EOS_NCT_DirectConnection ? "direct" : "unknown network type");
}

static void EOS_CALL Online_Request(EOS_P2P_OnIncomingConnectionRequestInfo const *info) {
    if (strcmp(info->SocketId->SocketName, online.socket.SocketName)) return;
    Online_UpdateMembers();
    if (!Online_Peer(info->RemoteUserId, online.hosting ? NS_SERVER : NS_CLIENT)) {
        fprintf(stderr, "EOS rejected a P2P request from outside the active lobby\n"); return;
    }
    EOS_P2P_AcceptConnectionOptions options = {
        .ApiVersion = EOS_P2P_ACCEPTCONNECTION_API_LATEST, .LocalUserId = online.user,
        .RemoteUserId = info->RemoteUserId, .SocketId = &online.socket
    };
    Online_Result("accept peer", EOS_P2P_AcceptConnection(online.p2p, &options));
}

/* Successful late departures must not erase an earlier cleanup failure. */
static void Online_Departed(cstring_t operation, EOS_EResult result) {
    if (online.leave_pending) online.leave_pending--;
    if (result == EOS_NotFound) {
        /* Closure notifications can race our leave request. Absence completes cleanup. */
        fprintf(stderr, "EOS %s: lobby already absent\n", operation);
    } else if (!Online_Result(operation, result)) online.departure_failed = true;
}

static void EOS_CALL Online_Left(EOS_Lobby_LeaveLobbyCallbackInfo const *info) {
    Online_Departed("leave lobby", info->ResultCode);
}

static void EOS_CALL Online_Destroyed(EOS_Lobby_DestroyLobbyCallbackInfo const *info) {
    Online_Departed("destroy lobby", info->ResultCode);
}

static void Online_Depart(cstring_t lobby, bool host, void *context) {
    if (!online.leave_pending) online.departure_failed = false;
    online.leave_pending++;
    if (host) {
        EOS_Lobby_DestroyLobbyOptions options = {
            .ApiVersion = EOS_LOBBY_DESTROYLOBBY_API_LATEST, .LocalUserId = online.user, .LobbyId = lobby
        };
        EOS_Lobby_DestroyLobby(online.lobbies, &options, context, Online_Destroyed);
    } else {
        EOS_Lobby_LeaveLobbyOptions options = {
            .ApiVersion = EOS_LOBBY_LEAVELOBBY_API_LATEST, .LocalUserId = online.user, .LobbyId = lobby
        };
        EOS_Lobby_LeaveLobby(online.lobbies, &options, context, Online_Left);
    }
}

void Online_Leave(void) {
    online.epoch++;
    if (online.platform && online.user) {
        EOS_P2P_CloseConnectionsOptions close = {
            .ApiVersion = EOS_P2P_CLOSECONNECTIONS_API_LATEST, .LocalUserId = online.user, .SocketId = &online.socket
        };
        Online_Result("close lobby connections", EOS_P2P_CloseConnections(online.p2p, &close));
        if (online.lobby[0]) {
            Online_Depart(online.lobby, online.hosting, Online_Context());
        }
    }
    online.lobby[0] = 0; online.owner = NULL;
    online.hosting = online.connecting = online.enabled = online.rejoining = online.probing = false;
    /* Outstanding callbacks retain their busy flags until cancellation cleanup completes. */
    online.search_pending = online.host_dirty = online.published = online.searched = false;
    Online_ClearPeers(); Online_ClearGames();
    snprintf(online.status, sizeof(online.status), "Disconnected from Internet games.");
}

static void EOS_CALL Online_MemberChanged(EOS_Lobby_LobbyMemberStatusReceivedCallbackInfo const *info) {
    if (!online.lobby[0] || strcmp(info->LobbyId, online.lobby)) return;
    if (info->CurrentStatus == EOS_LMS_CLOSED ||
        (info->TargetUserId == online.user && info->CurrentStatus != EOS_LMS_JOINED) ||
        (info->TargetUserId == online.owner && info->CurrentStatus != EOS_LMS_JOINED)) {
        Online_Leave();
        snprintf(online.status, sizeof(online.status), "The Internet game has closed.");
        return;
    }
    Online_UpdateMembers();
}

static void EOS_CALL Online_LobbyChanged(EOS_Lobby_LobbyUpdateReceivedCallbackInfo const *info) {
    if (online.lobby[0] && !strcmp(info->LobbyId, online.lobby)) Online_UpdateMembers();
}

static void EOS_CALL Online_Expired(EOS_Connect_AuthExpirationCallbackInfo const *info) { (void)info; Online_Login(); }
static void EOS_CALL Online_LoginStatus(EOS_Connect_LoginStatusChangedCallbackInfo const *info) {
    if (info->CurrentStatus == EOS_LS_LoggedIn) return;
    online.ready = false; Online_Leave();
    snprintf(online.status, sizeof(online.status), "EOS guest login expired. Reconnect to Internet games.");
}

static void Online_LoggedIn(EOS_ProductUserId user) {
    online.authenticating = false; online.ready = true; online.user = user;
    if (online.established_notify == EOS_INVALID_NOTIFICATIONID) {
        EOS_P2P_AddNotifyPeerConnectionEstablishedOptions established = {
            .ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONESTABLISHED_API_LATEST,
            .LocalUserId = user, .SocketId = &online.socket
        };
        online.established_notify = EOS_P2P_AddNotifyPeerConnectionEstablished(online.p2p, &established, NULL, Online_ConnectionEstablished);
    }
    if (online.closed_notify == EOS_INVALID_NOTIFICATIONID) {
        EOS_P2P_AddNotifyPeerConnectionClosedOptions closed = {
            .ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONCLOSED_API_LATEST,
            .LocalUserId = user, .SocketId = &online.socket
        };
        online.closed_notify = EOS_P2P_AddNotifyPeerConnectionClosed(online.p2p, &closed, NULL, Online_ConnectionClosed);
    }
    if (online.request_notify == EOS_INVALID_NOTIFICATIONID) {
        EOS_P2P_AddNotifyPeerConnectionRequestOptions request = {
            .ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONREQUEST_API_LATEST,
            .LocalUserId = user, .SocketId = &online.socket
        };
        online.request_notify = EOS_P2P_AddNotifyPeerConnectionRequest(online.p2p, &request, NULL, Online_Request);
    }
    if (!online.request_notify || !online.established_notify || !online.closed_notify) {
        online.ready = false;
        snprintf(online.status, sizeof(online.status), "EOS connection notification registration failed.");
        fprintf(stderr, "%s\n", online.status); return;
    }
    snprintf(online.status, sizeof(online.status), "Connected to Internet games.");
}

static void EOS_CALL Online_UserCreated(EOS_Connect_CreateUserCallbackInfo const *info) {
    if (!Online_Result("create guest", info->ResultCode)) { online.authenticating = false; return; }
    Online_LoggedIn(info->LocalUserId);
}
static void EOS_CALL Online_LoginComplete(EOS_Connect_LoginCallbackInfo const *info) {
    if (info->ResultCode == EOS_InvalidUser) {
        EOS_Connect_CreateUserOptions options = {
            .ApiVersion = EOS_CONNECT_CREATEUSER_API_LATEST, .ContinuanceToken = info->ContinuanceToken
        };
        EOS_Connect_CreateUser(online.connect, &options, NULL, Online_UserCreated); return;
    }
    if (!Online_Result("guest login", info->ResultCode)) { online.authenticating = false; return; }
    Online_LoggedIn(info->LocalUserId);
}
static void Online_Login(void) {
    if (online.authenticating) return;
    online.authenticating = true;
    EOS_Connect_Credentials credentials = {
        .ApiVersion = EOS_CONNECT_CREDENTIALS_API_LATEST, .Type = EOS_ECT_DEVICEID_ACCESS_TOKEN
    };
    char name[EOS_CONNECT_USERLOGININFO_DISPLAYNAME_MAX_LENGTH + 1];
    snprintf(name, sizeof(name), "%s", Cvar_String("name", "Player"));
    if (!name[0]) snprintf(name, sizeof(name), "Player");
    EOS_Connect_UserLoginInfo user = {
        .ApiVersion = EOS_CONNECT_USERLOGININFO_API_LATEST, .DisplayName = name
    };
    EOS_Connect_LoginOptions options = {
        .ApiVersion = EOS_CONNECT_LOGIN_API_LATEST, .Credentials = &credentials, .UserLoginInfo = &user
    };
    EOS_Connect_Login(online.connect, &options, NULL, Online_LoginComplete);
}
static void EOS_CALL Online_DeviceCreated(EOS_Connect_CreateDeviceIdCallbackInfo const *info) {
    online.authenticating = false;
    if (info->ResultCode != EOS_DuplicateNotAllowed && !Online_Result("create Device ID", info->ResultCode)) return;
    Online_Login();
}

/* Config never enters the cvar registry, command-line diagnostics or Git. */
static bool Online_ReadConfig(char values[5][129]) {
    static char const *keys[] = { "OWW_EOS_PRODUCT_ID", "OWW_EOS_SANDBOX_ID",
        "OWW_EOS_DEPLOYMENT_ID", "OWW_EOS_CLIENT_ID", "OWW_EOS_CLIENT_SECRET" };
    PATHSTR path; char line[512];
    FS_UserPath("eos.cfg", path, sizeof(path));
    cstring_t override = getenv("OWW_EOS_CONFIG");
    FILE *file = fopen(override && *override ? override : path, "r");
    if (!file && (!override || !*override)) {
        snprintf(path, sizeof(path), "%s/%s/eos.cfg", FS_BasePath(), BZ_GAME);
        file = fopen(path, "r");
    }
    if (file) {
        while (fgets(line, sizeof(line), file)) {
            char *equals = strchr(line, '='); if (!equals || line[0] == '#') continue;
            *equals++ = 0; equals[strcspn(equals, "\r\n")] = 0;
            for (int i = 0; i < 5; i++) if (!strcmp(line, keys[i])) {
                if (strlen(equals) >= 129) {
                    snprintf(online.status, sizeof(online.status), "EOS configuration value for %s is too long.", keys[i]);
                    fprintf(stderr, "%s\n", online.status); fclose(file); return false;
                }
                snprintf(values[i], 129, "%s", equals);
            }
        }
        fclose(file);
    }
    for (int i = 0; i < 5; i++) {
        cstring_t env = getenv(keys[i]);
        if (env && *env) {
            if (strlen(env) >= 129) {
                snprintf(online.status, sizeof(online.status), "EOS environment value for %s is too long.", keys[i]);
                fprintf(stderr, "%s\n", online.status); return false;
            }
            snprintf(values[i], 129, "%s", env);
        }
        if (!values[i][0]) {
            snprintf(online.status, sizeof(online.status), "Internet service configuration is incomplete.");
            fprintf(stderr, "EOS setup is missing %s\n", keys[i]); return false;
        }
    }
    return true;
}

bool Online_Begin(void) {
    online.enabled = true;
    online.num_crcs = 0; /* maps may have been added or replaced since the last visit */
    if (online.platform) {
        if (!online.ready && !online.authenticating) Online_Login();
        return true;
    }
    char config[5][129] = {{0}};
    if (!Online_ReadConfig(config)) return false;
    EOS_InitializeOptions init = { .ApiVersion = EOS_INITIALIZE_API_LATEST,
        .ProductName = "Open Work Work", .ProductVersion = BZ_XSTR(BZ_PROTOCOL_VERSION) };
    if (!Online_Result("initialize", EOS_Initialize(&init))) return false;
    online.initialized = true;
    EOS_Platform_Options platform = { .ApiVersion = EOS_PLATFORM_OPTIONS_API_LATEST,
        .ProductId = config[0], .SandboxId = config[1], .DeploymentId = config[2],
        .ClientCredentials = { .ClientId = config[3], .ClientSecret = config[4] },
        .Flags = EOS_PF_DISABLE_OVERLAY, .TickBudgetInMilliseconds = 2 };
    online.platform = EOS_Platform_Create(&platform);
    memset(config, 0, sizeof(config));
    if (!online.platform) {
        snprintf(online.status, sizeof(online.status), "EOS platform creation failed.");
        fprintf(stderr, "%s\n", online.status); EOS_Shutdown(); online.initialized = false; return false;
    }
    online.connect = EOS_Platform_GetConnectInterface(online.platform);
    online.lobbies = EOS_Platform_GetLobbyInterface(online.platform);
    online.p2p = EOS_Platform_GetP2PInterface(online.platform);
    EOS_P2P_SetRelayControlOptions relay = {
        .ApiVersion = EOS_P2P_SETRELAYCONTROL_API_LATEST,
        .RelayControl = Cvar_Integer("online_force_relay", 0) ? EOS_RC_ForceRelays : EOS_RC_AllowRelays
    };
    if (!Online_Result("configure relay policy", EOS_P2P_SetRelayControl(online.p2p, &relay))) {
        Online_Shutdown();
        snprintf(online.status, sizeof(online.status), "Internet relay policy could not be configured.");
        return false;
    }
    online.socket.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
    snprintf(online.socket.SocketName, sizeof(online.socket.SocketName), "OpenWorkWork");
    EOS_P2P_SetPacketQueueSizeOptions queues = {
        .ApiVersion = EOS_P2P_SETPACKETQUEUESIZE_API_LATEST,
        .IncomingPacketQueueMaxSizeBytes = 8 * 1024 * 1024, .OutgoingPacketQueueMaxSizeBytes = 8 * 1024 * 1024
    };
    if (!Online_Result("configure packet queues", EOS_P2P_SetPacketQueueSize(online.p2p, &queues))) {
        Online_Shutdown();
        snprintf(online.status, sizeof(online.status), "Internet packet queues could not be configured.");
        return false;
    }
    EOS_Lobby_AddNotifyLobbyMemberStatusReceivedOptions members = { .ApiVersion = EOS_LOBBY_ADDNOTIFYLOBBYMEMBERSTATUSRECEIVED_API_LATEST };
    EOS_Lobby_AddNotifyLobbyUpdateReceivedOptions updates = { .ApiVersion = EOS_LOBBY_ADDNOTIFYLOBBYUPDATERECEIVED_API_LATEST };
    EOS_Connect_AddNotifyAuthExpirationOptions expiration = { .ApiVersion = EOS_CONNECT_ADDNOTIFYAUTHEXPIRATION_API_LATEST };
    EOS_Connect_AddNotifyLoginStatusChangedOptions login = { .ApiVersion = EOS_CONNECT_ADDNOTIFYLOGINSTATUSCHANGED_API_LATEST };
    online.member_notify = EOS_Lobby_AddNotifyLobbyMemberStatusReceived(online.lobbies, &members, NULL, Online_MemberChanged);
    online.update_notify = EOS_Lobby_AddNotifyLobbyUpdateReceived(online.lobbies, &updates, NULL, Online_LobbyChanged);
    online.expiration_notify = EOS_Connect_AddNotifyAuthExpiration(online.connect, &expiration, NULL, Online_Expired);
    online.login_notify = EOS_Connect_AddNotifyLoginStatusChanged(online.connect, &login, NULL, Online_LoginStatus);
    if (!online.member_notify || !online.update_notify || !online.expiration_notify || !online.login_notify) {
        fprintf(stderr, "EOS notification registration failed\n"); Online_Shutdown();
        snprintf(online.status, sizeof(online.status), "Internet service notifications could not be initialized.");
        return false;
    }
    snprintf(online.bucket, sizeof(online.bucket), "%s-%d-%d", BZ_GAME, BZ_PROTOCOL_VERSION, Cvar_Integer("fs_expansion", 0));
    snprintf(online.status, sizeof(online.status), "Signing in to Internet games...");
    EOS_Connect_CreateDeviceIdOptions device = { .ApiVersion = EOS_CONNECT_CREATEDEVICEID_API_LATEST, .DeviceModel = "Open Work Work Desktop" };
    online.authenticating = true;
    EOS_Connect_CreateDeviceId(online.connect, &device, NULL, Online_DeviceCreated);
    return true;
}

/* One online_attributes row from a found lobby into its game. A missing optional row (a host from before it existed)
 * is not an error and is not logged; a missing required row or a malformed value is. */
static bool Online_ReadAttribute(EOS_HLobbyDetails details, onlineAttribute_t const *row, onlineGame_t *game) {
    EOS_Lobby_Attribute *attribute = NULL;
    EOS_LobbyDetails_CopyAttributeByKeyOptions options = {
        .ApiVersion = EOS_LOBBYDETAILS_COPYATTRIBUTEBYKEY_API_LATEST, .AttrKey = row->key
    };
    EOS_EResult result = EOS_LobbyDetails_CopyAttributeByKey(details, &options, &attribute);
    if (result != EOS_Success) {
        if (row->required) fprintf(stderr, "EOS lobby missing attribute '%s': %s\n", row->key, EOS_EResult_ToString(result));
        return !row->required;
    }
    EOS_Lobby_AttributeData const *data = attribute->Data;
    bool const valid = data && Online_SetAttribute(game, row, data->ValueType == EOS_AT_STRING ? data->Value.AsUtf8 : NULL, data->ValueType == EOS_AT_INT64 ? data->Value.AsInt64 : -1);
    if (!valid) fprintf(stderr, "EOS invalid lobby attribute '%s'\n", row->key);
    EOS_Lobby_Attribute_Release(attribute);
    return valid || !row->required;
}

/* What Online_Join will do about the listed game's map (Online_CheckMap's verdict), for the game list. Each path is
 * read once per visit (Online_Begin) or rescan (Online_Refresh): the automatic refresh would otherwise read every
 * listed map, megabytes each, every time. Joining reads the map again (Online_CheckMap). */
static onlineMap_t Online_MapState(cstring_t map, uint32_t crc) {
    onlineMapCRC_t *entry = NULL;
    for (uint32_t i = 0; i < online.num_crcs && !entry; i++)
        if (!strcmp(online.crcs[i].path, map)) entry = &online.crcs[i];
    if (!entry) {
        /* a full cache starts over: the next searches read their maps again */
        if (online.num_crcs >= ONLINE_MAX_GAMES) online.num_crcs = 0;
        entry = &online.crcs[online.num_crcs++];
        snprintf(entry->path, sizeof(entry->path), "%s", map);
        entry->present = Online_MapCrc(map, &entry->crc);
    }
    return Online_MapVerdict(map, entry->present, entry->crc, crc);
}

static void EOS_CALL Online_Found(EOS_LobbySearch_FindCallbackInfo const *info) {
    online.operation_pending = false;
    if (!Online_Current(info->ClientData)) return;
    if (!Online_Result("search games", info->ResultCode)) return;
    Online_ClearGames();
    EOS_LobbySearch_GetSearchResultCountOptions count = { .ApiVersion = EOS_LOBBYSEARCH_GETSEARCHRESULTCOUNT_API_LATEST };
    uint32_t num = MIN(EOS_LobbySearch_GetSearchResultCount(online.search, &count), ONLINE_MAX_GAMES);
    for (uint32_t i = 0; i < num; i++) {
        EOS_HLobbyDetails details = NULL;
        EOS_LobbySearch_CopySearchResultByIndexOptions item = {
            .ApiVersion = EOS_LOBBYSEARCH_COPYSEARCHRESULTBYINDEX_API_LATEST, .LobbyIndex = i
        };
        if (!Online_Result("read search result", EOS_LobbySearch_CopySearchResultByIndex(online.search, &item, &details))) continue;
        EOS_LobbyDetails_Info *lobby = NULL;
        EOS_LobbyDetails_CopyInfoOptions options = { .ApiVersion = EOS_LOBBYDETAILS_COPYINFO_API_LATEST };
        if (!Online_Result("read game", EOS_LobbyDetails_CopyInfo(details, &options, &lobby))) { EOS_LobbyDetails_Release(details); continue; }
        onlineResult_t result = { .details = details };
        int32_t len = sizeof(result.game.address) - 4;
        snprintf(result.game.address, sizeof(result.game.address), "eos:");
        /* The service filters full rooms out unless the search asked for them (Online_Search); check it anyway. */
        bool valid = lobby->BucketId && !strcmp(lobby->BucketId, online.bucket) &&
            (lobby->AvailableSlots || online.search_full) &&
            lobby->PermissionLevel == EOS_LPL_PUBLICADVERTISED &&
            EOS_ProductUserId_ToString(lobby->LobbyOwnerUserId, result.game.address + 4, &len) == EOS_Success;
        for (onlineAttribute_t const *row = online_attributes; valid && row->key; row++)
            valid = Online_ReadAttribute(details, row, &result.game);
        result.game.maxPlayers = lobby->MaxMembers;
        if (valid) {
            result.game.map = Online_MapState(result.game.mapname, result.game.crc);
            online.games[online.num_games++] = result;
        } else { fprintf(stderr, "EOS ignored incompatible or malformed lobby\n"); EOS_LobbyDetails_Release(details); }
        EOS_LobbyDetails_Info_Release(lobby);
    }
    online.searched = true;
    snprintf(online.status, sizeof(online.status), online.num_games ? "%u Internet games found." :
             "No Internet games are open right now. Create one, or refresh later.", online.num_games);
}

/* Ask for a new search; the menu calls it on entry, on Refresh, on a filter change and on its timer. */
void Online_Refresh(bool full, bool rescan) {
    if (!online.enabled) return;
    online.search_pending = true; online.search_full = full;
    if (rescan) online.num_crcs = 0;
}
static void Online_Search(void) {
    if (online.search) EOS_LobbySearch_Release(online.search);
    online.search = NULL;
    EOS_Lobby_CreateLobbySearchOptions create = { .ApiVersion = EOS_LOBBY_CREATELOBBYSEARCH_API_LATEST, .MaxResults = ONLINE_MAX_GAMES };
    if (!Online_Result("create search", EOS_Lobby_CreateLobbySearch(online.lobbies, &create, &online.search))) return;
    EOS_Lobby_AttributeData data = { .ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST,
        .Key = EOS_LOBBY_SEARCH_BUCKET_ID, .ValueType = EOS_AT_STRING, .Value.AsUtf8 = online.bucket };
    EOS_LobbySearch_SetParameterOptions parameter = {
        .ApiVersion = EOS_LOBBYSEARCH_SETPARAMETER_API_LATEST, .Parameter = &data, .ComparisonOp = EOS_CO_EQUAL
    };
    if (!Online_Result("filter search", EOS_LobbySearch_SetParameter(online.search, &parameter))) return;
    /* Rooms with a free slot are what a player can join; the service filters them so the 64 results are joinable. */
    EOS_Lobby_AttributeData slots = { .ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST,
        .Key = EOS_LOBBY_SEARCH_MINSLOTSAVAILABLE, .ValueType = EOS_AT_INT64, .Value.AsInt64 = 1 };
    EOS_LobbySearch_SetParameterOptions open = {
        .ApiVersion = EOS_LOBBYSEARCH_SETPARAMETER_API_LATEST, .Parameter = &slots, .ComparisonOp = EOS_CO_GREATERTHANOREQUAL
    };
    if (!online.search_full && !Online_Result("filter open games", EOS_LobbySearch_SetParameter(online.search, &open))) return;
    EOS_LobbySearch_FindOptions find = { .ApiVersion = EOS_LOBBYSEARCH_FIND_API_LATEST, .LocalUserId = online.user };
    online.operation_pending = true; online.searched = false;
    snprintf(online.status, sizeof(online.status), "Searching Internet games...");
    EOS_LobbySearch_Find(online.search, &find, Online_Context(), Online_Found);
}

static void EOS_CALL Online_Joined(EOS_Lobby_JoinLobbyCallbackInfo const *info) {
    online.operation_pending = false;
    if (!Online_Current(info->ClientData)) {
        if (info->ResultCode == EOS_Success) Online_Depart(info->LobbyId, false, NULL);
        return;
    }
    online.operation_pending = false;
    if (!Online_Result("join game", info->ResultCode)) return;
    snprintf(online.lobby, sizeof(online.lobby), "%s", info->LobbyId);
    Online_UpdateMembers(); online.connecting = true;
    snprintf(online.status, sizeof(online.status), "Connecting to game host...");
}

void Online_Join(uint32_t index) {
    if (!online.ready || online.operation_pending || online.leave_pending || online.lobby[0] || index >= online.num_games) return;
    onlineResult_t *game = &online.games[index];
    /* A guest without the map joins and downloads it from the host (cl_mapxfer.c), as on LAN; the host's Start waits
     * for its "mapready". A missing map used to refuse the join ("The game map is not installed."). */
    onlineMap_t const map = Online_CheckMap(game->game.mapname, game->game.crc);
    if (map == ONLINE_MAP_DIFFERENT || map == ONLINE_MAP_UNSAFE) {
        snprintf(online.status, sizeof(online.status), map == ONLINE_MAP_DIFFERENT ?
                 "The installed map differs from the host's map." : "The host's map cannot be downloaded.");
        fprintf(stderr, "EOS %s (%s)\n", online.status, game->game.mapname); return;
    }
    if (!game->details) return; /* online_fixture's rooms have no lobby handle to join */
    Online_EndProbe(); /* the room's members replace the rejoin row's host */
    if (map == ONLINE_MAP_MISSING) fprintf(stderr, "EOS joining without %s; it downloads from the host\n", game->game.mapname);
    EOS_LobbyDetails_Info *info = NULL;
    EOS_LobbyDetails_CopyInfoOptions copy = { .ApiVersion = EOS_LOBBYDETAILS_COPYINFO_API_LATEST };
    if (!Online_Result("read host", EOS_LobbyDetails_CopyInfo(game->details, &copy, &info))) return;
    online.owner = info->LobbyOwnerUserId; EOS_LobbyDetails_Info_Release(info);
    EOS_Lobby_JoinLobbyOptions options = { .ApiVersion = EOS_LOBBY_JOINLOBBY_API_LATEST,
        .LocalUserId = online.user, .LobbyDetailsHandle = game->details };
    online.operation_pending = true;
    EOS_Lobby_JoinLobby(online.lobbies, &options, Online_Context(), Online_Joined);
}

static void EOS_CALL Online_HostUpdated(EOS_Lobby_UpdateLobbyCallbackInfo const *info) {
    online.updating = false;
    if (!Online_Current(info->ClientData)) return;
    if (!Online_Result("publish game", info->ResultCode)) { online.host_dirty = true; online.update_retry = 5000; return; }
    online.published = true;
    snprintf(online.status, sizeof(online.status), !online.admission_closed ? "Hosting an Internet game." :
             online.hosted.observe ? "Internet game in progress, listed for observers." : "Internet game in progress.");
}

static bool Online_AddAttribute(EOS_HLobbyModification modification, cstring_t key, cstring_t text, uint32_t value) {
    EOS_Lobby_AttributeData data = { .ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST, .Key = key,
        .ValueType = text ? EOS_AT_STRING : EOS_AT_INT64 };
    if (text) data.Value.AsUtf8 = text; else data.Value.AsInt64 = value;
    EOS_LobbyModification_AddAttributeOptions options = { .ApiVersion = EOS_LOBBYMODIFICATION_ADDATTRIBUTE_API_LATEST,
        .Attribute = &data, .Visibility = EOS_LAT_PUBLIC };
    return Online_Result("set game attribute", EOS_LobbyModification_AddAttribute(modification, &options));
}

static void Online_UpdateHost(void) {
    EOS_HLobbyModification modification = NULL;
    EOS_Lobby_UpdateLobbyModificationOptions create = {
        .ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST, .LobbyId = online.lobby, .LocalUserId = online.user
    };
    if (!Online_Result("edit game", EOS_Lobby_UpdateLobbyModification(online.lobbies, &create, &modification))) return;
    onlineAdmission_t const admission = Online_Admission(&online.hosted, online.admission_closed);
    EOS_LobbyModification_SetPermissionLevelOptions permission = {
        .ApiVersion = EOS_LOBBYMODIFICATION_SETPERMISSIONLEVEL_API_LATEST,
        .PermissionLevel = admission.advertised ? EOS_LPL_PUBLICADVERTISED : EOS_LPL_INVITEONLY
    };
    EOS_LobbyModification_SetMaxMembersOptions members = { .ApiVersion = EOS_LOBBYMODIFICATION_SETMAXMEMBERS_API_LATEST,
        .MaxMembers = admission.members };
    bool valid = Online_Result("set admission", EOS_LobbyModification_SetPermissionLevel(modification, &permission)) &&
        Online_Result("set member limit", EOS_LobbyModification_SetMaxMembers(modification, &members));
    for (onlineAttribute_t const *row = online_attributes; valid && row->key; row++) {
        uint8_t const *field = (uint8_t const *)&online.hosted + row->offset;
        /* an optional text without a value ("game" in a lobby) is not published: the service is not asked to keep an
         * empty string, and a search reads the missing row as empty */
        if (row->type == BZ_FIELD_CHAR_ARRAY && !row->required && !*field) continue;
        valid = Online_AddAttribute(modification, row->key, row->type == BZ_FIELD_CHAR_ARRAY ? (cstring_t)field : NULL, row->type == BZ_FIELD_U32 ? *(uint32_t const *)field : 0);
    }
    if (valid) {
        EOS_Lobby_UpdateLobbyOptions update = { .ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST, .LobbyModificationHandle = modification };
        online.updating = true; online.host_dirty = false;
        EOS_Lobby_UpdateLobby(online.lobbies, &update, Online_Context(), Online_HostUpdated);
    } else online.update_retry = 5000;
    EOS_LobbyModification_Release(modification);
}

static void EOS_CALL Online_Created(EOS_Lobby_CreateLobbyCallbackInfo const *info) {
    online.operation_pending = false;
    if (!Online_Current(info->ClientData)) {
        if (info->ResultCode == EOS_Success) Online_Depart(info->LobbyId, true, NULL);
        return;
    }
    online.operation_pending = false;
    if (!Online_Result("create game", info->ResultCode)) {
        online.hosting = false; online.update_retry = 5000; return;
    }
    snprintf(online.lobby, sizeof(online.lobby), "%s", info->LobbyId);
    online.hosted.created = (uint32_t)time(NULL); /* the browser shows each game's age from it */
    online.owner = online.user; Online_UpdateMembers(); online.host_dirty = true;
}

void Online_Host(cstring_t map, cstring_t name, uint32_t players, uint32_t slots, uint32_t speed) {
    if (!online.enabled || !online.ready ||
        (!online.hosting && (online.operation_pending || online.updating || online.update_retry)) || online.leave_pending) return;
    if (!map || strlen(map) >= sizeof(online.hosted.mapname) || !slots || slots > ONLINE_MAX_MEMBERS) {
        /* the server's path is a PATHSTR, which mapname holds whole, so a player can only meet the slot count */
        snprintf(online.status, sizeof(online.status), "An Internet game needs 1 to %u open or human slots, not %u.",
                 ONLINE_MAX_MEMBERS, slots);
        fprintf(stderr, "EOS cannot list '%s' with %u slots\n", map ? map : "", slots); online.update_retry = 5000; return;
    }
    if (!online.hosting) {
        uint32_t crc;
        if (online.lobby[0]) return;
        Online_EndProbe(); /* a host's peers are its room's members */
        /* the lobby's "crc", read as the guest's check and mapready read it */
        if (!Online_MapCrc(map, &crc)) {
            snprintf(online.status, sizeof(online.status), "The game map is not installed.");
            fprintf(stderr, "EOS cannot read map '%s'\n", map); online.update_retry = 5000; return;
        }
        online.hosting = true; online.admission_closed = false;
        online.hosted = (onlineGame_t){ .crc = crc }; /* a new room: its creation time comes with Online_Created */
    } else if (strcmp(online.hosted.mapname, map)) {
        snprintf(online.status, sizeof(online.status), "Leave the Internet lobby before changing maps.");
        fprintf(stderr, "%s\n", online.status); return;
    }
    onlineGame_t next = { .players = players, .slots = slots, .maxPlayers = slots, .speed = speed,
        .crc = online.hosted.crc, .created = online.hosted.created };
    snprintf(next.hostname, sizeof(next.hostname), "%s", name ? name : "Internet Game");
    snprintf(next.mapname, sizeof(next.mapname), "%s", map);
    snprintf(next.host, sizeof(next.host), "%s", Cvar_String("name", "Player")[0] ? Cvar_String("name", "Player") : "Player");
    if (memcmp(&next, &online.hosted, sizeof(next))) { online.hosted = next; online.host_dirty = true; }
    if (!online.lobby[0] && !online.operation_pending) {
        EOS_Lobby_CreateLobbyOptions create = { .ApiVersion = EOS_LOBBY_CREATELOBBY_API_LATEST,
            .LocalUserId = online.user, .MaxLobbyMembers = slots, .PermissionLevel = EOS_LPL_INVITEONLY,
            .BucketId = online.bucket, .bDisableHostMigration = EOS_TRUE, .bAllowInvites = EOS_FALSE };
        online.operation_pending = true;
        snprintf(online.status, sizeof(online.status), "Creating Internet game...");
        EOS_Lobby_CreateLobby(online.lobbies, &create, Online_Context(), Online_Created);
    }
}

void Online_CloseAdmission(void) {
    if (online.hosting) { online.admission_closed = true; online.host_dirty = true; }
}

/* Host of a running game (SV_ObserveAdvertise, each frame): its id while it takes a late observer, NULL otherwise.
 * Only a change edits the room, which Online_Admission then lists or hides (issue #1260). */
void Online_Watch(cstring_t game) {
    uint32_t const observe = game && game[0];
    if (!online.hosting || !online.admission_closed ||
        (observe == online.hosted.observe && !strcmp(online.hosted.game, observe ? game : ""))) return;
    snprintf(online.hosted.game, sizeof(online.hosted.game), "%s", observe ? game : "");
    online.hosted.observe = observe, online.host_dirty = true;
}

/* Host: a crashed guest leaves the room, and the room is private once the game started, so the server holds each
 * player of the running game here while its slot waits (SV_RejoinBegin) and releases it when the slot is given up.
 * A released peer that is no longer a room member goes as any departed member does. */
void Online_HoldPeer(netadr_t const *address, bool hold) {
    if (!online.hosting || !address || address->type != NA_EOS) return;
    EOS_ProductUserId const user = EOS_ProductUserId_FromString(address->peer);
    onlinePeer_t *peer = Online_Peer(user, NS_SERVER);
    if (!peer && hold && user && user != online.user && online.num_peers < ONLINE_MAX_MEMBERS) {
        peer = &online.peers[online.num_peers++];
        peer->user = user;
    }
    if (!peer) {
        if (hold) fprintf(stderr, "EOS cannot hold the connection of player %s\n", address->peer);
        return;
    }
    peer->held = hold;
    if (!hold) Online_UpdateMembers();
}

/* Guest: back to the host of its running game by the host's Product User ID alone, without a room; the host admits
 * this player's held ID, and EOS P2P takes a direct or a relayed path as it does in a room. Online_Leave ends it. */
bool Online_Rejoin(netadr_t const *host) {
    EOS_ProductUserId const owner = host && host->type == NA_EOS ? EOS_ProductUserId_FromString(host->peer) : NULL;
    if (!Online_Ready() || online.operation_pending || online.leave_pending || online.lobby[0] || online.hosting ||
        !owner) {
        snprintf(online.status, sizeof(online.status), "Sign in to Internet games, outside a room, to rejoin.");
        fprintf(stderr, "EOS %s\n", online.status);
        return false;
    }
    Online_ClearPeers();
    online.owner = owner, online.peers[0].user = owner, online.num_peers = 1, online.rejoining = true;
    online.probing = false;
    snprintf(online.status, sizeof(online.status), "Rejoining the Internet game...");
    return true;
}

/* Guest outside any room: a P2P path to a kept game's host by its Product User ID, for the Internet list's "info"
 * (#1236). The host's transport admits only a player it holds (Online_HoldPeer), so an answer means the game runs and
 * still waits for this player. A room of its own (Online_Join, Online_Host) ends the path first (Online_EndProbe). */
bool Online_Probe(netadr_t const *host) {
    EOS_ProductUserId const owner = host && host->type == NA_EOS ? EOS_ProductUserId_FromString(host->peer) : NULL;
    if (!Online_Ready() || online.operation_pending || online.leave_pending || online.lobby[0] || online.hosting ||
        online.rejoining || !owner) return false;
    Online_ClearPeers();
    online.owner = owner, online.peers[0].user = owner, online.num_peers = 1, online.probing = true;
    return true;
}

static void Online_EndProbe(void) {
    if (!online.probing) return;
    EOS_P2P_CloseConnectionsOptions close = {
        .ApiVersion = EOS_P2P_CLOSECONNECTIONS_API_LATEST, .LocalUserId = online.user, .SocketId = &online.socket
    };
    Online_Result("close probe", EOS_P2P_CloseConnections(online.p2p, &close));
    Online_ClearPeers();
    online.probing = false, online.owner = NULL;
}

void Online_Send(NETSOURCE source, int length, void const *data, netadr_t const *to) {
    EOS_ProductUserId user = EOS_ProductUserId_FromString(to->peer);
    onlinePeer_t *peer = Online_Peer(user, source);
    if (!online.ready || !peer || peer->closed || length <= 0 || length > MAX_MSGLEN) {
        fprintf(stderr, "EOS rejected packet for inactive peer or invalid size\n"); return;
    }
    EOS_P2P_AcceptConnectionOptions accept = {
        .ApiVersion = EOS_P2P_ACCEPTCONNECTION_API_LATEST, .LocalUserId = online.user,
        .RemoteUserId = user, .SocketId = &online.socket
    };
    if (!Online_Result("request peer", EOS_P2P_AcceptConnection(online.p2p, &accept))) return;
    uint8_t *compressed = NULL;
    uint32_t const size_word = Online_PreparePayload(data, (uint32_t)length, &compressed);
    uint32_t const wire_len = size_word & ONLINE_SIZE_MASK;
    void const *payload = compressed ? compressed : data;
    uint32_t id = ++online.message_id;
    uint8_t fragment[ONLINE_FRAGMENT_SIZE];
    for (uint32_t offset = 0; offset < wire_len;) {
        uint32_t size = Online_WriteFragment(fragment, id, size_word, offset, payload);
        EOS_P2P_SendPacketOptions options = { .ApiVersion = EOS_P2P_SENDPACKET_API_LATEST,
            .LocalUserId = online.user, .RemoteUserId = user, .SocketId = &online.socket,
            .Channel = source == NS_CLIENT ? 0 : 1, .Data = fragment, .DataLengthBytes = size,
            .bAllowDelayedDelivery = EOS_TRUE, .Reliability = EOS_PR_ReliableOrdered,
            .bDisableAutoAcceptConnection = EOS_TRUE };
        if (!Online_Result("send packet", EOS_P2P_SendPacket(online.p2p, &options))) { free(compressed); return; }
        offset += size - ONLINE_FRAGMENT_HEADER;
    }
    free(compressed);
}

int Online_Receive(NETSOURCE source, netadr_t *from, sizeBuf_t *message) {
    if (!online.ready || (!online.lobby[0] && !online.rejoining && !online.probing)) return 0;
    uint8_t requested = source == NS_SERVER ? 0 : 1, channel, bytes[ONLINE_FRAGMENT_SIZE];
    EOS_P2P_ReceivePacketOptions options = { .ApiVersion = EOS_P2P_RECEIVEPACKET_API_LATEST,
        .LocalUserId = online.user, .MaxDataSizeBytes = sizeof(bytes), .RequestedChannel = &requested };
    while (online.receive_budget[source]) {
        online.receive_budget[source]--;
        EOS_ProductUserId user; EOS_P2P_SocketId socket; uint32_t length;
        EOS_EResult result = EOS_P2P_ReceivePacket(online.p2p, &options, &user, &socket, &channel, bytes, &length);
        if (result == EOS_NotFound) return 0;
        if (!Online_Result("receive packet", result)) return 0;
        onlinePeer_t *peer = Online_Peer(user, source);
        if (!peer || peer->closed || strcmp(socket.SocketName, online.socket.SocketName) || channel != requested) {
            fprintf(stderr, "EOS rejected packet from inactive peer/socket/channel\n"); continue;
        }
        int size = Online_ReadFragment(&peer->assembly[source], bytes, length, message);
        if (size < 0) { fprintf(stderr, "EOS rejected malformed packet fragment\n"); continue; }
        if (size) {
            memset(from, 0, sizeof(*from)); from->type = NA_EOS;
            int32_t capacity = sizeof(from->peer);
            if (!Online_Result("serialize peer", EOS_ProductUserId_ToString(user, from->peer, &capacity))) return 0;
            return size;
        }
    }
    return 0;
}

bool Online_TakeConnection(netadr_t *address) {
    if (!online.connecting || !online.lobby[0]) return false;
    online.connecting = false;
    memset(address, 0, sizeof(*address)); address->type = NA_EOS;
    int32_t size = sizeof(address->peer);
    return Online_Result("read host identity", EOS_ProductUserId_ToString(online.owner, address->peer, &size));
}

void Online_Frame(uint32_t msec) {
    if (!online.platform) return;
    online.receive_budget[NS_CLIENT] = online.receive_budget[NS_SERVER] = ONLINE_RECEIVE_BUDGET;
    EOS_Platform_Tick(online.platform);
    for (uint32_t i = 0; i < online.num_peers; i++) for (int j = 0; j < 2; j++) {
        onlineAssembly_t *assembly = &online.peers[i].assembly[j];
        if (!assembly->data) continue;
        assembly->age += MIN(msec, ONLINE_ASSEMBLY_TIMEOUT);
        if (assembly->age >= ONLINE_ASSEMBLY_TIMEOUT) {
            fprintf(stderr, "EOS expired an incomplete engine packet\n"); Online_ClearAssembly(assembly);
        }
    }
    online.update_retry = online.update_retry > msec ? online.update_retry - msec : 0;
    if (!online.ready || !online.enabled || online.leave_pending) return;
    if (online.search_pending && !online.operation_pending && !online.lobby[0]) {
        online.search_pending = false; Online_Search();
    }
    if (online.host_dirty && online.lobby[0] && !online.updating && !online.update_retry) Online_UpdateHost();
}

cstring_t Online_Status(void) { return online.status[0] ? online.status : "Connect to Internet games."; }
bool Online_Ready(void) { return online.enabled && online.ready; }
bool Online_IsHost(void) { return online.hosting; }
bool Online_HostReady(void) {
    return Online_Ready() && online.hosting && online.published && !online.host_dirty &&
        !online.updating && !online.admission_closed;
}
bool Online_InLobby(void) { return online.lobby[0] || online.operation_pending || online.rejoining; }
bool Online_ConnectionLost(NETSOURCE source, netadr_t const *address) {
    if (!address || address->type != NA_EOS) return false;
    onlinePeer_t *peer = Online_Peer(EOS_ProductUserId_FromString(address->peer), source);
    return !peer || peer->closed;
}
uint32_t Online_NumGames(void) { return online.num_games; }
bool Online_Game(uint32_t index, onlineGame_t *out) {
    if (!out || index >= online.num_games) return false;
    *out = online.games[index].game; return true;
}

void Online_Shutdown(void) {
    if (!online.platform) return;
    Online_Leave();
    if (online.request_notify) EOS_P2P_RemoveNotifyPeerConnectionRequest(online.p2p, online.request_notify);
    if (online.established_notify) EOS_P2P_RemoveNotifyPeerConnectionEstablished(online.p2p, online.established_notify);
    if (online.closed_notify) EOS_P2P_RemoveNotifyPeerConnectionClosed(online.p2p, online.closed_notify);
    if (online.member_notify) EOS_Lobby_RemoveNotifyLobbyMemberStatusReceived(online.lobbies, online.member_notify);
    if (online.update_notify) EOS_Lobby_RemoveNotifyLobbyUpdateReceived(online.lobbies, online.update_notify);
    if (online.expiration_notify) EOS_Connect_RemoveNotifyAuthExpiration(online.connect, online.expiration_notify);
    if (online.login_notify) EOS_Connect_RemoveNotifyLoginStatusChanged(online.connect, online.login_notify);
    if (online.search) EOS_LobbySearch_Release(online.search);
    EOS_Platform_Release(online.platform);
    if (online.initialized) Online_Result("shutdown", EOS_Shutdown());
    memset(&online, 0, sizeof(online));
}

#ifdef BZ_TESTS
#include "../tests/online_service.inc"
#include "../tests/online_acceptance.h"
#endif
/* online_fixture, for OWW_UI_TEST=1 runs (common.c), and its map-state cache test under BZ_TESTS */
#include "../tests/online_fixture.inc"
#endif
