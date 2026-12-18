// Minimal Steamworks / GameNetworkingSockets ABI types used by dtserver and dtclient.
//
// Only the structs and constants the game's 72 imports touch are declared here. Layouts follow
// Steamworks SDK 1.59 and GameNetworkingSockets 1.4.x, which share steamnetworkingtypes.h.
// The static_asserts at the bottom pin the sizes; if a future SDK changes a layout, the build
// fails here instead of corrupting memory at run time.
#pragma once
#include <cstdint>
#include <cstddef>

namespace dt::steam {

using uint8 = std::uint8_t;
using uint16 = std::uint16_t;
using uint32 = std::uint32_t;
using uint64 = std::uint64_t;
using int32 = std::int32_t;
using int64 = std::int64_t;

using HSteamPipe = int32;
using HSteamUser = int32;
using SteamAPICall_t = uint64;
using HSteamNetConnection = uint32;
using HSteamListenSocket = uint32;
using HSteamNetPollGroup = uint32;
using SteamNetworkingMicroseconds = int64;
using AppId_t = uint32;
using PublishedFileId_t = uint64;
using UGCQueryHandle_t = uint64;
using UGCUpdateHandle_t = uint64;

constexpr SteamAPICall_t k_uAPICallInvalid = 0;
constexpr UGCQueryHandle_t k_UGCQueryHandleInvalid = 0xffffffffffffffffULL;
constexpr HSteamNetConnection k_HSteamNetConnection_Invalid = 0;
constexpr HSteamListenSocket k_HSteamListenSocket_Invalid = 0;

enum EResult : int32 {
    k_EResultOK = 1,
    k_EResultFail = 2,
    k_EResultNoConnection = 3,
    k_EResultInvalidParam = 8,
    k_EResultAccessDenied = 15,
    k_EResultLimitExceeded = 25,
};

enum ESteamAPIInitResult : int32 {
    k_ESteamAPIInitResult_OK = 0,
    k_ESteamAPIInitResult_FailedGeneric = 1,
};

enum ESteamNetworkingConnectionState : int32 {
    k_ESteamNetworkingConnectionState_None = 0,
    k_ESteamNetworkingConnectionState_Connecting = 1,
    k_ESteamNetworkingConnectionState_FindingRoute = 2,
    k_ESteamNetworkingConnectionState_Connected = 3,
    k_ESteamNetworkingConnectionState_ClosedByPeer = 4,
    k_ESteamNetworkingConnectionState_ProblemDetectedLocally = 5,
};

enum ESteamNetConnectionEnd : int32 {
    k_ESteamNetConnectionEnd_App_Min = 1000,
    k_ESteamNetConnectionEnd_App_Generic = 1000,
    k_ESteamNetConnectionEnd_AppException_Min = 2000,
    k_ESteamNetConnectionEnd_Local_HostedServerPrimaryRelay = 3003,
    k_ESteamNetConnectionEnd_Misc_Generic = 5001,
    k_ESteamNetConnectionEnd_Misc_Timeout = 5003,
};

enum ESteamNetworkingIdentityType : int32 {
    k_ESteamNetworkingIdentityType_Invalid = 0,
    k_ESteamNetworkingIdentityType_SteamID = 16,
    k_ESteamNetworkingIdentityType_IPAddress = 1,
    k_ESteamNetworkingIdentityType_GenericString = 2,
    k_ESteamNetworkingIdentityType_GenericBytes = 3,
};

enum ESteamNetworkingConfigValue : int32 {
    k_ESteamNetworkingConfig_SendBufferSize = 9,
    k_ESteamNetworkingConfig_SendRateMin = 10,
    k_ESteamNetworkingConfig_SendRateMax = 11,
    k_ESteamNetworkingConfig_NagleTime = 12,
    k_ESteamNetworkingConfig_IP_AllowWithoutAuth = 23,
    k_ESteamNetworkingConfig_TimeoutInitial = 24,
    k_ESteamNetworkingConfig_TimeoutConnected = 25,
    k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged = 201,
};

enum ESteamNetworkingConfigDataType : int32 {
    k_ESteamNetworkingConfig_Int32 = 1,
    k_ESteamNetworkingConfig_Int64 = 2,
    k_ESteamNetworkingConfig_Float = 3,
    k_ESteamNetworkingConfig_String = 4,
    k_ESteamNetworkingConfig_Ptr = 5,
};

constexpr int k_nSteamNetworkingSend_Unreliable = 0;
constexpr int k_nSteamNetworkingSend_NoNagle = 1;
constexpr int k_nSteamNetworkingSend_Reliable = 8;

// ---- steamnetworkingtypes.h ----------------------------------------------------------------

#pragma pack(push, 1)
struct SteamNetworkingIPAddr {
    union {
        uint8 m_ipv6[16];
        struct {
            uint64 m_8zeros;
            uint16 m_0000;
            uint16 m_ffff;
            uint8 m_ip[4];  // network byte order
        } m_ipv4;
    };
    uint16 m_port;  // host byte order

    void SetIPv4(uint32 ipHostOrder, uint16 port) {
        m_ipv4.m_8zeros = 0;
        m_ipv4.m_0000 = 0;
        m_ipv4.m_ffff = 0xffff;
        m_ipv4.m_ip[0] = uint8(ipHostOrder >> 24);
        m_ipv4.m_ip[1] = uint8(ipHostOrder >> 16);
        m_ipv4.m_ip[2] = uint8(ipHostOrder >> 8);
        m_ipv4.m_ip[3] = uint8(ipHostOrder);
        m_port = port;
    }
    bool IsIPv4() const { return m_ipv4.m_8zeros == 0 && m_ipv4.m_0000 == 0 && m_ipv4.m_ffff == 0xffff; }
    uint32 GetIPv4() const {
        if (!IsIPv4()) return 0;
        return (uint32(m_ipv4.m_ip[0]) << 24) | (uint32(m_ipv4.m_ip[1]) << 16) | (uint32(m_ipv4.m_ip[2]) << 8) |
               uint32(m_ipv4.m_ip[3]);
    }
};
#pragma pack(pop)

// The rest of the networking structs use the SDK's VALVE_CALLBACK_PACK_LARGE (8) on Windows.
#pragma pack(push, 8)

struct SteamNetworkingIdentity {
    ESteamNetworkingIdentityType m_eType;
    int m_cbSize;
    union {
        uint64 m_steamID64;
        char m_szGenericString[32];
        uint8 m_genericBytes[32];
        char m_szUnknownRawString[128];
        SteamNetworkingIPAddr m_ip;
        uint32 m_reserved[32];
    };

    void Clear() {
        m_eType = k_ESteamNetworkingIdentityType_Invalid;
        m_cbSize = 0;
        for (auto& r : m_reserved) r = 0;
    }
    void SetSteamID64(uint64 id) {
        Clear();
        m_eType = k_ESteamNetworkingIdentityType_SteamID;
        m_cbSize = sizeof(uint64);
        m_steamID64 = id;
    }
    uint64 GetSteamID64() const { return m_eType == k_ESteamNetworkingIdentityType_SteamID ? m_steamID64 : 0; }
    void SetIPAddr(const SteamNetworkingIPAddr& a) {
        Clear();
        m_eType = k_ESteamNetworkingIdentityType_IPAddress;
        m_cbSize = sizeof(SteamNetworkingIPAddr);
        m_ip = a;
    }
};

struct SteamNetConnectionInfo_t {
    SteamNetworkingIdentity m_identityRemote;
    int64 m_nUserData;
    HSteamListenSocket m_hListenSocket;
    SteamNetworkingIPAddr m_addrRemote;
    uint16 m__pad1;
    uint32 m_idPOPRemote;
    uint32 m_idPOPRelay;
    int m_eState;
    int m_eEndReason;
    char m_szEndDebug[128];
    char m_szConnectionDescription[128];
    int m_nFlags;
    uint32 reserved[63];
};

struct SteamNetConnectionRealTimeStatus_t {
    ESteamNetworkingConnectionState m_eState;
    int m_nPing;
    float m_flConnectionQualityLocal;
    float m_flConnectionQualityRemote;
    float m_flOutPacketsPerSec;
    float m_flOutBytesPerSec;
    float m_flInPacketsPerSec;
    float m_flInBytesPerSec;
    int m_nSendRateBytesPerSecond;
    int m_cbPendingUnreliable;
    int m_cbPendingReliable;
    int m_cbSentUnackedReliable;
    SteamNetworkingMicroseconds m_usecQueueTime;
    uint32 reserved[16];
};

struct SteamNetConnectionRealTimeLaneStatus_t {
    int m_cbPendingUnreliable;
    int m_cbPendingReliable;
    int m_cbSentUnackedReliable;
    int _reservePad1;
    SteamNetworkingMicroseconds m_usecQueueTime;
    uint32 reserved[10];
};

struct SteamNetworkingMessage_t {
    void* m_pData;
    int m_cbSize;
    HSteamNetConnection m_conn;
    SteamNetworkingIdentity m_identityPeer;
    int64 m_nConnUserData;
    SteamNetworkingMicroseconds m_usecTimeReceived;
    int64 m_nMessageNumber;
    void (*m_pfnFreeData)(SteamNetworkingMessage_t* pMsg);
    void (*m_pfnRelease)(SteamNetworkingMessage_t* pMsg);
    int m_nChannel;
    int m_nFlags;
    int64 m_nUserData;
    uint16 m_idxLane;
    uint16 _pad1__;

    void Release() { m_pfnRelease(this); }
};

struct SteamNetworkingConfigValue_t {
    ESteamNetworkingConfigValue m_eValue;
    ESteamNetworkingConfigDataType m_eDataType;
    union {
        int32 m_int32;
        int64 m_int64;
        float m_float;
        const char* m_string;
        void* m_ptr;
    } m_val;

    void SetInt32(ESteamNetworkingConfigValue v, int32 x) {
        m_eValue = v;
        m_eDataType = k_ESteamNetworkingConfig_Int32;
        m_val.m_int64 = 0;
        m_val.m_int32 = x;
    }
};

struct SteamNetConnectionStatusChangedCallback_t {
    enum { k_iCallback = 1221 };
    HSteamNetConnection m_hConn;
    SteamNetConnectionInfo_t m_info;
    ESteamNetworkingConnectionState m_eOldState;
};

using FnSteamNetConnectionStatusChanged = void (*)(SteamNetConnectionStatusChangedCallback_t*);
using SteamNetworkingErrMsg = char[1024];

// ---- callbacks used by the fake Steam layer ------------------------------------------------

struct CallbackMsg_t {
    HSteamUser m_hSteamUser;
    int m_iCallback;
    uint8* m_pubParam;
    int m_cubParam;
};

struct SteamAPICallCompleted_t {
    enum { k_iCallback = 703 };
    SteamAPICall_t m_hAsyncCall;
    int m_iCallback;
    uint32 m_cubParam;
};

struct LobbyEnter_t {
    enum { k_iCallback = 504 };
    uint64 m_ulSteamIDLobby;
    uint32 m_rgfChatPermissions;
    bool m_bLocked;
    uint32 m_EChatRoomEnterResponse;  // 1 = success
};

struct LobbyCreated_t {
    enum { k_iCallback = 513 };
    EResult m_eResult;
    uint64 m_ulSteamIDLobby;
};

struct LobbyDataUpdate_t {
    enum { k_iCallback = 505 };
    uint64 m_ulSteamIDLobby;
    uint64 m_ulSteamIDMember;
    uint8 m_bSuccess;
};

struct UserStatsReceived_t {
    enum { k_iCallback = 1101 };
    uint64 m_nGameID;
    EResult m_eResult;
    uint64 m_steamIDUser;
};

struct UserStatsStored_t {
    enum { k_iCallback = 1102 };
    uint64 m_nGameID;
    EResult m_eResult;
};

struct CreateItemResult_t {
    enum { k_iCallback = 3403 };
    EResult m_eResult;
    PublishedFileId_t m_nPublishedFileId;
    bool m_bUserNeedsToAcceptWorkshopLegalAgreement;
};

struct SubmitItemUpdateResult_t {
    enum { k_iCallback = 3404 };
    EResult m_eResult;
    bool m_bUserNeedsToAcceptWorkshopLegalAgreement;
    PublishedFileId_t m_nPublishedFileId;
};

#pragma pack(pop)

static_assert(sizeof(SteamNetworkingIPAddr) == 18);
static_assert(sizeof(SteamNetworkingIdentity) == 136);
static_assert(sizeof(SteamNetConnectionInfo_t) == 696);
static_assert(offsetof(SteamNetConnectionInfo_t, m_eState) == 176);
static_assert(sizeof(SteamNetConnectionRealTimeStatus_t) == 120);
static_assert(sizeof(SteamNetConnectionRealTimeLaneStatus_t) == 64);
static_assert(sizeof(SteamNetworkingMessage_t) == 216);
static_assert(offsetof(SteamNetworkingMessage_t, m_pfnRelease) == 184);
static_assert(sizeof(SteamNetworkingConfigValue_t) == 16);
static_assert(sizeof(SteamNetConnectionStatusChangedCallback_t) == 712);
static_assert(sizeof(CallbackMsg_t) == 24);
static_assert(sizeof(SteamAPICallCompleted_t) == 16);
static_assert(sizeof(LobbyEnter_t) == 24);
static_assert(sizeof(LobbyCreated_t) == 16);
static_assert(sizeof(UserStatsReceived_t) == 24);

}  // namespace dt::steam
